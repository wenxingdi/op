#include "op_c_api.h"

// 并发诊断（OpConcurrencyInfo / 同实例并发告警）需要 OpContext 的完整定义。
// 必须放在 include/libop.h **之前**：libop.h 只做 `struct OpContext;` 前向声明，
// 而 OpContext.h 依赖 libop.h 顶部的 std 前置引入约定（见 OpContext.h 顶部注释）。
// 顺序错了会在 BitFunctions.h 撞上 C2988/C2182（模板声明被解析坏）。
#include "../op/OpContext.h"

#include "../../include/libop.h"
#include "../memory/ProcessMemory.h"
#include "../base/Environment.h"
#include "../base/Utils.h"
#include "binding/BindingSession.h"
#include "image/Image.h"
// 批 F（2026-12-11）：OCR 8 项微调参数的进程级状态（Set*w/Gap 系导出都落到这里）。
#include "ocr/OcrTuning.h"
// 图像句柄池（批次 D 2026-12-10）：OpCvImread/FromBuffer/Clone/GetInfo/GetData/Release 的实现底座。
// 头文件自带 <opencv2/core.hpp>，与 op/OpOpenCv.cpp 同口径（OpenCV 已是硬依赖）。
#include "../opencv/OpCvHandles.h"

// 批次 D-2b 的句柄化运算（cvtColor/threshold/resize/split/merge/adaptiveThreshold/
// bitwise/distanceTransform/floodFill）全在 imgproc 里，必须显式包含：
// OpCvHandles.h 只带 core.hpp。
#include <opencv2/imgproc.hpp>
// distanceTransform 的 DIST_L1/L2/C 常量在本仓库这份 OpenCV 5.0.0 里由 geometry.hpp 提供
// （geometry/2d.hpp 的 DistanceTypes；core.hpp/imgproc.hpp 都不带它）。
// 与 libop/opencv/TemplateMatcher.cpp:24、OpenCvHelpers.cpp:14 同一写法。
#include <opencv2/geometry.hpp>

#include <vector>
// 时间轴层：OpInputBusIdentity 需要 InputEventBus 的完整定义（跨模块唯一性诊断）
#include "input/InputEventBus.h"

#include <Windows.h>
#include <cstdint>
#include <exception>
#include <string>
#include <utility>

#undef FindWindow
#undef FindWindowEx
#undef SetWindowText
// 文件模块方法名与 Win32 宏冲突（op.CopyFile 等调用点会被改写为 CopyFileW）
#undef CopyFile
#undef MoveFile
#undef DeleteFile
// DrawText 宏（UNICODE 下映射 DrawTextW）同理
#undef DrawText

extern "C" BOOL WINAPI DllMain(HINSTANCE hInstance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        RuntimeEnvironment::setInstance(hInstance);
    }
    return TRUE;
}

#define OP_WIDEN_TEXT2(text) L##text
#define OP_WIDEN_TEXT(text) OP_WIDEN_TEXT2(text)

using op::ProcessMemory;

struct op_c_context {
    op_c_context() = default;
    ~op_c_context() = default;

    op_c_context(const op_c_context &) = delete;
    op_c_context &operator=(const op_c_context &) = delete;

    op::Op op;
    std::wstring string_result;
    // 并发告警只打一次（每个句柄）：多开脚本每帧都会撞，刷屏等于没有日志
    bool reentry_warned = false;

    // 一次调用的进入/退出。只做原子计数；检测到"同实例已被别的线程占用"时告警一次。
    void enter_call() {
        if (!op.m_context)
            return;
        ::op::internal::OpContext &m = *op.m_context;
        const int now = m.in_flight.fetch_add(1, std::memory_order_acq_rel) + 1;
        m.calls_total.fetch_add(1, std::memory_order_relaxed);
        int prev = m.peak_in_flight.load(std::memory_order_relaxed);
        while (now > prev && !m.peak_in_flight.compare_exchange_weak(prev, now, std::memory_order_relaxed)) {
        }
        if (now > 1) {
            m.reentrant_hits.fetch_add(1, std::memory_order_relaxed);
            if (!reentry_warned) {
                reentry_warned = true;
                setlog("concurrency: same op_handle is used from multiple threads at once "
                       "(id=%d, peak=%d) — a single Op instance is NOT thread-safe, "
                       "use one instance per thread",
                       m.id, m.peak_in_flight.load(std::memory_order_relaxed));
            }
        }
    }
    void leave_call() {
        if (op.m_context)
            op.m_context->in_flight.fetch_sub(1, std::memory_order_acq_rel);
    }
};

namespace {

// ---- 并发可观测（批 A 2026-11-22）----
// 访问 op::Op 内部的 OpContext 计数。OpContext 的私有性由 libop.h 里的
// `friend struct op_c_context;` 放开；这里仍走 op_c_context 成员函数（而不是裸访
// private 成员），保证"只有这个门面能看到计数"。

// 约定不变：单个 op_handle **不是**线程安全的（libop.h 顶部已有明文）。
// 本批不把它改造成线程安全（348 个方法逐个加锁会显著掉性能、有死锁风险，
// 也和大漠/OLA 的单实例语义不一致），而是把"同实例被多线程使用"从
// **静默污染**变成**可观测事件**：计数 + 首次数告警，供 OpConcurrencyInfo 查询。
struct CallScope {
    // 计数逻辑放在 op_c_context 的成员函数里，而不是这里：
    // op::Op::m_context 是 private，friend 只授给 op_c_context 本身，
    // 它的嵌套类**不继承** friend 权限（MSVC 与 GCC 行为一致）。
    op_c_context *ctx = nullptr;
    explicit CallScope(op_c_context *c) : ctx(c) {
        if (ctx)
            ctx->enter_call();
    }
    ~CallScope() {
        if (ctx)
            ctx->leave_call();
    }
    CallScope(const CallScope &) = delete;
    CallScope &operator=(const CallScope &) = delete;
};

template <typename Func>
int call_int(op_handle handle, Func &&func) {
    if (!handle)
        return 0;
    CallScope scope(handle);
    try {
        return static_cast<int>(std::forward<Func>(func)(handle->op));
    } catch (const std::exception &e) {
        setlog("op_c_api: exception escaped to C boundary in call_int: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception escaped to C boundary in call_int");
        return 0;
    }
}

template <typename Func>
int call_ret(op_handle handle, Func &&func) {
    return call_int(handle, [&](op::Op &op) {
        long ret = 0;
        std::forward<Func>(func)(op, &ret);
        return ret;
    });
}

template <typename Func>
intptr_t call_intptr(op_handle handle, Func &&func) {
    if (!handle)
        return 0;

    CallScope scope(handle);
    try {
        LONG_PTR ret = 0;
        std::forward<Func>(func)(handle->op, &ret);
        return static_cast<intptr_t>(ret);
    } catch (const std::exception &e) {
        setlog("op_c_api: exception escaped to C boundary in call_intptr: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception escaped to C boundary in call_intptr");
        return 0;
    }
}

template <typename Func>
const wchar_t *call_string(op_handle handle, Func &&func) {
    if (!handle)
        return L"";

    CallScope scope(handle);
    try {
        handle->string_result.clear();
        std::forward<Func>(func)(handle->op, handle->string_result);
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception escaped to C boundary in call_string: %s", e.what());
        return L"";
    } catch (...) {
        setlog("op_c_api: unknown exception escaped to C boundary in call_string");
        return L"";
    }
}

template <typename Func>
const wchar_t *call_json_string(op_handle handle, const wchar_t *fallback, Func &&func) {
    if (!handle)
        return fallback;

    CallScope scope(handle);
    try {
        handle->string_result.clear();
        std::forward<Func>(func)(handle->op, handle->string_result);
        if (handle->string_result.empty())
            handle->string_result = fallback;
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception escaped to C boundary in call_json_string: %s", e.what());
        return fallback;
    } catch (...) {
        setlog("op_c_api: unknown exception escaped to C boundary in call_json_string");
        return fallback;
    }
}

const wchar_t *safe_text(const wchar_t *text) {
    return text ? text : L"";
}

constexpr const wchar_t *kJsonFailure = L"{\"ok\":0}";
constexpr const wchar_t *kJsonResultsFailure = L"{\"ok\":0,\"results\":[]}";
constexpr const wchar_t *kYoloJsonFailure = L"{\"ok\":0,\"code\":-1,\"results\":[]}";

long in_int(const int *value) {
    return value ? *value : 0;
}

template <typename Target, typename Value>
void out_value(Target *target, Value value) {
    if (target)
        *target = static_cast<Target>(value);
}

void out_int(int *target, long value) {
    out_value(target, value);
}

LONG_PTR resolve_memory_hwnd(op_handle handle, intptr_t hwnd) {
    if (hwnd != 0 || !handle)
        return static_cast<LONG_PTR>(hwnd);

    LONG_PTR bind_hwnd = 0;
    handle->op.GetBindWindow(&bind_hwnd);
    return bind_hwnd;
}

template <typename Func>
int call_memory(op_handle handle, intptr_t hwnd, Func &&func) {
    if (!handle)
        return 0;

    try {
        ProcessMemory mem;
        const LONG_PTR target = resolve_memory_hwnd(handle, hwnd);
        return std::forward<Func>(func)(mem, reinterpret_cast<HWND>(target)) ? 1 : 0;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception escaped to C boundary in call_memory: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception escaped to C boundary in call_memory");
        return 0;
    }
}

} // namespace

// Lifecycle

op_handle OP_CALL OpCreate(void) {
    try {
        return new op_c_context();
    } catch (const std::exception &e) {
        setlog("op_c_api: OpCreate failed with exception: %s", e.what());
        return nullptr;
    } catch (...) {
        setlog("op_c_api: OpCreate failed with unknown exception");
        return nullptr;
    }
}

void OP_CALL OpDestroy(op_handle handle) {
    if (!handle)
        return;
    // 析构链会放后端（COM/钩子/线程），异常一旦穿过 extern "C" 就是 std::terminate。
    // 这里吞掉并记日志：宿主卸载期崩进程比泄漏几十字节恶劣得多。
    try {
        delete handle;
    } catch (const std::exception &e) {
        setlog("op_c_api: OpDestroy caught exception in destructor: %s", e.what());
    } catch (...) {
        setlog("op_c_api: OpDestroy caught unknown exception in destructor");
    }
}

// Basic

const wchar_t *OP_CALL OpVer(void) {
    return OP_WIDEN_TEXT(OP_VERSION);
}

int OP_CALL OpSetPath(op_handle handle, const wchar_t *path) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.SetPath(safe_text(path), ret); });
}

const wchar_t *OP_CALL OpGetPath(op_handle handle) {
    return call_string(handle, [](op::Op &op, std::wstring &ret) { op.GetPath(ret); });
}

const wchar_t *OP_CALL OpGetBasePath(op_handle handle) {
    return call_string(handle, [](op::Op &op, std::wstring &ret) { op.GetBasePath(ret); });
}

int OP_CALL OpGetID(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.GetID(ret); });
}

int OP_CALL OpGetLastError(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.GetLastError(ret); });
}

int OP_CALL OpSetShowErrorMsg(op_handle handle, int show_type) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.SetShowErrorMsg(show_type, ret); });
}

int OP_CALL OpSleep(op_handle handle, int millseconds) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.Sleep(millseconds, ret); });
}

int OP_CALL OpInjectDll(op_handle handle, const wchar_t *process_name, const wchar_t *dll_name) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.InjectDll(safe_text(process_name), safe_text(dll_name), ret);
    });
}

int OP_CALL OpEnablePicCache(op_handle handle, int enable) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.EnablePicCache(enable, ret); });
}

int OP_CALL OpClearPicCache(op_handle handle) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.ClearPicCache(ret); });
}

int OP_CALL OpSetPicCacheMax(op_handle handle, int max_count) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.SetPicCacheMax(max_count, ret); });
}

int OP_CALL OpSetAStarMap(op_handle handle, const wchar_t *bitmap_file, int scale, int offset_x, int offset_y) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.SetAStarMap(safe_text(bitmap_file), scale, offset_x, offset_y, ret);
    });
}

int OP_CALL OpSetAStarMapData(op_handle handle, int width, int height, const unsigned char *bgra_data, int size,
                              int scale, int offset_x, int offset_y) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.SetAStarMapData(width, height, const_cast<unsigned char *>(bgra_data), size, scale, offset_x, offset_y, ret);
    });
}

const wchar_t *OP_CALL OpAStarFindPathBM(op_handle handle, int begin_x, int begin_y, int end_x, int end_y) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.AStarFindPathBM(begin_x, begin_y, end_x, end_y, ret);
    });
}

const wchar_t *OP_CALL OpAStarFindPathWay(op_handle handle, const wchar_t *points) {
    return call_string(handle,
                       [&](op::Op &op, std::wstring &ret) { op.AStarFindPathWay(safe_text(points), ret); });
}

const wchar_t *OP_CALL OpFindNearestFeasiblePoint(op_handle handle, int x, int y) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.FindNearestFeasiblePoint(x, y, ret); });
}

const wchar_t *OP_CALL OpSmoothPathByLOS(op_handle handle, const wchar_t *path) {
    return call_string(handle,
                       [&](op::Op &op, std::wstring &ret) { op.SmoothPathByLOS(safe_text(path), ret); });
}

const wchar_t *OP_CALL OpSimplifyPath(op_handle handle, const wchar_t *path, double epsilon) {
    return call_string(handle,
                       [&](op::Op &op, std::wstring &ret) { op.SimplifyPath(safe_text(path), epsilon, ret); });
}

int OP_CALL OpIsLineBlocked(op_handle handle, int x1, int y1, int x2, int y2) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.IsLineBlocked(x1, y1, x2, y2, ret); });
}

int OP_CALL OpFindNearestPathPoint(op_handle handle, const wchar_t *path, int x, int y, int *index, int *nx, int *ny) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long lindex = 0, lnx = 0, lny = 0;
        op.FindNearestPathPoint(safe_text(path), x, y, &lindex, &lnx, &lny, ret);
        if (index)
            *index = static_cast<int>(lindex);
        if (nx)
            *nx = static_cast<int>(lnx);
        if (ny)
            *ny = static_cast<int>(lny);
    });
}

int OP_CALL OpPointInPolygon(op_handle handle, const wchar_t *point, const wchar_t *polygon) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.PointInPolygon(safe_text(point), safe_text(polygon), ret);
    });
}

int OP_CALL OpCapturePre(op_handle handle, const wchar_t *file_name) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.CapturePre(safe_text(file_name), ret); });
}

int OP_CALL OpSetScreenDataMode(op_handle handle, int mode) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.SetScreenDataMode(mode, ret); });
}

// Algorithm

const wchar_t *OP_CALL OpAStarFindPath(op_handle handle, int map_width, int map_height,
                                       const wchar_t *disable_points, int begin_x, int begin_y, int end_x,
                                       int end_y) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.AStarFindPath(map_width, map_height, safe_text(disable_points), begin_x, begin_y, end_x, end_y, ret);
    });
}

const wchar_t *OP_CALL OpFindNearestPos(op_handle handle, const wchar_t *all_pos, int type, int x, int y) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FindNearestPos(safe_text(all_pos), type, x, y, ret);
    });
}

const wchar_t *OP_CALL OpSortPosDistance(op_handle handle, const wchar_t *all_pos, int type, int x, int y) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.SortPosDistance(safe_text(all_pos), type, x, y, ret);
    });
}

const wchar_t *OP_CALL OpExcludePos(op_handle handle, const wchar_t *all_pos, int type,
                                   const wchar_t *exclude_rects, int *count) {
    out_int(count, 0);
    return call_string(handle, [&](op::Op &op, std::wstring &out) {
        long kept = 0;
        op.ExcludePos(safe_text(all_pos), type, safe_text(exclude_rects), out, &kept);
        out_int(count, kept);
    });
}

const wchar_t *OP_CALL OpGetDenseRect(op_handle handle, const wchar_t *all_pos, int type, int width, int height,
                                      int *count) {
    out_int(count, 0);
    return call_string(handle, [&](op::Op &op, std::wstring &out) {
        long hits = 0;
        op.GetDenseRect(safe_text(all_pos), type, width, height, out, &hits);
        out_int(count, hits);
    });
}

// Window and process

const wchar_t *OP_CALL OpEnumWindow(op_handle handle, intptr_t parent, const wchar_t *title,
                                    const wchar_t *class_name, int filter) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.EnumWindow(static_cast<LONG_PTR>(parent), safe_text(title), safe_text(class_name), filter, ret);
    });
}

const wchar_t *OP_CALL OpEnumWindowByProcess(op_handle handle, const wchar_t *process_name, const wchar_t *title,
                                             const wchar_t *class_name, int filter) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.EnumWindowByProcess(safe_text(process_name), safe_text(title), safe_text(class_name), filter, ret);
    });
}

const wchar_t *OP_CALL OpEnumProcess(op_handle handle, const wchar_t *name) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.EnumProcess(safe_text(name), ret); });
}

int OP_CALL OpClientToScreen(op_handle handle, intptr_t hwnd, int *x, int *y) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long lx = in_int(x);
        long ly = in_int(y);
        op.ClientToScreen(static_cast<LONG_PTR>(hwnd), &lx, &ly, ret);
        out_int(x, lx);
        out_int(y, ly);
    });
}

intptr_t OP_CALL OpFindWindow(op_handle handle, const wchar_t *class_name, const wchar_t *title) {
    return call_intptr(handle, [&](op::Op &op, LONG_PTR *ret) { op.FindWindow(safe_text(class_name), safe_text(title), ret); });
}

intptr_t OP_CALL OpFindWindowByProcess(op_handle handle, const wchar_t *process_name, const wchar_t *class_name,
                                       const wchar_t *title) {
    return call_intptr(handle, [&](op::Op &op, LONG_PTR *ret) {
        op.FindWindowByProcess(safe_text(process_name), safe_text(class_name), safe_text(title), ret);
    });
}

intptr_t OP_CALL OpFindWindowByProcessId(op_handle handle, int process_id, const wchar_t *class_name,
                                         const wchar_t *title) {
    return call_intptr(handle, [&](op::Op &op, LONG_PTR *ret) {
        op.FindWindowByProcessId(process_id, safe_text(class_name), safe_text(title), ret);
    });
}

intptr_t OP_CALL OpFindWindowEx(op_handle handle, intptr_t parent, const wchar_t *class_name, const wchar_t *title) {
    return call_intptr(handle, [&](op::Op &op, LONG_PTR *ret) {
        op.FindWindowEx(static_cast<LONG_PTR>(parent), safe_text(class_name), safe_text(title), ret);
    });
}

int OP_CALL OpGetWindowThreadId(op_handle handle, intptr_t hwnd) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.GetWindowThreadId(static_cast<LONG_PTR>(hwnd), ret); });
}

const wchar_t *OP_CALL OpEnumWindowByProcessId(op_handle handle, int process_id, const wchar_t *title,
                                               const wchar_t *class_name, int filter) {
    return call_string(handle, [&](op::Op &op, std::wstring &s) {
        op.EnumWindowByProcessId(static_cast<long>(process_id), title, class_name, static_cast<long>(filter), s);
    });
}

const wchar_t *OP_CALL OpEnumWindowSuper(op_handle handle, const wchar_t *spec, int find_type, int sort) {
    return call_string(handle, [&](op::Op &op, std::wstring &s) {
        op.EnumWindowSuper(spec, static_cast<long>(find_type), static_cast<long>(sort), s);
    });
}

int OP_CALL OpFindWindowSuper(op_handle handle, const wchar_t *spec, intptr_t hwnd) {
    return call_ret(handle,
                    [&](op::Op &op, long *ret) { op.FindWindowSuper(spec, static_cast<LONG_PTR>(hwnd), ret); });
}

int OP_CALL OpGetClientRect(op_handle handle, intptr_t hwnd, int *x1, int *y1, int *x2, int *y2) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long lx1 = 0, ly1 = 0, lx2 = 0, ly2 = 0;
        op.GetClientRect(static_cast<LONG_PTR>(hwnd), &lx1, &ly1, &lx2, &ly2, ret);
        out_int(x1, lx1);
        out_int(y1, ly1);
        out_int(x2, lx2);
        out_int(y2, ly2);
    });
}

int OP_CALL OpGetClientSize(op_handle handle, intptr_t hwnd, int *width, int *height) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long w = 0, h = 0;
        op.GetClientSize(static_cast<LONG_PTR>(hwnd), &w, &h, ret);
        out_int(width, w);
        out_int(height, h);
    });
}

intptr_t OP_CALL OpGetForegroundFocus(op_handle handle) {
    return call_intptr(handle, [](op::Op &op, LONG_PTR *ret) { op.GetForegroundFocus(ret); });
}

intptr_t OP_CALL OpGetForegroundWindow(op_handle handle) {
    return call_intptr(handle, [](op::Op &op, LONG_PTR *ret) { op.GetForegroundWindow(ret); });
}

intptr_t OP_CALL OpGetMousePointWindow(op_handle handle) {
    return call_intptr(handle, [](op::Op &op, LONG_PTR *ret) { op.GetMousePointWindow(ret); });
}

intptr_t OP_CALL OpGetPointWindow(op_handle handle, int x, int y) {
    return call_intptr(handle, [&](op::Op &op, LONG_PTR *ret) { op.GetPointWindow(x, y, ret); });
}

const wchar_t *OP_CALL OpGetProcessInfo(op_handle handle, int pid) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.GetProcessInfo(pid, ret); });
}

