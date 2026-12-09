// VMware 绑定：grab 策略 + 客户机画面窗口定位（2026-12-09，功能增强规划 阶段一 #1）
//
// 本文件只放「可以脱离 VMware 环境断言」的纯逻辑与窗口树遍历，
// 真正把结果接进绑定流程的是 libop/binding/BindingSession.cpp 的 vmware 分支。

#include <windows.h>

#include "VmwareBind.h"

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <vector>

namespace op::net::vmware {

namespace {

std::wstring lower_copy(const std::wstring &s) {
    std::wstring out = s;
    for (auto &c : out)
        c = static_cast<wchar_t>(std::towlower(c));
    return out;
}

// 子窗口面积；取不到矩形返回 -1（排序时沉底）。
long long child_area(HWND hwnd) {
    RECT rc = {0, 0, 0, 0};
    if (!::GetWindowRect(hwnd, &rc))
        return -1;
    return static_cast<long long>(rc.right - rc.left) * static_cast<long long>(rc.bottom - rc.top);
}

struct ChildSearch {
    HWND best_mks = 0;
    HWND best_any = 0;
    long long best_any_area = -1;
    int guard = 0; // 深度/总量保护：异常窗口树（自环、超宽）不能把绑定卡死
};

BOOL CALLBACK enum_child_proc(HWND child, LPARAM param) {
    auto *ctx = reinterpret_cast<ChildSearch *>(param);
    if (!ctx || ctx->guard > 4096)
        return FALSE;
    ++ctx->guard;

    wchar_t cls[256] = {0};
    if (::GetClassNameW(child, cls, ARRAYSIZE(cls)) > 0) {
        if (IsVmwareMksClass(cls) && !ctx->best_mks) {
            ctx->best_mks = child;
            // mks 命中即最优，无需继续挑面积。
            return FALSE;
        }
    }
    // 回退候选：面积最大的可见子窗口（VMware 全屏/新版本里画面窗口类名不一定是 mks）。
    if (::IsWindowVisible(child)) {
        const long long area = child_area(child);
        if (area > ctx->best_any_area) {
            ctx->best_any_area = area;
            ctx->best_any = child;
        }
    }
    return TRUE;
}

} // namespace

bool IsVmwareFrameClass(const wchar_t *class_name) {
    if (!class_name || !*class_name)
        return false;
    return lower_copy(class_name) == L"vmuiframe";
}

bool IsVmwareMksClass(const wchar_t *class_name) {
    if (!class_name || !*class_name)
        return false;
    // 实测类名形如 "mks:0" / "mks:1"（多开每台一个）；部分版本是 "VMwareMks" 或
    // "VMwareMksExt"，所以既有前缀匹配也要有子串匹配。
    const std::wstring s = lower_copy(class_name);
    return s.rfind(L"mks", 0) == 0 || s.find(L"mksext") != std::wstring::npos ||
           s.find(L"vmwaremks") != std::wstring::npos;
}

bool ParseGrabPolicy(const std::wstring &text, GrabPolicy &policy) {
    // 允许用户多写一个 "vmware." 前缀（BindWindow 的参数名 "vmware.grab=auto" 直接贴进来）。
    std::wstring s = lower_copy(text);
    while (!s.empty() && (s.front() == L' ' || s.front() == L'\t'))
        s.erase(s.begin());
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t'))
        s.pop_back();
    const std::wstring kPrefix = L"vmware.grab=";
    if (s.rfind(kPrefix, 0) == 0)
        s = s.substr(kPrefix.size());

    if (s == L"auto") {
        policy = GrabPolicy::Auto;
        return true;
    }
    if (s == L"click") {
        policy = GrabPolicy::Click;
        return true;
    }
    if (s == L"none") {
        policy = GrabPolicy::None;
        return true;
    }
    return false;
}

const wchar_t *GrabPolicyName(GrabPolicy policy) {
    switch (policy) {
    case GrabPolicy::Click:
        return L"click";
    case GrabPolicy::None:
        return L"none";
    case GrabPolicy::Auto:
    default:
        return L"auto";
    }
}

bool ShouldGrab(GrabPolicy policy, bool is_click_input) {
    switch (policy) {
    case GrabPolicy::None:
        return false;
    case GrabPolicy::Click:
        return is_click_input;
    case GrabPolicy::Auto:
    default:
        return true;
    }
}

HWND ResolveCaptureWindow(HWND hwnd) {
    if (!hwnd || !::IsWindow(hwnd))
        return hwnd;

    wchar_t cls[256] = {0};
    if (::GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) > 0) {
        if (IsVmwareMksClass(cls))
            return hwnd; // 已经是画面窗口，直接用
    }

    ChildSearch ctx;
    ctx.best_any = hwnd; // 兜底：至少返回用户给的句柄
    ::EnumChildWindows(hwnd, enum_child_proc, reinterpret_cast<LPARAM>(&ctx));
    if (ctx.best_mks)
        return ctx.best_mks;
    if (ctx.best_any != hwnd)
        return ctx.best_any;
    return hwnd;
}

} // namespace op::net::vmware