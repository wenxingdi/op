#pragma once
#ifndef OP_OCR_DICTIONARY_H_
#define OP_OCR_DICTIONARY_H_
#include "../base/Utils.h"
#include "Image.h"
#include "BitFunctions.h"
// 批 F（2026-12-11）：SetDictPwd —— .dict 文件级加解密的密码来源与封装函数。
#include "OcrTuning.h"
#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>
// #define SET_BIT(x, idx) x |= 1u << (idx)

// #define GET_BIT(x, idx) (((x )>> (idx)) & 1u)

namespace op::ocr {

const int op_dict_version = 2;

/*
第 0 代字库
*/
struct word_info_t {
    // char of word
    wchar_t _char[4];
    // char height
    __int16 width, height;
    // char bit ct
    __int32 bit_count;
    word_info_t() : width(0), height(0), bit_count(0) {
        memset(_char, 0, sizeof(_char));
    }
    bool operator==(const word_info_t &rhs) {
        return width == rhs.width && height == rhs.height;
    }
    bool operator!=(const word_info_t &rhs) {
        return width != rhs.width || height != rhs.height;
    }
};
struct word_t {

    // 32 bit a col
    using cline_t = unsigned __int32;
    word_info_t info;
    // char col line
    cline_t clines[32];
    bool operator==(const word_t &rhs) {
        if (info != rhs.info)
            return false;
        for (int i = 0; i < info.width; ++i)
            if (clines[i] != rhs.clines[i])
                return false;
        return true;
    }
    void set_chars(const std::wstring &s) {
        memcpy(info._char, s.c_str(), (std::min)(sizeof(info._char), (s.length() + 1) * sizeof(wchar_t)));
    }
    // 从 dm 字库中 的一个点阵转化为op的点阵
    void fromDm(const wchar_t *str, int ct, const std::wstring &w) {
        int bin[50] = {0};
        constexpr int DM_DICT_HEIGTH = 11;
        ct = (std::min)(ct, 88);
        int i = 0;
        auto hex2bin = [](wchar_t c) { return c <= L'9' ? c - L'0' : c - L'A' + 10; };
        while (i < ct) {

            bin[i / 2] = (hex2bin(str[i]) << 4) | (hex2bin(str[i + 1]));
            i += 2;
        }
        //
        int cols = (ct * 4) / DM_DICT_HEIGTH;
        memset(this, 0x0, sizeof(*this));
        for (int j = 0; j < cols; ++j) {
            for (int i = 0; i < 11; ++i) {
                int idx = j * 11 + i;
                if (GET_BIT(bin[idx >> 3], 7 - (idx & 7))) {
                    SET_BIT(clines[j], 31 - i);
                    ++info.bit_count;
                }
            }
        }
        info.height = DM_DICT_HEIGTH;
        info.width = cols;
        set_chars(w);
    }
};
/*
第 1 代字库
*/
struct word1_info {
    uint8_t w, h;     // max is 255 2B
    uint16_t bit_cnt; // max is 255*255=65025<65536 4B
    wchar_t name[8];  // name 12B
    word1_info() : w(0), h(0), bit_cnt(0) {
    }
};
struct word1_t {
    word1_info info;
    vector<uint8_t> data; // size is (w*h+7)/8
    bool operator==(const word1_t &rhs) {
        if (info.w != rhs.info.w || info.h != rhs.info.h || info.bit_cnt != rhs.info.bit_cnt)
            return false;
        // info 前置过滤后只剩同尺寸候选走到这里；data 按字节 memcmp（先按 info 过滤
        // 使 add_word/erase 的线性扫描常数极小，故不引入额外索引结构）。
        return data.size() == rhs.data.size() &&
               std::memcmp(data.data(), rhs.data.data(), data.size()) == 0;
    }
    void set_chars(const std::wstring &s) {
        const size_t nlen = std::min<size_t>(s.length(), 7);
        memcpy(info.name, s.c_str(), nlen * sizeof(wchar_t));
        info.name[nlen] = L'\0';
    }
    void from_word(word_t &wd) {
        info.w = (uint8_t)wd.info.width;
        info.h = static_cast<uint8_t>(wd.info.height);
        init();
        info.bit_cnt = wd.info.bit_count;
        memcpy(info.name, wd.info._char, 4 * sizeof(wchar_t));
        info.name[3] = 0;
        int idx = 0;

        for (int x = 0; x < info.w; x++) {
            for (int y = 0; y < info.h; y++) {
                if (GET_BIT(wd.clines[x], 31 - y))
                    SET_BIT(data[idx / 8], idx & 7);
                idx++;
            }
        }
    }
    void from_binary(const ImageBin &binary, const rect_t &rc) {
        int x2 = (std::min)(rc.x1 + 255, rc.x2);
        int y2 = (std::min)(rc.y1 + 255, rc.y2);
        info.w = x2 - rc.x1;
        info.h = y2 - rc.y1;
        info.bit_cnt = 0;
        init();
        int idx = 0;
        for (int j = rc.x1; j < x2; ++j) {
            for (int i = rc.y1; i < y2; ++i) {
                auto val = binary.at(i, j);
                if (val == 1) {
                    SET_BIT(data[idx / 8], idx & 7);

                    ++info.bit_cnt;
                }
                ++idx;
            }
        }
    }
    bool from_string(const std::wstring &s) {
        std::vector<std::wstring> vstr;
        split(s, vstr, L"$");
        if (vstr.size() != 3)
            return false;
        wstring name = vstr[0];
        wstring temp = vstr[1];
        wstring dataStr = vstr[2];
        int height = 0, width = 0, bit_count = 0;
        wchar_t tail = L'\0';
        if (swscanf(temp.c_str(), L"%d,%d,%d%c", &height, &width, &bit_count, &tail) != 3)
            return false;
        if (height <= 0 || height > 255 || width <= 0 || width > 255)
            return false;
        if (bit_count <= 0 || bit_count > width * height)
            return false;

        const size_t byte_count = (static_cast<size_t>(width) * static_cast<size_t>(height) + 7u) / 8u;
        // OP 文本条目必须与点阵尺寸完全一致，避免坏数据越界写入。
        if (dataStr.size() != byte_count * 2u)
            return false;
        for (wchar_t ch : dataStr) {
            if (!iswxdigit(ch))
                return false;
        }

        info.h = static_cast<uint8_t>(height);
        info.w = static_cast<uint8_t>(width);
        info.bit_cnt = static_cast<uint16_t>(bit_count);
        init();
        set_chars(name);
        for (size_t i = 0; i < dataStr.length(); i += 2) {
            wchar_t c1 = dataStr[i];
            wchar_t c2 = dataStr[i + 1];
            auto b1 = (uint8_t)hex2bin(c1);
            auto b2 = (uint8_t)hex2bin(c2);
            data[i / 2] = (b1 << 4) + b2;
        }
        return true;
    }
    std::wstring to_string() const {
        constexpr wchar_t hex_digits[] = L"0123456789ABCDEF";
        std::wstring tp = wstring(info.name) + L"$" + std::to_wstring(info.h) + L"," + std::to_wstring(info.w) +
                          L"," + std::to_wstring(info.bit_cnt) + L"$";
        tp.reserve(tp.size() + data.size() * 2);
        for (size_t j = 0; j < data.size(); ++j) {
            const auto byte = static_cast<unsigned char>(data[j]);
            tp.push_back(hex_digits[byte >> 4]);
            tp.push_back(hex_digits[byte & 0x0F]);
        }
        return tp;
    }