const wchar_t *OP_CALL OpVncFindAddr(op_handle handle, intptr_t hwnd, int pid, const wchar_t *ports, int prefer) {
    // 找不到时按接口约定返回 nullptr（与 call_string 的"空串"区分），便于 Python 侧判 None。
    if (!handle)
        return nullptr;
    std::wstring result;
    const bool found = handle->op.VncFindAddr(static_cast<LONG_PTR>(hwnd), pid, ports ? ports : L"", prefer, result);
    if (!found)
        return nullptr;
    handle->string_result = result;
    return handle->string_result.c_str();
}

const wchar_t *OP_CALL OpEnumVm(op_handle handle, int with_config) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.EnumVm(with_config, ret); });
}

intptr_t OP_CALL OpGetSpecialWindow(op_handle handle, int flag) {
    return call_intptr(handle, [&](op::Op &op, LONG_PTR *ret) { op.GetSpecialWindow(flag, ret); });
}

intptr_t OP_CALL OpGetWindow(op_handle handle, intptr_t hwnd, int flag) {
    return call_intptr(handle, [&](op::Op &op, LONG_PTR *ret) {
        op.GetWindow(static_cast<LONG_PTR>(hwnd), flag, ret);
    });
}

const wchar_t *OP_CALL OpGetWindowClass(op_handle handle, intptr_t hwnd) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.GetWindowClass(static_cast<LONG_PTR>(hwnd), ret);
    });
}

int OP_CALL OpGetWindowProcessId(op_handle handle, intptr_t hwnd) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.GetWindowProcessId(static_cast<LONG_PTR>(hwnd), ret); });
}

const wchar_t *OP_CALL OpGetWindowProcessPath(op_handle handle, intptr_t hwnd) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.GetWindowProcessPath(static_cast<LONG_PTR>(hwnd), ret);
    });
}

int OP_CALL OpGetWindowRect(op_handle handle, intptr_t hwnd, int *x1, int *y1, int *x2, int *y2) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long lx1 = 0, ly1 = 0, lx2 = 0, ly2 = 0;
        op.GetWindowRect(static_cast<LONG_PTR>(hwnd), &lx1, &ly1, &lx2, &ly2, ret);
        out_int(x1, lx1);
        out_int(y1, ly1);
        out_int(x2, lx2);
        out_int(y2, ly2);
    });
}

int OP_CALL OpGetWindowState(op_handle handle, intptr_t hwnd, int flag) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.GetWindowState(static_cast<LONG_PTR>(hwnd), flag, ret); });
}

const wchar_t *OP_CALL OpGetWindowTitle(op_handle handle, intptr_t hwnd) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.GetWindowTitle(static_cast<LONG_PTR>(hwnd), ret);
    });
}

int OP_CALL OpMoveWindow(op_handle handle, intptr_t hwnd, int x, int y) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.MoveWindow(static_cast<LONG_PTR>(hwnd), x, y, ret); });
}

int OP_CALL OpScreenToClient(op_handle handle, intptr_t hwnd, int *x, int *y) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long lx = in_int(x);
        long ly = in_int(y);
        op.ScreenToClient(static_cast<LONG_PTR>(hwnd), &lx, &ly, ret);
        out_int(x, lx);
        out_int(y, ly);
    });
}

int OP_CALL OpSendPaste(op_handle handle, intptr_t hwnd) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.SendPaste(static_cast<LONG_PTR>(hwnd), ret); });
}

int OP_CALL OpSetClientSize(op_handle handle, intptr_t hwnd, int width, int height) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.SetClientSize(static_cast<LONG_PTR>(hwnd), width, height, ret);
    });
}

int OP_CALL OpSetWindowState(op_handle handle, intptr_t hwnd, int flag) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.SetWindowState(static_cast<LONG_PTR>(hwnd), flag, ret);
    });
}

int OP_CALL OpSetWindowSize(op_handle handle, intptr_t hwnd, int width, int height) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.SetWindowSize(static_cast<LONG_PTR>(hwnd), width, height, ret);
    });
}

int OP_CALL OpLayoutWindows(op_handle handle, const wchar_t *hwnds, int layout_type, int columns, int start_x,
                            int start_y, int gap_x, int gap_y, int size_mode, int window_width, int window_height,
                            int anchor_mode) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.LayoutWindows(safe_text(hwnds), layout_type, columns, start_x, start_y, gap_x, gap_y, size_mode,
                         window_width, window_height, anchor_mode, ret);
    });
}

int OP_CALL OpSetWindowText(op_handle handle, intptr_t hwnd, const wchar_t *title) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.SetWindowText(static_cast<LONG_PTR>(hwnd), safe_text(title), ret);
    });
}

int OP_CALL OpSetWindowTransparent(op_handle handle, intptr_t hwnd, int trans) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.SetWindowTransparent(static_cast<LONG_PTR>(hwnd), trans, ret);
    });
}

int OP_CALL OpSendString(op_handle handle, intptr_t hwnd, const wchar_t *str) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.SendString(static_cast<LONG_PTR>(hwnd), safe_text(str), ret);
    });
}

int OP_CALL OpSendStringIme(op_handle handle, intptr_t hwnd, const wchar_t *str) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.SendStringIme(static_cast<LONG_PTR>(hwnd), safe_text(str), ret);
    });
}

int OP_CALL OpLockWindowPosition(op_handle handle, intptr_t hwnd, int enable) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.LockWindowPosition(static_cast<LONG_PTR>(hwnd), enable, ret);
    });
}

int OP_CALL OpLockWindowSize(op_handle handle, intptr_t hwnd, int enable) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.LockWindowSize(static_cast<LONG_PTR>(hwnd), enable, ret);
    });
}

int OP_CALL OpDisableMinMax(op_handle handle, intptr_t hwnd, int enable) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.DisableMinMax(static_cast<LONG_PTR>(hwnd), enable, ret);
    });
}

int OP_CALL OpSetIme(op_handle handle, intptr_t hwnd, int enable) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.SetIme(static_cast<LONG_PTR>(hwnd), enable, ret);
    });
}

int OP_CALL OpRunApp(op_handle handle, const wchar_t *cmdline, int mode, uint32_t *pid) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        unsigned long local_pid = 0;
        op.RunApp(safe_text(cmdline), mode, &local_pid, ret);
        out_value(pid, local_pid);
    });
}

int OP_CALL OpWinExec(op_handle handle, const wchar_t *cmdline, int cmdshow) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.WinExec(safe_text(cmdline), cmdshow, ret); });
}

const wchar_t *OP_CALL OpGetCmdStr(op_handle handle, const wchar_t *cmd, int millseconds) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.GetCmdStr(safe_text(cmd), millseconds, ret); });
}

int OP_CALL OpSetClipboard(op_handle handle, const wchar_t *str) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.SetClipboard(safe_text(str), ret); });
}

const wchar_t *OP_CALL OpGetClipboard(op_handle handle) {
    return call_string(handle, [](op::Op &op, std::wstring &ret) { op.GetClipboard(ret); });
}

int OP_CALL OpDelay(op_handle handle, int mis) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.Delay(mis, ret); });
}

int OP_CALL OpDelays(op_handle handle, int mis_min, int mis_max) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.Delays(mis_min, mis_max, ret); });
}

// System misc

int OP_CALL OpGetScreenWidth(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.GetScreenWidth(ret); });
}

int OP_CALL OpGetScreenHeight(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.GetScreenHeight(ret); });
}

int OP_CALL OpGetScreenDepth(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.GetScreenDepth(ret); });
}

int OP_CALL OpGetDPI(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.GetDPI(ret); });
}

const wchar_t *OP_CALL OpGetTime(op_handle handle) {
    return call_string(handle, [](op::Op &op, std::wstring &ret) { op.GetTime(ret); });
}

int OP_CALL OpBeep(op_handle handle, int freq, int dur) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.Beep(freq, dur, ret); });
}

int OP_CALL OpGetRandomNumber(op_handle handle, int min, int max) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.GetRandomNumber(min, max, ret); });
}

double OP_CALL OpGetRandomDouble(op_handle handle, double min, double max) {
    double ret = 0.0;
    call_ret(handle, [&](op::Op &op, long *status) {
        double v = 0.0;
        op.GetRandomDouble(min, max, &v);
        *status = 1L;
        ret = v;
    });
    return ret;
}

int OP_CALL OpGaiLu(op_handle handle, int p) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.GaiLu(p, ret); });
}

const wchar_t *OP_CALL OpGetMachineCode(op_handle handle) {
    return call_string(handle, [](op::Op &op, std::wstring &ret) { op.GetMachineCode(ret); });
}

int OP_CALL OpIsElevated(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.IsElevated(ret); });
}

int OP_CALL OpEnableDebugPrivilege(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.EnableDebugPrivilege(ret); });
}

const wchar_t *OP_CALL OpGetLastErrorString(op_handle handle) {
    return call_string(handle, [](op::Op &op, std::wstring &ret) { op.GetLastErrorString(ret); });
}

const wchar_t *OP_CALL OpMd5(op_handle handle, const wchar_t *text) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.Md5(safe_text(text), ret); });
}

const wchar_t *OP_CALL OpSha1(op_handle handle, const wchar_t *text) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.Sha1(safe_text(text), ret); });
}

const wchar_t *OP_CALL OpBase64Encode(op_handle handle, const wchar_t *text) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.Base64Encode(safe_text(text), ret); });
}

const wchar_t *OP_CALL OpBase64Decode(op_handle handle, const wchar_t *base64) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.Base64Decode(safe_text(base64), ret); });
}

const wchar_t *OP_CALL OpSha256(op_handle handle, const wchar_t *text) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.Sha256(safe_text(text), ret); });
}

const wchar_t *OP_CALL OpHmacSha256(op_handle handle, const wchar_t *key, const wchar_t *text) {
    return call_string(handle,
                       [&](op::Op &op, std::wstring &ret) { op.HmacSha256(safe_text(key), safe_text(text), ret); });
}

const wchar_t *OP_CALL OpGenerateRandomBytes(op_handle handle, int length) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.GenerateRandomBytes(length, ret); });
}

const wchar_t *OP_CALL OpGenerateGuid(op_handle handle) {
    return call_string(handle, [](op::Op &op, std::wstring &ret) { op.GenerateGuid(ret); });
}

// ---- 加密补全 + 注册表 + 全局热键（2026-11-23）----
const wchar_t *OP_CALL OpAesEncrypt(op_handle handle, const wchar_t *text, const wchar_t *password) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.AesEncrypt(safe_text(text), safe_text(password), ret);
    });
}

const wchar_t *OP_CALL OpAesDecrypt(op_handle handle, const wchar_t *base64, const wchar_t *password) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.AesDecrypt(safe_text(base64), safe_text(password), ret);
    });
}

const wchar_t *OP_CALL OpPbkdf2Sha256(op_handle handle, const wchar_t *password, const wchar_t *salt, int iterations,
                                      int length) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.Pbkdf2Sha256(safe_text(password), safe_text(salt), iterations, length, ret);
    });
}

const wchar_t *OP_CALL OpMd5File(op_handle handle, const wchar_t *file_name) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.Md5File(safe_text(file_name), ret); });
}

const wchar_t *OP_CALL OpSha1File(op_handle handle, const wchar_t *file_name) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.Sha1File(safe_text(file_name), ret); });
}

const wchar_t *OP_CALL OpSha256File(op_handle handle, const wchar_t *file_name) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.Sha256File(safe_text(file_name), ret); });
}

const wchar_t *OP_CALL OpRsaEncrypt(op_handle handle, const wchar_t *text, const wchar_t *public_key_pem) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.RsaEncrypt(safe_text(text), safe_text(public_key_pem), ret);
    });
}

const wchar_t *OP_CALL OpRsaDecrypt(op_handle handle, const wchar_t *base64, const wchar_t *private_key_pem) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.RsaDecrypt(safe_text(base64), safe_text(private_key_pem), ret);
    });
}

const wchar_t *OP_CALL OpRegistryReadString(op_handle handle, const wchar_t *path, const wchar_t *name, int *ret) {
    if (!handle)
        return L"";
    CallScope scope(handle);
    try {
        handle->string_result.clear();
        long ok = 0;
        handle->op.RegistryReadString(safe_text(path), safe_text(name), handle->string_result, &ok);
        if (ret)
            *ret = static_cast<int>(ok);
        return handle->string_result.c_str();
    } catch (...) {
        if (ret)
            *ret = 0;
        return L"";
    }
}

int OP_CALL OpRegistryWriteString(op_handle handle, const wchar_t *path, const wchar_t *name, const wchar_t *value) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.RegistryWriteString(safe_text(path), safe_text(name), safe_text(value), ret);
    });
}

int OP_CALL OpRegistryReadDword(op_handle handle, const wchar_t *path, const wchar_t *name, int *value) {
    if (value)
        *value = 0;
    if (!handle)
        return 0;
    CallScope scope(handle);
    try {
        long v = 0;
        long ok = 0;
        handle->op.RegistryReadDword(safe_text(path), safe_text(name), &v, &ok);
        if (value)
            *value = static_cast<int>(v);
        return static_cast<int>(ok);
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpRegistryReadDword: %s", e.what());
        return 0;
    } catch (...) {
        return 0;
    }
}

int OP_CALL OpRegistryWriteDword(op_handle handle, const wchar_t *path, const wchar_t *name, int value) {
    return call_ret(handle,
                    [&](op::Op &op, long *ret) { op.RegistryWriteDword(safe_text(path), safe_text(name), value, ret); });
}

int OP_CALL OpHotkeyRegister(op_handle handle, int id, int modifiers, int vk) {
    return call_ret(handle,
                    [&](op::Op &op, long *ret) { op.HotkeyRegister(id, modifiers, vk, ret); });
}

int OP_CALL OpHotkeyUnregister(op_handle handle, int id) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.HotkeyUnregister(id, ret); });
}

int OP_CALL OpHotkeyPoll(op_handle handle, int timeout_ms) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.HotkeyPoll(timeout_ms, ret); });
}

int OP_CALL OpHotkeyUnregisterAll(op_handle handle) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.HotkeyUnregisterAll(ret); });
}

// 并发诊断（批 A 2026-11-22）。
// 注意：本接口自身也走 CallScope，所以它读到的 in_flight 至少是 1（它自己）。
// 判断是否并发请看 reentrant / peak，不要用 in_flight == 1。
const wchar_t *OP_CALL OpConcurrencyInfo(op_handle handle) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.ConcurrencyInfo(ret); });
}

int OP_CALL OpDrawRect(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color, int width) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.DrawRect(x1, y1, x2, y2, color, width, ret); });
}

int OP_CALL OpDrawLine(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color, int width) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.DrawLine(x1, y1, x2, y2, color, width, ret); });
}

int OP_CALL OpDrawText(op_handle handle, int x, int y, const wchar_t *text, const wchar_t *color, int font_size) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.DrawText(x, y, safe_text(text), color, font_size, ret); });
}

int OP_CALL OpDrawClear(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.DrawClear(ret); });
}

int OP_CALL OpDrawSetVisible(op_handle handle, int show) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.DrawSetVisible(show, ret); });
}

// ---- 批 B：绘制补齐 ----
int OP_CALL OpDrawCircle(op_handle handle, int x, int y, int radius, const wchar_t *color, int width) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.DrawCircle(x, y, radius, safe_text(color), width, ret); });
}

int OP_CALL OpDrawImage(op_handle handle, int x, int y, const wchar_t *file_name, int alpha) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.DrawImage(x, y, safe_text(file_name), alpha, ret); });
}

int OP_CALL OpDrawRectEx(op_handle handle, int x, int y, int width, int height, int mode, int line_width) {
    return call_ret(
        handle, [&](op::Op &op, long *ret) { op.DrawRectEx(x, y, width, height, mode, line_width, ret); });
}

int OP_CALL OpDrawCircleEx(op_handle handle, int x, int y, int radius, int line_width) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.DrawCircleEx(x, y, radius, line_width, ret); });
}

int OP_CALL OpDrawTextEx(op_handle handle, int x, int y, const wchar_t *text, int font_size) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.DrawTextEx(x, y, safe_text(text), font_size, ret); });
}

int OP_CALL OpDrawClearBind(op_handle handle) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.DrawClearBind(ret); });
}

int OP_CALL OpDrawGetCount(op_handle handle, int *screen_count, int *bind_count) {
    long sc = 0, bc = 0;
    const int rc = call_ret(handle, [&](op::Op &op, long *ret) {
        op.DrawGetCount(&sc, &bc);
        *ret = 1;
    });
    out_int(screen_count, sc);
    out_int(bind_count, bc);
    return rc;
}

// ---- 批 G（2026-11-23）：绘制状态 + 绑定层画图 + 图片句柄上屏 ----
int OP_CALL OpDrawSetColor(op_handle handle, const wchar_t *color) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.DrawSetColor(safe_text(color), ret); });
}

int OP_CALL OpDrawSetFill(op_handle handle, int enable, const wchar_t *color) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.DrawSetFill(enable, safe_text(color), ret); });
}

int OP_CALL OpDrawImageEx(op_handle handle, int x, int y, const wchar_t *file_name, int alpha) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.DrawImageEx(x, y, safe_text(file_name), alpha, ret); });
}

int OP_CALL OpDrawImageFromHandle(op_handle handle, int x, int y, const wchar_t *image_handle, int alpha) {
    return call_ret(
        handle, [&](op::Op &op, long *ret) { op.DrawImageFromHandle(x, y, safe_text(image_handle), alpha, ret); });
}

// ---- 批 G2（2026-11-23）：标签替换 ----
int OP_CALL OpDrawRectTag(op_handle handle, const wchar_t *tag, int x1, int y1, int x2, int y2, const wchar_t *color,
                          int width) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.DrawRectTag(safe_text(tag), x1, y1, x2, y2, safe_text(color), width, ret);
    });
}

int OP_CALL OpDrawRectExTag(op_handle handle, const wchar_t *tag, int x, int y, int width, int height, int mode,
                            int line_width) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.DrawRectExTag(safe_text(tag), x, y, width, height, mode, line_width, ret);
    });
}

int OP_CALL OpDrawRemoveTag(op_handle handle, const wchar_t *tag) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.DrawRemoveTag(safe_text(tag), ret); });
}

// ---- 批 H（2026-11-23）：UIA 元素层 ----
const wchar_t *OP_CALL OpUiaDump(op_handle handle, intptr_t hwnd, int max_depth) {
    return call_json_string(handle, kJsonFailure,
                            [&](op::Op &op, std::wstring &ret) { op.UiaDump(hwnd, max_depth, ret); });
}

const wchar_t *OP_CALL OpUiaFind(op_handle handle, intptr_t hwnd, const wchar_t *selector, int timeout_ms) {
    return call_json_string(handle, kJsonFailure, [&](op::Op &op, std::wstring &ret) {
        op.UiaFind(hwnd, safe_text(selector), timeout_ms, ret);
    });
}

const wchar_t *OP_CALL OpUiaFromPoint(op_handle handle, int x, int y) {
    return call_json_string(handle, kJsonFailure,
                            [&](op::Op &op, std::wstring &ret) { op.UiaFromPoint(x, y, ret); });
}

int OP_CALL OpUiaInvoke(op_handle handle, int element_id) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.UiaInvoke(element_id, ret); });
}

const wchar_t *OP_CALL OpUiaGetValue(op_handle handle, int element_id) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.UiaGetValue(element_id, ret); });
}

int OP_CALL OpUiaSetValue(op_handle handle, int element_id, const wchar_t *value) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.UiaSetValue(element_id, safe_text(value), ret); });
}

int OP_CALL OpUiaRelease(op_handle handle, int element_id) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.UiaRelease(element_id, ret); });
}

int OP_CALL OpUiaReleaseAll(op_handle handle) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.UiaReleaseAll(ret); });
}

// Background binding

int OP_CALL OpBindWindow(op_handle handle, intptr_t hwnd, const wchar_t *display, const wchar_t *mouse,
                         const wchar_t *keypad, int mode) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.BindWindow(static_cast<LONG_PTR>(hwnd), safe_text(display), safe_text(mouse), safe_text(keypad), mode, ret);
    });
}

int OP_CALL OpBindWindowEx(op_handle handle, intptr_t display_hwnd, intptr_t input_hwnd, const wchar_t *display,
                           const wchar_t *mouse, const wchar_t *keypad, int mode) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.BindWindowEx(static_cast<LONG_PTR>(display_hwnd), static_cast<LONG_PTR>(input_hwnd), safe_text(display),
                        safe_text(mouse), safe_text(keypad), mode, ret);
    });
}

int OP_CALL OpUnBindWindow(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.UnBindWindow(ret); });
}

int OP_CALL OpUnbindWindow(op_handle handle) {
    // 旧名兼容别名。直接走同一条受护栏保护的路径，不再多一层裸转发
    // （裸转发本身不抛，但静态普查看不到护栏，会长期挂在 UNGUARDED 名单上）。
    return call_ret(handle, [](op::Op &op, long *ret) { op.UnBindWindow(ret); });
}

int OP_CALL OpLockInput(op_handle handle, int lock) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.LockInput(lock, ret); });
}

int OP_CALL OpDownCpu(op_handle handle, int type, int rate) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.DownCpu(type, rate, ret); });
}

int OP_CALL OpSetDxAttr(op_handle handle, int attr, int value) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.SetDxAttr(attr, value, ret); });
}

int OP_CALL OpGetDxAttr(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.GetDxAttr(ret); });
}

int OP_CALL OpSetFakeActive(op_handle handle, int mode) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.SetFakeActive(mode, ret); });
}

int OP_CALL OpGetFakeActive(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.GetFakeActive(ret); });
}

intptr_t OP_CALL OpGetBindWindow(op_handle handle) {
    return call_intptr(handle, [](op::Op &op, LONG_PTR *ret) { op.GetBindWindow(ret); });
}

