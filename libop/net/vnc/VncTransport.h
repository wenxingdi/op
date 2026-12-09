#ifndef OP_NET_VNC_TRANSPORT_H_
#define OP_NET_VNC_TRANSPORT_H_

// VNC 承载层（2026-12-09，阶段三 #6）：TCP / WebSocket / Windows 命名管道。
//
// 三种承载的差别只在"字节怎么进出"，RFB 协议本身完全相同，因此统一成两件事：
//   Send(data,len)                送出字节流
//   RecvExact(out,len,timeout_ms) 读满 len 字节（超时返回 false）
//
// 端点写法（BindWindow 的 display 参数直接写这个串）：
//   vnc://127.0.0.1:5900                  —— 直连 RFB（TCP）
//   vnc+ws://127.0.0.1:6080/websockify    —— noVNC/websockify 的 WebSocket 入口
//   vnc+pipe://op_vnc                     —— 命名管道（\\.\pipe\op_vnc）
//   也接受省略 scheme 的 "127.0.0.1:5900"（只走 TCP），因为手写脚本里很常见。

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace op::net::vnc {

enum class TransportKind { Tcp, WebSocket, Pipe };

struct Endpoint {
    TransportKind kind = TransportKind::Tcp;
    std::string host = "127.0.0.1";
    uint16_t port = 5900;
    std::string http_path = "/"; // 仅 WebSocket 用
    std::wstring pipe_name;      // 仅 Pipe 用（不含 \\.\pipe\ 前缀）
};

// 解析端点串。失败时 err 写明原因（非法端口、缺少主机名等），
// 绝不静默回落到 localhost —— 绑错机器比绑不上更难查。
bool ParseEndpoint(const std::wstring &spec, Endpoint &out, std::string *err);

class Transport {
public:
    virtual ~Transport() = default;
    virtual bool Send(const uint8_t *data, size_t len) = 0;
    // 读满 len 字节；超时/断开返回 false（部分数据不落盘，调用方按"整块未到"处理）。
    virtual bool RecvExact(uint8_t *out, size_t len, int timeout_ms) = 0;
    virtual void Close() = 0;
    virtual std::string Describe() const = 0;
};

std::unique_ptr<Transport> ConnectTransport(const Endpoint &ep, int connect_timeout_ms, std::string *err);

} // namespace op::net::vnc

#endif // OP_NET_VNC_TRANSPORT_H_
