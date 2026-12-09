#include "VncCodec.h"

#include <algorithm>
#include <cstring>

namespace op::net::vnc {
namespace {

// 为什么自己写 inflate 而不链 zlib（2026-12-10）：
// 仓库里确实有 zlib.lib（OpenCV 静态链把它带进了 libop），但 **zlib.h 不在 libop 的
// include 路径上**（只在 build/_deps/opencv/opencv-5.0.0/3rdparty/zlib/ 里），为了一个
// ZRLE 去改全局 include 目录、且 OpenCV 关闭时又要另想办法，代价高于收益。DEFLATE 是
// 定长规范（RFC1951），自己实现还能拿构造好的字节流做确定性单测。
//
// 解码器一律"纯函数 + 显式 consumed"，不碰 socket、不抛异常：出问题时返回 false，
// 由调用方决定是"等更多数据"还是"协议错，断开重连"。

constexpr size_t kMaxOutput = 64u * 1024u * 1024u; // 单条 zlib 流解压上限，防解压炸弹

// ---------------------------------------------------------------- 位流

struct BitReader {
    const uint8_t *data = nullptr;
    size_t size = 0; // 字节数
    size_t bit = 0;  // 已消费位数

    size_t avail() const {
        const size_t total = size * 8;
        return total > bit ? total - bit : 0;
    }

    // n <= 16；调用方必须先保证 avail() >= n。
    uint32_t read(int n) {
        uint32_t v = 0;
        for (int i = 0; i < n; ++i) {
            const size_t b = bit + size_t(i);
            v |= uint32_t((data[b >> 3] >> (b & 7)) & 1u) << i;
        }
        bit += size_t(n);
        return v;
    }

    uint32_t read_safe(int n, bool &ok) {
        if (avail() < size_t(n)) {
            ok = false;
            return 0;
        }
        return read(n);
    }

    void align() { bit = (bit + 7) & ~size_t(7); }
};

// ---------------------------------------------------------------- 霍夫曼表

// 规范霍夫曼（canonical Huffman）：count[len] 记录各码长的符号数，symbol 按码长升序排列。
// build 的返回值与 zlib/puff 一致：<0 表示码长过订阅（非法流）；>=0 表示还剩几个空码位
// （不完整但可解 —— 例如"整段没有任何距离码"的流）。
struct HuffTable {
    uint16_t count[16];
    std::vector<uint16_t> symbol;

    void reset() {
        std::memset(count, 0, sizeof(count));
        symbol.clear();
    }

    int build(const uint8_t *lens, int n) {
        reset();
        for (int i = 0; i < n; ++i)
            count[lens[i] & 0x0f]++;
        if (count[0] == n)
            return 1; // 全零：合法但不可解（调用方不会去 decode）
        int left = 1;
        for (int len = 1; len <= 15; ++len) {
            left <<= 1;
            left -= int(count[len]);
            if (left < 0)
                return left;
        }
        uint16_t offs[16];
        offs[1] = 0;
        for (int len = 1; len < 15; ++len)
            offs[len + 1] = uint16_t(offs[len] + count[len]);
        symbol.assign(size_t(n), 0);
        for (int s = 0; s < n; ++s) {
            if (lens[s])
                symbol[offs[lens[s]]++] = uint16_t(s);
        }
        return left;
    }

