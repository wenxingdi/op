"""把 OCR 的 ONNX 模型从 fp32 转成 fp16，用于 op-min 的体积压缩版本。

用途：op-min（体积优先分支）里 DLL 内嵌的 PP-OCRv6 三个模型共 30.7MB（.rsrc$02），
是全 DLL 的最大块；权重全是 FLOAT32，实测 deflate/LZMA 只能压掉 15~16%（float 尾数熵高），
所以按"降精度腾体积"的路子转 fp16：权重字节直接减半。

精度验证（同一脚本 --verify）：用 onnxruntime 分别跑原模型与 fp16 模型，
对同一批随机输入比较输出张量的最大绝对误差与相对误差，超阈值直接失败。

用法：
    python benchmarks\\fp16_models.py --out workbench\\ocr_models_fp16 --verify

产物目录里同时复制字典等非模型文件，保证 op-min 的 rc 与运行期路径语义不变。
"""
import argparse
import os
import shutil
import sys

import numpy as np
import onnx
import onnxruntime as ort
from onnxconverter_common import float16

MODELS = [
    "PP-OCRv6_small_det.onnx",
    "PP-OCRv6_small_rec.onnx",
    "PP-LCNet_x0.25_textline_ori.onnx",
]
COPY = ["ppocrv6small_dict.txt", "inference.yml"]


def convert(src, dst):
    m = onnx.load(src)
    m16 = float16.convert_float_to_float16(m, keep_io_types=True)
    onnx.save(m16, dst)


def probe_shapes(path):
    s = ort.InferenceSession(path, providers=["CPUExecutionProvider"])
    out = []
    for i in s.get_inputs():
        shape = [d if isinstance(d, int) and d > 0 else 1 for d in i.shape]
        out.append((i.name, shape, i.type))
    return out


# 动态维必须喂真实尺寸：det 的 H/W 要能被 32 整除（否则 Add 的广播对不上），
# rec 的高固定 48、宽可变。这里按模型给一组实际会出现的尺寸。
SHAPES = {
    "PP-OCRv6_small_det.onnx": [1, 3, 960, 960],
    "PP-OCRv6_small_rec.onnx": [1, 3, 48, 320],
    "PP-LCNet_x0.25_textline_ori.onnx": [1, 3, 48, 192],
}


def shape_for(model_path, spec):
    fixed = SHAPES.get(os.path.basename(model_path))
    if fixed and len(fixed) == len(spec):
        return [fixed[i] if not isinstance(spec[i], int) or spec[i] <= 0 else spec[i] for i in range(len(spec))]
    return [d if isinstance(d, int) and d > 0 else 1 for d in spec]


def verify(src, dst, iters=3):
    s32 = ort.InferenceSession(src, providers=["CPUExecutionProvider"])
    s16 = ort.InferenceSession(dst, providers=["CPUExecutionProvider"])
    rng = np.random.default_rng(20261210)
    worst = 0.0
    for _ in range(iters):
        feed = {}
        for i in s32.get_inputs():
            shape = shape_for(src, i.shape)
            if i.type == "tensor(float)":
                feed[i.name] = rng.random(shape, dtype=np.float32)
            elif i.type == "tensor(int64)":
                feed[i.name] = rng.integers(0, 10, size=shape, dtype=np.int64)
            else:
                raise SystemExit("unexpected input type " + i.type)
        o32 = s32.run(None, feed)
        o16 = s16.run(None, feed)
        for a, b in zip(o32, o16):
            a = np.asarray(a, dtype=np.float64)
            b = np.asarray(b, dtype=np.float64)
            denom = max(1.0, float(np.max(np.abs(a))))
            worst = max(worst, float(np.max(np.abs(a - b))) / denom)
    return worst


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", default=r"D:\AutoPro\op-master\op-perf\build\_deps\ocr_models")
    ap.add_argument("--out", default=r"D:\AutoPro\op-master\op-min\workbench\ocr_models_fp16")
    ap.add_argument("--verify", action="store_true")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    total32 = total16 = 0
    for name in MODELS:
        src = os.path.join(a.src, name)
        dst = os.path.join(a.out, name)
        if not os.path.exists(src):
            print("skip (missing):", src)
            continue
        convert(src, dst)
        s32, s16 = os.path.getsize(src), os.path.getsize(dst)
        total32 += s32
        total16 += s16
        line = "%-42s %7.2fMB -> %7.2fMB (%4.1f%%)" % (name, s32 / 1048576, s16 / 1048576, 100.0 * s16 / s32)
        if a.verify:
            err = verify(src, dst)
            # 阈值 2%：rec 的 logits 是 fp16 直接算出来的，1% 级别的相对误差属正常
            # （fp16 尾数 10 位 ≈ 3 位十进制）；真正的验收是 OCR 文本逐字比对，
            # 由 tests/ocr_* 用例负责（那批断言是精确字符串）。
            line += "  max_rel_err=%.3g%s" % (err, "" if err < 2e-2 else "  <-- FAIL")
            if err >= 2e-2:
                print(line)
                raise SystemExit(1)
        print(line)
    for name in COPY:
        src = os.path.join(a.src, name)
        if os.path.exists(src):
            shutil.copy2(src, os.path.join(a.out, name))
    print("TOTAL %.2fMB -> %.2fMB (%.1f%%)" % (total32 / 1048576, total16 / 1048576, 100.0 * total16 / total32))


if __name__ == "__main__":
    main()