int OP_CALL OpIsBind(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.IsBind(ret); });
}

const wchar_t *OP_CALL OpGetDisplayMethod(op_handle handle) {
    return call_string(handle, [](op::Op &op, std::wstring &ret) { op.GetDisplayMethod(ret); });
}

// Mouse

int OP_CALL OpGetCursorPos(op_handle handle, int *x, int *y) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long lx = 0, ly = 0;
        op.GetCursorPos(&lx, &ly, ret);
        out_int(x, lx);
        out_int(y, ly);
    });
}

const wchar_t *OP_CALL OpGetCursorShape(op_handle handle) {
    return call_string(handle, [](op::Op &op, std::wstring &ret) { op.GetCursorShape(ret); });
}

const wchar_t *OP_CALL OpGetCursorImage(op_handle handle) {
    return call_string(handle, [](op::Op &op, std::wstring &ret) { op.GetCursorImage(ret); });
}

int OP_CALL OpMoveR(op_handle handle, int x, int y) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.MoveR(x, y, ret); });
}

int OP_CALL OpMoveTo(op_handle handle, int x, int y) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.MoveTo(x, y, ret); });
}

const wchar_t *OP_CALL OpMoveToEx(op_handle handle, int x, int y, int w, int h) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.MoveToEx(x, y, w, h, ret); });
}

int OP_CALL OpMoveToSmooth(op_handle handle, int x, int y, int duration) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.MoveToSmooth(x, y, duration, ret); });
}

const wchar_t *OP_CALL OpMoveToExSmooth(op_handle handle, int x, int y, int w, int h, int duration) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.MoveToExSmooth(x, y, w, h, duration, ret); });
}

int OP_CALL OpMovePath(op_handle handle, const wchar_t *path, int duration) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.MovePath(safe_text(path), duration, ret); });
}

int OP_CALL OpDragPath(op_handle handle, const wchar_t *path, int duration) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.DragPath(safe_text(path), duration, ret); });
}

int OP_CALL OpSetMouseTrajectory(op_handle handle, int mode, int min_duration, int max_duration, int jitter,
                                 int start_delay, int end_delay) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.SetMouseTrajectory(mode, min_duration, max_duration, jitter, start_delay, end_delay, ret);
    });
}

#define OP_MOUSE_RET(name, method) \
    int OP_CALL name(op_handle handle) { return call_ret(handle, [](op::Op &op, long *ret) { op.method(ret); }); }

OP_MOUSE_RET(OpLeftClick, LeftClick)
OP_MOUSE_RET(OpLeftDoubleClick, LeftDoubleClick)
OP_MOUSE_RET(OpLeftDown, LeftDown)
OP_MOUSE_RET(OpLeftUp, LeftUp)
OP_MOUSE_RET(OpMiddleClick, MiddleClick)
OP_MOUSE_RET(OpMiddleDoubleClick, MiddleDoubleClick)
OP_MOUSE_RET(OpMiddleDown, MiddleDown)
OP_MOUSE_RET(OpMiddleUp, MiddleUp)
OP_MOUSE_RET(OpRightClick, RightClick)
OP_MOUSE_RET(OpRightDoubleClick, RightDoubleClick)
OP_MOUSE_RET(OpRightDown, RightDown)
OP_MOUSE_RET(OpRightUp, RightUp)
OP_MOUSE_RET(OpXButton1Click, XButton1Click)
OP_MOUSE_RET(OpXButton1DoubleClick, XButton1DoubleClick)
OP_MOUSE_RET(OpXButton1Down, XButton1Down)
OP_MOUSE_RET(OpXButton1Up, XButton1Up)
OP_MOUSE_RET(OpXButton2Click, XButton2Click)
OP_MOUSE_RET(OpXButton2DoubleClick, XButton2DoubleClick)
OP_MOUSE_RET(OpXButton2Down, XButton2Down)
OP_MOUSE_RET(OpXButton2Up, XButton2Up)
OP_MOUSE_RET(OpWheelDown, WheelDown)
OP_MOUSE_RET(OpWheelUp, WheelUp)

#undef OP_MOUSE_RET

int OP_CALL OpWheel(op_handle handle, int delta) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.Wheel(delta, ret); });
}

int OP_CALL OpHWheel(op_handle handle, int delta) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.HWheel(delta, ret); });
}

int OP_CALL OpSetMouseDelay(op_handle handle, const wchar_t *type, int delay) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.SetMouseDelay(safe_text(type), delay, ret); });
}

int OP_CALL OpSetSimMode(op_handle handle, int mode) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.SetSimMode(mode, ret); });
}

int OP_CALL OpGetMouseSpeed(op_handle handle) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.GetMouseSpeed(ret); });
}

int OP_CALL OpEnableMouseAccuracy(op_handle handle, int enable) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.EnableMouseAccuracy(enable, ret); });
}

// Keyboard

int OP_CALL OpGetKeyState(op_handle handle, int vk_code) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.GetKeyState(vk_code, ret); });
}

int OP_CALL OpKeyDown(op_handle handle, int vk_code) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.KeyDown(vk_code, ret); });
}

int OP_CALL OpKeyDownChar(op_handle handle, const wchar_t *vk_code) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.KeyDownChar(safe_text(vk_code), ret); });
}

int OP_CALL OpKeyUp(op_handle handle, int vk_code) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.KeyUp(vk_code, ret); });
}

int OP_CALL OpKeyUpChar(op_handle handle, const wchar_t *vk_code) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.KeyUpChar(safe_text(vk_code), ret); });
}

int OP_CALL OpWaitKey(op_handle handle, int vk_code, int time_out) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.WaitKey(vk_code, time_out, ret); });
}

int OP_CALL OpKeyPress(op_handle handle, int vk_code) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.KeyPress(vk_code, ret); });
}

int OP_CALL OpKeyPressChar(op_handle handle, const wchar_t *vk_code) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.KeyPressChar(safe_text(vk_code), ret); });
}

int OP_CALL OpSetKeypadDelay(op_handle handle, const wchar_t *type, int delay) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.SetKeypadDelay(safe_text(type), delay, ret); });
}

int OP_CALL OpKeyPressStr(op_handle handle, const wchar_t *key_str, int delay) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.KeyPressStr(safe_text(key_str), delay, ret); });
}

// Image and color

int OP_CALL OpCapture(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *file_name) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.Capture(x1, y1, x2, y2, safe_text(file_name), ret); });
}

int OP_CALL OpCmpColor(op_handle handle, int x, int y, const wchar_t *color, double sim) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.CmpColor(x, y, safe_text(color), sim, ret); });
}

int OP_CALL OpFindColor(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color, double sim, int dir,
                        int *x, int *y) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long lx = 0, ly = 0;
        op.FindColor(x1, y1, x2, y2, safe_text(color), sim, dir, &lx, &ly, ret);
        out_int(x, lx);
        out_int(y, ly);
    });
}

const wchar_t *OP_CALL OpFindColorEx(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                     double sim, int dir) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FindColorEx(x1, y1, x2, y2, safe_text(color), sim, dir, ret);
    });
}

int OP_CALL OpFindMultiColor(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *first_color,
                             const wchar_t *offset_color, double sim, int dir, int *x, int *y) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long lx = 0, ly = 0;
        op.FindMultiColor(x1, y1, x2, y2, safe_text(first_color), safe_text(offset_color), sim, dir, &lx, &ly, ret);
        out_int(x, lx);
        out_int(y, ly);
    });
}

const wchar_t *OP_CALL OpFindMultiColorEx(op_handle handle, int x1, int y1, int x2, int y2,
                                          const wchar_t *first_color, const wchar_t *offset_color, double sim,
                                          int dir) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FindMultiColorEx(x1, y1, x2, y2, safe_text(first_color), safe_text(offset_color), sim, dir, ret);
    });
}

int OP_CALL OpFindPic(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *files,
                      const wchar_t *delta_color, double sim, int dir, int *x, int *y) {
    out_int(x, -1);
    out_int(y, -1);
    // FindPic 走**大漠索引语义**：返回值是命中的图片序号（-1=未找到），不是布尔。
    // 故这里的 -1 是对外契约值（既有测试钉住），**不是**内部错误码泄漏，勿归一为 0。
    if (!handle)
        return -1;

    try {
        long lx = -1;
        long ly = -1;
        long ret = -1;
        handle->op.FindPic(x1, y1, x2, y2, safe_text(files), safe_text(delta_color), sim, dir, &lx, &ly, &ret);
        out_int(x, lx);
        out_int(y, ly);
        return static_cast<int>(ret);
    } catch (const std::exception &e) {
        setlog("op_c_api: OpFindPic failed with exception: %s", e.what());
        out_int(x, -1);
        out_int(y, -1);
        return -1;
    } catch (...) {
        setlog("op_c_api: OpFindPic failed with unknown exception");
        out_int(x, -1);
        out_int(y, -1);
        return -1;
    }
}

const wchar_t *OP_CALL OpFindPicEx(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *files,
                                   const wchar_t *delta_color, double sim, int dir) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FindPicEx(x1, y1, x2, y2, safe_text(files), safe_text(delta_color), sim, dir, ret);
    });
}

const wchar_t *OP_CALL OpFindPicExS(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *files,
                                    const wchar_t *delta_color, double sim, int dir) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FindPicExS(x1, y1, x2, y2, safe_text(files), safe_text(delta_color), sim, dir, ret);
    });
}

int OP_CALL OpFindColorBlock(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color, double sim,
                             int count, int height, int width, int *x, int *y) {
    out_int(x, -1);
    out_int(y, -1);
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long lx = -1, ly = -1;
        op.FindColorBlock(x1, y1, x2, y2, safe_text(color), sim, count, height, width, &lx, &ly, ret);
        out_int(x, lx);
        out_int(y, ly);
    });
}

const wchar_t *OP_CALL OpFindColorBlockEx(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                          double sim, int count, int height, int width) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FindColorBlockEx(x1, y1, x2, y2, safe_text(color), sim, count, height, width, ret);
    });
}

const wchar_t *OP_CALL OpGetColor(op_handle handle, int x, int y) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.GetColor(x, y, ret); });
}

const wchar_t *OP_CALL OpGetAveRGB(op_handle handle, int x1, int y1, int x2, int y2) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        long ok = 0;
        op.GetAveRGB(x1, y1, x2, y2, ret, &ok);
        if (ok != 1)
            ret.clear();
    });
}

const wchar_t *OP_CALL OpGetAveHSV(op_handle handle, int x1, int y1, int x2, int y2) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        long ok = 0;
        op.GetAveHSV(x1, y1, x2, y2, ret, &ok);
        if (ok != 1)
            ret.clear();
    });
}

const wchar_t *OP_CALL OpGetCursorSpot(op_handle handle) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        long ok = 0;
        op.GetCursorSpot(ret, &ok);
        if (ok != 1)
            ret.clear();
    });
}

int OP_CALL OpHex2RGB(op_handle handle, const wchar_t *color, int *r, int *g, int *b) {
    out_int(r, 0);
    out_int(g, 0);
    out_int(b, 0);
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long rr = 0, gg = 0, bb = 0;
        op.Hex2RGB(safe_text(color), &rr, &gg, &bb, ret);
        out_int(r, rr);
        out_int(g, gg);
        out_int(b, bb);
    });
}

int OP_CALL OpHex2ARGB(op_handle handle, const wchar_t *color, int *a, int *r, int *g, int *b) {
    out_int(a, 0);
    out_int(r, 0);
    out_int(g, 0);
    out_int(b, 0);
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long aa = 0, rr = 0, gg = 0, bb = 0;
        op.Hex2ARGB(safe_text(color), &aa, &rr, &gg, &bb, ret);
        out_int(a, aa);
        out_int(r, rr);
        out_int(g, gg);
        out_int(b, bb);
    });
}

const wchar_t *OP_CALL OpARGB2Hex(op_handle handle, int a, int r, int g, int b) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.ARGB2Hex(a, r, g, b, ret); });
}

int OP_CALL OpRGB2HSV(op_handle handle, int r, int g, int b, double *h, double *s, double *v) {
    out_value(h, 0.0);
    out_value(s, 0.0);
    out_value(v, 0.0);
    return call_ret(handle, [&](op::Op &op, long *ret) {
        double hh = 0.0, ss = 0.0, vv = 0.0;
        op.RGB2HSV(r, g, b, &hh, &ss, &vv, ret);
        out_value(h, hh);
        out_value(s, ss);
        out_value(v, vv);
    });
}

int OP_CALL OpHex2HSV(op_handle handle, const wchar_t *color, double *h, double *s, double *v) {
    out_value(h, 0.0);
    out_value(s, 0.0);
    out_value(v, 0.0);
    return call_ret(handle, [&](op::Op &op, long *ret) {
        double hh = 0.0, ss = 0.0, vv = 0.0;
        op.Hex2HSV(safe_text(color), &hh, &ss, &vv, ret);
        out_value(h, hh);
        out_value(s, ss);
        out_value(v, vv);
    });
}

const wchar_t *OP_CALL OpGetColorHex(op_handle handle, int r, int g, int b) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.GetColorHex(r, g, b, ret); });
}

// 红蓝互换（批 A 新增 2026-12-10）：两个方向是同一个变换，保留两个名字只为迁移脚本对得上。
const wchar_t *OP_CALL OpRGB2BGR(op_handle handle, const wchar_t *color) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.SwapRB(color, ret); });
}

const wchar_t *OP_CALL OpBGR2RGB(op_handle handle, const wchar_t *color) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.SwapRB(color, ret); });
}

int OP_CALL OpGetColorNum(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color, double sim) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.GetColorNum(x1, y1, x2, y2, safe_text(color), sim, ret); });
}

int OP_CALL OpSetDisplayInput(op_handle handle, const wchar_t *mode) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.SetDisplayInput(safe_text(mode), ret); });
}

int OP_CALL OpRequestCaptureForTest(const wchar_t *mem_mode, int x1, int y1, int w, int h,
                                    unsigned char out_pixel[4]) {
    // 测试专用钩子（不在大漠 API 面里）：负码是**设计意图** —— -2=参数非法、-1=显示模式
    // 设置失败，调用方据此区分两种失败。既有用例 image_color_test 用 `< 0` 钉住，
    // **勿按布尔契约归一为 0**。
    if (!mem_mode || !out_pixel)
        return -2;
    try {
        op::binding::BindingSession session;
        if (session.set_display_method(mem_mode) != 1)
            return -1;
        op::Image out;
        if (!session.requestCapture(x1, y1, w, h, out))
            return 0;
        if (out.empty())
            return 0;
        const auto *p = out.ptr<unsigned char>(0);
        if (p == nullptr)
            return 0;
        out_pixel[0] = p[0];
        out_pixel[1] = p[1];
        out_pixel[2] = p[2];
        out_pixel[3] = p[3];
        return 1;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception escaped to C boundary in OpRequestCaptureForTest: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception escaped to C boundary in OpRequestCaptureForTest");
        return 0;
    }
}

int OP_CALL OpLoadPic(op_handle handle, const wchar_t *file_name) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.LoadPic(safe_text(file_name), ret); });
}

int OP_CALL OpFreePic(op_handle handle, const wchar_t *file_name) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.FreePic(safe_text(file_name), ret); });
}

int OP_CALL OpLoadMemPic(op_handle handle, const wchar_t *file_name, void *data, int size) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.LoadMemPic(safe_text(file_name), data, size, ret); });
}

int OP_CALL OpGetPicSize(op_handle handle, const wchar_t *pic_name, int *width, int *height) {
    out_int(width, 0);
    out_int(height, 0);
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long w = 0, h = 0;
        op.GetPicSize(safe_text(pic_name), &w, &h, ret);
        out_int(width, w);
        out_int(height, h);
    });
}

uintptr_t OP_CALL OpGetScreenData(op_handle handle, int x1, int y1, int x2, int y2, int *out_ret) {
    out_int(out_ret, 0);
    if (!handle)
        return 0;

    try {
        size_t data = 0;
        long ret = 0;
        handle->op.GetScreenData(x1, y1, x2, y2, &data, &ret);
        out_int(out_ret, ret);
        return static_cast<uintptr_t>(data);
    } catch (const std::exception &e) {
        setlog("op_c_api: OpGetScreenData failed with exception: %s", e.what());
        out_int(out_ret, 0);
        return 0;
    } catch (...) {
        setlog("op_c_api: OpGetScreenData failed with unknown exception");
        out_int(out_ret, 0);
        return 0;
    }
}

uintptr_t OP_CALL OpGetScreenDataBmp(op_handle handle, int x1, int y1, int x2, int y2, int *size, int *out_ret) {
    out_int(size, 0);
    out_int(out_ret, 0);
    if (!handle)
        return 0;

    try {
        size_t data = 0;
        long data_size = 0;
        long ret = 0;
        handle->op.GetScreenDataBmp(x1, y1, x2, y2, &data, &data_size, &ret);
        out_int(size, data_size);
        out_int(out_ret, ret);
        return static_cast<uintptr_t>(data);
    } catch (const std::exception &e) {
        setlog("op_c_api: OpGetScreenDataBmp failed with exception: %s", e.what());
        out_int(size, 0);
        out_int(out_ret, 0);
        return 0;
    } catch (...) {
        setlog("op_c_api: OpGetScreenDataBmp failed with unknown exception");
        out_int(size, 0);
        out_int(out_ret, 0);
        return 0;
    }
}

void OP_CALL OpGetScreenFrameInfo(op_handle handle, int *frame_id, int *time) {
    out_int(frame_id, 0);
    out_int(time, 0);
    if (!handle)
        return;

    try {
        long frame = 0, frame_time = 0;
        handle->op.GetScreenFrameInfo(&frame, &frame_time);
        out_int(frame_id, frame);
        out_int(time, frame_time);
    } catch (const std::exception &e) {
        setlog("op_c_api: OpGetScreenFrameInfo failed with exception: %s", e.what());
        out_int(frame_id, 0);
        out_int(time, 0);
    } catch (...) {
        setlog("op_c_api: OpGetScreenFrameInfo failed with unknown exception");
        out_int(frame_id, 0);
        out_int(time, 0);
    }
}

int OP_CALL OpGetFPS(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.GetFPS(ret); });
}

int OP_CALL OpIsDisplayDead(op_handle handle, int x1, int y1, int x2, int y2, int check_times, int interval_ms) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.IsDisplayDead(x1, y1, x2, y2, check_times, interval_ms, ret);
    });
}

const wchar_t *OP_CALL OpMatchPicName(op_handle handle, const wchar_t *pic_name) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.MatchPicName(safe_text(pic_name), ret); });
}

// OpenCV

int OP_CALL OpCvLoadTemplate(op_handle handle, const wchar_t *name, const wchar_t *file_path) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.CvLoadTemplate(safe_text(name), safe_text(file_path), ret); });
}

int OP_CALL OpCvLoadMaskedTemplate(op_handle handle, const wchar_t *name, const wchar_t *template_path,
                                   const wchar_t *mask_path) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.CvLoadMaskedTemplate(safe_text(name), safe_text(template_path), safe_text(mask_path), ret);
    });
}

int OP_CALL OpCvRemoveTemplate(op_handle handle, const wchar_t *name) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.CvRemoveTemplate(safe_text(name), ret); });
}

int OP_CALL OpCvRemoveAllTemplates(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.CvRemoveAllTemplates(ret); });
}

int OP_CALL OpCvHasTemplate(op_handle handle, const wchar_t *name) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.CvHasTemplate(safe_text(name), ret); });
}

int OP_CALL OpCvGetTemplateCount(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.CvGetTemplateCount(ret); });
}

const wchar_t *OP_CALL OpCvGetAllTemplateNames(op_handle handle) {
    return call_string(handle, [](op::Op &op, std::wstring &ret) { op.CvGetAllTemplateNames(ret); });
}

const wchar_t *OP_CALL OpCvGetOpenCvVersion(op_handle handle) {
    return call_string(handle, [](op::Op &op, std::wstring &ret) { op.CvGetOpenCvVersion(ret); });
}

int OP_CALL OpCvLoadTemplateList(op_handle handle, const wchar_t *template_list) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.CvLoadTemplateList(safe_text(template_list), ret); });
}

#define OP_CV_FILE_RET(name, method) \
    int OP_CALL name(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file) { \
        return call_ret(handle, [&](op::Op &op, long *ret) { op.method(safe_text(src_file), safe_text(dst_file), ret); }); \
    }

OP_CV_FILE_RET(OpCvToGray, CvToGray)
OP_CV_FILE_RET(OpCvToBinary, CvToBinary)
OP_CV_FILE_RET(OpCvToEdge, CvToEdge)
OP_CV_FILE_RET(OpCvToOutline, CvToOutline)
OP_CV_FILE_RET(OpCvDenoise, CvDenoise)
OP_CV_FILE_RET(OpCvEqualize, CvEqualize)
OP_CV_FILE_RET(OpCvCropValid, CvCropValid)

#undef OP_CV_FILE_RET

int OP_CALL OpCvCLAHE(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file, double clip_limit,
                      int tile_grid_size) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.CvCLAHE(safe_text(src_file), safe_text(dst_file), clip_limit, tile_grid_size, ret);
    });
}

int OP_CALL OpCvBlur(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file, const wchar_t *mode,
                     int kernel_size) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.CvBlur(safe_text(src_file), safe_text(dst_file), safe_text(mode), kernel_size, ret);
    });
}

int OP_CALL OpCvSharpen(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file, double strength) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.CvSharpen(safe_text(src_file), safe_text(dst_file), strength, ret);
    });
}

int OP_CALL OpCvRotate(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file, double angle_deg) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.CvRotate(safe_text(src_file), safe_text(dst_file), angle_deg, ret);
    });
}