    // -1 = 数据不足或非法码（本实现不区分：位上说不清就是流坏了）。
    int decode(BitReader &br) const {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= 15; ++len) {
            if (br.avail() < 1)
                return -1;
            code |= int(br.read(1));
            const int cnt = int(count[len]);
            if (code - first < cnt)
                return int(symbol[size_t(index + (code - first))]);
            index += cnt;
            first = (first + cnt) << 1;
            code <<= 1;
        }
        return -1;
    }
};

const uint16_t kLenBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                               31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const uint8_t kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const uint16_t kDistBase[30] = {1,    2,    3,    4,    5,     7,     9,     13,    17,    25,    33,
                                49,   65,   97,   129,  193,   257,   385,   513,   769,   1025,  1537,
                                2049, 3073, 4097, 6145, 8193,  12289, 16385, 24577};
const uint8_t kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
const uint8_t kCodeLenOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

uint32_t adler32(const uint8_t *data, size_t len) {
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < len; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

// 解一段裸 DEFLATE 流（不含 zlib 头尾）。成功后 br.bit 停在最后一个块结束处（未对齐）。
bool InflateRaw(BitReader &br, std::vector<uint8_t> &out) {
    bool ok = true;
    for (;;) {
        const uint32_t is_final = br.read_safe(1, ok);
        if (!ok)
            return false;
        const uint32_t type = br.read_safe(2, ok);
        if (!ok)
            return false;

        if (type == 0) { // stored：字节对齐 + LEN/NLEN
            br.align();
            const uint32_t lenw = br.read_safe(16, ok);
            if (!ok)
                return false;
            const uint32_t nlenw = br.read_safe(16, ok);
            if (!ok)
                return false;
            if ((lenw ^ 0xffffu) != nlenw)
                return false;
            if (br.avail() < size_t(lenw) * 8)
                return false;
            if (out.size() + lenw > kMaxOutput)
                return false;
            for (uint32_t i = 0; i < lenw; ++i)
                out.push_back(uint8_t(br.read(8)));
            if (is_final)
                return true;
            continue;
        }
        if (type == 3)
            return false; // 保留值

        HuffTable lit, dist;
        if (type == 1) { // 固定霍夫曼
            uint8_t lens[288 + 32];
            int n = 0;
            for (int i = 0; i < 144; ++i)
                lens[n++] = 8;
            for (int i = 0; i < 112; ++i)
                lens[n++] = 9;
            for (int i = 0; i < 24; ++i)
                lens[n++] = 7;
            for (int i = 0; i < 8; ++i)
                lens[n++] = 8;
            if (lit.build(lens, 288) < 0)
                return false;
            for (int i = 0; i < 32; ++i)
                lens[i] = 5;
            if (dist.build(lens, 32) < 0)
                return false;
        } else { // 动态霍夫曼
            const int hlit = int(br.read_safe(5, ok)) + 257;
            if (!ok)
                return false;
            const int hdist = int(br.read_safe(5, ok)) + 1;
            if (!ok)
                return false;
            const int hclen = int(br.read_safe(4, ok)) + 4;
            if (!ok)
                return false;
            if (hlit > 288 || hdist > 32)
                return false;

            uint8_t clens[19];
            std::memset(clens, 0, sizeof(clens));
            for (int i = 0; i < hclen; ++i) {
                const uint32_t v = br.read_safe(3, ok);
                if (!ok)
                    return false;
                clens[kCodeLenOrder[i]] = uint8_t(v);
            }
            HuffTable cl;
            if (cl.build(clens, 19) < 0)
                return false;

            uint8_t lens[288 + 32];
            std::memset(lens, 0, sizeof(lens));
            int n = 0;
            while (n < hlit + hdist) {
                const int sym = cl.decode(br);
                if (sym < 0)
                    return false;
                if (sym < 16) {
                    lens[n++] = uint8_t(sym);
                    continue;
                }
                uint8_t val = 0;
                int rep = 0;
                if (sym == 16) { // 重复上一个码长 3..6 次
                    if (n == 0)
                        return false;
                    val = lens[n - 1];
                    const uint32_t e = br.read_safe(2, ok);
                    if (!ok)
                        return false;
                    rep = 3 + int(e);
                } else if (sym == 17) { // 连续 0：3..10 个
                    const uint32_t e = br.read_safe(3, ok);
                    if (!ok)
                        return false;
                    rep = 3 + int(e);
                } else { // sym == 18：连续 0：11..138 个
                    const uint32_t e = br.read_safe(7, ok);
                    if (!ok)
                        return false;
                    rep = 11 + int(e);
                }
                if (n + rep > hlit + hdist)
                    return false;
                for (int i = 0; i < rep; ++i)
                    lens[n++] = val;
            }
            if (lens[256] == 0)
                return false; // 没有 EOB 码：流不完整，必然解不完
            if (lit.build(lens, hlit) < 0)
                return false;
            if (dist.build(lens + hlit, hdist) < 0)
                return false;
        }

        // 指令流：<256 字面量，256 结束块，257..285 长度码 + 距离码
        for (;;) {
            const int sym = lit.decode(br);
            if (sym < 0)
                return false;
            if (sym < 256) {
                if (out.size() + 1 > kMaxOutput)
                    return false;
                out.push_back(uint8_t(sym));
                continue;
            }
            if (sym == 256)
                break;
            const int li = sym - 257;
            if (li >= 29)
                return false;
            const uint32_t lext = br.read_safe(kLenExtra[li], ok);
            if (!ok)
                return false;
            const size_t copy_len = size_t(kLenBase[li]) + size_t(lext);

            const int ds = dist.decode(br);
            if (ds < 0 || ds >= 30)
                return false;
            const uint32_t dext = br.read_safe(kDistExtra[ds], ok);
            if (!ok)
                return false;
            const size_t back = size_t(kDistBase[ds]) + size_t(dext);
            if (back == 0 || back > out.size())
                return false;
            if (out.size() + copy_len > kMaxOutput)
                return false;
            // 逐字节复制：源与目标可重叠（LZ77 的"复制刚写过的内容"）
            for (size_t i = 0; i < copy_len; ++i)
                out.push_back(out[out.size() - back]);
        }

        if (is_final)
            return true;
    }
}

// ---------------------------------------------------------------- 像素工具

inline uint32_t load_le(const uint8_t *p, int bytes) {
    uint32_t v = 0;
    for (int i = bytes - 1; i >= 0; --i)
        v = (v << 8) | p[i];
    return v;
}

inline uint32_t load_be(const uint8_t *p, int bytes) {
    uint32_t v = 0;
    for (int i = 0; i < bytes; ++i)
        v = (v << 8) | p[i];
    return v;
}

inline void value_to_rgb(const PixelSpec &pf, uint32_t v, uint8_t &r, uint8_t &g, uint8_t &b) {
    if (!pf.true_colour) {
        r = g = b = uint8_t(v & 0xffu);
        return;
    }
    const auto ex = [&](int shift, int maxv) -> uint8_t {
        if (maxv <= 0)
            return 0;
        const uint32_t raw = (v >> shift) & uint32_t(maxv);
        return uint8_t((raw * 255u) / uint32_t(maxv));
    };
    r = ex(pf.red_shift, pf.red_max);
    g = ex(pf.green_shift, pf.green_max);
    b = ex(pf.blue_shift, pf.blue_max);
}

// ZRLE 的 "CPIXEL"：32bpp 且三通道都落在低 24 位时，网上只传 3 字节（省 25% 带宽）。
int cpixel_bytes(const PixelSpec &pf) {
    const int bpp = std::max(1, (pf.bits_per_pixel + 7) / 8);
    if (bpp != 4 || !pf.true_colour)
        return bpp;
    const uint32_t used = (uint32_t(pf.red_max) << pf.red_shift) | (uint32_t(pf.green_max) << pf.green_shift) |
                          (uint32_t(pf.blue_max) << pf.blue_shift);
    return (used & ~0x00ffffffu) == 0 ? 3 : 4;
}

inline uint32_t read_cpixel(const PixelSpec &pf, const uint8_t *p, int cpsize) {
    return pf.big_endian ? load_be(p, cpsize) : load_le(p, cpsize);
}

} // namespace

// ---------------------------------------------------------------- zlib 流

bool ZlibInflater::InflateAll(const uint8_t *in, size_t in_len, std::vector<uint8_t> &out, size_t &consumed_in) {
    out.clear();
    consumed_in = 0;
    if (!in || in_len < 6)
        return false;

    const uint8_t cmf = in[0];
    const uint8_t flg = in[1];
    if ((cmf & 0x0fu) != 8)
        return false; // CM 不是 deflate
    if (((uint32_t(cmf) << 8) | uint32_t(flg)) % 31u != 0)
        return false; // FCHECK 校验失败
    if ((flg & 0x20u) != 0)
        return false; // FDICT：ZRLE 永不带预置字典

    BitReader br;
    br.data = in + 2;
    br.size = in_len - 2;

    if (!InflateRaw(br, out)) {
        consumed_in = 2 + (br.bit + 7) / 8;
        return false;
    }
    br.align();
    const size_t used = (br.bit + 7) / 8;
    if (2 + used + 4 > in_len) {
        consumed_in = in_len;
        return false;
    }
    const uint8_t *tail = in + 2 + used;
    const uint32_t want = (uint32_t(tail[0]) << 24) | (uint32_t(tail[1]) << 16) | (uint32_t(tail[2]) << 8) | uint32_t(tail[3]);
    if (adler32(out.data(), out.size()) != want) {
        consumed_in = 2 + used + 4;
        return false;
    }
    consumed_in = 2 + used + 4;
    return true;
}

// ---------------------------------------------------------------- raw

bool DecodeRaw(Framebuffer &fb, const Rect &rect, const PixelSpec &pf, const uint8_t *data, size_t len,
               size_t &consumed) {
    if (!data || rect.w <= 0 || rect.h <= 0)
        return false;
    const int bpp = std::max(1, (pf.bits_per_pixel + 7) / 8);
    const size_t need = size_t(rect.w) * size_t(rect.h) * size_t(bpp);
    if (len < need)
        return false;
    const bool le = pf.big_endian == 0;
    size_t pos = 0;
    for (int y = 0; y < rect.h; ++y) {
        for (int x = 0; x < rect.w; ++x) {
            const uint8_t *p = data + pos;
            pos += size_t(bpp);
            const uint32_t v = le ? load_le(p, bpp) : load_be(p, bpp);
            uint8_t r, g, b;
            value_to_rgb(pf, v, r, g, b);
            fb.setPixel(rect.x + x, rect.y + y, b, g, r);
        }
    }
    consumed = need;
    return true;
}

// ---------------------------------------------------------------- hextile

// RFC 6143 §7.7.4：矩形拆成 16x16 的 tile，每 tile 一个 subencoding 字节：
//   bit0 Raw(整块原始像素) / bit1 背景色存在 / bit2 前景色存在 /
//   bit3 anySubrects / bit4 subrectsColoured(每个子矩形自带颜色)
// 子矩形用两个字节描述：(x<<4|y) 与 ((w-1)<<4|(h-1))，各 4 bit → 最大 16x16。
bool DecodeHextile(Framebuffer &fb, const Rect &rect, const PixelSpec &pf, const uint8_t *data, size_t len,
                   size_t &consumed) {
    if (!data || rect.w <= 0 || rect.h <= 0)
        return false;
    const int bpp = std::max(1, (pf.bits_per_pixel + 7) / 8);
    size_t pos = 0;

    // 前景/背景色在同一矩形的 tile 之间是"粘"的，所以循环外定义。
    uint8_t bg_r = 0, bg_g = 0, bg_b = 0;
    uint8_t fg_r = 0, fg_g = 0, fg_b = 0;

    for (int ty = 0; ty < rect.h; ty += 16) {
        const int th = std::min(16, rect.h - ty);
        for (int tx = 0; tx < rect.w; tx += 16) {
            const int tw = std::min(16, rect.w - tx);
            if (pos + 1 > len)
                return false;
            const uint8_t sub = data[pos++];
            const int x0 = rect.x + tx;
            const int y0 = rect.y + ty;

            if ((sub & 0x01u) != 0) { // Raw：整块像素
                const size_t need = size_t(tw) * size_t(th) * size_t(bpp);
                if (pos + need > len)
                    return false;
                for (int y = 0; y < th; ++y) {
                    const uint8_t *row = data + pos + size_t(y) * size_t(tw) * size_t(bpp);
                    for (int x = 0; x < tw; ++x) {
                        const uint8_t *p = row + size_t(x) * size_t(bpp);
                        const uint32_t v = pf.big_endian ? load_be(p, bpp) : load_le(p, bpp);
                        uint8_t r, g, b;
                        value_to_rgb(pf, v, r, g, b);
                        fb.setPixel(x0 + x, y0 + y, b, g, r);
                    }
                }
                pos += need;
                continue;
            }

            if ((sub & 0x02u) != 0) { // 背景色
                if (pos + size_t(bpp) > len)
                    return false;
                value_to_rgb(pf, pf.big_endian ? load_be(data + pos, bpp) : load_le(data + pos, bpp), bg_r, bg_g, bg_b);
                pos += size_t(bpp);
            }
            if ((sub & 0x04u) != 0) { // 前景色
                if (pos + size_t(bpp) > len)
                    return false;
                value_to_rgb(pf, pf.big_endian ? load_be(data + pos, bpp) : load_le(data + pos, bpp), fg_r, fg_g, fg_b);
                pos += size_t(bpp);
            }

            // 先铺背景（含"背景色刚被这条指令更新"的情形）
            fb.fillRect(Rect{x0, y0, tw, th}, bg_b, bg_g, bg_r);
            if ((sub & 0x08u) == 0)
                continue;

            if (pos + 1 > len)
                return false;
            const int count = int(data[pos++]);
            const bool coloured = (sub & 0x10u) != 0;
            for (int i = 0; i < count; ++i) {
                uint8_t r = fg_r, g = fg_g, b = fg_b;
                if (coloured) {
                    if (pos + size_t(bpp) > len)
                        return false;
                    value_to_rgb(pf, pf.big_endian ? load_be(data + pos, bpp) : load_le(data + pos, bpp), r, g, b);
                    pos += size_t(bpp);
                }
                if (pos + 2 > len)
                    return false;
                const int sx = (data[pos] >> 4) & 0x0f;
                const int sy = data[pos] & 0x0f;
                const int sw = ((data[pos + 1] >> 4) & 0x0f) + 1;
                const int sh = (data[pos + 1] & 0x0f) + 1;
                pos += 2;
                fb.fillRect(Rect{x0 + sx, y0 + sy, sw, sh}, b, g, r);
            }
        }
    }
    consumed = pos;
    return true;
}

// ---------------------------------------------------------------- zrle

// RFC 6143 §7.7.6：矩形 = 4 字节长度 + 该长度的 zlib 流；解出来的 tile 数据按
// 64x64 切块，每块首字节 subencoding：
//   0       Raw（原始 CPIXEL 序列）
//   1       Solid（1 个 CPIXEL 铺满）
//   2..16   Packed palette（这么大的调色板 + 定长索引位流，MSB 优先）
//   17      Plain RLE（CPIXEL + 255 累加的行程长度）
// 其它值（含 128+ 的 palette-RLE 变体）一律 fail-loud：现代服务端不发，真遇到就
// 断开重连（会重新协商回 raw 兜底），不要静默画错。
bool DecodeZrle(Framebuffer &fb, const Rect &rect, const PixelSpec &pf, const uint8_t *data, size_t len,
                size_t &consumed) {
    if (!data || rect.w <= 0 || rect.h <= 0 || len < 4)
        return false;
    const uint32_t zlen = (uint32_t(data[0]) << 24) | (uint32_t(data[1]) << 16) | (uint32_t(data[2]) << 8) | uint32_t(data[3]);
    if (size_t(zlen) > len - 4)
        return false;

    std::vector<uint8_t> plain;
    size_t used = 0;
    ZlibInflater inf;
    if (!inf.InflateAll(data + 4, zlen, plain, used))
        return false;
    consumed = 4 + size_t(zlen);

    const int cps = cpixel_bytes(pf);
    size_t pos = 0;

    for (int ty = 0; ty < rect.h; ty += 64) {
        const int th = std::min(64, rect.h - ty);
        for (int tx = 0; tx < rect.w; tx += 64) {
            const int tw = std::min(64, rect.w - tx);
            const int x0 = rect.x + tx;
            const int y0 = rect.y + ty;
            if (pos + 1 > plain.size())
                return false;
            const uint8_t sub = plain[pos++];

            if (sub == 0) { // Raw
                const size_t need = size_t(tw) * size_t(th) * size_t(cps);
                if (pos + need > plain.size())
                    return false;
                for (int y = 0; y < th; ++y) {
                    for (int x = 0; x < tw; ++x) {
                        uint8_t r, g, b;
                        value_to_rgb(pf, read_cpixel(pf, plain.data() + pos, cps), r, g, b);
                        pos += size_t(cps);
                        fb.setPixel(x0 + x, y0 + y, b, g, r);
                    }
                }
                continue;
            }
            if (sub == 1) { // Solid
                if (pos + size_t(cps) > plain.size())
                    return false;
                uint8_t r, g, b;
                value_to_rgb(pf, read_cpixel(pf, plain.data() + pos, cps), r, g, b);
                pos += size_t(cps);
                fb.fillRect(Rect{x0, y0, tw, th}, b, g, r);
                continue;
            }
            if (sub >= 2 && sub <= 16) { // Packed palette
                const int pal_size = int(sub);
                if (pos + size_t(pal_size) * size_t(cps) > plain.size())
                    return false;
                // 注意：不能写 `std::vector<uint32_t> pal(size_t(pal_size));`
                // —— 那是 most vexing parse，会被当成函数声明（pal_size 被读成参数名）。
                std::vector<uint32_t> pal;
                pal.resize(size_t(pal_size));
                for (int i = 0; i < pal_size; ++i) {
                    pal[size_t(i)] = read_cpixel(pf, plain.data() + pos, cps);
                    pos += size_t(cps);
                }
                int bits = 0;
                while ((1 << bits) < pal_size)
                    ++bits;
                const size_t tile_px = size_t(tw) * size_t(th);
                const size_t need_bytes = (tile_px * size_t(bits) + 7) / 8;
                if (pos + need_bytes > plain.size())
                    return false;
                const uint8_t *bits_data = plain.data() + pos;
                size_t bitpos = 0;
                for (size_t i = 0; i < tile_px; ++i) {
                    uint32_t idx = 0;
                    for (int k = 0; k < bits; ++k) {
                        const size_t bp = bitpos + size_t(k);
                        idx = (idx << 1) | uint32_t((bits_data[bp >> 3] >> (7 - (bp & 7))) & 1u);
                    }
                    bitpos += size_t(bits);
                    if (idx >= size_t(pal_size))
                        return false;
                    uint8_t r, g, b;
                    value_to_rgb(pf, pal[idx], r, g, b);
                    fb.setPixel(x0 + int(i % size_t(tw)), y0 + int(i / size_t(tw)), b, g, r);
                }
                pos += need_bytes;
                continue;
            }
            if (sub == 17) { // Plain RLE
                const size_t tile_px = size_t(tw) * size_t(th);
                size_t done = 0;
                while (done < tile_px) {
                    if (pos + size_t(cps) > plain.size())
                        return false;
                    const uint32_t v = read_cpixel(pf, plain.data() + pos, cps);
                    pos += size_t(cps);
                    uint32_t run = 1;
                    for (;;) {
                        if (pos + 1 > plain.size())
                            return false;
                        const uint8_t b = plain[pos++];
                        run += uint32_t(b);
                        if (b != 255)
                            break;
                    }
                    if (done + size_t(run) > tile_px)
                        run = uint32_t(tile_px - done); // 越界行程截断：宁可少画，不要崩
                    uint8_t r, g, b;
                    value_to_rgb(pf, v, r, g, b);
                    for (uint32_t i = 0; i < run; ++i) {
                        const size_t idx = done + size_t(i);
                        fb.setPixel(x0 + int(idx % size_t(tw)), y0 + int(idx / size_t(tw)), b, g, r);
                    }
                    done += size_t(run);
                }
                continue;
            }
            return false; // 未支持的 subencoding
        }
    }
    return true;
}

} // namespace op::net::vnc
