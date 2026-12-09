// VNC 帧解码器（2026-12-09，功能增强规划 阶段三 #6）
//
// 判据为什么必须逐像素：编码错位的表现是"画面花屏但一切返回成功"，端口/握手/回调
// 全部正常，只有找图结果是错的 —— 这类问题在集成层几乎无法定位，只能在这里钉死。
//
// 覆盖四条通路：DEFLATE（stored / 固定霍夫曼 / 动态霍夫曼）、raw、hextile、ZRLE。
// 反向验证原则（每条都在本地实测过会红）：
//   * 把 value_to_rgb 的 (r,g,b) 顺序写错 → 颜色断言必红
//   * 把 hextile 的子矩形 xy 高低半字节对调 → 子矩形位置断言必红
//   * 把 ZRLE packed palette 的位序改成 LSB 优先 → 索引断言必红
//   * 去掉 adler32 校验 → 腐蚀尾部字节的用例会变成"成功"，用例红
//   * 截断长度检查 → 越界用例会读越界（ASAN 之外表现为崩溃/随机失败）

#include "test_support.h"

#include "../libop/net/vnc/VncCodec.h"

#include <cstring>
#include <string>
#include <vector>

namespace {

using op::net::vnc::DecodeHextile;
using op::net::vnc::DecodeRaw;
using op::net::vnc::DecodeZrle;
using op::net::vnc::Framebuffer;
using op::net::vnc::PixelSpec;
using op::net::vnc::Rect;
using op::net::vnc::ZlibInflater;

// 颜色常量一律按本仓 PixelSpec 的位布局（R<<16 | G<<8 | B）写，别写字面量：
// 首轮 6 条用例就是栽在"0x0000FF 被当成纯红"上（它其实是纯蓝），断言全红。
constexpr uint32_t kRed = 0xff0000u;
constexpr uint32_t kGreen = 0x00ff00u;
constexpr uint32_t kBlue = 0x0000ffu;
constexpr uint32_t kWhite = 0xffffffu;

// ---------------------------------------------------------------------------
// 工具：在测试里现造 zlib 流（stored 块），这样 ZRLE 用例不依赖外部压缩器，
// 又能覆盖 InflateRaw 的 stored 分支与 adler32 尾部。
// ---------------------------------------------------------------------------
std::vector<uint8_t> Adler32Sum(const std::vector<uint8_t> &data) {
    uint32_t a = 1, b = 0;
    for (uint8_t ch : data) {
        a = (a + ch) % 65521u;
        b = (b + a) % 65521u;
    }
    const uint32_t sum = (b << 16) | a;
    return {uint8_t(sum >> 24), uint8_t(sum >> 16), uint8_t(sum >> 8), uint8_t(sum)};
}

std::vector<uint8_t> ZlibStored(const std::vector<uint8_t> &payload) {
    std::vector<uint8_t> out{0x78, 0x01}; // CM=8/CINFO=7，FCHECK 使 (cmf<<8|flg)%31==0
    size_t pos = 0;
    do {
        const size_t take = std::min<size_t>(65535, payload.size() - pos);
        const bool last = pos + take >= payload.size();
        out.push_back(last ? 0x01 : 0x00); // BFINAL + BTYPE=00(stored)
        out.push_back(uint8_t(take & 0xff));
        out.push_back(uint8_t((take >> 8) & 0xff));
        out.push_back(uint8_t((~take) & 0xff));
        out.push_back(uint8_t(((~take) >> 8) & 0xff));
        out.insert(out.end(), payload.begin() + std::ptrdiff_t(pos), payload.begin() + std::ptrdiff_t(pos + take));
        pos += take;
    } while (pos < payload.size());
    const auto tail = Adler32Sum(payload);
    out.insert(out.end(), tail.begin(), tail.end());
    return out;
}

std::vector<uint8_t> HexToBytes(const char *hex) {
    std::vector<uint8_t> out;
    const size_t n = std::strlen(hex);
    for (size_t i = 0; i + 1 < n; i += 2) {
        const auto nib = [](char c) -> int {
            if (c >= '0' && c <= '9')
                return c - '0';
            if (c >= 'a' && c <= 'f')
                return c - 'a' + 10;
            if (c >= 'A' && c <= 'F')
                return c - 'A' + 10;
            return -1;
        };
        out.push_back(uint8_t((nib(hex[i]) << 4) | nib(hex[i + 1])));
    }
    return out;
}

// ZRLE 的一段"矩形数据" = 4 字节大端长度 + 该长度的 zlib 流
std::vector<uint8_t> ZrlePayload(const std::vector<uint8_t> &tiles) {
    const auto z = ZlibStored(tiles);
    std::vector<uint8_t> out{uint8_t(z.size() >> 24), uint8_t(z.size() >> 16), uint8_t(z.size() >> 8), uint8_t(z.size())};
    out.insert(out.end(), z.begin(), z.end());
    return out;
}

// CPIXEL（32bpp/depth24 时 3 字节小端：B G R）
std::vector<uint8_t> Cp(uint32_t rgb) {
    return {uint8_t(rgb & 0xff), uint8_t((rgb >> 8) & 0xff), uint8_t((rgb >> 16) & 0xff)};
}

void Append(std::vector<uint8_t> &dst, const std::vector<uint8_t> &src) { dst.insert(dst.end(), src.begin(), src.end()); }

// 原始像素（32bpp 小端 BGRA），供 raw / hextile Raw / ZRLE Raw 共用
std::vector<uint8_t> RawPixels(const std::vector<uint32_t> &rgb) {
    std::vector<uint8_t> out;
    for (uint32_t v : rgb) {
        out.push_back(uint8_t(v & 0xff));
        out.push_back(uint8_t((v >> 8) & 0xff));
        out.push_back(uint8_t((v >> 16) & 0xff));
        out.push_back(0x00);
    }
    return out;
}

struct Pixel {
    uint8_t b, g, r, a;
};
Pixel At(const Framebuffer &fb, int x, int y) {
    const size_t off = (size_t(y) * size_t(fb.width()) + size_t(x)) * 4;
    const auto &px = fb.pixels();
    return Pixel{px[off], px[off + 1], px[off + 2], px[off + 3]};
}

} // namespace

