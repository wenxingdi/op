#ifndef OP_HOOK_FAKE_ACTIVE_RULE_H_
#define OP_HOOK_FAKE_ACTIVE_RULE_H_

// 窗口假激活的消息改写规则（2026-12-09，功能增强规划 阶段一 #5.2；
// 对应 dx 的 dx.public.fake.window.min）。
//
// 为什么单独成文件：这条规则是本功能唯一的判据（写错一个分支的后果是"功能无效"或
// "窗口渲染异常"，都不会报错），必须能被 gtest 直接测。而 opWndProc 住在
// libop/hook/InputHook.cpp —— 那个文件依赖 MinHook / DirectInput，且只在被注入的
// 目标进程里跑，宿主进程无法把 hook 装到自己身上。把规则抽到这里的纯函数后，
// 实现侧（InputHook.cpp）与测试侧（tests/fake_active_test.cpp）共用同一份代码，
// 不存在"测的和跑的不是同一套逻辑"的漂移。
//
// 本文件只依赖 <Windows.h>，不引入任何 libop 内部头。

#include <Windows.h>

namespace op::hook {

enum class FakeActiveAction {
    Pass,       // 原样转发给原窗口过程
    Swallow,    // 丢弃，不转发
    ForceActive // 改写 wparam 为"激活态"后转发
};

struct FakeActiveDecision {
    FakeActiveAction action = FakeActiveAction::Pass;
    // 已改写好的 wparam（仅 action == ForceActive 时有效）。
    WPARAM wparam = 0;
};

// 计算假激活对 (message, wparam, lparam) 的处理方式。fake_on=false 时恒为 Pass。
//
// 规则：
//   WM_SIZE(SIZE_MINIMIZED)          → Swallow（最小化通知不能让 wndproc 看到）
//   WM_ACTIVATE(WA_INACTIVE)         → ForceActive(WA_ACTIVE)，HIWORD 原样保留
//   WM_ACTIVATEAPP(FALSE)            → ForceActive(TRUE)
//   WM_NCACTIVATE(FALSE)             → ForceActive(TRUE)，lparam 不改写
//   其余                              → Pass
//
// 已处于激活语义的消息（WA_ACTIVE / WA_CLICKACTIVE / WM_ACTIVATEAPP(TRUE) /
// WM_NCACTIVATE(TRUE)）一律 Pass，避免无谓改写抹掉 WA_CLICKACTIVE 等语义。
FakeActiveDecision decideFakeActive(bool fake_on, UINT message, WPARAM wparam, LPARAM lparam);

} // namespace op::hook

#endif // OP_HOOK_FAKE_ACTIVE_RULE_H_
