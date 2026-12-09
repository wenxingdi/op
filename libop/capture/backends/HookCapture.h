#pragma once
#ifndef OP_CAPTURE_BACKENDS_HOOK_CAPTURE_H_
#define OP_CAPTURE_BACKENDS_HOOK_CAPTURE_H_

#include "../../hook/DisplayBindOptions.h"
#include "../ICaptureBackend.h"
namespace op {
struct Image;
}

namespace op::capture {

class HookCapture : public ICaptureBackend {
  public:
    HookCapture();
    ~HookCapture();
    // 注入方式（display 串的 dx.inject 选项）。默认 Auto＝沿用 blackbone 远程注入，
    // 保持既有行为不变；winhook 走 SetWindowsHookEx 自注入（见 hook/HookSelfInject.h）。
    void set_inject_mode(op::hook::InjectMode mode) { _inject = mode; }
    op::hook::InjectMode inject_mode() const { return _inject; }
    // 1
    long BindEx(HWND hwnd, long render_type) override;

    /*long UnBind(HWND hwnd);*/

    long UnBindEx() override;

    virtual bool requestCapture(int x1, int y1, int w, int h, Image &img) override;
    void waitForBindReady() override;

    // nox mode
    long BindNox(HWND hwnd, long render_type);
    //
    long UnBindNox();

  private:
    bool ensureSharedFrameCapacity(int width, int height);
    // blackbone::Process _process;
    std::wstring m_opPath;
    op::hook::InjectMode _inject = op::hook::InjectMode::Auto;
};

} // namespace op::capture

#endif // OP_CAPTURE_BACKENDS_HOOK_CAPTURE_H_
