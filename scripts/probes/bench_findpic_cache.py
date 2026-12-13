"""找图灰度/积分图缓存（perf5）的真实收益 —— 同一张源图上连续找图的第 1 次 vs 之后。

原理：缓存命中即跳过 `build_gray_and_sum`（1600x900 约 1.1ms，占单模板 find_pic 的 63%）。
所以「第 1 次」（未命中，要建）与「第 2..N 次」（命中，不建）的差值就是缓存吃掉的那部分，
差值 **不随模板数变化**（扫描成本两者都付），这也是判断"缓存是否真的生效"的第二判据
（第一判据是单测里的 _gs_hits/_gs_misses 计数器）。

口径说明：
  - 只测 img: 内存版（`find_pic_from_mem`）。屏幕模式下每次截屏都会推进源图代次，
    缓存按设计永不命中，收益为 0 —— 这是语义决定的，不是缺陷。
  - 首次调用还要算上模板缓存（files2mats）的冷启动，故第 1 次偏高；为把两部分分开，
    额外跑一轮「预热后仍强制未命中」的场景：每次换一个新句柄（像素完全相同）→ 每轮都重建。

用法（cwd = 仓库根，需先跑 benchmarks/gen_assets.py）：
  python scripts/probes/bench_findpic_cache.py --dll build/nmake-x64-Release/libop/op_c_api_x64.dll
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


def med(samples):
    return statistics.median(samples)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dll", required=True)
    ap.add_argument("--assets", default=str(ROOT / "benchmarks" / "assets"))
    ap.add_argument("--rounds", type=int, default=9, help="命中场景的采样次数（不含第 1 次）")
    ap.add_argument("--templates", type=int, default=1, help="单次搜索的模板数（1 或 8）")
    args = ap.parse_args()

    assets = Path(args.assets)
    manifest = json.loads(next(assets.glob("manifest_*.json")).read_text(encoding="utf-8"))
    tpls = [str(Path(p).resolve()) for p in manifest["templates"]][: args.templates]
    pics = "|".join(tpls)

    o = op.Op(dll_path=args.dll)
    src = o.load_image_bmp(manifest["text_src"])
    assert src, "底图加载失败"

    # 暖机：把模板文件缓存（files2mats）也预热掉，避免把冷启动算进第 1 次
    o.find_pic_from_mem(src, 0, 0, W, H, pics, "000000", 0.9)

    # 场景 A：同一句柄连续找 → 第 1 次重建，之后全命中
    miss_s = []
    hit_s = []
    for _ in range(3):  # 三轮，每轮用一个新句柄开头，得到 3 个"未命中"样本
        h = o.load_image_bmp(manifest["text_src"])
        t0 = time.perf_counter()
        o.find_pic_from_mem(h, 0, 0, W, H, pics, "000000", 0.9)
        miss_s.append((time.perf_counter() - t0) * 1000.0)
        for _ in range(3):  # 先跑掉前几次（句柄刚建，页未全热）
            o.find_pic_from_mem(h, 0, 0, W, H, pics, "000000", 0.9)
        for _ in range(args.rounds):
            t0 = time.perf_counter()
            o.find_pic_from_mem(h, 0, 0, W, H, pics, "000000", 0.9)
            hit_s.append((time.perf_counter() - t0) * 1000.0)
        o.free_image(h)

    # 场景 B：每次换新句柄（像素相同，但源图身份变了 → 必然重建），用于对照
    cold_s = []
    for _ in range(args.rounds):
        h = o.load_image_bmp(manifest["text_src"])
        t0 = time.perf_counter()
        o.find_pic_from_mem(h, 0, 0, W, H, pics, "000000", 0.9)
        cold_s.append((time.perf_counter() - t0) * 1000.0)
        o.free_image(h)

    m_miss, m_hit, m_cold = med(miss_s), med(hit_s), med(cold_s)
    print(f"dll: {args.dll}")
    print(f"底图 {W}x{H}，模板 {args.templates} 个，全部 miss（最坏扫描）\n")
    print(f"同句柄第 1 次（未命中，含建图）  {m_miss:>7.3f} ms")
    print(f"同句柄第 2..N 次（命中，跳过建图）{m_hit:>7.3f} ms")
    print(f"每轮新句柄（必重建，对照）      {m_cold:>7.3f} ms")
    print(f"\n缓存收益（第1次 - 命中）= {m_miss - m_hit:>6.3f} ms，"
          f"重复调用省 {100.0 * (m_miss - m_hit) / m_miss:>5.1f}%")
    print(f"跨句柄对照（必重建 - 命中）  = {m_cold - m_hit:>6.3f} ms（≈ 单次 build_gray_and_sum）")
    print("\n注意：屏幕模式（绑定窗口截屏找图）每次截屏都推进源图代次 ⇒ 命中率恒为 0，收益为 0；")
    print("      本缓存只对「同一张图/同一个 img: 句柄连续搜索」的写法有效。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
