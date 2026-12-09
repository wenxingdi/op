// 顺序强制：winsock2.h 必须最先（windows.h 一旦先到就会拉进 winsock1 的 winsock.h，
// 之后 winsock2.h 整套类型/函数重定义）。所以本文件不先 include 自己的头，
// 先展开 winsock2/ws2tcpip/iphlpapi，再引入项目头。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include "VncAddr.h"

#include "base/Utils.h"
#include "base/WindowsHandle.h"

#include <Tlhelp32.h>

#include <algorithm>
#include <cstddef>
#include <cwctype>
#include <map>
#include <set>
#include <vector>

#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "ws2_32.lib")

namespace op::net {

namespace {

// JSON 字符串转义。Windows 路径必然带 '\'，不转义会让外部 JSON 解析器把 \V 之类
// 当成非法转义而整段解析失败（实测 Python json.loads 直接抛 Invalid \escape）。
// 控制字符按 JSON 规范转成 \u00XX。
std::wstring json_escape(const std::wstring &text) {
    std::wstring out;
    out.reserve(text.size() + 8);
    for (wchar_t ch : text) {
        switch (ch) {
        case L'\\':
            out += L"\\\\";
            break;
        case L'"':
            out += L"\\\"";
            break;
        case L'\n':
            out += L"\\n";
            break;
        case L'\r':
            out += L"\\r";
            break;
        case L'\t':
            out += L"\\t";
            break;
        default:
            if (ch < 0x20) {
                wchar_t buf[8];
                swprintf_s(buf, L"\\u%04x", static_cast<unsigned>(ch));
                out += buf;
            } else {
                out.push_back(ch);
            }
            break;
        }
    }
    return out;
}

// 取进程可执行文件名（小写，无路径）。失败返回空。
std::wstring process_exe_name(DWORD pid) {
    op::win32::unique_handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!process)
        process.reset(OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, pid));
    if (!process)
        return {};
    wchar_t path[MAX_PATH * 2] = {0};
    DWORD size = static_cast<DWORD>(sizeof(path) / sizeof(path[0]));
    if (!QueryFullProcessImageNameW(process.get(), 0, path, &size))
        return {};
    std::wstring full(path, size);
    const auto slash = full.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? full : full.substr(slash + 1);
    std::transform(name.begin(), name.end(), name.begin(), ::towlower);
    return name;
}

// 取完整可执行路径。
std::wstring process_exe_path(DWORD pid) {
    op::win32::unique_handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!process)
        return {};
    wchar_t path[MAX_PATH * 2] = {0};
    DWORD size = static_cast<DWORD>(sizeof(path) / sizeof(path[0]));
    if (!QueryFullProcessImageNameW(process.get(), 0, path, &size))
        return {};
    return std::wstring(path, size);
}

