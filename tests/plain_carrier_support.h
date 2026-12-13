// plain_carrier.exe 启动器 + 回报文件解析（跨进程用例共用，header-only）。
//
// 与下面两份同名物件的区别：
//   - hook_capture_test.cpp 的 CarrierProcess：图形捕获用，额外拼 --backend，只取 hwnd/pid。
//   - memory_readwrite_test.cpp 的 PlainCarrier：最小版，只取 hwnd。
// 本份是给「跨进程内存/进程 API」用的：还要 marker / mem / self_k32_getproc 三行，
// 且必须等 READY 行落齐再读（那两份靠轮询 hwnd 首行，读到半截文件也能"成功"）。
// 三者有重复，但各自被在跑的用例依赖；合并属于独立清理项，不夹在功能补齐里做。
//
// 回报文件字段（plain_carrier.cpp 写入）：
//   hwnd=0x.. / pid=.. / size=WxH / backend=plain / msaa=0 / dinput=0
//   marker=<测试侧传入的 TOKEN，原样回写>
//   self_k32_getproc=0x..   载体**自己**取到的 kernel32!GetProcAddress 实体地址
//   mem=0x.. / mem_size=..  仅 --memmark 时存在
//   READY                   最后一行

#pragma once

#include <Windows.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <map>
#include <string>
#include <vector>

namespace op_test {

// 大写十六进制、无 0x 前缀 —— 与 op 的地址返回格式（OpFindInt / OpVirtualQueryEx 等）同口径。
inline std::wstring HexU(uintptr_t value) {
    static const wchar_t *digits = L"0123456789ABCDEF";
    std::wstring out;
    bool started = false;
    for (int i = static_cast<int>(sizeof(uintptr_t) * 2) - 1; i >= 0; --i) {
        const unsigned nibble = static_cast<unsigned>((value >> (i * 4)) & 0xF);
        if (nibble || started || i == 0) {
            out.push_back(digits[nibble]);
            started = true;
        }
    }
    return out;
}

// "addr|addr" -> 逐项解析成 uintptr；空串解析成空列表；出现非十六进制字符返回 false。
inline bool SplitHits(const std::wstring &text, std::vector<uintptr_t> &out) {
    out.clear();
    if (text.empty())
        return true;
    size_t start = 0;
    while (start <= text.size()) {
        const size_t bar = text.find(L'|', start);
        const std::wstring token = text.substr(start, bar == std::wstring::npos ? std::wstring::npos : bar - start);
        if (token.empty())
            return false;
        uintptr_t value = 0;
        for (wchar_t c : token) {
            value <<= 4;
            if (c >= L'0' && c <= L'9')
                value |= static_cast<uintptr_t>(c - L'0');
            else if (c >= L'A' && c <= L'F')
                value |= static_cast<uintptr_t>(c - L'A' + 10);
            else
                return false; // 只接受大写十六进制
        }
        out.push_back(value);
        if (bar == std::wstring::npos)
            break;
        start = bar + 1;
    }
    return true;
}

// 搜索范围表达式 "START-END"（含端点，大写十六进制）—— 与 OpFindData 的 addr_range 同口径。
inline std::wstring RangeStr(uintptr_t begin, size_t bytes) {
    return HexU(begin) + L"-" + HexU(begin + bytes - 1);
}

class PlainCarrier {
  public:
    PlainCarrier() = default;
    ~PlainCarrier() { Stop(); }
    PlainCarrier(const PlainCarrier &) = delete;
    PlainCarrier &operator=(const PlainCarrier &) = delete;

