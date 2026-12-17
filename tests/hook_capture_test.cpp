// hook 显示捕获的真机冒烟底座
//
// 为什么需要本文件：
//   tests/ 里其余窗口载体都是纯 GDI（FillRect），没有真实 D3D/OpenGL 交换链，
//   于是 DisplayHook 装的 Present / EndScene / wglSwapBuffers detour 在回归里从未被触发过 ——
//   D3D9/10/11/12 + OpenGL 五条通道长期处于"零真机闭环"状态。
//
// 做法：启动 scripts/dx_carrier.cpp 编出的**独立进程**载体（真交换链 + 四象限纯色），
//      走 op 的真实路径 HookCapture::BindEx -> blackbone 注入 -> 远程 SetDisplayHook，
//      再断言取回的像素内容。这也正是 OPTool 绑定 BlueStacks 的同一条路径（跨进程）。
//
// 为什么不只看绑定返回值：捕获失败是**静默**的 —— bind 返回 1、尺寸与字节数全正常，
// 只是内容全黑。所以每条用例都必须断言像素颜色，只断言 ret==1 等于没断言。

#include "test_support.h"

#include "../libop/base/AutomationModes.h"
#include "../libop/hook/DisplayHook.h"   // CopyImageData 声明在此
#include "../libop/hook/DetourGuard.h"   // H2: detour 在途计数
#include "../libop/hook/DxCaptureCommon.h"
#include "../libop/hook/ApiResolver.h"   // N2: CachedResolveApi

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#ifndef DIRECTINPUT_VERSION
#define DIRECTINPUT_VERSION 0x0800
#endif
#include <dinput.h>
#include <string>
#include <thread>
#include <tlhelp32.h> // TargetHasModule：从外部枚举目标进程模块
#include <vector>

namespace {

struct DirectInputHostCheck {
    HRESULT create_hr = E_FAIL;
    HRESULT device_hr = E_FAIL;
    bool device_available = false;
};

LRESULT CALLBACK DirectInputProbeWndProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

DirectInputHostCheck CheckHostDirectInput8() {
    DirectInputHostCheck result;
    HMODULE module = LoadLibraryW(L"dinput8.dll");
    if (!module) {
        result.create_hr = HRESULT_FROM_WIN32(GetLastError());
        return result;
    }

    const auto create = reinterpret_cast<decltype(&DirectInput8Create)>(GetProcAddress(module, "DirectInput8Create"));
    if (!create) {
        result.create_hr = HRESULT_FROM_WIN32(GetLastError());
        FreeLibrary(module);
        return result;
    }

    static constexpr wchar_t kClassName[] = L"OpDirectInputHostPreflight";
    WNDCLASSW wc = {};
    wc.lpfnWndProc = DirectInputProbeWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClassName;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        result.create_hr = HRESULT_FROM_WIN32(GetLastError());
        FreeLibrary(module);
        return result;
    }
    HWND hwnd = CreateWindowExW(0, kClassName, L"DirectInput host preflight", WS_OVERLAPPEDWINDOW,
                                20, 20, 160, 120, nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) {
        result.create_hr = HRESULT_FROM_WIN32(GetLastError());
        FreeLibrary(module);
        return result;
    }
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG msg = {};
    const DWORD start = GetTickCount();
    do {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(10);
    } while (GetTickCount() - start < 300);

