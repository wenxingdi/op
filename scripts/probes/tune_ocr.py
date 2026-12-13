"""ORT 调参对比：threads × graph-opt level，测同一批图的总耗时（取最小）。"""
import glob, json, os, sys, time
from pathlib import Path
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "bindings/python"))
import op as opkg

DLL = str(ROOT / "build/nmake-x64-Release/libop")
IMGS = sorted(glob.glob("workbench/ocr_ab_assets/*.bmp"))[:14]
CFG = [
    ("default", ""),
    ("t4-gopt0", "--threads=4 --gopt=0"),
    ("t4-gopt1", "--threads=4 --gopt=1"),
    ("t4-gopt2", "--threads=4 --gopt=2"),
    ("t8-gopt99", "--threads=8 --gopt=99"),
    ("t1-gopt99", "--threads=1 --gopt=99"),
]
res = {}
for name, argv in CFG:
    o = opkg.Op(dll_dir=DLL, raise_on_error=False)
    if not o.set_ocr_engine("onnx", "", argv):
        print(name, "engine setup FAILED")
        continue
    tot = []
    txt = {}
    for _ in range(2):
        t0 = time.perf_counter()
        for p in IMGS:
            txt[p] = o.auto_ocr_from_file(p, "", 0.9)
        tot.append((time.perf_counter() - t0) * 1000)
    res[name] = {"ms": round(min(tot), 1), "argv": argv, "text": txt}
    print(f"{name:12s} {min(tot):8.1f} ms  argv={argv!r}")

base = res.get("default", {}).get("text", {})
for k, v in res.items():
    same = sum(1 for p in base if v["text"].get(p) == base[p])
    v["same_as_default"] = f"{same}/{len(base)}"
    print(f"  {k:12s} identical-to-default: {v['same_as_default']}")

json.dump({k: {"ms": v["ms"], "argv": v["argv"], "same": v["same_as_default"]} for k, v in res.items()},
          open("workbench/ocr_tune.json", "w", encoding="utf-8"), ensure_ascii=False, indent=1)
