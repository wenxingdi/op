"""strip_mode 正确性 + 耗时校验（真实命中场景）。

要点：`cv_match_template` 是**屏幕截图**后再匹配，模板必须从同一张截图里裁，
否则必然不命中、测出的只是"全图扫完没找到"的耗时（那会造成误判）。

流程：capture → 从截图裁模板 → 逐 strip_mode 匹配 → 比对坐标与基准一致。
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
    ap.add_argument("--tag", default="strip_hit")
    ap.add_argument("--crop", default="700,400,60,60")
    a = ap.parse_args()

    assets = Path(a.assets)
    assets.mkdir(parents=True, exist_ok=True)
    o = op.Op(dll_path=a.dll)

    cap = str(assets / "_strip_screen.bmp")
    if not o.capture(0, 0, 1366, 768, cap):
        raise SystemExit("capture failed")

    from PIL import Image

    cx, cy, cw, ch = (int(v) for v in a.crop.split(","))
    tpl_path = str(assets / "_strip_tpl.bmp")
    Image.open(cap).crop((cx, cy, cx + cw, cy + ch)).save(tpl_path)
    o.cv_load_template("hit", tpl_path)
    print(f"expect hit near ({cx},{cy})")

    # strip_mode 必须配兼容方向，否则 buildStripRegions 返回空条带 → 必然不命中。
    # Horizontal(1) 只接受 LeftToRight(0)/RightToLeft(1)；
    # Vertical(2) 只接受 TopToBottom(2)/BottomToTop(3)。
    combos = [(0, 0), (1, 0), (1, 1), (0, 2), (2, 2), (2, 3), (0, 3)]
    rows = []
    baseline = None
    for strip, d in combos:
        def f(strip=strip, d=d):
            return o.cv_match_template(0, 0, 1366, 768, "hit", 0.9, d, strip, 5, 0)
        raw = f()
        ms = med(f)
        xy = parse_xy(raw)
        ok = bool(re.search(r'"ok"\s*:\s*1', raw))
        if (strip, d) == (0, 0):
            baseline = (ok, xy)
        rows.append({"strip_mode": strip, "dir": d, "ms": ms, "ok": ok, "xy": xy,
                     "same_as_none": (ok, xy) == baseline})

    out = {"tag": a.tag, "dll": a.dll, "crop": a.crop, "rows": rows}
    (ROOT / "benchmarks" / f"results_{a.tag}.json").write_text(
        json.dumps(out, ensure_ascii=False, indent=2), encoding="utf-8")

    print(f"{'strip':>5s} {'dir':>4s} {'ms':>9s} {'ok':>5s} {'xy':>16s} {'same':>5s}")
    for r in rows:
        print(f"{r['strip_mode']:5d} {r['dir']:4d} {r['ms']:9.3f} {str(r['ok']):>5s} {str(r['xy']):>16s} "
              f"{str(r['same_as_none']):>5s}")


if __name__ == "__main__":
    main()
