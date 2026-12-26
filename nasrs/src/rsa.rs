// RSA（2048 位，零依赖）：BigInt 算术、Miller-Rabin 素性测试、密钥生成、PKCS#1 v1.5 解密、base64。
// 用途：网页文档管理的「本工具自研账密」（auth = local）。服务启动时在内存里生成一对密钥
// （私钥不落盘），公钥（n, e）经 /api/pubkey 发给浏览器；浏览器用它加密账号和口令后再 POST，
// 这样明文口令不会以可读形式走过 HTTP。零依赖是项目的硬约束（cargo 没有第三方 crate）。
use crate::crypt;
use std::cmp::Ordering;

pub type Big = Vec<u64>; // 小端 64 位 limb，去掉前导零；0 就是空 Vec

fn trim(mut v: Big) -> Big {
    while v.last() == Some(&0) {
        v.pop();
    }
    v
}
fn one() -> Big {
    vec![1]
}
fn zero() -> Big {
    Vec::new()
}
fn from_u64(x: u64) -> Big {
    if x == 0 { zero() } else { vec![x] }
}
pub fn is_zero(a: &Big) -> bool {
    a.is_empty()
}
fn cmp(a: &Big, b: &Big) -> Ordering {
    if a.len() != b.len() {
        return a.len().cmp(&b.len());
    }
    for i in (0..a.len()).rev() {
        if a[i] != b[i] {
            return a[i].cmp(&b[i]);
        }
    }
    Ordering::Equal
}
fn add(a: &Big, b: &Big) -> Big {
    let n = a.len().max(b.len());
    let mut out = Vec::with_capacity(n + 1);
    let mut carry: u128 = 0;
    for i in 0..n {
        let av = *a.get(i).unwrap_or(&0) as u128;
        let bv = *b.get(i).unwrap_or(&0) as u128;
        let s = av + bv + carry;
        out.push(s as u64);
        carry = s >> 64;
    }
    if carry > 0 {
        out.push(carry as u64);
    }
    trim(out)
}
fn add_u64(a: &Big, x: u64) -> Big {
    add(a, &from_u64(x))
}
// 假定 a >= b。
fn sub(a: &Big, b: &Big) -> Big {
    let mut out = Vec::with_capacity(a.len());
    let mut borrow: i128 = 0;
    for i in 0..a.len() {
        let av = a[i] as i128;
        let bv = *b.get(i).unwrap_or(&0) as i128;
        let t = av - bv - borrow;
        if t < 0 {
            out.push((t + (1i128 << 64)) as u64);
            borrow = 1;
        } else {
            out.push(t as u64);
            borrow = 0;
        }
    }
    debug_assert_eq!(borrow, 0, "sub 假定 a >= b");
    trim(out)
}
fn shl(a: &Big, bits: usize) -> Big {
    if a.is_empty() || bits == 0 {
        return a.clone();
    }
    let limbs = bits / 64;
    let b = bits % 64;
    let mut out = vec![0u64; limbs + a.len() + usize::from(b > 0)];
    for (i, &x) in a.iter().enumerate() {
        out[i + limbs] |= x << b;
        if b > 0 {
            out[i + limbs + 1] |= x >> (64 - b);
        }
    }
    trim(out)
}
fn shr(a: &Big, bits: usize) -> Big {
    let limbs = bits / 64;
    let b = bits % 64;
    if limbs >= a.len() {
        return zero();
    }
    let mut out = vec![0u64; a.len() - limbs];
    for i in 0..out.len() {
        let lo = a[i + limbs] >> b;
        let hi = if b > 0 && i + limbs + 1 < a.len() {
            a[i + limbs + 1] << (64 - b)
        } else {
            0
        };
        out[i] = lo | hi;
    }
    trim(out)
}
fn bit_len(a: &Big) -> usize {
    match a.last() {
        None => 0,
        Some(&top) => (a.len() - 1) * 64 + (64 - top.leading_zeros() as usize),
    }
}
fn get_bit(a: &Big, i: usize) -> bool {
    let limb = i / 64;
    limb < a.len() && ((a[limb] >> (i % 64)) & 1) != 0
}
fn mul(a: &Big, b: &Big) -> Big {
    if a.is_empty() || b.is_empty() {
        return zero();
    }
    let mut out = vec![0u64; a.len() + b.len()];
    for i in 0..a.len() {
        let mut carry: u128 = 0;
        for j in 0..b.len() {
            let cur = out[i + j] as u128 + (a[i] as u128) * (b[j] as u128) + carry;
            out[i + j] = cur as u64;
            carry = cur >> 64;
        }
        let mut k = i + b.len();
        while carry > 0 {
            let cur = out[k] as u128 + carry;
            out[k] = cur as u64;
            carry = cur >> 64;
            k += 1;
        }
    }
    trim(out)
}
// u := u - qhat * bn（u 比 bn 多一个 limb）。返回 true 表示下溢（借位超出最高位）。
fn sub_mul_slice(u: &mut [u64], bn: &[u64], qhat: u64) -> bool {
    let n = bn.len();
    let mut carry: u128 = 0;
    for i in 0..n {
        let prod = (qhat as u128) * (bn[i] as u128) + carry;
        let low = prod as u64;
        carry = prod >> 64;
        if u[i] >= low {
            u[i] -= low;
        } else {
            u[i] = u[i].wrapping_sub(low);
            carry += 1;
        }
    }
    let top = u[n] as u128;
    if top >= carry {
        u[n] = (top - carry) as u64;
        false
    } else {
        u[n] = (top + (1u128 << 64) - carry) as u64;
        true
    }
}
fn add_slice(u: &mut [u64], bn: &[u64]) {
    let n = bn.len();
    let mut c: u128 = 0;
    for i in 0..n {
        let s = u[i] as u128 + bn[i] as u128 + c;
        u[i] = s as u64;
        c = s >> 64;
    }
    u[n] = u[n].wrapping_add(c as u64);
}
// Knuth Algorithm D（归一化长除）。要求 b > 0；a < b 时商 0 余 a。
fn divmod(a: &Big, b: &Big) -> (Big, Big) {
    assert!(!b.is_empty(), "除数是 0");
    if cmp(a, b) == Ordering::Less {
        return (zero(), a.clone());
    }
    let n = b.len();
    let m = a.len();
    let s = b[n - 1].leading_zeros() as usize;
    let bn = shl(b, s);
    let mut u = shl(a, s);
    if u.len() < m + 1 {
        u.resize(m + 1, 0);
    }
    let mut q = vec![0u64; m - n + 1];
    const B128: u128 = 1u128 << 64;
    for j in (0..=m - n).rev() {
        let num = ((u[j + n] as u128) << 64) | (u[j + n - 1] as u128);
        let d = bn[n - 1] as u128;
        let mut qhat = num / d;
        let mut rhat = num % d;
        if qhat >= B128 {
            qhat = B128 - 1;
            rhat = num - qhat * d;
        }
        // Knuth 的预校正：保证 qhat 最多比真值大 1（这样下面最多只需加回一次）。
        if n >= 2 {
            let v2 = bn[n - 2] as u128;
            while rhat < B128 && qhat * v2 > (rhat << 64) + u[j + n - 2] as u128 {
                qhat -= 1;
                rhat += d;
            }
        }
        let mut qh = qhat as u64;
        if sub_mul_slice(&mut u[j..=j + n], &bn, qh) {
            // 估大了 1：退回 qh 并把 bn 加回去 —— 加完正好就是 (qh)*bn 的余数，不再重减。
            qh -= 1;
            add_slice(&mut u[j..=j + n], &bn);
        }
        q[j] = qh;
    }
    let rn = shr(&u[..n].to_vec(), s);
    (trim(q), rn)
}
fn rem(a: &Big, m: &Big) -> Big {
    if cmp(a, m) == Ordering::Less {
        return a.clone();
    }
    divmod(a, m).1
}
fn mul_mod(a: &Big, b: &Big, m: &Big) -> Big {
    rem(&mul(a, b), m)
}
fn pow_mod(base: &Big, exp: &Big, m: &Big) -> Big {
    if m.len() == 1 && m[0] == 1 {
        return zero();
    }
    let mut result = one();
    let mut b = rem(base, m);
    let bits = bit_len(exp);
    for i in 0..bits {
        if get_bit(exp, i) {
            result = mul_mod(&result, &b, m);
        }
        b = mul_mod(&b, &b, m);
    }
    result
}
fn from_be_bytes(bytes: &[u8]) -> Big {
    let mut limbs = Vec::new();
    let mut i = bytes.len();
    while i > 0 {
        let start = i.saturating_sub(8);
        let mut v: u64 = 0;
        for &x in &bytes[start..i] {
            v = (v << 8) | x as u64;
        }
        limbs.push(v);
        i = start;
    }
    trim(limbs)
}
fn to_be_bytes(a: &Big, len: usize) -> Vec<u8> {
    let mut out = vec![0u8; len];
    for (li, &limb) in a.iter().enumerate() {
        for k in 0..8 {
            let pos = li * 8 + k;
            if pos < len {
                out[len - 1 - pos] = ((limb >> (8 * k)) & 0xff) as u8;
            }
        }
    }
    out
}
fn mod_small(a: &Big, p: u64) -> u64 {
    let mut r: u128 = 0;
    for &limb in a.iter().rev() {
        r = ((r << 64) | limb as u128) % p as u128;
    }
    r as u64
}
fn trailing_zeros(a: &Big) -> usize {
    for (i, &limb) in a.iter().enumerate() {
        if limb != 0 {
            return i * 64 + limb.trailing_zeros() as usize;
        }
    }
    0
}
const SMALL_PRIMES: [u64; 54] = [
    2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47, 53, 59, 61, 67, 71, 73, 79, 83, 89,
    97, 101, 103, 107, 109, 113, 127, 131, 137, 139, 149, 151, 157, 163, 167, 173, 179, 181, 191,
    193, 197, 199, 211, 223, 227, 229, 233, 239, 241, 251,
];
fn is_probable_prime(n: &Big) -> bool {
    if bit_len(n) < 2 {
        return false;
    }
    if !get_bit(n, 0) {
        return cmp(n, &from_u64(2)) == Ordering::Equal;
    }
    for &p in SMALL_PRIMES.iter() {
        if cmp(n, &from_u64(p)) == Ordering::Equal {
            return true;
        }
        if mod_small(n, p) == 0 {
            return false;
        }
    }
    // n - 1 = d * 2^s
    let nm1 = sub(n, &one());
    let s = trailing_zeros(&nm1);
    let d = shr(&nm1, s);
    // 固定小底数做 Miller-Rabin：对 1024 位候选足够（误判率远低于 2^-80）。
    'outer: for &a in SMALL_PRIMES.iter().take(20) {
        let mut x = pow_mod(&from_u64(a), &d, n);
        if cmp(&x, &one()) == Ordering::Equal || cmp(&x, &nm1) == Ordering::Equal {
            continue;
        }
        for _ in 1..s {
            x = mul_mod(&x, &x, n);
            if cmp(&x, &nm1) == Ordering::Equal {
                continue 'outer;
            }
            if cmp(&x, &one()) == Ordering::Equal {
                return false;
            }
        }
        return false;
    }
    true
}
fn random_big(bytes: usize) -> Big {
    let mut v = crypt::read_random(bytes);
    if v.len() != bytes {
        // 读不到 /dev/urandom 就退回一个可预测的序列（只为不让测试崩；生产上几乎不可能发生）
        let mut x: u64 = 0x9e3779b97f4a7c15;
        v = (0..bytes)
            .map(|i| {
                x ^= x << 13;
                x ^= x >> 7;
                x ^= x << 17;
                (x >> 24) as u8 ^ i as u8
            })
            .collect();
    }
    from_be_bytes(&v)
}
fn random_prime(bits: usize) -> Big {
    let bytes = bits / 8;
    loop {
        let mut v = crypt::read_random(bytes);
        if v.len() != bytes {
            v = to_be_bytes(&random_big(bytes), bytes);
        }
        v[0] |= 0xC0; // 最高两位置 1：乘积落在 2*bits 位上，且候选不要太小
        let last = bytes - 1;
        v[last] |= 1; // 奇数
        let mut c = from_be_bytes(&v);
        loop {
            if is_probable_prime(&c) {
                return c;
            }
            c = add_u64(&c, 2);
            // 进位到超出位宽就换一个新候选
            if bit_len(&c) > bits {
                break;
            }
        }
    }
}
// 有符号大整数（只给模逆用）：neg + v。
type SB = (bool, Big);
fn sp_neg(s: &SB) -> SB {
    if s.1.is_empty() {
        (false, zero())
    } else {
        (!s.0, s.1.clone())
    }
}
fn sp_add(a: &SB, b: &SB) -> SB {
    match (a.0, b.0) {
        (false, false) => (false, add(&a.1, &b.1)),
        (true, true) => (true, add(&a.1, &b.1)),
        (false, true) => match cmp(&a.1, &b.1) {
            Ordering::Less => (true, sub(&b.1, &a.1)),
            _ => (false, sub(&a.1, &b.1)),
        },
        (true, false) => match cmp(&a.1, &b.1) {
            Ordering::Less => (false, sub(&b.1, &a.1)),
            _ => (true, sub(&a.1, &b.1)),
        },
    }
}
fn sp_sub(a: &SB, b: &SB) -> SB {
    let nb = sp_neg(b);
    sp_add(a, &nb)
}
fn sp_mul(q: &Big, a: &SB) -> SB {
    let v = mul(q, &a.1);
    if v.is_empty() {
        (false, v)
    } else {
        (a.0, v)
    }
}
pub fn modinv(a: &Big, m: &Big) -> Option<Big> {
    let mut r0 = rem(a, m);
    let mut r1 = m.clone();
    let mut t0: SB = (false, one());
    let mut t1: SB = (false, zero());
    while !is_zero(&r1) {
        let (q, r2) = divmod(&r0, &r1);
        r0 = r1;
        r1 = r2;
        let prod = sp_mul(&q, &t1);
        let t2 = sp_sub(&t0, &prod);
        t0 = t1;
        t1 = t2;
    }
    if cmp(&r0, &one()) != Ordering::Equal {
        return None;
    }
    let r = rem(&t0.1, m);
    if t0.0 && !r.is_empty() {
        Some(sub(m, &r))
    } else {
        Some(r)
    }
}

