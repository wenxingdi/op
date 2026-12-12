# FindColorBlockEx Output Builder Optimization Plan

> **For Claude:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement the plan task-by-task.

**Goal:** Reduce per-result allocations in `FindColorBlockEx` while preserving its exact output, ordering, limits, and public interfaces.

**Architecture:** Keep the scan and hit decision unchanged. Replace temporary integer strings and concatenation with one locale-independent decimal append helper, then append separators directly. Validate output equivalence and paired timing against the pre-change x64 DLL.

**Tech Stack:** C++17, MSVC 14.44, GoogleTest, Python ctypes benchmark.

**Status: completed.** Accepted for the repeatable dense-output gain; full A/B, size, export, focused-test, and regression results are recorded in `docs/2026-12/FindColorBlockEx_字符串拼装优化复核_20261212.md`.

---

### Task 1: Establish the x64 baseline

**Files:**
- Read: `libop/image/ImageSearchAlgorithms.cpp`
- Read: `tests/image_color_test.cpp`
- Benchmark: `onedll/workbench/retest_ab.py` using the x64 master DLL

**Steps:**
1. Build x64 master with `scripts/build/_wb_build.py` and check `_wb_build_out.txt` for all targets.
2. Copy the baseline `op_c_api_x64.dll` to `onedll/workbench/tmp` before editing.
3. Run alternating same-process measurements for no-hit, one-hit, and dense early-stop results; require equal strings.

### Task 2: Remove temporary strings from coordinate output

**Files:**
- Modify: `libop/image/ImageSearchAlgorithms.cpp`
- Test: `tests/image_color_test.cpp`

**Steps:**
1. Add a C++17 integer-to-wide-string append helper using `std::to_chars` and append ASCII digits directly.
2. Use it in `FindColorBlockEx` and `FindColorBlockExS` output assembly, preserving separators, order, offsets, and the 1800-result cap.
3. Run the focused `ImageColorTest` cases before the full x64 suite.
4. Rebuild and repeat paired baseline/new measurements; accept only equivalent output and a repeatable improvement above noise.
5. If performance regresses or equivalence fails, restore the pre-change file from the backup/tag and record the result.

### Task 3: Review and report

**Files:**
- Update: `docs/CHANGELOG.md`
- Create: `docs/2026-12/FindColorBlockEx_字符串拼装优化复核_20261212.md`

**Steps:**
1. Record build/test outcomes, output-equivalence evidence, paired medians, DLL size, and rollback point.
2. Commit the implementation and report only if the performance gain is measurable; otherwise revert the implementation and document the rejected candidate.
3. After x64 candidate review is complete, port only accepted changes to x86 and verify its build/tests.

## Known build caveat

`_wb_build.py` can finish successfully but return a Python `UnicodeEncodeError` while printing a replacement character through GBK stdout. Inspect `build/nmake-x64-Release/_wb_build_out.txt` for target completion; use `PYTHONIOENCODING=utf-8` for subsequent builds to make the wrapper exit status reliable.
