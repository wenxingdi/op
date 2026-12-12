#pragma once

#include <cstdio>

#include "../base/Types.h"

namespace op::input::message {

// 键鼠的窗口消息都用同一套超时发送，避免目标窗口卡住时脚本一起挂住。
inline long SendTimeout(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    DWORD_PTR result = 0;
    const LRESULT ok = ::SendMessageTimeout(hwnd, message, wparam, lparam, SMTO_BLOCK, 2000, &result);
    if (!ok) {
        // 窗口无响应/已销毁时 SendMessageTimeout 返回 0，这正是"这条输入没送达"的信号；
        // 留一条调试器可见的痕迹（不进文件系统，热路径零 I/O），调用方靠返回值断定失败。
        char buf[192];
        std::snprintf(buf, sizeof(buf), "[input] SendMessageTimeout failed hwnd=%p msg=0x%04X err=%lu",
                      (void *)hwnd, message, (unsigned long)::GetLastError());
        ::OutputDebugStringA(buf);
        return 0L;
    }
    return 1L;
}

} // namespace op::input::message
