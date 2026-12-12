# FindColorBlockEx 坐标字符串拼装优化复核（2026-12-12）

## 结论

保留本次实现。`FindColorBlockEx` 的密集命中早停场景中，交替 A/B 的三轮中位数改善 5.16%，约减少 0.5 ms（基线约 8.5 ms），高于同 DLL 测量噪声约 1.17%。空结果和单命中没有可确认的改善，因此本次收益只适用于一次返回大量坐标的路径，不代表整个颜色搜索族或插件整体提速 50%。

## 改动

文件：`libop/image/ImageSearchAlgorithms.cpp`

在匿名命名空间新增 `append_long(std::wstring&, long)`，通过 C++17 `std::to_chars` 转为十进制 ASCII 数字，再逐字符追加到宽字符串；异常转换时回退到原 `to_wstring`。新增 `append_position(std::wstring&, long, long)` 直接写入 `x,y|`。`FindColorBlockEx` 和聚类模式 `FindColorBlockExS` 改为调用该 helper。

扫描判定、坐标偏移、结果顺序、分隔符、命中数量和 1800 条上限保持不变；无公开头文件、C API 或 COM 接口改动。`dumpbin /exports` 比较前后均为 474 项，导出名列表完全一致。

## 验证

- 构建：x64 基线和修改后均使用 `scripts/build/_wb_build.py`；修改后 `ImageSearchAlgorithms.cpp` 的 `op_x64` 与 C API 对象重编，`op_x64.dll`、`op_c_api_x64.dll` 和 `op_test` 均成功链接。后续通过 `PYTHONIOENCODING=utf-8` 避免构建包装器将 GBK 输出错误误报为失败。
- 定向用例：`ImageColorTest.FindColorBlockEx*`，3/3 通过，覆盖精确结果与清理、1800 条上限、ExS 聚类。
- 全量回归：833 条运行，803 PASS、29 SKIP、1 FAIL；另有 4 条 DISABLED。唯一失败为已知环境项 `HookCaptureTest.BindLoadsMissingGraphicsAndInputModulesOnDemand`，日志为 `按需加载只完成了一侧：d3d9=true dinput8=true bind_ret=0`，测试期待 `ret=1`。本机 Hook/DX 加载问题与本次字符串实现无关。全量执行时已用 PowerShell 将 TEMP/TMP 指向仓库 `workbench/tmp`，并把 `build/nmake-x64-Release/libop` 加入 PATH。
- 等价门禁：每轮都先比对 baseline 和新 DLL 的完整输出字符串；三种场景均相等。用同进程交替调用，各 51 组样本、共三轮：

| 场景 | 三轮新版本耗时变化 | 三轮中位数 | 结论 |
|---|---:|---:|---|
| no-hit | −2.58%、−0.49%、−1.19% | −1.19% | 与噪声相当 |
| single-hit | +6.38%、−2.00%、−3.90% | −2.00% | 无改善证据 |
| dense early-stop | +5.16%、+5.16%、+1.87% | +5.16% | 超过噪声，保留 |

同 DLL 噪声基线的三轮中位数为 no-hit +0.37%、single-hit +0.20%、dense +1.17%。百分比为新版本相对基线的耗时下降比例，正值表示更快。

## DLL 体积

| DLL | 基线 | 修改后 | 变化 |
|---|---:|---:|---:|
| `op_c_api_x64.dll` | 53,471,232 B | 53,470,208 B | −1,024 B |
| `op_x64.dll` | 53,501,440 B | 53,500,416 B | −1,024 B |

OCR/YOLO 模型及精度没有改动。

## 恢复点

优化前标签：`v2026.12.12-pre-x64-opt`。仓库完整备份：`D:\AutoPro\op-master\backup\2026-12-12_stable`，验证 50 项、0 异常。优化前的 C API DLL 副本：`onedll/workbench/tmp/master_pre_appendint.dll`；修改前源码副本：`onedll/workbench/tmp/ImageSearchAlgorithms.cpp.pre_appendint.bak`。

## 后续候选

`FindColorEx` 与 `FindMultiColorEx` 也有坐标字符串拼装，但本次基准没有覆盖这两个 API。先为它们增加能验证完整返回值的基准，再决定是否复用 helper；OCR 和 FindStr 输出另行分析，避免改变混合格式或匹配语义。
