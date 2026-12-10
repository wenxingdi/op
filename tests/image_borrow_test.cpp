// 图像零拷贝借用视图自测（2026-12-10）
//
// 背景：找图入口原先 `_src = *img`（Image 拷贝赋值 = create + memcpy 整图），
// 1600x900 每次约 5.6ms，占找图端到端耗时的九成以上。改为借用后归零。
// 借用一旦在所有权上出错（错误 free 别人的缓冲）就是内存破坏，
// 因此这里把所有权契约钉死。
//
// 反向验证方式：把 Image::release() 的 `if (pdata && owns_data) free(pdata);`
// 改成无条件 `free(pdata)`，则 BorrowDoesNotFreeSourceBuffer 会在堆上炸
// （double free / 堆损坏），LocalCreateAfterBorrowAllocatesFresh 会断言失败。

#include <gtest/gtest.h>

#include <cstring>
#include <memory>
#include <vector>

#include "../libop/image/Image.h"

// Image 定义在 namespace op 里。
using op::Image;

namespace {

// 造一张 w*h 的 BGRA 图，像素值由 seed 决定（带随机性，便于发现越界读写）。
std::vector<unsigned char> make_pixels(int w, int h, unsigned char seed) {
    std::vector<unsigned char> buf(size_t(w) * size_t(h) * 4);
    for (size_t i = 0; i < buf.size(); ++i)
        buf[i] = static_cast<unsigned char>((i * 31 + seed) & 0xFF);
    return buf;
}

} // namespace

// 借用视图直接指向源缓冲：像素指针相同、尺寸相同、不拥有所有权。
TEST(ImageBorrowTest, BorrowAliasesSourceWithoutCopy) {
    const int w = 64, h = 48;
    auto src = make_pixels(w, h, 7);

    Image view;
    view.borrow(w, h, src.data());

    EXPECT_EQ(view.width, w);
    EXPECT_EQ(view.height, h);
    EXPECT_EQ(view.pdata, src.data()) << "借用必须是同一块内存，不允许复制";
    EXPECT_TRUE(view.is_borrowed());
    EXPECT_FALSE(view.empty());
}

// 核心反向点：释放借用视图绝不能 free 源缓冲。
// 若 release() 忽略 owns_data，这里会 double free（源 vector 析构时再 free 一次）。
TEST(ImageBorrowTest, BorrowDoesNotFreeSourceBuffer) {
    const int w = 32, h = 32;
    auto owned = std::make_unique<std::vector<unsigned char>>(make_pixels(w, h, 3));
    unsigned char *raw = owned->data();

    {
        Image view;
        view.borrow(w, h, raw);
        // view 析构（release）后源缓冲必须仍然完整可用。
    }

    ASSERT_EQ(owned->size(), size_t(w) * size_t(h) * 4);
    // 逐字节校验内容未被破坏（若被 free，读到的要么崩溃要么是堆元数据）。
    auto expect = make_pixels(w, h, 3);
    EXPECT_EQ(0, std::memcmp(owned->data(), expect.data(), expect.size()));
    EXPECT_EQ(raw, owned->data());
}

// 显式 release() 同样不能动源缓冲，且释放后变空。
TEST(ImageBorrowTest, ReleaseOnBorrowedLeavesSourceIntact) {
    const int w = 16, h = 16;
    auto src = make_pixels(w, h, 11);
    const auto before = src;

    Image view;
    view.borrow(w, h, src.data());
    view.release();

    EXPECT_TRUE(view.empty());
    EXPECT_EQ(view.pdata, nullptr);
    EXPECT_EQ(0, std::memcmp(src.data(), before.data(), before.size()));
}

// 借用之后调用 create()：不能 realloc 别人的内存，必须新分配自有缓冲。
// 反向点：若 create() 无条件 realloc(pdata)，会破坏/释放源缓冲 -> 源内容被改写或崩溃。
TEST(ImageBorrowTest, LocalCreateAfterBorrowAllocatesFresh) {
    const int w = 24, h = 24;
    auto src = make_pixels(w, h, 5);
    const auto before = src;
    unsigned char *src_raw = src.data();

    Image view;
    view.borrow(w, h, src_raw);
    view.create(8, 8); // 转成自有缓冲

    EXPECT_FALSE(view.is_borrowed()) << "create() 之后必须恢复自有所有权";
    EXPECT_EQ(view.width, 8);
    EXPECT_EQ(view.height, 8);
    EXPECT_NE(view.pdata, src_raw) << "create() 不能复用借用的外部指针";
    EXPECT_EQ(0, std::memcmp(src.data(), before.data(), before.size()))
        << "源缓冲内容必须原封不动";
}

// 拷贝构造一份借用视图：修图是深拷贝，拷贝出来的是独立自有缓冲。
TEST(ImageBorrowTest, CopyOfBorrowedIsIndependentDeepCopy) {
    const int w = 20, h = 10;
    auto src = make_pixels(w, h, 2);

    Image view;
    view.borrow(w, h, src.data());

    Image copy(view);
    EXPECT_FALSE(copy.is_borrowed());
    EXPECT_NE(copy.pdata, src.data());
    EXPECT_EQ(copy.width, w);
    EXPECT_EQ(copy.height, h);
    EXPECT_EQ(0, std::memcmp(copy.pdata, src.data(), size_t(w) * h * 4));

    // 改拷贝不影响源
    copy.pdata[0] = static_cast<unsigned char>(copy.pdata[0] ^ 0xFF);
    EXPECT_NE(copy.pdata[0], src[0]);
}

// move 语义要把所有权标志一起搬走：搬走后源对象不能再 free 这块借用内存。
TEST(ImageBorrowTest, MoveCarriesOwnershipFlag) {
    const int w = 12, h = 12;
    auto src = make_pixels(w, h, 9);
    const auto before = src;

    Image a;
    a.borrow(w, h, src.data());
    {
        Image b{std::move(a)}; // 花括号避免 most vexing parse（`Image b(std::move(a));` 会被当函数声明）
        EXPECT_TRUE(b.is_borrowed());
        // b 析构 -> release：因为是借用，不得 free
    }
    EXPECT_EQ(0, std::memcmp(src.data(), before.data(), before.size()));
}
