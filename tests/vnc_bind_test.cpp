// VNC 绑定（2026-12-09，功能增强规划 阶段三 #6）
//
// 覆盖两层：
//   1) 纯逻辑层：端点串 + 选项解析（VncBindSpec）。判据要精确到值 —— 端口/编码/超时
//      写错时协议层照样能连上，出错点远了十倍。
//   2) 端到端层：本进程内起一个**最小 RFB 3.8 服务端**（None 认证 + raw 编码），
//      用真实 TCP 走完 BindWindowEx → 取色 → 鼠标/键盘事件 → 解绑全链路。
//
// 为什么必须自带服务端而不是"环境里有 VNC 才测"：绑定的失败态几乎全是静默的
// （连不上、握不过、取到全黑、事件不发），靠环境跳过等于这条新通路永远没有判据。
//
// 反向验证原则：把 VncCapture::requestCapture 里的 memcpy 去掉 → 取色用例立刻红；
// 把 VncMouse::pointer 的 SendPointer 换成不发 → 事件用例红。

// winsock2.h 必须先于任何拉进 windows.h 的头（test_support.h 就会拉），
// 否则退化成 winsock.h，满屏 sockaddr/fd_set 重定义。
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include "test_support.h"

#include "../libop/net/vnc/VncBindSpec.h"

#include <atomic>
#include <array>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace {

using op::net::vnc::TransportKind;
using op::net::vnc::VncBindSpec;

// ---------------------------------------------------------------------------
// 最小 RFB 3.8 服务端
// ---------------------------------------------------------------------------
class FakeRfbServer {
  public:
    static constexpr int kWidth = 64;
    static constexpr int kHeight = 48;

    ~FakeRfbServer() { Stop(); }

    bool Start() {
        WSADATA wsa{};
        if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
            return false;
        wsa_started_ = true;

        listen_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listen_ == INVALID_SOCKET)
            return false;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
        addr.sin_port = 0; // 系统分配端口，避免与本机真 VNC 撞车
        if (::bind(listen_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0)
            return false;
        if (::listen(listen_, 1) != 0)
            return false;
        int len = sizeof(addr);
        if (::getsockname(listen_, reinterpret_cast<sockaddr *>(&addr), &len) != 0)
            return false;
        port_ = ::ntohs(addr.sin_port);

        thread_ = std::thread([this]() { serve(); });
        return true;
    }

    void Stop() {
        stop_ = true;
        if (client_ != INVALID_SOCKET) {
            ::shutdown(client_, SD_BOTH);
            ::closesocket(client_);
            client_ = INVALID_SOCKET;
        }
        if (listen_ != INVALID_SOCKET) {
            ::closesocket(listen_);
            listen_ = INVALID_SOCKET;
        }
        if (thread_.joinable())
            thread_.join();
        if (wsa_started_) {
            ::WSACleanup();
            wsa_started_ = false;
        }
    }

    uint16_t port() const { return port_; }

    // 服务端下发的当前画面颜色（RGB），测试改它来验证"实时帧"而非缓存。
    void SetColor(uint8_t r, uint8_t g, uint8_t b) {
        std::lock_guard<std::mutex> lk(mu_);
        r_ = r;
        g_ = g;
        b_ = b;
    }

    struct PointerEvent {
        int x;
        int y;
        int mask;
    };

    std::vector<PointerEvent> pointers() {
        std::lock_guard<std::mutex> lk(mu_);
        return pointers_;
    }

    std::vector<std::pair<uint32_t, bool>> keys() {
        std::lock_guard<std::mutex> lk(mu_);
        return keys_;
    }

    int update_requests() {
        std::lock_guard<std::mutex> lk(mu_);
        return update_requests_;
    }

    bool handshake_done() {
        std::lock_guard<std::mutex> lk(mu_);
        return handshake_done_;
    }

  private:
    template <typename T> bool read_bytes(T *buf, size_t n) {
        size_t got = 0;
        auto *p = reinterpret_cast<char *>(buf);
        while (got < n) {
            const int r = ::recv(client_, p + got, int(n - got), 0);
            if (r <= 0)
                return false;
            got += size_t(r);
        }
        return true;
    }

    bool write_bytes(const void *buf, size_t n) {
        size_t sent = 0;
        const auto *p = static_cast<const char *>(buf);
        while (sent < n) {
            const int r = ::send(client_, p + sent, int(n - sent), 0);
            if (r <= 0)
                return false;
            sent += size_t(r);
        }
        return true;
    }