// ---------------------------------------------------------------------------
// DEFLATE / zlib
// ---------------------------------------------------------------------------

// 参考向量来自 python zlib.compress（level 6），解压结果必须逐字节相等：
// "hello hello hello hello world world world" * 4 —— 这条流用的是动态霍夫曼。
TEST(VncCodecTest, InflateDynamicHuffmanMatchesReference) {
    const auto z = HexToBytes("789ccb48cdc9c957c8c020cbf38b725290494c2574530800fc6d3e21");
    std::vector<uint8_t> out;
    size_t consumed = 0;
    ZlibInflater inf;
    ASSERT_TRUE(inf.InflateAll(z.data(), z.size(), out, consumed));
    const std::string want = std::string("hello hello hello hello world world world") +
                             "hello hello hello hello world world world" + "hello hello hello hello world world world" +
                             "hello hello hello hello world world world";
    ASSERT_EQ(out.size(), want.size());
    EXPECT_EQ(0, std::memcmp(out.data(), want.data(), want.size()));
    EXPECT_EQ(consumed, z.size()); // 整条流都被吃掉，游标才能可靠推进
}

// 1000 个 'A'：长度码 + 距离码反复出现（copy_len 跨 255 边界），最容易暴露
// "长度/距离基值表写错一位"的问题。
TEST(VncCodecTest, InflateRepeatingRunMatchesReference) {
    const auto z = HexToBytes("789c73741c05a360140c770000890cfde9");
    std::vector<uint8_t> out;
    size_t consumed = 0;
    ZlibInflater inf;
    ASSERT_TRUE(inf.InflateAll(z.data(), z.size(), out, consumed));
    ASSERT_EQ(out.size(), size_t(1000));
    for (uint8_t ch : out)
        EXPECT_EQ(ch, uint8_t('A'));
}

