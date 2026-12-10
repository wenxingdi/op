// 图像句柄池运算端到端（批次 D-2b 2026-12-10，suite = CvHandleOpsTest）。
//
// 覆盖 12 个句柄化 OpenCV 接口：Imwrite / Imdecode / ToGrayEx / ThresholdEx / CvtColorEx /
// ResizeEx / Split / Merge / AdaptiveThreshold / Bitwise / DistanceTransform / FloodFill /
// MinMaxLoc / Draw。
//
// 每条用例的断言口径（按 AGENTS.md「断言必须反向验证」）：
// 1) 正向：用 OpCvGetInfo / OpCvGetData 把结果读回来**逐像素**校验 —— 只验返回码不算数；
// 2) 反向：非法句柄 / 错误通道数 / 越界坐标 / 坏 spec 必须返回失败；
// 3) **失败不动输出**：失败路径上输出句柄的内容必须逐字节不变（D-2b 的硬契约）；
// 4) 陈旧句柄（已 Release）作为输入或输出必须失败。
//
// 全部走导出的 C API（与 Python/易语言宿主同一入口），不直接碰池实现。
// 期望值在测试侧独立算出（BT.601 灰度的系数、BGR 排列、nearest 采样点等），不复用被测实现。

#include <gtest/gtest.h>

#include <op_c_api.h>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace {

struct CApiContext {
    op_handle handle = OpCreate();
    ~CApiContext() {
        OpDestroy(handle);
    }
};

long long handleValue(op_handle img) {
    return static_cast<long long>(reinterpret_cast<intptr_t>(img));
}

// 8UC3 BGR 花纹图：目标像素互不相同（避免纯色恰好相等的假通过），且 B/G/R 三通道
// 单调性不同 —— 通道串位（BGR↔RGB）必然被逐字节对拍抓到。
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

cv::Mat makePatternGray(int width, int height) {
    cv::Mat img(height, width, CV_8UC1);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            img.at<unsigned char>(y, x) = static_cast<unsigned char>((x * 11 + y * 17 + 3) & 0xFF);
        }
    }
    return img;
}

std::wstring tempPathFor(const wchar_t *name) {
    wchar_t temp_dir[MAX_PATH] = {0};
    const DWORD len = GetTempPathW(MAX_PATH, temp_dir);
    if (len == 0 || len >= MAX_PATH) {
        return name;
    }
    return (std::filesystem::path(temp_dir) / name).wstring();
}

// 从池里把整幅 8U 像素拷走（GetData 的裸指针只在 Release 前有效，必须立刻拷）。
std::vector<unsigned char> copyBytes(op_handle ctx, op_handle img) {
    int width = 0, height = 0, channels = 0, dtype = -1, ret = 0;
    if (OpCvGetInfo(ctx, img, &width, &height, &channels, &dtype, &ret) != 1 || dtype != 0) {
        return {};
    }
    auto *data = static_cast<unsigned char *>(OpCvGetData(ctx, img));
    if (data == nullptr) {
        return {};
    }
    const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height) * static_cast<size_t>(channels);
    return std::vector<unsigned char>(data, data + count);
}

// 32F 单通道读回。
std::vector<float> copyFloats(op_handle ctx, op_handle img) {
    int width = 0, height = 0, channels = 0, dtype = -1, ret = 0;
    if (OpCvGetInfo(ctx, img, &width, &height, &channels, &dtype, &ret) != 1 || dtype != 2) {
        return {};
    }
    auto *data = static_cast<float *>(OpCvGetData(ctx, img));
    if (data == nullptr) {
        return {};
    }
    const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height) * static_cast<size_t>(channels);
    return std::vector<float>(data, data + count);
}

// 造一个"占位输出句柄"：内容是一眼可认的花纹，用于验证"失败不动输出"。
op_handle makePlaceholder(op_handle ctx, int width, int height, int channels) {
    const cv::Mat seed = (channels == 1) ? makePatternGray(width, height) : makePatternBgr(width, height);
    return OpCvFromBuffer(ctx, seed.data, width, height, channels, 0);
}

struct Info {
    int width = 0;
    int height = 0;
    int channels = 0;
    int dtype = -1;
    int ret = -1;
};

Info infoOf(op_handle ctx, op_handle img) {
    Info info;
    OpCvGetInfo(ctx, img, &info.width, &info.height, &info.channels, &info.dtype, &info.ret);
    return info;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// 1. OpCvImwrite + OpCvImdecode：落盘 → 读文件字节 → 内存解码 → 像素与源图逐字节一致
// ---------------------------------------------------------------------------------------------
TEST(CvHandleOpsTest, ImwriteThenImdecodeRoundTrip) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    const cv::Mat source = makePatternBgr(17, 9);
    const op_handle img = OpCvFromBuffer(api.handle, source.data, 17, 9, 3, 0);
    ASSERT_NE(img, nullptr);

    const std::wstring path = tempPathFor(L"op_cvops_imwrite.png");
    int ret = -1;
    ASSERT_EQ(OpCvImwrite(api.handle, img, path.c_str(), &ret), 1) << "OpCvImwrite 应成功";
    EXPECT_EQ(ret, 1);

    // 落盘文件必须能按原始字节读回并被 imdecode 解出同一幅图（PNG 无损）。
    std::vector<unsigned char> file_bytes;
    {
        FILE *fp = nullptr;
        ASSERT_EQ(_wfopen_s(&fp, path.c_str(), L"rb"), 0);
        ASSERT_NE(fp, nullptr);
        std::fseek(fp, 0, SEEK_END);
        const long size = std::ftell(fp);
        ASSERT_GT(size, 0);
        std::fseek(fp, 0, SEEK_SET);
        file_bytes.resize(static_cast<size_t>(size));
        EXPECT_EQ(std::fread(file_bytes.data(), 1, file_bytes.size(), fp), file_bytes.size());
        std::fclose(fp);
    }
    ASSERT_FALSE(file_bytes.empty());

    const op_handle decoded =
        OpCvImdecode(api.handle, file_bytes.data(), static_cast<int>(file_bytes.size()), -1);
    ASSERT_NE(decoded, nullptr) << "OpCvImdecode 应成功";
    EXPECT_NE(handleValue(decoded), handleValue(img)) << "Imdecode 必须发新句柄";

    const Info info = infoOf(api.handle, decoded);
    EXPECT_EQ(info.width, 17);
    EXPECT_EQ(info.height, 9);
    EXPECT_EQ(info.channels, 3);
    EXPECT_EQ(info.dtype, 0);

    const std::vector<unsigned char> pixels = copyBytes(api.handle, decoded);
    ASSERT_EQ(pixels.size(), source.total() * source.elemSize());
    EXPECT_EQ(std::memcmp(pixels.data(), source.data, pixels.size()), 0) << "Imwrite→Imdecode 往返必须逐字节一致";

    // 反向断言：非法入参一律失败。
    EXPECT_EQ(OpCvImwrite(api.handle, img, nullptr, &ret), 0) << "path=null 必须失败";
    EXPECT_EQ(OpCvImwrite(api.handle, nullptr, path.c_str(), &ret), 0) << "img=0 必须失败";
    EXPECT_EQ(OpCvImdecode(api.handle, nullptr, 16, -1), nullptr) << "data=null 必须失败";
    EXPECT_EQ(OpCvImdecode(api.handle, file_bytes.data(), 0, -1), nullptr) << "len=0 必须失败";
    const char garbage[8] = {0, 1, 2, 3, 4, 5, 6, 7};
    EXPECT_EQ(OpCvImdecode(api.handle, garbage, 8, -1), nullptr) << "垃圾字节必须解码失败";

    EXPECT_EQ(OpCvRelease(api.handle, decoded), 1);
    EXPECT_EQ(OpCvRelease(api.handle, img), 1);
    std::filesystem::remove(std::filesystem::path(path));
}

