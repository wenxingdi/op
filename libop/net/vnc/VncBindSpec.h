#ifndef OP_NET_VNC_BINDSPEC_H_
#define OP_NET_VNC_BINDSPEC_H_

// BindWindow 的 VNC 端点串解析（2026-12-09，阶段三 #6）。
//
// 端点串直接写在 BindWindow 的 display 参数里，用 `|` 追加选项：
//   BindWindow(0, L"vnc://127.0.0.1:5900", L"vnc", L"vnc", 0)
//   BindWindow(0, L"vnc://:pass@127.0.0.1:5900|enc=zrle;timeout=8000", L"vnc", L"vnc", 0)
//   BindWindow(0, L"vnc+ws://10.0.0.9:6080/websockify|pwd=pass", L"vnc", L"vnc", 0)
//
// 口令三种写法（后者覆盖前者）：URL userinfo(`:pass@`) < `pwd=`/`password=` 选项。
// 之所以用"display 串里带选项"而不是新增 API：绑定入口只有一个，多开一个
// SetVncOption 就要多维护一份状态与复位逻辑。

#include "RfbClient.h"
#include "VncTransport.h"

#include <string>

namespace op::net::vnc {

struct VncBindSpec {
    Endpoint endpoint;
    // 去掉 `|选项` 与 userinfo 后的端点原文（交给 RfbClient::Connect 用）。
    std::wstring endpoint_text;
    RfbOptions options;
    std::wstring password; // 原始宽字符口令（日志/重连用，RfbOptions 里是 UTF-8）
    int fps = 0;           // 0=未指定；当前同步拉帧模式下仅记录，不生效
    bool pull = false;     // 同上：保留给将来的拉流线程
    std::string encoding;  // auto/raw/hextile/zrle（仅校验取值范围）
};

// display 串是不是 VNC 端点（`vnc:` / `vnc://` / `vnc+ws://` / `vnc+pipe://`，大小写不敏感）。
bool IsVncSpec(const std::wstring &sdisplay);

// 解析端点串 + 选项。失败时 err 写明原因；绝不猜测（例如端口非法不回落 5900）。
bool ParseVncBindSpec(const std::wstring &sdisplay, VncBindSpec &out, std::string *err);

} // namespace op::net::vnc

#endif // OP_NET_VNC_BINDSPEC_H_
