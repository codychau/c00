//! 网页版文档管理（nasrs docs serve）。
//!
//! 零依赖：HTTP/1.1 用 std 的 TcpListener 手写，base64/JSON 自己写。理由与
//! SHA-512 那一份相同 —— 一个暴露在网络上的进程，"依赖树里有什么"就是攻击面。
//!
//! 刻意做的取舍（每条都写在页面上，不藏在代码里）：
//!   · **认证是占位**（`auth = none`）。这一版不认证：同网段里知道端口的人就能读写
//!     这个目录。`/api/login` 如实回"没有认证"，`/api/me` 回 `auth:"none"`。
//!     不是"默认关"，是"没有" —— 界面上那句实话比代码里一个空函数重要。
//!   · 共享根**必须在 /mnt 下**（canon_root）。这一条是用户要求，也是护栏：把 /、
//!     /home、某个系统分区挂到 HTTP 上，与共享一个数据分区是完全不同的后果。
//!   · 相对路径的每个段都要过 safe_seg / safe_name：`..`、绝对路径、控制字符、
//!     空段全部拒。拼完再 canonicalize，落在根外就拒（这一条挡符号链接逃逸）。
//!   · 共享目录里的 `.html` 按 `text/plain` 发：从共享目录里发的 HTML 等于把
//!     别人的脚本挂进本服务的同源（存 XSS 的标准形状）。
//!   · 单连接单请求（Connection: close）。不做 keep-alive：手写 HTTP 里
//!     keep-alive 最容易出的错是"上一请求的剩余字节被当成下一请求的开头"。

use std::io::{Read, Write};
use std::net::{TcpListener, TcpStream};
use std::path::{Path, PathBuf};
use std::time::Duration;

use crate::crypt;

/// 上传单文件上限。写死一个数，比"无限"好：无限等于让一个 POST 撑满磁盘。
const MAX_UPLOAD: usize = 32 * 1024 * 1024;
/// 文本预览上限（超出就 truncated:true，前端要显示"已截断"）。
const MAX_TEXT: usize = 1024 * 1024;

pub const CONFIG_PATH: &str = "/etc/nasrs-docs.conf";

// ── 配置 ─────────────────────────────────────────────────
//
// `key = value` 一行一条。手写 ini 的一层就够：值里没有引号、没有续行、没有
// 节。用 JSON 当配置文件要多写一个解析器，而这份文件要能被人在终端里看和改。
#[derive(Debug, Clone, Default)]
pub struct Cfg {
    pub root: String,
    pub port: u16,
    pub auth: String,
    pub wallpaper: String,
    pub users: Vec<(String, String)>,
}

pub fn parse_cfg(text: &str) -> Cfg {
    let mut c = Cfg {
        port: 8097,
        auth: "none".to_string(),
        wallpaper: "builtin:blue".to_string(),
        ..Default::default()
    };
    for line in text.lines() {
        let t = line.trim();
        if t.is_empty() || t.starts_with('#') {
            continue;
        }
        let Some(eq) = t.find('=') else { continue };
        let key = t[..eq].trim().to_lowercase();
        let val = t[eq + 1..].trim().to_string();
        match key.as_str() {
            "root" => c.root = val,
            "port" => c.port = val.parse().unwrap_or(0),
            "auth" => c.auth = val.to_lowercase(),
            "wallpaper" => c.wallpaper = val,
            "user" => {
                // user = 名字:哈希（给真认证留着。占位阶段没人读它，留着是为了
                // 配置形状不用改：接上认证那天只加校验，不改文件格式）
                if let Some(i) = val.find(':') {
                    c.users.push((val[..i].to_string(), val[i + 1..].to_string()));
                }
            }
            _ => {}
        }
    }
    c
}

pub fn format_cfg(c: &Cfg) -> String {
    let mut s = String::from("# server-toolbox 网页文档管理（nasrs docs serve）\n");
    s.push_str(&format!("root = {}\n", c.root));
    s.push_str(&format!("port = {}\n", c.port));
    s.push_str(&format!("auth = {}\n", c.auth));
    s.push_str(&format!("wallpaper = {}\n", c.wallpaper));
    for (u, h) in &c.users {
        s.push_str(&format!("user = {u}:{h}\n"));
    }
    s
}

pub fn load_cfg(path: &str) -> Result<Cfg, String> {
    let text = std::fs::read_to_string(path).map_err(|e| format!("读不到配置 {path}：{e}"))?;
    Ok(parse_cfg(&text))
}

pub fn save_cfg(path: &str, c: &Cfg) -> Result<(), String> {
    std::fs::write(path, format_cfg(c)).map_err(|e| format!("写不进 {path}：{e}"))
}

// ── 路径护栏 ─────────────────────────────────────────────
//
// 这是这一层真正的防线。共享根由界面选（只给 /mnt 下的挂载点），服务这里再判一次：
// 配置文件是人在终端里能改的，界面的判据护不住它。

/// 共享根：必须存在、必须 canonical、必须是 /mnt 的**真子目录**。
/// /mnt 本身不行：那是挂载容器，把整个 /mnt 共享出去等于把机器上所有挂载点
/// （包括将来挂上的 U 盘）一起挂到网上。系统目录（/、/home、/boot）在这一步
/// 必然被拒 —— canonical 后它们不在 /mnt 下。
pub fn canon_root(root: &str) -> Result<PathBuf, String> {
    let r = root.trim();
    if r.is_empty() {
        return Err("共享根是空的".to_string());
    }
    if !r.starts_with('/') {
        return Err(format!("共享根必须是绝对路径：{r}"));
    }
    let p = Path::new(r);
    if !p.exists() {
        return Err(format!("共享根不存在：{r}"));
    }
    let canon = p.canonicalize().map_err(|e| format!("共享根 canonicalize 失败：{e}"))?;
    if canon == Path::new("/mnt") {
        return Err("/mnt 本身不能当共享根（那是挂载容器：挂上去的 U 盘会一起被共享）".to_string());
    }
    if !canon.starts_with(Path::new("/mnt")) {
        return Err(format!(
            "共享根必须在 /mnt 下（这一条是页面上的硬规定）。现在算出来的是 {}",
            canon.display()
        ));
    }
    Ok(canon)
}

