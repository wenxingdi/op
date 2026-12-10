// 图像句柄池端到端（批次 D 2026-12-10）。
//
// 覆盖：落盘 BMP → OpCvImread → GetInfo/GetData 校验宽高通道与像素 → OpCvClone 独立性
// → Release 后 GetInfo/GetData 必须失败（反向断言：陈旧句柄不得指向新图）
// → OpCvFromBuffer 往返像素一致 → 超上限拒绝 → 中文路径。
//
// 全部走导出的 C API（与 Python/易语言宿主同一入口），不直接碰池实现。

#include <gtest/gtest.h>

#include <op_c_api.h>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "test_support.h"

namespace {

struct CApiContext {
    op_handle handle = OpCreate();
    ~CApiContext() {
        OpDestroy(handle);
    }
};

// 8UC3 BGR 花纹图：每个像素互不相同，避免「纯色恰好相等」的假通过。
cv::Mat makePatternBgr(int width, int height) {
    cv::Mat img(height, width, CV_8UC3);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            img.at<cv::Vec3b>(y, x) =
                cv::Vec3b(static_cast<unsigned char>((x * 7 + y * 13) & 0xFF),
                          static_cast<unsigned char>((x * 29 + y * 3) & 0xFF),
                          static_cast<unsigned char>((x * 5 + y * 47) & 0xFF));
        }
    }
    return img;
}

// 用宽字符 fopen 落盘（cv::imwrite 的 std::string 入参在 Windows 下按 ANSI 解释，
// 中文路径会写失败/读到别的文件；测试要验的正是「中文路径可用」）。
bool writeBmpWide(const std::wstring &path, const cv::Mat &img) {
    std::vector<unsigned char> buffer;
    if (!cv::imencode(".bmp", img, buffer) || buffer.empty()) {
        return false;
    }
    FILE *fp = nullptr;
    if (_wfopen_s(&fp, path.c_str(), L"wb") != 0 || fp == nullptr) {
        return false;
    }
    const size_t written = std::fwrite(buffer.data(), 1, buffer.size(), fp);
    std::fclose(fp);
    return written == buffer.size();
}

std::wstring tempPathFor(const wchar_t *name) {
    wchar_t temp_dir[MAX_PATH] = {0};
    const DWORD len = GetTempPathW(MAX_PATH, temp_dir);
    if (len == 0 || len >= MAX_PATH) {
        return name;
    }
    return (std::filesystem::path(temp_dir) / name).wstring();
}

// 从池里拷走整幅像素（GetData 的裸指针在 Release 前有效）。
std::vector<unsigned char> copyPixels(op_handle ctx, op_handle img, int width, int height, int channels,
                                      int dtype) {
    std::vector<unsigned char> bytes;
    EXPECT_EQ(dtype, 0) << "本用例只处理 uint8";
    auto *data = static_cast<unsigned char *>(OpCvGetData(ctx, img));
    if (data == nullptr) {
        return bytes;
    }
    const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height) * static_cast<size_t>(channels);
    bytes.assign(data, data + count);
    return bytes;
}

} // namespace

TEST(CvHandleTest, ImreadBmpThenGetInfoAndPixels) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    const cv::Mat source = makePatternBgr(13, 7);
    const std::wstring path = tempPathFor(L"op_cvhandle_pattern.bmp");
    ASSERT_TRUE(writeBmpWide(path, source)) << "无法落盘测试 BMP";

    const op_handle img = OpCvImread(api.handle, path.c_str(), -1);
    ASSERT_NE(img, nullptr) << "OpCvImread 应成功";

    int width = -1, height = -1, channels = -1, dtype = -1, ret = -1;
    ASSERT_EQ(OpCvGetInfo(api.handle, img, &width, &height, &channels, &dtype, &ret), 1);
    EXPECT_EQ(ret, 1);
    EXPECT_EQ(width, 13);
    EXPECT_EQ(height, 7);
    EXPECT_EQ(channels, 3);
    EXPECT_EQ(dtype, 0) << "BMP 解码后应是 uint8";

    const std::vector<unsigned char> actual = copyPixels(api.handle, img, width, height, channels, dtype);
    ASSERT_EQ(actual.size(), source.total() * source.elemSize());
    EXPECT_EQ(std::memcmp(actual.data(), source.data, actual.size()), 0) << "读回的像素必须与写入逐字节一致";

    EXPECT_EQ(OpCvRelease(api.handle, img), 1);

    std::filesystem::remove(std::filesystem::path(path));
}

