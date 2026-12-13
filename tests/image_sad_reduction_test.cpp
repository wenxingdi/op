#include "test_support.h"

#include <op_c_api.h>

#include <cstddef>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

constexpr int kWidth = 16;
constexpr int kHeight = 2;
constexpr double kInputSim = 0.9;
constexpr int kExpectedGrayNorm = 3200;
constexpr int kExpectedMaxErr = 160;
using Pixel = test_support::uchar;

struct SadFixture {
    std::vector<Pixel> templ;
    std::vector<Pixel> source;
    int template_width = kWidth;
    int template_height = kHeight;
    int source_width = kWidth;
    int source_height = kHeight;
};

std::size_t PixelOffset(int x, int y, int row_width = kWidth) {
    return (static_cast<std::size_t>(y) * static_cast<std::size_t>(row_width) + static_cast<std::size_t>(x)) * 4;
}

void SetGrayPixel(std::vector<Pixel> &pixels, int x, int y, Pixel gray, int row_width = kWidth) {
    const std::size_t offset = PixelOffset(x, y, row_width);
    pixels[offset + 0] = gray; // B
    pixels[offset + 1] = gray; // G
    pixels[offset + 2] = gray; // R
    pixels[offset + 3] = 255; // opaque
}

SadFixture MakeFixture(bool change_high_half) {
    SadFixture fixture;
    fixture.templ.resize(static_cast<std::size_t>(kWidth) * kHeight * 4);
    fixture.source.resize(static_cast<std::size_t>(kWidth) * kHeight * 4);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            SetGrayPixel(fixture.templ, x, y, 100);
            SetGrayPixel(fixture.source, x, y, 100);
        }
    }

    // Equal source/template sums make the integral quick check pass. The template contains
    // only its corner background color, so the transparent detector treats it as opaque.
    const int first_x = change_high_half ? 8 : 0;
    const Pixel delta = change_high_half ? 21 : 11;
    for (int lane = 0; lane < 8; ++lane) {
        const Pixel value = (lane % 2 == 0) ? static_cast<Pixel>(100 + delta)
                                            : static_cast<Pixel>(100 - delta);
        SetGrayPixel(fixture.source, first_x + lane, 0, value);
    }
    return fixture;
}

SadFixture MakeTileBoundaryFixture(int template_height = kHeight) {
    constexpr int match_x = 4;
    SadFixture fixture;
    fixture.template_height = template_height;
    fixture.source_height = template_height;
    fixture.source_width = kWidth + 7; // Eight adjacent candidate windows, processed as two SIMD groups.
    fixture.templ.resize(static_cast<std::size_t>(fixture.template_width) * fixture.template_height * 4);
    fixture.source.resize(static_cast<std::size_t>(fixture.source_width) * fixture.source_height * 4);
    const Pixel gray[kWidth] = {80, 80, 80, 120, 120, 120, 120, 120, 90, 90, 100, 100, 95, 95, 95, 95};
    for (int y = 0; y < fixture.template_height; ++y) {
        for (int x = 0; x < fixture.template_width; ++x)
            SetGrayPixel(fixture.templ, x, y, gray[x], fixture.template_width);
        for (int x = 0; x < fixture.source_width; ++x) {
            const int template_x = (x - match_x + kWidth) % kWidth;
            SetGrayPixel(fixture.source, x, y, gray[template_x], fixture.source_width);
        }
    }
    return fixture;
}

SadFixture MakeExactThresholdFixture(int template_height = kHeight) {
    SadFixture fixture;
    fixture.template_height = template_height;
    fixture.source_height = template_height;
    fixture.source_width = kWidth + 3; // Four adjacent candidates enter one SIMD group.
    fixture.templ.resize(static_cast<std::size_t>(fixture.template_width) * fixture.template_height * 4);
    fixture.source.resize(static_cast<std::size_t>(fixture.source_width) * fixture.source_height * 4);
    for (int y = 0; y < fixture.template_height; ++y) {
        for (int x = 0; x < fixture.source_width; ++x)
            SetGrayPixel(fixture.source, x, y, 100, fixture.source_width);
        for (int x = 0; x < fixture.template_width; ++x) {
            SetGrayPixel(fixture.templ, x, y, 100, fixture.template_width);
            SetGrayPixel(fixture.source, x, y, x < fixture.template_width / 2 ? 105 : 95, fixture.source_width);
        }
    }
    return fixture;
}

int Gray(const Pixel *pixel) {
    return (static_cast<int>(pixel[2]) * 299 + static_cast<int>(pixel[1]) * 587 +
            static_cast<int>(pixel[0]) * 114 + 500) /
           1000;
}