    void init() {
        data.resize((info.w * info.h + 7) / 8);
        std::fill(data.begin(), data.end(), 0);
    }
};

namespace dm_dict_compat {

// 大漠字库兼容格式：
// 点阵HEX$文本$左.右.数量$高度
// 这里只负责在导入边界把大漠点阵转换成 OP 的 word1_t，OP 内部仍然只保存自己的字库格式。
inline bool parse_dm_text_word(const std::wstring &s, word1_t &word) {
    std::vector<std::wstring> vstr;
    split(s, vstr, L"$");
    if (vstr.size() != 4 || vstr[0].empty() || vstr[1].empty() || vstr[3].empty())
        return false;

    // 第三个字段是大漠的左/右/数量信息；OP 匹配只需要点阵本身，所以校验格式后不直接使用。
    int left = 0, right = 0, declared_count = 0;
    if (swscanf(vstr[2].c_str(), L"%d.%d.%d", &left, &right, &declared_count) < 3)
        return false;
    (void)left;
    (void)right;
    (void)declared_count;

    wchar_t *end = nullptr;
    const long parsed_height = wcstol(vstr[3].c_str(), &end, 10);
    if (end == vstr[3].c_str() || (end && *end != L'\0') || parsed_height <= 0 || parsed_height > 255)
        return false;

    for (wchar_t ch : vstr[0]) {
        if (!iswxdigit(ch))
            return false;
    }

    (void)parsed_height;

    constexpr int dm_lattice_height = 11;
    const int height = dm_lattice_height;
    const size_t total_bits = vstr[0].size() * 4u;
    if (total_bits < static_cast<size_t>(height))
        return false;

    // 保持和大漠 parserDict 一致：点阵按 MaxHight 切列，默认 MaxHight 为 11。
    // 最后一段“高度”是大漠字库的附加信息，不参与 OP 本地点阵匹配的高宽计算。
    const size_t width = (total_bits % static_cast<size_t>(height)) != 0u
                             ? (total_bits - 1u) / static_cast<size_t>(height)
                             : total_bits / static_cast<size_t>(height);
    if (width == 0 || width > 255u)
        return false;

    word.info.w = static_cast<uint8_t>(width);
    word.info.h = static_cast<uint8_t>(height);
    word.info.bit_cnt = 0;
    word.init();
    word.set_chars(vstr[1]);

    size_t bit_index = 0;
    const size_t bit_count = static_cast<size_t>(word.info.w) * static_cast<size_t>(word.info.h);
    for (wchar_t ch : vstr[0]) {
        const int value = hex2bin(ch);
        for (int bit = 3; bit >= 0; --bit, ++bit_index) {
            if (bit_index >= bit_count)
                continue;
            if (((value >> bit) & 1) == 0)
                continue;

            // 转成 OP 的列优先、低位在前的 bit 存储。
            SET_BIT(word.data[bit_index / 8], bit_index & 7);
            ++word.info.bit_cnt;
        }
    }

    return word.info.bit_cnt > 0;
}

} // namespace dm_dict_compat

namespace dict_entry_importer {

enum class text_entry_format {
    unknown,
    op_entry,
    dm_txt_entry,
};

// 文本字库行/单条字形文本导入分发层。
// 注意：OP 正式字库文件是二进制 .dict，由 Dictionary::read_dict 读取，不经过这里。
// 这里的 OP 三段格式只表示 txt 文本字库、AddDict、GetDict、FetchWord 使用的单条字形文本数据。
inline text_entry_format detect_text_entry_format(const std::wstring &s) {
    std::vector<std::wstring> vstr;
    split(s, vstr, L"$");
    if (vstr.size() == 3)
        return text_entry_format::op_entry;
    if (vstr.size() == 4)
        return text_entry_format::dm_txt_entry;
    return text_entry_format::unknown;
}

inline bool parse_op_text_entry(const std::wstring &s, word1_t &word) {
    return word.from_string(s);
}

inline bool parse_text_dict_entry(const std::wstring &s, word1_t &word) {
    switch (detect_text_entry_format(s)) {
    case text_entry_format::op_entry:
        return parse_op_text_entry(s, word);
    case text_entry_format::dm_txt_entry:
        return dm_dict_compat::parse_dm_text_word(s, word);
    default:
        return false;
    }
}

} // namespace dict_entry_importer

struct Dictionary {
    // SetMemDict 没有文件名，不能靠后缀判断；这里按内存内容识别字库格式。
    enum class memory_format {
        invalid,
        op_binary,
        text,
    };