TEST(CvHandleTest, CloneIsIndependentAndStaleHandleFails) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    const cv::Mat source = makePatternBgr(9, 5);
    const std::wstring path = tempPathFor(L"op_cvhandle_clone.bmp");
    ASSERT_TRUE(writeBmpWide(path, source));

    const op_handle img = OpCvImread(api.handle, path.c_str(), -1);
    ASSERT_NE(img, nullptr);

    const op_handle clone = OpCvClone(api.handle, img);
    ASSERT_NE(clone, nullptr) << "OpCvClone 应成功";
    EXPECT_NE(static_cast<long long>(reinterpret_cast<intptr_t>(img)),
              static_cast<long long>(reinterpret_cast<intptr_t>(clone)))
        << "Clone 必须发新句柄";

    // 两条句柄指向不同缓冲（深拷贝），内容一致。
    auto *src_data = static_cast<unsigned char *>(OpCvGetData(api.handle, img));
    auto *clone_data = static_cast<unsigned char *>(OpCvGetData(api.handle, clone));
    ASSERT_NE(src_data, nullptr);
    ASSERT_NE(clone_data, nullptr);
    EXPECT_NE(src_data, clone_data) << "Clone 必须是独立缓冲，不能与源图共享像素";
    EXPECT_EQ(std::memcmp(src_data, clone_data, source.total() * source.elemSize()), 0);

    // 源图释放后，Clone 必须仍可读（引用独立）。
    EXPECT_EQ(OpCvRelease(api.handle, img), 1);
    int width = 0, height = 0, channels = 0, dtype = 0, ret = 0;
    EXPECT_EQ(OpCvGetInfo(api.handle, clone, &width, &height, &channels, &dtype, &ret), 1);
    EXPECT_EQ(width, 9);
    EXPECT_EQ(height, 5);

    // 反向断言：已释放的句柄必须失败，且不得指向新图。
    EXPECT_EQ(OpCvGetInfo(api.handle, img, &width, &height, &channels, &dtype, &ret), 0)
        << "陈旧句柄的 GetInfo 必须失败";
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(width, 0);
    EXPECT_EQ(OpCvGetData(api.handle, img), nullptr) << "陈旧句柄的 GetData 必须返回 nullptr";
    EXPECT_EQ(OpCvRelease(api.handle, img), 0) << "重复 Release 必须失败";

    // 句柄永不复用：新句柄不等于刚释放的那条。
    const op_handle fresh = OpCvImread(api.handle, path.c_str(), -1);
    ASSERT_NE(fresh, nullptr);
    EXPECT_NE(static_cast<long long>(reinterpret_cast<intptr_t>(fresh)),
              static_cast<long long>(reinterpret_cast<intptr_t>(img)))
        << "句柄单调递增、永不复用";
    EXPECT_EQ(OpCvRelease(api.handle, fresh), 1);

    EXPECT_EQ(OpCvRelease(api.handle, clone), 1);
    std::filesystem::remove(std::filesystem::path(path));
}

TEST(CvHandleTest, FromBufferRoundTripPixelExact) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    const int width = 6;
    const int height = 4;
    const cv::Mat source = makePatternBgr(width, height);

    const op_handle img = OpCvFromBuffer(api.handle, source.data, width, height, 3, 0);
    ASSERT_NE(img, nullptr) << "OpCvFromBuffer 应成功";

    int w = -1, h = -1, c = -1, dtype = -1, ret = -1;
    ASSERT_EQ(OpCvGetInfo(api.handle, img, &w, &h, &c, &dtype, &ret), 1);
    EXPECT_EQ(w, width);
    EXPECT_EQ(h, height);
    EXPECT_EQ(c, 3);
    EXPECT_EQ(dtype, 0);

    const std::vector<unsigned char> actual = copyPixels(api.handle, img, w, h, c, dtype);
    ASSERT_EQ(actual.size(), source.total() * source.elemSize());
    EXPECT_EQ(std::memcmp(actual.data(), source.data, actual.size()), 0) << "FromBuffer 往返必须逐字节一致";

    EXPECT_EQ(OpCvRelease(api.handle, img), 1);
}

