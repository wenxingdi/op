#include "ProcessMemory.h"

#include "OpMemoryEx.h"

#include "../base/JsonUtils.h"

#include <Windows.h>
#include <psapi.h>

// 共享 onnx 分支的 CMake 不链系统库，按需 pragma 补链（同 OpCrypto 先例）。
#pragma comment(lib, "psapi.lib")

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <map>
#include <mutex>
#include <sstream>
#include <vector>

namespace op {

namespace {

template <typename T> T pop_back_value(vector<T> &items) {
    T value = items.back();
    items.pop_back();
    return value;
}

wstring bytesToWide(const vector<uchar> &bin, UINT cp) {
    if (bin.empty())
        return L"";
    const int len =
        ::MultiByteToWideChar(cp, 0, reinterpret_cast<LPCCH>(bin.data()), static_cast<int>(bin.size()), nullptr, 0);
    if (len <= 0)
        return L"";
    wstring out(len, L'\0');
    ::MultiByteToWideChar(cp, 0, reinterpret_cast<LPCCH>(bin.data()), static_cast<int>(bin.size()), &out[0], len);
    return out;
}

vector<uchar> wideToBytes(const wstring &text, UINT cp, bool nullTerminated) {
    const int len = ::WideCharToMultiByte(cp, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (len <= 0)
        return {};
    vector<uchar> bin(static_cast<size_t>(len));
    ::WideCharToMultiByte(cp, 0, text.c_str(), -1, reinterpret_cast<LPSTR>(bin.data()), len, nullptr, nullptr);
    if (!nullTerminated && !bin.empty() && bin.back() == 0)
        bin.pop_back();
    return bin;
}

wstring decodeUnicodeBytes(const vector<uchar> &bin) {
    if (bin.size() < sizeof(wchar_t))
        return L"";
    const size_t chars = bin.size() / sizeof(wchar_t);
    wstring out(chars, L'\0');
    memcpy(&out[0], bin.data(), chars * sizeof(wchar_t));
    const size_t z = out.find(L'\0');
    if (z != wstring::npos)
        out.resize(z);
    return out;
}

vector<uchar> encodeUnicodeBytes(const wstring &text) {
    vector<uchar> bin((text.size() + 1) * sizeof(wchar_t));
    if (!text.empty())
        memcpy(bin.data(), text.c_str(), text.size() * sizeof(wchar_t));
    return bin;
}

size_t trimNullByteLength(const vector<uchar> &bin, size_t charWidth) {
    if (charWidth == 0 || bin.empty())
        return 0;
    for (size_t i = 0; i + charWidth <= bin.size(); i += charWidth) {
        bool zero = true;
        for (size_t j = 0; j < charWidth; ++j) {
            if (bin[i + j] != 0) {
                zero = false;
                break;
            }
        }
        if (zero)
            return i;
    }
    return bin.size();
}

bool address_has_operator(const wstring &address) {
    for (wchar_t c : address) {
        if (c == L'+' || c == L'-' || c == L'*' || c == L'/')
            return true;
    }
    return false;
}

// ===== 远程句柄缓存（提效 4，2026-11-26）=====
// 背景：ProcessMemory 实例是每次 API 调用临时构造的（OpMemory.cpp 的 memory_call），
// 而每次 prepare_process 都走 BlackBone Attach = Detach(CloseHandle) + OpenProcess。
// 汇编循环里连续 patch（上千次 ReadInt/WriteInt）就有上千次句柄往返。
// 做法：全局缓存 pid → 常驻 Process（OpenProcess 句柄），默认关、显式开启；
//   校验 = 10s 空闲 TTL + GetProcessTimes 创建时间比对（防 pid 复用指向新进程）；
//   BlackBone ProcessModules::GetModule 自带缓存校验+重枚举，长驻不会拿到过期模块表。
// 安全：Disable/Clear 时统一 Detach 释放；容量 8 个 + 最久未用淘汰，句柄泄漏面有界。
namespace {

struct MemHandleCacheEntry {
    std::shared_ptr<blackbone::Process> proc;
    FILETIME create_time{}; // GetProcessTimes 的 creation time
    std::chrono::steady_clock::time_point last_use{};
};

std::mutex g_mem_handle_cache_mutex;
std::map<DWORD, MemHandleCacheEntry> g_mem_handle_cache;
std::atomic<bool> g_mem_handle_cache_enabled{false};
std::atomic<long> g_mem_handle_cache_hits{0};
std::atomic<long> g_mem_handle_cache_misses{0};
constexpr std::chrono::seconds kMemHandleCacheTtl{10};
constexpr size_t kMemHandleCacheMaxEntries = 8;

bool read_creation_time(blackbone::Process &proc, FILETIME *ft) {
    if (!ft)
        return false;
    FILETIME exit_time{}, kernel_time{}, user_time{};
    return GetProcessTimes(proc.core().handle(), ft, &exit_time, &kernel_time, &user_time) != FALSE;
}

void detach_and_erase(std::map<DWORD, MemHandleCacheEntry>::iterator it) {
    if (it->second.proc)
        it->second.proc->Detach();
    g_mem_handle_cache.erase(it);
}

} // namespace

size_t parse_hex_word(const wstring &num) {
    if (num.empty())
        return 0;
    wchar_t *end = nullptr;
    const unsigned long long v = wcstoull(num.c_str(), &end, 16);
    if (end == num.c_str())
        return 0;
#if defined(_WIN64)
    return static_cast<size_t>(v);
#else
    return static_cast<size_t>(static_cast<unsigned long>(v));
#endif
}

size_t do_op_ptr(size_t a, size_t b, wchar_t op) {
    switch (op) {
    case L'+':
        return a + b;
    case L'-':
        return a - b;
    case L'*':
        return a * b;
    case L'/':
        return b ? a / b : 0;
    default:
        return 0;
    }
}

wstring normalize_hex(const wstring &hex) {
    wstring out;
    out.reserve(hex.size());
    for (wchar_t c : hex) {
        if ((c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'F') || (c >= L'a' && c <= L'f'))
            out.push_back(static_cast<wchar_t>(towupper(c)));
    }
    return out;
}

wstring toUpperHex(uintptr_t value) {
    std::wstringstream out;
    out << std::uppercase << std::hex << value;
    return out.str();
}

} // namespace

void ProcessMemory::SetHandleCacheEnabled(bool on) {
    g_mem_handle_cache_enabled.store(on, std::memory_order_release);
    if (!on)
        ClearHandleCache();
}

bool ProcessMemory::HandleCacheEnabled() {
    return g_mem_handle_cache_enabled.load(std::memory_order_acquire);
}

long ProcessMemory::HandleCacheHits() {
    return g_mem_handle_cache_hits.load(std::memory_order_relaxed);
}

long ProcessMemory::HandleCacheMisses() {
    return g_mem_handle_cache_misses.load(std::memory_order_relaxed);
}

void ProcessMemory::ClearHandleCache() {
    std::lock_guard<std::mutex> lk(g_mem_handle_cache_mutex);
    for (auto it = g_mem_handle_cache.begin(); it != g_mem_handle_cache.end();) {
        if (it->second.proc)
            it->second.proc->Detach();
        it = g_mem_handle_cache.erase(it);
    }
}

// 命中返回缓存的 Process；未命中/过期/pid 复用时重新 Attach 并灌入缓存；
// OpenProcess 失败返回 nullptr（调用方回落到逐次 Attach 旧路径，行为不变）。
std::shared_ptr<blackbone::Process> attach_handle_cached(DWORD pid) {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lk(g_mem_handle_cache_mutex);

    if (const auto it = g_mem_handle_cache.find(pid); it != g_mem_handle_cache.end()) {
        MemHandleCacheEntry &entry = it->second;
        const bool expired = now - entry.last_use > kMemHandleCacheTtl;
        FILETIME now_ct{};
        const bool same_process =
            !expired && entry.proc && read_creation_time(*entry.proc, &now_ct) &&
            CompareFileTime(&now_ct, &entry.create_time) == 0;
        if (same_process) {
            entry.last_use = now;
            ++g_mem_handle_cache_hits;
            return entry.proc;
        }
        // 进程已退出被复用 / TTL 到期：释放旧句柄后走下方重新 Attach
        detach_and_erase(it);
    }

    ++g_mem_handle_cache_misses;

    // 容量：满则淘汰最久未用条目
    if (g_mem_handle_cache.size() >= kMemHandleCacheMaxEntries) {
        auto oldest = std::min_element(g_mem_handle_cache.begin(), g_mem_handle_cache.end(),
                                       [](const auto &a, const auto &b) { return a.second.last_use < b.second.last_use; });
        if (oldest != g_mem_handle_cache.end())
            detach_and_erase(oldest);
    }

    auto proc = std::make_shared<blackbone::Process>();
    if (proc->Attach(pid) < 0)
        return nullptr;
    FILETIME ct{};
    if (!read_creation_time(*proc, &ct)) {
        proc->Detach();
        return nullptr;
    }
    MemHandleCacheEntry entry;
    entry.proc = proc;
    entry.create_time = ct;
    entry.last_use = now;
    g_mem_handle_cache.emplace(pid, std::move(entry));
    return proc;
}

namespace {

int get_op_prior(wchar_t op) {
    if (op == L'+' || op == L'-')
        return 0;
    if (op == L'*' || op == L'/')
        return 1;
    return 2;
}

bool is_op(wchar_t op) {
    return op == L'+' || op == L'-' || op == L'*' || op == L'/';
}

// like AA+BB+DD-CC*cc. Use size_t so x64 absolute addresses parse correctly.
size_t stringcompute(const wchar_t *s) {
    if (!s || !*s)
        return 0;
    wstring num;
    vector<size_t> ns;
    vector<wchar_t> os;
    while (true) {
        if (*s && !is_op(*s)) {
            num.push_back(*s++);
            continue;
        }

        if (!num.empty()) {
            ns.push_back(parse_hex_word(num));
            num.clear();
        }

        if (*s == 0)
            break;

        if (ns.empty()) {
            os.push_back(*s++);
            continue;
        }

        if (!os.empty()) {
            const wchar_t pending = os.back();
            if (get_op_prior(pending) >= get_op_prior(*s)) {
                const size_t num2 = pop_back_value(ns);
                const size_t num1 = pop_back_value(ns);
                const wchar_t popped = pop_back_value(os);
                ns.push_back(do_op_ptr(num1, num2, popped));
                continue;
            }
        }

        os.push_back(*s++);
    }

    while (!os.empty()) {
        if (ns.size() < 2)
            break;
        const size_t num2 = pop_back_value(ns);
        const size_t num1 = pop_back_value(ns);
        const wchar_t popped = pop_back_value(os);
        ns.push_back(do_op_ptr(num1, num2, popped));
    }

    if (ns.empty())
        return 0;
    return ns.back();
}

} // namespace

ProcessMemory::ProcessMemory() {
}

ProcessMemory::~ProcessMemory() {
}

long ProcessMemory::WriteData(HWND hwnd, const wstring &address, const wstring &data, LONG size) {
    if (size <= 0 || !checkaddress(address))
        return 0;
    // size 超出 data 实际字节数时按大漠兼容行为补零写入，但静默补零容易掩盖
    // 用户 size 手滑（多写一位就往目标进程写一串 0），这里必须留痕。
    const size_t available = normalize_hex(data).size() / 2;
    if (static_cast<size_t>(size) > available)
        setlog(L"WriteData: size=%ld 超出数据实际字节 %zu，不足部分补零写入", size, available);
    vector<uchar> bin;
    hex2bins(bin, data, size);
    return WriteRaw(hwnd, address, bin.data(), bin.size()) ? 1 : 0;
}

wstring ProcessMemory::ReadData(HWND hwnd, const wstring &address, LONG size) {
    if (size <= 0 || !checkaddress(address))
        return L"";
    vector<uchar> bin(static_cast<size_t>(size));
    wstring hex;
    if (!ReadRaw(hwnd, address, bin.data(), bin.size()))
        return L"";
    bin2hexs(bin, hex);
    return hex;
}

bool ProcessMemory::ReadRaw(HWND hwnd, const wstring &address, void *buf, size_t size) {
    if (!buf || size == 0 || !checkaddress(address))
        return false;
    if (!prepare_process(hwnd))
        return false;
    const size_t addr = str2address(address);
    if (addr == 0)
        return false;
    return mem_read(buf, addr, size);
}

bool ProcessMemory::WriteRaw(HWND hwnd, const wstring &address, const void *buf, size_t size) {
    if (!buf || size == 0 || !checkaddress(address))
        return false;
    if (!prepare_process(hwnd))
        return false;
    const size_t addr = str2address(address);
    if (addr == 0)
        return false;
    return mem_write(addr, const_cast<void *>(buf), size);
}

size_t ProcessMemory::IntTypeSize(long type) {
    switch (type) {
    case 1:
    case 5:
        return 2;
    case 2:
    case 6:
        return 1;
    case 3:
        return 8;
    case 0:
    case 4:
    default:
        return 4;
    }
}

bool ProcessMemory::ReadInt(HWND hwnd, const wstring &address, long type, int64_t *value) {
    if (value)
        *value = 0;
    if (!value)
        return false;

    const size_t sz = IntTypeSize(type);
    vector<uchar> bin(sz);
    if (!ReadRaw(hwnd, address, bin.data(), sz))
        return false;

    switch (type) {
    case 2:
        *value = static_cast<int64_t>(static_cast<int8_t>(bin[0]));
        break;
    case 6:
        *value = static_cast<int64_t>(bin[0]);
        break;
    case 1: {
        int16_t v = 0;
        memcpy(&v, bin.data(), sizeof(v));
        *value = v;
        break;
    }
    case 5: {
        uint16_t v = 0;
        memcpy(&v, bin.data(), sizeof(v));
        *value = static_cast<int64_t>(v);
        break;
    }
    case 3: {
        int64_t v = 0;
        memcpy(&v, bin.data(), sizeof(v));
        *value = v;
        break;
    }
    case 4: {
        uint32_t v = 0;
        memcpy(&v, bin.data(), sizeof(v));
        *value = static_cast<int64_t>(v);
        break;
    }
    case 0:
    default: {
        int32_t v = 0;
        memcpy(&v, bin.data(), sizeof(v));
        *value = static_cast<int64_t>(v);
        break;
    }
    }
    return true;
}

int64_t ProcessMemory::ReadInt(HWND hwnd, const wstring &address, long type) {
    int64_t value = 0;
    ReadInt(hwnd, address, type, &value);
    return value;
}

long ProcessMemory::WriteInt(HWND hwnd, const wstring &address, long type, int64_t value) {
    const size_t sz = IntTypeSize(type);
    vector<uchar> bin(sz);
    switch (type) {
    case 2:
        bin[0] = static_cast<uchar>(static_cast<int8_t>(value));
        break;
    case 6:
        bin[0] = static_cast<uchar>(value);
        break;
    case 1: {
        const int16_t v = static_cast<int16_t>(value);
        memcpy(bin.data(), &v, sizeof(v));
        break;
    }
    case 5: {
        const uint16_t v = static_cast<uint16_t>(value);
        memcpy(bin.data(), &v, sizeof(v));
        break;
    }
    case 3:
        memcpy(bin.data(), &value, sizeof(value));
        break;
    case 4: {
        const uint32_t v = static_cast<uint32_t>(value);
        memcpy(bin.data(), &v, sizeof(v));
        break;
    }
    case 0:
    default: {
        const int32_t v = static_cast<int32_t>(value);
        memcpy(bin.data(), &v, sizeof(v));
        break;
    }
    }
    return WriteRaw(hwnd, address, bin.data(), sz) ? 1 : 0;
}

bool ProcessMemory::ReadFloat(HWND hwnd, const wstring &address, float *value) {
    if (value)
        *value = 0.0f;
    if (!value)
        return false;
    return ReadRaw(hwnd, address, value, sizeof(*value));
}

float ProcessMemory::ReadFloat(HWND hwnd, const wstring &address) {
    float value = 0.0f;
    ReadFloat(hwnd, address, &value);
    return value;
}

long ProcessMemory::WriteFloat(HWND hwnd, const wstring &address, float value) {
    return WriteRaw(hwnd, address, &value, sizeof(value)) ? 1 : 0;
}

bool ProcessMemory::ReadDouble(HWND hwnd, const wstring &address, double *value) {
    if (value)
        *value = 0.0;
    if (!value)
        return false;
    return ReadRaw(hwnd, address, value, sizeof(*value));
}

double ProcessMemory::ReadDouble(HWND hwnd, const wstring &address) {
    double value = 0.0;
    ReadDouble(hwnd, address, &value);
    return value;
}

long ProcessMemory::WriteDouble(HWND hwnd, const wstring &address, double value) {
    return WriteRaw(hwnd, address, &value, sizeof(value)) ? 1 : 0;
}

wstring ProcessMemory::ReadString(HWND hwnd, const wstring &address, long type, long len) {
    const long maxAuto = 4096;
    // 显式 len 原本无上限（len=10 亿会一次分配 ~1GB），截断到 16MB 并留痕。
    const long kMaxExplicit = 16 * 1024 * 1024;
    long readLen = len > 0 ? len : maxAuto;
    if (len > kMaxExplicit) {
        setlog(L"ReadString: len=%ld 超上限，截断为 %ld", len, kMaxExplicit);
        readLen = kMaxExplicit;
    }
    if (readLen <= 0)
        return L"";
    vector<uchar> bin(static_cast<size_t>(readLen));
    if (!ReadRaw(hwnd, address, bin.data(), bin.size()))
        return L"";

    if (len <= 0) {
        // Auto-length reads stop at the first null character in the selected encoding.
        const size_t byteWidth = (type == 1) ? sizeof(wchar_t) : 1;
        const size_t used = trimNullByteLength(bin, byteWidth);
        bin.resize(used);
    }

    switch (type) {
    case 1:
        return decodeUnicodeBytes(bin);
    case 2:
        return bytesToWide(bin, CP_UTF8);
    case 0:
    default:
        return bytesToWide(bin, CP_ACP);
    }
}

long ProcessMemory::WriteString(HWND hwnd, const wstring &address, long type, const wstring &value) {
    vector<uchar> bin;
    // type follows the historical DM convention: 0=ACP/GBK, 1=UTF-16, 2=UTF-8.
    switch (type) {
    case 1:
        bin = encodeUnicodeBytes(value);
        break;
    case 2:
        bin = wideToBytes(value, CP_UTF8, true);
        break;
    case 0:
    default:
        bin = wideToBytes(value, CP_ACP, true);
        break;
    }
    if (bin.empty())
        return 0;
    return WriteRaw(hwnd, address, bin.data(), bin.size()) ? 1 : 0;
}

bool ProcessMemory::prepare_process(HWND hwnd) {
    _hwnd = hwnd;
    _active_proc = nullptr;
    _attached.reset();
    if (!_hwnd) {
        // 切回"读写当前进程"模式：立即释放之前附加的远程进程句柄
        // （否则旧 BlackBone 句柄会保持打开直到下次 Attach 或析构）
        _proc.Detach();
        return true;
    }
    if (!::IsWindow(hwnd))
        return false;

    DWORD pid = 0;
    ::GetWindowThreadProcessId(hwnd, &pid);

    // 提效 4：句柄缓存命中时复用全局常驻 Process，跳过每次 Attach 的
    // OpenProcess/CloseHandle 往返；未命中/失败回落逐次 Attach（行为同旧）。
    if (HandleCacheEnabled()) {
        if (auto cached = attach_handle_cached(pid)) {
            _attached = std::move(cached);
            _active_proc = _attached.get();
            return true;
        }
    }

    // BlackBone Process::Attach 内部先 Detach 旧进程再 Open 新进程，
    // 切换窗口句柄不会泄漏旧进程对象。
    if (_proc.Attach(pid) < 0) {
        setlog(L"prepare_process: BlackBone Attach pid=%lu 失败", pid);
        return false;
    }
    _active_proc = &_proc;
    return true;
}

bool ProcessMemory::mem_read(void *dst, size_t src, size_t size) {
    if (!dst || size == 0)
        return false;
    if (_hwnd) {
        return _active_proc->memory().Read(src, size, dst) >= 0;
    }
    SIZE_T read = 0;
    return ::ReadProcessMemory(::GetCurrentProcess(), reinterpret_cast<LPCVOID>(src), dst, size, &read) && read == size;
}

bool ProcessMemory::mem_write(size_t dst, void *src, size_t size) {
    if (!src || size == 0)
        return false;
    if (_hwnd) {
        return _active_proc->memory().Write(dst, size, src) >= 0;
    }
    SIZE_T written = 0;
    return ::WriteProcessMemory(::GetCurrentProcess(), reinterpret_cast<LPVOID>(dst), src, size, &written) &&
           written == size;
}

bool ProcessMemory::checkaddress(const wstring &address) {
    vector<wchar_t> sk;
    auto p = address.data();
    while (*p) {
        if (*p == L'[') {
            sk.push_back(*p);
        } else if (*p == L']') {
            if (sk.empty())
                return false;
            sk.pop_back();
        }
        p++;
    }
    return sk.empty();
}

// 模块名口径 —— 本文件三条查询路径（loader / BlackBone 模块表 / EnumProcessModules）
// **必须**共用这一个函数，否则同一个 API 换个 hwnd 就给出不同结果。
//
// 规则：省略扩展名时按 **.dll** 补全。
//
// 各路径的原始语义差异（2026-12-13 实测）：
//   · 本进程 ::GetModuleHandleW —— loader 语义，自己会先试 `.dll` 再试 `.exe`，宽松；
//   · BlackBone ProcessModules::GetModule / GetExport —— 拿 `_modules` 的 (精确名, 架构)
//     作 key 查 map，**不补后缀**；
//   · EnumProcessModules + GetModuleBaseNameW —— 返回磁盘上的真实文件名，调用方
//     `_wcsicmp` 精确比较，**不补后缀**。
// 于是 `kernel32` 在 hwnd=0 的 GetModuleBaseAddr 正常，在 GetModuleSize 和远程
// GetModuleBaseAddr 上全是 0/空。
//
// ⚠ 不能写成"先查原名，失败再补后缀重试"：BlackBone 在**同一个 Process 实例**上，
//   第一次 GetExport/GetModule 失败之后，紧接着用正确的全名重试**仍然失败**
//   （内部状态被污染的黑盒现象，2026-12-13 两次实测皆空）。只能首次查询前拼对。
//
// 代价：扩展名不是 .dll 的模块（.exe/.sys/.cpl…）必须传全名。带导出表或需要
// 查询 SizeOfImage 的 .exe 极罕见，op 自身与系统库都在 .dll 里。
static wstring normalize_module_name(const wstring &module) {
    return module.find(L'.') == wstring::npos ? module + L".dll" : module;
}

size_t ProcessMemory::str2address(const wstring &caddress) {
    wstring address = caddress;
    if (!checkaddress(address))
        return 0;

    vector<size_t> sk;
    size_t idx1 = address.find(L'<');
    size_t idx2 = address.find(L'>');
    if (idx1 != wstring::npos && idx2 != wstring::npos && idx1 < idx2) {
        // 口径统一：`<kernel32>` 与 `<kernel32.dll>` 必须等价（远程分支不补后缀）。
        auto mod_name = normalize_module_name(address.substr(idx1 + 1, idx2 - idx1 - 1));
        HMODULE hmod = NULL;
        if (_hwnd == 0)
            hmod = ::GetModuleHandleW(mod_name.data());
        else {
            auto mptr = _active_proc->modules().GetModule(mod_name);
            if (mptr)
                hmod = (HMODULE)mptr->baseAddress;
        }
        if (hmod == NULL) {
            setlog(L"str2address: 模块 <%s> 未找到", mod_name.c_str());
            return 0;
        }
        address.replace(idx1, idx2 - idx1 + 1, toUpperHex(reinterpret_cast<uintptr_t>(hmod)));
    }
    for (size_t i = 0; i < address.size();) {
        if (address[i] == L'[')
            sk.push_back(i);
        if (address[i] == L']') {
            idx1 = pop_back_value(sk);
            idx2 = i;
            auto sad = address.substr(idx1 + 1, idx2 - idx1 - 1);
            size_t src = stringcompute(sad.data());
            size_t next;
            if (!mem_read(&next, src, sizeof(size_t)) || next == 0)
                return 0;
            address.replace(idx1, idx2 - idx1 + 1, toUpperHex(next));
            i = idx1;
        }
        ++i;
    }
    if (address.find(L'[') == wstring::npos && !address_has_operator(address))
        return parse_hex_word(address);
    return stringcompute(address.data());
}

void ProcessMemory::hex2bins(vector<uchar> &bin, const wstring &hex, size_t size) {
    const wstring clean = normalize_hex(hex);
    const size_t available = clean.size() / 2;
    const size_t write_bytes = size > 0 ? size : available;
    bin.resize(write_bytes);
    ZeroMemory(bin.data(), bin.size());
    const size_t copy_bytes = available < write_bytes ? available : write_bytes;
    for (size_t i = 0; i < copy_bytes; ++i) {
        const int hi = hex2bin(clean[i * 2]);
        const int lo = hex2bin(clean[i * 2 + 1]);
        bin[i] = static_cast<uchar>((hi << 4) | lo);
    }
}

void ProcessMemory::bin2hexs(const vector<uchar> &bin, wstring &hex) {
    hex.reserve(bin.size() * 2);
    hex.clear();
    for (size_t i = 0; i < bin.size(); ++i) {
        int ans = bin2hex(bin[i]);
        hex.push_back(ans >> 8);
        hex.push_back(ans & 0xff);
    }
}

namespace {

// 解析特征码：去空白后按字节对解析，"??"（或 "? " 组合的两个问号）为通配，其余须为十六进制对。
// 返回 false 表示格式非法（空串/奇数长度/含非十六进制且非问号字符）。
bool is_hex_char(wchar_t c) {
    return (c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'F') || (c >= L'a' && c <= L'f');
}

bool parse_pattern(const wstring &pattern, vector<uchar> &bytes, vector<uchar> &mask) {
    wstring clean;
    clean.reserve(pattern.size());
    for (wchar_t c : pattern) {
        if (c == L' ' || c == L'\t' || c == L',')
            continue;
        clean.push_back(c);
    }
    if (clean.empty() || clean.size() % 2 != 0)
        return false;
    const size_t n = clean.size() / 2;
    bytes.assign(n, 0);
    mask.assign(n, 0);
    for (size_t i = 0; i < n; ++i) {
        const wchar_t c0 = clean[i * 2];
        const wchar_t c1 = clean[i * 2 + 1];
        if (c0 == L'?' && c1 == L'?')
            continue; // 通配字节：mask 保持 0
        if (!is_hex_char(c0) || !is_hex_char(c1))
            return false;
        const int hi = hex2bin(towupper(c0));
        const int lo = hex2bin(towupper(c1));
        bytes[i] = static_cast<uchar>((hi << 4) | lo);
        mask[i] = 1;
    }
    return true;
}

// 解析 "start-end" 十六进制范围；空串 = [0, UINTPTR_MAX]。
bool parse_range(const wstring &range, uintptr_t &begin, uintptr_t &end) {
    begin = 0;
    end = UINTPTR_MAX;
    if (range.empty())
        return true;
    const size_t dash = range.find(L'-');
    if (dash == wstring::npos)
        return false;
    const wstring lo = range.substr(0, dash);
    const wstring hi = range.substr(dash + 1);
    if (!lo.empty())
        begin = static_cast<uintptr_t>(parse_hex_word(lo));
    if (!hi.empty())
        end = static_cast<uintptr_t>(parse_hex_word(hi));
    return end >= begin;
}

bool region_is_readable(const MEMORY_BASIC_INFORMATION &mbi) {
    if (mbi.State != MEM_COMMIT)
        return false;
    const DWORD p = mbi.Protect & 0xFF;
    switch (p) {
    case PAGE_READONLY:
    case PAGE_READWRITE:
    case PAGE_WRITECOPY:
    case PAGE_EXECUTE_READ:
    case PAGE_EXECUTE_READWRITE:
    case PAGE_EXECUTE_WRITECOPY:
        return true;
    default:
        return false; // PAGE_NOACCESS / PAGE_GUARD / PAGE_EXECUTE（不可读）
    }
}

// 在 buf 内按 step 扫描特征码；anchor 为首个非通配字节下标（调用前已保证存在）。
// 候选起点 i 的范围 [0, buf_size-m]；anchor 字节位于 i+anchor，memchr 只在该窗口内找锚。
void scan_chunk(const uchar *buf, size_t buf_size, const vector<uchar> &bytes, const vector<uchar> &mask,
                size_t anchor, size_t step, vector<uintptr_t> &hits, uintptr_t chunk_base, size_t max_results) {
    const size_t m = bytes.size();
    if (buf_size < m)
        return;
    const uchar anchor_byte = bytes[anchor];
    const size_t start_hi = buf_size - m; // 特征码起点的最后一个合法下标
    for (size_t i = 0; i <= start_hi && hits.size() < max_results; i += step) {
        const size_t from = i + anchor;
        const uchar *p =
            static_cast<const uchar *>(memchr(buf + from, anchor_byte, start_hi - i + 1));
        if (!p)
            break;
        const size_t cand = static_cast<size_t>(p - buf) - anchor; // 锚点对应的候选起点
        // memchr 是"跳着找最近锚点"，会直接落在任意偏移上（2026-12-13 修）。
        // 若不把候选起点拉回 step 网格，step 参数形同虚设：实测 step=8 时
        // 奇偏移 0x2A1 处的命中照样被返回。这里把 i 退到候选所在网格点，
        // 由循环的 i += step 推进到下一个网格点继续（cand 非网格点 ⇒ 下一点必 > cand，
        // 不会与本次锚点重复命中而死循环）。
        if (step > 1 && (cand % step) != 0) {
            i = (cand / step) * step;
            continue;
        }
        i = cand; // i 回到特征码起点，末尾 i+=step 推进
        bool ok = true;
        for (size_t j = 0; j < m; ++j) {
            if (mask[j] && buf[i + j] != bytes[j]) {
                ok = false;
                break;
            }
        }
        if (ok)
            hits.push_back(chunk_base + i);
    }
}

} // namespace

wstring ProcessMemory::FindData(HWND hwnd, const wstring &range, const wstring &pattern, long step, long max_results) {
    const size_t kDefaultMax = 1024;
    const size_t kMaxPattern = 256;
    const size_t kChunk = 16 * 1024 * 1024;

    vector<uchar> bytes, mask;
    if (!parse_pattern(pattern, bytes, mask) || bytes.empty() || bytes.size() > kMaxPattern) {
        setlog(L"FindData: 非法特征码（空/奇数长度/超 %zu 字节/含非十六进制字符）", kMaxPattern);
        return L"";
    }
    size_t anchor = 0;
    while (anchor < mask.size() && !mask[anchor])
        ++anchor;
    if (anchor == mask.size())
        return L""; // 全通配无意义
    if (step <= 0)
        step = 1;
    const size_t max_hits = max_results > 0 ? static_cast<size_t>(max_results) : kDefaultMax;

    uintptr_t range_begin = 0, range_end = UINTPTR_MAX;
    if (!parse_range(range, range_begin, range_end)) {
        setlog(L"FindData: 非法范围 \"%s\"（应为 \"start-end\" 十六进制，且 end>=begin）", range.c_str());
        return L"";
    }

    // 搜索独立走 OpenProcess/VirtualQueryEx，不经 BlackBone（枚举与分块读只需 VM_READ）。
    HANDLE proc = ::GetCurrentProcess();
    HANDLE opened = NULL;
    DWORD pid = 0;
    if (hwnd) {
        if (!::IsWindow(hwnd)) {
            setlog(L"FindData: 无效窗口句柄 %p", hwnd);
            return L"";
        }
        ::GetWindowThreadProcessId(hwnd, &pid);
        opened = ::OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
        if (!opened) {
            setlog(L"FindData: OpenProcess pid=%lu 失败，错误 %lu", pid, ::GetLastError());
            return L"";
        }
        proc = opened;
    }

    vector<uintptr_t> hits;
    // 缓冲区按范围实际大小 lazy 分配（原实现无条件预分配 16MB，搜小范围也是 16MB）。
    size_t chunk_cap = kChunk;
    if (range_end - range_begin < kChunk)
        chunk_cap = static_cast<size_t>(range_end - range_begin) + 1;
    // +kMaxPattern：下面为避免跨块漏检会多读 m-1 字节（m=特征码长度，最大 kMaxPattern），
    // 缓冲区必须留出这段重叠余量。原来只分配 chunk_cap，在**搜索范围小于 16MB 且特征码
    // 长度大于 1** 时会写越界（ReadProcessMemory 把 m-1 字节写到堆尾之外）——
    // 类型化搜索的用例几乎全是"小范围 + 4/8 字节特征码"，正好踩中，故一并修掉。
    vector<uchar> chunk(chunk_cap + kMaxPattern);
    uintptr_t addr = range_begin;
    while (addr <= range_end && hits.size() < max_hits) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (::VirtualQueryEx(proc, reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) != sizeof(mbi))
            break;
        if (mbi.State == MEM_FREE && mbi.RegionSize == 0)
            break;
        const uintptr_t region_base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t region_end = region_base + static_cast<uintptr_t>(mbi.RegionSize) - 1;
        if (region_end < range_begin) { // 整个区域在范围之前
            addr = region_end + 1;
            continue;
        }
        if (region_base > range_end)
            break;
        const uintptr_t scan_lo_save = region_base > range_begin ? region_base : range_begin;
        if (scan_lo_save > range_end)
            break;
        if (region_is_readable(mbi)) {
            const uintptr_t scan_lo = scan_lo_save;
            const uintptr_t scan_hi = region_end < range_end ? region_end : range_end;
            uintptr_t cur = scan_lo;
            while (cur <= scan_hi && hits.size() < max_hits) {
                const uintptr_t remain = scan_hi - cur + 1;
                const size_t want = remain > chunk_cap ? chunk_cap : static_cast<size_t>(remain);
                SIZE_T got = 0;
                // 末尾多读 m-1 字节，避免跨块特征码漏检（读失败则按精确长度重试一次）
                size_t want_ext = want + (bytes.size() - 1);
                if (want_ext > remain)
                    want_ext = static_cast<size_t>(remain);
                if (!::ReadProcessMemory(proc, reinterpret_cast<LPCVOID>(cur), chunk.data(), want_ext, &got) ||
                    got < want)
                    break;
                scan_chunk(chunk.data(), got, bytes, mask, anchor, static_cast<size_t>(step), hits, cur, max_hits);
                if (got < want_ext)
                    break; // 区域尾部，读不满说明到头
                cur += want;
            }
        }
        addr = region_end + 1;
        if (addr <= region_base)
            break; // region_end 已触顶（UINTPTR_MAX），防回绕死循环
    }
    if (opened)
        ::CloseHandle(opened);

