#ifndef OP_NET_VNC_TYPES_H_
#define OP_NET_VNC_TYPES_H_

// VNC（RFB 3.x）客户端共用的数据类型与像素/帧缓冲契约（2026-12-09，功能增强规划 阶段三 #6）。
//
// 分层：
//   VncTypes.h    —— 纯数据 + 像素写入（本文件，无 socket / 无 ORT / 无 Win32 依赖以外的头）
//   VncCrypto.h   —— DES（VNC 认证）与 SHA1（WebSocket 握手）
//   VncCodec.h    —— DEFLATE 解压 + hextile / zrle 解码
//   VncTransport.h—— TCP / 命名管道 / WebSocket 三种承载
//   RfbClient.h   —— 握手 + 帧循环
//   capture/backends/VncCapture —— 接进现有图色通路
//
// 为什么像素写入放在这里而不是各解码器里各写一份：hextile / zrle / raw 三条路径必须
// 产出**逐字节一致**的 BGRA，否则同一屏内容在不同编码下找图结果会不一样，而这种偏差
// 只有拿到跨编码对照测试里才会露头。

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace op::net::vnc {

// 服务端下发的像素格式（ServerInit / SetPixelFormat 后的 16 字节）。
struct PixelSpec {
    int bits_per_pixel = 32;
    int depth = 24;
    int big_endian = 0;   // 0=小端
    int true_colour = 1;
    int red_max = 255;
    int green_max = 255;
    int blue_max = 255;
    int red_shift = 16;
    int green_shift = 8;
    int blue_shift = 0;

    // 客户端请求的格式（我们统一要 32bpp 小端 RGB888，省掉所有转换分支）。
    static PixelSpec wanted32() {
        PixelSpec p;
        p.bits_per_pixel = 32;
        p.depth = 24;
        p.big_endian = 0;
        p.true_colour = 1;
        p.red_max = p.green_max = p.blue_max = 255;
        p.red_shift = 16;
        p.green_shift = 8;
        p.blue_shift = 0;
        return p;
    }
};

struct Rect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
};

// 帧缓冲：统一 BGRA（与 libop 内部 color_t / Image 一致）。
class Framebuffer {
public:
    void resize(int width, int height) {
        if (width == width_ && height == height_ && !pixels_.empty())
            return;
        width_ = width;
        height_ = height;
        pixels_.assign(size_t(width) * size_t(height) * 4, 0);
        generation_ = 0;
    }
    int width() const { return width_; }
    int height() const { return height_; }
    const uint8_t *data() const { return pixels_.data(); }
    uint8_t *data() { return pixels_.data(); }
    const std::vector<uint8_t> &pixels() const { return pixels_; }
    // 每次成功写入一个矩形后 +1，供"画面有没有更新"的判据使用。
    uint64_t generation() const { return generation_; }
    void bump_generation() { ++generation_; }

    // 单像素写入（BGRA）。越界静默丢弃 —— 服务端发来超界矩形是常见协议噪声，
    // 直接崩掉整个拉流线程的代价远大于少画几个像素。
    void setPixel(int x, int y, uint8_t b, uint8_t g, uint8_t r) {
        if (x < 0 || y < 0 || x >= width_ || y >= height_)
            return;
        uint8_t *p = &pixels_[(size_t(y) * size_t(width_) + size_t(x)) * 4];
        p[0] = b;
        p[1] = g;
        p[2] = r;
        p[3] = 255;
    }

    void fillRect(const Rect &r, uint8_t b, uint8_t g, uint8_t rr) {
        for (int y = r.y; y < r.y + r.h; ++y)
            for (int x = r.x; x < r.x + r.w; ++x)
                setPixel(x, y, b, g, rr);
    }

private:
    int width_ = 0;
    int height_ = 0;
    uint64_t generation_ = 0;
    std::vector<uint8_t> pixels_;
};

// 从服务端像素格式的一像素原始字节取 (r,g,b)。
// 本客户端统一请求 wanted32()，正常情况下只会走"32bpp 小端真彩"这一条；
// 但服务端可能无视请求（老服务端/被改写的实现），所以这里保留完整兜底，
// 让画面至少不是全黑，而不是整屏花掉。
inline void PixelToRgb(const PixelSpec &pf, const uint8_t *p, uint8_t &r, uint8_t &g, uint8_t &b) {
    if (pf.true_colour) {
        uint32_t v = 0;
        const int bytes = pf.bits_per_pixel / 8;
        if (pf.big_endian) {
            for (int i = 0; i < bytes && i < 4; ++i)
                v = (v << 8) | p[i];
        } else {
            for (int i = bytes - 1; i >= 0; --i)
                v = (v << 8) | (i < 4 ? p[i] : 0);
        }
        const auto extract = [&](int shift, int maxv) -> uint8_t {
            if (maxv <= 0)
                return 0;
            const uint32_t raw = (v >> shift) & uint32_t(maxv);
            return uint8_t((raw * 255u) / uint32_t(maxv));
        };
        r = extract(pf.red_shift, pf.red_max);
        g = extract(pf.green_shift, pf.green_max);
        b = extract(pf.blue_shift, pf.blue_max);
        return;
    }
    // 非真彩（colour map）在 VNC 里几乎绝迹；按灰度兜底，避免解码器为它长出分支。
    const uint8_t idx = p[0];
    r = g = b = idx;
}

} // namespace op::net::vnc

#endif // OP_NET_VNC_TYPES_H_
