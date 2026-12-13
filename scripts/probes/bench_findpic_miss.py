"""多模板 find_pic 的「全 miss」线性度 —— 判断 A 方向（多模板一次扫描）到底有多少空间。

为什么必须测全 miss：`FindPic` 是「首个命中即停」，multi8 在命中场景下谁先中谁停，
耗时和模板数**不成正比**（实测 8 模板 2.42ms 甚至快过单模板 2.68ms）。
只有全 miss 才会把「每模板整图扫一遍」的成本完整暴露出来 —— 那才是 A 要吃掉的部分。

用法（cwd = 仓库根，需先跑 benchmarks/gen_assets.py）：
  python scripts/probes/bench_findpic_miss.py --dll bin/x64/op_c_api_x64.dll --rounds 7
"""

import argparse
import statistics
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "bindings" / "python"))
import op  # noqa: E402

W, H = 1600, 900


def timeit(fn, iterations, warmup=2):
    for _ in range(warmup):
        fn()
    s = []
    for _ in range(iterations):
        t0 = time.perf_counter()
        fn()
        s.append((time.perf_counter() - t0) * 1000.0)
    return statistics.median(s), min(s)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dll", required=True)
    ap.add_argument("--assets", default=str(ROOT / "benchmarks" / "assets"))
    ap.add_argument("--rounds", type=int, default=7)
    ap.add_argument("--iter", dest="iterations", type=int, default=11)
    args = ap.parse_args()

    assets = Path(args.assets)
    manifest = __import__("json").loads(
        next(assets.glob("manifest_*.json")).read_text(encoding="utf-8"))
    tpls = [str(Path(p).resolve()) for p in manifest["templates"]]

    o = op.Op(dll_path=args.dll)
    # 底图用文字图：纹理丰富（不会像纯色图那样被灰度下界秒拒），且 8 个色块模板肯定不在里面
    src = o.load_image_bmp(manifest["text_src"])
    assert src, "文字素材加载失败"

    print(f"dll: {args.dll}")
    print(f"底图 = text_{manifest['seed']}.bmp（{W}x{H}，8 个色块模板全 miss）\n")
    print("模板数  find_pic        find_pic_ex     (ms, 中位数)")
    print("------  -------------  -------------")

    rows = []
    for n in (1, 2, 4, 8):
        sub = tpls[:n]
        pics = "|".join(sub)
        m1, min1 = timeit(lambda: o.find_pic_from_mem(src, 0, 0, W, H, pics, "000000", 0.9),
                          args.iterations)
        m2, min2 = timeit(lambda: o.find_pic_ex_from_mem(src, 0, 0, W, H, pics, "000000", 0.9),
                          max(3, args.iterations // 2))
        rows.append((n, m1, m2))
        print(f"{n:>6}  {m1:>13.3f}  {m2:>13.3f}")

    base1 = rows[0][1]
    base8 = rows[-1][1]
    print("\n线性度（相对 1 模板）:")
    for n, m1, m2 in rows:
        print(f"  n={n}: find_pic {m1 / base1:>5.2f}x   find_pic_ex {m2 / rows[0][2]:>5.2f}x")

    # 合并扫描的理论上界：带宽/预筛部分只付一次，剩下的模板判定仍要付
    print(f"\n8 模板全 miss: find_pic {base8:.3f} ms = {base8 / base1:.1f}x 单模板")
    print("  ⇒ 若能把「整图遍历」合并成一遍（模板判定仍逐个试），")
    print(f"     理论下限约 = 模板判定成本 + 1 遍遍历；实测 1 模板 {base1:.3f} ms 已含 1 遍遍历，")
    print(f"     故乐观估计 8 模板可降到 {base1:.2f}~{base1 * 1.5:.2f} ms"
          f"（省 {100 * (1 - base1 * 1.5 / base8):.0f}%（乐观）~{100 * (1 - base1 * 2.5 / base8):.0f}%（保守））")
    return 0


if __name__ == "__main__":
    sys.exit(main())