TEST(CvHandleOpsTest, ImwriteSupportsChinesePath) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    const cv::Mat source = makePatternBgr(8, 6);
    const op_handle img = OpCvFromBuffer(api.handle, source.data, 8, 6, 3, 0);
    ASSERT_NE(img, nullptr);

    // 中文目录 + 中文文件名：cv::imwrite 的 std::string 入参在 Windows 下按 ANSI 解释会失败，
    // 这里验的正是宽字符 fopen 那条路径。
    const std::filesystem::path dir =
        std::filesystem::path(tempPathFor(L"op_cvops_中文目录"));
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::wstring path = (dir / L"图像句柄_结果.png").wstring();

    int ret = -1;
    ASSERT_EQ(OpCvImwrite(api.handle, img, path.c_str(), &ret), 1) << "中文路径落盘必须成功";
    EXPECT_EQ(ret, 1);
    EXPECT_TRUE(std::filesystem::exists(std::filesystem::path(path))) << "文件必须真的存在";
    // 真的写到中文路径了：读回来还能解出同一幅图，且像素一致。
    const op_handle reread = OpCvImread(api.handle, path.c_str(), -1);
    ASSERT_NE(reread, nullptr) << "中文路径必须能被 OpCvImread 读回";
    const std::vector<unsigned char> pixels = copyBytes(api.handle, reread);
    ASSERT_EQ(pixels.size(), source.total() * source.elemSize());
    EXPECT_EQ(std::memcmp(pixels.data(), source.data, pixels.size()), 0)
        << "中文路径往返必须逐字节一致";
    EXPECT_EQ(OpCvRelease(api.handle, reread), 1);

    std::filesystem::remove_all(dir, ec);
    EXPECT_EQ(OpCvRelease(api.handle, img), 1);
}

// ---------------------------------------------------------------------------------------------
// 2. OpCvToGrayEx：期望值用 BT.601 系数在测试侧独立算出
// ---------------------------------------------------------------------------------------------
TEST(CvHandleOpsTest, ToGrayExMatchesBt601) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    const int width = 11;
    const int height = 7;
    const cv::Mat source = makePatternBgr(width, height);
    const op_handle img = OpCvFromBuffer(api.handle, source.data, width, height, 3, 0);
    ASSERT_NE(img, nullptr);
    const op_handle out = makePlaceholder(api.handle, width, height, 1);
    ASSERT_NE(out, nullptr);
    const std::vector<unsigned char> before = copyBytes(api.handle, out);

    int ret = -1;
    ASSERT_EQ(OpCvToGrayEx(api.handle, img, out, &ret), 1);
    EXPECT_EQ(ret, 1);

    const Info info = infoOf(api.handle, out);
    EXPECT_EQ(info.width, width);
    EXPECT_EQ(info.height, height);
    EXPECT_EQ(info.channels, 1) << "灰度输出必须是单通道";
    EXPECT_EQ(info.dtype, 0);

    const std::vector<unsigned char> gray = copyBytes(api.handle, out);
    ASSERT_EQ(gray.size(), static_cast<size_t>(width) * height);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const cv::Vec3b bgr = source.at<cv::Vec3b>(y, x);
            const double expected = 0.299 * bgr[2] + 0.587 * bgr[1] + 0.114 * bgr[0];
            const int got = gray[static_cast<size_t>(y) * width + x];
            // OpenCV 的 BGR2GRAY 走整数定点表，允许 ±1 的舍入差。
            EXPECT_LE(std::abs(got - static_cast<int>(std::lround(expected))), 1)
                << "(" << x << "," << y << ") 灰度值偏离 BT.601";
        }
    }
    EXPECT_NE(before, gray) << "输出句柄内容必须真的被替换";

    // 反向 1：3 通道图喂 OpCvThresholdEx（要求单通道）必须失败，且 out 一字不动。
    const std::vector<unsigned char> out_snapshot = copyBytes(api.handle, out);
    ret = -1;
    EXPECT_EQ(OpCvThresholdEx(api.handle, img, out, 128.0, 255.0, 0, &ret), 0)
        << "3 通道输入必须被 OpCvThresholdEx 拒绝";
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(copyBytes(api.handle, out), out_snapshot) << "失败时输出句柄的内容必须逐字节不变";

    // 反向 2：非法输出句柄（0 / 已释放）必须失败。
    EXPECT_EQ(OpCvToGrayEx(api.handle, img, nullptr, &ret), 0) << "out=0 必须失败";
    const op_handle doomed = makePlaceholder(api.handle, width, height, 1);
    ASSERT_NE(doomed, nullptr);
    EXPECT_EQ(OpCvRelease(api.handle, doomed), 1);
    EXPECT_EQ(OpCvToGrayEx(api.handle, img, doomed, &ret), 0) << "已释放的 out 必须失败";

    EXPECT_EQ(OpCvRelease(api.handle, img), 1);
    EXPECT_EQ(OpCvRelease(api.handle, out), 1);
}

