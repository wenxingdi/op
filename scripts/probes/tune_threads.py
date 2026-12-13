"""线程数细扫（gopt 固定默认 99）：确认默认 min(4,核) 是否偏保守。"""
import glob, json, sys, time
from pathlib import Path
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "bindings/python"))
import op as opkg
DLL = str(ROOT / "build/nmake-x64-Release/libop")
IMGS = sorted(glob.glob("workbench/ocr_ab_assets/*.bmp"))[:10]
res = {}
for t in [2, 4, 6, 8, 12, 16, 0]:
    o = opkg.Op(dll_dir=DLL, raise_on_error=False)
    argv = "" if t == 0 else f"--threads={t}"
    if not o.set_ocr_engine("onnx", "", argv):
        print(t, "setup failed"); continue
    ms = []
    for _ in range(3):
        t0 = time.perf_counter()
        for p in IMGS:
            o.auto_ocr_from_file(p, "", 0.9)
        ms.append((time.perf_counter() - t0) * 1000)
    res[t] = round(min(ms), 1)
    print(f"threads={t or 'default':>7}  {min(ms):8.1f} ms")
print(json.dumps(res))
json.dump(res, open("workbench/ocr_tune_threads.json", "w"), indent=1)
