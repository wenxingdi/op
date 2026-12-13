"""同进程 A/B 交替测量找色系列（排除跨进程 CPU 状态漂移）。

把 before/after 两个 op_c_api_x64.dll 同时加载，按 ABAB 交替跑同一用例，
逐轮取比值再取中位数——单侧绝对值受频率影响，但同轮内的相对值稳定。

用法（cwd = 仓库根）：
  python scripts/probes/bench_findcolor_ab.py --a workbench/op_c_api_x64_before_findcolor.dll \
      --b bin/x64/op_c_api_x64.dll --out workbench/bench_findcolor_ab.json
"""

import argparse
import ctypes as C
import json
import statistics
import struct
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from bench_findcolor_scale import HIT_RGB, MISS_RGB, W, H, Lib, make_image  # noqa: E402


def bench(fn, iterations, warmup=3):
    for _ in range(warmup):
        fn()
    samples = []
    for _ in range(iterations):
        start = time.perf_counter()
        fn()
        samples.append((time.perf_counter() - start) * 1000.0)
    return samples


def prepare(lib, data):
    buf = C.create_string_buffer(data)
    image = lib.load(lib.handle, buf, len(data))
    if not image:
        raise RuntimeError("OpLoadImageBmp failed")
    return buf, image


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--a", required=True, type=Path)
    parser.add_argument("--b", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--rounds", type=int, default=7)
    parser.add_argument("--iter", dest="iterations", type=int, default=9)
    args = parser.parse_args()

    libs = {"a": Lib(args.a.resolve()), "b": Lib(args.b.resolve())}
    report = {"a": str(args.a.resolve()), "b": str(args.b.resolve()),
              "size": f"{W}x{H}", "rounds": args.rounds, "iterations": args.iterations,
              "cases": {}}
    try:
        images = {}
        keep = []
        for name, data in (("miss", make_image()), ("hit_last", make_image(hit_at=(W - 1, H - 1)))):
            buf, image = prepare(libs["a"], data)
            keep.append(buf)
            images[("a", name)] = image
            buf, image = prepare(libs["b"], data)
            keep.append(buf)
            images[("b", name)] = image
        report["images_kept"] = len(keep)

        def calls(side, case, image, target):
            lib = libs[side]
            x, y = C.c_int(-999), C.c_int(-999)
            h = lib.handle
            return {
                "find_color_dir0": lambda: lib.color(h, image, 0, 0, 0, 0, target, 1.0, 0,
                                                     C.byref(x), C.byref(y)),
                "find_color_ex_dir0": lambda: lib.color_ex(h, image, 0, 0, 0, 0, target, 1.0, 0),
                "color_count": lambda: lib.count(h, image, 0, 0, 0, 0, target, 1.0),
            }

        # 结果自检：两侧输出必须一致（坐标 / 计数）
        for case in ("miss", "hit_last"):
            target = MISS_RGB if case == "miss" else HIT_RGB
            outs = {}
            for side in ("a", "b"):
                image = images[(side, case)]
                x, y = C.c_int(-999), C.c_int(-999)
                lib = libs[side]
                res = lib.color(lib.handle, image, 0, 0, 0, 0, target, 1.0, 0,
                                C.byref(x), C.byref(y))
                cnt = lib.count(lib.handle, image, 0, 0, 0, 0, target, 1.0)
                ex = lib.color_ex(lib.handle, image, 0, 0, 0, 0, target, 1.0, 0)
                outs[side] = (res, x.value, y.value, cnt, ex)
            if outs["a"] != outs["b"]:
                raise AssertionError(f"{case}: A/B outputs differ {outs['a']} vs {outs['b']}")
            report.setdefault("outputs", {})[case] = list(outs["a"])

        names = ("find_color_dir0", "find_color_ex_dir0", "color_count")
        for case in ("miss", "hit_last"):
            target = MISS_RGB if case == "miss" else HIT_RGB
            for name in names:
                ratios = []
                raws = {"a": [], "b": []}
                for round_index in range(args.rounds):
                    order = ("a", "b") if round_index % 2 == 0 else ("b", "a")
                    per = {}
                    for side in order:
                        fn = calls(side, case, images[(side, case)], target)[name]
                        per[side] = statistics.median(bench(fn, args.iterations))
                        raws[side].append(per[side])
                    ratios.append(per["b"] / per["a"])
                key = f"{case}.{name}"
                report["cases"][key] = {"a_median_ms": statistics.median(raws["a"]),
                                        "b_median_ms": statistics.median(raws["b"]),
                                        "paired_ratios_b_over_a": ratios,
                                        "median_ratio": statistics.median(ratios),
                                        "delta_pct": 100 * (statistics.median(ratios) - 1)}
    finally:
        for lib in libs.values():
            lib.close()

    for key, value in report["cases"].items():
        print(f"{key:28s} a={value['a_median_ms']:7.3f} b={value['b_median_ms']:7.3f} "
              f"ratio={value['median_ratio']:.3f} ({value['delta_pct']:+.1f}%)")
    print("outputs:", report.get("outputs"))
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print("ok:", args.out)


if __name__ == "__main__":
    main()
