// winsock2.h 必须先于 windows.h：base/CryptoBox.h 会把 windows.h 拉进来，
// 顺序反过来就退化成老的 winsock.h，接着一堆 sockaddr/fd_set 重定义。
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>

#include "VncTransport.h"
#include "VncCrypto.h"

#include "../../base/CryptoBox.h"

#include <windows.h>

#include <cstring>
#include <mutex>
#include <random>
#include <vector>

namespace op::net::vnc {

namespace {

// WSAStartup 必须恰好一次且与 WSACleanup 配对。插件是长期驻留进程，
// 这里只在首次连接时初始化、进程退出时由系统回收（不显式 cleanup，
// 因为多个绑定会话共享同一份 winsock 状态，谁 cleanup 谁都会打断别人）。
bool ensure_winsock() {
    static std::once_flag once;
    static bool ok = false;
    std::call_once(once, []() {
        WSADATA wsa{};
        ok = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    });
    return ok;
}

std::string to_utf8(const std::wstring &s) {
    if (s.empty())
        return std::string();
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(n > 0 ? n : 0), '\0');
    if (n > 0)
        ::WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), &out[0], n, nullptr, nullptr);
    return out;
}

// HTTP 头是字节流（std::string），不能借 wstring 做大小写归一 ——
// wstring(head.begin(), head.end()) 会把每个字节广化成一个 wchar_t，
// 比对上看起来能用，实际遇到非 ASCII 字节就会静默错配。
std::string ascii_lower(const std::string &s) {
    std::string out(s);
    for (auto &c : out)
        if (c >= 'A' && c <= 'Z')
            c = char(c - 'A' + 'a');
    return out;
}

std::wstring lower_copy(std::wstring s) {
    for (auto &c : s)
        if (c >= L'A' && c <= L'Z')
            c = wchar_t(c - L'A' + L'a');
    return s;
}

bool parse_port(const std::string &text, uint16_t &out) {
    if (text.empty() || text.size() > 5)
        return false;
    long v = 0;
    for (char c : text) {
        if (c < '0' || c > '9')
            return false;
        v = v * 10 + (c - '0');
    }
    if (v <= 0 || v > 65535)
        return false;
    out = uint16_t(v);
    return true;
}

// ---------------------------------------------------------------------------
// 直连 TCP（也作为 WebSocket 的承载）
// ---------------------------------------------------------------------------
class SocketTransport final : public Transport {
public:
    explicit SocketTransport(SOCKET s) : sock_(s) {}
    ~SocketTransport() override { Close(); }

    bool Send(const uint8_t *data, size_t len) override {
        size_t sent = 0;
        while (sent < len) {
            const int n = ::send(sock_, reinterpret_cast<const char *>(data + sent), int(len - sent), 0);
            if (n <= 0)
                return false;
            sent += size_t(n);
        }
        return true;
    }

    bool RecvExact(uint8_t *out, size_t len, int timeout_ms) override {
        size_t got = 0;
        const ULONGLONG deadline = ::GetTickCount64() + (timeout_ms > 0 ? ULONGLONG(timeout_ms) : 0);
        while (got < len) {
            const int wait = remaining_ms(deadline, timeout_ms);
            if (wait == 0)
                return false;
            fd_set rs;
            FD_ZERO(&rs);
            FD_SET(sock_, &rs);
            timeval tv{wait / 1000, (wait % 1000) * 1000};
            const int sel = ::select(0, &rs, nullptr, nullptr, &tv);
            if (sel <= 0)
                return false; // 超时或错误：整块未到，由调用方决定重试/断开
            const int n = ::recv(sock_, reinterpret_cast<char *>(out + got), int(len - got), 0);
            if (n <= 0)
                return false;
            got += size_t(n);
        }
        return true;
    }