    static constexpr GUID kIidDirectInput8W =
        {0xBF798031, 0x483A, 0x4DA2, {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
    IDirectInput8W *direct_input = nullptr;
    result.create_hr = create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, kIidDirectInput8W,
                              reinterpret_cast<void **>(&direct_input), nullptr);
    if (SUCCEEDED(result.create_hr) && direct_input) {
        static constexpr GUID kGuidSysMouse =
            {0x6F1D2B60, 0xD5A0, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
        static constexpr GUID kGuidSysKeyboard =
            {0x6F1D2B61, 0xD5A0, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
        IDirectInputDevice8W *mouse = nullptr;
        IDirectInputDevice8W *keyboard = nullptr;
        const HRESULT mouse_hr = direct_input->CreateDevice(kGuidSysMouse, &mouse, nullptr);
        const HRESULT keyboard_hr = direct_input->CreateDevice(kGuidSysKeyboard, &keyboard, nullptr);
        result.device_available = SUCCEEDED(mouse_hr) || SUCCEEDED(keyboard_hr);
        result.device_hr = result.device_available ? S_OK : mouse_hr;
        if (FAILED(mouse_hr) && FAILED(keyboard_hr))
            result.device_hr = keyboard_hr;
        if (mouse)
            mouse->Release();
        if (keyboard)
            keyboard->Release();
        direct_input->Release();
    }

    DestroyWindow(hwnd);
    FreeLibrary(module);
    return result;
}

struct QuadrantCase {
    const wchar_t *label;
    int x;
    int y;
    const wchar_t *expected_rgb;
};

// 与 scripts/dx_carrier.cpp 的 g_quad 严格一致
const QuadrantCase kQuadrants[] = {
    {L"左上", 60, 60, L"FF0000"},
    {L"右上", 340, 60, L"00FF00"},
    {L"左下", 60, 240, L"0000FF"},
    {L"右下", 340, 240, L"FFFFFF"},
};

// 载体定位：环境变量优先（便于指向预编译副本），否则取 op_test.exe 同目录的 dx_carrier.exe
// —— CMake 把两个目标生成到同一输出目录。
std::wstring CarrierExecutable() {
    wchar_t from_env[1024] = {};
    if (GetEnvironmentVariableW(L"OP_DX_CARRIER_EXE", from_env, 1024) > 0)
        return std::wstring(from_env);

    wchar_t self[MAX_PATH] = {};
    if (!GetModuleFileNameW(nullptr, self, MAX_PATH))
        return std::wstring();
    std::wstring dir(self);
    const size_t cut = dir.find_last_of(L"\\/");
    if (cut == std::wstring::npos)
        return std::wstring();
    return dir.substr(0, cut) + L"\\dx_carrier.exe";
}

// 素载体：只依赖 user32/gdi32，**不导入** d3d9/d3d11/dinput8/opengl32
// （dx_carrier 静态导入它们，"目标尚未加载"这个前提永远不成立 → 按需加载没法在那儿验证）。
std::wstring PlainCarrierExecutable() {
    wchar_t self[MAX_PATH] = {};
    if (!GetModuleFileNameW(nullptr, self, MAX_PATH))
        return std::wstring();
    std::wstring dir(self);
    const size_t cut = dir.find_last_of(L"\\/");
    if (cut == std::wstring::npos)
        return std::wstring();
    return dir.substr(0, cut) + L"\\plain_carrier.exe";
}

// op 注入用的 DLL 与本测试模块同目录（build 树下），从已加载模块反推，避免写死路径。
std::wstring OpModuleDirectory() {
    HMODULE module = GetModuleHandleW(L"op_c_api_x64.dll");
    if (!module)
        module = GetModuleHandleW(L"op_c_api.dll");
    if (!module)
        return std::wstring();
    wchar_t path[MAX_PATH] = {};
    if (!GetModuleFileNameW(module, path, MAX_PATH))
        return std::wstring();
    std::wstring dir(path);
    const size_t cut = dir.find_last_of(L"\\/");
    return cut == std::wstring::npos ? std::wstring() : dir.substr(0, cut);
}

std::wstring TempReportPath() {
    wchar_t dir[MAX_PATH] = {};
    const DWORD length = GetTempPathW(MAX_PATH, dir);
    wchar_t name[128] = {};
    swprintf_s(name, L"op_dx_carrier_%lu_%llu.txt", GetCurrentProcessId(),
               static_cast<unsigned long long>(GetTickCount64()));
    return std::wstring(dir, length) + name;
}

bool ReadWholeAsciiFile(const std::wstring &path, std::wstring *out) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    char buffer[1024] = {};
    DWORD read = 0;
    const BOOL ok = ReadFile(file, buffer, sizeof(buffer) - 1, &read, nullptr);
    CloseHandle(file);
    if (!ok || read == 0)
        return false;
    out->clear();
    out->reserve(read);
    for (DWORD i = 0; i < read; ++i)
        out->push_back(static_cast<wchar_t>(static_cast<unsigned char>(buffer[i])));
    return true;
}

// 载体进程：独立 exe，就绪后把 hwnd 写进 report 文件供轮询。
// 用文件而不是管道：进程尚未就绪时读管道会阻塞，轮询文件没有这个问题。
class CarrierProcess {
  public:
    CarrierProcess() = default;
    ~CarrierProcess() { Stop(); }
    CarrierProcess(const CarrierProcess &) = delete;
    CarrierProcess &operator=(const CarrierProcess &) = delete;

    bool Start(const std::wstring &exe, const wchar_t *backend, const wchar_t *extra) {
        Stop();
        report_path_ = TempReportPath();
        DeleteFileW(report_path_.c_str());

        std::wstring command = L"\"" + exe + L"\" --backend " + backend +
                               L" --seconds 40 --report \"" + report_path_ + L"\"";
        if (extra && *extra)
            command += std::wstring(L" ") + extra;

        STARTUPINFOW startup = {};
        startup.cb = sizeof(startup);
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                            nullptr, &startup, &process_)) {
            error_ = L"CreateProcessW 失败 err=" + std::to_wstring(GetLastError());
            return false;
        }

        const ULONGLONG deadline = GetTickCount64() + 15000;
        std::wstring content;
        while (GetTickCount64() < deadline) {
            if (WaitForSingleObject(process_.hProcess, 0) == WAIT_OBJECT_0) {
                error_ = L"载体进程在建好渲染目标前退出（后端在本机不可用）";
                return false;
            }
            if (ReadWholeAsciiFile(report_path_, &content) && content.find(L"READY") != std::wstring::npos)
                break;
            Sleep(50);
        }
        if (content.find(L"READY") == std::wstring::npos) {
            error_ = L"载体未在 15s 内就绪";
            return false;
        }
        report_ = content;

        const size_t pos = content.find(L"hwnd=0x");
        if (pos == std::wstring::npos) {
            error_ = L"回报文件缺少 hwnd";
            return false;
        }
        const size_t begin = pos + 7;
        const size_t end = content.find_first_of(L"\r\n", begin);
        const std::wstring hex = content.substr(begin, end - begin);
        hwnd_ = reinterpret_cast<HWND>(static_cast<uintptr_t>(wcstoull(hex.c_str(), nullptr, 16)));
        return hwnd_ != nullptr;
    }

    void Stop() {
        if (process_.hProcess) {
            TerminateProcess(process_.hProcess, 0);
            WaitForSingleObject(process_.hProcess, 2000);
        }
        if (process_.hThread)
            CloseHandle(process_.hThread);
        if (process_.hProcess)
            CloseHandle(process_.hProcess);
        process_ = {};
        if (!report_path_.empty()) {
            DeleteFileW(report_path_.c_str());
            report_path_.clear();
        }
        hwnd_ = nullptr;
    }

    HWND hwnd() const { return hwnd_; }
    DWORD pid() const { return process_.dwProcessId; }
    const std::wstring &error() const { return error_; }
    // 载体回报原文（含 backend= / msaa= 等实际生效参数）。用例靠它确认"跑的是不是 MSAA 通道"，
    // 否则载体回退成无 MSAA 时用例会恒真通过。
    const std::wstring &report() const { return report_; }

  private:
    PROCESS_INFORMATION process_ = {};
    HWND hwnd_ = nullptr;
    std::wstring report_path_;
    std::wstring report_;
    std::wstring error_;
};

