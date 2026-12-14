"""同进程 A/B 交替测量 find_pic 家族（灰度+积分图 SIMD 化前后）。

为什么必须交替：跨进程单侧测量会被 CPU 频率状态带偏（历史上同代码两次测出 2.5× 差）。
把 before/after 两个 op_c_api_x64.dll 同时加载，按 ABAB 交替跑，逐轮取比值再取中位数。

用法（cwd = 仓库根）：
  python scripts/probes/bench_graysum_ab.py \
      --a workbench/tmp/op_c_api_before_perf4.dll --b build/nmake-x64-Release/libop/op_c_api_x64.dll \
      --out workbench/tmp/bench_graysum_ab.json
"""

import argparse
import json
import statistics
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "bindings" / "python"))
import op  # noqa: E402

W, H = 1600, 900


def med_ms(fn, expected, label, iterations, warmup=2):
    def checked_call():
        value = fn()
        if value != expected:
            raise RuntimeError(f"{label}: expected {expected!r}, got {value!r}")
        return value

    for _ in range(warmup):
        checked_call()
    s = []
    for _ in range(iterations):
        t0 = time.perf_counter()
        checked_call()
        elapsed = (time.perf_counter() - t0) * 1000.0
        s.append(elapsed)
    return statistics.median(s)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--a", required=True, type=Path)
    ap.add_argument("--b", required=True, type=Path)
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("--rounds", type=int, default=9)
    ap.add_argument("--iter", dest="iterations", type=int, default=9)
    ap.add_argument("--assets", default=str(ROOT / "benchmarks" / "assets"))
    args = ap.parse_args()

    assets = Path(args.assets)
    man = json.loads(next(assets.glob("manifest_*.json")).read_text(encoding="utf-8"))
    tpls = [str(Path(p).resolve()) for p in man["templates"]]
    pic_path = str(Path(man["text_src"]).resolve())  # 纹理图：8 个色块模板全 miss
    one, eight = tpls[0], "|".join(tpls)

    sides = {}
    for side, dll in (("a", args.a.resolve()), ("b", args.b.resolve())):
        o = op.Op(dll_path=str(dll))
        if not o.set_display_input("pic:" + pic_path):
            raise RuntimeError(f"{side}: set_display_input(pic:) failed for {pic_path}")
        sides[side] = o

    # 每个用例：(名字, 调用方式, 判据) —— 判据保证两边真的在算同一件事
    # text_src intentionally contains no template blocks, so every case is a
    # deterministic miss.  Check the public result on warmup and every timed
    # call; otherwise one side could fail early and appear artificially fast.
    cases = [
        ("find_pic_fixed_only", lambda o: o.find_pic(0, 0, W, H, "", "000000", 0.9), (-1, -1, -1)),
        ("find_pic_1tpl_miss", lambda o: o.find_pic(0, 0, W, H, one, "000000", 0.9), (-1, -1, -1)),
        ("find_pic_8tpl_miss", lambda o: o.find_pic(0, 0, W, H, eight, "000000", 0.9), (-1, -1, -1)),
        ("find_pic_ex_8tpl", lambda o: o.find_pic_ex(0, 0, W, H, eight, "000000", 0.9), ""),
    ]

    report = {"a": str(args.a.resolve()), "b": str(args.b.resolve()),
              "size": f"{W}x{H}", "rounds": args.rounds, "iterations": args.iterations, "cases": {}}

    print(f"size={W}x{H} rounds={args.rounds} iter={args.iterations}")
    print(f"{'case':<22} {'A(ms)':>9} {'B(ms)':>9} {'B/A':>8}  逐轮比值")
    for name, fn, expected in cases:
        ta, tb = [], []
        ratios = []
        for _ in range(args.rounds):
            ma = med_ms(lambda: fn(sides["a"]), expected, f"A/{name}", args.iterations)
            mb = med_ms(lambda: fn(sides["b"]), expected, f"B/{name}", args.iterations)
            ta.append(ma)
            tb.append(mb)
            ratios.append(mb / ma if ma > 0 else 0.0)
        A, B = statistics.median(ta), statistics.median(tb)
        r = statistics.median(ratios)
        report["cases"][name] = {"a_ms": round(A, 4), "b_ms": round(B, 4),
                                 "ratio_median": round(r, 4),
                                 "delta_pct": round((r - 1) * 100, 2),
                                 "ratios": [round(x, 3) for x in ratios]}
        print(f"{name:<22} {A:>9.3f} {B:>9.3f} {r:>8.3f}  "
              + " ".join(f"{x:.2f}" for x in ratios))

    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")
    print(f"-> {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