struct ScalarMetrics {
    int template_sum = 0;
    int source_sum = 0;
    int sad = 0;
};

ScalarMetrics MeasureScalar(const SadFixture &fixture, int source_x = 0) {
    ScalarMetrics metrics;
    for (int y = 0; y < fixture.template_height; ++y) {
        for (int x = 0; x < fixture.template_width; ++x) {
            const int template_gray = Gray(fixture.templ.data() + PixelOffset(x, y, fixture.template_width));
            const int source_gray = Gray(fixture.source.data() + PixelOffset(source_x + x, y, fixture.source_width));
            metrics.template_sum += template_gray;
            metrics.source_sum += source_gray;
            metrics.sad += std::abs(template_gray - source_gray);
        }
    }
    return metrics;
}

int Scalar2x2TileLowerBound(const SadFixture &fixture, int source_x) {
    const int tile_columns = fixture.template_width >= 2 ? 2 : 1;
    const int tile_rows = fixture.template_height >= 2 ? 2 : 1;
    int lower_bound = 0;
    for (int tile_y = 0; tile_y < tile_rows; ++tile_y) {
        const int y1 = fixture.template_height * tile_y / tile_rows;
        const int y2 = fixture.template_height * (tile_y + 1) / tile_rows;
        for (int tile_x = 0; tile_x < tile_columns; ++tile_x) {
            const int x1 = fixture.template_width * tile_x / tile_columns;
            const int x2 = fixture.template_width * (tile_x + 1) / tile_columns;
            int template_sum = 0;
            int source_sum = 0;
            for (int y = y1; y < y2; ++y) {
                for (int x = x1; x < x2; ++x) {
                    template_sum += Gray(fixture.templ.data() + PixelOffset(x, y, fixture.template_width));
                    source_sum += Gray(fixture.source.data() + PixelOffset(source_x + x, y, fixture.source_width));
                }
            }
            lower_bound += std::abs(template_sum - source_sum);
        }
    }
    return lower_bound;
}

int Scalar4x4TileLowerBound(const SadFixture &fixture, int source_x) {
    if (fixture.template_width < 4 || fixture.template_height < 4)
        return 0; // Production skips the fine stage when any fine tile would be empty.
    int lower_bound = 0;
    for (int tile_y = 0; tile_y < 4; ++tile_y) {
        const int y1 = fixture.template_height * tile_y / 4;
        const int y2 = fixture.template_height * (tile_y + 1) / 4;
        for (int tile_x = 0; tile_x < 4; ++tile_x) {
            const int x1 = fixture.template_width * tile_x / 4;
            const int x2 = fixture.template_width * (tile_x + 1) / 4;
            int template_sum = 0;
            int source_sum = 0;
            for (int y = y1; y < y2; ++y) {
                for (int x = x1; x < x2; ++x) {
                    template_sum += Gray(fixture.templ.data() + PixelOffset(x, y, fixture.template_width));
                    source_sum += Gray(fixture.source.data() + PixelOffset(source_x + x, y, fixture.source_width));
                }
            }
            lower_bound += std::abs(template_sum - source_sum);
        }
    }
    return lower_bound;
}

void ExpectScalarFixture(const SadFixture &fixture, int expected_sad, int source_x = 0,
                         int expected_gray_norm = kExpectedGrayNorm, int expected_max_err = kExpectedMaxErr) {
    const ScalarMetrics metrics = MeasureScalar(fixture, source_x);
    const int max_err = static_cast<int>((1.0 - (0.5 + kInputSim / 2.0)) * metrics.template_sum);
    EXPECT_EQ(metrics.template_sum, expected_gray_norm);
    EXPECT_EQ(metrics.source_sum, metrics.template_sum)
        << "equal sums make the integral quick check pass";
    EXPECT_EQ(max_err, expected_max_err);
    EXPECT_EQ(metrics.sad, expected_sad);
}

struct CApiHandle {
    op_handle handle = OpCreate();
    ~CApiHandle() {
        OpDestroy(handle);
    }
};