// 从载体的 "key=value" 回报里取整数（找不到返回 fallback）。
int ReportIntField(const std::wstring &report, const wchar_t *key, int fallback) {
    const std::wstring needle = std::wstring(key) + L"=";
    const size_t pos = report.find(needle);
    if (pos == std::wstring::npos)
        return fallback;
    const size_t begin = pos + needle.size();
    const size_t end = report.find_first_of(L"\r\n", begin);
    return _wtoi(report.substr(begin, end - begin).c_str());
}

// 目标进程里是否已加载指定模块。
// 必须**从外部**枚举 Toolhelp 快照，不能在自己进程里 GetModuleHandle —— op 的按需加载
// 是把模块塞进**目标进程**，只有这里才看得到，这也正是"真的加载了"的硬证据。
// 枚举失败（权限/进程刚退出）一律按"没有"处理：调用方只在绑前判前提时会 SKIP。
bool TargetHasModule(DWORD pid, const wchar_t *dll_name) {
    HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
    if (snapshot == INVALID_HANDLE_VALUE)
        return false;
    MODULEENTRY32W entry = {};
    entry.dwSize = sizeof(entry);
    bool found = false;
    if (::Module32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szModule, dll_name) == 0) {
                found = true;
                break;
            }
        } while (::Module32NextW(snapshot, &entry));
    }
    ::CloseHandle(snapshot);
    return found;
}

struct CaptureOutcome {
    bool carrier_ok = false;
    bool bound = false;
    long bind_ret = 0;
    int carrier_msaa = 0;              // 载体**实际生效**的采样数（回退成无 MSAA 时为 0）
    std::vector<std::wstring> lines;   // 每个象限一行诊断
    int mismatch = 0;
    std::wstring note;
};

class HookCaptureTest : public ::testing::Test {
  protected:
    void SetUp() override {
        exe_ = CarrierExecutable();
        if (exe_.empty() || GetFileAttributesW(exe_.c_str()) == INVALID_FILE_ATTRIBUTES)
            GTEST_SKIP() << "dx_carrier 载体不存在（需先构建 dx_carrier 目标）";
        dll_dir_ = OpModuleDirectory();
        if (dll_dir_.empty())
            GTEST_SKIP() << "无法定位 op 模块目录，注入路径不可用";
    }

    // 起载体 -> 绑定 -> 逐象限比对 -> 解绑
    CaptureOutcome Capture(const wchar_t *backend, const wchar_t *display, const wchar_t *extra = L"") {
        CaptureOutcome outcome;
        CarrierProcess carrier;
        if (!carrier.Start(exe_, backend, extra)) {
            outcome.note = carrier.error();
            return outcome;
        }
        outcome.carrier_ok = true;
        outcome.carrier_msaa = ReportIntField(carrier.report(), L"msaa", 0);
        Trace("carrier ready");

        op::Op op;
        long ret = 0;
        op.SetShowErrorMsg(2, &ret);
        op.SetPath(dll_dir_.c_str(), &ret);
        Trace("op path set");

        ret = 0;
        op.BindWindow(static_cast<long>(reinterpret_cast<intptr_t>(carrier.hwnd())), display, L"windows",
                      L"windows", 0, &ret);
        outcome.bind_ret = ret;
        if (ret != 1) {
            outcome.note = L"BindWindow 返回 0（详见 cwd/__op.log）";
            return outcome;
        }
        outcome.bound = true;
        Trace("bound");

        // 等 hook 装好 + 目标产生若干帧（op 侧单帧等待阈值 200ms）
        Sleep(1200);
        Trace("settled");

        for (const QuadrantCase &quadrant : kQuadrants) {
            std::wstring color;
            op.GetColor(quadrant.x, quadrant.y, color);
            Trace("got color");
            const bool ok = _wcsicmp(color.c_str(), quadrant.expected_rgb) == 0;
            if (!ok)
                ++outcome.mismatch;
            outcome.lines.push_back(std::wstring(quadrant.label) + L"(" + std::to_wstring(quadrant.x) +
                                    L"," + std::to_wstring(quadrant.y) + L")=" + color + L" 期望 " +
                                    quadrant.expected_rgb + (ok ? L" OK" : L" MISMATCH"));
        }

        ret = 0;
        op.UnBindWindow(&ret);
        Trace("unbound");
        return outcome;
    }

    // 把诊断一次性打全：一行里多个 EXPECT 串联会让首个 FAIL 遮住其余
    void ReportOutcome(const CaptureOutcome &outcome) {
        for (const std::wstring &line : outcome.lines)
            ADD_FAILURE() << "  " << line;
    }

    // 埋点：SEH（访问违例）被 gtest 兜住时不打印调用栈，只能靠这行定位最后执行到的阶段
    static void Trace(const char *stage) {
        printf("[hooktest] stage: %s\n", stage);
        fflush(stdout);
    }

    std::wstring exe_;
    std::wstring dll_dir_;
};

// ---------------------------------------------------------------- 正向用例

// D3D11 应用 + dx.d3d11：hook IDXGISwapChain::Present，取回后缓冲内容。
TEST_F(HookCaptureTest, Dx11SwapChainIsCapturedWithQuadrantPixels) {
    const CaptureOutcome outcome = Capture(L"d3d11", L"dx.d3d11");
    if (!outcome.carrier_ok)
        GTEST_SKIP() << "载体不可用：" << outcome.note;
    ASSERT_TRUE(outcome.bound) << outcome.note;
    EXPECT_EQ(outcome.mismatch, 0) << "取到的不是载体渲染的画面（全黑/红蓝互换/错位都会落到这里）";
    if (outcome.mismatch != 0)
        ReportOutcome(outcome);
}

// D3D9 应用 + dx.d3d9：hook IDirect3DDevice9::EndScene。
// 与 D3D11 分列两条用例，因为 op 侧走的是完全不同的 detour 与取帧实现
// （D3D9 走 GetRenderTargetData，且 H3 补了 MSAA resolve 分支）。
TEST_F(HookCaptureTest, Dx9EndSceneIsCapturedWithQuadrantPixels) {
    const CaptureOutcome outcome = Capture(L"d3d9", L"dx.d3d9");
    if (!outcome.carrier_ok)
        GTEST_SKIP() << "载体不可用：" << outcome.note;
    ASSERT_TRUE(outcome.bound) << outcome.note;
    EXPECT_EQ(outcome.mismatch, 0) << "D3D9 通道取到的画面不正确";
    if (outcome.mismatch != 0)
        ReportOutcome(outcome);
}