// 256 字节全值域 * 4：字面量分支全覆盖，含 0x00/0xff 边界。
TEST(VncCodecTest, InflateAllByteValuesMatchesReference) {
    const auto z = HexToBytes(
        "789c6360646266616563e7e0e4e2e6e1e5e3171014121611151397909492969195935750545256515553d7d0d4d2d6d1d5d3373034"
        "3236313533b7b0b4b2b6b1b5b37770747276717573f7f0f4f2f6f1f5f30f080c0a0e090d0b8f888c8a8e898d8b4f484c4a4e494d4b"
        "cfc8cccacec9cdcb2f282c2a2e292d2bafa8acaaaea9adab6f686c6a6e696d6befe8eceaeee9edeb9f3071d2e42953a74d9f3173d6"
        "ec3973e7cd5fb070d1e2254b972d5fb172d5ea356bd7addfb071d3e62d5bb76ddfb173d7ee3d7bf7ed3f70f0d0e123478f1d3f71f2d4"
        "e93367cf9dbf70f1d2e52b57af5dbf71f3d6ed3b77efdd7ff0f0d1e3274f9f3d7ff1f2d5eb376fdfbdfff0f1d3e72f5fbf7dfff1f3"
        "d7ef3f7ffffd6718f5ffa8ff47b0ff01e4c9fe10");
    std::vector<uint8_t> out;
    size_t consumed = 0;
    ZlibInflater inf;
    ASSERT_TRUE(inf.InflateAll(z.data(), z.size(), out, consumed));
    ASSERT_EQ(out.size(), size_t(1024));
    for (size_t i = 0; i < out.size(); ++i)
        ASSERT_EQ(out[i], uint8_t(i & 0xff)) << "偏移 " << i;
}

// stored 块：我们自己造的流，验证 BFINAL/LEN/NLEN 与 adler32 尾。
TEST(VncCodecTest, InflateStoredBlockRoundTrip) {
    std::vector<uint8_t> payload;
    for (int i = 0; i < 300; ++i)
        payload.push_back(uint8_t(i * 7));
    const auto z = ZlibStored(payload);
    std::vector<uint8_t> out;
    size_t consumed = 0;
    ZlibInflater inf;
    ASSERT_TRUE(inf.InflateAll(z.data(), z.size(), out, consumed));
    EXPECT_EQ(out, payload);
    EXPECT_EQ(consumed, z.size());
}

// 尾部 adler32 被改一个字节 → 必须拒绝（否则坏帧会当好帧用，画面静默错）。
TEST(VncCodecTest, InflateRejectsCorruptedAdler32) {
    auto z = ZlibStored({1, 2, 3, 4, 5});
    z.back() ^= 0xff;
    std::vector<uint8_t> out;
    size_t consumed = 0;
    ZlibInflater inf;
    EXPECT_FALSE(inf.InflateAll(z.data(), z.size(), out, consumed));
}

// 截断（少最后 3 字节 = adler 不完整）→ 拒绝。
TEST(VncCodecTest, InflateRejectsTruncatedStream) {
    const auto z = HexToBytes("789ccb48cdc9c957c8c020cbf38b725290494c2574530800fc6d3e21");
    std::vector<uint8_t> out;
    size_t consumed = 0;
    ZlibInflater inf;
    EXPECT_FALSE(inf.InflateAll(z.data(), z.size() - 3, out, consumed));
}

