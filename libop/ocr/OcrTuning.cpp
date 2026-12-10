// 批 F（2026-12-11）：OCR 参数微调 8 项的进程级状态实现。
//
// 设计取舍：
//   1) 单把互斥锁 + 一个结构体。8 个参数彼此独立，但读写频率极低（设置一次、之后
//      每次识别只读一次），锁开销可忽略；用一个锁而不是 8 个原子，是为了让
//      "读 8 个值"在指纹/JSON 读回里天然是一致快照。
//   2) 值校验集中在一处（valid_value），调用方（C API 层）不需要重复写区间判断。
//   3) 密码只存 UTF-8 字节串，不进日志、不进 JSON（JSON 只给 set/len）。

#include "OcrTuning.h"

// 只有本 TU 需要真加密实现：Dictionary.h 只拿到上面两个函数声明。
#include "../base/CryptoBox.h"

#include <mutex>

namespace op::ocr::tuning {

namespace {

struct state_t {
    int min_row_gap = kUnset;
    int min_col_gap = kUnset;
    int word_gap = kUnset;
    int word_line_height = kUnset;
    int exact_ocr = kUnset;
    int row_gap_no_dict = kUnset;
    int col_gap_no_dict = kUnset;
    std::string dict_pwd;
};

std::mutex &state_mutex() {
    static std::mutex mu;
    return mu;
}

state_t &state() {
    static state_t s;
    return s;
}

// kUnset 或 [0, kMaxGap]。负数里只有 kUnset 合法。
bool valid_value(int value) {
    return value == kUnset || (value >= 0 && value <= kMaxGap);
}

// 把 value 写进 slot：非法返回 false 且不动原值。
bool assign(int &slot, int value) {
    if (!valid_value(value))
        return false;
    std::lock_guard<std::mutex> lock(state_mutex());
    slot = value;
    return true;
}

} // namespace

snapshot_t get() {
    std::lock_guard<std::mutex> lock(state_mutex());
    const state_t &s = state();
    snapshot_t out;
    out.min_row_gap = s.min_row_gap;
    out.min_col_gap = s.min_col_gap;
    out.word_gap = s.word_gap;
    out.word_line_height = s.word_line_height;
    out.exact_ocr = s.exact_ocr;
    out.row_gap_no_dict = s.row_gap_no_dict;
    out.col_gap_no_dict = s.col_gap_no_dict;
    out.dict_pwd_set = !s.dict_pwd.empty();
    out.dict_pwd_len = static_cast<int>(s.dict_pwd.size());
    return out;
}

bool set_min_row_gap(int value) {
    return assign(state().min_row_gap, value);
}

bool set_min_col_gap(int value) {
    return assign(state().min_col_gap, value);
}

bool set_word_gap(int value) {
    return assign(state().word_gap, value);
}

bool set_word_line_height(int value) {
    return assign(state().word_line_height, value);
}

bool set_exact_ocr(int value) {
    // exact_ocr 只有三个有意义的值：未设置 / 0（不干预）/ 1（强制精确）。
    if (value != kUnset && value != 0 && value != 1)
        return false;
    return assign(state().exact_ocr, value);
}

bool set_row_gap_no_dict(int value) {
    return assign(state().row_gap_no_dict, value);
}

bool set_col_gap_no_dict(int value) {
    return assign(state().col_gap_no_dict, value);
}

bool set_dict_pwd(const std::string &utf8) {
    std::lock_guard<std::mutex> lock(state_mutex());
    state().dict_pwd = utf8;
    return true;
}

void reset_all() {
    std::lock_guard<std::mutex> lock(state_mutex());
    state_t &s = state();
    s = state_t();
}

int effective_col_gap(bool no_dict) {
    std::lock_guard<std::mutex> lock(state_mutex());
    const state_t &s = state();
    // 免字库专用值优先；没设就回落到通用值（与"SetColGapNoDict 是
    // 不识字库时的列间距、SetMinColGap 是通用最小值"的语义一致）。
    if (no_dict && s.col_gap_no_dict != kUnset)
        return s.col_gap_no_dict;
    return s.min_col_gap;
}

int effective_row_gap(bool no_dict) {
    std::lock_guard<std::mutex> lock(state_mutex());
    const state_t &s = state();
    if (no_dict && s.row_gap_no_dict != kUnset)
        return s.row_gap_no_dict;
    return s.min_row_gap;
}

int effective_word_gap() {
    std::lock_guard<std::mutex> lock(state_mutex());
    return state().word_gap;
}

int effective_word_line_height() {
    std::lock_guard<std::mutex> lock(state_mutex());
    return state().word_line_height;
}

bool exact_ocr_forced() {
    std::lock_guard<std::mutex> lock(state_mutex());
    return state().exact_ocr == 1;
}

std::string dict_pwd() {
    std::lock_guard<std::mutex> lock(state_mutex());
    return state().dict_pwd;
}

uint64_t fingerprint() {
    std::lock_guard<std::mutex> lock(state_mutex());
    const state_t &s = state();
    // FNV-1a：够用（只用于"变没变"比较），不承担密码学职责。
    uint64_t h = 1469598103934665603ull;
    const auto mix = [&h](const void *data, size_t n) {
        const unsigned char *p = static_cast<const unsigned char *>(data);
        for (size_t i = 0; i < n; ++i) {
            h ^= p[i];
            h *= 1099511628211ull;
        }
    };
    const int values[7] = {s.min_row_gap,  s.min_col_gap,      s.word_gap,       s.word_line_height,
                           s.exact_ocr,    s.row_gap_no_dict,  s.col_gap_no_dict};
    mix(values, sizeof(values));
    if (!s.dict_pwd.empty())
        mix(s.dict_pwd.data(), s.dict_pwd.size());
    return h;
}

// ---- .dict 加密封装 -------------------------------------------------------
// 用 CryptoBox 的通用容器（magic|version|plain_size|salt|nonce|tag|cipher，
// PBKDF2-HMAC-SHA256 100000 轮导出密钥 + AES-256-GCM 认证加密）。
// 独立 magic "opdictv1" 的作用：把"字库密文"和文件加密/其它家密文区分开，
// 拿错密码或拿普通 .dict 当密文读时都能在头 8 字节就判失败，不会走到解析垃圾。
namespace {
constexpr char kDictMagic[op::cryptobox::kMagicLen] = {'o', 'p', 'd', 'i', 'c', 't', 'v', '1'};
} // namespace

std::vector<uint8_t> seal_dict(const std::string &plain, const std::string &pwd) {
    if (pwd.empty())
        return {};
    return op::cryptobox::seal(kDictMagic, pwd, reinterpret_cast<const uint8_t *>(plain.data()), plain.size());
}

bool unseal_dict(const uint8_t *blob, size_t blob_len, const std::string &pwd, std::vector<uint8_t> &plain) {
    return op::cryptobox::unseal(blob, blob_len, kDictMagic, pwd, plain);
}

} // namespace op::ocr::tuning
