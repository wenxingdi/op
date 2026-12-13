"""找色系列（FindColor / FindColorEx / GetColorNum）大尺寸耗时测量。

验收基准里的找色用例只在 512x256 的小图上跑，绝对耗时 < 0.31ms，
无法判断 1600x900 全屏场景的量级与 FindColor/FindColorEx 之间的差距。
本探针直接构造 1600x900 内存图，分别测：

  miss      全图无命中（必须扫完）
  hit_last  唯一命中点在最后一像素（行主序 dir=0 最坏情况）

每个用例跑 N 次取中位数，输出 JSON 便于前后对比。

用法（cwd = 仓库根）：
  python scripts/probes/bench_findcolor_scale.py --dll bin/x64/op_c_api_x64.dll \
      --out workbench/bench_findcolor_scale.json
"""

import argparse
import ctypes as C
import json
import os
import statistics
import struct
import time
from pathlib import Path

W, H = 1600, 900
# BGRA 背景：B=0x7F G=0x33 R=0x22 A=0xFF  ->  对外 RGB hex "22337F"
BG = (0x7F, 0x33, 0x22, 0xFF)
HIT_RGB = "E13752"
MISS_RGB = "01FE7D"


def bmp32(width, height, pixels):
    row = width * 4
    data = bytearray()
    data += b"BM" + struct.pack("<IHHI", 54 + len(pixels), 0, 0, 54)
    data += struct.pack("<IiiHHIIiiII", 40, width, height, 1, 32, 0, len(pixels), 2835, 2835, 0, 0)
    data += pixels
    assert len(data) == 54 + row * height
    return bytes(data)


def make_image(hit_at=None, hit_points=(), hit_rgb=HIT_RGB):
    px = bytearray(bytes(BG) * (W * H))
    r, g, b = (int(hit_rgb[i:i + 2], 16) for i in (0, 2, 4))
    marks = list(hit_points) + ([hit_at] if hit_at is not None else [])
    for x, y in marks:
        # BMP 正高度 = bottom-up：图像第 y 行落在数组第 H-1-y 行
        pos = ((H - 1 - y) * W + x) * 4
        px[pos:pos + 4] = bytes((b, g, r, 0xFF))
    return bmp32(W, H, px)


# 每个 dir 的"最坏命中点"：扫描序最后一个才轮到的角。四角各放一种颜色，
# 查对应颜色就只有该点命中，等价于各 dir 单独一张单点图。
CORNERS = [
    # (dir, rgb, (x, y), 说明)
    (0, "E13752", (W - 1, H - 1), "y↑x↑ 扫到最后"),
    (1, "52E137", (W - 1, 0), "y↓x↑ 扫到最后"),
    (2, "3752E1", (0, H - 1), "y↑x↓ 扫到最后"),
    (3, "E1D752", (0, 0), "y↓x↓ 扫到最后"),
]


def make_corners_image():
    px = bytearray(bytes(BG) * (W * H))
    for _dir, rgb, (x, y), _note in CORNERS:
        r, g, b = (int(rgb[i:i + 2], 16) for i in (0, 2, 4))
        pos = ((H - 1 - y) * W + x) * 4
        px[pos:pos + 4] = bytes((b, g, r, 0xFF))
    return bmp32(W, H, px)


class Lib:
    def __init__(self, path):
        self.directory = os.add_dll_directory(str(path.parent))
        self.lib = C.WinDLL(str(path), winmode=0x1100)
        pointer, integer, wide, real = C.c_void_p, C.c_int, C.c_wchar_p, C.c_double
        int_pointer = C.POINTER(integer)

        def bind(name, result, *arguments):
            fn = getattr(self.lib, name)
            fn.restype, fn.argtypes = result, list(arguments)
            return fn

        self.create = bind("OpCreate", pointer)
        self.destroy = bind("OpDestroy", None, pointer)
        self.load = bind("OpLoadImageBmp", wide, pointer, pointer, integer)
        self.free = bind("OpFreeImage", integer, pointer, wide)
        image_args = (pointer, wide, integer, integer, integer, integer)
        self.color = bind("OpFindColorFromMem", integer, *image_args, wide, real, integer,
                          int_pointer, int_pointer)
        self.color_ex = bind("OpFindColorExFromMem", wide, *image_args, wide, real, integer)
        self.count = bind("OpGetColorNumFromMem", integer, *image_args, wide, real)
        self.handle = self.create()
        if not self.handle:
            raise RuntimeError("OpCreate failed")

    def close(self):
        self.destroy(self.handle)


def bench(fn, iterations, warmup=3):
    for _ in range(warmup):
        fn()
    samples = []
    for _ in range(iterations):
        start = time.perf_counter()
        fn()
        samples.append((time.perf_counter() - start) * 1000.0)
    return {"median_ms": statistics.median(samples), "min_ms": min(samples),
            "max_ms": max(samples), "samples": samples}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--dll", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--iter", dest="iterations", type=int, default=15)
    args = parser.parse_args()

    lib = Lib(args.dll.resolve())
    report = {"dll": str(args.dll.resolve()), "size": f"{W}x{H}",
              "iterations": args.iterations, "results": {}}
    try:
        # 场景 -> (图, {dir: 目标色})
        # miss：全图无命中，四个 dir 扫的像素数完全相同，最能干净对比各方向的开销。
        # hit_worst：四角各一种颜色，每个 dir 只查"自己最后才扫到的那个角"，都是最坏情况。
        corners = {d: rgb for d, rgb, _pt, _n in CORNERS}
        corners_xy = {d: pt for d, _rgb, pt, _n in CORNERS}
        cases = {
            "miss": (make_image(), {d: MISS_RGB for d in (0, 1, 2, 3)}),
            "hit_worst": (make_corners_image(), corners),
        }
        for name, (data, targets) in cases.items():
            buf = C.create_string_buffer(data)
            image = lib.load(lib.handle, buf, len(data))
            if not image:
                raise RuntimeError("OpLoadImageBmp failed: " + name)
            try:
                x, y = C.c_int(-999), C.c_int(-999)
                entry = {}
                for d in (0, 1, 2, 3):
                    target = targets[d]
                    entry[f"find_color_dir{d}"] = bench(
                        lambda t=target, dd=d: lib.color(lib.handle, image, 0, 0, 0, 0, t, 1.0, dd,
                                                         C.byref(x), C.byref(y)), args.iterations)
                # 结果自检：miss 断言 0；hit_worst 每个 dir 必须命中自己那个角
                for d in (0, 1, 2, 3):
                    target = targets[d]
                    ret = lib.color(lib.handle, image, 0, 0, 0, 0, target, 1.0, d,
                                    C.byref(x), C.byref(y))
                    if name == "miss":
                        assert ret == 0, f"miss case dir={d} returned hit"
                    else:
                        assert ret == 1 and (x.value, y.value) == corners_xy[d], \
                            f"hit_worst dir={d} wrong coords {x.value},{y.value} != {corners_xy[d]}"
                if name == "miss":
                    assert lib.count(lib.handle, image, 0, 0, 0, 0, targets[0], 1.0) == 0, \
                        "miss count != 0"
                report["results"][name] = entry
            finally:
                lib.free(lib.handle, image)
    finally:
        lib.close()

    for name, entry in report["results"].items():
        line = "  ".join(f"{k}={v['median_ms']:.3f}" for k, v in entry.items())
        print(f"{name:10s} {line}")
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print("ok:", args.out)


if __name__ == "__main__":
    main()