    wstring out;
    for (size_t i = 0; i < hits.size(); ++i) {
        if (i)
            out.push_back(L'|');
        out += toUpperHex(hits[i]);
    }
    return out;
}

wstring ProcessMemory::GetModuleBaseAddr(HWND hwnd, const wstring &module) {
    if (module.empty())
        return L"";
    if (!prepare_process(hwnd))
        return L"";
    const size_t addr = str2address(L"<" + module + L">");
    if (addr == 0)
        return L"";
    return toUpperHex(addr);
}

// 进程句柄：本进程用伪句柄，远程用 BlackBone Attach 到的句柄（PROCESS_ALL_ACCESS）。
// 调用前必须先 prepare_process。
static HANDLE process_handle_of(const ProcessMemory &mem, HWND hwnd, blackbone::Process &proc) {
    (void)mem;
    return hwnd ? proc.core().handle() : GetCurrentProcess();
}

uint32_t ProcessMemory::GetModuleSize(HWND hwnd, const wstring &module) {
    if (module.empty())
        return 0;
    if (!prepare_process(hwnd))
        return 0;
    // 口径统一：EnumProcessModules 给的是真实文件名，必须精确比较，故先补后缀。
    const wstring lookup = normalize_module_name(module);
    HANDLE hp = process_handle_of(*this, _hwnd, *_active_proc);
    DWORD needed = 0;
    if (!EnumProcessModules(hp, nullptr, 0, &needed) || needed == 0)
        return 0;
    std::vector<HMODULE> mods(needed / sizeof(HMODULE));
    if (!EnumProcessModules(hp, mods.data(), needed, &needed))
        return 0;
    mods.resize(needed / sizeof(HMODULE));
    for (HMODULE mod : mods) {
        wchar_t base_name[MAX_PATH] = {0};
        if (!GetModuleBaseNameW(hp, mod, base_name, MAX_PATH))
            continue;
        if (_wcsicmp(base_name, lookup.c_str()) != 0)
            continue;
        MODULEINFO mi = {};
        if (!GetModuleInformation(hp, mod, &mi, sizeof(mi)))
            return 0;
        return mi.SizeOfImage;
    }
    return 0;
}

std::wstring ProcessMemory::GetModuleInfoList(HWND hwnd) {
    std::wostringstream oss;
    oss << L"{\"ok\":0,\"modules\":[]}";
    if (!prepare_process(hwnd))
        return oss.str();
    HANDLE hp = process_handle_of(*this, _hwnd, *_active_proc);
    DWORD needed = 0;
    if (!EnumProcessModules(hp, nullptr, 0, &needed) || needed == 0)
        return oss.str();
    std::vector<HMODULE> mods(needed / sizeof(HMODULE));
    if (!EnumProcessModules(hp, mods.data(), needed, &needed))
        return oss.str();
    mods.resize(needed / sizeof(HMODULE));

    oss.str(L"");
    oss << L"{\"ok\":1,\"modules\":[";
    bool first = true;
    for (HMODULE mod : mods) {
        wchar_t base_name[MAX_PATH] = {0};
        wchar_t full_path[MAX_PATH] = {0};
        MODULEINFO mi = {};
        if (!GetModuleBaseNameW(hp, mod, base_name, MAX_PATH))
            continue;
        GetModuleFileNameExW(hp, mod, full_path, MAX_PATH);
        if (!GetModuleInformation(hp, mod, &mi, sizeof(mi)))
            continue;
        if (!first)
            oss << L',';
        first = false;
        oss << L"{\"name\":\"" << internal::json::EscapeString(base_name) << L"\",\"path\":\""
            << internal::json::EscapeString(full_path) << L"\",\"base\":\"" << toUpperHex(reinterpret_cast<uintptr_t>(mi.lpBaseOfDll))
            << L"\",\"size\":" << mi.SizeOfImage << L"}";
    }
    oss << L"]}";
    return oss.str();
}

bool ProcessMemory::VirtualProtectEx(HWND hwnd, const wstring &address, size_t size, uint32_t new_protect,
                                     uint32_t *old_protect) {
    if (!old_protect || size == 0)
        return false;
    if (!prepare_process(hwnd))
        return false;
    const size_t addr = str2address(address);
    if (addr == 0)
        return false;
    HANDLE hp = process_handle_of(*this, _hwnd, *_active_proc);
    DWORD oldp = 0;
    if (!::VirtualProtectEx(hp, reinterpret_cast<LPVOID>(addr), size, new_protect, &oldp))
        return false;
    *old_protect = oldp;
    return true;
}

std::wstring ProcessMemory::VirtualAllocEx(HWND hwnd, const wstring &address, size_t size, uint32_t alloc_type,
                                           uint32_t protect) {
    if (size == 0)
        return L"";
    if (!prepare_process(hwnd))
        return L"";
    LPVOID want = nullptr;
    if (!address.empty()) {
        const size_t addr = str2address(address);
        if (addr == 0)
            return L"";
        want = reinterpret_cast<LPVOID>(addr);
    }
    HANDLE hp = process_handle_of(*this, _hwnd, *_active_proc);
    LPVOID out = ::VirtualAllocEx(hp, want, size, alloc_type ? alloc_type : (MEM_COMMIT | MEM_RESERVE),
                                  protect ? protect : PAGE_READWRITE);
    if (!out)
        return L"";
    return toUpperHex(reinterpret_cast<uintptr_t>(out));
}

// ============================ 批次 E（2026-12-10） ============================
// 内存类型化搜索 4 + 进程管理侧 5。
// 类型化搜索**不另写扫描器**：把值序列化成小端特征码后复用 FindData，
// 这样分块/跨块漏检/分页保护/rang 解析全部沿用已验证的实现。

// 目标进程句柄：hwnd=0 用本进程伪句柄，否则用 prepare_process 附上的句柄。
// 与 process_handle_of 同义，但显式接受空指针：hwnd=0 时 _active_proc 就是 nullptr，
// 调用点若写 process_handle_of(*this, _hwnd, *_active_proc) 是在**解引用空指针**（UB），
// 只是那个三目分支恰好不求值参数才没崩。新代码不再沿用这个隐患。
static HANDLE mem_target_handle(HWND hwnd, blackbone::Process *proc) {
    return (hwnd && proc) ? proc->core().handle() : ::GetCurrentProcess();
}

// RTL_USER_PROCESS_PARAMETERS 的前缀（声明到 CommandLine 为止）。
// BlackBone 没有这个结构体，但按自然对齐布局 CommandLine 的偏移是固定的；
// 用 offsetof + static_assert 把它钉死，比在代码里硬编码 0x70 / 0x40 更抗"改一行悄悄错位"。
struct RtlUserProcessParametersPrefix {
    ULONG MaximumLength;
    ULONG Length;
    ULONG Flags;
    ULONG DebugFlags;
    PVOID ConsoleHandle;
    ULONG ConsoleFlags;
    PVOID StandardInput;
    PVOID StandardOutput;
    PVOID StandardError;
    UNICODE_STRING CurrentDirectoryDosPath;
    PVOID CurrentDirectoryHandle;
    UNICODE_STRING DllPath;
    UNICODE_STRING ImagePathName;
    UNICODE_STRING CommandLine;
};
static_assert(offsetof(RtlUserProcessParametersPrefix, CommandLine) == (_WIN64 ? 0x70u : 0x40u),
              "RTL_USER_PROCESS_PARAMETERS.CommandLine 偏移不符，命令行读取会错位");

// ProcessCommandLineInformation（未在 winternl.h 公开的 PROCESSINFOCLASS 值，ntdll 稳定支持）。
static const ULONG kProcessCommandLineInformation = 60;

typedef LONG(NTAPI *NtQueryInformationProcessFn)(HANDLE, ULONG, PVOID, ULONG, PULONG);

// 远程命令行主路径：NtQueryInformationProcess(ProcessCommandLineInformation)。
// 返回的 UNICODE_STRING.Buffer 有两种语义（随系统版本/是否同 bitness 而异）：
//   (a) 内核就地填在**调用方**缓冲区里      —— Buffer 落在 buf 内部
//   (b) 指向**目标进程**地址空间            —— 需要 ReadProcessMemory
// 先按地址是否落在自己缓冲区里区分，避免把 (a) 当成远程地址去读（那会读到目标进程
// 同地址处的无关数据，是"看起来成功、内容是垃圾"的假通过）。
static std::wstring cmdline_via_ntquery(HANDLE proc) {
    HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
    if (!ntdll)
        return std::wstring();
    auto fn = reinterpret_cast<NtQueryInformationProcessFn>(
        reinterpret_cast<void *>(::GetProcAddress(ntdll, "NtQueryInformationProcess")));
    if (!fn)
        return std::wstring();

    std::vector<unsigned char> buf(0x1000, 0);
    ULONG need = 0;
    LONG status = fn(proc, kProcessCommandLineInformation, buf.data(), static_cast<ULONG>(buf.size()), &need);
    if (status < 0) {
        // 缓冲区不够时 ntdll 用 need 带回所需长度；给到 64KB 还不够就放弃（正常命令行远小于此）。
        if (need == 0 || need > 0x10000)
            return std::wstring();
        buf.assign(static_cast<size_t>(need) + 0x100, 0);
        need = 0;
        status = fn(proc, kProcessCommandLineInformation, buf.data(), static_cast<ULONG>(buf.size()), &need);
        if (status < 0)
            return std::wstring();
    }

    const UNICODE_STRING *us = reinterpret_cast<const UNICODE_STRING *>(buf.data());
    if (!us->Buffer || us->Length == 0 || (us->Length % sizeof(wchar_t)) != 0)
        return std::wstring();

    const size_t chars = us->Length / sizeof(wchar_t);
    const unsigned char *lo = buf.data();
    const unsigned char *hi = buf.data() + buf.size();
    const unsigned char *p = reinterpret_cast<const unsigned char *>(us->Buffer);
    if (p >= lo && p + us->Length <= hi) // (a) 就地填写
        return std::wstring(reinterpret_cast<const wchar_t *>(p), chars);

    std::wstring text(chars, L'\0'); // (b) 目标进程地址
    SIZE_T got = 0;
    if (!::ReadProcessMemory(proc, us->Buffer, &text[0], us->Length, &got) || got != us->Length)
        return std::wstring();
    return text;
}

std::wstring ProcessMemory::FindInt(HWND hwnd, const wstring &range, long type, int64_t value, long step,
                                    long max_results) {
    const std::wstring pattern = memex::PatternInt(value, type);
    if (pattern.empty()) {
        setlog(L"FindInt: 非法整数类型 %ld（0=i32 1=i16 2=i8 3=i64 4=u32 5=u16 6=u8）", type);
        return L"";
    }
    return FindData(hwnd, range, pattern, step, max_results);
}

std::wstring ProcessMemory::FindFloat(HWND hwnd, const wstring &range, float value, long step, long max_results) {
    const std::wstring pattern = memex::PatternFloat(value);
    if (pattern.empty()) { // 逻辑上不可能（位模式总是 4 字节），留着防以后改坏
        setlog(L"FindFloat: 特征码序列化失败");
        return L"";
    }
    return FindData(hwnd, range, pattern, step, max_results);
}

std::wstring ProcessMemory::FindDouble(HWND hwnd, const wstring &range, double value, long step, long max_results) {
    const std::wstring pattern = memex::PatternDouble(value);
    if (pattern.empty()) {
        setlog(L"FindDouble: 特征码序列化失败");
        return L"";
    }
    return FindData(hwnd, range, pattern, step, max_results);
}

std::wstring ProcessMemory::FindString(HWND hwnd, const wstring &range, const wstring &value, long type, long step,
                                       long max_results) {
    // 空串必须在入口拒绝：PatternString 对空串返回空串，而空特征码到 FindData 会走
    // "非法特征码"分支返回空串，看上去也"没命中"，但用户意图是"搜空串" ——
    // 这里显式写日志，避免两种完全不同的原因共用同一个空返回值。
    if (value.empty()) {
        setlog(L"FindString: 拒绝空串搜索（空特征码会退化成匹配一切）");
        return L"";
    }
    const std::wstring pattern = memex::PatternString(value, type);
    if (pattern.empty()) {
        setlog(L"FindString: 字符串特征码序列化失败（type=%ld 非法或编码为空）", type);
        return L"";
    }
    return FindData(hwnd, range, pattern, step, max_results);
}

std::wstring ProcessMemory::QueryVirtualRegion(HWND hwnd, const wstring &address) {
    if (!prepare_process(hwnd))
        return L"{\"ok\":0}";
    const size_t addr = str2address(address);
    if (addr == 0) {
        setlog(L"QueryVirtualRegion: 非法地址 \"%s\"", address.c_str());
        return L"{\"ok\":0}";
    }
    HANDLE hp = mem_target_handle(_hwnd, _active_proc);
    MEMORY_BASIC_INFORMATION mbi{};
    if (::VirtualQueryEx(hp, reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) != sizeof(mbi)) {
        setlog(L"QueryVirtualRegion: VirtualQueryEx 地址 %s 失败，错误 %lu", address.c_str(), ::GetLastError());
        return L"{\"ok\":0}";
    }
    std::wostringstream oss;
    oss << L"{\"ok\":1,\"base\":\"" << toUpperHex(reinterpret_cast<uintptr_t>(mbi.BaseAddress)) << L"\",\"size\":"
        << static_cast<unsigned long long>(mbi.RegionSize) << L",\"state\":" << mbi.State << L",\"protect\":"
        << mbi.Protect << L",\"type\":" << mbi.Type << L"}";
    return oss.str();
}

long ProcessMemory::FreeRemoteMemory(HWND hwnd, const wstring &address, size_t size, long free_type) {
    if (!prepare_process(hwnd))
        return 0;
    const size_t addr = str2address(address);
    if (addr == 0) {
        setlog(L"FreeRemoteMemory: 非法地址 \"%s\"", address.c_str());
        return 0;
    }
    HANDLE hp = mem_target_handle(_hwnd, _active_proc);
    DWORD ft = free_type != 0 ? static_cast<DWORD>(free_type) : static_cast<DWORD>(MEM_RELEASE);
    // MEM_RELEASE 是"整块释放"，系统要求 dwSize 必须为 0；调用方传了 size 也按 0 走，
    // 否则必然 ERROR_INVALID_PARAMETER（这里纠正比让调用方踩一遍更省事）。
    if ((ft & MEM_RELEASE) != 0)
        size = 0;
    if (!::VirtualFreeEx(hp, reinterpret_cast<LPVOID>(addr), size, ft)) {
        setlog(L"FreeRemoteMemory: VirtualFreeEx 地址 %s type=0x%lX 失败，错误 %lu", address.c_str(),
               static_cast<unsigned long>(ft), ::GetLastError());
        return 0;
    }
    return 1;
}

std::wstring ProcessMemory::RemoteModuleExportAddr(HWND hwnd, const wstring &module, const std::string &api) {
    if (module.empty() || api.empty()) {
        setlog(L"RemoteModuleExportAddr: 模块名/函数名不能为空");
        return L"";
    }
    if (!prepare_process(hwnd))
        return L"";

    // 模块名口径（本进程 loader / BlackBone / EnumProcessModules 三条路径共用）见
    // normalize_module_name 的定义处注释：省略扩展名按 .dll 补全，且必须首次查询前拼对。
    const wstring lookup = normalize_module_name(module);

    if (!_hwnd) {
        // 本进程直接走 loader：GetModuleHandleW + GetProcAddress，不绕 BlackBone 的 PE 解析。
        HMODULE mod = ::GetModuleHandleW(lookup.c_str());
        if (!mod) {
            setlog(L"RemoteModuleExportAddr: 本进程未加载模块 \"%s\"", lookup.c_str());
            return L"";
        }
        FARPROC proc = ::GetProcAddress(mod, api.c_str());
        if (!proc) {
            setlog(L"RemoteModuleExportAddr: 模块 \"%s\" 无导出 \"%hs\"", lookup.c_str(), api.c_str());
            return L"";
        }
        return toUpperHex(reinterpret_cast<uintptr_t>(proc));
    }

    // 远程：让 BlackBone 解析目标进程的导出表（转发导出会自动追到最终实现）。
    auto exp = _active_proc->modules().GetExport(lookup, api.c_str());
    if (!exp || exp->procAddress == 0) {
        setlog(L"RemoteModuleExportAddr: 目标进程无模块 \"%s\" 或导出 \"%hs\"", lookup.c_str(), api.c_str());
        return L"";
    }
    return toUpperHex(static_cast<uintptr_t>(exp->procAddress));
}

std::wstring ProcessMemory::QueryCommandLine(HWND hwnd) {
    if (!prepare_process(hwnd))
        return L"";
    if (!_hwnd)
        return std::wstring(::GetCommandLineW()); // 本进程：直接问系统，不绕 PEB

    HANDLE hp = mem_target_handle(_hwnd, _active_proc);

    // 主路径：NtQueryInformationProcess(ProcessCommandLineInformation)
    std::wstring text = cmdline_via_ntquery(hp);
    if (!text.empty())
        return text;

    // 退化路径：自己解析 PEB->ProcessParameters->CommandLine。
    // 只有主路径失败（老系统 / 被安全软件拦 NtQIP）才会走到这里，日志要能区分。
    blackbone::_PEB_T<uintptr_t> peb{};
    if (_active_proc->core().peb(&peb) == 0 || peb.ProcessParameters == 0) {
        setlog(L"QueryCommandLine: NtQueryInformationProcess 与 PEB 两条路径均失败");
        return L"";
    }
    RtlUserProcessParametersPrefix params{};
    if (!mem_read(&params, static_cast<size_t>(peb.ProcessParameters), sizeof(params))) {
        setlog(L"QueryCommandLine: 读取 RTL_USER_PROCESS_PARAMETERS 失败");
        return L"";
    }
    const UNICODE_STRING &us = params.CommandLine;
    if (!us.Buffer || us.Length == 0 || (us.Length % sizeof(wchar_t)) != 0) {
        setlog(L"QueryCommandLine: PEB 里的 CommandLine 为空");
        return L"";
    }
    text.assign(us.Length / sizeof(wchar_t), L'\0');
    if (!mem_read(&text[0], reinterpret_cast<size_t>(us.Buffer), us.Length)) {
        setlog(L"QueryCommandLine: 读取命令行字符串失败");
        return L"";
    }
    return text;
}

long ProcessMemory::CanOpenProcessReadWrite(HWND hwnd, long *pid) {
    if (pid)
        *pid = 0;
    DWORD target_pid = 0;
    if (!hwnd) {
        target_pid = ::GetCurrentProcessId(); // 本进程：不开句柄也必然成功
    } else {
        if (!::IsWindow(hwnd)) {
            setlog(L"CanOpenProcessReadWrite: 无效窗口句柄 %p", hwnd);
            return 0;
        }
        ::GetWindowThreadProcessId(hwnd, &target_pid);
        if (target_pid == 0) {
            setlog(L"CanOpenProcessReadWrite: 窗口 %p 取不到 pid", hwnd);
            return 0;
        }
    }
    if (pid)
        *pid = static_cast<long>(target_pid);

    // 只做"能不能开"的探针，句柄立即关掉：本接口不向调用方交付任何 HANDLE。
    HANDLE hp = ::OpenProcess(PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION, FALSE, target_pid);
    if (!hp) {
        setlog(L"CanOpenProcessReadWrite: OpenProcess pid=%lu 失败，错误 %lu", target_pid, ::GetLastError());
        return 0;
    }
    ::CloseHandle(hp);
    return 1;
}

} // namespace op