int OP_CALL OpCvFlip(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file, int mode) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.CvFlip(safe_text(src_file), safe_text(dst_file), mode, ret);
    });
}

const wchar_t *OP_CALL OpCvConnectedComponents(op_handle handle, const wchar_t *src_file, double min_area) {
    return call_json_string(handle, kJsonResultsFailure, [&](op::Op &op, std::wstring &json) {
        long ret = 0;
        op.CvConnectedComponents(safe_text(src_file), min_area, json, &ret);
    });
}

const wchar_t *OP_CALL OpCvFindContours(op_handle handle, const wchar_t *src_file, double min_area) {
    return call_json_string(handle, kJsonResultsFailure, [&](op::Op &op, std::wstring &json) {
        long ret = 0;
        op.CvFindContours(safe_text(src_file), min_area, json, &ret);
    });
}

int OP_CALL OpCvPreprocessPipeline(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file,
                                   const wchar_t *pipeline) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.CvPreprocessPipeline(safe_text(src_file), safe_text(dst_file), safe_text(pipeline), ret);
    });
}

int OP_CALL OpCvCrop(op_handle handle, const wchar_t *src_file, int x, int y, int width, int height,
                     const wchar_t *dst_file) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.CvCrop(safe_text(src_file), x, y, width, height, safe_text(dst_file), ret);
    });
}

int OP_CALL OpCvResize(op_handle handle, const wchar_t *src_file, int width, int height, const wchar_t *dst_file) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.CvResize(safe_text(src_file), width, height, safe_text(dst_file), ret);
    });
}

int OP_CALL OpCvThreshold(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file, double threshold,
                          double max_value, const wchar_t *mode) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.CvThreshold(safe_text(src_file), safe_text(dst_file), threshold, max_value, safe_text(mode), ret);
    });
}

int OP_CALL OpCvInRange(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file,
                        const wchar_t *color_space, const wchar_t *lower, const wchar_t *upper) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.CvInRange(safe_text(src_file), safe_text(dst_file), safe_text(color_space), safe_text(lower),
                     safe_text(upper), ret);
    });
}

int OP_CALL OpCvMorphology(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file, const wchar_t *mode,
                           int kernel_size, int iterations) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.CvMorphology(safe_text(src_file), safe_text(dst_file), safe_text(mode), kernel_size, iterations, ret);
    });
}

int OP_CALL OpCvThin(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file, const wchar_t *mode) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.CvThin(safe_text(src_file), safe_text(dst_file), safe_text(mode), ret);
    });
}

const wchar_t *OP_CALL OpCvMatchTemplate(op_handle handle, int x, int y, int width, int height,
                                         const wchar_t *template_name, double threshold, int dir, int strip_mode,
                                         int method, int color_mode) {
    return call_json_string(handle, kJsonFailure, [&](op::Op &op, std::wstring &json) {
        long ret = 0;
        op.CvMatchTemplate(x, y, width, height, safe_text(template_name), threshold, dir, strip_mode, method,
                           color_mode, json, &ret);
    });
}

const wchar_t *OP_CALL OpCvMatchTemplateScale(op_handle handle, int x, int y, int width, int height,
                                              const wchar_t *template_name, const wchar_t *scales, double threshold,
                                              int method, int color_mode) {
    return call_json_string(handle, kJsonFailure, [&](op::Op &op, std::wstring &json) {
        long ret = 0;
        op.CvMatchTemplateScale(x, y, width, height, safe_text(template_name), safe_text(scales), threshold, method,
                                color_mode, json, &ret);
    });
}

const wchar_t *OP_CALL OpCvMatchAnyTemplate(op_handle handle, int x, int y, int width, int height,
                                            const wchar_t *template_names, double threshold, int dir,
                                            int strip_mode, int method, int color_mode) {
    return call_json_string(handle, kJsonFailure, [&](op::Op &op, std::wstring &json) {
        long ret = 0;
        op.CvMatchAnyTemplate(x, y, width, height, safe_text(template_names), threshold, dir, strip_mode, method,
                              color_mode, json, &ret);
    });
}

const wchar_t *OP_CALL OpCvMatchAllTemplates(op_handle handle, int x, int y, int width, int height,
                                             const wchar_t *template_names, double threshold, int dir,
                                             int strip_mode, int method, int color_mode) {
    return call_json_string(handle, kJsonResultsFailure, [&](op::Op &op, std::wstring &json) {
        long ret = 0;
        op.CvMatchAllTemplates(x, y, width, height, safe_text(template_names), threshold, dir, strip_mode, method,
                               color_mode, json, &ret);
    });
}

const wchar_t *OP_CALL OpCvFeatureMatchTemplate(op_handle handle, int x, int y, int width, int height,
                                                const wchar_t *template_name, double threshold) {
    return call_json_string(handle, kJsonFailure, [&](op::Op &op, std::wstring &json) {
        long ret = 0;
        op.CvFeatureMatchTemplate(x, y, width, height, safe_text(template_name), threshold, json, &ret);
    });
}

const wchar_t *OP_CALL OpCvEdgeMatchTemplate(op_handle handle, int x, int y, int width, int height,
                                             const wchar_t *template_name, double threshold) {
    return call_json_string(handle, kJsonFailure, [&](op::Op &op, std::wstring &json) {
        long ret = 0;
        op.CvEdgeMatchTemplate(x, y, width, height, safe_text(template_name), threshold, json, &ret);
    });
}

const wchar_t *OP_CALL OpCvShapeMatchTemplate(op_handle handle, int x, int y, int width, int height,
                                              const wchar_t *template_name, double threshold) {
    return call_json_string(handle, kJsonFailure, [&](op::Op &op, std::wstring &json) {
        long ret = 0;
        op.CvShapeMatchTemplate(x, y, width, height, safe_text(template_name), threshold, json, &ret);
    });
}

const wchar_t *OP_CALL OpCvMatchTemplateRot(op_handle handle, int x, int y, int width, int height,
                                            const wchar_t *template_name, const wchar_t *angles, double threshold,
                                            int method, int color_mode) {
    return call_json_string(handle, kJsonFailure, [&](op::Op &op, std::wstring &json) {
        long ret = 0;
        op.CvMatchTemplateRot(x, y, width, height, safe_text(template_name), safe_text(angles), threshold, method,
                              color_mode, json, &ret);
    });
}

// OCR

int OP_CALL OpSetOcrEngine(op_handle handle, const wchar_t *path_of_engine, const wchar_t *dll_name,
                           const wchar_t *argv) {
    return call_int(handle, [&](op::Op &op) {
        return op.SetOcrEngine(safe_text(path_of_engine), safe_text(dll_name), safe_text(argv));
    });
}

int OP_CALL OpOcrWarmup(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.OcrWarmup(ret); });
}

int OP_CALL OpSetOcrMemoEnabled(op_handle handle, int enable) {
    return call_ret(handle, [enable](op::Op &op, long *ret) { op.SetOcrMemoEnabled(enable, ret); });
}

int OP_CALL OpGetOcrMemoHits(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.GetOcrMemoHits(ret); });
}

int OP_CALL OpGetOcrMemoMisses(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.GetOcrMemoMisses(ret); });
}

// ---- 批 F（2026-12-11）：OCR 参数微调 8 项 -------------------------------------
// 这 8 个设置是**进程级**的（不随 op_handle 走：一个进程通常只服务一个 OCR 配置），
// 但仍要求 handle 非空 —— 传错句柄应该拿到 0，而不是悄悄改了全局状态。
namespace {
template <typename Fn> int tuning_set(op_handle handle, Fn &&fn) {
    if (!handle)
        return 0;
    return fn() ? 1 : 0;
}

// 宽字符（UTF-16）→ UTF-8。字典密码按 UTF-8 字节串存储，
// 避免 WCHAR 在不同编译器/绑定层下的编码歧义（同一密码必须解出同一密钥）。
std::string wide_to_utf8(const wchar_t *w) {
    if (!w || !*w)
        return std::string();
    const int need = ::WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (need <= 1)
        return std::string();
    std::string out(static_cast<size_t>(need), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w, -1, &out[0], need, nullptr, nullptr);
    out.resize(static_cast<size_t>(need - 1)); // 去掉末尾的 '\0'
    return out;
}
} // namespace

int OP_CALL OpSetMinRowGap(op_handle handle, int value) {
    return tuning_set(handle, [value]() { return op::ocr::tuning::set_min_row_gap(value); });
}

int OP_CALL OpSetMinColGap(op_handle handle, int value) {
    return tuning_set(handle, [value]() { return op::ocr::tuning::set_min_col_gap(value); });
}

int OP_CALL OpSetWordGap(op_handle handle, int value) {
    return tuning_set(handle, [value]() { return op::ocr::tuning::set_word_gap(value); });
}

int OP_CALL OpSetWordLineHeight(op_handle handle, int value) {
    return tuning_set(handle, [value]() { return op::ocr::tuning::set_word_line_height(value); });
}

int OP_CALL OpSetExactOcr(op_handle handle, int value) {
    return tuning_set(handle, [value]() { return op::ocr::tuning::set_exact_ocr(value); });
}

int OP_CALL OpSetRowGapNoDict(op_handle handle, int value) {
    return tuning_set(handle, [value]() { return op::ocr::tuning::set_row_gap_no_dict(value); });
}

int OP_CALL OpSetColGapNoDict(op_handle handle, int value) {
    return tuning_set(handle, [value]() { return op::ocr::tuning::set_col_gap_no_dict(value); });
}

int OP_CALL OpSetDictPwd(op_handle handle, const wchar_t *password) {
    return tuning_set(handle, [&]() { return op::ocr::tuning::set_dict_pwd(wide_to_utf8(password)); });
}

int OP_CALL OpSetYoloEngine(op_handle handle, const wchar_t *path_of_engine, const wchar_t *dll_name,
                            const wchar_t *argv) {
    return call_int(handle, [&](op::Op &op) {
        return op.SetYoloEngine(safe_text(path_of_engine), safe_text(dll_name), safe_text(argv));
    });
}

const wchar_t *OP_CALL OpYoloDetect(op_handle handle, int x1, int y1, int x2, int y2, double conf, double iou) {
    return call_json_string(handle, kYoloJsonFailure, [&](op::Op &op, std::wstring &ret) {
        long status = 0;
        op.YoloDetect(x1, y1, x2, y2, conf, iou, ret, &status);
    });
}

const wchar_t *OP_CALL OpYoloDetectFromFile(op_handle handle, const wchar_t *file_name, double conf, double iou) {
    return call_json_string(handle, kYoloJsonFailure, [&](op::Op &op, std::wstring &ret) {
        long status = 0;
        op.YoloDetectFromFile(safe_text(file_name), conf, iou, ret, &status);
    });
}

int OP_CALL OpSetDict(op_handle handle, int idx, const wchar_t *file_name) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.SetDict(idx, safe_text(file_name), ret); });
}

int OP_CALL OpEnableShareDict(op_handle handle, const wchar_t *name) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.EnableShareDict(safe_text(name), ret); });
}

const wchar_t *OP_CALL OpGetDict(op_handle handle, int idx, int font_index) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.GetDict(idx, font_index, ret); });
}

int OP_CALL OpSetMemDict(op_handle handle, int idx, const void *data, int size) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.SetMemDict(idx, data, size, ret); });
}

int OP_CALL OpUseDict(op_handle handle, int idx) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.UseDict(idx, ret); });
}

int OP_CALL OpAddDict(op_handle handle, int idx, const wchar_t *dict_info) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.AddDict(idx, safe_text(dict_info), ret); });
}

int OP_CALL OpRemoveDict(op_handle handle, int idx, const wchar_t *dict_info) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.RemoveDict(idx, safe_text(dict_info), ret); });
}

int OP_CALL OpSaveDict(op_handle handle, int idx, const wchar_t *file_name) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.SaveDict(idx, safe_text(file_name), ret); });
}

int OP_CALL OpClearDict(op_handle handle, int idx) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.ClearDict(idx, ret); });
}

int OP_CALL OpGetDictCount(op_handle handle, int idx) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.GetDictCount(idx, ret); });
}

int OP_CALL OpGetNowDict(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.GetNowDict(ret); });
}

int OP_CALL OpSetBinaryPreprocess(op_handle handle, int mode, int isolated_threshold, int min_component_area,
                                  int bridge_gap) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.SetBinaryPreprocess(mode, isolated_threshold, min_component_area, bridge_gap, ret);
    });
}

int OP_CALL OpGetBinaryPreprocess(op_handle handle, int *mode, int *isolated_threshold, int *min_component_area,
                                  int *bridge_gap) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long local_mode = 0;
        long local_isolated_threshold = 0;
        long local_min_component_area = 0;
        long local_bridge_gap = 0;
        op.GetBinaryPreprocess(&local_mode, &local_isolated_threshold, &local_min_component_area, &local_bridge_gap,
                               ret);
        out_int(mode, local_mode);
        out_int(isolated_threshold, local_isolated_threshold);
        out_int(min_component_area, local_min_component_area);
        out_int(bridge_gap, local_bridge_gap);
    });
}

const wchar_t *OP_CALL OpFetchWord(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                   const wchar_t *word) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FetchWord(x1, y1, x2, y2, safe_text(color), safe_text(word), ret);
    });
}

const wchar_t *OP_CALL OpFetchWordEx(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                     double sim, const wchar_t *word) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FetchWordEx(x1, y1, x2, y2, safe_text(color), sim, safe_text(word), ret);
    });
}

const wchar_t *OP_CALL OpExtractWordRects(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                          double sim, int min_word_h) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.ExtractWordRects(x1, y1, x2, y2, safe_text(color), sim, min_word_h, ret);
    });
}

const wchar_t *OP_CALL OpExtractWordRectsEx(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                            double sim, int min_word_w, int min_word_h, int padding) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.ExtractWordRectsEx(x1, y1, x2, y2, safe_text(color), sim, min_word_w, min_word_h, padding, ret);
    });
}

const wchar_t *OP_CALL OpFetchWords(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                    double sim, const wchar_t *words, int min_word_h) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FetchWords(x1, y1, x2, y2, safe_text(color), sim, safe_text(words), min_word_h, ret);
    });
}

const wchar_t *OP_CALL OpFetchWordsEx(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                      double sim, const wchar_t *words, int min_word_w, int min_word_h, int padding) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FetchWordsEx(x1, y1, x2, y2, safe_text(color), sim, safe_text(words), min_word_w, min_word_h, padding, ret);
    });
}

const wchar_t *OP_CALL OpFetchWordsByRects(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                           double sim, const wchar_t *words, const wchar_t *rects) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FetchWordsByRects(x1, y1, x2, y2, safe_text(color), sim, safe_text(words), safe_text(rects), ret);
    });
}

const wchar_t *OP_CALL OpGetBinaryPreview(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                          double sim, int *ret) {
    return call_string(handle, [&](op::Op &op, std::wstring &out) {
        long point_count = 0;
        op.GetBinaryPreview(x1, y1, x2, y2, safe_text(color), sim, out, &point_count);
        out_int(ret, point_count);
    });
}

const wchar_t *OP_CALL OpGetWordPreview(op_handle handle, const wchar_t *dict_info, int *ret) {
    return call_string(handle, [&](op::Op &op, std::wstring &out) {
        long valid = 0;
        op.GetWordPreview(safe_text(dict_info), out, &valid);
        out_int(ret, valid);
    });
}

const wchar_t *OP_CALL OpCheckWordDict(op_handle handle, const wchar_t *dict_info, int *ret) {
    return call_string(handle, [&](op::Op &op, std::wstring &out) {
        long valid_count = 0;
        op.CheckWordDict(safe_text(dict_info), out, &valid_count);
        out_int(ret, valid_count);
    });
}

const wchar_t *OP_CALL OpNormalizeWordDict(op_handle handle, const wchar_t *dict_info, int *ret) {
    return call_string(handle, [&](op::Op &op, std::wstring &out) {
        long valid_count = 0;
        op.NormalizeWordDict(safe_text(dict_info), out, &valid_count);
        out_int(ret, valid_count);
    });
}

const wchar_t *OP_CALL OpRenameWordDict(op_handle handle, const wchar_t *dict_info, const wchar_t *words, int *ret) {
    return call_string(handle, [&](op::Op &op, std::wstring &out) {
        long renamed_count = 0;
        op.RenameWordDict(safe_text(dict_info), safe_text(words), out, &renamed_count);
        out_int(ret, renamed_count);
    });
}

const wchar_t *OP_CALL OpGetWordsNoDict(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.GetWordsNoDict(x1, y1, x2, y2, safe_text(color), ret);
    });
}

int OP_CALL OpGetWordResultCount(op_handle handle, const wchar_t *result) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.GetWordResultCount(safe_text(result), ret); });
}

int OP_CALL OpGetWordResultPos(op_handle handle, const wchar_t *result, int index, int *x, int *y) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long lx = 0, ly = 0;
        op.GetWordResultPos(safe_text(result), index, &lx, &ly, ret);
        out_int(x, lx);
        out_int(y, ly);
    });
}

const wchar_t *OP_CALL OpGetWordResultStr(op_handle handle, const wchar_t *result, int index) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.GetWordResultStr(safe_text(result), index, ret);
    });
}

const wchar_t *OP_CALL OpOcr(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color, double sim) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.Ocr(x1, y1, x2, y2, safe_text(color), sim, ret); });
}

const wchar_t *OP_CALL OpOcrEx(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color, double sim) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.OcrEx(x1, y1, x2, y2, safe_text(color), sim, ret); });
}

const wchar_t *OP_CALL OpOcrAutoColor(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                      double sim) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.OcrAutoColor(x1, y1, x2, y2, safe_text(color), sim, ret);
    });
}

const wchar_t *OP_CALL OpOcrAutoColorLine(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                          double sim) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.OcrAutoColorLine(x1, y1, x2, y2, safe_text(color), sim, ret);
    });
}

const wchar_t *OP_CALL OpOcrAutoColorEx(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                        double sim, int *find_count) {
    long ct = 0;
    const wchar_t *ret = call_string(handle, [&](op::Op &op, std::wstring &s) {
        ct = op.OcrAutoColorEx(x1, y1, x2, y2, safe_text(color), sim, s);
    });
    out_int(find_count, ct);
    return ret;
}

/* ---- P0 2026-11-20：结构化 OCR（逐字置信度 + 逐字坐标，JSON）----
 * JSON 数组，每行：
 *   {"text","conf","is_partial",["conf_partial",]"box":[x1,y1,x2,y2],
 *    "partial_chars","chars":[{"ch","conf","x1","x2"}]}
 * 坐标为原图像素坐标。conf（整行）与 chars[].conf（逐字）口径不同、不可互推。
 * partial_chars=true 表示该行经倾斜旋转，逐字 x 退化为整行框范围。 */
const wchar_t *OP_CALL OpOcrEx2(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                double sim) {
    return call_string(handle,
                       [&](op::Op &op, std::wstring &ret) { op.OcrEx2(x1, y1, x2, y2, safe_text(color), sim, ret); });
}

const wchar_t *OP_CALL OpOcrAutoColorEx2(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                         double sim, int *find_count) {
    long ct = 0;
    const wchar_t *ret = call_string(handle, [&](op::Op &op, std::wstring &s) {
        ct = op.OcrAutoColorEx2(x1, y1, x2, y2, safe_text(color), sim, s);
    });
    out_int(find_count, ct);
    return ret;
}

const wchar_t *OP_CALL OpOcrAutoColorFromFile(op_handle handle, const wchar_t *file_name, const wchar_t *color_format,
                                              double sim) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.OcrAutoColorFromFile(safe_text(file_name), safe_text(color_format), sim, ret);
    });
}

/* ---- 旧名废弃别名：一行转发到新名，保护已有脚本 ---- */

const wchar_t *OP_CALL OpAutoOcr(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color, double sim) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.AutoOcr(x1, y1, x2, y2, safe_text(color), sim, ret);
    });
}

// 免字库门面：color 为空 → 原图直识（同 OpAutoOcr 的归一语义）；非空 → 按颜色二值化。
// 空颜色此前直转 OcrAutoColor*，二值化产出全背景图，结果恒空（#ocr-empty-color）。
const wchar_t *OP_CALL OpAutoOcrLine(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                     double sim) {
    if (color == nullptr || color[0] == L'\0')
        return OpOcrAuto(handle, x1, y1, x2, y2, sim);
    return OpOcrAutoColorLine(handle, x1, y1, x2, y2, color, sim);
}

const wchar_t *OP_CALL OpAutoOcrEx(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color, double sim,
                                   int *find_count) {
    if (color == nullptr || color[0] == L'\0') {
        // 结构化原图直识：OpOcrEx 免字库分支输出 "x,y,text|..."（坐标格式与
        // OcrAutoColorEx 的 "x1,y1,x2,y2,conf,text" 不同，调用方注意区分）。
        const wchar_t *ret = OpOcrEx(handle, x1, y1, x2, y2, L"", sim);
        if (find_count) {
            int ct = 0;
            if (ret != nullptr && ret[0] != L'\0')
                for (const wchar_t *p = ret; *p; ++p)
                    if (*p == L'|')
                        ++ct;
            *find_count = ct;
        }
        return ret;
    }
    return OpOcrAutoColorEx(handle, x1, y1, x2, y2, color, sim, find_count);
}

const wchar_t *OP_CALL OpAutoOcrFromFile(op_handle handle, const wchar_t *file_name, const wchar_t *color_format,
                                        double sim) {
    if (color_format == nullptr || color_format[0] == L'\0')
        return OpOcrAutoFromFile(handle, file_name, sim);
    return OpOcrAutoColorFromFile(handle, file_name, color_format, sim);
}

