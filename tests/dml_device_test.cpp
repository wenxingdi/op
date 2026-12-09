// DirectML 执行提供者（2026-12-09，功能增强规划 阶段一 #3）。
//
// 分两层验证：
//   1) ParseDeviceArg / DescribeDevice / DescribeDmlStatus —— 纯函数矩阵。
//      参数解析是本功能唯一的"可确定性验证"的切面：真正 append provider 需要
//      DML 版 onnxruntime.dll + DirectML.dll + 可用 GPU，本机（CPU-only ORT）跑不出来。
//   2) 端到端：`--device=0` 在 CPU-only 运行时上必须**加载成功**（回退 CPU 而不是失败）
//      且 OCR 仍能出字。这条用例守的是"部署缺 DML 运行库时 OCR 不能整体挂掉"，
//      比解析矩阵更能抓住真实故障 —— 用户机器上几乎必然缺 DML 运行库。
//
// 反向验证（CLAUDE.md 强制要求）：把 DmlDevice.cpp 里
//   `if (c < '0' || c > '9') { *valid = false; return true; }` 整段删掉，
// InvalidValueIsRejectedAndLeavesSelectionUntouched 必须 FAIL（"3abc" 会被 atoi 成 3）；
// 再删掉 OnnxOcrEngine.cpp init() 里 `if (!device_valid) return -1;`，
// EngineRejectsInvalidDeviceArgument 必须 FAIL。

#include "test_support.h"

#include <gtest/gtest.h>

#include <string>
#include <cstring>
#include <windows.h>

#include <op_c_api.h>

#include "onnx/DmlDevice.h"

namespace {

bool SkipOcr() {
    return !test_support::GetEnvString(L"OP_SKIP_OCR_TESTS").empty();
}

struct CApiHandle {
    op_handle handle = OpCreate();
    ~CApiHandle() {
        OpDestroy(handle);
    }
};

// 参数解析的公共入口：返回 valid 标志，便于在断言里直接读。
struct Parsed {
    bool matched = false; // 是不是 --device= 参数
    bool valid = true;    // 值是否合法
    op::onnx::DeviceSelection sel;
};

Parsed Parse(const std::string &arg) {
    Parsed p;
    p.matched = op::onnx::ParseDeviceArg(arg, p.sel, &p.valid);
    return p;
}

} // namespace

// ===================== 解析矩阵 =====================

// 非本参数必须原样放行：OCR 的 argv 是共享解析链（--threads= / --cls= / --scale= ...），
// 一项吃错就会把别的参数当设备号吞掉。
TEST(DmlDeviceTest, NonDeviceArgsAreNotConsumed) {
    for (const char *arg : {"--threads=4", "--cls=1", "--scale=2", "--device", "--devices=1", "device=1",
                            "-device=1", " --device=1", "--device =1", ""}) {
        const Parsed p = Parse(arg);
        EXPECT_FALSE(p.matched) << "should not consume: " << arg;
        EXPECT_EQ(p.sel.kind, op::onnx::DeviceKind::Absent) << "kind must stay untouched: " << arg;
        EXPECT_EQ(p.sel.adapter, -1) << "adapter must stay untouched: " << arg;
    }
}

// 数字即适配器序号。0 是最常见值（单卡），必须识别为 DML 而不是"未给"。
TEST(DmlDeviceTest, NumericAdapterIsSelected) {
    struct Case {
        const char *arg;
        int adapter;
    };
    for (const Case &c : {Case{"--device=0", 0}, Case{"--device=1", 1}, Case{"--device=7", 7},
                          Case{"--device=64", 64}}) {
        const Parsed p = Parse(c.arg);
        EXPECT_TRUE(p.matched) << c.arg;
        EXPECT_TRUE(p.valid) << c.arg;
        EXPECT_EQ(p.sel.kind, op::onnx::DeviceKind::Dml) << c.arg;
        EXPECT_EQ(p.sel.adapter, c.adapter) << c.arg;
    }
}

// 显式回 CPU：用户换过一次 GPU 之后要给"这次先别用 GPU"的出口，
// 否则只能靠删参数重装配置。
TEST(DmlDeviceTest, CpuSpellingsNormalizeToCpu) {
    for (const char *arg : {"--device=cpu", "--device=CPU", "--device=Cpu", "--device=-1", "--device="}) {
        const Parsed p = Parse(arg);
        EXPECT_TRUE(p.matched) << arg;
        EXPECT_TRUE(p.valid) << arg;
        EXPECT_EQ(p.sel.kind, op::onnx::DeviceKind::Cpu) << arg;
        EXPECT_EQ(p.sel.adapter, -1) << arg;
    }
}

// 脏值必须报非法而不是 atoi 截断：atoi("3abc")==3 会静默绑到 3 号卡上。
TEST(DmlDeviceTest, InvalidValueIsRejectedAndLeavesSelectionUntouched) {
    for (const char *arg : {"--device=abc", "--device=3abc", "--device=1.5", "--device= 1", "--device=0x1",
                            "--device=65", "--device=99", "--device=+1", "--device=--1"}) {
        const Parsed p = Parse(arg);
        EXPECT_TRUE(p.matched) << "prefixed arg must still be consumed: " << arg;
        EXPECT_FALSE(p.valid) << "should be invalid: " << arg;
        // 非法值不得改动 out —— 调用方可能已在前面解析出 cpu，被悄悄改掉更难查。
        EXPECT_EQ(p.sel.kind, op::onnx::DeviceKind::Absent) << arg;
        EXPECT_EQ(p.sel.adapter, -1) << arg;
    }
}

