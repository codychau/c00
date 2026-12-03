#include "nascontroller.h"
#include "nasmodel.h"
#include "logger.h"

#include <QProcess>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QDir>
#include <QCoreApplication>
#include <QRegularExpression>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QMap>
#include <algorithm>     // std::sort：探测结果排序，界面颜色才稳定
#include <unistd.h>      // getuid/getgid：建副本目录时要按当前用户的属主建

// 定义在 privPrefix 旁边；probe() 在文件更前面用到它，先声明。
static bool selinuxEnforcingNow();

// ─────────────────────────────────────────────────────────────
//  已在本机实证的 LIO 事实（解析 /lib/modules/.../*.ko 的 modinfo 与
//  Ubuntu 包内容得到，不是文档记忆）：
//
//   target_core_iblock = IBLOCK = /backstores/block   （导出块设备）
//   target_core_file   = FILEIO  = /backstores/fileio （导出普通文件）
//   target_core_user   = USER，depends = target_core_mod,uio
//
//   saveconfig 默认路径：/etc/rtslib-fb-target/saveconfig.json
//     （**不是**老文档里的 /etc/target/saveconfig.json —— 当前
//      Ubuntu 的 rtslib_fb/root.py:37 已改）
//   开机恢复单元 target.service 由 **python3-rtslib-fb** 提供，
//     不是 targetcli-fb（后者只给 targetclid.service/socket）
//   本机 loop 是 built-in（无 loop.ko），losetup 可直接用
//
//  仍未实证的（本机非 root，加载不了模块）：targetcli 各子命令的确切
//  拼写与顺序。所以下面 planIscsiExport 只生成模块加载，导出步骤留 TODO。
//
//  命令生成本质上是"给 root 准备的脚本"。所以：
//   - 参数一律走 QStringList → argv，绝不拼 shell 字符串
//   - 一切来自用户的字符串（卷名、IQN）先过白名单，不合规就拒生成
//   - 破坏性步骤显式标 destructive，页面据此要二次确认
// ─────────────────────────────────────────────────────────────

// 卷名白名单：mdadm 的名字会进 /dev/md-<name> 与命令行，
// 留空格里路径分隔符就可能造出意外的设备路径。
static bool safeVolumeName(const QString &name)
{
    static const QRegularExpression re("^[A-Za-z0-9][A-Za-z0-9._-]{0,31}$");
    return re.match(name).hasMatch();
}

// 设备路径必须是 /dev/ 下的规范路径，且不含 ".."
static bool safeDevicePath(const QString &p)
{
    if (!p.startsWith("/dev/")) return false;
    if (p.contains("..")) return false;
    if (p.contains(' ') || p.contains('\n')) return false;
    return true;
}

// 在 PATH 之外再找一遍 sbin。
//
// 这不只是修 "明明装了 mdadm 却说没装" 的显示问题。桌面会话（systemd --user、
// 从图标启动、AppImage）的 PATH 通常**不含 /usr/sbin**，于是
// QStandardPaths::findExecutable("mdadm") 会返回空 —— 而 mdadm/losetup/modprobe
// 恰恰都在 /usr/sbin。两个后果：
//   1) 环境自检误报缺工具，功能看起来不可用
//   2) 更要命：QProcess 按同一个 PATH 去启动，"创建阵列" 会 FailedToStart
// 所以这里找到绝对路径，执行时也用绝对路径（见 resolvedProgram）。
static QString findTool(const QString &name)
{
    QString p = QStandardPaths::findExecutable(name);
    if (!p.isEmpty()) return p;
    static const QStringList extra = {
        "/usr/sbin/", "/sbin/", "/usr/local/sbin/",
        "/usr/bin/", "/usr/local/bin/",
    };
    for (const QString &d : extra) {
        const QString cand = d + name;
        if (QFileInfo::exists(cand) && QFileInfo(cand).isExecutable())
            return cand;
    }
    return QString();
}

NasController::NasController(QObject *parent) : QObject(parent) {}

// 生成命令时把工具名换成绝对路径，避免 QProcess 在非登录 shell 下找不到。
QString NasController::resolvedProgram(const QString &name) const
{
    // pkexec / tee 这类通常在 /usr/bin，交给 PATH；其余按 sbin 兜底找
    static const QStringList pathOnly = { "pkexec", "tee", "bash", "sh" };
    if (pathOnly.contains(name)) return name;
    const QString p = findTool(name);
    return p.isEmpty() ? name : p;
}




QString NasController::nasrsBinaryPath()
{
    // 三种布局依次找：AppImage 的 usr/bin → 可执行文件同目录 → PATH
    const QString exeDir = QCoreApplication::applicationDirPath();
    const QStringList cands = {
        exeDir + "/nasrs",
        exeDir + "/../lib/nasrs",
        "/usr/local/bin/nasrs",
        "/usr/bin/nasrs",
    };
    for (const QString &c : cands)
        if (QFileInfo::exists(c) && QFileInfo(c).isExecutable()) return c;

    // 最后交给 PATH
    const QString onPath = QStandardPaths::findExecutable("nasrs");
    return onPath;
}


QString NasController::mergerfsBinaryPath()
{
    // 与 nasrs 同一套找法，但**不共用函数**：mergerfs 由包管理器装进系统目录，
    // 而 AppImage 的包内路径（exeDir/usr/bin）里放的是 nasrs。共用一份发现逻辑
    // 迟早要在"mergerfs 该不该随包走"这件事上打架，而两家的答案本来就不同。
    const QString exeDir = QCoreApplication::applicationDirPath();
    const QStringList cands = {
        exeDir + "/mergerfs",
        exeDir + "/../lib/mergerfs",
        "/usr/local/bin/mergerfs",
        "/usr/bin/mergerfs",
    };
    for (const QString &c : cands)
        if (QFileInfo::exists(c) && QFileInfo(c).isExecutable()) return c;
    return QStandardPaths::findExecutable("mergerfs");
}

// systemd 的单元目录，多列几家不是图省事：多数发行版这几家是同一份（symlink），
// 而 64 位的 Fedora/openEuler 把单元装在 /usr/lib64/systemd/system。本机
// （openEuler 26.09）实测 smb.service 在 /usr/lib/systemd/system 与
// /lib/systemd/system 两处都有，smbd.service 一处都没有。少列一家就是
// "Samba 装了、程序说没装"。
static QStringList smbUnitDirs()
{
    return { "/etc/systemd/system", "/usr/lib/systemd/system", "/lib/systemd/system",
             "/usr/lib64/systemd/system", "/lib64/systemd/system" };
}

// 本机的 Samba 单元名（smbd / smb / 空）。候选与理由见 Nas::smbUnitName。
static QString smbUnit()
{
    return Nas::smbUnitName(smbUnitDirs());
}

// SMB 的三份路径。索引文件放在主配置同一个目录里、但**不在片段目录内**：
// 片段名由共享名推导（smbConfPath 只把非法字符换成下划线），共享名 "index"
// 就会生成和索引同名的片段，两边互相覆盖。放在 smb.d 外面这层冲突不存在。
static QString smbMainConf()    { return "/etc/samba/smb.conf"; }
static QString smbFragmentDir() { return "/etc/samba/smb.d"; }
static QString smbIndexPath()   { return "/etc/samba/server-toolbox.conf"; }

// 主配置全文。读不到返回空串（界面把"读不到"当成没有主配置，不猜内容）。
static QString readSmbMainConf()
{
    QFile f(smbMainConf());
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromUtf8(f.readAll());
}

// 片段目录里现有的 .conf（不含索引）。目录不存在时是空表。
// 以普通用户读：目录是 install -m 0755 建的，世界可读，不需要提权。
static QStringList smbExistingFragments()
{
    QDir dir(smbFragmentDir());
    if (!dir.exists()) return {};
    const QStringList all = dir.entryList({"*.conf"}, QDir::Files, QDir::Name);
    QStringList out;
    for (const QString &f : all) out << dir.absoluteFilePath(f);
    return out;
}