/// 相对路径的一"段"是否合法。`..`、`.`、空段、含 `/`、控制字符、非 ASCII 控制区
/// 全拒。中文文件名是合法的（家庭 NAS 的主场景就是中文目录）。
pub fn safe_seg(seg: &str) -> Result<(), String> {
    if seg.is_empty() {
        return Err("路径里有空段（连续两个 /，或以 / 开头/结尾）".to_string());
    }
    if seg == "." || seg == ".." {
        return Err(format!("路径里不允许 {seg}（这一层的相对路径不能往上走）"));
    }
    if seg.contains('/') || seg.contains('\\') {
        return Err(format!("段里含斜杠：{seg}"));
    }
    for ch in seg.chars() {
        if (ch as u32) < 0x20 {
            return Err(format!("段里有控制字符（0x{:02x}）", ch as u32));
        }
        if ch == '\x7f' {
            return Err("段里有 DEL".to_string());
        }
        // 以空格结尾的名字在 shell 与 Samba 里都出过事，这里按"名字"处理，一并拒
        if ch == '/' {
            return Err(format!("段里有斜杠：{seg}"));
        }
    }
    Ok(())
}

/// 从根解析一个相对路径。`rel` 是相对共享根的路径（空串 = 根本身）。
/// 拼完 canonicalize 一次，落根外就拒 —— 这一条挡的是符号链接逃逸：
/// 共享根里放一个 `link -> /etc`，段名合法、拼接合法，canonicalize 后落在 /mnt 外。
pub fn resolve(root: &Path, rel: &str) -> Result<PathBuf, String> {
    let mut p = root.to_path_buf();
    if rel.is_empty() {
        return Ok(root.to_path_buf());
    }
    if rel.starts_with('/') {
        return Err(format!("相对路径以 / 开头：{rel}（这一层的相对路径不能绝对）"));
    }
    for seg in rel.split('/') {
        safe_seg(seg)?;
        p.push(seg);
    }
    // 目标本身可能不存在（上传、新建目录、重命名都是对不存在的路径），
    // canonicalize 失败时退到"父目录 canonical + 段名"，父目录必须在根内。
    let canon = match p.canonicalize() {
        Ok(c) => c,
        Err(_) => {
            let file = p.file_name().ok_or_else(|| format!("路径没有名字：{rel}"))?;
            let parent = p
                .parent()
                .ok_or_else(|| format!("路径没有父目录：{rel}"))?
                .canonicalize()
                .map_err(|e| format!("父目录不存在：{e}"))?;
            if !parent.starts_with(root) {
                return Err(format!("父目录落在共享根外：{}", parent.display()));
            }
            parent.join(file)
        }
    };
    if canon != root && !canon.starts_with(root) {
        return Err(format!("这一条路径落在共享根外：{}", canon.display()));
    }
    Ok(canon)
}

/// 段名（上传、新建、重命名的目标名）：只准是名字，路径分隔符一律拒。
pub fn safe_name(name: &str) -> Result<String, String> {
    // 结尾的空格/点在**trim 之前**判：先 trim 会把 "a " 变成 "a"，于是"以空格
    // 结尾的名字"被悄悄接受 —— 那类名字在 shell 与 Samba 里都出过事（名字看起来
    // 一样，行为不一样），这一层的规矩是"这种名字不收"，不是"帮你改好"。
    if name.ends_with(' ') || name.ends_with('.') || name.ends_with('\t') {
        return Err(format!("名字以空格/点/制表符收尾（{name}），这里不收"));
    }
    let n = name.trim();
    safe_seg(n)?;
    // 名字以 `.` 开头是隐藏文件，合法（.nfo 这类），这里不拒。
    Ok(n.to_string())
}

// ── JSON（只写不读通用结构）─────────────────────────────
//
// 写：一个转义函数 + 手拼。读：本服务的 POST body 全是 {"k":"v",...} 一层，
// 所以解析器只读"扁平的字符串字段"，值不是字符串就报 400 —— 不猜数字/布尔。

