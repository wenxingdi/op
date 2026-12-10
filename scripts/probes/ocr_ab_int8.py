"""fp32 vs INT8 单 DLL 的 OCR 逐图逐字 A/B（口径与 fp16 那次一致，可直接对照）。

判定门（用户规则"精度有差距就不压"）：
- 每张图跑 REPEAT 次，要求 fp32 与 INT8 **各自结果稳定**（多次一致）；
- 稳定后若文本不同，即计为差异 —— 不因"只差一个标点"而豁免，
  全角/半角差异会单独在报告里说明，但计数仍算差异。

用法：
    python scripts/probes/ocr_ab_int8.py            # 默认比 perf 的 fp32 与 onedll 的 INT8
"""
import glob
import json
import os
import sys
import time

sys.path.insert(0, r"D:\AutoPro\op-master\op-perf\bindings\python")
import op as opkg  # noqa: E402

IMGS = sorted(glob.glob("workbench/ocr_ab_assets/*.bmp"))
DLLS = {
    "fp32": r"D:\AutoPro\op-master\op-perf\build\nmake-x64-Release\libop",
    "int8": r"D:\AutoPro\op-onedll\work-2026-12\build\nmake-x64-Release\libop",
}
REPEAT = 3


def run(tag, dll_dir):
    o = opkg.Op(dll_dir=dll_dir, raise_on_error=False)
    res = {}
    for p in IMGS:
        runs, times = [], []
        for _ in range(REPEAT):
            t0 = time.perf_counter()
            r = o.auto_ocr_from_file(p, "", 0.9)
            times.append((time.perf_counter() - t0) * 1000)
            runs.append(r if isinstance(r, str) else json.dumps(r, ensure_ascii=False))
        res[os.path.basename(p)] = {"runs": runs, "ms": round(min(times), 1)}
        print(tag, os.path.basename(p), round(min(times), 1), "ms", len(runs[0]))
    return res


def main() -> int:
    out = {}
    for tag, d in DLLS.items():
        out[tag] = run(tag, d)

    same, diff = 0, []
    for name in out["fp32"]:
        a = set(out["fp32"][name]["runs"])
        b = set(out["int8"][name]["runs"])
        if out["fp32"][name]["runs"][0] == out["int8"][name]["runs"][0] and len(a) == 1 and len(b) == 1:
            same += 1
        else:
            diff.append({"img": name,
                         "fp32_stable": len(a) == 1, "int8_stable": len(b) == 1,
                         "fp32": out["fp32"][name]["runs"][0][:300],
                         "int8": out["int8"][name]["runs"][0][:300]})

    t32 = sum(v["ms"] for v in out["fp32"].values())
    t8 = sum(v["ms"] for v in out["int8"].values())
    summary = {
        "images": len(IMGS), "repeat": REPEAT, "identical": same, "diff": len(diff),
        "total_ms_fp32": round(t32, 1), "total_ms_int8": round(t8, 1),
        "ratio_int8_over_fp32": round(t8 / t32, 3) if t32 else None,
        "diff_detail": diff,
    }
    os.makedirs("workbench", exist_ok=True)
    json.dump({"summary": summary, "raw": out}, open("workbench/ocr_ab_int8.json", "w", encoding="utf-8"),
              ensure_ascii=False, indent=1)
    print(json.dumps({k: v for k, v in summary.items() if k != "diff_detail"}, ensure_ascii=False))
    for d in diff:
        print("DIFF", d["img"], "fp32_stable=%s int8_stable=%s" % (d["fp32_stable"], d["int8_stable"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