// 合法值之间要能连续覆盖：同一个 DeviceSelection 先给 cpu 再给 2，
// 必须落到 dml:2（不是保留 cpu）。
TEST(DmlDeviceTest, LaterValidArgOverridesEarlierOne) {
    op::onnx::DeviceSelection sel;
    bool valid = true;
    ASSERT_TRUE(op::onnx::ParseDeviceArg("--device=cpu", sel, &valid));
    ASSERT_TRUE(valid);
    ASSERT_EQ(sel.kind, op::onnx::DeviceKind::Cpu);
    ASSERT_TRUE(op::onnx::ParseDeviceArg("--device=2", sel, &valid));
    EXPECT_TRUE(valid);
    EXPECT_EQ(sel.kind, op::onnx::DeviceKind::Dml);
    EXPECT_EQ(sel.adapter, 2);
}

// ===================== 文案 =====================

TEST(DmlDeviceTest, DescribeDeviceText) {
    op::onnx::DeviceSelection absent;
    EXPECT_EQ(op::onnx::DescribeDevice(absent), "absent");

    op::onnx::DeviceSelection cpu;
    cpu.kind = op::onnx::DeviceKind::Cpu;
    EXPECT_EQ(op::onnx::DescribeDevice(cpu), "cpu");

    op::onnx::DeviceSelection dml;
    dml.kind = op::onnx::DeviceKind::Dml;
    dml.adapter = 3;
    EXPECT_EQ(op::onnx::DescribeDevice(dml), "dml:3");
}

// 每种失败原因都要有自己的一句话：否则日志里只能看到"DirectML 不可用"，
// 分不清是运行时缺 provider、驱动拒绝还是直接崩了。
TEST(DmlDeviceTest, DescribeDmlStatusIsDistinctPerReason) {
    using op::onnx::DescribeDmlStatus;
    using op::onnx::DmlApplyStatus;

    EXPECT_STREQ(DescribeDmlStatus(DmlApplyStatus::Applied), "applied");

    const char *texts[] = {DescribeDmlStatus(DmlApplyStatus::ApiUnavailable),
                           DescribeDmlStatus(DmlApplyStatus::SehCrash),
                           DescribeDmlStatus(DmlApplyStatus::Rejected),
                           DescribeDmlStatus(DmlApplyStatus::Exception)};
    for (const char *t : texts) {
        ASSERT_NE(t, nullptr);
        EXPECT_GT(strlen(t), 0u) << "empty description";
    }
    for (size_t i = 0; i < 4; ++i) {
        for (size_t j = i + 1; j < 4; ++j) {
            EXPECT_STRNE(texts[i], texts[j]) << "failure reasons must not share wording, i=" << i << " j=" << j;
        }
    }
}

// ===================== 端到端（本机是 CPU-only ORT） =====================

// 非法设备号必须让引擎加载失败。静默回 CPU 是本功能最大的风险：
// 用户写了 --device=abc，脚本一切正常、性能没变，最后没人能查出来。
TEST(DmlDeviceTest, EngineRejectsInvalidDeviceArgument) {
    if (SkipOcr())
        GTEST_SKIP() << "OP_SKIP_OCR_TESTS 已设置";
    CApiHandle api;
    ASSERT_NE(api.handle, nullptr);
    EXPECT_EQ(OpSetOcrEngine(api.handle, L"onnx", L"", L"--device=abc"), 0)
        << "非法 --device 值必须让 SetOcrEngine 失败，不得静默回 CPU";
}

// 合法但运行时不可用（缺 DML 版 onnxruntime.dll / DirectML.dll）必须回退 CPU 并成功加载。
TEST(DmlDeviceTest, EngineFallsBackToCpuWhenDmlUnavailable) {
    if (SkipOcr())
        GTEST_SKIP() << "OP_SKIP_OCR_TESTS 已设置";
    CApiHandle api;
    ASSERT_NE(api.handle, nullptr);
    ASSERT_EQ(OpSetOcrEngine(api.handle, L"onnx", L"", L"--device=0"), 1)
        << "DML 不可用时必须回退 CPU 而不是让 OCR 整体不可用";
    // --device=0 之后显式切回 cpu 也必须成功（同一进程内重复加载）。
    EXPECT_EQ(OpSetOcrEngine(api.handle, L"onnx", L"", L"--device=cpu"), 1);
}

// 回退之后识别能力不能退化：这是"回退到 CPU"到底有没有真跑起来的行为证据。
TEST(DmlDeviceTest, OcrStillWorksAfterDmlFallback) {
    if (SkipOcr())
        GTEST_SKIP() << "OP_SKIP_OCR_TESTS 已设置";
    const std::wstring path = test_support::GetTempBmpPath(L"__dml_fallback_ocr.bmp");
    ASSERT_TRUE(test_support::CreateConsoleLikeBmp(path, L"BP 909")) << "造字图失败";

    CApiHandle api;
    ASSERT_NE(api.handle, nullptr);
    ASSERT_EQ(OpSetOcrEngine(api.handle, L"onnx", L"", L"--device=0"), 1);

    const wchar_t *raw = OpOcrAutoColorFromFile(api.handle, path.c_str(), L"", 0.9);
    ASSERT_NE(raw, nullptr);
    const std::wstring got(raw);
    EXPECT_FALSE(got.empty()) << "回退 CPU 后必须仍能识别出内容";
    EXPECT_NE(std::wstring::npos, test_support::ExtractDigits(got).find(L"909"))
        << "数字 909 是最稳的靶子，识别结果: " << got;
    ::DeleteFileW(path.c_str());
}