std::wstring trim_copy(std::wstring s) {
    const auto is_ws = [](wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n'; };
    while (!s.empty() && is_ws(s.front()))
        s.erase(s.begin());
    while (!s.empty() && is_ws(s.back()))
        s.pop_back();
    return s;
}

std::wstring hex_ipv4(unsigned long addr) {
    // inet_ntop 需要 Winsock 已初始化；这里手动拼，免去一次 WSAStartup。
    // GetExtendedTcpTable 给的 dwRemoteAddr 是网络字节序放在 DWORD 里，
    // 低字节是第一段（小端机上正好是 addr&0xff = a.b.c.d 的 a）。
    wchar_t buf[32];
    swprintf_s(buf, L"%lu.%lu.%lu.%lu", (addr >> 0) & 0xff, (addr >> 8) & 0xff, (addr >> 16) & 0xff,
               (addr >> 24) & 0xff);
    return buf;
}

// 读 vmx 配置文件里某个键。vmx 是 "key = \"value\"" 的纯文本。
bool read_vmx_value(const std::wstring &vmx_path, const wchar_t *key, std::wstring &out) {
    out.clear();
    // vmx 可能是 UTF-8 带 BOM，也可能是本地 ANSI；统一按 UTF-8 读、失败再按 ANSI 读。
    FILE *fp = nullptr;
    if (_wfopen_s(&fp, vmx_path.c_str(), L"rb") != 0 || !fp)
        return false;
    std::string raw;
    char chunk[4096];
    size_t got = 0;
    while ((got = fread(chunk, 1, sizeof(chunk), fp)) > 0)
        raw.append(chunk, got);
    fclose(fp);
    if (raw.empty())
        return false;

    const int wide_len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.c_str(),
                                             static_cast<int>(raw.size()), nullptr, 0);
    std::wstring text;
    if (wide_len > 0) {
        text.resize(static_cast<size_t>(wide_len));
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.c_str(), static_cast<int>(raw.size()), text.data(),
                            wide_len);
    } else {
        const int ansi_len = MultiByteToWideChar(CP_ACP, 0, raw.c_str(), static_cast<int>(raw.size()), nullptr, 0);
        if (ansi_len <= 0)
            return false;
        text.resize(static_cast<size_t>(ansi_len));
        MultiByteToWideChar(CP_ACP, 0, raw.c_str(), static_cast<int>(raw.size()), text.data(), ansi_len);
    }

    const std::wstring needle = std::wstring(key);
    size_t pos = 0;
    while ((pos = text.find(needle, pos)) != std::wstring::npos) {
        // 必须是行首或空白之后的完整键名，避免 "ethernet0.vnc" 命中 "vnc" 之类。
        const bool at_boundary = pos == 0 || text[pos - 1] == L'\n' || text[pos - 1] == L'\r' ||
                                 text[pos - 1] == L' ' || text[pos - 1] == L'\t';
        size_t after = pos + needle.size();
        while (after < text.size() && (text[after] == L' ' || text[after] == L'\t'))
            ++after;
        if (at_boundary && after < text.size() && text[after] == L'=') {
            ++after;
            while (after < text.size() && (text[after] == L' ' || text[after] == L'\t'))
                ++after;
            std::wstring value;
            if (after < text.size() && text[after] == L'"') {
                ++after;
                const size_t end = text.find(L'"', after);
                value = text.substr(after, end == std::wstring::npos ? std::wstring::npos : end - after);
            } else {
                size_t end = after;
                while (end < text.size() && text[end] != L'\r' && text[end] != L'\n')
                    ++end;
                value = text.substr(after, end - after);
            }
            out = trim_copy(value);
            return !out.empty();
        }
        pos = after;
    }
    return false;
}

