// VNC 密码学原语：DES-ECB / SHA1 / VNC Authentication（2026-12-09，阶段三 #6）。
//
// 为什么这组用例值得单独存在：这三条原语错了**不会崩**，只会表现成
// "密码明明对，服务端就是拒绝连接"（DES 或位反转错）或
// "WebSocket 握手一直 400"（SHA1 错）。运行期看不出任何异常，只能靠公开标准向量钉死。
// 所以这里全部用**已知答案测试（KAT）**，而不是"跑通就算过"。
//
// 覆盖面：
//   1) DES：FIPS 81 两组标准向量（一组够验轮函数，两组能抓住 C/D 轮移位数抄错——
//      key schedule 错时两组往往只错一组）。
//   2) SHA1：RFC 3174 三条官方向量 + 分块边界矩阵（55/56/57/63/64/65/119/120/127/128/1000）。
//      边界才是自己写的 SHA1 真正会错的地方：填充后恰好跨块时 tail_len 判断写错，
//      "abc" 这种短串仍然能过，只有 56~63 字节的输入会红。
//   3) VNC Authentication：位反转（历史怪癖）必须是可观察的，见 VncAuthBitReversalIsObservable
//      与 VncAuthKeyBytesAreBitReversed；截断 8 字节见 VncAuthTruncatesPasswordToFirstEightBytes。
//
// 反向验证（怎么证明这些断言是"活的"；下面三条失败清单是 2026-12-09 交付时实测得到的，
// 单跑这组用 `op_test.exe --gtest_filter="VncCryptoTest.*"`）：
//   1) 把 VncCrypto.cpp 里 VncAuthResponse 的位反转循环整段注释掉 → 4 条必须红：
//      VncAuthResponseMatchesKnownVector（应答变成 key="pass\0\0\0\0" 的 777d29a5…）、
//      VncAuthKeyBytesAreBitReversed（左右两半都不再跟 0E86CECE… 吻合）、
//      VncAuthTruncatesPasswordToFirstEightBytes（硬编码值不再成立）、
//      VncAuthBitReversalIsObservable（其中 ssap 的硬编码应答断言翻掉；
//      注意 EXPECT_NE(pass, ssap) 那条仍会 PASS，因为它俩一样错）。
//      而 VncAuthAcceptsEmptyPassword 会**继续 PASS** —— 空密码 key 全 0，位反转是恒等，
//      所以它绝不能当位反转的守门用例，单独留着只为守"空密码不读越界"。
//   2) 把 SHA1 尾部 `(rest + 1 + 8 <= 64) ? 64 : 128` 改成恒 64 → 必须红：
//      Sha1BlockBoundaryLengths 的 56/57/63/120/127 五行 + Sha1MatchesRfc3174Vectors
//      （那条 56 字节长向量）。55/64/65/119/128/1000 仍 PASS —— 这正是为什么光有
//      "abc" 这种短向量不够，边界矩阵不能省。
//   3) 把 kShifts 第 3 个元素从 2 改成 1（C/D 轮移位数错一位）→ DesEncryptBlockMatchesFips81
//      必须红（实测 v1 变 0edc059c0f0a1e04、v2 变 bfc00742a510a460），
//      连带 VNC 的三条 KAT 一起红。
//
// 向量来源说明：DES/SHA1 用 FIPS 81 / RFC 3174 公开值；VNC 应答（password="pass"，
// challenge=00..0F）由 Node 22 内置 crypto 的 OpenSSL DES-ECB（legacy provider）按
// "密码补零 + 逐字节位反转"算得并写死，与标准实现互为交叉校验。

#include "test_support.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <string>

#include "../libop/net/vnc/VncCrypto.h"

namespace {

// "133457799BBCDFF1" 这类十六进制串 → 8 字节，避免用例里堆魔数数组。
std::array<uint8_t, 8> Hex8(const char *hex) {
    std::array<uint8_t, 8> out{};
    for (size_t i = 0; i < 8; ++i) {
        unsigned value = 0;
        for (size_t k = 0; k < 2; ++k) {
            const char c = hex[i * 2 + k];
            const unsigned digit = (c <= '9') ? static_cast<unsigned>(c - '0')
                                              : static_cast<unsigned>(c - 'a' + 10);
            value = value * 16u + digit;
        }
        out[i] = static_cast<uint8_t>(value);
    }
    return out;
}

// 逐字节小写十六进制，便于 EXPECT_EQ 直接比对（失败时 gtest 会打印两串，好读）。
std::string ToHex(const uint8_t *data, size_t len) {
    static const char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kDigits[data[i] >> 4]);
        out.push_back(kDigits[data[i] & 0x0Fu]);
    }
    return out;
}

