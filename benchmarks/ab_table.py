"""ab_table.py —— 由 bench2 两份结果 json 生成 A/B 对比 markdown 表。

用法：python workbench/opt2/ab_table.py benchmarks/results_opt2_r2_BEFORE.json benchmarks/results_opt2_r2_AFTER.json
"""

import json
import sys


def load(path):
    return json.load(open(path, encoding="utf-8"))["results"]


def main():
    before, after = load(sys.argv[1]), load(sys.argv[2])
    print("| 用例 | 前 median (ms) | 后 median (ms) | 提升 | 判定 |")
    print("|---|---:|---:|---:|---|")
    rows = []
    for k in before:
        if k not in after:
            continue
        b, a = before[k]["median_ms"], after[k]["median_ms"]
        if b <= 0:
            continue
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
        rows.append((gain, "| `%s` | %.3f | %.3f | **%+.1f%%** | %s |" % (k, b, a, gain, verdict)))
    rows.sort(key=lambda t: -t[0])
    for _, line in rows:
        print(line)
    print()
    n50 = sum(1 for g, _ in rows if g >= 50)
    n30 = sum(1 for g, _ in rows if 30 <= g < 50)
    print("统计：%d 项 ≥50%%，%d 项 30~50%%，共 %d 项参与对比" % (n50, n30, len(rows)))


if __name__ == "__main__":
    main()