NasController::Env NasController::probe() const
{
    Env e;
    e.mdadm       = !findTool("mdadm").isEmpty();
    e.targetCli   = !findTool("targetcli").isEmpty();
    e.losetup     = !findTool("losetup").isEmpty();
    e.nasrsBinary = !nasrsBinaryPath().isEmpty();
    e.mergerfsBinary = !mergerfsBinaryPath().isEmpty();

    e.selinuxEnforcing = selinuxEnforcingNow();

    // FUSE：raidfs 挂目录靠它，与 iSCSI 的依赖完全是两套。
    //   · /dev/fuse 是字符设备，不在就一律挂不了；
    //   · fusermount3 是 setuid 的挂载助手，非 root 挂 FUSE 必须经它。
    //     只查 mount.fuse 不够：那是 mount(8) 的 helper，手动 mount -t fuse
    //     才用得到；程序里直接调 fuse 库时真正需要的是 fusermount。
    // 发行版判定：读 /etc/os-release 交给纯函数解析（可单测）。读不到就当
    // 认不出家族，宁可少给一个按钮，也不给一个会失败的安装按钮。
    // 同一份文本喂两个判定：aptFamily 是旧的「只认 apt」口径（fuse 那一格
    // 还在用它把门），pkg 是新的「dnf / apt-get / pacman 三选一」口径。
    QString osrText;
    {
        QFile osr("/etc/os-release");
        if (osr.open(QIODevice::ReadOnly | QIODevice::Text))
            osrText = QString::fromUtf8(osr.readAll());
    }
    e.aptFamily = Nas::aptInstallable(osrText);
    e.aptAvailable = !findTool("apt-get").isEmpty();
    {
        const bool haveDnf    = !findTool("dnf").isEmpty();
        const bool havePacman = !findTool("pacman").isEmpty();
        e.pkg = Nas::detectPkgManager(osrText, e.aptAvailable, haveDnf, havePacman);
    }
    // 缺哪些依赖：按可执行名逐个找（findTool 已经覆盖 /usr/sbin 那批）。
    // 只收表里登记过的项，所以"缺 nasrs 引擎"不会混进来 —— 那个没有包可装，
    // 混进来只会让一键安装多一次注定失败的 root 调用。
    for (const Nas::DepSpec &s : Nas::nasDepSpecs())
        if (findTool(s.binary).isEmpty())
            e.missingDeps << s.binary;
    e.missingDepLabels = Nas::dependencyLabels(e.missingDeps);

    e.fuseDevice = QFileInfo::exists("/dev/fuse");
    e.fuseMount  = !findTool("fusermount3").isEmpty() || !findTool("fusermount").isEmpty();

// SMB：smbd 多在 /usr/sbin，findTool 已覆盖该路径
e.smbd     = !findTool("smbd").isEmpty();
e.testparm = !findTool("testparm").isEmpty();
// 单元名随发行版变（本机 openEuler 是 smb.service，Debian/Ubuntu/Arch 是
// smbd.service）。写死一个名字的后果实测过：Samba 装好了，界面报"服务单元缺"，
// 导出被挡，reload 还会对着不存在的单元跑。
e.smbUnit    = smbUnit();
e.smbService = !e.smbUnit.isEmpty();
    // 主配置是 world-readable（本机实测 644 root），读不到就当没有：读不到
    // 就导不出 —— 程序不会去猜主配置长什么样，也不会往一个不存在的文件上
    // 追加 include 行（那样"导出成功"是假的）。
    const QString smbConfText = readSmbMainConf();
    e.smbConfPresent = QFileInfo(smbMainConf()).isReadable();
    // 只认"include 指向本程序的索引文件"这一种写法。界面原先认
    // include = /etc/samba/smb.d/*.conf，实测那样 Samba 读不出片段 —— 认了
    // 就是让用户看见"环境就绪"然后共享根本不存在。见 Nas::smbIncludePresent。
    e.smbIncludeOk = Nas::smbIncludePresent(smbConfText, smbIndexPath());

    // configfs 是否挂载：LIO 的一切都建立在它上面
    QFile mounts("/proc/mounts");
    if (mounts.open(QIODevice::ReadOnly | QIODevice::Text)) {
        const QString t = QString::fromUtf8(mounts.readAll());
        e.configfsMounted = t.contains(" configfs ");
    }

    // 内核模块存在性（不加载，只看文件在不在）
    const QString kern = QSysInfo::kernelVersion();
    const QStringList modDirs = {
        QString("/lib/modules/%1/kernel/drivers/target").arg(kern),
    };
    for (const QString &d : modDirs) {
        QDir dir(d);
        if (!dir.exists()) continue;
        const QStringList all = dir.entryList({"target_core_mod.ko*"}, QDir::Files);
        if (!all.isEmpty()) { e.kernelModules = true; break; }
    }

    if (!e.mdadm)         e.missing << "mdadm（内核 RAID 工具）";
    if (!e.targetCli)     e.missing << "targetcli / targetcli-fb（LIO 配置工具）";
    if (!e.configfsMounted) e.missing << "configfs 未挂载（mount -t configfs configfs /sys/kernel/config）";
    if (!e.kernelModules) e.missing << "target_core_mod 内核模块";
    // losetup 不再进 missing：它是自研 RAID0 那条的依赖（backing 文件 → loop →
    // LIO），那条路线已经换成 mergerfs，全程不碰 loop。留着这句会让用 mergerfs
    // 的人看到一句他根本用不上的"环境未就绪"。
    // 注意：fuseDevice/fuseMount 也**不进** missing，理由与 Samba 相同 ——
    // mergerfs 是可选出口，没 FUSE 的人做 iSCSI / 内核 RAID 不该看到"环境未
    // 就绪"。mergerfs 那一格自己判断 readyForMerger。
    // mergerfs **二进制**进 missing：它靠包管理器装（apt 有，dnf/pacman 没有），
    // 这条已经在 nasDepSpecs 表里，上面那个循环会顺带收掉，不在这里重复。
    //
    // 注意：smbd/testparm/smb.service 缺失**不进** missing。SMB 是可选功能，
    // 没装 Samba 的人用 RAID 不该看到环境未就绪。SMB 页自己判断 readyForSmb。

    return e;
}

QVector<Nas::ExistingArray>
NasController::existingArrays(const QStringList &localMountPoints) const
{
    QVector<Nas::ExistingArray> out;

    // ① mdadm：内核对 /dev/mdN 与它的成员有完整记账，这是最可靠的一手来源。
    {
        QFile f("/proc/mdstat");
        if (f.open(QIODevice::ReadOnly | QIODevice::Text))
            out += Nas::parseMdstat(QString::fromUtf8(f.readAll()));
    }

    // ② mergerfs：挂载表里只剩 source 的 basename（实测 /vol1:/vol2 变成
    // "vol1:vol2"），原始路径只保留在 mergerfs 进程自己的 argv 里（它作为
    // FUSE 守护进程一直活着，ps 能看到完整 argv）。所以这里翻 /proc/<pid>/cmdline，
    // 不解析 ps 的输出 —— 不依赖外部命令，也不受列宽影响。
    {
        QDir proc("/proc");
        const QStringList pids = proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        QStringList seen;
        for (const QString &pid : pids) {
            bool ok = false;
            pid.toInt(&ok);
            if (!ok) continue;
            QFile f("/proc/" + pid + "/cmdline");
            if (!f.open(QIODevice::ReadOnly)) continue;
            const QByteArray raw = f.readAll();
            if (raw.isEmpty()) continue;
            QStringList argv;
            for (const QByteArray &a : raw.split('\0'))
                if (!a.isEmpty()) argv << QString::fromUtf8(a);
            QStringList sources;
            QString mountPoint;
            if (!Nas::mergerfsCmdlineSources(argv, &sources, &mountPoint)) continue;
            if (mountPoint.isEmpty() || seen.contains(mountPoint)) continue;
            seen << mountPoint;
            Nas::ExistingArray a;
            a.engine = Nas::Engine::MergerFs;
            a.name = mountPoint;
            a.members = sources;
            a.note = QString("mergerfs · %1").arg(mountPoint);
            out << a;
        }
    }

    // ③ 自研镜像：证据是 <挂载点>/<卷名>.nas-mirror 这个目录本身。nasrs --once
    // 成功后会在主网目录旁写 <卷名>.nas-mirror.meta.json，把主/副顺序、删不删多余、
    // 定不定时都记下来。先读元数据（认得出主/副，界面才能自动选分区、回读设置）；
    // 读不到的卷退回"按目录名归组"（只认得出哪些挂载点上有镜像）。
    {
        QMap<QString, Nas::ExistingArray> byVol;      // 卷名 → 已认出的镜像
        // 主副本可能整个就是合并卷的挂载点（/mnt/vault-6585），它的 sidecar
        // 在那个目录里；而它不是分区挂载点，不在 localMountPoints 里。
        // 合并卷已经在上面的 ② 段认出来了，把它们的挂载点一并纳入扫描。
        QStringList scanRoots = localMountPoints;
        for (const Nas::ExistingArray &a : out)
            if (a.engine == Nas::Engine::MergerFs && !a.name.isEmpty())
                scanRoots << a.name;
        for (const QString &root : scanRoots) {
            if (root.isEmpty()) continue;

            const QStringList metas = QDir(root).entryList(
                QStringList() << "*.nas-mirror.meta.json", QDir::Files);
            for (const QString &f : metas) {
                QFile mf(root + "/" + f);
                if (!mf.open(QIODevice::ReadOnly)) continue;
                QString vol, pm, sm; bool de = false, au = false;
                if (!Nas::parseMirrorMeta(mf.readAll(), &vol, &pm, &sm, &de, &au)) continue;
                if (vol.isEmpty()) continue;
                Nas::ExistingArray a;
                a.engine = Nas::Engine::MirrorRs;
                a.name = vol;
                a.primaryMount = pm;
                a.secondaryMount = sm;
                a.deleteExtras = de;
                a.autoSync = au;
                a.members = QStringList() << pm << sm;
                a.note = QString::fromUtf8("自研镜像「%1」（主 %2 / 副 %3）").arg(vol, pm, sm);
                byVol.insert(vol, a);
            }

            const QStringList dirs =
                QDir(root).entryList(QStringList() << "*.nas-mirror",
                                     QDir::Dirs | QDir::NoDotAndDotDot);
            for (const QString &dir : dirs) {
                const QString vol = dir.left(dir.size() - int(qstrlen(".nas-mirror")));
                if (vol.isEmpty()) continue;
                Nas::ExistingArray &a = byVol[vol];
                if (a.engine != Nas::Engine::MirrorRs) {   // 只有目录、没有元数据
                    a.engine = Nas::Engine::MirrorRs;
                    a.name = vol;
                    a.note = QString::fromUtf8("自研镜像「%1」").arg(vol);
                }
                if (!a.members.contains(root)) a.members << root;
            }
        }
        for (auto &a : byVol) out << a;
    }

    // 顺序固定下来，界面上的颜色才不会每次刷新都换一遍：
    // 先 mdadm、再 mergerfs、最后镜像，同类按名字排。
    std::sort(out.begin(), out.end(),
              [](const Nas::ExistingArray &a, const Nas::ExistingArray &b) {
                  if (a.engine != b.engine) return int(a.engine) < int(b.engine);
                  return a.name < b.name;
              });
    return out;
}

// ── mdadm 路线 ───────────────────────────────────────────────
// 注意 --assume-clean：不写全同步能省时间，但**前提是磁盘上确实是空的**。
// 若某分区原先有旧 md superblock 而没擦干净，用它建出来的阵列内容可能是错的。
// 这里选择不用它（宁可慢），避免"看起来建成了其实数据不对"。
QVector<NasController::Step>
NasController::planMdadmCreate(const Nas::Plan &plan, const QString &arrayName) const
{
    QVector<Step> steps;
    if (!safeVolumeName(arrayName)) return steps;

    QStringList devs;
    for (const Nas::Member &m : plan.members) {
        if (!safeDevicePath(m.device)) return steps;   // 有脏输入：整批拒绝
        devs << m.device;
    }
    if (devs.size() < 2) return steps;

    const QString dev = "/dev/md-" + arrayName;

    Step s;
    s.program = "pkexec";
    s.args = { "mdadm", "--create", dev,
               "--level=raid0",
               "--raid-devices=" + QString::number(devs.size()),
               "--chunk=" + QString::number(plan.stripeChunkKiB) + "K",
               "--run" };
    s.args += devs;
    s.describe = QString("创建 RAID0 %1（%2 个成员，条带 %3 KiB）"
                         "—— 会抹掉这些分区上的数据")
                   .arg(dev).arg(devs.size()).arg(plan.stripeChunkKiB);
    s.destructive = true;
    steps.append(s);

    // 故意**不**在这里写 /etc/mdadm/mdadm.conf。
    // 早先的版本放了 `mdadm --detail --scan --verbose` 并声称"追加到
    // mdadm.conf"，那是错的：--detail --scan 只把配置**打印到 stdout**，
    // 不落盘；要落盘得重定向追加，而 QProcess 没有 shell 就没法重定向。
    // 宁可少做一步，也不留一条"声称会做、实际什么都不做"的命令 ——
    // 那种命令最坏：用户以为已持久化，重启后阵列没自动组装。
    //
    // RAID0 重启后不自动组装反而是安全的：阵列不会带着半套成员悄悄上线。
    return steps;
}