int OP_CALL OpFindStr(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *strs, const wchar_t *color,
                      double sim, int *x, int *y) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long lx = 0, ly = 0;
        op.FindStr(x1, y1, x2, y2, safe_text(strs), safe_text(color), sim, &lx, &ly, ret);
        out_int(x, lx);
        out_int(y, ly);
    });
}

const wchar_t *OP_CALL OpFindStrEx(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *strs,
                                   const wchar_t *color, double sim) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FindStrEx(x1, y1, x2, y2, safe_text(strs), safe_text(color), sim, ret);
    });
}

/* ---- P1（2026-11-21）FindStr 增强 ----
 * 说明见 include/op_c_api.h 的同名声明。三个函数共用一套匹配内核
 * （libop/algorithm/StrMatch.h），行为必然一致。
 * 非法输入（JSON 解析失败 / 未知字段 / 未知 match / 互斥 flags）返回 nullptr，
 * 与"没找到"（返回合法 JSON 且 found=false）明确区分。 */
const wchar_t *OP_CALL OpFindStrBatch(op_handle handle, int x1, int y1, int x2, int y2,
                                       const wchar_t *json_targets, const wchar_t *color, double sim) {
    if (!handle)
        return nullptr;
    try {
        handle->string_result.clear();
        const long rc = handle->op.FindStrBatch(x1, y1, x2, y2, safe_text(json_targets), safe_text(color), sim,
                                                handle->string_result);
        if (rc < 0)
            return nullptr;
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpFindStrBatch: %s", e.what());
        return nullptr;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpFindStrBatch");
        return nullptr;
    }
}

const wchar_t *OP_CALL OpFindStrEx2(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *pattern,
                                    const wchar_t *color, double sim, int flags) {
    if (!handle)
        return nullptr;
    try {
        handle->string_result.clear();
        const long rc = handle->op.FindStrEx2(x1, y1, x2, y2, safe_text(pattern), safe_text(color), sim, flags,
                                              handle->string_result);
        if (rc < 0)
            return nullptr;
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpFindStrEx2: %s", e.what());
        return nullptr;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpFindStrEx2");
        return nullptr;
    }
}

// 【2026-12-09】FindStrWithFont 系：GDI 渲染字形找字。输出为 JSON（字段见 op_c_api.h）。
static std::wstring fsf_result_json(long rc, long x, long y, const std::wstring &xs, const std::wstring &font,
                                    long size, double sim) {
    std::wstring j;
    j.reserve(160 + xs.size());
    j += L"{\"found\":";
    j += (rc >= 0 ? L"true" : L"false");
    j += L",\"ret\":";
    j += std::to_wstring(rc);
    j += L",\"x\":";
    j += std::to_wstring(x);
    j += L",\"y\":";
    j += std::to_wstring(y);
    j += L",\"hits\":";
    long hits = 0;
    for (const wchar_t c : xs)
        if (c == L'|')
            ++hits;
    j += std::to_wstring(xs.empty() ? 0 : hits + 1);
    j += L",\"xs\":\"";
    j += xs;
    j += L"\",\"font\":\"";
    for (const wchar_t c : font) {
        if (c == L'"' || c == L'\\')
            j += L'\\';
        j += c;
    }
    j += L"\",\"size\":";
    j += std::to_wstring(size);
    j += L",\"sim\":";
    {
        wchar_t buf[32];
        swprintf_s(buf, L"%.3f", sim);
        j += buf;
    }
    j += L"}";
    return j;
}

const wchar_t *OP_CALL OpFindStrWithFont(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *text,
                                         const wchar_t *font_name, int size, const wchar_t *color, double sim) {
    return OpFindStrWithFontEx(handle, x1, y1, x2, y2, text, font_name, size, 400, 0, 1, color, sim);
}

const wchar_t *OP_CALL OpFindStrWithFontEx(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *text,
                                           const wchar_t *font_name, int size, int weight, int italic,
                                           int size_tolerance, const wchar_t *color, double sim) {
    return call_json_string(handle, kJsonFailure, [&](op::Op &o, std::wstring &ret) {
        long x = -1;
        long y = -1;
        long rc = -1;
        std::wstring xs;
        o.FindStrWithFontEx(x1, y1, x2, y2, safe_text(text), safe_text(font_name), size, weight, italic,
                            size_tolerance, safe_text(color), sim, &x, &y, &rc, xs);
        ret = fsf_result_json(rc, x, y, xs, safe_text(font_name), size, sim);
    });
}

const wchar_t *OP_CALL OpOcrLastProfile(op_handle handle) {
    return call_string(handle, [](op::Op &op, std::wstring &ret) { op.OcrLastProfile(ret); });
}

const wchar_t *OP_CALL OpOcrAuto(op_handle handle, int x1, int y1, int x2, int y2, double sim) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.OcrAuto(x1, y1, x2, y2, sim, ret); });
}

const wchar_t *OP_CALL OpOcrFromFile(op_handle handle, const wchar_t *file_name, const wchar_t *color_format,
                                     double sim) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.OcrFromFile(safe_text(file_name), safe_text(color_format), sim, ret);
    });
}

const wchar_t *OP_CALL OpOcrAutoFromFile(op_handle handle, const wchar_t *file_name, double sim) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.OcrAutoFromFile(safe_text(file_name), sim, ret); });
}

const wchar_t *OP_CALL OpFindLine(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                  double sim) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FindLine(x1, y1, x2, y2, safe_text(color), sim, ret);
    });
}

const wchar_t *OP_CALL OpFindLineEx(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                    double sim, int *point_count) {
    out_value(point_count, 0);
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        long count = 0;
        op.FindLineEx(x1, y1, x2, y2, safe_text(color), sim, ret, &count);
        out_value(point_count, static_cast<int>(count));
    });
}

// Memory

int OP_CALL OpWriteData(op_handle handle, intptr_t hwnd, const wchar_t *address, const wchar_t *data, int size) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.WriteData(static_cast<LONG_PTR>(hwnd), safe_text(address), safe_text(data), size, ret);
    });
}

const wchar_t *OP_CALL OpReadData(op_handle handle, intptr_t hwnd, const wchar_t *address, int size) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.ReadData(static_cast<LONG_PTR>(hwnd), safe_text(address), size, ret);
    });
}

int OP_CALL OpReadInt(op_handle handle, intptr_t hwnd, const wchar_t *address, int type, int64_t *value) {
    out_value(value, 0);
    if (!value)
        return 0;

    return call_memory(handle, hwnd, [&](ProcessMemory &mem, HWND target) {
        return mem.ReadInt(target, safe_text(address), type, value);
    });
}

int OP_CALL OpWriteInt(op_handle handle, intptr_t hwnd, const wchar_t *address, int type, int64_t value) {
    return call_memory(handle, hwnd, [&](ProcessMemory &mem, HWND target) {
        return mem.WriteInt(target, safe_text(address), type, value) != 0;
    });
}

int OP_CALL OpReadFloat(op_handle handle, intptr_t hwnd, const wchar_t *address, float *value) {
    out_value(value, 0.0f);
    if (!value)
        return 0;

    return call_memory(handle, hwnd, [&](ProcessMemory &mem, HWND target) {
        return mem.ReadFloat(target, safe_text(address), value);
    });
}

int OP_CALL OpWriteFloat(op_handle handle, intptr_t hwnd, const wchar_t *address, float value) {
    return call_memory(handle, hwnd, [&](ProcessMemory &mem, HWND target) {
        return mem.WriteFloat(target, safe_text(address), value) != 0;
    });
}

int OP_CALL OpReadDouble(op_handle handle, intptr_t hwnd, const wchar_t *address, double *value) {
    out_value(value, 0.0);
    if (!value)
        return 0;

    return call_memory(handle, hwnd, [&](ProcessMemory &mem, HWND target) {
        return mem.ReadDouble(target, safe_text(address), value);
    });
}

int OP_CALL OpWriteDouble(op_handle handle, intptr_t hwnd, const wchar_t *address, double value) {
    return call_memory(handle, hwnd, [&](ProcessMemory &mem, HWND target) {
        return mem.WriteDouble(target, safe_text(address), value) != 0;
    });
}

const wchar_t *OP_CALL OpReadString(op_handle handle, intptr_t hwnd, const wchar_t *address, int type, int len) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.ReadString(static_cast<LONG_PTR>(hwnd), safe_text(address), type, len, ret);
    });
}

int OP_CALL OpWriteString(op_handle handle, intptr_t hwnd, const wchar_t *address, int type, const wchar_t *value) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.WriteString(static_cast<LONG_PTR>(hwnd), safe_text(address), type, safe_text(value), ret);
    });
}

const wchar_t *OP_CALL OpFindData(op_handle handle, intptr_t hwnd, const wchar_t *addr_range, const wchar_t *string) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FindDataEx(static_cast<LONG_PTR>(hwnd), safe_text(addr_range), safe_text(string), 1, 0, ret);
    });
}

const wchar_t *OP_CALL OpFindDataEx(op_handle handle, intptr_t hwnd, const wchar_t *addr_range,
                                    const wchar_t *string, int step, int count) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FindDataEx(static_cast<LONG_PTR>(hwnd), safe_text(addr_range), safe_text(string), step, count, ret);
    });
}

const wchar_t *OP_CALL OpGetModuleBaseAddr(op_handle handle, intptr_t hwnd, const wchar_t *module) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.GetModuleBaseAddr(static_cast<LONG_PTR>(hwnd), safe_text(module), ret);
    });
}

long OP_CALL OpGetModuleSize(op_handle handle, intptr_t hwnd, const wchar_t *module) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.GetModuleSize(static_cast<LONG_PTR>(hwnd), safe_text(module), ret);
    });
}

const wchar_t *OP_CALL OpGetModuleInfoList(op_handle handle, intptr_t hwnd) {
    return call_json_string(handle, kJsonFailure, [&](op::Op &op, std::wstring &json) {
        op.GetModuleInfoList(static_cast<LONG_PTR>(hwnd), json);
    });
}

int OP_CALL OpVirtualProtectEx(op_handle handle, intptr_t hwnd, const wchar_t *address, long size, int new_protect,
                               int *old_protect) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long oldp = 0;
        op.VirtualProtectEx(static_cast<LONG_PTR>(hwnd), safe_text(address), size, new_protect, &oldp, ret);
        if (old_protect && ret && *ret == 1)
            *old_protect = static_cast<int>(oldp);
    });
}

const wchar_t *OP_CALL OpVirtualAllocEx(op_handle handle, intptr_t hwnd, const wchar_t *address, long size,
                                        int alloc_type, int protect) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.VirtualAllocEx(static_cast<LONG_PTR>(hwnd), safe_text(address), size, alloc_type, protect, ret);
    });
}

int OP_CALL OpSetMemHandleCacheEnabled(op_handle handle, int enable) {
    return call_ret(handle, [enable](op::Op &op, long *ret) { op.SetMemHandleCacheEnabled(enable, ret); });
}

int OP_CALL OpGetMemHandleCacheHits(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.GetMemHandleCacheHits(ret); });
}

int OP_CALL OpGetMemHandleCacheMisses(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.GetMemHandleCacheMisses(ret); });
}

// ================== 批次 E（2026-12-10）：内存类型化搜索 4 + 进程管理侧 5 ==================
// 这批接口直接落在 op::ProcessMemory 上（不是 op::Op 的方法）：op::Op 的声明在
// include/libop.h 里，那个头一改就得重跑 SWIG 4.4.1 重生成绑定，属批外事故。
// ProcessMemory 是 libop 内部类（memory/ProcessMemory.h 不参与 SWIG），加成员没有连带成本。

namespace {
// 返回字符串的内存类接口：与 call_memory 同口径（解析 hwnd + 异常兜底 + ProcessMemory 局部实例），
// 只是结果写进 handle->string_result 再交出指针（call_string 的签名只收 op::Op，套不上）。
template <typename Func>
const wchar_t *call_memory_string(op_handle handle, intptr_t hwnd, Func &&func) {
    if (!handle)
        return L"";
    try {
        ProcessMemory mem;
        const LONG_PTR target = resolve_memory_hwnd(handle, hwnd);
        handle->string_result =
            std::forward<Func>(func)(mem, reinterpret_cast<HWND>(target));
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception escaped to C boundary in call_memory_string: %s", e.what());
        handle->string_result.clear();
        return handle->string_result.c_str();
    } catch (...) {
        setlog("op_c_api: unknown exception escaped to C boundary in call_memory_string");
        handle->string_result.clear();
        return handle->string_result.c_str();
    }
}

// 释放类接口（返回 1/0）：与 call_memory 完全同义，这里只所以单独写一个是让
// 上面两个模板都在同一个匿名命名空间里声明，读代码时不必往回翻 6000 行。
template <typename Func>
int call_memory_int(op_handle handle, intptr_t hwnd, Func &&func) {
    return call_memory(handle, hwnd, [&](ProcessMemory &mem, HWND target) {
        return std::forward<Func>(func)(mem, target) != 0;
    });
}
} // namespace

extern "C" {

const wchar_t *OP_CALL OpFindInt(op_handle handle, intptr_t hwnd, const wchar_t *addr_range, int type, long long value,
                                 int step, int count) {
    return call_memory_string(handle, hwnd, [&](ProcessMemory &mem, HWND target) {
        return mem.FindInt(target, safe_text(addr_range), type, static_cast<int64_t>(value), step, count);
    });
}

const wchar_t *OP_CALL OpFindFloat(op_handle handle, intptr_t hwnd, const wchar_t *addr_range, double value, int step,
                                   int count) {
    return call_memory_string(handle, hwnd, [&](ProcessMemory &mem, HWND target) {
        return mem.FindFloat(target, safe_text(addr_range), static_cast<float>(value), step, count);
    });
}

const wchar_t *OP_CALL OpFindDouble(op_handle handle, intptr_t hwnd, const wchar_t *addr_range, double value, int step,
                                    int count) {
    return call_memory_string(handle, hwnd, [&](ProcessMemory &mem, HWND target) {
        return mem.FindDouble(target, safe_text(addr_range), value, step, count);
    });
}

const wchar_t *OP_CALL OpFindString(op_handle handle, intptr_t hwnd, const wchar_t *addr_range, const wchar_t *value,
                                    int type, int step, int count) {
    return call_memory_string(handle, hwnd, [&](ProcessMemory &mem, HWND target) {
        return mem.FindString(target, safe_text(addr_range), safe_text(value), type, step, count);
    });
}

const wchar_t *OP_CALL OpVirtualQueryEx(op_handle handle, intptr_t hwnd, const wchar_t *address) {
    return call_memory_string(handle, hwnd, [&](ProcessMemory &mem, HWND target) {
        return mem.QueryVirtualRegion(target, safe_text(address));
    });
}

int OP_CALL OpFreeProcessMemory(op_handle handle, intptr_t hwnd, const wchar_t *address, long size, int free_type) {
    return call_memory_int(handle, hwnd, [&](ProcessMemory &mem, HWND target) {
        return mem.FreeRemoteMemory(target, safe_text(address), static_cast<size_t>(size < 0 ? 0 : size), free_type);
    });
}

const wchar_t *OP_CALL OpGetRemoteApiAddress(op_handle handle, intptr_t hwnd, const wchar_t *module,
                                             const wchar_t *api) {
    return call_memory_string(handle, hwnd, [&](ProcessMemory &mem, HWND target) {
        return mem.RemoteModuleExportAddr(target, safe_text(module), _ws2string(safe_text(api)));
    });
}

const wchar_t *OP_CALL OpGetCommandLine(op_handle handle, intptr_t hwnd) {
    return call_memory_string(handle, hwnd, [](ProcessMemory &mem, HWND target) { return mem.QueryCommandLine(target); });
}

int OP_CALL OpOpenProcess(op_handle handle, intptr_t hwnd, int *pid) {
    out_int(pid, 0);
    if (!handle)
        return 0;
    try {
        ProcessMemory mem;
        const LONG_PTR target = resolve_memory_hwnd(handle, hwnd);
        long got_pid = 0;
        const long ok = mem.CanOpenProcessReadWrite(reinterpret_cast<HWND>(target), &got_pid);
        out_int(pid, got_pid);
        return static_cast<int>(ok);
    } catch (const std::exception &e) {
        setlog("op_c_api: exception escaped to C boundary in OpOpenProcess: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception escaped to C boundary in OpOpenProcess");
        return 0;
    }
}

} // extern "C"
// ================================ 批次 E 结束 ================================

const wchar_t *OP_CALL OpFindColorBlockExS(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                           double sim, int count, int height, int width, int mode) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FindColorBlockExS(x1, y1, x2, y2, safe_text(color), sim, count, height, width, mode, ret);
    });
}

const wchar_t *OP_CALL OpFindLineExS(op_handle handle, int x1, int y1, int x2, int y2, const wchar_t *color,
                                     double sim, int min_points, int *out_count) {
    out_value(out_count, 0);
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        long count = 0;
        op.FindLineExS(x1, y1, x2, y2, safe_text(color), sim, min_points, ret, &count);
        out_value(out_count, static_cast<int>(count));
    });
}

// ---- 文件模块（P1 新增 2026-10-15）----

int OP_CALL OpFileExists(op_handle handle, const wchar_t *file_name) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.FileExists(safe_text(file_name), ret); });
}

int OP_CALL OpCreateFolder(op_handle handle, const wchar_t *folder_name) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.CreateFolder(safe_text(folder_name), ret); });
}

int OP_CALL OpDeleteFolder(op_handle handle, const wchar_t *folder_name) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.DeleteFolder(safe_text(folder_name), ret); });
}

const wchar_t *OP_CALL OpGetFileList(op_handle handle, const wchar_t *folder, const wchar_t *wildcard) {
    return call_string(handle,
                       [&](op::Op &op, std::wstring &ret) { op.GetFileList(safe_text(folder), wildcard, ret); });
}

int OP_CALL OpCopyFile(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.CopyFile(safe_text(src_file), safe_text(dst_file), ret); });
}

int OP_CALL OpMoveFile(op_handle handle, const wchar_t *src_file, const wchar_t *dst_file) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.MoveFile(safe_text(src_file), safe_text(dst_file), ret); });
}

int OP_CALL OpDeleteFile(op_handle handle, const wchar_t *file_name) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.DeleteFile(safe_text(file_name), ret); });
}

intptr_t OP_CALL OpGetFileSize(op_handle handle, const wchar_t *file_name, int *out_ret) {
    out_int(out_ret, 0);
    if (!handle)
        return 0;
    try {
        int64_t size = 0;
        long ret = 0;
        handle->op.GetFileSize(safe_text(file_name), &size, &ret);
        out_int(out_ret, static_cast<int>(ret));
        return static_cast<intptr_t>(size);
    } catch (const std::exception &e) {
        setlog("op_c_api: exception escaped to C boundary in OpGetFileSize: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception escaped to C boundary in OpGetFileSize");
        return 0;
    }
}

const wchar_t *OP_CALL OpReadFileString(op_handle handle, const wchar_t *file_name) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.ReadFileString(safe_text(file_name), ret); });
}

int OP_CALL OpWriteStringToFile(op_handle handle, const wchar_t *file_name, const wchar_t *content) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.WriteStringToFile(safe_text(file_name), safe_text(content), ret);
    });
}

const wchar_t *OP_CALL OpGetFileName(op_handle handle, const wchar_t *file_path, int flag) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.GetFileName(safe_text(file_path), flag, ret); });
}

const wchar_t *OP_CALL OpToAbsolutePath(op_handle handle, const wchar_t *path) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.ToAbsolutePath(safe_text(path), ret); });
}

// ---- INI 读写（批 A 新增 2026-12-10）----

const wchar_t *OP_CALL OpReadIni(op_handle handle, const wchar_t *file_name, const wchar_t *section,
                                 const wchar_t *key, const wchar_t *def_value) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.ReadIni(safe_text(file_name), safe_text(section), safe_text(key), safe_text(def_value), ret);
    });
}

int OP_CALL OpWriteIni(op_handle handle, const wchar_t *file_name, const wchar_t *section, const wchar_t *key,
                       const wchar_t *value) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.WriteIni(safe_text(file_name), safe_text(section), safe_text(key), safe_text(value), ret);
    });
}

int OP_CALL OpDeleteIni(op_handle handle, const wchar_t *file_name, const wchar_t *section, const wchar_t *key) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.DeleteIni(safe_text(file_name), safe_text(section), safe_text(key), ret);
    });
}

int OP_CALL OpDeleteIniSection(op_handle handle, const wchar_t *file_name, const wchar_t *section) {
    return call_ret(
        handle, [&](op::Op &op, long *ret) { op.DeleteIniSection(safe_text(file_name), safe_text(section), ret); });
}

const wchar_t *OP_CALL OpEnumIniSection(op_handle handle, const wchar_t *file_name) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.EnumIniSection(safe_text(file_name), ret); });
}

const wchar_t *OP_CALL OpEnumIniKey(op_handle handle, const wchar_t *file_name, const wchar_t *section) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.EnumIniKey(safe_text(file_name), safe_text(section), ret);
    });
}

// ---- 组合键（P1 新增 2026-10-15）----

int OP_CALL OpKeyPressHotkey(op_handle handle, const wchar_t *combo) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.KeyPressHotkey(safe_text(combo), ret); });
}

// ---- 窗口 DPI 缩放（P1 新增 2026-10-15）----

const wchar_t *OP_CALL OpGetWindowScale(op_handle handle, intptr_t hwnd) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.GetWindowScale(hwnd, ret); });
}

// ---- 进程终止（P1 新增 2026-10-15）----

int OP_CALL OpTerminateProcess(op_handle handle, int pid) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.TerminateProcess(pid, ret); });
}

