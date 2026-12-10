#pragma once
#ifndef OP_MEMORY_PROCESS_MEMORY_H_
#define OP_MEMORY_PROCESS_MEMORY_H_
#include "../base/Utils.h"
#include "BlackBone/Process/Process.h"
#include <Windows.h>
#include <cstdint>
#include <memory>

namespace op {

class ProcessMemory {
  public:
    ProcessMemory();
    ~ProcessMemory();
    // 兼容老接口：按十六进制字符串写入指定字节数。
    long WriteData(HWND hwnd, const wstring &address, const wstring &data, LONG size);
    // 兼容老接口：读取后返回连续的大写十六进制字符串。
    wstring ReadData(HWND hwnd, const wstring &address, LONG size);
    // 直接读写原始字节，给上层类型接口共用。
    bool ReadRaw(HWND hwnd, const wstring &address, void *buf, size_t size);
    bool WriteRaw(HWND hwnd, const wstring &address, const void *buf, size_t size);

    // 整数类型沿用大漠的编号：0=i32 1=i16 2=i8 3=i64 4=u32 5=u16 6=u8。
    static size_t IntTypeSize(long type);
    // C API 需要知道读没读成功，所以这里额外给一个带 out 参数的版本。
    bool ReadInt(HWND hwnd, const wstring &address, long type, int64_t *value);
    int64_t ReadInt(HWND hwnd, const wstring &address, long type);
    long WriteInt(HWND hwnd, const wstring &address, long type, int64_t value);

    // 浮点数按目标进程内存里的原始 float/double 读取。
    bool ReadFloat(HWND hwnd, const wstring &address, float *value);
    float ReadFloat(HWND hwnd, const wstring &address);
    long WriteFloat(HWND hwnd, const wstring &address, float value);
    bool ReadDouble(HWND hwnd, const wstring &address, double *value);
    double ReadDouble(HWND hwnd, const wstring &address);
    long WriteDouble(HWND hwnd, const wstring &address, double value);

    // 字符串类型：0=本机 ANSI/GBK，1=UTF-16，2=UTF-8。len<=0 时读到第一个 0 结束。
    wstring ReadString(HWND hwnd, const wstring &address, long type, long len);
    long WriteString(HWND hwnd, const wstring &address, long type, const wstring &value);

    // 只检查中括号配对，真正的地址有效性在读取时判断。
    bool checkaddress(const wstring &address);
    // 地址表达式支持十六进制、四则运算、模块基址 <module.dll> 和多级指针 [addr+offset]。
    size_t str2address(const wstring &caddress);

    // hwnd 为空时读写当前进程，否则通过 BlackBone 读写目标窗口所在进程。
    bool mem_read(void *dst, size_t src, size_t size);
    bool mem_write(size_t dst, void *src, size_t size);

    // 十六进制字符串和字节数组之间的小工具。
    void hex2bins(vector<uchar> &bin, const wstring &hex, size_t size);
    void bin2hexs(const vector<uchar> &bin, wstring &hex);

    // 特征码搜索：pattern 为十六进制串，支持 ?? 通配（如 "55 8B EC ?? 8B"）。
    // range 为 "start-end"（十六进制，空 = 全部已提交可读区）；step<=0 视为 1。
    // 返回 "addr|addr|..." 大写十六进制；max_results<=0 用默认上限 1024。
    std::wstring FindData(HWND hwnd, const wstring &range, const wstring &pattern, long step, long max_results);
    // 取目标进程（hwnd=0 为本进程）模块基址，返回大写十六进制串；失败返回空。
    std::wstring GetModuleBaseAddr(HWND hwnd, const wstring &module);
    // 模块大小（字节），失败/未找到返回 0。
    uint32_t GetModuleSize(HWND hwnd, const wstring &module);
    // 模块列表 JSON：{"ok":1,"modules":[{"name":..,"path":..,"base":"HEX","size":n},...]}。
    std::wstring GetModuleInfoList(HWND hwnd);
    // 修改目标进程地址保护属性，成功返回 true 并经 old_protect 带回原属性。
    // address 走 str2address 表达式（含 <module> 与多级指针）。
    bool VirtualProtectEx(HWND hwnd, const wstring &address, size_t size, uint32_t new_protect,
                          uint32_t *old_protect);
    // 在目标进程分配内存，返回分配地址大写十六进制串；失败返回空。
    // alloc_type/protect 传 0 用默认 MEM_COMMIT|MEM_RESERVE / PAGE_READWRITE。
    std::wstring VirtualAllocEx(HWND hwnd, const wstring &address, size_t size, uint32_t alloc_type,
                                uint32_t protect);

