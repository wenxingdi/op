"""opt2 ocrt: 判定 bench2 两个 OCR 用例各走哪条链路（字库 vs 真 ONNX），并按分项 profile 记账。

bench2 的 `ocr_dict_mem`(color="") 与 `ocr_onnx_mem`(color="FFFFFF-101010", sim 0.7)
都在用例前 set_dict/use_dict 了 33000 条字库。本探针复刻同一顺序，逐条打印
ocr_last_profile() 的 det/rec/pre/post，并用「是否产生 chars 逐字数组」区分链路：
  - 字库路径 legacy_ocr_to_json -> chars 恒为空数组、无 det/rec 耗时
  - 真 ONNX 路径 build_ocr_json -> chars 有内容、profile.det_calls=1

用法：
    TEMP=workbench/tmp python scripts/probes/opt2_ocrt_paths.py [--dict PATH]
"""
from __future__ import annotations

import argparse
import json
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
    ap.add_argument("--dict", default=str(ROOT / "workbench/tmp/op_dict_large_mem.dict"))
    ap.add_argument("--image", default=str(ROOT / "benchmarks/assets/text_20261210.bmp"))
    ap.add_argument("--iter", type=int, default=5)
    ap.add_argument("--engine", default="")
    a = ap.parse_args()

    o = op.Op(dll_path=a.dll)
    if a.engine or True:
        if not o.set_ocr_engine("onnx", "", a.engine or ""):
            raise SystemExit("set_ocr_engine(onnx) 失败")

    entries = 0
    try:
        o.set_dict(0, a.dict)
        o.use_dict(0)
        entries = o.get_dict_count(0)
    except Exception as exc:  # noqa: BLE001
        print("dict load failed:", exc)
    print("dict entries:", entries)

    h = o.load_image_bmp(a.image)
    assert h, "图像加载失败"

    cases = [
        ("ocr_dict_mem (bench2)", "", 0.9),
        ("ocr_onnx_mem (bench2)", "FFFFFF-101010", 0.7),
    ]
    out = []
    for name, color, sim in cases:
        call = lambda c=color, s=sim: o.ocr_from_mem_ex2(h, 0, 0, 0, 0, c, s)  # noqa: B023
        for _ in range(2):
            call()
        prof = o.ocr_last_profile()
        samples = []
        outs = []
        for _ in range(a.iter):
            t0 = time.perf_counter()
            r = call()
            samples.append((time.perf_counter() - t0) * 1000.0)
            outs.append(r)
        row = {
            "case": name,
            "color": color,
            "sim": sim,
            "median_ms": round(statistics.median(samples), 2),
            "min_ms": round(min(samples), 2),
            "out_len": len(outs[-1]),
            "profile": json.loads(prof) if prof else None,
        }
        first = outs[-1]
        try:
            arr = json.loads(first)
            row["lines"] = len(arr)
            row["chars_total"] = sum(len(x.get("chars") or []) for x in arr)
            row["head"] = (arr[0].get("text") if arr else "")[:40]
        except Exception:  # noqa: BLE001
            row["raw_head"] = first[:120]
        out.append(row)
        print(json.dumps(row, ensure_ascii=False))


if __name__ == "__main__":
    main()