int OP_CALL OpTerminateProcessTree(op_handle handle, int pid) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.TerminateProcessTree(pid, ret); });
}

// ---- 二维码（P1 新增 2026-10-15）----

const wchar_t *OP_CALL OpDecodeQRCode(op_handle handle, int x1, int y1, int x2, int y2) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.DecodeQRCode(x1, y1, x2, y2, ret); });
}

const wchar_t *OP_CALL OpDecodeQRCodeFromFile(op_handle handle, const wchar_t *file_name) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.DecodeQRCodeFromFile(safe_text(file_name), ret); });
}

int OP_CALL OpCreateQRCode(op_handle handle, const wchar_t *text, const wchar_t *file_name, int size) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.CreateQRCode(safe_text(text), safe_text(file_name), size, ret);
    });
}

// ---- JSON 族（P3 第一批新增 2026-10-16）----

int OP_CALL OpJsonIsValid(op_handle handle, const wchar_t *json_text) {
    return call_int(handle, [&](op::Op &op) { return static_cast<int>(op.JsonIsValid(safe_text(json_text))); });
}

const wchar_t *OP_CALL OpJsonGetString(op_handle handle, const wchar_t *json_text, const wchar_t *path) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        long ok = 0;
        op.JsonGetString(safe_text(json_text), safe_text(path), ret, &ok);
        if (!ok)
            ret.clear();
    });
}

int OP_CALL OpJsonGetNumber(op_handle handle, const wchar_t *json_text, const wchar_t *path, double *value) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        double v = 0.0;
        op.JsonGetNumber(safe_text(json_text), safe_text(path), &v, ret);
        out_value(value, v);
    });
}

int OP_CALL OpJsonGetBool(op_handle handle, const wchar_t *json_text, const wchar_t *path, int *value) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long v = 0;
        op.JsonGetBool(safe_text(json_text), safe_text(path), &v, ret);
        out_int(value, v);
    });
}

int OP_CALL OpJsonGetSize(op_handle handle, const wchar_t *json_text, const wchar_t *path) {
    return call_int(handle, [&](op::Op &op) { return static_cast<int>(op.JsonGetSize(safe_text(json_text), safe_text(path))); });
}

const wchar_t *OP_CALL OpJsonGetKeys(op_handle handle, const wchar_t *json_text, const wchar_t *path) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        long ok = 0;
        op.JsonGetKeys(safe_text(json_text), safe_text(path), ret, &ok);
        if (!ok)
            ret.clear();
    });
}

const wchar_t *OP_CALL OpJsonSetString(op_handle handle, const wchar_t *json_text, const wchar_t *path,
                                       const wchar_t *value) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        long ok = 0;
        op.JsonSetString(safe_text(json_text), safe_text(path), safe_text(value), ret, &ok);
        if (!ok)
            ret.clear();
    });
}

const wchar_t *OP_CALL OpJsonSetNumber(op_handle handle, const wchar_t *json_text, const wchar_t *path,
                                       double value) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        long ok = 0;
        op.JsonSetNumber(safe_text(json_text), safe_text(path), value, ret, &ok);
        if (!ok)
            ret.clear();
    });
}

const wchar_t *OP_CALL OpJsonSetBool(op_handle handle, const wchar_t *json_text, const wchar_t *path,
                                     int value) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        long ok = 0;
        op.JsonSetBool(safe_text(json_text), safe_text(path), value, ret, &ok);
        if (!ok)
            ret.clear();
    });
}

const wchar_t *OP_CALL OpJsonAppend(op_handle handle, const wchar_t *json_text, const wchar_t *path,
                                    const wchar_t *raw_json) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        long ok = 0;
        op.JsonAppend(safe_text(json_text), safe_text(path), safe_text(raw_json), ret, &ok);
        if (!ok)
            ret.clear();
    });
}

const wchar_t *OP_CALL OpJsonDelete(op_handle handle, const wchar_t *json_text, const wchar_t *path) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        long ok = 0;
        op.JsonDelete(safe_text(json_text), safe_text(path), ret, &ok);
        if (!ok)
            ret.clear();
    });
}

// ---- HTTP 小族（P3 第二项新增 2026-10-16）----

const wchar_t *OP_CALL OpHttpGet(op_handle handle, const wchar_t *url, const wchar_t *headers_json,
                                 int timeout_ms) {
    // 语义：非 2xx 也返回响应体（错误 JSON 可见），由调用方用 Json 族判错；
    // 传输失败返回空串。因此这里不区分 ok。
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        long ok = 0;
        op.HttpGet(safe_text(url), safe_text(headers_json), timeout_ms, ret, &ok);
    });
}

const wchar_t *OP_CALL OpHttpPost(op_handle handle, const wchar_t *url, const wchar_t *body,
                                  const wchar_t *headers_json, int timeout_ms) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        long ok = 0;
        op.HttpPost(safe_text(url), safe_text(body), safe_text(headers_json), timeout_ms, ret, &ok);
    });
}

int OP_CALL OpHttpDownloadFile(op_handle handle, const wchar_t *url, const wchar_t *file_name, int timeout_ms) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.HttpDownloadFile(safe_text(url), safe_text(file_name), timeout_ms, ret);
    });
}

#undef OP_WIDEN_TEXT
#undef OP_WIDEN_TEXT2

/* ---- P4（2026-11-21）图像句柄注册表：内存直操作一期地基 ---- */

const wchar_t *OP_CALL OpLoadImageMem(op_handle handle, const void *data, int width, int height, int stride,
                                       const wchar_t *fmt) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.LoadImageMem(const_cast<void *>(data), width, height, stride, safe_text(fmt), ret);
    });
}

const wchar_t *OP_CALL OpLoadImageBmp(op_handle handle, const void *data, int size) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.LoadImageBmp(const_cast<void *>(data), size, ret);
    });
}

int OP_CALL OpFreeImage(op_handle handle, const wchar_t *image_handle) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.FreeImage(safe_text(image_handle), ret); });
}

int OP_CALL OpFreeAllImages(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.FreeAllImages(ret); });
}

int OP_CALL OpGetImageSize(op_handle handle, const wchar_t *image_handle, int *width, int *height, int *channels) {
    out_int(width, 0);
    out_int(height, 0);
    out_int(channels, 0);
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long w = 0, h = 0, c = 0;
        op.GetImageSize(safe_text(image_handle), &w, &h, &c, ret);
        out_int(width, w);
        out_int(height, h);
        out_int(channels, c);
    });
}

int OP_CALL OpGetImageData(op_handle handle, const wchar_t *image_handle, const wchar_t *fmt, void *buffer,
                           int buffer_size) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.GetImageData(safe_text(image_handle), safe_text(fmt), buffer, buffer_size, ret);
    });
}

const wchar_t *OP_CALL OpCropImage(op_handle handle, const wchar_t *image_handle, int x, int y, int width,
                                    int height) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.CropImage(safe_text(image_handle), x, y, width, height, ret);
    });
}

const wchar_t *OP_CALL OpFindStrMem(op_handle handle, const wchar_t *image_handle, const wchar_t *json_targets,
                                     double sim) {
    if (!handle)
        return nullptr;
    try {
        handle->string_result.clear();
        const long rc = handle->op.FindStrMem(safe_text(image_handle), safe_text(json_targets), sim,
                                              handle->string_result);
        if (rc < 0)
            return nullptr;
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpFindStrMem: %s", e.what());
        return nullptr;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpFindStrMem");
        return nullptr;
    }
}

int OP_CALL OpGetImageCount(op_handle handle) {
    return call_ret(handle, [](op::Op &op, long *ret) { op.GetImageCount(ret); });
}

/* ---- YOLO 增强（2026-11-21）：带过滤/截断的检测 ---- */
const wchar_t *OP_CALL OpYoloDetectEx2(op_handle handle, int x1, int y1, int x2, int y2, double conf, double iou,
                                        const wchar_t *json_options, int *find_count) {
    if (!handle) {
        out_int(find_count, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long found = 0;
        const long rc = handle->op.YoloDetectEx2(x1, y1, x2, y2, conf, iou, safe_text(json_options),
                                                  handle->string_result, &found);
        out_int(find_count, found);
        if (rc < 0)
            return nullptr; // 参数非法
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloDetectEx2: %s", e.what());
        out_int(find_count, 0);
        return nullptr;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpYoloDetectEx2");
        out_int(find_count, 0);
        return nullptr;
    }
}

extern "C" {
const wchar_t *OP_CALL OpYoloDetectFromFileEx2(op_handle handle, const wchar_t *file_name, double conf, double iou,
                                                const wchar_t *json_options, int *find_count) {
    if (!handle) {
        out_int(find_count, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long found = 0;
        const long rc = handle->op.YoloDetectFromFileEx2(safe_text(file_name), conf, iou, safe_text(json_options),
                                                          handle->string_result, &found);
        out_int(find_count, found);
        if (rc < 0)
            return nullptr; // 参数非法
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloDetectFromFileEx2: %s", e.what());
        out_int(find_count, 0);
        return nullptr;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpYoloDetectFromFileEx2");
        out_int(find_count, 0);
        return nullptr;
    }
}
}

/* ---- 音频音量（2026-11-21，WASAPI 会话级 + 系统级） ---- */

extern "C" {
const wchar_t *OP_CALL OpAudioQueryWindow(op_handle handle, long long hwnd) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.AudioQueryWindow(hwnd, ret); });
}

const wchar_t *OP_CALL OpAudioQueryPid(op_handle handle, int pid) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.AudioQueryPid(pid, ret); });
}

int OP_CALL OpAudioGetPidFromHwnd(op_handle handle, long long hwnd) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.AudioGetPidFromHwnd(hwnd, ret); });
}

int OP_CALL OpAudioSetSessionVolume(op_handle handle, int pid, double volume) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.AudioSetSessionVolume(pid, volume, ret); });
}

int OP_CALL OpAudioSetSessionMute(op_handle handle, int pid, int muted) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.AudioSetSessionMute(pid, muted, ret); });
}

const wchar_t *OP_CALL OpAudioGetSystemVolume(op_handle handle) {
    return call_string(handle, [](op::Op &op, std::wstring &ret) { op.AudioGetSystemVolume(ret); });
}

int OP_CALL OpAudioSetSystemVolume(op_handle handle, double volume) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.AudioSetSystemVolume(volume, ret); });
}

int OP_CALL OpAudioSetSystemMute(op_handle handle, int muted) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.AudioSetSystemMute(muted, ret); });
}
}

extern "C" {

/* ---- 内存直操作二期：识别入口的内存版（2026-11-21） ---- */

const wchar_t *OP_CALL OpOcrFromMemEx2(op_handle handle, const wchar_t *image_handle, int x1, int y1, int x2, int y2,
                                        const wchar_t *color, double sim) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.OcrFromMemEx2(safe_text(image_handle), x1, y1, x2, y2, safe_text(color), sim, ret);
    });
}

const wchar_t *OP_CALL OpOcrAutoColorFromMemEx2(op_handle handle, const wchar_t *image_handle, int x1, int y1, int x2,
                                                 int y2, const wchar_t *color, double sim, int *find_count) {
    long ct = 0;
    const wchar_t *ret = call_string(handle, [&](op::Op &op, std::wstring &s) {
        ct = op.OcrAutoColorFromMemEx2(safe_text(image_handle), x1, y1, x2, y2, safe_text(color), sim, s);
    });
    out_int(find_count, ct);
    return ret;
}

int OP_CALL OpFindPicFromMem(op_handle handle, const wchar_t *image_handle, int x1, int y1, int x2, int y2,
                             const wchar_t *files, const wchar_t *delta_color, double sim, int dir, int *x, int *y) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long lx = -1, ly = -1;
        op.FindPicFromMem(safe_text(image_handle), x1, y1, x2, y2, safe_text(files), safe_text(delta_color), sim, dir,
                          &lx, &ly, ret);
        out_int(x, lx);
        out_int(y, ly);
    });
}

const wchar_t *OP_CALL OpFindPicExFromMem(op_handle handle, const wchar_t *image_handle, int x1, int y1, int x2,
                                           int y2, const wchar_t *files, const wchar_t *delta_color, double sim,
                                           int dir) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FindPicExFromMem(safe_text(image_handle), x1, y1, x2, y2, safe_text(files), safe_text(delta_color), sim,
                            dir, ret);
    });
}

int OP_CALL OpFindColorFromMem(op_handle handle, const wchar_t *image_handle, int x1, int y1, int x2, int y2,
                               const wchar_t *color, double sim, int dir, int *x, int *y) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long lx = -1, ly = -1;
        op.FindColorFromMem(safe_text(image_handle), x1, y1, x2, y2, safe_text(color), sim, dir, &lx, &ly, ret);
        out_int(x, lx);
        out_int(y, ly);
    });
}

const wchar_t *OP_CALL OpFindColorExFromMem(op_handle handle, const wchar_t *image_handle, int x1, int y1, int x2,
                                             int y2, const wchar_t *color, double sim, int dir) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FindColorExFromMem(safe_text(image_handle), x1, y1, x2, y2, safe_text(color), sim, dir, ret);
    });
}

const wchar_t *OP_CALL OpGetColorFromMem(op_handle handle, const wchar_t *image_handle, int x, int y) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.GetColorFromMem(safe_text(image_handle), x, y, ret);
    });
}

int OP_CALL OpCmpColorFromMem(op_handle handle, const wchar_t *image_handle, int x, int y, const wchar_t *color,
                              double sim) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.CmpColorFromMem(safe_text(image_handle), x, y, safe_text(color), sim, ret);
    });
}

int OP_CALL OpGetColorNumFromMem(op_handle handle, const wchar_t *image_handle, int x1, int y1, int x2, int y2,
                                 const wchar_t *color, double sim) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.GetColorNumFromMem(safe_text(image_handle), x1, y1, x2, y2, safe_text(color), sim, ret);
    });
}

int OP_CALL OpFindMultiColorFromMem(op_handle handle, const wchar_t *image_handle, int x1, int y1, int x2, int y2,
                                    const wchar_t *first_color, const wchar_t *offset_color, double sim, int dir,
                                    int *x, int *y) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        long lx = -1, ly = -1;
        op.FindMultiColorFromMem(safe_text(image_handle), x1, y1, x2, y2, safe_text(first_color), safe_text(offset_color),
                                 sim, dir, &lx, &ly, ret);
        out_int(x, lx);
        out_int(y, ly);
    });
}

const wchar_t *OP_CALL OpFindMultiColorExFromMem(op_handle handle, const wchar_t *image_handle, int x1, int y1, int x2,
                                                  int y2, const wchar_t *first_color, const wchar_t *offset_color,
                                                  double sim, int dir) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FindMultiColorExFromMem(safe_text(image_handle), x1, y1, x2, y2, safe_text(first_color),
                                   safe_text(offset_color), sim, dir, ret);
    });
}

const wchar_t *OP_CALL OpFindColorBlockExFromMem(op_handle handle, const wchar_t *image_handle, int x1, int y1,
                                                  int x2, int y2, const wchar_t *color, double sim, int count,
                                                  int height, int width) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) {
        op.FindColorBlockExFromMem(safe_text(image_handle), x1, y1, x2, y2, safe_text(color), sim, count, height, width,
                                   ret);
    });
}

const wchar_t *OP_CALL OpYoloDetectFromMem(op_handle handle, const wchar_t *image_handle, int x1, int y1, int x2,
                                            int y2, double conf, double iou, int *find_count) {
    long ct = 0;
    const wchar_t *ret = call_string(handle, [&](op::Op &op, std::wstring &s) {
        op.YoloDetectFromMem(safe_text(image_handle), x1, y1, x2, y2, conf, iou, s, &ct);
    });
    out_int(find_count, ct);
    return ret;
}