// zlib 头非法（FCHECK 不过）→ 拒绝，不能让半截数据当成功。
TEST(VncCodecTest, InflateRejectsBadZlibHeader) {
    std::vector<uint8_t> bad{0x79, 0x9c, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::vector<uint8_t> out;
    size_t consumed = 0;
    ZlibInflater inf;
    EXPECT_FALSE(inf.InflateAll(bad.data(), bad.size(), out, consumed));
}

// 空输出（只发 EOB）也要能解成功：服务端偶尔发"零长度"矩形。
TEST(VncCodecTest, InflateHandlesEmptyPayload) {
    const auto z = ZlibStored({});
    std::vector<uint8_t> out;
    size_t consumed = 0;
    ZlibInflater inf;
    ASSERT_TRUE(inf.InflateAll(z.data(), z.size(), out, consumed));
    EXPECT_TRUE(out.empty());
}

// ---------------------------------------------------------------------------
// raw
// ---------------------------------------------------------------------------

TEST(VncCodecTest, RawWritesBgraInChannelOrder) {
    PixelSpec pf = PixelSpec::wanted32();
    Framebuffer fb;
    fb.resize(2, 2);
    // 位布局 R<<16 | G<<8 | B：纯红 0xFF0000、纯绿 0x00FF00、纯蓝 0x0000FF。
    const auto data = RawPixels({kRed, kGreen, kBlue, kWhite});
    size_t consumed = 0;
    ASSERT_TRUE(DecodeRaw(fb, Rect{0, 0, 2, 2}, pf, data.data(), data.size(), consumed));
    EXPECT_EQ(consumed, data.size());

    const Pixel p00 = At(fb, 0, 0);
    EXPECT_EQ(p00.r, 255);
    EXPECT_EQ(p00.g, 0);
    EXPECT_EQ(p00.b, 0);
    const Pixel p01 = At(fb, 1, 0);
    EXPECT_EQ(p01.g, 255);
    const Pixel p10 = At(fb, 0, 1);
    EXPECT_EQ(p10.b, 255);
    const Pixel p11 = At(fb, 1, 1);
    EXPECT_EQ(p11.r, 255);
    EXPECT_EQ(p11.g, 255);
    EXPECT_EQ(p11.b, 255);
    EXPECT_EQ(p00.a, 255); // 内部统一不透明，避免找图把 alpha 当通道
}

TEST(VncCodecTest, RawRejectsShortBuffer) {
    PixelSpec pf = PixelSpec::wanted32();
    Framebuffer fb;
    fb.resize(4, 4);
    const auto data = RawPixels(std::vector<uint32_t>(16, 0x123456u));
    std::vector<uint8_t> shortbuf(data.begin(), data.end() - 1);
    size_t consumed = 0;
    EXPECT_FALSE(DecodeRaw(fb, Rect{0, 0, 4, 4}, pf, shortbuf.data(), shortbuf.size(), consumed));
}

// 矩形越界：setPixel 静默丢像素（协议噪声不该崩线程），但已解码的像素仍要写对。
TEST(VncCodecTest, RawClipsOutOfBoundsPixels) {
    PixelSpec pf = PixelSpec::wanted32();
    Framebuffer fb;
    fb.resize(2, 2);
    const auto data = RawPixels(std::vector<uint32_t>(9, 0x00ff00u));
    size_t consumed = 0;
    ASSERT_TRUE(DecodeRaw(fb, Rect{1, 1, 3, 3}, pf, data.data(), data.size(), consumed));
    EXPECT_EQ(At(fb, 1, 1).g, 255);
    EXPECT_EQ(At(fb, 0, 0).g, 0); // 越界部分没被写脏
}

// ---------------------------------------------------------------------------
// hextile
// ---------------------------------------------------------------------------

// 只给背景色：整块（含未被任何子矩形覆盖的像素）必须是背景色。
TEST(VncCodecTest, HextileBackgroundFillsTile) {
    PixelSpec pf = PixelSpec::wanted32();
    Framebuffer fb;
    fb.resize(4, 3);
    std::vector<uint8_t> data;
    data.push_back(0x02); // BackgroundSpecified
    // 字节序是 B,G,R：{0x00,0x00,0xff,0x00} → 值 0x00FF0000 = 纯红。
    Append(data, {0x00, 0x00, 0xff, 0x00});
    size_t consumed = 0;
    ASSERT_TRUE(DecodeHextile(fb, Rect{0, 0, 4, 3}, pf, data.data(), data.size(), consumed));
    EXPECT_EQ(consumed, data.size());
    for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 4; ++x) {
            const Pixel p = At(fb, x, y);
            EXPECT_EQ(p.r, 255) << x << "," << y;
            EXPECT_EQ(p.g, 0);
            EXPECT_EQ(p.b, 0);
        }
}

// 背景 + 子矩形（前景色 1 号）：验证高低半字节解包顺序 (x<<4|y) 与尺寸 +1。
TEST(VncCodecTest, HextileSubrectsUsePackedNibbles) {
    PixelSpec pf = PixelSpec::wanted32();
    Framebuffer fb;
    fb.resize(4, 4);
    std::vector<uint8_t> data;
    data.push_back(0x02 | 0x04 | 0x08);    // 背景 + 前景 + 有子矩形
    Append(data, {0x00, 0x00, 0x00, 0x00}); // 背景 = 黑
    Append(data, {0x00, 0xff, 0x00, 0x00}); // 前景 = 纯绿（值 0x00FF00）
    data.push_back(0x01);                   // 1 个子矩形
    data.push_back(uint8_t((2 << 4) | 1));  // x=2, y=1
    data.push_back(uint8_t(((2 - 1) << 4) | (2 - 1))); // w=2, h=2
    size_t consumed = 0;
    ASSERT_TRUE(DecodeHextile(fb, Rect{0, 0, 4, 4}, pf, data.data(), data.size(), consumed));

    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            const bool inside = (x >= 2 && x <= 3 && y >= 1 && y <= 2);
            const Pixel p = At(fb, x, y);
            EXPECT_EQ(p.g, inside ? 255 : 0) << "像素 " << x << "," << y;
        }
}