    // 文件头（8 字节，三版共存）
    //   v0：`word_t` 定长 32 列的旧格式，只读兼容
    //   v1：`_word_count` 是真实条数，上限 32767
    //   v2：`_word_count` 恒为 kExtendedMarker，真实条数在头后紧跟一个 int32
    //       —— 为超过 32767 条的字库准备（GB18030 全集、CJK 扩展区、多库合并）。
    //       只有真的超限才写 v2，否则仍写 v1，避免旧 DLL 读不了新文件。
    static constexpr __int16 kVerOld = 0;
    static constexpr __int16 kVerCompact = 1;
    static constexpr __int16 kVerExtended = 2;
    static constexpr __int16 kExtendedMarker = 0x7FFF;
    // v1 能表达的条数上限（`_word_count` 是 int16）
    static constexpr size_t kCompactMaxWords = static_cast<size_t>(kExtendedMarker);

    struct dict_info_t {
        __int16 _this_ver;   // 0 1 2
        __int16 _word_count; // v0/v1: 真实条数；v2: 恒为 kExtendedMarker
        // check code=_this_ver^_word_count
        __int32 _check_code;
        dict_info_t() : _this_ver(kVerCompact), _word_count(0) {
            _check_code = _word_count ^ _this_ver;
        }
    };
    dict_info_t info;
    Dictionary() {
    }
    std::vector<word1_t> words;
    static bool read_bytes(const unsigned char *buf, size_t size, size_t &offset, void *out, size_t out_size) {
        if (!buf || !out || offset > size || out_size > size - offset)
            return false;
        std::memcpy(out, buf + offset, out_size);
        offset += out_size;
        return true;
    }
    static bool valid_word_info(const word1_info &head) {
        if (head.w == 0 || head.h == 0)
            return false;
        const size_t bit_count = static_cast<size_t>(head.w) * static_cast<size_t>(head.h);
        return head.bit_cnt > 0 && static_cast<size_t>(head.bit_cnt) <= bit_count;
    }
    // v2 头后紧跟的 int32 真实条数
    static bool read_extended_count(const unsigned char *buf, size_t size, size_t &offset, size_t &out) {
        __int32 count = 0;
        if (!read_bytes(buf, size, offset, &count, sizeof(count)))
            return false;
        if (count <= 0)
            return false;
        out = static_cast<size_t>(count);
        return true;
    }
    // OP 二进制字库没有 magic，这里用头部校验和完整长度校验来避免文本误判。
    static bool is_binary_dict_memory(const void *data, size_t size) {
        const auto *buf = static_cast<const unsigned char *>(data);
        size_t offset = 0;
        dict_info_t file_info;
        if (!read_bytes(buf, size, offset, &file_info, sizeof(file_info)))
            return false;
        if (file_info._check_code != (file_info._this_ver ^ file_info._word_count))
            return false;

        size_t word_count = 0;
        if (file_info._this_ver == kVerExtended) {
            if (file_info._word_count != kExtendedMarker)
                return false;
            if (!read_extended_count(buf, size, offset, word_count))
                return false;
        } else {
            if (file_info._word_count <= 0)
                return false;
            word_count = static_cast<size_t>(file_info._word_count);
        }

        if (file_info._this_ver == kVerOld) {
            if (word_count > (size - offset) / sizeof(word_t))
                return false;
            for (size_t i = 0; i < word_count; ++i) {
                word_t old_word;
                if (!read_bytes(buf, size, offset, &old_word, sizeof(old_word)))
                    return false;
                if (old_word.info.width <= 0 || old_word.info.height <= 0 || old_word.info.width > 255 ||
                    old_word.info.height > 255 || old_word.info.bit_count <= 0 ||
                    old_word.info.bit_count > old_word.info.width * old_word.info.height)
                    return false;
            }
            return offset == size;
        }

        if (file_info._this_ver != kVerCompact && file_info._this_ver != kVerExtended)
            return false;

        for (size_t i = 0; i < word_count; ++i) {
            word1_info head;
            if (!read_bytes(buf, size, offset, &head, sizeof(head)))
                return false;
            if (!valid_word_info(head))
                return false;
            const size_t data_size = (static_cast<size_t>(head.w) * static_cast<size_t>(head.h) + 7u) / 8u;
            if (offset > size || data_size > size - offset)
                return false;
            offset += data_size;
        }
        return offset == size;
    }
    // 先识别合法 OP 二进制字库；不符合时，再按文本字库内容处理。
    static memory_format detect_memory_format(const void *data, size_t size) {
        if (!data || size == 0)
            return memory_format::invalid;
        if (is_binary_dict_memory(data, size))
            return memory_format::op_binary;

        const auto *buf = static_cast<const unsigned char *>(data);
        for (size_t i = 0; i < size; ++i) {
            if (buf[i] == '$')
                return memory_format::text;
        }
        return memory_format::invalid;
    }
    void read_dict(const std::wstring &s) {
        if (s.empty())
            return;

        // 批 F：设了密码时只可能是加密封装（二进制），不能再回落大漠文本解析 ——
        // 否则"密码错"会被文本解析器吃成 0 条，调用方看不到真正的错误原因。
        if (!tuning::dict_pwd().empty()) {
            read_binary_dict(s);
            return;
        }

        // SetDict 的入口：优先识别 OP 二进制 .dict；不符合时再按大漠文本字库读取。
        if (read_binary_dict(s))
            return;
        read_dict_dm(s);
    }

