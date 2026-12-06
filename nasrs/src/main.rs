//! nasrs —— 用户态软件镜像（RAID1）：把主网目录完整拷到副本目录。
//!
//! 设计要点：**默认不做后台守护**。一轮同步 = 一个进程，跑完就退出；
//! 定时由调用方负责（Qt 页的 QTimer，或 systemd timer）。把本程序 daemonize
//! 会留下没人监督的写进程 —— 那比跑完退出危险得多。
//!
//! 唯一的例外是显式的 `--watch`：它**不 fork、不 daemonize**，只是把
//! "跑一轮 → 睡 N 秒"放进同一个前台进程循环，交给 systemd 当常驻服务管。
//! 这样日志仍进 journal、停止仍由 systemd 发信号，只是不用调用方每轮来拉起。
//!
//! 原来的 RAID0 路线（raid.rs + nbd.rs + `serve` 子命令）已整条删除：导出层
//! 从来没有实现（算完布局就退出码 3），Qt 页那一格改用第三方 mergerfs
//! （FUSE 合并目录），不需要自研的块设备导出。

use nasrs::mirror::{self, Plan};
use nasrs::meta;
use nasrs::sync;
use nasrs::webdocs;
use std::ffi::CString;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

fn main() {
    let argv: Vec<String> = std::env::args().collect();
    // 第一个参数必须是 mirror。其它写法（含旧的 `serve`）一律退 2：
    // 这里不"兼容"旧参数，兼容会让一句已删除的用法悄悄继续存在。
    // 两个子命令：mirror（镜像，跑完退出）与 docs（网页文档服务，常驻）。
    // 旧写法一律退 2：这里不"兼容"旧参数，兼容会让一句已删除的用法悄悄继续存在。
    match argv.get(1).map(|s| s.as_str()) {
        Some("docs") => std::process::exit(cmd_docs(&argv[2..])),
        Some("mirror") => std::process::exit(cmd_mirror(&argv[2..])),
        _ => {
            eprint!("{MIRROR_USAGE}");
            eprint!("{DOCS_USAGE}");
            eprintln!("\n第一个参数必须是 mirror 或 docs。");
            std::process::exit(2);
        }
    }
}

const DOCS_USAGE: &str = "\
nasrs docs —— 网页版文档管理（一个仿 Windows 桌面的共享目录浏览器）

用法：
  nasrs docs serve --config /etc/nasrs-docs.conf      常驻，交给 systemd 管
  nasrs docs check --config /etc/nasrs-docs.conf      只读检查：打印共享根与端口
  nasrs docs hash                                       从 stdin 读口令，打印 $6$ 哈希

配置（key = value 一行一条）：
  root = /mnt/mfs        共享根。**必须是 /mnt 下的目录**（/mnt 本身不行）
  port = 8097            监听端口
  auth = none            认证。当前只有 none（不认证）实现了
  wallpaper = builtin:blue   壁纸：builtin:* 是内置渐变，f:<相对路径> 是共享里的图片
  user = 名字:$6$哈希     给真认证留着（当前没人读它）

网页：http://这台机器:端口 —— 桌面、任务栏、`文档管理` 图标、窗口（JS/CSS）。
\n";

fn cmd_docs(args: &[String]) -> i32 {
    let sub = args.first().map(|s| s.as_str()).unwrap_or("");
    // --config 的取值是路径，不是口令：这一层没有把用户输入拼进命令的地方
    let cfg_path = args.iter().position(|a| a == "--config")
        .and_then(|i| args.get(i + 1))
        .cloned()
        .unwrap_or_else(|| webdocs::CONFIG_PATH.to_string());
    match sub {
        "hash" => webdocs::hash_from_stdin(),
        "check" => {
            match webdocs::load_cfg(&cfg_path) {
                Ok(c) => {
                    println!("配置：{cfg_path}");
                    println!("  port = {}", c.port);
                    println!("  auth = {}（只有 none 实现了）", c.auth);
                    println!("  wallpaper = {}", c.wallpaper);
                    match webdocs::canon_root(&c.root) {
                        Ok(p) => println!("  root = {}（合法：/mnt 下的真目录）", p.display()),
                        Err(e) => {
                            println!("  root = {}（不合法：{e}）", c.root);
                            return 3;
                        }
                    }
                    0
                }
                Err(e) => {
                    eprintln!("{e}");
                    2
                }
            }
        }
        "serve" => match webdocs::load_cfg(&cfg_path) {
            Ok(c) => webdocs::serve(c, &cfg_path),
            Err(e) => {
                eprintln!("[nasrs docs] {e}");
                2
            }
        },
        _ => {
            eprint!("{DOCS_USAGE}");
            2
        }
    }
}