// 从 vmware-vmx.exe 的命令行里抠 vmx 路径与 VMID。
// 典型：  "C:\...\vmware-vmx.exe" -D "C:\Users\x\Documents\VMs\Win10\Win10.vmx" -# "24 6 0 ..."
// 新版：  "vmware-vmx.exe" "C:\...\Win10.vmx" -#:1 ...
// 命令行走 NtQueryInformationProcess 读 PEB 太脆；这里用 WMI 之外最稳的公开路径：
// 枚举该进程所有句柄不可行，故采用「按 .vmx 后缀扫命令行」——命令行取自
// NtQueryInformationProcess(ProcessCommandLineInformation)，Win8.1+ 可用且是公开 API。
void parse_vmx_cmdline(DWORD pid, std::wstring &vmx_path, DWORD &vm_id) {
    vmx_path.clear();
    vm_id = 0;
    op::win32::unique_handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!process)
        return;

    // ProcessCommandLineInformation = 60（Win8.1+）；结构是 UNICODE_STRING 后跟缓冲。
    using NtQueryInformationProcessFn = LONG(WINAPI *)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    static NtQueryInformationProcessFn nt_query = []() -> NtQueryInformationProcessFn {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (!ntdll)
            return nullptr;
        return reinterpret_cast<NtQueryInformationProcessFn>(
            reinterpret_cast<void *>(GetProcAddress(ntdll, "NtQueryInformationProcess")));
    }();
    if (!nt_query)
        return;

    ULONG need = 0;
    nt_query(process.get(), 60, nullptr, 0, &need);
    if (need == 0)
        return;
    std::vector<unsigned char> buf(need);
    ULONG used = 0;
    if (nt_query(process.get(), 60, buf.data(), need, &used) < 0)
        return;

    struct UniStr {
        USHORT Length;
        USHORT MaximumLength;
        PWSTR Buffer;
    };
    auto *us = reinterpret_cast<UniStr *>(buf.data());
    if (!us->Buffer || us->Length == 0)
        return;
    // Buffer 指向调用方缓冲区之内的偏移（跨进程时是相对 PEB 的，但本机同架构下可用）
    const wchar_t *cmd_ptr = reinterpret_cast<const wchar_t *>(
        buf.data() + offsetof(UniStr, Buffer) + sizeof(PWSTR));
    std::wstring cmd(cmd_ptr, us->Length / sizeof(wchar_t));

    // 扫所有 .vmx 片段（忽略大小写），取第一个存在的文件当 vmx_path。
    std::wstring lower = cmd;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::towlower);
    size_t pos = 0;
    while ((pos = lower.find(L".vmx", pos)) != std::wstring::npos) {
        // 向前回溯到引号或空白，得到路径起点
        size_t start = pos;
        while (start > 0 && cmd[start - 1] != L'"' && cmd[start - 1] != L' ' && cmd[start - 1] != L'\t')
            --start;
        std::wstring candidate = cmd.substr(start, pos + 4 - start);
        if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) {
            vmx_path = candidate;
            break;
        }
        pos += 4;
    }

    // VMID：vmx 命令行里的 "-#" 参数，形如 -# "24 6 0 52..."，首段即 VMID。
    const auto hash_pos = cmd.find(L"-#");
    if (hash_pos != std::wstring::npos) {
        size_t i = hash_pos + 2;
        if (i < cmd.size() && cmd[i] == L':')
            ++i;
        while (i < cmd.size() && (cmd[i] == L' ' || cmd[i] == L'\t' || cmd[i] == L'"'))
            ++i;
        wchar_t *end = nullptr;
        const unsigned long v = wcstoul(cmd.c_str() + i, &end, 10);
        if (end && end != cmd.c_str() + i)
            vm_id = v;
    }
}

struct PidName {
    DWORD pid;
    std::wstring exe;
};

std::vector<PidName> snapshot_processes() {
    std::vector<PidName> out;
    op::win32::unique_handle snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snap || snap.get() == INVALID_HANDLE_VALUE)
        return out;
    PROCESSENTRY32W pe = {0};
    pe.dwSize = sizeof(pe);
    if (!Process32FirstW(snap.get(), &pe))
        return out;
    do {
        std::wstring name = pe.szExeFile;
        std::transform(name.begin(), name.end(), name.begin(), ::towlower);
        out.push_back({pe.th32ProcessID, name});
    } while (Process32NextW(snap.get(), &pe));
    return out;
}

struct EnumCtx {
    std::vector<std::pair<HWND, std::wstring>> frames; // VMUIFrame 窗口 + 标题
};

BOOL CALLBACK enum_top_windows(HWND hwnd, LPARAM param) {
    auto *ctx = reinterpret_cast<EnumCtx *>(param);
    wchar_t cls[256] = {0};
    if (GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) == 0)
        return TRUE;
    if (_wcsicmp(cls, L"VMUIFrame") == 0) {
        wchar_t title[512] = {0};
        GetWindowTextW(hwnd, title, ARRAYSIZE(title));
        ctx->frames.emplace_back(hwnd, title);
    }
    return TRUE;
}

} // namespace

std::wstring VncEndpoint::ToString() const {
    if (host.empty())
        return L":" + std::to_wstring(port);
    return host + L":" + std::to_wstring(port);
}

