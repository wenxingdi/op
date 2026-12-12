// OCR 资源段无损压缩的解码侧（XPHU）。
//
// ## 为什么需要这个文件
//
// 单 DLL 交付把 `.rsrc` 撑到 32,186,864 B（占 op_c_api_x64.dll 的 60%），内容全是
// 未压缩的 ONNX 权重。模型精度不能动（fp16/INT8 实测有识别差异），但**文件里的字节**
// 可以压 —— 权重近似随机，XPRESS-HUFF 实测到 86.4%，解压回原字节与 fp32 原始模型
// 逐字节相同 → 识别结果零差异。
//
// ## 资源格式（自描述；未压缩资源原样兼容，两种可混用）
//
//     "XPHU" + uint32 LE 原始长度 + XPRESS_HUFF 流
//
// ## 为什么单独成 header
//
// 解码逻辑要能被单测直接包含（坏头/截断流这些分支不能靠"跑一遍真模型"覆盖），
// 而 OnnxOcrEngine.cpp 依赖 ORT 头、编不进测试目标。header-only + inline
// 让库与测试共用同一份实现，不存在第二份解析逻辑。
//
// ## 失败语义（刻意分成三种，调用方必须能区分）
//
//   * 不是 XPHU（含 < 8 字节的碎片）：**原样返回**，兼容用原始模型构建的 DLL。
//   * 是 XPHU 但解不开（坏长度/坏流/ntdll 不可用）：**返回空**，让上层走
//     "模型缺失"分支。绝不把半截数据喂给 ORT —— 那会得到"OCR 全空但不报错"。
#pragma once

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace op::ocr::xphu {

// 声明长度上限：4 个资源里最大的是 rec 模型 21,159,418 B。给到 256 MiB 只为容错，
// 同时挡住"坏头声明了 4 GB → vector 直接分配失败/抛 bad_alloc"。
inline constexpr uint32_t kMaxRawBytes = 256u << 20;

inline constexpr size_t kHeaderBytes = 8; // magic(4) + 原始长度(4)
inline constexpr USHORT kFormatXpressHuff = 0x0004;

// ntdll 的两个导出（COMPRESSION_FORMAT_XPRESS_HUFF，零新增依赖）。
// 用 GetProcAddress 而非静态导入：老系统/受限环境缺导出时 DLL 仍能加载。
struct Api {
    LONG(NTAPI *size)(USHORT, PULONG, PULONG) = nullptr;
    LONG(NTAPI *decompress)(USHORT, PUCHAR, ULONG, PUCHAR, ULONG, PULONG, PVOID) = nullptr;
    bool ok() const { return size != nullptr && decompress != nullptr; }
};

inline const Api &api() {
    static const Api cached = [] {
        Api a;
        HMODULE nt = ::GetModuleHandleW(L"ntdll.dll");
        if (!nt)
            return a;
        a.size = reinterpret_cast<decltype(a.size)>(::GetProcAddress(nt, "RtlGetCompressionWorkSpaceSize"));
        a.decompress = reinterpret_cast<decltype(a.decompress)>(::GetProcAddress(nt, "RtlDecompressBufferEx"));
        return a;
    }();
    return cached;
}

inline bool LooksPacked(const uint8_t *data, size_t size) {
    return data != nullptr && size >= kHeaderBytes && std::memcmp(data, "XPHU", 4) == 0;
}

// 解 XPHU。成功时 out 为原始字节；失败返回 false 并（可选）写出原因。
inline bool Unpack(const uint8_t *src, size_t len, std::vector<uint8_t> &out, std::string *err = nullptr) {
    out.clear();
    const auto fail = [err](const char *why) {
        if (err)
            *err = why;
        return false;
    };

    if (!LooksPacked(src, len))
        return fail("not an XPHU blob");
    if (len <= kHeaderBytes)
        return fail("payload truncated to header only");

    uint32_t expected = 0;
    std::memcpy(&expected, src + 4, sizeof(expected));
    if (expected == 0)
        return fail("declared raw length is zero");
    if (expected > kMaxRawBytes)
        return fail("declared raw length exceeds cap");

    const Api &nt = api();
    if (!nt.ok())
        return fail("ntdll compression API unavailable");

    // 语义核对（MSDN）：RtlGetCompressionWorkSpaceSize 的两个出参是
    //   *CompressBufferWorkSpaceSize      压缩缓冲所需
    //   *CompressFragmentWorkSpaceSize    分片压缩/解压所需
    // RtlDecompressBufferEx 要的是**后者**。这里取两者最大值：既符合解压语义，
    // 又不会在只填了其中一个字段的旧 ntdll 上把工作区算小（那会写越界）。
    ULONG ws_compress = 0, ws_fragment = 0;
    if (nt.size(kFormatXpressHuff, &ws_compress, &ws_fragment) != 0)
        return fail("RtlGetCompressionWorkSpaceSize failed");
    const ULONG ws_bytes = ws_fragment > ws_compress ? ws_fragment : ws_compress;

    std::vector<uint8_t> workspace(ws_bytes ? static_cast<size_t>(ws_bytes) : 1u);
    std::vector<uint8_t> buf(expected);
    ULONG written = 0;
    const LONG rc = nt.decompress(kFormatXpressHuff, buf.data(), static_cast<ULONG>(buf.size()),
                                  const_cast<PUCHAR>(src + kHeaderBytes),
                                  static_cast<ULONG>(len - kHeaderBytes), &written, workspace.data());
    if (rc != 0)
        return fail("RtlDecompressBufferEx failed");
    if (written != expected)
        return fail("decompressed length mismatch");

    buf.resize(written);
    out.swap(buf);
    return true;
}

// 资源加载的统一入口。注意参数按值传：调用方一般就是 `return MaybeUnpack(LoadResRaw(id));`
inline std::vector<uint8_t> MaybeUnpack(std::vector<uint8_t> blob, std::string *err = nullptr) {
    if (!LooksPacked(blob.data(), blob.size()))
        return blob; // 未压缩：原样通过
    std::vector<uint8_t> out;
    if (!Unpack(blob.data(), blob.size(), out, err))
        return {}; // 压缩流坏：交给上层按"模型缺失"处理
    return out;
}

} // namespace op::ocr::xphu