void ExpectCppFindPicEx(const SadFixture &fixture, const std::wstring &pic_name, bool should_match, int expected_x = 0,
                        bool allow_other_matches = false) {
    op::Op api;
    auto bmp = test_support::BuildBmp32TopDown(fixture.template_width, fixture.template_height, fixture.templ);
    long load_pic_ret = 0;
    api.LoadMemPic(pic_name.c_str(), bmp.data(), static_cast<long>(bmp.size()), &load_pic_ret);
    ASSERT_EQ(load_pic_ret, 1) << "LoadMemPic must register the opaque BMP template";

    std::wstring image_handle;
    auto source = fixture.source;
    api.LoadImageMem(source.data(), fixture.source_width, fixture.source_height, fixture.source_width * 4, L"bgra", image_handle);
    ASSERT_FALSE(image_handle.empty()) << "LoadImageMem must register the source pixels";

    std::wstring result;
    api.FindPicExFromMem(image_handle.c_str(), 0, 0, 0, 0, pic_name.c_str(), L"000000", kInputSim, 0, result);
    if (should_match) {
        // FindPicExFromMem serializes the template ID, x, and y.
        const std::wstring expected = L"0," + std::to_wstring(expected_x) + L",0";
        if (allow_other_matches)
            EXPECT_NE(result.find(expected), std::wstring::npos)
                << "the expected hit must be present even if adjacent windows also match";
        else
            EXPECT_EQ(result, expected) << "the only matching candidate is at the expected x coordinate";
    } else {
        EXPECT_TRUE(result.empty()) << "the only candidate must be rejected";
    }
}

void ExpectCApiFindPicEx(const SadFixture &fixture, const std::wstring &pic_name, bool should_match, int expected_x = 0,
                         bool allow_other_matches = false) {
    CApiHandle api;
    ASSERT_NE(api.handle, nullptr) << "OpCreate must return a valid handle";

    auto bmp = test_support::BuildBmp32TopDown(fixture.template_width, fixture.template_height, fixture.templ);
    ASSERT_EQ(OpLoadMemPic(api.handle, pic_name.c_str(), bmp.data(), static_cast<int>(bmp.size())), 1)
        << "OpLoadMemPic must register the opaque BMP template";

    const wchar_t *image_handle = OpLoadImageMem(api.handle, fixture.source.data(), fixture.source_width,
                                                  fixture.source_height, fixture.source_width * 4, L"bgra");
    ASSERT_NE(image_handle, nullptr) << "OpLoadImageMem must register the source pixels";
    const std::wstring image_handle_copy(image_handle);

    const wchar_t *raw_result =
        OpFindPicExFromMem(api.handle, image_handle_copy.c_str(), 0, 0, 0, 0, pic_name.c_str(), L"000000", kInputSim, 0);
    const std::wstring result = raw_result ? raw_result : L"";
    if (should_match) {
        // The C API follows the same template-ID, x, y serialization as the C++ API.
        const std::wstring expected = L"0," + std::to_wstring(expected_x) + L",0";
        if (allow_other_matches)
            EXPECT_NE(result.find(expected), std::wstring::npos)
                << "the expected hit must be present even if adjacent windows also match";
        else
            EXPECT_EQ(result, expected) << "the only matching candidate is at the expected x coordinate";
    } else {
        EXPECT_TRUE(result.empty()) << "the only candidate must be rejected";
    }
}

void ExpectBothApis(const SadFixture &fixture, const wchar_t *case_name, int expected_sad, bool should_match,
                    int expected_x = 0, bool allow_other_matches = false) {
    ExpectScalarFixture(fixture, expected_sad);
    const std::wstring cpp_name = std::wstring(L"image_sad_reduction_cpp_") + case_name;
    const std::wstring c_name = std::wstring(L"image_sad_reduction_c_") + case_name;
    ExpectCppFindPicEx(fixture, cpp_name, should_match, expected_x, allow_other_matches);
    ExpectCApiFindPicEx(fixture, c_name, should_match, expected_x, allow_other_matches);
}

} // namespace

TEST(ImageSadReductionTest, TwoByTwoTileLowerBoundIsStrictAndKeepsExactMatch) {
    const SadFixture fixture = MakeTileBoundaryFixture();

    for (int x = 0; x < 8; ++x) {
        const ScalarMetrics metrics = MeasureScalar(fixture, x);
        EXPECT_EQ(metrics.source_sum, metrics.template_sum) << "candidate x=" << x;
    }

    const int first_three_bounds[] = {400, 300, 200};
    for (int x = 0; x < 3; ++x) {
        const ScalarMetrics metrics = MeasureScalar(fixture, x);
        EXPECT_GT(Scalar2x2TileLowerBound(fixture, x), kExpectedMaxErr) << "candidate x=" << x;
        EXPECT_GT(metrics.sad, kExpectedMaxErr) << "candidate x=" << x;
        EXPECT_EQ(Scalar2x2TileLowerBound(fixture, x), first_three_bounds[x]) << "candidate x=" << x;
    }

    EXPECT_EQ(MeasureScalar(fixture, 4).sad, 0) << "candidate x=4 is an exact match";
    EXPECT_EQ(Scalar2x2TileLowerBound(fixture, 4), 0) << "an exact match has zero tile lower bound";
    EXPECT_EQ(Scalar2x2TileLowerBound(fixture, 7), kExpectedMaxErr)
        << "candidate x=7 has a lower bound exactly equal to maxErr";
    EXPECT_GT(MeasureScalar(fixture, 7).sad, kExpectedMaxErr)
        << "candidate x=7 must reach exact SAD and be rejected";

    ExpectBothApis(fixture, L"tile_boundary", MeasureScalar(fixture).sad, true, 4);
}

