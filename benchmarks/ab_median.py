"""ab_median.py —— 多次 bench2 结果取每用例 median 的中位数，再算 A/B 提升。

单次 bench2 的 `--iter 40` 在部分微秒级用例上仍有 10~20% 抖动，
所以两侧各取 3 次跑批、每用例取「中位数的中位数」再相减，比单次更稳。

用法：
    python workbench/opt2/ab_median.py BEFORE1.json BEFORE2.json BEFORE3.json -- AFTER1.json AFTER2.json AFTER3.json
"""

import json
import statistics
import sys


def load_many(paths):
    per_case = {}
    for p in paths:
        r = json.load(open(p, encoding="utf-8"))["results"]
        for k, v in r.items():
            per_case.setdefault(k, []).append(v["median_ms"])
    return {k: statistics.median(v) for k, v in per_case.items()}


def main():
    argv = sys.argv[1:]
    split = argv.index("--")
    before = load_many(argv[:split])
    after = load_many(argv[split + 1 :])
    rows = []
    for k in before:
        if k not in after or before[k] <= 0:
            continue
        b, a = before[k], after[k]
        gain = (b - a) / b * 100.0
        if gain >= 50:
            verdict = "✅ 达 50%"
        elif gain >= 30:
            verdict = "✅ 达 30%"
        elif gain > 10:
            verdict = "△ 部分"
        elif gain < -5:
            verdict = "⚠ 回退"
        else:
            verdict = "— 持平"
        rows.append((gain, "| `%s` | %.4f | %.4f | **%+.1f%%** | %s |" % (k, b, a, gain, verdict)))
    rows.sort(key=lambda t: -t[0])
    print("| 用例 | 前 median (ms) | 后 median (ms) | 提升 | 判定 |")
    print("|---|---:|---:|---:|---|")
    for _, line in rows:
        print(line)
    print()
    n50 = sum(1 for g, _ in rows if g >= 50)
    n30 = sum(1 for g, _ in rows if 30 <= g < 50)
    n10 = sum(1 for g, _ in rows if 10 <= g < 30)
    print(
        "统计（%d 项）：≥50%% %d 项 ／ 30~50%% %d 项 ／ 10~30%% %d 项" % (len(rows), n50, n30, n10)
    )


if __name__ == "__main__":
    main()