    void Close() override {
        if (sock_ != INVALID_SOCKET) {
            ::closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
    }

    std::string Describe() const override { return "tcp"; }

    SOCKET raw() const { return sock_; }

    // 供 WebSocket 层使用：可能已经有一批字节被读进内部缓冲。
    bool Peek(uint8_t *out, size_t len, int timeout_ms) { return RecvExact(out, len, timeout_ms); }

private:
    static int remaining_ms(ULONGLONG deadline, int timeout_ms) {
        if (timeout_ms <= 0)
            return 1000; // 0 表示"不设总期限"，但每次 select 仍限 1s 以便退出
        const ULONGLONG now = ::GetTickCount64();
        if (now >= deadline)
            return 0;
        const ULONGLONG left = deadline - now;
        return left > 60000 ? 60000 : int(left);
    }

    SOCKET sock_ = INVALID_SOCKET;
};

bool tcp_connect(const std::string &host, uint16_t port, int timeout_ms, SOCKET &out_sock, std::string *err) {
    if (!ensure_winsock()) {
        if (err)
            *err = "WSAStartup failed";
        return false;
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo *res = nullptr;
    const std::string port_text = std::to_string(unsigned(port));
    const int gai = ::getaddrinfo(host.c_str(), port_text.c_str(), &hints, &res);
    if (gai != 0 || !res) {
        if (err)
            *err = "resolve failed: " + host + ":" + port_text;
        return false;
    }
    std::string last_err = "connect failed";
    for (addrinfo *ai = res; ai; ai = ai->ai_next) {
        SOCKET s = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == INVALID_SOCKET)
            continue;
        // 非阻塞 connect + select：默认可能要等到 21s 才超时，
        // 绑定调用不能阻塞那么久。
        u_long nonblock = 1;
        ::ioctlsocket(s, FIONBIO, &nonblock);
        const int rc = ::connect(s, ai->ai_addr, int(ai->ai_addrlen));
        if (rc == 0) {
            u_long block = 0;
            ::ioctlsocket(s, FIONBIO, &block);
            out_sock = s;
            last_err.clear();
            break;
        }
        if (::WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set ws, es;
            FD_ZERO(&ws);
            FD_ZERO(&es);
            FD_SET(s, &ws);
            FD_SET(s, &es);
            timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
            const int sel = ::select(0, nullptr, &ws, &es, &tv);
            if (sel > 0 && FD_ISSET(s, &ws)) {
                int so_err = 0;
                int opt_len = sizeof(so_err);
                ::getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&so_err), &opt_len);
                if (so_err == 0) {
                    u_long block = 0;
                    ::ioctlsocket(s, FIONBIO, &block);
                    out_sock = s;
                    last_err.clear();
                    break;
                }
                last_err = "connect error " + std::to_string(so_err);
            } else {
                last_err = "connect timeout";
            }
        } else {
            last_err = "connect failed: " + std::to_string(::WSAGetLastError());
        }
        ::closesocket(s);
    }
    ::freeaddrinfo(res);
    if (!last_err.empty()) {
        if (err)
            *err = last_err;
        return false;
    }
    // VNC 是交互式小包协议：关 Nagle，否则每次 PointerEvent 都要等 ACK 合并，
    // 表现为"鼠标动了但画面滞后"。
    int nodelay = 1;
    ::setsockopt(out_sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&nodelay), sizeof(nodelay));
    return true;
}

// ---------------------------------------------------------------------------
// WebSocket（RFC6455 客户端分帧）：noVNC / websockify 的入口
// ---------------------------------------------------------------------------
class WsTransport final : public Transport {
public:
    WsTransport(std::unique_ptr<Transport> inner, std::string described)
        : inner_(std::move(inner)), described_(std::move(described)) {}