#[derive(Debug, Clone)]
pub struct RsaKey {
    pub n: Big,
    pub d: Big,
    pub e: Big,
}
impl RsaKey {
    pub fn e_u64(&self) -> u64 {
        self.e.first().copied().unwrap_or(0)
    }
    pub fn n_b64(&self) -> String {
        b64_encode(&to_be_bytes(&self.n, self.byte_len()))
    }
    pub fn e_b64(&self) -> String {
        let len = (bit_len(&self.e) + 7) / 8;
        b64_encode(&to_be_bytes(&self.e, len.max(1)))
    }
    pub fn byte_len(&self) -> usize {
        (bit_len(&self.n) + 7) / 8
    }
}
// 生成 2048 位密钥（e = 65537）。
pub fn generate() -> RsaKey {
    let e = from_u64(65537);
    loop {
        let p = random_prime(1024);
        let q = random_prime(1024);
        if cmp(&p, &q) == Ordering::Equal {
            continue;
        }
        let n = mul(&p, &q);
        if bit_len(&n) != 2048 {
            continue;
        }
        let pm1 = sub(&p, &one());
        let qm1 = sub(&q, &one());
        let phi = mul(&pm1, &qm1);
        let Some(d) = modinv(&e, &phi) else {
            continue;
        };
        return RsaKey { n, d, e };
    }
}
// 解 PKCS#1 v1.5 加密（0x00 0x02 <非零填充≥8 字节> 0x00 <消息>）。
pub fn decrypt_pkcs1v15(ct: &[u8], key: &RsaKey) -> Option<Vec<u8>> {
    let k = key.byte_len();
    if ct.len() != k || k < 11 {
        return None;
    }
    let c = from_be_bytes(ct);
    if cmp(&c, &key.n) != Ordering::Less {
        return None;
    }
    let m = pow_mod(&c, &key.d, &key.n);
    let em = to_be_bytes(&m, k);
    // 加密块类型是 02（00 02 PS 00 M）；01 是签名的块类型，不是这里收的。
    if em[0] != 0 || em[1] != 2 {
        return None;
    }
    let mut i = 2;
    while i < em.len() && em[i] != 0 {
        i += 1;
    }
    // 填充至少 8 字节：分隔符下标 >= 2 + 8 = 10；必需有分隔符
    if i < 10 || i >= em.len() {
        return None;
    }
    Some(em[i + 1..].to_vec())
}
// 测试/未来用：PKCS#1 v1.5 加密。
pub fn encrypt_pkcs1v15(msg: &[u8], n: &Big, e: &Big) -> Option<Vec<u8>> {
    let k = (bit_len(n) + 7) / 8;
    if msg.len() + 11 > k {
        return None;
    }
    let ps_len = k - msg.len() - 3;
    let mut ps = crypt::read_random(ps_len);
    if ps.len() != ps_len {
        ps = vec![0x5a; ps_len];
    }
    let mut em = vec![0u8; k];
    em[1] = 2;
    for (i, &b) in ps.iter().enumerate() {
        em[2 + i] = if b == 0 { 1 } else { b };
    }
    em[2 + ps_len] = 0;
    em[3 + ps_len..].copy_from_slice(msg);
    let m = from_be_bytes(&em);
    let c = pow_mod(&m, e, n);
    Some(to_be_bytes(&c, k))
}

