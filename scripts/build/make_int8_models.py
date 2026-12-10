"""OCR 模型 INT8 动态量化（op-onedll 体积压缩实验）。

## 为什么试 INT8

单 DLL 62.84 MiB 的体积构成里，`.rsrc`（OCR 模型）占 **30.69 MiB / 48.8%**，
`.text` 20.50 MiB、`.rdata` 10.16 MiB。要压 20%（≈12.6 MiB），代码段再怎么
LTCG/ICF 也挖不出来 —— 唯一有量级空间的就是模型。

fp16 能省 15.17 MiB（达标），但实测 rec 出现 1 处误识（`H`→`1`），按用户
"精度有差距就不压"的规则被否掉。INT8 动态量化走的是**权重+激活量化 +
动态 scale**，对 CPU EP 是原生 int8 kernel（不像 fp16 在 CPU 上要 dequantize
反而变慢），体积约 1/4，且通常精度损失比朴素 fp16 更小。

## 做法

- 只量化计算量最大、冗余最高的 `rec`（21.16 MB）与 `det`（9.93 MB）。
- `cls`/`ori`（1.24 MB）不量化：收益只有 0.9 MB，不值得引入风险。
- `per_channel=True`（逐通道 scale，对卷积权重精度更好）。
- I/O 保持不变（quantize_dynamic 默认不改图输入输出类型），调用侧零改动。

## 判定口径

体积达标不是唯一的门；必须先过精度门：
逐图比对 INT8 与 fp32 的识别文本，**任何一张出现字符差异即判定不达标**
（与 fp32 交付时对 fp16 的口径一致，可对照）。
"""
from __future__ import annotations

import argparse
import os
import shutil
import sys

from onnxruntime.quantization import QuantType, quantize_dynamic

SRC = r"D:\AutoPro\op-onedll\work-2026-12\build\_deps\ocr_models\v6_fp32_backup"
DST = r"D:\AutoPro\op-onedll\work-2026-12\build\_deps\ocr_models_int8"

TARGETS = ["PP-OCRv6_small_det.onnx", "PP-OCRv6_small_rec.onnx"]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dst", default=DST)
    args = ap.parse_args()

    os.makedirs(args.dst, exist_ok=True)

    # 先把不量化的模型原样复制，保证目标目录是一套完整模型
    for name in os.listdir(SRC):
        if not name.endswith(".onnx") or name in TARGETS:
            continue
        shutil.copy2(os.path.join(SRC, name), os.path.join(args.dst, name))

    total_src = total_dst = 0
    for name in os.listdir(args.dst):
        p = os.path.join(args.dst, name)
        if name.endswith(".onnx"):
            total_dst += os.path.getsize(p)
    for name in os.listdir(SRC):
        total_src += os.path.getsize(os.path.join(SRC, name))

    for name in TARGETS:
        s = os.path.join(SRC, name)
        d = os.path.join(args.dst, name)
        quantize_dynamic(
            model_input=s,
            model_output=d,
            weight_type=QuantType.QInt8,
            per_channel=True,
            reduce_range=False,
        )
        src_mb = os.path.getsize(s) / 1048576
        dst_mb = os.path.getsize(d) / 1048576
        print("%-34s %8.2f MB -> %8.2f MB  (%+.1f%%)" %
              (name, src_mb, dst_mb, (dst_mb - src_mb) / src_mb * 100))

    print("\n模型目录合计: %.2f MB -> %.2f MB" % (total_src / 1048576, total_dst / 1048576))
    print("输出目录:", args.dst)
    return 0


if __name__ == "__main__":
    sys.exit(main())
