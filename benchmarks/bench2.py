"""第二轮提效基准（bench2）——覆盖「所有算法类功能」，不限于找图/找字/OCR。

与 `bench.py`（第一轮）的关系：bench.py 只测 8 项（找图 3 + OCR + OpenCV 2 + 截图 + 找色），
本轮要覆盖**全部算法面**，所以另起一份，保留 bench.py 不动以便对照历史数据。

设计要点
1. **确定性**：能用内存图像句柄的一律用内存路径（同一份 BMP 素材逐位复现），
   只有天然依赖屏幕的（`cv_match_template` / `capture`）才走屏幕，并在名字里标 `_screen`。
2. 每个用例热身 2 次、取中位数，同时记录 p90 便于观察抖动。
3. 用例失败不中断整轮（记 `error` 字段），因为有些接口依赖字库/环境。
4. 结果落 `benchmarks/results_opt2_<tag>.json`，可直接和 baseline 相减算提升比。

用法：
    python benchmarks/bench2.py --dll build/nmake-x64-Release/libop/op_c_api_x64.dll --tag base
    python benchmarks/bench2.py ... --only find_pic,ocr --iter 20
"""
from __future__ import annotations

import argparse
import json
import os
import statistics
import struct
import sys
import time
import traceback
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "bindings" / "python"))
import op  # noqa: E402


def timeit(fn, iterations: int, warmup: int = 2):
    for _ in range(warmup):
        fn()
    samples = []
    for _ in range(iterations):
        t0 = time.perf_counter()
        fn()
        samples.append((time.perf_counter() - t0) * 1000.0)
    return {
        "median_ms": round(statistics.median(samples), 4),
        "min_ms": round(min(samples), 4),
        "p90_ms": round(sorted(samples)[max(0, int(len(samples) * 0.9) - 1)], 4),
        "n": len(samples),
    }


def make_bmp32(width: int, height: int, bgra: tuple[int, int, int, int], rect=None) -> bytes:
    row = bytes(bgra) * width
    pixels = bytearray(row * height)
    if rect is not None:
        x, y, rect_w, rect_h, color = rect
        if x < 0 or y < 0 or rect_w <= 0 or rect_h <= 0 or x + rect_w > width or y + rect_h > height:
            raise ValueError("BMP rectangle is out of bounds")
        span = bytes(color) * rect_w
        for py in range(y, y + rect_h):
            start = (py * width + x) * 4
            pixels[start : start + len(span)] = span
    file_header = struct.pack("<2sIHHI", b"BM", 54 + len(pixels), 0, 0, 54)
    dib_header = struct.pack("<IiiHHIIiiII", 40, width, -height, 1, 32, 0, len(pixels), 2835, 2835, 0, 0)
    return file_header + dib_header + pixels