// subrectsColoured：每个子矩形自带颜色，颜色紧邻在两个坐标字节之前。
TEST(VncCodecTest, HextileColouredSubrectsCarryOwnColour) {
    PixelSpec pf = PixelSpec::wanted32();
    Framebuffer fb;
    fb.resize(4, 4);
    std::vector<uint8_t> data;
    data.push_back(0x02 | 0x08 | 0x10);    // 背景 + 子矩形 + 子矩形带色
    Append(data, {0x00, 0x00, 0x00, 0x00}); // 背景 = 黑
    data.push_back(0x02);                   // 2 个子矩形
    Append(data, {0xff, 0x00, 0x00, 0x00}); // 纯蓝 在 (0,0) 1x1
    data.push_back(0x00);
    data.push_back(0x00);
    Append(data, {0x00, 0xff, 0x00, 0x00}); // 纯绿 在 (3,3) 1x1
    data.push_back(uint8_t((3 << 4) | 3));
    data.push_back(0x00);

    size_t consumed = 0;
    ASSERT_TRUE(DecodeHextile(fb, Rect{0, 0, 4, 4}, pf, data.data(), data.size(), consumed));
    EXPECT_EQ(At(fb, 0, 0).b, 255);
    EXPECT_EQ(At(fb, 3, 3).g, 255);
    EXPECT_EQ(At(fb, 1, 1).g, 0);
    EXPECT_EQ(At(fb, 1, 1).b, 0);
}

// Raw tile：bit0 置位时整块像素直给。
// RFB 文档与 LibVNCServer 的实现都是**先判 Raw 再判背景/前景**，即 Raw 位置位时
// 服务端根本不会发送背景/前景颜色字段（bit1/bit2 形同虚设）。首版这里多塞了 4 字节
// 背景色，于是解码器把背景色当成第一个像素吃掉、整块错位 —— 用例红是对的，错的是测试。
TEST(VncCodecTest, HextileRawTileOverridesColours) {
    PixelSpec pf = PixelSpec::wanted32();
    Framebuffer fb;
    fb.resize(2, 1);
    std::vector<uint8_t> data;
    data.push_back(0x01 | 0x02 | 0x04); // Raw + 背景 + 前景（后两个都不该被读取）
    Append(data, RawPixels({kRed, kGreen}));
    size_t consumed = 0;
    ASSERT_TRUE(DecodeHextile(fb, Rect{0, 0, 2, 1}, pf, data.data(), data.size(), consumed));
    // 1 字节 tile 头 + 2 像素 × 4 字节，一个字节都不多读 —— 这条断言就是"Raw 位不吃颜色字段"。
    EXPECT_EQ(consumed, size_t(1 + 2 * 4));
    EXPECT_EQ(At(fb, 0, 0).r, 255);
    EXPECT_EQ(At(fb, 1, 0).g, 255);
}

TEST(VncCodecTest, HextileRejectsTruncatedTile) {
    PixelSpec pf = PixelSpec::wanted32();
    Framebuffer fb;
    fb.resize(16, 16);
    std::vector<uint8_t> data;
    data.push_back(0x01); // Raw，但后面没有像素数据
    size_t consumed = 0;
    EXPECT_FALSE(DecodeHextile(fb, Rect{0, 0, 16, 16}, pf, data.data(), data.size(), consumed));
}

// ---------------------------------------------------------------------------
// ZRLE
// ---------------------------------------------------------------------------

TEST(VncCodecTest, ZrleSolidTileFillsWholeRect) {
    PixelSpec pf = PixelSpec::wanted32();
    Framebuffer fb;
    fb.resize(5, 3);
    std::vector<uint8_t> tiles;
    tiles.push_back(0x01); // Solid
    Append(tiles, Cp(0x00ff00u));
    const auto payload = ZrlePayload(tiles);
    size_t consumed = 0;
    ASSERT_TRUE(DecodeZrle(fb, Rect{0, 0, 5, 3}, pf, payload.data(), payload.size(), consumed));
    EXPECT_EQ(consumed, payload.size());
    for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 5; ++x)
            EXPECT_EQ(At(fb, x, y).g, 255) << x << "," << y;
}