    // 握手：发 HTTP Upgrade，校验 101 + Sec-WebSocket-Accept。
    // 必须校验 Accept：连错服务（比如直接连到 RFB 端口）时不会"看起来连上了"。
    bool Handshake(const Endpoint &ep, int timeout_ms, std::string *err) {
        uint8_t nonce[16];
        std::mt19937 rng{std::random_device{}()};
        for (auto &b : nonce)
            b = uint8_t(rng() & 0xff);
        const std::string key = op::cryptobox::base64_encode(nonce, sizeof(nonce));

        std::string req = "GET " + (ep.http_path.empty() ? "/" : ep.http_path) + " HTTP/1.1\r\n";
        req += "Host: " + ep.host + ":" + std::to_string(unsigned(ep.port)) + "\r\n";
        req += "Upgrade: websocket\r\n";
        req += "Connection: Upgrade\r\n";
        req += "Sec-WebSocket-Key: " + key + "\r\n";
        req += "Sec-WebSocket-Version: 13\r\n";
        req += "Sec-WebSocket-Protocol: binary\r\n";
        req += "\r\n";
        if (!inner_->Send(reinterpret_cast<const uint8_t *>(req.data()), req.size())) {
            if (err)
                *err = "websocket handshake send failed";
            return false;
        }

        // 逐个字节读到空行为止（不假设响应长度，避免把后续帧当 HTTP 头吃掉）。
        std::string head;
        const ULONGLONG deadline = ::GetTickCount64() + ULONGLONG(timeout_ms > 0 ? timeout_ms : 5000);
        while (head.find("\r\n\r\n") == std::string::npos) {
            const ULONGLONG now = ::GetTickCount64();
            const int left = now >= deadline ? 0 : int(deadline - now);
            uint8_t c = 0;
            if (left <= 0 || !inner_->RecvExact(&c, 1, left)) {
                if (err)
                    *err = "websocket handshake timeout";
                return false;
            }
            head.push_back(char(c));
            if (head.size() > 8192) {
                if (err)
                    *err = "websocket handshake response too large";
                return false;
            }
        }
        const size_t first_line_end = head.find("\r\n");
        const std::string status = head.substr(0, first_line_end);
        if (status.find(" 101") == std::string::npos) {
            if (err)
                *err = "websocket upgrade rejected: " + status;
            return false;
        }
        const std::string expect = op::cryptobox::base64_encode(
            reinterpret_cast<const uint8_t *>(accept_source(key).data()), accept_source(key).size());
        const std::string want = "sec-websocket-accept: " + expect;
        if (ascii_lower(head).find(ascii_lower(want)) == std::string::npos) {
            if (err)
                *err = "websocket accept key mismatch";
            return false;
        }
        return true;
    }

    bool Send(const uint8_t *data, size_t len) override { return send_frame(0x2, data, len); }

    bool RecvExact(uint8_t *out, size_t len, int timeout_ms) override {
        size_t got = 0;
        const ULONGLONG deadline = ::GetTickCount64() + ULONGLONG(timeout_ms > 0 ? timeout_ms : 0);
        while (got < len) {
            if (rx_.size() > rx_pos_) {
                const size_t take = (std::min)(len - got, rx_.size() - rx_pos_);
                std::memcpy(out + got, rx_.data() + rx_pos_, take);
                rx_pos_ += take;
                got += take;
                continue;
            }
            const ULONGLONG now = ::GetTickCount64();
            const int left = timeout_ms > 0 ? (now >= deadline ? 0 : int(deadline - now)) : 1000;
            if (left == 0)
                return false;
            if (!read_one_frame(left))
                return false;
        }
        return true;
    }

    void Close() override { inner_->Close(); }
    std::string Describe() const override { return described_; }

private:
    static std::string accept_source(const std::string &key) {
        return key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"; // RFC6455 固定 GUID
    }

    bool send_frame(uint8_t opcode, const uint8_t *data, size_t len) {
        std::vector<uint8_t> frame;
        frame.reserve(len + 14);
        frame.push_back(uint8_t(0x80 | opcode)); // FIN + opcode
        uint8_t mask[4];
        std::mt19937 rng{std::random_device{}()};
        for (auto &b : mask)
            b = uint8_t(rng() & 0xff);
        if (len < 126) {
            frame.push_back(uint8_t(0x80 | len));
        } else if (len <= 0xFFFF) {
            frame.push_back(0x80 | 126);
            frame.push_back(uint8_t((len >> 8) & 0xff));
            frame.push_back(uint8_t(len & 0xff));
        } else {
            frame.push_back(0x80 | 127);
            for (int i = 7; i >= 0; --i)
                frame.push_back(uint8_t((uint64_t(len) >> (i * 8)) & 0xff));
        }
        for (auto b : mask)
            frame.push_back(b);
        const size_t head = frame.size();
        frame.resize(head + len);
        for (size_t i = 0; i < len; ++i)
            frame[head + i] = uint8_t(data[i] ^ mask[i & 3]);
        return inner_->Send(frame.data(), frame.size());
    }