    // marker：原样放进命令行 + 回报文件（用于证明"读到的就是这一次启动的进程"）。
    // memmark：让载体分配 64KB 已知布局靶页，回报文件多出 mem= / mem_size= 两行。
    bool Start(int seconds = 30, const std::wstring &marker = std::wstring(), bool memmark = false) {
        wchar_t self[MAX_PATH] = {};
        if (!::GetModuleFileNameW(nullptr, self, MAX_PATH))
            return false;
        std::wstring exe(self);
        const size_t cut = exe.find_last_of(L"\\/");
        if (cut == std::wstring::npos)
            return false;
        exe = exe.substr(0, cut) + L"\\plain_carrier.exe";

        wchar_t dir[MAX_PATH] = {};
        const DWORD dlen = ::GetTempPathW(MAX_PATH, dir);
        if (dlen == 0)
            return false;
        wchar_t name[96] = {};
        ::_snwprintf_s(name, _TRUNCATE, L"op_remote_carrier_%lu_%llu.txt", ::GetCurrentProcessId(),
                       static_cast<unsigned long long>(::GetTickCount64()));
        report_ = std::wstring(dir, dlen) + name;
        ::DeleteFileW(report_.c_str());

        std::wstring cmd = L"\"" + exe + L"\" --seconds " + std::to_wstring(seconds) + L" --report \"" + report_ +
                           L"\"";
        if (!marker.empty())
            cmd += L" --marker " + marker;
        if (memmark)
            cmd += L" --memmark";

        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi = {};
        if (!::CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si,
                              &pi))
            return false;
        process_ = pi.hProcess;
        pid_ = pi.dwProcessId;
        ::CloseHandle(pi.hThread);

        for (int i = 0; i < 300; ++i) { // 最长 15s
            if (ReadReport() && ready_) {
                const auto h = fields_.find("hwnd");
                if (h != fields_.end())
                    hwnd_ = reinterpret_cast<HWND>(::strtoull(h->second.c_str(), nullptr, 0));
                return hwnd_ != nullptr;
            }
            ::Sleep(50);
        }
        return false;
    }

    void Stop() {
        if (process_) {
            ::WaitForSingleObject(process_, 1000);
            if (::WaitForSingleObject(process_, 0) != WAIT_OBJECT_0)
                ::TerminateProcess(process_, 0);
            ::CloseHandle(process_);
            process_ = nullptr;
        }
        if (!report_.empty())
            ::DeleteFileW(report_.c_str());
    }

    HWND hwnd() const { return hwnd_; }
    DWORD pid() const { return pid_; }
    HANDLE process() const { return process_; }

    // 十六进制字段（带 0x 前缀）；缺字段时 *ok=false。
    uintptr_t hex_field(const char *key, bool *ok) const {
        const auto it = fields_.find(key);
        if (it == fields_.end()) {
            if (ok)
                *ok = false;
            return 0;
        }
        if (ok)
            *ok = true;
        return static_cast<uintptr_t>(::strtoull(it->second.c_str(), nullptr, 0));
    }

    std::string field(const char *key) const {
        const auto it = fields_.find(key);
        return it == fields_.end() ? std::string() : it->second;
    }

  private:
    bool ReadReport() {
        HANDLE f = ::CreateFileW(report_.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE)
            return false;
        char buf[2048] = {};
        DWORD n = 0;
        const BOOL ok = ::ReadFile(f, buf, sizeof(buf) - 1, &n, nullptr);
        ::CloseHandle(f);
        if (!ok || n == 0)
            return false;

        fields_.clear();
        ready_ = false;
        const std::string s(buf, n);
        size_t pos = 0;
        while (pos < s.size()) {
            size_t eol = s.find('\n', pos);
            if (eol == std::string::npos)
                eol = s.size();
            std::string line = s.substr(pos, eol - pos);
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line == "READY")
                ready_ = true;
            else if (const size_t eq = line.find('='); eq != std::string::npos)
                fields_[line.substr(0, eq)] = line.substr(eq + 1);
            pos = eol + 1;
        }
        return true;
    }

    HANDLE process_ = nullptr;
    HWND hwnd_ = nullptr;
    DWORD pid_ = 0;
    std::wstring report_;
    std::map<std::string, std::string> fields_;
    bool ready_ = false;
};

} // namespace op_test