// dx.inject=winhook：SetWindowsHookEx(WH_GETMESSAGE) 自注入（阶段四 #9）。
// 判据强度说明：winhook 分支在 HookCapture::BindEx 里**刻意不做远程注入回落**，
// 所以"绑定返回 1 + 四象限像素正确"只能由消息钩子那条路达成 —— 若将来有人加了
// 静默回落，本用例会退化成恒真，届时必须先把回落去掉或改成可观测的日志判据。
TEST_F(HookCaptureTest, Dx9WinhookInjectionCapturesQuadrantPixels) {
    const CaptureOutcome outcome = Capture(L"d3d9", L"dx.d3d9|dx.inject=winhook");
    if (!outcome.carrier_ok)
        GTEST_SKIP() << "载体不可用：" << outcome.note;
    if (!outcome.bound)
        GTEST_SKIP() << "winhook 通道在本机不可用（" << outcome.note << "）";
    EXPECT_EQ(outcome.mismatch, 0) << "winhook 注入成功但画面不对（疑似钩子过程装到了错误的帧源）";
    if (outcome.mismatch != 0)
        ReportOutcome(outcome);
}

// 选项解析的拒绝路径必须落到绑定阶段，并且 last-error 可区分。
// 这里只做"非法选项一律拒绝"的判据（真注入在 winhook 用例里验证）。
TEST_F(HookCaptureTest, DisplayOptionsRejectInvalidCombinations) {
    struct Case {
        const wchar_t *display;
        const char *why;
    };
    // 拼错的注入方式值 / 未知键 / 注入方式用在非注入模式上 / 缺 '='。
    const Case cases[] = {
        {L"dx.d3d9|dx.inject=wndhook", "拼错的注入方式必须拒绝"},
        {L"dx.d3d9|dx.inject", "缺 '=' 必须拒绝"},
        {L"dx.d3d9|dx.attr=1", "未知键必须拒绝"},
        {L"gdi|dx.inject=winhook", "非注入模式上写 dx.inject 必须拒绝"},
        {L"normal|dx.inject=remote", "normal 模式上写 dx.inject 必须拒绝"},
    };

    // 只需要一个真实窗口承载 hwnd 校验：选项解析在 BindingSession 里排在**任何 dx 探测与
    // 跨进程注入之前**（见 BindingSession.cpp 的 ParseDisplayBindOptions →
    // SetLastError(BIND_FAIL_DISPLAY_MODE)），所以在本进程里建一个 STATIC 窗口就够。
    //
    // 为什么不继承 fixture 的载体：首版先试 dx_carrier（本机 dx 通道被安全软件按映像路径
    // 拦截，载体 15s 起不来）、再试 plain_carrier（同样起不来）—— 一条纯逻辑判据被环境项
    // 拖成 SKIP，等于这条新通路**永远没有判据**。判据不该依赖被测对象所在的环境。
    HWND hwnd = ::CreateWindowExW(0, L"STATIC", L"op_dx_options_target", WS_OVERLAPPED,
                                  0, 0, 120, 120, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
    ASSERT_NE(hwnd, nullptr) << "测试窗口创建失败";
    struct WindowGuard {
        HWND h;
        ~WindowGuard() { ::DestroyWindow(h); }
    } guard{hwnd};

    op::Op op;
    long ret = 0;
    op.SetShowErrorMsg(3, &ret);
    for (const Case &c : cases) {
        ::SetLastError(0);
        ret = 0;
        op.BindWindow(static_cast<long>(reinterpret_cast<intptr_t>(hwnd)), c.display, L"windows",
                      L"windows", 0, &ret);
        EXPECT_EQ(ret, 0L) << c.why << " (display=" << c.display << ")";
        EXPECT_EQ(::GetLastError(), 0x2002u) << c.why << " (display=" << c.display << ")";
    }
}

// H3 真机判据：MSAA 后备缓冲必须先 resolve 再读回。// 修复前 dx9_capture 直接对多重采样面 GetRenderTargetData -> 恒返 D3DERR_INVALIDCALL
// -> 一帧都截不到（mismatch=4）。反向验证：去掉 D3D9Capture.cpp 里的 resolve 分支后本用例必须 FAIL。
// 载体回报 msaa=0 时说明本机/该后端不支持 MSAA -> SKIP，避免用例退化成恒真的假通过。
TEST_F(HookCaptureTest, Dx9MsaaBackbufferIsResolvedAndCaptured) {
    const CaptureOutcome outcome = Capture(L"d3d9", L"dx.d3d9", L"--msaa 4");
    if (!outcome.carrier_ok)
        GTEST_SKIP() << "载体不可用：" << outcome.note;
    if (outcome.carrier_msaa < 4)
        GTEST_SKIP() << "本机 d3d9 未生效 MSAA（载体回退，回报 msaa=" << outcome.carrier_msaa
                     << "），无法验证 resolve 分支";
    ASSERT_TRUE(outcome.bound) << outcome.note;
    EXPECT_EQ(outcome.mismatch, 0) << "MSAA 后备缓冲下未正确 resolve（疑似直接读多重采样面）";
    if (outcome.mismatch != 0)
        ReportOutcome(outcome);
}

// OpenGL 应用 + opengl：hook wglSwapBuffers。
TEST_F(HookCaptureTest, OpenGlSwapBuffersIsCapturedWithQuadrantPixels) {
    const CaptureOutcome outcome = Capture(L"opengl", L"opengl");
    if (!outcome.carrier_ok)
        GTEST_SKIP() << "载体不可用：" << outcome.note;
    ASSERT_TRUE(outcome.bound) << outcome.note;
    EXPECT_EQ(outcome.mismatch, 0) << "OpenGL 通道取到的画面不正确";
    if (outcome.mismatch != 0)
        ReportOutcome(outcome);
}

// opengl.std hook glBegin、opengl.fi hook glFinish：两条都依赖应用真的调用对应 GL 函数，
// 载体为此专门补了空的 glBegin/glEnd 与 glFinish。若哪天 op 侧改了 hook 点，这里会 FAIL。
TEST_F(HookCaptureTest, OpenGlLegacyHookPointsStillProduceFrames) {
    for (const wchar_t *display : {L"opengl.std", L"opengl.fi"}) {
        const CaptureOutcome outcome = Capture(L"opengl", display);
        if (!outcome.carrier_ok)
            GTEST_SKIP() << "载体不可用：" << outcome.note;
        ASSERT_TRUE(outcome.bound) << display << " " << outcome.note;
        EXPECT_EQ(outcome.mismatch, 0) << display << " 通道取到的画面不正确";
        if (outcome.mismatch != 0)
            ReportOutcome(outcome);
    }
}

// ---------------------------------------------------------------- 反向验证 / 现状固化

// 反向验证：载体渲单色（左上象限恰好也是红）时，四象限判据必须至少报 3 处不符。
// 若这里 mismatch 为 0，说明判据退化成"读到任意画面就算成功"，前三条用例的判别力是假的。
TEST_F(HookCaptureTest, SolidCarrierMustBreakQuadrantExpectation) {
    const CaptureOutcome outcome = Capture(L"d3d11", L"dx.d3d11", L"--solid FF0000");
    if (!outcome.carrier_ok)
        GTEST_SKIP() << "载体不可用：" << outcome.note;
    ASSERT_TRUE(outcome.bound) << outcome.note;
    EXPECT_GE(outcome.mismatch, 3)
        << "单色画面下四象限判据几乎全部通过，说明断言失去判别力（判据必须能识别错误画面）";
    if (outcome.mismatch < 3)
        ReportOutcome(outcome);
}

// 现状固化：display="dx"（RDT_DX_DEFAULT）在 locate_render_method 里与 RDT_DX_D3D9 同分支，
// 因此它只 hook EndScene —— 对 D3D11 应用不会有任何 EndScene 调用，取不到帧（日志会打
// "target produced no present frame"），但 BindWindow 仍返回 1。
// 断言"取不到内容"而非"失败"：这是把当前行为钉住，避免它哪天悄悄变化而无人察觉。
TEST_F(HookCaptureTest, LegacyDxAliasDoesNotCaptureD3D11Application) {
    const CaptureOutcome outcome = Capture(L"d3d11", L"dx");
    if (!outcome.carrier_ok)
        GTEST_SKIP() << "载体不可用：" << outcome.note;
    ASSERT_TRUE(outcome.bound) << "dx 别名在 D3D11 窗口上绑定应成功（当前实现如此）";
    // 载体左上角是红；读到 000000 说明根本没有帧
    EXPECT_EQ(outcome.mismatch, 4)
        << "dx 别名行为发生变化：要么已支持自动适配 D3D11（应更新模式文档与用例），"
           "要么捕获到了错误内容";
    if (outcome.mismatch != 4)
        ReportOutcome(outcome);
}

// dx.d3d10 通道的事实记录。
//
// 历史：本机 kiero `locate<D3D10>` 恒失败（日志 `error=2`），于是本用例长期退化成 SKIP。
// **按需模块加载上线后**，DisplayHook 会主动把 d3d10.dll 加载进目标进程，locate 不再失败 ——
// 本用例因此开始走到"绑定成功"分支，并稳定观察到 **mismatch==4（全黑）**：
// D3D11 载体的 Present 走 d3d11.dll/dxgi 那一份，与 D3D10 device vtable 里的 Present 不是
// 同一处，detour 装上了也不会被命中（dx.d3d10 只对**真的用 D3D10** 的应用有效）。
//
// 所以两件事都固化：**能绑上**（按需加载的正向副作用）+ **看不到 D3D11 流量**（事实）。
// 反向验证：哪天 dx.d3d10 真能抓到 D3D11 应用的帧，本用例立即 FAIL —— 那是行为变更，
// 该更新模式文档与本用例名，而不是删掉断言。
TEST_F(HookCaptureTest, D3D10ChannelBindsButDoesNotSeeD3D11Traffic) {
    const CaptureOutcome outcome = Capture(L"d3d11", L"dx.d3d10");
    if (!outcome.carrier_ok)
        GTEST_SKIP() << "载体不可用：" << outcome.note;
    if (!outcome.bound) {
        GTEST_SKIP() << "kiero locate<D3D10> 失败，绑定被拒（记录事实，不作为失败）：" << outcome.note;
    }
    EXPECT_EQ(outcome.mismatch, 4)
        << "dx.d3d10 在 D3D11 载体上的既有事实（绑得上、但没有帧）发生变化：要么 D3D10 通道"
           "已能识别 D3D11 流量（应更新模式文档与本用例名），要么抓到了错误内容";
    if (outcome.mismatch != 4)
        ReportOutcome(outcome);
}

// ------------------------------------------------ 交换链格式白名单（纯函数，无需载体）
//
// 这一组用例针对的是最隐蔽的一类故障：**静默错色**。
// 捕获侧若把读不懂的交换链格式（HDR / 10bit / 浮点）默认当成 R8G8B8A8，像素会照常写入、
// 尺寸与字节数全正常、Capture 也返回成功，只有颜色是错的 —— 只有人眼看着才发现。
//
// 反向验证：把 DxCaptureCommon.cpp 的 GetImageBufferFormat 改回"default: return IBF_R8G8B8A8"，
// 下面第一条用例立即 FAIL；把 CopyImageData 开头的 IBF_UNSUPPORTED 早退删掉，第二条立即 FAIL。
TEST(HookCaptureFormatTest, UnknownSwapChainFormatIsNotSilentlyTreatedAsRgba8) {
    using op::hook::GetImageBufferFormat;

    // 已知可读的两族格式必须精确区分 —— 若两者被映射成同一个值，BGRA 交换链会红蓝互换。
    EXPECT_EQ(GetImageBufferFormat(DXGI_FORMAT_B8G8R8A8_UNORM), IBF_B8G8R8A8);
    EXPECT_EQ(GetImageBufferFormat(DXGI_FORMAT_B8G8R8X8_UNORM), IBF_B8G8R8A8);
    EXPECT_EQ(GetImageBufferFormat(DXGI_FORMAT_B8G8R8A8_UNORM_SRGB), IBF_B8G8R8A8);
    EXPECT_EQ(GetImageBufferFormat(DXGI_FORMAT_B8G8R8A8_TYPELESS), IBF_B8G8R8A8);
    EXPECT_EQ(GetImageBufferFormat(DXGI_FORMAT_R8G8B8A8_UNORM), IBF_R8G8B8A8);
    EXPECT_EQ(GetImageBufferFormat(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB), IBF_R8G8B8A8);
    EXPECT_NE(GetImageBufferFormat(DXGI_FORMAT_B8G8R8A8_UNORM), GetImageBufferFormat(DXGI_FORMAT_R8G8B8A8_UNORM));

    // 未支持格式必须是显式哨兵，不能被猜成 RGBA8。
    // R10G10B10A2 = HDR10 交换链（Win11 自动 HDR / 不少引擎默认后备缓冲）；
    // R16G16B16A16_FLOAT = ScRGB HDR；R11G11B10_FLOAT = 常见的低带宽 HDR 后备缓冲。
    // 三者都是 4 字节/像素，按 RGBA8 逐通道重排会得到完全错误的颜色而毫无报错。
    EXPECT_EQ(GetImageBufferFormat(DXGI_FORMAT_R10G10B10A2_UNORM), IBF_UNSUPPORTED);
    EXPECT_EQ(GetImageBufferFormat(DXGI_FORMAT_R16G16B16A16_FLOAT), IBF_UNSUPPORTED);
    EXPECT_EQ(GetImageBufferFormat(DXGI_FORMAT_R11G11B10_FLOAT), IBF_UNSUPPORTED);
    EXPECT_EQ(GetImageBufferFormat(DXGI_FORMAT_UNKNOWN), IBF_UNSUPPORTED);
}

// 兜底：即便调用方漏判，CopyImageData 也不许按错误字节布局涂共享内存。
TEST(HookCaptureFormatTest, CopyImageDataRefusesUnsupportedFormat) {
    unsigned char dst[16];
    unsigned char src[16];
    std::memset(dst, 0xAB, sizeof(dst));
    std::memset(src, 0x11, sizeof(src));

    op::hook::CopyImageData(reinterpret_cast<char *>(dst), reinterpret_cast<const char *>(src), 1, 4, 16,
                            IBF_UNSUPPORTED);

    for (size_t i = 0; i < sizeof(dst); ++i)
        EXPECT_EQ(dst[i], 0xAB) << "未支持格式不应写入任何像素（第 " << i << " 字节被改写）";
}

// ------------------------------------------------ H2 解绑与在途 detour 的排空判定
//
// 这一组用例针对的是：release() 里 MH_RemoveHook 会释放 trampoline，而此刻可能还有
// 渲染线程卡在 detour 中、尚未走完对跳板的调用 —— 解冻后跳到已释放内存 = 目标进程崩溃。
// 判据是"release 前必须等在途计数归零"，所以这里直接测计数与等待的三种路径。
//
// 反向验证：把 DetourGuard::leave() 改成空实现（计数只增不减），本用例立即 FAIL
// （等待会一直超时）；把 wait_idle 改成恒返回 true，第 2 条断言立即 FAIL。
TEST(HookCaptureDetourGuardTest, WaitIdleTracksInFlightDetoursAndTimesOut) {
    using op::hook::DetourGuard;
    using op::hook::DetourScope;

    // 无在途：不该有任何等待。
    ASSERT_EQ(DetourGuard::inflight(), 0);
    const auto idleBegin = std::chrono::steady_clock::now();
    EXPECT_TRUE(DetourGuard::wait_idle(1000));
    const auto idleMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - idleBegin).count();
    EXPECT_LT(idleMs, 50) << "无在途 detour 时不应自旋等待";

    std::atomic<bool> mayLeave{false};
    std::thread worker([&] {
        DetourScope scope; // 进入即为"在途"，离开即排空
        while (!mayLeave.load())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    });

    // 等 worker 真正登记进去，否则下面的"超时"会退化成"无在途立即返回"的假通过。
    const auto enterBegin = std::chrono::steady_clock::now();
    while (DetourGuard::inflight() == 0 && std::chrono::steady_clock::now() - enterBegin < std::chrono::seconds(2))
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    ASSERT_EQ(DetourGuard::inflight(), 1);

    // 在途未退：必须等满超时并如实返回 false（证明计数真的参与了判定）。
    const auto timeoutBegin = std::chrono::steady_clock::now();
    EXPECT_FALSE(DetourGuard::wait_idle(120));
    const auto timeoutMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - timeoutBegin).count();
    EXPECT_GE(timeoutMs, 100) << "在途未退出时应等满超时才返回";

    // 在途退出后：应立即返回 true。
    mayLeave.store(true);
    const auto drainBegin = std::chrono::steady_clock::now();
    EXPECT_TRUE(DetourGuard::wait_idle(2000));
    const auto drainMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - drainBegin).count();
    EXPECT_LT(drainMs, 500) << "在途退出后应立即排空";

    worker.join();
    EXPECT_EQ(DetourGuard::inflight(), 0);
}