TEST(CvHandleTest, FromBufferMapsChannelsAndDtype) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    // 4 通道 uint8：channels=4, dtype=0
    std::vector<unsigned char> bgra(2 * 3 * 4, 0x5A);
    const op_handle bgra_handle = OpCvFromBuffer(api.handle, bgra.data(), 2, 3, 4, 0);
    ASSERT_NE(bgra_handle, nullptr);
    int w = 0, h = 0, c = 0, dtype = -1, ret = 0;
    ASSERT_EQ(OpCvGetInfo(api.handle, bgra_handle, &w, &h, &c, &dtype, &ret), 1);
    EXPECT_EQ(c, 4);
    EXPECT_EQ(dtype, 0);

    // float32（dtype=2）：GetInfo 必须回报 2
    std::vector<float> floats(2 * 2, 1.5F);
    const op_handle f32_handle = OpCvFromBuffer(api.handle, floats.data(), 2, 2, 1, 2);
    ASSERT_NE(f32_handle, nullptr);
    ASSERT_EQ(OpCvGetInfo(api.handle, f32_handle, &w, &h, &c, &dtype, &ret), 1);
    EXPECT_EQ(w, 2);
    EXPECT_EQ(h, 2);
    EXPECT_EQ(c, 1);
    EXPECT_EQ(dtype, 2) << "float32 必须映射回 dtype=2";

    // 反向断言：非法 channels / dtype / 尺寸一律拒绝（返回 0 句柄）。
    EXPECT_EQ(OpCvFromBuffer(api.handle, bgra.data(), 2, 3, 2, 0), nullptr) << "channels=2 必须拒绝";
    EXPECT_EQ(OpCvFromBuffer(api.handle, bgra.data(), 2, 3, 5, 0), nullptr) << "channels=5 必须拒绝";
    EXPECT_EQ(OpCvFromBuffer(api.handle, bgra.data(), 2, 3, 3, 9), nullptr) << "dtype=9 必须拒绝";
    EXPECT_EQ(OpCvFromBuffer(api.handle, nullptr, 2, 3, 3, 0), nullptr) << "data=null 必须拒绝";
    EXPECT_EQ(OpCvFromBuffer(api.handle, bgra.data(), 0, 3, 3, 0), nullptr) << "width=0 必须拒绝";
    EXPECT_EQ(OpCvFromBuffer(api.handle, bgra.data(), 2, -1, 3, 0), nullptr) << "height<0 必须拒绝";

    EXPECT_EQ(OpCvRelease(api.handle, bgra_handle), 1);
    EXPECT_EQ(OpCvRelease(api.handle, f32_handle), 1);
}

TEST(CvHandleTest, FromBufferCopiesInputBuffer) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    std::vector<unsigned char> buffer(3 * 3 * 3, 0x11);
    const op_handle img = OpCvFromBuffer(api.handle, buffer.data(), 3, 3, 3, 0);
    ASSERT_NE(img, nullptr);

    // 调用方改自己的 buffer 不应影响池内图像（FromBuffer 是深拷贝）。
    std::fill(buffer.begin(), buffer.end(), 0xEE);

    auto *data = static_cast<unsigned char *>(OpCvGetData(api.handle, img));
    ASSERT_NE(data, nullptr);
    EXPECT_EQ(data[0], 0x11) << "FromBuffer 必须深拷贝，调用方 buffer 生命周期与池解耦";

    EXPECT_EQ(OpCvRelease(api.handle, img), 1);
}