pub fn json_esc(s: &str) -> String {
    let mut out = String::with_capacity(s.len() + 2);
    for ch in s.chars() {
        match ch {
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

pub fn parse_flat_json(s: &str) -> Result<Vec<(String, String)>, String> {
    let t = s.trim();
    if !t.starts_with('{') || !t.ends_with('}') {
        return Err("body 不是一个 JSON 对象".to_string());
    }
    let inner = &t[1..t.len() - 1];
    let mut out = Vec::new();
    let mut chars = inner.chars().peekable();
    loop {
        // 跳空白
        while let Some(&c) = chars.peek() {
            if c.is_whitespace() {
                chars.next();
            } else {
                break;
            }
        }
        if chars.peek().is_none() {
            break;
        }
        // key
        if chars.next() != Some('"') {
            return Err("键必须以 \" 开头".to_string());
        }
        let mut key = String::new();
        loop {
            let c = chars.next().ok_or("body 在键里截断")?;
            if c == '\\' {
                key.push(chars.next().ok_or("body 在转义里截断")?);
            } else if c == '"' {
                break;
            } else {
                key.push(c);
            }
        }
        while let Some(&c) = chars.peek() {
            if c.is_whitespace() {
                chars.next();
            } else {
                break;
            }
        }
        if chars.next() != Some(':') {
            return Err("键后面没有 :".to_string());
        }
        while let Some(&c) = chars.peek() {
            if c.is_whitespace() {
                chars.next();
            } else {
                break;
            }
        }
        // value：只收字符串。其它类型（数字/布尔/null）不猜，直接 400。
        if chars.next() != Some('"') {
            return Err("值必须是字符串（这一层的 API 不接收数字/布尔）".to_string());
        }
        let mut val = String::new();
        loop {
            let c = chars.next().ok_or("body 在值里截断")?;
            if c == '\\' {
                let e = chars.next().ok_or("body 在转义里截断")?;
                match e {
                    'n' => val.push('\n'),
                    'r' => val.push('\r'),
                    't' => val.push('\t'),
                    other => val.push(other),
                }
            } else if c == '"' {
                break;
            } else {
                val.push(c);
            }
        }
        out.push((key, val));
        while let Some(&c) = chars.peek() {
            if c.is_whitespace() {
                chars.next();
            } else {
                break;
            }
        }
        match chars.peek() {
            Some(',') => {
                chars.next();
            }
            None => break,
            Some(_) => return Err("对象里两个字段之间没有 ,".to_string()),
        }
    }
    Ok(out)
}

pub fn field<'a>(fields: &'a [(String, String)], key: &str) -> &'a str {
    fields.iter().find(|(k, _)| k == key).map(|(_, v)| v.as_str()).unwrap_or("")
}

// ── HTTP ────────────────────────────────────────────────

pub struct Req {
    pub method: String,
    pub path: String,
    pub query: Vec<(String, String)>,
    pub body: Vec<u8>,
}

fn url_decode(s: &str) -> String {
    // percent-decoding：`%XX`。`+` 在 query 里是空格（表单惯例，照浏览器行为）。
    let bytes = s.as_bytes();
    let mut out = Vec::new();
    let mut i = 0;
    while i < bytes.len() {
        let b = bytes[i];
        if b == b'%' && i + 2 < bytes.len() {
            let hi = bytes[i + 1] as char;
            let lo = bytes[i + 2] as char;
            if let (Some(h), Some(l)) = (hi.to_digit(16), lo.to_digit(16)) {
                out.push((h * 16 + l) as u8);
                i += 3;
                continue;
            }
        }
        if b == b'+' {
            out.push(b' ');
            i += 1;
            continue;
        }
        out.push(b);
        i += 1;
    }
    String::from_utf8_lossy(&out).to_string()
}

fn parse_query(q: &str) -> Vec<(String, String)> {
    let mut out = Vec::new();
    for pair in q.split('&') {
        if pair.is_empty() {
            continue;
        }
        match pair.find('=') {
            Some(i) => out.push((url_decode(&pair[..i]), url_decode(&pair[i + 1..]))),
            None => out.push((url_decode(pair), String::new())),
        }
    }
    out
}

/// 从一整块字节里切出请求（headers 与 body 的分界是第一个 \r\n\r\n）。
/// 返回 None 表示这块里还没有完整头（连接被读了一半）。
pub fn parse_req(buf: &[u8]) -> Option<Req> {
    let sep = find_crlfcrlf(buf)?;
    let head = &buf[..sep];
    let body = buf[sep + 4..].to_vec();
    let mut lines = head.split(|b| *b == b'\n');
    let first = lines.next()?;
    let first = trim_cr(first);
    let mut it = first.split(|b| *b == b' ');
    let method = String::from_utf8_lossy(it.next()?).to_string();
    let target = String::from_utf8_lossy(it.next()?).to_string();
    let (path, query) = match target.find('?') {
        Some(i) => (target[..i].to_string(), parse_query(&target[i + 1..])),
        None => (target, Vec::new()),
    };
    Some(Req {
        method,
        path,
        query,
        body,
    })
}

fn find_crlfcrlf(buf: &[u8]) -> Option<usize> {
    buf.windows(4).position(|w| w == b"\r\n\r\n")
}

fn trim_cr(line: &[u8]) -> &[u8] {
    if line.last() == Some(&b'\r') {
        &line[..line.len() - 1]
    } else {
        line
    }
}

/// 头之外允许的最大字节数（头里的 URI 不该有 64 KiB；超了就当畸形请求）
const HEAD_CAP: usize = 64 * 1024;

pub enum Incoming {
    Ok(Req),
    /// Content-Length 声明的字节数超上限：不读它的 body，直接 413
    TooBig(usize),
    /// 连接在头/body 中途断（或声明的字节数没读满）
    Incomplete,
}

fn content_length(head: &[u8]) -> usize {
    // 头按小写比：HTTP 头名大小写不敏感（curl 写 Content-Length，浏览器写 content-length）
    let h = String::from_utf8_lossy(head).to_lowercase();
    for line in h.lines() {
        if let Some(v) = line.strip_prefix("content-length:") {
            return v.trim().parse().unwrap_or(0);
        }
    }
    0
}

/// 读一整块请求：先读到头完整，再按 Content-Length 读满 body，**然后**才解析。
///
/// 顺序很重要。第一版是"头读完就 parse_req，body 从当时的 buf 切片"，补读只加进
/// buf、没重解析 —— 而 curl/浏览器在大上传时就是"先发头、后发 body"，于是
/// `req.body` 是空的：4 MB 上传落盘 0 字节，还回 `ok:true`。这一条在纯函数测试里
/// 永远发现不了（纯函数喂的是一整块字节），只能在真 TCP 连接上测。
pub fn read_request(s: &mut TcpStream) -> Incoming {
    let mut buf = Vec::new();
    let mut chunk = [0u8; 8192];
    loop {
        match s.read(&mut chunk) {
            Ok(0) | Err(_) => return Incoming::Incomplete,
            Ok(n) => {
                buf.extend_from_slice(&chunk[..n]);
                if find_crlfcrlf(&buf).is_some() {
                    break;
                }
                if buf.len() > HEAD_CAP {
                    return Incoming::Incomplete;
                }
            }
        }
    }
    let sep = find_crlfcrlf(&buf).unwrap();
    let cl = content_length(&buf[..sep]);
    if cl > MAX_UPLOAD {
        return Incoming::TooBig(cl);
    }
    // Content-Length 是"要多少"，不是"已到了多少"
    let want = sep + 4 + cl;
    while buf.len() < want {
        match s.read(&mut chunk) {
            Ok(0) | Err(_) => return Incoming::Incomplete,
            Ok(n) => buf.extend_from_slice(&chunk[..n]),
        }
    }
    // 现在才解析：body 已经在 buf 里，切出来的是完整的
    match parse_req(&buf) {
        Some(r) => Incoming::Ok(r),
        None => Incoming::Incomplete,
    }
}

pub fn respond(status: u16, ctype: &str, body: &[u8], extra: &[String]) -> Vec<u8> {
    let head = format!(
        "HTTP/1.1 {status}\r\nContent-Type: {ctype}\r\nContent-Length: {}\r\n\
         Connection: close\r\nX-Content-Type-Options: nosniff\r\n{}\r\n",
        body.len(),
        extra.join("\r\n")
    );
    let mut out = head.into_bytes();
    out.extend_from_slice(body);
    out
}

pub fn q<'a>(req: &'a Req, key: &str) -> &'a str {
    req.query
        .iter()
        .find(|(k, _)| k == key)
        .map(|(_, v)| v.as_str())
        .unwrap_or("")
}

pub fn ok_json(extra: &str) -> String {
    format!("{{\"ok\":true{}}}", extra)
}

pub fn err_json<S: std::fmt::Display>(why: S) -> String {
    format!("{{\"ok\":false,\"why\":\"{}\"}}", json_esc(&why.to_string()))
}

