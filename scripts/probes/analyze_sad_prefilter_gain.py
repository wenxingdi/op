#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""analyze_sad_prefilter_gain.py —— 量化 SAD 级联预筛各层拒绝率，判断给 FindPicTh 加预筛是否值得。

背景
----
`FindPicExTh` 走的是四级流水：SIMD 整块积分图下界 → 2x2 块下界 → 4x4 块下界 → 精确 SAD；
`FindPicTh`（单结果 FindPic）只有一级：`real_match` 里的整块下界 + 精确 SAD。
所以 `find_pic_ex_multi8_sim090` 实测 −58.8%，而 `find_pic_miss` 几乎没动。

要回答的问题：在 miss 场景里，整块下界之后还剩多少位置要进 SAD？
- 若剩余比例极低（<2%），补 2x2/4x4 只会增加固定开销 → 不值得改。
- 若剩余比例可观（>10%），补预筛能线性削掉 SAD 时间 → 值得改。

方法
----
纯离线复算，不加载 DLL、不改库代码：
1. 用与 `Image::fromImage4` 逐位相同的灰度公式 (R*299+G*587+B*114+500)/1000 转灰度；
2. 建积分图（与 `record_sum` 同口径，多一行一列零边界）；
3. 对每个模板、每个扫描位置复算四层判据，统计存活数。

口径与库内实现严格一致：
- 整块下界：pass ⟺ |gray_norm - region_sum| <= slack，slack = gray_norm * (1 - sim)（double）
- 分块下界：lower_bound = Σ|tile_src_sum - tile_tpl_sum|，> maxErr 即拒；maxErr = int((1-sim)*gray_norm)
- 2x2 用 build_gray_sad_tiles 的切分（width/2、height/2），4x4 用 build_gray_sad_tiles4x4 的等比切分

用法
----
    python scripts/probes/analyze_sad_prefilter_gain.py
    python scripts/probes/analyze_sad_prefilter_gain.py --sims 1.0 0.95 0.9 0.8 --json out.json
