// 网页版文档管理（nasrs docs serve）。零依赖：HTTP/1.1 用 std 的 TcpListener 手写，base64/JSON 自己写。
use std::io::{Read, Write};
use std::net::{TcpListener, TcpStream};
use std::path::{Path, PathBuf};
use std::time::Duration;
use crate::crypt;
use crate::rsa;
use std::collections::HashMap;
use std::sync::{Arc, Mutex};
const MAX_UPLOAD: usize = 32 * 1024 * 1024;
const MAX_TEXT: usize = 1024 * 1024;
const MAX_COPY_BYTES: u64 = 8 * 1024 * 1024 * 1024;
const MAX_COPY_FILES: u64 = 20_000;
const MAX_COPY_DEPTH: usize = 24;
pub const CONFIG_PATH: &str = "/etc/nasrs-docs.conf";
// 运行时端口小纸条：服务以 root 跑时，非 root 的扫描器读不到 /proc/<pid>/fd 的 socket 归属，
// 靠这份 0644 的小文件把「哪个端口是 nasrs docs」认出来 —— 端口可以自定义，不写死 8097。
// 目录由 systemd 的 RuntimeDirectory=nasrs-docs 建（ProtectSystem=strict 下也可写）；
// 手动跑服务时 write_runtime_info 会尝试自建，建不了就静默跳过（不影响服务本身）。
pub const RUNTIME_DIR: &str = "/run/nasrs-docs";
pub const RUNTIME_PORT_FILE: &str = "/run/nasrs-docs/port";
pub fn runtime_info_text(port: u16, pid: u32) -> String {
    format!("port={port}\npid={pid}\n")
}
fn write_runtime_info(port: u16) {
    let _ = std::fs::create_dir_all(RUNTIME_DIR);
    if std::fs::write(RUNTIME_PORT_FILE, runtime_info_text(port, std::process::id())).is_ok() {
        use std::os::unix::fs::PermissionsExt;
        let _ = std::fs::set_permissions(
            RUNTIME_PORT_FILE,
            std::fs::Permissions::from_mode(0o644),
        );
    }
}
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
// 共享根：必须存在、必须 canonical、必须是 /mnt 的**真子目录**。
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
// 相对路径的一"段"是否合法。`..`、`.`、空段、含 `/`、控制字符、非 ASCII 控制区 全拒。中文文件名是合法的（家庭 NAS 的主场景就是中文目录）。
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
        if ch == '/' {
            return Err(format!("段里有斜杠：{seg}"));
        }
    }
    Ok(())
}
// 从根解析一个相对路径。`rel` 是相对共享根的路径（空串 = 根本身）。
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
// 段名（上传、新建、重命名的目标名）：只准是名字，路径分隔符一律拒。
pub fn safe_name(name: &str) -> Result<String, String> {
    if name.trim().is_empty() {
        return Err("名字是空的".to_string());
    }
    if name.ends_with(' ') || name.ends_with('.') || name.ends_with('\t') {
        return Err(format!("名字以空格/点/制表符收尾（{name}），这里不收"));
    }
    let n = name.trim();
    safe_seg(n)?;
    Ok(n.to_string())
}
// 写：一个转义函数 + 手拼。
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
// ── 认证（auth = local：本工具自研账密）───────────────────
// 服务启动时在内存里生成 RSA 密钥（2048 位），私钥不落盘；浏览器取 /api/pubkey，
// 用公钥加密账号和口令后再 POST /api/login —— 明文口令不会以可读形式走过 HTTP。
// 登录成功发一个 HttpOnly 的会话 cookie（随机 token → 用户名），其余 API 凭它放行。
pub struct AuthCtx {
    pub key: rsa::RsaKey,
    pub sessions: Mutex<HashMap<String, String>>, // token -> 用户名
}
impl AuthCtx {
    pub fn new() -> AuthCtx {
        AuthCtx { key: rsa::generate(), sessions: Mutex::new(HashMap::new()) }
    }
}
fn hex_bytes(bytes: &[u8]) -> String {
    let mut s = String::new();
    for b in bytes {
        s.push_str(&format!("{:02x}", b));
    }
    s
}
fn cookie_token(req: &Req) -> Option<String> {
    for (k, v) in &req.headers {
        if k == "cookie" {
            for part in v.split(';') {
                if let Some(tok) = part.trim().strip_prefix("docs_token=") {
                    if !tok.is_empty() {
                        return Some(tok.to_string());
                    }
                }
            }
        }
    }
    None
}
fn authed_user(req: &Req, auth: &AuthCtx) -> Option<String> {
    let tok = cookie_token(req)?;
    let map = auth.sessions.lock().ok()?;
    map.get(&tok).cloned()
}
fn err_json_auth<S: std::fmt::Display>(why: S, auth: &str) -> String {
    format!("{{\"ok\":false,\"auth\":\"{}\",\"why\":\"{}\"}}", json_esc(auth), json_esc(&why.to_string()))
}
// ── HTTP ────────────────────────────────────────────────
pub struct Req {
    pub method: String,
    pub path: String,
    pub query: Vec<(String, String)>,
    pub headers: Vec<(String, String)>, // 名字小写；Cookie 在这里找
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
    let mut headers = Vec::new();
    for line in lines {
        let l = trim_cr(line);
        if let Some(i) = l.iter().position(|b| *b == b':') {
            let name = String::from_utf8_lossy(&l[..i]).trim().to_lowercase();
            let val = String::from_utf8_lossy(&l[i + 1..]).trim().to_string();
            headers.push((name, val));
        }
    }
    Some(Req {
        method,
        path,
        query,
        headers,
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
/// 一个请求的响应。分两种：整块给出的，和"边读边发"的。
///
/// 分两种的原因是共享根里有几百 GB 的文件（镜像盘、qcow2）：整块读进内存
/// 等于让服务被一个下载请求撑爆 —— 733 GB 的文件读进来就是 733 GB 的内存。
/// 所以文件走 File 变体：头里写明 Content-Length，body 按块从磁盘搬。
pub enum Out {
    /// 整块响应（JSON/HTML/CSS/JS）
    Full(Vec<u8>),
    /// 一个文件：头 + 文件内容（流式）
    File {
        head: Vec<u8>,
        path: PathBuf,
        len: u64,
    },
    /// 一个目录打成 tar：头 + 流式生成的 tar 内容
    Tar {
        head: Vec<u8>,
        root: PathBuf,
    },
}
impl Out {
    /// 响应头（File/Tar 变体只有头，body 是流式发的）。
    pub fn head_bytes(&self) -> &[u8] {
        match self {
            Out::Full(b) => b,
            Out::File { head, .. } => head,
            Out::Tar { head, .. } => head,
        }
    }
}
pub fn respond(status: u16, ctype: &str, body: &[u8], extra: &[String]) -> Out {
    let mut out = head_bytes(status, ctype, Some(body.len() as u64), extra);
    out.extend_from_slice(body);
    Out::Full(out)
}
/// 响应头。`len` 给 None 时不发 Content-Length：体长到关连接为止
/// （tar 打包下载用这个 —— 打包时文件还在变，写死长度会对不上）。
fn head_bytes(status: u16, ctype: &str, len: Option<u64>, extra: &[String]) -> Vec<u8> {
    let cl = match len {
        Some(n) => format!("Content-Length: {n}\r\n"),
        None => String::new(),
    };
    // 额外头（Content-Disposition、Set-Cookie 这些）每一条自己带结尾的 CRLF。
    //
    // 最后那个孤零零的 \r\n 是"头到此为止"的空行，必须有：少了它，客户端会把
    // body 的头几个字节当成 header 继续读。这里是曾经踩过的位置 —— 早先写成
    // `...nosniff\r\n{extra}\r\n`，extra 为空时歪打正着得到了空行，一旦带上
    // Content-Disposition（也就是 dl=1 下载和 tar 打包）空行就被那条头吃掉，
    // curl 直接报 "Nul byte in header"、浏览器把下载当坏连接。
    let mut lines = String::new();
    for e in extra {
        lines.push_str(e);
        lines.push_str("\r\n");
    }
    format!(
        "HTTP/1.1 {status}\r\nContent-Type: {ctype}\r\n{cl}\
         Connection: close\r\nX-Content-Type-Options: nosniff\r\n{lines}\r\n"
    )
    .into_bytes()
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
        items.pop();
    }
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
// ── 复制 / 移动 / 打包下载 ───────────────────────────────
//
// 共享根里既有几 KB 的文本，也有几百 GB 的镜像盘和 qcow2。所以这一层的三条
// 取舍都写在代码旁边，而不是藏在参数里：
//
//   · 复制/移动是**后端**做的，不走"浏览器下载再上传"。走浏览器的话一个
//     653 GB 的目录要走两遍网络、还要在浏览器内存里存一份。
//   · 复制的总量有上限（MAX_COPY_BYTES）。超了就说清楚，不做一半。
//   · 打包下载是 tar 流式发的。tar 头 512 字节一块，文件名超过 100 字节
//     要用 GNU 的长名块（'L'）—— 共享里的中文目录名很容易超。
/// 一次复制/移动的账：做了多少、跳了多少。
#[derive(Default)]
pub struct CopyStats {
    pub files: u64,
    pub dirs: u64,
    pub links: u64,
    pub bytes: u64,
}
/// 复制一棵子树。符号链接**不跟进去**：跟过去就是把共享根外面的东西
/// （/etc、别的挂载点）拷进共享里。改成在目标处重建同样的链接。
fn copy_tree(src: &Path, dst: &Path, depth: usize, st: &mut CopyStats) -> Result<(), String> {
    if depth > MAX_COPY_DEPTH {
        return Err(format!("目录层级超过 {} 层，停了", MAX_COPY_DEPTH));
    }
    if st.files + st.dirs >= MAX_COPY_FILES {
        return Err(format!("条目数超过 {}，停了", MAX_COPY_FILES));
    }
    let md = match std::fs::symlink_metadata(src) {
        Ok(m) => m,
        Err(e) => return Err(format!("读不到：{e}")),
    };
    if md.file_type().is_symlink() {
        let target = match std::fs::read_link(src) {
            Ok(t) => t,
            Err(e) => return Err(format!("读软链接失败：{e}")),
        };
        if let Err(e) = std::os::unix::fs::symlink(&target, dst) {
            return Err(format!("建软链接失败：{e}"));
        }
        st.links += 1;
        return Ok(());
    }
    if md.is_dir() {
        if let Err(e) = std::fs::create_dir(dst) {
            return Err(format!("建目录失败：{e}"));
        }
        st.dirs += 1;
        let _ = std::fs::set_permissions(dst, md.permissions());
        let rd = match std::fs::read_dir(src) {
            Ok(r) => r,
            Err(e) => return Err(format!("读目录失败：{e}")),
        };
        let mut kids: Vec<_> = rd.flatten().collect();
        kids.sort_by_key(|e| e.file_name());
        for ent in kids {
            let name = ent.file_name();
            let child_src = src.join(&name);
            let child_dst = dst.join(&name);
            copy_tree(&child_src, &child_dst, depth + 1, st)?;
        }
        return Ok(());
    }
    if !md.is_file() {
        // 设备、管道、socket：复制它们没有意义，跳过（不报错）。
        return Ok(());
    }
    if st.bytes + md.len() > MAX_COPY_BYTES {
        return Err(format!(
            "复制总量超过上限 {} GiB（这一层的上限写死，不让一次复制撑满磁盘）",
            MAX_COPY_BYTES / 1024 / 1024 / 1024
        ));
    }
    if let Err(e) = std::fs::copy(src, dst) {
        return Err(format!("复制失败：{e}"));
    }
    st.files += 1;
    st.bytes += md.len();
    Ok(())
}
/// 目标已存在时给一个不冲突的建议名："a.txt" → "a (2).txt"。
/// 目标不存在时原样返回（复制到同一个目录时走这里）。
pub fn suggest_name(dir: &Path, name: &str) -> String {
    if !dir.join(name).exists() {
        return name.to_string();
    }
    let (stem, ext) = match name.rfind('.') {
        Some(i) if i > 0 => (&name[..i], &name[i..]),
        _ => (name, ""),
    };
    for i in 2..1000 {
        let cand = format!("{stem} ({i}){ext}");
        if !dir.join(&cand).exists() {
            return cand;
        }
    }
    format!("{stem} (copy){ext}")
}
// ── tar（打包下载）─────────────────────────────────────
//
// tar 的块是 512 字节。文件名超过 100 字节要用 GNU 的长名块（'L'），
// 软链接目标超过 100 字节用 'K'。共享里的中文目录名很容易超 100 字节。
//
// 文件大小按 stat 的值写进头里，然后**只写这么多字节**：文件在读的过程中
// 变长了就截断，变短了就补零。这样 tar 永远是自洽的（长度对得上），
// 代价是可能拿到一个"某一瞬间的快照" —— 这正是 tar 该有的行为。
const TAR_BLOCK: usize = 512;
/// 八进制字段（右对齐、补 0、末尾 NUL）—— tar 的老规矩。
///
/// 补的是字符 '0'，不是 NUL：GNU tar 写的是 "00000002322" 这种。补成 NUL
/// 的话 GNU tar 会把这字段读成空，size 就成了 0 —— 头和数据对不上，解出来
/// 是坏的。
fn tar_octal(buf: &mut [u8], v: u64) {
    let s = format!("{v:o}");
    let b = s.as_bytes();
    let n = buf.len() - 1;   // 最后一位留给 NUL
    let start = n.saturating_sub(b.len());
    for x in buf[..n].iter_mut() {
        *x = b'0';
    }
    for (i, c) in b.iter().enumerate() {
        buf[start + i] = *c;
    }
    buf[buf.len() - 1] = 0;
}
/// 一个 tar 头块。`kind`：b'0' 文件、b'5' 目录、b'2' 软链接、b'L'/'K' 长名。
/// `link` 是软链接的目标（只有 kind == b'2' 用）。
///
/// 软链接的目标必须在**算校验和之前**填进去：校验和覆盖整个 512 字节的头，
/// 事后改任何一个字节，校验和就不对了，GNU tar 会直接报"跳转到下一个头"。
pub fn tar_header(name: &str, size: u64, mtime: i64, mode: u32, kind: u8, link: &str) -> [u8; TAR_BLOCK] {
    let mut h = [0u8; TAR_BLOCK];
    let nb = name.as_bytes();
    let n = nb.len().min(100);
    h[..n].copy_from_slice(&nb[..n]);
    tar_octal(&mut h[100..108], mode as u64);
    tar_octal(&mut h[108..116], 0);
    tar_octal(&mut h[116..124], 0);
    tar_octal(&mut h[124..136], size);
    tar_octal(&mut h[136..148], mtime.max(0) as u64);
    h[156] = kind;
    if kind == b'2' {
        let tb = link.as_bytes();
        let n = tb.len().min(100);
        h[157..157 + n].copy_from_slice(&tb[..n]);
    }
    h[257..263].copy_from_slice(b"ustar\0");
    h[263..265].copy_from_slice(b"00");
    // 校验和：先把这一段填成空格再求和（tar 的算法就是这么定的）
    for x in h[148..156].iter_mut() {
        *x = b' ';
    }
    let sum: u64 = h.iter().map(|b| *b as u64).sum();
    let cs = format!("{sum:06o}\0 ");
    h[148..156].copy_from_slice(cs.as_bytes());
    h
}
/// 长名块：名字超过 100 字节时，先发一个 'L'/'K' 块装完整名字。
fn tar_long_name<W: Write>(w: &mut W, name: &str, kind: u8) -> std::io::Result<()> {
    let bytes = name.as_bytes();
    let h = tar_header("././@LongLink", (bytes.len() + 1) as u64, 0, 0o644, kind, "");
    w.write_all(&h)?;
    let mut data = bytes.to_vec();
    data.push(0);
    w.write_all(&data)?;
    let pad = (TAR_BLOCK - data.len() % TAR_BLOCK) % TAR_BLOCK;
    w.write_all(&vec![0u8; pad])?;
    Ok(())
}
/// 照搬一个文件的内容，**正好** `size` 字节。文件短了补零，长了截断。
fn tar_write_file<W: Write>(w: &mut W, path: &Path, size: u64) -> std::io::Result<()> {
    let mut f = match std::fs::File::open(path) {
        Ok(f) => f,
        Err(_) => {
            w.write_all(&vec![0u8; size as usize])?;
            return Ok(());
        }
    };
    let mut left = size;
    let mut buf = vec![0u8; 256 * 1024];
    while left > 0 {
        let want = left.min(buf.len() as u64) as usize;
        let n = match f.read(&mut buf[..want]) {
            Ok(n) => n,
            Err(_) => break,
        };
        if n == 0 {
            break;
        }
        w.write_all(&buf[..n])?;
        left -= n as u64;
    }
    if left > 0 {
        // 文件比 stat 说的短：补零，让 tar 里的长度对得上
        w.write_all(&vec![0u8; left as usize])?;
    }
    let pad = (TAR_BLOCK - size as usize % TAR_BLOCK) % TAR_BLOCK;
    w.write_all(&vec![0u8; pad])?;
    Ok(())
}
/// 递归把一个目录打成 tar 流。根目录自己也算一条（名字是它的 basename）。
pub fn tar_stream<W: Write>(w: &mut W, root: &Path) -> std::io::Result<()> {
    let base = root
        .file_name()
        .map(|s| s.to_string_lossy().to_string())
        .unwrap_or_else(|| "share".to_string());
    let md = std::fs::symlink_metadata(root).ok();
    let mtime = md
        .as_ref()
        .and_then(|m| m.modified().ok())
        .and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok())
        .map(|d| d.as_secs() as i64)
        .unwrap_or(0);
    let mode = md
        .as_ref()
        .map(|m| {
            use std::os::unix::fs::PermissionsExt;
            m.permissions().mode() & 0o7777
        })
        .unwrap_or(0o755);
    let dname = format!("{base}/");
    if dname.len() > 100 {
        tar_long_name(w, &dname, b'L')?;
    }
    w.write_all(&tar_header(&dname, 0, mtime, mode, b'5', ""))?;
    tar_dir(w, root, &base, 1)?;
    // tar 的结尾：两个空块
    w.write_all(&[0u8; TAR_BLOCK * 2])?;
    Ok(())
}
/// 目录里的东西，按名字排序后逐条写进 tar。
fn tar_dir<W: Write>(w: &mut W, dir: &Path, rel: &str, depth: usize) -> std::io::Result<()> {
    if depth > MAX_COPY_DEPTH {
        return Ok(());
    }
    let rd = match std::fs::read_dir(dir) {
        Ok(r) => r,
        Err(_) => return Ok(()),
    };
    let mut kids: Vec<_> = rd.flatten().collect();
    kids.sort_by_key(|e| e.file_name());
    for ent in kids {
        let name = ent.file_name().to_string_lossy().to_string();
        let path = ent.path();
        let child_rel = format!("{rel}/{name}");
        let md = match std::fs::symlink_metadata(&path) {
            Ok(m) => m,
            Err(_) => continue,
        };
        let mtime = md
            .modified()
            .ok()
            .and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok())
            .map(|d| d.as_secs() as i64)
            .unwrap_or(0);
        let mode = {
            use std::os::unix::fs::PermissionsExt;
            md.permissions().mode() & 0o7777
        };
        if md.file_type().is_symlink() {
            // 软链接按链接本身写进 tar（不跟过去）：跟过去会把共享根外面的
            // 内容也拉进来。
            let target = std::fs::read_link(&path).unwrap_or_default();
            let target = target.to_string_lossy().to_string();
            // GNU 的长名块：链接目标用 'K'，条目名用 'L'。
            if target.len() > 100 {
                tar_long_name(w, &target, b'K')?;
            }
            if child_rel.len() > 100 {
                tar_long_name(w, &child_rel, b'L')?;
            }
            // 目标必须在算校验和之前填进去（tar_header 里做）
            w.write_all(&tar_header(&child_rel, 0, mtime, mode, b'2', &target))?;
            continue;
        }
        if md.is_dir() {
            let dname = format!("{child_rel}/");
            if dname.len() > 100 {
                tar_long_name(w, &dname, b'L')?;
            }
            w.write_all(&tar_header(&dname, 0, mtime, mode, b'5', ""))?;
            tar_dir(w, &path, &child_rel, depth + 1)?;
            continue;
        }
        if !md.is_file() {
            continue;
        }
        if child_rel.len() > 100 {
            tar_long_name(w, &child_rel, b'L')?;
        }
        let size = md.len();
        w.write_all(&tar_header(&child_rel, size, mtime, mode, b'0', ""))?;
        tar_write_file(w, &path, size)?;
    }
    Ok(())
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
pub fn route(req: &Req, cfg: &Cfg, config_path: &str) -> Out {
    route_with(req, cfg, config_path, None)
}
pub fn route_with(req: &Req, cfg: &Cfg, config_path: &str, auth: Option<&AuthCtx>) -> Out {
    let cfg = &current_cfg(cfg, config_path);
    // 共享根在这里再算一次（canon_root），不信任配置里写的那一条：配置文件
    // 是人在终端里能改的东西。算不出合法根 = 一个请求都不服务。
    let root = match canon_root(&cfg.root) {
        Ok(p) => p,
        Err(e) => return respond(500, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
    };
    let local = cfg.auth == "local";
    let authed: Option<String> = if local {
        auth.and_then(|a| authed_user(req, a))
    } else {
        Some("guest".to_string())
    };
    // 登录页相关接口是公开的；其余 API 在 local 模式下一律要求有效会话。
    let is_public = matches!(
        req.path.as_str(),
        "/" | "/desktop.css" | "/desktop.js" | "/api/me" | "/api/pubkey" | "/api/login" | "/api/logout"
    );
    if local && !is_public && authed.is_none() {
        return respond(
            401,
            "application/json; charset=utf-8",
            err_json_auth("请先登录（账号或会话已失效）", "local").as_bytes(),
            &[],
        );
    }
    match (req.method.as_str(), req.path.as_str()) {
        ("GET", "/") => respond(200, "text/html; charset=utf-8", INDEX.as_bytes(), &[]),
        ("GET", "/desktop.css") => respond(200, "text/css; charset=utf-8", CSS.as_bytes(), &[]),
        ("GET", "/desktop.js") => respond(200, "application/javascript; charset=utf-8", JS.as_bytes(), &[]),
        ("GET", "/api/me") => {
            if local {
                if let Some(user) = &authed {
                    return respond(
                        200,
                        "application/json; charset=utf-8",
                        ok_json(&format!(
                            ",\"user\":\"{}\",\"auth\":\"local\",\"root\":\"{}\",\"wallpaper\":\"{}\"",
                            json_esc(user),
                            json_esc(&cfg.root),
                            json_esc(&cfg.wallpaper)
                        ))
                        .as_bytes(),
                        &[],
                    );
                }
                return respond(
                    401,
                    "application/json; charset=utf-8",
                    err_json_auth("需要登录", "local").as_bytes(),
                    &[],
                );
            }
            respond(
                200,
                "application/json; charset=utf-8",
                ok_json(&format!(
                    ",\"user\":\"guest\",\"auth\":\"none\",\"root\":\"{}\",\"wallpaper\":\"{}\"",
                    json_esc(&cfg.root),
                    json_esc(&cfg.wallpaper)
                ))
                .as_bytes(),
                &[],
            )
        }
        // 公钥（n, e，base64 大端）：登录页用它 RSA 加密账号与口令。
        ("GET", "/api/pubkey") => {
            if local {
                if let Some(a) = auth {
                    return respond(
                        200,
                        "application/json; charset=utf-8",
                        ok_json(&format!(
                            ",\"n\":\"{}\",\"e\":\"{}\"",
                            a.key.n_b64(),
                            a.key.e_b64()
                        ))
                        .as_bytes(),
                        &[],
                    );
                }
            }
            respond(
                404,
                "application/json; charset=utf-8",
                err_json("没有启用 RSA 登录（auth 不是 local）").as_bytes(),
                &[],
            )
        }
        ("POST", "/api/login") => {
            if !local {
                // 占位：如实说没有认证。返回 401 + 实话，不返回"登录成功"。
                return respond(
                    401,
                    "application/json; charset=utf-8",
                    err_json("这一版没有认证（auth = none）。同网段知道端口的人就能读写这个目录。")
                        .as_bytes(),
                    &[],
                );
            }
            let Some(actx) = auth else {
                return respond(
                    401,
                    "application/json; charset=utf-8",
                    err_json_auth("认证未初始化", "local").as_bytes(),
                    &[],
                );
            };
            let fields = match parse_flat_json(&String::from_utf8_lossy(&req.body)) {
                Ok(f) => f,
                Err(e) => {
                    return respond(400, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[])
                }
            };
            let dec = |b64: &str| -> Option<String> {
                let raw = rsa::b64_decode(b64)?;
                let pt = rsa::decrypt_pkcs1v15(&raw, &actx.key)?;
                String::from_utf8(pt).ok()
            };
            let (Some(user), Some(pass)) = (dec(field(&fields, "u")), dec(field(&fields, "p"))) else {
                return respond(
                    401,
                    "application/json; charset=utf-8",
                    err_json_auth("账号或口令不对（解密失败）", "local").as_bytes(),
                    &[],
                );
            };
            let Some((_, hash)) = cfg.users.iter().find(|(n, _)| n == &user) else {
                return respond(
                    401,
                    "application/json; charset=utf-8",
                    err_json_auth("账号或口令不对", "local").as_bytes(),
                    &[],
                );
            };
            match crypt::verify(&pass, hash) {
                Ok(true) => {}
                Ok(false) => {
                    return respond(
                        401,
                        "application/json; charset=utf-8",
                        err_json_auth("账号或口令不对", "local").as_bytes(),
                        &[],
                    )
                }
                Err(e) => {
                    return respond(
                        401,
                        "application/json; charset=utf-8",
                        err_json_auth(format!("这个账号的口令哈希不能用：{e}"), "local").as_bytes(),
                        &[],
                    )
                }
            }
            let tok = hex_bytes(&crypt::read_random(16));
            if tok.len() != 32 {
                return respond(
                    500,
                    "application/json; charset=utf-8",
                    err_json("生成会话 token 失败（读不到随机源）").as_bytes(),
                    &[],
                );
            }
            if let Ok(mut m) = actx.sessions.lock() {
                m.insert(tok.clone(), user.clone());
            }
            let extra = vec![format!(
                "Set-Cookie: docs_token={tok}; HttpOnly; SameSite=Lax; Path=/; Max-Age=43200"
            )];
            respond(
                200,
                "application/json; charset=utf-8",
                ok_json(&format!(
                    ",\"user\":\"{}\",\"auth\":\"local\",\"root\":\"{}\",\"wallpaper\":\"{}\"",
                    json_esc(&user),
                    json_esc(&cfg.root),
                    json_esc(&cfg.wallpaper)
                ))
                .as_bytes(),
                &extra,
            )
        }
        ("POST", "/api/logout") => {
            if !local {
                return respond(
                    401,
                    "application/json; charset=utf-8",
                    err_json("这一版没有认证（auth = none）。同网段知道端口的人就能读写这个目录。")
                        .as_bytes(),
                    &[],
                );
            }
            if let (Some(actx), Some(tok)) = (auth, cookie_token(req)) {
                if let Ok(mut m) = actx.sessions.lock() {
                    m.remove(&tok);
                }
            }
            let extra = vec![
                "Set-Cookie: docs_token=; HttpOnly; SameSite=Lax; Path=/; Max-Age=0".to_string(),
            ];
            respond(200, "application/json; charset=utf-8", ok_json("").as_bytes(), &extra)
        }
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
            let name = p.file_name().map(|s| s.to_string_lossy().to_string()).unwrap_or_default();
            let mut extra = Vec::new();
            if q(req, "dl") == "1" {
                extra.push(format!(
                    "Content-Disposition: attachment; filename=\"{}\"",
                    name.replace('"', "_")
                ));
            }
            // 文件是流式发的，不整块读进内存：共享根里有 733 GB 的 qcow2，
            // 一次 read() 就是 733 GB 的内存 —— 那一下就把服务打死了。
            let len = match std::fs::metadata(&p) {
                Ok(m) => m.len(),
                Err(e) => return respond(500, "application/json; charset=utf-8", err_json(format!("读不到：{e}")).as_bytes(), &[]),
            };
            let head = head_bytes(200, content_type(&name), Some(len), &extra);
            Out::File { head, path: p, len }
        }
        // 打包下载：目录打成 tar 流。共享根里最重的目录有 653 GB，所以这里
        // 一定是"边走边发"，不能先在内存里攒出一个 tar。
        ("GET", "/api/tar") => {
            let rel = q(req, "d");
            let p = match resolve(&root, rel) {
                Ok(p) => p,
                Err(e) => return respond(403, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
            };
            if !p.is_dir() {
                return respond(400, "application/json; charset=utf-8", err_json("这一条不是目录").as_bytes(), &[]);
            }
            let base = p.file_name().map(|s| s.to_string_lossy().to_string()).unwrap_or_else(|| "share".to_string());
            let fname = format!("{}.tar", base.replace('"', "_"));
            let extra = vec![format!("Content-Disposition: attachment; filename=\"{fname}\"")];
            // 不给 Content-Length：tar 是在流式生成的，长度事先不知道。
            // HTTP/1.1 里"没有 Content-Length"就意味着"读到连接关闭为止"。
            let head = head_bytes(200, "application/x-tar", None, &extra);
            Out::Tar { head, root: p }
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
        // ── 复制 / 移动 ─────────────────────────────────
        //
        // 这两个是"右键复制/剪切 → 到目标目录右键粘贴"的后端。
        // 字段：d = 源目录（相对根），n = 源名字，t = 目标目录（相对根），
        //       tn = 目标名字（可选，缺省跟源同名）。
        //
        // 目标名字重名时怎么办：两种都不"悄悄覆盖"。copy 给一个建议名
        // （"a.txt" → "a (2).txt"），move 直接拒 —— 移动会让人以为原文件
        // 还在，所以宁可报错让人重新选。
        ("POST", "/api/copy") | ("POST", "/api/move") => {
            let fields = match parse_flat_json(&String::from_utf8_lossy(&req.body)) {
                Ok(f) => f,
                Err(e) => return respond(400, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
            };
            let src_dir = match resolve(&root, field(&fields, "d")) {
                Ok(p) => p,
                Err(e) => return respond(403, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
            };
            let src_name = match safe_name(field(&fields, "n")) {
                Ok(n) => n,
                Err(e) => return respond(400, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
            };
            let dst_dir = match resolve(&root, field(&fields, "t")) {
                Ok(p) => p,
                Err(e) => return respond(403, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
            };
            if !dst_dir.is_dir() {
                return respond(400, "application/json; charset=utf-8",
                    err_json("目标不是目录").as_bytes(), &[]);
            }
            let src = src_dir.join(&src_name);
            if src == root || !src.exists() {
                return respond(404, "application/json; charset=utf-8",
                    err_json(format!("源不存在：{src_name}")).as_bytes(), &[]);
            }
            // 目标名字：前端给了就用，没给就跟源同名。
            let want = field(&fields, "tn");
            let mut dst_name = if want.is_empty() {
                src_name.clone()
            } else {
                match safe_name(want) {
                    Ok(n) => n,
                    Err(e) => return respond(400, "application/json; charset=utf-8", err_json(&e).as_bytes(), &[]),
                }
            };
            let mut dst = dst_dir.join(&dst_name);
            if dst == src && req.path == "/api/move" {
                // 移动到原地：那是"原地改名"（/api/rename 的事），不是移动
                return respond(400, "application/json; charset=utf-8",
                    err_json("源和目标是同一个东西").as_bytes(), &[]);
            }
            if dst.exists() {
                if req.path == "/api/move" {
                    return respond(409, "application/json; charset=utf-8",
                        err_json(format!("目标里已经有「{dst_name}」了（移动不覆盖任何东西）")).as_bytes(), &[]);
                }
                // 复制：自动换一个不冲突的名字，Windows 的习惯。
                // 复制到同一个目录也走这里（"a.txt" → "a (2).txt"）。
                dst_name = suggest_name(&dst_dir, &src_name);
                dst = dst_dir.join(&dst_name);
            }
            if req.path == "/api/copy" {
                // 复制到自己的子目录里会无限递归（拷一层又一层）
                if dst.starts_with(&src) && src.is_dir() {
                    return respond(400, "application/json; charset=utf-8",
                        err_json("不能把目录复制到它自己里面").as_bytes(), &[]);
                }
                let mut st = CopyStats::default();
                if let Err(e) = copy_tree(&src, &dst, 0, &mut st) {
                    // 复制到一半失败：把已经落地的半个目录清掉，不留垃圾
                    let _ = if dst.is_dir() { std::fs::remove_dir_all(&dst) } else { std::fs::remove_file(&dst) };
                    return respond(500, "application/json; charset=utf-8", err_json(e).as_bytes(), &[]);
                }
                return respond(200, "application/json; charset=utf-8",
                    ok_json(&format!(",\"name\":\"{}\",\"files\":{},\"dirs\":{},\"bytes\":{}",
                        json_esc(&dst_name), st.files, st.dirs, st.bytes)).as_bytes(), &[]);
            }
            // 移动：同一个文件系统里 rename 就是移动（不搬字节）。
            // 跨文件系统（共享根里挂了别的盘）rename 会失败，那时退回复制+删除。
            match std::fs::rename(&src, &dst) {
                Ok(_) => respond(200, "application/json; charset=utf-8",
                    ok_json(&format!(",\"name\":\"{}\"", json_esc(&dst_name))).as_bytes(), &[]),
                Err(e) if e.raw_os_error() == Some(18) => {
                    // EXDEV：跨文件系统。复制过去再删原件。
                    let mut st = CopyStats::default();
                    if let Err(e2) = copy_tree(&src, &dst, 0, &mut st) {
                        let _ = if dst.is_dir() { std::fs::remove_dir_all(&dst) } else { std::fs::remove_file(&dst) };
                        return respond(500, "application/json; charset=utf-8", err_json(e2).as_bytes(), &[]);
                    }
                    let rm = if src.is_dir() { std::fs::remove_dir_all(&src) } else { std::fs::remove_file(&src) };
                    if rm.is_err() {
                        return respond(500, "application/json; charset=utf-8",
                            err_json("已经复制过去了，但删不掉原件（两份都在，请自己看一眼）").as_bytes(), &[]);
                    }
                    respond(200, "application/json; charset=utf-8",
                        ok_json(&format!(",\"name\":\"{}\",\"files\":{},\"dirs\":{},\"bytes\":{}",
                            json_esc(&dst_name), st.files, st.dirs, st.bytes)).as_bytes(), &[])
                }
                Err(e) => respond(500, "application/json; charset=utf-8",
                    err_json(format!("移动失败：{e}")).as_bytes(), &[]),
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
/// 把一个文件按块写出去。**不**整块读进内存：共享根里最大的文件是
/// 733 GB，一次 read() 就是 733 GB 的内存，那一下就把服务打死了。
fn stream_file(s: &mut TcpStream, path: &Path, len: u64) -> std::io::Result<()> {
    let mut f = match std::fs::File::open(path) {
        Ok(f) => f,
        Err(e) => {
            let _ = s.write_all(format!("读不到文件：{e}\n").as_bytes());
            return Err(std::io::Error::other(e.to_string()));
        }
    };
    let mut buf = vec![0u8; 256 * 1024];
    let mut left = len;
    while left > 0 {
        let want = left.min(buf.len() as u64) as usize;
        let n = match f.read(&mut buf[..want]) {
            Ok(n) => n,
            Err(e) => return Err(e),
        };
        if n == 0 {
            break;   // 文件在读的时候变短了：到此为止（头里写的长度比实际多，
                     // 客户端会看到"下载提前结束"，这比编一段假数据诚实）
        }
        s.write_all(&buf[..n])?;
        left -= n as u64;
    }
    Ok(())
}
/// 起服务（前台、由 systemd 管）。监听 0.0.0.0；auth = local 时除登录页与登录接口外都要会话。
pub fn serve(cfg: Cfg, config_path: &str) -> i32 {    match canon_root(&cfg.root) {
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
    let auth_ctx: Option<Arc<AuthCtx>> = match cfg.auth.as_str() {
        "local" => {
            if cfg.users.is_empty() {
                eprintln!(
                    "[nasrs docs] auth = local 但没有配置任何账号（配置里要有 user = 名字:$6$哈希 行）；\
                     现在谁也登录不了。先在终端运行 `nasrs docs hash` 生成哈希。"
                );
            }
            println!("[nasrs docs] 正在生成 RSA 密钥（2048 位，只在内存里，不落盘）…");
            let ctx = Arc::new(AuthCtx::new());
            println!(
                "[nasrs docs] 认证 = local（自研账号密码：账号与口令经 RSA 加密后传输，已配置 {} 个账号）",
                cfg.users.len()
            );
            Some(ctx)
        }
        "none" => None,
        other => {
            // 未知模式不假装生效：如实打印 + 按 none 跑。
            eprintln!("[nasrs docs] 认证模式 {} 未实现，按 none（不认证）跑", other);
            None
        }
    };
    let listener = match TcpListener::bind(("0.0.0.0", cfg.port)) {
        Ok(l) => l,
        Err(e) => {
            eprintln!("[nasrs docs] 端口 {} 监听失败：{e}", cfg.port);
            return 1;
        }
    };
    println!(
        "[nasrs docs] 监听 0.0.0.0:{}（{}）",
        cfg.port,
        if auth_ctx.is_some() { "认证 = local" } else { "没有认证" }
    );
    write_runtime_info(cfg.port);
    for stream in listener.incoming() {
        let Ok(mut s) = stream else { continue };
        let cfg2 = cfg.clone();
        let cp = config_path.to_string();
        let auth2 = auth_ctx.clone();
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
                    let out = respond(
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
                    );
                    let _ = s.write_all(out.head_bytes());
                }
                Incoming::Incomplete => {
                    let out = respond(400, "text/plain", "请求不完整".as_bytes(), &[]);
                    let _ = s.write_all(out.head_bytes());
                }
                Incoming::Ok(req) => {
                    // 写超时给下载放宽：733 GB 的文件要写很久，30 秒的写超时
                    // 会把一次正常的下载掐断。读超时不变（10 秒够读完请求）。
                    let _ = s.set_write_timeout(Some(Duration::from_secs(600)));
                    let out = route_with(&req, &cfg2, &cp, auth2.as_deref());
                    match out {
                        Out::Full(b) => {
                            let _ = s.write_all(&b);
                        }
                        Out::File { head, path, len } => {
                            let _ = s.write_all(&head);
                            let _ = stream_file(&mut s, &path, len);
                        }
                        Out::Tar { head, root } => {
                            let _ = s.write_all(&head);
                            let _ = tar_stream(&mut s, &root);
                        }
                    }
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
    /// 路由的完整响应文本（测试用）。流式的两个变体（File/Tar）在测试里
    /// 只看得到头，所以这里把头和 body 拼起来给断言用。
    fn route_text(req: &Req, cfg: &Cfg, path: &str) -> String {
        let out = route(req, cfg, path);
        String::from_utf8_lossy(out.head_bytes()).to_string()
    }
    fn route_with_text(req: &Req, cfg: &Cfg, path: &str, auth: Option<&AuthCtx>) -> String {
        let out = route_with(req, cfg, path, auth);
        String::from_utf8_lossy(out.head_bytes()).to_string()
    }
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
        // 空名字的话要对着"名字"说：界面把后端的 why 原样显示，
        // "路径里有空段（连续两个 /）"这种说法对用户没有意义
        assert_eq!(
            safe_name("").unwrap_err(),
            "名字是空的",
            "空名字的 why 不能掉进路径那个分支"
        );
        assert_eq!(safe_name("   ").unwrap_err(), "名字是空的", "全空格同样算空名字");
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
    /// 把响应按客户端的做法切开：第一个 \r\n\r\n 之前是头，之后是体。
    /// 切不开就等于"客户端会把体当成头继续读"。
    fn split_head(body: &[u8]) -> (Vec<u8>, Vec<u8>) {
        let sep = body
            .windows(4)
            .position(|w| w == b"\r\n\r\n")
            .expect("响应里找不到 \\r\\n\\r\\n：头没有空行收尾");
        (body[..sep + 4].to_vec(), body[sep + 4..].to_vec())
    }
    /// 响应头必须用空行收尾，带额外头时也必须。
    ///
    /// 这一条是补的债。早先的形状是 `...nosniff\r\n{extra}\r\n`：extra 为空时
    /// 歪打正着得到了空行，一旦带上 Content-Disposition（`dl=1` 下载、/api/tar
    /// 打包），空行就被那条额外头吃掉 —— curl 报 "Nul byte in header"，浏览器
    /// 把下载当坏连接。也就是说**下载按钮在真浏览器里一直是坏的**。
    ///
    /// 为什么以前没测出来：测试只看 head_bytes() 这块字节切片的开头结尾，从来
    /// 不像客户端那样去找 \r\n\r\n。所以这一条故意用"切开"来断言，而不是比字符串。
    #[test]
    fn response_head_always_ends_with_blank_line() {
        // 没有额外头：以前就是靠 extra 为空侥幸通过的
        let o = respond(200, "application/json", b"{\"ok\":true}", &[]);
        let (head, body) = split_head(o.head_bytes());
        assert_eq!(body, b"{\"ok\":true}", "体必须从空行之后开始");
        assert!(String::from_utf8_lossy(&head).ends_with("\r\n\r\n"));
        // 一条额外头：这就是曾经出事的那条路径
        let extra = vec!["Content-Disposition: attachment; filename=\"a.tar\"".to_string()];
        let o = respond(200, "application/x-tar", b"body-bytes", &extra);
        let (head, body) = split_head(o.head_bytes());
        assert_eq!(body, b"body-bytes", "带额外头时体必须紧跟在空行之后");
        let h = String::from_utf8(head).unwrap();
        assert!(
            h.contains("Content-Disposition: attachment; filename=\"a.tar\"\r\n"),
            "额外头要自己带结尾 CRLF：{h:?}"
        );
        // 多条额外头（Set-Cookie + Content-Disposition 这种组合）
        let two = vec!["A: 1".to_string(), "B: 2".to_string()];
        let o = respond(200, "text/plain", b"x", &two);
        let (head, body) = split_head(o.head_bytes());
        assert_eq!(body, b"x");
        let h = String::from_utf8(head).unwrap();
        assert!(h.ends_with("A: 1\r\nB: 2\r\n\r\n"), "额外头的顺序与换行：{h:?}");
    }
    /// 流式的头：不写 Content-Length，但空行一样不能少。
    /// tar 打包时文件还在变，写死长度会对不上，所以它靠关连接收尾。
    #[test]
    fn stream_head_omits_length_but_keeps_blank_line() {
        let h = head_bytes(
            200,
            "application/x-tar",
            None,
            &["Content-Disposition: attachment; filename=\"目录A.tar\"".to_string()],
        );
        assert!(!String::from_utf8_lossy(&h).contains("Content-Length"), "流式不该写死长度");
        assert!(h.ends_with(b"\r\n\r\n"), "流式的头也要空行收尾");
        // 长度给定时要写出来（浏览器靠它显示进度条）
        let g = head_bytes(200, "text/plain", Some(42), &[]);
        assert!(String::from_utf8_lossy(&g).contains("Content-Length: 42\r\n"));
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
        let req_me = Req { method: "GET".into(), path: "/api/me".into(), query: vec![], headers: vec![], body: vec![] };
        let s = route_text(&req_me, &snapshot, p);
        assert!(s.contains("builtin:blue"), "初始读到的应是配置里的值");
        // 把壁纸改成 dark（模拟 /api/wallpaper 落盘后的状态），不改快照
        std::fs::write(
            p,
            "root = /mnt/vol1\nport = 8097\nauth = none\nwallpaper = builtin:dark\n",
        )
        .unwrap();
        let s2 = route_text(&req_me, &snapshot, p);
        assert!(s2.contains("builtin:dark"), "改过配置后必须读到新值（快照还是 blue）: {s2}");
        // 配置里的根不合法时，响应里不能说"合法"
        std::fs::write(p, "root = /home\nport = 8097\nauth = none\n").unwrap();
        let s3 = route_text(&req_me, &snapshot, p);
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
            headers: vec![],
            body: vec![],
        };
        let out = route(&req, &cfg, CONFIG_PATH);
        assert!(out.head_bytes().starts_with(b"HTTP/1.1 200"), "列表本身是 200（错误写在 body 里）");
        assert!(String::from_utf8_lossy(out.head_bytes()).contains("往上走"));
    }
    #[test]
    fn placeholder_auth_is_honest() {
        let cfg = Cfg { root: "/mnt/vol1".into(), port: 8097, auth: "none".into(),
                        wallpaper: "builtin:blue".into(), users: vec![] };
        if canon_root("/mnt/vol1").is_err() { return; }
        let req = Req { method: "POST".into(), path: "/api/login".into(), query: vec![], headers: vec![], body: vec![] };
        let out = route(&req, &cfg, CONFIG_PATH);
        // 401，不是"登录成功"
        assert!(out.head_bytes().starts_with(b"HTTP/1.1 401"));
        let s = String::from_utf8_lossy(out.head_bytes()).to_string();
        assert!(s.contains("没有认证"), "占位必须说清没有认证: {s}");
        // /api/me 的 auth 是 none（前端据此直接显示桌面，不显示登录页）
        let req2 = Req { method: "GET".into(), path: "/api/me".into(), query: vec![], headers: vec![], body: vec![] };
        let s2 = route_text(&req2, &cfg, CONFIG_PATH);
        assert!(s2.contains("\"auth\":\"none\""));
    }
    #[test]
    fn upload_limit_is_reported() {
        let cfg = Cfg { root: "/mnt/vol1".into(), port: 8097, auth: "none".into(),
                        wallpaper: "builtin:blue".into(), users: vec![] };
        if canon_root("/mnt/vol1").is_err() { return; }
        let req = Req { method: "POST".into(), path: "/api/put".into(),
                        query: vec![("d".into(), "".into()), ("name".into(), "x.bin".into())],
                        headers: vec![],
                        body: vec![0u8; MAX_UPLOAD + 1] };
        let out = route(&req, &cfg, CONFIG_PATH);
        assert!(out.head_bytes().starts_with(b"HTTP/1.1 413"));
    }
    // ── 复制 / 移动 / 打包 ─────────────────────────────
    /// 复制一棵子树：目录里的东西都得到，符号链接是"重建链接"不是"跟过去"。
    #[test]
    fn copy_tree_copies_content_and_keeps_links_as_links() {
        let root = test_root("copytree");
        std::fs::create_dir_all(root.join("src/子目录")).unwrap();
        std::fs::write(root.join("src/子目录/文件.txt"), "你好").unwrap();
        std::fs::write(root.join("src/顶层.txt"), "top").unwrap();
        use std::os::unix::fs::symlink;
        let outside = std::env::temp_dir().join("nasrs-copytree-outside");
        std::fs::write(&outside, "不该被拷进来").unwrap();
        let _ = symlink(&outside, root.join("src/链接"));
        let dst = root.join("dst");
        let mut st = CopyStats::default();
        copy_tree(&root.join("src"), &dst, 0, &mut st).unwrap();
        assert_eq!(std::fs::read_to_string(dst.join("子目录/文件.txt")).unwrap(), "你好");
        assert_eq!(std::fs::read_to_string(dst.join("顶层.txt")).unwrap(), "top");
        assert_eq!(st.files, 2);
        assert_eq!(st.dirs, 2);   // dst 自己 + 子目录
        assert_eq!(st.links, 1);
        // 链接还是链接，而且指向没变 —— 不是把链接目标的内容拷进来
        let l = std::fs::symlink_metadata(dst.join("链接")).unwrap();
        assert!(l.file_type().is_symlink(), "链接必须还是链接");
        assert_eq!(std::fs::read_link(dst.join("链接")).unwrap(), outside);
        let _ = std::fs::remove_file(&outside);
        let _ = std::fs::remove_dir_all(&root);
    }
    /// 建议名：重名时给一个不冲突的，且扩展名留在后面。
    #[test]
    fn suggest_name_avoids_collision_and_keeps_extension() {
        let root = test_root("suggest");
        std::fs::write(root.join("a.txt"), "1").unwrap();
        assert_eq!(suggest_name(&root, "b.txt"), "b.txt");
        assert_eq!(suggest_name(&root, "a.txt"), "a (2).txt");
        std::fs::write(root.join("a (2).txt"), "2").unwrap();
        assert_eq!(suggest_name(&root, "a.txt"), "a (3).txt");
        // 没有扩展名的
        std::fs::write(root.join("dir1"), "x").unwrap();
        assert_eq!(suggest_name(&root, "dir1"), "dir1 (2)");
        let _ = std::fs::remove_dir_all(&root);
    }
    /// tar 头：名字、类型、大小、校验和。这些是 tar 能解开的前提。
    #[test]
    fn tar_header_is_well_formed() {
        let h = tar_header("文件.txt", 1234, 1_700_000_000, 0o644, b'0', "");
        // 名字按**字节**写（tar 就是字节协议），中文一个字 3 字节
        assert_eq!(&h[0..10], "文件.txt".as_bytes());
        assert_eq!(h[10], 0, "名字后面要补 NUL");
        assert_eq!(h[156], b'0');
        assert_eq!(&h[257..263], b"ustar\0");
        // size 字段是八进制：1234 = 0o2322，右对齐补 0
        assert_eq!(&h[124..135], b"00000002322");
        assert_eq!(h[135], 0, "八进制字段末尾是 NUL");
        // 校验和：把校验和字段当成空格再求和
        let mut copy = h;
        for x in copy[148..156].iter_mut() {
            *x = b' ';
        }
        let sum: u64 = copy.iter().map(|b| *b as u64).sum();
        let cs = format!("{sum:06o}\0 ");
        assert_eq!(&h[148..156], cs.as_bytes(), "校验和字段必须和算法对得上");
    }
    /// 打包一个真目录：解出来的字节和源文件一致。
    #[test]
    fn tar_stream_packs_real_files() {
        let root = test_root("tarstream");
        std::fs::create_dir_all(root.join("d/子")).unwrap();
        std::fs::write(root.join("d/小文件.txt"), "内容在这").unwrap();
        std::fs::write(root.join("d/子/另一个.bin"), [0u8, 1, 2, 3]).unwrap();
        let mut buf: Vec<u8> = Vec::new();
        tar_stream(&mut buf, &root.join("d")).unwrap();
        // 至少有一个根目录项、两个文件项、两块结尾
        assert!(buf.len() > 4 * TAR_BLOCK, "tar 至少要几块: {}", buf.len());
        assert_eq!(&buf[buf.len() - TAR_BLOCK * 2..], &vec![0u8; TAR_BLOCK * 2][..], "结尾是两个空块");
        // 文件内容原样在里面
        assert!(buf.windows("内容在这".len()).any(|w| w == "内容在这".as_bytes()));
        // 名字在头里
        assert!(buf.windows("小文件.txt".len()).any(|w| w == "小文件.txt".as_bytes()));
        let _ = std::fs::remove_dir_all(&root);
    }
    /// 长名字（>100 字节）要用 GNU 长名块：共享里的中文目录名很容易超。
    #[test]
    fn tar_uses_long_name_blocks_for_long_names() {
        let root = test_root("tarlong");
        let long = "长".repeat(60);   // 180 字节 > 100
        std::fs::create_dir_all(root.join(&long)).unwrap();
        std::fs::write(root.join(&long).join("x.txt"), "x").unwrap();
        let mut buf: Vec<u8> = Vec::new();
        tar_stream(&mut buf, &root).unwrap();
        // '@LongLink' 是 GNU 长名块的标志
        assert!(buf.windows(b"@LongLink".len()).any(|w| w == b"@LongLink"), "长名必须走长名块");
        // 完整名字在长名块里
        assert!(buf.windows(long.len()).any(|w| w == long.as_bytes()), "长名块里必须有完整名字");
        let _ = std::fs::remove_dir_all(&root);
    }
    /// /api/copy 的路由：复制一个文件到另一个目录，源还在（复制不是移动）。
    #[test]
    fn copy_route_copies_and_keeps_source() {
        let root = test_root("copyroute");
        std::fs::create_dir_all(root.join("目标")).unwrap();
        std::fs::write(root.join("源.txt"), "内容").unwrap();
        // canon_root 要求在 /mnt 下，所以这一条用真路径跑（/mnt/vol1 存在才跑）
        let r = canon_root("/mnt/vol1");
        if r.is_err() {
            let _ = std::fs::remove_dir_all(&root);
            return;
        }
        let real = r.unwrap().join(format!("nasrs-test-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&real);
        std::fs::create_dir_all(&real).unwrap();
        std::fs::create_dir_all(real.join("目标")).unwrap();
        std::fs::write(real.join("源.txt"), "内容").unwrap();
        let cfg = Cfg { root: real.to_string_lossy().to_string(), port: 8097,
                        auth: "none".into(), wallpaper: "builtin:blue".into(), users: vec![] };
        let body = format!("{{\"d\":\"\",\"n\":\"{}\",\"t\":\"目标\"}}", "源.txt");
        let req = Req { method: "POST".into(), path: "/api/copy".into(), query: vec![],
                        headers: vec![],
                        body: body.into_bytes() };
        let s = route_text(&req, &cfg, CONFIG_PATH);
        assert!(s.contains("\"ok\":true"), "复制要成功: {s}");
        assert_eq!(std::fs::read_to_string(real.join("目标/源.txt")).unwrap(), "内容");
        assert!(real.join("源.txt").exists(), "复制完源还在");
        // 复制到同一个目录：自动换名，不覆盖
        let body2 = format!("{{\"d\":\"\",\"n\":\"{}\",\"t\":\"\"}}", "源.txt");
        let req2 = Req { method: "POST".into(), path: "/api/copy".into(), query: vec![],
                         headers: vec![],
                         body: body2.into_bytes() };
        let s2 = route_text(&req2, &cfg, CONFIG_PATH);
        assert!(s2.contains("\"ok\":true"), "复制要成功: {s2}");
        assert!(real.join("源 (2).txt").exists(), "重名要自动换名: {s2}");
        assert_eq!(std::fs::read_to_string(real.join("源 (2).txt")).unwrap(), "内容");
        let _ = std::fs::remove_dir_all(&real);
        let _ = std::fs::remove_dir_all(&root);
    }
    /// /api/move 的路由：移动之后源没了，目标在。
    #[test]
    fn move_route_moves_and_removes_source() {
        let r = canon_root("/mnt/vol1");
        if r.is_err() { return; }
        let real = r.unwrap().join(format!("nasrs-test-mv-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&real);
        std::fs::create_dir_all(&real).unwrap();
        std::fs::create_dir_all(real.join("目标")).unwrap();
        std::fs::write(real.join("源.txt"), "内容").unwrap();
        let cfg = Cfg { root: real.to_string_lossy().to_string(), port: 8097,
                        auth: "none".into(), wallpaper: "builtin:blue".into(), users: vec![] };
        let body = "{\"d\":\"\",\"n\":\"源.txt\",\"t\":\"目标\"}";
        let req = Req { method: "POST".into(), path: "/api/move".into(), query: vec![],
                        headers: vec![],
                        body: body.as_bytes().to_vec() };
        let s = route_text(&req, &cfg, CONFIG_PATH);
        assert!(s.contains("\"ok\":true"), "移动要成功: {s}");
        assert!(!real.join("源.txt").exists(), "移动完源没了");
        assert_eq!(std::fs::read_to_string(real.join("目标/源.txt")).unwrap(), "内容");
        // 移到重名的目标上：拒（移动不覆盖任何东西）
        std::fs::write(real.join("源2.txt"), "x").unwrap();
        std::fs::write(real.join("目标/源2.txt"), "y").unwrap();
        let body2 = "{\"d\":\"\",\"n\":\"源2.txt\",\"t\":\"目标\"}";
        let req2 = Req { method: "POST".into(), path: "/api/move".into(), query: vec![],
                         headers: vec![],
                         body: body2.as_bytes().to_vec() };
        let s2 = route_text(&req2, &cfg, CONFIG_PATH);
        assert!(s2.contains("409"), "重名要拒: {s2}");
        assert_eq!(std::fs::read_to_string(real.join("目标/源2.txt")).unwrap(), "y", "目标没被覆盖");
        let _ = std::fs::remove_dir_all(&real);
    }
    /// 越界的源/目标一律拒：护栏跟其它接口是同一套。
    #[test]
    fn copy_route_refuses_paths_outside_root() {
        let r = canon_root("/mnt/vol1");
        if r.is_err() { return; }
        let real = r.unwrap().join(format!("nasrs-test-guard-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&real);
        std::fs::create_dir_all(&real).unwrap();
        let cfg = Cfg { root: real.to_string_lossy().to_string(), port: 8097,
                        auth: "none".into(), wallpaper: "builtin:blue".into(), users: vec![] };
        // 目标目录跑到根外面
        let body = "{\"d\":\"\",\"n\":\"x.txt\",\"t\":\"../../etc\"}";
        let req = Req { method: "POST".into(), path: "/api/copy".into(), query: vec![],
                        headers: vec![],
                        body: body.as_bytes().to_vec() };
        let s = route_text(&req, &cfg, CONFIG_PATH);
        assert!(!s.contains("\"ok\":true"), "越界必须拒: {s}");
        // 名字里带斜杠
        let body2 = "{\"d\":\"\",\"n\":\"a/b\",\"t\":\"\"}";
        let req2 = Req { method: "POST".into(), path: "/api/copy".into(), query: vec![],
                         headers: vec![],
                         body: body2.as_bytes().to_vec() };
        let s2 = route_text(&req2, &cfg, CONFIG_PATH);
        assert!(!s2.contains("\"ok\":true"), "名字带斜杠必须拒: {s2}");
        let _ = std::fs::remove_dir_all(&real);
    }
    /// auth = local（自研账密 + RSA 加密账号口令 + 会话 cookie）整条链路。
    #[test]
    fn runtime_info_text_is_parseable() {
        let t = runtime_info_text(18097, 1234);
        assert_eq!(t, "port=18097\npid=1234\n");
    }
    #[test]
    fn local_auth_rsa_login_and_gate() {
        if canon_root("/mnt/vol1").is_err() {
            return;
        }
        let cfg = Cfg {
            root: "/mnt/vol1".into(),
            port: 8097,
            auth: "local".into(),
            wallpaper: "builtin:blue".into(),
            users: vec![("cody".into(), crypt::hash_password("hunter2 你好"))],
        };
        let ctx = AuthCtx::new();
        let enc = |s: &str| -> String {
            let ct = rsa::encrypt_pkcs1v15(s.as_bytes(), &ctx.key.n, &ctx.key.e).unwrap();
            rsa::b64_encode(&ct)
        };
        let nopath = "/nonexistent/nasrs-auth-test.conf";
        // 未登录：/api/ls 必须 401；/api/me 401 且带 auth=local
        let req_ls = Req { method: "GET".into(), path: "/api/ls".into(), query: vec![],
                           headers: vec![], body: vec![] };
        let out = route_with(&req_ls, &cfg, nopath, Some(&ctx));
        assert!(out.head_bytes().starts_with(b"HTTP/1.1 401"), "未登录不能读目录");
        let req_me = Req { method: "GET".into(), path: "/api/me".into(), query: vec![],
                           headers: vec![], body: vec![] };
        let s = route_with_text(&req_me, &cfg, nopath, Some(&ctx));
        assert!(s.contains("HTTP/1.1 401") && s.contains("\"auth\":\"local\""), "{s}");
        assert!(route_with_text(&req_ls, &cfg, nopath, None).contains("HTTP/1.1 401"),
                "local 模式没有 AuthCtx 时也必须拒");
        // 公钥下发
        let req_pk = Req { method: "GET".into(), path: "/api/pubkey".into(), query: vec![],
                           headers: vec![], body: vec![] };
        let pk = route_with_text(&req_pk, &cfg, nopath, Some(&ctx));
        assert!(pk.contains("\"ok\":true") && pk.contains("\"n\":\"") && pk.contains("\"e\":\""), "{pk}");
        // 口令错 -> 401
        let body_bad = format!("{{\"u\":\"{}\",\"p\":\"{}\"}}", enc("cody"), enc("wrong"));
        let req_bad = Req { method: "POST".into(), path: "/api/login".into(), query: vec![],
                            headers: vec![], body: body_bad.into_bytes() };
        assert!(route_with(&req_bad, &cfg, nopath, Some(&ctx)).head_bytes().starts_with(b"HTTP/1.1 401"));
        // 明文口令（未加密）不能被当成合法密文
        let body_plain = "{\"u\":\"cody\",\"p\":\"hunter2 你好\"}";
        let req_plain = Req { method: "POST".into(), path: "/api/login".into(), query: vec![],
                              headers: vec![], body: body_plain.as_bytes().to_vec() };
        assert!(route_with(&req_plain, &cfg, nopath, Some(&ctx)).head_bytes().starts_with(b"HTTP/1.1 401"));
        // 正确口令 -> 200 + Set-Cookie
        let body_ok = format!("{{\"u\":\"{}\",\"p\":\"{}\"}}", enc("cody"), enc("hunter2 你好"));
        let req_ok = Req { method: "POST".into(), path: "/api/login".into(), query: vec![],
                           headers: vec![], body: body_ok.into_bytes() };
        let ok = route_with(&req_ok, &cfg, nopath, Some(&ctx));
        let head = String::from_utf8_lossy(ok.head_bytes()).to_string();
        assert!(head.starts_with("HTTP/1.1 200"), "登录应成功: {head}");
        assert!(head.contains("Set-Cookie: docs_token="), "要发会话 cookie: {head}");
        assert!(head.contains("HttpOnly"), "cookie 要 HttpOnly: {head}");
        let tok = head.split("docs_token=").nth(1).unwrap().split(';').next().unwrap().to_string();
        assert_eq!(tok.len(), 32, "token 应是 16 字节 hex");
        // 带 cookie：/api/ls 放行、/api/me 给用户名
        let cookie = format!("docs_token={tok}");
        let req_ls2 = Req { method: "GET".into(), path: "/api/ls".into(), query: vec![],
                            headers: vec![("cookie".into(), cookie.clone())], body: vec![] };
        let s2 = route_with_text(&req_ls2, &cfg, nopath, Some(&ctx));
        assert!(s2.contains("HTTP/1.1 200"), "{s2}");
        let req_me2 = Req { method: "GET".into(), path: "/api/me".into(), query: vec![],
                            headers: vec![("cookie".into(), cookie.clone())], body: vec![] };
        let s3 = route_with_text(&req_me2, &cfg, nopath, Some(&ctx));
        assert!(s3.contains("\"user\":\"cody\"") && s3.contains("\"auth\":\"local\""), "{s3}");
        // 注销后 cookie 失效
        let req_lo = Req { method: "POST".into(), path: "/api/logout".into(), query: vec![],
                           headers: vec![("cookie".into(), cookie.clone())], body: vec![] };
        let s4 = route_with_text(&req_lo, &cfg, nopath, Some(&ctx));
        assert!(s4.contains("Max-Age=0"), "{s4}");
        let s5 = route_with_text(&req_ls2, &cfg, nopath, Some(&ctx));
        assert!(s5.contains("HTTP/1.1 401"), "注销后应 401: {s5}");
    }
}