TEST(ImageSadReductionTest, FourByFourStageRejectsAfterCoarseEquality) {
    const SadFixture fixture = MakeTileBoundaryFixture(4);
    constexpr int gray_norm = 6400;
    constexpr int max_err = 320;

    for (int x = 0; x < 8; ++x) {
        const ScalarMetrics metrics = MeasureScalar(fixture, x);
        EXPECT_EQ(metrics.source_sum, metrics.template_sum) << "candidate x=" << x;
    }

    const int first_three_bounds[] = {800, 600, 400};
    for (int x = 0; x < 3; ++x) {
        EXPECT_GT(Scalar2x2TileLowerBound(fixture, x), max_err) << "candidate x=" << x;
        EXPECT_GT(MeasureScalar(fixture, x).sad, max_err) << "candidate x=" << x;
        EXPECT_EQ(Scalar2x2TileLowerBound(fixture, x), first_three_bounds[x]) << "candidate x=" << x;
    }

    EXPECT_EQ(Scalar2x2TileLowerBound(fixture, 7), max_err)
        << "candidate x=7 passes the coarse stage at equality";
    EXPECT_EQ(Scalar4x4TileLowerBound(fixture, 7), 1000)
        << "candidate x=7 is rejected by the independent fine stage";
    EXPECT_GT(MeasureScalar(fixture, 7).sad, max_err);

    ExpectScalarFixture(fixture, 0, 4, gray_norm, max_err);
    ExpectCppFindPicEx(fixture, L"image_sad_reduction_cpp_tile_cascade", true, 4);
    ExpectCApiFindPicEx(fixture, L"image_sad_reduction_c_tile_cascade", true, 4);
}

TEST(ImageSadReductionTest, EqualTileLowerBoundAtExactThresholdStillMatches) {
    const SadFixture fixture = MakeExactThresholdFixture();
    const ScalarMetrics metrics = MeasureScalar(fixture);
    EXPECT_EQ(metrics.source_sum, metrics.template_sum);
    EXPECT_EQ(metrics.sad, kExpectedMaxErr);
    EXPECT_EQ(Scalar2x2TileLowerBound(fixture, 0), kExpectedMaxErr);

    // Candidate x=0 sits in a four-candidate SIMD group. The exact threshold is inclusive.
    ExpectBothApis(fixture, L"equal_threshold", kExpectedMaxErr, true, 0, true);
}

TEST(ImageSadReductionTest, EqualFourByFourTileLowerBoundAtExactThresholdStillMatches) {
    const SadFixture fixture = MakeExactThresholdFixture(4);
    constexpr int gray_norm = 6400;
    constexpr int max_err = 320;
    const ScalarMetrics metrics = MeasureScalar(fixture);
    EXPECT_EQ(metrics.source_sum, metrics.template_sum);
    EXPECT_EQ(metrics.sad, max_err);
    EXPECT_EQ(Scalar2x2TileLowerBound(fixture, 0), max_err);
    EXPECT_EQ(Scalar4x4TileLowerBound(fixture, 0), max_err);

    ExpectScalarFixture(fixture, max_err, 0, gray_norm, max_err);
    ExpectCppFindPicEx(fixture, L"image_sad_reduction_cpp_equal_4x4", true, 0, true);
    ExpectCApiFindPicEx(fixture, L"image_sad_reduction_c_equal_4x4", true, 0, true);
}

TEST(ImageSadReductionTest, HighHalfLaneContributesToSAD) {
    // x=8..15 differ by alternating +/-21: true SAD=168 > maxErr=160.
    ExpectBothApis(MakeFixture(true), L"high_half", 168, false);
}

TEST(ImageSadReductionTest, LowHalfLaneIsNotCountedTwice) {
    // x=0..7 differ by alternating +/-11: true SAD=88 <= maxErr=160.
    ExpectBothApis(MakeFixture(false), L"low_half", 88, true);
}
