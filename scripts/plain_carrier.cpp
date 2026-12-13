// plain_carrier.cpp —— 最"素"的窗口载体：只依赖 user32 / gdi32 / kernel32。
//
// 为什么还需要一个载体：dx_carrier 更真实（真交换链 + 四象限纯色），但它**静态导入**
// d3d9.dll / d3d11.dll / dinput8.dll —— "目标进程尚未加载这些库"这个前提在它身上永远
// 不成立，于是 op 的**按需模块加载**（ApiResolver 的 on-demand 分支）无从验证：
// 拿它当靶子只会看到用例被 SKIP（前提不成立），或者更糟——看着 PASS 却什么也没证明。
// 本载体启动后模块表里只有系统基础库，是那条路径唯一的干净靶子。
//
// 用法：plain_carrier.exe [--backend <忽略>] [--seconds N] [--report FILE] [--w N] [--h N]
//                      [--marker TOKEN] [--memmark]
// 回报文件与 dx_carrier 同格式（hwnd= / pid= / size= / READY），测试侧 CarrierProcess
// 的解析逻辑可直接复用（--backend 由它统一拼装，本载体无图形后端，接受但忽略）。
//
// --marker TOKEN：只是把 TOKEN 原样写进回报文件的 marker= 行。配合测试侧把同一个 TOKEN
//   放进命令行，就能证明"远程读到的命令行确实是**这一次**启动的那个进程"，而不是随便
//   某个 pid 的残留 —— 这是 PEB / NtQueryInformationProcess 路径唯一的强判据。
//
// --memmark：分配一张 64KB 的"已知布局"靶页，并把其基址写进回报文件的 mem= 行。
//   跨进程搜索类 API（FindData / FindInt / FindFloat / FindDouble / FindString /
//   VirtualQueryEx / FreeProcessMemory）此前只能在 hwnd=0（本进程）闭环验证，远程
//   分支的 OpenProcess + 分块读没有任何受控靶子。靶页布局是**对外契约**：
//   tests/memory_remote_test.cpp 里独立硬编码同一组偏移与值，两侧不共用头文件 ——
//   任何一侧写错，用例必红（共用宏会让"同一份错误"两边一起错，测不出东西）。
//
//   偏移    类型      内容
//   0x000   16B       "OPCARRIER-MEM-v1"（无结尾 0 之外的填充）
//   0x100   int32     0x11223344            -> 小端字节 44 33 22 11
//   0x104   int32     -123456789            -> 小端字节 EB 32 A4 F8
//   0x108   int64     0x0123456789ABCDEF
//   0x110   double    3.141592653589793
//   0x118   float     2.5f                  -> 00 00 20 40
//   0x11C   float     -0.5f                 -> 00 00 00 BF
//   0x120   wchar[]   L"OP远程靶子ABC"（含结尾 0；其后 0x140 起填 0x7E 干扰）
//   0x200   char[]    "OPANSI-TARGET-XYZ"（含结尾 0）
//   0x300   8B        {11 22 33 44 55 66 77 88}（特征码搜索；与 0x100 构成字节序对照）
//   0xFF00  char[]    "TAILMARK-<pid>-<tick>"（唯一，证明末块也被读到）
//   其余全 0xCC（任何整型/浮点特征值都不会撞上）

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

static HWND g_hwnd = nullptr;
static int g_w = 400;
static int g_h = 300;
static bool g_running = true;

// 自有导出：给跨进程 PE 导出解析提供一个**只存在于目标进程**的靶子。
//
// 为什么不能用 kernel32 之类系统 DLL：Windows 对 KnownDLLs 采用**跨进程共享基址**。
// 2026-12-13 实测：本进程（python/op_test）与 plain_carrier 的 kernel32!GetProcAddress
// 同为 0x7FFCB75EA310 —— 于是"远程地址 != 本地地址"这条判据**根本没有区分力**，
// 用它写断言等于自证。exe 自有导出的地址两进程必然不同，而且 op_test 进程里根本
// 没加载 plain_carrier.exe ⇒ 忽略 hwnd、退回本进程的实现会返回空串，一眼可辨。
extern "C" __declspec(dllexport) int __stdcall OpCarrierMarkerExport(void) {
    return 0x4F50; // 'O''P'，非 0 即可（导出地址本身才是被测对象）
}

// 靶页大小：与测试侧硬编码一致（64KB，远小于扫描器 16MB 分块 ⇒ 单块内完成）
static const int kMemMarkBytes = 64 * 1024;