// ── mergerfs 路线（RAID0 那格现在用它）────────────────────────
//
// 自研 RAID0 已经整条撤掉（nasrs 里的 serve/raid.rs/nbd.rs 一起删），原因写在
// README 里：导出层从来没有实现，`serve` 算完布局就退出码 3。mergerfs 是第三方
// 现成的东西，全程普通用户权限，不建大文件、不碰分区、不抹数据。
//
// 它**不是 RAID0**，这里不写一条"RAID0 挂载"的命令来骗人：一个文件整个落在一个
// 分区上，没有条带，也没有冗余。所以文案写 mergerfs，容量账是各分区空闲之和。
// 提权前缀：已经是 root 就不套 pkexec。
// 这一条不是优化，是"别让日志里出现一句谁也看不懂的话"：部署环境里 start.sh 就是
// 以 root 跑本程序的，而容器里没有 polkit 的会话总线 —— 实测 pkexec 在里面直接回
// "Refusing to render service to dead parents"（退出码 127）。root 只需要直接跑，
// 授权对话框是给非 root 的桌面会话用的，那才是 pkexec 存在的原因。
static QStringList privPrefix()
{
    return (geteuid() == 0) ? QStringList{} : QStringList{ QStringLiteral("pkexec") };
}

// SELinux 现在是不是 Enforcing：/sys/fs/selinux/enforce 里 "1" 是，"0" 是
// Permissive，文件不存在 = 没开。只认 Enforcing —— Permissive 下拦截只记
// 日志、不挡路，没必要去改系统策略。
static bool selinuxEnforcingNow()
{
    QFile f("/sys/fs/selinux/enforce");
    if (!f.open(QIODevice::ReadOnly)) return false;
    return f.readAll().trimmed() == "1";
}

// 这个路径是不是一个已经在用的 mergerfs 挂载点。
// 镜像允许"整个合并目录"当主副本（用户要的是 A+B 的合并内容同步到 C），
// 而那种路径不会是 <卷名>.nas-mirror 形状。只认 /proc/mounts 里真挂着的那一行，
// 不凭"目录看起来像" —— 这条判据放在这里还负责挡"把随便一个目录当主副本"。
static bool isMergerfsMountPoint(const QString &path)
{
    QFile f("/proc/mounts");
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QString clean = QDir::cleanPath(path);
    for (const QByteArray &line : f.readAll().split('\n')) {
        const QList<QByteArray> parts = line.simplified().split(' ');
        if (parts.size() < 3) continue;
        if (parts.at(2) != "fuse.mergerfs") continue;
        QString mp = QString::fromUtf8(parts.at(1));
        mp.replace("\\040", " ");   // /proc/mounts 把空格转义成 \040
        if (QDir::cleanPath(mp) == clean) return true;
    }
    return false;
}

QVector<NasController::Step>
NasController::planMergerfsCreate(const Nas::Plan &plan, const QString &mountPoint) const
{
    QVector<Step> steps;
    if (plan.engine != Nas::Engine::MergerFs) return steps;
    if (!safeVolumeName(plan.volumeName)) return steps;
    if (plan.members.size() < Nas::kMergerMinMembers) return steps;
    // 挂载点会进 argv，也会进 systemd 单元名 —— 这里放宽一个字符就是开注入口
    if (!Nas::validateMountPoint(mountPoint).isEmpty()) return steps;

    QStringList srcs;
    for (const Nas::Member &m : plan.members) {
        if (!Nas::validateMergerSource(m.filePath).isEmpty()) return steps;
        srcs << m.filePath;
    }
    if (!Nas::mergerSourcesConflict(srcs).isEmpty()) return steps;

    // ① 只建目录，不挂任何东西：可撤销，也不遮任何内容。
    // 用 install -d 而不是 mkdir：一并把权限定下来，且目录已存在时不报错
    // （重复创建是正常操作）。
    const QStringList pre = privPrefix();
    Step mkd;
    mkd.program = pre.isEmpty() ? QStringLiteral("install") : QStringLiteral("pkexec");
    // pkexec 的写法是 `pkexec <程序> <参数…>`，直接跑的写法是 `<程序> <参数…>` ——
    // 两种都把程序名放在 program 里，所以只有 pkexec 才需要把目标程序再当一次参数。
    // 早先这里无条件把 "install" 塞进 args：root 下变成 `install install -d …`，
    // 把 install 自己的子命令位置占了，创建挂载目录直接失败。
    QStringList mkArgs = pre;
    if (!pre.isEmpty()) mkArgs << "install";
    mkArgs << "-d" << "-m" << "0755" << mountPoint;
    mkd.args = mkArgs;
    mkd.describe = QString("创建挂载目录 %1（mergerfs 的挂载点）").arg(mountPoint);
    mkd.destructive = false;
    steps.append(mkd);

    return steps;
}

QVector<NasController::Step>
NasController::planMergerfsMount(const Nas::Plan &plan, const QString &mountPoint) const
{
    QVector<Step> steps;
    const auto pre = planMergerfsCreate(plan, mountPoint);
    if (pre.isEmpty()) return steps;   // 同一套校验，不各写一遍

    const QString bin = mergerfsBinaryPath();
    if (bin.isEmpty()) return steps;

    QStringList srcs;
    for (const Nas::Member &m : plan.members) srcs << m.filePath;

    const QStringList priv = privPrefix();

    // POSIX 单引号转义：'…' 里的 ' 换成 '\''，其余照原样。挂载点与 source 都过了
    // validateMountPoint / validateMergerSource，这里只为把 token 原封不动喂给 shell。
    auto shq = [](const QString &t) {
        QString q = t;
        q.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
        return QLatin1Char('\'') + q + QLatin1Char('\'');
    };

    // 建目录 + 挂载合成**一条** root 命令，经一次 pkexec：只弹一个授权对话框。
    // 分两条时 lxpolkit 这类最小 agent 不复用 polkit 的 5 分钟授权时间戳，第二次
    // pkexec 会再弹一次 —— 用户看到"同时两个框"。合成一条就把两次授权压成一次。
    // 参数列表里 mergerfsArgs 已逐个转义，join 前先把每个 token 单引号包起来。
    QStringList merged;
    for (const QString &a : Nas::mergerfsArgs(srcs, mountPoint, plan.mergerPolicy))
        merged << shq(a);

    const QString scriptSafe = QStringLiteral("install -d -m 0755 %1 && %2 %3")
                                   .arg(shq(mountPoint), shq(bin), merged.join(QStringLiteral(" ")));

    Step mt;
    mt.program = priv.isEmpty() ? QStringLiteral("bash") : QStringLiteral("pkexec");
    QStringList mtArgs = priv;
    if (!priv.isEmpty()) mtArgs << QStringLiteral("bash");
    mtArgs << QStringLiteral("-c") << scriptSafe;
    mt.args = mtArgs;
    mt.describe = QString("mergerfs：把 %1 个分区并成 %2（策略 %3，可用 = 各分区空闲之和）")
                      .arg(int(srcs.size())).arg(mountPoint).arg(Nas::mergerPolicyLabel(plan.mergerPolicy));
    // 不标 destructive：挂载可撤销（卸载即恢复），目录原有内容只是暂时被盖住。
    // 破坏性标记会触发「手输卷名二次核对」这道闸，对 mergerfs 这种可撤销操作
    // 是把人问懵的多余一步，所以这里只留「看命令 + Yes/No」这一道确认。
    mt.destructive = false;
    steps.append(mt);

    return steps;
}

