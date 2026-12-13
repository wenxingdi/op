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


def make_image(hit_at=None, hit_points=()):
    px = bytearray(bytes(BG) * (W * H))
    r, g, b = (int(HIT_RGB[i:i + 2], 16) for i in (0, 2, 4))
    marks = list(hit_points) + ([hit_at] if hit_at is not None else [])
    for x, y in marks:
        # BMP 正高度 = bottom-up：图像第 y 行落在数组第 H-1-y 行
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
        cases = {
            # 全图无命中：必须扫完整个图像
            "miss": make_image(),
            # 唯一命中在最后一个像素（行主序最坏情况）
            "hit_last": make_image(hit_at=(W - 1, H - 1)),
        }
        for name, data in cases.items():
            buf = C.create_string_buffer(data)
            image = lib.load(lib.handle, buf, len(data))
            if not image:
                raise RuntimeError("OpLoadImageBmp failed: " + name)
            try:
                target = MISS_RGB if name == "miss" else HIT_RGB
                x, y = C.c_int(-999), C.c_int(-999)
                entry = {}
                entry["find_color_dir0"] = bench(
                    lambda: lib.color(lib.handle, image, 0, 0, 0, 0, target, 1.0, 0,
                                      C.byref(x), C.byref(y)), args.iterations)
                entry["find_color_dir3"] = bench(
                    lambda: lib.color(lib.handle, image, 0, 0, 0, 0, target, 1.0, 3,
                                      C.byref(x), C.byref(y)), args.iterations)
                entry["find_color_ex_dir0"] = bench(
                    lambda: lib.color_ex(lib.handle, image, 0, 0, 0, 0, target, 1.0, 0),
                    args.iterations)
                entry["color_count"] = bench(
                    lambda: lib.count(lib.handle, image, 0, 0, 0, 0, target, 1.0),
                    args.iterations)
                # 结果自检：命中断言坐标，miss 断言 0
                if name == "miss":
                    assert lib.color(lib.handle, image, 0, 0, 0, 0, target, 1.0, 0,
                                     C.byref(x), C.byref(y)) == 0, "miss case returned hit"
                    assert lib.count(lib.handle, image, 0, 0, 0, 0, target, 1.0) == 0, "miss count != 0"
                else:
                    assert lib.color(lib.handle, image, 0, 0, 0, 0, target, 1.0, 0,
                                     C.byref(x), C.byref(y)) == 1 and (x.value, y.value) == (W - 1, H - 1), \
                        f"hit_last wrong coords {x.value},{y.value}"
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