fn human(b: u64) -> String {
    const U: [&str; 5] = ["B", "KiB", "MiB", "GiB", "TiB"];
    let mut v = b as f64;
    let mut i = 0;
    while v >= 1024.0 && i < 4 {
        v /= 1024.0;
        i += 1;
    }
    format!("{v:.2} {}", U[i])
}

// ── 常驻模式（--watch）的信号 ───────────────────────────────
//
// SIGTERM/SIGINT：置停止位，当前文件拷完就退（临时文件 + rename 保证不留半截）。
// SIGUSR1：让正在等待的循环立刻醒一轮 —— 界面「同步到副本」按钮用它。
static STOP: AtomicBool = AtomicBool::new(false);
static WAKE: AtomicBool = AtomicBool::new(false);

type SigHandler = extern "C" fn(i32);
extern "C" {
    fn signal(signum: i32, handler: SigHandler) -> SigHandler;
}
const SIGINT: i32 = 2;
const SIGTERM: i32 = 15;
const SIGUSR1: i32 = 10;

extern "C" fn on_stop(_sig: i32) {
    STOP.store(true, Ordering::SeqCst);
}

extern "C" fn on_wake(_sig: i32) {
    WAKE.store(true, Ordering::SeqCst);
}

fn install_signal_handlers() {
    unsafe {
        signal(SIGTERM, on_stop);
        signal(SIGINT, on_stop);
        signal(SIGUSR1, on_wake);
    }
}

/// 睡 `secs` 秒，但被 SIGUSR1（立即同步）或 SIGTERM（退出）打断就提前返回。
fn wait_until_next(secs: u64) {
    let deadline = Instant::now() + Duration::from_secs(secs);
    while Instant::now() < deadline {
        if STOP.load(Ordering::SeqCst) || WAKE.load(Ordering::SeqCst) {
            return;
        }
        std::thread::sleep(Duration::from_millis(200));
    }
}

extern "C" {
    fn chown(path: *const std::os::raw::c_char, owner: u32, group: u32) -> i32;
}

/// 把 `target` 的属主改成 `reference` 目录的属主（root 跑服务时用）。
/// 失败就保持原样 —— 元数据内容已经写对了，属主不对只会影响下次 `--write-meta`。
fn preserve_owner(reference: &Path, target: &Path) {
    use std::os::unix::fs::MetadataExt;
    let Ok(md) = std::fs::metadata(reference) else {
        return;
    };
    let Ok(c) = CString::new(target.as_os_str().as_encoded_bytes()) else {
        return;
    };
    unsafe {
        chown(c.as_ptr(), md.uid(), md.gid());
    }
}

// ── 镜像（软件 RAID1）───────────────────────────────────────
//
// 这一条是普通用户权限就能跑通的：两个目录、不需要 nbd/loop/targetcli，
// 也不需要 root。"两份都存完整的、访问者只读其中一份"这件事已经完整可用，
// 所以界面把它单独做成一条路线。

const MIRROR_USAGE: &str = "\
nasrs mirror —— 把主网目录完整镜像到副本目录（软件 RAID1，单向）

用法：
  nasrs mirror --primary 主目录 --secondary 副本目录 [选项]

选项：
  --report          只算不拷（默认）：打印还差多少文件、多少字节
  --once            真的执行一轮同步
  --watch           常驻循环：跑一轮 → 睡 --interval 秒 → 再跑（给 systemd 当服务用；
                    不 fork、不 daemonize，SIGTERM 退出、SIGUSR1 立即同步）
  --interval 秒     常驻模式的间隔，默认 300
  --json            结果压成一行 JSON 打到 stdout（给程序解析）
  --preserve        保留源文件的属主与权限（root 跑时副本也是同样的 uid/gid/mode）
  --delete-extras   副本上「主网没有」的文件也删掉（默认不删）
  --auto-sync       记录「每 5 分钟定时同步」这个开关（只写进元数据，本程序不做定时）
  --write-meta      只写元数据、不拷贝（给界面建目录后立刻登记组合用）
  --volume 名字     元数据里的卷名。主目录叫 <卷名>.nas-mirror 时可省；
                    主目录是合并卷根目录这类「整个目录当主副本」时必给
  --help            本说明

方向永远是 主 → 副本，副本不是第二个写入口。两侧只要有任何不一致都以主网
为准，所以不比较谁新谁旧 —— 比较时间戳要信时钟，而时钟会被人改。

默认不删多余文件：主网误删的东西一同步就两份都没了，多留一份旧文件最多占空间。

