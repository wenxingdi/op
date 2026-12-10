"""opt2 ocrt: 真 ONNX 免字库路径的耗时与逐字一致性探针。

bench2 的 `ocr_onnx_mem` 在加载字库后其实走的是字库匹配路径（见 opt2/ocrt.md），
所以本脚本专门测「不加载字库 → 真 ONNX 推理」这条我负责的链路。

用法（每次一个 OP_OCR_THREADS，独立进程，避免线程池被前一次污染）：
    TEMP=workbench/tmp python scripts/probes/opt2_ocrt_onnx.py --threads 4
    ... --threads 8
    ... --threads 0        # 不调 SetIntraOpNumThreads（ORT 默认）
输出：JSON（ms 中位数 + 返回串 sha1 + 前 80 字），供跨进程对比。
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import statistics
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "bindings" / "python"))
import op  # noqa: E402


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dll", default=str(ROOT / "build/nmake-x64-Release/libop/op_c_api_x64.dll"))
    ap.add_argument("--threads", default="", help="设置 OP_OCR_THREADS；空=用代码缺省")
    ap.add_argument("--image", default="")
    ap.add_argument("--iter", type=int, default=5)
    ap.add_argument("--engine", default="", help="额外的引擎 argv，如 '--oscale=1'")
    a = ap.parse_args()

    if a.threads:
        os.environ["OP_OCR_THREADS"] = a.threads

    assets = ROOT / "benchmarks" / "assets"
    image = a.image or str(assets / "text_20261210.bmp")

    o = op.Op(dll_path=a.dll)
    # 显式选内置 ONNX 引擎；argv 透传给引擎解析（--threads=/--oscale= 等）
    if not o.set_ocr_engine("onnx", "", a.engine or ""):
        raise SystemExit("set_ocr_engine(onnx) 失败: " + (a.engine or ""))
    h = o.load_image_bmp(image)
    assert h, "图像加载失败"

    # 关键：完全不加载字库 → ocr_ex2 走 engine_ocr_filtered_ext（真 ONNX）
    # 传空 color 保证不带颜色二值化，纯原图直识。
    def call():
        return o.ocr_from_mem_ex2(h, 0, 0, 0, 0, "", 0.9)

    for _ in range(2):  # 预热（含模型加载）
        call()
    prof = o.ocr_last_profile()

    samples = []
    outs = []
    for _ in range(a.iter):
        t0 = time.perf_counter()
        r = call()
        samples.append((time.perf_counter() - t0) * 1000.0)
        outs.append(r)

    sha = hashlib.sha1(outs[-1].encode("utf-8")).hexdigest()
    print(
        json.dumps(
            {
                "threads": a.threads or "(default)",
                "engine": a.engine,
                "median_ms": round(statistics.median(samples), 2),
                "min_ms": round(min(samples), 2),
                "samples": [round(s, 2) for s in samples],
                "stable_across_iters": len(set(outs)) == 1,
                "sha1": sha,
                "out_len": len(outs[-1]),
                "head": outs[-1][:120],
                "profile": json.loads(prof) if prof else None,
            },
            ensure_ascii=False,
        )
    )


if __name__ == "__main__":
    main()
