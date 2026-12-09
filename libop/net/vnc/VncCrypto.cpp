// DES-ECB 单块加密 + SHA1 + VNC Authentication（2026-12-09，阶段三 #6）。
//
// 为什么自己写：RFB 的 "VNC Authentication"（安全类型 2）只能用 DES 加密服务端下发的
// 16 字节 challenge，而 libop 现有 CryptoBox 只有 AES-GCM/PBKDF2-SHA256；WebSocket 握手
// 又需要 SHA1。这两个原语各百来行、有公开标准向量可钉死，自己写比引入 OpenSSL/mbedTLS
// 让这个 COM 插件的部署面多一个数量级要划算得多。
//
// 实现原则（保守优先，本文件是认证路径，错了不会崩、只会"密码对却连不上"）：
//   * 只做加密方向的 DES：VNC 认证不需要解密，少一半代码就少一半出错面。
//   * 所有置换用同一张"位选择"原语（Permute）驱动，表就是 FIPS 46-3 上的原始编号，
//     不手写展开，避免抄写出错；编号约定与标准一致：第 1 位是 MSB，第 64 位是 LSB。
//   * 全程无符号运算（uint32_t / uint64_t），移位宽度固定小于类型宽度，无有符号溢出、
//     无实现定义的右移，无 UB。
//   * SHA1 的填充对 len%64 落在 [0,63] 全区间都成立（含 55/56/57 与整块边界）。

#include "VncCrypto.h"

#include <cstring>

