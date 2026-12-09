#pragma once

// VMware 绑定（2026-12-09，功能增强规划 阶段一 #1）
//
// 背景：dx 的 vmware 绑定并不注入游戏 —— 游戏跑在 VM 里，本机只能摸到 VMware
// 这个外壳。所以它=「GDI 抓 VM 窗口画面」+「向 VMware 窗口投递输入」+「grab 策略」。
// 本模块复刻这条路线，不碰目标进程内存，零注入。
//
// 三个可测的纯函数 + 一个窗口定位 helper：
//   1) NormalizeGrabPolicy("auto"/"click"/"none"，大小写不敏感，非法 → false)：
//      dx 源码里对非法值有专门字符串 "invalid vmware.grab value"，我们保持同样的严格。
//   2) ResolveCaptureWindow(...)：从用户给的主窗口（VMUIFrame）找出真正能 BitBlt 的
//      客户机画面子窗口（mks:*）。用错窗口会截到菜单栏/工具栏，不是像素级报错，
//      所以这条必须有专门用例。
//   3) ShouldGrabOnClick(...)：click 策略下「本次点击是否要把鼠标 grab 进客户机」。

#include <windows.h>

#include <string>

namespace op::net::vmware {

// grab 策略。
//   auto  : 每次输入前按需 grab（默认）
//   click : 只有点击类输入需要 grab（移动不需要）
//   none  : 永不 grab（由用户在 VMware 里手动点击进入，适合人机混用）
enum class GrabPolicy {
    Auto = 0,
    Click = 1,
    None = 2,
};

// 策略名 → 枚举。未知/空串返回 false（调用方应当**拒绝绑定**而不是猜一个默认值，
// 猜错的后果是键盘全打进虚拟机、宿主脚本无法退出）。
bool ParseGrabPolicy(const std::wstring &text, GrabPolicy &policy);

// 枚举 → 名字（日志/GetDisplayMethod 用）。未知值返回 "auto"。
const wchar_t *GrabPolicyName(GrabPolicy policy);

// 该策略下，本次输入是否需要把光标/焦点 grab 进客户机。
//   Auto  : 任何输入都要
//   Click : 只有鼠标按下/抬起/滚轮等"点击类"要
//   None  : 永远不要
bool ShouldGrab(GrabPolicy policy, bool is_click_input);

// 从一个句柄出发定位"真正承载客户机画面"的窗口。
//
//   输入 hwnd 已是 mks 类窗口 → 原样返回。
//   输入是 VMUIFrame → 广度优先找后代里的 mks 类窗口；找不到时回退到
//   面积最大的可见子窗口（VMware 不同版本/全屏模式下的类名不一致）。
//   输入既不是 mks 也不是 VMUIFrame（用户绑错了窗口）→ 仍尝试一次后代搜索，
//   失败则返回原 hwnd（不静默变成 0：绑错窗口的用户至少能截到东西，
//   而 0 会让整个绑定直接失败且看不出原因）。
HWND ResolveCaptureWindow(HWND hwnd);

// 类名判定（大小写不敏感）。供 ResolveCaptureWindow 与测试复用。
bool IsVmwareFrameClass(const wchar_t *class_name);
bool IsVmwareMksClass(const wchar_t *class_name);

} // namespace op::net::vmware