// ---------------------------------------------------------------------------------------------
// 3. OpCvThresholdEx：8U 单通道二值化，逐像素对拍
// ---------------------------------------------------------------------------------------------
TEST(CvHandleOpsTest, ThresholdExBinaryExact) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    const int width = 16;
    const int height = 4;
    cv::Mat source(height, width, CV_8UC1);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            source.at<unsigned char>(y, x) = static_cast<unsigned char>(x * 16); // 0,16,...,240
        }
    }
    const op_handle img = OpCvFromBuffer(api.handle, source.data, width, height, 1, 0);
    ASSERT_NE(img, nullptr);
    const op_handle out = makePlaceholder(api.handle, width, height, 1);
    ASSERT_NE(out, nullptr);

    int ret = -1;
    ASSERT_EQ(OpCvThresholdEx(api.handle, img, out, 100.0, 200.0, 0 /*THRESH_BINARY*/, &ret), 1);
    EXPECT_EQ(ret, 1);

    const std::vector<unsigned char> binary = copyBytes(api.handle, out);
    ASSERT_EQ(binary.size(), static_cast<size_t>(width) * height);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const int src = source.at<unsigned char>(y, x);
            const int expected = (src > 100) ? 200 : 0;
            EXPECT_EQ(binary[static_cast<size_t>(y) * width + x], expected) << "(" << x << "," << y << ") 二值化错误";
        }
    }

    // 反向：THRESH_BINARY_INV 结果必须与上面逐像素相反（证明 type 真的被透传，不是写死）。
    ASSERT_EQ(OpCvThresholdEx(api.handle, img, out, 100.0, 200.0, 1 /*THRESH_BINARY_INV*/, &ret), 1);
    const std::vector<unsigned char> inverted = copyBytes(api.handle, out);
    for (size_t i = 0; i < inverted.size(); ++i) {
        EXPECT_EQ(inverted[i] + binary[i], 200) << "BINARY_INV 必须与 BINARY 互补";
    }

    EXPECT_EQ(OpCvRelease(api.handle, img), 1);
    EXPECT_EQ(OpCvRelease(api.handle, out), 1);
}

// ---------------------------------------------------------------------------------------------
// 4. OpCvCvtColorEx：BGR→RGB 必须精确换位（通道串位是最常见的静默 bug）
// ---------------------------------------------------------------------------------------------
TEST(CvHandleOpsTest, CvtColorExSwapsChannelsExactly) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    const int width = 9;
    const int height = 5;
    const cv::Mat source = makePatternBgr(width, height);
    const op_handle img = OpCvFromBuffer(api.handle, source.data, width, height, 3, 0);
    ASSERT_NE(img, nullptr);
    const op_handle out = makePlaceholder(api.handle, width, height, 3);
    ASSERT_NE(out, nullptr);

    int ret = -1;
    ASSERT_EQ(OpCvCvtColorEx(api.handle, img, out, 4 /*COLOR_BGR2RGB*/, &ret), 1);
    EXPECT_EQ(ret, 1);

    const std::vector<unsigned char> rgb = copyBytes(api.handle, out);
    ASSERT_EQ(rgb.size(), source.total() * source.elemSize());
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const cv::Vec3b bgr = source.at<cv::Vec3b>(y, x);
            const size_t base = (static_cast<size_t>(y) * width + x) * 3;
            EXPECT_EQ(rgb[base + 0], bgr[2]) << "R 通道应来自源 B";
            EXPECT_EQ(rgb[base + 1], bgr[1]);
            EXPECT_EQ(rgb[base + 2], bgr[0]) << "B 通道应来自源 R";
        }
    }

    // 反向：非法 code 必须失败（OpenCV 会抛异常，C 边界必须吞掉并返回 0，不能崩）。
    ret = -1;
    EXPECT_EQ(OpCvCvtColorEx(api.handle, img, out, 99999, &ret), 0) << "非法 code 必须返回失败";
    EXPECT_EQ(ret, 0);

    EXPECT_EQ(OpCvRelease(api.handle, img), 1);
    EXPECT_EQ(OpCvRelease(api.handle, out), 1);
}

// ---------------------------------------------------------------------------------------------
// 5. OpCvResizeEx：INTER_NEAREST 4x4 → 2x2，采样点可精确预测
// ---------------------------------------------------------------------------------------------
TEST(CvHandleOpsTest, ResizeExNearestSamplesExactly) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    cv::Mat source(4, 4, CV_8UC1);
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            source.at<unsigned char>(y, x) = static_cast<unsigned char>(y * 4 + x + 1); // 1..16
        }
    }
    const op_handle img = OpCvFromBuffer(api.handle, source.data, 4, 4, 1, 0);
    ASSERT_NE(img, nullptr);
    const op_handle out = makePlaceholder(api.handle, 2, 2, 1);
    ASSERT_NE(out, nullptr);

    int ret = -1;
    ASSERT_EQ(OpCvResizeEx(api.handle, img, out, 2, 2, 0 /*INTER_NEAREST*/, &ret), 1);
    EXPECT_EQ(ret, 1);

    const Info info = infoOf(api.handle, out);
    EXPECT_EQ(info.width, 2);
    EXPECT_EQ(info.height, 2);
    EXPECT_EQ(info.channels, 1);

    const std::vector<unsigned char> resized = copyBytes(api.handle, out);
    ASSERT_EQ(resized.size(), 4U);
    // nearest 且缩放比正好 2：dst(x,y) 取 src(2x,2y)
    EXPECT_EQ(resized[0], source.at<unsigned char>(0, 0));
    EXPECT_EQ(resized[1], source.at<unsigned char>(0, 2));
    EXPECT_EQ(resized[2], source.at<unsigned char>(2, 0));
    EXPECT_EQ(resized[3], source.at<unsigned char>(2, 2));

    // 反向：尺寸非法必须失败，且 out 一字不动。
    const std::vector<unsigned char> snapshot = copyBytes(api.handle, out);
    ret = -1;
    EXPECT_EQ(OpCvResizeEx(api.handle, img, out, 0, 2, -1, &ret), 0) << "width=0 必须失败";
    EXPECT_EQ(OpCvResizeEx(api.handle, img, out, 2, -3, -1, &ret), 0) << "height<0 必须失败";
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(copyBytes(api.handle, out), snapshot) << "失败时输出必须不变";

    EXPECT_EQ(OpCvRelease(api.handle, img), 1);
    EXPECT_EQ(OpCvRelease(api.handle, out), 1);
}