// ── iSCSI 导出（两条路线共用）───────────────────────────────
// 用 targetcli 而不是手写 configfs：configfs 的目录名和属性名写错会留下
// 删不掉的残核，targetcli 失败则是可撤销的。参数未查证前不猜。
// ── iSCSI 导出（两条路线共用）───────────────────────────────
//
// 为什么用 targetcli 而不是直接写 configfs（虽然直接写更快、错误码更精确）：
//   直接操作 configfs 的**创建顺序错了会留下难以清除的内核残留**，
//   而 targetcli 失败是可撤销的。本机无法实机验证（非 root，加载不了模块），
//   在没有端到端验证之前选可撤销的那条路。
//
// 已在本机从 Ubuntu 的 rtslib_fb 源码核对的事实：
//   · 整个 rtslib_fb 只有一处 os.mkdir，auth/ 只作为 feature 字符串出现，
//     从不被创建 → tpgt_N 的子目录由内核自动生成，
//     因此**拆除时不要单独 rmdir auth**（会失败）。
//   · LUN 是符号链接：os.symlink(tpg_lun.path, "<目录>/<alias>")
//   · BlockStorageObject 写的是 udev_path=<dev> 与 readonly=<0|1>
//   · FileIO 的 size 只在"不是块设备"时才必需
QVector<NasController::Step>
NasController::planIscsiExport(const QString &backingPath, const QString &iqn,
                               const QString &portalIp, bool allowAnon) const
{
    QVector<Step> steps;
    if (!safeDevicePath(backingPath)) return steps;
    // IQN 必须全小写且形如 iqn.YYYY-MM.domain:suffix —— configfs 对
    // 大小写和非法字符直接回 EINVAL，最难查的就是这种"没反应"的错误。
    static const QRegularExpression iqnRe(
        "^iqn\\.[0-9]{4}-[0-9]{2}\\.[a-z0-9._-]+(:[a-z0-9._-]+)?$");
    if (!iqnRe.match(iqn).hasMatch()) return steps;

    // backstore 名从设备名推导，不用哈希：哈希名（形如 sb_3f2a1c）在
    // /backstores/block/ 下根本看不出对应哪块盘，清理时极易删错或漏删。
    // 只留字母数字，"/" 转 "-"，最长 32 字符（configfs 名字长度有限）。
    QString baName = backingPath;
    baName.remove("/dev/");
    baName.replace('/', '-');
    baName.replace(QRegularExpression("[^A-Za-z0-9-]"), "-");
    baName = "nas_" + baName.left(28);

    // 1) 模块：导出块设备要 IBLOCK，不是名字更像的 target_core_file
    const char *mods[] = { "target_core_mod", "target_core_iblock", "iscsi_target_mod" };
    const char *whys[] = { "LIO 核心",
                           "IBLOCK 插件（/backstores/block，导出块设备用）",
                           "iSCSI 目标插件" };
    for (int i = 0; i < 3; ++i) {
        Step m;
        m.program = "pkexec";
        m.args = { "modprobe", mods[i] };
        m.describe = QString("加载 %1 —— %2").arg(mods[i], whys[i]);
        m.destructive = false;
        steps.append(m);
    }

    // 2) 持久化模块加载：否则重启后 targetctl restore 会因为
    //    插件不在而失败，而失败发生在开机早期，界面上看不到。
    Step modconf;
    modconf.program = "pkexec";
    modconf.args = { "tee", "/etc/modules-load.d/server-toolbox-iscsi.conf" };
    // 内容通过 describe 说明，实际由调用方以 heredoc 方式提供；
    // 这里不用 shell 重定向（拼字符串 = 注入口），改由 tee 读 stdin。
    // 早先这里**没有** stdinLines：`pkexec tee <path>` 读的是应用的 stdin，
    // 而 QProcess 只在 stdinLines 非空时才关闭写端 —— tee 就一直等输入，
    // 界面卡在这一步。现在把内容写明白（三行模块名），heredoc 交付后关闭。
    modconf.stdinLines = { "target_core_mod", "target_core_iblock", "iscsi_target_mod" };
    modconf.describe = "写入 /etc/modules-load.d/server-toolbox-iscsi.conf"
                       "（内容：target_core_mod / target_core_iblock / iscsi_target_mod）";
    modconf.destructive = false;
    steps.append(modconf);

    // 3) targetcli 一次性建好。auto_save_on_exit 显式关掉：
    //    它默认 true，退出时隐式 saveconfig —— 会把配置（含 CHAP 明文）
    //    落盘到 /etc/rtslib-fb-target/saveconfig.json，而我们没要求保存。
    QStringList cmds;
    cmds << QString("backstores/block create name=%1 dev=%2").arg(baName, backingPath);
    cmds << QString("iscsi/ create %1").arg(iqn);
    cmds << QString("cd /iscsi/%1/tpg1").arg(iqn);
    cmds << QString("luns/ create /backstores/block/%1").arg(baName);
    // portal：不写就是 0.0.0.0:3260
    if (!portalIp.isEmpty())
        cmds << QString("portals/ create %1").arg(portalIp);

    if (allowAnon) {
        // LIO 的 "Demo Mode"：ACL 关闭，任意 initiator 可读写。
        // 这三个属性必须一起设，只设 generate_node_acls 是不够的。
        cmds << "set attribute generate_node_acls=1";
        cmds << "set attribute cache_dynamic_acls=1";
        cmds << "set attribute demo_mode_write_protect=0";
        cmds << "set parameter AuthMethod=None";
    } else {
        // 不放行匿名，但也不在这里凭空造 ACL —— 没有 ACL 的 target
        // 谁也连不上，这是**正确**的状态，页面上要提示用户先登记 IQN。
        cmds << "set attribute generate_node_acls=0";
        cmds << "set attribute demo_mode_write_protect=1";
    }
    // 不 saveconfig：见上。重启后由 target.service 恢复的前提是
    // 用户显式保存过，页面另有"保存配置"入口。
    Step tc;
    tc.program = "pkexec";
    tc.args = QStringList() << "targetcli" << "auto_save_on_exit=false";
    // 命令经 stdin 传入而非拼进 shell：见 run() 里对 stdin 的处理
    tc.args << "-";
    tc.describe = QString("用 targetcli 导出 %1 为 %2%3")
                      .arg(backingPath, iqn,
                           portalIp.isEmpty() ? "（监听 0.0.0.0，全网可连）"
                                              : QString("，监听 %1").arg(portalIp));
    tc.destructive = false;
    tc.stdinLines = cmds;      // 见 Step 的新字段
    steps.append(tc);

    // 5 条命令一次授权（见 bundlePrivSteps 的实测说明：逐条 pkexec = 逐次密码框）
    return bundlePrivRuns(steps, QString("导出 iSCSI %1").arg(iqn));
}

QVector<NasController::Step>
NasController::planIscsiTeardown(const QString &iqn, const QString &backingPath) const
{
    QVector<Step> steps;
    static const QRegularExpression iqnRe(
        "^iqn\\.[0-9]{4}-[0-9]{2}\\.[a-z0-9._-]+(:[a-z0-9._-]+)?$");
    if (!iqnRe.match(iqn).hasMatch()) return steps;

    QString baName = backingPath;
    baName.remove("/dev/");
    baName.replace('/', '-');
    baName.replace(QRegularExpression("[^A-Za-z0-9-]"), "-");
    baName = "nas_" + baName.left(28);

    // 撤销比创建更危险：顺序错就留下 orphan backstore —— targetcli 的
    // ls 里看不见、内核里还在占着设备。targetcli 的 delete 自己处理顺序，
    // 所以这里同样交给它，而不是自己 rmdir。
    QStringList cmds;
    cmds << QString("/iscsi delete %1").arg(iqn);
    cmds << QString("/backstores/block delete %1").arg(baName);
    Step tc;
    tc.program = "pkexec";
    tc.args = QStringList() << "targetcli" << "auto_save_on_exit=false" << "-";
    tc.describe = QString("撤销 %1 的导出（先删 target 再删 backstore）").arg(iqn);
    tc.destructive = false;
    tc.stdinLines = cmds;
    steps.append(tc);

    // 若 backing 是 loop 设备，必须在 backstore 删掉**之后**才能 detach，
    // 否则 EBUSY。顺序由 steps 保证。
    if (backingPath.startsWith("/dev/loop")) {
        Step l;
        l.program = "pkexec";
        l.args = { "losetup", "-d", backingPath };
        l.describe = QString("释放回环设备 %1").arg(backingPath);
        l.destructive = false;
        steps.append(l);
    }
    // 一次授权。set -e 保证 targetcli 失败时不会跑到 losetup（EBUSY 那条路径
    // 原本靠 steps 的顺序挡，现在靠脚本内的顺序挡，语义一样）。
    return bundlePrivRuns(steps, QString("撤销 iSCSI 导出 %1").arg(iqn));
}

// SMB 片段文件：/etc/samba/smb.d/<name>.conf
// 片段靠索引文件被 Samba 读到（见 Nas::smbIncludePresent 上方的实测结论：
// include 不认通配符、也不认目录）。撤销只删这一个文件，主配置的 include
// 行指向的是索引，不是它，所以片段之间互不干扰。
static QString smbConfPath(const QString &shareName)
{
    QString n = shareName;
    n.replace(QRegularExpression("[^A-Za-z0-9._-]"), "_");
    if (n.isEmpty()) n = "share";
    // 索引不在片段目录里，这里的名字不会撞上它（见 smbIndexPath 的注释）。
    return smbFragmentDir() + "/" + n + ".conf";
}

// POSIX 单引号转义（同 planMergerfsMount 里的写法）：把要进脚本的 token 原样包起来。
static QString shq(const QString &t)
{
    QString q = t;
    q.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + q + QLatin1Char('\'');
}

// 把一批 root 命令合成**一次**提权脚本。
//
// 起因是真机上的现象：点② 之后密码框一个接一个，输对了也继续问。polkit 的授权是
// 按 **每次 pkexec 调用** 要一次，本机
// /usr/share/polkit-1/actions/org.freedesktop.policykit.policy 里
// org.freedesktop.policykit.exec 是 auth_admin，全文件 auth_admin_keep 计数为 0
// （实测 grep），也就是说没有"授权时间戳"可复用 —— 7 条 pkexec 就是 7 个密码框。
// 本机的授权 agent 是 polkit 系最小的那一类，不复用时间戳（mergerfs 挂载那条链
// 早就为此把建目录+挂载合成了一条，见 planMergerfsMount 的注释）。
//
// 合成一条 `pkexec bash -c <脚本>`，脚本里 set -e：任一条失败就停，不会把半套
// 配置 reload 上线。子命令逐条留在 Step::subs 里给确认框摊开，用户看到的条数与
// 真执行的条数一致。
QVector<NasController::Step>
NasController::bundlePrivSteps(const QVector<Step> &steps, const QString &describe) const
{
    if (steps.isEmpty()) return {};

    // heredoc 的分隔符。配置内容由程序生成，真要在正文里出现这个串，heredoc
    // 就在那一行被截断 —— 宁可整条链不生成，也不要写出一份被腰斩的 smb.conf。
    static const QString kDelim = QStringLiteral("SERVER-TOOLBOX-EOF");

    QString script = QStringLiteral("set -e\n");
    QVector<Step::Sub> subs;
    for (const Step &s : steps) {
        // 脚本已经以 root 跑，pkexec 前缀在这里要去掉
        const QString progName = (s.program == QLatin1String("pkexec"))
                                     ? s.args.value(0) : s.program;
        const QStringList rest = (s.program == QLatin1String("pkexec"))
                                     ? s.args.mid(1) : s.args;
        if (progName.isEmpty()) return {};   // pkexec 后没有命令：不生成半条脚本
        const QString progPath = resolvedProgram(progName);

        QStringList toks;
        for (const QString &a : rest) toks << shq(a);
        QString line = shq(progPath);
        if (!rest.isEmpty()) line += QStringLiteral(" ") + toks.join(QStringLiteral(" "));

        if (!s.stdinLines.isEmpty()) {
            const QString body = s.stdinLines.join(QLatin1Char('\n'));
            if (body.contains(kDelim)) return {};
            // 引号包住的 delimiter 不做变量展开：正文里的 $ 与 ` 原样进文件。
            // tee 把 stdin 回显到 stdout，丢掉 —— 整条脚本的输出要留在日志里能读。
            // 非 tee 的（targetcli 一类）保留 stdout：它回显"建了什么"，那是
            // 出问题时唯一能看到的东西，丢了就只剩退出码。
            if (QFileInfo(progPath).baseName() == QLatin1String("tee"))
                line += QStringLiteral(" > /dev/null");
            line += QStringLiteral(" <<'") + kDelim + QLatin1Char('\'');
            // 只读类命令（optional）：失败不许中断整条链。`|| true` 写在命令行的
            // 末尾、heredoc 正文之前，bash 认这里是同一条命令的结尾。
            if (s.optional) line += QStringLiteral(" || true");
            script += line + QLatin1Char('\n') + body + QLatin1Char('\n') + kDelim + QLatin1Char('\n');
        } else {
            if (s.optional) line += QStringLiteral(" || true");
            script += line + QLatin1Char('\n');
        }

        Step::Sub sub;
        sub.describe = s.describe;
        sub.command = progName + QStringLiteral(" ") + rest.join(QStringLiteral(" "));
        if (!s.stdinLines.isEmpty())
            sub.command += QString("  ←正文由程序写入");
        subs.append(sub);
    }

    const auto priv = privPrefix();
    Step out;
    out.program = priv.isEmpty() ? QStringLiteral("bash") : QStringLiteral("pkexec");
    out.args = priv;
    if (!priv.isEmpty()) out.args << QStringLiteral("bash");
    out.args << QStringLiteral("-c") << script;
    out.describe = describe;
    out.subs = subs;
    // 子命令里有任何一条破坏性，整条链就按破坏性走强确认（闸在页面那边，
    // 手输核对的名字由调用方提前摆进 m_pendingConfirmName）
    for (const Step &s : steps)
        if (s.destructive) out.destructive = true;
    return { out };
}

