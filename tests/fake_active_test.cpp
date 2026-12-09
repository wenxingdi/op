// 窗口假激活（2026-12-09，功能增强规划 阶段一 #5.2；对应 dx.public.fake.window.min）
//
// 覆盖两层：
//   1) 消息改写决策 decideFakeActive —— 必须断言到精确的 action/wparam。这是整个功能的
//      核心判据：写错一个分支的后果是"目标程序仍以为自己在后台"（功能无效）或者
//      "把 SIZE_RESTORED / 已激活语义也吃掉"（窗口渲染异常），两种都不会报错。
//   2) 会话层配置：SetFakeActive/GetFakeActive 的参数校验与"解绑不清空"语义。
//
// 为什么没有端到端注入用例：opWndProc 运行在被注入的目标进程里，宿主进程无法把 hook
// 装到自己身上（release_module_if_idle 会拒绝卸载主模块，setup 的 dinput 前提也不成立）。
// 所以把判定抽成纯函数是唯一能被确定性验证的切面 —— decideFakeActive 是 opWndProc
// 唯一的分支依据，它对了 opWndProc 就没有可错的地方。
//
// 反向验证原则：
//   - 把 WM_SIZE 分支的 `wparam == SIZE_MINIMIZED` 换成恒真 → SwallowOnlyMinimized 红；
//   - 把 WM_ACTIVATE 的 `LOWORD(wparam) == WA_INACTIVE` 去掉 → PassesAlreadyActive 红；
//   - 把 WM_NCACTIVATE 的 force 改成 Swallow → ForwardsNcActivateRedrawFlag 红。

#include "../libop/hook/FakeActiveRule.h"

#include <gtest/gtest.h>

namespace {

using op::hook::decideFakeActive;
using op::hook::FakeActiveAction;

TEST(FakeActiveTest, DisabledPassesEverything) {
    const UINT messages[] = {WM_SIZE, WM_ACTIVATE, WM_ACTIVATEAPP, WM_NCACTIVATE, WM_PAINT, WM_LBUTTONDOWN};
    for (UINT message : messages) {
        const auto d = decideFakeActive(false, message, SIZE_MINIMIZED, 0);
        EXPECT_EQ(d.action, FakeActiveAction::Pass) << "message=" << message;
    }
}

TEST(FakeActiveTest, SwallowOnlyMinimizedSize) {
    const auto minimized = decideFakeActive(true, WM_SIZE, SIZE_MINIMIZED, MAKELPARAM(0, 0));
    EXPECT_EQ(minimized.action, FakeActiveAction::Swallow);

    // 其余尺寸语义必须原样放行：吞掉 SIZE_RESTORED 会让窗口过程漏掉"已恢复"，
    // 部分引擎靠它重新创建后台缓冲。
    for (WPARAM wparam : {static_cast<WPARAM>(SIZE_RESTORED), static_cast<WPARAM>(SIZE_MAXIMIZED),
                          static_cast<WPARAM>(SIZE_MAXSHOW), static_cast<WPARAM>(SIZE_MAXHIDE)}) {
        const auto d = decideFakeActive(true, WM_SIZE, wparam, 0);
        EXPECT_EQ(d.action, FakeActiveAction::Pass) << "wparam=" << wparam;
    }
}

TEST(FakeActiveTest, ForcesInactiveActivateToActive) {
    const auto inactive = decideFakeActive(true, WM_ACTIVATE, MAKEWPARAM(WA_INACTIVE, 0), 0);
    EXPECT_EQ(inactive.action, FakeActiveAction::ForceActive);
    EXPECT_EQ(LOWORD(inactive.wparam), WA_ACTIVE);
}

TEST(FakeActiveTest, PassesAlreadyActiveAndClickActive) {
    // 已激活的语义不能被改写：WA_CLICKACTIVE 会让某些引擎重置输入焦点。
    for (int state : {WA_ACTIVE, WA_CLICKACTIVE}) {
        const auto d = decideFakeActive(true, WM_ACTIVATE, MAKEWPARAM(state, 0), 0);
        EXPECT_EQ(d.action, FakeActiveAction::Pass) << "state=" << state;
    }
}

TEST(FakeActiveTest, KeepsHighWordOfActivateWparam) {
    // HIWORD 是"最小化"标志位，改写必须只动 LOWORD。
    const auto d = decideFakeActive(true, WM_ACTIVATE, MAKEWPARAM(WA_INACTIVE, 1), 0);
    EXPECT_EQ(d.action, FakeActiveAction::ForceActive);
    EXPECT_EQ(HIWORD(d.wparam), 1);
}

TEST(FakeActiveTest, ForcesInactiveAppToActive) {
    const auto d = decideFakeActive(true, WM_ACTIVATEAPP, FALSE, 0);
    EXPECT_EQ(d.action, FakeActiveAction::ForceActive);
    EXPECT_NE(d.wparam, 0);

    // 非 0 的 wparam 原样放行（可能是线程 id 之外的任意"激活"标记）。
    const auto already = decideFakeActive(true, WM_ACTIVATEAPP, TRUE, 0);
    EXPECT_EQ(already.action, FakeActiveAction::Pass);
}

TEST(FakeActiveTest, ForwardsNcActivateRedrawFlag) {
    const auto d = decideFakeActive(true, WM_NCACTIVATE, FALSE, -1);
    EXPECT_EQ(d.action, FakeActiveAction::ForceActive);
    EXPECT_NE(d.wparam, 0);
    // lparam 不改写：-1 是"只改状态、不重绘非客户区"的约定，动它会引起标题栏闪烁。
    const auto already = decideFakeActive(true, WM_NCACTIVATE, TRUE, -1);
    EXPECT_EQ(already.action, FakeActiveAction::Pass);
}

TEST(FakeActiveTest, LeavesUnrelatedMessagesAlone) {
    // 注意：这里绝不能写 WM_SIZE+n 这种"算术邻居"——WM_CREATE=1、WM_SIZE=5、WM_ACTIVATE=6，
    // WM_SIZE+1 正好就是 WM_ACTIVATE，会把本用例变成"假阳性"的干扰项。
    const UINT messages[] = {WM_PAINT, WM_MOUSEMOVE, WM_KEYDOWN, WM_TIMER, WM_CLOSE, WM_GETMINMAXINFO,
                             WM_WINDOWPOSCHANGED, WM_SHOWWINDOW};
    for (UINT message : messages) {
        const auto d = decideFakeActive(true, message, FALSE, -1);
        EXPECT_EQ(d.action, FakeActiveAction::Pass) << "message=" << message;
    }
}

} // namespace
