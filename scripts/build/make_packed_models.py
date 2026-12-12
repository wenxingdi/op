#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""把 OCR 模型无损压缩后写入 build/_deps/ocr_models_packed/，供资源段嵌入时减小体积。

背景（移植自 onedll，2026-12-12）：
  op_c_api_x64.dll 的 .rsrc 段 32,186,864 B，占整个 DLL（53,470,720 B）的 60%，
  内容全是**未压缩的原始 ONNX 权重**。精度不能动（fp16 / INT8 实测有识别差异），
  但"文件里存的字节"可以压——权重近似随机，Windows 自带 XPRESS-HUFF 能到 ~85%。

  于是把"文件体积"和"运行时字节"解耦：
    - 资源段里放压缩后的字节      → DLL 文件变小
    - 加载侧按魔数分流、解压回原始 → 识别与 fp32 完全一致

  选 XPRESS-HUFF 而不选 LZMA：ntdll 自带 Rtl{Compress,Decompress}Buffer，
  零新增依赖，不用把 7z SDK 拖进仓库；压缩率只差不到 1 MB。

资源格式（自描述，加载侧对应 onedll 的 OnnxOcrEngine::MaybeDecompress）：
  "XPHU" + uint32 LE 原始长度 + XPRESS_HUFF 流
  压不动（压缩后反而变大）就原样拷贝——加载侧看到非魔数直接当原始字节用，二者可混用。

⚠ 与 onedll 版的三处差别（本移植刻意收紧）：
  1. **缺模型文件必须失败**（onedll 版是 print("跳过（缺失）") 后继续）。
     少一个模型仍然产出"看起来成功"的 packed 目录，是要等到运行时 OCR 全空
     才会被发现的那类故障，不能容忍。
  2. **解压用独立的 workspace**：RtlGetCompressionWorkSpaceSize 会分别给出
     压缩/解压两个尺寸，onedll 版两处都用了压缩的那个。这里分开取、分开分配，
     校验时也不复用压缩的缓冲区。
  3. **校验写盘后的字节**：不只看内存里的结果，还把落盘文件读回来再解一次，
     能抓到写截断/编码问题。

用法：
  python scripts/build/make_packed_models.py
  python scripts/build/make_packed_models.py --src DIR --dst DIR
  python scripts/build/make_packed_models.py --check          # 只校验已存在的产物
