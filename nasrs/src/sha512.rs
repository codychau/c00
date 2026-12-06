//! SHA-512（FIPS 180-2:5.3）。
//!
//! 为什么手写：本 crate 的 dependencies 是空的（Cargo.toml 的注释写了理由 ——
//! 可靠性来自"能审计"，拉进 hash 库会让一次 `cargo update` 改变认证行为）。
//! 这一份只实现 SHA-512：crypt 那一层只认 `$6$`，其它前缀（`$1$` MD5、`$2b$`
//! bcrypt、`$y$` scrypt）如实回"这一种不支持"，不假装算得出，也不退回弱哈希。
//!
//! K 表与 IV 照 FIPS 表（对照 glibc crypt/sha512.c 的常量逐字搬）。测试向量是
//! 这台机器上 `openssl dgst -sha512` 真算出来的，不是凭记忆写的。

pub struct Sha512 {
    h: [u64; 8],
    buf: Vec<u8>,
    total: u128,
}

const K: [u64; 80] = [
    0x428a2f98d728ae22, 0x7137449123ef65cd, 0xb5c0fbcfec4d3b2f, 0xe9b5dba58189dbbc,
    0x3956c25bf348b538, 0x59f111f1b605d019, 0x923f82a4af194f9b, 0xab1c5ed5da6d8118,
    0xd807aa98a3030242, 0x12835b0145706fbe, 0x243185be4ee4b28c, 0x550c7dc3d5ffb4e2,
    0x72be5d74f27b896f, 0x80deb1fe3b1696b1, 0x9bdc06a725c71235, 0xc19bf174cf692694,
    0xe49b69c19ef14ad2, 0xefbe4786384f25e3, 0x0fc19dc68b8cd5b5, 0x240ca1cc77ac9c65,
    0x2de92c6f592b0275, 0x4a7484aa6ea6e483, 0x5cb0a9dcbd41fbd4, 0x76f988da831153b5,
    0x983e5152ee66dfab, 0xa831c66d2db43210, 0xb00327c898fb213f, 0xbf597fc7beef0ee4,
    0xc6e00bf33da88fc2, 0xd5a79147930aa725, 0x06ca6351e003826f, 0x142929670a0e6e70,
    0x27b70a8546d22ffc, 0x2e1b21385c26c926, 0x4d2c6dfc5ac42aed, 0x53380d139d95b3df,
    0x650a73548baf63de, 0x766a0abb3c77b2a8, 0x81c2c92e47edaee6, 0x92722c851482353b,
    0xa2bfe8a14cf10364, 0xa81a664bbc423001, 0xc24b8b70d0f89791, 0xc76c51a30654be30,
    0xd192e819d6ef5218, 0xd69906245565a910, 0xf40e35855771202a, 0x106aa07032bbd1b8,
    0x19a4c116b8d2d0c8, 0x1e376c085141ab53, 0x2748774cdf8eeb99, 0x34b0bcb5e19b48a8,
    0x391c0cb3c5c95a63, 0x4ed8aa4ae3418acb, 0x5b9cca4f7763e373, 0x682e6ff3d6b2b8a3,
    0x748f82ee5defb2fc, 0x78a5636f43172f60, 0x84c87814a1f0ab72, 0x8cc702081a6439ec,
    0x90befffa23631e28, 0xa4506cebde82bde9, 0xbef9a3f7b2c67915, 0xc67178f2e372532b,
    0xca273eceea26619c, 0xd186b8c721c0c207, 0xeada7dd6cde0eb1e, 0xf57d4f7fee6ed178,
    0x06f067aa72176fba, 0x0a637dc5a2c898a6, 0x113f9804bef90dae, 0x1b710b35131c471b,
    0x28db77f523047d84, 0x32caab7b40c72493, 0x3c9ebe0a15c9bebc, 0x431d67c49c100d4c,
    0x4cc5d4becb3e42b6, 0x597f299cfc657e2a, 0x5fcb6fab3ad6faec, 0x6c44198c4a475817,
];