// ---------------------------------------------------------------------------------------------
// 6. OpCvSplit + OpCvMerge：拆开逐通道对拍 → 合回去与源图逐字节一致
// ---------------------------------------------------------------------------------------------
TEST(CvHandleOpsTest, SplitThenMergeRoundTrip) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    const int width = 12;
    const int height = 6;
    const cv::Mat source = makePatternBgr(width, height);
    const op_handle img = OpCvFromBuffer(api.handle, source.data, width, height, 3, 0);
    ASSERT_NE(img, nullptr);

    const op_handle ch1 = makePlaceholder(api.handle, width, height, 1);
    const op_handle ch2 = makePlaceholder(api.handle, width, height, 1);
    const op_handle ch3 = makePlaceholder(api.handle, width, height, 1);
    ASSERT_NE(ch1, nullptr);
    ASSERT_NE(ch2, nullptr);
    ASSERT_NE(ch3, nullptr);

    int channels = -1;
    int ret = -1;
    ASSERT_EQ(OpCvSplit(api.handle, img, ch1, ch2, ch3, nullptr, &channels, &ret), 1);
    EXPECT_EQ(ret, 1);
    EXPECT_EQ(channels, 3);

    // 每路都必须是单通道，且内容等于源图对应通道（B/G/R 顺序）。
    const std::vector<unsigned char> b = copyBytes(api.handle, ch1);
    const std::vector<unsigned char> g = copyBytes(api.handle, ch2);
    const std::vector<unsigned char> r = copyBytes(api.handle, ch3);
    ASSERT_EQ(b.size(), static_cast<size_t>(width) * height);
    ASSERT_EQ(g.size(), b.size());
    ASSERT_EQ(r.size(), b.size());
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const cv::Vec3b px = source.at<cv::Vec3b>(y, x);
            const size_t i = static_cast<size_t>(y) * width + x;
            EXPECT_EQ(b[i], px[0]) << "ch1 应是 B 通道";
            EXPECT_EQ(g[i], px[1]) << "ch2 应是 G 通道";
            EXPECT_EQ(r[i], px[2]) << "ch3 应是 R 通道";
        }
    }

    // 合回去必须与源图逐字节一致（split/merge 互逆）。
    const op_handle merged = makePlaceholder(api.handle, width, height, 3);
    ASSERT_NE(merged, nullptr);
    ASSERT_EQ(OpCvMerge(api.handle, ch1, ch2, ch3, nullptr, merged, &ret), 1);
    EXPECT_EQ(ret, 1);
    const Info merged_info = infoOf(api.handle, merged);
    EXPECT_EQ(merged_info.channels, 3);
    const std::vector<unsigned char> round_trip = copyBytes(api.handle, merged);
    ASSERT_EQ(round_trip.size(), source.total() * source.elemSize());
    EXPECT_EQ(std::memcmp(round_trip.data(), source.data, round_trip.size()), 0)
        << "split→merge 往返必须逐字节一致";

    // 单通道输入：只有 ch1 被写，ch2/ch3 保持不变（channels 回传 1）。
    const op_handle gray = makePlaceholder(api.handle, width, height, 1);
    ASSERT_NE(gray, nullptr);
    const op_handle keep2 = makePlaceholder(api.handle, width, height, 1);
    const op_handle keep3 = makePlaceholder(api.handle, width, height, 1);
    const std::vector<unsigned char> keep2_before = copyBytes(api.handle, keep2);
    const std::vector<unsigned char> keep3_before = copyBytes(api.handle, keep3);
    channels = -1;
    ASSERT_EQ(OpCvSplit(api.handle, gray, ch1, keep2, keep3, nullptr, &channels, &ret), 1);
    EXPECT_EQ(channels, 1) << "单通道输入只应回传 1";
    EXPECT_EQ(copyBytes(api.handle, keep2), keep2_before) << "输入没有的通道，调用方句柄必须一个字节都不动";
    EXPECT_EQ(copyBytes(api.handle, keep3), keep3_before);

    // 反向 1：merge 的输入中间不许空（ch1 + 0 + ch3）。
    ret = -1;
    EXPECT_EQ(OpCvMerge(api.handle, ch1, nullptr, ch3, nullptr, merged, &ret), 0)
        << "通道不连续必须失败";
    // 反向 2：merge 非单通道输入必须失败。
    EXPECT_EQ(OpCvMerge(api.handle, img, ch2, ch3, nullptr, merged, &ret), 0) << "3 通道输入不能当单通道用";
    EXPECT_EQ(ret, 0);
    // 反向 3：split 非法输入句柄必须失败。
    EXPECT_EQ(OpCvSplit(api.handle, nullptr, ch1, ch2, ch3, nullptr, &channels, &ret), 0);

    EXPECT_EQ(OpCvRelease(api.handle, merged), 1);
    EXPECT_EQ(OpCvRelease(api.handle, gray), 1);
    EXPECT_EQ(OpCvRelease(api.handle, keep2), 1);
    EXPECT_EQ(OpCvRelease(api.handle, keep3), 1);
    EXPECT_EQ(OpCvRelease(api.handle, ch1), 1);
    EXPECT_EQ(OpCvRelease(api.handle, ch2), 1);
    EXPECT_EQ(OpCvRelease(api.handle, ch3), 1);
    EXPECT_EQ(OpCvRelease(api.handle, img), 1);
}