namespace op::net::vnc {
namespace {

// ---------------------------------------------------------------------------
// DES 标准表（FIPS 46-3）。数值是 1 基的位编号，1 = MSB。
// ---------------------------------------------------------------------------

// PC-1：64 位密钥 → 56 位（丢弃 8 个校验位）。
constexpr uint8_t kPC1[56] = {
    57, 49, 41, 33, 25, 17, 9,  1, 58, 50, 42, 34, 26, 18,
    10, 2,  59, 51, 43, 35, 27, 19, 11, 3,  60, 52, 44, 36,
    63, 55, 47, 39, 31, 23, 15, 7,  62, 54, 46, 38, 30, 22,
    14, 6,  61, 53, 45, 37, 29, 21, 13, 5,  28, 20, 12, 4,
};

// PC-2：56 位 C||D → 48 位子密钥。
constexpr uint8_t kPC2[48] = {
    14, 17, 11, 24, 1,  5,  3,  28, 15, 6,  21, 10,
    23, 19, 12, 4,  26, 8,  16, 7,  27, 20, 13, 2,
    41, 52, 31, 37, 47, 55, 30, 40, 51, 45, 33, 48,
    44, 49, 39, 56, 34, 53, 46, 42, 50, 36, 29, 32,
};

// 初始置换 IP。
constexpr uint8_t kIP[64] = {
    58, 50, 42, 34, 26, 18, 10, 2, 60, 52, 44, 36, 28, 20, 12, 4,
    62, 54, 46, 38, 30, 22, 14, 6, 64, 56, 48, 40, 32, 24, 16, 8,
    57, 49, 41, 33, 25, 17, 9,  1, 59, 51, 43, 35, 27, 19, 11, 3,
    61, 53, 45, 37, 29, 21, 13, 5, 63, 55, 47, 39, 31, 23, 15, 7,
};

// 末置换 FP（= IP 的逆）。
constexpr uint8_t kFP[64] = {
    40, 8, 48, 16, 56, 24, 64, 32, 39, 7, 47, 15, 55, 23, 63, 31,
    38, 6, 46, 14, 54, 22, 62, 30, 37, 5, 45, 13, 53, 21, 61, 29,
    36, 4, 44, 12, 52, 20, 60, 28, 35, 3, 43, 11, 51, 19, 59, 27,
    34, 2, 42, 10, 50, 18, 58, 26, 33, 1, 41, 9,  49, 17, 57, 25,
};

// 轮函数里的扩展 E：32 位 R → 48 位。
constexpr uint8_t kE[48] = {
    32, 1,  2,  3,  4,  5,  4,  5,  6,  7,  8,  9,
    8,  9,  10, 11, 12, 13, 12, 13, 14, 15, 16, 17,
    16, 17, 18, 19, 20, 21, 20, 21, 22, 23, 24, 25,
    24, 25, 26, 27, 28, 29, 28, 29, 30, 31, 32, 1,
};

// 轮函数末尾的 P 置换：32 位 S 盒输出 → 32 位。
constexpr uint8_t kP[32] = {
    16, 7,  20, 21, 29, 12, 28, 17, 1,  15, 23, 26, 5,  18, 31, 10,
    2,  8,  24, 14, 32, 27, 3,  9,  19, 13, 30, 6,  22, 11, 4,  25,
};

// 8 张 S 盒，每张 4 行 × 16 列，行优先展平。
constexpr uint8_t kS[8][64] = {
    // S1
    {14, 4,  13, 1, 2,  15, 11, 8,  3,  10, 6,  12, 5,  9,  0,  7,
     0,  15, 7,  4, 14, 2,  13, 1,  10, 6,  12, 11, 9,  5,  3,  8,
     4,  1,  14, 8, 13, 6,  2,  11, 15, 12, 9,  7,  3,  10, 5,  0,
     15, 12, 8,  2, 4,  9,  1,  7,  5,  11, 3,  14, 10, 0,  6,  13},
    // S2
    {15, 1,  8,  14, 6,  11, 3,  4,  9,  7,  2,  13, 12, 0,  5,  10,
     3,  13, 4,  7,  15, 2,  8,  14, 12, 0,  1,  10, 6,  9,  11, 5,
     0,  14, 7,  11, 10, 4,  13, 1,  5,  8,  12, 6,  9,  3,  2,  15,
     13, 8,  10, 1,  3,  15, 4,  2,  11, 6,  7,  12, 0,  5,  14, 9},
    // S3
    {10, 0,  9,  14, 6,  3,  15, 5,  1,  13, 12, 7,  11, 4,  2,  8,
     13, 7,  0,  9,  3,  4,  6,  10, 2,  8,  5,  14, 12, 11, 15, 1,
     13, 6,  4,  9,  8,  15, 3,  0,  11, 1,  2,  12, 5,  10, 14, 7,
     1,  10, 13, 0,  6,  9,  8,  7,  4,  15, 14, 3,  11, 5,  2,  12},
    // S4
    {7,  13, 14, 3,  0,  6,  9,  10, 1,  2,  8,  5,  11, 12, 4,  15,
     13, 8,  11, 5,  6,  15, 0,  3,  4,  7,  2,  12, 1,  10, 14, 9,
     10, 6,  9,  0,  12, 11, 7,  13, 15, 1,  3,  14, 5,  2,  8,  4,
     3,  15, 0,  6,  10, 1,  13, 8,  9,  4,  5,  11, 12, 7,  2,  14},
    // S5
    {2,  12, 4,  1,  7,  10, 11, 6,  8,  5,  3,  15, 13, 0,  14, 9,
     14, 11, 2,  12, 4,  7,  13, 1,  5,  0,  15, 10, 3,  9,  8,  6,
     4,  2,  1,  11, 10, 13, 7,  8,  15, 9,  12, 5,  6,  3,  0,  14,
     11, 8,  12, 7,  1,  14, 2,  13, 6,  15, 0,  9,  10, 4,  5,  3},
    // S6
    {12, 1,  10, 15, 9,  2,  6,  8,  0,  13, 3,  4,  14, 7,  5,  11,
     10, 15, 4,  2,  7,  12, 9,  5,  6,  1,  13, 14, 0,  11, 3,  8,
     9,  14, 15, 5,  2,  8,  12, 3,  7,  0,  4,  10, 1,  13, 11, 6,
     4,  3,  2,  12, 9,  5,  15, 10, 11, 14, 1,  7,  6,  0,  8,  13},
    // S7
    {4,  11, 2,  14, 15, 0,  8,  13, 3,  12, 9,  7,  5,  10, 6,  1,
     13, 0,  11, 7,  4,  9,  1,  10, 14, 3,  5,  12, 2,  15, 8,  6,
     1,  4,  11, 13, 12, 3,  7,  14, 10, 15, 6,  8,  0,  5,  9,  2,
     6,  11, 13, 8,  1,  4,  10, 7,  9,  5,  0,  15, 14, 2,  3,  12},
    // S8
    {13, 2,  8,  4, 6,  15, 11, 1,  10, 9,  3,  14, 5,  0,  12, 7,
     1,  15, 13, 8, 10, 3,  7,  4,  12, 5,  6,  11, 0,  14, 9,  2,
     7,  11, 4,  1, 9,  12, 14, 2,  0,  6,  10, 13, 15, 3,  5,  8,
     2,  1,  14, 7, 4,  10, 8,  13, 15, 12, 9,  0,  3,  5,  6,  11},
};

// 每轮 C/D 左移位数。
constexpr int kShifts[16] = {1, 1, 2, 2, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 1};

// ---------------------------------------------------------------------------
// 位操作原语
// ---------------------------------------------------------------------------

// 位选择置换：按 table 里的 1 基位编号（1 = InBits 对应的 MSB）从 in 里取位，
// 结果按取位顺序从高位到低位拼接。表只有一张，错误面比手写展开小得多。
template <size_t N, int InBits>
uint64_t Permute(uint64_t in, const uint8_t (&table)[N]) {
    uint64_t out = 0;
    for (size_t i = 0; i < N; ++i) {
        // 1 基 MSB 编号 → 0 基 LSB 位移量。范围恒在 [0, InBits-1]。
        const int shift = InBits - static_cast<int>(table[i]);
        out = (out << 1) | ((in >> shift) & 1ull);
    }
    return out;
}

// 28 位循环左移（DES 密钥调度用）。n ∈ {1,2}，不会出现 32-n == 32 的边界。
uint32_t Rotl28(uint32_t v, int n) {
    constexpr uint32_t kMask = 0x0FFFFFFFu;
    const uint32_t x = v & kMask;
    return ((x << n) | (x >> (28 - n))) & kMask;
}

// 32 位循环左移（SHA1 用）。n ∈ {1,5,30}，同样不会退化成移位 32。
uint32_t Rotl32(uint32_t v, int n) {
    return (v << n) | (v >> (32 - n));
}

uint64_t LoadBe64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v = (v << 8) | static_cast<uint64_t>(p[i]);
    }
    return v;
}

