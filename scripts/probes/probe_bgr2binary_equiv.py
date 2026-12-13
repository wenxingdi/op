"""bgr2binary 逐像素等价性验证（SSE2 快路径 vs 逐像素标量）。

bgr2binary 把源图按颜色描述二值化成 0/1 图，是 FindColorBlock / FindColorBlockEx /
OCR 二值化的公共底座。为了验证 SSE2 改写没有改变任何像素，
用 `OpGetBinaryPreview` 直接取二值图文本（`.`/`#` 逐像素），
在两个 DLL 上分别跑同一张图 + 同一颜色串，逐字符比对。

覆盖点（都是为了打 SIMD 路径的边界）：
  - 宽度 1/2/3（不足一个 4 像素块，全走标量尾部）
  - 宽度 5/7/13/257（4 的倍数 + 余数 1/3，块循环 + 尾部标量都要对）
  - 颜色数 1/2/3/8（走 SSE2）与 9/12（超过 8 条 → 标量兜底）
  - sim=1.0（隐式偏色 0）、sim=0.93（隐式偏色非 0）、显式偏色 `-202020`
  - alpha 通道随机：IN_RANGE 不判 alpha，SIMD 侧靠 df.alpha=0xFF 恒通过

用法（cwd = 仓库根）：
  python scripts/probes/probe_bgr2binary_equiv.py \
      --a workbench/op_c_api_x64_before_bgr2binary.dll --dll bin/x64/op_c_api_x64.dll
"""

import argparse
import ctypes as C
import json
import os
import random
import struct
from pathlib import Path

SIZES = [(1, 1), (2, 3), (3, 5), (4, 4), (5, 7), (7, 9), (8, 13), (13, 17),
         (16, 9), (64, 37), (257, 11)]
COLOR_COUNTS = [1, 2, 3, 8, 9, 12]


def bmp32_topdown(width, height, pixels):
    """Top-down（负高度）BMP：行序与数组一致，mem: 显示输入可直接用。"""
    data = bytearray()
    data += b"BM" + struct.pack("<IHHI", 54 + len(pixels), 0, 0, 54)
    data += struct.pack("<IiiHHIIiiII", 40, width, -height, 1, 32, 0, len(pixels),
                        2835, 2835, 0, 0)
    data += pixels
    return bytes(data)


def random_pixels(width, height, seed):
    """随机 BGRA：三通道全随机（命中/不命中都有），alpha 也随机以验证它不参与判据。"""
    rng = random.Random(seed)
    return bytearray(rng.getrandbits(8) for _ in range(width * height * 4))


def build_color_string(pixels, count, with_explicit_df, seed):
    """构造 `RRGGBB[-DDDDDD]|...` 颜色串。

    前一半颜色取自图中**真实像素**（保证一定有命中，否则全背景用例凑数、
    等价性验证退化成只测「不误判」而不测「不遗漏」），后一半取随机值做干扰色。
    """
    rng = random.Random(seed + 7919)
    pixel_count = len(pixels) // 4
    parts = []
    for k in range(count):
        if k % 2 == 0:
            base = rng.randrange(pixel_count) * 4
            b, g, r = pixels[base], pixels[base + 1], pixels[base + 2]
        else:
            b, g, r = rng.getrandbits(8), rng.getrandbits(8), rng.getrandbits(8)
        rgb = "%02X%02X%02X" % (r, g, b)
        if with_explicit_df:
            rgb += "-%02X%02X%02X" % (rng.randrange(0, 0x40), rng.randrange(0, 0x40),
                                      rng.randrange(0, 0x40))
        parts.append(rgb)
    return "|".join(parts)


class Lib:
    def __init__(self, path):
        self.directory = os.add_dll_directory(str(path.parent))
        self.lib = C.WinDLL(str(path), winmode=0x1100)
        pointer, integer, wide, real = C.c_void_p, C.c_int, C.c_wchar_p, C.c_double

        def bind(name, result, *arguments):
            fn = getattr(self.lib, name)
            fn.restype, fn.argtypes = result, list(arguments)
            return fn

        self.create = bind("OpCreate", pointer)
        self.destroy = bind("OpDestroy", None, pointer)
        self.set_display = bind("OpSetDisplayInput", integer, pointer, wide)
        self.preview = bind("OpGetBinaryPreview", wide, pointer, integer, integer, integer,
                            integer, wide, real, C.POINTER(integer))
        self.handle = self.create()
        if not self.handle:
            raise RuntimeError("OpCreate failed")

    def close(self):
        self.destroy(self.handle)


def preview_of(lib, width, height, data, color, sim):
    """返回 (ret, 二值图文本)；display input 是 per-handle 单张状态，必须设图后立即取。"""
    buf = C.create_string_buffer(data)
    address = C.cast(buf, C.c_void_p).value
    if lib.set_display(lib.handle, f"mem:{address}") != 1:
        raise RuntimeError("OpSetDisplayInput failed")
    ret = C.c_int(-999)
    text = lib.preview(lib.handle, 0, 0, width, height, color, sim, C.byref(ret))
    return ret.value, text


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--a", required=True, type=Path, help="改动前的 DLL")
    parser.add_argument("--dll", required=True, type=Path, help="改动后的 DLL")
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()

    lib_a = Lib(args.a.resolve())
    lib_b = Lib(args.dll.resolve())
    report = {"a": str(args.a.resolve()), "b": str(args.dll.resolve()),
              "checks": 0, "mismatches": [], "hit_stats": {"zero": 0, "partial": 0, "full": 0}}
    keep = []
    try:
        for width, height in SIZES:
            # 随机噪声图 + 纯色图各跑一遍：前者覆盖「部分命中」，后者覆盖「全命中」
            # （全命中是 SIMD 掩码 4 位全 1、且块内 4 个像素都要写回的最坏写路径）
            for name, pixels in (
                ("random", random_pixels(width, height, seed=width * 131 + height * 17)),
                ("solid", bytearray(bytes((0x40, 0x80, 0xC0, 0xFF)) * (width * height))),
            ):
                for count in COLOR_COUNTS:
                    keep.append(pixels)
                    for sim, explicit in ((1.0, False), (0.93, False), (1.0, True)):
                        color = build_color_string(pixels, count, explicit,
                                                   seed=width + height + count + len(name))
                        data = bmp32_topdown(width, height, pixels)
                        keep.append(data)
                        ra, ta = preview_of(lib_a, width, height, data, color, sim)
                        rb, tb = preview_of(lib_b, width, height, data, color, sim)
                        report["checks"] += 1
                        # 记录命中像素分布，防止「全背景」用例凑数让等价性验证变空转
                        total = width * height
                        bucket = "zero" if ra == 0 else ("full" if ra >= total else "partial")
                        report["hit_stats"][bucket] += 1
                        if (ra, ta) != (rb, tb):
                            # 只记录首个差异位置，避免报告爆掉
                            first = next((i for i in range(min(len(ta or ""), len(tb or "")))
                                          if ta[i] != tb[i]), -1)
                            report["mismatches"].append({
                                "size": [width, height], "pattern": name, "colors": count,
                                "sim": sim, "explicit_df": explicit, "ret": [ra, rb],
                                "len": [len(ta or ""), len(tb or "")], "first_diff": first,
                            })
    finally:
        lib_a.close()
        lib_b.close()

    print(f"checks={report['checks']} mismatches={len(report['mismatches'])}")
    for item in report["mismatches"][:10]:
        print("  MISMATCH", json.dumps(item, ensure_ascii=False))
    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")
        print("ok:", args.out)
    return 1 if report["mismatches"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