不做什么：不跟符号链接、不镜像空目录、不解引用设备文件；单侧最多 200000 个文件。

元数据：--once 成功且无失败时写 <卷名>.nas-mirror.meta.json
（volume / primary / secondary / delete_extras / auto_sync），给界面回读用。
位置：主目录叫 <卷名>.nas-mirror 时放在它旁边；主目录是合并卷根目录时放在它里面。
";

/// 一行 JSON 里的字符串转义。只用得上这两个：错误信息里可能出现 `"` 和 `\`，
/// 少了转义 Qt 那边 QJsonDocument 直接解析失败，界面就变成"同步状态读不出来"。
fn json_escape(s: &str) -> String {
    let mut out = String::with_capacity(s.len() + 8);
    for c in s.chars() {
        match c {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if (c as u32) < 0x20 => out.push_str(&format!("\\u{:04x}", c as u32)),
            c => out.push(c),
        }
    }
    out
}

struct Opts {
    primary: PathBuf,
    secondary: PathBuf,
    once: bool,
    json: bool,
    delete_extras: bool,
    auto_sync: bool,
    write_meta: bool,
    volume: Option<String>,
    watch: bool,
    interval: u64,
    preserve: bool,
}

fn parse_opts(argv: &[String]) -> Result<Opts, i32> {
    let mut primary: Option<PathBuf> = None;
    let mut secondary: Option<PathBuf> = None;
    let mut volume: Option<String> = None;
    let mut once = false;
    let mut json = false;
    let mut delete_extras = false;
    let mut auto_sync = false;
    let mut write_meta = false;
    let mut watch = false;
    let mut interval: u64 = 300;
    let mut preserve = false;

    let mut i = 0;
    while i < argv.len() {
        let flag = argv[i].as_str();
        // 带值的选项单独一支：漏了值就直接退 2，而不是"当作没给"继续往下跑。
        match flag {
            "--primary" | "--secondary" | "--volume" | "--interval" => {
                let Some(v) = argv.get(i + 1) else {
                    eprintln!("缺少 {flag} 的参数");
                    return Err(2);
                };
                match flag {
                    "--primary" => primary = Some(PathBuf::from(v)),
                    "--secondary" => secondary = Some(PathBuf::from(v)),
                    "--volume" => volume = Some(v.clone()),
                    _ => match v.parse::<u64>() {
                        // 0 会变成忙等，夹到 1 秒
                        Ok(n) => interval = if n == 0 { 1 } else { n },
                        Err(_) => {
                            eprintln!("--interval 要一个正整数秒数：{v}");
                            return Err(2);
                        }
                    },
                }
                i += 2;
                continue;
            }
            "--report" => once = false,
            "--once" => once = true,
            "--json" => json = true,
            "--delete-extras" => delete_extras = true,
            "--auto-sync" => auto_sync = true,
            "--write-meta" => write_meta = true,
            "--watch" => watch = true,
            "--preserve" => preserve = true,
            "--help" | "-h" => {
                print!("{MIRROR_USAGE}");
                return Err(0);
            }
            other => {
                eprintln!("未知参数：{other}");
                eprint!("{MIRROR_USAGE}");
                return Err(2);
            }
        }
        i += 1;
    }

    let (Some(primary), Some(secondary)) = (primary, secondary) else {
        eprintln!("必须同时给 --primary 和 --secondary。");
        eprint!("{MIRROR_USAGE}");
        return Err(2);
    };
    // 常驻模式跑的就是"一轮一轮的同步"，--report 在它里面没有意义
    if watch {
        once = true;
    }
    Ok(Opts {
        primary,
        secondary,
        once,
        json,
        delete_extras,
        auto_sync,
        write_meta,
        volume,
        watch,
        interval,
        preserve,
    })
}

/// 卷名：显式 --volume 优先；否则只能是主目录叫 <卷名>.nas-mirror 的形态。
fn volume_of(o: &Opts, proot: &Path) -> Option<String> {
    let leaf = proot.file_name().map(|l| l.to_string_lossy().to_string());
    o.volume.clone().or_else(|| {
        leaf.as_deref()
            .and_then(|l| l.strip_suffix(".nas-mirror"))
            .map(|s| s.to_string())
    })
}