// ------------------------------------------------ H10 staging 纹理复用判据
//
// 每帧 CreateTexture2D 建 staging 是白付开销；缓存复用的正确性全压在"四项相等"上，
// 漏任何一项都会复用错误的纹理（尺寸没变但格式变了 -> 静默错色，正是最难发现的一种）。
//
// 反向验证：把 StagingDescKey::matches 改成只比 width，后三条断言立即 FAIL。
TEST(HookCaptureStagingKeyTest, AnyFieldChangeInvalidatesCachedStaging) {
    using op::hook::StagingDescKey;

    const StagingDescKey base{DXGI_FORMAT_B8G8R8A8_UNORM, 1280, 720, 1};

    // 全等必须复用，否则缓存等于没生效（每帧重建，H10 白改）。
    EXPECT_TRUE(base.matches(StagingDescKey{DXGI_FORMAT_B8G8R8A8_UNORM, 1280, 720, 1}));

    EXPECT_FALSE(base.matches(StagingDescKey{DXGI_FORMAT_R8G8B8A8_UNORM, 1280, 720, 1})) << "格式变化必须失效";
    EXPECT_FALSE(base.matches(StagingDescKey{DXGI_FORMAT_B8G8R8A8_UNORM, 1920, 720, 1})) << "宽变化必须失效";
    EXPECT_FALSE(base.matches(StagingDescKey{DXGI_FORMAT_B8G8R8A8_UNORM, 1280, 1080, 1})) << "高变化必须失效";
    EXPECT_FALSE(base.matches(StagingDescKey{DXGI_FORMAT_B8G8R8A8_UNORM, 1280, 720, 4})) << "采样数变化必须失效";
}

