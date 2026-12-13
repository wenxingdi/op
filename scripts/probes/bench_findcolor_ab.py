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
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from bench_findcolor_scale import (  # noqa: E402
    CORNERS, H, MISS_RGB, W, Lib, make_corners_image, make_image)

DIRS = (0, 1, 2, 3)


def bench(fn, iterations, warmup=3):
    for _ in range(warmup):
        fn()
    samples = []
    for _ in range(iterations):
        start = time.perf_counter()
        fn()
        samples.append((time.perf_counter() - start) * 1000.0)
    return samples


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--a", required=True, type=Path)
    parser.add_argument("--b", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--rounds", type=int, default=9)
    parser.add_argument("--iter", dest="iterations", type=int, default=9)
    args = parser.parse_args()

    libs = {"a": Lib(args.a.resolve()), "b": Lib(args.b.resolve())}
    report = {"a": str(args.a.resolve()), "b": str(args.b.resolve()),
              "size": f"{W}x{H}", "rounds": args.rounds, "iterations": args.iterations,
              "cases": {}, "outputs": {}}
    keep = []
    try:
        corners = {d: rgb for d, rgb, _pt, _n in CORNERS}
        corners_xy = {d: pt for d, _rgb, pt, _n in CORNERS}
        scenes = {
            "miss": (make_image(), {d: MISS_RGB for d in DIRS}),
            "hit_worst": (make_corners_image(), corners),
        }
        images = {}
        for scene, (data, _targets) in scenes.items():
            for side in ("a", "b"):
                buf = C.create_string_buffer(data)
                keep.append(buf)
                image = libs[side].load(libs[side].handle, buf, len(data))
                if not image:
                    raise RuntimeError(f"OpLoadImageBmp failed: {scene}/{side}")
                images[(side, scene)] = image

        # 结果自检：两侧输出必须一致（返回值 + 坐标 + 计数）
        for scene, (_data, targets) in scenes.items():
            for d in DIRS:
                outs = {}
                for side in ("a", "b"):
                    lib, image = libs[side], images[(side, scene)]
                    x, y = C.c_int(-999), C.c_int(-999)
                    ret = lib.color(lib.handle, image, 0, 0, 0, 0, targets[d], 1.0, d,
                                    C.byref(x), C.byref(y))
                    cnt = lib.count(lib.handle, image, 0, 0, 0, 0, targets[d], 1.0)
                    outs[side] = (ret, x.value, y.value, cnt)
                if outs["a"] != outs["b"]:
                    raise AssertionError(f"{scene}/dir{d}: A/B outputs differ "
                                         f"{outs['a']} vs {outs['b']}")
                if scene == "hit_worst":
                    assert outs["a"][:3] == (1, *corners_xy[d]), \
                        f"{scene}/dir{d} wrong hit {outs['a'][:3]} != {(1, *corners_xy[d])}"
                report["outputs"][f"{scene}_dir{d}"] = list(outs["a"])

        for scene, (_data, targets) in scenes.items():
            for d in DIRS:
                ratios = []
                raws = {"a": [], "b": []}
                for round_index in range(args.rounds):
                    order = ("a", "b") if round_index % 2 == 0 else ("b", "a")
                    per = {}
                    for side in order:
                        lib, image = libs[side], images[(side, scene)]
                        x, y = C.c_int(-999), C.c_int(-999)
                        fn = (lambda lib=lib, image=image, t=targets[d], dd=d:
                              lib.color(lib.handle, image, 0, 0, 0, 0, t, 1.0, dd,
                                        C.byref(x), C.byref(y)))
                        per[side] = statistics.median(bench(fn, args.iterations))
                        raws[side].append(per[side])
                    ratios.append(per["b"] / per["a"])
                key = f"{scene}.find_color_dir{d}"
                report["cases"][key] = {
                    "a_median_ms": statistics.median(raws["a"]),
                    "b_median_ms": statistics.median(raws["b"]),
                    "paired_ratios_b_over_a": ratios,
                    "median_ratio": statistics.median(ratios),
                    "delta_pct": 100 * (statistics.median(ratios) - 1)}
    finally:
        for lib in libs.values():
            lib.close()

    for key, value in report["cases"].items():
        print(f"{key:30s} a={value['a_median_ms']:7.3f} b={value['b_median_ms']:7.3f} "
              f"ratio={value['median_ratio']:.3f} ({value['delta_pct']:+.1f}%)")
    print("outputs:", report["outputs"])
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print("ok:", args.out)


if __name__ == "__main__":
    main()
