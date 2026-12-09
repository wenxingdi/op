#pragma once

// VMware 绑定的鼠标装饰器（2026-12-09，功能增强规划 阶段一 #1）
//
// 为什么用装饰器而不是在每个 Op::MoveTo/LeftClick 里插一行：
// OpInput.cpp 有 ~25 个鼠标入口（Left/Middle/Right/XButton × Click/DoubleClick/Down/Up
// + Wheel/HWheel + 4 个 Move*），逐点插桩既容易漏（漏掉的那个入口就是"策略看起来生效了
// 但不一直生效"），也会把 grab 语义散落到输入 API 层。
// 装饰器把「grab 判定」收拢成一处：所有鼠标方法先问策略，再转给真正的后端。
//
// 关键约束：grab 失败**不阻断**输入。grab 只是"更可能被客户机接收"的前置，
// 硬失败会把 grab=none、或 VMware 已在 grab 态的常见情况一起判红。
//
// 非 vmware 绑定不会创建本类实例（BindingSession::createMouse 只在 vmware 输入时包装），
// 所以普通绑定的路径零变化、零额外系统调用。

#include "../input/mouse/WinMouse.h"
#include "VmwareBind.h"

#include <memory>

namespace op::net::vmware {

// GrabHook：装饰器的回调来源（由 BindingSession 提供，避免反向依赖）。
class IGrabGate {
  public:
    virtual ~IGrabGate() = default;
    // is_click=false 表示移动类输入；返回是否已 grab（装饰器不关心返回值）。
    virtual void OnBeforeInput(bool is_click) = 0;
};

class VmwareGrabMouse : public op::input::WinMouse {
  public:
    VmwareGrabMouse(std::unique_ptr<op::input::WinMouse> inner, IGrabGate *gate)
        : _inner(std::move(inner)), _gate(gate) {
    }

    long Bind(HWND h, int mode) override {
        _hwnd = h;
        return _inner ? _inner->Bind(h, mode) : 0;
    }

    long UnBind() override {
        _hwnd = 0;
        return _inner ? _inner->UnBind() : 0;
    }

    // 移动类（is_click=false）
    long MoveR(int rx, int ry) override {
        gate(false);
        return _inner ? _inner->MoveR(rx, ry) : 0;
    }
    long MoveTo(int x, int y) override {
        gate(false);
        return _inner ? _inner->MoveTo(x, y) : 0;
    }
    long MoveToEx(int x, int y, int w, int h, int &dst_x, int &dst_y) override {
        gate(false);
        // 目标点在 grab 之后才能算准（VMware 窗口位置可能因激活而变），
        // 所以先 grab 再委托 MoveToEx 取点。
        return _inner ? _inner->MoveToEx(x, y, w, h, dst_x, dst_y) : 0;
    }
    long MoveToSmooth(int x, int y, int duration) override {
        gate(false);
        return _inner ? _inner->MoveToSmooth(x, y, duration) : 0;
    }
    long MoveToExSmooth(int x, int y, int w, int h, int duration, int &dst_x, int &dst_y) override {
        gate(false);
        return _inner ? _inner->MoveToExSmooth(x, y, w, h, duration, dst_x, dst_y) : 0;
    }
    long MovePath(const std::wstring &path, int duration) override {
        gate(false);
        return _inner ? _inner->MovePath(path, duration) : 0;
    }
    long DragPath(const std::wstring &path, int duration) override {
        gate(true); // 拖拽必然包含按下，按点击类处理
        return _inner ? _inner->DragPath(path, duration) : 0;
    }

    // 点击类（is_click=true）
    long LeftClick() override {
        gate(true);
        return _inner ? _inner->LeftClick() : 0;
    }
    long LeftDoubleClick() override {
        gate(true);
        return _inner ? _inner->LeftDoubleClick() : 0;
    }
    long LeftDown() override {
        gate(true);
        return _inner ? _inner->LeftDown() : 0;
    }
    long LeftUp() override {
        gate(true);
        return _inner ? _inner->LeftUp() : 0;
    }
    long RightClick() override {
        gate(true);
        return _inner ? _inner->RightClick() : 0;
    }
    long RightDoubleClick() override {
        gate(true);
        return _inner ? _inner->RightDoubleClick() : 0;
    }
    long RightDown() override {
        gate(true);
        return _inner ? _inner->RightDown() : 0;
    }
    long RightUp() override {
        gate(true);
        return _inner ? _inner->RightUp() : 0;
    }
    long MiddleClick() override {
        gate(true);
        return _inner ? _inner->MiddleClick() : 0;
    }
    long MiddleDoubleClick() override {
        gate(true);
        return _inner ? _inner->MiddleDoubleClick() : 0;
    }
    long MiddleDown() override {
        gate(true);
        return _inner ? _inner->MiddleDown() : 0;
    }
    long MiddleUp() override {
        gate(true);
        return _inner ? _inner->MiddleUp() : 0;
    }
    long Wheel(int delta) override {
        gate(true);
        return _inner ? _inner->Wheel(delta) : 0;
    }
    // XButton（浏览器侧键等）：同样属于点击类输入，必须转发否则基类实现会绕过 grab。
    long XButton1Click() override {
        gate(true);
        return _inner ? _inner->XButton1Click() : 0;
    }
    long XButton1DoubleClick() override {
        gate(true);
        return _inner ? _inner->XButton1DoubleClick() : 0;
    }
    long XButton1Down() override {
        gate(true);
        return _inner ? _inner->XButton1Down() : 0;
    }
    long XButton1Up() override {
        gate(true);
        return _inner ? _inner->XButton1Up() : 0;
    }
    long XButton2Click() override {
        gate(true);
        return _inner ? _inner->XButton2Click() : 0;
    }
    long XButton2DoubleClick() override {
        gate(true);
        return _inner ? _inner->XButton2DoubleClick() : 0;
    }
    long XButton2Down() override {
        gate(true);
        return _inner ? _inner->XButton2Down() : 0;
    }
    long XButton2Up() override {
        gate(true);
        return _inner ? _inner->XButton2Up() : 0;
    }
    long HWheel(int delta) override {
        gate(true);
        return _inner ? _inner->HWheel(delta) : 0;
    }
    long WheelDown() override {
        gate(true);
        return _inner ? _inner->WheelDown() : 0;
    }
    long WheelUp() override {
        gate(true);
        return _inner ? _inner->WheelUp() : 0;
    }

    // 其余方法（取形态/轨迹配置等）与 grab 策略无关，直接透传。
    long GetCursorPos(long &x, long &y) override {
        return _inner ? _inner->GetCursorPos(x, y) : 0;
    }
    long GetCursorShape(std::wstring &ret) override {
        return _inner ? _inner->GetCursorShape(ret) : 0;
    }
    long SetMouseTrajectory(int mode, int min_duration, int max_duration, int jitter, int start_delay,
                            int end_delay) override {
        return _inner ? _inner->SetMouseTrajectory(mode, min_duration, max_duration, jitter, start_delay, end_delay) : 0;
    }

  private:
    void gate(bool is_click) {
        if (_gate)
            _gate->OnBeforeInput(is_click);
    }

    std::unique_ptr<op::input::WinMouse> _inner;
    IGrabGate *_gate = nullptr;
};

} // namespace op::net::vmware