std::string Sha1Hex(const std::string &input) {
    const std::array<uint8_t, 20> digest = op::net::vnc::Sha1(input);
    return ToHex(digest.data(), digest.size());
}

// VNC 认证的固定 challenge：0x00..0x0F 递增 16 字节（与交付说明里的向量一致）。
std::array<uint8_t, 16> IncrementingChallenge() {
    std::array<uint8_t, 16> challenge{};
    for (size_t i = 0; i < challenge.size(); ++i) {
        challenge[i] = static_cast<uint8_t>(i);
    }
    return challenge;
}

std::string VncResponseHex(const std::string &password) {
    const std::array<uint8_t, 16> challenge = IncrementingChallenge();
    const std::array<uint8_t, 16> response =
        op::net::vnc::VncAuthResponse(password, challenge.data());
    return ToHex(response.data(), response.size());
}

// DES 已知答案：FIPS 81 / FIPS 46-3 的经典两组向量。
// 第一组是"教科书向量"，第二组（ASCII "Now is t"）能额外抓住 C/D 轮移位数与
// PC-2 顺序错位 —— 这类错误常只让其中一组翻掉。
TEST(VncCryptoTest, DesEncryptBlockMatchesFips81) {
    uint8_t out1[8] = {0};
    const auto key1 = Hex8("133457799bbcdff1");
    const auto in1 = Hex8("0123456789abcdef");
    op::net::vnc::DesEncryptBlock(key1.data(), in1.data(), out1);
    EXPECT_EQ(ToHex(out1, 8), "85e813540f0ab405");

    uint8_t out2[8] = {0};
    const auto key2 = Hex8("0123456789abcdef");
    const auto in2 = Hex8("4e6f772069732074");
    op::net::vnc::DesEncryptBlock(key2.data(), in2.data(), out2);
    EXPECT_EQ(ToHex(out2, 8), "3fa40e8a984d4815");
}

// 同一明文换密钥必须换输出（防"子密钥算错但整体仍自洽"这一类退化实现，
// 例如把 16 轮子密钥都算成同一个值：标准向量能过，这条会红）。
TEST(VncCryptoTest, DesEncryptBlockDependsOnKey) {
    const auto in = Hex8("0123456789abcdef");
    uint8_t a[8] = {0};
    uint8_t b[8] = {0};
    const auto key_a = Hex8("133457799bbcdff1");
    // 注意：末字节最低位是 DES 的**奇偶校验位**，不参与子密钥。改它不会改输出
    // （首版用例就写成 ...ff1 / ...ff0，期望 NE，实测两条密文都是
    // 85e813540f0ab405 而红）。这里改真正参与运算的比特：末字节 0xf1 → 0xe1。
    const auto key_b = Hex8("133457799bbcdfe1");
    op::net::vnc::DesEncryptBlock(key_a.data(), in.data(), a);
    op::net::vnc::DesEncryptBlock(key_b.data(), in.data(), b);
    EXPECT_NE(ToHex(a, 8), ToHex(b, 8));

    // 反向钉住奇偶位不参与运算这一事实：只翻校验位，密文必须**完全相同**。
    // 若哪天实现把整字节 8 bit 都塞进 PC-1，这条会红，避免"悄悄用了 64 bit 密钥"。
    const auto key_parity = Hex8("133457799bbcdff0");
    uint8_t c[8] = {0};
    op::net::vnc::DesEncryptBlock(key_parity.data(), in.data(), c);
    EXPECT_EQ(ToHex(a, 8), ToHex(c, 8));
}

