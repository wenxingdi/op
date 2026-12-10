#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""把 OCR 模型压缩后写入 build/_deps/ocr_models_packed/，供资源段嵌入（任务 4 体积压缩）。

背景（2026-12-10）：
  op_c_api_x64.dll 单 DLL 版 .rsrc 段 30.69 MiB（占 48.8%），全是原始 ONNX 权重字节。
  模型精度不能动（fp16 / INT8 实测有识别差异），但「文件里存的字节」可以压：
  权重近似随机，LZMA 只到 83.7%，Windows 自带 XPRESS-HUFF 到 84% （几乎持平）。

  于是把「文件体积」和「运行时字节」解耦：
    - 资源段里放压缩后的字节  → DLL 文件变小
    - OnnxOcrEngine::LoadRes() 按魔数分流，解压回原始 ONNX → 识别与 fp32 完全一致

  选 XPRESS-HUFF 而不选 LZMA 的理由：ntdll 自带 RtlDecompressBufferEx，零新增依赖，
  不用把 7z SDK 拖进仓库；压缩率只差不到 1 MB。详见 docs/2026-12/单DLL体积压缩报告.md。

资源格式（自描述，加载侧 libop/ocr/OnnxOcrEngine.cpp:MaybeDecompress 对应实现）：
  "XPHU" + uint32 LE 原始长度 + XPRESS_HUFF 流
  压缩后反而变大就原样拷贝（加载侧看到非魔数直接当原始字节用，二者可混用）。

用法：
  python scripts/build/make_packed_models.py
  python scripts/build/make_packed_models.py --src DIR --dst DIR
"""
import argparse
import ctypes
import os
import shutil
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

# 名字必须与 libop/CMakeLists.txt 里 OCR_MODEL_* 的拼法一致
MODELS = [
    "PP-OCRv6_small_det.onnx",
    "PP-OCRv6_small_rec.onnx",
    "PP-LCNet_x0.25_textline_ori.onnx",
    "ppocrv6small_dict.txt",
]


def _workspace():
    a = wintypes.ULONG()
    b = wintypes.ULONG()
    rc = _ntdll.RtlGetCompressionWorkSpaceSize(
        FORMAT_XPRESS_HUFF, ctypes.byref(a), ctypes.byref(b))
    if rc != 0:
        raise OSError("RtlGetCompressionWorkSpaceSize rc=%d" % rc)
    return a.value, b.value


def compress(raw: bytes, ws_size: int) -> bytes:
    ws = ctypes.create_string_buffer(ws_size)
    out = ctypes.create_string_buffer(len(raw) + 4096)
    got = wintypes.ULONG()
    rc = _ntdll.RtlCompressBuffer(FORMAT_XPRESS_HUFF, raw, len(raw), out, len(out),
                                  4096, ctypes.byref(got), ws)
    if rc != 0:
        raise OSError("RtlCompressBuffer rc=%d (%d bytes)" % (rc, len(raw)))
    return out.raw[:got.value]


def decompress(blob: bytes, ws_size: int) -> bytes:
    """与 C++ 侧 MaybeDecompress 等价的 Python 实现（用于自检）。"""
    if len(blob) < 16 or blob[:4] != MAGIC:
        return blob
    (expected,) = struct.unpack("<I", blob[4:8])
    out = ctypes.create_string_buffer(expected)
    got = wintypes.ULONG()
    ws = ctypes.create_string_buffer(ws_size)
    rc = _ntdll.RtlDecompressBufferEx(FORMAT_XPRESS_HUFF, out, expected,
                                      blob[8:], len(blob) - 8, ctypes.byref(got), ws)
    if rc != 0:
        raise OSError("RtlDecompressBufferEx rc=%d" % rc)
    if got.value != expected:
        raise OSError("length mismatch: header %d, decoded %d" % (expected, got.value))
    return out.raw[:got.value]


def pack(raw: bytes, ws_size: int) -> bytes:
    body = compress(raw, ws_size)
    if len(body) + 8 >= len(raw):
        return raw  # 压不动就原样放，加载侧按魔数分流
    return MAGIC + struct.pack("<I", len(raw)) + body


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", default=DEFAULT_SRC)
    ap.add_argument("--dst", default=DEFAULT_DST)
    args = ap.parse_args()

    if not os.path.isdir(args.src):
        print("源目录不存在: %s" % args.src, file=sys.stderr)
        return 2
    os.makedirs(args.dst, exist_ok=True)
    ws_size, _ = _workspace()

    raw_total = packed_total = 0
    for name in MODELS:
        src = os.path.join(args.src, name)
        if not os.path.exists(src):
            print("跳过（缺失）: %s" % name)
            continue
        raw = open(src, "rb").read()
        blob = pack(raw, ws_size)
        # 自检：解压回来必须逐字节相同，不通过就直接失败（宁可不交付也不能损坏模型）
        if decompress(blob, ws_size) != raw:
            raise SystemExit("SELF-CHECK FAILED: %s 解压结果与原文件不一致" % name)
        open(os.path.join(args.dst, name), "wb").write(blob)
        raw_total += len(raw)
        packed_total += len(blob)
        tag = "XPHU" if blob[:4] == MAGIC else "原样"
        print("%-36s %8.2f -> %8.2f MB (%5.1f%%) [%s]"
              % (name, len(raw) / 1048576, len(blob) / 1048576,
                 len(blob) * 100.0 / len(raw), tag))

    # 附属文件（不进资源段，只是让模型目录自洽）
    for extra in ("inference.yml",):
        p = os.path.join(args.src, extra)
        if os.path.exists(p):
            shutil.copy2(p, os.path.join(args.dst, extra))

    if raw_total:
        print("\n合计 %8.2f -> %8.2f MB (%5.1f%%)，节省 %.2f MB"
              % (raw_total / 1048576, packed_total / 1048576,
                 packed_total * 100.0 / raw_total, (raw_total - packed_total) / 1048576))
    return 0


if __name__ == "__main__":
    sys.exit(main())