// ------------------------------------------------ N1 设备重建必须连带重建缓存
//
// 这是 H10 之后新发现的一条：光看交换链描述（尺寸/格式/采样数）不足以决定"能不能复用"。
// D3D11 的缓存里还有 ID3D11DeviceContext —— 设备被重建（驱动 TDR 恢复、切换显卡、独占全屏
// 重建 D3D 栈）后，旧 context 绑的是已销毁的设备，用它 CopyResource 新设备的纹理属于跨设备
// 调用；而 CopyResource / ResolveSubresource 返回 **void**，失败既无返回值也无日志，
// 随后 Map 照样成功 —— 于是未初始化的 staging 被当帧写出去：静默错帧。
// 关键在于：换设备时交换链描述常常一字未变（分辨率没变、格式没变），只看 key 会误判为可复用。
//
// 反向验证：把 StagingCacheNeedsRebuild 里的 device_changed 去掉，第 3 条断言立即 FAIL。
TEST(HookCaptureStagingKeyTest, DeviceChangeForcesRebuildEvenIfDescIsIdentical) {
    using op::hook::StagingCacheNeedsRebuild;
    using op::hook::StagingDescKey;

    const StagingDescKey key{DXGI_FORMAT_B8G8R8A8_UNORM, 1280, 720, 1};

    // 还没有纹理：必须建。
    EXPECT_TRUE(StagingCacheNeedsRebuild(false, false, key, key)) << "无 staging 时必须新建";

    // 描述全同且设备未变：必须复用，否则缓存等于没生效（每帧重建，H10 白改）。
    EXPECT_FALSE(StagingCacheNeedsRebuild(true, false, key, key)) << "描述与设备全同时应复用";

    // 描述全同、但设备换了：必须重建（N1 的核心，也是原实现漏掉的那一维）。
    EXPECT_TRUE(StagingCacheNeedsRebuild(true, true, key, key)) << "设备变化必须连带失效缓存（含 context）";

    // 描述变化：H10 的原有判据不能被 N1 的改动带丢。
    EXPECT_TRUE(StagingCacheNeedsRebuild(true, false, key,
                                         StagingDescKey{DXGI_FORMAT_B8G8R8A8_UNORM, 1920, 720, 1}))
        << "宽变化必须失效";
}