    bool write_u16(uint16_t v) {
        const uint16_t be = ::htons(v);
        return write_bytes(&be, 2);
    }

    bool write_u32(uint32_t v) {
        const uint32_t be = ::htonl(v);
        return write_bytes(&be, 4);
    }

    // RFB 全线**大端**（Network Byte Order）：FramebufferUpdate 的矩形头也不例外。
    // 首版这里写成小端，64x48 被客户读成 16384x12288，Ensure 直接要 768MB 然后超时 ——
    // 握手一切正常、只有取画面失败，正是"协议字节序写错"的典型表现。
    static void put_be16(std::vector<uint8_t> &out, uint16_t v) {
        out.push_back(uint8_t((v >> 8) & 0xff));
        out.push_back(uint8_t(v & 0xff));
    }

    // 一帧全屏 raw 更新：像素格式与 PixelSpec::wanted32() 一致（32bpp LE，R=16 G=8 B=0）。
    bool send_full_update() {
        uint8_t r = 0, g = 0, b = 0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            r = r_;
            g = g_;
            b = b_;
        }
        std::vector<uint8_t> out;
        out.reserve(12 + size_t(kWidth) * kHeight * 4);
        out.push_back(0); // FramebufferUpdate
        out.push_back(0);
        put_be16(out, 1); // 1 个矩形
        put_be16(out, 0); // x
        put_be16(out, 0); // y
        put_be16(out, uint16_t(kWidth));
        put_be16(out, uint16_t(kHeight));
        // encoding 是 int32，raw = 0
        out.push_back(0);
        out.push_back(0);
        out.push_back(0);
        out.push_back(0);
        for (int i = 0; i < kWidth * kHeight; ++i) {
            out.push_back(b); // 小端 32bpp：字节序 B,G,R,X
            out.push_back(g);
            out.push_back(r);
            out.push_back(0);
        }
        return write_bytes(out.data(), out.size());
    }

    void serve() {
        client_ = ::accept(listen_, nullptr, nullptr);
        if (client_ == INVALID_SOCKET)
            return;

        static const char kBanner[] = "RFB 003.008\n";
        if (!write_bytes(kBanner, 12))
            return;
        char theirs[12] = {};
        if (!read_bytes(theirs, 12))
            return;

        // 安全类型：只提供 None(1)。
        const uint8_t sec[] = {1, 1};
        if (!write_bytes(sec, sizeof(sec)))
            return;
        uint8_t chosen = 0;
        if (!read_bytes(&chosen, 1)) // 客户端选类型，随后不再读 SecurityResult
            return;
        if (!write_u32(0)) // SecurityResult = OK
            return;

        uint8_t shared = 0;
        if (!read_bytes(&shared, 1))
            return;

        // ServerInit：尺寸 + 像素格式 + 名字
        if (!write_u16(kWidth) || !write_u16(kHeight))
            return;
        const uint8_t pf[16] = {32, 24, 0, 1, 0, 255, 0, 255, 0, 255, 16, 8, 0, 0, 0, 0};
        if (!write_bytes(pf, sizeof(pf)))
            return;
        const char name[] = "op-fake-vnc";
        if (!write_u32(uint32_t(sizeof(name) - 1)) || !write_bytes(name, sizeof(name) - 1))
            return;
        {
            std::lock_guard<std::mutex> lk(mu_);
            handshake_done_ = true;
        }

        for (;;) {
            uint8_t type = 0;
            if (!read_bytes(&type, 1))
                return;
            if (type == 0) { // SetPixelFormat
                uint8_t rest[19];
                if (!read_bytes(rest, sizeof(rest)))
                    return;
            } else if (type == 2) { // SetEncodings
                uint8_t hdr[3];
                if (!read_bytes(hdr, sizeof(hdr)))
                    return;
                const int n = (hdr[1] << 8) | hdr[2];
                std::vector<uint8_t> enc(size_t(n) * 4);
                if (n > 0 && !read_bytes(enc.data(), enc.size()))
                    return;
            } else if (type == 3) { // FramebufferUpdateRequest
                uint8_t rest[9];
                if (!read_bytes(rest, sizeof(rest)))
                    return;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    ++update_requests_;
                }
                if (!send_full_update())
                    return;
            } else if (type == 4) { // KeyEvent
                uint8_t rest[7];
                if (!read_bytes(rest, sizeof(rest)))
                    return;
                const bool down = rest[0] != 0;
                const uint32_t key = (uint32_t(rest[3]) << 24) | (uint32_t(rest[4]) << 16) |
                                     (uint32_t(rest[5]) << 8) | uint32_t(rest[6]);
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    keys_.emplace_back(key, down);
                }
            } else if (type == 5) { // PointerEvent
                uint8_t rest[5];
                if (!read_bytes(rest, sizeof(rest)))
                    return;
                const int mask = rest[0];
                const int x = (rest[1] << 8) | rest[2];
                const int y = (rest[3] << 8) | rest[4];
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    pointers_.push_back(PointerEvent{x, y, mask});
                }
            } else if (type == 6) { // ClientCutText
                uint8_t rest[7];
                if (!read_bytes(rest, sizeof(rest)))
                    return;
                const uint32_t len = (uint32_t(rest[3]) << 24) | (uint32_t(rest[4]) << 16) |
                                     (uint32_t(rest[5]) << 8) | uint32_t(rest[6]);
                std::vector<uint8_t> text(len);
                if (len > 0 && !read_bytes(text.data(), len))
                    return;
            } else {
                return; // 未知消息：流已失步，结束
            }
        }
    }

    SOCKET listen_ = INVALID_SOCKET;
    SOCKET client_ = INVALID_SOCKET;
    uint16_t port_ = 0;
    std::atomic<bool> stop_{false};
    bool wsa_started_ = false;
    std::thread thread_;
    std::mutex mu_;
    std::vector<PointerEvent> pointers_;
    std::vector<std::pair<uint32_t, bool>> keys_;
    int update_requests_ = 0;
    bool handshake_done_ = false;
    uint8_t r_ = 0, g_ = 0, b_ = 255; // 默认纯蓝
};