    // 读一个完整帧到 rx_。控制帧（ping/pong/close）就地处理，不交给上层：
    // RFB 数据不该看到控制帧，混进来就意味着上层游标错位。
    bool read_one_frame(int timeout_ms) {
        uint8_t h[2];
        if (!inner_->RecvExact(h, 2, timeout_ms))
            return false;
        const uint8_t opcode = h[0] & 0x0f;
        const bool masked = (h[1] & 0x80) != 0;
        uint64_t payload_len = h[1] & 0x7f;
        if (payload_len == 126) {
            uint8_t ext[2];
            if (!inner_->RecvExact(ext, 2, timeout_ms))
                return false;
            payload_len = (uint64_t(ext[0]) << 8) | ext[1];
        } else if (payload_len == 127) {
            uint8_t ext[8];
            if (!inner_->RecvExact(ext, 8, timeout_ms))
                return false;
            payload_len = 0;
            for (int i = 0; i < 8; ++i)
                payload_len = (payload_len << 8) | ext[i];
        }
        // 单帧上限 16MB：websockify 一次最多推一帧画面增量，超过就是协议错或恶意帧。
        if (payload_len > (16ull << 20))
            return false;
        uint8_t mask[4] = {0, 0, 0, 0};
        if (masked && !inner_->RecvExact(mask, 4, timeout_ms))
            return false;
        // 别写成 payload(size_t(n))：那是函数声明（most vexing parse）。
        std::vector<uint8_t> payload;
        payload.resize(size_t(payload_len));
        if (payload_len > 0 && !inner_->RecvExact(payload.data(), payload.size(), timeout_ms))
            return false;
        if (masked)
            for (size_t i = 0; i < payload.size(); ++i)
                payload[i] = uint8_t(payload[i] ^ mask[i & 3]);

        switch (opcode) {
        case 0x0: // continuation：bin 载荷直接续上（RFB 数据无消息边界语义）
        case 0x1:
        case 0x2:
            if (rx_pos_ >= rx_.size()) {
                rx_.clear();
                rx_pos_ = 0;
            }
            rx_.insert(rx_.end(), payload.begin(), payload.end());
            return true;
        case 0x8: // close
            return false;
        case 0x9: // ping → pong（回原文，RFC 要求）
            return send_frame(0xA, payload.data(), payload.size());
        case 0xA: // pong：忽略
            return true;
        default:
            return false;
        }
    }

    std::unique_ptr<Transport> inner_;
    std::string described_;
    std::vector<uint8_t> rx_;
    size_t rx_pos_ = 0;
};

// ---------------------------------------------------------------------------
// 命名管道
// ---------------------------------------------------------------------------
class PipeTransport final : public Transport {
public:
    explicit PipeTransport(HANDLE h) : pipe_(h) {}
    ~PipeTransport() override { Close(); }

    bool Send(const uint8_t *data, size_t len) override {
        size_t sent = 0;
        while (sent < len) {
            DWORD written = 0;
            if (!::WriteFile(pipe_, data + sent, DWORD(len - sent), &written, nullptr) || written == 0)
                return false;
            sent += written;
        }
        return true;
    }

    // 管道没有 select，只能阻塞读；超时用 PeekNamedPipe 轮询实现，
    // 否则 UnBindWindow 会被一次卡死的 ReadFile 拖住。
    bool RecvExact(uint8_t *out, size_t len, int timeout_ms) override {
        const ULONGLONG deadline = ::GetTickCount64() + ULONGLONG(timeout_ms > 0 ? timeout_ms : 0);
        size_t got = 0;
        while (got < len) {
            DWORD avail = 0;
            if (!::PeekNamedPipe(pipe_, nullptr, 0, nullptr, &avail, nullptr))
                return false;
            if (avail == 0) {
                if (::GetTickCount64() >= deadline)
                    return false;
                ::Sleep(1);
                continue;
            }
            DWORD want = DWORD((std::min)(size_t(avail), len - got));
            DWORD read = 0;
            if (!::ReadFile(pipe_, out + got, want, &read, nullptr) || read == 0)
                return false;
            got += read;
        }
        return true;
    }

