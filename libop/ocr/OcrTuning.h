#pragma once
#ifndef OP_OCR_OCR_TUNING_H_
#define OP_OCR_OCR_TUNING_H_

// 批 F（2026-12-11）：OCR 参数微调 8 项 —— 进程级全局设置的唯一入口。
//
// 为什么是"文件级全局状态 + .cpp"而不是 header-only inline 变量：
//   本仓库存在两个宿主（op_x64.dll 自编 OP_LIBOP_SOURCES、op_c_api_x64.dll 静态链
//   libop），header-only 的 inline 变量在每个宿主里各是一份，读写必然漂移；而
//   std::mutex/std::string 也没法塞进 interface 头。所以实现放 .cpp，头里只留函数。
//
// 语义约定（全部默认 kUnset = -1 = 完全保持既有行为，逐位不变）：
//   - 每个 set_* 接受 kUnset 或 [0, kMaxGap]；越界返回 false 且**不改**现值
//     （宁可拒绝也不"就近截断"，否则调用方拿不到"我设错了"的信号）。
//   - 取值生效点在 effective_* 里统一换算，调用点只问"要不要覆盖"，
//     不重复写默认值判断，避免 8 个参数各自漂移。
//
// 每个参数的真实作用位置（详见 OcrTuning.cpp 头部说明与批 F 交付报告）：
//   min_col_gap      → ImageSearchAlgorithms::binshadowx 的列切分空白列数
//   min_row_gap      → ImageSearchAlgorithms::binshadowy 的行切分空白行数
//   word_gap         → binshadowx 末尾：相邻字块间隙 <= word_gap 合并成一个词块
//   word_line_height → get_rois 的词块高度上限（超限视为多行粘连/噪声丢弃）
//   row_gap_no_dict  → 免字库路径（GetWordsNoDict）覆盖 min_row_gap
//   col_gap_no_dict  → 免字库路径（GetWordsNoDict）覆盖 min_col_gap
//   exact_ocr        → ImageSearchAlgorithms::bin_ocr 强制逐位精确匹配
//   dict_pwd         → Dictionary::write_dict / read_binary_dict / read_memory_dict
//                      的字典文件加解密

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace op::ocr::tuning {

// 未设置。所有参数用同一个哨兵，JSON 读回时原样出现（便于脚本判断"没设过"）。
constexpr int kUnset = -1;
// 上限：超过它的"间距"没有物理意义，同时挡住 int 溢出。
constexpr int kMaxGap = 4096;

struct snapshot_t {
    int min_row_gap = kUnset;
    int min_col_gap = kUnset;
    int word_gap = kUnset;
    int word_line_height = kUnset;
    int exact_ocr = kUnset;
    int row_gap_no_dict = kUnset;
    int col_gap_no_dict = kUnset;
    int dict_pwd_len = 0;    // 只回长度：密码本身绝不出进程
    bool dict_pwd_set = false;
};

snapshot_t get();

// 返回值：true = 已生效；false = 值非法（保持原值不变）。
bool set_min_row_gap(int value);
bool set_min_col_gap(int value);
bool set_word_gap(int value);
bool set_word_line_height(int value);
bool set_exact_ocr(int value);
bool set_row_gap_no_dict(int value);
bool set_col_gap_no_dict(int value);
// 空串 = 清除密码（回到明文读写）。
bool set_dict_pwd(const std::string &utf8);

// 全部复位成 kUnset / 空密码。用例 TearDown 必须调，否则会污染同进程的其它 OCR 用例。
void reset_all();

// ---- 生效值换算（调用点只关心返回值，不关心默认值来历）----
// 返回 >= 0 = 需要的最小空白列/行数；kUnset = 不覆盖（走原有硬编码常量）。
int effective_col_gap(bool no_dict);
int effective_row_gap(bool no_dict);
// 返回 > 0 = 合并阈值（相邻字块间隙 <= 它则合并）；其余 = 不合并。
int effective_word_gap();
// 返回 > 0 = 词块高度上限；其余 = 不过滤。
int effective_word_line_height();
// true = 强制逐位精确匹配（仅 exact_ocr == 1；0 与未设置都不干预）。
bool exact_ocr_forced();
// 当前字典密码（UTF-8）；空 = 明文模式。
std::string dict_pwd();

// 8 项设置 + 密码的指纹。给 OCR 帧 memo 做失效判据用（内部用，不进 JSON：
// 密码只要变过就必须让 memo 失配，否则"改完密码还拿到旧结果"）。
uint64_t fingerprint();

// ---- .dict 文件加解密（SetDictPwd 的实际落点）----
// 实现放 .cpp 而不是头文件：它要 #include "../base/CryptoBox.h"（AES-GCM + BCrypt），
// 而 CryptoBox.h 会拉进 <Windows.h> —— 不该让 Dictionary.h 的每个包含者都背上这个依赖。
// magic 固定为 "opdictv1"（8 字节），版本/盐/nonce/tag 由 CryptoBox 容器自带。
std::vector<uint8_t> seal_dict(const std::string &plain, const std::string &pwd); // 失败返回空
bool unseal_dict(const uint8_t *blob, size_t blob_len, const std::string &pwd, std::vector<uint8_t> &plain);

} // namespace op::ocr::tuning

#endif // OP_OCR_OCR_TUNING_H_