fn cmd_mirror(argv: &[String]) -> i32 {
    let o = match parse_opts(argv) {
        Ok(o) => o,
        Err(code) => return code,
    };

    // 根目录组合先验，再枚举。顺序有讲究：嵌套/同目录这两种填法一旦开始
    // 枚举就是几十万次 stat，而且 --once 会真的往里写。
    let (proot, sroot) = match sync::check_roots(&o.primary, &o.secondary) {
        Ok(v) => v,
        Err(e) => {
            eprintln!("错误：{}", e.describe());
            return 1;
        }
    };

    // 只写元数据（创建时调，不拷贝）：让界面在"建目录"之后立刻能画彩线、重开能自动
    // 回填，不必先跑一轮 --once。目录已由上一步 install 建好，这里只落 sidecar。
    if o.write_meta && !o.once {
        let Some(vol) = volume_of(&o, &proot) else {
            eprintln!("主网目录不是 <卷名>.nas-mirror 形状，也没给 --volume，写不了元数据");
            return 1;
        };
        let m = meta::MirrorMeta {
            volume: &vol,
            primary: &proot.display().to_string(),
            secondary: &sroot.display().to_string(),
            delete_extras: o.delete_extras,
            auto_sync: o.auto_sync,
        };
        let Some(target) = meta::sidecar_path_for(&proot, &vol) else {
            eprintln!("写不了元数据：主目录路径认不出");
            return 1;
        };
        match meta::write_sidecar_at(&target, &m) {
            Ok(()) => {
                if o.json {
                    println!("{{\"ok\":true,\"meta\":\"written\"}}");
                } else {
                    let sp = target.display().to_string();
                    println!("已写元数据：{sp}");
                }
                return 0;
            }
            Err(e) => {
                eprintln!("元数据没写：{e}");
                return 1;
            }
        }
    }

    if o.watch {
        install_signal_handlers();
        eprintln!(
            "nasrs: 常驻模式启动，间隔 {} 秒（SIGTERM/SIGINT 退出，SIGUSR1 立即同步）",
            o.interval
        );
        loop {
            run_round(&o, &proot, &sroot);
            if STOP.load(Ordering::SeqCst) {
                break;
            }
            // 本轮期间来过 SIGUSR1 就不再等，立刻再跑一轮
            if !WAKE.load(Ordering::SeqCst) {
                wait_until_next(o.interval);
            }
            WAKE.store(false, Ordering::SeqCst);
            if STOP.load(Ordering::SeqCst) {
                break;
            }
        }
        eprintln!("nasrs: 收到停止信号，退出");
        return 0;
    }

    run_round(&o, &proot, &sroot)
}