"""

from __future__ import annotations

import argparse
import json
import os
import sys

import numpy as np
from PIL import Image

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
ASSETS = os.path.join(REPO, "workbench", "x64_acceptance_assets_v2")


def load_gray(path: str) -> np.ndarray:
    """按 Image::fromImage4 的整数公式转灰度（R299/G587/B114，四舍五入 +500）。"""
    im = Image.open(path).convert("RGB")
    arr = np.asarray(im, dtype=np.int32)
    r, g, b = arr[:, :, 0], arr[:, :, 1], arr[:, :, 2]
    return ((r * 299 + g * 587 + b * 114 + 500) // 1000).astype(np.int32)


def integral(gray: np.ndarray) -> np.ndarray:
    """多一行一列零边界的积分图，与 record_sum 同口径。"""
    h, w = gray.shape
    acc = np.zeros((h + 1, w + 1), dtype=np.int64)
    acc[1:, 1:] = gray.cumsum(axis=0).cumsum(axis=1)
    return acc


def region_sums(acc: np.ndarray, tw: int, th: int) -> np.ndarray:
    """所有 (y,x) 起点的 (th,tw) 区域和，形状 (H-th+1, W-tw+1)。"""
    return acc[th:, tw:] - acc[:-th, tw:] - acc[th:, :-tw] + acc[:-th, :-tw]


def tile_sums_2x2(gray: np.ndarray) -> list[tuple[int, int, int, int, int]]:
    """复刻 build_gray_sad_tiles：2x2，切分点在 w/2、h/2，返回 (x1,y1,x2,y2,sum)。"""
    h, w = gray.shape
    out = []
    if w >= 2 and h >= 2:
        xm, ym = w // 2, h // 2
        xs = [(0, xm), (xm, w)]
        ys = [(0, ym), (ym, h)]
        for y1, y2 in ys:
            for x1, x2 in xs:
                out.append((x1, y1, x2, y2, int(gray[y1:y2, x1:x2].sum())))
    elif w > 1:
        m = w // 2
        out.append((0, 0, m, h, int(gray[:, :m].sum())))
        out.append((m, 0, w, h, int(gray[:, m:].sum())))
    elif h > 1:
        m = h // 2
        out.append((0, 0, w, m, int(gray[:m, :].sum())))
        out.append((0, m, w, h, int(gray[m:, :].sum())))
    else:
        out.append((0, 0, w, h, int(gray.sum())))
    return out


def tile_sums_4x4(gray: np.ndarray) -> list[tuple[int, int, int, int, int]]:
    """复刻 build_gray_sad_tiles4x4：等比切分 w*i/4、h*i/4（整数截断）。"""
    h, w = gray.shape
    out = []
    if w < 4 or h < 4:
        return out
    for ty in range(4):
        y1 = int(h * ty / 4)
        y2 = int(h * (ty + 1) / 4)
        for tx in range(4):
            x1 = int(w * tx / 4)
            x2 = int(w * (tx + 1) / 4)
            out.append((x1, y1, x2, y2, int(gray[y1:y2, x1:x2].sum())))
    return out


def tile_diffs(acc: np.ndarray, tiles, tw: int, th: int) -> list[np.ndarray]:
    """每个分块 |源块和 - 模板块和|，形状 (H-th+1, W-tw+1)，int64。

    位置 (y,x) 上的分块 (x1,y1)-(x2,y2) 覆盖源图 [y+y1, y+y2) x [x+x1, x+x2)，
    y ∈ [0, H-th]、x ∈ [0, W-tw]，所以四个角的切片都从各自的 y1/y2/x1/x2 起算。
    """
    n_y = acc.shape[0] - th   # = H - th + 1
    n_x = acc.shape[1] - tw   # = W - tw + 1
    out = []
    for x1, y1, x2, y2, tsum in tiles:
        s = (acc[y2:y2 + n_y, x2:x2 + n_x] - acc[y1:y1 + n_y, x2:x2 + n_x]
             - acc[y2:y2 + n_y, x1:x1 + n_x] + acc[y1:y1 + n_y, x1:x1 + n_x])
        out.append(np.abs(s - tsum))
    return out


def cascade(alive: np.ndarray, diffs: list[np.ndarray], max_err: int) -> np.ndarray:
    """按库内 early-exit 语义累加下界：lower_bound > max_err 即淘汰。"""
    acc = np.zeros(alive.shape, dtype=np.int64)
    for d in diffs:
        acc[alive] += d[alive]
        alive = alive & (acc <= max_err)
        if not alive.any():
            break
    return alive


def analyze_pair(src_path: str, tpl_path: str, sims, sample_sad: int = 400, rng=None) -> dict:
    src = load_gray(src_path)
    tpl = load_gray(tpl_path)
    acc = integral(src)
    th, tw = tpl.shape
    H, W = src.shape
    if th > H or tw > W:
        return {"error": f"template {tw}x{th} larger than source {W}x{H}"}
    pos_total = (H - th + 1) * (W - tw + 1)
    gsum = int(tpl.sum())

    # 每个分块的模板和，一次算好
    t22 = tile_sums_2x2(tpl)
    t44 = tile_sums_4x4(tpl)

    res = {"template": os.path.basename(tpl_path), "tpl_wh": [tw, th], "positions": int(pos_total),
           "gray_norm": gsum, "sims": {}}

    block = region_sums(acc, tw, th)
    for sim in sims:
        slack = float(gsum) * (1.0 - sim)
        max_err = int((1.0 - sim) * gsum)
        s0 = np.abs(block - gsum) <= slack
        n0 = int(s0.sum())
        s1 = cascade(s0.copy(), tile_diffs(acc, t22, tw, th), max_err) if n0 else s0
        n1 = int(s1.sum())
        s2 = cascade(s1.copy(), tile_diffs(acc, t44, tw, th), max_err) if n1 else s1
        n2 = int(s2.sum())

        # 抽样确认这些位置过 4x4 后到精确 SAD 的命中率（命中=真的匹配）
        hits = None
        if n2 and sample_sad:
            idx = np.argwhere(s2)
            if len(idx) > sample_sad:
                pick = rng.choice(len(idx), sample_sad, replace=False)
                idx = idx[pick]
            hit = 0
            for y, x in idx:
                if int(np.abs(src[y:y + th, x:x + tw] - tpl).sum()) <= max_err:
                    hit += 1
            hits = {"sampled": int(len(idx)), "matched": int(hit)}

        res["sims"][f"{sim:g}"] = {
            "slack": round(slack, 3), "max_err": max_err,
            "stage0_pass": n0, "stage0_pct": round(100.0 * n0 / pos_total, 4),
            "after_2x2": n1, "after_2x2_pct": round(100.0 * n1 / pos_total, 4),
            "after_4x4": n2, "after_4x4_pct": round(100.0 * n2 / pos_total, 4),
            "tiles_2x2": len(t22), "tiles_4x4": len(t44),
            "sad_sample": hits,
        }
    return res


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--assets", default=ASSETS)
    ap.add_argument("--sims", nargs="+", type=float, default=[1.0, 0.95, 0.9, 0.8])
    ap.add_argument("--sources", nargs="+", default=["findpic_miss.bmp", "src_20261210.bmp"])
    ap.add_argument("--templates", default="t_20261210_{}.bmp")
    ap.add_argument("--count", type=int, default=8)
    ap.add_argument("--sample-sad", type=int, default=300)
    ap.add_argument("--json", default="")
    args = ap.parse_args()

    rng = np.random.default_rng(20261213)
    rows = []
    for sname in args.sources:
        spath = os.path.join(args.assets, sname)
        if not os.path.isfile(spath):
            print(f"[skip] {spath}")
            continue
        for i in range(args.count):
            tpath = os.path.join(args.assets, args.templates.format(i))
            if not os.path.isfile(tpath):
                continue
            r = analyze_pair(spath, tpath, args.sims, args.sample_sad, rng)
            r["source"] = sname
            rows.append(r)
            ts = r.get("tpl_wh")
            print(f"\n=== {sname}  x  {r['template']}  {ts[0]}x{ts[1]}  positions={r['positions']:,}  "
                  f"gray_norm={r['gray_norm']:,}")
            print(f"{'sim':>5} {'maxErr':>9} {'整块通过':>12} {'2x2后':>12} {'4x4后':>12} {'SAD抽样':>12}")
            for sim_key, v in r["sims"].items():
                sad = v["sad_sample"]
                sad_txt = f"{sad['matched']}/{sad['sampled']}" if sad else "-"
                print(f"{sim_key:>5} {v['max_err']:>9,} "
                      f"{v['stage0_pass']:>10,}({v['stage0_pct']:>6.2f}%) "
                      f"{v['after_2x2']:>10,}({v['after_2x2_pct']:>6.2f}%) "
                      f"{v['after_4x4']:>10,}({v['after_4x4_pct']:>6.2f}%) {sad_txt:>12}")

    # 汇总：各 sim 下 8 模板合计的存活比例（决定要不要加预筛）
    print("\n===== 汇总（8 模板合计，按 sim）=====")
    print(f"{'sim':>5} {'总位置':>14} {'整块通过%':>11} {'2x2后%':>9} {'4x4后%':>9} {'预筛可削 SAD%':>14}")
    summary = {}
    for sim in args.sims:
        key = f"{sim:g}"
        tot = s0 = s1 = s2 = 0
        for r in rows:
            v = r["sims"].get(key)
            if not v:
                continue
            tot += r["positions"]
            s0 += v["stage0_pass"]
            s1 += v["after_2x2"]
            s2 += v["after_4x4"]
        if not tot:
            continue
        summary[key] = {"positions": tot, "stage0": s0, "after_2x2": s1, "after_4x4": s2}
        cut = (s0 - s2) / s0 * 100 if s0 else 0.0
        print(f"{key:>5} {tot:>14,} {100.0*s0/tot:>10.3f}% {100.0*s1/tot:>8.3f}% "
              f"{100.0*s2/tot:>8.3f}% {cut:>13.2f}%")

    if args.json:
        with open(args.json, "w", encoding="utf-8") as f:
            json.dump({"rows": rows, "summary": summary}, f, ensure_ascii=False, indent=2)
        print(f"\n[written] {args.json}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
