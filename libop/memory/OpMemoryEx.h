#pragma once
#ifndef OP_MEMORY_OP_MEMORY_EX_H_
#define OP_MEMORY_OP_MEMORY_EX_H_

// 批次 E（2026-12-10）：内存类型化搜索的序列化核心。
// 这里是**纯函数**，只依赖 <string>，不碰 BlackBone / Windows 句柄，
// 因此 tests/memory_typo_test.cpp 可以把 OpMemoryEx.cpp 直接编进 op_test 单测
// （op_com 只导出 op.def 里的符号，任何对 ProcessMemory 成员的引用都会 LNK2019）。
//
// 序列化口径与 ProcessMemory::WriteInt / WriteFloat / WriteDouble / WriteString 的
// 落盘字节**完全一致**（小端 + 大写十六进制 + 无分隔符），这样 FindInt/FindString
// 的期望值可以直接用已知的 WriteInt/WriteString 结果做交叉校验。

#include <string>

namespace op {
namespace memex {

// 大漠整数类型编号 -> 字节宽度；非法类型返回 0。
// 0=i32 1=i16 2=i8 3=i64 4=u32 5=u16 6=u8（与 ProcessMemory::IntTypeSize 同口径）。
// 注意：这里**故意**没有直接调用 ProcessMemory::IntTypeSize —— 那会把本文件
// 拖进 op_com 的链接依赖；两份宽度表由单测按十六进制长度钉住。
size_t IntTypeSize(long type);

// 把 [bytes, bytes+size) 转成大写十六进制串（无分隔符，'\0' 输出前检查）。
std::wstring BytesToHex(const unsigned char *bytes, size_t size);

// 整数 -> 小端特征码（大写十六进制）。value 按目标类型宽度截断：i8 取低 8 位、
// 负数保留二进制补码（-1 → "FFFFFFFF"，i32 口径）。非法 type 返回空串。
//   PatternInt(0x12345678, 0) == L"78563412"
//   PatternInt(-2, 1)         == L"FFFE"          (i16)
//   PatternInt(0x1122, 2)     == L"22"            (i8 截断)
std::wstring PatternInt(long long value, long type);

// float 按 IEEE-754 单精度位模式序列化（小端）。
//   PatternFloat(1.0f) == L"0000803F"
std::wstring PatternFloat(float value);

// double 按 IEEE-754 双精度位模式序列化（小端）。
//   PatternDouble(1.0) == L"000000000000F03F"
std::wstring PatternDouble(double value);

// 字符串 -> 特征码（大写十六进制），**含结尾 0**（与 WriteString 的 nullTerminated 一致，
// 否则 "abc" 会命中 "abcdef" 的前 3 字节，属于逻辑错而不是性能问题）。
// type：0=ANSI/GBK（本机代码页） 1=UTF-16LE 2=UTF-8。
// 非法 type **或空串**返回空串 —— 空串若序列化成 L"" 会被上层当成"匹配一切"，
// 必须由调用方显式拒绝（FindString 里会拒绝并写日志）。
//   PatternString(L"AB", 1) == L"410042000000"
std::wstring PatternString(const std::wstring &value, long type);

} // namespace memex
} // namespace op

#endif // OP_MEMORY_OP_MEMORY_EX_H_