std::wstring MakeEndpoint(const FakeRfbServer &server) {
    return L"vnc://127.0.0.1:" + std::to_wstring(unsigned(server.port()));
}

} // namespace

// ---------------------------------------------------------------------------
// 1) 端点串与选项解析
// ---------------------------------------------------------------------------
TEST(VncBindSpecTest, ParsesTcpEndpoint) {
    VncBindSpec spec;
    ASSERT_TRUE(op::net::vnc::ParseVncBindSpec(L"vnc://10.1.2.3:5901", spec, nullptr));
    EXPECT_EQ(spec.endpoint.kind, TransportKind::Tcp);
    EXPECT_EQ(spec.endpoint.host, "10.1.2.3");
    EXPECT_EQ(spec.endpoint.port, 5901);
    EXPECT_TRUE(spec.options.password.empty());

    // 省略端口用 5900；省略 scheme 也按 TCP（手写脚本里很常见）。
    VncBindSpec dflt;
    ASSERT_TRUE(op::net::vnc::ParseVncBindSpec(L"vnc://192.168.0.9", dflt, nullptr));
    EXPECT_EQ(dflt.endpoint.port, 5900);

    VncBindSpec bare;
    ASSERT_TRUE(op::net::vnc::ParseVncBindSpec(L"127.0.0.1:5902", bare, nullptr));
    EXPECT_EQ(bare.endpoint.port, 5902);
}

TEST(VncBindSpecTest, ParsesWebSocketAndPipe) {
    VncBindSpec ws;
    ASSERT_TRUE(op::net::vnc::ParseVncBindSpec(L"vnc+ws://10.0.0.9:6080/websockify", ws, nullptr));
    EXPECT_EQ(ws.endpoint.kind, TransportKind::WebSocket);
    EXPECT_EQ(ws.endpoint.port, 6080);
    EXPECT_EQ(ws.endpoint.http_path, "/websockify");

    VncBindSpec pipe;
    ASSERT_TRUE(op::net::vnc::ParseVncBindSpec(L"vnc+pipe://op_vnc", pipe, nullptr));
    EXPECT_EQ(pipe.endpoint.kind, TransportKind::Pipe);
    EXPECT_EQ(pipe.endpoint.pipe_name, L"op_vnc");
}

