// 颜色/类型转换测试（批 A 新增 2026-12-10）。
//
// 覆盖：OpRGB2BGR / OpBGR2RGB（红蓝互换），以及它们与既有 OpHex2RGB / OpGetColorHex
// 的一致性 —— 重点是把"交换到底换的是哪两位"钉死，避免以后有人把 RGB2BGR 写成恒等变换还能全绿。
//
// 反向断言：故意构造一个"不该相等"的期望值，证明用例真的在做变换而不是空转。

#include "op_c_api.h"

#include <gtest/gtest.h>

#include <string>

namespace {

std::wstring call_str(const wchar_t *(*fn)(op_handle, const wchar_t *), op_handle h, const wchar_t *in) {
    const wchar_t *p = fn(h, in);
    return p ? p : L"";
}

class ColorConvertTest : public ::testing::Test {
  protected:
    void SetUp() override {
        handle = OpCreate();
        ASSERT_NE(handle, nullptr);
    }
    void TearDown() override {
        if (handle)
            OpDestroy(handle);
    }
    op_handle handle = nullptr;
};

// 6 位串：R 与 B 交换，G 不动
TEST_F(ColorConvertTest, SixDigitSwapsRedAndBlueOnly) {
    EXPECT_EQ(call_str(OpRGB2BGR, handle, L"112233"), L"332211");
    EXPECT_EQ(call_str(OpBGR2RGB, handle, L"332211"), L"112233");
    // G 必须原样待在中间：写死一个 R==B 的串不能证明 G 没被换，所以取全不相同的值
    EXPECT_EQ(call_str(OpRGB2BGR, handle, L"FF8000"), L"0080FF");
}

// 两个方向是同一个变换（互为逆运算，等于自逆）
TEST_F(ColorConvertTest, BothDirectionsAreTheSameSwap) {
    const std::wstring a = call_str(OpRGB2BGR, handle, L"123456");
    const std::wstring b = call_str(OpBGR2RGB, handle, L"123456");
    EXPECT_EQ(a, b) << L"两个方向应当是同一个 R↔B 交换";
    // 连续换两次回到原值（自逆性）
    EXPECT_EQ(call_str(OpRGB2BGR, handle, a.c_str()), L"123456");
}

// 8 位串：保持 alpha 在前，只换后面的 R/B
TEST_F(ColorConvertTest, EightDigitKeepsAlpha) {
    EXPECT_EQ(call_str(OpRGB2BGR, handle, L"80FF8000"), L"800080FF");
    EXPECT_EQ(call_str(OpRGB2BGR, handle, L"00112233"), L"00332211");
}

// 输出统一大写
TEST_F(ColorConvertTest, OutputIsUppercase) {
    EXPECT_EQ(call_str(OpRGB2BGR, handle, L"aabbcc"), L"CCBBAA") << L"输入小写时输出应为大写";
}

// 与 OpHex2RGB 交叉验证：转换后的串解码回来的 R 必须等于原串的 B
TEST_F(ColorConvertTest, ConsistentWithHex2RGB) {
    int r = 0, g = 0, b = 0;
    ASSERT_EQ(OpHex2RGB(handle, L"3366CC", &r, &g, &b), 1);
    EXPECT_EQ(r, 0x33);
    EXPECT_EQ(g, 0x66);
    EXPECT_EQ(b, 0xCC);

    int r2 = 0, g2 = 0, b2 = 0;
    ASSERT_EQ(OpHex2RGB(handle, L"CC6633", &r2, &g2, &b2), 1); // 手工互换后的串
    const std::wstring swapped = call_str(OpRGB2BGR, handle, L"3366CC");
    EXPECT_EQ(swapped, L"CC6633");
    // 真正的一致性判据：交换后的 R == 原 B，交换后的 B == 原 R，G 不变
    EXPECT_EQ(r2, b);
    EXPECT_EQ(b2, r);
    EXPECT_EQ(g2, g);
}

// 非法输入返回空串（不是返回原串 —— 返回原串会被误当成转换成功）
TEST_F(ColorConvertTest, InvalidInputReturnsEmpty) {
    EXPECT_EQ(call_str(OpRGB2BGR, handle, L""), L"");
    EXPECT_EQ(call_str(OpRGB2BGR, handle, L"zzzzzz"), L"");
    EXPECT_EQ(call_str(OpRGB2BGR, handle, nullptr), L"");
}

// 反向断言：交换结果必须**不等于**原串（除非 R==B），否则实现退化成了恒等变换
TEST_F(ColorConvertTest, ReverseCheckNotIdentity) {
    const std::wstring in = L"112233";
    const std::wstring out = call_str(OpRGB2BGR, handle, in.c_str());
    EXPECT_NE(out, in) << L"RGB2BGR 退化成了恒等变换";
    // 幂等性必须**不**成立（否则就是恒等）
    EXPECT_NE(call_str(OpRGB2BGR, handle, out.c_str()), out);
}

} // namespace