void StoreBe64(uint64_t v, uint8_t *p) {
    for (int i = 7; i >= 0; --i) {
        p[i] = static_cast<uint8_t>(v & 0xFFull);
        v >>= 8;
    }
}

// FIPS 46-3 轮函数 F(R, K)。
uint32_t Feistel(uint32_t r, uint64_t subkey) {
    const uint64_t expanded = Permute<48, 32>(static_cast<uint64_t>(r), kE);
    const uint64_t x = expanded ^ subkey; // 48 位

    uint32_t s = 0;
    for (int i = 0; i < 8; ++i) {
        // 第 i 个 6 位分组：首末两位是行号，中间四位是列号。
        const uint32_t six = static_cast<uint32_t>((x >> (42 - 6 * i)) & 0x3Full);
        const uint32_t row = (((six >> 4) & 0x2u) | (six & 0x1u));
        const uint32_t col = ((six >> 1) & 0x0Fu);
        s = (s << 4) | static_cast<uint32_t>(kS[i][row * 16u + col]);
    }
    return static_cast<uint32_t>(Permute<32, 32>(static_cast<uint64_t>(s), kP));
}

// 64 位密钥 → 16 个 48 位子密钥。
void MakeSubkeys(const uint8_t key[8], uint64_t subkeys[16]) {
    const uint64_t permuted = Permute<56, 64>(LoadBe64(key), kPC1);
    uint32_t c = static_cast<uint32_t>((permuted >> 28) & 0x0FFFFFFFull);
    uint32_t d = static_cast<uint32_t>(permuted & 0x0FFFFFFFull);

    for (int round = 0; round < 16; ++round) {
        c = Rotl28(c, kShifts[round]);
        d = Rotl28(d, kShifts[round]);
        const uint64_t cd = (static_cast<uint64_t>(c) << 28) | static_cast<uint64_t>(d);
        subkeys[round] = Permute<48, 56>(cd, kPC2);
    }
}

} // namespace

void DesEncryptBlock(const uint8_t key[8], const uint8_t in[8], uint8_t out[8]) {
    uint64_t subkeys[16];
    MakeSubkeys(key, subkeys);

    const uint64_t block = Permute<64, 64>(LoadBe64(in), kIP);
    uint32_t l = static_cast<uint32_t>(block >> 32);
    uint32_t r = static_cast<uint32_t>(block & 0xFFFFFFFFull);

    for (int round = 0; round < 16; ++round) {
        const uint32_t next = l ^ Feistel(r, subkeys[round]);
        l = r;
        r = next;
    }

    // 16 轮后左右互换再接 FP（等价于标准描述的 final swap）。
    const uint64_t preoutput = (static_cast<uint64_t>(r) << 32) | static_cast<uint64_t>(l);
    StoreBe64(Permute<64, 64>(preoutput, kFP), out);
}