// SHA1：RFC 3174 三条官方向量。"" 守 len==0 分支（不得做 nullptr 指针运算），
// "abc" 守单块填充，56 字节那条守"填充后正好需要补第二块"。
TEST(VncCryptoTest, Sha1MatchesRfc3174Vectors) {
    EXPECT_EQ(Sha1Hex(""), "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    EXPECT_EQ(Sha1Hex("abc"), "a9993e364706816aba3e25717850c26c9cd0d89d");
    EXPECT_EQ(Sha1Hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
              "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
}

// SHA1 分块边界矩阵：这是自写 SHA1 最容易错的地方。
// len%64 == 55 时填充后恰好填满一块；56~63 必须补成两块；64/128 整块边界要能正常推进。
// 期望值取自同一批向量（8/16 字节块推进 + 填充判断若写错，56/57/63 会立刻红）。
TEST(VncCryptoTest, Sha1BlockBoundaryLengths) {
    struct Case {
        size_t len;
        const char *expected;
    };
    const Case cases[] = {
        {55, "c1c8bbdc22796e28c0e15163d20899b65621d65a"},
        {56, "c2db330f6083854c99d4b5bfb6e8f29f201be699"},
        {57, "f08f24908d682555111be7ff6f004e78283d989a"},
        {63, "03f09f5b158a7a8cdad920bddc29b81c18a551f5"},
        {64, "0098ba824b5c16427bd7a1122a5a442a25ec644d"},
        {65, "11655326c708d70319be2610e8a57d9a5b959d3b"},
        {119, "ee971065aaa017e0632a8ca6c77bb3bf8b1dfc56"},
        {120, "f34c1488385346a55709ba056ddd08280dd4c6d6"},
        {127, "89d95fa32ed44a7c610b7ee38517ddf57e0bb975"},
        {128, "ad5b3fdbcb526778c2839d2f151ea753995e26a0"},
        {1000, "291e9a6c66994949b57ba5e650361e98fc36b1ba"},
    };
    for (const Case &c : cases) {
        const std::string input(c.len, 'a');
        EXPECT_EQ(Sha1Hex(input), c.expected) << "len=" << c.len;
    }
}

// VNC Authentication 的钉死向量。password="pass"，challenge=00..0F。
// 这个值把"补零 → 逐字节位反转 → 两块 DES-ECB"整条链路锁死：
// 少做位反转、取错 challenge 偏移、少补一次 DES，都会立刻红。
TEST(VncCryptoTest, VncAuthResponseMatchesKnownVector) {
    EXPECT_EQ(VncResponseHex("pass"), "5fb02f4e6ec9fda06c41df1f35015138");
}

// 位反转必须是**可观察**的：DES key 用的是反转后的 0E 86 CE CE ...（'p'=0x70→0x0E，
// 'a'=0x61→0x86，'s'=0x73→0xCE）。这里直接用反转后的 key 调 DesEncryptBlock，
// 结果必须与 VncAuthResponse 逐字节一致 —— 反过来，若把位反转删掉，两半都不会吻合。
TEST(VncCryptoTest, VncAuthKeyBytesAreBitReversed) {
    const std::array<uint8_t, 8> reversed_key = {0x0E, 0x86, 0xCE, 0xCE, 0, 0, 0, 0};
    const std::array<uint8_t, 16> challenge = IncrementingChallenge();

    uint8_t expected[16] = {0};
    op::net::vnc::DesEncryptBlock(reversed_key.data(), challenge.data(), expected);
    op::net::vnc::DesEncryptBlock(reversed_key.data(), challenge.data() + 8, expected + 8);

    const std::array<uint8_t, 16> actual =
        op::net::vnc::VncAuthResponse("pass", challenge.data());
    EXPECT_EQ(ToHex(actual.data(), actual.size()), ToHex(expected, 16));
}

// 反向验证的"活断言"：不反转位序（即把 key 当明文用）得到的应答必须与真实应答不同。
// 这条不依赖任何写死的向量 —— 只要位反转那几行被删，它必然红。
TEST(VncCryptoTest, VncAuthBitReversalIsObservable) {
    const std::array<uint8_t, 16> challenge = IncrementingChallenge();

    // 未经位反转的 key = "pass" + 4 个 0。
    uint8_t plain_key[8] = {'p', 'a', 's', 's', 0, 0, 0, 0};
    uint8_t wrong[16] = {0};
    op::net::vnc::DesEncryptBlock(plain_key, challenge.data(), wrong);
    op::net::vnc::DesEncryptBlock(plain_key, challenge.data() + 8, wrong + 8);

    const std::array<uint8_t, 16> actual =
        op::net::vnc::VncAuthResponse("pass", challenge.data());
    EXPECT_NE(ToHex(actual.data(), actual.size()), ToHex(wrong, 16));

    // 同样长度、不同内容（"pass" vs "ssap"）必须给出不同应答：
    // 若实现把 key 弄成常量或被移位抹平，这条会红。
    EXPECT_NE(VncResponseHex("pass"), VncResponseHex("ssap"));
    EXPECT_EQ(VncResponseHex("ssap"), "922228dd63f260b01661ab54fd27c971");
}

// RFB 只认 8 字节密码：超长必须截断（不是报错、也不是取后 8 字节）。
// 取后 8 字节时会拿 "345678XY" 当密码，与 "12345678" 不同 → 这条会红。
TEST(VncCryptoTest, VncAuthTruncatesPasswordToFirstEightBytes) {
    EXPECT_EQ(VncResponseHex("12345678XYZ"), VncResponseHex("12345678"));
    EXPECT_EQ(VncResponseHex("12345678"), "83dd2b4dbd04367f28578fdd5b142740");
}

// 空密码是合法输入（服务端只设了"任意用户"，或用户误留空）：
// key 全 0、位反转后仍是全 0，不得读越界、不得抛异常。
TEST(VncCryptoTest, VncAuthAcceptsEmptyPassword) {
    EXPECT_EQ(VncResponseHex(""), "491e890de9ace932838a49792f2213f3");
}

} // namespace
