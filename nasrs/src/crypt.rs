// SHA-512 crypt（`$6$`，Drepper 的公开算法）。用途：文档服务的「跟随系统账密」要验 /etc/shadow 里的哈希。
use crate::sha512::Sha512;
const B64: [u8; 64] = *b"./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
const PREFIX: &str = "$6$";
const ROUNDS_DEFAULT: usize = 5000;
const ROUNDS_MIN: usize = 1000;
const ROUNDS_MAX: usize = 999_999_999;
const SALT_LEN_MAX: usize = 16;
const GROUPS: [(usize, usize, usize); 21] = [
    (0, 21, 42), (22, 43, 1), (44, 2, 23), (3, 24, 45), (25, 46, 4), (47, 5, 26),
    (6, 27, 48), (28, 49, 7), (50, 8, 29), (9, 30, 51), (31, 52, 10), (53, 11, 32),
    (12, 33, 54), (34, 55, 13), (56, 14, 35), (15, 36, 57), (37, 58, 16), (59, 17, 38),
    (18, 39, 60), (40, 61, 19), (62, 20, 41),
];
fn b64_from_24bit(out: &mut String, v2: u8, v1: u8, v0: u8, cnt: usize) {
    let mut value = (v2 as u32) << 16 | (v1 as u32) << 8 | v0 as u32;
    for _ in 0..cnt {
        out.push(B64[(value & 0x3f) as usize] as char);
        value >>= 6;
    }
}
// 把 salt 规格拆成（salt 串，轮数）。照 glibc：`$6$` 可省、`rounds=N$` 可省、 salt 到第一个 `$` 为止、最多 16 字符。
fn split_salt(spec: &str) -> (String, usize, bool) {
    let mut s = spec;
    if s.starts_with(PREFIX) {
        s = &s[PREFIX.len()..];
    }
    let mut rounds = ROUNDS_DEFAULT;
    let mut custom = false;
    if s.starts_with("rounds=") {
        let rest = &s["rounds=".len()..];
        if let Some(i) = rest.find('$') {
            if let Ok(n) = rest[..i].parse::<usize>() {
                rounds = n.clamp(ROUNDS_MIN, ROUNDS_MAX);
                custom = true;
                s = &rest[i + 1..];
            }
        }
    }
    let salt: String = s.chars().take(SALT_LEN_MAX).collect();
    let salt = match salt.find('$') {
        Some(i) => salt[..i].to_string(),
        None => salt,
    };
    (salt, rounds, custom)
}
// 循环把 src 填满 len 字节（P/S 序列的"按长度循环取字节"）。
fn cycle(src: &[u8], len: usize) -> Vec<u8> {
    if src.is_empty() || len == 0 {
        return Vec::new();
    }
    let mut out = Vec::with_capacity(len);
    let mut i = 0;
    while out.len() < len {
        out.push(src[i]);
        i += 1;
        if i == src.len() {
            i = 0;
        }
    }
    out
}
// 算 `$6$<salt>$<hash>`。key 是口令，spec 是 salt（可带 `$6$` 前缀与 rounds=）。
pub fn crypt_sha512(key: &str, spec: &str) -> String {
    let (salt, rounds, custom) = split_salt(spec);
    let keyb = key.as_bytes();
    let saltb = salt.as_bytes();
    let key_len = keyb.len();
    let salt_len = saltb.len();
    let mut ctx = Sha512::new();
    ctx.update(keyb);
    ctx.update(saltb);
    let mut alt = Sha512::new();
    alt.update(keyb);
    alt.update(saltb);
    alt.update(keyb);
    let b = alt.finish();
    let mut cnt = key_len;
    while cnt > 64 {
        ctx.update(&b);
        cnt -= 64;
    }
    ctx.update(&b[..cnt]);
    cnt = key_len;
    while cnt > 0 {
        if cnt & 1 != 0 {
            ctx.update(&b);
        } else {
            ctx.update(keyb);
        }
        cnt >>= 1;
    }
    let a = ctx.finish();
    let mut pctx = Sha512::new();
    for _ in 0..key_len {
        pctx.update(keyb);
    }
    let p_bytes = cycle(&pctx.finish(), key_len);
    let mut sctx = Sha512::new();
    for _ in 0..(16 + a[0] as usize) {
        sctx.update(saltb);
    }
    let s_bytes = cycle(&sctx.finish(), salt_len);
    let mut a = a;
    for i in 0..rounds {
        let mut c = Sha512::new();
        if i & 1 != 0 {
            c.update(&p_bytes);
        } else {
            c.update(&a);
        }
        if i % 3 != 0 {
            c.update(&s_bytes);
        }
        if i % 7 != 0 {
            c.update(&p_bytes);
        }
        if i & 1 != 0 {
            c.update(&a);
        } else {
            c.update(&p_bytes);
        }
        a = c.finish();
    }
    let mut out = String::new();
    out.push_str(PREFIX);
    if custom {
        out.push_str(&format!("rounds={}{}", rounds, "$"));
    }
    out.push_str(&salt);
    out.push('$');
    for (i, j, k) in GROUPS.iter() {
        b64_from_24bit(&mut out, a[*i], a[*j], a[*k], 4);
    }
    b64_from_24bit(&mut out, 0, 0, a[63], 2);
    out
}
// 逐字符比（长度不等直接 false：长度本身就是公知的，不泄露口令）。
pub fn const_eq(a: &str, b: &str) -> bool {
    if a.len() != b.len() {
        return false;
    }
    let mut diff = 0u8;
    for (x, y) in a.bytes().zip(b.bytes()) {
        diff |= x ^ y;
    }
    diff == 0
}
// 验口令。hash 是 shadow 里那一格的原样。返回 Err 是"这一种哈希不支持"，不是"密码不对" —— 界面上要说的是两句不同的话。
pub fn verify(password: &str, hash: &str) -> Result<bool, String> {
    if hash.is_empty() {
        return Err("这一格是空的（没有口令）".to_string());
    }
    if !hash.starts_with('$') {
        return Err(if hash.starts_with('*') || hash.starts_with('!') {
            "这一格是锁住的（shadow 里是 * 或 !），不是哈希".to_string()
        } else {
            "这一格不是哈希（DES 旧格式已废弃）".to_string()
        });
    }
    if !hash.starts_with(PREFIX) {
        let kind = hash.split('$').next().unwrap_or("").to_string();
        return Err(format!(
            "这一种的哈希我不算：{}（本程序只实现 $6$ SHA-512）",
            if kind.is_empty() { "未知" } else { &kind }
        ));
    }
    let spec = &hash[PREFIX.len()..];
    let recomputed = crypt_sha512(password, spec);
    Ok(const_eq(&recomputed, hash))
}
// 造一个新哈希（生成 16 字符 salt + 算）。
pub fn hash_password(password: &str) -> String {
    crypt_sha512(password, &random_salt())
}
// 16 字符 salt，字符集是 crypt 的 b64 表，随机源是 /dev/urandom。
pub fn random_salt() -> String {
    let bytes = read_random(16);
    bytes.iter().map(|b| B64[(*b as usize) & 0x3f] as char).collect()
}
pub fn read_random(n: usize) -> Vec<u8> {
    use std::io::Read;
    let mut f = match std::fs::File::open("/dev/urandom") {
        Ok(f) => f,
        Err(_) => return Vec::new(),
    };
    let mut v = vec![0u8; n];
    if f.read_exact(&mut v).is_err() {
        return Vec::new();
    }
    v
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn matches_openssl_vector_1() {
        assert_eq!(
            crypt_sha512("hello123", "abcdefghij012345"),
            "$6$abcdefghij012345$tjMNroAciCTeP.kOrNcA0d1P8vviI2Twhkzb8q2YCdMDSi6kJXSeAUywdfV./c//9N9jlQjEzyv8tbeRd9UUz0"
        );
    }
    #[test]
    fn matches_openssl_vector_2() {
        assert_eq!(
            crypt_sha512("correct horse battery staple", "XYZ1234567890123"),
            "$6$XYZ1234567890123$C.g8d9Lcgx9cJDFoXsrabF5XhWpJolqiU2XQB0axERuEhvEWUEeANETmTa4OQOmJy0GbvlnRei7KlZDF6r2Rt0"
        );
    }
    #[test]
    fn matches_openssl_utf8_password() {
        assert_eq!(
            crypt_sha512("你好 pass", "Q45RsHoeu.25wKzM"),
            "$6$Q45RsHoeu.25wKzM$8lGRLB6M21CrfkTtF.pcAstEwksBux4tlOUs15d3z3auDwEMcsQ0Ns8m2TzThFOPB6fNogWKFxMLqcgHsSaMC/"
        );
    }
    #[test]
    fn verify_roundtrip() {
        let h = hash_password("hunter2 你好");
        assert!(h.starts_with("$6$"));
        assert!(verify("hunter2 你好", &h).unwrap());
        assert!(!verify("hunter2 你好!", &h).unwrap());
        assert!(verify("", &h).unwrap() == false);
    }
    #[test]
    fn other_hash_kinds_are_not_faked() {
        assert!(verify("x", "$1$abc$def").is_err());
        assert!(verify("x", "$2b$12$abc").is_err());
        assert!(verify("x", "$5$abc$def").is_err());
        assert!(verify("x", "*").is_err());
        assert!(verify("x", "!!").is_err());
        assert!(verify("x", "").is_err());
    }
    #[test]
    fn rounds_prefix_is_parsed() {
        let (salt, rounds, custom) = split_salt("$6$rounds=10000$abcdefghij012345");
        assert_eq!(salt, "abcdefghij012345");
        assert_eq!(rounds, 10000);
        assert!(custom);
        let (_, r, _) = split_salt("$6$rounds=1$abcdefghij012345");
        assert_eq!(r, ROUNDS_MIN);
        let (_, r, _) = split_salt("$6$rounds=999999999999$abcdefghij012345");
        assert_eq!(r, ROUNDS_MAX);
    }
    #[test]
    fn salt_chars_are_crypt_alphabet() {
        let s = random_salt();
        assert_eq!(s.len(), 16);
        for c in s.chars() {
            assert!(B64.contains(&(c as u8)), "salt 里有表外字符: {}", c);
        }
    }
    #[test]
    fn const_eq_basics() {
        assert!(const_eq("abc", "abc"));
        assert!(!const_eq("abc", "abd"));
        assert!(!const_eq("abc", "abcd"));
    }
}