    void Close() override {
        if (pipe_ != INVALID_HANDLE_VALUE) {
            ::CloseHandle(pipe_);
            pipe_ = INVALID_HANDLE_VALUE;
        }
    }

    std::string Describe() const override { return "pipe"; }

private:
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
};

} // namespace

bool ParseEndpoint(const std::wstring &spec, Endpoint &out, std::string *err) {
    Endpoint ep;
    std::wstring s = spec;
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t'))
        s.pop_back();
    size_t b = 0;
    while (b < s.size() && (s[b] == L' ' || s[b] == L'\t'))
        ++b;
    s = s.substr(b);

    const std::wstring low = lower_copy(s);
    std::wstring rest;
    if (low.rfind(L"vnc+ws://", 0) == 0) {
        ep.kind = TransportKind::WebSocket;
        rest = s.substr(9);
    } else if (low.rfind(L"vnc+pipe://", 0) == 0) {
        ep.kind = TransportKind::Pipe;
        rest = s.substr(11);
    } else if (low.rfind(L"vnc://", 0) == 0) {
        ep.kind = TransportKind::Tcp;
        rest = s.substr(6);
    } else if (low.rfind(L"vnc:", 0) == 0) {
        ep.kind = TransportKind::Tcp;
        rest = s.substr(4);
    } else {
        ep.kind = TransportKind::Tcp;
        rest = s;
    }
    if (rest.empty()) {
        if (err)
            *err = "empty vnc endpoint";
        return false;
    }

    if (ep.kind == TransportKind::Pipe) {
        ep.pipe_name = rest;
        out = ep;
        return true;
    }

    // ws 的 path 部分单独留着；host[:port] 之前原样交给 TCP。
    std::wstring hostport = rest;
    if (ep.kind == TransportKind::WebSocket) {
        const size_t slash = rest.find(L'/');
        if (slash != std::wstring::npos) {
            hostport = rest.substr(0, slash);
            // rest 是 wstring，不能直接拿 char 版 std::string 的迭代器构造。
            ep.http_path = to_utf8(rest.substr(slash));
        }
        if (ep.http_path.empty())
            ep.http_path = "/";
    }

    std::string host_port = to_utf8(hostport);
    const size_t colon = host_port.rfind(':');
    if (colon != std::string::npos) {
        ep.host = host_port.substr(0, colon);
        if (!parse_port(host_port.substr(colon + 1), ep.port)) {
            if (err)
                *err = "invalid vnc port: " + host_port.substr(colon + 1);
            return false;
        }
    } else {
        ep.host = host_port;
        ep.port = 5900;
    }
    if (ep.host.empty()) {
        if (err)
            *err = "missing vnc host";
        return false;
    }
    out = ep;
    return true;
}

std::unique_ptr<Transport> ConnectTransport(const Endpoint &ep, int connect_timeout_ms, std::string *err) {
    if (ep.kind == TransportKind::Pipe) {
        std::wstring full = L"\\\\.\\pipe\\" + ep.pipe_name;
        HANDLE h = ::CreateFileW(full.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            if (err)
                *err = "open pipe failed: " + std::to_string(::GetLastError());
            return nullptr;
        }
        return std::make_unique<PipeTransport>(h);
    }

    SOCKET s = INVALID_SOCKET;
    if (!tcp_connect(ep.host, ep.port, connect_timeout_ms, s, err))
        return nullptr;
    auto tcp = std::make_unique<SocketTransport>(s);
    if (ep.kind == TransportKind::Tcp)
        return tcp;

    auto ws = std::make_unique<WsTransport>(std::move(tcp), "ws://" + ep.host + ":" + std::to_string(ep.port) +
                                                              ep.http_path);
    if (!ws->Handshake(ep, connect_timeout_ms, err)) {
        ws->Close();
        return nullptr;
    }
    return ws;
}

} // namespace op::net::vnc
