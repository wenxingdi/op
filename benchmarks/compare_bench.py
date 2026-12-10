#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""compare_bench.py —— 两组 bench2 结果对比（提效前后）。

用法：
    python benchmarks/compare_bench.py baseline.json after.json [--json out.json]

输出每个用例的 前/后 中位数、加速比、以及汇总（几何均值 / 达标条数）。
"""
import json
import sys


def load(path):
    with open(path, encoding="utf-8") as f:
        d = json.load(f)
    cases = d.get("cases") or d.get("results") or {}
    out = {}
    for k, v in cases.items():
        if isinstance(v, dict) and "median_ms" in v:
            out[k] = v["median_ms"]
        elif isinstance(v, (int, float)):
            out[k] = v
    return out, d.get("meta") or {}


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    before, meta_b = load(argv[1])
    after, meta_a = load(argv[2])
    rows = []
    for k in sorted(set(before) & set(after)):
        b, a = before[k], after[k]
        speedup = (b / a) if a > 0 else 0.0
        rows.append((k, b, a, speedup))
    print(f"{'case':34s} {'before':>9s} {'after':>9s} {'speedup':>8s}")
    for k, b, a, s in rows:
        flag = "" if s >= 1.3 else (" " if s >= 1.0 else "  SLOWER")
        print(f"{k:34s} {b:9.3f} {a:9.3f} {s:7.2f}x{flag}")
    faster = [r for r in rows if r[3] >= 1.3]
    print(f"\n{len(faster)}/{len(rows)} 条达到 ≥30% 提升")
    if "--json" in argv:
        out = argv[argv.index("--json") + 1]
        json.dump(
            {
                "meta": {"before": meta_b, "after": meta_a},
                "rows": [
                    {"case": k, "before_ms": b, "after_ms": a, "speedup": s}
                    for k, b, a, s in rows
                ],
            },
            open(out, "w", encoding="utf-8"),
            ensure_ascii=False,
            indent=2,
        )
        print("written", out)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
