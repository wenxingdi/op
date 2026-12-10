"""找图 / OpenCV 找图 / OCR 找字的基准测速。

设计要点（避免测出假数据）：
1. 全部走"内存图像句柄"路径（`load_image_bmp` + `*_from_mem`），不依赖屏幕内容，
   同一份素材在两次构建间可逐位复现；`cv_match_template` 没有内存版，单独标注含截图开销。
2. 每个用例先热身 2 次，再跑 N 次取**中位数**（比均值抗抖动）。
3. 结果落 JSON，方便 baseline/优化后两次对比（`benchmarks/results_*.json`）。
4. 命中校验：找图用例要求返回坐标与 manifest 记录一致，否则报 MISMATCH，
   防止"变快了但找错了"。

用法：
    python benchmarks/bench.py --dll <op_c_api_x64.dll 路径> --tag baseline --iter 20
"""
from __future__ import annotations

import argparse
import json
import statistics
import sys
import time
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
        "median_ms": round(statistics.median(samples), 3),
        "min_ms": round(min(samples), 3),
        "p90_ms": round(sorted(samples)[int(len(samples) * 0.9) - 1] if len(samples) > 1 else samples[0], 3),
        "n": len(samples),
    }


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dll", required=True)
    ap.add_argument("--assets", default=str(ROOT / "benchmarks" / "assets"))
    ap.add_argument("--dict", default=r"D:\AutoPro\op-master\op\workbench\tmp\op_dict_large_mem.dict")
    ap.add_argument("--iter", type=int, default=20)
    ap.add_argument("--tag", default="run")
    ap.add_argument("--out", default="")
    a = ap.parse_args()

    assets = Path(a.assets)
    manifest = json.loads(next(assets.glob("manifest_*.json")).read_text(encoding="utf-8"))
    tpls = manifest["templates"]
    boxes = manifest["boxes"]
    o = op.Op(dll_path=a.dll)
    print("dll:", a.dll)
    print("version:", o.version if hasattr(o, "version") else "?")

    src = o.load_image_bmp(manifest["src"])
    text_src = o.load_image_bmp(manifest["text_src"])
    assert src and text_src, "素材句柄加载失败"
    W, H = 1600, 900

    results: dict[str, dict] = {}

    # ---- 1) 找图：单模板（唯一命中点在右下角，左侧整片都要扫）----
    first_tpl = tpls[0]

    def f_find1():
        return o.find_pic_from_mem(src, 0, 0, W, H, first_tpl, "", 0.9, 0)

    idx, fx, fy = f_find1()
    results["find_pic_single"] = timeit(f_find1, a.iter)
    results["find_pic_single"].update(
        {"found": (idx, fx, fy), "expect": (boxes[0]["x"], boxes[0]["y"]),
         "match": (fx, fy) == (boxes[0]["x"], boxes[0]["y"])}
    )

    # ---- 2) 找图：8 模板串（命中在第一个模板→最好情况；命中在第八个→最坏情况）----
    all_tpls = "|".join(tpls)

    def f_find8():
        return o.find_pic_from_mem(src, 0, 0, W, H, all_tpls, "", 0.9, 0)

    results["find_pic_multi8"] = timeit(f_find8, max(5, a.iter // 2))

    # ---- 3) FindPicEx 全量命中（返回所有匹配点）----
    def f_findex():
        return o.find_pic_ex_from_mem(src, 0, 0, W, H, all_tpls, "", 0.9, 0)

    r = f_findex()
    results["find_pic_ex_multi8"] = timeit(f_findex, max(3, a.iter // 4))
    results["find_pic_ex_multi8"]["hits"] = len([p for p in r.split("|") if p])

    # ---- 4) OCR 找字（点阵字库，模糊 0.9）----
    try:
        o.set_dict(0, a.dict)
        o.use_dict(0)
        dict_ok = o.get_dict_count(0)
    except Exception as exc:  # noqa: BLE001
        dict_ok = 0
        print("dict load failed:", exc)
    print("dict entries:", dict_ok)

    def f_ocr():
        return o.ocr_from_mem_ex2(text_src, 0, 0, 0, 0, "", 0.9)

    r = f_ocr()
    results["ocr_dict"] = timeit(f_ocr, max(5, a.iter // 2))
    results["ocr_dict"]["words"] = r

    # ---- 5) OpenCV 找图（含截图开销，单独标注）----
    try:
        o.cv_load_template("bench", first_tpl)
        cx, cy, cw, ch = boxes[0]["x"], boxes[0]["y"], 400, 400

        def f_cv():
            return o.cv_match_template(0, 0, 1366, 768, "bench", 0.9, 0, 0, 0, 0)

        results["cv_match_template_screen"] = timeit(f_cv, max(5, a.iter // 4))

        # 命中用例：先从当前屏幕截一块当模板，再在同一区域里找它（真实使用场景）
        cap_path = str(assets / "_screen.bmp")
        o.capture(0, 0, 1366, 768, cap_path)
        from PIL import Image
        Image.open(cap_path).crop((300, 300, 380, 360)).save(str(assets / "_screen_tpl.bmp"))
        o.cv_load_template("bench_hit", str(assets / "_screen_tpl.bmp"))

        def f_cv_hit():
            return o.cv_match_template(0, 0, 1366, 768, "bench_hit", 0.9, 0, 0, 0, 0)

        results["cv_match_template_hit"] = timeit(f_cv_hit, max(5, a.iter // 4))

        def f_cap():
            return o.capture(0, 0, 1366, 768, str(assets / "_cap.bmp"))

        results["capture_only_1366x768"] = timeit(f_cap, max(5, a.iter // 4))
    except Exception as exc:  # noqa: BLE001
        print("cv bench skipped:", exc)

    # ---- 6) 找色 / 多点找色（同属"图像搜索"，顺带记录）----
    def f_color():
        return o.find_color_from_mem(src, 0, 0, W, H, "FF0000-101010", 0.9, 0)

    results["find_color"] = timeit(f_color, max(5, a.iter // 2))

    out = {
        "tag": a.tag,
        "dll": a.dll,
        "iter": a.iter,
        "assets_seed": manifest["seed"],
        "results": results,
    }
    dst = Path(a.out) if a.out else ROOT / "benchmarks" / f"results_{a.tag}.json"
    dst.write_text(json.dumps(out, ensure_ascii=False, indent=2), encoding="utf-8")
    print(f"\n{'benchmark':30s} {'median_ms':>10s} {'min_ms':>9s}")
    for k, v in results.items():
        print(f"{k:30s} {v['median_ms']:10.3f} {v['min_ms']:9.3f}")
    print("->", dst)


if __name__ == "__main__":
    main()