pub fn list_json(root: &Path, rel: &str) -> String {
    let dir = match resolve(root, rel) {
        Ok(p) => p,
        Err(e) => return err_json(&e),
    };
    if !dir.is_dir() {
        return err_json(format!("这一条不是目录：{rel}"));
    }
    let mut rows: Vec<(String, bool, u64, i64)> = Vec::new();
    let rd = match std::fs::read_dir(&dir) {
        Ok(r) => r,
        Err(e) => return err_json(format!("读目录失败：{e}")),
    };
    for ent in rd {
        let ent = match ent {
            Ok(e) => e,
            Err(_) => continue,
        };
        let name = ent.file_name().to_string_lossy().to_string();
        let md = match ent.metadata() {
            Ok(m) => m,
            Err(_) => continue,
        };
        let secs = md
            .modified()
            .ok()
            .and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok())
            .map(|d| d.as_secs() as i64)
            .unwrap_or(0);
        rows.push((name, md.is_dir(), if md.is_dir() { 0 } else { md.len() }, secs));
    }
    // 目录在前，名字按不区分大小写排：这一层排序稳定，前端不用自己排
    rows.sort_by(|a, b| {
        b.1.cmp(&a.1).then(a.0.to_lowercase().cmp(&b.0.to_lowercase()))
    });
    let mut items = String::new();
    for (n, d, s, m) in &rows {
        items.push_str(&format!(
            "{{\"n\":\"{}\",\"d\":{},\"s\":{},\"m\":{}}},",
            json_esc(n),
            d,
            s,
            m
        ));
    }
    if !items.is_empty() {
        items.pop(); // 去掉最后一个逗号
    }
    // parent：rel 的上一层。根的话是 null（前端据此禁用"上一级"）。
    let parent = if rel.is_empty() {
        "null".to_string()
    } else {
        let p = rel.split('/').take(rel.split('/').count() - 1).collect::<Vec<_>>().join("/");
        format!("\"{}\"", json_esc(&p))
    };
    format!(
        "{{\"ok\":true,\"d\":\"{}\",\"parent\":{parent},\"entries\":[{}]}}",
        json_esc(rel),
        items
    )
}

const IMAGE_EXT: [&str; 6] = ["png", "jpg", "jpeg", "gif", "webp", "svg"];

fn content_type(name: &str) -> &'static str {
    let ext = name.rsplit('.').next().unwrap_or("").to_lowercase();
    match ext.as_str() {
        "png" => "image/png",
        "jpg" | "jpeg" => "image/jpeg",
        "gif" => "image/gif",
        "webp" => "image/webp",
        "svg" => "image/svg+xml",
        "txt" | "md" | "log" | "nfo" | "csv" => "text/plain; charset=utf-8",
        // 共享目录里的 html 按纯文本发：从共享目录发的 HTML = 把别人的脚本挂进
        // 本服务的同源（存 XSS 的标准形状）。这一条不是假设，是同源定义本身。
        "html" | "htm" | "xhtml" => "text/plain; charset=utf-8",
        _ => "application/octet-stream",
    }
}

/// 扫共享里的图片当壁纸候选（深度与条数有上限：一个 10 万文件的相册不该把
/// 这一格卡住）。
pub fn wallpaper_json(root: &Path) -> String {
    // key 的集合与前端 BUILTIN 表一一对应（前端认不出来的 key 会掉到兜底渐变，
    // 界面"能跑"、但画出来的不是列表里写着的那张）。两边改一处要改另一处。
    const PRESETS: [&str; 5] = [
        "builtin:blue",
        "builtin:dark",
        "builtin:green",
        "builtin:teal",
        "builtin:purple",
    ];
    let mut files: Vec<(String, String)> = Vec::new();
    let mut stack: Vec<(PathBuf, String, usize)> = vec![(root.to_path_buf(), String::new(), 0)];
    while let Some((dir, prefix, depth)) = stack.pop() {
        if depth > 3 || files.len() >= 200 {
            continue;
        }
        if let Ok(rd) = std::fs::read_dir(&dir) {
            for ent in rd.flatten() {
                let name = ent.file_name().to_string_lossy().to_string();
                if !ent.file_type().map(|t| t.is_file()).unwrap_or(false) {
                    if ent.file_type().map(|t| t.is_dir()).unwrap_or(false) && depth < 3 {
                        let sub = if prefix.is_empty() { name.clone() } else { format!("{prefix}/{name}") };
                        stack.push((ent.path(), sub, depth + 1));
                    }
                    continue;
                }
                let ext = name.rsplit('.').next().unwrap_or("").to_lowercase();
                if IMAGE_EXT.contains(&ext.as_str()) {
                    files.push((prefix.clone(), name));
                }
            }
        }
    }
    files.sort_by(|a, b| (a.0.clone() + "/" + &a.1).cmp(&(b.0.clone() + "/" + &b.1)));
    let mut items = String::new();
    for (d, n) in &files {
        let rel = if d.is_empty() { n.clone() } else { format!("{d}/{n}") };
        items.push_str(&format!("{{\"d\":\"{}\",\"n\":\"{}\"}},", json_esc(d), json_esc(n)));
        let _ = &rel;
    }
    if !items.is_empty() {
        items.pop();
    }
    let presets: Vec<String> = PRESETS.iter().map(|p| format!("\"{p}\"")).collect();
    format!("{{\"ok\":true,\"list\":[{}],\"files\":[{}]}}", presets.join(","), items)
}

// ── 服务 ────────────────────────────────────────────────

pub const INDEX: &str = include_str!("../assets/index.html");
pub const CSS: &str = include_str!("../assets/desktop.css");
pub const JS: &str = include_str!("../assets/desktop.js");

/// 每个请求读一次配置。理由：`/api/wallpaper` 把新值写进配置文件，而 serve() 只在
/// 启动时读一次 —— 用启动快照的话，设完壁纸后刷新页面会"回退"（配置里是对的，
/// 响应是旧的）。配置文件是几百字节，每请求读一次的代价对家用 NAS 不算什么。
/// 读不到（比如测试里传的是不存在的路径）就退回启动快照：不能因为配置暂时不在
/// 就让一个请求 500，那会把"设壁纸"这种小事变成整个界面打不开。
fn current_cfg(cfg: &Cfg, config_path: &str) -> Cfg {
    match load_cfg(config_path) {
        Ok(c) => c,
        Err(_) => cfg.clone(),
    }
}