fn rotr(x: u64, n: u32) -> u64 {
    x.rotate_right(n)
}

impl Sha512 {
    pub fn new() -> Self {
        // IV（FIPS 180-2:5.3.3）。第 4 个常量结尾是 …5f1d36f1，与 K 表里
        // 长得几乎一样的 0xa54ff53a6f1d32f7 是两串不同的数：抄错这一处，
        // 所有哈希都错，而且不会有任何报错、不会有任何测试失败的声音。
        Sha512 {
            h: [
                0x6a09e667f3bcc908,
                0xbb67ae8584caa73b,
                0x3c6ef372fe94f82b,
                0xa54ff53a5f1d36f1,
                0x510e527fade682d1,
                0x9b05688c2b3e6c1f,
                0x1f83d9abfb41bd6b,
                0x5be0cd19137e2179,
            ],
            buf: Vec::new(),
            total: 0,
        }
    }

    pub fn update(&mut self, bytes: &[u8]) {
        self.total += bytes.len() as u128;
        self.buf.extend_from_slice(bytes);
        // 每 128 字节处理一块。crypt 每轮的输入不到 200 字节，攒着比维护一个
        // 128 字节的滚动缓冲好读 —— 少一类"缓冲区边界"的 bug。
        while self.buf.len() >= 128 {
            process_block(&self.buf[..128], &mut self.h);
            self.buf.drain(..128);
        }
    }

    pub fn finish(&mut self) -> [u8; 64] {
        // 填充：0x80，然后 0，到"已写字节数 ≡ 112 (mod 128)"，最后 16 字节的
        // 比特长度（大端）。pad 的算法保证结束时 buf 长度是 128 的整数倍。
        //
        // 比特长度用 self.total，**不**加 bytes：update 已经把 buf 里的字节算进
        // total 了（它加的是"喂进来的字节数"，不是"已处理的字节数"）。写成
        // total+bytes 是每个块都多算一遍 —— 空输入是 0 所以对，abc 是 48 位（应为 24）。
        let bytes = self.buf.len();
        let pad = if bytes >= 112 { 128 + 112 - bytes } else { 112 - bytes };
        self.buf.push(0x80);
        for _ in 1..pad {
            self.buf.push(0u8);
        }
        let bits = self.total * 8;
        for i in (0..16).rev() {
            self.buf.push((bits >> (8 * i)) as u8);
        }
        while self.buf.len() >= 128 {
            process_block(&self.buf[..128], &mut self.h);
            self.buf.drain(..128);
        }
        let mut out = [0u8; 64];
        for i in 0..8 {
            out[i * 8..i * 8 + 8].copy_from_slice(&self.h[i].to_be_bytes());
        }
        out
    }
}

/// 一次算完（crypt 里最常用的形状）。
pub fn sha512(bytes: &[u8]) -> [u8; 64] {
    let mut c = Sha512::new();
    c.update(bytes);
    c.finish()
}