bool ParsePortSpec(const std::wstring &spec, std::vector<unsigned short> &out) {
    out.clear();
    const std::wstring src = spec.empty() ? L"5900-5999|6080|8080" : spec;
    std::wstring cur;
    std::vector<std::wstring> segs;
    for (wchar_t c : src) {
        if (c == L'|' || c == L',' || c == L' ' || c == L'\t') {
            if (!cur.empty())
                segs.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty())
        segs.push_back(cur);

    for (const auto &seg : segs) {
        const auto dash = seg.find(L'-');
        if (dash == std::wstring::npos) {
            wchar_t *end = nullptr;
            const unsigned long v = wcstoul(seg.c_str(), &end, 10);
            if (end && *end == L'\0' && v > 0 && v <= 65535)
                out.push_back(static_cast<unsigned short>(v));
            continue;
        }
        wchar_t *e1 = nullptr;
        wchar_t *e2 = nullptr;
        const std::wstring lo_s = seg.substr(0, dash);
        const std::wstring hi_s = seg.substr(dash + 1);
        const unsigned long lo = wcstoul(lo_s.c_str(), &e1, 10);
        const unsigned long hi = wcstoul(hi_s.c_str(), &e2, 10);
        if (!e1 || *e1 != L'\0' || !e2 || *e2 != L'\0')
            continue;
        if (lo == 0 || hi > 65535 || lo > hi)
            continue;
        for (unsigned long p = lo; p <= hi; ++p)
            out.push_back(static_cast<unsigned short>(p));
    }
    return !out.empty();
}

bool PortMatched(unsigned short port, const std::vector<unsigned short> &set) {
    return std::find(set.begin(), set.end(), port) != set.end();
}

bool FindVncAddr(HWND hwnd, DWORD pid, const std::wstring &ports, long prefer, std::vector<VncEndpoint> &out) {
    out.clear();
    if (pid == 0 && hwnd != 0)
        GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0)
        return false;

    std::vector<unsigned short> allowed;
    if (!ParsePortSpec(ports, allowed))
        return false;

    // IPv4 TCP 连接表
    ULONG size = 0;
    DWORD rc = GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
    if (rc != ERROR_INSUFFICIENT_BUFFER && rc != ERROR_SUCCESS)
        return false;
    std::vector<unsigned char> buf(size);
    rc = GetExtendedTcpTable(buf.data(), &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
    if (rc != NO_ERROR)
        return false;

    auto *table = reinterpret_cast<PMIB_TCPTABLE_OWNER_PID>(buf.data());
    std::vector<VncEndpoint> probe;
    for (DWORD i = 0; i < table->dwNumEntries; ++i) {
        const auto &row = table->table[i];
        if (row.dwOwningPid != pid)
            continue;
        // 只认已建立/监听之外的常规连接状态；VNC viewer 侧应为 ESTABLISHED(5)，
        // 服务器侧监听是 LISTEN(2)。两种情况都收：LISTEN 的本地端口就是要求端口。
        unsigned short port = 0;
        unsigned long long raw = 0;
        if (row.dwState == MIB_TCP_STATE_LISTEN) {
            port = static_cast<unsigned short>(ntohs(static_cast<unsigned short>(row.dwLocalPort)));
            if (!PortMatched(port, allowed))
                continue;
            VncEndpoint ep;
            ep.host = L"127.0.0.1";
            ep.port = port;
            ep.pid = pid;
            probe.push_back(ep);
            continue;
        }
        port = static_cast<unsigned short>(ntohs(static_cast<unsigned short>(row.dwRemotePort)));
        if (!PortMatched(port, allowed))
            continue;
        VncEndpoint ep;
        ep.host = hex_ipv4(row.dwRemoteAddr);
        ep.port = port;
        ep.pid = pid;
        raw = row.dwRemoteAddr;
        ep.remote_ui = raw;
        probe.push_back(ep);
    }

    // 去重（同一 host:port 可能有多条连接）
    std::map<std::wstring, VncEndpoint> uniq;
    for (const auto &ep : probe)
        uniq.emplace(ep.ToString(), ep);
    for (auto &kv : uniq)
        out.push_back(kv.second);

    // 择优：prefer=1 时优先"非 loopback 且端口在 5900-5999"的项（最常见的真 VNC 服务器）。
    if (prefer == 1) {
        std::stable_sort(out.begin(), out.end(), [](const VncEndpoint &a, const VncEndpoint &b) {
            const bool a_loop = a.host == L"127.0.0.1" || a.host == L"localhost";
            const bool b_loop = b.host == L"127.0.0.1" || b.host == L"localhost";
            if (a_loop != b_loop)
                return !a_loop;
            const bool a_range = a.port >= 5900 && a.port <= 5999;
            const bool b_range = b.port >= 5900 && b.port <= 5999;
            if (a_range != b_range)
                return a_range;
            return false;
        });
    }

    if (prefer != 2 && out.size() > 1)
        out.resize(1);
    return !out.empty();
}

// VMUIFrame 标题 → VM 名。标题约定 "<VM 名> - VMware Workstation"；
// 没有 " - " 时原样返回（不同版本/本地化的尾巴不同，不能硬匹配 "VMware Workstation"）。
std::wstring VmFrameTitleToName(const std::wstring &title) {
    const auto dash = title.rfind(L" - ");
    if (dash == std::wstring::npos)
        return title;
    return title.substr(0, dash);
}

std::wstring VmInstance::ToJson() const {
    wchar_t buf[64];
    std::wstring s = L"{";
    swprintf_s(buf, L"%lld", static_cast<long long>(reinterpret_cast<LONG_PTR>(hwnd)));
    s += L"\"hwnd\":" + std::wstring(buf) + L",";
    swprintf_s(buf, L"%lu", pid);
    s += L"\"pid\":" + std::wstring(buf) + L",";
    s += L"\"name\":\"" + json_escape(name) + L"\",";
    s += L"\"vmxPath\":\"" + json_escape(vmx_path) + L"\",";
    s += L"\"vncAddr\":\"" + json_escape(vnc_addr) + L"\",";
    s += L"\"captureName\":\"" + json_escape(capture_name) + L"\",";
    swprintf_s(buf, L"%lu", vm_id);
    s += L"\"vmId\":" + std::wstring(buf);
    s += L"}";
    return s;
}

long EnumVm(bool with_config, std::vector<VmInstance> &out, std::wstring &out_json) {
    out.clear();
    out_json = L"[]";

    // 1) 找出所有 vmware-vmx.exe 进程
    std::vector<DWORD> vmx_pids;
    for (const auto &p : snapshot_processes()) {
        if (p.exe == L"vmware-vmx.exe")
            vmx_pids.push_back(p.pid);
    }
    if (vmx_pids.empty())
        return 0;

    // 2) 找出所有 VMUIFrame 窗口（每个 VM 一个）
    EnumCtx ctx;
    EnumWindows(enum_top_windows, reinterpret_cast<LPARAM>(&ctx));

    // 3) 用「VMUIFrame 窗口名 == Vmx 文件名（去后缀）」把窗口和进程配对。
    //    这是 VMware Workstation 的现存约定：窗口标题形如 "名 - VMware Workstation"，
    //    窗口的 mks 子窗口名形如 "VmxName"。配对失败时也保留进程条目（hwnd=0）。
    //
    //    2026-12-10 真机补：VMUIFrame 其实属于 **vmware.exe（界面进程）**，客户机跑在
    //    vmware-vmx.exe 里 —— 两者的 pid 天然不同，按 pid 配对在本机 100% 配不上，
    //    EnumVm 于是一直返回 hwnd=0，而"发现即接管"链的下游（vmware 绑定）恰恰要 hwnd。
    //    所以下面增加两级兜底：按标题（displayName）配对 + 单开时唯一窗口兜底。
    std::vector<bool> frame_used(ctx.frames.size(), false);
    std::vector<VmInstance> insts;
    for (DWORD pid : vmx_pids) {
        VmInstance vm;
        vm.pid = pid;

        // 进程旁的可执行路径给出 VMware 的安装目录；vmx 路径要读命令行才知道。
        const std::wstring exe = process_exe_path(pid);
        parse_vmx_cmdline(pid, vm.vmx_path, vm.vm_id);

        // 4) 从窗口侧配对：遍历 mks 子窗口，其窗口名通常就是 vmx 文件主名。
        std::wstring matched_name;
        HWND matched_hwnd = 0;
        for (size_t i = 0; i < ctx.frames.size(); ++i) {
            DWORD wpid = 0;
            GetWindowThreadProcessId(ctx.frames[i].first, &wpid);
            if (wpid == pid) {
                // 同一个 vmx 进程直接挂在 VMUIFrame 上（部分版本）
                matched_hwnd = ctx.frames[i].first;
                matched_name = ctx.frames[i].second;
                frame_used[i] = true;
                break;
            }
        }

        vm.hwnd = matched_hwnd;
        if (!matched_name.empty()) {
            // "名 - VMware Workstation" → "名"
            const auto dash = matched_name.rfind(L" - ");
            vm.name = dash == std::wstring::npos ? matched_name : matched_name.substr(0, dash);
            vm.capture_name = vm.name;
        }
        if (vm.name.empty() && !exe.empty())
            vm.name = L"vm-" + std::to_wstring(pid);

        // 5) 可选：读 vmx 配置。vmx 路径没有可靠来源时跳过（不猜盘符/目录）。
        if (with_config && !vm.vmx_path.empty()) {
            std::wstring display;
            if (read_vmx_value(vm.vmx_path, L"displayName", display)) {
                vm.name = display;
                vm.capture_name = display;
            }
            std::wstring enabled, vnc_port;
            if (read_vmx_value(vm.vmx_path, L"RemoteDisplay.vnc.enabled", enabled)) {
                std::wstring e = enabled;
                std::transform(e.begin(), e.end(), e.begin(), ::towupper);
                if (e == L"TRUE") {
                    // .vmx 只写 enabled="TRUE" 很常见（端口取默认 5900），
                    // 原实现要求同时读到 port 才给地址，真机上就变成"开着 VNC 却报空"。
                    if (!read_vmx_value(vm.vmx_path, L"RemoteDisplay.vnc.port", vnc_port) || vnc_port.empty())
                        vnc_port = L"5900";
                    vm.vnc_addr = L"127.0.0.1:" + vnc_port;
                }
            }
        }

        // 4') 标题配对兜底：VMUIFrame 标题 "<displayName> - VMware Workstation"。
        if (vm.hwnd == 0 && !vm.name.empty()) {
            for (size_t i = 0; i < ctx.frames.size(); ++i) {
                if (frame_used[i])
                    continue;
                if (_wcsicmp(VmFrameTitleToName(ctx.frames[i].second).c_str(), vm.name.c_str()) == 0) {
                    vm.hwnd = ctx.frames[i].first;
                    frame_used[i] = true;
                    break;
                }
            }
        }

        insts.push_back(std::move(vm));
    }

    // 5') 单开兜底：只有一个 VM、且只剩一个没被占用的窗口时直接配上。
    //     多开时不敢猜（配错窗口的代价是截到别人的画面，且不会报错）。
    if (insts.size() == 1 && insts[0].hwnd == 0) {
        size_t unclaimed = 0, idx = 0;
        for (size_t i = 0; i < ctx.frames.size(); ++i) {
            if (!frame_used[i]) {
                ++unclaimed;
                idx = i;
            }
        }
        if (unclaimed == 1)
            insts[0].hwnd = ctx.frames[idx].first;
    }

    out = std::move(insts);

    std::wstring json = L"[";
    for (size_t i = 0; i < out.size(); ++i) {
        if (i)
            json += L",";
        json += out[i].ToJson();
    }
    json += L"]";
    out_json = json;
    return static_cast<long>(out.size());
}

} // namespace op::net