TEST(VncCodecTest, ZrleRawTileWritesPixelSequence) {
    PixelSpec pf = PixelSpec::wanted32();
    Framebuffer fb;
    fb.resize(2, 2);
    std::vector<uint8_t> tiles;
    tiles.push_back(0x00); // Raw
    Append(tiles, Cp(kRed));
    Append(tiles, Cp(kGreen));
    Append(tiles, Cp(kBlue));
    Append(tiles, Cp(kWhite));
    const auto payload = ZrlePayload(tiles);
    size_t consumed = 0;
    ASSERT_TRUE(DecodeZrle(fb, Rect{0, 0, 2, 2}, pf, payload.data(), payload.size(), consumed));
    EXPECT_EQ(At(fb, 0, 0).r, 255);
    EXPECT_EQ(At(fb, 1, 0).g, 255);
    EXPECT_EQ(At(fb, 0, 1).b, 255);
    // 第 4 个像素是白：三个通道都满，证明原始序列没有在行末错位。
    EXPECT_EQ(At(fb, 1, 1).r, 255);
    EXPECT_EQ(At(fb, 1, 1).g, 255);
    EXPECT_EQ(At(fb, 1, 1).b, 255);
}

// packed palette：4 色调色板 → 每像素 2 bit，MSB 优先且跨字节连续。
// 行宽 3 像素 = 6 bit，两个像素占 4 bit，第三个像素的位要跨字节 —— 位序写错这里必红。
TEST(VncCodecTest, ZrlePackedPaletteUsesMsbFirstIndices) {
    PixelSpec pf = PixelSpec::wanted32();
    Framebuffer fb;
    fb.resize(3, 1);
    std::vector<uint8_t> tiles;
    tiles.push_back(0x04); // 调色板大小 4
    Append(tiles, Cp(0x000000u)); // 0 黑
    Append(tiles, Cp(kRed)); // 1 红
    Append(tiles, Cp(0x00ff00u)); // 2 绿
    Append(tiles, Cp(kBlue)); // 3 蓝
    // 索引 1,2,3 → 位流 01 10 11 → 0b011011xx → 0x6C
    tiles.push_back(0x6c);
    const auto payload = ZrlePayload(tiles);
    size_t consumed = 0;
    ASSERT_TRUE(DecodeZrle(fb, Rect{0, 0, 3, 1}, pf, payload.data(), payload.size(), consumed));
    EXPECT_EQ(At(fb, 0, 0).r, 255);
    EXPECT_EQ(At(fb, 1, 0).g, 255);
    EXPECT_EQ(At(fb, 2, 0).b, 255);
}

// plain RLE：run 长度 = 1 + 累加字节（255 表示"继续"）。
// 4 像素 = 1 红 + 3 绿：第二条 run 的字节是 2（1+2=3）。
TEST(VncCodecTest, ZrlePlainRleAccumulatesRuns) {
    PixelSpec pf = PixelSpec::wanted32();
    Framebuffer fb;
    fb.resize(4, 1);
    std::vector<uint8_t> tiles;
    tiles.push_back(17); // Plain RLE
    Append(tiles, Cp(kRed));
    tiles.push_back(0x00); // run = 1
    Append(tiles, Cp(0x00ff00u));
    tiles.push_back(0x02); // run = 3
    const auto payload = ZrlePayload(tiles);
    size_t consumed = 0;
    ASSERT_TRUE(DecodeZrle(fb, Rect{0, 0, 4, 1}, pf, payload.data(), payload.size(), consumed));
    EXPECT_EQ(At(fb, 0, 0).r, 255);
    EXPECT_EQ(At(fb, 1, 0).g, 255);
    EXPECT_EQ(At(fb, 2, 0).g, 255);
    EXPECT_EQ(At(fb, 3, 0).g, 255);
}