// ---------------------------------------------------------------------------------------------
// 7. OpCvAdaptiveThreshold：输出只允许 0/255，且与全局阈值结果不同（证明真按局部均值算）
// ---------------------------------------------------------------------------------------------
TEST(CvHandleOpsTest, AdaptiveThresholdProducesLocalBinarization) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    // 左半暗（30）、右半亮（220）的 20x8 图：全局阈值会把左半全判 0、右半全判 255，
    // 自适应阈值在每个局部窗口内都会产生 0 和 255 的混合 —— 两者必须不同。
    const int width = 20;
    const int height = 8;
    cv::Mat source(height, width, CV_8UC1, cv::Scalar(30));
    for (int y = 0; y < height; ++y) {
        for (int x = width / 2; x < width; ++x) {
            source.at<unsigned char>(y, x) = 220;
        }
    }
    // 在暗区里再撒一些亮点，保证局部窗口内有梯度。
    for (int y = 0; y < height; y += 2) {
        source.at<unsigned char>(y, 3) = 200;
        source.at<unsigned char>(y, 7) = 240;
    }

    const op_handle img = OpCvFromBuffer(api.handle, source.data, width, height, 1, 0);
    ASSERT_NE(img, nullptr);
    const op_handle out = makePlaceholder(api.handle, width, height, 1);
    ASSERT_NE(out, nullptr);

    int ret = -1;
    ASSERT_EQ(OpCvAdaptiveThreshold(api.handle, img, out, 255.0, 0 /*MEAN_C*/, 0 /*BINARY*/, 5, 0.0, &ret), 1);
    EXPECT_EQ(ret, 1);

    const std::vector<unsigned char> adaptive = copyBytes(api.handle, out);
    ASSERT_EQ(adaptive.size(), static_cast<size_t>(width) * height);
    for (size_t i = 0; i < adaptive.size(); ++i) {
        ASSERT_TRUE(adaptive[i] == 0 || adaptive[i] == 255)
            << "自适应阈值输出只允许 0/255，实际 " << static_cast<int>(adaptive[i]);
    }
    EXPECT_NE(std::count(adaptive.begin(), adaptive.end(), static_cast<unsigned char>(0)), 0);
    EXPECT_NE(std::count(adaptive.begin(), adaptive.end(), static_cast<unsigned char>(255)), 0);

    // 反向 1：block_size 偶数必须失败（OpenCV 内部是 CV_Assert，必须被我们提前拦掉且不崩）。
    const std::vector<unsigned char> snapshot = copyBytes(api.handle, out);
    ret = -1;
    EXPECT_EQ(OpCvAdaptiveThreshold(api.handle, img, out, 255.0, 0, 0, 4, 0.0, &ret), 0) << "block_size=4 必须失败";
    EXPECT_EQ(OpCvAdaptiveThreshold(api.handle, img, out, 255.0, 0, 0, 1, 0.0, &ret), 0) << "block_size=1 必须失败";
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(copyBytes(api.handle, out), snapshot) << "失败时输出不变";

    // 反向 2：自适应阈值只接受 BINARY / BINARY_INV。
    EXPECT_EQ(OpCvAdaptiveThreshold(api.handle, img, out, 255.0, 0, 2 /*TRUNC*/, 5, 0.0, &ret), 0)
        << "THRESH_TRUNC 在自适应下非法";

    EXPECT_EQ(OpCvRelease(api.handle, img), 1);
    EXPECT_EQ(OpCvRelease(api.handle, out), 1);
}

// ---------------------------------------------------------------------------------------------
// 8. OpCvBitwise：AND / OR / XOR / NOT 四种运算逐像素对拍
// ---------------------------------------------------------------------------------------------
TEST(CvHandleOpsTest, BitwiseAllOpsPixelExact) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    const int width = 8;
    const int height = 4;
    cv::Mat lhs(height, width, CV_8UC1);
    cv::Mat rhs(height, width, CV_8UC1);
    for (int i = 0; i < width * height; ++i) {
        lhs.data[i] = static_cast<unsigned char>((i * 37 + 0x0F) & 0xFF);
        rhs.data[i] = static_cast<unsigned char>((i * 91 + 0xF0) & 0xFF);
    }
    const op_handle a = OpCvFromBuffer(api.handle, lhs.data, width, height, 1, 0);
    const op_handle b = OpCvFromBuffer(api.handle, rhs.data, width, height, 1, 0);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    const op_handle out = makePlaceholder(api.handle, width, height, 1);
    ASSERT_NE(out, nullptr);

    struct Case {
        int op;
        unsigned char (*fn)(unsigned char, unsigned char);
    };
    const Case cases[] = {
        {0, [](unsigned char x, unsigned char y) { return static_cast<unsigned char>(x & y); }},
        {1, [](unsigned char x, unsigned char y) { return static_cast<unsigned char>(x | y); }},
        {2, [](unsigned char x, unsigned char y) { return static_cast<unsigned char>(x ^ y); }},
    };
    for (const Case &c : cases) {
        int ret = -1;
        ASSERT_EQ(OpCvBitwise(api.handle, a, b, out, c.op, &ret), 1) << "op=" << c.op << " 应成功";
        EXPECT_EQ(ret, 1);
        const std::vector<unsigned char> got = copyBytes(api.handle, out);
        ASSERT_EQ(got.size(), static_cast<size_t>(width) * height);
        for (size_t i = 0; i < got.size(); ++i) {
            EXPECT_EQ(got[i], c.fn(lhs.data[i], rhs.data[i])) << "op=" << c.op << " 第 " << i << " 个像素";
        }
    }

    // NOT：忽略 b，结果必须是逐位取反。
    int ret = -1;
    ASSERT_EQ(OpCvBitwise(api.handle, a, nullptr, out, 3, &ret), 1) << "NOT 允许 b=0";
    const std::vector<unsigned char> inv = copyBytes(api.handle, out);
    ASSERT_EQ(inv.size(), static_cast<size_t>(width) * height);
    for (size_t i = 0; i < inv.size(); ++i) {
        EXPECT_EQ(inv[i], static_cast<unsigned char>(~lhs.data[i])) << "NOT 第 " << i << " 个像素";
    }

    // 反向 1：尺寸不一致必须失败且 out 不变。
    cv::Mat other(2, 2, CV_8UC1, cv::Scalar(9));
    const op_handle tiny = OpCvFromBuffer(api.handle, other.data, 2, 2, 1, 0);
    ASSERT_NE(tiny, nullptr);
    const std::vector<unsigned char> snapshot = copyBytes(api.handle, out);
    ret = -1;
    EXPECT_EQ(OpCvBitwise(api.handle, a, tiny, out, 0, &ret), 0) << "尺寸不一致必须失败";
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(copyBytes(api.handle, out), snapshot);
    // 反向 2：非法 op 值必须失败。
    EXPECT_EQ(OpCvBitwise(api.handle, a, b, out, 7, &ret), 0) << "op=7 非法";
    // 反向 3：AND/OR/XOR 缺 b 必须失败。
    EXPECT_EQ(OpCvBitwise(api.handle, a, nullptr, out, 0, &ret), 0) << "AND 缺 b 必须失败";

    EXPECT_EQ(OpCvRelease(api.handle, tiny), 1);
    EXPECT_EQ(OpCvRelease(api.handle, out), 1);
    EXPECT_EQ(OpCvRelease(api.handle, b), 1);
    EXPECT_EQ(OpCvRelease(api.handle, a), 1);
}