    // ---- 批次 E（2026-12-10）：内存类型化搜索 4 + 进程管理侧 5 ----
    // 类型化搜索：先把值序列化成小端特征码（见 memory/OpMemoryEx.h），再走 FindData
    // 的同一套扫描器（分块 16MB / step 默认 1 / max_results<=0 用默认上限 1024，
    // 命中仍受 kMaxPattern=256 字节特征码上限约束 —— UTF-16 字符串因此最多 127 字符）。
    // 返回 "addr|addr|..." 大写十六进制；type 非法或参数非法返回空串并写日志。
    // type 整数口径同 ReadInt：0=i32 1=i16 2=i8 3=i64 4=u32 5=u16 6=u8。
    std::wstring FindInt(HWND hwnd, const wstring &range, long type, int64_t value, long step, long max_results);
    std::wstring FindFloat(HWND hwnd, const wstring &range, float value, long step, long max_results);
    std::wstring FindDouble(HWND hwnd, const wstring &range, double value, long step, long max_results);
    // 字符串搜索：type 0=ANSI/GBK 1=UTF-16LE 2=UTF-8，特征码含结尾 0。
    // 空串直接拒绝（空特征码会退化成匹配一切），返回空串并写日志。
    std::wstring FindString(HWND hwnd, const wstring &range, const wstring &value, long type, long step,
                            long max_results);

    // 虚拟内存信息（对应 Win32 VirtualQueryEx），返回 JSON：
    // {"ok":1,"base":"HEX","size":n,"state":n,"protect":n,"type":n}；失败 {"ok":0}。
    std::wstring QueryVirtualRegion(HWND hwnd, const wstring &address);
    // 释放目标进程内存（对应 VirtualFreeEx）。free_type 传 0 用 MEM_RELEASE 口径，
    // 此时 size 强制为 0（MEM_RELEASE 要求 dwSize==0，传非 0 会被系统拒绝）。
    // 返回 1=成功，0=失败。
    long FreeRemoteMemory(HWND hwnd, const wstring &address, size_t size, long free_type);
    // 目标进程（hwnd=0 即本进程）某模块导出函数的地址，返回大写十六进制串；失败返回空。
    // api 名走 PE 导出表的窄字符口径（不带 @ 序号前缀）。
    std::wstring RemoteModuleExportAddr(HWND hwnd, const wstring &module, const std::string &api);
    // 目标进程命令行；hwnd=0 返回本进程命令行（GetCommandLineW）。
    // 远程优先走 NtQueryInformationProcess(ProcessCommandLineInformation)，
    // 失败退到 PEB.ProcessParameters.CommandLine 手动读，两条都失败返回空串。
    std::wstring QueryCommandLine(HWND hwnd);
    // 能否以 PROCESS_VM_READ|WRITE|OPERATION 打开目标窗口所在进程（hwnd=0 即本进程）。
    // 返回 1/0；pid 经出参带回（失败置 0）。**故意不返回也不保留任何 HANDLE** ——
    // 与 dx 的 OpenProcess 语义不同，句柄在这里没有任何调用方能安全持有。
    long CanOpenProcessReadWrite(HWND hwnd, long *pid);

  private:
    // 每次读写前准备进程上下文，当前进程场景不用 attach。
    bool prepare_process(HWND hwnd);

    blackbone::Process _proc;
    // 提效 4（2026-11-26）：远程句柄缓存命中时指向全局缓存的 Process（借 _attached 保活），
    // 否则指向成员 _proc。mem_read/mem_write/str2address 一律经此指针访问。
    blackbone::Process *_active_proc = nullptr;
    std::shared_ptr<blackbone::Process> _attached;
    HWND _hwnd;

  public:
    // 远程句柄缓存（默认关）：启用后跨调用复用 OpenProcess 句柄（key=pid，10s TTL +
    // 进程创建时间校验防 pid 复用），高频读写场景省去每次 Attach 的句柄往返。
    // 命中/未命中计数供诊断命中率；Disable 时同时清空并释放全部缓存句柄。
    static void SetHandleCacheEnabled(bool on);
    static bool HandleCacheEnabled();
    static long HandleCacheHits();
    static long HandleCacheMisses();
    static void ClearHandleCache();
};

} // namespace op

#endif // OP_MEMORY_PROCESS_MEMORY_H_