/// 跑一轮：枚举两侧 → 规划 → 执行 → 落元数据 → 输出。
/// 常驻模式下它被反复调用；单次模式只调用一次。
fn run_round(o: &Opts, proot: &Path, sroot: &Path) -> i32 {
    let src = match sync::listing(proot) {
        Ok(v) => v,
        Err(e) => {
            eprintln!("错误：{}", e.describe());
            return 1;
        }
    };
    let dst = match sync::listing(sroot) {
        Ok(v) => v,
        Err(e) => {
            eprintln!("错误：{}", e.describe());
            return 1;
        }
    };
    let plan: Plan = match mirror::plan(&src, &dst, o.delete_extras) {
        Ok(v) => v,
        Err(e) => {
            eprintln!("错误：清单里有不安全或重复的路径：{e:?}");
            return 1;
        }
    };

    let mut tally = sync::Tally::default();
    let mut errors: Vec<String> = Vec::new();

    if o.once {
        // 常驻模式不打每文件一行（journal 会被刷爆），只打每轮摘要
        let quiet = o.json || o.watch;
        let (t, errs) = sync::apply(proot, sroot, &plan, o.preserve, |msg| {
            if !quiet {
                println!("{msg}");
            }
        });
        tally = t;
        errors = errs;
    }

    // 真跑了一轮、且没有失败：在主网目录旁边落一份元数据，Qt 下次刷新时就能把
    // 关联分区自动选中、把设置回读到底部 RAID 页。本轮有失败就不写 —— 一份
    // "上次用的组合"配着一次没跑完的同步，回读出来反而误导人。
    if o.once && tally.failed == 0 {
        if let Some(vol) = volume_of(o, proot) {
            let m = meta::MirrorMeta {
                volume: &vol,
                primary: &proot.display().to_string(),
                secondary: &sroot.display().to_string(),
                delete_extras: o.delete_extras,
                auto_sync: o.auto_sync,
            };
            if let Some(target) = meta::sidecar_path_for(proot, &vol) {
                if let Err(e) = meta::write_sidecar_at(&target, &m) {
                    // 同步已经做完，元数据没落盘只是"下次回读不到"，不能报成失败。
                    errors.push(format!("同步已完成，但元数据没落盘：{e}"));
                } else if o.preserve {
                    // 服务以 root 跑时 sidecar 会变 root 所有，之后界面的
                    // `--write-meta` 就写不动了；把它 chown 回主网目录的属主。
                    preserve_owner(proot, &target);
                }
            }
        }
    }

    // 同步完再算一次"还差多少"没有意义（plan 是同一批判据的结论），
    // 所以这里照实说明：本轮之后副本与主网的差距就是 tally 里补上的那部分。
    let remaining_files = plan.copy_files.saturating_sub(tally.copied_files);
    let remaining_bytes = plan.copy_bytes.saturating_sub(tally.copied_bytes);

    if o.json {
        let errs: Vec<String> = errors
            .iter()
            .take(20)
            .map(|e| format!("\"{}\"", json_escape(e)))
            .collect();
        println!(
            "{{\"ok\":{},\"primary\":\"{}\",\"secondary\":\"{}\",\
             \"src_files\":{},\"dst_files\":{},\
             \"lag_files\":{},\"lag_bytes\":{},\
             \"extra_files\":{},\"extra_bytes\":{},\
             \"copied_files\":{},\"copied_bytes\":{},\
             \"deleted\":{},\"failed\":{},\"torn\":{},\
             \"remaining_files\":{},\"remaining_bytes\":{},\
             \"errors\":[{}]}}",
            tally.failed == 0,
            json_escape(&proot.display().to_string()),
            json_escape(&sroot.display().to_string()),
            src.len(),
            dst.len(),
            plan.copy_files,
            plan.copy_bytes,
            plan.extra_files,
            plan.extra_bytes,
            tally.copied_files,
            tally.copied_bytes,
            tally.deleted,
            tally.failed,
            tally.changed_while_copying,
            remaining_files,
            remaining_bytes,
            errs.join(","),
        );
    } else if o.watch {
        // 常驻模式：一行摘要，systemd/journal 负责加时间戳
        if remaining_files > 0 {
            println!(
                "本轮：拷贝 {} 个 / {}，删除 {}，失败 {}，仍落后 {} 个 / {}",
                tally.copied_files,
                human(tally.copied_bytes),
                tally.deleted,
                tally.failed,
                remaining_files,
                human(remaining_bytes)
            );
        } else {
            println!(
                "本轮：拷贝 {} 个 / {}，删除 {}，失败 {}，已一致",
                tally.copied_files,
                human(tally.copied_bytes),
                tally.deleted,
                tally.failed
            );
        }
        if tally.changed_while_copying > 0 {
            println!(
                "注意：{} 个文件在拷贝期间还在被写，下一轮会再拷",
                tally.changed_while_copying
            );
        }
        for e in errors.iter().take(5) {
            eprintln!("  ! {e}");
        }
    } else {
        println!(
            "主网      : {}（{} 个文件，{}）",
            proot.display(),
            src.len(),
            human(sum_sizes(&src))
        );
        println!(
            "副本      : {}（{} 个文件，{}）",
            sroot.display(),
            dst.len(),
            human(sum_sizes(&dst))
        );
        if plan.copy_files == 0 {
            println!("落后      : 无 —— 副本与主网一致");
        } else {
            println!(
                "落后      : {} 个文件，{}",
                plan.copy_files,
                human(plan.copy_bytes)
            );
        }
        if plan.extra_files > 0 {
            // 说清"没删"是默认行为而不是 bug，否则用户会以为命令漏了功能
            println!(
                "副本多余  : {} 个文件，{}（{}）",
                plan.extra_files,
                human(plan.extra_bytes),
                if o.delete_extras {
                    "本轮已删除"
                } else {
                    "默认不删；要删用 --delete-extras"
                }
            );
        }
        if o.once {
            println!(
                "本轮      : 拷贝 {} 个 / {}，删除 {} 个，失败 {}",
                tally.copied_files,
                human(tally.copied_bytes),
                tally.deleted,
                tally.failed
            );
            if tally.changed_while_copying > 0 {
                println!(
                    "注意      : 其中 {} 个文件在拷贝期间还在被写，下一轮会再拷一次",
                    tally.changed_while_copying
                );
            }
            if remaining_files > 0 {
                println!("仍落后    : {} 个文件，{}", remaining_files, human(remaining_bytes));
            }
        } else {
            println!("动作      : 只报告，没有写入（要执行加 --once）");
        }
        for e in errors.iter().take(20) {
            eprintln!("  ! {e}");
        }
        if errors.len() > 20 {
            eprintln!("  ! 其余 {} 条错误未显示", errors.len() - 20);
        }
    }

    if tally.failed > 0 {
        1
    } else {
        0
    }
}

fn sum_sizes(v: &[mirror::Entry]) -> u64 {
    v.iter().map(|e| e.size).sum()
}