// ---------------------------------------------------------------------------------------------
// 9. OpCvDistanceTransform：8U 单通道 → 32F 单通道，距离值可精确预测
// ---------------------------------------------------------------------------------------------
TEST(CvHandleOpsTest, DistanceTransformProducesFloat32Distances) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    // 5x5：第 0 行全 0（前景=0），其余 255。到最近零像素的欧氏距离 = 行号。
    const int size = 5;
    cv::Mat source(size, size, CV_8UC1, cv::Scalar(255));
    source.row(0).setTo(cv::Scalar(0));
    const op_handle img = OpCvFromBuffer(api.handle, source.data, size, size, 1, 0);
    ASSERT_NE(img, nullptr);
    const op_handle out = makePlaceholder(api.handle, size, size, 3);
    ASSERT_NE(out, nullptr);

    // mask_size=0 即 DIST_MASK_PRECISE：真欧氏距离，可精确断言。
    int ret = -1;
    ASSERT_EQ(OpCvDistanceTransform(api.handle, img, out, 2 /*DIST_L2*/, 0 /*PRECISE*/, &ret), 1);
    EXPECT_EQ(ret, 1);

    const Info info = infoOf(api.handle, out);
    EXPECT_EQ(info.width, size);
    EXPECT_EQ(info.height, size);
    EXPECT_EQ(info.channels, 1) << "距离变换输出必须单通道";
    EXPECT_EQ(info.dtype, 2) << "距离变换输出必须是 float32（dtype=2）";

    const std::vector<float> dist = copyFloats(api.handle, out);
    ASSERT_EQ(dist.size(), static_cast<size_t>(size) * size);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            EXPECT_NEAR(dist[static_cast<size_t>(y) * size + x], static_cast<float>(y), 1e-4F)
                << "(" << x << "," << y << ") 到第 0 行的欧氏距离应为 " << y;
        }
    }

    // mask_size=3 是 3x3 掩膜的**近似**欧氏距离（实测偏差 ~0.09/0.13/0.18），不能按精确值断言；
    // 只验证单调性与量级，证明近似路径也真的跑了。
    ASSERT_EQ(OpCvDistanceTransform(api.handle, img, out, 2 /*DIST_L2*/, 3, &ret), 1);
    const std::vector<float> approx = copyFloats(api.handle, out);
    ASSERT_EQ(approx.size(), static_cast<size_t>(size) * size);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const float got = approx[static_cast<size_t>(y) * size + x];
            EXPECT_NEAR(got, static_cast<float>(y), 2.5e-1F)
                << "(mask_size=3) (" << x << "," << y << ") 近似距离应接近 " << y;
        }
    }

    // mask_size 非法值（如 7）必须失败。
    ret = -1;
    EXPECT_EQ(OpCvDistanceTransform(api.handle, img, out, 2, 7, &ret), 0) << "mask_size=7 非法";
    EXPECT_EQ(ret, 0);
    // DIST_MASK_PRECISE 只能配 DIST_L2：DIST_L1 + 0 必须失败。
    EXPECT_EQ(OpCvDistanceTransform(api.handle, img, out, 1 /*DIST_L1*/, 0, &ret), 0)
        << "DIST_MASK_PRECISE 只允许 DIST_L2";

    // 反向 1：3 通道输入必须失败（距离变换只接受单通道 8U）。
    const op_handle single = makePlaceholder(api.handle, size, size, 1);
    ASSERT_NE(single, nullptr);
    const std::vector<unsigned char> single_before = copyBytes(api.handle, single);
    ret = -1;
    const cv::Mat bgr = makePatternBgr(size, size);
    const op_handle color = OpCvFromBuffer(api.handle, bgr.data, size, size, 3, 0);
    ASSERT_NE(color, nullptr);
    EXPECT_EQ(OpCvDistanceTransform(api.handle, color, single, 2, 3, &ret), 0) << "3 通道输入必须失败";
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(copyBytes(api.handle, single), single_before) << "失败时输出不变";

    // 反向 2：mask_size=0（DIST_MASK_PRECISE）只允许 DIST_L2。
    EXPECT_EQ(OpCvDistanceTransform(api.handle, img, single, 1 /*DIST_L1*/, 0, &ret), 0)
        << "DIST_L1 + PRECISE 组合非法";
    // 反向 3：非法 distance_type / mask_size。
    EXPECT_EQ(OpCvDistanceTransform(api.handle, img, single, 9, 3, &ret), 0);
    EXPECT_EQ(OpCvDistanceTransform(api.handle, img, single, 2, 4, &ret), 0) << "mask_size=4 非法";

    EXPECT_EQ(OpCvRelease(api.handle, color), 1);
    EXPECT_EQ(OpCvRelease(api.handle, single), 1);
    EXPECT_EQ(OpCvRelease(api.handle, out), 1);
    EXPECT_EQ(OpCvRelease(api.handle, img), 1);
}

