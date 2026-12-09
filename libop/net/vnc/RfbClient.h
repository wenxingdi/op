#ifndef OP_NET_VNC_RFBCLIENT_H_
#define OP_NET_VNC_RFBCLIENT_H_

// 最小可用的 RFB 3.8 客户端（2026-12-09，阶段三 #6 VNC 绑定）。
//
// 目标不是做一个通用 VNC 客户端，而是给"绑定远端屏幕窗口"提供三件事：
//   1) 拿画面：握手 + SetPixelFormat(固定 32bpp) + 增量拉帧，解码进 Framebuffer
//   2) 送输入：PointerEvent / KeyEvent
//   3) 报尺寸：服务端 DesktopSize 变化时同步更新 Framebuffer 尺寸
//
// 线程模型：**同步拉帧**，不另起线程。Capture() 里"请求一帧 → 读到 FramebufferUpdate
// 结束"才返回。这样 UnBindWindow 不存在"线程还在读 socket 而对象已析构"的竞态，
// 也不需要为 Framebuffer 加锁；代价是截图耗时 = 一次服务端往返（局域网内实测 < 10ms）。

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "VncCodec.h"
#include "VncTransport.h"
#include "VncTypes.h"

namespace op::net::vnc {

// 带读缓冲的通道实现（RfbClient.cpp 内定义）。声明在这里是为了让 RfbClient
// 持有它：**读缓冲必须跨调用存活**，否则底层 RecvExact 一次读进来的后续消息
// 会在函数返回时被丢掉，字节流从此错位。
class RfbChannel;

struct RfbOptions {
    std::string password;      // 空 = 只接受 None 认证
    int io_timeout_ms = 5000;  // 单次读写超时
    bool allow_vnc_auth = true;
    // 首选编码（raw=0 / copyrect=1 / hextile=5 / zrle=16）。-1 = 用内置默认顺序。
    // SetEncodings 是把这张表按序交给服务端、由服务端挑第一个它支持的，
    // 所以"首选"只能靠排到表头实现，不能另发一条。
    int preferred_encoding = -1;
};

class RfbClient {
public:
    RfbClient();
    ~RfbClient();
    RfbClient(const RfbClient &) = delete;
    RfbClient &operator=(const RfbClient &) = delete;

    // 连接 + 完整握手（版本/安全/ClientInit/ServerInit/SetPixelFormat/SetEncodings）。
    bool Connect(const std::wstring &endpoint, const RfbOptions &opts, std::string *err);
    void Close();
    bool connected() const { return transport_ != nullptr; }

    int width() const { return width_; }
    int height() const { return height_; }
    const Framebuffer *framebuffer() const { return fb_ ? &*fb_ : nullptr; }
    uint64_t generation() const { return fb_ ? fb_->generation() : 0; }
    const std::string &desktop_name() const { return desktop_name_; }
    const std::string &transport_desc() const { return transport_desc_; }

    // 请求一次 FramebufferUpdate 并处理全部矩形。incremental=false 时要求全量。
    // Bell / CutText / 尺寸变化在循环里就地处理（它们可能夹在画面更新之间）。
    bool RequestUpdate(bool incremental, std::string *err);

    bool SendPointer(int x, int y, int button_mask);
    bool SendKey(uint32_t keysym, bool down);

    const std::string &clipboard() const { return clipboard_; }

private:
    bool handshake(const RfbOptions &opts, std::string *err);
    bool read_server_init(std::string *err);
    bool send_set_pixel_format();
    bool send_set_encodings();
    bool request_update(bool incremental, int x, int y, int w, int h);
    void resize_framebuffer(int w, int h);

    std::unique_ptr<Transport> transport_;
    std::unique_ptr<RfbChannel> chan_;
    std::string transport_desc_;
    std::unique_ptr<Framebuffer> fb_;
    PixelSpec pf_ = PixelSpec::wanted32();
    int width_ = 0;
    int height_ = 0;
    int io_timeout_ms_ = 5000;
    int preferred_encoding_ = -1; // 见 RfbOptions::preferred_encoding

    std::string desktop_name_;
    std::string clipboard_;
};

// Windows 虚拟键 → X11 keysym。VNC 服务端不认识 VK 码，必须转成 keysym。
// 只覆盖主键盘区 + 功能键 + 导航键 + 小键盘；无法映射返回 0（调用方跳过）。
uint32_t VkToKeysym(uint32_t vk);

} // namespace op::net::vnc

#endif // OP_NET_VNC_RFBCLIENT_H_