const wchar_t *OP_CALL OpYoloDetectFromMemEx2(op_handle handle, const wchar_t *image_handle, int x1, int y1, int x2,
                                               int y2, double conf, double iou, const wchar_t *json_options,
                                               int *find_count) {
    if (!handle) {
        out_int(find_count, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long found = 0;
        const long rc = handle->op.YoloDetectFromMemEx2(safe_text(image_handle), x1, y1, x2, y2, conf, iou,
                                                         safe_text(json_options), handle->string_result, &found);
        out_int(find_count, found);
        if (rc < 0)
            return nullptr; // 参数非法
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloDetectFromMemEx2: %s", e.what());
        out_int(find_count, 0);
        return nullptr;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpYoloDetectFromMemEx2");
        out_int(find_count, 0);
        return nullptr;
    }
}

// ---- YOLO 任务维度（批 C 2026-11-22）----
// rc<0 时返回 nullptr（与 Ex2 一致：参数非法/任务不支持），并由 find_count 置 0。
const wchar_t *OP_CALL OpYoloClassify(op_handle handle, int x1, int y1, int x2, int y2, int top_k, int *find_count) {
    if (!handle) {
        out_int(find_count, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long found = 0;
        const long rc = handle->op.YoloClassify(x1, y1, x2, y2, top_k, handle->string_result, &found);
        out_int(find_count, found);
        if (rc < 0)
            return nullptr;
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloClassify: %s", e.what());
        out_int(find_count, 0);
        return nullptr;
    } catch (...) {
        out_int(find_count, 0);
        return nullptr;
    }
}

const wchar_t *OP_CALL OpYoloClassifyFromFile(op_handle handle, const wchar_t *file_name, int top_k, int *find_count) {
    if (!handle) {
        out_int(find_count, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long found = 0;
        const long rc = handle->op.YoloClassifyFromFile(safe_text(file_name), top_k, handle->string_result, &found);
        out_int(find_count, found);
        if (rc < 0)
            return nullptr;
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloClassifyFromFile: %s", e.what());
        out_int(find_count, 0);
        return nullptr;
    } catch (...) {
        out_int(find_count, 0);
        return nullptr;
    }
}

const wchar_t *OP_CALL OpYoloSegment(op_handle handle, int x1, int y1, int x2, int y2, double conf, double iou,
                                    int *find_count) {
    if (!handle) {
        out_int(find_count, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long found = 0;
        const long rc = handle->op.YoloSegment(x1, y1, x2, y2, conf, iou, handle->string_result, &found);
        out_int(find_count, found);
        if (rc < 0)
            return nullptr;
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloSegment: %s", e.what());
        out_int(find_count, 0);
        return nullptr;
    } catch (...) {
        out_int(find_count, 0);
        return nullptr;
    }
}

const wchar_t *OP_CALL OpYoloSegmentFromFile(op_handle handle, const wchar_t *file_name, double conf, double iou,
                                             int *find_count) {
    if (!handle) {
        out_int(find_count, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long found = 0;
        const long rc = handle->op.YoloSegmentFromFile(safe_text(file_name), conf, iou, handle->string_result, &found);
        out_int(find_count, found);
        if (rc < 0)
            return nullptr;
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloSegmentFromFile: %s", e.what());
        out_int(find_count, 0);
        return nullptr;
    } catch (...) {
        out_int(find_count, 0);
        return nullptr;
    }
}

const wchar_t *OP_CALL OpYoloPose(op_handle handle, int x1, int y1, int x2, int y2, double conf, double iou,
                                  int *find_count) {
    if (!handle) {
        out_int(find_count, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long found = 0;
        const long rc = handle->op.YoloPose(x1, y1, x2, y2, conf, iou, handle->string_result, &found);
        out_int(find_count, found);
        if (rc < 0)
            return nullptr;
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloPose: %s", e.what());
        out_int(find_count, 0);
        return nullptr;
    } catch (...) {
        out_int(find_count, 0);
        return nullptr;
    }
}

const wchar_t *OP_CALL OpYoloPoseFromFile(op_handle handle, const wchar_t *file_name, double conf, double iou,
                                          int *find_count) {
    if (!handle) {
        out_int(find_count, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long found = 0;
        const long rc = handle->op.YoloPoseFromFile(safe_text(file_name), conf, iou, handle->string_result, &found);
        out_int(find_count, found);
        if (rc < 0)
            return nullptr;
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloPoseFromFile: %s", e.what());
        out_int(find_count, 0);
        return nullptr;
    } catch (...) {
        out_int(find_count, 0);
        return nullptr;
    }
}

const wchar_t *OP_CALL OpYoloObb(op_handle handle, int x1, int y1, int x2, int y2, double conf, double iou,
                                 int *find_count) {
    if (!handle) {
        out_int(find_count, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long found = 0;
        const long rc = handle->op.YoloObb(x1, y1, x2, y2, conf, iou, handle->string_result, &found);
        out_int(find_count, found);
        if (rc < 0)
            return nullptr;
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloObb: %s", e.what());
        out_int(find_count, 0);
        return nullptr;
    } catch (...) {
        out_int(find_count, 0);
        return nullptr;
    }
}

const wchar_t *OP_CALL OpYoloObbFromFile(op_handle handle, const wchar_t *file_name, double conf, double iou,
                                         int *find_count) {
    if (!handle) {
        out_int(find_count, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long found = 0;
        const long rc = handle->op.YoloObbFromFile(safe_text(file_name), conf, iou, handle->string_result, &found);
        out_int(find_count, found);
        if (rc < 0)
            return nullptr;
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloObbFromFile: %s", e.what());
        out_int(find_count, 0);
        return nullptr;
    } catch (...) {
        out_int(find_count, 0);
        return nullptr;
    }
}

const wchar_t *OP_CALL OpYoloGetModelInfo(op_handle handle) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.YoloGetModelInfo(ret); });
}

// ---- YOLO 任务族 Ex2 过滤变体（2026-11-26，对称 OpYoloDetectEx2）----
// 实现约束：下面的导出函数必须留在本 extern "C" 块内——移出去会变成 C++ 修饰名导出，
// x64 下 Python/易语言 GetProcAddress 按裸名找不到（2026-11-21 踩过的坑）。

const wchar_t *OP_CALL OpYoloClassifyEx2(op_handle handle, int x1, int y1, int x2, int y2, int top_k,
                                         const wchar_t *json_options, int *find_count) {
    if (!handle) {
        out_int(find_count, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long found = 0;
        const long rc =
            handle->op.YoloClassifyEx2(x1, y1, x2, y2, top_k, safe_text(json_options), handle->string_result, &found);
        out_int(find_count, found);
        if (rc < 0)
            return nullptr; // 参数非法：显式失败，与"没结果 0"区分
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloClassifyEx2: %s", e.what());
        out_int(find_count, 0);
        return nullptr;
    } catch (...) {
        out_int(find_count, 0);
        return nullptr;
    }
}

const wchar_t *OP_CALL OpYoloClassifyFromFileEx2(op_handle handle, const wchar_t *file_name, int top_k,
                                                 const wchar_t *json_options, int *find_count) {
    if (!handle) {
        out_int(find_count, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long found = 0;
        const long rc = handle->op.YoloClassifyFromFileEx2(safe_text(file_name), top_k, safe_text(json_options),
                                                           handle->string_result, &found);
        out_int(find_count, found);
        if (rc < 0)
            return nullptr;
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloClassifyFromFileEx2: %s", e.what());
        out_int(find_count, 0);
        return nullptr;
    } catch (...) {
        out_int(find_count, 0);
        return nullptr;
    }
}

const wchar_t *OP_CALL OpYoloSegmentEx2(op_handle handle, int x1, int y1, int x2, int y2, double conf, double iou,
                                        const wchar_t *json_options, int *find_count) {
    if (!handle) {
        out_int(find_count, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long found = 0;
        const long rc = handle->op.YoloSegmentEx2(x1, y1, x2, y2, conf, iou, safe_text(json_options),
                                                  handle->string_result, &found);
        out_int(find_count, found);
        if (rc < 0)
            return nullptr;
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloSegmentEx2: %s", e.what());
        out_int(find_count, 0);
        return nullptr;
    } catch (...) {
        out_int(find_count, 0);
        return nullptr;
    }
}

const wchar_t *OP_CALL OpYoloSegmentFromFileEx2(op_handle handle, const wchar_t *file_name, double conf, double iou,
                                                const wchar_t *json_options, int *find_count) {
    if (!handle) {
        out_int(find_count, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long found = 0;
        const long rc = handle->op.YoloSegmentFromFileEx2(safe_text(file_name), conf, iou, safe_text(json_options),
                                                          handle->string_result, &found);
        out_int(find_count, found);
        if (rc < 0)
            return nullptr;
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloSegmentFromFileEx2: %s", e.what());
        out_int(find_count, 0);
        return nullptr;
    } catch (...) {
        out_int(find_count, 0);
        return nullptr;
    }
}

const wchar_t *OP_CALL OpYoloPoseEx2(op_handle handle, int x1, int y1, int x2, int y2, double conf, double iou,
                                     const wchar_t *json_options, int *find_count) {
    if (!handle) {
        out_int(find_count, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long found = 0;
        const long rc = handle->op.YoloPoseEx2(x1, y1, x2, y2, conf, iou, safe_text(json_options),
                                               handle->string_result, &found);
        out_int(find_count, found);
        if (rc < 0)
            return nullptr;
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloPoseEx2: %s", e.what());
        out_int(find_count, 0);
        return nullptr;
    } catch (...) {
        out_int(find_count, 0);
        return nullptr;
    }
}

const wchar_t *OP_CALL OpYoloPoseFromFileEx2(op_handle handle, const wchar_t *file_name, double conf, double iou,
                                             const wchar_t *json_options, int *find_count) {
    if (!handle) {
        out_int(find_count, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long found = 0;
        const long rc = handle->op.YoloPoseFromFileEx2(safe_text(file_name), conf, iou, safe_text(json_options),
                                                       handle->string_result, &found);
        out_int(find_count, found);
        if (rc < 0)
            return nullptr;
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloPoseFromFileEx2: %s", e.what());
        out_int(find_count, 0);
        return nullptr;
    } catch (...) {
        out_int(find_count, 0);
        return nullptr;
    }
}

const wchar_t *OP_CALL OpYoloObbEx2(op_handle handle, int x1, int y1, int x2, int y2, double conf, double iou,
                                    const wchar_t *json_options, int *find_count) {
    if (!handle) {
        out_int(find_count, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long found = 0;
        const long rc = handle->op.YoloObbEx2(x1, y1, x2, y2, conf, iou, safe_text(json_options),
                                              handle->string_result, &found);
        out_int(find_count, found);
        if (rc < 0)
            return nullptr;
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloObbEx2: %s", e.what());
        out_int(find_count, 0);
        return nullptr;
    } catch (...) {
        out_int(find_count, 0);
        return nullptr;
    }
}

const wchar_t *OP_CALL OpYoloObbFromFileEx2(op_handle handle, const wchar_t *file_name, double conf, double iou,
                                            const wchar_t *json_options, int *find_count) {
    if (!handle) {
        out_int(find_count, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long found = 0;
        const long rc = handle->op.YoloObbFromFileEx2(safe_text(file_name), conf, iou, safe_text(json_options),
                                                      handle->string_result, &found);
        out_int(find_count, found);
        if (rc < 0)
            return nullptr;
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloObbFromFileEx2: %s", e.what());
        out_int(find_count, 0);
        return nullptr;
    } catch (...) {
        out_int(find_count, 0);
        return nullptr;
    }
}

// ---- YOLO 模型平台（2026-11-23）----
const wchar_t *OP_CALL OpYoloLoadModel(op_handle handle, const wchar_t *name, const wchar_t *path, const wchar_t *argv,
                                       int *ret) {
    if (!handle) {
        out_int(ret, 0);
        return L"{\"ok\":0,\"error\":\"invalid_handle\"}";
    }
    CallScope scope(handle);
    try {
        handle->string_result.clear();
        long ok = 0;
        handle->op.YoloLoadModel(safe_text(name), safe_text(path), safe_text(argv), handle->string_result, &ok);
        out_int(ret, ok);
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpYoloLoadModel: %s", e.what());
        out_int(ret, 0);
        return L"{\"ok\":0,\"error\":\"exception\"}";
    } catch (...) {
        out_int(ret, 0);
        return L"{\"ok\":0,\"error\":\"exception\"}";
    }
}

int OP_CALL OpYoloUseModel(op_handle handle, const wchar_t *name) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.YoloUseModel(safe_text(name), ret); });
}

int OP_CALL OpYoloReleaseModel(op_handle handle, const wchar_t *name) {
    return call_ret(handle, [&](op::Op &op, long *ret) { op.YoloReleaseModel(safe_text(name), ret); });
}

const wchar_t *OP_CALL OpYoloListModels(op_handle handle) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.YoloListModels(ret); });
}

const wchar_t *OP_CALL OpYoloListDevices(op_handle handle) {
    return call_string(handle, [&](op::Op &op, std::wstring &ret) { op.YoloListDevices(ret); });
}

int OP_CALL OpYoloEncryptModel(op_handle handle, const wchar_t *src_path, const wchar_t *dst_path,
                               const wchar_t *password) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.YoloEncryptModel(safe_text(src_path), safe_text(dst_path), safe_text(password), ret);
    });
}

int OP_CALL OpYoloDecryptModel(op_handle handle, const wchar_t *src_path, const wchar_t *dst_path,
                               const wchar_t *password) {
    return call_ret(handle, [&](op::Op &op, long *ret) {
        op.YoloDecryptModel(safe_text(src_path), safe_text(dst_path), safe_text(password), ret);
    });
}

// ---- 汇编模块（批 D 2026-11-22）----
const wchar_t *OP_CALL OpAsmCall(op_handle handle, intptr_t hwnd, const wchar_t *code_hex, int timeout_ms, int *ret) {
    if (!handle) {
        out_int(ret, 0);
        return nullptr;
    }
    try {
        handle->string_result.clear();
        long ok = 0;
        handle->op.AsmCall(static_cast<LONG_PTR>(hwnd), safe_text(code_hex), timeout_ms, handle->string_result, &ok);
        out_int(ret, ok);
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpAsmCall: %s", e.what());
        out_int(ret, 0);
        return nullptr;
    } catch (...) {
        out_int(ret, 0);
        return nullptr;
    }
}

const wchar_t *OP_CALL OpAssemble(op_handle handle, const wchar_t *asm_text, int arch, int *ret) {
    return call_string(handle, [&](op::Op &op, std::wstring &out) {
        long ok = 0;
        const long rc = op.Assemble(safe_text(asm_text), arch, out, &ok);
        out_int(ret, rc > 0 ? ok : 0);
    });
}

const wchar_t *OP_CALL OpDisassemble(op_handle handle, const wchar_t *bytes_hex, const wchar_t *address, int count,
                                     int arch, int *ret) {
    return call_string(handle, [&](op::Op &op, std::wstring &out) {
        long ok = 0;
        const long rc = op.Disassemble(safe_text(bytes_hex), safe_text(address), count, arch, out, &ok);
        out_int(ret, rc > 0 ? ok : 0);
    });
}

// ---- 时间轴层（批 E 2026-11-22）----
//
// 监听回调是 C 侧的 `void (*)(const op_input_event_view*, void*)`，而 op::Op 收的是
// 自己的同名 typedef；两者**布局相同**（都是同一个 struct 的指针 + void*），
// 直接 reinterpret_cast 即可，不需要再做一层胶水（多一层就多一处可能写错签名的地方）。
extern "C" {
int OP_CALL OpInputSyncEnable(op_handle handle, int enable, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.InputSyncEnable(enable, r);
        out_int(ret, *r);
    });
}

int OP_CALL OpSetInputMonitor(op_handle handle, op_input_monitor_callback callback, void *user, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.SetInputMonitor(reinterpret_cast<op::Op::InputMonitorCallback>(callback), user, r);
        out_int(ret, *r);
    });
}

const wchar_t *OP_CALL OpInputRecord(op_handle handle, int action, const wchar_t *path, int *ret) {
    if (!handle) {
        out_int(ret, 0);
        return L"";
    }
    CallScope scope(handle);
    try {
        handle->string_result.clear();
        long written = 0;
        handle->op.InputRecord(action, safe_text(path), handle->string_result, &written);
        out_int(ret, written);
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpInputRecord: %s", e.what());
        out_int(ret, 0);
        return L"";
    } catch (...) {
        setlog("op_c_api: unknown exception in OpInputRecord");
        out_int(ret, 0);
        return L"";
    }
}

const wchar_t *OP_CALL OpInputRecordGetPath(op_handle handle) {
    return call_string(handle, [&](op::Op &op, std::wstring &path) { op.InputRecordGetPath(path); });
}

const wchar_t *OP_CALL OpInputPlayback(op_handle handle, int action, const wchar_t *path, double speed, int loop,
                                       int *ret) {
    if (!handle) {
        out_int(ret, 0);
        return nullptr;
    }
    CallScope scope(handle);
    try {
        handle->string_result.clear();
        long rc = 0;
        // op::Op::InputPlayback 自己返回 long（LOAD=条数 / START=1|0），
        // 这里同时把这个值放进 *ret，保证 C 侧不用解析 JSON 也能判断成败。
        const long self = handle->op.InputPlayback(action, safe_text(path), speed, loop, handle->string_result, &rc);
        out_int(ret, action == 0 ? self : (rc != 0 ? self : 0));
        return handle->string_result.c_str();
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpInputPlayback: %s", e.what());
        out_int(ret, 0);
        return nullptr;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpInputPlayback");
        out_int(ret, 0);
        return nullptr;
    }
}

int OP_CALL OpInputSyncLink(op_handle handle, int master, int slave, int enable, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.InputSyncLink(master, slave, enable, r);
        out_int(ret, *r);
    });
}

const wchar_t *OP_CALL OpInputSyncStatus(op_handle handle) {
    return call_string(handle, [&](op::Op &op, std::wstring &json) { op.InputSyncStatus(json); });
}

const void *OP_CALL OpInputBusIdentity(op_handle handle) {
    (void)handle;
    return op::input::InputEventBus::instance().identity();
}
}

/* ============================ 系统信息（批次 C 2026-12-10）============================ */

extern "C" {

int OP_CALL OpIs64Bit(op_handle handle, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.Is64Bit(r);
        out_int(ret, *r);
    });
}

int OP_CALL OpGetOsType(op_handle handle, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.GetOsType(r);
        out_int(ret, *r);
    });
}

int OP_CALL OpGetOsBuildNumber(op_handle handle, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.GetOsBuildNumber(r);
        out_int(ret, *r);
    });
}

double OP_CALL OpGetCpuUsage(op_handle handle, int *ret) {
    out_int(ret, 0);
    if (!handle)
        return -1.0;

    CallScope scope(handle);
    try {
        double usage = 0.0;
        long r = 0;
        handle->op.GetCpuUsage(&usage, &r);
        out_int(ret, r);
        return usage;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception escaped to C boundary in OpGetCpuUsage: %s", e.what());
        return -1.0;
    } catch (...) {
        setlog("op_c_api: unknown exception escaped to C boundary in OpGetCpuUsage");
        return -1.0;
    }
}

int OP_CALL OpGetMemoryUsage(op_handle handle, int *total_mb, int *avail_mb, int *used_percent, int *ret) {
    out_int(ret, 0);
    out_int(total_mb, -1);
    out_int(avail_mb, -1);
    out_int(used_percent, -1);
    return call_ret(handle, [&](op::Op &op, long *r) {
        long total = -1, avail = -1, percent = -1;
        op.GetMemoryUsage(&total, &avail, &percent, r);
        out_int(total_mb, total);
        out_int(avail_mb, avail);
        out_int(used_percent, percent);
        out_int(ret, *r);
    });
}

int OP_CALL OpGetCpuType(op_handle handle, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.GetCpuType(r);
        out_int(ret, *r);
    });
}

const wchar_t *OP_CALL OpGetCpuBrand(op_handle handle) {
    return call_string(handle, [&](op::Op &op, std::wstring &s) { op.GetCpuBrand(s); });
}

int OP_CALL OpGetCpuCount(op_handle handle, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.GetCpuCount(r);
        out_int(ret, *r);
    });
}

const wchar_t *OP_CALL OpGetDiskModel(op_handle handle) {
    return call_string(handle, [&](op::Op &op, std::wstring &s) { op.GetDiskModel(s); });
}

const wchar_t *OP_CALL OpGetDiskReversion(op_handle handle) {
    return call_string(handle, [&](op::Op &op, std::wstring &s) { op.GetDiskReversion(s); });
}

const wchar_t *OP_CALL OpGetDiskSerial(op_handle handle) {
    return call_string(handle, [&](op::Op &op, std::wstring &s) { op.GetDiskSerial(s); });
}

const wchar_t *OP_CALL OpGetDir(op_handle handle, int type) {
    return call_string(handle, [&](op::Op &op, std::wstring &s) { op.GetDir(type, s); });
}

const wchar_t *OP_CALL OpGetLocale(op_handle handle) {
    return call_string(handle, [&](op::Op &op, std::wstring &s) { op.GetLocale(s); });
}

int OP_CALL OpSetLocale(op_handle handle, const wchar_t *locale, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.SetLocale(locale ? locale : L"", r);
        out_int(ret, *r);
    });
}

const wchar_t *OP_CALL OpGetNetTime(op_handle handle) {
    return call_string(handle, [&](op::Op &op, std::wstring &s) { op.GetNetTime(s); });
}

const wchar_t *OP_CALL OpGetNetTimeByTimeServer(op_handle handle, const wchar_t *time_server) {
    return call_string(handle, [&](op::Op &op, std::wstring &s) { op.GetNetTimeByTimeServer(time_server, s); });
}

int OP_CALL OpDisablePowerSave(op_handle handle, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.DisablePowerSave(r);
        out_int(ret, *r);
    });
}

int OP_CALL OpDisableScreenSave(op_handle handle, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.DisableScreenSave(r);
        out_int(ret, *r);
    });
}

int OP_CALL OpDisableCloseDisplayAndSleep(op_handle handle, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.DisableCloseDisplayAndSleep(r);
        out_int(ret, *r);
    });
}

int OP_CALL OpEnablePowerSave(op_handle handle, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.EnablePowerSave(r);
        out_int(ret, *r);
    });
}

int OP_CALL OpCheckFontSmooth(op_handle handle, int *ret) {
    out_int(ret, -1);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.CheckFontSmooth(r);
        out_int(ret, *r);
    });
}

int OP_CALL OpSetFontSmooth(op_handle handle, int enable, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.SetFontSmooth(enable, r);
        out_int(ret, *r);
    });
}
int OP_CALL OpCheckFontSmoothType(op_handle handle, int *ret) {
    out_int(ret, -1);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.CheckFontSmoothType(r);
        out_int(ret, *r);
    });
}

int OP_CALL OpIsSurrpotVt(op_handle handle, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.IsSurrpotVt(r);
        out_int(ret, *r);
    });
}

int OP_CALL OpSetUAC(op_handle handle, int enable, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.SetUAC(enable, r);
        out_int(ret, *r);
    });
}

int OP_CALL OpExitOs(op_handle handle, int type, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.ExitOs(type, r);
        out_int(ret, *r);
    });
}

int OP_CALL OpGetDmCount(op_handle handle, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.GetDmCount(r);
        out_int(ret, *r);
    });
}

int OP_CALL OpSetExitThread(op_handle handle, int enable, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.SetExitThread(enable, r);
        out_int(ret, *r);
    });
}

int OP_CALL OpReleaseRef(op_handle handle, int *ret) {
    out_int(ret, 0);
    return call_ret(handle, [&](op::Op &op, long *r) {
        op.ReleaseRef(r);
        out_int(ret, *r);
    });
}

/* ============================ 图像句柄池（批次 D 2026-12-10）============================ */
// 把 OpenCV 系从「文件进出」升级为「句柄进出」的地基：句柄是进程级 int64 不透明值，
// 从 1 起单调递增且永不复用（Release 后的陈旧句柄必然查找失败，不会指向新图）。
//
// 实现约束（同上方 YOLO Ex2 段）：本段必须留在 extern "C" 块内 —— 移出去会变成 C++ 修饰名，
// x64 下 Python/易语言按裸名 GetProcAddress 找不到（2026-11-21 踩过的坑）。
//
// 生命周期契约：
// - OpCvGetData 返回池内 cv::Mat 的首地址，**OpCvRelease 之后立即失效**，调用方必须先拷贝；
// - 句柄不随 op_handle（OpCreate/OpDestroy）销毁，进程退出前应逐个 OpCvRelease，
//   否则最多占满 4096 个句柄上限（此后 OpCvImread/FromBuffer/Clone 一律返回 0）。

// 句柄与 op_handle（指针宽度）互转：进程级句柄池的 int64 值以裸指针形态跨 C 边界传递。
// static：不给 DLL 加符号，避免和本文件其他 static 助手撞名。
static int64_t cv_handle_of(op_handle img) {
    return static_cast<int64_t>(reinterpret_cast<intptr_t>(img));
}

static op_handle cv_handle_wrap(int64_t h) {
    return reinterpret_cast<op_handle>(static_cast<intptr_t>(h));
}

op_handle OP_CALL OpCvImread(op_handle handle, const wchar_t *path, int flags) {
    if (!handle || !path)
        return nullptr;
    CallScope scope(handle);
    try {
        cv::Mat mat;
        if (!opcv::imreadToMat(std::wstring(safe_text(path)), flags, mat) || mat.empty())
            return nullptr;
        const int64_t h = opcv::OpCvHandlePool::instance().insert(std::move(mat));
        return h > 0 ? cv_handle_wrap(h) : nullptr;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvImread: %s", e.what());
        return nullptr;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvImread");
        return nullptr;
    }
}

op_handle OP_CALL OpCvFromBuffer(op_handle handle, const void *data, int width, int height, int channels, int dtype) {
    if (!handle)
        return nullptr;
    CallScope scope(handle);
    try {
        cv::Mat mat = opcv::matFromBuffer(data, width, height, channels, dtype);
        if (mat.empty())
            return nullptr;
        const int64_t h = opcv::OpCvHandlePool::instance().insert(std::move(mat));
        return h > 0 ? cv_handle_wrap(h) : nullptr;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvFromBuffer: %s", e.what());
        return nullptr;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvFromBuffer");
        return nullptr;
    }
}

op_handle OP_CALL OpCvClone(op_handle handle, op_handle src) {
    if (!handle)
        return nullptr;
    CallScope scope(handle);
    try {
        // 池里 get() 出来的是浅拷贝，这里再深拷贝一次：两条句柄必须互不影响
        // （调用方可能拿 Clone 的结果做破坏性处理，不能穿透回源图）。
        const cv::Mat source = opcv::OpCvHandlePool::instance().get(cv_handle_of(src));
        if (source.empty())
            return nullptr;
        const int64_t h = opcv::OpCvHandlePool::instance().insert(source.clone());
        return h > 0 ? cv_handle_wrap(h) : nullptr;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvClone: %s", e.what());
        return nullptr;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvClone");
        return nullptr;
    }
}