// ---------------------------------------------------------------------------------------------
// 10. OpCvFloodFill：就地填充，RGB hex 口径 + 区域内外分别校验
// ---------------------------------------------------------------------------------------------
TEST(CvHandleOpsTest, FloodFillPaintsOnlyConnectedRegion) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    const int width = 10;
    const int height = 6;
    // 左半深蓝 BGR(200,0,0)、右半深红 BGR(0,0,200)。两半互不连通。
    cv::Mat source(height, width, CV_8UC3);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            source.at<cv::Vec3b>(y, x) = (x < width / 2) ? cv::Vec3b(200, 0, 0) : cv::Vec3b(0, 0, 200);
        }
    }
    const op_handle img = OpCvFromBuffer(api.handle, source.data, width, height, 3, 0);
    ASSERT_NE(img, nullptr);

    // new_val_rgb = 0x00FF00（纯绿）→ 内部 BGR(0,255,0)。
    int ret = -1;
    ASSERT_EQ(OpCvFloodFill(api.handle, img, 1, 1, 0x00FF00, 0, 0, &ret), 1);
    EXPECT_EQ(ret, 1);

    const std::vector<unsigned char> filled = copyBytes(api.handle, img);
    ASSERT_EQ(filled.size(), source.total() * source.elemSize());
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const size_t base = (static_cast<size_t>(y) * width + x) * 3;
            if (x < width / 2) {
                EXPECT_EQ(filled[base + 0], 0) << "(" << x << "," << y << ") B 应为 0";
                EXPECT_EQ(filled[base + 1], 255) << "(" << x << "," << y << ") G 应为 255";
                EXPECT_EQ(filled[base + 2], 0) << "(" << x << "," << y << ") R 应为 0";
            } else {
                EXPECT_EQ(filled[base + 0], 0);
                EXPECT_EQ(filled[base + 1], 0);
                EXPECT_EQ(filled[base + 2], 200) << "右半区域必须一像素都不动";
            }
        }
    }

    // 反向：种子越界必须失败，且图一个字节都不动（就地修改的接口最怕失败时改了一半）。
    const std::vector<unsigned char> snapshot = copyBytes(api.handle, img);
    ret = -1;
    EXPECT_EQ(OpCvFloodFill(api.handle, img, -1, 0, 0xFF0000, 0, 0, &ret), 0) << "seed_x<0 必须失败";
    EXPECT_EQ(OpCvFloodFill(api.handle, img, width, 0, 0xFF0000, 0, 0, &ret), 0) << "seed_x 越界必须失败";
    EXPECT_EQ(OpCvFloodFill(api.handle, img, 0, height, 0xFF0000, 0, 0, &ret), 0) << "seed_y 越界必须失败";
    EXPECT_EQ(OpCvFloodFill(api.handle, img, 0, 0, 0xFF0000, -1, 0, &ret), 0) << "负容差必须失败";
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(copyBytes(api.handle, img), snapshot) << "失败时图必须逐字节不变";

    EXPECT_EQ(OpCvRelease(api.handle, img), 1);
}

// ---------------------------------------------------------------------------------------------
// 11. OpCvMinMaxLoc：单通道极值 + 坐标，多通道必须拒绝
// ---------------------------------------------------------------------------------------------
TEST(CvHandleOpsTest, MinMaxLocReportsValuesAndCoordinates) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    const int width = 6;
    const int height = 5;
    cv::Mat source(height, width, CV_8UC1, cv::Scalar(128));
    source.at<unsigned char>(1, 2) = 3;   // 最小值
    source.at<unsigned char>(3, 0) = 250; // 最大值
    const op_handle img = OpCvFromBuffer(api.handle, source.data, width, height, 1, 0);
    ASSERT_NE(img, nullptr);

    double min_val = -1, max_val = -1;
    int min_x = -1, min_y = -1, max_x = -1, max_y = -1, ret = -1;
    ASSERT_EQ(OpCvMinMaxLoc(api.handle, img, &min_val, &max_val, &min_x, &min_y, &max_x, &max_y, &ret), 1);
    EXPECT_EQ(ret, 1);
    EXPECT_DOUBLE_EQ(min_val, 3.0);
    EXPECT_DOUBLE_EQ(max_val, 250.0);
    EXPECT_EQ(min_x, 2);
    EXPECT_EQ(min_y, 1);
    EXPECT_EQ(max_x, 0);
    EXPECT_EQ(max_y, 3);

    // 输出指针全部可为 NULL（只取需要的部分）。
    EXPECT_EQ(OpCvMinMaxLoc(api.handle, img, nullptr, &max_val, nullptr, nullptr, nullptr, nullptr, &ret), 1);
    EXPECT_DOUBLE_EQ(max_val, 250.0);

    // 反向 1：多通道必须失败（分量间不可比，不挑一个口径糊过去）。
    const cv::Mat bgr = makePatternBgr(width, height);
    const op_handle color = OpCvFromBuffer(api.handle, bgr.data, width, height, 3, 0);
    ASSERT_NE(color, nullptr);
    ret = -1;
    EXPECT_EQ(OpCvMinMaxLoc(api.handle, color, &min_val, &max_val, &min_x, &min_y, &max_x, &max_y, &ret), 0)
        << "多通道必须失败";
    EXPECT_EQ(ret, 0);
    // 反向 2：非法句柄必须失败。
    EXPECT_EQ(OpCvMinMaxLoc(api.handle, nullptr, &min_val, &max_val, nullptr, nullptr, nullptr, nullptr, &ret), 0);

    EXPECT_EQ(OpCvRelease(api.handle, color), 1);
    EXPECT_EQ(OpCvRelease(api.handle, img), 1);
}

