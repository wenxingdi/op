// 批次 E（2026-12-10）：内存类型化搜索的序列化实现。
// 纯函数层：不持有句柄、不读日志、不抛异常，任何非法输入都返回空串（上层据此拒绝，
// 绝不能让空特征码流进 FindData —— 空特征码在扫描器里会退化成"匹配一切"）。

#include "OpMemoryEx.h"

#include <Windows.h>

#include <cstring>
#include <cstdint>
#include <vector>

namespace op {
namespace memex {

namespace {
const char kHexDigits[] = "0123456789ABCDEF";
} // namespace

size_t IntTypeSize(long type) {
    switch (type) {
        case 0: // i32
        case 4: // u32
            return 4;
        case 1: // i16
        case 5: // u16
            return 2;
        case 2: // i8
        case 6: // u8
            return 1;
        case 3: // i64
            return 8;
        default:
            return 0; // 非法类型
    }
}

std::wstring BytesToHex(const unsigned char *bytes, size_t size) {
    if (!bytes || size == 0)
        return std::wstring();
    std::wstring out;
    out.reserve(size * 2);
    for (size_t i = 0; i < size; ++i) {
        out.push_back(static_cast<wchar_t>(kHexDigits[(bytes[i] >> 4) & 0x0F]));
        out.push_back(static_cast<wchar_t>(kHexDigits[bytes[i] & 0x0F]));
    }
    return out;
}

std::wstring PatternInt(long long value, long type) {
    const size_t width = IntTypeSize(type);
    if (width == 0)
        return std::wstring();
    // 先转成无符号再逐字节取低 width 字节：负数靠二进制补码自然截断，
    // 不需要为每个类型写"截断掩码"（写掩码才是容易出错的地方）。
    unsigned char buf[8] = {0};
    const uint64_t bits = static_cast<uint64_t>(value);
    for (size_t i = 0; i < width; ++i)
        buf[i] = static_cast<unsigned char>((bits >> (i * 8)) & 0xFF);
    return BytesToHex(buf, width);
}

std::wstring PatternFloat(float value) {
    // 目标平台是 x86/x64 小端，memcpy 出来的字节序即小端。
    // 走 memcpy 而不是逐位运算：-0.0f / 次正规数 / NaN 的位模式都能原样保住。
    unsigned char buf[sizeof(float)] = {0};
    std::memcpy(buf, &value, sizeof(float));
    return BytesToHex(buf, sizeof(float));
}

std::wstring PatternDouble(double value) {
    unsigned char buf[sizeof(double)] = {0};
    std::memcpy(buf, &value, sizeof(double));
    return BytesToHex(buf, sizeof(double));
}

std::wstring PatternString(const std::wstring &value, long type) {
    // 空串必须拒绝：序列化成一个"只含结尾 0"的特征码后，FindData 会把它
    // 当成 1 字节特征码去扫全内存，是一条必然命中且无意义的路径。
    if (value.empty())
        return std::wstring();
    if (type < 0 || type > 2)
        return std::wstring();

    if (type == 1) {
        // UTF-16LE：宽字符原始字节 + 2 字节结尾 0（与 WriteString type=1 一致）
        const size_t chars = value.size();
        std::vector<unsigned char> buf(chars * 2 + 2, 0);
        for (size_t i = 0; i < chars; ++i) {
            const uint16_t unit = static_cast<uint16_t>(value[i]);
            buf[i * 2] = static_cast<unsigned char>(unit & 0xFF);
            buf[i * 2 + 1] = static_cast<unsigned char>((unit >> 8) & 0xFF);
        }
        return BytesToHex(buf.data(), buf.size());
    }

    // type 0 = ANSI/GBK（本机代码页，与 WriteString 同口径）；type 2 = UTF-8。
    const UINT cp = (type == 0) ? CP_ACP : CP_UTF8;
    const int wide_len = static_cast<int>(value.size());
    const int need = ::WideCharToMultiByte(cp, 0, value.c_str(), wide_len, nullptr, 0, nullptr, nullptr);
    if (need <= 0)
        return std::wstring();
    std::vector<unsigned char> buf(static_cast<size_t>(need) + 1, 0); // 末字节留给结尾 0
    const int got = ::WideCharToMultiByte(cp, 0, value.c_str(), wide_len,
                                          reinterpret_cast<char *>(buf.data()), need, nullptr, nullptr);
    if (got != need)
        return std::wstring();
    return BytesToHex(buf.data(), static_cast<size_t>(need) + 1);
}

} // namespace memex
} // namespace op