static void *BuildMemMark() {
    unsigned char *p = static_cast<unsigned char *>(
        ::VirtualAlloc(nullptr, static_cast<SIZE_T>(kMemMarkBytes), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!p) {
        printf("[plain] memmark VirtualAlloc FAILED err=%lu\n", GetLastError());
        fflush(stdout);
        return nullptr;
    }
    ::memset(p, 0xCC, static_cast<size_t>(kMemMarkBytes));

    ::memcpy(p + 0x000, "OPCARRIER-MEM-v1", 16);

    const int32_t i32_a = static_cast<int32_t>(0x11223344);
    const int32_t i32_b = -123456789;
    const int64_t i64_a = static_cast<int64_t>(0x0123456789ABCDEFll);
    const double dbl = 3.141592653589793;
    const float f_one = 2.5f;
    const float f_two = -0.5f;
    ::memcpy(p + 0x100, &i32_a, sizeof(i32_a));
    ::memcpy(p + 0x104, &i32_b, sizeof(i32_b));
    ::memcpy(p + 0x108, &i64_a, sizeof(i64_a));
    ::memcpy(p + 0x110, &dbl, sizeof(dbl));
    ::memcpy(p + 0x118, &f_one, sizeof(f_one));
    ::memcpy(p + 0x11C, &f_two, sizeof(f_two));

    // 4 个汉字写成 \u 转义：本文件保持纯 ASCII，不受编辑器编码影响
    const wchar_t wide[] = L"OP\u8FDC\u7A0B\u9776\u5B50ABC";
    ::memcpy(p + 0x120, wide, sizeof(wide)); // sizeof 含结尾 0
    ::memset(p + 0x140, 0x7E, 0x40);         // 结尾 0 之后立刻是干扰字节

    const char ansi[] = "OPANSI-TARGET-XYZ";
    ::memcpy(p + 0x200, ansi, sizeof(ansi));

    static const unsigned char sig[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    ::memcpy(p + 0x300, sig, sizeof(sig));

    char tail[64] = {};
    ::_snprintf_s(tail, sizeof(tail), _TRUNCATE, "TAILMARK-%lu-%llu", ::GetCurrentProcessId(),
                  static_cast<unsigned long long>(::GetTickCount64()));
    ::memcpy(p + 0xFF00, tail, ::strlen(tail) + 1);

    printf("[plain] memmark=0x%llX bytes=%d\n", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(p)),
           kMemMarkBytes);
    fflush(stdout);
    return p;
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CLOSE:
        g_running = false;
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        // 四象限，与 dx_carrier 同色序（左上红 / 右上绿 / 左下蓝 / 右下白）：
        // 万一有人拿它去测 gdi 抓取，判据可以通用。
        const COLORREF colors[4] = {RGB(0xFF, 0, 0), RGB(0, 0xFF, 0), RGB(0, 0, 0xFF), RGB(0xFF, 0xFF, 0xFF)};
        for (int i = 0; i < 4; ++i) {
            RECT q;
            q.left = rc.left + (i % 2) * (rc.right - rc.left) / 2;
            q.top = rc.top + (i / 2) * (rc.bottom - rc.top) / 2;
            q.right = rc.left + (i % 2 + 1) * (rc.right - rc.left) / 2;
            q.bottom = rc.top + (i / 2 + 1) * (rc.bottom - rc.top) / 2;
            HBRUSH brush = CreateSolidBrush(colors[i]);
            FillRect(dc, &q, brush);
            DeleteObject(brush);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int main(int argc, char **argv) {
    const char *report = nullptr;
    const char *marker = nullptr;
    bool want_memmark = false;
    int seconds = 15;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--report") && i + 1 < argc)
            report = argv[++i];
        else if (!strcmp(argv[i], "--marker") && i + 1 < argc)
            marker = argv[++i];
        else if (!strcmp(argv[i], "--memmark"))
            want_memmark = true;
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc)
            seconds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--w") && i + 1 < argc)
            g_w = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--h") && i + 1 < argc)
            g_h = atoi(argv[++i]);
        // --backend / --msaa / --dinput / --solid 等由测试侧统一拼装，本载体没有图形后端，忽略。
    }

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"PlainCarrierWnd";
    if (!RegisterClassExW(&wc)) {
        printf("[plain] register class FAILED err=%lu\n", GetLastError());
        fflush(stdout);
        return 2;
    }

    RECT rc = {0, 0, g_w, g_h};
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    g_hwnd = CreateWindowExW(0, L"PlainCarrierWnd", L"plain_carrier", WS_OVERLAPPEDWINDOW, 100, 100,
                             rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, wc.hInstance, nullptr);
    if (!g_hwnd) {
        printf("[plain] create window FAILED err=%lu\n", GetLastError());
        fflush(stdout);
        return 2;
    }
    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);
    printf("[plain] hwnd=%p pid=%lu size=%dx%d\n", static_cast<void *>(g_hwnd), GetCurrentProcessId(), g_w, g_h);
    fflush(stdout);

    void *memmark = want_memmark ? BuildMemMark() : nullptr;

    if (report) {
        // READY 必须**最后一行**：测试侧等它出现再读其余字段，避免读到半截文件。
        // hwnd 仍在首行，旧解析（轮询 hwnd=0x）行为不变。
        FILE *fp = fopen(report, "w");
        if (fp) {
            const unsigned long long self_proc = static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(
                ::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "GetProcAddress")));
            const unsigned long long self_marker = static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(
                ::GetProcAddress(::GetModuleHandleW(nullptr), "OpCarrierMarkerExport")));
            fprintf(fp, "hwnd=0x%llX\npid=%lu\nsize=%dx%d\nbackend=plain\nmsaa=0\ndinput=0\n",
                    static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g_hwnd)), GetCurrentProcessId(), g_w,
                    g_h);
            fprintf(fp, "marker=%s\n", marker ? marker : "");
            // self_k32_getproc：载体**自己**取到的 kernel32!GetProcAddress 实体地址。
            // ⚠ 系统 DLL 跨进程共享基址，这个值与本进程的必然相同，不能当远程证据用
            //    （只作"能解析"的冒烟）；真正的硬判据是下面的 self_marker_export。
            fprintf(fp, "self_k32_getproc=0x%llX\n", self_proc);
            fprintf(fp, "self_marker_export=0x%llX\n", self_marker);
            if (memmark) {
                fprintf(fp, "mem=0x%llX\nmem_size=%d\n",
                        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(memmark)), kMemMarkBytes);
            }
            fprintf(fp, "READY\n");
            fclose(fp);
        }
    }

    const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(seconds) * 1000;
    MSG msg;
    while (g_running && GetTickCount64() < deadline) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT)
                g_running = false;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(16);
    }
    printf("[plain] exit after %d seconds budget\n", seconds);
    fflush(stdout);
    if (memmark)
        ::VirtualFree(memmark, 0, MEM_RELEASE);
    return 0;
}