TEST(CvHandleTest, ImreadSupportsChinesePath) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    const std::wstring dir = tempPathFor(L"op_cvhandle_中文目录");
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(dir), ec);
    const std::wstring path = (std::filesystem::path(dir) / L"图案_测试.bmp").wstring();

    const cv::Mat source = makePatternBgr(8, 6);
    ASSERT_TRUE(writeBmpWide(path, source)) << "无法在中文路径落盘";

    const op_handle img = OpCvImread(api.handle, path.c_str(), -1);
    ASSERT_NE(img, nullptr) << "中文路径必须能读（不能走 ANSI 的 cv::imread）";

    int w = 0, h = 0, c = 0, dtype = -1, ret = 0;
    ASSERT_EQ(OpCvGetInfo(api.handle, img, &w, &h, &c, &dtype, &ret), 1);
    EXPECT_EQ(w, 8);
    EXPECT_EQ(h, 6);
    EXPECT_EQ(c, 3);

    const std::vector<unsigned char> actual = copyPixels(api.handle, img, w, h, c, dtype);
    ASSERT_EQ(actual.size(), source.total() * source.elemSize());
    EXPECT_EQ(std::memcmp(actual.data(), source.data, actual.size()), 0);

    EXPECT_EQ(OpCvRelease(api.handle, img), 1);
    std::filesystem::remove_all(std::filesystem::path(dir), ec);

    // 反向断言：不存在的文件必须返回 0 句柄。
    EXPECT_EQ(OpCvImread(api.handle, (std::filesystem::path(dir) / L"不存在.bmp").wstring().c_str(), -1), nullptr);
}

TEST(CvHandleTest, RejectsExcessHandles) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    // 池上限 4096：一直申请直到出现失败，成功数不得超过上限。
    const int kProbe = 4200;
    std::vector<op_handle> handles;
    handles.reserve(kProbe);
    const unsigned char pixel[4] = {1, 2, 3, 4};
    for (int i = 0; i < kProbe; ++i) {
        const op_handle h = OpCvFromBuffer(api.handle, pixel, 1, 1, 4, 0);
        if (h == nullptr) {
            break;
        }
        handles.push_back(h);
    }

    EXPECT_LT(static_cast<int>(handles.size()), kProbe) << "超上限必须拒绝，不能无限增长";
    EXPECT_LE(static_cast<int>(handles.size()), 4096) << "成功申请的句柄数不能超过池上限";
    EXPECT_GT(static_cast<int>(handles.size()), 0) << "上限前的申请必须成功";

    // 全满时再申请仍是 0。
    EXPECT_EQ(OpCvFromBuffer(api.handle, pixel, 1, 1, 4, 0), nullptr);

    for (op_handle h : handles) {
        EXPECT_EQ(OpCvRelease(api.handle, h), 1);
    }

    // 释放后有位置了，申请必须重新成功（上限是「占用数」而非「累计发号数」）。
    const op_handle after = OpCvFromBuffer(api.handle, pixel, 1, 1, 4, 0);
    EXPECT_NE(after, nullptr) << "释放后必须能再申请";
    if (after != nullptr) {
        EXPECT_EQ(OpCvRelease(api.handle, after), 1);
    }
}

TEST(CvHandleTest, RejectsInvalidHandleInputs) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    int w = -1, h = -1, c = -1, dtype = -1, ret = -1;

    // img 为空 / 上下文为空：一律失败，不得解引用。
    EXPECT_EQ(OpCvGetInfo(api.handle, nullptr, &w, &h, &c, &dtype, &ret), 0);
    EXPECT_EQ(OpCvGetData(api.handle, nullptr), nullptr);
    EXPECT_EQ(OpCvRelease(api.handle, nullptr), 0);
    EXPECT_EQ(OpCvClone(api.handle, nullptr), nullptr);

    EXPECT_EQ(OpCvImread(nullptr, L"whatever.bmp", -1), nullptr);
    EXPECT_EQ(OpCvFromBuffer(nullptr, "ab", 1, 1, 1, 0), nullptr);

    // 凭空编造的句柄（从未发放）必须失败。
    const op_handle bogus = reinterpret_cast<op_handle>(static_cast<intptr_t>(999999));
    EXPECT_EQ(OpCvGetInfo(api.handle, bogus, &w, &h, &c, &dtype, &ret), 0);
    EXPECT_EQ(OpCvGetData(api.handle, bogus), nullptr);
    EXPECT_EQ(OpCvRelease(api.handle, bogus), 0);

    // 负句柄（int64 符号位）同样必须失败。
    const op_handle negative = reinterpret_cast<op_handle>(static_cast<intptr_t>(-1));
    EXPECT_EQ(OpCvGetInfo(api.handle, negative, &w, &h, &c, &dtype, &ret), 0);
    EXPECT_EQ(OpCvGetData(api.handle, negative), nullptr);
    EXPECT_EQ(OpCvRelease(api.handle, negative), 0);
}