"""
import argparse
import ctypes
import hashlib
import os
import struct
import sys
from ctypes import wintypes

MAGIC = b"XPHU"
FORMAT_XPRESS_HUFF = 0x0004

_ntdll = ctypes.WinDLL("ntdll")
_ntdll.RtlGetCompressionWorkSpaceSize.argtypes = [
    wintypes.USHORT, ctypes.POINTER(wintypes.ULONG), ctypes.POINTER(wintypes.ULONG)]
_ntdll.RtlCompressBuffer.argtypes = [
    wintypes.USHORT, ctypes.c_void_p, wintypes.ULONG, ctypes.c_void_p, wintypes.ULONG,
    wintypes.ULONG, ctypes.POINTER(wintypes.ULONG), ctypes.c_void_p]
_ntdll.RtlDecompressBufferEx.argtypes = [
    wintypes.USHORT, ctypes.c_void_p, wintypes.ULONG, ctypes.c_void_p, wintypes.ULONG,
    ctypes.POINTER(wintypes.ULONG), ctypes.c_void_p]

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DEFAULT_SRC = os.path.join(ROOT, "build", "_deps", "ocr_models")
DEFAULT_DST = os.path.join(ROOT, "build", "_deps", "ocr_models_packed")

# 名字必须与 libop/CMakeLists.txt 里 OCR_MODEL_* 的拼法逐字一致。
# 少一个都不行：这里就是"资源段到底有没有把模型全带上"的唯一清单。
MODELS = [
    "PP-OCRv6_small_det.onnx",
    "PP-OCRv6_small_rec.onnx",
    "PP-LCNet_x0.25_textline_ori.onnx",
    "ppocrv6small_dict.txt",
]


def _workspaces():
    """分别取【压缩】与【解压】的 workspace 尺寸——两者不通用，不能混着用。"""
    comp = wintypes.ULONG()
    decomp = wintypes.ULONG()
    rc = _ntdll.RtlGetCompressionWorkSpaceSize(
        FORMAT_XPRESS_HUFF, ctypes.byref(comp), ctypes.byref(decomp))
    if rc != 0:
        raise OSError("RtlGetCompressionWorkSpaceSize rc=%d" % rc)
    return comp.value, decomp.value


def compress(raw: bytes, comp_ws: int) -> bytes:
    # 输出缓冲留足余量：XPRESS-HUFF 最坏情况略大于输入，再加 8 字节头余量。
    ws = ctypes.create_string_buffer(comp_ws)
    out = ctypes.create_string_buffer(len(raw) + len(raw) // 4 + 65536)
    got = wintypes.ULONG()
    rc = _ntdll.RtlCompressBuffer(FORMAT_XPRESS_HUFF, raw, len(raw), out, len(out),
                                  4096, ctypes.byref(got), ws)
    if rc != 0:
        raise OSError("RtlCompressBuffer rc=%d (%d bytes)" % (rc, len(raw)))
    return out.raw[:got.value]


def decompress(blob: bytes, decomp_ws: int) -> bytes:
    """与加载侧 MaybeDecompress 等价；非魔数原样返回（passthrough 情形）。"""
    if len(blob) < 8 or blob[:4] != MAGIC:
        return blob
    (expected,) = struct.unpack("<I", blob[4:8])
    if expected == 0:
        raise OSError("header length == 0（产物损坏）")
    # 独立 workspace：不复用压缩那一份，也不复用压缩输出缓冲。
    ws = ctypes.create_string_buffer(decomp_ws)
    out = ctypes.create_string_buffer(expected)
    got = wintypes.ULONG()
    rc = _ntdll.RtlDecompressBufferEx(FORMAT_XPRESS_HUFF, out, expected,
                                      blob[8:], len(blob) - 8, ctypes.byref(got), ws)
    if rc != 0:
        raise OSError("RtlDecompressBufferEx rc=%d" % rc)
    if got.value != expected:
        raise OSError("长度不符: 头部 %d, 实际解出 %d" % (expected, got.value))
    return out.raw[:got.value]


def pack(raw: bytes, comp_ws: int) -> bytes:
    body = compress(raw, comp_ws)
    if len(body) + 8 >= len(raw):
        return raw  # 压不动就原样放；加载侧按魔数分流
    return MAGIC + struct.pack("<I", len(raw)) + body


def sha1(data: bytes) -> str:
    return hashlib.sha1(data).hexdigest()


def verify_one(name: str, raw: bytes, blob: bytes, decomp_ws: int) -> None:
    """解压回来必须与原始字节**逐字节**相同，否则立即失败（宁可不交付也不能损坏模型）。"""
    back = decompress(blob, decomp_ws)
    if len(back) != len(raw):
        raise SystemExit("自检失败[%s]: 长度 %d != %d" % (name, len(back), len(raw)))
    if back != raw:
        for i, (a, b) in enumerate(zip(back, raw)):
            if a != b:
                raise SystemExit("自检失败[%s]: 首个差异在偏移 %d (0x%02X != 0x%02X)"
                                 % (name, i, a, b))
        raise SystemExit("自检失败[%s]: 尾部不一致" % name)
    if sha1(back) != sha1(raw):
        raise SystemExit("自检失败[%s]: SHA1 不一致" % name)


def do_pack(args) -> int:
    if not os.path.isdir(args.src):
        print("源目录不存在: %s" % args.src, file=sys.stderr)
        return 2

    # 先整体检查缺件再动手：不能产出"少一个模型"的半成品目录。
    missing = [n for n in MODELS if not os.path.isfile(os.path.join(args.src, n))]
    if missing:
        print("缺少必需的模型文件（%d 个），拒绝生成 packed 目录：" % len(missing), file=sys.stderr)
        for n in missing:
            print("  缺失: %s" % os.path.join(args.src, n), file=sys.stderr)
        return 3

    os.makedirs(args.dst, exist_ok=True)
    comp_ws, decomp_ws = _workspaces()

    raw_total = packed_total = 0
    print("%-38s %10s %10s %7s  %s" % ("file", "raw", "packed", "ratio", "sha1(raw)"))
    for name in MODELS:
        src = os.path.join(args.src, name)
        raw = open(src, "rb").read()
        blob = pack(raw, comp_ws)
        verify_one(name, raw, blob, decomp_ws)

        dst = os.path.join(args.dst, name)
        with open(dst, "wb") as fh:
            fh.write(blob)
        # 落盘后再验一遍（防写截断）：读回来解压，仍须与原文件逐字节相同
        on_disk = open(dst, "rb").read()
        if on_disk != blob:
            raise SystemExit("写盘不一致: %s" % dst)
        verify_one(name + "(on-disk)", raw, on_disk, decomp_ws)

        raw_total += len(raw)
        packed_total += len(blob)
        tag = "XPHU" if blob[:4] == MAGIC else "原样"
        print("%-38s %10d %10d %6.1f%%  %s  [%s]"
              % (name, len(raw), len(blob), len(blob) * 100.0 / len(raw),
                 sha1(raw)[:16], tag))

    print("\n合计 %d -> %d B (%5.1f%%，节省 %d B = %.2f MB)"
          % (raw_total, packed_total, packed_total * 100.0 / raw_total,
             raw_total - packed_total, (raw_total - packed_total) / 1048576.0))
    return 0


def do_check(args) -> int:
    """只校验已生成的产物（不写盘），供 CI / 构建期自查。"""
    comp_ws, decomp_ws = _workspaces()
    del comp_ws
    bad = 0
    for name in MODELS:
        src = os.path.join(args.src, name)
        dst = os.path.join(args.dst, name)
        if not (os.path.isfile(src) and os.path.isfile(dst)):
            print("缺失: %s 或 %s" % (src, dst), file=sys.stderr)
            bad += 1
            continue
        raw = open(src, "rb").read()
        blob = open(dst, "rb").read()
        try:
            verify_one(name, raw, blob, decomp_ws)
        except SystemExit as exc:
            print(str(exc), file=sys.stderr)
            bad += 1
    return 1 if bad else 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", default=DEFAULT_SRC)
    ap.add_argument("--dst", default=DEFAULT_DST)
    ap.add_argument("--check", action="store_true", help="只校验已有产物，不写盘")
    args = ap.parse_args()
    return do_check(args) if args.check else do_pack(args)


if __name__ == "__main__":
    sys.exit(main())