// 整条计划：连续的需要 root 的步并成**一次**提权，其余步原样留在序列里。
// "连续"这条要紧：镜像创建是 2 条 install（要 root）+ 1 条 nasrs（普通用户跑，
// 目录才归当前用户）。把 nasrs 塞进 root 脚本，它建出来的 sidecar 全变 root
// 所有，后续同步就写不进去 —— 那正是 install 里带 -o/-g 的原因。
QVector<NasController::Step>
NasController::bundlePrivRuns(const QVector<Step> &steps, const QString &title) const
{
    QVector<Step> out;
    QVector<Step> run;
    auto flush = [&]() {
        if (run.isEmpty()) return;
        const auto b = bundlePrivSteps(run, QString("%1（%2 条命令，一次提权）")
                                          .arg(title).arg(run.size()));
        if (b.isEmpty()) { out.clear(); return; }   // 生成失败：整批作废，不留半条链
        out += b;
        run.clear();
    };
    for (const Step &s : steps) {
        if (s.program == QLatin1String("pkexec") || s.needsRoot) {
            run.append(s);
        } else {
            flush();
            out.append(s);
        }
    }
    flush();
    return out;
}

QVector<NasController::Step>
NasController::planSmbExport(const QString &shareName,
                             const QString &shareSection) const
{
    QVector<Step> steps;
    // 共享名与配置内容都必须先过模型层校验，这里再兜一道底
    if (!Nas::validateShareName(shareName).isEmpty()) return steps;
    if (shareSection.trimmed().isEmpty()) return steps;
    // 内容必须真含一个 path= 行，且该路径本身合法。这里从 [name] 段里
    // 抠出 path 值再交给模型层校验，防止调用方绕过 makeShareSection 拼串。
    QString sharePath;
    {
        for (const QString &line : shareSection.split('\n')) {
            const QString t = line.trimmed();
            if (t.startsWith("path =")) { sharePath = t.section('=', 1).trimmed(); break; }
        }
        if (sharePath.isEmpty()) return steps;
        if (!Nas::validateSharePath(sharePath).isEmpty()) return steps;
    }

    const QString confPath = smbConfPath(shareName);

    // 1) 建目录（drop-in 目录可能不存在）。非破坏。
    Step mkdir;
    mkdir.program = "pkexec";
    mkdir.args = { "install", "-d", "-m", "0755", smbFragmentDir() };
    mkdir.describe = QString("创建 SMB 片段目录 %1").arg(smbFragmentDir());
    mkdir.destructive = false;
    steps.append(mkdir);

    // 2) 写片段：用 tee 覆盖该 <name>.conf。只覆盖同名片段，不动主配置。
    //    对同名共享是"覆盖"——这就是重复导出的语义，UI 会提示。
    Step write;
    write.program = "pkexec";
    write.args = { "tee", confPath };
    write.describe = QString("写入共享配置 %1（共享名 %2）").arg(confPath, shareName);
    write.stdinLines = { shareSection.trimmed() };   // 经 stdin 传入，不进 argv
    write.destructive = false;   // 覆盖的是我们自己的片段文件，非用户数据
    steps.append(write);

    // 3) 重写索引。Samba 的 include 不认通配符（实测），所以"目录里有什么"
    //    必须由索引逐条列出来。索引是程序全权拥有的文件：整份重写，不追加。
    //    新片段还没落盘，列表里没有它，得手动排进去（sort 后位置固定，
    //    确认框里看到的条数与真写下去的条数一致）。
    QStringList frags = smbExistingFragments();
    if (!frags.contains(confPath)) frags << confPath;
    frags.sort();
    bool idxOk = true;
    const QString index = Nas::smbIndexContent(frags, &idxOk);
    if (!idxOk) return {};   // 有片段名不合规矩：不生成半条链
    Step widx;
    widx.program = "pkexec";
    widx.args = { "tee", smbIndexPath() };
    widx.describe = QString("重写片段索引 %1（%2 条 include，含本次的 %3）")
                        .arg(smbIndexPath()).arg(frags.size()).arg(confPath);
    widx.stdinLines = { index.trimmed() };   // 经 stdin 传入，不进 argv
    widx.destructive = false;   // 覆盖的是程序自己的索引
    steps.append(widx);

    // 4) 主配置缺 include 时补上。这一行缺着，上面三步等于写了一堆没人读的文件。
    //    计划里带备份：主配置是整机共享的唯一入口，改坏了是全部共享一起停。
    //    整份重写（读到的原文 + 一行 include），不是 sed 就地改：sed 改 ini
    //    要看上下文，程序不猜；重写的输入是刚读到的那一份，逐条确认摊开。
    const QString mainText = readSmbMainConf();
    if (!Nas::smbIncludePresent(mainText, smbIndexPath())) {
        if (mainText.isEmpty()) return {};   // 读不到主配置：不猜内容，不追加
        Step bak;
        bak.program = "pkexec";
        bak.args = { "cp", "-a", smbMainConf(), smbMainConf() + ".server-toolbox.bak" };
        bak.describe = QString("备份主配置到 %1.server-toolbox.bak").arg(smbMainConf());
        bak.destructive = false;   // 只写一个备份文件，原文件不动
        steps.append(bak);

        Step mod;
        mod.program = "pkexec";
        mod.args = { "tee", smbMainConf() };
        mod.describe = QString("把 include = %1 加进主 smb.conf 的 [global] 段"
                               "（其余内容照原样重写）").arg(smbIndexPath());
        mod.stdinLines = { Nas::insertSmbInclude(mainText, smbIndexPath()).trimmed() };
        // 这一条改的是**别人的**配置（这台机器上所有共享都归它管），标破坏性：
        // 界面会为它弹强确认，并要手输共享名核对（见 NasPage::exportSmb）。
        mod.destructive = true;
        steps.append(mod);
    }

    // 5) testparm 离线校验：内容不合法就别 reload，免得把整个 Samba 配崩。
    //    顺序要紧：include 行加好了、索引也重写了，这里才测得到新片段。
    Step check;
    check.program = "pkexec";
    check.args = { "testparm", "-s", smbMainConf() };
    check.describe = "testparm 校验 smb.conf（片段有语法错误会在这里暴露）";
    check.destructive = false;
    steps.append(check);

    // 5.5) SELinux：Enforcing 时 smbd 除了文件权限还要过标签检查。本机实测：
    //      /mnt/vol1 是 unlabeled_t、mergerfs 的挂载点是 fusefs_t —— 客户端
    //      认证能过，一进共享就"没有权限"（而 cody 自己在桌面上访问是好的，
    //      很容易误判成 Samba 配错了）。分两种情形修：
    //      · FUSE（mergerfs）挂载点：打不了 samba_share_t 标签，SELinux 专设了
    //        samba_share_fusefs 布尔值，打开它；
    //      · 普通分区：给这个路径登记 fcontext 并 restorecon（标签持久、只放行
    //        这一条路径，比"全局允许 Samba 导出任意文件"窄得多）。
    //      工具缺失时退回 samba_export_all_rw。整步 optional：修不了也不许
    //      把导出拖垮（导出本身还是对的）。
    if (selinuxEnforcingNow()) {
        const QString statB = resolvedProgram("stat");
        const QString grepB = resolvedProgram("grep");
        const QString setse = resolvedProgram("setsebool");
        const QString seman = resolvedProgram("semanage");
        const QString restc = resolvedProgram("restorecon");
        QString script = QStringLiteral("p=%1\n"
            "if %2 -f -c %T \"$p\" 2>/dev/null | %3 -q fuse; then\n"
            "  %4 -P samba_share_fusefs on >/dev/null 2>&1 || true\n"
            "elif [ -x %5 ] && [ -x %6 ]; then\n"
            "  %5 fcontext -a -t samba_share_t \"$p(/.*)?\" >/dev/null 2>&1 \\\n"
            "    || %5 fcontext -m -t samba_share_t \"$p(/.*)?\" >/dev/null 2>&1 || true\n"
            "  %6 -RF \"$p\" >/dev/null 2>&1 || true\n"
            "else\n"
            "  %4 -P samba_export_all_rw on >/dev/null 2>&1 || true\n"
            "fi\n")
            .arg(shq(sharePath), shq(statB), shq(grepB), shq(setse), shq(seman), shq(restc));
        Step sel;
        sel.program = "sh";
        sel.args = { "-c", script };
        sel.describe = QString("让 Samba 能读 %1（SELinux 默认只放行带 samba_share_t 标签的路径）")
                           .arg(sharePath);
        sel.needsRoot = true;   // 并进 ② 的那一次提权
        sel.optional = true;
        steps.append(sel);
    }

    // 6) 让 Samba 重载（不 restart，避免中断已有连接）。单元名按本机实测定，
    //    Debian/Ubuntu/Arch 是 smbd，RHEL/Fedora/openEuler/SUSE 是 smb。
    const QString unit = smbUnit();
    // 整条链合成**一次**提权：逐条 pkexec 在这台机器上就是 7 个密码框（见
    // bundlePrivSteps 的实测说明）。子命令逐条留在 subs 里给确认框摊开。
    const QString bundleTitle = QString("导出 SMB 共享 %1").arg(shareName);
    if (unit.isEmpty()) return bundlePrivRuns(steps, bundleTitle);   // 没有单元文件就别生成一条注定失败的命令
    Step reload;
    reload.program = "systemctl";
    reload.args = { "reload-or-restart", unit };
    reload.describe = QString("重载 %1.service 使新共享生效").arg(unit);
    reload.destructive = false;
    reload.needsRoot = true;   // 非 root 的 systemctl 会回"Interactive authentication required"（沙盒实测）
    steps.append(reload);

    // 7) 查映射用户在 Samba 的本地密码库里有没有账号。
    //    「导出了却连不上」最常就是这个原因：系统里有 cody，Samba 的密码库是
    //    另一套（tdbsam），smbpasswd -a 之前 pdbedit 查不到，登录直接回
    //    NT_STATUS_LOGON_FAILURE —— 用户看到的只是"密码错误"。只读、并进同一次
    //    提权（不额外弹框），失败也不许中断（optional）。页面拿这段输出把红字
    //    换成一句实话，见 NasPage::onAllFinished 的 SmbExport 分支。
    {
        // valid users 才是认证名单；页面写的就是单个用户名。
        // %S、@group、多用户列表这一类不猜（正则不过就跳过检查）。
        QString shareUser;
        for (const QString &line : shareSection.split('\n')) {
            const QString t = line.trimmed();
            if (t.startsWith("valid users =")) { shareUser = t.section('=', 1).trimmed(); break; }
        }
        static const QRegularExpression userRe("^[A-Za-z_][A-Za-z0-9_.-]{0,31}$");
        if (userRe.match(shareUser).hasMatch()) {
            Step who;
            who.program = "pkexec";
            who.args = { "pdbedit", "-L" };
            who.describe = QString("查映射用户 %1 在 Samba 本地密码库里有没有账号（只读，不影响导出）")
                               .arg(shareUser);
            who.optional = true;
            steps.append(who);
        }
    }

    return bundlePrivRuns(steps, bundleTitle);
}

