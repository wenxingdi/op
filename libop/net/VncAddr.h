#pragma once

// VNC 地址自动发现 + VMware 自动发现（2026-12-09，功能增强规划 阶段二 #4/#5）
//
// 目的：让「发现即接管」闭环成立 —— 用户不必手抄 VM 的 VNC 地址，也不必知道
// 哪个窗口对应哪个 vmx。两条腿：
//   1) VncFindAddr(hwnd|pid)：按 viewer 进程的 TCP 连接表反查远端 59xx/6080 端口。
//   2) EnumVm(...)：枚举 VMUIFrame 窗口 + vmware-vmx.exe 命令行取 vmx 路径，
//      再读 vmx 配置里的 RemoteDisplay.vnc.* 拼出地址。
//
// 两者都不注入、不碰目标进程内存，只读系统表（iphlpapi / ToolHelp / 文件）。

// winsock2.h 不在这里 include：本项目多数 TU 先包含 windows.h（经 base/Utils.h），
// 一旦 windows.h 先到，winsock2.h 会全套类型重定义。本头文件只依赖 HWND/DWORD，
// 需要 sockaddr 相关的实现细节留在 VncAddr.cpp 里，且 winsock2.h 必须在最前。
#include <windows.h>

#include <string>
#include <vector>

namespace op::net {

// 单个 VNC 端点。
struct VncEndpoint {
    std::wstring host;   // IPv4 点分十进制，或 IPv6 文本；无法解析时为空
    unsigned short port = 0;
    DWORD pid = 0;       // 该连接归属的进程（viewer 或 server）
    unsigned long long remote_ui = 0; // 原始远端地址（调试/去重用）

    // "ip:port"；host 为空时退化为 ":port"
    std::wstring ToString() const;
};

// 从「观察者窗口」反查它正在连的 VNC 服务器地址。
//
//   hwnd  : 观察者（VNC viewer）窗口句柄，可为 0
//   pid   : 观察者进程 ID；hwnd 非 0 且 pid 为 0 时由 hwnd 推出
//   ports : 允许的端口串，'|' 分隔，支持区间与通配（"5900-5999|6080"）。
//           传空 = 默认 "5900-5999|6080|8080"
//   prefer: 择优策略 0=首个命中 1=优先级（自定义端口段优先于默认段）2=全部（ret 返回全部）
//
// 返回 true 表示至少找到一条；结果写入 out（按 prefers 排序，最可信的在前面）。
bool FindVncAddr(HWND hwnd, DWORD pid, const std::wstring &ports, long prefer, std::vector<VncEndpoint> &out);

// VMUIFrame 窗口标题 → VM 名（"WIN10LTSB - VMware Workstation" → "WIN10LTSB"）。
//
// 为什么单列成一个函数：VMUIFrame 属于 **vmware.exe（界面进程）**，客户机跑在
// vmware-vmx.exe 里，两者 pid 天然不同 —— 按 pid 配对在本机 100% 配不上，只能靠
// 标题里这段 VM 名配对。它是纯字符串规则，抽出来才能被单测覆盖（真机窗口不可造）。
std::wstring VmFrameTitleToName(const std::wstring &title);

// 一个 VMware 虚拟机实例。
struct VmInstance {
    HWND hwnd = 0;                // VMUIFrame 窗口；找不到时为空
    DWORD pid = 0;                // vmware-vmx.exe 的 PID
    std::wstring name;            // VM 名（displayName，退化时取 vmx 文件名）
    std::wstring vmx_path;        // vmx 配置文件全路径
    std::wstring vnc_addr;        // vmx 里写的 VNC 地址（无配置时为空）
    std::wstring capture_name;    // mks / VMUIFrame 子窗口名，供窗口绑定复用
    DWORD vm_id = 0;              // VMware 内部 VMID（进程参数里的 -# 之后那段）

    std::wstring ToJson() const;
};

// 枚举本机所有 VMware 虚拟机。
//   with_config : true 时读 vmx 文件补齐 name / vnc_addr（会碰磁盘，慢一些）
//   out_json    : JSON 数组文本，形如
//                 [{"hwnd":..,"pid":..,"name":..,"vmxPath":..,"vncAddr":..,"captureName":..,"vmId":..}]
// 返回发现的虚拟机数量。
long EnumVm(bool with_config, std::vector<VmInstance> &out, std::wstring &out_json);

// 把 "5900-5999|6080" 解析成端口集合（供测试与 FindVncAddr 复用）。
bool ParsePortSpec(const std::wstring &spec, std::vector<unsigned short> &out);

// 判断一个端口是否落在端口集合里。
bool PortMatched(unsigned short port, const std::vector<unsigned short> &set);

} // namespace op::net