// ------------------------------------------------ N2 API 指针缓存的两条语义
//
// 缓存必须同时满足：① 解析成功后再不重复解析（否则缓存白加）；
// ② 解析失败**不得**当终值记下（目标进程可能尚未加载 opengl32.dll / libglesv2.dll，
//   原实现靠每帧重试兜住这一点，改成缓存后必须显式保留该语义，否则捕获永久失效）。
//
// 反向验证：删掉 CachedResolveApi 的命中短路 -> 第 1 组 calls==1 断言 FAIL；
//           让失败也成终值（once_flag 语义）-> 第 2 组"重试后能拿到地址"断言 FAIL。
TEST(HookApiResolveCacheTest, CachesOnlyOnSuccessAndRetriesAfterFailure) {
    // ① 成功一次即缓存：后续调用不再触达 resolver。
    {
        std::atomic<void *> slot{nullptr};
        int calls = 0;
        auto resolve = [&calls]() -> void * {
            ++calls;
            return reinterpret_cast<void *>(static_cast<uintptr_t>(0x1234));
        };
        EXPECT_EQ(CachedResolveApi(slot, resolve), reinterpret_cast<void *>(static_cast<uintptr_t>(0x1234)));
        EXPECT_EQ(CachedResolveApi(slot, resolve), reinterpret_cast<void *>(static_cast<uintptr_t>(0x1234)));
        EXPECT_EQ(calls, 1) << "命中缓存后不应再解析（否则每帧 GetProcAddress 的开销原样保留）";
    }

    // ② 失败不落缓存：下一次调用仍会重试，成功即能拿到地址。
    {
        std::atomic<void *> slot{nullptr};
        int calls = 0;
        auto flaky = [&calls]() -> void * {
            ++calls;
            // 首次模拟"dll 尚未加载"返回 null，第二次才解析得到。
            return calls == 1 ? nullptr : reinterpret_cast<void *>(static_cast<uintptr_t>(0x5678));
        };
        EXPECT_EQ(CachedResolveApi(slot, flaky), nullptr) << "首次解析失败应如实返回 null";
        EXPECT_EQ(CachedResolveApi(slot, flaky), reinterpret_cast<void *>(static_cast<uintptr_t>(0x5678)))
            << "解析失败不得当终值缓存，否则目标进程延迟加载该 dll 后本通道永久失效";
        EXPECT_EQ(calls, 2) << "失败后必须重试";
    }
}

