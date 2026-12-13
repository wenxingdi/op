"""批 A–F 新增 81 个 C API 的端到端覆盖矩阵生成器。

对每个 API 回答三个问题：
  1. 谁调用了它（gtest 用例级 / Python 探针文件级）
  2. 调的是 C API 裸名（`OpFoo`）还是 Op 门面方法（`.Foo(` / `->Foo(`）
  3. 有没有调用证据

为什么不用 `grep 文件名`：`tests/*.cpp` 里一个文件动辄 3000 行、几十个 TEST，
文件级命中无法说明"哪个用例覆盖了它"，也就无法在回归变红时定位。
这里按 `TEST(Fixture, Name) {` 切块，把命中定位到具体用例。

用法（cwd = 仓库根）：
  python scripts/probes/gen_api_matrix.py --list workbench/new_api_81.txt --md out.md
"""

import argparse
import json
import os
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TESTS = ROOT / "tests"
PROBES = ROOT / "scripts" / "probes"

TEST_RE = re.compile(r"^\s*TEST(_F)?\s*\(\s*(\w+)\s*,\s*(\w+)\s*\)", re.M)


def split_test_blocks(text):
    """把 .cpp 按 TEST 宏切成 [(case_name, body)]；首个 TEST 之前的内容记作 <file-scope>。"""
    marks = list(TEST_RE.finditer(text))
    blocks = []
    if not marks:
        return [("<file-scope>", text)]
    if marks[0].start() > 0:
        blocks.append(("<file-scope>", text[: marks[0].start()]))
    for index, match in enumerate(marks):
        end = marks[index + 1].start() if index + 1 < len(marks) else len(text)
        blocks.append((f"{match.group(2)}.{match.group(3)}", text[match.start():end]))
    return blocks


def load_blocks(directory, suffix):
    blocks = []
    for path in sorted(directory.glob(f"*{suffix}")):
        try:
            text = path.read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        for case, body in split_test_blocks(text):
            blocks.append((path.name, case, body))
    return blocks


def api_patterns(api, strict_bare=False):
    """API 名 → 可能出现的调用写法。

    C++ 侧允许 `OpFooBar` 裸名与门面写法 `.FooBar(` / `->FooBar(`（gtest 里两种都有）。
    Python 侧只认裸名 `OpFooBar`：探针脚本大量直接调 Win32，
    `.OpenProcess(` / `.FindWindow(` 这类写法会和 OP 的同名封装混淆，产生假证据。
    """
    patterns = [re.compile(re.escape(api))]
    method = api[2:] if api.startswith("Op") else api
    if method and not strict_bare:
        patterns.append(re.compile(r"[.>]\s*" + re.escape(method) + r"\s*\("))
    return patterns


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--list", required=True, type=Path)
    parser.add_argument("--md", type=Path)
    parser.add_argument("--json", type=Path)
    args = parser.parse_args()

    apis = [line.strip() for line in args.list.read_text(encoding="utf-8").splitlines() if line.strip()]
    cpp_blocks = load_blocks(TESTS, ".cpp")
    py_blocks = load_blocks(PROBES, ".py")

    rows = []
    for api in apis:
        case_hits, file_hits = [], []
        for name, case, body in cpp_blocks:
            if any(p.search(body) for p in api_patterns(api)):
                (file_hits if case == "<file-scope>" else case_hits).append(f"{name}::{case}")
        for name, case, body in py_blocks:
            if any(p.search(body) for p in api_patterns(api, strict_bare=True)):
                file_hits.append(f"{name}::{case}")
        rows.append({"api": api,
                     "hits": sorted(set(case_hits)) + sorted(set(file_hits)),
                     "case_hits": sorted(set(case_hits)),
                     "file_hits": sorted(set(file_hits))})

    missing = [r["api"] for r in rows if not r["hits"]]
    case_level = sum(1 for r in rows if r["case_hits"])
    report = {"total": len(rows), "case_level": case_level,
              "file_level_only": sum(1 for r in rows if r["hits"] and not r["case_hits"]),
              "covered": len(rows) - len(missing), "missing": missing, "rows": rows}

    print(f"API={len(rows)} 用例级={case_level} 仅文件级={report['file_level_only']} "
          f"缺口={len(missing)}")
    for api in missing:
        print("  缺口:", api)

    if args.md:
        lines = ["# 批 A–F（81 个新增 C API）端到端覆盖矩阵", "",
                 f"- 生成器：`scripts/probes/gen_api_matrix.py`（按 `TEST(Fixture, Name)` 切块定位用例）",
                 f"- API 总数：**{len(rows)}**，有调用证据：**{len(rows) - len(missing)}**，缺口：**{len(missing)}**",
                 "", "| # | API | 证据（文件::用例） | 结论 |", "|---:|---|---|---|"]
        for index, row in enumerate(sorted(rows, key=lambda r: r["api"]), start=1):
            if row["case_hits"]:
                evidence = row["case_hits"][0] + (f"  (+{len(row['case_hits']) - 1})"
                                                  if len(row["case_hits"]) > 1 else "")
                verdict = "用例级"
            elif row["file_hits"]:
                # 只在辅助函数/探针里出现：算有调用，但没直接绑定到某个 TEST 断言
                evidence = row["file_hits"][0] + (f"  (+{len(row['file_hits']) - 1})"
                                                  if len(row["file_hits"]) > 1 else "")
                verdict = "文件级"
            else:
                evidence, verdict = "—", "**缺口**"
            lines.append(f"| {index} | `{row['api']}` | `{evidence}` | {verdict} |")
        args.md.parent.mkdir(parents=True, exist_ok=True)
        args.md.write_text("\n".join(lines) + "\n", encoding="utf-8")
        print("md:", args.md)

    if args.json:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        args.json.write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")
        print("json:", args.json)

    return 1 if missing else 0


if __name__ == "__main__":
    raise SystemExit(main())
