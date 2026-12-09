#include "RfbClient.h"
#include "VncCrypto.h" // VncAuthResponse（DES + 位反转），见 VncCrypto.h

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define NOMINMAX
#include <windows.h>

namespace op::net::vnc {

namespace {

// RFB 消息编号（服务端→客户端）
enum ServerMsg : uint8_t {
    kFramebufferUpdate = 0,
    kSetColourMapEntries = 1,
    kBell = 2,
    kServerCutText = 3,
};

// RFB 消息编号（客户端→服务端）
enum ClientMsg : uint8_t {
    kSetPixelFormat = 0,
    kSetEncodings = 2,
    kFramebufferUpdateRequest = 3,
    kKeyEvent = 4,
    kPointerEvent = 5,
};

// 编码号
enum Encoding : int32_t {
    kEncRaw = 0,
    kEncCopyRect = 1,
    kEncHextile = 5,
    kEncZrle = 16,
    kEncDesktopSize = -223, // 旧式 DesktopSize：矩形头里的 w/h 就是新尺寸，无额外负载
};

bool put_u16(std::vector<uint8_t> &b, uint16_t v) {
    b.push_back(uint8_t(v >> 8));
    b.push_back(uint8_t(v & 0xff));
    return true;
}

} // namespace

// 带缓冲的读取器：解码器需要"先看一眼再决定读多少"，
// 裸 Transport::RecvExact 只能精确读，hextile 的可变长度就无从下手。
//
// 缓冲**必须是长期对象**（挂在 RfbClient 上）：底层一次可能读进来好几条消息，
// 每次函数调用新建一个缓冲就会把读多出来的字节丢掉，字节流从此错位。
// 调试开关：只读环境变量、不影响状态机。排 VNC 报文层问题时
// `set OP_VNC_DEBUG=1` 就能看到每步 Ensure 的请求/缺口，比猜快得多。
bool debug_log() {
    static const bool on = std::getenv("OP_VNC_DEBUG") != nullptr;
    return on;
}

class RfbChannel {
public:
    RfbChannel(Transport &t, int timeout_ms) : t_(t), timeout_ms_(timeout_ms) {}

    size_t avail() const { return buf_.size() - pos_; }
    const uint8_t *ptr() const { return buf_.data() + pos_; }

    // 保证 avail() >= need。读失败即视为连接不可恢复（调用方会 Close）：
    // RecvExact 半途超时后字节流已经错位，继续用只会把后续消息解释成垃圾。
    //
    // 只读**缺口这么多字节**，不要"少则读 4KB"（2026-12-10 修）：
    // RecvExact 的语义是"凑满 len 才返回"，早前这里把 12 字节的版本串放大成 4096
    // 字节去收，服务端永远凑不满 → 每次握手都空等满 io_timeout 再报
    // "rfb: no version banner (endpoint is not a VNC server?)"（实测端到端用例
    // 卡满 5008ms）。小请求多几次 recv 无所谓，帧数据的批量读仍走大 Ensure。
    bool Ensure(size_t need) {
        if (debug_log()) {
            std::fprintf(stderr, "[vnc] ensure need=%zu avail=%zu\n", need, avail());
        }
        while (avail() < need) {
            const size_t want = need - avail();
            const size_t old = buf_.size();
            buf_.resize(old + want);
            if (!t_.RecvExact(buf_.data() + old, want, timeout_ms_)) {
                if (debug_log()) {
                    std::fprintf(stderr, "[vnc] ensure FAILED want=%zu (got none)\n", want);
                }
                buf_.resize(old);
                return false;
            }
        }
        return true;
    }

    void Consume(size_t n) {
        pos_ += n;
        if (pos_ >= buf_.size()) {
            buf_.clear();
            pos_ = 0;
        } else if (pos_ >= (1u << 16)) {
            buf_.erase(buf_.begin(), buf_.begin() + std::ptrdiff_t(pos_));
            pos_ = 0;
        }
    }

