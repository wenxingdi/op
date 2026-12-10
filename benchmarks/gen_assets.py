"""生成带随机性的基准素材（找图 / OCR）。

为什么自己造素材：本机没有成套的"客户机真实截图 + 配套字库"素材，且真实截图内容固定、
容易被"针对某张图调参"骗过。这里用固定随机种子生成可复现但随机性足够的素材：
每张图里至少有一个模板是**真的存在**的（必须命中），其余是干扰噪声。

用法：
    python benchmarks/gen_assets.py --out benchmarks/assets --seed 20261210
产出：
    assets/src_<seed>.bmp        1600x900 噪声+色块底图
    assets/t_<seed>_<i>.bmp      8 个模板（i=0 在最右下，故意让"从左到右扫描"付出最大代价）
    assets/text_<seed>.bmp       文字图（随机字体/字号/颜色/坐标）
    assets/manifest_<seed>.json  真实位置、随机种子、字体等，供 bench 校验"是否找对"
"""
from __future__ import annotations

import argparse
import json
import random
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

FONTS = [
    (r"C:\Windows\Fonts\consola.ttf", "Consolas"),
    (r"C:\Windows\Fonts\arial.ttf", "Arial"),
    (r"C:\Windows\Fonts\tahoma.ttf", "Tahoma"),
    (r"C:\Windows\Fonts\verdana.ttf", "Verdana"),
]
WORDS = ["OPTest", "abc123", "XYZ", "Hello", "passport", "20261210", "中文测试", "level42"]


def _clutter(draw: ImageDraw.ImageDraw, w: int, h: int, rnd: random.Random) -> None:
    """铺满随机色块/线条/噪点，让灰度前景不单调（单调背景会让匹配"太容易"）。"""
    for _ in range(600):
        x0, y0 = rnd.randrange(w), rnd.randrange(h)
        x1, y1 = x0 + rnd.randrange(4, 90), y0 + rnd.randrange(4, 90)
        draw.rectangle([x0, y0, x1, y1], fill=(rnd.randrange(256), rnd.randrange(256), rnd.randrange(256)))
    for _ in range(200):
        x0, y0 = rnd.randrange(w), rnd.randrange(h)
        draw.line([x0, y0, x0 + rnd.randrange(-120, 120), y0 + rnd.randrange(-120, 120)],
                  fill=(rnd.randrange(256), rnd.randrange(256), rnd.randrange(256)), width=rnd.randrange(1, 4))


def gen_findpic(out: Path, seed: int) -> dict:
    rnd = random.Random(seed)
    W, H = 1600, 900
    img = Image.new("RGB", (W, H), (rnd.randrange(256), rnd.randrange(256), rnd.randrange(256)))
    _clutter(ImageDraw.Draw(img), W, H, rnd)

    # 在图上画 8 个"标志物"（纯色圆/方，比周围噪声更容易稳定命中），再把它们裁成模板
    boxes = []
    for i in range(8):
        tw, th = rnd.randrange(24, 72), rnd.randrange(24, 72)
        # 第 0 个放最右下（扫描最坏情况）
        if i == 0:
            x, y = W - tw - rnd.randrange(4, 20), H - th - rnd.randrange(4, 20)
        else:
            x, y = rnd.randrange(0, W - tw), rnd.randrange(0, H - th)
        d = ImageDraw.Draw(img)
        color = (rnd.randrange(256), rnd.randrange(256), rnd.randrange(256))
        if i % 2:
            d.ellipse([x, y, x + tw, y + th], fill=color, outline=(0, 0, 0))
        else:
            d.rectangle([x, y, x + tw, y + th], fill=color, outline=(0, 0, 0), width=2)
        tpl = img.crop((x, y, x + tw, y + th))
        tpl.save(out / f"t_{seed}_{i}.bmp")
        boxes.append({"index": i, "x": x, "y": y, "w": tw, "h": th})

    src = out / f"src_{seed}.bmp"
    img.save(src)
    return {"src": str(src), "templates": [str(out / f"t_{seed}_{i}.bmp") for i in range(8)], "boxes": boxes}


def gen_text(out: Path, seed: int) -> dict:
    rnd = random.Random(seed + 7)
    W, H = 1200, 600
    img = Image.new("RGB", (W, H), (255, 255, 255))
    d = ImageDraw.Draw(img)
    paths = []
    for row in range(8):
        font_path, _name = FONTS[row % len(FONTS)]
        size = rnd.choice([14, 16, 18, 20, 24, 28])
        font = ImageFont.truetype(font_path, size)
        y = 20 + row * 68
        x = 20
        for _ in range(2):
            word = rnd.choice(WORDS)
            color = (rnd.randrange(0, 160), rnd.randrange(0, 160), rnd.randrange(0, 160))
            d.text((x, y), word, font=font, fill=color)
            paths.append({"text": word, "font": font_path, "size": size, "x": x, "y": y})
            x += rnd.randrange(120, 320)
    src = out / f"text_{seed}.bmp"
    img.save(src)
    return {"text_src": str(src), "words": paths}


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="benchmarks/assets")
    ap.add_argument("--seed", type=int, default=20261210)
    a = ap.parse_args()
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    man = {"seed": a.seed}
    man.update(gen_findpic(out, a.seed))
    man.update(gen_text(out, a.seed))
    (out / f"manifest_{a.seed}.json").write_text(json.dumps(man, ensure_ascii=False, indent=2), encoding="utf-8")
    print(f"assets -> {out} (seed={a.seed}), templates={len(man['templates'])}, text rows={len(man['words'])}")


if __name__ == "__main__":
    main()
