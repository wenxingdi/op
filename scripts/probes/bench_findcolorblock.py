"""FindColorBlock（找色块·单点结果）耗时测量。

验收基准只覆盖 FindColor / FindColorEx / GetColorNum / FindMultiColor，找色块系列
一直没有基准。FindColorBlock 走 `mem:` 显示输入（C API 没有 *FromMem 变体），
构造 1600x900 内存位图后直接调用。

用例：
  miss       纯背景 + 不存在的颜色  → binary 全 0，窗口判据永不达标，必须扫完整个图像
  hit_last   仅右下角一个命中像素，窗口 1x1 / count=1 → 扫描序最后一个窗口才命中

用法（cwd = 仓库根）：
  python scripts/probes/bench_findcolorblock.py --dll bin/x64/op_c_api_x64.dll \
      --out workbench/bench_findcolorblock.json
"""

import argparse
import ctypes as C
import json
import os
import statistics
import time
from pathlib import Path

W, H = 1600, 900
BG = (0x7F, 0x33, 0x22, 0xFF)   # B,G,R,A
MISS_RGB = "01FE7D"
HIT_RGB = "E13752"


def bmp32(width, height, pixels):
    import struct
    data = bytearray()
    data += b"BM" + struct.pack("<IHHI", 54 + len(pixels), 0, 0, 54)
    data += struct.pack("<IiiHHIIiiII", 40, width, height, 1, 32, 0, len(pixels), 2835, 2835, 0, 0)
    data += pixels
    return bytes(data)


def make_image(hit_at=None):
    px = bytearray(bytes(BG) * (W * H))
    if hit_at is not None:
        x, y = hit_at
        r, g, b = (int(HIT_RGB[i:i + 2], 16) for i in (0, 2, 4))
        pos = ((H - 1 - y) * W + x) * 4   # BMP 正高度 = bottom-up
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
        self.set_display = bind("OpSetDisplayInput", integer, pointer, wide)
        self.block = bind("OpFindColorBlock", integer, pointer, integer, integer, integer, integer,
                          wide, real, integer, integer, integer, int_pointer, int_pointer)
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
    return samples


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--dll", required=True, type=Path, help="B 侧（改后）")
    parser.add_argument("--a", type=Path, help="给定时做同进程 ABAB 交替对比（A = 改前）")
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--iter", dest="iterations", type=int, default=11)
    parser.add_argument("--rounds", type=int, default=9)
    args = parser.parse_args()

    lib = Lib(args.dll.resolve())
    report = {"dll": str(args.dll.resolve()), "size": f"{W}x{H}",
              "iterations": args.iterations, "rounds": args.rounds, "results": {}}
    keep = []
    try:
        cases = {
            "miss": (make_image(), MISS_RGB, 8, 8, 1, 0, (-1, -1)),
            "hit_last": (make_image(hit_at=(W - 1, H - 1)), HIT_RGB, 1, 1, 1, 1, (W - 1, H - 1)),
            # count = 窗口像素数 ⇒ 纯色图上第一个窗口即达标，窗口扫描几乎为零。
            # 用它和 miss 的差值就能拆出「bgr2binary 全图二值化」的固定成本。
            "first_hit": (make_image(), "22337F", 8, 8, 64, 1, (0, 0)),
        }
        # 每侧各自的 handle；display input 是 per-handle 状态，只保留最后一张图，
        # 所以必须「设图 → 立即测量」成对进行，不能先全部设图再统一测量。
        sides = {"b": lib}
        if args.a:
            sides["a"] = Lib(args.a.resolve())

        def setup_case(side, name, spec):
            # display input 是 per-handle 状态，跨 case 会被覆盖 ⇒ 每个 case 各设一次。
            # 轮内不要再调用（重建 5.7MB buffer + set_display 的开销会淹没被测代码）。
            _data, color, bh, bw, count, _r, _xy = spec
            handle_lib = sides[side]
            buf = C.create_string_buffer(_data)
            keep.append(buf)
            address = C.cast(buf, C.c_void_p).value
            # ⚠ ROI 必须给显式尺寸：全 0 会被 requestCapture 当成空区域直接拒绝，
            # 于是 binary 空、一切返回 0（假绿）。测试用例也是传 (0,0,width,height)。
            ret = handle_lib.set_display(handle_lib.handle, f"mem:{address}")
            if ret != 1:
                raise RuntimeError(f"OpSetDisplayInput failed for {name}/{side}: {ret}")
            x, y = C.c_int(-999), C.c_int(-999)
            fn = (lambda: handle_lib.block(handle_lib.handle, 0, 0, W, H, color, 1.0, count,
                                           bh, bw, C.byref(x), C.byref(y)))
            return fn, (x, y)

        for name, spec in cases.items():
            entry = {}
            fns = {}
            for side in sides:
                fns[side] = setup_case(side, name, spec)
            for side in sides:
                fn, (x, y) = fns[side]
                got_ret = fn()
                assert got_ret == spec[5], f"{name}/{side}: ret {got_ret} != {spec[5]}"
                assert (x.value, y.value) == spec[6], \
                    f"{name}/{side}: xy {(x.value, y.value)} != {spec[6]}"
                entry[f"{side}_median_ms"] = statistics.median(bench(fn, args.iterations))
                entry[f"{side}_verify"] = [got_ret, x.value, y.value]
            if "a" in sides:
                ratios = []
                for round_index in range(args.rounds):
                    order = ("a", "b") if round_index % 2 == 0 else ("b", "a")
                    per = {}
                    for side in order:
                        per[side] = statistics.median(bench(fns[side][0], args.iterations))
                    ratios.append(per["b"] / per["a"])
                entry["paired_ratios_b_over_a"] = ratios
                entry["median_ratio"] = statistics.median(ratios)
                entry["delta_pct"] = 100 * (statistics.median(ratios) - 1)
            report["results"][name] = entry
    finally:
        for handle_lib in list(sides.values()):
            handle_lib.close()

    for name, value in report["results"].items():
        line = f"{name:10s}"
        for side in ("a", "b"):
            if f"{side}_median_ms" in value:
                line += f" {side}={value[f'{side}_median_ms']:7.3f}"
        if "delta_pct" in value:
            line += f" ratio={value['median_ratio']:.3f} ({value['delta_pct']:+.1f}%)"
        print(line)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print("ok:", args.out)


if __name__ == "__main__":
    main()
