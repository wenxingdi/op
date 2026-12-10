"""生成 OCR 模型 fp16 版本（op-onedll 单 DLL 版专用）。

背景与决策依据见 docs/单DLL_fp16_决策报告.md：
  - fp32 → fp16 权重，keep_io_types=True 保证图 I/O 仍为 fp32，调用侧零改动；
  - 精度必须**实测与本机 fp32 版本逐图比对**后才决定是否采用。

用法：
    python scripts/build/make_fp16_models.py            # 生成到 out/ocr_models_fp16
    python scripts/build/make_fp16_models.py --verify    # 额外做数值对照
"""
from __future__ import annotations

import argparse
import os
import shutil
import sys

import numpy as np
import onnx
from onnx import TensorProto
from onnxconverter_common import float16

SRC = r"D:\AutoPro\op-onedll\work-2026-12\build\_deps\ocr_models\v6_fp32_backup"
DST = r"D:\AutoPro\op-onedll\work-2026-12\build\_deps\ocr_models_fp16"

MODELS = [
    ("PP-OCRv6_small_det.onnx", "det"),
    ("PP-OCRv6_small_rec.onnx", "rec"),
    ("PP-LCNet_x0.25_textline_ori.onnx", "cls"),
]

# 动态维给真实尺寸，否则 ORT 报 Shape mismatch attempting to re-use buffer
SHAPES = {
    "det": {"x": [1, 3, 960, 960]},
    "rec": {"x": [1, 3, 48, 320]},
    "cls": {"x": [1, 3, 80, 160]},
}


def count_fp32(path: str) -> int:
    m = onnx.load(path)
    return sum(1 for init in m.graph.initializer if init.data_type == TensorProto.FLOAT)


def convert(verify: bool) -> int:
    os.makedirs(DST, exist_ok=True)
    total_src = total_dst = 0
    for name, tag in MODELS:
        src = os.path.join(SRC, name)
        dst = os.path.join(DST, name)
        m = onnx.load(src)
        n32 = count_fp32(src)
        m16 = float16.convert_float_to_float16(m, keep_io_types=True)
        onnx.save(m16, dst)
        s, d = os.path.getsize(src), os.path.getsize(dst)
        total_src += s
        total_dst += d
        print(f"{tag:4s} {s/1048576:7.2f}MB -> {d/1048576:7.2f}MB  ({d/s*100:.1f}%)  fp32_initializers={n32}")

    # 字典文件原样复制（纯文本，无需转换）；源目录里没有时退回 v6_stash
    for extra in ("ppocrv6small_dict.txt",):
        s = os.path.join(SRC, extra)
        if not os.path.exists(s):
            s = os.path.join(os.path.dirname(SRC.rstrip("\\/")), "v6_stash", extra)
        if os.path.exists(s):
            shutil.copy2(s, os.path.join(DST, extra))
            total_src += os.path.getsize(s)
            total_dst += os.path.getsize(s)
            print(f"dict copied: {os.path.getsize(s)} B <- {s}")
        else:
            print(f"WARNING dict not found: {extra}")

    print(f"TOTAL {total_src/1048576:.2f}MB -> {total_dst/1048576:.2f}MB ({total_dst/total_src*100:.1f}%)")

    if verify:
        import onnxruntime as ort

        print("\n--- numeric check (fp32 vs fp16, CPU) ---")
        for name, tag in MODELS:
            so = ort.SessionOptions()
            so.log_severity_level = 3
            s32 = ort.InferenceSession(os.path.join(SRC, name), so, providers=["CPUExecutionProvider"])
            s16 = ort.InferenceSession(os.path.join(DST, name), so, providers=["CPUExecutionProvider"])
            feed_name = s32.get_inputs()[0].name
            shape = SHAPES[tag][feed_name]
            rng = np.random.default_rng(20261210)
            x = rng.random(shape, dtype=np.float32)
            y32 = s32.run(None, {feed_name: x})[0]
            y16 = s16.run(None, {feed_name: x})[0]
            a, b = np.asarray(y32, dtype=np.float64), np.asarray(y16, dtype=np.float64)
            denom = np.linalg.norm(a) * np.linalg.norm(b)
            cos = float(np.dot(a.ravel(), b.ravel()) / denom) if denom else 1.0
            max_abs = float(np.max(np.abs(a - b)))
            rel = max_abs / (np.max(np.abs(a)) or 1.0)
            print(f"{tag:4s} cos={cos:.6f}  max_abs={max_abs:.5g}  max_rel={rel:.5g}")
    return 0


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--verify", action="store_true")
    a = ap.parse_args()
    sys.exit(convert(a.verify))