QVector<NasController::Step>
NasController::planSmbRemove(const QString &shareName) const
{
    QVector<Step> steps;
    if (!Nas::validateShareName(shareName).isEmpty()) return steps;
    const QString confPath = smbConfPath(shareName);

    // 删片段前先看它在不在（不存在就别 rm，避免误导性的报错）
    Step del;
    del.program = "pkexec";
    del.args = { "rm", "-f", confPath };
    del.describe = QString("删除共享配置片段 %1（撤销共享 %2）").arg(confPath, shareName);
    del.destructive = true;   // 删除配置文件，虽可恢复，仍标记为破坏性以走强确认
    steps.append(del);

    // 索引里那条 include 得跟着删。Samba 对指向不存在文件的 include 是
    // 静默忽略（实测 testparm 退出码 0、只把这一行留在段里），所以留着不会
    // 报错，但那是"配置里写着读不到的东西"——下次导出的索引由列表生成，
    // 列表里没有它，这行就再也不会出现。这里当场重写，不留悬空引用。
    QStringList frags = smbExistingFragments();
    frags.removeAll(confPath);
    frags.sort();
    bool idxOk = true;
    const QString index = Nas::smbIndexContent(frags, &idxOk);
    if (!idxOk) return {};   // 列表里有名字不合规矩：不生成半条链
    // 空索引是**正常结果**（撤销最后一个共享）。探针实测：把"正文为空"当失败
    // 判据时，撤销最后一个共享生成 0 步，点了撤销什么也不做，共享留在局域网里。
    Step widx;
    widx.program = "pkexec";
    widx.args = { "tee", smbIndexPath() };
    widx.describe = frags.isEmpty()
        ? QString("清空片段索引 %1（目录里已无共享）").arg(smbIndexPath())
        : QString("重写片段索引 %1（%2 条 include）").arg(smbIndexPath()).arg(frags.size());
    widx.stdinLines = { index.trimmed() };
    widx.destructive = false;
    steps.append(widx);

    const QString unit = smbUnit();
    const QString bundleTitle = QString("撤销 SMB 共享 %1").arg(shareName);
    if (unit.isEmpty()) return bundlePrivRuns(steps, bundleTitle);
    Step reload;
    reload.program = "systemctl";
    reload.args = { "reload-or-restart", unit };
    reload.describe = QString("重载 %1.service 移除共享").arg(unit);
    reload.destructive = false;
    reload.needsRoot = true;   // 同上：非 root 的 systemctl 注定失败
    steps.append(reload);

    return bundlePrivRuns(steps, bundleTitle);
}

QVector<NasController::Step>
NasController::planSambaPassword(const QString &user, const QString &password) const
{
    // 用户名会进 argv（root 脚本里的参数）→ 只放行 Linux 用户名的字符集。
    static const QRegularExpression userRe("^[A-Za-z_][A-Za-z0-9_.-]{0,31}$");
    if (!userRe.match(user).hasMatch()) return {};
    // smbpasswd 不接受空密码（会把它当成"没输入"），这里先拒，别到 pkexec
    // 授权之后才失败 —— 那时用户已经输过 root 密码了。
    if (password.isEmpty()) return {};
    // 换行会把 stdin 的两行协议打乱（第二行被当成密码重敲），拒绝而不是截断。
    if (password.contains(QLatin1Char('\n')) || password.contains(QLatin1Char('\r')))
        return {};

    Step s;
    s.program = "pkexec";
    s.args = { "smbpasswd", "-s", "-a", user };
    s.describe = QString("给 %1 设 Samba 密码（局域网连接共享时输入它）").arg(user);
    s.destructive = false;   // 改的是 Samba 密码库里的一个账号，不碰文件
    s.stdinLines = { password, password };   // 只走 stdin，不进 argv / 日志
    QVector<Step> steps{ s };

    // 立刻用同一个密码在本机登录一次：设没设上、Samba 认不认，当场见分晓。
    // 「设了密码但客户端说密码错误」最难查的就是这一步没人验 —— 现在验了，
    // 失败时的输出是 smbclient 的原话（NT_STATUS_LOGON_FAILURE 之类），
    // 比客户端一句"密码错误"有用得多。
    //
    // 密码同样不进 argv：这条 sh 脚本从 stdin 收凭据、自己写进 0600 的临时
    // 文件（smbclient 的 -A 会读它），用完删掉。临时文件用 mktemp 建，
    // 不抢固定名字 —— /tmp 里放着一份固定名字的凭据文件是白送人。
    const QString smbclient = resolvedProgram("smbclient");
    if (smbclient.isEmpty()) return steps;   // 没装 smbclient：只设密码，不验
    const QString script = QStringLiteral(
        "umask 077\n"
        "f=$(mktemp /tmp/stbox-smb-auth.XXXXXX) || exit 1\n"
        "cat > \"$f\" || { rm -f \"$f\"; exit 1; }\n"
        "\"%1\" -L 127.0.0.1 -A \"$f\" -m SMB3\n"
        "rc=$?\n"
        "rm -f \"$f\"\n"
        "exit $rc\n").arg(smbclient);
    Step v;
    v.program = "sh";
    v.args = { "-c", script };
    v.describe = QString("用刚设的密码在本机登录一次，确认 Samba 接受它");
    v.destructive = false;
    v.stdinLines = { QStringLiteral("username = %1\npassword = %2").arg(user, password) };
    steps.append(v);

    return steps;
}

QVector<NasController::Step> NasController::planStop(const QString &deviceOrVolume) const
{
    QVector<Step> steps;
    if (!safeDevicePath(deviceOrVolume)) return steps;
    Step s;
    s.program = "pkexec";
    s.args = { "mdadm", "--stop", deviceOrVolume };
    s.describe = QString("停止阵列 %1（未卸载的文件系统会先失败，这是对的）")
                    .arg(deviceOrVolume);
    s.destructive = false;
    steps.append(s);
    return steps;
}

// ── 执行 ────────────────────────────────────────────────────
void NasController::run(const QVector<Step> &steps)
{
    if (m_queueRunning) return;      // 一次只跑一批
    m_queue = steps;
    m_queueIndex = 0;
    m_cancelRequested = false;
    m_queueRunning = true;

    // 逐条把"将要执行什么"写进日志模块。破坏性操作（建阵列、含删除的同步）
    // 在 confirmSteps 确认闸之后才到这里，所以日志记的是真执行的命令，不是"计划过"。
    QStringList cmds;
    for (const Step &s : steps)
        cmds << (s.program + " " + s.args.join(" "));
    Logger::log("NAS", QString("开始执行 %1 条命令：%2")
                   .arg(steps.size()).arg(cmds.join(" ; ")));

    pumpQueue();
}

void NasController::cancel()
{
    m_cancelRequested = true;
    if (m_process && m_process->state() != QProcess::NotRunning)
        m_process->terminate();
}

void NasController::pumpQueue()
{
    if (m_cancelRequested || m_queueIndex >= m_queue.size()) {
        const bool ok = !m_cancelRequested && m_queueIndex >= m_queue.size();
        m_queueRunning = false;
        emit allFinished(ok);
        return;
    }

    const Step s = m_queue.at(m_queueIndex);
    emit stepStarted(m_queueIndex, s.describe);

    if (m_process) { m_process->deleteLater(); m_process = nullptr; }
    m_process = new QProcess(this);
    m_process->setProcessChannelMode(QProcess::MergedChannels);

    connect(m_process, &QProcess::finished, this, [this, s](int code) {
        const QString out = QString::fromUtf8(m_process->readAll());
        const bool ok = (code == 0);
        // 每一步的结果进日志模块：出问题时"哪一步、什么命令、报了什么"能在
        // LogPage 里读到，而不是只剩界面上一句"完成 / 中途失败"。
        Logger::log("NAS", QString("%1 步骤 %2/%3 %4：%5")
                       .arg(ok ? "✅" : "❌")
                       .arg(m_queueIndex + 1).arg(m_queue.size())
                       .arg(s.program, s.args.join(" ")));
        if (!ok) {
            Logger::log("NAS", QString("❌ 步骤失败：%1（输出：%2）")
                           .arg(s.describe, out.isEmpty() ? QString("退出码 %1").arg(code) : out));
            emit stepFinished(m_queueIndex, ok, out);
            emit stepFailed(m_queueIndex, s.program,
                            out.isEmpty() ? QString("退出码 %1").arg(code) : out);
            m_queueRunning = false;
            m_queue.clear();
            emit allFinished(false);
            return;
        }
        emit stepFinished(m_queueIndex, ok, out);
        ++m_queueIndex;
        pumpQueue();
    });

    connect(m_process, &QProcess::errorOccurred, this,
            [this, s](QProcess::ProcessError err) {
        if (err != QProcess::FailedToStart) return;
        Logger::log("NAS", QString("❌ 无法启动 %1 %2：进程未起").arg(s.program, s.args.join(" ")));
        emit stepFailed(m_queueIndex, s.program, "无法启动进程");
        m_queueRunning = false;
        m_queue.clear();
        emit allFinished(false);
    });

    // 用绝对路径启动：桌面会话的 PATH 常缺 /usr/sbin（见 findTool 注释）
    m_process->start(resolvedProgram(s.program), s.args);

    // targetcli 一类"从 stdin 读命令"的工具：写完必须关闭写端，
    // 否则它一直等输入，进程永不退出 —— 表现为界面卡死在"步骤 N"。
    if (!s.stdinLines.isEmpty()) {
        QByteArray in;
        for (const QString &line : s.stdinLines) {
            in += line.toUtf8();
            in += '\n';
        }
        m_process->write(in);
        m_process->closeWriteChannel();
    }
}


