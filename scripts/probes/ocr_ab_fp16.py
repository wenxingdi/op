"""fp32 vs fp16 单 DLL 的 OCR 逐图逐字 A/B（判定见 docs/单DLL交付报告.md 规则）。"""
import glob, json, os, sys, time

sys.path.insert(0, r"D:\AutoPro\op-master\op-perf\bindings\python")
import op as opkg

IMGS = sorted(glob.glob("workbench/ocr_ab_assets/*.bmp"))
DLLS = {
    "fp32": r"D:\AutoPro\op-master\op-perf\build\nmake-x64-Release\libop",
    "fp16": r"D:\AutoPro\op-onedll\work-2026-12\build\nmake-x64-Release\libop",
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


out = {}
for tag, d in DLLS.items():
    out[tag] = run(tag, d)

same, diff = 0, []
for name in out["fp32"]:
    a = set(out["fp32"][name]["runs"])
    b = set(out["fp16"][name]["runs"])
    if out["fp32"][name]["runs"][0] == out["fp16"][name]["runs"][0] and len(a) == 1 and len(b) == 1:
        same += 1
    else:
        diff.append({"img": name,
                     "fp32_stable": len(a) == 1, "fp16_stable": len(b) == 1,
                     "fp32": out["fp32"][name]["runs"][0][:300],
                     "fp16": out["fp16"][name]["runs"][0][:300]})

t32 = sum(v["ms"] for v in out["fp32"].values())
t16 = sum(v["ms"] for v in out["fp16"].values())
summary = {
    "images": len(IMGS), "repeat": REPEAT, "identical": same, "diff": len(diff),
    "total_ms_fp32": round(t32, 1), "total_ms_fp16": round(t16, 1),
    "ratio_fp16_over_fp32": round(t16 / t32, 3) if t32 else None,
    "diff_detail": diff,
}
json.dump({"summary": summary, "raw": out}, open("workbench/ocr_ab_fp16.json", "w", encoding="utf-8"),
          ensure_ascii=False, indent=1)
print(json.dumps({k: v for k, v in summary.items() if k != "diff_detail"}, ensure_ascii=False))
for d in diff:
    print("DIFF", d["img"], "| fp32:", d["fp32"][:80], "| fp16:", d["fp16"][:80])