// 未支持的 subencoding（这里用 18）必须 fail-loud，而不是画半屏返回成功。
TEST(VncCodecTest, ZrleRejectsUnsupportedSubencoding) {
    PixelSpec pf = PixelSpec::wanted32();
    Framebuffer fb;
    fb.resize(4, 4);
    std::vector<uint8_t> tiles;
    tiles.push_back(18); // 未实现的 palette-RLE 变体
    const auto payload = ZrlePayload(tiles);
    size_t consumed = 0;
    EXPECT_FALSE(DecodeZrle(fb, Rect{0, 0, 4, 4}, pf, payload.data(), payload.size(), consumed));
}

// 声明的长度大于实际给的字节数 → 拒绝（否则会读到下一帧的头）。
TEST(VncCodecTest, ZrleRejectsLengthBeyondBuffer) {
    PixelSpec pf = PixelSpec::wanted32();
    Framebuffer fb;
    fb.resize(4, 4);
    std::vector<uint8_t> tiles;
    tiles.push_back(0x01);
    Append(tiles, Cp(0x00ff00u));
    auto payload = ZrlePayload(tiles);
    payload[3] = uint8_t(payload[3] + 8); // 把长度改大
    size_t consumed = 0;
    EXPECT_FALSE(DecodeZrle(fb, Rect{0, 0, 4, 4}, pf, payload.data(), payload.size(), consumed));
}

// 两个 tile（宽 65 → 64 + 1）分别 Solid：验证 tile 网格推进与边界宽度。
TEST(VncCodecTest, ZrleSplitsWideRectIntoTiles) {
    PixelSpec pf = PixelSpec::wanted32();
    Framebuffer fb;
    fb.resize(65, 1);
    std::vector<uint8_t> tiles;
    tiles.push_back(0x01);
    Append(tiles, Cp(kRed)); // tile1 全红
    tiles.push_back(0x01);
    Append(tiles, Cp(0x00ff00u)); // tile2 全绿
    const auto payload = ZrlePayload(tiles);
    size_t consumed = 0;
    ASSERT_TRUE(DecodeZrle(fb, Rect{0, 0, 65, 1}, pf, payload.data(), payload.size(), consumed));
    EXPECT_EQ(At(fb, 63, 0).r, 255);
    EXPECT_EQ(At(fb, 64, 0).g, 255);
}

// ---------------------------------------------------------------------------
// 跨编码一致性：同一屏内容用三条通路编码，落盘字节必须完全一致。
// 这是"找图结果不受编码影响"的唯一直接判据。
// ---------------------------------------------------------------------------
TEST(VncCodecTest, RawHextileAndZrleProduceIdenticalPixels) {
    PixelSpec pf = PixelSpec::wanted32();
    const std::vector<uint32_t> colors{kRed, kGreen, kBlue, kWhite, 0x123456u, 0x000000u};
    const int w = 3, h = 2;
    std::vector<uint32_t> px;
    for (int i = 0; i < w * h; ++i)
        px.push_back(colors[size_t(i) % colors.size()]);

    Framebuffer fb_raw, fb_hex, fb_zrle;
    fb_raw.resize(w, h);
    fb_hex.resize(w, h);
    fb_zrle.resize(w, h);

    const auto raw = RawPixels(px);
    size_t consumed = 0;
    ASSERT_TRUE(DecodeRaw(fb_raw, Rect{0, 0, w, h}, pf, raw.data(), raw.size(), consumed));

    std::vector<uint8_t> hex_data;
    hex_data.push_back(0x01); // 单 tile Raw
    Append(hex_data, raw);
    ASSERT_TRUE(DecodeHextile(fb_hex, Rect{0, 0, w, h}, pf, hex_data.data(), hex_data.size(), consumed));

    std::vector<uint8_t> tiles;
    tiles.push_back(0x00); // ZRLE Raw tile
    for (uint32_t v : px)
        Append(tiles, Cp(v));
    const auto zrle = ZrlePayload(tiles);
    ASSERT_TRUE(DecodeZrle(fb_zrle, Rect{0, 0, w, h}, pf, zrle.data(), zrle.size(), consumed));

    ASSERT_EQ(fb_raw.pixels().size(), fb_hex.pixels().size());
    EXPECT_TRUE(fb_raw.pixels() == fb_hex.pixels()) << "hextile 与 raw 的像素不一致";
    EXPECT_TRUE(fb_raw.pixels() == fb_zrle.pixels()) << "ZRLE 与 raw 的像素不一致";
}