QVector<NasController::Step>
NasController::planRaidfsUnmount(const QString &mountPoint) const
{
    QVector<Step> steps;
    if (!Nas::validateMountPoint(mountPoint).isEmpty()) return steps;

    // 先确认它真的是我们的挂载点，再动手卸：
    // 对没挂载的目录跑 umount 只是报错，但对挂着的别的文件系统跑
    // umount 会把别人正在用的东西卸掉。umount 对未挂载目标会失败，
    // 所以这一步本身就是那道检查，失败即停。
    Step um;
    um.program = "pkexec";
    um.args = { "umount", mountPoint };
    um.describe = QString("卸载 %1").arg(mountPoint);
    // 卸载会把卷上未落盘的写丢掉，且若有进程正在读这里的文件会失败，
    // 属于会影响别人的操作，走确认。
    um.destructive = true;
    steps.append(um);
    return steps;
}
// ── 软件镜像（nasrs RAID1）──────────────────────────────────
//
// 这条路线是"能真跑通"的那一条：普通用户权限、无内核模块、无 targetcli。
// 所以这里的注释重点不在"还没做什么"（raidfs 那两条写的是那个），而在
// "路径与属主为什么必须这么定"。
//
// 目录形状由模型层的 Nas::validateMirrorDir 把关（纯字符串判断，可离线测）；
// 这里再加一条只有拿着卷名才能判的规矩：目录必须叫 <卷名>.nas-mirror。
// 那条规矩顺手挡掉了最贵的一种填错 —— 把镜像目录写成挂载点本身，
// 也就是"镜像整个分区"，一旦带上删除多余文件，副本分区上原有的东西全没。
QVector<NasController::Step>
NasController::planMirrorCreate(const Nas::Plan &plan, bool autoSync) const
{
    QVector<Step> steps;
    if (!safeVolumeName(plan.volumeName)) return steps;
    if (plan.engine != Nas::Engine::MirrorRs) return steps;
    if (plan.members.size() != Nas::kMirrorMembers) return steps;

    // 叶子目录名必须正好是 <卷名>.nas-mirror，逐段比而不是 endsWith。
    // 这条守卫挡的是最贵的一种填错：把镜像目录写成挂载点本身（/mnt/d1），
    // 形状校验过得去，一旦勾上"删除多余文件"，删的就是那个分区上原有的东西。
    // 用 endsWith 也不行：写成 "." + 卷名 + ".nas-mirror" 会把正确的
    // /mnt/d1/nas.nas-mirror 判成非法（探针就是这么抓出来的 —— 当时两个合法
    // 目录一条命令都生成不出来，界面上表现为"点了创建阵列什么也没发生"）；
    // 写成不带点又会放行 /mnt/d1/xnas.nas-mirror 这种粘在前缀上的名字。
    const QString leafWant = plan.volumeName + ".nas-mirror";
    QStringList dirs;
    bool wholeMerge = false;
    for (int i = 0; i < plan.members.size(); ++i) {
        const QString p = plan.members.at(i).filePath;
        if (Nas::validateMirrorDir(p).isEmpty() == false) return steps;
        // 主副本可以就是合并卷的挂载点本身（"A+B 的合并内容同步到 C"）。
        // 那是用户点名的用法，形状检查对它不适用；只放行真挂着 mergerfs 的路径。
        const bool isMergeRoot = (i == 0) && isMergerfsMountPoint(p);
        if (!isMergeRoot && p.section('/', -1) != leafWant) return steps;
        if (isMergeRoot) wholeMerge = true;
        dirs << p;
    }
    // 两个目录重了必须拒：nasrs 自己也会拒，但那要等到用户点下确认之后。
    if (dirs.at(0) == dirs.at(1)) return steps;

    const QString uid = QString::number(::getuid());
    const QString gid = QString::number(::getgid());

    for (int i = 0; i < dirs.size(); ++i) {
        // 合并卷根目录本来就是挂载点、也已经是那个属主：不去 chmod/chown 它。
        if (wholeMerge && i == 0) continue;
        Step s;
        s.program = "pkexec";
        // -o/-g 给当前用户：挂载点十有八九是 root:root 0755，
        // 建出来的目录若还是 root 所有，后面 nasrs（普通用户）一个文件都写不进去，
        // 而它报的是 EACCES，看不出根因在目录属主上。
        s.args = { "install", "-d", "-m", "0775", "-o", uid, "-g", gid, dirs.at(i) };
        s.describe = QString::fromUtf8("%1 建副本目录 %2（属主给当前用户，后续同步不再要 root）")
                        .arg(i == 0 ? "主网" : "副本", dirs.at(i));
        // install -d 对已存在的目录是幂等的，也不碰里面已有的文件 → 非破坏
        s.destructive = false;
        steps.append(s);
    }

    // 建完目录顺手登记元数据（不拷贝）：这样界面立刻能画彩线、重开时能自动回填
    // 主/副与定时，不必先跑一轮 --once。nasrs 写 sidecar 是普通用户权限（目录已
    // 属当前用户），排在 install 之后，install 失败时它会在 nasrs 的目录校验里退非 0。
    const QString bin = nasrsBinaryPath();
    if (!bin.isEmpty()) {
        Step w;
        w.program = bin;
        w.args = { "mirror", "--primary", dirs.at(0), "--secondary", dirs.at(1),
                   "--write-meta", "--volume", plan.volumeName };
        if (autoSync) w.args << "--auto-sync";
        w.describe = QString::fromUtf8("登记镜像元数据（主 %1 / 副 %2），界面重开据此自动回填与画彩线")
                        .arg(dirs.at(0), dirs.at(1));
        w.destructive = false;
        steps.append(w);
    }
    // 两条 install 合成一次授权；nasrs 那条留在脚本外（普通用户跑，sidecar
    // 才归当前用户 —— install 带 -o/-g 就是为了这个）。见 bundlePrivRuns 注释。
    return bundlePrivRuns(steps, QString("创建镜像卷 %1").arg(plan.volumeName));
}

QVector<NasController::Step>
NasController::planMirrorSync(const QString &primaryDir, const QString &secondaryDir,
                              bool deleteExtras, bool autoSync,
                              const QString &volumeName) const
{
    QVector<Step> steps;
    if (!Nas::validateMirrorDir(primaryDir).isEmpty()) return steps;
    if (!Nas::validateMirrorDir(secondaryDir).isEmpty()) return steps;
    if (primaryDir == secondaryDir) return steps;   // 自己拷自己：nasrs 也会拒，这里先挡
    const QString bin = nasrsBinaryPath();
    if (bin.isEmpty()) return steps;

    Step s;
    s.program = bin;                       // 没有 pkexec，见头部注释
    s.args = { "mirror", "--primary", primaryDir,
               "--secondary", secondaryDir, "--once" };
    if (deleteExtras) s.args << "--delete-extras";
    if (autoSync) s.args << "--auto-sync";   // 只写进元数据；定时是 Qt 的 QTimer，不是 nasrs
    // 主副本不是 <卷名>.nas-mirror 形状（合并卷根目录）时必须给名字，
    // 否则这一轮同步成功也不会更新 sidecar。
    if (!volumeName.isEmpty() && safeVolumeName(volumeName))
        s.args << "--volume" << volumeName;
    s.describe = deleteExtras
        ? QString::fromUtf8("同步到副本 %1，并删除副本上主网没有的文件").arg(secondaryDir)
        : QString::fromUtf8("同步到副本 %1（只增不删）").arg(secondaryDir);
    // 勾了删除就是破坏性操作：二次确认 + 手输卷名，和建阵列同一档。
    s.destructive = deleteExtras;
    steps.append(s);
    return steps;
}

NasController::MirrorStatus
NasController::parseMirrorStatus(const QByteArray &json)
{
    MirrorStatus st;
    const QJsonDocument doc = QJsonDocument::fromJson(json, nullptr);
    if (!doc.isObject()) return st;          // parsed 保持 false：调用方据此说"读不出来"
    const QJsonObject o = doc.object();
    st.parsed = true;
    st.ok           = o.value("ok").toBool(false);
    st.srcFiles     = quint64(o.value("src_files").toDouble());
    st.dstFiles     = quint64(o.value("dst_files").toDouble());
    st.lagFiles     = quint64(o.value("lag_files").toDouble());
    st.lagBytes     = quint64(o.value("lag_bytes").toDouble());
    st.extraFiles   = quint64(o.value("extra_files").toDouble());
    st.extraBytes   = quint64(o.value("extra_bytes").toDouble());
    st.copiedFiles  = quint64(o.value("copied_files").toDouble());
    st.copiedBytes  = quint64(o.value("copied_bytes").toDouble());
    st.deleted      = quint64(o.value("deleted").toDouble());
    st.failed       = quint64(o.value("failed").toDouble());
    st.torn         = quint64(o.value("torn").toDouble());
    st.remainingFiles = quint64(o.value("remaining_files").toDouble());
    st.remainingBytes = quint64(o.value("remaining_bytes").toDouble());
    for (const QJsonValue &v : o.value("errors").toArray())
        st.messages << v.toString();
    return st;
}

QString NasController::MirrorStatus::summaryLine() const
{
    if (!parsed)
        return error.isEmpty() ? QString::fromUtf8("读不到同步状态") : error;
    QStringList parts;
    parts << (lagFiles == 0
                ? QString::fromUtf8("副本与主网一致（%1 个文件）").arg(srcFiles)
                : QString::fromUtf8("副本落后 %1 个文件 / %2")
                      .arg(lagFiles).arg(Nas::humanSize(qint64(lagBytes))));
    if (extraFiles > 0)
        // 说清"没删"是默认行为，否则这句看起来像漏了功能
        parts << QString::fromUtf8("副本上多 %1 个文件（默认不删）").arg(extraFiles);
    if (failed > 0)
        parts << QString::fromUtf8("%1 个文件同步失败").arg(failed);
    if (torn > 0)
        parts << QString::fromUtf8("%1 个文件当时还在被写，下轮重拷").arg(torn);
    return parts.join("；");
}