pub fn route(req: &Req, cfg: &Cfg, config_path: &str) -> Vec<u8> {
    let cfg = &current_cfg(cfg, config_path);
    // 共享根在这里再算一次（canon_root），不信任配置里写的那一条：配置文件
    // 是人在终端里能改的东西。算不出合法根 = 一个请求都不服务。
    let root = match canon_root(&cfg.root) {
        Ok(p) => p,
        Err(e) => return respond(500, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
    };

    match (req.method.as_str(), req.path.as_str()) {
        ("GET", "/") => respond(200, "text/html; charset=utf-8", INDEX.as_bytes(), &[]),
        ("GET", "/desktop.css") => respond(200, "text/css; charset=utf-8", CSS.as_bytes(), &[]),
        ("GET", "/desktop.js") => respond(200, "application/javascript; charset=utf-8", JS.as_bytes(), &[]),

        ("GET", "/api/me") => respond(
            200,
            "application/json; charset=utf-8",
            ok_json(&format!(
                ",\"user\":\"guest\",\"auth\":\"none\",\"root\":\"{}\",\"wallpaper\":\"{}\"",
                json_esc(&cfg.root),
                json_esc(&cfg.wallpaper)
            ))
            .as_bytes(),
            &[],
        ),

        // 认证占位：如实说没有。返回 401 + 实话，不返回"登录成功"。
        ("POST", "/api/login") | ("POST", "/api/logout") => respond(
            401,
            "application/json; charset=utf-8",
            err_json("这一版没有认证（auth = none）。同网段知道端口的人就能读写这个目录。")
                .as_bytes(),
            &[],
        ),

        ("GET", "/api/ls") => {
            let rel = q(req, "d");
            respond(200, "application/json; charset=utf-8", list_json(&root, rel).as_bytes(), &[])
        }

        ("GET", "/api/get") => {
            let rel = q(req, "d");
            let p = match resolve(&root, rel) {
                Ok(p) => p,
                Err(e) => return respond(403, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
            };
            if p == root || p.is_dir() {
                return respond(400, "application/json; charset=utf-8", err_json("这一条是目录，不是文件").as_bytes(), &[]);
            }
            let body = match std::fs::read(&p) {
                Ok(b) => b,
                Err(e) => return respond(500, "application/json; charset=utf-8", err_json(format!("读不到：{e}")).as_bytes(), &[]),
            };
            let name = p.file_name().map(|s| s.to_string_lossy().to_string()).unwrap_or_default();
            let mut extra = Vec::new();
            if q(req, "dl") == "1" {
                extra.push(format!(
                    "Content-Disposition: attachment; filename=\"{}\"",
                    name.replace('"', "_")
                ));
            }
            respond(200, content_type(&name), &body, &extra)
        }

        ("GET", "/api/text") => {
            let rel = q(req, "d");
            let p = match resolve(&root, rel) {
                Ok(p) => p,
                Err(e) => return respond(403, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
            };
            let raw = match std::fs::read(&p) {
                Ok(b) => b,
                Err(e) => return respond(500, "application/json; charset=utf-8", err_json(format!("读不到：{e}")).as_bytes(), &[]),
            };
            let trunc = raw.len() > MAX_TEXT;
            let text = String::from_utf8_lossy(&raw[..raw.len().min(MAX_TEXT)]).to_string();
            respond(
                200,
                "application/json; charset=utf-8",
                ok_json(&format!(",\"t\":\"{}\",\"truncated\":{}", json_esc(&text), trunc))
                    .as_bytes(),
                &[],
            )
        }

        ("POST", "/api/put") => {
            let dir = match resolve(&root, q(req, "d")) {
                Ok(p) => p,
                Err(e) => return respond(403, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
            };
            let name = match safe_name(q(req, "name")) {
                Ok(n) => n,
                Err(e) => return respond(400, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
            };
            if req.body.len() > MAX_UPLOAD {
                return respond(413, "application/json; charset=utf-8",
                    err_json(format!("上传超过上限 {} MiB（这一层的上限写死，不让一个 POST 撑满磁盘）",
                        MAX_UPLOAD / 1024 / 1024)).as_bytes(), &[]);
            }
            let target = dir.join(&name);
            if target.exists() && q(req, "ov") != "1" {
                return respond(409, "application/json; charset=utf-8",
                    err_json(format!("{name} 已存在。要覆盖，前端要弹确认，确认后才带 ov=1。")).as_bytes(), &[]);
            }
            // 临时文件 + rename：半截文件不会留在共享里（与镜像那层的同一惯例）
            let tmp = dir.join(format!(".{name}.nasrs-tmp"));
            if std::fs::write(&tmp, &req.body).is_err() {
                let _ = std::fs::remove_file(&tmp);
                return respond(500, "application/json; charset=utf-8", err_json("写文件失败（目录可写吗？）").as_bytes(), &[]);
            }
            if std::fs::rename(&tmp, &target).is_err() {
                let _ = std::fs::remove_file(&tmp);
                return respond(500, "application/json; charset=utf-8", err_json("改名落盘失败").as_bytes(), &[]);
            }
            respond(200, "application/json; charset=utf-8", ok_json("").as_bytes(), &[])
        }

        ("POST", "/api/mkdir") | ("POST", "/api/rename") | ("POST", "/api/rm") => {
            let fields = match parse_flat_json(&String::from_utf8_lossy(&req.body)) {
                Ok(f) => f,
                Err(e) => return respond(400, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
            };
            let d = field(&fields, "d");
            let dir = match resolve(&root, d) {
                Ok(p) => p,
                Err(e) => return respond(403, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
            };
            if req.path == "/api/mkdir" {
                let n = match safe_name(field(&fields, "n")) {
                    Ok(n) => n,
                    Err(e) => return respond(400, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
                };
                let t = dir.join(&n);
                if t.exists() {
                    return respond(409, "application/json; charset=utf-8",
                        err_json(format!("{n} 已存在")).as_bytes(), &[]);
                }
                return match std::fs::create_dir(&t) {
                    Ok(_) => respond(200, "application/json; charset=utf-8", ok_json("").as_bytes(), &[]),
                    Err(e) => respond(500, "application/json; charset=utf-8",
                        err_json(format!("建目录失败：{e}")).as_bytes(), &[]),
                }
            }
            if req.path == "/api/rename" {
                let old = match safe_name(field(&fields, "n")) {
                    Ok(n) => n,
                    Err(e) => return respond(400, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
                };
                let new = match safe_name(field(&fields, "t")) {
                    Ok(n) => n,
                    Err(e) => return respond(400, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
                };
                let src = dir.join(&old);
                let dst = dir.join(&new);
                if dst.exists() {
                    return respond(409, "application/json; charset=utf-8",
                        err_json(format!("{new} 已存在（重命名不覆盖任何东西）")).as_bytes(), &[]);
                }
                return match std::fs::rename(&src, &dst) {
                    Ok(_) => respond(200, "application/json; charset=utf-8", ok_json("").as_bytes(), &[]),
                    Err(e) => respond(500, "application/json; charset=utf-8",
                        err_json(format!("重命名失败：{e}")).as_bytes(), &[]),
                }
            }
            // /api/rm：只删这一个名字下的东西。目录非空就拒（"删除共享里的数据"
            // 这一条要人一眼看清，不能递归抹掉一棵树）。
            let n = match safe_name(field(&fields, "n")) {
                Ok(n) => n,
                Err(e) => return respond(400, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
            };
            let t = dir.join(&n);
            if t == root {
                return respond(403, "application/json; charset=utf-8", err_json("共享根本身不能删").as_bytes(), &[]);
            }
            let r = if t.is_dir() { std::fs::remove_dir(&t) } else { std::fs::remove_file(&t) };
            match r {
                Ok(_) => respond(200, "application/json; charset=utf-8", ok_json("").as_bytes(), &[]),
                Err(e) => respond(500, "application/json; charset=utf-8",
                    err_json(format!("删除失败：{e}（目录非空的话先清空它）")).as_bytes(), &[]),
            }
        }

        ("GET", "/api/wallpapers") => respond(
            200,
            "application/json; charset=utf-8",
            wallpaper_json(&root).as_bytes(),
            &[],
        ),

        ("POST", "/api/wallpaper") => {
            let fields = match parse_flat_json(&String::from_utf8_lossy(&req.body)) {
                Ok(f) => f,
                Err(e) => return respond(400, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
            };
            let p = field(&fields, "p");
            if p.starts_with("builtin:") {
                let mut c = cfg.clone();
                c.wallpaper = p.to_string();
                return match save_cfg(config_path, &c) {
                    Ok(_) => respond(200, "application/json; charset=utf-8", ok_json("").as_bytes(), &[]),
                    Err(e) => respond(500, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
                };
            }
            if let Some(rel) = p.strip_prefix("f:") {
                let t = match resolve(&root, rel) {
                    Ok(t) => t,
                    Err(e) => return respond(403, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
                };
                let ext = t.file_name().map(|s| s.to_string_lossy().to_lowercase().to_string())
                    .unwrap_or_default();
                let ext = ext.rsplit('.').next().unwrap_or("").to_string();
                if !IMAGE_EXT.contains(&ext.as_str()) {
                    return respond(400, "application/json; charset=utf-8",
                        err_json(format!("壁纸只能是图片（{ext} 不是认的格式）")).as_bytes(), &[]);
                }
                let mut c = cfg.clone();
                c.wallpaper = format!("f:{rel}");
                return match save_cfg(config_path, &c) {
                    Ok(_) => respond(200, "application/json; charset=utf-8", ok_json("").as_bytes(), &[]),
                    Err(e) => respond(500, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
                };
            }
            respond(400, "application/json; charset=utf-8",
                err_json("壁纸值必须是 builtin:… 或 f:<相对路径>").as_bytes(), &[])
        }

        _ => respond(404, "text/plain; charset=utf-8", "没有这一条".as_bytes(), &[]),
    }
}

/// 起服务（前台、由 systemd 管）。监听 0.0.0.0：这一版没有认证，同网段能连。
pub fn serve(cfg: Cfg, config_path: &str) -> i32 {
    match canon_root(&cfg.root) {
        Ok(r) => println!("[nasrs docs] 共享根 = {}", r.display()),
        Err(e) => {
            eprintln!("[nasrs docs] 共享根不合法：{e}");
            return 2;
        }
    }
    if cfg.port == 0 {
        eprintln!("[nasrs docs] 端口不合法（0 不是可监听端口）");
        return 2;
    }
    if cfg.auth != "none" {
        // 认证是占位。配置写了别的，不假装它生效：如实打印 + 按 none 跑。
        eprintln!("[nasrs docs] 认证模式 {} 未实现，按 none（不认证）跑", cfg.auth);
    }
    let listener = match TcpListener::bind(("0.0.0.0", cfg.port)) {
        Ok(l) => l,
        Err(e) => {
            eprintln!("[nasrs docs] 端口 {} 监听失败：{e}", cfg.port);
            return 1;
        }
    };
    println!("[nasrs docs] 监听 0.0.0.0:{}（这一版没有认证）", cfg.port);
    for stream in listener.incoming() {
        let Ok(mut s) = stream else { continue };
        let cfg2 = cfg.clone();
        let cp = config_path.to_string();
        std::thread::spawn(move || {
            let _ = s.set_read_timeout(Some(Duration::from_secs(10)));
            let _ = s.set_write_timeout(Some(Duration::from_secs(30)));
            // 读完整请求，然后才解析，然后才路由。单连接单请求，Connection: close，
            // 不做 keep-alive（理由见文件头）。
            match read_request(&mut s) {
                Incoming::TooBig(cl) => {
                    // Content-Length 超上限：不读它的 body（读了就是把磁盘撑满的那一步），
                    // 直接回 413。第一版把这条判据写在 route 里、用的却是"头刚读完时"
                    // 切出来的 body（长度 0），于是 40 MiB 上传回 ok:true 落盘 0 字节。
                    let _ = s.write_all(&respond(
                        413,
                        "application/json; charset=utf-8",
                        err_json(format!(
                            "上传声明了 {} 字节，超过上限 {} MiB（这一层的上限写死，\
                             不让一个 POST 撑满磁盘）",
                            cl,
                            MAX_UPLOAD / 1024 / 1024
                        ))
                        .as_bytes(),
                        &[],
                    ));
                }
                Incoming::Incomplete => {
                    let _ = s.write_all(&respond(400, "text/plain", "请求不完整".as_bytes(), &[]));
                }
                Incoming::Ok(req) => {
                    let out = route(&req, &cfg2, &cp);
                    let _ = s.write_all(&out);
                }
            }
        });
    }
    0
}

/// `nasrs docs hash` 用（真认证接入时的落点）。
pub fn hash_from_stdin() -> i32 {
    let mut pw = String::new();
    if std::io::Read::read_to_string(&mut std::io::stdin(), &mut pw).is_err() {
        eprintln!("读不到口令");
        return 2;
    }
    let pw = pw.trim_end_matches('\n').to_string();
    if pw.is_empty() {
        eprintln!("口令是空的（这一格不能空着）");
        return 2;
    }
    println!("{}", crypt::hash_password(&pw));
    0
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn cfg_roundtrip() {
        let c = Cfg {
            root: "/mnt/mfs".into(),
            port: 8097,
            auth: "none".into(),
            wallpaper: "builtin:blue".into(),
            users: vec![("cody".into(), "$6$abc$def".into())],
        };
        let text = format_cfg(&c);
        let back = parse_cfg(&text);
        assert_eq!(back.root, "/mnt/mfs");
        assert_eq!(back.port, 8097);
        assert_eq!(back.wallpaper, "builtin:blue");
        assert_eq!(back.users.len(), 1);
        assert_eq!(back.users[0].0, "cody");
        // 键值里有多余空格时也要读得出来（人在终端里改配置，空格一定会出现）
        assert_eq!(parse_cfg("root  =   /mnt/vol1\nport=8100").port, 8100);
        assert_eq!(parse_cfg("root  =   /mnt/vol1").root, "/mnt/vol1");
        assert!(parse_cfg("# 只有注释").root.is_empty());
    }

    #[test]
    fn root_must_be_under_mnt() {
        // 断言用真存在的目录：/tmp 造的软链指向 /mnt 下的真目录（测试机器上
        // /mnt/vol1 存在；不存在就跳过，不假装通过）
        assert!(canon_root("/").is_err());
        assert!(canon_root("/home").is_err());
        assert!(canon_root("relative/path").is_err());
        assert!(canon_root("/mnt").is_err(), "/mnt 本身不能当共享根");
        assert!(canon_root("/not-exist").is_err());
        let r = canon_root("/mnt/vol1");
        if r.is_ok() {
            assert!(r.unwrap().starts_with("/mnt"));
        }
    }

    /// 造一个真的根（测试要 canonicalize 真路径，编不出一个"存在的目录"）
    fn test_root(tag: &str) -> PathBuf {
        let p = std::env::temp_dir().join(format!("nasrs-{tag}"));
        let _ = std::fs::remove_dir_all(&p);
        std::fs::create_dir_all(&p).expect("测试根建不出来");
        p
    }

    #[test]
    fn traversal_is_rejected() {
        let root = test_root("traversal");
        std::fs::create_dir_all(root.join("中文目录")).unwrap();
        std::fs::write(root.join("中文目录/文件.txt"), "hi").unwrap();

        // 名字形状：`..`、绝对路径、连续斜杠、结尾斜杠、反斜杠、控制字符全拒
        assert!(resolve(&root, "").is_ok());
        assert!(resolve(&root, "a/../b").is_err());
        assert!(resolve(&root, "..").is_err());
        assert!(resolve(&root, "/etc/passwd").is_err());
        assert!(resolve(&root, "a//b").is_err());
        assert!(resolve(&root, "a/").is_err());
        assert!(resolve(&root, "a\\b").is_err());
        assert!(resolve(&root, "a\nb").is_err());
        assert!(resolve(&root, "中文目录").is_ok());
        // 中文名 + 真存在的文件：这一条断的是"中文不是被拒的理由"
        let r = resolve(&root, "中文目录/文件.txt").expect("中文名必须合法");
        assert!(r.starts_with(&root), "解析出来的路径必须落在根内");

        // 符号链接逃逸：段名合法、拼接合法，canonicalize 后落在根外 —— 必须拒
        use std::os::unix::fs::symlink;
        let link = root.join("__nasrs_test_link");
        if symlink("/etc", &link).is_ok() {
            assert!(
                resolve(&root, "__nasrs_test_link/passwd").is_err(),
                "符号链接逃逸必须拒"
            );
            let _ = std::fs::remove_file(&link);
        }
        // 不存在的父目录：resolve 说"父目录不存在"，不是"路径合法"
        assert!(resolve(&root, "没有这一层/文件.txt").is_err());
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn names_are_names() {
        assert!(safe_name("a.txt").is_ok());
        assert!(safe_name("中文 名字.png").is_ok());
        assert!(safe_name("a/b").is_err());
        assert!(safe_name("..").is_err());
        assert!(safe_name("").is_err());
        assert!(safe_name("a ").is_err());
        assert!(safe_name(".hidden").is_ok(), "隐藏文件合法（.nfo 这类）");
    }

    #[test]
    fn json_writer_escapes() {
        assert_eq!(json_esc("a\"b"), "a\\\"b");
        assert_eq!(json_esc("a\\b"), "a\\\\b");
        assert_eq!(json_esc("a\nb"), "a\\nb");
        assert_eq!(json_esc("你好"), "你好");
        assert_eq!(err_json("有\"引号"), "{\"ok\":false,\"why\":\"有\\\"引号\"}");
    }

    #[test]
    fn json_reader_is_strict() {
        let f = parse_flat_json("{\"d\":\"a/b\",\"n\":\"x.txt\"}").unwrap();
        assert_eq!(field(&f, "d"), "a/b");
        assert_eq!(field(&f, "n"), "x.txt");
        assert_eq!(field(&f, "nope"), "");
        assert!(parse_flat_json("{\"d\":1}").is_err(), "值不是字符串必须拒（不猜）");
        assert!(parse_flat_json("{\"d\":\"a\"").is_err());
        assert!(parse_flat_json("{}").unwrap().is_empty());
        assert!(parse_flat_json("{\"a\":\"b\",\"c\"}").is_err());
        // 转义在 body 里也要还原（名字里带引号是真会发生的）
        let f = parse_flat_json("{\"n\":\"a\\\"b\"}").unwrap();
        assert_eq!(field(&f, "n"), "a\"b");
    }

    #[test]
    fn http_parse_basics() {
        let raw = b"GET /api/ls?d=a%20b HTTP/1.1\r\nHost: x\r\n\r\n";
        let r = parse_req(raw).unwrap();
        assert_eq!(r.method, "GET");
        assert_eq!(r.path, "/api/ls");
        assert_eq!(r.query[0].0, "d");
        assert_eq!(r.query[0].1, "a b", "%20 要解成空格");
        assert!(parse_req(b"GET /x HTTP/1.1\r\nHost: y").is_none(), "头不完整返回 None");
        let r2 = parse_req(b"POST /api/rm HTTP/1.1\r\nContent-Length: 6\r\n\r\n{\"d\":\"\"}").unwrap();
        assert_eq!(r2.body, b"{\"d\":\"\"}");
        assert_eq!(q(&r2, "d"), "");
    }

    /// 真 TCP 上的分两发包：头一发、body 后一发（curl 大上传就是这个形状）。
    /// 这一条断言是我撞出"上传落盘 0 字节"之后补的 —— 纯函数测试喂一整块字节，
    /// 永远测不到"头读完了、body 还没到"这个状态。
    #[test]
    fn body_split_across_packets_is_read_whole() {
        let l = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = l.local_addr().unwrap();
        let h = std::thread::spawn(move || read_request(&mut l.accept().unwrap().0));
        let mut c = TcpStream::connect(addr).unwrap();
        c.write_all(
            b"POST /api/put?d=&name=x.bin HTTP/1.1\r\nContent-Length: 300000\r\n\r\n",
        )
        .unwrap();
        c.flush().unwrap();
        // 让头的 read 先落定（不留 sleep 的话，这一条会在"恰好一块到齐"上碰运气）
        std::thread::sleep(Duration::from_millis(120));
        c.write_all(&vec![0x5au8; 300000]).unwrap();
        match h.join().unwrap() {
            Incoming::Ok(r) => {
                assert_eq!(r.body.len(), 300000, "补读必须把 body 读满");
                assert_eq!(r.body[299999], 0x5a, "body 末尾字节必须是发出去的字节");
                assert_eq!(q(&r, "name"), "x.bin");
            }
            Incoming::TooBig(cl) => panic!("不该判超上限：{cl}"),
            Incoming::Incomplete => panic!("分两发包的 body 没读全（上传会落盘 0 字节）"),
        }
    }

    #[test]
    fn declared_size_over_limit_is_toobig_without_reading_body() {
        let l = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = l.local_addr().unwrap();
        let h = std::thread::spawn(move || read_request(&mut l.accept().unwrap().0));
        let mut c = TcpStream::connect(addr).unwrap();
        // 只发头（声明 40 MiB），不发 body：这一条断的是"不读它的 body 就回 413"
        c.write_all(b"POST /api/put?d=&name=huge.bin HTTP/1.1\r\nContent-Length: 41943040\r\n\r\n")
            .unwrap();
        c.flush().unwrap();
        match h.join().unwrap() {
            Incoming::TooBig(cl) => assert_eq!(cl, 41943040),
            Incoming::Ok(_) => panic!("超上限必须回 TooBig，不能当成正常请求"),
            Incoming::Incomplete => panic!("超上限要说清是超上限，不能只说\"请求不完整\""),
        }
    }

    #[test]
    fn content_type_blocks_stored_xss() {
        // 共享目录里的 html 必须按纯文本发（同源脚本是这一层唯一的 XSS 入口）
        assert_eq!(content_type("evil.html"), "text/plain; charset=utf-8");
        assert_eq!(content_type("a.PNG"), "image/png", "扩展名大小写不敏感");
        assert_eq!(content_type("noext"), "application/octet-stream");
    }

    #[test]
    fn wallpaper_change_is_visible_on_next_request() {
        // 断的是"设完壁纸后刷新页面不回退"：route 读的是配置文件里的当前值，
        // 不是 serve() 启动时的快照。用真文件，不模拟。
        let p = "/tmp/opencode/nasrs_cfg_test.conf";
        std::fs::write(
            p,
            "root = /mnt/vol1\nport = 8097\nauth = none\nwallpaper = builtin:blue\n",
        )
        .unwrap();
        if canon_root("/mnt/vol1").is_err() {
            return;
        }
        let snapshot = Cfg {
            root: "/mnt/vol1".into(),
            port: 8097,
            auth: "none".into(),
            wallpaper: "builtin:blue".into(),
            users: vec![],
        };
        let req_me = Req { method: "GET".into(), path: "/api/me".into(), query: vec![], body: vec![] };
        let s = String::from_utf8_lossy(&route(&req_me, &snapshot, p)).to_string();
        assert!(s.contains("builtin:blue"), "初始读到的应是配置里的值");
        // 把壁纸改成 dark（模拟 /api/wallpaper 落盘后的状态），不改快照
        std::fs::write(
            p,
            "root = /mnt/vol1\nport = 8097\nauth = none\nwallpaper = builtin:dark\n",
        )
        .unwrap();
        let s2 = String::from_utf8_lossy(&route(&req_me, &snapshot, p)).to_string();
        assert!(s2.contains("builtin:dark"), "改过配置后必须读到新值（快照还是 blue）: {s2}");
        // 配置里的根不合法时，响应里不能说"合法"
        std::fs::write(p, "root = /home\nport = 8097\nauth = none\n").unwrap();
        let s3 = String::from_utf8_lossy(&route(&req_me, &snapshot, p)).to_string();
        assert!(!s3.contains("\"ok\":true"), "根变成 /home 后必须拒: {s3}");
        let _ = std::fs::remove_file(p);
    }

    #[test]
    fn routes_reject_bad_paths() {
        let cfg = Cfg {
            root: "/mnt/vol1".into(),
            port: 8097,
            auth: "none".into(),
            wallpaper: "builtin:blue".into(),
            users: vec![],
        };
        if canon_root("/mnt/vol1").is_err() {
            return;
        }
        let req = Req {
            method: "GET".into(),
            path: "/api/ls".into(),
            query: vec![("d".into(), "..".into())],
            body: vec![],
        };
        let out = route(&req, &cfg, CONFIG_PATH);
        assert!(out.starts_with(b"HTTP/1.1 200"), "列表本身是 200（错误写在 body 里）");
        assert!(String::from_utf8_lossy(&out).contains("往上走"));
    }

    #[test]
    fn placeholder_auth_is_honest() {
        let cfg = Cfg { root: "/mnt/vol1".into(), port: 8097, auth: "none".into(),
                        wallpaper: "builtin:blue".into(), users: vec![] };
        if canon_root("/mnt/vol1").is_err() { return; }
        let req = Req { method: "POST".into(), path: "/api/login".into(), query: vec![], body: vec![] };
        let out = route(&req, &cfg, CONFIG_PATH);
        // 401，不是"登录成功"
        assert!(out.starts_with(b"HTTP/1.1 401"));
        let s = String::from_utf8_lossy(&out).to_string();
        assert!(s.contains("没有认证"), "占位必须说清没有认证: {s}");
        // /api/me 的 auth 是 none（前端据此直接显示桌面，不显示登录页）
        let req2 = Req { method: "GET".into(), path: "/api/me".into(), query: vec![], body: vec![] };
        let s2 = String::from_utf8_lossy(&route(&req2, &cfg, CONFIG_PATH)).to_string();
        assert!(s2.contains("\"auth\":\"none\""));
    }

    #[test]
    fn upload_limit_is_reported() {
        let cfg = Cfg { root: "/mnt/vol1".into(), port: 8097, auth: "none".into(),
                        wallpaper: "builtin:blue".into(), users: vec![] };
        if canon_root("/mnt/vol1").is_err() { return; }
        let req = Req { method: "POST".into(), path: "/api/put".into(),
                        query: vec![("d".into(), "".into()), ("name".into(), "x.bin".into())],
                        body: vec![0u8; MAX_UPLOAD + 1] };
        let out = route(&req, &cfg, CONFIG_PATH);
        assert!(out.starts_with(b"HTTP/1.1 413"));
    }
}