fn process_block(block: &[u8], h: &mut [u64; 8]) {
    let mut w = [0u64; 80];
    for i in 0..16 {
        w[i] = u64::from_be_bytes(block[i * 8..i * 8 + 8].try_into().unwrap());
    }
    for i in 16..80 {
        // σ0(x) = ror1 ^ ror8 ^ shr7   σ1(x) = ror19 ^ ror61 ^ shr6
        let s0 = rotr(w[i - 15], 1) ^ rotr(w[i - 15], 8) ^ (w[i - 15] >> 7);
        let s1 = rotr(w[i - 2], 19) ^ rotr(w[i - 2], 61) ^ (w[i - 2] >> 6);
        w[i] = w[i - 16]
            .wrapping_add(s0)
            .wrapping_add(w[i - 7])
            .wrapping_add(s1);
    }
    let (mut a, mut b, mut c, mut d, mut e, mut f, mut g, mut hh) =
        (h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7]);
    for i in 0..80 {
        // Σ1(e) = ror14^ror18^ror41；Ch = (e&f)^(~e&g)
        let t1 = hh
            .wrapping_add(rotr(e, 14) ^ rotr(e, 18) ^ rotr(e, 41))
            .wrapping_add((e & f) ^ (!e & g))
            .wrapping_add(K[i])
            .wrapping_add(w[i]);
        // Σ0(a) = ror28^ror34^ror39；Maj = (a&b)^(a&c)^(b&c)
        // 两段分开算：写成一条 wrapping_add 链时 `^` 的优先级会吃进后一项。
        let sigma0 = rotr(a, 28) ^ rotr(a, 34) ^ rotr(a, 39);
        let maj = (a & b) ^ (a & c) ^ (b & c);
        let t2 = sigma0.wrapping_add(maj);
        // 轮转（FIPS 180-2 的 6 行赋值）。这一处最隐蔽的一条是 `e = d + t1`：
        // 我第一份写成 e = d（t1 只加给了 a），结果所有哈希都错，而且不报错 ——
        // 因为"错得很稳定"，四条测试向量全挂，看起来像抄错常量，其实常量是对的。
        hh = g;
        g = f;
        f = e;
        e = d.wrapping_add(t1);
        d = c;
        c = b;
        b = a;
        a = t1.wrapping_add(t2);
    }
    h[0] = h[0].wrapping_add(a);
    h[1] = h[1].wrapping_add(b);
    h[2] = h[2].wrapping_add(c);
    h[3] = h[3].wrapping_add(d);
    h[4] = h[4].wrapping_add(e);
    h[5] = h[5].wrapping_add(f);
    h[6] = h[6].wrapping_add(g);
    h[7] = h[7].wrapping_add(hh);
}

#[cfg(test)]
mod tests {
    use super::*;

    fn hex(b: &[u8]) -> String {
        b.iter().map(|x| format!("{:02x}", x)).collect()
    }

    // 断言里的期望值是这台机器 `openssl dgst -sha512` 真算出来的（不是凭记忆写的，
    // 也不是自证：openssl 是独立实现）。
    #[test]
    fn vector_empty() {
        assert_eq!(
            hex(&sha512(b"")),
            "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9c\
             e47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e"
                .split_whitespace()
                .collect::<String>()
        );
    }

    #[test]
    fn vector_abc() {
        assert_eq!(
            hex(&sha512(b"abc")),
            "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a\
             2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f"
                .split_whitespace()
                .collect::<String>()
        );
    }

    #[test]
    fn vector_448bit() {
        assert_eq!(
            hex(&sha512(
                b"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"
            )),
            "204a8fc6dda82f0a0ced7beb8e08a41657c16ef468b228a8279be331a703c335\
             96fd15c13b1b07f9aa1d3bea57789ca031ad85c7a71dd70354ec631238ca3445"
                .split_whitespace()
                .collect::<String>()
        );
    }

    #[test]
    fn vector_padding_boundary() {
        // 112 字节：正好踩 "pad 要落在新块里" 那条边界（112 是 padding 的分界）。
        // 期望值来自这台机器 `openssl dgst -sha512`（上一版这一条的期望值是我凭记忆
        // 编的 —— 编的期望值配编的实现，测试会一直挂，且挂的"理由"是假的）。
        assert_eq!(
            hex(&sha512(&{
                let mut v = Vec::new();
                for _ in 0..14 { v.extend_from_slice(b"aardvark"); }
                v
            })),
            "83b961aba9a474c9e9c15cce53ab4299834ddd0db4577886d6513be23fd2be5b\
             8e1cee73d1300dbf27d402ce710c21941d80d405d42af606a4be210313a45026"
                .split_whitespace()
                .collect::<String>()
        );
    }

    #[test]
    fn streaming_equals_one_shot() {
        // crypt 的调用形状是分片 update（key、salt、64 字节摘要交替），所以流式
        // 与一次算完必须逐字节相同 —— 这一条断言守的就是"分片边界"。
        let whole = sha512(b"hello world");
        let mut c = Sha512::new();
        c.update(b"hello");
        c.update(b" ");
        c.update(b"world");
        assert_eq!(whole, c.finish());
    }
}