TEST(VncBindSpecTest, ParsesOptionsAndUserInfoPassword) {
    VncBindSpec spec;
    ASSERT_TRUE(op::net::vnc::ParseVncBindSpec(
        L"vnc://:secret@10.1.2.3:5905|enc=zrle;timeout=8000;fps=15", spec, nullptr));
    EXPECT_EQ(spec.endpoint.host, "10.1.2.3");
    EXPECT_EQ(spec.endpoint.port, 5905);
    EXPECT_EQ(spec.password, L"secret");
    EXPECT_EQ(spec.options.password, "secret");
    EXPECT_EQ(spec.encoding, "zrle");
    EXPECT_EQ(spec.options.io_timeout_ms, 8000);
    EXPECT_EQ(spec.fps, 15);
    // enc= 必须落到 SetEncodings 的排序上（zrle=16），否则"配了 zrle 却没生效"无从判定。
    EXPECT_EQ(spec.options.preferred_encoding, 16);

    // auto 不给首选（-1），保持内置顺序 zrle>hextile>copyrect>raw。
    VncBindSpec autospec;
    ASSERT_TRUE(op::net::vnc::ParseVncBindSpec(L"vnc://127.0.0.1|enc=auto", autospec, nullptr));
    EXPECT_EQ(autospec.options.preferred_encoding, -1);
    // raw 的编码号是 0，容易和 "未指定" 混淆，这里钉死。
    VncBindSpec rawspec;
    ASSERT_TRUE(op::net::vnc::ParseVncBindSpec(L"vnc://127.0.0.1|enc=raw", rawspec, nullptr));
    EXPECT_EQ(rawspec.options.preferred_encoding, 0);

    // pwd= 覆盖 URL 里的口令（文档里两种写法都出现，后者必须赢）。
    VncBindSpec over;
    ASSERT_TRUE(op::net::vnc::ParseVncBindSpec(L"vnc://:old@127.0.0.1|pwd=new", over, nullptr));
    EXPECT_EQ(over.password, L"new");
    EXPECT_EQ(over.options.password, "new");
}

TEST(VncBindSpecTest, RejectsGarbageOptions) {
    VncBindSpec spec;
    // 未知键必须拒绝：拼错的 pwd 被静默忽略，用户只会看到"认证失败"。
    EXPECT_FALSE(op::net::vnc::ParseVncBindSpec(L"vnc://127.0.0.1:5900|vnc.pwd=x", spec, nullptr));
    // 未实现的编码名必须拒绝，而不是悄悄回落到 auto。
    EXPECT_FALSE(op::net::vnc::ParseVncBindSpec(L"vnc://127.0.0.1:5900|enc=tight", spec, nullptr));
    // 超时/端口越界必须拒绝，不能猜一个默认值继续跑。
    EXPECT_FALSE(op::net::vnc::ParseVncBindSpec(L"vnc://127.0.0.1:5900|timeout=10", spec, nullptr));
    EXPECT_FALSE(op::net::vnc::ParseVncBindSpec(L"vnc://127.0.0.1:99999", spec, nullptr));
    // 键值对缺 '=' 也拒绝。
    EXPECT_FALSE(op::net::vnc::ParseVncBindSpec(L"vnc://127.0.0.1:5900|pwd", spec, nullptr));
}

TEST(VncBindSpecTest, IsVncSpecOnlyMatchesVncSchemes) {
    EXPECT_TRUE(op::net::vnc::IsVncSpec(L"vnc://127.0.0.1:5900"));
    EXPECT_TRUE(op::net::vnc::IsVncSpec(L"VNC+WS://127.0.0.1:6080/x"));
    EXPECT_TRUE(op::net::vnc::IsVncSpec(L"vnc+pipe://p"));
    EXPECT_TRUE(op::net::vnc::IsVncSpec(L"  vnc:127.0.0.1:5900  "));
    // 普通显示模式不能被当成 VNC 端点，否则普通绑定全废。
    EXPECT_FALSE(op::net::vnc::IsVncSpec(L"normal"));
    EXPECT_FALSE(op::net::vnc::IsVncSpec(L"gdi"));
    EXPECT_FALSE(op::net::vnc::IsVncSpec(L"dx.d3d11"));
    EXPECT_FALSE(op::net::vnc::IsVncSpec(L"vnc")); // mouse/keypad 的模式名，不是端点
}