int OP_CALL OpCvGetInfo(op_handle handle, op_handle img, int *width, int *height, int *channels, int *dtype, int *ret) {
    out_int(width, 0);
    out_int(height, 0);
    out_int(channels, 0);
    out_int(dtype, 0);
    out_int(ret, 0);
    if (!handle)
        return 0;
    CallScope scope(handle);
    try {
        const cv::Mat mat = opcv::OpCvHandlePool::instance().get(cv_handle_of(img));
        if (mat.empty())
            return 0; // 陈旧/非法句柄：显式失败，与「尺寸为 0」区分
        const int depth_code = opcv::opDtypeFromDepth(mat.depth());
        if (depth_code < 0)
            return 0;
        out_int(width, mat.cols);
        out_int(height, mat.rows);
        out_int(channels, mat.channels());
        out_int(dtype, depth_code);
        out_int(ret, 1);
        return 1;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvGetInfo: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvGetInfo");
        return 0;
    }
}

void *OP_CALL OpCvGetData(op_handle handle, op_handle img) {
    if (!handle)
        return nullptr;
    CallScope scope(handle);
    try {
        // 契约：返回的裸指针在 OpCvRelease 之前有效；本函数不持有引用，调用方必须自己在
        // Release 前把数据拷走（多线程场景请先 OpCvGetInfo 拿到尺寸再 memcpy）。
        return opcv::OpCvHandlePool::instance().get_data(cv_handle_of(img));
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvGetData: %s", e.what());
        return nullptr;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvGetData");
        return nullptr;
    }
}

int OP_CALL OpCvRelease(op_handle handle, op_handle img) {
    if (!handle)
        return 0;
    CallScope scope(handle);
    try {
        return opcv::OpCvHandlePool::instance().release(cv_handle_of(img)) ? 1 : 0;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvRelease: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvRelease");
        return 0;
    }
}

/* ---------------------- 图像句柄池运算（批次 D-2b 2026-12-10）---------------------- */
// 12 个句柄进出接口：输入句柄 + 输出句柄，不再落盘中转。
//
// 三条统一契约（本段所有函数共同遵守）：
// 1) 输入句柄先经 OpCvHandlePool::get() 取 cv::Mat 浅拷贝，空即失败返回 0 并写日志；
//    get() 的引用计数保证「调用期间即便并发 Release 也不会 UAF」。
// 2) 输出句柄 out 是调用方已存在的占位句柄：**只在全部运算成功后**才 replace()。
//    因此任何失败路径上 out 的内容都一字不动 —— 调用方的图不会被写坏（这是 D-2b 的硬要求）。
// 3) 所有结果都靠局部 cv::Mat 承接、再在末尾一次性写回：中途抛异常时 out 也不会被改。
//
// 命名规则：既有文件级同名导出（OpCvToGray/OpCvThreshold/OpCvResize）的句柄版一律 Ex 后缀。

static cv::Mat cv_mat_of(op_handle img) {
    return opcv::OpCvHandlePool::instance().get(cv_handle_of(img));
}

// 把结果写回输出句柄；out 无效（0 / 已 Release）返回 false。
static bool cv_store_out(op_handle out, cv::Mat &&result) {
    if (!out || result.empty())
        return false;
    return opcv::OpCvHandlePool::instance().replace(cv_handle_of(out), std::move(result));
}

int OP_CALL OpCvImwrite(op_handle handle, op_handle img, const wchar_t *path, int *ret) {
    out_int(ret, 0);
    if (!handle || !path)
        return 0;
    CallScope scope(handle);
    try {
        const cv::Mat mat = cv_mat_of(img);
        if (mat.empty()) {
            setlog("op_c_api: OpCvImwrite: invalid image handle");
            return 0;
        }
        if (!opcv::imwriteFromMat(std::wstring(safe_text(path)), mat)) {
            setlog("op_c_api: OpCvImwrite: failed to encode/write file");
            return 0;
        }
        out_int(ret, 1);
        return 1;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvImwrite: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvImwrite");
        return 0;
    }
}

op_handle OP_CALL OpCvImdecode(op_handle handle, const void *data, int len, int flags) {
    if (!handle || data == nullptr || len <= 0)
        return nullptr;
    CallScope scope(handle);
    try {
        cv::Mat mat = opcv::imdecodeToMat(data, len, flags);
        if (mat.empty()) {
            setlog("op_c_api: OpCvImdecode: decode failed");
            return nullptr;
        }
        const int64_t h = opcv::OpCvHandlePool::instance().insert(std::move(mat));
        return h > 0 ? cv_handle_wrap(h) : nullptr;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvImdecode: %s", e.what());
        return nullptr;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvImdecode");
        return nullptr;
    }
}

int OP_CALL OpCvToGrayEx(op_handle handle, op_handle img, op_handle out, int *ret) {
    out_int(ret, 0);
    if (!handle)
        return 0;
    CallScope scope(handle);
    try {
        const cv::Mat src = cv_mat_of(img);
        if (src.empty()) {
            setlog("op_c_api: OpCvToGrayEx: invalid image handle");
            return 0;
        }
        // 32S 有歧义（OpenCV 的 COLOR_*2GRAY 对 CV_32S 无定义），显式拒绝而不是猜。
        if (src.depth() == CV_32S) {
            setlog("op_c_api: OpCvToGrayEx: CV_32S input not supported");
            return 0;
        }
        cv::Mat result;
        if (src.channels() == 1) {
            result = src.clone(); // 已是单通道：等价恒等变换，仍给独立副本
        } else {
            cv::cvtColor(src, result, cv::COLOR_BGR2GRAY);
        }
        if (!cv_store_out(out, std::move(result))) {
            setlog("op_c_api: OpCvToGrayEx: invalid output handle");
            return 0;
        }
        out_int(ret, 1);
        return 1;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvToGrayEx: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvToGrayEx");
        return 0;
    }
}

int OP_CALL OpCvThresholdEx(op_handle handle, op_handle img, op_handle out, double threshold, double max_value,
                            int type, int *ret) {
    out_int(ret, 0);
    if (!handle)
        return 0;
    CallScope scope(handle);
    try {
        const cv::Mat src = cv_mat_of(img);
        if (src.empty()) {
            setlog("op_c_api: OpCvThresholdEx: invalid image handle");
            return 0;
        }
        if (src.channels() != 1) {
            setlog("op_c_api: OpCvThresholdEx: single-channel image required, got %d channels", src.channels());
            return 0;
        }
        cv::Mat result;
        cv::threshold(src, result, threshold, max_value, type);
        if (!cv_store_out(out, std::move(result))) {
            setlog("op_c_api: OpCvThresholdEx: invalid output handle");
            return 0;
        }
        out_int(ret, 1);
        return 1;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvThresholdEx: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvThresholdEx");
        return 0;
    }
}

int OP_CALL OpCvCvtColorEx(op_handle handle, op_handle img, op_handle out, int code, int *ret) {
    out_int(ret, 0);
    if (!handle)
        return 0;
    CallScope scope(handle);
    try {
        const cv::Mat src = cv_mat_of(img);
        if (src.empty()) {
            setlog("op_c_api: OpCvCvtColorEx: invalid image handle");
            return 0;
        }
        cv::Mat result;
        cv::cvtColor(src, result, code);
        if (!cv_store_out(out, std::move(result))) {
            setlog("op_c_api: OpCvCvtColorEx: invalid output handle");
            return 0;
        }
        out_int(ret, 1);
        return 1;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvCvtColorEx: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvCvtColorEx");
        return 0;
    }
}

int OP_CALL OpCvResizeEx(op_handle handle, op_handle img, op_handle out, int width, int height, int interpolation,
                         int *ret) {
    out_int(ret, 0);
    if (!handle)
        return 0;
    CallScope scope(handle);
    try {
        const cv::Mat src = cv_mat_of(img);
        if (src.empty()) {
            setlog("op_c_api: OpCvResizeEx: invalid image handle");
            return 0;
        }
        if (width <= 0 || height <= 0) {
            setlog("op_c_api: OpCvResizeEx: invalid target size %dx%d", width, height);
            return 0;
        }
        const int method = (interpolation < 0) ? cv::INTER_LINEAR : interpolation;
        cv::Mat result;
        cv::resize(src, result, cv::Size(width, height), 0.0, 0.0, method);
        if (!cv_store_out(out, std::move(result))) {
            setlog("op_c_api: OpCvResizeEx: invalid output handle");
            return 0;
        }
        out_int(ret, 1);
        return 1;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvResizeEx: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvResizeEx");
        return 0;
    }
}

int OP_CALL OpCvSplit(op_handle handle, op_handle img, op_handle ch1, op_handle ch2, op_handle ch3, op_handle ch4,
                      int *channels, int *ret) {
    out_int(channels, 0);
    out_int(ret, 0);
    if (!handle)
        return 0;
    CallScope scope(handle);
    try {
        const cv::Mat src = cv_mat_of(img);
        if (src.empty()) {
            setlog("op_c_api: OpCvSplit: invalid image handle");
            return 0;
        }
        const int count = src.channels();
        if (count < 1 || count > 4) {
            setlog("op_c_api: OpCvSplit: unsupported channel count %d", count);
            return 0;
        }
        // 先拆到局部，再统一写回：中途失败不会留下「拆了一半」的句柄。
        std::vector<cv::Mat> parts;
        cv::split(src, parts);
        if (static_cast<int>(parts.size()) != count)
            return 0;

        op_handle targets[4] = {ch1, ch2, ch3, ch4};
        for (int i = 0; i < count; ++i) {
            if (!targets[i])
                continue; // 调用方不关心这一路
            if (!cv_store_out(targets[i], std::move(parts[i]))) {
                setlog("op_c_api: OpCvSplit: invalid output handle for channel %d", i + 1);
                return 0;
            }
        }
        // 输入没有的通道：该路输出句柄**不碰**。若调用方传了多余句柄，它保持原样（仍是
        // 一个有效句柄），channels 回传实际通道数让调用方自己判断哪几路有效。
        // 不在这里 release 调用方的句柄 —— 那会毁掉调用方持有的其他图像。
        out_int(channels, count);
        out_int(ret, 1);
        return 1;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvSplit: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvSplit");
        return 0;
    }
}

int OP_CALL OpCvMerge(op_handle handle, op_handle img1, op_handle img2, op_handle img3, op_handle img4,
                      op_handle out, int *ret) {
    out_int(ret, 0);
    if (!handle)
        return 0;
    CallScope scope(handle);
    try {
        const op_handle sources[4] = {img1, img2, img3, img4};
        std::vector<cv::Mat> parts;
        bool seen_gap = false; // 已经遇到过 0；此时再出现非 0 就是“中间空”，按契约必须失败
        for (int i = 0; i < 4; ++i) {
            if (!sources[i]) {
                seen_gap = true;
                continue;
            }
            if (seen_gap) {
                // 通道必须连续（img1..imgN）：ch1 + 0 + ch3 这种静默少合并一路的写法是陷阱，
                // 调用方会以为拿到 3 通道，实际只有 2 通道 —— 宁可明确失败。
                setlog("op_c_api: OpCvMerge: channels must be contiguous, source %d is set after a gap", i + 1);
                return 0;
            }
            const cv::Mat part = cv_mat_of(sources[i]);
            if (part.empty()) {
                setlog("op_c_api: OpCvMerge: invalid image handle for channel %d", i + 1);
                return 0;
            }
            if (part.channels() != 1) {
                setlog("op_c_api: OpCvMerge: channel %d must be single-channel, got %d", i + 1, part.channels());
                return 0;
            }
            if (!parts.empty() && (part.size() != parts.front().size() || part.depth() != parts.front().depth())) {
                setlog("op_c_api: OpCvMerge: channel %d size/depth mismatch", i + 1);
                return 0;
            }
            parts.push_back(part);
        }
        if (parts.empty()) {
            setlog("op_c_api: OpCvMerge: no input channel");
            return 0;
        }
        cv::Mat result;
        if (parts.size() == 1) {
            result = parts.front().clone();
        } else {
            cv::merge(parts, result);
        }
        if (!cv_store_out(out, std::move(result))) {
            setlog("op_c_api: OpCvMerge: invalid output handle");
            return 0;
        }
        out_int(ret, 1);
        return 1;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvMerge: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvMerge");
        return 0;
    }
}

int OP_CALL OpCvAdaptiveThreshold(op_handle handle, op_handle img, op_handle out, double max_value, int method,
                                  int type, int block_size, double c, int *ret) {
    out_int(ret, 0);
    if (!handle)
        return 0;
    CallScope scope(handle);
    try {
        const cv::Mat src = cv_mat_of(img);
        if (src.empty()) {
            setlog("op_c_api: OpCvAdaptiveThreshold: invalid image handle");
            return 0;
        }
        if (src.channels() != 1) {
            setlog("op_c_api: OpCvAdaptiveThreshold: single-channel image required, got %d channels",
                   src.channels());
            return 0;
        }
        if (src.depth() != CV_8U) {
            setlog("op_c_api: OpCvAdaptiveThreshold: 8U image required");
            return 0;
        }
        // adaptiveThreshold 对 blockSize 有硬性要求（奇数且 >1），提前判掉比吃 OpenCV 的
        // CV_Assert 更可控（后者在 Release 下是未定义行为级别的 abort）。
        if (block_size < 3 || (block_size % 2) == 0) {
            setlog("op_c_api: OpCvAdaptiveThreshold: block_size must be odd and >= 3, got %d", block_size);
            return 0;
        }
        if (method != cv::ADAPTIVE_THRESH_MEAN_C && method != cv::ADAPTIVE_THRESH_GAUSSIAN_C) {
            setlog("op_c_api: OpCvAdaptiveThreshold: invalid method %d", method);
            return 0;
        }
        if (type != cv::THRESH_BINARY && type != cv::THRESH_BINARY_INV) {
            setlog("op_c_api: OpCvAdaptiveThreshold: type must be THRESH_BINARY(0) or THRESH_BINARY_INV(1), got %d",
                   type);
            return 0;
        }
        cv::Mat result;
        cv::adaptiveThreshold(src, result, max_value, method, type, block_size, c);
        if (!cv_store_out(out, std::move(result))) {
            setlog("op_c_api: OpCvAdaptiveThreshold: invalid output handle");
            return 0;
        }
        out_int(ret, 1);
        return 1;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvAdaptiveThreshold: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvAdaptiveThreshold");
        return 0;
    }
}

int OP_CALL OpCvBitwise(op_handle handle, op_handle a, op_handle b, op_handle out, int op, int *ret) {
    out_int(ret, 0);
    if (!handle)
        return 0;
    CallScope scope(handle);
    try {
        const cv::Mat left = cv_mat_of(a);
        if (left.empty()) {
            setlog("op_c_api: OpCvBitwise: invalid image handle a");
            return 0;
        }
        if (op < 0 || op > 3) {
            setlog("op_c_api: OpCvBitwise: invalid op %d (0=AND 1=OR 2=XOR 3=NOT)", op);
            return 0;
        }
        cv::Mat result;
        if (op == 3) {
            if (b)
                setlog("op_c_api: OpCvBitwise: NOT ignores b");
            cv::bitwise_not(left, result);
        } else {
            const cv::Mat right = cv_mat_of(b);
            if (right.empty()) {
                setlog("op_c_api: OpCvBitwise: invalid image handle b");
                return 0;
            }
            if (right.size() != left.size() || right.type() != left.type()) {
                setlog("op_c_api: OpCvBitwise: a and b must share size and type");
                return 0;
            }
            switch (op) {
            case 0:
                cv::bitwise_and(left, right, result);
                break;
            case 1:
                cv::bitwise_or(left, right, result);
                break;
            default:
                cv::bitwise_xor(left, right, result);
                break;
            }
        }
        if (!cv_store_out(out, std::move(result))) {
            setlog("op_c_api: OpCvBitwise: invalid output handle");
            return 0;
        }
        out_int(ret, 1);
        return 1;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvBitwise: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvBitwise");
        return 0;
    }
}

int OP_CALL OpCvDistanceTransform(op_handle handle, op_handle img, op_handle out, int distance_type, int mask_size,
                                  int *ret) {
    out_int(ret, 0);
    if (!handle)
        return 0;
    CallScope scope(handle);
    try {
        const cv::Mat src = cv_mat_of(img);
        if (src.empty()) {
            setlog("op_c_api: OpCvDistanceTransform: invalid image handle");
            return 0;
        }
        if (src.channels() != 1 || src.depth() != CV_8U) {
            setlog("op_c_api: OpCvDistanceTransform: single-channel 8U image required");
            return 0;
        }
        if (distance_type != cv::DIST_L1 && distance_type != cv::DIST_L2 && distance_type != cv::DIST_C) {
            setlog("op_c_api: OpCvDistanceTransform: invalid distance_type %d", distance_type);
            return 0;
        }
        if (mask_size != 0 && mask_size != 3 && mask_size != 5) {
            setlog("op_c_api: OpCvDistanceTransform: mask_size must be 3, 5 or 0, got %d", mask_size);
            return 0;
        }
        if (mask_size == 0 && distance_type != cv::DIST_L2) {
            setlog("op_c_api: OpCvDistanceTransform: DIST_MASK_PRECISE(0) requires DIST_L2");
            return 0;
        }
        cv::Mat result;
        cv::distanceTransform(src, result, distance_type, mask_size);
        if (!cv_store_out(out, std::move(result))) {
            setlog("op_c_api: OpCvDistanceTransform: invalid output handle");
            return 0;
        }
        out_int(ret, 1);
        return 1;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvDistanceTransform: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvDistanceTransform");
        return 0;
    }
}

int OP_CALL OpCvFloodFill(op_handle handle, op_handle img, int seed_x, int seed_y, int new_val_rgb, int lo_diff,
                          int up_diff, int *ret) {
    out_int(ret, 0);
    if (!handle)
        return 0;
    CallScope scope(handle);
    try {
        // 就地修改，所以必须拿池内真值（get() 是浅拷贝但共享同一份像素 buffer）；
        // 仍先做全部前置校验，任何一条不过都不碰像素。
        cv::Mat mat = cv_mat_of(img);
        if (mat.empty()) {
            setlog("op_c_api: OpCvFloodFill: invalid image handle");
            return 0;
        }
        if (mat.depth() != CV_8U) {
            setlog("op_c_api: OpCvFloodFill: 8U image required");
            return 0;
        }
        if (mat.channels() != 1 && mat.channels() != 3) {
            setlog("op_c_api: OpCvFloodFill: 1 or 3 channel image required, got %d", mat.channels());
            return 0;
        }
        if (seed_x < 0 || seed_y < 0 || seed_x >= mat.cols || seed_y >= mat.rows) {
            setlog("op_c_api: OpCvFloodFill: seed (%d,%d) out of range %dx%d", seed_x, seed_y, mat.cols, mat.rows);
            return 0;
        }
        if (lo_diff < 0 || up_diff < 0) {
            setlog("op_c_api: OpCvFloodFill: lo/up diff must be non-negative");
            return 0;
        }
        const cv::Scalar new_val = opcv::scalarFromRgbHex(new_val_rgb, mat.channels());
        const cv::Scalar lo(lo_diff, lo_diff, lo_diff, lo_diff);
        const cv::Scalar up(up_diff, up_diff, up_diff, up_diff);
        // flags=4 表示 4 连通；loDiff/upDiff 走固定范围模式，与原图逐通道比较。
        cv::floodFill(mat, cv::Point(seed_x, seed_y), new_val, nullptr, lo, up, 4);
        out_int(ret, 1);
        return 1;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvFloodFill: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvFloodFill");
        return 0;
    }
}

int OP_CALL OpCvMinMaxLoc(op_handle handle, op_handle img, double *min_val, double *max_val, int *min_x, int *min_y,
                          int *max_x, int *max_y, int *ret) {
    out_int(ret, 0);
    if (!handle)
        return 0;
    CallScope scope(handle);
    try {
        const cv::Mat mat = cv_mat_of(img);
        if (mat.empty()) {
            setlog("op_c_api: OpCvMinMaxLoc: invalid image handle");
            return 0;
        }
        if (mat.channels() != 1) {
            // 多通道的「最小值」没有唯一含义（分量间不可比），拒绝而不是挑一个口径糊过去。
            setlog("op_c_api: OpCvMinMaxLoc: single-channel image required, got %d channels", mat.channels());
            return 0;
        }
        double lo = 0.0, hi = 0.0;
        cv::Point lo_pt, hi_pt;
        cv::minMaxLoc(mat, &lo, &hi, &lo_pt, &hi_pt);
        if (min_val)
            *min_val = lo;
        if (max_val)
            *max_val = hi;
        if (min_x)
            *min_x = lo_pt.x;
        if (min_y)
            *min_y = lo_pt.y;
        if (max_x)
            *max_x = hi_pt.x;
        if (max_y)
            *max_y = hi_pt.y;
        out_int(ret, 1);
        return 1;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvMinMaxLoc: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvMinMaxLoc");
        return 0;
    }
}

int OP_CALL OpCvDraw(op_handle handle, op_handle img, const wchar_t *spec, int color_rgb, int thickness, int *ret) {
    out_int(ret, 0);
    if (!handle || !spec)
        return 0;
    CallScope scope(handle);
    try {
        // 非 const：applyDrawSpec 就地绘制；get() 返回的是共享同一份像素 buffer 的浅拷贝，
        // 所以改的就是池里那张图。spec 解析失败时 applyDrawSpec 保证一个像素都不动。
        cv::Mat mat = cv_mat_of(img);
        if (mat.empty()) {
            setlog("op_c_api: OpCvDraw: invalid image handle");
            return 0;
        }
        if (!opcv::applyDrawSpec(mat, std::wstring(safe_text(spec)), color_rgb, thickness)) {
            setlog("op_c_api: OpCvDraw: draw spec rejected (parse error or unsupported image type)");
            return 0;
        }
        out_int(ret, 1);
        return 1;
    } catch (const std::exception &e) {
        setlog("op_c_api: exception in OpCvDraw: %s", e.what());
        return 0;
    } catch (...) {
        setlog("op_c_api: unknown exception in OpCvDraw");
        return 0;
    }
}
}
}