class Bench:
    def __init__(self, args):
        self.args = args
        self.results: dict[str, dict] = {}
        self.only = [s.strip() for s in args.only.split(",") if s.strip()] if args.only else None

    def want(self, name: str) -> bool:
        return not self.only or any(k in name for k in self.only)

    def case(self, name: str, fn, iters: int | None = None, check=None):
        if not self.want(name):
            return
        n = iters or self.args.iter
        try:
            if check is not None:
                ok = check(fn())
                if not ok:
                    self.results[name] = {"error": "MISMATCH"}
                    print(f"  {name:<38} MISMATCH")
                    return
            self.results[name] = timeit(fn, n)
            r = self.results[name]
            print(f"  {name:<38} {r['median_ms']:10.4f} ms  (min {r['min_ms']:.4f})")
        except Exception as exc:  # noqa: BLE001
            self.results[name] = {"error": f"{type(exc).__name__}: {exc}"}
            print(f"  {name:<38} ERROR {type(exc).__name__}: {exc}")

    def run(self):
        a = self.args
        assets = Path(a.assets)
        manifest = json.loads(next(assets.glob("manifest_*.json")).read_text(encoding="utf-8"))
        tpls = manifest["templates"]
        boxes = manifest["boxes"]
        corpus = manifest.get("text_rows", [])
        o = op.Op(dll_path=a.dll)
        print("dll:", a.dll)
        src = o.load_image_bmp(manifest["src"])
        text_src = o.load_image_bmp(manifest["text_src"])
        assert src and text_src, "素材句柄加载失败"
        W, H = 1600, 900

        # ---------- 字库 ----------
        dict_entries = 0
        try:
            o.set_dict(0, a.dict)
            o.use_dict(0)
            dict_entries = o.get_dict_count(0)
        except Exception as exc:  # noqa: BLE001
            print("dict load failed:", exc)
        print("dict entries:", dict_entries)

        # ---------- 1. 找图 ----------
        first = tpls[0]
        eight = "|".join(tpls)
        bx = boxes[0]

        def chk_hit(r):
            return r and r[0] == 0 and r[1] == bx["x"] and r[2] == bx["y"]

        self.case(
            "find_pic_single_mem",
            lambda: o.find_pic_from_mem(src, 0, 0, W, H, first, "000000", 0.9),
            check=chk_hit,
        )
        self.case(
            "find_pic_multi8_mem",
            lambda: o.find_pic_from_mem(src, 0, 0, W, H, eight, "000000", 0.9),
        )
        self.case(
            "find_pic_ex_multi8_mem",
            lambda: o.find_pic_ex_from_mem(src, 0, 0, W, H, eight, "000000", 0.9),
            iters=max(4, a.iter // 3),
        )

        # ---------- 2. 找色 / 多点找色 ----------
        self.case(
            "find_color_mem",
            lambda: o.find_color_from_mem(src, 0, 0, W, H, "FF0000-101010", 0.9, 0),
        )
        if self.want("find_multi_color_mem"):
            multi_bmp = bytearray(make_bmp32(W, H, (0, 0, 0, 255)))
            multi_bmp[54 + ((H - 1) * W + W - 2) * 4 : 54 + ((H - 1) * W + W - 2) * 4 + 4] = bytes(
                (0, 0, 255, 255)
            )
            multi_bmp[54 + ((H - 1) * W + W - 1) * 4 : 54 + ((H - 1) * W + W - 1) * 4 + 4] = bytes(
                (0, 255, 0, 255)
            )
            multi = o.load_image_bmp(bytes(multi_bmp))
            assert multi, "multi-color benchmark BMP load failed"
            try:
                self.case(
                    "find_multi_color_mem",
                    lambda: o.find_multi_color_from_mem(
                        multi, 0, 0, W, H, "FF0000", "1|0|00FF00", 1.0, 0
                    ),
                    check=lambda result: result == (1, W - 2, H - 1),
                )
            finally:
                o.free_image(multi)

        if self.want("find_color_block_ex_"):
            nohit = o.load_image_bmp(make_bmp32(W, H, (0, 0, 0, 255)))
            sparse = o.load_image_bmp(
                make_bmp32(W, H, (0, 0, 0, 255), (800, 400, 20, 20, (255, 255, 255, 255)))
            )
            dense = o.load_image_bmp(make_bmp32(W, H, (255, 255, 255, 255)))
            assert nohit and sparse and dense, "FindColorBlockEx benchmark BMP load failed"
            try:
                self.case(
                    "find_color_block_ex_full_scan_nohit",
                    lambda: o.find_color_block_ex_from_mem(nohit, 0, 0, W, H, "FFFFFF", 1.0, 1, 20, 20),
                    iters=max(3, a.iter // 3),
                    check=lambda result: result == "",
                )
                self.case(
                    "find_color_block_ex_full_scan_single_hit",
                    lambda: o.find_color_block_ex_from_mem(sparse, 0, 0, W, H, "FFFFFF", 1.0, 400, 20, 20),
                    iters=max(3, a.iter // 3),
                    check=lambda result: result == "800,400",
                )
                self.case(
                    "find_color_block_ex_dense_early_stop",
                    lambda: o.find_color_block_ex_from_mem(dense, 0, 0, W, H, "FFFFFF", 1.0, 400, 20, 20),
                    iters=max(3, a.iter // 3),
                    check=lambda result: len(result.split("|")) == 1800 and result.startswith("0,0|"),
                )
            finally:
                o.free_image(nohit)
                o.free_image(sparse)
                o.free_image(dense)

        # ---------- 3. 找字 / OCR（点阵字库）----------
        targets = json.dumps(corpus[:8], ensure_ascii=False) if corpus else "[]"
        self.case(
            "find_str_mem_dict",
            lambda: o.find_str_mem(text_src, targets, 0.9),
            iters=max(4, a.iter // 3),
        )
        self.case(
            "ocr_dict_mem",
            lambda: o.ocr_from_mem_ex2(text_src, 0, 0, 0, 0, "", 0.9),
            iters=max(3, a.iter // 4),
        )
        # 免字库 ONNX 引擎（彩色原图直识别）
        self.case(
            "ocr_onnx_mem",
            lambda: o.ocr_from_mem_ex2(text_src, 0, 0, 0, 0, "FFFFFF-101010", 0.7),
            iters=max(3, a.iter // 4),
        )

        # ---------- 4. OpenCV 句柄运算 ----------
        info = o.cv_info(o.cv_from_buffer(b"\x00" * (W * H * 4), W, H, 4))
        self.case(
            "cv_from_buffer_1600x900",
            lambda: o.cv_from_buffer(b"\x00" * (W * H * 4), W, H, 4),
            iters=max(4, a.iter // 3),
        )
        h_img = o.cv_imread(manifest["src"])
        if h_img:

            def _resize():
                h2 = o.cv_resize_h(h_img, 800, 450)
                o.cv_release(h2)
                return h2

            self.case("cv_resize_h_1600x900", _resize)

            def _thresh():
                h2 = o.cv_threshold_h(h_img, 128, 255, 0)
                o.cv_release(h2)
                return h2

            self.case("cv_threshold_h_1600x900", _thresh)

            def _cvt():
                h2 = o.cv_cvt_color_h(h_img, 11)  # COLOR_BGR2GRAY
                o.cv_release(h2)
                return h2

            self.case("cv_cvt_color_h_1600x900", _cvt)
            self.case("cv_min_max_loc_h_1600x900", lambda: o.cv_min_max_loc_h(h_img))

            def _split_merge():
                parts = o.cv_split_h(h_img)
                m = o.cv_merge_h(parts)
                for p in parts:
                    o.cv_release(p)
                o.cv_release(m)
                return m

            self.case("cv_split_merge_1600x900", _split_merge, iters=max(4, a.iter // 3))
            o.cv_release(h_img)
        self.case("cv_imread_bmp_1600x900", lambda: o.cv_release(o.cv_imread(manifest["src"])))

        # ---------- 5. OpenCV 找图（含截图）----------
        try:
            o.cv_load_template("bench", first)
            self.case(
                "cv_match_template_screen",
                lambda: o.cv_match_template(0, 0, 1366, 768, "bench", 0.9, 0, 0, 0, 0),
                iters=max(4, a.iter // 4),
            )
            self.case(
                "capture_screen_bmp",
                lambda: o.capture(0, 0, 1366, 768, str(assets / "_cap2.bmp")),
                iters=max(4, a.iter // 4),
            )
        except Exception as exc:  # noqa: BLE001
            print("cv bench skipped:", exc)

        # ---------- 6. 内存搜索 ----------
        try:
            base = 0
            size = 0
            try:
                base = int(o.get_module_base_addr("op_c_api_x64.dll"), 16)
            except Exception:  # noqa: BLE001
                pass
            try:
                size = int(o.get_module_size("op_c_api_x64.dll"))
            except Exception:  # noqa: BLE001
                pass
            if not base or not size:  # 兜底：从模块清单里找
                mods = json.loads(o.get_module_info_list(0)).get("modules", [])
                for m in mods:
                    if m.get("name", "").lower() == "op_c_api_x64.dll":
                        base = int(m["base"], 16)
                        size = int(m["size"])
                        break
            assert base and size, "自己进程里找不到 op_c_api_x64.dll"
            rng = f"{base:X}-{base + size:X}"
            # 不存在的 16 字节特征 → 必须扫满整个模块（~60MB）
            self.case(
                "find_string_scan_60mb",
                lambda: o.find_string(rng, "OP2_BENCH_NONEXISTENT_PATTERN_ZZZ", 0, 1, 0, 0),
                iters=max(3, a.iter // 5),
            )
        except Exception as exc:  # noqa: BLE001
            print("memory bench skipped:", exc)

        # ---------- 7. 窗口枚举 ----------
        self.case(
            "enum_window_super_all",
            lambda: o.enum_window_super("visible=0", 0, 0),
            iters=max(5, a.iter // 3),
        )
        self.case(
            "enum_window_by_process_id_self",
            lambda: o.enum_window_by_process_id(os.getpid(), "", ""),
            iters=max(5, a.iter // 3),
        )

        out = {
            "tag": a.tag,
            "dll": a.dll,
            "iter": a.iter,
            "dict_entries": dict_entries,
            "assets_seed": manifest.get("seed"),
            "results": self.results,
        }
        dest = Path(a.out) if a.out else ROOT / "benchmarks" / f"results_opt2_{a.tag}.json"
        dest.write_text(json.dumps(out, ensure_ascii=False, indent=2), encoding="utf-8")
        print("->", dest)


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dll", required=True)
    ap.add_argument("--assets", default=str(ROOT / "benchmarks" / "assets"))
    ap.add_argument(
        "--dict", default=str(ROOT / "workbench" / "tmp" / "op_dict_large_mem.dict")
    )
    ap.add_argument("--iter", type=int, default=15)
    ap.add_argument("--tag", default="run")
    ap.add_argument("--out", default="")
    ap.add_argument("--only", default="")
    a = ap.parse_args()
    b = Bench(a)
    try:
        b.run()
    except Exception:  # noqa: BLE001
        traceback.print_exc()
        raise


if __name__ == "__main__":
    main()