NasController::MirrorStatus
NasController::queryMirrorStatus(const QString &primaryDir, const QString &secondaryDir,
                                 int timeoutMs) const
{
    MirrorStatus st;
    const QString bin = nasrsBinaryPath();
    if (bin.isEmpty()) {
        st.error = QString::fromUtf8("nasrs 引擎不在程序旁边，查不了同步状态");
        return st;
    }
    if (!Nas::validateMirrorDir(primaryDir).isEmpty()
        || !Nas::validateMirrorDir(secondaryDir).isEmpty()) {
        st.error = QString::fromUtf8("副本目录不合法");
        return st;
    }

    QProcess p;
    p.start(bin, { "mirror", "--primary", primaryDir,
                   "--secondary", secondaryDir, "--report", "--json" });
    // 扫一棵大树要真的遍历磁盘。这里同步等待，所以必须有超时：没有它，
    // 一次 NFS 卡住或几十万个文件就能把界面整个冻死。
    if (!p.waitForFinished(timeoutMs)) {
        p.kill();
        p.waitForFinished(1000);
        st.error = QString::fromUtf8("扫描副本超过 %1 秒，已中止（文件太多或磁盘正忙）")
                       .arg(timeoutMs / 1000);
        return st;
    }
    st = parseMirrorStatus(p.readAllStandardOutput());
    if (!st.parsed) {
        // 引擎在 JSON 之外把原因写在 stderr（比如副本目录还没建）
        const QString err = QString::fromUtf8(p.readAllStandardError()).trimmed();
        st.error = err.isEmpty()
            ? QString::fromUtf8("引擎退出码 %1，没有给出结果").arg(p.exitCode())
            : err.split('\n').first();
    }
    return st;
}

// 一键装 fuse3。条件已由调用方（Env::canInstallFuse）把过：apt 系 + apt 在
// + fusermount3 缺。这里只负责生成那条命令，不再重复判定 —— 判定和生成
// 分开放，按钮该不该出现的逻辑只有一处。
//
// 为什么 apt-get 前面用 pkexec 而不是 sudo：本工具其余需要 root 的步骤
// 都走 pkexec（图形化提权，与本 App 的 GUI 语境一致），这里保持一致，
// 不混用两套提权。
//
// 为什么固定 -y：这是"一键安装"，点了就是决定要装；但包名是写死的常量
// "fuse3"，不接受任何外部输入 —— 没有可注入的东西，才敢自动确认。
// 更新索引（apt-get update）不自动做：那会改整个系统的包状态、可能拉很久，
// 装不上时让用户自己按需跑，而不是替他动全局。
QVector<NasController::Step> NasController::planInstallFuse() const
{
    QVector<Step> steps;
    Step s;
    s.program    = "pkexec";
    s.args       = { "apt-get", "install", "-y", "fuse3" };
    s.describe   = QString::fromUtf8("安装 fuse3（提供 fusermount3，挂载 FUSE 文件系统需要）");
    // destructive=true：apt 会改系统包状态，确认框要按"改动系统"的级别提示。
    s.destructive = true;
    steps << s;
    return steps;
}

// ── 页顶「一键安装依赖的组件」───────────────────────────────
//
// 与 planInstallFuse 的分工：那条只处理「fuse 缺了」这一个点，走 pkexec；
// 这条管整页缺的依赖，走 sudo + 密码框，因为用户要的是一按到底、并且看得见
// 装的过程（pkexec 只给一个授权对话框，装包那几十行输出没有落点）。
//
// 为什么这里允许拼 shell 脚本，而本文件顶部写着"绝不拼 shell 字符串"：
// 脚本里出现的每一个 token 都来自 Nas::nasDepSpecs() 这张常量表或本函数自己
// 写的字面量，没有一个字来自输入框、文件名或设备名 —— 没有外部输入，就没有
// 注入口。为了让这句话不只是说说，生成前还会逐个包名过白名单，不合规矩就
// 整批作废（返回一个 valid()==false 的计划），而不是"清洗一下照跑"。
//
// 为什么 apt 要先 update：Debian/Ubuntu 的索引过期时 install 会直接
// "Unable to locate package"，那是这台机器上最常见的一次失败；这条链跑在
// set -e 下，update 失败就停，不会接着跑一条注定失败的 install。
// dnf 自己会在元数据过期时刷新，pacman 则**不**做 -Sy —— 部分刷新数据库是
// Arch 官方明确反对的做法（会造成部分升级），宁可让用户自己去刷新。
NasController::InstallPlan NasController::planInstallDeps(const Env &env) const
{
    InstallPlan p;
    p.pmName  = Nas::pkgManagerName(env.pkg);
    p.blocked = Nas::packagesUnavailable(env.pkg, env.missingDeps);
    p.packages = Nas::packagesToInstall(env.pkg, env.missingDeps);

    // mergerfs 在 dnf / pacman 系没有包，但源码自带 vendored libfuse，只要
    // g++/make/curl 就能编出一个静态二进制（见 build-mergerfs.sh 里那段说明）。
    // 所以这两家的"一键安装"不必摊手：把这一项从 blocked 里摘出来，改成编译步骤。
    const bool buildMerger = Nas::mergerfsSourceInstallable(env.pkg, env.missingDeps);
    if (buildMerger) {
        const QString lbl = Nas::dependencyLabels({ QStringLiteral("mergerfs") })
                                .value(0, QStringLiteral("mergerfs"));
        p.blocked.removeAll(lbl);
    }

    for (const QString &pkg : p.packages) {
        if (!Nas::isSafePackageName(pkg)) {
            // 表被改坏了。清空一切：宁可页面上报"生成失败"，
            // 也不把一个没审过的字符集交给 root。
            p.packages.clear();
            p.commands.clear();
            p.script.clear();
            return p;
        }
    }
    // 只有 mergerfs 可编、没有包可装的机器（openEuler 上很常见）也要生成脚本：
    // 这不是"没有可装的东西"，而是一条真能跑通的安装路径。
    if (p.packages.isEmpty() && !buildMerger) return p;

    // 展示行：「缺的东西 → 要装的包」，让人一眼看出这条命令补的是哪个洞
    for (const QString &bin : env.missingDeps) {
        const QStringList pkgs = Nas::packagesToInstall(env.pkg, { bin });
        const QString label = Nas::dependencyLabels({ bin }).value(0, bin);
        if (bin == QLatin1String("mergerfs") && buildMerger && pkgs.isEmpty())
            // 说清"编"而不是"装"：确认框里看到的是 make，用户才不会以为自己
            // 点错了按钮（这条命令不看包管理器）。
            p.rows << QString("%1 → 从源码编译（自带 libfuse，不需要 fuse3 开发头）")
                          .arg(label);
        else
            p.rows << (pkgs.isEmpty()
                           ? QString("%1 → 无包可装").arg(label)
                           : QString("%1 → %2").arg(label, pkgs.join(" ")));
    }

    QStringList lines;
    lines << QStringLiteral("set -e");   // 任一条失败就停，不带病继续

    if (!p.packages.isEmpty()) {
        const QString joined = p.packages.join(QLatin1Char(' '));
        switch (env.pkg) {
        case Nas::Pkg::Apt:
            lines << QStringLiteral("export DEBIAN_FRONTEND=noninteractive");
            lines << QStringLiteral("apt-get update");
            p.commands << QStringLiteral("apt-get update");
            lines << QStringLiteral("apt-get install -y ") + joined;
            p.commands << QStringLiteral("apt-get install -y ") + joined;
            break;
        case Nas::Pkg::Dnf:
            lines << QStringLiteral("dnf install -y ") + joined;
            p.commands << QStringLiteral("dnf install -y ") + joined;
            break;
        case Nas::Pkg::Pacman:
            // --needed：已装着的跳过，不重复下载也不重装，重复点这个按钮无害
            lines << QStringLiteral("pacman -S --noconfirm --needed ") + joined;
            p.commands << QStringLiteral("pacman -S --noconfirm --needed ") + joined;
            break;
        case Nas::Pkg::None:
            return p;   // 认不出包管理器，什么都不生成
        }
    }

    // 从源码编 mergerfs。这一段里出现的每个 token 都是本文件的字面量：POOL 是常量，
    // 版本号是那台机器上 curl 回来的目录列表里挑出来的最新一项 —— 没有输入框、没有
    // 文件名、没有设备名参与，注入口与上面包名那条同一个来源（没有外部输入）。
    //
    // 装到 /usr/local/bin：程序按「同目录 → ../lib → /usr/local/bin → /usr/bin →
    // PATH」找它，这是非 apt 系机器上程序能看见它的落点之一，而且 root 可写。
    // 编完立刻 --version 自检：确认产物真能跑，而不是"make 返回 0 就当成功"
    // （错架构、缺库这两种都在这里露馅）。
    if (buildMerger) {
        lines << QStringLiteral("set -o pipefail");
        lines << QStringLiteral("command -v curl >/dev/null || { echo '需要 curl（下载源码包）'; exit 1; }");
        lines << QStringLiteral("command -v make >/dev/null || { echo '需要 make'; exit 1; }");
        lines << QStringLiteral("command -v g++  >/dev/null || { echo '需要 g++（C++17）；dnf 系可以装 gcc-c++'; exit 1; }");
        lines << QStringLiteral("POOL=http://deb.debian.org/debian/pool/main/m/mergerfs/");
        lines << QStringLiteral("TMP=$(mktemp -d)");
        lines << QStringLiteral("trap 'rm -rf \"$TMP\"' EXIT");
        lines << QStringLiteral("curl -fsSL \"$POOL\" -o \"$TMP/index.html\"");
        lines << QStringLiteral("TARBALL=$(grep -o 'mergerfs_[0-9.]*\\.orig\\.tar\\.gz' \"$TMP/index.html\" | sort -V | tail -1)");
        lines << QStringLiteral("test -n \"$TARBALL\" || { echo '认不出源码包名（Debian pool 结构变了？）'; exit 1; }");
        lines << QStringLiteral("echo \"源码包：$TARBALL\"");
        lines << QStringLiteral("curl -fsSL \"$POOL$TARBALL\" -o \"$TMP/src.tar.gz\"");
        lines << QStringLiteral("tar xzf \"$TMP/src.tar.gz\" -C \"$TMP\"");
        lines << QStringLiteral("V=${TARBALL#mergerfs_}");   // 去掉前缀
        lines << QStringLiteral("V=${V%.orig.tar.gz}");      // 去掉后缀
        lines << QStringLiteral("cd \"$TMP/mergerfs-$V\"");
        lines << QStringLiteral("./buildtools/update-version >/dev/null 2>&1 || true");
        lines << QStringLiteral("make -j\"$(nproc)\" CXXFLAGS='-O2 -pipe -fstack-protector-strong -std=c++17 -MMD -MP'");
        lines << QStringLiteral("strip build/mergerfs");
        lines << QStringLiteral("install -m 0755 build/mergerfs /usr/local/bin/mergerfs");
        lines << QStringLiteral("/usr/local/bin/mergerfs --version");
        p.commands << QStringLiteral("从源码编译 mergerfs（curl Debian pool → make → strip → /usr/local/bin/mergerfs）");
    }

    p.script = lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
    return p;
}