// ------------------------------------------------ 输入/显示通道的按需加载（on-demand load）
//
// 背景：ResolveApi 与 kiero 的 locate 全程只用 GetModuleHandleA，**不主动加载**。于是
// "目标进程此刻尚未加载 d3d9.dll / dinput8.dll"与"目标永远不用这条 API"被混为一谈 ——
// 而 InputHook::setup 里 hook_dinput() 失败会按 P1-9 中止**整个**输入绑定。
// 对刚启动的 D3D9 程序（DirectInput 设备往往要等进场景、甚至点开设置界面才创建）来说，
// 这个"诚实失败"代价过大：op 还有 win32 键状态 / Raw Input / 窗口过程三条通道可用。
//
// 这里必须走 C API（op_test 只链接 op_com / op_c_api 的导出，libop 内部符号不可见），
// 所以判据是**端到端**的：受控载体提供单一变量（它默认不加载 dinput8 / d3d9），
// 绑定成功 + 目标进程里随后出现该 DLL，两条同时成立才算数。
//
// 反向验证：删掉 ApiResolver.cpp 里 LoadLibraryEx / LoadLibraryA 那两段 -> 本用例立即 bind=0 FAIL。
//
// 两条断言分开写而不是合成一句：display 侧与 input 侧各走各的加载点
// （DisplayHook 的 ensure_render_modules / InputHook 的 load_dinput_vtables），
// 只有一条坏掉时能立刻看出是哪一侧。
TEST_F(HookCaptureTest, BindLoadsMissingGraphicsAndInputModulesOnDemand) {
    const DirectInputHostCheck host_di = CheckHostDirectInput8();
    if (host_di.create_hr == E_FAIL) {
        GTEST_SKIP() << "Host DirectInput8Create unavailable in this session (hr=0x" << std::hex
                     << static_cast<unsigned long>(host_di.create_hr)
                     << "); on-demand injection assertions require DirectInput8Create to be usable";
    }
    ASSERT_TRUE(SUCCEEDED(host_di.create_hr))
        << "DirectInput8Create preflight failed unexpectedly: hr=0x" << std::hex
        << static_cast<unsigned long>(host_di.create_hr);
    ASSERT_TRUE(host_di.device_available)
        << "DirectInput8Create succeeded, but neither system mouse nor keyboard device could be created; hr=0x"
        << std::hex << static_cast<unsigned long>(host_di.device_hr);

    const std::wstring plain = PlainCarrierExecutable();
    if (plain.empty() || GetFileAttributesW(plain.c_str()) == INVALID_FILE_ATTRIBUTES)
        GTEST_SKIP() << "plain_carrier 载体不存在（需先构建 plain_carrier 目标）";

    CarrierProcess carrier;
    if (!carrier.Start(plain, L"plain", L"")) {
        GTEST_SKIP() << "载体不可用：" << carrier.error();
    }
    const DWORD target_pid = carrier.pid();

    // 前提：素载体里这两个库**都没有** —— 少了这层检查，用例可能在"反正本来就加载了"的靶子上假绿。
    ASSERT_FALSE(TargetHasModule(target_pid, L"d3d9.dll")) << "素载体不该加载 d3d9.dll，前提不成立";
    ASSERT_FALSE(TargetHasModule(target_pid, L"dinput8.dll")) << "素载体不该加载 dinput8.dll，前提不成立";

    op::Op op;
    long ret = 0;
    op.SetShowErrorMsg(2, &ret);
    op.SetPath(dll_dir_.c_str(), &ret);

    ret = 0;
    op.BindWindow(static_cast<long>(reinterpret_cast<intptr_t>(carrier.hwnd())), L"dx.d3d9", L"dx", L"dx", 0, &ret);
    if (ret != 1) {
        // 判「按需加载」的前提是注入通路本身通。安全软件按进程映像路径拦截跨进程注入
        // （本仓库 D:\ 盘宿主实测，见 docs/CHANGELOG.md 第六十四批）时，载体进程里**一个**
        // 模块都没有被加载过——此时失败与 ensure_render_modules / load_dinput_vtables
        // 无关，不能记在这两个函数头上。用模块表区分：d3d9/dinput8 都没出现才是被拦。
        const bool has_d3d9 = TargetHasModule(target_pid, L"d3d9.dll");
        const bool has_dinput8 = TargetHasModule(target_pid, L"dinput8.dll");
        if (!has_d3d9 && !has_dinput8) {
            GTEST_SKIP() << "跨进程注入被拦截（载体里 d3d9/dinput8 均未加载），按需加载判据不成立";
        }
        // 按需加载判据已部分或全部发生，但绑定仍失败；记录两侧真实模块状态，避免只看到 ret != 1。
        ADD_FAILURE() << "按需加载后绑定失败：d3d9=" << has_d3d9 << " dinput8=" << has_dinput8
                      << " bind_ret=" << ret;
    }
    ASSERT_EQ(ret, 1L) << "目标尚未加载 d3d9.dll / dinput8.dll 时也必须能绑上（按需加载兜底）";

    // 绑定后再看一次模块表：两个库都必须已经**在目标进程里**。这是"真的加载了"的硬证据 ——
    // 少了它，bind=1 有可能只是走了别的旁路，用例会变成恒真的摆设。
    EXPECT_TRUE(TargetHasModule(target_pid, L"d3d9.dll"))
        << "display 侧按需加载没有发生（ensure_render_modules 未生效）";
    EXPECT_TRUE(TargetHasModule(target_pid, L"dinput8.dll"))
        << "input 侧按需加载没有发生（load_dinput_vtables 未生效）";

    ret = 0;
    op.UnBindWindow(&ret);
}

} // namespace