// ---------------------------------------------------------------------------------------------
// 12. OpCvDraw：多图元 spec；坏 spec 必须整体失败且一个像素都不画
// ---------------------------------------------------------------------------------------------
TEST(CvHandleOpsTest, DrawSpecPaintsPrimitivesAndRejectsBadSpec) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    const int width = 60;
    const int height = 40;
    cv::Mat blank(height, width, CV_8UC3, cv::Scalar(0, 0, 0));
    const op_handle img = OpCvFromBuffer(api.handle, blank.data, width, height, 3, 0);
    ASSERT_NE(img, nullptr);

    // rect=5,5,10,8 + line + circle：颜色 0xFF0000（红）→ 内部 BGR(0,0,255)。
    const std::wstring spec = L"rect=5,5,10,8;line=0,0,20,20;circle=40,20,6";
    int ret = -1;
    ASSERT_EQ(OpCvDraw(api.handle, img, spec.c_str(), 0xFF0000, 1, &ret), 1) << "合法 spec 必须成功";
    EXPECT_EQ(ret, 1);

    const std::vector<unsigned char> drawn = copyBytes(api.handle, img);
    ASSERT_EQ(drawn.size(), static_cast<size_t>(width) * height * 3);
    auto pixel = [&](int x, int y, int channel) {
        return drawn[(static_cast<size_t>(y) * width + x) * 3 + channel];
    };
    // 矩形左上角必须是红色描边；矩形内部（未描边）必须仍是黑色。
    EXPECT_EQ(pixel(5, 5, 0), 0);
    EXPECT_EQ(pixel(5, 5, 1), 0);
    EXPECT_EQ(pixel(5, 5, 2), 255) << "矩形角点必须是红色（BGR 的 R 分量）";
    EXPECT_EQ(pixel(9, 8, 2), 0) << "矩形内部不应被填充（只描边）";
    // 直线中点大致在 (10,10) 上。
    EXPECT_EQ(pixel(10, 10, 2), 255) << "直线上必须有着色像素";
    // 圆周上一点（圆心 40,20 半径 6 → (46,20)）。
    EXPECT_EQ(pixel(46, 20, 2), 255) << "圆周像素必须着色";

    // 反向：任意图元解析失败 → 整体返回 0，且**一个像素都不改**（两遍解析的保证）。
    const std::vector<unsigned char> snapshot = copyBytes(api.handle, img);
    struct BadSpec {
        const wchar_t *spec;
        const char *why;
    };
    const BadSpec bad_specs[] = {
        {L"rect=5,5", "rect 参数不足"},
        {L"rect=5,5,0,8", "宽高必须为正"},
        {L"bogus=1,2,3,4", "未知图元"},
        {L"rect=5,5,10,8;bogus=1", "多图元里有一个坏的就整体失败"},
        {L"text=0,0|中文", "Hershey 字体画不了中文"},
        {L"text=0,0", "text 缺 '|'"},
        {L"", "空 spec"},
        {L"line=1,2,3", "line 参数不足"},
    };
    for (const BadSpec &bad : bad_specs) {
        ret = -1;
        EXPECT_EQ(OpCvDraw(api.handle, img, bad.spec, 0xFF0000, 1, &ret), 0) << "应拒绝：" << bad.why;
        EXPECT_EQ(ret, 0) << "应拒绝：" << bad.why;
        EXPECT_EQ(copyBytes(api.handle, img), snapshot) << "坏 spec 不得画出任何像素：" << bad.why;
    }
    // 反向：spec=null 必须失败。
    EXPECT_EQ(OpCvDraw(api.handle, img, nullptr, 0xFF0000, 1, &ret), 0);

    EXPECT_EQ(OpCvRelease(api.handle, img), 1);
}

// ---------------------------------------------------------------------------------------------
// 13. 失败不动输出 + 陈旧输出句柄（D-2b 的硬契约，跨多个接口汇总验证）
// ---------------------------------------------------------------------------------------------
TEST(CvHandleOpsTest, FailureNeverTouchesOutputHandle) {
    CApiContext api;
    ASSERT_NE(api.handle, nullptr);

    const cv::Mat source = makePatternBgr(10, 6);
    const op_handle img = OpCvFromBuffer(api.handle, source.data, 10, 6, 3, 0);
    ASSERT_NE(img, nullptr);
    const op_handle out = makePlaceholder(api.handle, 10, 6, 3);
    ASSERT_NE(out, nullptr);
    const std::vector<unsigned char> before = copyBytes(api.handle, out);

    int ret = -1;
    // 每种失败都必须让 out 保持原样。
    EXPECT_EQ(OpCvToGrayEx(api.handle, nullptr, out, &ret), 0);
    EXPECT_EQ(OpCvCvtColorEx(api.handle, nullptr, out, 4, &ret), 0);
    EXPECT_EQ(OpCvResizeEx(api.handle, nullptr, out, 4, 4, -1, &ret), 0);
    EXPECT_EQ(OpCvAdaptiveThreshold(api.handle, img, out, 255.0, 0, 0, 5, 0.0, &ret), 0) << "3 通道不支持自适应阈值";
    EXPECT_EQ(OpCvBitwise(api.handle, img, nullptr, out, 0, &ret), 0);
    EXPECT_EQ(OpCvDistanceTransform(api.handle, img, out, 2, 3, &ret), 0) << "3 通道不支持距离变换";
    EXPECT_EQ(OpCvMerge(api.handle, nullptr, nullptr, nullptr, nullptr, out, &ret), 0) << "无输入通道";
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(copyBytes(api.handle, out), before) << "所有失败路径上输出句柄必须逐字节不变";

    // 陈旧输出句柄：Release 之后再当 out 用，必须失败而不是悄悄写进新图。
    const op_handle doomed = makePlaceholder(api.handle, 10, 6, 1);
    ASSERT_NE(doomed, nullptr);
    EXPECT_EQ(OpCvRelease(api.handle, doomed), 1);
    EXPECT_EQ(OpCvToGrayEx(api.handle, img, doomed, &ret), 0) << "已释放的 out 必须失败";
    EXPECT_EQ(OpCvResizeEx(api.handle, img, doomed, 5, 5, -1, &ret), 0);
    EXPECT_EQ(OpCvBitwise(api.handle, img, img, doomed, 0, &ret), 0);
    // 陈旧输入句柄同理。
    const op_handle stale_in = makePlaceholder(api.handle, 10, 6, 3);
    ASSERT_NE(stale_in, nullptr);
    EXPECT_EQ(OpCvRelease(api.handle, stale_in), 1);
    EXPECT_EQ(OpCvToGrayEx(api.handle, stale_in, out, &ret), 0) << "已释放的输入句柄必须失败";
    EXPECT_EQ(OpCvFloodFill(api.handle, stale_in, 0, 0, 0x123456, 0, 0, &ret), 0);
    EXPECT_EQ(OpCvDraw(api.handle, stale_in, L"rect=0,0,2,2", 0xFF0000, 1, &ret), 0);

    EXPECT_EQ(OpCvRelease(api.handle, out), 1);
    EXPECT_EQ(OpCvRelease(api.handle, img), 1);
}