std::array<uint8_t, 16> VncAuthResponse(const std::string &password,
                                        const uint8_t challenge[16]) {
    // 密码 → 8 字节 key：不足补 0，超出截断（RFB 3.3/3.7/3.8 只认 8 字节 DES key）。
    uint8_t key[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    const size_t n = password.size() < 8 ? password.size() : 8;
    for (size_t i = 0; i < n; ++i) {
        key[i] = static_cast<uint8_t>(password[i]);
    }

    // VNC 的历史怪癖：每个 key 字节内部位序反转（bit0↔bit7 … bit3↔bit4）。
    // 这一步漏掉的表现是"密码明明对、服务端就是拒绝"，非常难查。
    for (int i = 0; i < 8; ++i) {
        const uint8_t b = key[i];
        uint8_t reversed = 0;
        for (int bit = 0; bit < 8; ++bit) {
            reversed = static_cast<uint8_t>((reversed << 1) | ((b >> bit) & 1u));
        }
        key[i] = reversed;
    }

    std::array<uint8_t, 16> response{};
    // challenge 的两个 8 字节块各用同一个 key 加密一次，应答拼成 16 字节。
    DesEncryptBlock(key, challenge, response.data());
    DesEncryptBlock(key, challenge + 8, response.data() + 8);
    return response;
}

std::array<uint8_t, 20> Sha1(const uint8_t *data, size_t len) {
    uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};

    auto process_block = [&h](const uint8_t block[64]) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(block[4 * i]) << 24) |
                   (static_cast<uint32_t>(block[4 * i + 1]) << 16) |
                   (static_cast<uint32_t>(block[4 * i + 2]) << 8) |
                   static_cast<uint32_t>(block[4 * i + 3]);
        }
        for (int i = 16; i < 80; ++i) {
            w[i] = Rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        }

        uint32_t a = h[0];
        uint32_t b = h[1];
        uint32_t c = h[2];
        uint32_t d = h[3];
        uint32_t e = h[4];

        for (int i = 0; i < 80; ++i) {
            uint32_t f = 0;
            uint32_t k = 0;
            if (i < 20) {
                f = (b & c) | (~b & d);
                k = 0x5A827999u;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1u;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCu;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6u;
            }
            const uint32_t temp = Rotl32(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = Rotl32(b, 30);
            b = a;
            a = temp;
        }

        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
    };

    // 整块部分。data 允许为 nullptr（len == 0 时本循环不执行，也不会做 nullptr 算术）。
    const size_t full_blocks = len / 64;
    for (size_t i = 0; i < full_blocks; ++i) {
        process_block(data + i * 64);
    }

    // 尾部：0x80 填充 + 64 位大端比特长度。len%64 落在 [0,55] 时尾巴只占一块，
    // 落在 [56,63] 时必须补成两块 —— 这就是 RFC 3174 的分块边界。
    const size_t rest = len - full_blocks * 64; // 0..63
    uint8_t tail[128] = {};
    if (rest != 0) {
        std::memcpy(tail, data + full_blocks * 64, rest);
    }
    tail[rest] = 0x80;
    const size_t tail_len = (rest + 1 + 8 <= 64) ? 64 : 128;

    // 比特长度按 64 位无符号回绕（RFC 3174 允许，标准 C++ 无符号溢出有定义）。
    const uint64_t bits = static_cast<uint64_t>(len) * 8ull;
    for (int i = 0; i < 8; ++i) {
        tail[tail_len - 1 - static_cast<size_t>(i)] =
            static_cast<uint8_t>(bits >> (8 * i));
    }

    process_block(tail);
    if (tail_len == 128) {
        process_block(tail + 64);
    }

    std::array<uint8_t, 20> digest{};
    for (int i = 0; i < 5; ++i) {
        digest[static_cast<size_t>(4 * i)] = static_cast<uint8_t>(h[i] >> 24);
        digest[static_cast<size_t>(4 * i + 1)] = static_cast<uint8_t>(h[i] >> 16);
        digest[static_cast<size_t>(4 * i + 2)] = static_cast<uint8_t>(h[i] >> 8);
        digest[static_cast<size_t>(4 * i + 3)] = static_cast<uint8_t>(h[i]);
    }
    return digest;
}

} // namespace op::net::vnc