    // 批 F（SetDictPwd）：
    //   密码为空 → 走下面的 read_binary_dict_plain，行为与历史逐字节一致（零风险）。
    //   密码非空 → 文件必须是 AES-GCM 密封容器；解封失败（密码错 / 文件没加密）直接返回失败，
    //              绝不"退回明文读"：否则 SetDictPwd 就是个摆设，加密也等于没加。
    bool read_binary_dict(const std::wstring &s) {
        clear();
        const std::string pwd = tuning::dict_pwd();
        if (pwd.empty())
            return read_binary_dict_plain(s);

        std::ifstream file(s, std::ios::in | std::ios::binary);
        if (!file.is_open())
            return false;
        const std::vector<char> raw((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        file.close();
        if (raw.empty())
            return false;

        std::vector<uint8_t> plain;
        if (!tuning::unseal_dict(reinterpret_cast<const uint8_t *>(raw.data()), raw.size(), pwd, plain))
            return false;
        // 解出来的明文就是标准 .dict 字节：交给内存解析器（它有完整的 v0/v1/v2 与越界校验）。
        if (!read_binary_dict_memory(plain.data(), plain.size())) {
            clear();
            return false;
        }
        return true;
    }

    bool read_binary_dict_plain(const std::wstring &s) {
        clear();
        std::fstream file;
        file.open(s, std::ios::in | std::ios::binary);
        if (!file.is_open())
            return false;
        // 读取头信息
        dict_info_t file_info;
        if (!file.read((char *)&file_info, sizeof(file_info))) {
            file.close();
            return false;
        }

        // 校验
        if (file_info._check_code != (file_info._this_ver ^ file_info._word_count)) {
            file.close();
            return false;
        }

        // v2 的真实条数在头后紧跟一个 int32；v0/v1 直接用头里的 int16
        size_t word_count = 0;
        if (file_info._this_ver == kVerExtended) {
            __int32 count32 = 0;
            if (file_info._word_count != kExtendedMarker || !file.read((char *)&count32, sizeof(count32)) ||
                count32 <= 0) {
                file.close();
                return false;
            }
            word_count = static_cast<size_t>(count32);
        } else if (file_info._word_count > 0) {
            word_count = static_cast<size_t>(file_info._word_count);
        } else {
            file.close();
            return false;
        }

        info = file_info;
        if (file_info._this_ver == kVerOld) {
            // old dict format
            words.resize(word_count);
            info._this_ver = kVerCompact;
            word_t tmp;
            for (size_t i = 0; i < words.size(); i++) {
                if (!file.read((char *)&tmp, sizeof(tmp))) {
                    clear();
                    file.close();
                    return false;
                }
                words[i].from_word(tmp);
            }
            info._check_code = info._this_ver ^ info._word_count;
            // file.read((char*)&words[0], sizeof(word_t)*info._word_count);
        } else if (file_info._this_ver == kVerCompact || file_info._this_ver == kVerExtended) {
            // new dict format（v1 与 v2 的条目布局完全一致，只差条数编码）
            words.resize(word_count);
            word1_info head;
            for (size_t i = 0; i < words.size(); i++) {
                if (!file.read((char *)&head, sizeof(head))) {
                    clear();
                    file.close();
                    return false;
                }

                words[i].info = head;
                const size_t nlen = (static_cast<size_t>(head.w) * static_cast<size_t>(head.h) + 7u) / 8u;
                words[i].data.resize(nlen);
                if (!file.read((char *)words[i].data.data(), static_cast<std::streamsize>(nlen))) {
                    clear();
                    file.close();
                    return false;
                }
            }
        } else {
            file.close();
            return false;
        }
        file.close();
        sort_dict();
        return true;
    }
    bool read_binary_dict_memory(const void *data, size_t size) {
        clear();
        if (!is_binary_dict_memory(data, size))
            return false;

        const auto *buf = static_cast<const unsigned char *>(data);
        size_t offset = 0;
        dict_info_t file_info;
        if (!read_bytes(buf, size, offset, &file_info, sizeof(file_info)))
            return false;

        size_t word_count = 0;
        if (file_info._this_ver == kVerExtended) {
            if (!read_extended_count(buf, size, offset, word_count)) {
                clear();
                return false;
            }
        } else {
            word_count = static_cast<size_t>(file_info._word_count);
        }

        info = file_info;
        words.resize(word_count);
        if (file_info._this_ver == kVerOld) {
            info._this_ver = kVerCompact;
            word_t tmp;
            for (size_t i = 0; i < words.size(); ++i) {
                if (!read_bytes(buf, size, offset, &tmp, sizeof(tmp))) {
                    clear();
                    return false;
                }
                words[i].from_word(tmp);
            }
            info._check_code = info._this_ver ^ info._word_count;
        } else if (file_info._this_ver == kVerCompact || file_info._this_ver == kVerExtended) {
            word1_info head;
            for (size_t i = 0; i < words.size(); ++i) {
                if (!read_bytes(buf, size, offset, &head, sizeof(head))) {
                    clear();
                    return false;
                }
                words[i].info = head;
                const size_t data_size = (static_cast<size_t>(head.w) * static_cast<size_t>(head.h) + 7u) / 8u;
                words[i].data.resize(data_size);
                if (!read_bytes(buf, size, offset, words[i].data.data(), data_size)) {
                    clear();
                    return false;
                }
            }
        } else {
            clear();
            return false;
        }

        if (offset != size) {
            clear();
            return false;
        }
        sort_dict();
        return true;
    }
    // 文本字库行读取公共路径：dm 文件导入与内存文本字库仅「流来源 + 行解析入口」不同。
    // 行内是否含 '$' 的预检并入 parse_entry（两个 parse 都先做字段数校验，重复扫描无收益）。
    template <typename Stream, typename ParseEntry> void read_text_dict_stream(Stream &file, ParseEntry parse_entry) {
        std::string str;
        while (std::getline(file, str)) {
            // 用 MultiByteToWideChar(CP_ACP) 替代 mbstowcs：线程安全、不触碰进程全局 locale
            // （旧实现每行 setlocale(LC_ALL,"")，多线程同时加载字库会互相干扰）。
            const int conv_len = MultiByteToWideChar(CP_ACP, 0, str.data(), static_cast<int>(str.size()), nullptr, 0);
            if (conv_len <= 0)
                continue;
            std::wstring wstrResult(static_cast<size_t>(conv_len), L'\0');
            MultiByteToWideChar(CP_ACP, 0, str.data(), static_cast<int>(str.size()), wstrResult.data(), conv_len);
            const std::wstring ss = std::move(wstrResult);
            word1_t wd1;
            if (parse_entry(ss, wd1))
                add_word(wd1);
        }
    }

    void read_dict_dm(const std::wstring &s) {
        clear();
        std::fstream file;
        file.open(s, std::ios::in);
        if (!file.is_open())
            return;
        // 文件导入只接受大漠文本格式；OP 三段文本用于 AddDict 和内存文本字库。
        read_text_dict_stream(file, [](const std::wstring &line, word1_t &wd) {
            return dm_dict_compat::parse_dm_text_word(line, wd);
        });
        file.close();
        sort_dict();
    }
    void read_memory_dict_dm(const char *buf, size_t size) {
        clear();
        std::stringstream file;
        file.write(buf, size);
        read_text_dict_stream(file, [](const std::wstring &line, word1_t &wd) {
            return dict_entry_importer::parse_text_dict_entry(line, wd);
        });
        sort_dict();
    }
    bool read_memory_dict(const void *data, size_t size) {
        // 内存入口支持完整 .dict 字节，也支持按行保存的文本字库。
        switch (detect_memory_format(data, size)) {
        case memory_format::op_binary:
            return read_binary_dict_memory(data, size);
        case memory_format::text:
            read_memory_dict_dm(static_cast<const char *>(data), size);
            return !empty();
        default:
            clear();
            return false;
        }
    }

    // 写 .dict 文件。
    // 返回：成功 true / 失败 false。*dropped 回传被剔除的空名字条数。
    // 空名字条无法用 v1/v2 布局表达，历来在写入时静默剔除 —— 这里把剔除数交给调用方，
    // 并在「一条都不剩」时返回失败：否则会出现「SaveDict 报成功、SetDict 读回 0 条」。
    // 条数超过 32767 才写 v2（头后多一个 int32），否则仍写 v1，保证旧 DLL 能读。
    // 批 F：设了 SetDictPwd 时整体 AES-GCM 密封（对应读取走 read_binary_dict 的解封分支）。
    bool write_dict(const std::wstring &s, long *dropped = nullptr) {
        if (dropped)
            *dropped = 0;

        // 删除所有空的字符
        const size_t before = words.size();
        auto it = words.begin();
        while (it != words.end()) {
            if (it->info.name[0] == L'\0')
                it = words.erase(it);
            else
                ++it;
        }
        if (dropped)
            *dropped = static_cast<long>(before - words.size());

        // 没有一条能写出去：返回失败，绝不留下空文件骗调用方
        if (words.empty())
            return false;

        const bool extended = words.size() > kCompactMaxWords;
        info._this_ver = extended ? kVerExtended : kVerCompact;
        info._word_count = extended ? kExtendedMarker : static_cast<decltype(info._word_count)>(words.size());
        // 设置校验

        info._check_code = info._this_ver ^ info._word_count;

        // 批 F：先把明文布局序列化进内存，再决定"原样落盘"还是"整体密封后落盘"。
        // 密码为空时 payload 就是历史字节流，写出去与改动前完全一致。
        std::vector<char> payload;
        payload.reserve(sizeof(info) + 4 + words.size() * (sizeof(word1_info) + 8));
        payload.insert(payload.end(), reinterpret_cast<const char *>(&info),
                       reinterpret_cast<const char *>(&info) + sizeof(info));
        if (extended) {
            const __int32 count32 = static_cast<__int32>(words.size());
            payload.insert(payload.end(), reinterpret_cast<const char *>(&count32),
                           reinterpret_cast<const char *>(&count32) + sizeof(count32));
        }
        for (size_t i = 0; i < words.size(); i++) {
            const char *head = reinterpret_cast<const char *>(&words[i].info);
            payload.insert(payload.end(), head, head + sizeof(word1_info));
            payload.insert(payload.end(), words[i].data.begin(), words[i].data.end());
        }

        const std::string pwd = tuning::dict_pwd();
        std::vector<uint8_t> sealed;
        if (!pwd.empty()) {
            sealed = tuning::seal_dict(std::string(payload.begin(), payload.end()), pwd);
            // 密封算法不可用（BCrypt 被拒/内存不足）→ 返回失败，绝不把明文写到"加密字库"的位置上。
            if (sealed.empty())
                return false;
        }

        std::fstream file;
        file.open(s, std::ios::out | std::ios::binary);
        if (!file.is_open())
            return false;

        if (pwd.empty())
            file.write(payload.data(), static_cast<std::streamsize>(payload.size()));
        else
            file.write(reinterpret_cast<const char *>(sealed.data()), static_cast<std::streamsize>(sealed.size()));
        const bool written_ok = file.good();
        file.close();
        return written_ok;
    }
    // 从二值图切出的新字形先以空名入库，名字由「取字」阶段补上。
    void add_word(const ImageBin &binary, const rect_t &rc) {
        word1_t word;
        word.from_binary(binary, rc);
        auto it = find(word);
        if (words.empty() || it == words.end()) {
            word.set_chars(L"");

            words.push_back(word);
        } else { // only change char
            // word.set_chars(c);
        }
    }

    void sort_dict() {
        // sort dict(size: big --> small ,cnt: small -->big)
        std::stable_sort(words.begin(), words.end(), [](const word1_t &lhs, const word1_t &rhs) {
            int dh = lhs.info.h - rhs.info.h;
            int dw = lhs.info.w - rhs.info.w;
            return dh > 0 || (dh == 0 && dw > 0) || (dh == 0 && dw == 0 && lhs.info.bit_cnt < rhs.info.bit_cnt);
        });
    }

    // 返回 1 = 新增一条，0 = 点阵已存在（此时只在点阵原有名字为空时补名字）。
    int add_word(const word1_t &word) {
        auto it = find(word);
        if (words.empty() || it == words.end()) {
            words.push_back(word);
            return 1;
        }
        // 只有新名字非空才覆盖。空名覆盖会把已有标注擦成空串，
        // 随后 write_dict 又把它当空名剔除 → 「内存 1 条、文件 0 条」。
        if (word.info.name[0] != L'\0')
            it->set_chars(word.info.name);
        return 0;
    }
    void clear() {
        info._word_count = 0;
        words.clear();
    }
    std::vector<word1_t>::iterator find(const word1_t &word) {
        for (auto it = words.begin(); it != words.end(); ++it)
            if (*it == word)
                return it;
        return words.end();
    }

    void erase(const word1_t &word) {
        auto it = find(word);
        if (!words.empty() && it != words.end())
            words.erase(it);
    }

    // 内存里的条数直接取自容器：`info._word_count` 是 int16，超过 32767 会溢出成负数，
    // 只能表示「文件里的 v1 条数」，不能当运行时真值。
    int size() const {
        return static_cast<int>(words.size());
    }

    bool empty() const {
        return size() == 0;
    }
};

} // namespace op::ocr

#endif // OP_OCR_DICTIONARY_H_
