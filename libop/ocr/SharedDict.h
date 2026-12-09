#pragma once

// 共享字库（2026-12-09，功能增强规划 阶段一 #2，对齐 dx 的 EnableShareDict）
//
// 问题：字库在 OP 里是**进程级**的（g_file_dicts），多个 Op 实例（同进程）能复用，
// 但**跨进程**（多个脚本进程、OPTool 与自动化脚本并存）各解析一份。GB18030 全集
// 字库动辄 2~4 万条 × 平均 ~400 字节点阵 = 几十 MB，每多一个进程就再吃一遍内存与
// 一次全量解析（实测万条库冷加载 200~600ms）。
//
// 解法：命名共享内存 + 首次加载者独占发布。
//   - 负载就是 .dict 文件的字节流（OP 二进制 v0/v1/v2 布局），消费者直接
//     Dictionary::read_memory_dict 反序列化，**不需要**知道 word1_t 的内部布局；
//   - 用页文件支撑的 CreateFileMapping（INVALID_HANDLE_VALUE），文件字库本身是
//     静态的，不再为共享另存盘；
//   - 头部有 magic/版本/长度/校验和：写者崩溃写半截时消费者校验失败会退回到自己
//     解析文件，不会读到撕裂数据。
//
// 生命周期：映射存活到进程退出或下次同名 EnableShareDict 覆盖。名字带 Global\ 前缀
// 时跨会话生效（服务/多用户场景），否则限定当前会话 —— 与 Windows 其他命名对象一致。

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace op {
namespace ocr {

// 共享字库段的头部（写在映射起始处，后跟 .dict 原始字节）。
// 注意：这是**进程间二进制契约**，改动必须升 kSharedDictVersion，旧消费者读新段要
// 能识别版本不符并退回本地解析（而不是把头部当字库数据解析）。
struct SharedDictHeader {
    uint32_t magic;     // kSharedDictMagic
    uint32_t version;   // kSharedDictVersion
    uint32_t payload;   // 有效负载字节数（紧跟头部之后）
    uint32_t reserved;  // 对齐占位，必须为 0
    uint64_t checksum;  // FNV-1a 64 over payload（撕裂写/并发写判据）
};

constexpr uint32_t kSharedDictMagic = 0x4448534fu; // 'OSHD'
constexpr uint32_t kSharedDictVersion = 1u;

// 规范化共享内存名：调用方给 "op_dict_default" 这类裸名时补 "Local\" 前缀
// （跨进程、同会话）；已带 Local\/Global\ 时原样返回。
std::wstring NormalizeSharedDictName(const std::wstring &name);

// 字库字节的 FNV-1a 64 校验（发布/校验两侧共用，必须同一实现）。
uint64_t SharedDictChecksum(const void *data, size_t size);

// 发布一份字库字节到命名共享内存。
//   name     裸名或带 Local\/Global\ 前缀
//   payload  .dict 文件字节（OP 二进制字体库；不支持文本库 —— 文本库本就不大）
// 返回 false：payload 为空/过大/映射失败/名字非法。**已存在同名段也会被覆盖**
// （后加载者胜出，保证 EnableShareDict 换字库时消费者看到的是新内容）。
bool PublishSharedDict(const std::wstring &name, const void *payload, size_t payload_size);

// 从命名共享内存取一份字库字节的**拷贝**（调用方持有，不受后续覆盖影响）。
// 返回 false：段不存在 / 头部校验不过（版本不符、撕裂、校验和不符）/ 长度超限。
bool FetchSharedDict(const std::wstring &name, std::vector<uint8_t> &out);

// 释放本进程对同名共享内存的句柄缓存（诊断/测试用；段本身在其他进程仍可见）。
void ReleaseSharedDict(const std::wstring &name);

// 上限：256MB。超过视为异常负载直接拒绝，避免恶意/错乱的长度字段让
// VirtualAlloc 一次性要一大块。
constexpr size_t kSharedDictMaxPayload = 256u * 1024u * 1024u;

} // namespace ocr
} // namespace op