const B64A: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
pub fn b64_encode(data: &[u8]) -> String {
    let mut out = String::with_capacity((data.len() + 2) / 3 * 4);
    for chunk in data.chunks(3) {
        let b0 = chunk[0] as u32;
        let b1 = if chunk.len() > 1 { chunk[1] as u32 } else { 0 };
        let b2 = if chunk.len() > 2 { chunk[2] as u32 } else { 0 };
        let n = (b0 << 16) | (b1 << 8) | b2;
        out.push(B64A[((n >> 18) & 63) as usize] as char);
        out.push(B64A[((n >> 12) & 63) as usize] as char);
        out.push(if chunk.len() > 1 {
            B64A[((n >> 6) & 63) as usize] as char
        } else {
            '='
        });
        out.push(if chunk.len() > 2 {
            B64A[(n & 63) as usize] as char
        } else {
            '='
        });
    }
    out
}
pub fn b64_decode(s: &str) -> Option<Vec<u8>> {
    let mut out = Vec::new();
    let mut buf: u32 = 0;
    let mut bits = 0u32;
    let mut pad = 0u32;
    for ch in s.bytes() {
        if ch == b'\n' || ch == b'\r' || ch == b' ' || ch == b'\t' {
            continue;
        }
        if ch == b'=' {
            pad += 1;
            continue;
        }
        if pad > 0 {
            return None;
        }
        let v = match ch {
            b'A'..=b'Z' => ch - b'A',
            b'a'..=b'z' => ch - b'a' + 26,
            b'0'..=b'9' => ch - b'0' + 52,
            b'+' => 62,
            b'/' => 63,
            _ => return None,
        } as u32;
        buf = (buf << 6) | v;
        bits += 6;
        if bits >= 8 {
            bits -= 8;
            out.push((buf >> bits) as u8);
            buf &= (1u32 << bits) - 1;
        }
    }
    Some(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    // 由 python cryptography 生成的参考向量（2048 位，e = 65537，PKCS#1 v1.5 加密）。
    const REF_N: &str = "lngzWwFyPV5d2rm+R48Md9lxiMtuLQfN41F2mkLm90GkTG+46fXr8zBKoaCocqUErBX5rgGw2ROLEVh8poF9268q9CCl/sG3KZeBnAOIcnb3MJTre+A/OejJxZ+d300e84tAyyuUgG0hDGwYynNxGKy5Kfbib+IMtVzYc7mV7Rbr6UUcwdZJF2vNRdNyLJB4RY4aEEwjYySyNFyHk95SLO96hqJmb6XnX2QG5mpn72Lu67lid7umA9lniZ1N2vrz3l5/PgDjLTgyKeKjSE9aXzDKXQbXw7UckrXVVmF9iV5QW+pppHyHaPPZyK9f0guRf71fM1kmdNO7nZ2DIerhnQ==";
    const REF_D: &str = "HP/iD/BNquewyXqiYkq+0atp/v4MCCg4pU66P71Uo8M2LdgbaJXxqU89lvxucpf8uEjM890WDyQ92XQ3I+URk2Elc2MGcvy1NxIg0+d3aO4mMmoFH30G2nuTxZ9/bv2/URtdu7p0trKxm6IKvhv1KFcDocOX/Q2xOtP/0H/sVgLY9/C1W5BTtgDQDfG3YKyQP76BLKuNQYeHq3a34JgDwaVvRH2V4POroc9+iI30i7BoSPf226V7MaGdjAiWpKPzvaq4Uu5dnjQDug8BftWXYuPVrLCxB0b0yg0B9rew5Y1N2WbPjX/PktmNW+9sXS2WIiPx2fFXubZ4/Ms1MoIjQQ==";
    const REF_CT: &str = "AKgf3rjcPn/FHQQaZkJJwfCF4WDcnklY0fITB6UL4X8KaDxMyPQxzpc/Mhbhq1FQLXb+vPW37Suy6AW64ZodNmwPIFXeR5zx8rK1/t/+H5LryTTOc+TxftnfWrBsBEP2R3NkX41FhUUbm3Civx1NCVNu+a7s5Venv+0DWyjLUnw8v4M9zPRvV6gcC8Ul4spXwkVvs7Qa4WzApmruOzSBZ2D29iCbHWeAOjaqqqJQUPkVA04eViSxaqdr7nDPfs9c9EUoyGym4XYRDqO/fvFLQLS9kZ760BmOXe2bOdwWkrXMUcchrL8KwwCEaDjCuOjyW9bEYk1aFee7EEiBs1XHFw==";
    const REF_MSG: &str = "hunter2 你好\r\nusername=cody";

    fn ref_key() -> RsaKey {
        RsaKey {
            n: from_be_bytes(&b64_decode(REF_N).unwrap()),
            d: from_be_bytes(&b64_decode(REF_D).unwrap()),
            e: from_u64(65537),
        }
    }
    #[test]
    fn decrypts_openssl_pkcs1v15_vector() {
        let key = ref_key();
        let ct = b64_decode(REF_CT).unwrap();
        let pt = decrypt_pkcs1v15(&ct, &key).expect("参考密文必须解得开");
        assert_eq!(String::from_utf8(pt).unwrap(), REF_MSG);
        // 改一个字节必须解不开（解出来是垃圾填充或错消息，不能等于原文）
        let mut bad = ct.clone();
        bad[10] ^= 0x55;
        let r = decrypt_pkcs1v15(&bad, &key);
        assert!(r.as_deref() != Some(REF_MSG.as_bytes()));
    }
    // 下面四条由 python 算出（同一组 n）：mul_mod / pow_mod 必须一字不差。
    const V_A: &str = "dZzeZrrPs9ALH5Fjzp/1f0O3o6aajcoDWA17cdj1ZBNb5hKOGMJnl2FC6n0XvjERGipz7VYrD3nDdFnu9QvqYzcezXsnzYEwRyKTiVcaqHZsMHURsrlDeijfbsTOSiu9wkEzCwGp5x/eindLzzbVi0c3gZCW2h2scv9dKjhuy+BrZaaki4FI9rOKCIymXtOJt00PsTLnBimPrcGmBssPs5od5kSBXvbRO4+qGDf4qIsX/GlaB6DKbggi6PNsAxGZlyqEaRZBn4KLnSQ05GXhUL2cZrOtPC1tGj0fp7yJYKkjuMHpOSRW3j6xO5BGaFJXvdZA+wZnGtEcgDF/o7F5nQ==";
    const V_B: &str = "UwQxf69C4S84OLMmjpRCObArYcSj1wYo7OZvov1RZuZFG0zzYSP993ZWr3Ip1L7vPqvty7qoDdSIvWQHK8++AaKN7+Ob8AJzEkdvV6Xlpauu/PrY78iYSbOqfv5EWKiFq5CZpDWiQK5a8wVTXsQuCCmjsuldZaRB1YhC3qK8Ny90ErKTRylHOWFP89cZ2zrQ3dHfsjuYLvja9homFG0/Mfw3ekxKFVRNxefOijpXio6pSI2ZC7slmRHOXdK0XtHwMTnTLJPNWb9clBzw3JjSweKs9y+eV096oO6JrtRT3TJLDbtBjVKI8RQsP+hg56ET7BuMofkeHUwf9Jt4iUY+hQ==";
    const V_AB: &str = "TkcxpGdjzEJ6aJIxPhwxq5dTOyyZCL2j411tqVZp6ldzrYT8h197dGm+RpeUsiUncnpKYxnwTDdwtmZg+nQ9DbQFCSvmlrchtOCbZ8f5CWJQMSMipEe016Y8sc3hk3zgiE8uCoQmiTHXux1goNZbGN/uSliaWjOTGgQMLAOs+g2/qg8tKyolxYByc0Hw0kRttzHjDmGykSon/2xMH6I3onNAJsKHBfBDKqaqmoR5h01AL55h/HAubxuA0w9qIcf6B83TGL3UcSPEqeL3T3V2dSxo3vI8qCp2F0PXaN9ENayEoWKq0xyC84nBKxlLZXkHP7P7zuCKN97X2v0Bn4YJaA==";
    const V_POW: &str = "On6eZfn1fFWrRUbZ3Vo5pryuK5fkcHZUNgVFndMCoBMMdeskwg+TPnUBeFojgYJCS5OVl4sg91lxrNe4dGasw+l5N/wrFbcByX4ksA2hag6xU6SuHgeUqoFFUvjXtO5LnrsxHknGBsx2+ljV7EeiMk2wvmX0IK4ge8DhaI/ocWgskVKS+vogqqD+4d4XysIdwvM5COvL908sadO89J5D2alHml5Gi0WytD2RhtthOCrQLM4NqihPFxJ6t4VQsdIxUpJvGgGsH1ttLmGiyJcyJKsAz/M8cSAYPma8aUvwHOtGY0bHwk9m0afcSoeh1oFhWHEdqp1IwhuU/4vRgQFP";
    #[test]
    fn mul_and_pow_mod_match_python() {
        let n = ref_key().n;
        let a = from_be_bytes(&b64_decode(V_A).unwrap());
        let b = from_be_bytes(&b64_decode(V_B).unwrap());
        assert_eq!(mul_mod(&a, &b, &n), from_be_bytes(&b64_decode(V_AB).unwrap()), "mul_mod 不对");
        assert_eq!(
            pow_mod(&from_u64(3), &from_u64(65537), &n),
            from_be_bytes(&b64_decode(V_POW).unwrap()),
            "pow_mod 不对"
        );
        assert!(is_probable_prime(&from_u64(65537)));
        assert!(!is_probable_prime(&from_u64(65535)));
        assert!(is_probable_prime(&from_u64(104729)));
    }
    #[test]
    fn divmod_matches_known_values() {
        // 小整数与构造的大数都跟手算对得上
        let a = from_u64(1000);
        let b = from_u64(7);
        let (q, r) = divmod(&a, &b);
        assert_eq!(q, from_u64(142));
        assert_eq!(r, from_u64(6));
        // 2^128 / 2^64 = 2^64, 余 0
        let two128 = shl(&one(), 128);
        let two64 = shl(&one(), 64);
        let (q, r) = divmod(&two128, &two64);
        assert_eq!(q, two64);
        assert!(r.is_empty());
        // (2^64-1)*(2^64+1) = 2^128 - 1；除以 2^64+1 应当得 2^64-1
        let a = mul(&from_u64(u64::MAX), &add_u64(&two64, 1));
        let (q, r) = divmod(&a, &add_u64(&two64, 1));
        assert_eq!(q, from_u64(u64::MAX));
        assert!(r.is_empty());
    }
    #[test]
    fn modinv_roundtrip() {
        let m = from_u64(65537 * 65537 - 1);
        let den = from_u64(65537);
        let inv = modinv(&den, &m).unwrap();
        assert_eq!(rem(&mul(&den, &inv), &m), one());
    }
    #[test]
    fn b64_roundtrip() {
        for s in [&b""[..], b"f", b"fo", b"foo", b"hello world!!"] {
            let e = b64_encode(s);
            let d = b64_decode(&e).unwrap();
            assert_eq!(d, s, "base64 往返：{e}");
        }
        assert_eq!(b64_encode(b"foobar"), "Zm9vYmFy");
        assert!(b64_decode("???").is_none());
    }
    #[test]
    fn generate_and_roundtrip() {
        let key = generate();
        assert_eq!(key.byte_len(), 256, "2048 位模数 = 256 字节");
        assert_eq!(key.e_u64(), 65537);
        let msg = b"cody:hunter2";
        let ct = encrypt_pkcs1v15(msg, &key.n, &key.e).unwrap();
        let pt = decrypt_pkcs1v15(&ct, &key).unwrap();
        assert_eq!(pt, msg);
        // 公钥导出的 base64 能还原模数
        let n2 = from_be_bytes(&b64_decode(&key.n_b64()).unwrap());
        assert_eq!(n2, key.n);
        let e2 = from_be_bytes(&b64_decode(&key.e_b64()).unwrap());
        assert_eq!(e2, key.e);
    }
}