// ---------------------------------------------------------------------------
// 2) 端到端：真实 TCP + 假服务端
// ---------------------------------------------------------------------------
TEST(VncBindTest, BindsFakeServerAndReadsLivePixels) {
    FakeRfbServer server;
    ASSERT_TRUE(server.Start());

    op::Op op;
    long ret = 0;
    op.SetShowErrorMsg(3, &ret);
    ret = 0;
    op.BindWindow(0, MakeEndpoint(server).c_str(), L"vnc", L"vnc", 0, &ret);
    ASSERT_EQ(ret, 1) << "bind failed, last-error=" << ::GetLastError();
    EXPECT_TRUE(server.handshake_done());
    // 绑定时必须已经拉过一帧全量（否则第一张截图会是空帧）。
    EXPECT_GE(server.update_requests(), 1);

    std::wstring color;
    op.GetColor(10, 10, color);
    EXPECT_EQ(color, L"0000FF") << "取到的不是服务端画面（默认纯蓝）";

    // 服务端改色后必须立刻反映 —— 证明是实时拉帧而不是缓存的旧帧。
    server.SetColor(255, 0, 0);
    op.GetColor(32, 24, color);
    EXPECT_EQ(color, L"FF0000");

    // 远端桌面之外（64x48）的取色点按"截不到就是黑"处理，不能崩、不能读到垃圾。
    op.GetColor(200, 200, color);
    EXPECT_EQ(color, L"000000");

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
    server.Stop();
}

TEST(VncBindTest, ForwardsPointerAndKeyEvents) {
    FakeRfbServer server;
    ASSERT_TRUE(server.Start());

    op::Op op;
    long ret = 0;
    op.SetShowErrorMsg(3, &ret);
    ret = 0;
    op.BindWindow(0, MakeEndpoint(server).c_str(), L"vnc", L"vnc", 0, &ret);
    ASSERT_EQ(ret, 1);

    ret = 0;
    op.MoveTo(20, 15, &ret);
    EXPECT_EQ(ret, 1);

    ret = 0;
    op.LeftClick(&ret);
    EXPECT_EQ(ret, 1);

    // VK 'A'(0x41) 不带 Shift → keysym 是小写 'a'(0x61)，与服务端语义一致。
    ret = 0;
    op.KeyPress('A', &ret);
    EXPECT_EQ(ret, 1);

    auto pointers = server.pointers();
    ASSERT_GE(pointers.size(), 3u) << "移动 + 按下 + 抬起 至少三个 PointerEvent";
    // 第一次移动：坐标必须走到远端坐标，且此时没有任何键按下。
    EXPECT_EQ(pointers.front().x, 20);
    EXPECT_EQ(pointers.front().y, 15);
    EXPECT_EQ(pointers.front().mask, 0);
    // 后续必须出现"左键按下(mask&1)"与"左键抬起(mask 回到 0)"。
    bool saw_down = false, saw_up = false;
    for (const auto &p : pointers) {
        if ((p.mask & 1) != 0)
            saw_down = true;
        else if (saw_down)
            saw_up = true;
    }
    EXPECT_TRUE(saw_down) << "没有左键按下事件";
    EXPECT_TRUE(saw_up) << "没有左键抬起事件（远端会一直按着）";

    auto keys = server.keys();
    ASSERT_EQ(keys.size(), 2u) << "KeyPress 必须发 down+up 两条";
    EXPECT_EQ(keys[0].first, 0x61u);
    EXPECT_TRUE(keys[0].second);
    EXPECT_EQ(keys[1].first, 0x61u);
    EXPECT_FALSE(keys[1].second);

    long unbind_ret = 0;
    op.UnBindWindow(&unbind_ret);
    EXPECT_EQ(unbind_ret, 1);
    server.Stop();
}

// 连不上必须明确失败（返回 0 + 原因码），不能"绑定成功但画面全黑"。
TEST(VncBindTest, BindFailsWhenServerAbsent) {
    op::Op op;
    long ret = 0;
    op.SetShowErrorMsg(3, &ret);
    ret = 0;
    // 端口 1 基本不可能有服务在听；连接超时/拒绝都应走到失败分支。
    op.BindWindow(0, L"vnc://127.0.0.1:1|timeout=500", L"vnc", L"vnc", 0, &ret);
    EXPECT_EQ(ret, 0);
    EXPECT_NE(::GetLastError(), 0u) << "失败必须写 last-error，脚本才能区分原因";
}

// 非法选项串在绑定阶段就拒绝（不会真的去连）。
TEST(VncBindTest, BindRejectsInvalidSpec) {
    op::Op op;
    long ret = 0;
    op.SetShowErrorMsg(3, &ret);
    ret = 0;
    op.BindWindow(0, L"vnc://127.0.0.1:5900|enc=tight", L"vnc", L"vnc", 0, &ret);
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(::GetLastError(), 0x200Au) << "应为 BIND_FAIL_VNC_SPEC";
}
