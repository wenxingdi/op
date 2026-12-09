#include "FakeActiveRule.h"

namespace op::hook {

FakeActiveDecision decideFakeActive(bool fake_on, UINT message, WPARAM wparam, LPARAM) {
    FakeActiveDecision d;
    if (!fake_on)
        return d;

    switch (message) {
    case WM_SIZE:
        // 最小化通知：不能让目标窗口过程看到，否则它会停渲染/停音频。
        // 其他尺寸（RESTORED/MAXIMIZED/MAXSHOW/MAXHIDE）照常放行，只伪造"没被最小化"。
        if (wparam == SIZE_MINIMIZED) {
            d.action = FakeActiveAction::Swallow;
        }
        return d;

    case WM_ACTIVATE:
        // LOWORD(wparam): WA_INACTIVE=0 / WA_ACTIVE=1 / WA_CLICKACTIVE=2。
        // 只在"失活"时改写；已激活的语义（含 CLICKACTIVE）原样保留 —— WA_CLICKACTIVE
        // 会让部分引擎重置输入焦点，抹成 WA_ACTIVE 反而改变行为。
        if (LOWORD(wparam) == WA_INACTIVE) {
            d.action = FakeActiveAction::ForceActive;
            d.wparam = MAKEWPARAM(WA_ACTIVE, HIWORD(wparam));
        }
        return d;

    case WM_ACTIVATEAPP:
        // 非 0 = 已激活；只在失活时改写。
        if (wparam == FALSE) {
            d.action = FakeActiveAction::ForceActive;
            d.wparam = TRUE;
        }
        return d;

    case WM_NCACTIVATE:
        // 非客户区激活态。lparam 是"是否重绘"标志（-1 = 只改状态不重绘），
        // 一律不改写，否则标题栏会闪烁。
        if (wparam == FALSE) {
            d.action = FakeActiveAction::ForceActive;
            d.wparam = TRUE;
        }
        return d;

    default:
        return d;
    }
}

} // namespace op::hook