    bool ReadU8(uint8_t &v) {
        if (!Ensure(1))
            return false;
        v = ptr()[0];
        Consume(1);
        return true;
    }
    bool ReadU16(uint16_t &v) {
        if (!Ensure(2))
            return false;
        v = uint16_t((uint16_t(ptr()[0]) << 8) | ptr()[1]);
        Consume(2);
        return true;
    }
    bool ReadU32(uint32_t &v) {
        if (!Ensure(4))
            return false;
        v = (uint32_t(ptr()[0]) << 24) | (uint32_t(ptr()[1]) << 16) | (uint32_t(ptr()[2]) << 8) | ptr()[3];
        Consume(4);
        return true;
    }
    bool ReadI32(int32_t &v) {
        uint32_t u = 0;
        if (!ReadU32(u))
            return false;
        v = int32_t(u);
        return true;
    }
    bool ReadBytes(std::string &out, size_t n) {
        if (n > (1u << 20)) // CutText 上限 1MB：再大就是协议错，别为它分配
            return false;
        if (!Ensure(n))
            return false;
        out.assign(reinterpret_cast<const char *>(ptr()), n);
        Consume(n);
        return true;
    }
    bool Skip(size_t n) {
        if (!Ensure(n))
            return false;
        Consume(n);
        return true;
    }

private:
    Transport &t_;
    int timeout_ms_;
    std::vector<uint8_t> buf_;
    size_t pos_ = 0;
};

RfbClient::RfbClient() = default;
RfbClient::~RfbClient() { Close(); }

void RfbClient::Close() {
    if (transport_)
        transport_->Close();
    transport_.reset();
    chan_.reset();
    fb_.reset();
}

void RfbClient::resize_framebuffer(int w, int h) {
    if (!fb_)
        fb_ = std::make_unique<Framebuffer>();
    fb_->resize(w, h);
    width_ = w;
    height_ = h;
}

bool RfbClient::Connect(const std::wstring &endpoint, const RfbOptions &opts, std::string *err) {
    Close();
    Endpoint ep;
    if (!ParseEndpoint(endpoint, ep, err))
        return false;
    io_timeout_ms_ = opts.io_timeout_ms > 0 ? opts.io_timeout_ms : 5000;
    preferred_encoding_ = opts.preferred_encoding;
    transport_ = ConnectTransport(ep, io_timeout_ms_, err);
    if (!transport_)
        return false;
    transport_desc_ = transport_->Describe();
    chan_ = std::make_unique<RfbChannel>(*transport_, io_timeout_ms_);
    if (!handshake(opts, err)) {
        Close();
        return false;
    }
    return true;
}

bool RfbClient::handshake(const RfbOptions &opts, std::string *err) {
    RfbChannel &ch = *chan_;

    // ---- 版本协商 ----
    if (!ch.Ensure(12)) {
        if (err)
            *err = "rfb: no version banner (endpoint is not a VNC server?)";
        return false;
    }
    std::string banner(reinterpret_cast<const char *>(ch.ptr()), 12);
    ch.Consume(12);
    if (banner.compare(0, 4, "RFB ") != 0) {
        if (err)
            *err = "rfb: bad banner: " + banner;
        return false;
    }
    const int srv_major = std::atoi(banner.c_str() + 4);
    const int srv_minor = std::atoi(banner.c_str() + 8);
    if (srv_major != 3) {
        if (err)
            *err = "rfb: unsupported protocol version: " + banner;
        return false;
    }
    // 只回 3.3 / 3.7 / 3.8 —— 这三个版本的认证流程有真实差异，
    // 回一个自己没实现的分支等于把错误延后到"读安全类型"那一步。
    const int minor = srv_minor >= 8 ? 8 : (srv_minor >= 7 ? 7 : 3);
    char reply[16] = {0};
    std::snprintf(reply, sizeof(reply), "RFB 003.00%d\n", minor);
    if (!transport_->Send(reinterpret_cast<const uint8_t *>(reply), 12)) {
        if (err)
            *err = "rfb: send version failed";
        return false;
    }

    // ---- 安全类型 ----
    int chosen = 0;
    if (minor >= 7) {
        uint8_t count = 0;
        if (!ch.ReadU8(count)) {
            if (err)
                *err = "rfb: read security type count failed";
            return false;
        }
        if (count == 0) {
            uint32_t reason_len = 0;
            std::string reason;
            if (ch.ReadU32(reason_len) && ch.ReadBytes(reason, reason_len))
                if (err)
                    *err = "rfb: server refused connection: " + reason;
            return false;
        }
        if (!ch.Ensure(count)) {
            if (err)
                *err = "rfb: read security types failed";
            return false;
        }
        std::vector<uint8_t> types(count);
        std::memcpy(types.data(), ch.ptr(), count);
        ch.Consume(count);
        const bool has_none = std::find(types.begin(), types.end(), uint8_t(1)) != types.end();
        const bool has_vnc = std::find(types.begin(), types.end(), uint8_t(2)) != types.end();
        if (has_none) {
            chosen = 1;
        } else if (has_vnc && opts.allow_vnc_auth && !opts.password.empty()) {
            chosen = 2;
        } else {
            if (err) {
                *err = "rfb: no usable security type (server offers";
                for (auto t : types)
                    *err += " " + std::to_string(int(t));
                *err += has_vnc ? "; VNC auth needs a password)" : ")";
            }
            return false;
        }
        const uint8_t sel = uint8_t(chosen);
        if (!transport_->Send(&sel, 1)) {
            if (err)
                *err = "rfb: send security type failed";
            return false;
        }
    } else {
        // 3.3：服务端直接给一个 u32 类型
        uint32_t t = 0;
        if (!ch.ReadU32(t)) {
            if (err)
                *err = "rfb: read security type failed";
            return false;
        }
        if (t == 0) {
            uint32_t reason_len = 0;
            std::string reason;
            if (ch.ReadU32(reason_len) && ch.ReadBytes(reason, reason_len))
                if (err)
                    *err = "rfb: server refused connection: " + reason;
            return false;
        }
        if (t != 1 && t != 2) {
            if (err)
                *err = "rfb: unsupported security type " + std::to_string(t);
            return false;
        }
        if (t == 2 && opts.password.empty()) {
            if (err)
                *err = "rfb: server requires password";
            return false;
        }
        chosen = int(t);
    }

    // ---- 认证 ----
    if (chosen == 2) {
        if (!ch.Ensure(16)) {
            if (err)
                *err = "rfb: read auth challenge failed";
            return false;
        }
        uint8_t challenge[16];
        std::memcpy(challenge, ch.ptr(), 16);
        ch.Consume(16);
        const auto response = VncAuthResponse(opts.password, challenge);
        if (!transport_->Send(response.data(), response.size())) {
            if (err)
                *err = "rfb: send auth response failed";
            return false;
        }
    }
    // 3.3 与 3.8 都会在认证后给 SecurityResult；3.7 的 None 没有这一项。
    if (chosen == 2 || minor >= 8) {
        uint32_t result = 1;
        if (!ch.ReadU32(result)) {
            if (err)
                *err = "rfb: read security result failed";
            return false;
        }
        if (result != 0) {
            std::string reason;
            if (minor >= 8) {
                uint32_t reason_len = 0;
                if (ch.ReadU32(reason_len))
                    ch.ReadBytes(reason, reason_len);
            }
            if (err)
                *err = "rfb: authentication failed" + (reason.empty() ? std::string() : ": " + reason);
            return false;
        }
    }

    // ---- ClientInit：shared=1，不去踢掉别的查看者 ----
    const uint8_t shared = 1;
    if (!transport_->Send(&shared, 1)) {
        if (err)
            *err = "rfb: send client init failed";
        return false;
    }

    if (!read_server_init(err))
        return false;
    if (!send_set_pixel_format())
        return false;

    // 编码偏好顺序：ZRLE（带宽最省）> Hextile（兼容老服务端）> CopyRect（局部滚动）
    // > Raw（兜底，任何服务端都支持）。服务端按自己支持的挑，我们不声明 Tight/JPEG。
    if (!send_set_encodings())
        return false;
    return true;
}

bool RfbClient::read_server_init(std::string *err) {
    RfbChannel &ch = *chan_;
    uint16_t w = 0, h = 0;
    if (!ch.ReadU16(w) || !ch.ReadU16(h)) {
        if (err)
            *err = "rfb: read server init failed";
        return false;
    }
    if (!ch.Ensure(16)) {
        if (err)
            *err = "rfb: read server pixel format failed";
        return false;
    }
    const uint8_t *pf_raw = ch.ptr();
    if (uint16_t((pf_raw[4] << 8) | pf_raw[5]) == 0 || uint16_t((pf_raw[6] << 8) | pf_raw[7]) == 0) {
        // 服务端声明了 0 大小的色域 —— 后续按它做像素提取会除零，直接拒绝。
        if (err)
            *err = "rfb: server announced a degenerate pixel format";
        return false;
    }
    ch.Consume(16);

    uint32_t name_len = 0;
    if (!ch.ReadU32(name_len)) {
        if (err)
            *err = "rfb: read desktop name length failed";
        return false;
    }
    if (name_len > 0 && name_len < 4096) {
        std::string name;
        if (ch.ReadBytes(name, name_len))
            desktop_name_ = name; // 名字读不到不影响绑定
    } else if (name_len > 0) {
        if (!ch.Skip(name_len)) {
            if (err)
                *err = "rfb: read desktop name failed";
            return false;
        }
    }

    if (w == 0 || h == 0 || w > 16384 || h > 16384) {
        if (err)
            *err = "rfb: implausible desktop size " + std::to_string(w) + "x" + std::to_string(h);
        return false;
    }
    // 我们随后会 SetPixelFormat 成 wanted32()，所以解码统一按 32bpp 小端真彩走；
    // 服务端若无视请求按自己格式发，PixelToRgb 的兜底分支保证至少不是整屏花色。
    pf_ = PixelSpec::wanted32();
    resize_framebuffer(w, h);
    return true;
}

bool RfbClient::send_set_pixel_format() {
    std::vector<uint8_t> b;
    b.reserve(20);
    b.push_back(kSetPixelFormat);
    b.push_back(0);
    b.push_back(0);
    b.push_back(0);
    const PixelSpec &p = pf_;
    b.push_back(uint8_t(p.bits_per_pixel));
    b.push_back(uint8_t(p.depth));
    b.push_back(uint8_t(p.big_endian));
    b.push_back(uint8_t(p.true_colour));
    put_u16(b, uint16_t(p.red_max));
    put_u16(b, uint16_t(p.green_max));
    put_u16(b, uint16_t(p.blue_max));
    b.push_back(uint8_t(p.red_shift));
    b.push_back(uint8_t(p.green_shift));
    b.push_back(uint8_t(p.blue_shift));
    b.push_back(0);
    b.push_back(0);
    b.push_back(0);
    return transport_->Send(b.data(), b.size());
}

bool RfbClient::send_set_encodings() {
    int32_t encs[] = {kEncZrle, kEncHextile, kEncCopyRect, kEncRaw};
    // 首选编码排到表头：服务端按序取第一个自己支持的，等价于"优先用这条"。
    // 不在表里的值（含 -1）忽略，保持默认顺序，绝不额外追加未知编码。
    const size_t enc_count = sizeof(encs) / sizeof(encs[0]);
    for (size_t i = 0; i < enc_count; ++i) {
        if (encs[i] == preferred_encoding_) {
            std::swap(encs[0], encs[i]);
            break;
        }
    }
    const uint16_t count = uint16_t(enc_count);
    std::vector<uint8_t> b;
    b.reserve(4 + sizeof(encs));
    b.push_back(kSetEncodings);
    b.push_back(0);
    put_u16(b, count);
    for (int32_t e : encs) {
        const uint32_t u = uint32_t(e);
        b.push_back(uint8_t(u >> 24));
        b.push_back(uint8_t(u >> 16));
        b.push_back(uint8_t(u >> 8));
        b.push_back(uint8_t(u));
    }
    return transport_->Send(b.data(), b.size());
}

bool RfbClient::request_update(bool incremental, int x, int y, int w, int h) {
    std::vector<uint8_t> b;
    b.reserve(10);
    b.push_back(kFramebufferUpdateRequest);
    b.push_back(incremental ? 1 : 0);
    put_u16(b, uint16_t(x));
    put_u16(b, uint16_t(y));
    put_u16(b, uint16_t(w));
    put_u16(b, uint16_t(h));
    return transport_->Send(b.data(), b.size());
}

bool RfbClient::RequestUpdate(bool incremental, std::string *err) {
    if (!transport_ || !chan_) {
        if (err)
            *err = "rfb: not connected";
        return false;
    }
    if (!request_update(incremental, 0, 0, width_, height_)) {
        if (err)
            *err = "rfb: send update request failed";
        Close();
        return false;
    }
    RfbChannel &ch = *chan_;

    // 读到一条 FramebufferUpdate 为止；期间出现的 Bell/CutText/尺寸变化就地处理。
    // 上限 64 条：正常服务端不会连发这么多非画面消息，超了就是协议失步。
    for (int guard = 0; guard < 64; ++guard) {
        uint8_t type = 0;
        if (!ch.ReadU8(type)) {
            if (err)
                *err = "rfb: read server message failed (timeout or disconnect)";
            Close();
            return false;
        }
        switch (type) {
        case kFramebufferUpdate: {
            uint8_t pad = 0;
            uint16_t nrects = 0;
            if (!ch.ReadU8(pad) || !ch.ReadU16(nrects)) {
                if (err)
                    *err = "rfb: read framebuffer update header failed";
                Close();
                return false;
            }
            for (uint16_t i = 0; i < nrects; ++i) {
                uint16_t rx = 0, ry = 0, rw = 0, rh = 0;
                int32_t enc = 0;
                if (!ch.ReadU16(rx) || !ch.ReadU16(ry) || !ch.ReadU16(rw) || !ch.ReadU16(rh) || !ch.ReadI32(enc)) {
                    if (err)
                        *err = "rfb: read rect header failed";
                    Close();
                    return false;
                }
                if (enc == kEncDesktopSize) {
                    // 纯尺寸伪编码：矩形头里的 w/h 就是新尺寸，无负载。
                    if (rw > 0 && rh > 0 && rw <= 16384 && rh <= 16384)
                        resize_framebuffer(rw, rh);
                    continue;
                }
                Rect rect;
                rect.x = rx;
                rect.y = ry;
                rect.w = rw;
                rect.h = rh;
                if (rect.w <= 0 || rect.h <= 0)
                    continue;
                if (!fb_) {
                    if (err)
                        *err = "rfb: rect before server init";
                    Close();
                    return false;
                }
                const size_t bpp = size_t(pf_.bits_per_pixel / 8);
                const size_t worst = size_t(rect.w) * size_t(rect.h) * bpp;

                if (enc == kEncCopyRect) {
                    uint16_t sx = 0, sy = 0;
                    if (!ch.ReadU16(sx) || !ch.ReadU16(sy)) {
                        if (err)
                            *err = "rfb: read copyrect source failed";
                        Close();
                        return false;
                    }
                    // 源与目标可能重叠（滚动），按方向选择行序即可原地拷贝，不必中转缓冲。
                    uint8_t *px = fb_->data();
                    const int fbw = fb_->width(), fbh = fb_->height();
                    if (int(sx) + rect.w <= fbw && int(sy) + rect.h <= fbh && rect.x + rect.w <= fbw &&
                        rect.y + rect.h <= fbh) {
                        const bool down = (rect.y > int(sy)) || (rect.y == int(sy) && rect.x > int(sx));
                        for (int row = 0; row < rect.h; ++row) {
                            const int r = down ? (rect.h - 1 - row) : row;
                            uint8_t *src = px + (size_t(int(sy) + r) * size_t(fbw) + size_t(int(sx))) * 4;
                            uint8_t *dst = px + (size_t(rect.y + r) * size_t(fbw) + size_t(rect.x)) * 4;
                            std::memmove(dst, src, size_t(rect.w) * 4);
                        }
                        fb_->bump_generation();
                    }
                    continue;
                }

                if (enc == kEncZrle) {
                    uint32_t zlen = 0;
                    if (!ch.ReadU32(zlen)) {
                        if (err)
                            *err = "rfb: read zrle length failed";
                        Close();
                        return false;
                    }
                    if (zlen == 0 || zlen > (64u << 20)) {
                        if (err)
                            *err = "rfb: zrle payload length out of range";
                        Close();
                        return false;
                    }
                    if (!ch.Ensure(zlen)) {
                        if (err)
                            *err = "rfb: read zrle payload failed";
                        Close();
                        return false;
                    }
                    size_t consumed = 0;
                    if (!DecodeZrle(*fb_, rect, pf_, ch.ptr(), zlen, consumed)) {
                        if (err)
                            *err = "rfb: zrle decode failed";
                        Close();
                        return false;
                    }
                    ch.Consume(zlen);
                    fb_->bump_generation();
                    continue;
                }

                if (enc == kEncRaw) {
                    if (!ch.Ensure(worst)) {
                        if (err)
                            *err = "rfb: read raw payload failed";
                        Close();
                        return false;
                    }
                    size_t consumed = 0;
                    if (!DecodeRaw(*fb_, rect, pf_, ch.ptr(), worst, consumed)) {
                        if (err)
                            *err = "rfb: raw decode failed";
                        Close();
                        return false;
                    }
                    ch.Consume(consumed);
                    fb_->bump_generation();
                    continue;
                }

                if (enc == kEncHextile) {
                    // hextile 的负载长度不可预知（tile 可能 raw 也可能 subrect 压缩），
                    // 只能"给一段 → 试着解 → 不够再读一段"，最坏不超过整矩形原始字节。
                    bool ok = false;
                    for (int attempt = 0; attempt < 64 && !ok; ++attempt) {
                        const size_t cur = ch.avail();
                        size_t consumed = 0;
                        if (cur >= 1 && DecodeHextile(*fb_, rect, pf_, ch.ptr(), cur, consumed)) {
                            ch.Consume(consumed);
                            ok = true;
                            break;
                        }
                        // 解码器给出"至少还要这么多"就用它，否则按 8KB 递增。
                        size_t want = consumed > cur ? consumed : cur + 8192;
                        if (want > worst)
                            want = worst;
                        if (want <= cur)
                            want = cur + 1; // 已到最坏长度还不成，硬读 1 字节推进，交给 64 次上限兜底
                        if (!ch.Ensure(want)) {
                            if (err)
                                *err = "rfb: read hextile payload failed";
                            Close();
                            return false;
                        }
                    }
                    if (!ok) {
                        if (err)
                            *err = "rfb: hextile decode did not converge";
                        Close();
                        return false;
                    }
                    fb_->bump_generation();
                    continue;
                }

                if (err)
                    *err = "rfb: unsupported encoding " + std::to_string(int(enc));
                Close();
                return false;
            }
            return true; // 一条 FramebufferUpdate 处理完
        }
        case kSetColourMapEntries: {
            // 我们请求的是真彩，正常不会收到；收到就吞掉，否则后续流全错位。
            uint8_t pad = 0;
            uint16_t first = 0, count = 0;
            if (!ch.ReadU8(pad) || !ch.ReadU16(first) || !ch.ReadU16(count)) {
                if (err)
                    *err = "rfb: read colour map header failed";
                Close();
                return false;
            }
            if (!ch.Skip(size_t(count) * 6)) {
                if (err)
                    *err = "rfb: read colour map entries failed";
                Close();
                return false;
            }
            continue;
        }
        case kBell:
            continue;
        case kServerCutText: {
            if (!ch.Skip(3)) {
                Close();
                return false;
            }
            uint32_t len = 0;
            if (!ch.ReadU32(len) || !ch.ReadBytes(clipboard_, len)) {
                if (err)
                    *err = "rfb: read server cut text failed";
                Close();
                return false;
            }
            continue;
        }
        default:
            if (err)
                *err = "rfb: unknown server message " + std::to_string(int(type));
            Close();
            return false;
        }
    }
    if (err)
        *err = "rfb: too many non-framebuffer messages";
    Close();
    return false;
}

bool RfbClient::SendPointer(int x, int y, int button_mask) {
    if (!transport_)
        return false;
    std::vector<uint8_t> b;
    b.reserve(6);
    b.push_back(kPointerEvent);
    b.push_back(uint8_t(button_mask & 0xff));
    put_u16(b, uint16_t(std::min(std::max(x, 0), 65535)));
    put_u16(b, uint16_t(std::min(std::max(y, 0), 65535)));
    return transport_->Send(b.data(), b.size());
}

bool RfbClient::SendKey(uint32_t keysym, bool down) {
    if (!transport_)
        return false;
    std::vector<uint8_t> b;
    b.reserve(8);
    b.push_back(kKeyEvent);
    b.push_back(down ? uint8_t(1) : uint8_t(0));
    put_u16(b, 0);
    b.push_back(uint8_t(keysym >> 24));
    b.push_back(uint8_t(keysym >> 16));
    b.push_back(uint8_t(keysym >> 8));
    b.push_back(uint8_t(keysym));
    return transport_->Send(b.data(), b.size());
}

// ---------------------------------------------------------------------------
// VK → keysym
// ---------------------------------------------------------------------------
// 只覆盖主键区：字母/符号固定映射成"未按 Shift"的 keysym，配合上层单独发
// Shift 的按下/抬起，远端就能得到正确的大小写（VNC 是 keysym 语义，不是字符语义）。
uint32_t VkToKeysym(uint32_t vk) {
    if (vk >= 'A' && vk <= 'Z')
        return vk - 'A' + 'a'; // XK_a = 0x61
    if (vk >= '0' && vk <= '9')
        return vk; // XK_0 = 0x30
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9)
        return 0xFFB0 + (vk - VK_NUMPAD0);
    if (vk >= VK_F1 && vk <= VK_F12)
        return 0xFFBE + (vk - VK_F1);
    switch (vk) {
    case VK_SPACE:
        return 0x20;
    case VK_BACK:
        return 0xFF08;
    case VK_TAB:
        return 0xFF09;
    case VK_RETURN:
        return 0xFF0D;
    case VK_ESCAPE:
        return 0xFF1B;
    case VK_DELETE:
        return 0xFFFF;
    case VK_INSERT:
        return 0xFF63;
    case VK_HOME:
        return 0xFF50;
    case VK_END:
        return 0xFF57;
    case VK_PRIOR:
        return 0xFF55;
    case VK_NEXT:
        return 0xFF56;
    case VK_LEFT:
        return 0xFF51;
    case VK_UP:
        return 0xFF52;
    case VK_RIGHT:
        return 0xFF53;
    case VK_DOWN:
        return 0xFF54;
    case VK_SHIFT:
    case VK_LSHIFT:
    case VK_RSHIFT:
        return 0xFFE1;
    case VK_CONTROL:
    case VK_LCONTROL:
    case VK_RCONTROL:
        return 0xFFE3;
    case VK_MENU:
    case VK_LMENU:
    case VK_RMENU:
        return 0xFFE9;
    case VK_LWIN:
    case VK_RWIN:
        return 0xFFEB;
    case VK_CAPITAL:
        return 0xFFE5;
    case VK_NUMLOCK:
        return 0xFF7F;
    case VK_SNAPSHOT:
        return 0xFF61;
    case VK_SCROLL:
        return 0xFF14;
    case VK_PAUSE:
        return 0xFF13;
    // OEM 键按 US 布局取未按 Shift 的 keysym。
    case VK_OEM_1:
        return 0x3B; // ;
    case VK_OEM_PLUS:
        return 0x3D; // =
    case VK_OEM_COMMA:
        return 0x2C; // ,
    case VK_OEM_MINUS:
        return 0x2D; // -
    case VK_OEM_PERIOD:
        return 0x2E; // .
    case VK_OEM_2:
        return 0x2F; // /
    case VK_OEM_3:
        return 0x60; // `
    case VK_OEM_4:
        return 0x5B; // [
    case VK_OEM_5:
        return 0x5C; // backslash
    case VK_OEM_6:
        return 0x5D; // ]
    case VK_OEM_7:
        return 0x27; // '
    case VK_MULTIPLY:
        return 0xFFAA;
    case VK_ADD:
        return 0xFFAB;
    case VK_SUBTRACT:
        return 0xFFAD;
    case VK_DECIMAL:
        return 0xFFAE;
    case VK_DIVIDE:
        return 0xFFAF;
    default:
        return 0;
    }
}

} // namespace op::net::vnc
