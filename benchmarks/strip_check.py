"""校验 strip_mode 各取值的正确性与耗时（命中场景必须坐标一致）。

判别力：先用默认 strip_mode=0 求基准坐标，再逐一对其他取值比对 ——
坐标不一致就标记 MISMATCH，避免"变快了但找错了"。
"""
from __future__ import annotations

import argparse
import json
import re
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


def parse_xy(raw: str):
    m = re.search(r'"x"\s*:\s*(-?\d+).*?"y"\s*:\s*(-?\d+)', raw, re.S)
    return (int(m.group(1)), int(m.group(2))) if m else None


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dll", required=True)
    ap.add_argument("--assets", default=str(ROOT / "benchmarks" / "assets"))
    ap.add_argument("--tag", default="strip_check")
    a = ap.parse_args()

    assets = Path(a.assets)
    manifest = json.loads(next(assets.glob("manifest_*.json")).read_text(encoding="utf-8"))
    tpl = manifest["templates"][0]
    box = manifest["boxes"][0]

    o = op.Op(dll_path=a.dll)

    # 命中素材：从源图裁出模板（保证一定命中）
    from PIL import Image

    src_path = manifest["src"]
    crop_path = str(assets / "_hit_tpl.bmp")
    Image.open(src_path).crop((box["x"], box["y"], box["x"] + 60, box["y"] + 60)).save(crop_path)

    rows = []
    for name, path in [("asset_tpl", tpl), ("hit_tpl", crop_path)]:
        o.cv_load_template(name, path)
        baseline = None
        for strip in [0, 1, 2, 3]:
            def f(strip=strip, name=name):
                return o.cv_match_template(0, 0, 1600, 900, name, 0.9, 0, strip, 5, 0)
            raw = f()
            ms = med(f)
            xy = parse_xy(raw)
            ok = '"ok":1' in raw
            if strip == 0:
                baseline = (ok, xy)
            same = (ok, xy) == baseline
            rows.append({"tpl": name, "strip_mode": strip, "ms": ms, "ok": ok,
                         "xy": xy, "same_as_none": same})

    out = {"tag": a.tag, "dll": a.dll, "rows": rows}
    (ROOT / "benchmarks" / f"results_{a.tag}.json").write_text(
        json.dumps(out, ensure_ascii=False, indent=2), encoding="utf-8")

    print(f"{'tpl':10s} {'strip':>5s} {'ms':>9s} {'ok':>5s} {'xy':>16s} {'same':>5s}")
    for r in rows:
        print(f"{r['tpl']:10s} {r['strip_mode']:5d} {r['ms']:9.3f} {str(r['ok']):>5s} "
              f"{str(r['xy']):>16s} {str(r['same_as_none']):>5s}")


if __name__ == "__main__":
    main()
