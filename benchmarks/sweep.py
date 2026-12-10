"""参数扫描：找出 cv_match_template / find_pic 的最优参数组合。

用途：目标允许"达不到就提交最佳参数版本"，本脚本用同一份随机素材扫
strip_mode / method / color_mode / 阈值 等维度，输出每次的中位耗时与命中校验，
从中挑出最优且在真实场景合理的默认参数。
"""
from __future__ import annotations

import argparse
import itertools
import json
import statistics
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "bindings" / "python"))
import op  # noqa: E402


def med(fn, iters=7, warmup=2):
    for _ in range(warmup):
        fn()
    xs = []
    for _ in range(iters):
        t0 = time.perf_counter()
        fn()
        xs.append((time.perf_counter() - t0) * 1000.0)
    return round(statistics.median(xs), 3)


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dll", required=True)
    ap.add_argument("--assets", default=str(ROOT / "benchmarks" / "assets"))
    ap.add_argument("--tag", default="sweep")
    a = ap.parse_args()

    assets = Path(a.assets)
    manifest = json.loads(next(assets.glob("manifest_*.json")).read_text(encoding="utf-8"))
    tpl = manifest["templates"][0]
    box = manifest["boxes"][0]

    o = op.Op(dll_path=a.dll)
    o.cv_load_template("bench", tpl)
    src = o.load_image_bmp(manifest["src"])
    W, H = 1600, 900

    rows = []

    # ---- 1) cv_match_template: strip_mode × method ----
    for strip, method in itertools.product([0, 1, 2, 3], [0, 1, 3, 5]):
        def f(strip=strip, method=method):
            return o.cv_match_template(0, 0, 1366, 768, "bench", 0.9, 0, strip, method, 0)

        try:
            r = f()
            ms = med(f, iters=5)
            ok = '"ok":1' in r or '"ok": 1' in r
            rows.append({"bench": "cv_match_template", "strip_mode": strip, "method": method,
                         "ms": ms, "ok": ok, "raw": r[:120]})
        except Exception as e:  # noqa: BLE001
            rows.append({"bench": "cv_match_template", "strip_mode": strip, "method": method,
                         "error": str(e)[:120]})

    # ---- 2) find_pic: 阈值 / dir ----
    for thr, d in itertools.product([0.8, 0.9, 0.95], [0, 1, 2, 3]):
        def g(thr=thr, d=d):
            return o.find_pic_from_mem(src, 0, 0, W, H, tpl, "", thr, d)

        try:
            r = g()
            ms = med(g, iters=7)
            rows.append({"bench": "find_pic", "threshold": thr, "dir": d, "ms": ms,
                         "found": list(r) if isinstance(r, (list, tuple)) else str(r)[:80]})
        except Exception as e:  # noqa: BLE001
            rows.append({"bench": "find_pic", "threshold": thr, "dir": d, "error": str(e)[:120]})

    out = {"tag": a.tag, "dll": a.dll, "rows": rows}
    p = ROOT / "benchmarks" / f"results_{a.tag}.json"
    p.write_text(json.dumps(out, ensure_ascii=False, indent=2), encoding="utf-8")

    print(f"{'bench':22s} {'params':38s} {'ms':>9s}  extra")
    for r in rows:
        if "ms" not in r:
            print(f"{r['bench']:22s} {'-':38s} {'ERR':>9s}  {r.get('error','')}")
            continue
        params = {k: v for k, v in r.items() if k not in ("bench", "ms", "raw", "found", "error")}
        extra = r.get("raw") or r.get("found") or ""
        print(f"{r['bench']:22s} {json.dumps(params, ensure_ascii=False):38s} {r['ms']:9.3f}  {str(extra)[:60]}")
    print("wrote", p)


if __name__ == "__main__":
    main()
