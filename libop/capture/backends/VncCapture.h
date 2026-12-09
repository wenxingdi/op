#pragma once
#ifndef OP_CAPTURE_BACKENDS_VNC_CAPTURE_H_
#define OP_CAPTURE_BACKENDS_VNC_CAPTURE_H_

// VNC 远端屏幕截屏后端（2026-12-09，阶段三 #6）。
//
// 接入方式：`BindWindowEx(0, "vnc://host:5900", ...)` —— 端点写进显示模式字符串，
// BindingSession 解析后 new 出本后端、set_endpoint()、再 Bind()。
// 之所以不用"新开一个 API"，是因为绑定的后续一切（找图/找色/OCR/输入/坐标换算）
// 都建立在"已绑定窗口 + 显示后端"这套既有通路上，多一条并行入口只会长出第二套坐标系。
//
// 与 GDI/Hook 后端的差异：**没有本地窗口 DC 可抓**，画面来自 socket。
// requestCapture 是一次"请求增量帧 → 读到更新结束"的同步往返，因此：
//   - 不需要拉流线程，也就没有 UnBind 时的线程竞态；
//   - 连续截图会真的向服务端要帧，服务端没变化时回的是空更新（很快返回）。

#include "../ICaptureBackend.h"
#include "../../net/vnc/RfbClient.h"

#include <memory>
#include <string>

namespace op {
struct Image;
}

namespace op::capture {

class VncCapture : public ICaptureBackend {
  public:
    VncCapture();
    ~VncCapture() override;

    // 绑定前注入端点与口令（由 BindingSession 从显示模式字符串解析得到）。
    void set_endpoint(std::wstring spec, std::wstring password);

    // 其余握手参数（超时 / 首选编码 / 是否允许 VNC 认证）由 VncBindSpec 解析后整体传入。
    // 逐项 setter 会让新增选项时到处漏，改成一次性整体覆盖。
    void set_options(const op::net::vnc::RfbOptions &options) { options_ = options; }

    // 与 VncMouse/VncKeyboard 共用同一个 RFB 会话（由 BindingSession 创建）。
    // 不共用的话输入会开第二条连接：多数 VNC 服务端对同源多连接处理不一致
    // （提示"已有查看者"、或直接踢掉旧的），而且两边的远端尺寸各自维护容易漂移。
    void set_client(std::shared_ptr<op::net::vnc::RfbClient> client);

    long BindEx(HWND hwnd, long render_type) override;
    long UnBindEx() override;

    bool requestCapture(int x1, int y1, int w, int h, Image &img) override;
    void refreshMetrics() override;
    void waitForBindReady() override;

    bool connected() const { return client_ != nullptr && client_->connected(); }

  private:
    // 帧写共享段前确保容量（远端桌面可能比本地窗口大，绑定初期按本地尺寸建的段不够用）。
    bool ensureSharedFrameCapacity(int width, int height);

    std::wstring endpoint_;
    std::wstring password_;
    op::net::vnc::RfbOptions options_;
    std::shared_ptr<op::net::vnc::RfbClient> client_;
    bool first_frame_done_ = false;
};

} // namespace op::capture

#endif // OP_CAPTURE_BACKENDS_VNC_CAPTURE_H_
