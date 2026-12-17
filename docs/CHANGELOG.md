# OP 插件更新日志

> 基线：上游 0.4.8.3（6d6b285，2026-07-07）。以下为本仓库自有迭代记录。
> 位置：`docs/CHANGELOG.md`（已纳入版本库，每次 fix/feat 提交后追加）；`doc2/CHANGELOG.md` 为历史副本（doc2/ 在 .gitignore）。

### 2026-12-17 docs：OP 项目整理与 master 主线收敛

完成当前工作区 dirty 审阅、恢复点建立和本地开发线收敛：保留 `master` 作为唯一 local branch；历史分支先由 archive tags、全 refs bundle 和 origin perf/size refs 保护后清理；恢复点位于 `../backup/2026-12-17_consolidation/`，其中 `op-all-refs.bundle` 通过 `git bundle verify`，并保存 tracked dirty patch。

同步修正主线与历史文档的 C++ target 口径、x64 回归统计、2026-12-14 历史快照和旧归档缺口。旧 2026-12-13 归档漏掉 `tests/system_input_recorder_test.cpp` 的 dirty bytes，当前文档明确该未知内容不可恢复；本整理未构建、未运行测试。

### 2026-12-14 verify：AVX2 灰度内核与静态单 DLL 当前验收

`docs/2026-12/x64_AVX2与静态单DLL当前验收_20261214.md`

静态 x64 C API DLL 61,846,016 bytes、552 个裸名导出，474 个基线导出全部保留；AVX2 专项 5/5，隔离 OCR 42/42，Python 包路径冒烟通过并恢复音频状态。发布副本按恢复点定向同步并完成 hash 核验。全量回归真实计数为 947 PASS / 30 SKIP / 2 FAIL / 7 DISABLED；COM 未注册，旧 onedll dirty 文件缺失归档，故旁支壳暂不删除。

### 2026-12-13 perf：找图灰度/积分图缓存（同图重复搜索 −36~47%）

`docs/2026-12/找图灰度积分图缓存_20261213.md`

上一轮 SIMD 把 `build_gray_and_sum` 压到 1.1 ms，但它仍是**固定成本**：`_src` 没变时这份
灰度图与积分图逐位相同，原先每次 `FindPicTh`/`FindPicExTh` 都重算。

**收益（1600×900，模板全 miss，`scripts/probes/bench_findpic_cache.py`）**：

| 场景 | 第 1 次 | 命中 | 省 |
|---|---|---|---|
| 1 模板 | 1.277 ms | 0.672 ms | **47.3%** |
| 8 模板 | 2.591 ms | 1.654 ms | **36.2%** |

跨句柄对照 `2.562 − 1.654 = 0.908 ms` ≈ 单模板的 0.863 ms ⇒ 缓存吃掉的正是那一次建图，
**与模板数无关**。

**收益范围（必须说清）**：**屏幕模式为 0** —— 每次截屏都推进源图代次，按设计永不命中
（命中即拿旧帧结果）。收益只在「同一张图 / 同一 `img:` 句柄反复搜索」的写法上，
含 `pic:` 显示模式（一次性解码后 `_pic` 复用）。

**判据四条**（`ensure_gray_and_sum()`）：源图身份（pdata+宽高）、源图内容代次、缓冲内容代次、
尺寸自洽（`_gray==src`、`_sum==src+1`）。

三个必须记的坑：

- 🔴 **`_sum` 是全类共享的草稿纸**：`record_sum`（FindColorBlock 家族/get_rois/_bin_ocr 五处）、
  `FindLine`（`_sum.create(360,h)`）、`bgr2binarybk`（`_gray.fromImage4`）都会改写它，
  三处各补一次 `invalidate_gray_sum_cache()`。FindLine 那条按源图尺寸读 360 宽表会**越界**
- 🔴 **`set_borrowed_source` 不能无条件推进代次**：`img:` 内存版每个 C API 调用都会重绑，
  无条件 +1 ⇒ 命中率恒 0，缓存等于白加（首版实测就是这样）。改为"仅当 img 身份或 pdata 变化才推进"
- 🔴 **产物不同步会伪装成逻辑 bug**：首轮红在 `hits=0`，真因是 `op_test.exe` 编译自旧测试源码
  —— 报错行号与当前源码对不上（126 是注释行）就是最快判据

**测试**：`tests/image_gray_sum_cache_test.cpp` 5 条白盒（用 `_gs_hits/_gs_misses` 计数判"真命中"，
不用计时）+ 端到端 `MemImageTest.FindPicAfterColorBlockStillFindsTemplate`（色块把 `_sum` 换成
同尺寸二进制积分图，只能靠内容代次识别）。变异 1~5（去 epoch / 去 token / 去尺寸兜底 / 去宽高 /
不记命中）均红；变异 6（无条件推进）是天然红的，首轮真跑出来过。

**回归**：定向 7/7 绿；全量 **974 ran / 942 PASS / 30 SKIP / 2 FAILED**（基线 968/936/2，
+6 = 新增 5 + 1 条端到端；FAILED 集合不变，仍是两个既有环境项）。

### 2026-12-13 perf：`build_gray_and_sum` SIMD 化（find_pic 家族地基，固定成本 −33%）

`docs/2026-12/灰度积分图SIMD_20261213.md`

**换方向的依据**：§7.4 头两名候选经实测双双否掉 ——

- **D 热路径串拼装**：单次 `std::to_wstring(int)` 仅 7~8 ns，20 项/次省 1.17 μs，
  而 `find_color` 端到端 0.647 ms ⇒ **0.18%**，小于噪声。文档里的 +5~8% 与 P2 位折叠
  同属单侧测量错觉
- **A 多模板一次扫描**：`FindPic` 是首个命中即停，8 模板全 miss 实测仅 1.4×（from_mem）
  / 2.91×（遍历成本），合并扫描乐观 −35% 且只对"≥4 模板全 miss"生效

**真发现**：空模板集 `find_pic` = 1.148 ms，单模板 = 1.813 ms ⇒ `build_gray_and_sum`
占 **63%**，且**无缓存、无 SIMD**（`set_display_input("pic:")` 已确认是一次性解码后复用
`_pic`，`_src` 根本不变却每次重算 1.44 M 像素）。

实现（`ImageSearchAlgorithms.cpp`）：
- 灰度：`_mm_madd_epi16` 按 `[B,G,R,A]` 系数 `[114,587,299,0]` 一次算 4 像素
- `/1000`：`(x * 0x10624DD3) >> 38` —— 浮点 `x*0.001f` 在整数边界会少 1，不可用；
  magic 已在 Python 对 x ∈ [0, 255500] 全区间验证 0 个不符
- 积分图**同一次遍历**完成（先写灰度再扫一遍会多付 1.44 MB 读写）
- 行尾不足 8 像素走原标量式，逐位一致

**等价性**：`scripts/probes/probe_gray_sum_equiv.cpp`（新入库）把两版实现照抄进独立程序
逐字节比对 —— 300 轮 / 2 937 752 像素+积分图单元 **0 差异**。反向验证 4 处变异全被抓
（coeff 114→115、右移 6→7、前缀和少一轮、+500→+499），其中 `+500→+499` **只在大图
第 947 像素才暴露**，故 1600×900 必测。

**性能**（同进程 ABAB 交替，`scripts/probes/bench_graysum_ab.py`，两轮）：

| 用例 | 改前 | 改后 | B/A |
|---|---|---|---|
| find_pic 空模板集 | 1.747 / 1.701 ms | 1.217 / 1.054 ms | **0.682 / 0.637** |
| find_pic 1 模板全 miss | 1.923 / 2.145 ms | 1.609 / 1.493 ms | 0.822 / 0.577 |
| find_pic 8 模板全 miss | 2.888 / 2.416 ms | 2.197 / 2.203 ms | 0.768 / 0.861 |
| find_pic_ex 8 模板 | 2.611 / 2.667 ms | 2.216 / 2.424 ms | 0.867 / 0.925 |

回归：968 用例 / 936 PASS / 2 FAILED，FAILED 集合与基线完全一致。

### 2026-12-13 fix：OCR「偶发空结果」根因修复（`ctc_greedy` chars 路径缺类别索引边界检查）

结案 `后续提效方向与待办_20261211.md §4` 的遗留缺陷 #1。旧记录给的两个判读**都不成立**：
`boxes=8 lines=2` 的 `lines/chars` 来自 `OcrLastProfile`，是**上一次**调用的残留（本次抛异常
没更新 profile）；而 det/rec 其实**全部正常**——`OP_OCR_DEBUG=1` 实测引擎内部 8 行文本全对，
是引擎之后的组装阶段炸的。

归因链（逐层加日志钉出来）：`ocr_ex2` 进入 → `engine_ocr_filtered_ext` 进入 →
引擎 `ocr_common` 8 行全对 → **`ocr_ext` 内抛异常** → `catch(...)` 吞掉 → 调用方拿到空串。
`catch (const std::exception&)` 抓不到、`catch (...)` 抓得到 ⇒ **不是 std 异常，是 SEH 访问违例**。

根因在 `ctc_greedy`：`text` 路径一直有 `ki < keys.size()` 检查（所以文本是对的），
`chars` 路径却没有，越界索引直接存进 `CharSpan::ki`；下游 `ocr_common` 的
`impl.keys[cs.ki]` 用 `operator[]` 无检查 ⇒ 越界读 `std::string` 头 ⇒ 指针无效时 AV。
`ki` 越界源于模型输出类别数 `C` 大于 `keys.size()+1`（或本行 argmax 落到 padding 类），
而 argmax 是否落上去取决于浮点归约末位差异——**同进程确定、跨进程才变**，故只在新进程偶发。

修复：① chars 路径补 `ki` 范围检查（与 text 同口径）；② `impl.keys[cs.ki]` 两处加防御
纵深（`continue` 跳过，宁可少一个字符也不越界）。附带修好一个契约问题：修复前 `text`
跳过越界类而 `chars` 保留 ⇒ chars 比 text 多一项，违反 A3/A5 一一对应。

复现手段：新增 `scripts/probes/probe_ocr_empty.py`（**必须每进程只跑一次**；同进程连跑
20 次 0 坏，跨进程 ~25% 坏，`--prime` 仍坏 ⇒ 坏状态是进程级）。修复前 60 次 12 空
（`--threads=1` 25%、`--oscale=1` 19%、`--no-warmup` 13%，与线程/缩放/warmup 均无关）。

验证：跨进程探针 40 次 + 单线程档 10 次 **全部 0 空**；OCR 定向 79 PASS；全量回归
968 用例 / 936 PASS / 30 SKIP / 2 FAILED（均为既有环境项，FAILED 集合与基线一致）。
诊断日志保留为 `OP_OCR_DEBUG=1`（默认关闭零开销），是本次定位的全部依据。
报告：`docs/2026-12/OCR偶发空结果_20261213.md`

### 2026-12-13 fix：模块名"省略扩展名"口径统一到三条出口（`GetModuleSize` / `GetModuleBaseAddr` / `OpGetRemoteApiAddress`）

紧接上一条：`OpGetRemoteApiAddress` 修好后，同一族缺陷还有**两个出口**没改，而且它们各自
对本进程与远程给出不同结果：

| 出口 | 底层 | `hwnd=0` 传 `kernel32` | `hwnd!=0` 传 `kernel32` |
|---|---|---|---|
| `OpGetModuleSize` | `EnumProcessModules` + `GetModuleBaseNameW` + `_wcsicmp` | **0**（应为 729088） | 0 |
| `OpGetModuleBaseAddr` | `str2address` 的 `<mod>` 语法 | 正常（loader 宽松） | **空串** |
| `OpGetRemoteApiAddress` | — | 已修 | 已修 |

三条出口的底层匹配语义本来就不同：loader（`GetModuleHandleW`）自己会试 `.dll` 再试 `.exe`；
BlackBone 的模块表是 `(精确名, 架构)` 作 key 查 map；`GetModuleBaseNameW` 返回磁盘真实文件名后
由调用方 `_wcsicmp` 精确比较。后两者**都不补后缀**。

修复：抽出文件内静态 `normalize_module_name()`（无 `.` ⇒ 补 `.dll`），三条出口共用。
⚠ 仍然**不能**写成"先查原名、失败再补后缀重试"（BlackBone 首次失败即污染，见上一条）；
`str2address` 的 `<mod>` 分支同样必须在解析前一次拼对。

⚠ 已知代价并用断言钉住：扩展名不是 `.dll` 的模块（`.exe` / `.sys` / `.cpl`）必须传全名。
新增用例显式断言 `GetModuleSize(0, "op_test")` 与 `GetModuleBaseAddr(hwnd, "plain_carrier")`
**返回 0 / 空**，避免将来有人把它当 bug「修」成猜两次后缀 —— 那会重新引入污染问题。

新增用例（2 条，均已做变异自查）：
- `MemoryExtTest.ModuleNameWithoutExtensionResolvesToSameModule`（本进程即可复现，第一道红线）
- `MemoryRemoteTest.RemoteModuleBaseAndSizeAcceptBareName`（载体进程，钉住远程 BlackBone 路径）

变异自查：把 `normalize_module_name` 改成恒等 → 两条同时红（本进程 `0` vs `729088`；
远程基址 `""` vs `7FFCB75D0000`；远程大小 `0` vs `729088`），恢复后全绿。

### 2026-12-13 fix：`OpGetRemoteApiAddress` 远程分支不认省略扩展名的模块名 + 补跨进程端到端

批 E 审计遗留项「9 个 API 全在 `hwnd=0` 闭环」补齐时暴露：`OpGetRemoteApiAddress(hwnd, L"kernel32", ...)`
在 `hwnd=0` 正常、`hwnd!=0` 返回**空串**。

根因：本进程分支走 `GetModuleHandleW`（loader 语义，自动补 `.dll` / `.exe`），远程分支走
BlackBone 的 `ProcessModules::GetExport`（模块表**精确名匹配**，不补后缀）—— 同一个 API 两条
路径对同一入参给出不同结果。

修复：模块名口径统一成"省略扩展名 ⇒ 补 `.dll`"，本进程与远程共用同一个 `lookup` 变量。

⚠ 修复过程踩到的坑（写下来别再犯）：第一版写成"先查原名，失败再补 `.dll` 重试"，**实测完全无效** ——
同一个 `Process` 实例上，第一次 `GetExport(L"kernel32")` 失败之后，紧接着
`GetExport(L"kernel32.dll")` 仍然失败（BlackBone 内部状态被首次失败污染）。只能在**首次查询前**
一次拼对。

同轮新增 `tests/memory_remote_test.cpp`（7 条）+ `plain_carrier.exe --memmark`（64KB 已知布局靶页）
+ `--marker`（命令行标记），把搜索类 / 虚拟内存 / 释放 / 命令行 / PE 导出解析的**远程分支**
全部做了端到端。变异自查（忽略 `hwnd` 的导出解析、`QueryCommandLine` 短路）均被抓。

另一个必须记住的判据陷阱：**系统 DLL 跨进程共享基址** —— 本机实测本进程与目标进程的
`kernel32!GetProcAddress` 同为 `0x7FFCB75EA310`，所以"远程地址 != 本地地址"这条判据对系统 DLL
**完全没有区分力**。要证明"真的读了目标进程"，只能用目标进程**自有**模块的导出（载体 exe 的
`OpCarrierMarkerExport`）—— `op_test` 进程没加载它，忽略 `hwnd` 的实现只能返回空。

报告：`docs/2026-12/批E_跨进程载体补齐_20261213.md`

### 2026-12-13 fix：`FindData` 系搜索真正遵守 `step`（此前 `step` 参数完全无效）

批 E 断言强度审计（变异自查）发现：`FindIntRespectsStepAndCount` 里三处种入全在
4 字节对齐偏移，**把 `step` 强制成 1 用例照样绿** —— 断言是空的。补上"奇偏移种入"
后基线直接变红，暴露出实现缺陷：

```
step=1: 0x200, 0x2A1, 0x300, 0x400
step=2: 0x200, 0x2A1, 0x300, 0x400   ← 奇偏移照中
step=8: 0x200, 0x2A1, 0x300, 0x400   ← 奇偏移照中
```

根因在 `ProcessMemory.cpp::scan_chunk`：`memchr` 会把候选位置直接跳到最近的锚点字节，
跳过去的落点不受 `i += step` 约束，于是 `step` 形同虚设。受影响面是**共用扫描器的
全部入口**：`FindData` / `FindDataEx` / `FindInt` / `FindFloat` / `FindDouble` / `FindString`
—— 调用方传 `step=4` 想按 4 字节网格扫，实际一直逐字节扫。

修复：候选起点不在 step 网格上时把 `i` 退回该候选所在网格点，由循环 `i += step` 推进
到下一网格点（`cand` 不整除 `step` ⇒ 下一点必 > `cand`，不会重复命中同一个锚点）。
`step==1` 不进该分支，热路径零开销。修复后 `step=2/4/8` 均正确跳过 `0x2A1`。

同轮审计：其余 7 个变异（忽略 `count`、UTF-16 去掉结尾 0、`VirtualQueryEx` 的 `base`
不对齐、`FreeProcessMemory` 不解映射、`OpenProcess` 忽略 `hwnd`、`GetCommandLine` 返回
固定串、`GetRemoteApiAddress` 忽略导出名）**全部被现有用例抓住**，断言有效。

⚠ 两个坑记录在案：
1. `OpFindInt` 等 C API 导出在 **`op_c_api_x64.dll`**，不在 `op_x64.dll`。改 `libop` 后只同步
   `tests/op_x64.dll` ⇒ C API 类用例全部假绿（本轮第一次变异自查就是这么被骗的）。
   **必须两个都拷。**
2. `BatchENullHandleContractFailsClosed` 的 9 条 null 断言验的是 `op_c_api.cpp` 的集中守卫
   （`call_memory_string` / `call_memory_int` 入口即返），**不是** 9 个实现各自的句柄校验
   —— 把 `OpOpenProcess` 改成忽略 `hwnd`，这条用例仍绿（实测）。

报告：`docs/2026-12/批E_内存API断言强度审计_20261213.md`

### 2026-12-13 test：批 A–F 的 81 个新 API 覆盖矩阵复核，补 4 个缺口 + 更正一条误判

对 `docs/2026-12/dx缺口补齐_批A-F_20261211.md` 记录的 81 个新增 C 导出做逐 API 覆盖核对。
名单从 `git diff aef9173 f6834da -- include/op_c_api.h` 抽 `+OP_C_API` 得到，恰好 81 条。

结论：**78 / 78 有效覆盖，0 缺口**。差的 3 个是 `463f0f6` 主动删除的字体平滑三件
（`OpCheckFontSmooth` / `OpSetFontSmooth` / `OpCheckFontSmoothType`）——宿主拒绝
`SPI_SETFONTSMOOTHING`，且整合前 474 导出中本无这三个，属"为兼容而造"，不该计入分母。

新增 `scripts/probes/gen_api_matrix.py`：按 `TEST(Fixture, Name) {` 切块，把 API 命中
定位到**具体用例**而不是文件。匹配规则两处收紧，都来自实际踩到的假证据：
Python 侧只认裸名 `OpFoo`（`.OpenProcess(` / `.FindWindow(` 会命中 Win32 同名调用，
`OpOpenProcess` 一开始虚假命中 8 个探针文件）；门面写法只在 C++ 侧启用。

补的 4 个缺口全是批 C 的电源/屏保类（`OpDisablePowerSave` / `OpDisableScreenSave` /
`OpDisableCloseDisplayAndSleep` / `OpEnablePowerSave`）。长期没写用例的顾虑是"改系统电源
设置影响机器"，但这个顾虑不成立：`SetThreadExecutionState` 是 per-thread、线程结束自动恢复。
新增两条用例（`system_api_test.cpp`）：幂等 + 恢复路径可用的成功路径，以及 null handle 的
fail-closed 路径。**可观测性限制如实记录**：Windows 没有查询线程 execution state 的 API，
只能断言调用成功/幂等/可恢复，无法断言"显示器真的不休眠"；证明实现真调到了 Win32 只能靠
变异自查——把实现改成 `set_result(ret, 0L)` 后成功路径用例变红、fail-closed 用例保持绿，
已实测并还原。

**更正一条长期误判**：`InputApiBatchBTest.DisableActuallyTurnsAccelerationOff` 与
`RestoreBringsBackOriginalSettings` 一直 SKIP，理由写作"本机 SPI_SETMOUSE 被拒绝"。
独立探针实测：系统允许改（`SPI_GETMOUSE [6,10,1]` → `SPI_SETMOUSE({0,0,0})` 成功并已还原）、
ctypes 独立进程调 `OpEnableMouseAccuracy(1)` 返回 1，但 **op_test 进程内返回 0，且同进程
直接调 `SPI_SETMOUSE` 同样 FALSE**。即：实现正确、SKIP 成立，真因是 op_test.exe 的进程
环境（沙箱/窗口站）。已在两处 SKIP 分支加 `ProcessCanSetMouseParams()` 自检（写回读到的
原值，零副作用），把进程级证据打进 SKIP 消息。

回归：**959 用例 / 925 PASS / 2 FAILED**（新增 2 条；FAILED 集合与基线一致：
`FileApiTest.ExistsCreateDeleteFolder` 既存红项 + `HookCaptureTest` 宿主 DirectInput 环境项）。
报告见 `docs/2026-12/批A-F_81API端到端矩阵_20261213.md`。

⚠ 变异自查这次栽过一次：改完 libop 不 `cp` `tests/op_x64.dll`，用例照样绿——
测的是旧 DLL。**这条铁律再确认一次**：改 libop 后不同步 `tests/` 下的 DLL，
一切"改坏了还是绿"的结论都不可信。

### 2026-12-13 perf：`bgr2binary` 改 SSE2 逐块二值化，全屏二值化 −44%

`bgr2binary` 是 `FindColorBlock` / `FindColorBlockEx` / OCR 二值化的公共底座，
把源图按颜色描述逐像素判成 0/1。原实现每像素一套
「取绝对值 + 三通道比较」，1600×900 = 144 万像素全耗在这里。实测拆解：
`FindColorBlock` 的 `first_hit` 场景（窗口在首个位置即达标，几乎只剩二值化）
5.59ms，其中约 4.5ms 是二值化。

改动三处：

1. 整图 `memset` 铺 `WORD_BKCOLOR`，命中像素再单独写 `WORD_COLOR`。原来是
   "每像素先写背景、命中再覆盖"，每次命中都多一次写。
2. 颜色条数 ≤ 8 时走 `color_range_mask4`（一次判 4 像素），掩码为 0 直接跳过写回，
   非 0 才按 k=0..3 展开。> 8 条颜色仍走标量——每条颜色都过一遍 SIMD 反而更慢，
   与 `find_color` 同口径。
3. 行尾不足 4 像素的余数按逐像素标量补扫，语义与 SIMD 分支完全一致。

实测（`scripts/probes/bench_findcolorblock.py --a`，11 轮 × 9 次，1600×900）：

| 场景 | 改前 | 改后 | 变化 |
|---|---:|---:|---:|
| first_hit（≈纯二值化成本） | 5.59 | 4.03 | **−43.7%** |
| miss（含全图窗口扫描） | 6.12 | 5.19 | −9.5% |

`miss` / `hit_last` 两场景的窗口扫描（每窗口一次积分图查表，共 144 万次）占大头，
配对比率抖动到 0.45~1.26，只有 `first_hit` 稳定；两轮独立测量分别是 −40.2% / −43.7%。

等价性验证：新增 `scripts/probes/probe_bgr2binary_equiv.py`，用 `OpGetBinaryPreview`
直接取二值图文本，在两个 DLL 上逐字符比对，396 组（11 种尺寸 × 随机/纯色 2 种图 ×
6 档颜色数 × 3 档偏色），命中分布 130 全背景 / 86 部分命中 / 180 全命中，**0 处差异**。
反向验证：故意把写回循环收窄成 `k < 2`（漏掉块内后两个像素）后，
该探针立刻报出 `ret 16 → 8` 的差异，确认有区分力；还原后复测 0 差异。

颜色串的构造有个坑：最初用随机 RGB，79% 用例退化成"全背景"（只测不误判、不测不遗漏）。
改为「前一半颜色取自图中真实像素、后一半随机干扰」+ 追加纯色全命中图，命中分布才均衡。

### 2026-12-13 perf：`FindColor` 的 dir=1/2/3 纳入 SSE2，各方向 2.0→0.6ms

`FindColor` 的 4 像素快路径原本只放行 `dir=0`。原因是块内固定"取最低命中位"，
对 `x` 递减的 dir=2/3 会先返回块内**右侧**像素，与 `for_each_scan_point` 的扫描序相反；
dir=1/3 还要反向走行。于是这三个方向一直走标量（1600×900 全扫约 1.9~2.5ms）。

方向其实只由三个独立开关决定，与"能不能用 SIMD"无关：

| dir | 行序 | 行内序 | 块内取位 |
|---|---|---|---|
| 0 | 上→下 | 左→右 | 最低位 |
| 1 | 下→上 | 左→右 | 最低位 |
| 2 | 上→下 | 右→左 | 最高位 |
| 3 | 下→上 | 右→左 | 最高位 |

改动后 `row_major = (ndir <= 3)`，行序/行内序各按一个 bool 决定，块首 `base` 与展开方向随之切换。
`dir=5..8`（列优先，内层是 i、像素不连续）与 `dir=4`（中心扩散）仍走标量。

**x 升 / x 降写成两个独立循环体**，不是运行期条件合并版——合并版实测让 dir=0（最常用方向）
**+8~25%**，因为多出来的 `x_asc ? … : …` 破坏了原专用循环的紧凑性。特化后 dir=0 回基线。

实测（`scripts/probes/bench_findcolor_ab.py`，同进程 ABAB 交替，15 轮 × 11 次，1600×900）：

| 场景 | dir=0 | dir=1 | dir=2 | dir=3 |
|---|---:|---:|---:|---:|
| miss（全扫）改前 | 0.64 ms | 2.13 ms | 2.04 ms | 1.97 ms |
| miss 改后 | 0.73 ms | **0.77 ms（−64%）** | **0.60 ms（−70%）** | **0.60 ms（−68%）** |
| hit_worst 改前 | 0.63 ms | 1.98 ms | 2.24 ms | 2.39 ms |
| hit_worst 改后 | 0.66 ms | **0.66 ms（−67%）** | **0.61 ms（−72%）** | **0.81 ms（−66%）** |

dir=0 三次独立测量分别 −6% / +20% / +1%，落在噪声带内（绝对值恒定 ~0.65ms），无回归。
`hit_worst` 每个 dir 只查"自己最后才扫到的那个角"，四角各一种颜色 ⇒ 各 dir 都是最坏情况。
等价性：`ImageColorTest.FindColorHonorsAllDirections` 对 dir=0..8 逐条断言坐标，113 项全 PASS。

### 2026-12-13 perf：`FindColorBlock`（单点）改用共用积分图 SSE2 扫描器

`FindColorBlockEx` 早就用 `scan_block_windows`（积分图 + SSE2 一次判 4 个相邻窗口），
单点版 `FindColorBlock` 还是逐窗口裸调 `region_sum`（4 次 int 读 + 3 次加减）。
把 `FindColorBlock` 的实现移到 `scan_block_windows` 所在的匿名 namespace 之后，改用同一扫描器，
`count > width*height` 时提前返回（窗口内命中数不可能达标）。

**收益远小于预期，原因已量化**（新增 `scripts/probes/bench_findcolorblock.py`，1600×900）：

| 场景 | 改前 | 改后 |
|---|---:|---:|
| first_hit（首窗口即达标 ⇒ 几乎只有二值化成本） | 5.73 ms | 5.78 ms |
| miss（窗口扫描全程） | 6.21 ms | 5.17 ms |

`first_hit` 与 `miss` 的差值就是窗口扫描的成本：改前 ≈0.5ms、改后 ≈0.1ms。
也就是说 **`FindColorBlock` 约 88% 的时间在 `bgr2binary` 全图逐像素二值化上**，扫窗口只占 10%，
所以总耗时变化落在 ±5% 噪声内。改动的实际价值是消除两份窗口扫描实现（口径统一），性能仅微增益。

⚠ 探针坑：`OpFindColorBlock` 走 `mem:` 显示输入时 **ROI 必须给显式尺寸**（`0,0,W,H`）。
传 `0,0,0,0` 会被 `requestCapture` 当空区域直接拒绝，于是 binary 全空、所有用例返回 0 ——
看起来"改前改后都一样"的假绿。`display input` 又是 per-handle 状态、只保留最后一张图，
所以基准必须"设图 → 立即测量"成对进行。

### 2026-12-13 perf：`FindColorEx` 补齐 SSE2 掩码，全屏找色 −70%

`FindColor` / `GetColorNum` 早就用 `color_range_mask4`（一次判 4 像素、`movemask` 取位），
但 `FindColorEx` 的"SSE2 快路径"内层仍是 `for k in 0..3 { for 每个颜色: IN_RANGE }` ——
等于纯标量，只是外面多套了一层 4 像素循环。三条路径里只有它没吃到 SIMD。

1600×900 实测（新增 `scripts/probes/bench_findcolor_scale.py`，`--iter 15` 取中位）：

| 场景 | FindColor dir=0 | FindColor dir=3（标量） | **FindColorEx（改前）** | FindColorEx（改后） |
|---|---:|---:|---:|---:|
| 全图 miss | 0.62 ms | 1.90 ms | **3.61 ms** | **0.88 ms（−75%）** |
| 唯一命中在末像素 | 1.13 ms | 0.002 ms* | **3.41 ms** | **0.85 ms（−75%）** |

\* dir=3 从下往上扫，末像素即刻命中，属预期。miss/hit 两侧差距一致，说明原实现的 5.8x 全部来自"没走掩码"。

改动（`libop/image/ImageSearchAlgorithms.cpp`，仅 `FindColorEx` 内层 19+/16-）：

```cpp
int any = 0;
for (const auto &it : sv) any |= color_range_mask4(row + j, it.color, it.df);
if (!any) continue;                      // 4 像素全不命中：整块跳过
for (int k = 0; k < 4; ++k) {            // 只有掩码非零才按 k=0..3 展开
    if (!((any >> k) & 1)) continue;     // 顺序与逐像素标量版逐位相同
    ...                                  // 原有"先判上限、再追加坐标"逻辑原样保留
}
```

**等价性**：`bytes` 基准 35 场景 A/B `validation` 输出逐字节相同（`status=ok, correctness_pass=True`）；
`ImageColorTest.*` 113 项 PASS。**同进程 A/B 交替**（新增 `scripts/probes/bench_findcolor_ab.py`，
两 DLL 同时加载、15 轮 × 15 次、逐轮求比值再取中位）消除跨进程频率漂移后：
`miss` −74.6%、`hit_last` −75.2%，未改动的 `find_color_dir0` / `color_count` 落在 ±5~14% 噪声带内。

**一并试过但回滚**：把 `color_range_mask4` 的 4 次移位迭代换成整数位折叠
（`b & b>>1 & b>>2 & b>>3` 压到低 4 位）。同一个 A/B 探针显示 `find_color` 全 miss **+15~20%**、
`GetColorNum` **+15~21%** ——串行依赖链破坏了原写法的 ILP，净负收益，已还原并在代码里留注释说明。

### 2026-12-13 perf：`FindPic`（单结果）接灰度级联预筛，miss 场景 −55%

`FindPicExTh` 早就有 SSE2 级联预筛（整块积分图下界 → 2x2 → 4x4 → 精确 SAD），`FindPicTh` 只有标量整块下界。
同素材同 sim 下 `find_pic_ex_miss` 4.83 ms vs `find_pic_miss` 8.52 ms —— 单这一条就值 1.77x。

先量化再改（新增 `scripts/probes/analyze_sad_prefilter_gain.py`，纯离线复算 1600x900 × 8 模板）：

| sim | 整块通过 | 2x2 后 | 4x4 后 | 预筛可削 SAD |
|---|---:|---:|---:|---:|
| 1.00 | 0.000% | 0.000% | 0.000% | —（SAD 本来就不跑） |
| 0.90 | 5.90% | 1.486% | 0.175% | 97.04% |
| 0.80 | 11.75% | 7.973% | 3.802% | 67.66% |

⇒ sim=1.0 时收益全在"把逐位置判据做成 SSE2 一次判 4 个"，分块级联只在 sim≤0.95 才有活干。

改动：
- 把 `FindPicExTh` 的内联预筛抽成共用 `scan_block_gray_simd`（回调式：`FindPic` 首个命中即停、
  `FindPicEx` 收集全部），两处不再各写一份判据，避免日后只改一处导致口径分叉；
- `FindPicTh` 仅在 `dir == 0` 时启用：SIMD 按 x 递增每 4 位置一组，只有该顺序下
  "组内先命中者 = 扫描序最靠前者"与标量语义逐位一致；其余 dir / 透明色模板 / 积分图溢出的极端场景走原标量路径；
- 顺带把级联工具块（`real_match_gray_sad` + 分块下界）上移到 `FindPicTh` 之前，供两处共用。

实测（12 轮 × 10 次，n=120）：`find_pic_miss` 8.949 → **4.020 ms（−55.1%）**，单模板命中 8 场景
−13.8% ~ −30.2%，`find_pic_multi8_sim090` −23.4%。**反向验证**：强制关掉新分支重编，单模板场景全部回到基线、
`find_pic_ex_*` 不受影响。`ImageColorTest.FindPic*` 15 项 PASS（含 `FindPicHonorsDirection` 对 dir=0..8 逐条断言坐标），
基准 35 场景真值断言全过；全量 957 用例 924 PASS / 61 SKIP / 2 FAILED（与改动前同一组已知红项）。

### 2026-12-13 fix：消息式鼠标模式下 GetCursorPos 不再返回系统光标映射

`windows` 鼠标模式（含 vmware 输入、`SetSimMode(1)` 下的 `normal`）走 `SendTimeout(WM_MOUSEMOVE)`，
**不移动真实光标**。原 `WinMouse::GetCursorPos` 仍读 `::GetCursorPos` 再 `ScreenToClient`，
拿到的是"操作者自己的鼠标"映射到客户区的值（实测常为负，且与实例发出的 `MoveTo` 无关）。

真机实测（蜀门登录窗口 `hwnd=17108218`，`display=gdi`）：

| 模式 | `move(60,60)` → `get_cursor_pos` | `move(300,200)` | `move(700,500)` |
|---|---|---|---|
| `normal`（物理） | (60,60) | (300,200) | (700,500) |
| `windows`（修复前） | (-771,1413) | (-771,1413) | (-771,1413) |
| `windows`（修复后） | (60,60) | (300,200) | (700,500) |

- 修法：消息式通道与 `VncMouse` 同构，返回本实例**发出过**的客户区坐标（`_x/_y`）；
  物理通道保持原语义（读系统光标 + `ScreenToClient`）。
- 新增断言 `MouseKeyTest.GetCursorPosFollowsMessageStyleMoveTo`：三点回读必须各自等于目标且**互不相同**
  （只测一次会漏掉"恒定值"实现），同时断言靶子窗口的 `last_x/last_y` 证明消息真的投递了。
- **反向验证**：临时把新分支去掉后重跑，回读恒为 (869,625)（= 物理光标映射）、断言 FAIL；恢复后 PASS。
  过程中踩到一次假绿：`op_test.exe` **动态导入 `op_x64.dll`**，改 libop 源码后必须
  `cp libop/*.dll tests/` 才是新实现，否则断言对着旧 DLL 跑恒过。
- 回归：`MouseKeyTest` 整组 35 PASS；全量 957 用例（排除环境崩的 `RunAppLaunchesShortcut`）
  922 PASS / 65 SKIP / **2 FAILED** = Hook 环境项 + `FileApiTest.ExistsCreateDeleteFolder`
  （后者用修复前的交付件同样 FAIL，属既存红项，与本次无关）。
- 新增探针 `scripts/probes/bind_mode_matrix.py`（display 18 模式矩阵）、
  `scripts/probes/input_mode_matrix.py`（mouse×keypad 矩阵，含物理光标实移判定）。

### 2026-12-13 test/docs：Hook 绑定失败定性为宿主环境项（附独立探针）

`HookCaptureTest.BindLoadsMissingGraphicsAndInputModulesOnDemand` 的 `d3d9=true dinput8=true bind_ret=0`
此前只有"疑似环境"的判断，本次闭环到具体 HRESULT：

- **注入侧插桩实测**（临时 `diag_trace` 写绝对路径文件，取到证据后已回滚并重编）：
  `SetInputHook enter → setup enter(is_window=1) → AcquireMinHook OK →
   load_dinput_vtables: DirectInput8Create hr=0x80004005 → hook_dinput FAILED → abort`。
  即：模块按需加载成功（断言前提成立），失败点在 `DirectInput8Create` 返 `E_FAIL`，
  随后按 P1-9 设计**故意**中止整个输入绑定 → `bind_ret=0`。
- **对照实验**（`scripts/probes/diag_dinput_host.cpp`，不经过 op 注入的普通窗口进程，
  真实窗口 + 消息泵 + 300ms 预热）：同一台机器上 `DirectInput8Create` 同样返回 `0x80004005`。
  ⇒ 与 op 的按需加载/hook 路径无关，也不是静态单 DLL 引入。会话状态：
  console/session 1、`SM_MOUSEPRESENT=1`、PnP 多个 OK 状态 HID 鼠标，排除"无输入设备"。
- 结论：该用例属**环境门控缺失**而非产品缺陷；是否改成"宿主 DirectInput 不可用 → SKIP"待定（需显式批准，
  避免变成"改断言让测试过"）。

同批发现的两个测试基建坑（都已写进踩坑清单）：

1. **直接跑 `op_test.exe` 时，注入的是 `tests/` 目录里的 DLL 副本**，不是 `libop/` 的新产物。
   改了注入侧代码却看不到日志/行为变化，先确认 `tests/*.dll` 时间戳。
2. **重建不逐字节可复现**：同一份源码重编，`op_c_api_x64.dll` 与交付件仅 **4 个字节**不同
   （偏移 320 的 PE `TimeDateStamp` + 调试目录时间戳），体积与内容一致。
   ⇒ 验收报告里的 SHA-256 只能当"某一次构建的指纹"，复现判据用体积 + 导出数 + 资源逐字节。

### 2026-12-13 docs/feat：x64 静态单 DLL 收尾（发布件同步、入口冒烟、旧工作树归档）

**成品**：`build/nmake-x64-static-Release/libop/op_c_api_x64.dll` 61,832,192 B，SHA-256
`3d7b457403a0f4052ee18bb7f9526e853883fa25d160f591c953e4a50ac9c8a0`，552 导出、FP32 无损压缩
内嵌 4 个 `OCRMODEL` 资源、无 sidecar。验收报告 `docs/2026-12/x64单DLL_验收报告_20261213.md`。

**发布件同步**（`scripts/build/sync_release.py --src build/nmake-x64-static-Release/libop`）：
GMAJ `resource/op_runtime/dll` 1 个 DLL + `python/op/_ffi.py`、`api.py`；OPTool 5 处 `Dll` 目录各 2 个 DLL；
仓库内 `bin/x64` 与 `bindings/python/op/bin/x64` 各 2 个。全部 sha1 复核一致，旧件备份在
`workbench/sync_backup_20261213_1652`。

**入口冒烟**（`workbench/tmp/smoke_py_com_static_20261213.py`，12/12 PASS）：
- Python：`import op`、`Op()`（ver 5.2.0）、真实截图 OCR 出「任务追踪面板数据十」、`load_image_bmp`、
  `find_pic_from_mem` 命中 `(640,354)` + 4 点像素回验 + 搜索矩形左移反控返回 -1、`OpDestroy`。
- COM：免注册 `DllGetClassObject` → `CreateInstance` → vtable 槽 7 `Ver()` = `5.2.0`，未写注册表。

**旧工作树归档**：`op-perf` / `op-min` / `onedll` 三棵工作树已 `git worktree remove`，分支与提交保留在共享
对象库；打 tag `v2026-12-13-stable`（已推 origin）；全量备份 `backup/2026-12-13_stable`（50 项，
`--verify` 通过）。归档前抢救 `onnxruntime-win-x86-1.19.2-static`（792,370,780 B）到
`op/build/_deps/onnxruntime/`，否则 x86 静态链接需重新获取。

**新增文档**：`docs/2026-12/x86_问题清单_20261213.md`（x86 现状落后、9 条硬约束、6 步待办）、
`docs/2026-12/x64单DLL_交接汇总_20261213.md`。INDEX 中 2026-11 三篇「FP16 拍板」结论已标注过期，
现役口径为 v6 FP32 + 无损压缩。

### 2026-12-13 fix：移除字体平滑 API（OpCheckFontSmooth / OpSetFontSmooth / OpCheckFontSmoothType）

**为什么删**：本机 Windows 拒绝 `SPI_SETFONTSMOOTHING`——`SystemParametersInfoW` 返回 BOOL 0、
`GetLastError` 恒 0、读回值不变；用同线程、同参数、同 flags 直接调 Win32 复现同样结果，
说明是系统侧行为而不是封装层缺陷。写不进去的写入接口无法验收，用户决定不再保留该功能。

**删了什么**（C ABI 3 个 + C++ 3 个 + 绑定 2 套 + 1 条用例）：

- `include/op_c_api.h`：`OpCheckFontSmooth` / `OpSetFontSmooth` / `OpCheckFontSmoothType` 声明与注释块。
- `include/libop.h`：`op::Op::CheckFontSmooth` / `SetFontSmooth` / `CheckFontSmoothType` 声明。
- `libop/c_api/op_c_api.cpp`、`libop/op/OpSystem.cpp`：对应实现（`SPI_GET/SETFONTSMOOTHING` 调用点全清）。
- `swig/op_wrap.cxx`、`swig/pyop.py`（SWIG 4.4.1 重新生成）与副本 `python/pyop/_binding.py`；
  `bindings/python/op/_ffi.py`、`bindings/python/op/api.py` 的 ctypes 层。
- `tests/system_api_test.cpp`：删掉 `SystemApiTest.FontSmoothQueryIsReversible`（唯一会改写该 SPI 设置的用例）。

**ABI 影响**：这三个名字属于 x64 整合期新增的 81 个导出（整合后 555 个），
`docs/op_export_def.json` 记录的 474 个基线导出里没有它们 → 移除后剩 552 个导出，原有导出名一个不少。

### 2026-12-12 第七十四批（perf：减少 FindColorBlockEx 密集结果的字符串临时分配）

`FindColorBlockEx` 与聚类模式 `FindColorBlockExS` 直接追加坐标数字和分隔符，避免每个坐标先创建多个临时宽字符串。扫描、坐标顺序、输出格式、1800 条上限和公开接口保持不变。

- 三轮同进程 A/B：密集命中早停中位数快 5.16%（约 0.5 ms）；空结果、单命中处于测量噪声内，完整输出逐项一致。
- `op_x64.dll` 与 `op_c_api_x64.dll` 分别缩小 1,024 字节；C API 的 474 个导出名完全一致。
- 定向用例 3/3 通过。全量 833 条：803 PASS、29 SKIP，另有 1 条已知 Hook/DX 环境失败、4 条 DISABLED；失败与本改动无关。
- 复测记录：`docs/2026-12/FindColorBlockEx_字符串拼装优化复核_20261212.md`。


### 2026-12-11 第八十六批（docs：提效总览五轮汇总 + 发布件可用性复核）

**为什么做**：五轮提效（`1f392c6` / `aef9173` / `2a4993f` / `3b53f82` / `a234bd1`）的结论散在四份专题报告里，
事后复核要来回翻。新建总览把「改了什么、改在哪、涨了多少、怎么复现、什么被否决、还剩什么」收在一处。

**一、新增文档**

- `docs/2026-12/提效总览_五轮汇总与复核指南_20261211.md`：功能族收益表、五轮时间线、逐项机制与
  `文件:行` 锚点、四组数据总表、否决清单、复核指南（环境/构建/定向/全量/基准/判定/同步）、
  遗留问题与下一轮执行序（D→A→B→C→G）。
- `docs/2026-12/后续提效方向与待办_20261211.md`：9 个后续方向（D/A/B/C/G/E/F/I/H）逐条写
  「为什么能快 / 改哪里 / 怎么验收 / 风险与前置」，外加 3 个遗留缺陷与固定复核动作。

**二、发布件可用性复核（无代码改动）**

- 三处 DLL sha1 一致：`op_c_api_x64.dll` = `2ede91ebb892`、`op_x64.dll` = `fa51c923ecb3`。
- 冒烟通过：`capture` / `get_color_num` / `find_color` / `find_color_block_ex` / `find_pic` /
  `md5`/`base64`/`aes` 往返 / `cv_imread`+`cv_info`+`cv_release` / 两条 OCR 引擎。
- 澄清两条**调用语义**（曾被误判成缺陷）：① 图片注册表的键就是传给 `load_pic` 的字符串原文，
  传 basename 会 `OpGetPicSize failed`；② `autoocr_ex`/`ocr_from_mem_ex2` 的 `color` 决定引擎，
  空串走点阵字库、颜色区间走 ONNX，传 `000000-FFFFFF` 全区间两条引擎都返回空。

### 2026-12-11 第八十五批（refactor：结构收敛清单 B —— UTF-8 宽窄转换单点收口，顺带修掉 VNC 日志乱码）

**为什么做**：`docs/2026-12/下一轮方向_结构收敛清单_20261211.md` 里的清单 B。字符集转换属于"编码契约"，
各处自写必然出现 CP_ACP / CP_UTF8 混用、按 `size()` 与按 `-1` 混用这类静默错，必须单点收口。
完整报告见 `docs/2026-12/结构收敛_清单B字符集转换_20261211.md`。

**一、收口**

- 新增共享实现 `_u82wstring(const std::string&)` / `_wstring2u8(const std::wstring&)`
  （`libop/base/Utils.h:12-13`、`libop/base/Utils.cpp:59,72`），语义与被删的本地实现**逐字等价**
  （按 `size()` 而非 `-1`、空串返回空、失败返回空）。
- 删除 6 个文件里的 **8 份**重复实现并改调共享版：`libop/op/OpFile.cpp`（`utf8_to_wstring`/`wstring_to_utf8`）、
  `libop/op/OpCrypto.cpp`（同名一对，20 余处调用点）、`libop/network/HttpRequest.cpp`（`wide_to_utf8`/`utf8_to_wide`）、
  `libop/c_api/op_c_api.cpp:1941`（`wide_to_utf8(const wchar_t*)`，`set_dict_pwd` 调用点）、
  `libop/capture/backends/VncCapture.cpp`（`to_u8`）、`libop/net/vnc/VncBindSpec.cpp`（`to_u8`，9 处调用点）。
- **保留** `op::img::utf8_to_wstring`（图像模块带命名空间限定的版本，OCR/YOLO 在用）：
  可区分、跨分层，收进来反而把 base 层绑进图像模块依赖。
- 代码量 9 文件 `+75 / −136`，净 **−61 行**；**无行为变化**。

**二、顺带修掉的既有 bug（静默、只在失败路径出现）**

`libop/binding/BindingSession.cpp:290` 原为 `setlog(L"error vnc spec: %s (%s)", …, vnc_err.c_str())` ——
宽格式 `%s` 期望 `wchar_t*` 却吃 `std::string`，日志实际打 UTF-16 误读的乱码。改 `_u82wstring(vnc_err).c_str()`：

```
改前： error vnc spec: vnc://127.0.0.1:5900|enc=tight (			<- 乱码
改后： error vnc spec: vnc://127.0.0.1:5900|enc=tight (unsupported vnc encoding: tight (auto|raw|hextile|zrle))
```

同类扫描确认全库仅此一处误用（其余 51 处 `setlog(L"…%s…")` 实参均为 `wstring` 或宽字面量，
`ProcessMemory.cpp:1250` 已正确用 `%hs`）。

**三、验证**

- `_wb_build.py` exit 0，`op_c_api_x64.dll`/`op_x64.dll`/`op_test.exe` 均刷新，无新增警告。
- 定向 `--gtest_filter="*File*:*Crypto*:*Http*:*Vnc*:*Dict*"`：**153 条 → 152 PASS / 1 SKIP / 0 FAILED**。
- 全量三次（911 条 / 113 套件）：**第 3 轮 892 PASS / 19 SKIP / 0 FAILED（exit 0）全绿**；前两轮各挂一条
  互不相同的环境抖动项（`AudioTest.RealSessionReadWriteRoundTrip` /
  `ImageColorTest.GdiCaptureRefreshesFrameSizeAfterEnlarge`），单跑分别连续 2 次、3 次 PASS —— 满载时序抖动，
  非回归；本轮未触及 audio/capture。

### 2026-12-11 第八十四批（perf：第三轮提效 opt2 —— 找色块 SSE2 四窗口扫描 / 积分图重建 / 找图判据不变量外提 / OCR 间隙状态机 / C API 样板收敛）

**为什么做**：承接第八十三批"所有算法路径提效 30~50%"，第二轮后重新剖析热点，发现
`FindColorBlockEx` 的内层每窗口都在重算积分图基址、`FindPic` 判据每次都重算阈值。完整报告见
`docs/2026-12/opt2_第三轮算法提效报告_20261211.md`。

**一、A/B 结果**（**同进程成对交替**，一进程内同时载入基线与本轮 DLL，逐样本 A/B/A/B、奇偶交换先手、
报告逐样本比值中位数、每样本校验两侧返回值一致；21 组样本）

| 用例 | 前 (ms) | 后 (ms) | 提升 |
|---|---:|---:|---:|
| `find_color_block_ex_full_scan_nohit` | 4.1155 | 2.4248 | **+40.5%** |
| `find_color_block_ex_full_scan_single_hit` | 4.1082 | 2.4169 | **+38.0%** |
| `find_color_block_ex_dense_early_stop` | 4.2023 | 3.5253 | +15.1% |
| `find_pic_single_mem` | 2.2559 | 1.9067 | +9.0% |
| `find_color_mem` | 0.6053 | 0.6114 | −1.0%（噪声） |

跨进程交替 4 轮独立复核同一结论（`find_pic_multi8_mem` +10.8%、`find_pic_ex_multi8_mem` +4.5%、
`ocr_onnx_mem` +0.6%、`ocr_dict_mem` −2.6%、`cv_imread_bmp` −1.3%，后三项均在噪声带内）。

> **方法论修正（重要）**：同一天更早的"多轮交替 A/B"曾给出 `FindColorBlockEx` no-hit
> 6.4904→4.7485ms（+26.8%），那是**负载虚高**造成的假象 —— 本机常驻负载会让同一个 DLL 的整图 OCR 在
> 400ms 与 3300ms 之间跳（8 倍），两侧被同一漂移因子放大后百分比并不守恒。**今后本仓库性能结论一律以
> "同进程成对交替 + 逐样本比值中位数"为准**，两侧分别起进程的结果只作复核。

**二、落地手法**

| 改动 | 文件 | 收益来源 |
|---|---|---|
| 匿名命名空间 `scan_block_windows`：两行积分图指针外提 + SSE2 一次算 4 个相邻窗口（4×`loadu` / 2×`sub` / `cmpgt`+`movemask`），行尾退回标量 | `libop/image/ImageSearchAlgorithms.cpp` | 找色块全扫两项 |
| `append_int(std::wstring&, int)` 手写十进制（`INT_MIN` 无符号取反）+ `retstr.reserve(maxn*12)`，输出与 `to_wstring` 逐字相同 | 同上 | dense 用例 +7.6%→+15.1% |
| `record_sum` 连续行指针 + 行前缀和叠加上一行；`clear_sum_borders` 只清第 0 行/列 | 同上 | 所有走积分图的路径 |
| `real_match` 的 `reject_slack`/`maxErr` 改为入参，内层不再重算阈值 | 同上 | find_pic |
| `has_internal_ink_gap` 改无分配单趟状态机（净 −5 行），保留 64 档背景直方图 / `min_ink=max(1,w/50)` / 4-bit 量化 | `libop/ocr/OnnxOcrEngine.cpp` | OCR 行内间隙判定 2.10×（函数级） |
| `cv::imdecode` 读文件缓冲改 `unique_ptr<unsigned char[]>`（省 5.7MB memset）+ `buf_size > INT_MAX` 护栏 | `libop/opencv/OpCvHandles.cpp` | 内存占用/健壮性 |
| `call_ret_with_output(op_handle, int*, Func&&)`，17 个同契约包装器收敛（−85/+26 行） | `libop/c_api/op_c_api.cpp` | 代码精简，ABI 不变 |

**三、正确性与 ABI**

- 新增 `ImageColorTest.FindColorBlockExMatchesReferenceRowMajorWindows`（9x7 图、3x2 窗口、`min_matches=3`，
  逐窗口暴力算期望串比对），锁死 row-major 顺序与 `x,y|` 返回格式。
- 新增 `scripts/probes/verify_ink_gap.py`：从 `git show HEAD` 抽旧函数、工作树抽新函数独立编译对比，
  **60125 例 0 不符**，两个方向的阈值变异自查分别被抓（5790 / 12137 例）。函数级微基准 1627.5µs→776.0µs。
- `dumpbin /exports`：538 个 `Op*` **裸名**导出、`?` 修饰名 0 个，与基线 DLL 导出集合 diff **完全一致**。
- 全量回归：911 条实跑 **PASSED 894 / FAILED 0 / SKIPPED 17**（环境项），**零 FAILED**，零回归。

**四、否决项**：OCR 首列哈希/桶哈希/浮点重关联（会收紧容错或漂移，早前已否决）；
按"指针+尺寸"缓存可变图像；OCR 缺省线程数下调（`OP_OCR_THREADS=1..12` 全档位扫描互有交叉，噪声下无法证明）；
C API 整文件自动重构（第二轮试过编译失败已回滚）。

**五、待办（本轮暴露，非本轮引入）**：OCR 偶发空结果（基线 DLL 12 次 1 次、本轮 12 次 2 次，`valid=true`
但 `nchar=0`、`boxes=8 lines=2`）建议单独立项；`FindColorBlockEx` dense 与 `FindPic` 要再往上需改写
积分图构建（行内滑动 + 环形缓冲竖直滑窗）与多模板共享扫描。

### 2026-12-11 第八十三批（perf：第二轮提效 opt2 —— 颜色匹配 SSE2 / 截图整块直填 / BMP 快解 / OCR 线程数，附修 2 个真实缺陷）

**为什么做**：用户要求"所有算法类功能提效 30~50%"，第二轮（opt2）在 round-1 基础上针对内存图像路径做了
逐函数剖析。完整报告见 `docs/2026-12/opt2_第二轮提效报告_20261211.md`，逐岗明细见 `opt2/cap.md`、`opt2/img.md`。

**一、A/B 结果**（`benchmarks/bench2.py`，两侧各跑 3 遍取中位数的中位数，对照 DLL = round-1 交付件）

| 用例 | 前 (ms) | 后 (ms) | 提升 |
|---|---:|---:|---:|
| `find_color_mem` | 1.9435 | 0.6012 | **+69.1%** |
| `get_color_num_mem` | 1.7644 | 0.5558 | **+68.5%** |
| `capture_screen_bmp` | 24.6776 | 13.7289 | **+44.4%** |
| `cv_imread_bmp_1600x900` | 7.6292 | 4.4938 | **+41.1%** |
| `ocr_onnx_mem` | 800.0275 | 592.2744 | +26.0% |
| `ocr_dict_mem` | 508.4249 | 427.6713 | +15.9% |
| `find_str_mem_dict` | 506.3838 | 430.5691 | +15.0% |

其余 14 项持平（其中 5 项微秒级负值，绝对差 ≤1.72ms，代码未改，属进程抖动）。

**二、落地手法**

| 改动 | 文件 | 收益来源 |
|---|---|---|
| SSE2 颜色范围比较（4 像素/次，`subs_epu8` 求 `|a-b|`） | `libop/image/ImageSearchAlgorithms.cpp` | 颜色匹配两项 |
| `biHeight=-h` top-down + 整块 `memcpy` | `libop/capture/backends/GdiCapture.cpp` | 省 768 次行拷贝（−2.35ms） |
| BMP 落盘 256KB 用户态缓冲 `setvbuf` | `libop/image/Image.h:182` | **−11.5ms**（写盘 syscall 风暴） |
| `tryDecodeBmpFast`（仅 BI_RGB 8/24/32bpp，其余回落 imdecode） | `libop/opencv/OpCvHandles.cpp` | `cv_imread_bmp` |
| OCR 缺省线程数 = 物理核数（上限 8，`OP_OCR_THREADS` 可覆盖） | `libop/ocr/OnnxOcrEngine.cpp` | `ocr_onnx` |
| 绑定 `bytearray`/`memoryview` 零拷贝 | `bindings/python/op/api.py` | 跨层 |

**三、顺带修掉的两个真实缺陷**

1. **`ImageColorTest` 方向语义破坏 + 越界读**：4 像素块的启用条件写成 `ndir >= 0 && ndir <= 3`，
   而 `dir=1/2/3` 要求反向遍历、块内却 +1 前进 → `FindColorHonorsAllDirections` FAILED；
   且降序分支 `j -= 4` 无尾部兜底，`j<3` 时读越过行尾 **3 像素**。改为 `ndir == 0`。
2. **`Op::SetPath` 并发写 `std::wstring` → 进程级堆损坏（既有缺陷）**：全量回归曾 2 次 `0xC0000374` 崩溃，
   崩点漂移；用 `--gtest_repeat` 单跑 `ConcurrencyBatchTest.SameInstanceReentryIsObservable` 第 5 次必崩，
   **换 round-1 DLL 同样崩（第 7 次）→ 既有缺陷**。根因是 `m_context->curr_path` 等三处
   `std::wstring` 赋值无锁。`libop/op/OpRuntime.cpp` 加文件级 `std::mutex` 串行化，修后 100 次重复 0 崩溃。

**四、被否决的优化（记录备查）**：字模首列哈希预筛实测 `find_str` −29% / `ocr_dict` −27%，
但它要求首列**逐位相等**才进二分，而原判据允许 ≤`error_tolerance` 差异 → `sim<1` 时漏识别，
按"功能不得减弱"红线否决并整体移除（源码留注释说明）。

**五、验证**：全量 gtest `891 PASSED / 0 FAILED / 0 崩溃`（另 3 连跑 891/889/889）；bench MISMATCH 全绿；
截图逐像素 A/B 0/1049088 diff；变异自查 6 种注入全部 DETECTED。
**单 DLL 交付**：`op_c_api_x64.dll` sha1 `cd5b58ba3024…`。

### 2026-12-11 第八十二批（feat：批F OCR 参数微调 8 个 —— 真落到投影分段/匹配严格度/字典加密）

**为什么做**：dx 的 06-ocr 分类里有一组「识别微调」开关（行距/列距/词距/行高/精确匹配/免字库间距/字典密码）。
OP 这些参数根本没有，识别效果不好时用户只能改图。本批把 8 个开关补齐，并且**每一个都真正作用到
分段或匹配逻辑上**，不是存变量的假接口——每个参数都有「改参数 → 结果变 → 改回 → 复原」的三段式用例。

**一、8 个新导出（裸名，`extern "C"` 块内）**

| 导出 | 落点 |
|---|---|
| `OpSetMinColGap` | `libop/image/ImageSearchAlgorithms.cpp` `binshadowx` 的 `gap_need`（连续空白列下限） |
| `OpSetMinRowGap` | 同文件 `binshadowy` 的 `gap_need`（连续空白行下限） |
| `OpSetWordGap` | `binshadowx` 尾部的相邻块合并阈值 |
| `OpSetWordLineHeight` | `get_rois` 的词块高度上限过滤 |
| `OpSetExactOcr` | `bin_ocr` 强制走逐位全等的 `_bin_ocr`，关掉形近容错 |
| `OpSetColGapNoDict` / `OpSetRowGapNoDict` | 免字库路径（`OpGetWordsNoDict` → `get_rois(5,…)`）专用阈值，优先于通用值 |
| `OpSetDictPwd` | `.dict` 文件级加解密：AES-256-GCM + PBKDF2-HMAC-SHA256(100k)，容器 `opdictv1` |

参数是**进程级全局状态**（`libop/ocr/OcrTuning.h` 单例 + `std::atomic`），与 `SetSimMode` 那批既有开关口径一致；
`-1` = 未设置走历史默认。读回走 `OcrLastProfile` 的 JSON 新字段 `"tuning": {...}`（**密码只回 `dict_pwd_set`/`dict_pwd_len`，
明文绝不进 JSON**，用例专门断言 json 里搜不到密码串）。

**二、两条容易漏的配套设施**
- **参数变化必须让 OCR 记忆缓存失效**：`ImageSearchService::ocr_memo_match` 加了
  `_ocr_memo_tuning_fp != tuning::fingerprint()`。不加指纹的话，改了参数还吐缓存里的旧结果，
  参数看起来就像完全没生效（`TuningChangeInvalidatesOcrMemo` 用例锁这条）。
- **设了密码就不能回落明文**：`Dictionary::read_binary_dict` 在密码非空时只走解封路径，
  解封失败直接返回失败，不再退给大漠文本解析器——否则「密码错」会被文本解析吃成 0 条，加密形同虚设。

**三、验证**
- 构建 exit 0；`dumpbin -exports` 8 个名字全裸名，整个导出表 `?` 修饰名 **0 条**。
- `OcrTuningTest` **11 条全 PASS**（自造 1bpp 点阵图，不依赖 testdata）。
- **8 处变异自查全部按预期变红、还原回绿**：无视 gap 配置（4 红）、word_gap 写 0、max_word_h 写 -1、
  删掉 exact 判据、写字典无视密码、memo 指纹恒等、profile 硬写 -1、去掉区间校验。
- 全量回归 **910 tests / 891 PASSED / 0 FAILED**（19 SKIPPED + 7 DISABLED），对比批E 899/880 正好 +11/+11。

**四、已知边界**
- `word_gap` / `word_line_height` 的语义落在**字块（word rect）**而非字符：本仓库投影分段只切到字块级，
  且字模是定尺度点阵、不做字高归一化，所以 `word_line_height` 实现为「词块高度上限过滤」而不是像素级缩放。
  两点都写进了 `include/op_c_api.h` 注释。
- `dict_pwd` 只作用于 `.dict` 文件的读写（`OpSaveDict`/`OpSetDict`），内存字库路径不落盘，加密无意义。
- 「有密码就必须都对」：设了密码后读明文 `.dict` 会失败（有意为之），混用需显式清空密码。
- `OpSetWordLineHeight(0)` 是合法值且会把所有词块过滤光（上限为 0 什么都不留）；未设置须传 `-1`。
- `*_no_dict` 与通用值是单向回落（专用 `-1` → 通用值 → 历史默认 1），不做 max/min 合成。
- 参数是进程级共享，多实例并发识别时会互相影响（无 per-handle 通道可用）。

### 2026-12-11 第八十一批（feat：批E 内存类型化搜索 4 + 进程管理侧 5，顺手修掉 FindData 的堆写越界）

**为什么做**：dx 的 12-memory 分类里，用户拿到的找值接口是按类型（整数/浮点/字符串）给的，OP 只有
`FindDataEx` 的十六进制特征码；进程侧还缺「查某地址属于哪个内存区」「释放远程内存」「取远程 API 地址」
「取命令行」。本批把这两块补齐，并且**不新写扫描器**——类型化搜索只是把值序列化成小端特征码后
复用已验证的 `FindData`，分块、跨块漏检、区域保护、range 表达式全部沿用同一套逻辑，语义天然一致。

**一、9 个新导出（全部裸名，`extern "C"` 块内）**

| 导出 | 说明 |
|---|---|
| `OpFindInt(h, hwnd, range, type, value, step, count)` | type 口径同 `OpReadInt`：0=i32 1=i16 2=i8 3=i64 4=u32 5=u16 6=u8；负数走补码 |
| `OpFindFloat` / `OpFindDouble` | 按 IEEE-754 **精确位模式**搜（不做 epsilon 容差） |
| `OpFindString(h, hwnd, range, value, type, step, count)` | type 0=ANSI/GBK 1=UTF-16LE 2=UTF-8；**特征码含结尾 0**，空串直接返回空（不退化成"匹配一切"） |
| `OpVirtualQueryEx` | JSON `{"ok":1,"base","size","state","protect","type"}` |
| `OpFreeProcessMemory` | `VirtualFreeEx`；`free_type=0` 走 `MEM_RELEASE` 且 size 强制 0 |
| `OpGetRemoteApiAddress` | 目标模块导出地址（大写 hex） |
| `OpGetCommandLine` | 目标进程命令行（`NtQueryInformationProcess` → PEB 兜底） |
| `OpOpenProcess` | **不返回裸句柄**（会与既有句柄缓存冲突且必泄漏）：只回答"能否以读写权限打开"，pid 走 out |

step/count/返回串语义与 `OpFindDataEx` 逐字相同（step<=0→1，count<=0→1024）。

**二、顺手修掉一个既有堆写越界（重要）**
`libop/memory/ProcessMemory.cpp` 的 `FindData` 为「跨块防漏检」会多读 `m-1` 字节（m=特征码长度），
但缓冲区只按 `chunk_cap` 分配 → **搜索范围 < 16MB 且特征码 > 1 字节时 `ReadProcessMemory` 直接写到堆尾之外**。
改成 `vector<uchar> chunk(chunk_cap + kMaxPattern)` 并写明理由。类型化搜索的用例全是「小范围 + 4/8 字节
特征码」，正好踩中这条既有裂缝——不修就是拿堆损坏换功能。

**三、验证**
- 构建 exit 0；`dumpbin -exports` 9 个名字全裸名（`OpFindInt` / `OpFindString` / `OpVirtualQueryEx` …）。
- `MemoryTypoTest` **19 条全 PASS**；连 `MemoryReadWriteTest.*` 一起跑 31/31 PASS。
- 用例设计：全部打到自建 `VirtualAlloc` 页，**按地址范围**判定命中落在页内；反向断言（改特征值/改类型
  → 必须 0 命中）；UTF-16 专门验「必须带结尾 0，否则 `AB` 会误命中 `ABC`」。
- 三处变异自查（改坏→必须红→还原回绿）：小端改大端（4 红）、去掉 UTF-16 结尾 0（2 红）、无视 count 上限（1 红）。
- 全量回归 899 tests / 879 PASSED / 1 FAILED（已知 `AudioTest.RealSessionReadWriteRoundTrip` 无音频设备）+ 19 SKIPPED。

**四、已知边界**
- `OpGetRemoteApiAddress` / `OpGetCommandLine` / `OpOpenProcess` 的**远程**分支没有受控子进程载体，
  只验到本进程路径全通（`RemoteApiAddressMatchesLocalGetProcAddress` 与本地 `GetProcAddress` 逐位相等）
  + null/非法参数 fail-closed。远程端到端要另开批（起一个 notepad 载体）。
- `OpFindString` 受底座 `kMaxPattern=256` 约束 → UTF-16 最多 127 字符、UTF-8/ANSI 最多 255 字节。
- Float/Double 是精确位模式匹配，需要容差的场合得另加 API。
- `tests/c_api_null_handle_test.cpp` 是生成件且已落后于 `op_c_api.h`（生成器能解析出 530 条声明），
  本批**没有**重跑生成器（会连带改动其它批次的覆盖口径），改用 `BatchENullHandleContractFailsClosed` 覆盖这 9 个导出。
- 一次全量跑里出现过一次 `0xC0000374` 堆损坏（死在 `WindowStateTest`，新代码尚未执行），未复现，
  且 `WindowStateTest.*` 单跑 18/18 PASS，暂记为待观察项。

### 2026-12-10 第八十批（feat：批D-2 句柄池打通 Python —— numpy 零拷贝桥 + 12 个句柄化运算）

**为什么做**：批 D-1 只让 OpenCV 系「能拿句柄」，但句柄在 Python 里没法用——numpy 是 Python 侧
事实上的图像类型，不能互转就还是要落盘中转。本批把两头补上：Python 的 `to_numpy`/`from_numpy`
（零拷贝），以及 12 个句柄进出的运算（拆分/合并/按位/距离变换/漫水填充/最值定位/绘制等），
让「读图 → 一串运算 → 回写」全程不落盘。

**一、Python 零拷贝桥（`bindings/python/op/_ffi.py` + `api.py`）**

| 接口 | 说明 |
|---|---|
| `to_numpy(source, flags=0, copy=False)` | 路径或句柄 → `ndarray`。默认**零拷贝可写视图**（`arr.ctypes.data == cv_data_ptr()`），改数组即改池内图 |
| `from_numpy(arr)` | `ndarray` → 句柄（深拷贝进池）；限 uint8/int32/float32/float64，2 维=单通道、3 维=3/4 通道 |
| `cv_imread/cv_from_buffer/cv_clone/cv_info/cv_data_ptr/cv_release` | 句柄生命周期直通 |

关键实现：`to_numpy(路径)` 的句柄由返回数组**托管**——`_CvHandleGuard` 挂在承载像素的 ctypes
数组上，数组随 ndarray 的 base 链存活，数组被回收时 `__del__` 自动 `cv_release`。这样「数组活着
句柄就活着，数组死了句柄就释放」，不会漏也不会提前释放。

**二、12 个句柄化运算（C 侧，`op_c_api.cpp` +594 行，DLL 侧全裸名）**

`OpCvImwrite` / `OpCvImdecode` / `OpCvToGrayEx` / `OpCvThresholdEx` / `OpCvCvtColorEx` /
`OpCvResizeEx` / `OpCvSplit` / `OpCvMerge` / `OpCvAdaptiveThreshold` / `OpCvBitwise` /
`OpCvDistanceTransform` / `OpCvFloodFill` / `OpCvMinMaxLoc` / `OpCvDraw`。
既有文件级同名导出（`OpCvToGray`/`OpCvThreshold`/`OpCvResize`）不动的，句柄版一律 `Ex` 后缀。

Python 侧再包一层 `cv_gray_h` / `cv_threshold_h` / `cv_cvt_color_h` / `cv_resize_h` / `cv_split_h` /
`cv_merge_h` / `cv_adaptive_threshold_h` / `cv_bitwise_h` / `cv_distance_transform_h` /
`cv_flood_fill_h` / `cv_min_max_loc_h` / `cv_draw_h` / `cv_imwrite_h` / `cv_imdecode_h`：
C 侧要求 `out` 是已存在的占位句柄（本批不代调用方创建），Python 自动造 1×1 占位、成功即交出、
失败立刻回收，调用方只管「入参句柄 → 出参句柄」。

**三、两条契约改动（都是修真实隐患，不是风格偏好）**
- `OpCvSplit`：超出输入通道数的输出参数**一个字节都不动**。原实现对多余句柄调 `release()`，
  会把调用方手里**别的图**销毁。
- `OpCvMerge`：`img1..img4` 中间出现空洞（如 `ch1 + 0 + ch3`）现在**明确失败**。原实现遇到
  第一个 0 就 `break`，静默少合并一路，调用方以为拿到 3 通道实际只有 2 通道。
- 统一契约：**运算失败时 `out` 的内容一字不动**（结果先落在局部 `cv::Mat`，成功后一次性 `replace()`）。

**四、验证**
- 构建 exit 0（只剩既有 `warning C4190`/`D9025`）。
- `CvHandleOpsTest` 14 条全 PASS；全量回归 **880 tests / 861 PASSED / 0 FAILED**（12 SKIPPED + 7 DISABLED），
  对比批 D-1 基线 866/847：+14 注册 / +14 PASS，FAILED 仍为 0。
- Python 探针 `scripts/probes/py_cv_handle_smoke.py` **60 条断言全 PASS**（含 11 条反向断言：
  非法句柄、多通道喂单通道接口、越界种子、坏 spec、坏字节、int8/4 维数组等必须失败）。
- 反证自查 4 处（改坏 → 必须红，均已还原）：`OpCvResizeEx` 插值写死 INTER_LINEAR → 用例红；
  `OpCvThresholdEx` type 写死 BINARY → 用例红；Python 侧 `to_numpy` 强制拷贝 → 零拷贝断言红
  （并连带 4 条）；`cv_release` 变空转 → 托管释放断言红。**「恒真断言」用这个办法能当场暴露。**

**五、已知边界**
- 句柄仍是裸 `int64`，没有 magic + 世代号：陈旧句柄会失败（池内已删除），但**伪造的随机 int64**
  只要撞上仍在池里的号就会被当成有效句柄。要彻底解决需改句柄编码，属后续批次。
- `OpCvGetData` 不做运行时尺寸护栏，调用方须先用 `OpCvGetInfo` 取尺寸再读。
- `OpCvDraw` 的 spec 只覆盖测试用到的子集（图元 + 坐标 + 颜色 + 线宽），坏 spec 保证「不画半个图元」+ 返回 0，不做全量语法校验。
- `OpCvDistanceTransform` 的 `mask_size=3/5` 是**近似**欧氏距离（5×5 图实测偏差 0.135~0.180），只有 `mask_size=0`（`DIST_MASK_PRECISE`）精确。
- 没做 `CvImshow`（需零依赖 GDI 窗口 + 消息循环，与自动化场景冲突）与 `CvSkeletonAStar`（要先做骨架→A* 地图句柄化，依赖 `OpSetAStarMap` 改造，独立一批）。

### 2026-12-10 第七十九批（feat：批D-1 图像句柄池地基 —— OpenCV 系从「文件进出」升级为「句柄进出」）

**为什么做**：现有 39 个 `OpCv*` 全是 `src_file → dst_file` 文件级接口，无法串联运算，也无法与
截图/OCR/YOLO 共享同一帧（每调用一次都要落一次盘）。dx 的 `Cv*`/`Np*` 能互传 `int` 句柄，靠的
就是一个全局句柄表。这是批次 D 的地基，也是 `to_numpy`/`from_numpy`（下一段）的前提。
OpenCV 早已静态链接进单 DLL（`opencv_core500` + `opencv_imgproc500`），**句柄池本身零体积增量**。

**一、新增 6 个 C API（全部裸名导出，`dumpbin /exports` 已核）**

| C API | 说明 |
|---|---|
| `OpCvImread(handle, path, flags)` | 读图入池，返回句柄；失败返回 0。`flags<=0` 视为 `IMREAD_UNCHANGED`（0 不是 `imdecode` 合法值，不能直接透传） |
| `OpCvFromBuffer(handle, data, w, h, channels, dtype)` | 裸内存入池（深拷贝，调用方 buffer 可立即释放） |
| `OpCvClone(handle, src)` | 深拷贝出一条独立句柄 |
| `OpCvGetInfo(handle, img, *w, *h, *c, *dtype, *ret)` | 取尺寸/通道/类型；非法或陈旧句柄返回 0（与「尺寸为 0」区分） |
| `OpCvGetData(handle, img)` | 取像素首地址（零拷贝） |
| `OpCvRelease(handle, img)` | 释放；重复释放/陈旧句柄返回 0 |

实现：`libop/opencv/OpCvHandles.h`（76 行）+ `.cpp`（187 行），`OpCvHandlePool` 单例。

**二、四个设计契约（写进头文件与实现注释）**

1. **句柄单调递增、永不复用**（`std::atomic<int64_t> next_handle_{1}` + `fetch_add`）：Release 后的
   陈旧句柄必然查找失败。复用句柄会让「陈旧句柄必须失败」这条反向断言无法成立。
2. **上限 4096**（`kMaxHandles`）：超限 `insert` 返回 0，进程级泄漏退化为**显式失败**而非慢速 OOM。
3. **dtype 对外口径 0=uint8 / 1=int32 / 2=float32 / 3=float64**，与 OpenCV depth 解耦
   （内部映射 `CV_8U/CV_32S/CV_32F/CV_64F`）；遇到未知 depth 让 `OpCvGetInfo` 返回 0，不瞎编一个。
4. **`get()` 返回 `cv::Mat` 浅拷贝**（引用计数保活）：调用方持有期间即便并发 Release 也不会 UAF；
   `OpCvGetData` 的裸指针则**不持引用**，Release 后立即失效——调用方必须先拷走（已三处写明）。

**三、两个踩坑（都写进注释防复发）**

- **中文路径**：`cv::imread` 的 `std::string` 入参在 Windows 下按 ANSI 解释，中文/日文路径打不开。
  必须 `_wfopen_s(..., L"rb")` 全量读入 + `cv::imdecode`（既有 `opcv::helpers::loadImageFromFile` 同款）。
  测试侧造图同理不能用 `cv::imwrite`，改 `_wfopen_s` + `cv::imencode(".bmp")`。
- **行步长**：`matFromBuffer` 用 `CV_ELEM_SIZE(type) * width`（含通道数）。另注意
  `cv::Mat(rows, cols, type)` 这个构造**会分配整幅图像**，不能拿它当「只算步长」的探针。

**四、验证**

- 新增 `tests/cv_handle_test.cpp`（suite `CvHandleTest`，8 条）：BMP 落盘 → Imread → GetInfo/GetData
  逐像素校验 → Clone 独立 → **Release 后 GetInfo/GetData 必须失败** → FromBuffer 像素级往返 →
  通道/dtype 映射 → 入池后改源 buffer 不影响池内（证明深拷贝）→ 中文路径 → 超 4096 上限拒绝 →
  非法入参全拒绝。**8 tests / 8 PASSED**。
- **反向验证**（仓库约定「故意改错必须 FAIL」）：把 `OpCvGetInfo` 的 empty 分支改成伪造
  `width=4,height=4,channels=3,ret=1,return 1` → 重编译 → **2 FAILED**
  （`CloneIsIndependentAndStaleHandleFails`、`RejectsInvalidHandleInputs`），还原后回到 8/8。
  说明断言真在验行为，不是恒真。
- **全量回归**：`866 tests / 847 PASSED / 19 SKIPPED / 0 FAILED`（135 s；排除本机会崩的
  `RunAppLaunchesShortcut`）。中途一次 run 出现过 `WgcTest.NormalAutoCapturesPlainWindows` 红，
  单独起进程连跑 3 次全 PASS、`WgcTest.*` 整套也 PASS，属 CLAUDE.md 记载的 WGC 进程级熔断/隔离
  抖动，与本次改动无关（未碰 `libop/capture/`）。

**五、已知边界（未做，如实记录）**

1. 句柄是「本池发出的 int64」而非类型安全句柄：跨池/伪造值查不到即返回 0（实际安全），但没有
   magic + 世代号校验。
2. `OpCvGetData` 不带尺寸，只能配 `OpCvGetInfo` 用；按猜测尺寸读会越界。加运行时护栏需每像素记账，
   会拖慢热路径，故只做契约约束。

**下一步（批 D-2）**：`to_numpy`/`from_numpy` 零拷贝桥 —— 用 `numpy.ctypeslib.as_array` 包这两个导出，
并用 ndarray 的 `base` 挂住句柄生命周期（`__del__` 里 `OpCvRelease`）以杜绝 use-after-free。

### 2026-12-10 第七十八批（feat：批B 窗口枚举/鼠标模拟 + Python 绑定三层补齐；补记批 A/C）

> 批 A（INI 全家桶 + RGB2BGR/BGR2RGB，`8b81d9d`）与批 C（系统信息 30 接口，`44edb70`）
> 当时只提交了代码与用例，没有 CHANGELOG 记录，本批一并补记。

**一、批 B：窗口枚举 4 + 鼠标模拟 3**

| C API | C++ | 说明 |
|---|---|---|
| `OpGetWindowThreadId` | `GetWindowThreadId` | 句柄非法返回 0（用 0 而非 -1 表示"没有"，调用方别当错误码） |
| `OpEnumWindowByProcessId` | `EnumWindowByProcessId` | 按 **pid** 枚举（原有 `EnumWindowByProcess` 按进程名）；filter 位 1=标题包含 2=类名包含 4=下钻一层 8=owner 为空 16=仅可见 |
| `OpEnumWindowSuper` | `EnumWindowSuper` | 条件串枚举，返回逗号分隔 hwnd；`find_type` 0=列表 1=只取第一个；`sort` 0=Z 序 1=可见优先 |
| `OpFindWindowSuper` | `FindWindowSuper` | 单窗口条件判定（不搜索） |
| `OpSetSimMode` | `SetSimMode` | 0=SendInput 硬件级（默认）1=PostMessage 消息级（不动真实光标） |
| `OpGetMouseSpeed` | `GetMouseSpeed` | 系统指针速度 1~20 |
| `OpEnableMouseAccuracy` | `EnableMouseAccuracy` | 1=关系统指针加速 |

spec 语法（`enum_window_super` / `find_window_super` 共用 `parse_window_super_spec`）：
`class=`（`~` 前缀=包含）、`title=`（`~` 前缀=包含）、`process=`（basename 比）、`pid=`、
`parent=`（wcstoll base 0，支持 0x）、`level=`、`visible=`、`enable=`、`regex=1`；
`|` 与 `&` 都是「与」分隔；**未知键静默忽略**（dx 兼容）；一个已知键都没有 → 非法，返回空
（不退化成"枚举全部"）。

**二、修掉的真实缺陷：`parent` 与 `level` 互斥校验**。原实现里

```cpp
if (spec.has_parent) { if (!spec.has_level && GetParent(hwnd) != spec.parent) return false; }
```

一旦 spec 带 `level` 就把 parent 校验整个跳过，`parent=<手上有句柄的根>&level=0` 会把**整个桌面**
返回；同 `window_level_from_desktop` 把顶层窗口算成 level=1、孙窗口算成 3，与 dx 语义错位。
改为 `window_depth(HWND)`（`depth=-1` 起逐 `GetParent` 递增，顶层=0），parent 始终强制校验
（`parent=0` 即顶层），level 单独叠加：`base = has_parent ? depth(parent) : -1;
depth(hwnd) - base - 1 != level` 则失配（带 parent 时 0=直接子窗口）。
**反向验证**：修前 `WindowApiBatchBTest` 有 3 条红（level/parent/visible 组合），修后 15/15 绿
—— 断言确实咬住了缺陷，不是恒真。用例 10 条窗口 + 5 条输入（`tests/window_input_batchb_test.cpp`）。

**三、Python 绑定三层补齐（批 A/B/C 的新 API 一条没进绑定）**

`scripts/run_tests.ps1` 前置门禁 `scripts/check_swig_sync.py` 实测报 **43 个方法缺失**，
三层都缺同样的 43 个：

| 层 | 修法 | 结果 |
|---|---|---|
| SWIG | `swig -python -c++ op.i`（4.4.1）重生成 `op_wrap.cxx` / `pyop.py` | def 471 → **513** |
| Python 包 | `cp swig/pyop.py python/pyop/_binding.py` | 与 pyop.py 完全一致 |
| ctypes | `_ffi.py` +73 条签名、`api.py` +316 行 | 公开 def 458 → **505**，门禁 5 个 [OK] |

顺带修了 SWIG typemap 缺口：`op.i` 原本只有 `long*/LONG_PTR*/size_t*/std::wstring&` 的
`%apply ... OUTPUT`，没有 `double *`，导致 `GetCpuUsage(out double*)`、`RGB2HSV/Hex2HSV`、
`ReadDouble`、`JsonGetNumber`、`GetRandomDouble` 的 double 输出形参在 Python 侧变成**必填输入参数**
（`GetCpuUsage() missing 1 required positional argument: 'usage'`）。补
`%apply double *OUTPUT {double *}` 后签名变干净：`GetCpuUsage()` → `[16.4, 1]`、
`RGB2HSV(255,0,0)` → `[0.0, 100.0, 100.0, 1]`。

**四、回归**（本机 Win10 1909）

```
op_test.exe --gtest_print_time=0 --gtest_filter=-*WindowServiceTest.RunAppLaunchesShortcut
858 tests from 109 suites → 841 PASSED / 0 FAILED / 10 SKIPPED / 7 DISABLED，exit 0
```

SKIPPED 全是环境项（WGC 进程级熔断、缺素材的 OpenCv 真实图、ExitOS/SetUAC 高危跳过、VNC）。
本轮新增 `tests/system_net_time_real_test.cpp` 用**本地 UDP 应答器**验 NTP 解析，不依赖外网。

**五、发布件同步（注意：默认参数会同步错目录）**

`op_c_api_x64.dll` 61,585,920 B sha1 `b3eb4270db61`、`op_x64.dll` 61,604,352 B sha1 `97f6df7cb417`
→ OPTool 四个 Dll 目录 + 仓库 `bin/x64`、`bindings/python/op/bin/x64`；18 个新导出
`GetProcAddress` 逐个可解析（`OpSwapRB` 只有 C++ 方法没有 C 导出，Python 侧 `swap_rb` 走 `OpRGB2BGR`）。

**踩坑**：`D:\AutoPro\OPTool\sync_op_dll.py` 的默认 `--src` 仍指向旧仓库
`D:\AutoPro\op-master\op\build\nmake-x64-Release\libop`，不显式传
`--src D:\AutoPro\op-master\onedll\build\nmake-x64-Release\libop` 会逐项打印"已是最新"、
把 13:43 的旧 DLL 当成本次构建（正是"修复没生效"的经典假象）；且它第 5 步的 SWIG 同步目标仍是
旧仓库 `bin/x64`，会 `FileNotFoundError` 中断，本次手工补了 `onedll/bin/x64` 与
`bindings/python/op/bin/x64`。另：onedll 构建目录缺 `onnxruntime*.dll`/`tools.dll`/`op_x86.dll`
（单 DLL 交付后 ORT 已静态化），脚本按"必需"清单会直接拒跑，需从旧构建目录补齐伴生文件。

### 2026-12-10 第七十七批（size：单 DLL 体积无损压缩 —— 资源段 XPRESS-HUFF，−6.3%）

按用户规则「精度有差距就不压缩」，本轮**不动模型精度**，只压资源段字节：

| 指标 | 线上基线 | 本批交付 |
|---|---|---|
| 文件体积 | 65,647,104 B（62.61 MiB） | **61,513,216 B（58.66 MiB）** |
| 变化 | — | **−3.94 MiB（−6.3%）** |
| OCR 精度 | 基准 | **26/26 逐字完全一致，0 差异** |
| OCR 速度 | 基准 | 交替对比 1.010 / 0.893，无劣化 |
| 依赖 | 单 DLL | 单 DLL（不变） |

**做法**：`.rsrc` 段 30.69 MiB（占 48.8%）存的是原始 ONNX 权重。改为存放
`"XPHU" + uint32 原始长度 + XPRESS_HUFF 流`，`OnnxOcrEngine::LoadRes()` 按魔数分流解压回
原始字节 —— 交给 ORT 的字节与 fp32 **完全相同**，所以识别结果零差异。解压只在引擎首次初始化
（`ocr_warmup()` 0.315s 含解压 + session 创建），不在识别热路径。

**为什么选 XPRESS-HUFF 不选 LZMA**：ntdll 自带 `RtlDecompressBufferEx`，**零新增依赖**；
压缩率 86.4% vs LZMA 的 83.7%，只差 0.83 MB，不值得往仓库里塞 7z SDK。

**20% 目标未达成的诚实记录**：达到 20% 只有动模型精度一条路，两条都实测有差异且已否决 ——
INT8 动态量化（−34.4%）识别**全崩**（26 图 25 张输出空串）；fp16（−15.7%）有 1 处字符差异
且 CPU 上慢 37%。无损压缩的极限就是权重字节的可压缩性（86.4%），这是熵上的上限。
再往下压只能换更小模型或上壳，均属换引擎/破坏可维护性，不在本轮做。

**反向验证**：把 `memcmp(blob, "XPHU", 4)` 判据故意改坏后重编，`ocr_warmup()` 仍返回 True
但 OCR 全部返回空串 —— 证明当前 26/26 一致确实由解压分支实现，不是碰巧。

**回归**：807 用例 / 2 FAILED（`AudioTest.RealSessionReadWriteRoundTrip` 并发抖动，单跑 PASS；
`RegistryApiTest.StringAndDwordRoundTrip` 空名默认值项，与本改动无关——它走 `OpRegistry*`，
本轮只改了 `libop/ocr/OnnxOcrEngine.cpp`）。零回归。

报告：`docs/2026-12/单DLL体积压缩报告_20261210.md`；脚本 `scripts/build/make_packed_models.py`。

### 2026-12-10 第七十六批（fix：单 DLL 交付更正 —— 改用真 fp32 模型，撤销两条错误结论）

**更正先行**：第七十五批有两处错误结论，本批如实纠正并保留记录以便追溯。

- 错误一：写"采用 fp32 交付"。实际 `_configure_onedll.py` 指向的 `ocr_models_fp16/` 内的模型与 `ocr_models/` 下同名文件 **SHA1 完全相同**（rec `32b8d345f097`），即 fp16 量化版。那次 47.66 MiB 是 fp16 精度。
- 错误二：写"fp16 体积无收益（0.07%）"。那是拿两份**同为 fp16** 的副本互相比，对照组选错。

**正确对照**：fp16 rec = 10,624,398 B（`32b8d345f097`）；fp32 rec = 21,159,418 B（`d0a6741dc5c9`，在 `v6_fp32_backup/`）。体积降低 15.17 MiB **全部来自模型 fp16 化**，代码段优化几乎无贡献。

按用户指令"要精度，FP32 保持精度第一"，已把 `ocr_models/` 换回 `v6_fp32_backup` 原始模型并重新构建：

| 项目 | 结果 |
|---|---|
| 体积 | 65,890,816 B（62.84 MiB） |
| `.rsrc` | 30.69 MiB（与线上旧版一致） |
| OCR 精度 vs 线上基线 | **26/26 逐字完全一致** |
| OCR 速度 vs 线上基线 | 24,949.7 ms vs 34,704.0 ms（**快 28.1%**） |
| 单 DLL | 空目录单文件加载，OCR warmup=1，10 个新接口全部可用 |
| 全量回归 | 807 用例 / 791 PASS / 1 FAILED（既有环境项） |

**踩坑**：`.onnx` 换文件不会触发 `ocr_models.rc` 重编，必须手动删 `CMakeFiles/*/ocr_models.rc.res`，否则体积不变（本次一度仍为 47.66 MiB）。

报告：`docs/2026-12/单DLL交付报告_fp32_20261210.md`（取代旧的 `单DLL交付决策_fp16对比_20261210.md`）。

### 2026-12-10 第七十五批（docs：单 DLL 体积压缩探索 —— fp16 实测，结论已被第七十六批更正）

按用户判定规则（"fp16 与 fp32 精度差距不大就压，有差距就不压；只要单 dll"）做实测，结论是**不压**：

- **精度**：26 张真实图 × 3 次，`identical = 24/26`。真差异 1 处 —— `16.bmp` 第 139 字符 fp32 读 `H`、fp16 读 `1`（低对比度区域误识）；另 `17.bmp` 仅全角/半角括号之差，不计入误识。两版在全部图上 3 次运行均稳定，差异源于模型精度而非抖动。
- **速度**：同语料 fp32 17,132.1 ms vs fp16 20,897.2 ms，**fp16 慢 22%**（CPU EP 无原生 fp16 内核，需逐算子转换）。
- **体积**：`make_fp16_models.py` 把模型 30.69 MB → 15.52 MB，但最终 DLL 仍 49,977,344 B，净值 ≈ 0（0.07%）。fp16 是精度/速度/体积三输。

**交付**：`op_c_api_x64.dll` 49,977,344 B，`dumpbin /dependents` 无 `onnxruntime*.dll`（真单 DLL），导出 472 个且旧版 461 个全部保留（`missing_from_new` 为空）。

**ORT 调参对比**（用户追加要求）：临时加 `--gopt` 覆盖图优化级别，测完已完整回退（`grep -c gopt libop/ocr/OnnxOcrEngine.cpp` → 0）。结论是默认参数已最优：`gopt=0/1` 慢 48~57%；`gopt=2` 首测快 1.2% 但复测反慢 9%，属噪声；线程细扫显示 6/8 线程明显劣于 4，不设 intra-op 线程（ORT 默认）最快（13594.5 ms vs threads=4 的 16536.7 ms）。故**保持现有默认策略不动**。

**回归**：807 用例 / 790 PASS / 2 FAILED（`CaptureModeTest.DownCpuAddsDelayAfterEachCapture` 时序抖动、单跑 PASS；`RegistryApiTest.StringAndDwordRoundTrip` 空名默认值项），与单 DLL 改造前完全一致，零新增失败。

报告：`docs/2026-12/单DLL交付决策_fp16对比_20261210.md`；可复现探针 `scripts/probes/ocr_ab_fp16.py`、`tune_ocr.py`、`tune_threads.py`。


### 2026-12-10 第七十三批（fix：系统录制轮询通道漏录注入轨迹 + 序列化越界）

第八批"键鼠录制"上线后，实机验收发现两个**只有在真实业务路径下才会暴露**的缺陷。

#### 1. 轮询补点通道绕过了注入过滤（功能语义错）

`SystemInputRecorder` 有两条采集通道：

| 通道 | 判据 | 能否识别注入 |
|---|---|---|
| 钩子 `WH_MOUSE_LL/WH_KEYBOARD_LL` | `MSLLHOOKSTRUCT.flags & LLMHF_INJECTED` | 能 |
| 轮询补点 (`poll_interval_ms`) | 只 `GetCursorPos()` | **不能** |

于是 `capture_injected=0`（默认"只录真人"）时，程序注入一段鼠标轨迹 → 钩子把每条都滤掉 →
**轮询把每个位置当成真实移动补一条**。用户看到的是：明明关掉了注入采集，还是录到一条完整的机器轨迹。
实测一次 30 步注入，录到 **30 条**，全部来自轮询通道。

修法（`libop/input/SystemInputRecorder.cpp`）：

- `Impl::injected_quiet_until_ticks` + `Impl::kInjectedQuietMs = 40`：钩子每滤掉一条注入事件
  就把"轮询静默截止时刻"往后推 40ms（连续注入会不断续期）。
- 真实（非注入）事件调用 `note_real_input()` 立刻清零 —— **基准是否可信必须由事件本身重置**。
- 轮询在静默期内不补点；静默刚解除时若 `last_valid == false`，只把当前位置登记为新基准、
  不落盘。

后两条是踩出来的：只做第一步时，窗口刚过期轮询仍拿"窗口前的旧位置"当基准，把整段注入位移
当成一次跳跃补 1 条；改成窗口内置 `last_valid=false` 后，下一次轮询又把**当前**（仍是注入后的）
位置当基准落盘，漏 2 条（相隔 724ms）。所以"抑制到看见第一条真实事件为止"才是正确语义。

- 新用例 `SystemInputRecorderHookTest.PollChannelDoesNotLeakInjectedMovement`：
  `poll_interval_ms=8` + `capture_injected=0`，注入 12 步位移，断言 `stats().events == 0`。
  **注意**：已有的 `InjectedEventsFilteredByDefault` 用的是 `poll_interval_ms=0`，根本不走轮询，
  恰好绕开了本缺陷 —— 这就是为什么旧用例全绿而功能是坏的。
- **反向验证**：加 `OP_DISABLE_QUIET` 短路 `note_injected_input` 后重跑 →
  用例报"轮询通道把注入轨迹补录进来了 **11** 条"并 FAILED；恢复后 PASS。

#### 2. `OpInputRecordSystemEx` 的 STATE/STOP 返回非法 JSON

`swprintf_s` 里用裸 `%s` 塞 Windows 路径，`D:\AutoPro\...` 反斜杠产生 `\A` 非法转义 →
Python `json.loads` 直接抛 `Invalid \escape`。改为先拼前缀、再用 `json_escape()` 拼路径；
`last_error()` 同样处理。

#### 3. 补齐 Python 绑定

`bindings/python/op/_ffi.py` 缺 4 个 `OP_CALL` 原型（`OpInputRecordSystem` /
`OpInputRecordSystemEx` / `OpSetPlaybackSmooth` / `OpGetPlaybackSmooth`）。
ctypes 缺原型会按 `int` 返回并**截断指针**，在 x64 上表现为随机崩溃而非报错。

#### 验证

- 端到端（`workbench/sysrec_verify.py`，用 OP 自己的 `move_to` 当注入器，与真实业务同路径）：
  - A `capture_injected=0` + 注入 → `events=0`、`skipped=30`
  - B `capture_injected=1` + 注入 → `events=31`，`sx/sy`、`hwnd` 齐全
  - C/D 引点开关：`LOAD=31`，`smooth_on=113`，`smooth_off=31`
- 全量回归：**832 用例 / 803 PASS / 2 FAILED**，两条均为既有项
  （`HookCaptureTest.BindLoadsMissingGraphicsAndInputModulesOnDemand` 环境项、
  `CaptureModeTest.DownCpuAddsDelayAfterEachCapture` 时序抖动，单跑 PASS）。


### 2026-12-10 第七十三批【opt2 · 提效线】（perf：OCR 找字 / 找图 / OpenCV 找图提速 —— 全量基准实测）

本批在**独立工作副本** `D:\AutoPro\op-master\op-perf`（git worktree，原始 `op/` 一字未改）里做性能优化，
口径：**同一台机器、同一次会话**内用同一份 `benchmarks/bench.py` 跑原始 DLL 与优化后 DLL 对照，
基准原始数据见 `benchmarks/results_orig_same_run.json`，完整报告见
`docs/2026-12/op-perf提效报告_20261210.md`。全部改动**只做等价优化**：不改判定阈值、不改扫描方向、
不改早退条件、不改坐标口径。

| 基准项（中位数） | 原始 | 优化后 | 变化 |
|---|---|---|---|
| `ocr_dict`（768x560 三行字，内置点阵 + ONNX det） | 5601.59 ms | 444.26 ms | **-92.1%** |
| `find_pic_single`（1366x768 找 60x60） | 5.59 ms | 2.35 ms | **-58.0%** |
| `find_pic_multi8`（同图找 8 个） | 5.66 ms | 2.38 ms | **-57.8%** |
| `cv_match_template_screen`（OpenCV 找图，未命中） | 100.29 ms | 49.78 ms | **-50.4%** |
| `capture_only_1366x768` | 33.12 ms | 16.87 ms | **-49.1%** |
| `find_color`（单色多段） | 2.13 ms | 1.73 ms | -18.6% |
| `cv_match_template_hit`（OpenCV 找图，命中） | 69.71 ms | 48.88 ms | -29.9% |
| `find_pic_ex_multi8`（找 8 个 + JSON 解析） | 16.23 ms | 13.09 ms | -19.3% |

目标项（OCR / 找图 / OpenCV 找图）**全部达到 ≥50%**；`find_color`、`cv_match_template_hit`、
`find_pic_ex_multi8` 未达标的原因与后续空间写在报告"未达标项"一节（余下成本分别是整图灰度固定开销、
17ms 截图 + 单线程建塔/粗匹配、8 份线性工作量）。

#### 1. OCR 找字：点阵位打包 + popcnt（12.9×）

`libop/ocr/OcrTypes.h` 的 `word1_t` 内新增 `std::array<uint8_t,40> packed`，`libop/ocr/libop.cpp`
的 `init()` 里按 `packed[(idx*40)+i*4+b] |= uint8_t(1u << bit)` 预打包（bit 即 `bitmap_at(16*16)`
的扫描下标），`part_match` 原逐像素 `not_matched_count++` 改为先按行异或再
`_mm_popcnt_u32`（`<intrin.h>`）。`_bin_ocr` 里的 `dot_match_count` 也改走 `packed`（省掉每次 `_mm_and_si128`）。
另：OCR 的 `--device=N`（DirectML）沿用第七十二批的 `TryAppendDml`，无 DML 时自动回退 CPU。

#### 2. 找图：SSE2 SAD + 单趟灰度积分图

- `libop/image/ImageSearchAlgorithms.cpp`：新增 `image_search_detail::sad_16x16`（`_mm_loadu_si128` +
  `_mm_sad_epu8`，`#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)`），
  `check_perfect_16x16`/`check_perfect_32x32` 改用（32x32 上限仅 16 次 SAD，**没有实测收益，故意没做**）。
- 新增 `build_gray_and_sum(const Image &src4)`：同一趟同时产出灰度图与积分图（`cur[x+1] = prev[x+1] + run`，
  灰度系数 `(R*299+G*587+B*114+500)/1000` **逐位不变**），替换原来 `_gray.fromImage4(_src)` +
  `record_sum(_gray)` 两趟遍历。
- `region_sum` 从 `ImageSearchAlgorithms.cpp` 移入头文件改 `inline`（找图内层 144 万位置 × 4 角调用）。
- 整图找图入口改**零拷贝借用**：`ImageSearchService::set_borrowed_source(std::shared_ptr<Image>)`
  + `std::shared_ptr<Image> _src_holder`，`libop/op/OpCaptureHelpers.h` 的 `bind_image_region` 整图分支
  与 `find_str_mem` 都用它替换整图深拷贝（1600x900 每次 5.6ms，占原耗时九成以上）。

#### 3. OpenCV 找图：免重算粗层 + 金字塔逐级降采样

- `libop/opencv/TemplateMatcher.cpp`：`collectBestCandidates(..., double *best_score_any = nullptr)`
  在扫候选时顺带记录实际最高分；`!collected_candidates` 的"定论未命中"判定直接用该值
  （`*definitive_miss = top_best_any < max(0, clamp(threshold) - kPyramidDefinitiveMissThresholdRelax)`），
  省掉"阈值未过 → 再跑一遍整图 matchTemplate"的 19ms；峰值路径仍走重算回退。
- 金字塔 `buildPyramidLevels` 改为**逐级**缩小（`prev_source`→`source`、`prev_templ`→`templ`、
  `mask_levels.back()`→mask），不再每级从原图 INTER_AREA 重算（建塔 26ms → 22ms）。

#### 4. 截图链路（所有找图/找色/OCR 的公共前置）

- `libop/capture/backends/GdiCapture.cpp`：新增 `acquire_capture_bitmap(w,h)`，尺寸不变时复用兼容位图
  （`SelectObject` 换回前先 `UnBindEx` 释放，避免句柄泄漏），省掉每次重新 `CreateCompatibleBitmap` 的初始化代价。
- `libop/image/Image.h`：新增 `image_detail::WriteBgraBmpFile` + `image_detail::IsBmpPath`，
  `.bmp` 直写文件头 + 原始行（bottom-up，与旧 CImage/GDI+ 输出保持 byte 兼容），绕开 GDI+ 编码固定开销
  （768x600 从 11.6ms 降到 ~7ms）。`.png`/`.jpg` 仍走 CImage。

#### 5. 本批修掉的两个自伤缺陷（回归暴露，已修并复核）

- `Image.h` 的 `borrow()` 原先第一行 `release()`（会把 `width/height` 清 0、`pdata` 置空），
  多线程共用同一 `ImageSearchService`（`ConcurrencyTest.SharedHandleFindColorFromMemParallel`，
  6 线程 × 60 次）时会观察到瞬态空图 → 偶发找不到点。改为先释放自有缓冲再一次性落到借用状态。
- BMP 直写最初按 top-down 写（`biHeight = -h`），与旧 CImage 的 bottom-up 不一致，
  `ImageColorTest.GdiCaptureRefreshesFrameSizeAfterEnlarge` 读到 `-268` → 改回 bottom-up 逐行倒序写。

#### 6. 验证

- 全量回归（`op_test.exe`，排除会崩的 `WindowServiceTest.RunAppLaunchesShortcut`）：**807 用例 / 771 PASS / 3 FAILED**，
  其中 `HookCaptureTest.BindLoadsMissingGraphicsAndInputModulesOnDemand` 是既有环境项（dx 模块按需加载），
  `AudioTest.RealSessionReadWriteRoundTrip`（音频设备）与 `CaptureModeTest.DownCpuAddsDelayAfterEachCapture`
  （`baseline_ms < 150` 的硬时间上界，系统负载下偶发 156）为环境/时序抖动，单跑均 PASS（后者单跑 6/6 PASS）。
- 基准脚本 `benchmarks/bench.py --dll <path>` 可随时复现上表；原始 DLL 路径为
  `D:\AutoPro\op-master\op\build\nmake-x64-Release\libop\op_c_api_x64.dll`。

### 2026-12-10 第七十二批（feat：dx 插件功能增强规划全量落地 —— 8 组新能力 + dx 注入 + VNC 远程绑定）

依据 `workbench/dx_plugin/功能增强规划.md`（对照大漠 dx 插件补齐），本批把规划里除 `@nodet`（已存在）外的
全部条目落地，分 8 个子提交逐批构建 + 分域回归，最后跑一次全量。**统一口径**：新能力一律五层齐备
（C++ `op::Op` → C ABI `OP_CALL` → COM DISPID → Python ctypes → SWIG），并用 `dumpbin /exports` 确认
C 导出是**裸名**；每条都做了反向验证（故意把判据改错 → 用例必须红）。

| 子提交 | 能力 | 入口 |
|---|---|---|
| `9d36138` | 区域平均色 / 光标热点 | `GetAveRGB` / `GetAveHSV` / `GetCursorSpot`，COM 569~571 |
| `1a5485b` | 免字库按字体找字 | `FindStrWithFont` / `FindStrWithFontEx`，COM 572/573 |
| `ce2623b` | VNC 地址自动发现 + VMware 枚举 | `VncFindAddr` / `EnumVm`，COM 574/575 |
| `521ec20` | 共享字库（跨进程） | `EnableShareDict`，COM 576 |
| `b17cadb` | VMware 绑定 | `RDT_VMWARE`，display/mouse/keypad 均可用 `vmware[.grab=auto\|click\|none]` |
| `2596d52` | 窗口假激活 | `SetFakeActive` / `GetFakeActive`，COM 577/578 |
| `48a4b09` | OCR DirectML GPU 加速 | `--device=N`（cpu/-1 = CPU，0..64 = DML） |
| `3fb004a` | dx 注入方式可选 + VNC 绑定 | `dx.d3d9\|dx.inject=remote\|winhook`；`vnc://[user:pass@]host:port[?enc=..]`，`RDT_VNC` |

#### 1. 窗口假激活 `SetFakeActive`（阶段一 #5.2）

对应大漠 dx 的 `dx.public.fake.window.min`：目标程序靠 `WM_SIZE(SIZE_MINIMIZED)` / `WM_ACTIVATE` /
`WM_ACTIVATEAPP` / `WM_NCACTIVATE` 判定"我在后台"从而停渲染、停音频时，在注入的输入 Hook 里改写这几个
信号让它维持工作；真实窗口状态不变。

- `libop/hook/FakeActiveRule.{h,cpp}`：纯判定函数 `decideFakeActive`，只依赖 `<Windows.h>`，
  **实现与测试共用同一份逻辑**（避免"测的和跑的不是一套"）。规则：`SIZE_MINIMIZED` 吞掉；
  `WA_INACTIVE`→`WA_ACTIVE`（HIWORD 原样）；`WM_ACTIVATEAPP(FALSE)`→`TRUE`；
  `WM_NCACTIVATE(FALSE)`→`TRUE`（lparam 不改，-1 是"只改状态不重绘"约定）；已激活语义一律放行。
- 会话级开关**解绑不清空**，下次 dx 绑定后自动下发。
- `tests/fake_active_test.cpp` 8 条 + 反向验证（`SIZE_MINIMIZED` 判恒真 / 删 `WA_INACTIVE` 分支 → 如期红）。

#### 2. 共享字库 `EnableShareDict`（阶段一 #2）

字库在 OP 里是进程级的，跨进程（多个脚本进程、OPTool 与脚本并存）各解析一份；GB18030 全集 2~4 万条，
每多一个进程再吃几十 MB 与一次全量解析（万条库冷读 200~600ms）。

- `libop/ocr/SharedDict.{h,cpp}`：命名共享内存承载 **`.dict` 文件原始字节**（不是解析后的 `Dictionary`
  对象 —— 后者是嵌套容器，跨进程映射要自建 arena + 偏移表；`.dict` 已是紧凑定长头 + 变长点阵，
  反序列化远快于重复读盘）。头部 `SharedDictHeader{magic,version,payload,reserved,checksum}` 是
  **进程间二进制契约**，FNV-1a 64 校验和拦撕裂写/并发写，校验不过一律退回本地解析。
- `SetDict` 走共享命中快速路径：**共享永远是加速不是前置条件**，未命中/损坏回落正常路径。
- 只共享 OP 二进制字库；大漠文本库体量小、格式不唯一，不参与。
- `tests/shared_dict_test.cpp` 8 条。**踩坑**：先 `ReleaseSharedDict` 再开句柄时本进程是唯一持有者，
  段会被内核销毁，`Fetch` 只会打开空的新段 → 必须**先开 keep 句柄再 Release**。

#### 3. VMware 绑定（阶段一 #1）

VMware 绑定不是注入游戏——游戏跑在 VM 里，本机只能摸到 VMware 这个外壳。所以它 = GDI 抓客户机画面 +
向 VMware 窗口投递输入 + grab 策略。

- `libop/net/VmwareBind.{h,cpp}`：`ParseGrabPolicy` / `GrabPolicyName` / `ShouldGrab` /
  `ResolveCaptureWindow` / `IsVmwareFrameClass` / `IsVmwareMksClass`。**非法 `vmware.grab` 值硬失败**
  而不是降级 auto（静默降级会让用户以为策略生效）。
- `ResolveCaptureWindow` 必须走窗口树搜索：`VMUIFrame` 的 DC 只有工具栏，**截错窗口不会报错、只会截到
  工具栏** → 优先 mks 系类名，回退面积最大的可见子窗口。
- `libop/net/VmwareGrabMouse.h`：鼠标装饰器。`OpInput.cpp` 有 ~25 个鼠标入口，逐点插桩必漏，
  漏掉的入口就是"策略看起来生效了但不一直生效"；装饰器把 grab 判定收拢一处，grab 失败**不阻断输入**。
- `libop/base/AutomationModes.h` 加 `RDT_VMWARE = MAKE_RENDER(GDI, 5)`（归 GDI 家族用独立 flag，
  而不是新增 `RENDER_TYPE` —— 后者要同步改三处 switch，下游按 `GET_RENDER_TYPE` 分流的代码会漏判）。

#### 4. VNC 远程绑定 + dx 注入方式可选（阶段三/四）

- `libop/net/vnc/`：`RfbClient`（RFB 3.8 握手/认证/帧缓冲）、`VncTransport`（TCP / WebSocket
  `vnc+ws://`）、`VncCrypto`（DES + VNC 挑战应答，口令三种写法 URL userinfo < `pwd=`/`password=`）、
  `VncCodec`（Raw / Hextile / ZRLE + zlib 解压；CopyRect 在 `RfbClient` 里就地按偏移拷贝，不单列解码器）、
  `VncBindSpec`、`VncMouse` / `VncKeyboard`（RFB PointerEvent / KeyEvent 编码）。display 模式 `vnc` →
  `RDT_VNC = MAKE_RENDER(VNC, 6)`，输入走 `IN_DX = 3`（远程事件，不经 SendInput）。
  生效选项：`enc=raw|hextile|zrle|auto`、`timeout=`、`pwd=`/`password=`；`fps=` 与 `pull=0|1`
  **当前只做解析与记录、不生效** —— 抓帧是同步的（每次 `requestCapture` 发一次增量更新请求并解完为止），
  没有后台拉流线程，所以帧率由调用方节奏决定。Tight/JPEG 编码**不做**：`SetEncodings` 不声明它，
  服务端就不会发（编码是协商的），最差回落到 Raw。
- `libop/hook/DisplayBindOptions.{h,cpp}`：display 串支持 `|`/`;` 分隔选项，
  `dx.inject=auto|remote|winhook`。`winhook` 走 `SetWindowsHookEx(WH_GETMESSAGE)` 把同一个 DLL 随消息
  钩子载入目标进程，**不产生"远程线程 + LoadLibrary"这组高识别度行为**。未知键/未知值一律报错
  （拼错的 `dx.inject=wndhook` 若被静默忽略，用户看到的是"注入失败"或"能绑但截黑"，排查成本远高于拒绝绑定）。
- 修一个真缺陷：`RfbClient` 首次收帧时按固定 4096 字节读负载，**大于该长度的原始帧会被截断/串包** →
  改为按帧头声明长度精确读。

#### 5. 免字库找字 `FindStrWithFont`（阶段五）

`FindStr` 家族必须先 `FetchWord` 采字库；要"临时找一段任意文字"就得为每个字号/字重重采一遍。

- `render_font_glyph`（GDI `CreateFontW` + `TextOutW` 渲染到 32bpp top-down DIB，按"BGR 任一分量非零
  即墨水"取包围盒 → 1bit 点阵）、`build_font_dict`（按 `size±size_tolerance` 各渲染一条，去重后按
  `(h desc, w desc, bit_cnt asc)` 排序，与 `bin_ocr` 的分组/二分假设一致）、`match_font_dict`
  （按 `(h,w)` 分组全图滑窗逐位比对，容错上限 `(1-sim)*w*h`，右侧一列须为背景）。
- **两处踩坑**：① `CreateDIBSection(nullptr, ...)` 的 DIB 与任何 DC 都不兼容，`DrawText` 画不出来
  （像素全 0），必须先用屏幕 DC 建兼容 DC；且 DIB 初值未定义，要先 `FillRect` 铺底。
  ② `CreateFontW` 对**不存在的字体名不失败**，静默回退系统默认字体（假字体名也能匹配上图里的字）→
  用 `GetTextFaceW` 反查 GDI 实际选中的字体名，与请求名不区分大小写比对，不一致即拒绝。
- `tests`: 5 条端到端（屏幕图由测试自己用 GDI 独立渲染，字号/位置与被测代码互不知情）+ 反向验证。

#### 6. 区域平均色 / 光标热点（阶段五）

`GetAveRGB` / `GetAveHSV`（`uint64` 累加防 4K 溢出；HSV 输出 `"RRGGBB,H,S,V"`，H 0~359、S/V 0~100，
与 `OpRGB2HSV` 同口径）；`GetCursorSpot` 单独输出 `"hotX,hotY"`（复用 `CursorShape::FromSystem`，
免调用方按逗号切分六字段）。空区域 **fail-loud 给空串而非 `000000`**。`tests/image_color_test.cpp` 6 条。
**踩坑（memory 级）**：显示源的裸指针必须在整个使用周期内有效，测试助手若返回局部 `vector` 的地址
会悬空并静默抓到真实桌面颜色（本次实测得到 `00A5F7`）。

#### 7. VNC/VMware 自动发现（阶段二 #4/#5）

- `VncFindAddr(hwnd|pid, ports, prefer)`：`GetExtendedTcpTable(TCP_TABLE_OWNER_PID_ALL)` 按 pid 过滤，
  远端端口命中 `5900-5999|6080|8080`（spec 可配，支持区间/多分隔符）即候选；远端为 `0.0.0.0` 的
  LISTEN 行按 `127.0.0.1` 处理（本机自建 VNC 的常见形态）；去重后按 `prefer` 排序
  （非 loopback、590x 优先；`prefer=2` 返回全部）。
- `EnumVm(with_config)`：ToolHelp 找 `vmware-vmx.exe` + `EnumWindows` 收 `class=VMUIFrame` 的窗口按 pid
  配对；`with_config` 时经 `NtQueryInformationProcess(60)` 取命令行解 vmx 路径与 `-#vmid`，再读 vmx 配置的
  `displayName` / `RemoteDisplay.vnc.enabled/port` 拼 VNC 地址。**没有 VMware 时返回 0 与 `"[]"，永不失败**
  ——"发现即接管"的静默前置。C API 侧刻意区分：`OpVncFindAddr` 找不到返回 `nullptr`，`OpEnumVm` 永不返回 `nullptr`。
- `tests/vnc_addr_test.cpp`。**踩坑**：`EnumVm` 的 `ToJson()` 直接拼 Windows 路径反斜杠 → 产出 `\V`
  非法转义，Python `json.loads` 直接抛 `Invalid \escape`（消费者全解不了）。已加 `json_escape`
  （`\ " \n \r \t` + `<0x20` 转 `\u00xx`）并留结构断言。

#### 8. OCR DirectML（阶段一 #3）

YOLO 早有 `--device=N`，OCR 侧完全没有 EP 选项。

- `libop/onnx/DmlDevice.{h,cpp}`：`--device=` 解析（`cpu`/`CPU`/`-1` → CPU，`0..64` → DML，非数字/越界
  一律判非法且不改 out）、`DescribeDevice`、`DmlApplyStatus` 文案；**不引 onnxruntime 头**，可被单测直接编入。
- `libop/onnx/DmlEp.{h,cpp}`：`TryAppendDml()` 动态 `GetExecutionProviderApi("DML")` + SEH 护栏 + 失败
  原因码，**OCR/YOLO 共用一份**（避免两处判据/日志漂移；YOLO 本地那份重复 SEH 壳已删）。
- 非法 `--device` 值**硬失败**（不静默回 CPU）；DML 不可用时打日志回退 CPU 并继续加载
  ——缺 DML 版 `onnxruntime.dll` 是常见部署态，不能让它把 OCR 搞挂。
- `tests/dml_device_test.cpp` 10 条（解析矩阵 / 文案互异 / 非法值引擎加载失败 / 回退 CPU 后 OCR 仍识别）。

#### 9. 绑定层补齐与文档

- `swig/`（SWIG 4.4.1）重新生成 → `python/pyop/_binding.py`；`bindings/python/op/_ffi.py` 补齐 15 个
  `OP_CALL` 原型（未声明的函数走 ctypes 默认 int 返回 → 指针被截断）；`api.py` 新增 7 个包装。
  **`enable_share_dict` 必须用 `_call_int`**：空 name（关闭共享）与非法名都合法返回 0，
  `_call_ok` 会把它当异常抛。
- 更正 `include/libop.h` / `include/op_c_api.h` 里 `SetFakeActive` 的错误注释（原写"未注入 Hook 时返回 0"，
  实际 `ret=1` 表示配置已记录）。

#### 10. 验证与产物

- **全量回归 800 用例 / 772 PASS / 27 SKIP / 1 FAILED**（`scripts/run_tests.ps1 -Filter
  "-*WindowServiceTest.RunAppLaunchesShortcut" -TimeoutSec 2400`，TEMP 指工作区）。唯一 FAILED 是既有环境项
  `HookCaptureTest.BindLoadsMissingGraphicsAndInputModulesOnDemand`（d3d9/dinput8 按需加载，素载体环境），
  **零回归**；比较基线 685 → 800 条，新增 115 条（VNC 42 / VNC 编解码 / 地址发现 / 假激活 / 共享字库 /
  DML / 平均色 / 字体找字）。
- **踩坑（最重要）**：TEMP 必须写成 **Windows 路径**（`D:\...\workbench\tmp`）。MSYS bash 里
  `export TEMP="$(pwd)/workbench/tmp"` 传下去是 `/d/AutoPro/...`，原生进程按"当前盘绝对路径"解释成
  `D:\d\AutoPro\...`（不存在）→ 落盘类用例全红：**实测 121 条假失败**（OpenCvTest 46 / ImageColorTest 30 /
  FileApiTest 18 / OcrEx2Test 16 …），逐条看是 `WriteBytesToFile` 返回 false，极易误诊成功能回归。
- 产物已同步：`bin/x64/` + `bindings/python/op/bin/x64/`（`sync_op_dll.py`，sha1 校验；
  `op_x64.dll` / `op_c_api_x64.dll` 均 53.4MB）+ OPTool `Common\Dll\` 已是同时间戳版本。
- 接口面统计：`include/libop.h` **450** 个接口、`include/op_c_api.h` **457** 条 `OP_CALL` 声明、
  生成器实测分组 **449** 个接口 / 参数注解 **1734/1811（95.7%）**。
- 遗留：DirectML **GPU 路径未在真实可用 DML 设备上验证**（本机 ORT 不带 DML、换 DML 版后 append 触发 AV），
  已验证的是"无 DML 时自动回退 CPU 且引擎继续可用"；VNC 仅对自建 RFB 服务端（Raw/Hextile/ZRLE）验到
  像素级，未对真实 TightVNC/RealVNC 服务端做兼容性回归。
- **未做项（规划里有、本轮刻意不做，写明避免误以为已实现）**：① VNC 后台拉流线程（`fps`/`pull` 生效的前提，
  现在是同步拉帧）② Tight/JPEG 编码（需要 JPEG 解码器，且 Raw 兜底可用）③ 命名管道传输
  （只做了 TCP 与 WebSocket）；④ `DxGuard` 内核驱动保护（规划里本就标"不做"）。

#### 真机复核（同一批，2026-12-10 01:40 收口）

- **修 `EnumVm` 的 hwnd 恒为 0**：原按 pid 配 VMUIFrame，但真机上 VMUIFrame 属于 `vmware.exe`、
  客户机画面属于 `vmware-vmx.exe`，pid 天然不同 → 改为**标题配对**（`<VM 名> - VMware Workstation`，
  rfind 切前缀）+ 单开唯一窗口兜底，规则抽成 `op::net::VmFrameTitleToName()` 并补单测。
- **修 `.vmx` 只写 `RemoteDisplay.vnc.enabled=TRUE` 时返回空地址**：端口缺省回落 5900。
- 真机实测（VMware 客户机 `WIN10LTSB`，VNC `127.0.0.1:5900`）：VNC 绑定 76ms / 抓图 371ms；
  VMware 绑定 client 1368x902 / 抓图 41ms；两通道同区像素 **0.00% 差异**；`Win+R` 注入像素差 **9.78%**、
  点击开始按钮 **20.9%**（键鼠注入成立）；免字库找字在客户机记事本命中 `OPTest123`。
  详见 `docs/2026-12/真机验证_VMware与VNC_20261210.md`。
- 全量回归复跑：`800 用例`，唯一恒定 FAILED 仍是环境项
  `HookCaptureTest.BindLoadsMissingGraphicsAndInputModulesOnDemand`；`CaptureModeTest.DownCpuAddsDelayAfterEachCapture`
  在全量负载下偶发红（单独跑 698ms PASS，前置断言"未降载 5 次截图 <150ms"在满负载时抖动），非本批引入。

### 2026-11-27 第七十一批（docs：单 DLL 化交付收口 + 文档索引同步）

**范围**：纯文档，无源码改动、无 DLL 重编；本仓库 `master` 二进制仍为共享 ORT 形态（3 文件）。

- 新增 `docs/2026-11/单DLL化_交付报告_20261127.md`（交付记录，已于 `be71e95` 入库）：
  x64/x86 双架构 × FP16/FP32 四版本（x64 FP16 47.5MB 推荐 / x64 FP32 62.7MB /
  x86 FP16 41.9MB / x86 FP32 57.1MB），每份均只需自身一个文件。
- 验证口径：导出 469（COM）/ 459（C API）**逐名一致**、源码零改动（走 `libop/CMakeLists.txt:644-655`
  既有静态分支）；OCR 精度 FP32 23/23 一致、FP16 21/23（两图差异均在 master 本就误识别的区域，
  未引入新错误）；685 用例网零新增失败（时延类两例在满负荷全量跑下随机翻转，与静态化无关）。
- 关键坑（复用价值高）：ORT 源码被代理路径拦截 → 走 gitcode 镜像；`lib.exe` 合并 80+ 组件库为单一
  `onnxruntime_static.lib`；`ort_mutex.h` 补 `#include <chrono>`；/MD 与 op 的 /MT 冲突 →
  `--enable_msvc_static_runtime` 全量重编；`--skip_tests` 时 re2 不参与默认构建需补 `--target re2`；
  eigen 换 GitHub 镜像；**换模型必须删** `build/nmake-x64-Release/libop/CMakeFiles/{op_x64,op_c_api_x64}.dir/ocr_models.rc.res`；
  x86 侧 `nchwc_transformer.cc` 触发 C4319「警告即错误」→ 用官方 `--compile_no_warning_as_error` 绕开（不改源码）。
- 部署记录：FP32 静态单 DLL 已部署 5 处加载目录（OPTool 四处 + GMAJ `op_runtime\dll\`）并校验 sha1；
  旧 DLL 备份在 `D:\AutoPro\op-onedll\backup\`；x86 单 DLL 产物已归档但**未部署**。
- 文档同步：`docs/INDEX.md` 补登记交付报告，并把索引头部统计更正为 v4 —— `include/libop.h` 现为
  **440 个接口**、参数注解 **1700/1761（96.5%）**（原记 426 / 1646-1695）；C ABI 全量签名手册应收录
  `include/op_c_api.h` 的 **447 个导出声明**（实际收录 441，6 条 OCR memo/内存句柄缓存新接口未归类）；
  两份生成器重跑后同步刷新 `docs/api_reference.html`、`docs/api_llm.md`、`docs/api_llm.json`
  （新增 14 个接口条目，并带出 FN_DESC/PARAM_DOCS 注解层此前未重跑的修正）。
- 遗留：`OP_API手册_20261123.md` 待补 `NEW_SECTIONS` 归类那 6 个接口（生成器会打印清单）；
  `api_llm.json` 仍有 **29 个接口无描述**（本次新增的 7 个 Ex2/memo/句柄缓存计数接口，加
  `HmacSha256`、`DrawCircleEx`、`DrawTextEx`、`UiaReleaseAll`、7 个 `*FromMem`、3 个音频接口等历史缺口），
  `json_options` / `top_k` 等参数也缺参数级注解，待下一轮补齐（生成器以 `FN_DESC` 兜底、`PARAM_DOCS` 逐参覆盖）；
  PGO/LTO 追平 FP16 耗时的选项留待决定。

### 2026-11-26 第七十批（feat：YOLO 任务族 Ex2 过滤变体 + fix：labels 跨模型粘连）

**范围**：64 + 32 位 DLL 均重编；只影响 YOLO 任务族（classify/segment/pose/obb），Detect 族与旧任务入口不变。

- 新增 8 个 Ex2 过滤接口（对称 Detect 族 Ex2）：`YoloClassifyEx2` / `YoloClassifyFromFileEx2` /
  `YoloSegmentEx2` / `YoloSegmentFromFileEx2` / `YoloPoseEx2` / `YoloPoseFromFileEx2` /
  `YoloObbEx2` / `YoloObbFromFileEx2`，C++ Op / C API / COM（DISPID 561-568）/
  ctypes + swig 四层同步。
- `json_options` 与 Detect Ex2 同一契约：`{"class_ids":[],"labels":[],"max_results":N}`，
  class_ids 与 labels 取**并集**，max_results 按 score/confidence 降序截断；空串 = 不过滤；
  非法 options 返回 -1（nullptr），与"没结果"（合法 JSON、results 空数组）严格区分。
- JSON 在旧结构上增加 `total`（过滤前条数）与每条 `index`（原始下标）；segment/pose 条目
  另增 `cx/cy/w/h`（对齐 Detect Ex2）；OBB 本身已有 center/size/angle 不重复。
- 结构：过滤/截断/JSON 核心抽至 `YoloDetectCore.h`（`KeepByClassLabel` / `SelectKept` /
  `CountKept` / `BuildClassify|Segment|Pose|ObbJson`），旧入口 `extra_fields=false` 输出
  **逐字节不变**（有 parity 用例对照）。
- **fix：labels 跨模型粘连**。`OnnxYoloEngine::parse_argv` 重置了 task/kpt/device 却漏了
  `m_labels`：进程内连续 `SetYoloEngine` 两个模型时，后加载模型的 metadata names 因
  `if (m_labels.empty())` 门禁被跳过，直接继承上一个模型的类别名（实测 seg 后加载 cls，
  class 0 报成 "blob"、其余为空）。补 `m_labels.clear()`，与相邻字段同口径。
- 测试：新增 `yolo_task_ex2_test.cpp` 12 例（6 核心喂合成数据 + 6 端到端走真实任务模型，
  覆盖并集语义/降序截断/total-returned/index/旧结构 parity/非法 options）。
  YOLO 全家族定向 27/27 PASS。

### 2026-11-25 第六十九批（feat：颜色 OCR 二值化前预放大，修形近字与漏检行）

**范围**：64 + 32 位 DLL 均重编；只影响颜色路径的**免字库**分支，字库路径与 `OcrFree` 不变。

- 新增 `--pre_scale=`（默认 **2**）：在 `str2binaryfbk` **之前**用 Lanczos3 放大区域图，识别完把 box 与逐字 x 除回原尺度。`--pre_scale=1` 关回。
- 根因：原流程是"颜色二值化 → 送引擎 → 引擎判定为二值图后跳过 `--oscale` 放大"。二值化是不可逆的阈值判决，被判成背景的抗锯齿边缘再放大也补不回来，所以放大必须发生在二值化之前。这也是此前"外部 3x 放大有效、内置 `--oscale=3/4` 一字不变"的原因。
- 新增 `ImageSearchService::begin/end_ocr_upscale`、`scale_ocr_result`、匿名空间 `upscale_lanczos3`（分离式两趟，带负旁瓣）。放大上限按 `max side ≤ 1280` 自动降级，倍率不足 1.25 直接放弃。
- 新增 `--bridge=`（默认**关**）：把已实现的单像素桥接（`_binary_bridge_preprocess >= 3`）接进颜色路径，并提供 `mode=4`（只桥接、不去噪）。实测**有害**：1x 下命中从 29/56 掉到 1/56（原尺度 1px 缝会把相邻笔画粘成一团），2x 下也从 45/56 降到 43/56，故默认关闭，仅留作实验开关。
- 非直观结论：`mode>=1` 的去噪（删 0 邻居像素）在 OCR 路径上会削细笔画——抗锯齿边缘的浅色像素天然是孤立点，实测把命中打到 1/56，因此 OCR 路径即便开桥接也用 `mode=4`，不继承字库路径的去噪模式。

**实测（九张任务面板截图，50 个可验项，关键词命中）**

| 配置 | 命中 | 平均耗时 | 中位耗时 |
|---|---|---|---|
| `--pre_scale=1`（历史行为） | 32/50 | 137ms | 124ms |
| **`--pre_scale=2`（新默认）** | **50/50** | 264ms | 259ms |
| `--pre_scale=1.5` | 33/56* | 584ms | — |
| `--pre_scale=1.75` | 36/56* | 693ms | — |
| `--pre_scale=3` | 44/56* | 1434ms | — |

\* 56 项为早期未修正的真值表，只用于比较倍率间的相对高低；正式口径是 50 项。

- 修正的错误类型：形近字（沼→召、犬→大、选等→远寺、鲁→兽）全部消失，同时捞出低对比度漏检行（`4.bmp` 末尾 2 条、`13.bmp` 1 条）。
- 2.5x 起收益回落（44/56 且更慢）：det 输入被 960 上限截断，继续加倍的面积成本换不到检测精度。
- 回归：676 ran / 647 PASS / 28 SKIP / 1 FAILED，与上一基线一致（唯一红项 `HookCaptureTest.BindLoadsMissingGraphicsAndInputModulesOnDemand` 为既有环境问题）；50 个 OCR/字库用例全过，逐字坐标契约未破。

### 2026-11-24 第六十八批（refactor：移除 OCR V4 快档，仅保留 PP-OCRv6 small）

**范围**：64 + 32 位 DLL 均重编；`SetOcrEngine("v4"/"V4")` 兼容回落到 v6 并打印提示。

- 删除 v4 det/rec/keys 三项内嵌资源（15,629,724B ≈ 14.91MiB），x64 DLL 体积降约 22.7%，x86 约 24.1%。
- `OnnxOcrEngine` 去掉 `use_v4`，固定加载 v6 资源；CLS 默认关闭（速度优先，省约 2ms/次），倒置文本用 `--cls=1` 打开。
- 功能无缺口：`OcrEx2` 逐字坐标、`ExtractWordRects` 点阵字块切取在两档下本就一致；小图颜色二值化智能选路 v6 8/8、v4 3/8，v6 更优。
- 已知退化：单行小图耗时由 v4 的 21~40ms 回到 v6 的 33~72ms；大图与长行 v6 反而更快。
- 回滚预案与 v4 模型归档见 [OCR_V4快档移除与恢复指引_20261124.md](2026-11/OCR_V4快档移除与恢复指引_20261124.md)。

### 2026-11-24 第六十七批（fix：DrawTextEx 宏未解除导致 pyop 无法链接）

**范围**：64 + 32 位均重编。

#### 1. 症状

`nmake pyop` 链接失败：

```
op_wrap.cxx.obj : error LNK2019: 无法解析的外部符号
  "public: void __cdecl op::Op::DrawTextEx(long,long,wchar_t const *,long,long *)"
  (?DrawTextEx@Op@op@@QEAAXJJPEB_WJPEAJ@Z)，该符号在函数 _wrap_Op_DrawTextEx 中被引用
_pyop.pyd : fatal error LNK1120: 1 个无法解析的外部命令
```

此前 `_pyop.pyd` 停在 2026-11-21 —— 第六十五批重新生成 `swig/op_wrap.cxx`（78 个新方法）
后**从未编译过 pyd**，所以该缺陷一直隐藏到本次补编才暴露。

#### 2. 根因

`wingdi.h` 尾部有 A/W 映射 `#define DrawTextEx DrawTextExW`。`include/libop.h` 顶部
已有一份 undef 清单治理这类 Win32 宏污染：

```
#undef FindWindow / FindWindowEx / SetWindowText
#undef CopyFile / MoveFile / DeleteFile
#undef DrawText
```

批 G 新增 `DrawTextEx`（绑定窗口叠加层绘制）时**漏登记**，于是：

| 编译单元 | 是否引 windows.h | 产出的符号 |
|---|---|---|
| `libop/op/OpDraw.cpp` | 是（宏生效） | `?DrawTextExW@` |
| `swig/op_wrap.cxx` | 否（宏不存在） | `?DrawTextEx@` |

两个符号名不等 ⇒ 链接期无人实现。

#### 3. 修法（两处必须同时改）

1. `include/libop.h`：undef 清单补 `#undef DrawTextEx`（`MoveToEx` 一并补，GDI 真函数名，解除无害）。
2. `libop/com/OpAutomation.h`：undef 清单同样补 `#undef DrawTextEx`，且**必须放在
   `#include "op_i.h"` 之前**。

只改第 1 处会立刻踩另一个坑：`op_i.h` 里的 `IOpAutomation::DrawTextEx` 已被改写成
`DrawTextExW`，而 `STDMETHOD(DrawTextEx)` 在 undef 之后不再展开 ⇒ 纯虚未实现 ⇒
`atlcom.h(3914): error C2259 CComContainedObject<OpAutomation> 无法实例化抽象类`。

全仓无 HDC 版 `DrawTextEx` 调用，解除映射无副作用。

#### 4. 验证

| 项 | 结果 |
|---|---|
| `op_x64` 重编 | 0 error（17s），符号实测 `?DrawTextEx@Op@op@@QEAAXJJPEB_WJPEAJ@Z` |
| `op_c_api_x64` / `op_test` 重链 | 0 error |
| `_pyop.pyd` | 链接成功，748032 → 872960 bytes（2026-11-24 09:55） |
| x86（`op_x86` + `op_c_api_x86`） | 0 error（configure + build 4m21s） |
| 全量回归 | 676 ran / 648 PASS / 2 FAILED / 26 SKIP |
| 发布件同步 | `_sync_release_b2.py` 结论「全部一致」（8 处目标 sha1 逐个比对） |

**2 项 FAILED 均为环境项，非本批引入**：

- `HookCaptureTest.BindLoadsMissingGraphicsAndInputModulesOnDemand`：`d3d9=true dinput8=true
  bind_ret=0`，单跑 2/2 稳定红；改前（09:49 构建的旧 exe）同样红 ⇒ dx 注入在沙箱内不可用。
- `WgcTest.NormalAutoCapturesPlainWindows`：全量里红、单跑 2/2 绿 ⇒ 桌面状态/用例间干扰。

补充说明：`python -c "import pyop"` 的端到端冒烟在本机沙箱被拦（`DLL load failed`，
同目录已铺全部依赖仍复现），未完成；链接成功已证明符号解析正确，pyd 加载需在正常桌面环境自测。


### 2026-11-24 第六十六批（docs：API 手册补齐使用案例 + 案例编译校验闭环）

**范围**：仅 64 位。x86 按用户要求不动。

#### 1. 手册全部重新生成，与头文件逐条对齐

| 文档 | 条数 | 说明 |
|---|---|---|
| `docs/2026-11/OP_API手册_20261123.md` | **433 / 433**（34 分区，未归类 0） | C ABI 全量签名手册 |
| `docs/api_reference.html` | **426**（10 服务组） | C++ 接口参考，含参数注解 1646/1695（97.1%） |
| `docs/api_llm.md` / `.json` | 426 | LLM 上下文版速查 |

三份均由脚本重新生成，无手改。

#### 2. C ABI 手册新增「使用案例」章节（8 个）

原先该手册**只有逐条签名，没有任何案例**（`api_reference.html` 每接口有单行调用示例，
但 C ABI 手册是纯签名清单）。本次补齐：

| # | 案例 | 覆盖要点 |
|---|---|---|
| 1 | 最小生命周期 + 绑定 + 截图 | `OpCreate`/`OpSetPath`/`OpBindWindow`/`OpGetClientSize`/`OpCapture`/`OpDestroy` 完整闭环 |
| 2 | 找图 + 客户端↔屏幕换算 + 点击 | `OpFindPic` 的 `dir` 与坐标出参顺序、`OpClientToScreen` in/out 语义 |
| 3 | OCR 结构化（逐字坐标） | `OpOcrEx2`、`chars[]` 为原图绝对坐标、缓冲区不可留用 |
| 4 | 输入时间轴录制/回放 | `OpInputSyncEnable`→`OpInputRecord`→`OpInputPlayback` 全链路，含 `bound=0` 陷阱 |
| 5 | 并发自省 | `OpConcurrencyInfo`，`peak`/`reentrant` 判据（`in_flight` 恒 ≥1，不能用它判断） |
| 6 | 多线程并发 | 每线程一个 `OpCreate`，不要共享 handle |
| 7 | Python ctypes 完整脚本 | 仓库自带 `bindings/python`，含时间轴；**按 `inspect.signature` 实测校准并在本机跑通** |
| 8 | 易语言 / COM 晚绑定 | DISPID 调用、必须先 `regsvr32` |

**两条贯穿性硬约定**（写进章节开头）：

1. **返回 `const wchar_t *` 的接口指向实例内的复用缓冲区**，调用方既不释放、也不要跨调用保存。
   实测确认：`OpGetPath` 与 `OpConcurrencyInfo` 连调返回**同一个指针**（`op_c_api.cpp` 的
   `call_string` 复用 `handle->string_result`）。因此手册里**没有任何 free 调用**。
2. `OpCreate` / `OpDestroy` 必须配对。

#### 3. 案例要做到「可运行」，因此加了编译闭环

**初稿 8 个案例里 6 个签名是错的**，肉眼完全看不出来，是编译才暴露的：

- `OpBindWindow` / `OpCapture` / `OpLeftClick` / `OpUnBindWindow` / `OpSetShowErrorMsg`
  **根本没有 `int *ret` 出参**，初稿全写成了带出参的形态；
- 臆造了不存在的 `OpFreeString`（实际只有 `OpFreePic` / `OpFreeImage` / `OpFreeAllImages`）；
- 案例 5 的 `wcsstr(info, L"\"reentrant\":0")` 经过 Markdown 转一道后转义丢失，
  实际渲染成 `L""reentrant":0"`（语法错）。

为此新增两个工具，形成闭环：

| 工具 | 作用 |
|---|---|
| `scripts/gen_c_api_manual.py` 内置 `_verify_examples()` | 案例里引用的每个 `OpXxx(` 必须真实存在于头文件，否则**退出码 3** |
| `scripts/probes/_extract_manual_examples.py` | 从生成的 md 里机械抽出 C 案例，补全 include 与片段外壳 |
| `scripts/probes/verify_manual_examples.ps1` | 一条命令跑完「生成 → 抽取 → MSVC 编译」 |

**实测结果**：6 个 C 案例 **0 error 全部编译通过**；Python 案例在本机端到端跑通
（绑定 WorkBuddy → 截图 2010x1224 → 时间轴 START/STOP/LOAD/FREE 全绿）。

**反向验证**：故意把 `OpLeftClick(h)` 改成 `OpLeftClick(h, &ret)`，
`verify_manual_examples.ps1` 立刻报 `error C2197: 用于调用的参数太多` 并退出 1；随后恢复。

#### 4. 顺带确认

- 本轮**未改动任何 C++ 源码**，`bin/x64/` 与构建产物 sha1 一致，无需重新同步发布件。
- x86 未构建、未发布（按用户要求）。


### 2026-11-24 第六十五批（fix：收尾清理与全链验证 —— 绑定层 78+7 个接口恢复可用、测试隔离修复、7 个真缺陷）

**入口文档**：`docs/2026-11/最终收尾_清理与验证_20261124.md`（唯一入口，含复验命令与"刻意未删"清单）。

**先纠正一个环境前提**：本机实测是 **Windows 10 1909（build 18363）**，不是仓库多处文字
声称的 "Win11 24H2 / 26100"。后果是 `WgcCapture::shouldUseWgcWorkerThread()`
（`build < 22000`）在本机**为真**，`win10InitSehGuard` 的进程级熔断是真会触发的，
"Win11 不走 worker 路径所以零影响"这句在本机不成立。这是本批 WGC 红灯的解释。

#### 1. `check_swig_sync.py` 把 typedef 当方法名，78 条假缺口掩盖真缺口（fix）

`libop_methods()` 的正则会把 `typedef void (*InputMonitorCallback)(...)` 里的 **`void`**
当成方法名，于是恒列一条"{libop.h 有、pyop.py 无: void}"。假缺口与真缺口混在同一张清单里，
实际真因只是**批 56~61 新增的 78 个 API 没重新生成 SWIG 包装**，但报告读起来像整个绑定层崩了。

修法：提取阶段跳过 `typedef` / `using` 开头的行并排除 C++ 关键字。
**没有**把 `void` 塞进噪声表 —— 那样将来真出现畸形声明也会被静默放过。

附带修掉颜色换算族的命名口径分裂：`gen_api_reference.py` 与 `check_swig_sync.py`
各自维护 `_PY_SNAKE_SPECIAL` 但都没登记，导致按通用规则算出 `argb2_hex`
而 `api.py` 实际是 `argb2hex`，两边都报缺口。已把既有拼写登记进两张表并注明"必须同步"。

#### 2. SWIG 包装落后 78 个方法 → 用 4.4.1 重新生成（fix）

`swig/pyop.py` 368 → **446** def，`op_wrap.cxx` `_wrap_` 362 → **440**，
`python/pyop/_binding.py` 同步。修复后 `check_swig_sync.py` 三层
（pyop / wrapper / ctypes）**全部 426/426，退出码 0**。

此前 Python 用户**无法调用** Draw 全家桶 / UIA / Asm / 热键 / 注册表 / 加密 / 时间轴 等 78 个接口。

#### 3. ctypes 绑定整段漏绑 7 个接口（fix）

`op_c_api.h` 与 DLL 导出都在（`dumpbin` 可见），但 `_ffi.py` 无签名、`api.py` 无包装：

`OpConcurrencyInfo`、`OpInputSyncEnable`、`OpInputSyncLink`、`OpInputSyncStatus`、
`OpInputRecord`、`OpInputRecordGetPath`、`OpInputPlayback`。

已补签名 + 方法 + `_InputEventView` 结构 + `_INPUT_MONITOR_CALLBACK` 回调类型
（布局与 `op_c_api.h` 逐字段一致，注释标明"改这里必须同步头文件与 libop.h"）。
**端到端实测**（非只跑 import）：`concurrency_info` / `input_sync_status` 返回合法 JSON；
`input_record` START→STOP→`input_playback` LOAD→FREE 全链路走通。

#### 4. `run_tests.ps1` 硬编码 180 秒超时，全量必然被腰斩（fix）

现象：全量跑到 `ConcurrencyBatchTest.SameInstanceReentryIsObservable` 时进程消失、
**无 gtest 汇总行**，极易误诊为"该用例挂死"（实测单独跑 **8ms** 且 PASS）。
根因：全量需 **10~12 分钟**，`WaitForExit(180000)` 必然中段 Kill。
修法：加 `-TimeoutSec`（默认 1800），超时文案点明"全量请留足"。

**顺带暴露的潜伏缺陷**：该脚本是 **UTF-8 无 BOM**，`powershell.exe`(5.1) 按 GBK 解析，
中文多字节序列会吃掉引号配对 —— 改动导致行数变化后脚本直接 ParseError，
而**文件内容本身完好**。已补 UTF-8 BOM 修根因。

#### 5. 测试隔离：一次熔断污染同进程整组用例（fix）

- **WGC**：本机第 1 条用例跑过后，第 2 条起 `WgcCapture::Init` 抛 `0xC0000005`，
  SEH 兜住不崩但**置进程级熔断** → 后续 WGC 请求快速失败 → 6 条一片红。
  实测 **每条单独首跑 10/10 全部 PASS**，纯隔离问题。
  修法：`tests/wgc_test.cpp` 基类加 `BindWgc()` 统一入口，绑定成功记 `g_wgc_ever_bound`，
  失败且此前成功过 → 置熔断标记 → 后续 `SetUp` 显式 SKIP 并写明原因。
  **关键保护**：首条就绑不上时标记仍为 false，**不会**误判熔断，用例照常判红
  —— 保证"环境真不支持"不被静默成 SKIP。
- **DX**：`MouseKeyTest` 其余 16 条 dx 用例都有 `if (ret != 1) GTEST_SKIP()` 判据，
  独 `BindWindowDxSuffixDoesNotPolluteSessionAttr` 用硬 `ASSERT_EQ` —— 已对齐。
- `WindowStateTest.DxBindToSameIntegrityWindowStillSucceeds`：先探一次纯 dx 绑定，
  不可用则跳过并注明 "integrity precheck not implicated"，
  避免把环境故障记到完整性预检头上。
- `HookCaptureTest.BindLoadsMissingGraphicsAndInputModulesOnDemand`：绑不上时按模块表区分
  "注入被拦（两侧都没加载）" vs "按需加载只完成一侧（真缺陷）"，后者 `ADD_FAILURE`
  带出 `d3d9= / dinput8= / bind_ret=`。

**反向验证**：把 dx 探测临时改成"永远成功"（`probe = 1`），
该用例立刻 **FAILED** 而非 SKIP —— 证明守卫没让断言失去判别力，随后已恢复。

#### 6. 清理（约 1.5 GB）

`__pycache__`×7、根 42 个编译调试日志、4 个散落 `.obj`、`build/testtmp`(35 MB)、
`build/*.log`(42 个, 119 MB)、过期 `out/` 构建树、根 `.vs/`(235 MB, `Browse.VC.db`)、
两个安装包镜像(193 MB, 可再下载且 OpenCV 已解压)、
根 44 个调试截图(130 MB)/10 个一次性探针脚本/3 个旧文档 → 归位 `workbench/`、
`workbench-op-old`(136 MB) → `workbench/_sdk_snapshot_20261123/`。

**手工源码副本**：`op/backup_capture_f/` + `op/backup_yolo_f/` 共 12 个文件，
删前逐个 `git hash-object` + `git log --all --find-object` 校验，**12/12 全在 git 历史**才删。

**刻意未删**（详见入口文档 §5.2）：`docs/test-records/`(不可再生证据)、
`backup/*_stable`(3.4 GB 回滚点)、`scripts/backup/` bundle(4.5 GB 离线冷备份)、
`build/_deps/`(4.7 GB，删掉需数小时重建)、`assets/`(39 MB 测试素材)。

#### 7. 基线（本批之后）

全量 **676 条 / 649 PASS / 26 SKIP / 1 FAILED**（另一次运行 647/28，差异仅在 WGC 熔断时机，
**判回归请盯 FAILED 数**而非 PASS/SKIP 分配，见入口文档 §7.1）。唯一 FAILED 为
`HookCaptureTest.BindLoadsMissingGraphicsAndInputModulesOnDemand` ——
**既有基线失败**（第四十一批起即记为 baseline FAIL），本批仅增强其诊断输出：

```
按需加载只完成了一侧：d3d9=true dinput8=true bind_ret=0
```

即**两个模块都加载成功**（按需加载功能本身没坏），失败在后续钩子活性回环
（`BindingSession` 的 `PingHook`，原因码 `0x2009`）。同机真实 D3D9/D3D11 载体的
`dx.d3d9` / `dx.d3d11` 绑定**均 PASS**，故这是**素载体（无渲染循环）特有**的问题。
根因未定位到代码级，留下批，**没有为变绿而改成 SKIP**。

#### 8. 明确未做

- 注释瘦身：抽查判断九成注释是"踩坑判据"而非废话（删了会重踩），本轮不做；
  以证据排除代替感觉：`libop/` 下 **0 条** TODO/FIXME、`docs/**` **0 条**断链、
  `op_c_api.h` **433 声明 = 433 导出**（双向差集为空）。
- 文档物理合并：`docs/2026-11` 5 份同源过程文档（1095 行）确有重叠，
  但结论/反向验证记录仍有效且被引用，**新建统一入口而非批量删除**。
- `sync_op_dll.py` 发布件同步、x86 构建：按既有约定需明确指示，未执行。

**发布提示**：若发布，必须先跑 `sync_op_dll.py`，且 `regsvr32 op_x64.dll` 重新注册类型库
（新增方法靠 DISPID 追加，不重注册易语言看不到）。


### 2026-11-23 第六十四批（fix：DirectInput8Create 前置消息泵 + 排查记录：dx 注入红项根因＝安全软件按路径拦截）

**代码改动（保留）**：`libop/hook/InputHook.cpp` 的 `load_dinput_vtables()` 在调
`DirectInput8Create` 前先泵本线程消息队列（drain + Sleep(10) 循环 300ms）。
DirectInput8Create 要求调用线程是"活"的 GUI 线程：控制台宿主 / 无消息循环的进程
（op_test、python 嵌入宿主）里线程从未分发过消息时会返回 E_FAIL(0x80004005)。
对正常 GUI 宿主零影响（队列本就空转，仅多 300ms 一次性等待）。

**排查结论（环境项，非代码回归）**：11-21 起 dx 绑定三件套转红、11-23 晚
`RunAppLaunchesShortcut` 进程内崩溃（0xC0000005）——根因是本机安全软件按
**进程映像路径**拦截：位于 `D:\` 的进程 `DirectInput8Create` / ShellExecute(.lnk) /
`CoInitializeEx` 被拦（E_FAIL / E_ACCESSDENIED / 进程内崩溃），同程序放
`C:\Program Files` 完全正常（未签名 minhost 实验，D 盘失败、PF 目录成功）。
机器上**腾讯管家（2023 装）与火绒（2026-04 装）并存**，安装时间无法解释 11-09 全绿
→ 11-21 转红的时间线，触发面是安全软件的规则/库更新（管家规则库 11-23 15:02 有写入）。
处置：把 `D:\AutoPro`、`D:\AutoPro\OPTool`、蜀门目录加入**两家**信任区后重测。

**蜀门真机实测**（client.exe，32 位 D3D9，D 盘）：DPI 检测 ✓
（`GetWindowScale=1.50`，客户区 1360x768 帧口径）；`dx.d3d9` 绑定 11s 超时返 0，
约 40s 后该游戏进程 APPCRASH（KERNELBASE，0xc06d007e）——注入线程被反作弊/安全
软件杀死。**蜀门上禁用 dx 绑定**。

**VNC 查看器（UltraVNC，远程 LAOZ-PC）后台绑定实测**：绑定 gdi+windows/windows 后
截帧 ✓、本地物理光标不动 ✓、**鼠标消息被查看器转发到远程**（单击选中图标、
两次 LeftClick 间隔 0.12s 成功双击打开远程记事本并截图核实）；
`LeftDoubleClick` 内部间隔过长，VNC 服务器不判双击（只选中不打开）。
**键盘后台消息到不了远程**——UltraVNC 只转发合成鼠标消息，键盘只走真实硬件
输入钩子（查看器实现限制，与 op 无关；前台 normal 模式可用）。

**DPI 端到端确认**：VNC 查看器（150%、DPI 不感知目标）绑定/截帧/坐标换算全通，
帧 vs 物理屏幕差 0.12%、坐标闭环 0px；蜀门 150% 检测正确。OPTool 侧核查：
运行目录 `op_c_api_x64.dll` sha1 与最新构建一致（`sync_op_dll.py` 三处同步通过），
Optool 不做坐标缩放（纯透传），坐标语义由 op dll 统一处理。

**全量基线（11-23 晚，仓库根，排除崩溃用例连跑两轮，结果一致）**：
676 ran / 650·648 PASS / 12 FAILED 稳定复现：dx 家族 3（＝本次根因）、WGC 6
（VNC 查看器在场级联）、GetCmdStr 超时 1（既有环境项）、`RunAppLaunchesShortcut`
（安全软件 Shell 链路拦截，排除后才能跑完全量）；`DpiContextTest` 4 条全绿。
注：DpiContext 跨进程用例要求 **cwd=仓库根**（子进程向 `workbench/tmp` 写诊断文件），
从其他目录跑会 10s 超时假失败。

### 2026-11-23 第六十三批（fix：DPI 不一致窗口的坐标口径 —— 框选回填的区域整体错位 1.5 倍）

**现象**：绑定成功后用 OPTool 框选区域，回填到 OCR / YOLO 页的坐标不是客户区里框的那块；
偏差随「离客户区左上角的距离」线性变大，实测正好等于系统缩放比（本机 150% → ×1.5）。

**根因**：op 内部存在两套像素空间，且从未对齐。

- 窗口 DC 截帧（`gdi` / `gdi2` / `dx2` / hook）= **逻辑像素**（DPI 不感知窗口的真实位图尺寸
  404x281）；
- 跨进程 `GetClientRect` / `ClientToScreen` / `GetDpiForWindow` = **物理像素**（DPI-aware 宿主
  量到 606x421）。

目标进程 DPI 不感知（VNC 查看器、老程序、部分游戏）时两者差 `dpi/96` 倍。区域/找图/OCR 全部
以帧像素为坐标空间，于是 `ScreenToClient` 把物理屏幕坐标原样当帧坐标用，区域整体放大 1.5 倍。

自建 DPI 不感知靶子（逻辑客户区 404x281 / 物理 606x421，红块在逻辑 (200,150)）实测：

| 接口 | 修复前 | 修复后 | 说明 |
|---|---|---|---|
| `ScreenToClient(物理 1212,872)` | `(300,225)` | **`(200,150)`** | 回填区域错位的直接原因 |
| `ClientToScreen(200,150)` | `(1112,797)` | **`(1212,872)`** | 物理点击/取色会偏 100+ 像素 |
| `GetClientSize` | `606x421` | **`404x281`** | 与截帧尺寸一致 |
| `GetClientRect` | `(912,647)-(1518,1067)` | **`(608,431)-(1012,712)`** | 尺寸与帧自洽 |
| `GetWindowRect` | `630x480` | **`420x320`** | 与客户区同口径，边框偏移自洽 |
| `GetWindowScale` | `1.00` | **`1.50`** | 旧值恒 1.00（`GetDpiForWindow` 对不感知窗口恒返 96） |
| `Capture(0,0,606,421)` | 产出 606x421 BMP（越界填垃圾） | **自动裁到 404x281** | 越界不再静默读垃圾 |

**改法**：新增 `libop/base/DpiContext.h/.cpp`（RAII `dpi_context_scope` + `window_pixel_scale`
+ `screen_to_client_frame` / `client_frame_to_screen`），套在所有跨进程窗口度量与坐标换算处：

- `WindowState.cpp`：`GetClientRect` / `GetClientSize`
- `WindowService.cpp`：`ClientToScreen`
- `OpWindow.cpp`：`ScreenToClient` / `GetWindowRect` / `GetWindowScale`
- `GdiCapture.cpp`：`BindEx` / `refreshMetrics` / `requestCapture`（含每帧重算的 `dx_/dy_`）
- `HookCapture.cpp`：`BindEx` / `BindNox`
- `OpDraw.cpp`：绑定层叠加窗口的客户区度量

**换算不能按屏幕原点缩放**（首版实现踩的坑，用例当场转红）：非客户区（标题栏/边框）**不随
DPI 缩放** —— 实测同一个 unaware 窗口，逻辑边框 `(38,61)`、物理边框 `(42,77)`，而 `38×1.5=57≠42`。
所以 `物理屏幕 → 逻辑屏幕` 不能简单除以像素比，必须走
「宿主上下文 `ScreenToClient` 得**物理客户区偏移** → 偏移 ÷ 像素比」：客户区内部是纯缩放关系，
没有边框干扰。反向同理：`物理客户区原点 + 偏移 × 像素比`。

**为什么零回归**：目标窗口与调用线程同 DPI 上下文（所有 DPI 感知的正常程序）时 `scope.changed()`
为 false、`window_pixel_scale` 返回 1.0，一个数都不改。`GetWindowScale` 对感知窗口仍走
`GetDpiForWindow`，实测值不变。

**几何量与点换算的分工**：`GetClientRect` / `GetClientSize` / `GetWindowRect` 返回**帧口径**
（窗口逻辑像素，与截帧同空间），而 `ClientToScreen` / `ScreenToClient` 做**双向换算**
（输入/输出与宿主物理屏幕对齐）。这样「取尺寸做区域」和「框选回填」都各自拿到对的值；
`MoveWindow` 这类写操作对 unaware 窗口本就吃逻辑坐标，与 `GetWindowRect` 自洽。

**为什么只覆盖窗口类后端**：`normal` / `normal.dxgi` / WGC 抓的是**桌面/合成 surface**，天然是
物理像素，且内部（`MonitorFromWindow` / D3D surface / `DWMWA_EXTENDED_FRAME_BOUNDS`）全部在物理
空间自洽——强行切上下文会让裁剪错位。它们与逻辑帧后端的**坐标空间不统一**是独立问题（同一脚本
换显示模式坐标会跳），留下批处理，不在本批范围。

用例 `tests/dpi_context_test.cpp` 4 条：不感知靶子的 `ScreenToClient` 落在红像素上（最硬判据）、
`ClientToScreen` 回到宿主物理坐标且往返一致、`GetClientSize` 等于独立量的窗口自报尺寸、
DPI 感知靶子的比例仍等于 DPI 换算值。100% 缩放系统上显式 `GTEST_SKIP`，不给假绿。

**补充（第二轮实测，把三个坑固定下来）**

1. **原生 Win32 坐标 API 本身就是个陷阱**：对 DPI 不感知目标，`ClientToScreen` / `ScreenToClient`
   只把**起点**换成物理坐标，**增量不缩放**。实测同一窗口（150%）`ClientToScreen(30,30)` =
   物理原点 `+30`，而该点的真实物理位置应是 `+45`。也就是说宿主若"自己减客户区原点"，
   得到的是「物理原点 + 逻辑增量」的混合空间 —— 这正是首版实现偏 15px 的根源。
   正确做法只能是**除以实测像素比**（op 现在的做法）。
2. **像素比必须实测，不能查表**：`GetDpiForWindow` 对 DPI 不感知窗口**恒返 96**（实测确认），
   拿它算比例永远得到 1.00。op 改用「宿主上下文量到的客户区尺寸 ÷ 窗口自身上下文量到的尺寸」
   来求比例，并只接受 0.25 粒度的真实整数倍（100/125/150/175/200%），量不出来就退回 1.0
   （宁可不换算，也不要乱换算）。
3. **宿主进程必须自己声明 DPI 感知，op 管不了**：op 的 `OpContext` 构造里那句
   `SetProcessDPIAware()` 只能把进程提到 **system-aware**。而
   - 本机 Win11 24H2（build 26100）上 `user32.SetProcessDpiAwarenessContext` 对
     `PER_MONITOR_AWARE` / `PER_MONITOR_AWARE_V2` 直接返回 `E_INVALIDARG(87)`；
   - `shcore.dll` 已不再导出 `SetProcessDpiAwarenessContext`；
   - 想让宿主进程是 PerMonitorV2，**只能用应用清单**声明 `<dpiAwareness>PerMonitorV2</dpiAwareness>`。

   → 结论：宿主（OPTool 等）应带 PMv2 清单；在此之前，op 的坐标口径是「按调用线程当前
   awareness 解读」，两种宿主都能得到自洽结果。

**用例实现要点（可复现）**

- **必须跨进程**：`SetThreadDpiAwarenessContext` 只能降级、不能把 unaware 提升为 aware，
  而「aware 宿主 + unaware 目标」要求宿主与目标处于不同进程（窗口 awareness 由创建它的线程决定）。
  子进程完全不碰 DPI API（保持默认 unaware），父进程用线程级 `SetThreadDpiAwarenessContext(PMv2)`
  模拟 OPTool 这类宿主。
- **基准不能取自原生 API**（见上）：改用**物理屏幕像素扫描** —— 一次性 `BitBlt` 屏幕区域到
  内存位图，在里面找红块的实际物理位置，再要求 op 的换算必须命中它。这条基准完全独立于
  op 的换算逻辑，修复前 op 偏 15px、当场判红。
- **反向验证已做**：把换算临时改回修复前写法（去掉 ×/÷ 比例），两个跨进程用例立刻变红
  （偏差 14~15px），两个零回归用例仍绿；随后恢复并复跑全绿。

### 2026-11-23 第六十二批（fix：WriteStringToFile 改原子写 —— 并发读者在场不再失败，失败也不毁原文件）

`op::Op::WriteStringToFile`（C API `OpWriteStringToFile`）走 `write_utf8_file`，原实现是
「`CreateFileW(CREATE_ALWAYS)` 直接截断目标 → 写 BOM → 写正文」。三个真实风险：

1. **失败毁原文件**：截断发生在任何字节写成功之前，磁盘满 / 进程被杀 / 表满之类的中途失败，
   会让原文件变成半截甚至 0 字节。配置文件、字库清单这类东西不可恢复。
2. **假成功**：全程没有 `FlushFileBuffers`，返回 1 时数据可能还在系统缓存，断电/蓝屏即丢
   （与 `SaveDict` 那批"报成功 + 文件 0 条"同一类问题）。
3. **并发读者在场直接写失败**：`share=0` 独占打开，别的进程/线程正在读（编辑器、日志查看器、
   脚本读循环）时 `CreateFileW` 直接失败返回 0 —— 用户看到的是"保存莫名其妙失败"。

**改法**（同目录 tmp → 落盘 → 原子替换）：

```
CreateFileW(<path>.optmp, CREATE_ALWAYS, share=0) → WriteFile BOM+正文
→ FlushFileBuffers → 关闭句柄 → MoveFileEx(.optmp, path, REPLACE_EXISTING|WRITE_THROUGH)
```

- 任一步失败：删掉 `.optmp`，**原文件原样保留**，返回 0。
- **替换必须重试**：实测并发读下 `MoveFileEx` 间歇返 `ERROR_ACCESS_DENIED`（5）——
  1KB 22%、200KB 32%（读者带 `FILE_SHARE_DELETE` 也一样，这是 Windows 替换语义的固有窗口）。
  故对 `ACCESS_DENIED / SHARING_VIOLATION / LOCK_VIOLATION` 重试 8 次、间隔 4ms（约 32ms），
  其它错误（只读目标、路径非法）立即失败。读者留 1ms 间隔时可降到 2~4%，重试后实测 0 失败。

**用例**（`tests/file_api_test.cpp`，6 → 9 条）：

| 用例 | 判据 |
|---|---|
| `WriteLeavesNoTempFile` | 两次覆盖写后目录里没有 `*.optmp` 残留 |
| `ReadOnlyTargetFailsWithoutCorruptingOriginal` | 只读目标写入必须返 0，且**原内容不变**、无 tmp 残留 |
| `ConcurrentReadNeverSeesTornOrMissingFile` | 读者线程（原生 Win32 读，绕开 C API 共享缓冲）循环读 200KB，主线程交替写 A/B 40 次：读到半截 0 次、目标不可读 0 次 |

**反向验证**：把 `write_utf8_file` 退回旧实现（直接 `CREATE_ALWAYS` 写目标）→
`ConcurrentReadNeverSeesTornOrMissingFile` 立刻在 `OpWriteStringToFile == 1` 处转红（读者在场时写失败），
还原后 9/9 全绿、连跑 5 次稳定，`grep 反向验证用` 计数 0。

⚠ 遗留：同模块 `SaveDict` 走的是 `Dictionary::write_dict`，首版仍是"直接写 + 无 flush"，
用户明确"够用为主"故本批未动；若后续要做，按本条同一套 tmp+替换 模板改。

### 2026-11-23 第六十一批（fix：字库制作链路 —— 修 2 个会真丢数据的缺陷，补单条删除与批量原子入库）

**先排除的疑问**：性能不是瓶颈。实测 `AddDict` 5000 条 42ms、`GetDict` 导出 3000 条 2.5ms，
匹配侧（积分图预筛 + 按 `(h,w)` 分组 + 组内 `bit_cnt` 二分）已经优化过。所以本批只动正确性。

**P0-1 条数超过 32767 后彻底读不回来**

`Dictionary::dict_info_t::_word_count` 是 `__int16`。实测 33000 条：

```
AddDict 33000 条 → GetDictCount 返回 -32536      ← int16 溢出成负数
SaveDict  → ret=1（报成功），写出 1023008 字节
SetDict   → ret=0，读回 0 条                     ← _word_count<0 直接判失败
```

保存报成功、文件写出来了、打开是空的。常用字库 3500~7000 字撞不上，但 GB18030 全集、
CJK 扩展区、或多套字库合并就会撞。

修法（**新增 v2 格式，但只在超限时才写**）：

| 版本 | 头（8 字节） | 条目区 |
|---|---|---|
| v0 | `_word_count` = 真实条数 | 定长 `word_t`（32 列旧格式），只读兼容 |
| v1 | `_word_count` = 真实条数（≤32767） | `word1_info` + 点阵 |
| v2 | `_word_count` = `0x7FFF` 扩展标记 | 头后紧跟 **int32 真实条数** + 同 v1 的条目区 |

关键取舍：**≤32767 条时仍写 v1**，只有真超限才写 v2 —— 旧 DLL 依然能读新文件，回滚无风险。
同时 `Dictionary::size()` 改为直接取 `words.size()`，`info._word_count` 降级为「文件里的 v1 条数」，
不再是运行时真值来源（它本来就是溢出源）。

**P0-2 空名条目会抹掉已有名字，然后保存成空文件**

`add_word(const word1_t&)` 的 else 分支无条件 `set_chars(word.info.name)`。实测：

```
AddDict("A$11,8,30$<hex>") → 1
AddDict("$11,8,30$<hex>")  → 1      ← 同点阵、空名
GetDictCount → 1                     ← 内存说 1 条
SaveDict  → ret=1
SetDict   → 读回 0 条                ← write_dict 把空名条目删了
```

三处口径全不一致且无一句日志。修法：空名不再覆盖已有非空名；`write_dict` 增加 `dropped`
出参回传剔除数；**一条都不剩时返回失败**（绝不写出空文件还报成功）。

**P1 功能缺口**

| 缺口 | 修法 |
|---|---|
| 无单条删除，改错一条只能 `ClearDict` 整槽重来 | 新增 `RemoveDict`（`Op` / C API / COM id 560 / Python 四层贯通）。`Dictionary::erase()` 早就实现了，只是没对外暴露 |
| `AddDict` 只收单条，多行传入整批失败 | 改用 `for_each_dict_line` 遍历，**先全量解析再入库** → 任一行非法则一条都不写（旧式逐条调用会留下「前 499 条进库、第 500 条格式错」的半成功）。返回值 = 成功处理的行数，单行成功仍为 1 |
| 无字库合并 | 暂不做（`GetDict`+`AddDict` 脚本可达；等真实需求） |

**P2 工具侧**：`OPTool/WordDictTool/Scripts/WordDict.cs` 用 `string.GetHashCode()`（32 位）当
`Dictionary` 的 key，碰撞时 `ContainsKey` 命中就 `return` —— 两条不同字会被当成重复**静默丢弃**。
改为直接用字库串作 key（`StringComparer.Ordinal`）。字库工具最不能容忍的就是"静默少一条"。

**验证**：`tests/dict_batch_test.cpp` 8 条全 PASS。判据全部走公开接口，唯一的内部读取是
`.dict` 文件头前两字节（版本选择本身就是格式契约）。

反向验证（改错实现必须转红，还原后必须全绿）：

| 故意改错 | 转红用例 |
|---|---|
| `extended = false`（强制写 v1） | `LargeDictionarySurvivesInt16Overflow` |
| 空名无条件覆盖 | `EmptyNameDoesNotEraseExistingName` |
| `AddDict` 退回单条解析 | 4 条（含 `AddDictAcceptsMultipleLines`、`RemoveDictDeletesOnlyMatchedEntry`） |

其他口径：C ABI 手册 432 → **433 条**（`gen_c_api_manual.py` 零未归类），
C++ 手册参数注解 1643 → **1646/1695（97.1%）**。

### 2026-11-23 第六十批（docs：C ABI 手册 316 → 432 条，改为生成器产出；修文档生成器出参解析）

**问题**：`docs/2026-10/OP_API手册_20261015.md` 是 316 条时代的**手写**清单，此后陆续新增的
**116 个 C API 导出**（加密与摘要 12、注册表 4、全局热键 4、并发诊断 1、图像句柄注册表 7、
内存版识别入口 14、绘制状态与上屏 6、绘制标签替换 3、UIA 8、音频 8、YOLO 20、汇编 3、
时间轴 8、颜色转换 6，另 Image/OCR/Draw 旧分区内新增 7）全都没收录。
手册说 316、头文件实际 432 —— 这种偏差没有任何机制会报警，靠人工比对才发现。

**做法**：新增 `scripts/gen_c_api_manual.py`，从 `include/op_c_api.h` 生成 `docs/2026-11/OP_API手册_20261123.md`。

| 机制 | 说明 |
|---|---|
| 旧条目零漂移 | 先解析旧手册得到 `函数名 → 分区` 基线映射，**已在旧手册里的函数一律沿用原分区**，位置不被打乱 |
| 新条目显式归类 | 新增函数按 `NEW_SECTIONS` 的正则表归类；规则顺序有意义（`^OpYolo` 必须排第一，否则 YOLO 的 `*FromMem` 会被「内存版识别入口」的 `FromMem$` 先吃掉） |
| 未归类即报警 | 出现无规则命中的函数时**非零退出并打印名单**，不静默塞进某个分区 —— 这是本批真正要解决的「静默偏差」 |
| 口径分离 | 头部同时写明 `op_c_api.h` 432 个 C ABI 导出 与 `op.idl` 426 个 COM 方法，**明确标注二者不是同一口径**（历史上曾把 COM 的 318 当成 C ABI 数） |

**结果**：432 条 / 34 分区，与头文件**逐条对得上**（0 缺 0 多 0 重）。旧文件保留原样并在头部加
「已被取代」指针，符合 v1→v2 不静默修改的纪律。

**顺带修**：`scripts/gen_api_reference.py` 的参数解析正则把 `std::wstring &retstr` 拆成
类型 `std::wstring &r` + 名字 `etstr`，导致 HTML 手册里 **105 条出参显示成 `etstr`/`etjson`**，
而 PARAM_DOCS 注解表里那些键当初也是照着这个 bug 起的伪名 —— 等于「错的名字互相验证通过」。
修正解析后把注解键改回真实名（`retstr`/`retjson`/`ret_str`/`rettitle`），并删掉通用表里的重复键。

| 产物 | 数字 |
|---|---|
| `docs/api_reference.html` / `api_llm.md` | 425 个接口；参数注解 1643/1692（**97.1%**），重跑零漂移（仅时间戳） |
| `docs/2026-11/OP_API手册_20261123.md` | 432 条 / 34 分区（新增） |
| `docs/INDEX.md` | 常驻文档表新增 C ABI 手册行；`api_reference.html` 行 310→425、1177→1643；旧 C API 手册行标注「已被取代」 |

验证：`gen_c_api_manual.py --check` → 432 已归类 / 0 未归类；手册条目数与 `op_c_api.h` 集合
双向差集均为空。无代码改动，未重编（DLL 与上一批一致，发布件 sha1 复核 MATCH）。

### 2026-11-23 第五十九批（feat：Assemble/Disassemble 落地 —— 本地源码构建 keystone/capstone，解开批 D 阻塞）

批 D（五十二批）当时把 `Assemble` / `Disassemble` 标为**阻塞**并如实上报：vcpkg 引导自身
工具链时用 `CreateFileW` 重定向 stdin 解压 7z，沙箱里返回 `Access is denied`，两个 port 都装不上。
本批换成**本地源码构建**，阻塞解除。

| 接口 | 契约 |
|---|---|
| `Assemble(asm_text, arch)` | keystone（内嵌 LLVM MC）。Intel 语法，多语句用换行/`;` 分隔，**不自动补 ret**；JSON `{ok,size,count,hex}`，`hex` 空格分隔、可直接喂 `AsmCall` |
| `Disassemble(bytes_hex, address, count, arch)` | capstone。JSON `{ok,mode,count,insns:[{addr,bytes,mnemonic,op_str}]}` |

**`Disassemble` 比原预留签名多了 `arch`**：原签名没有位数信息，x64 宿主按 64 位模式解
32 位游戏代码会**静默产出错码**（`0x50` 变成 `push rax` 而非 `push eax`）。接口此前从未能返回
数据，加参数不构成破坏性变更；`arch` 支持 32/64，`0` = 按当前进程位数，**不做猜测**。

层覆盖：C++ / C API / COM（id 557~559）/ Python。**批 D 当时只落了 C++ 与 C API，COM 是漏项**，
本批一并补齐（`AsmCall` / `Assemble` / `Disassemble` 三个都在 COM 上，均回 JSON 字符串）。

构建链路：新增 `scripts/build/_wb_build_asm_libs.py` —— 下源码（sha256 校验）→ Ninja + MSVC
`/MT` 编静态库 → 落 `3rd_party/{keystone,capstone}/lib/{x64,x86}/`。缺库时 `libop/CMakeLists.txt`
**FATAL_ERROR**，不退化成"编得过、跑起来才发现是空壳"。来源/许可证/改意见
`3rd_party/keystone/README.md`、`3rd_party/capstone/README.md`。

**三个必须记下来的坑**：

1. **CMake 4.3 直接拒绝 keystone**。`cmake_minimum_required(VERSION 2.8.7)` 会被拒，
   `cmake_policy(SET CMP0051 OLD)` 更是硬错（4.x 已移除该策略的 OLD 行为）。
   解法：用 **VS 自带的 cmake 3.31.6**（`Common7/IDE/CommonExtensions/Microsoft/CMake/`），
   配合 `-DCMAKE_POLICY_VERSION_MINIMUM=3.5`。用 pip 装的 cmake 永远配不过去。
2. **`keystone.h` 无条件 `dllexport`**。该宏会把 `/EXPORT:ks_open` 写进静态库 .obj 的 `.drectve`，
   链接器无条件照办 → `ks_*` 十来个符号自动进 op.dll 导出表，**改使用侧头文件拦不住**，
   必须在源头打 `KEYSTONE_STATIC` 分支并重编。验证：`dumpbin /directives keystone.lib` 里
   `/EXPORT:ks_` 计数 = 0；改前改后 op_c_api_x64.dll 导出集 444 条**零差异**。
3. **keystone 的 radix bug**：`ks_option()` 第一行无条件 `setRadix(16)`，而 `KS_OPT_SYNTAX_INTEL`
   等不带 RADIX16 位的分支从不改回 → 裸数字全按十六进制（`mov eax, 100` 编成 `0x100`=256），
   并且**写不出十进制**（`42d` / `0d42` / `42h` 全 `KS_ERR_ASM_INVALIDOPERAND`），
   官方选项 `KS_OPT_SYNTAX_RADIX16` 也形同虚设。改为入口 `setRadix(10)`：裸数字=十进制、
   `0x`=十六进制，是**严格更宽**的字面量语法。

另：`LLVM_TARGETS_TO_BUILD=X86` 把 keystone 编译量压到 84 个 TU / 单架构 ~35 秒；第三方源码按 `/std:c++14` 单独编（LLVM 3.9 是 C++11 时代代码，C++17 下会撞已移除的
`std::binary_function` 一类东西）。capstone 只编 x86 后端（3MB 级，全架构约 3 倍）。

**x86 构建暴露的两个既有隐患**（x64 单架构验证发现不了，这是"双架构都过才算过"的价值）：

4. **`_wb_ninja_record.py` 的引号丢失**。launcher 是"ninja → python 包装脚本 → cl"两跳，
   `sys.argv` 里的 `/DOP_VERSION="5.2.0"` 在**第一跳**就被 CRT 当语法引号吃掉，
   再用 `list2cmdline` 拼回去时已无引号可转义 → cl 收到 `/DOP_VERSION=5.2.0`
   → `_T(OP_VERSION)` 展开成 `L5.2.0` → `error C2065: "L5": 未声明的标识符`。
   曾在 2026-11-21 归因到 `os.execv`，实际根因是"两跳必然丢引号"，换 subprocess 也不够。
   现在 launcher 用 `GetCommandLineW()` 取**原始命令行**、砍掉自身前缀后整条原样作为
   `lpCommandLine` 转发，完全不经过解析/重拼。
5. **IDL `hyper` 与 C++ `LONG_PTR` 在 x86 不等价**。批 H 的 `UiaDump`/`UiaFind` 声明成
   `[in] hyper hwnd`，MIDL 生成 `__int64`；而 `OpAutomation.h` 写的是 `LONG_PTR`。
   x64 上 `LONG_PTR == __int64` 恰好相等所以一直编得过，x86 上 `LONG_PTR == long`
   → 参数签名不匹配纯虚函数 → 类仍抽象 → `C2259: 无法实例化抽象类`（连带把本批
   新增的 `AsmCall` 一起拖红）。已按本仓库既有约定改成 IDL `[in] LONG_PTR hwnd`
   （与 `AudioQueryWindow` / `GetWindowScale` 一致），C++ 侧不动。

**顺手修掉文档生成器的一个老 bug**：`gen_api_reference.py` 的参数解析正则
`^(.*?[\w\)])\s*(\*+)?\s*(\w+)$` 不认 `&`，于是 `std::wstring &retstr` 被拆成
类型 `std::wstring &r` + 名字 `etstr`。结果是 **105 条出参在 API 手册里显示成
`etstr` / `etjson`**，而注解表里那些 `"etstr"` / `"etjson"` / `"et_str"` 键其实是照着
这个 bug 起的伪名（等于"用错的名字互相验证通过"）。正则改为吃 `[&*]+`，伪键全部改回
`retstr` / `retjson` / `ret_str`，参数注解覆盖 1643/1692（97.1%，与修前同数但名字是真的）。

测试：`tests/asm_batch_test.cpp` 6 → **13 条全 PASS**。判据都是**区分性**的而不是"能跑通"：
位数（`mov rax, 42` 在 32 位必失败 / `0x50` 在两种模式下 `op_str` 分别是 `eax`/`rax`）、
radix（十进制 100 → `64 00 00 00`，`0x100` → `00 01 00 00`）、端到端
（assemble 出的 hex 直接喂 `AsmCall` 执行，返回值必须对）、200 次重复调用结果一字不差。
**反向验证**：把 `KS_MODE_32/64` 故意写反 → 5 条转红；还原后 13/13 全绿。

### 2026-11-23 第五十八批（feat：UIA 元素层最小集，8 个新接口）

图色之外的第二条路：直接读 UI 元素树，**不依赖分辨率 / 主题 / DPI**。
核心价值是给图色做"语义锚点"——先用 `UiaFind` 拿到面板矩形，再在那个矩形里 `FindPic`，
搜索面积从全屏降到几百像素；控件状态（可用/勾选/文本）直接读，绕开 OCR 的误识风险。

| 接口 | 契约 |
|---|---|
| `UiaDump` | 按深度列出窗口下全部元素（`hwnd=0` 取前台窗口）；JSON `{ok,nodes:[...],count}` |
| `UiaFind` | 选择器查找，`timeout_ms>0` 轮询到超时；JSON `{ok,count,elements:[{id,...,value}]}` |
| `UiaFromPoint` | 屏幕坐标命中的元素（"鼠标所指是什么控件"） |
| `UiaInvoke` | Invoke 模式触发；复选框等无 Invoke 的走 Toggle 兜底 |
| `UiaGetValue` / `UiaSetValue` | ValuePattern 读写；只读控件 SetValue 返 0 |
| `UiaRelease` / `UiaReleaseAll` | 元素注册表释放，返回释放个数（长跑脚本必须及时释放） |

选择器语法：`name=确定 >> class=Button`；`name*=确定` 为包含匹配；
键支持 `name` / `class` / `id`(automationId) / `type`(类型名或数字) / `index`(0 基)。
逐级过滤的语义是"在上一级结果的**后代**里找"，与 UIA 的 Descendants 一致。

**三条必须写进文档的边界**（否则用户会拿它去跑游戏然后说没用）：
1. 只对暴露 UIA 的程序有效：Win32 / WinForms / WPF / Qt（开 accessibility）/ Chromium 系。
   **DX 自绘的游戏界面节点树是空的**。
2. `element_id` 是**本进程内**的注册表序号，`op_com` 与 `op_c_api` 各链一份 libop、各有一份注册表
   → 跨层拿 id 必找不到（和热键用命名共享内存跨两份 DLL 的做法不同，这里没有跨层需求）。
3. 坐标是**屏幕物理像素**，与绑定态客户区坐标不是一套。

实现要点：
- 新增编译单元 `libop/op/OpUia.cpp`（`libop/CMakeLists.txt` 的 `OP_CLASS_SOURCES` 已列），
  链接系统库 `uiautomationcore`（Win7+，**不新增 DLL 依赖**）。
- 宿主可能已经是 STA（.NET 宿主）：`CoInitializeEx` 的 `RPC_E_CHANGED_MODE` 视为"已初始化"继续用，
  当成失败会导致在 WinForms 宿主里永远调不通。
- 节点遍历上限 4000，超大窗口不会把调用卡死（可能截断）。
- **用例必须把窗口放到独立线程**：本进程既是 UIA client 又是 provider，同线程查询会互相等死。

层覆盖：C++ / C API（8 个）/ COM（DISPID 549~556）/ Python（`uia_dump` 等 8 个）。
测试：`tests/uia_test.cpp` 6 条（Dump 内容、Invoke 真的触发 BN_CLICKED、选择器三种变体、
ValuePattern 读写、非法入参显式失败、ReleaseAll 计数与幂等），**实测 6/6 PASS**；
`c_api_null_handle_test.cpp` 重生成后 8 个新函数全部覆盖，两条全绿。
文档：`gen_api_reference.py` 补 UIA 段 10 个参数注解，覆盖 96.4% → **96.8%（1637/1691）**，UIA 段 100%。
Python ctypes 冒烟：`uia_from_point(5,5)` 在 Chromium 界面上直接读到 `TabStripRegionView`，
非法选择器返回带中文说明的 `ok:0`，`uia_release_all` 计数与幂等均符合契约。

全量回归（`-WgcTest.*`）：**643 ran / 638 PASS / 4 SKIP / 1 FAILED**（637 → 643 为本批 +6 条）。
唯一红项是已知负载敏感项 `WindowServiceTest.GetCmdStrReturnsPartialOutputOnTimeout`
（单跑通过，与本次改动无关）；4 个 SKIP = 无 FurMark / 注册表写受限 / 两个 OCR 并发用例按环境跳过。

**编译坑（记一笔）**：UIA 的控件类型是 `CONTROLTYPEID`（UIAutomationClient.h 的 `get_CurrentControlType` 出参），
**不存在** `CONTROL_TYPE` 这个类型；`guard_exceptions` 在 `op/OpCaptureHelpers.h` 里，
不是 `OpResult.h` —— 新写 draw/ocr 类门面时容易漏 include。

### 2026-11-23 第五十七批（feat：绘制状态 + 真填充 + 绑定层画图 + 图片句柄上屏 + 标签替换，共 7 个新接口）

DrawGui 子集的三个"用起来立刻缺"的点：颜色不能指定、填充是假的、绑定层画不了图。
全部落在既有 `OpDraw.cpp`，**无新增 `.cpp`**。

| 接口 | 契约 |
|---|---|
| `DrawSetColor` | Ex 系列描边色（`RRGGBB`），影响之后绘制的图元，已画的不变；非法色返 0 且不改状态；默认白 |
| `DrawSetFill` | 填充开关 + 填充色。`enable=0` → mode 0/2 退化为描边；`color` 空 = 沿用当前色；支持 `RRGGBB`（自动 0x66 半透明）与 `AARRGGBB`（显式 alpha）；默认开、默认半透明红 |
| `DrawImageEx` | 绑定窗口内画图片文件（客户区坐标）；**文件不存在显式返回 0**（屏幕层是静默跳过，Ex 系列一律要给明确反馈） |
| `DrawImageFromHandle` | 图片句柄内容画到屏幕叠加层；像素折进图元，**句柄随后释放不影响已提交的图元** |

实现要点：
- `DrawRectEx` 的 `mode` 真正生效：`0` 纯填充（不描边，`line_width` 忽略）/ `1` 纯描边 / `2` 填充+描边 /
  其它值按描边并记日志。**撤销上一批"填充按描边画"的降级说明**。
- 两层的图元渲染抽成公共 `render_cmds(g, cmds, ox, oy)`（原先是两份重复的 switch），
  屏幕层传 `-虚拟屏左上角`、绑定层传 `0`；改一处两层同时生效，不会再出现"屏幕层支持、绑定层漏了"。
- 图元上限 `4096`，超限丢最旧（G5）。脚本死循环绘制不再把内存吃光；丢的是旧标注，可视化场景无害。
- 图片句柄上屏走像素拷贝：截屏来的图像 alpha 通道通常是 0（GDI 不写 alpha），原样上屏会全透明，
  所以统一拉满，真半透明用 `alpha` 形参控制。

层覆盖：C++ / C API（`OpDrawSetColor` 等 4 个）/ COM（DISPID 542~545）/ Python（`draw_set_color` 等，
顺带把批 B 漏注册的 7 个 `OpDraw*` 也补进了 `_ffi.py`）。
测试：`tests/draw_batch_test.cpp` 新增 4 条（状态校验、绑定层 5 图元 + 缺文件不留图元、句柄上屏与释句柄后图元存活、上限裁剪），
**9/9 PASS**；`c_api_null_handle_test.cpp` 重生成后两条全绿。
文档：`gen_api_reference.py` 补 Draw 系列 12 个参数注解，覆盖 95.9% → **96.7%（1599/1653）**，Draw 段 100%。

**踩到的环境坑**：Git Bash 里 `export TEMP='D:\x' TMP=$TEMP` 中 `$TEMP` 展开的是**旧值**（同一行参数展开先于赋值），
导致 `TMP` 仍是 `C:\...\Temp`、`GetTempPathW` 走 TMP 优先 → 造图用例假红。
必须 `export TEMP='D:\x'` 与 `export TMP='D:\x'` 分两条写死在两个**同一路径**上（斜杠方向随 bash 转换无妨）。

#### 标签替换：解决"实时跟踪框只能全清重画"

| 接口 | 契约 |
|---|---|
| `DrawRectTag` | 屏幕层带标签矩形。同标签重画 = **就地替换**（z 序移到最上），不累积 |
| `DrawRectExTag` | 绑定层同款（客户区坐标），mode 语义同 `DrawRectEx` |
| `DrawRemoveTag` | 删除同标签图元（**两层一起清**），返回删除个数；0 = 无匹配或标签为空 |

**为什么是标签不是 id**：id 是裸数字，脚本跟丢一次就永久错位；标签是调用方自己起的名字
（`"boss_hp"`），重画时自然复用，不需要记住任何返回值。代价是不能按"任意图元"删除——
需要那样时仍然 `DrawClear`。

实现：`push_cmd()` 统一"同标签替换 + 超限裁剪"，两层共用同一份规则（原先上限逻辑是各写一遍，
正是"屏幕层改了绑定层忘了"的高发写法）；`erase_tag()` 供两层 `remove_tag()` 复用。
测试新增 2 条（标签替换/删除计数、绑定层标签），含"空标签返 0""非法色返 0 - 不留图元"。

### 2026-11-23 第五十六批（feat：YOLO 命名模型平台 + 加密/注册表/热键补全，共 23 个新接口）

对标 OLA 补齐两块能力：**#3 YOLO 模型平台**（多模型注册表 / 热切换 / 设备枚举 /
`OPYMOD01` 加密模型包 / 内存加载不落明文）与 **#4 低成本补全**（AES-256-GCM、PBKDF2-SHA256、
流式文件哈希、RSA PKCS#1 v1.5、注册表四件套、全局热键）。

全部落在既有编译单元（`OpCrypto.cpp` / `OpRuntime.cpp` / `OpInput.cpp` / `OpYolo.cpp` /
`YoloDetector.cpp` / `OnnxYoloEngine.cpp`），**无新增 `.cpp`**，不需要重跑 CMake configure。

#### 1. YOLO 命名模型平台（7 个）

| 接口 | 契约 |
|---|---|
| `YoloLoadModel` | 按名字加载进注册表，返回 per-model JSON（`name/task/task_code/encrypted/active/input_*/device/dml/memory_loaded`，内存加载时省略 `path`）；新加载的自动激活 |
| `YoloUseModel` | 热切换 active；未注册名字返 0 |
| `YoloReleaseModel` | 释放指定模型；`name` 空 = 全部释放；释放 active 后引擎回到未加载（`task=none`） |
| `YoloListModels` | 注册表快照 `{ok,active,count,models[]}` |
| `YoloListDevices` | DXGI 枚举：CPU 恒在（`index=-1`、`type=cpu`），附 `dml_available` |
| `YoloEncryptModel` / `YoloDecryptModel` | `.onnx` ↔ `OPYMOD01`（magic 8 字节无 NUL + AES-256-GCM）；解密失败不产出文件 |

实现要点：
- 加密包加载走 `load_named_memory`（`Impl::load(path, mem, len)`），**全程内存，不落明文临时文件**，
  密码用 `--password=` 从 argv 摘除后再交给引擎，用完 `secure_zero`。
- 失败不留半注册（注册表项与引擎状态一起回滚）；`init/release` 会清 `m_active`；
  快照走 `snapshot_locked`，避免 `m_mutex` 重入死锁。

#### 2. 加密补全（8 个）

- `AesEncrypt` / `AesDecrypt`：容器 `magic[8]|version|plain_size|salt[16]|nonce[12]|tag[16]|cipher`，
  AAD = 前 20 字节，PBKDF2-HMAC-SHA256 10 万轮；每次随机 salt/nonce ⇒ 同明文两次密文不同；
  密码错/截断/篡改/非法 base64 一律空串（GCM 认证失败不吐乱码）。
- `Pbkdf2Sha256`：`iterations∈[1,1e7]`、`length∈[1,1024]`，输出 hex；RFC 向量钉死。
- `Md5File` / `Sha1File` / `Sha256File`：流式读，大文件不进内存；文件不存在返回空串。
- `RsaEncrypt` / `RsaDecrypt`：CryptoAPI + PKCS#1 v1.5，支持 PKCS#1/PKCS#8 PEM（PKCS#8 内层解包），
  明文上限 `mod_len-11`；公钥/私钥角色错用必须失败。

#### 3. 注册表四件套（4 个）

`RegistryReadString/WriteString/ReadDword/WriteDword`：支持 HKLM/HKCU/HKCR/HKU/HKCC 及 `HKEY_*` 全名，
`name` 传空 = 默认值；类型不符/缺失返 0 并清零出参；写接口键不存在会自动创建，非法根键返 0。

#### 4. 全局热键（4 个）

`HotkeyRegister/Unregister/Poll/UnregisterAll`：进程级状态放在命名共享内存
`Local\OpHotkeyShm_<pid>` + 事件 `Local\OpHotkeyEvt_<pid>`，owner 用 `InterlockedCompareExchange` 选举，
消息窗口 `Local\OpHotkeySink_<pid>`（`HWND_MESSAGE`），ring 256 保 FIFO。
约束：`id∈[1,0xBFFF]`、`modifiers` 只允许低 4 位、`vk∈[1,255]`；
`Poll` 返回 id，超时 0，`timeout_ms=0` 非阻塞、`<0` 最多等 60 秒。因进程级状态不在静态变量里，
`op_com` 与 `op_c_api` 各自静态链一份 libop 也不会分裂。

#### 5. 七层链路与验证

- 层：`include/libop.h` → `libop/op/Op*.cpp` → `include/op_c_api.h` + `op_c_api.cpp`
  → `op.idl`（尾部追加 519..541）+ `OpAutomation.h/.cpp` → `bindings/python/op/_ffi.py` + `api.py`
  → `tests/` → 本文档 + `scripts/gen_api_reference.py` + 发布件同步。
- 导出：`dumpbin -exports` **417 个**，23 个新裸名全在。
- 新增用例 12 个（`CryptoApiTest` / `RegistryApiTest` / `HotkeyApiTest` / `YoloModelPlatformTest`）：
  实测 **18 PASS / 1 SKIP / 0 FAIL**。
- 全量回归（`-WgcTest.*`）：**631 ran / 629 PASS / 2 SKIP / 0 FAILED**（用例口径修正后复跑结果）。
  修口径前那一轮是 627 PASS + 2 个环境相关红项（`WindowServiceTest.GetCmdStrReturnsPartialOutputOnTimeout`
  负载敏感、`CoverageOcrColorTest.AutoOcrLineIsAliasForBothBranches` 未绑定窗口时截桌面），
  第 7 节改完靶子后均归绿。2 个 SKIP = 无 FurMark 窗口 / 注册表写受限。
- `scripts/gen_c_api_null_handle_test.py` 两处修正（生成文件本身仍勿手改）：
  ① 新增 `nullptr_funcs()`——`if (!handle) return nullptr;` 的 13 个 API（YOLO Ex2/任务维度、
  FindStr 系列）失败值就是 `nullptr`，此前一律按空串断言，长期假红；
  ② `json_funcs()` 除 `call_json_string` 外，也识别手写 null 分支直接返回 JSON 字面量的函数
  （`OpYoloLoadModel`），按 `"ok":0` 断言。
- 参数注解覆盖 1638 → **1574/1638 = 96.1%**（94.2% → 96.1%），23 个新接口**参数全覆盖**；
  YOLO 分组 14 → 21（模型平台显式 `REROUTE` 归位，避免落进 OCR 段）。

#### 6. 测试口径与两个坑（写下来防止再踩）

- **热键用例不按真键**：直接 `PostMessage` 到 `OpHotkeySink` 窗口验证"注册 → 排队 → 轮询"整条链路；
  连 `id+1`（未注册）也故意投一条，验证窗口只搬运 `WM_HOTKEY` 不校验注册表。无桌面会话时 SKIP。
- **多目标模型"4 条"依赖靶子尺寸**：`yolo_multi_test.onnx` 的 4 个框在 640 输入空间里 `cy` 到 400，
  console 类靶子（约 900×160）会让下游框判到画面外、只剩 2 条 ⇒ 该类断言必须用 640×640 纯色靶子。
- **注册表用例在受限环境会 ERROR_ACCESS_DENIED(5)**：用例先做一次原生 `RegCreateKeyExW` 探测，
  只在原生调用就被拒时 SKIP 并写明原因；实现坏了（原生能写、API 写不进）依旧 FAIL。
- **base64 尾字符不是有效位**：末组只剩 1 字节时后两个字符的低位被解码器丢弃，改结尾等于没改
  （RSA 篡改用例曾因此假红），改动必须落在中间字符。

#### 7. 顺带修正：屏幕抓取类用例的"未绑定 = 空串"是错的（环境项收口）

`check_bind()` 在未显式绑定时会**自动绑桌面窗口**（screen mode fallback），所以未绑定 ≠ 不识别。
旧用例拿未绑定的 `10×10` 桌面区域断言空串，桌面左上角一旦有像素就假红（实测颜色分支返回 `"1"`，
无色分支返回 `""`，同参数两次结果不同）。

改法：靶子换成**倒置区域**（`x2 < x1`）——`with_captured_region` 因宽高 ≤ 0 不执行识别回调，
恒返空串且 0 ms，与前台画面完全无关；未绑定的非空区域只断言"返回非空指针、不崩"，不断言内容。
涉及 `CoverageOcrColorTest.AutoOcrLineIsAliasForBothBranches`、
`CoverageOcrColorTest.OcrAutoColorEmptyAreaReturnsEmpty`（原 `OcrAutoColorUnboundReturnsEmpty`）、
`CoverageQRCodeTest.InvalidInputsAreSafe`。

断言区分力已验：同进程同 DLL 下 `(10,10,5,5)` 倒置区返 `''`（0 ms），`(0,0,10,10)` 桌面区颜色分支返 `'1'`
（35 ms）——若区域裁剪失效，新断言必红。

另记 OCR 默认档位口径（`HttpOcrService::normalize_engine_name`）：`""` / `onnx` / `builtin` / `v6` /
未知档位名**全部归一化到 v6 精度档**，只有显式传 `v4` 才切快档（`OnnxOcrEngine::init` 里
`use_v4 = (engine == L"v4")`）；`--cls=` 默认随档位（v6 开、v4 关）。

### 2026-11-22 第五十五批（feat：形态学 3 模式 + 颜色转换 6 接口 + SHA256/HMAC/随机/GUID + 坐标过滤/密集区）

低风险高复用补口，全部落在既有编译单元（OpImage / OpCrypto / OpAlgorithm / OpOpenCv /
OpenCvHelpers），无新增 `.cpp`，不需要重跑 CMake configure。

#### 1. 形态学：gradient / tophat / blackhat

`MorphologyMode` 扩到 7 值，映射 `cv::MORPH_GRADIENT/TOPHAT/BLACKHAT`；`CvMorphology`
与 `CvPipeline` 的 `morph` 步骤共用同一解析表，新增别名 `grad` / `top_hat` / `black_hat`。
参数形态不变，老脚本零影响。

#### 2. 颜色转换（6 个）

| 接口 | 契约 |
|---|---|
| `Hex2RGB` / `Hex2ARGB` | 颜色串 → 分量；支持 `RRGGBB` / `AARRGGBB`、`#`/`0x` 前缀、大小写、`-delta` 后缀截断；6 位 alpha=255；解析失败返回 0 且出参清零 |
| `ARGB2Hex` / `GetColorHex` | 分量 → `AARRGGBB` / `RRGGBB` 大写串；分量越界截断到 0/255（不回绕） |
| `RGB2HSV` / `Hex2HSV` | H∈[0,360)、S/V∈[0,100]（double）；与 hex 路径同口径 |

#### 3. 哈希与随机（4 个）

- `Sha256`：CALG_SHA_256，小写 hex，口径同 Md5/Sha1（UTF-8、空串→空串）。
- `HmacSha256`：手搓 RFC 2104（K' 补零/超长先哈希、ipad/opad），RFC 4231 向量钉死；
  空 key→空串，空消息仍出摘要。
- `GenerateRandomBytes`：`CryptGenRandom`，length∈(0,4096]，输出 2×length 位 hex。
- `GenerateGuid`：`CoCreateGuid`，大写 `8-4-4-4-12`、无花括号。

#### 4. 坐标算法（2 个）

- `ExcludePos`：按 `x1,y1,x2,y2|...` 剔除矩形内点（含边界、坐标顺序不限、非法项跳过、
  空列表不过滤），输出保持输入格式，另出保留点数。
- `GetDenseRect`：固定 `width×height` 滑窗（右下开区间），锚点只需取输入点即得最优；
  输出 `x,y,count`，并列取最靠上再靠左。

#### 5. 层覆盖与验证

C++ / C API / COM（DISPID 507~518）/ Python ctypes 全通；COM `op.idl` 仍为无 BOM UTF-8。
`gen_api_reference.py` 补 12 个函数的参数注解（本轮新增参数零缺口）。
测试：新增 10 个用例（形态学三模式判别、颜色转换边界、SHA256/HMAC 已知向量、
随机/GUID 形态与多变性、两点过滤/密集窗），定向 10/10 通过；
全量回归 **619 ran / 618 passed / 1 skipped（FurMark）/ 0 failed**。
Python ctypes 冒烟：12 个新方法逐个返回预期值。

#### 6. 顺带修复：时间轴 C API 的 `*ret` 恒为 0

`OpInputSyncEnable` / `OpSetInputMonitor` / `OpInputSyncLink` 用 `call_ret` 把核心层的
`long *ret` 当成了函数返回值，出参指针从未写回，调用方永远读到 0。三个入口统一改为
`out_int(ret, 0)` + 调用后 `out_int(ret, *r)`；C# 冒烟确认 `OpSetInputMonitor` 注册/取消
均返回 `status=1, ret=1`。op_x64 未变，op_c_api_x64 已同步到 op bin、Python 包与
OPTool/GMAJ 运行目录。

消费端：OPTool `OpSoft.cs` 补 12 个新 API + `SetInputMonitor`（OpExport 当前无法解析
回调 typedef 且对 `std::wstring&` 出参生成非法 C#，故定点补充）；GMAJ `resource/op_runtime`
同步 `api.py`/`_ffi.py` 与两份 x64 DLL，经 `core.opx._runtime.load_op()` 冒烟全通。

### 2026-11-22 第五十四批（feat：YOLO Pose/Obb 补齐 + 全任务 Python/COM 暴露 + DirectML 可选 GPU）

承接第五十批（当时明确「Pose/Obb 不做」）与本轮补齐清单第 1、3 项。

#### 1. 任务维度补全：Pose / Obb

引擎解码新增 `Task::Pose` / `Task::Obb`，与 Detect/Segment/Classify 共用同一套预处理
（letterbox + CHW/255）和会话管理，任务判定的优先级不变：metadata `task` → 输出形状 → `--task`。

| 接口 | 契约 |
|---|---|
| `YoloPose` / `YoloPoseFromFile` | 每框带 `keypoints`（按模型顺序，x/y/confidence，原图尺度）；关键点数优先 `--kpt=N`，其次 metadata `kpt_shape`，最后 17 |
| `YoloObb` / `YoloObbFromFile` | `center/size/angle`（弧度）+ `angle_deg` + 轴对齐 `bbox` + `corners`（左上/右上/右下/左下）；重复框用旋转框裁剪后的 IoU 抑制 |

**契约沿用批 C**：任务不符返回 **-1**，无结果返回 **0**。层覆盖：C++ / C API / COM（DISPID 498~505）/
Python ctypes。同时把第五十批只到了 C++/C API 的 Classify/Segment/GetModelInfo 一并补到 COM（498~506）
与 ctypes，避免"有接口但脚本调不到"。

#### 2. DirectML：`--device=N`，失败自动回退

- provider 通过 `OrtApi::GetExecutionProviderApi("DML", ...)` 获取，**不链 DML 导入库**；
  缺 DML 版 onnxruntime.dll / DirectML.dll 时仅日志提示并回退 CPU，`SetYoloEngine` 不失败。
- `SessionOptionsAppendExecutionProvider_DML` 调用外包 SEH：实测不匹配的 DML 运行库会直接 AV
  （`0xc0000005`），不隔离会穿透到 C API。异常/SEH/会话创建失败三种情况都会重建 options 再走 CPU。
- `YoloGetModelInfo` 新增 `device`（-1=CPU，>=0=实际生效适配器）与 `dml`（0/1），
  暴露**实际生效值**而不是请求值——请求 GPU 但回退时必须是 -1。

**验证诚实说明**：本机环境 DirectML 无法初始化（`GetExecutionProviderApi` 在不带 DML 的 ORT 上报
"provider not supported"；换 DML 版 ORT 后 append 触发 AV；官方 `onnxruntime-directml==1.19.2`
Python 轮子同样初始化 DmlExecutionProvider 失败）。因此**GPU 路径未在真实可用 DML 的设备上验证**，
已验证的是：无 DML 时自动回退 CPU 且引擎继续可用（`YoloDeviceTest`）。
部署 DML 版 `onnxruntime.dll` + `DirectML.dll` 后可直接用 `--device=0`，无需改代码。

#### 3. 测试与产物

- `tests/yolo_task_test.cpp` 新增 `YoloPoseTest` / `YoloObbTest` / `YoloDeviceTest`；
  本轮实测 5 PASS（Pose/Obb/Device/TaskDetect 各条），4 FAIL 全部是环境项
  `CreateConsoleLikeBmp` 返回 false（Classify/Segment 文件用例，与本轮代码无关）。
- `scripts/gen_api_reference.py`：YOLO 新接口显式归入 yolo 分组（原会落进 OCR），
  补参数注解；重生成 `docs/api_reference.html` / `api_llm.md`（YOLO 分组 14 个函数）。
- 临时用于验证 DML 的运行库已还原为 CPU 版，`DirectML.dll` 不随仓库分发。

### 2026-11-22 第五十二批（feat：汇编补全 —— AsmCall 落地，Assemble/Disassemble 阻塞如实上报）

五模块实施 D 批（提交 `4ea0895`）。方案见 `docs/2026-11/五模块实施规划_20261122.md` §5。

| # | 接口 | 状态 |
|---|---|---|
| 1 | `AsmCall(hwnd, code_hex, timeout, retjson)` | ✅ 在目标进程执行机器码并取返回值；`hwnd=0` = 当前进程。纯 BlackBone + Win32，**无新依赖**；执行完立即释放可执行内存；上限 64KB；超时默认 5s |
| 2 | `Assemble(code, arch)` | ❌ **阻塞**：需要 keystone |
| 3 | `Disassemble(bytes_hex, addr, count)` | ❌ **阻塞**：需要 capstone |

**阻塞原因（如实记录）**：两者在 vcpkg 都有 port，但本机装不上 —— vcpkg 引导自身工具链时
用 `CreateFileW` 重定向 stdin 解压 7z，在沙箱里返回 `Access is denied`
（`calling CreateFileW stdin failed with 5`）。手工把 7z 解包到 `downloads/tools/` 也无效。

**没有偷偷降级成"写个假汇编器"**：那会产出错码且极难排查，比没有更糟。
两个接口存在且**显式失败**（返回 0 + JSON 带 `error` 说明原因），API 面
（C++ / C API / COM）已预留，后续接上不用改签名。
恢复方式：在有网络无沙箱的机器上 `vcpkg install keystone:x64-windows-static capstone:x64-windows-static`，
然后按 `libop/op/OpAsm.cpp` 底部 TODO 接上。

测试：`tests/asm_batch_test.cpp` 5 条，全部走 `hwnd=0` 当前进程路径（5/5 PASS）。
未测目标进程路径（需第三方进程 + 管理员权限，属环境依赖项）。

### 2026-11-22 第五十一批（feat：DrawGui 补齐 —— Circle/Image + 绑定窗口内绘制）

五模块实施 B 批（提交 `79c4780`）。方案见 `docs/2026-11/五模块实施规划_20261122.md` §3。

| # | 接口 | 说明 |
|---|---|---|
| 1 | `DrawCircle(x, y, r, color, width)` | 屏幕层圆形（`DrawCmdType` 从 Rect/Line/Text 扩出 Circle） |
| 2 | `DrawImage(x, y, file, alpha)` | 屏幕层叠加图片，带 alpha |
| 3~7 | `DrawRectEx` / `DrawCircleEx` / `DrawTextEx` / `DrawClearBind` / `DrawGetCount` | 绑定层：坐标 = **绑定窗口客户区**（与找色/鼠标同口径）；画在独立透明窗口，**不写目标 DX 后台缓冲 → 不进 DX 截图**；窗口移动/缩放跟随（250ms 轮询 + 每次绘制校正）；**未绑定时显式返回 0 并记日志** |

**修正既有认知**：`DrawRect`/`DrawLine`/`DrawText`/`DrawClear`/`DrawSetVisible` 最小组**早已存在**
（2026-10-15 P2 落地），本批是补齐缺口 + 加绑定层。

**已知限制（代码与头文件均已注明）**：`DrawRectEx` 的 `mode=0`（填充）**按描边绘制**并在日志说明，
不假装支持填充；只支持描边，绑定层无独立 `DrawSetColor`（默认白色）。

层覆盖：C++ / C API（7 个裸名导出）/ COM（DISPID 484~490）。
坑：`libop/com/OpAutomation.h` 是**手写**声明，改 `op.idl` 必须同步，否则 `error C2509`（已在头文件加注释）。
测试：`tests/draw_batch_test.cpp` 5 条。**不测像素级视觉正确性**（分层窗口不在本进程截图链里，判据不稳），
可视化验收走人工目视。

### 2026-11-22 第五十批（feat：YOLO 任务维度 —— Classify / Segment + 模型元信息）

五模块实施 C 批（提交 `fc7f915`）。方案见 `docs/2026-11/五模块实施规划_20261122.md` §4。

引擎抽象从「只有 detect」升为 `Task`（`Detect` / `Segment` / `Classify`）；任务判定顺序：
先读 ONNX metadata 的 `task` 字段 → 读不到再按输出形状推断。

新增 5 个符号：`YoloClassify` / `YoloClassifyFromFile` / `YoloSegment` / `YoloSegmentFromFile` /
`YoloGetModelInfo`。**核心契约**：任务不符返回 **-1**，无结果返回 **0** —— 两者混用会掩盖"模型选错了"。

**Segment 要点**：双输出（检测头 + proto）按**维数**自动分派，不依赖输出顺序；掩码在 proto 网格上算
`coeff·proto > 0` → 8 邻域轮廓跟踪 → 抽稀 → 映射回原图坐标；输出 `polygon`（原图坐标）与 `mask_area`。

**本轮实测修的两个真实缺陷**：
1. **anchor 轴判定**：单 anchor 时 `min/max` 会把属性维当 anchor 维（实测 `nc=-5`）。改为先按
   "输入尺寸算出的 anchor 数"对轴，再按"属性维 >= 4+nm"兜底，都对不上才用 min/max。
2. **`SetYoloEngine` 加载失败后仍在跑旧模型**：`init` 返回失败但旧 Session 还挂着，对脚本是
   "换模型失败却继续用旧模型出结果"的静默危险行为。现在 init 失败即重建引擎（置回未加载态）。

**不做**（明确记录）：`Pose`（关键点需额外骨架规格）/ `Obb`（旋转框）/ 多模型热切换（整套生命周期设计）/ TensorRT·NCNN 后端。

测试：`tests/yolo_task_test.cpp` 6 条，2 处反向验证变红。测试资产由
`scripts/gen_yolo_task_test_models.py` 生成（须用托管 venv 的 python）。
**顺序坑**：YOLO 引擎是进程级单例，`ModelInfoReportsNoneBeforeLoad` 单跑绿/全跑红 ——
用例自己先 `SetYoloEngine("不存在.onnx")` 制造未加载态（这条同时也暴露了上面第 2 个缺陷）。

### 2026-11-22 第四十九批（feat：同实例并发可观测 —— OpConcurrencyInfo + 6 条多实例用例）

五模块实施 A 批（提交 `2fd2206`）。方案见 `docs/2026-11/五模块实施规划_20261122.md` §2。

`OpContext` 新增原子计数：`in_flight` / `peak_in_flight` / `reentrant_hits` / `calls_total`；
C API 门面 `CallScope` 统一计入；首次撞并发打一条日志（每句柄仅一次）。
新增 `OpConcurrencyInfo`（C++ / C API 裸名导出），返回
`{"id":1,"in_flight":0,"peak":3,"reentrant":12,"calls_total":880,"image_count":4,"bound":0,"thread_safe":false}`。

**关键决策：不改变"单实例非线程安全"的既有约定**（`libop.h` 顶部明文）。本批只把"静默污染"
变成"可观测事件"。串行化会把用户的错误用法伪装成能跑，更难排查。

测试：`tests/concurrency_batch_test.cpp` 6 条；2 处反向验证（去掉 reentrant 计数 / 去掉 peak 更新）均如愿变红。

**踩坑（已修）**：`OpContext.h` 引入 `<atomic>` 后若放在项目头之后，会让 MSVC 的
`<chrono>/<filesystem>/<__msvc_tzdb.hpp>` 解析崩（`error C2061 true_type`、`C3861 is_same_v`）。
**修法：标准库必须成组前置**（`atomic/chrono/filesystem/map/mutex/string/thread/vector` 全部放最前）。
同一坑在 `op_c_api.cpp` 也复现过一次（`OpContext.h` 必须放在 `include/libop.h` 之前）。

### 2026-11-22 第五十三批（feat：时间轴层 —— 录制/回放/监听/主从同步，五模块实施 E 收官）

承接第四十九~五十二批（五模块 A/C/B/D）。本批是五模块实施的**最后一批**：
把"录下来、放回去、边放边看、一控多"四件事做成一层可组合的能力。
方案与逐项设计：`docs/2026-11/五模块实施规划_20261122.md` §6；
收官总结与全部踩坑：`docs/2026-11/五模块实施总结报告_20261122.md`。

#### 1. 关键设计：录制钩子挂在**输入原语后端出口**，不是 op 层

规划原文写的是"找出各输入方法的共同落点，统一走一个 input_event_bus"。读代码后
**修正了这处落点**：`op::Op` 的方法只是转发（`LeftClick` 一行调 `_mouse->LeftClick()`），
真正的共同落点是三个后端（`WinMouse` / `DxMouse` / `WinKeyboard` / `DxKeyboard`）的**原语**。

理由（这条决定了录制质量）：

| 若钩在 op 层 | 若钩在原语导出 |
|---|---|
| 一次 `LeftClick` 只看到 1 条事件 | 看到 `down` + `up` 两条 |
| 回放时无法复原"按了几下/按住多久" | 可逐条重放，时序完整 |
| 双击只录成 1 条 | 录成 4 条（恰好是真实按下序列） |

所以 `LeftClick`/`DoubleClick`/`KeyPress` 这些**合成方法一律不钩**（内部会走到原语）。

#### 2. 单例必须跨 DLL 唯一（本批最贵的坑，值得单独记）

总线最初写成普通的函数内静态变量。单跑没问题，但**测试进程同时载入
`op_com.dll` + `op_c_api_x64.dll`，而 `op_test.exe` 又直接编进了 `WinMouse.cpp` /
`InputEventBus.cpp`** —— 进程里出现三份 `instance()`：录制钩子在 exe 那份上，
`OpInputPlayback` 走 op_c_api.dll 那份，于是**STOP 永远看不见**（2s 的间隔照走完）。
发布环境里是同一个错：COM 入口与 C API 入口各录各的。

修法：单例的**状态**放进进程级命名共享内存（`CreateFileMapping` 名字带 PID +
`MapViewOfFile` + `InterlockedCompareExchangePointer`），各模块的 `InputEventBus`
对象只持有指向该块的指针。判据用例 `InputTimelineBusTest.BusIsSingleInstanceAcrossModules`
直接比较两边 `identity()` 指针；退回静态变量该用例必红（已实测）。

#### 3. 新增 8 个接口（C++ / C API 裸名导出 / COM DISPID 491~497）

| 组 | 接口 | 说明 |
|---|---|---|
| 采集开关 | `InputSyncEnable(0/1)` | 关闭时会把正在进行的录制收尾（否则文件句柄泄漏、下次 START 被拒） |
| 监听 | `SetInputMonitor(callback, user)` | 回调在**调用方线程**同步触发，与 OLA `InputMonitorCallback` 同构；`op_input_event_view` 布局在 `libop.h` 与 `op_c_api.h` 两处逐字段一致 |
| 录制 | `InputRecord(0/1, path)` + `InputRecordGetPath` | 落盘 JSONL `{t,type,vk,x,y,wheel,flags}`；STOP 的 `ret` = **实际写入条数**（0 = 确实没输入）。重复 START 返回 0 且**不截断**前一段 |
| 回放 | `InputPlayback(0/1/2/3, path, speed, loop)` | LOAD/START/STOP/FREE；时间轴按 `t/speed` 等比缩放，用"相对起点的绝对时刻"推进（长录音不累积漂移）；LOAD 返回 JSON 带 `bound:0/1` |
| 主从 | `InputSyncLink(master, slave, 0/1)` + `InputSyncStatus` | 异步投递（后台线程），队列满 256 条**丢事件不阻塞**主实例；`master==slave` 被拒 |

#### 4. 两条刻意的"不静默"

- **主从不阻塞**：输入是边沿事件，迟到即错位（按 200ms 前的坐标去点，点的是别处）。
  所以队列满时丢并计数（`async_dropped`），而不是把主实例拖慢。
- **未绑定窗口时 LOAD 返回 `bound:0`**：坐标会按**屏幕**语义回放，与录制时的客户区语义不同。
  这个差异不兜底、不假装，直接报给调用方并记日志。

#### 5. 测试：14 条用例 + 6 条反向验证（全部实测变红）

`tests/input_timeline_batch_test.cpp`（13 条）+ `tests/input_timeline_bus_test.cpp`（1 条）。
全部走 **C API 导出层** + 自建测试窗口的 `windows` 绑定模式（不产生全局鼠标移动）。

反向验证（改坏一处 → 对应断言必须变红，逐条实测）：

| # | 改坏什么 | 变红的断言 |
|---|---|---|
| 1 | `send_windows_button` 不再映射 flags | `必须有 LEFT_UP(4)` |
| 2 | 单例退回普通静态变量 | `两个模块拿到的总线必须是同一个实例` |
| 3 | `playback_stop()` 改成置 false | `STOP 应打断 2s 的等待` |
| 4 | 去掉监听回调的 `RecordBypass` 护栏 | `护栏生效时回调里的输入不应再触发回调` |
| 5 | 回放忽略 `speed` | `speed=10 时 120ms 的录音应在 100ms 内放完` |
| 6 | 允许 `master == slave` | `master == slave 必须被拒绝` |

> **反向验证 4 一开始是假绿**：初版断言是"回调里调一次 MoveTo，期望重入 1 次"，
> 去掉护栏后**仍然通过**（递归深度只有 1 层，护栏在不在都一样）。已重写成
> "回调每次都重新装弹 + 统计嵌套深度"，去掉护栏会打到 200 次预算 → 必红。
> 这是本仓库"宁可如实记录没证明，也不要凑绿"约定的又一次实践。

#### 6. 一个测试方法学教训（不是实现 bug）

`PlaybackStopInterruptsLongWait` 红了很久，最后查明**是用例自己把消息泵堵住了**：
`IN_WINDOWS` 模式的 `MoveTo` 走 `SendMessageTimeout(SMTO_BLOCK, 2000ms)`，而被调窗口的
WndProc 在**用例自己的线程**上跑。用例在主线程 `sleep`/`wait_for` 等回放线程时没有抽消息，
SendMessage 就一直等到超时 —— 表现成"STOP 无效"。
修法：等待一律走 `pump_wait()`（边等边 `PeekMessage`/`DispatchMessage`）。
**教训：涉及 `SendMessage` 的用例，等待必须泵消息，否则你测的是自己的死锁。**

#### 7. 验证与回归

- 导出：`op_c_api_x64.dll` 共 **378** 个 `Op*` 裸名导出（本批 +8），`dumpbin` 中 **0 个修饰名**。
- 构建：`op_c_api_x64` / `op_x64` / `op_test` 全绿。
- 全量回归：**618 项 / 586 PASS / 10 FAILED**，失败项全部是交接文档列明的
  DX/GL 环境项（`MouseKeyTest.BindWindowDxSuffix*`、`WindowStateTest.DxBindToSameIntegrity*`、
  `HookCaptureTest.*`），**0 回归**。新增 14 条用例全绿。

#### 8. 未做（如实记录，不假装完成）

- **DX 绑定模式下的回放**：回放走 `WinMouse`/`WinKeyboard` 的 WIN 语义。DX 模式的移动
  需要目标进程内载入器就位，跨绑定模式的回放一致性未验证。
- **回放的目标窗口效果**：只验证事件计数/时序/停止/释放，**不验证**目标窗口真的收到了
  像素级或消息级的正确输入（那是人工验收项）。
- **主从的 slave 侧效果**：只验证链路建立/撤销/自我链接被拒/异步不阻塞，不验证 slave
  窗口真的收到了消息。
- **监听回调的跨线程投递**：回调就在产生事件的线程上同步触发（与 OLA 同构），
  没有做"投递到指定线程"的选项。

### 2026-11-22 第四十八批（docs：文档审计与遗留项收口）

对 2026-11-19 以来 34 个提交做文档覆盖审计：32 个已有文档，3 处缺口本次收口。
详见 `docs/2026-11/文档审计与遗留项收口_20261122.md`。

| # | 改动 | 说明 |
|---|---|---|
| 1 | **导出数量口径统一** | 三篇文档统一：DLL 实际导出 354 个 `Op*`；源码定义 355（多出的 1 个是未导出别名 `OpUnbindWindow`）；覆盖探针 353/353（头文件剔除 `OpCreate`） |
| 2 | **sync_op_dll.py 步骤 6** | C API DLL 运行集增量同步 op 仓库 `bin/x64` + Python 绑定包 `bindings/python/op/bin/x64`（此前全靠手动，曾发生漂移） |
| 3 | **api.py 注释修正** | `find_str_mem` 目标格式实为 JSON 数组（非 `{"strs":...}`）；三个 `*_ex_from_mem` 返回大漠坐标串（非 JSON） |

配套：OPTool 仓库 `sync_op_dll.py` 同批提交。无行为变更，仅文档/注释/同步脚本。

### 2026-11-22 第四十七批（feat：键鼠拟人化增强 + 轨迹单测补齐）

动机与逐项设计：`docs/2026-11/键鼠拟人化增强_20261122.md`（二次验证审查产物）。

| # | 改动 | 说明 |
|---|---|---|
| 1 | **DragPath 贝塞尔化** | 段内从线性插值改走 `build_mouse_path`（贝塞尔 + 速度曲线族）；多段拖拽时长按段均摊。直线拖拽是行为检测最好抓的特征 |
| 2 | **速度曲线族** | 每次移动从 3 种缓动随机选（smoothstep / quintic smootherstep / 正弦 in-out），不再全网共用一条曲线 |
| 3 | **同号相关弯曲** | 贝塞尔两控制点同方向弯曲（同符号 × 0.5~1.0 幅值），贴合真人"单次移动朝一侧弧线"，并给测试一个"必弯"下界 |
| 4 | **末端过冲** | 距离 ≥40px 时 35% 概率落点偏出 2~5px 后收回（15~40ms）。**jitter=0 或线性模式不触发**（`MouseTrajectoryJitterBendsPath` 以 jitter=0 笔直为不变量） |
| 5 | **MoveToEx 正态偏置** | 新增 `rand_normal()`（Box-Muller，截断 ±3σ），落点 σ=span/3 偏向目标中心，替代均匀分布 |
| 6 | **双击间隔独立** | 三套双击路径改用专属 80~150ms 随机间隔，不再复用 30ms 级单击延时 |
| 7 | **键盘按住时长** | `KEYPAD_NORMAL_DELAY` 30→60、`KEYPAD_NORMAL2_DELAY` 30→60、`KEYPAD_WINDOWS_DELAY` 10→40（可被 `SetKeypadDelay` 覆盖） |

测试：新增 `tests/mouse_trajectory_test.cpp`（6 用例：终点命中/曲线偏离/线性贴线/拖拽时序/拖拽非直线/落点中心偏置统计）。
验证：全量回归 579 项 / 575 PASS（3 FAILED 为已知 WGC 抓屏环境项，1 SKIP 为 FurMark 环境项）。

### 2026-11-21 第四十六批（feat：内存直操作二期，14 个 *FromMem 识别入口）

承接第四十五批。按用户要求实现内存直操作二期——让所有识别入口都能直接吃 `img:` 句柄。
方案：`docs/2026-11/内存直操作二期_全家桶_方案_20261121.md`

#### 1. 核心机制：复用屏幕版，零逻辑复制

新增 `with_mem_region`（`OpCaptureHelpers.h`），与 `with_captured_region` **签名完全一致**：

```
with_captured_region(ctx, x1..y2, fn):  截屏 -> _src,  set_offset(x1, y1)
with_mem_region(ctx, handle, x1..y2, fn): 从句柄裁区域 -> _src, set_offset(0,0), 回传区域原点
```

因此内存版门面 = 屏幕版门面**换一个上下文函数**：

```cpp
// 屏幕版
with_captured_region(ctx, x1,y1,x2,y2, [&]{ image_proc.FindPicEx(...); });
// 内存版（唯一差别）
with_mem_region(ctx, handle, x1,y1,x2,y2, [&]{ image_proc.FindPicEx(...); });
```

**"行为与屏幕版严格一致"是结构保证，不靠测试去发现不一致。**

#### 2. 新增 14 个接口（COM DISPID 464~477）

| 类别 | 接口 |
|---|---|
| 识字 | `OcrFromMemEx2` / `OcrAutoColorFromMemEx2` |
| 找图 | `FindPicFromMem` / `FindPicExFromMem` |
| 找色/取色/比色/计数 | `FindColorFromMem` / `FindColorExFromMem` / `GetColorFromMem` / `CmpColorFromMem` / `GetColorNumFromMem` |
| 多色/色块 | `FindMultiColorFromMem` / `FindMultiColorExFromMem` / `FindColorBlockExFromMem` |
| YOLO | `YoloDetectFromMem` / `YoloDetectFromMemEx2` |

#### 3. 坐标语义（与屏幕版的关键差异，已写进文档）

| 项 | 屏幕版 | 内存版 |
|---|---|---|
| 入参 x1..y2 | 客户区坐标 | **图像内坐标**（相对句柄左上角） |
| 区域 (0,0,0,0) | 无效（无可截区域） | **整张图** |
| 出参坐标 | 客户区（`_x1 + _dx`） | **图像内绝对坐标**（区域原点已加回） |

#### 4. 顺带完成的重构

YOLO 的检测核心（过滤/截断/JSON 构建）原本在 `OpYolo.cpp` 匿名命名空间里，跨 TU 不可见。
抽出到 `libop/op/YoloDetectCore.h`，屏幕版与内存版**共用一份实现**。

#### 5. 验证

| 项 | 结果 |
|---|---|
| `MemImageTest.*` | **11/11 PASS** |
| 导出名检查 | **14/14 裸名**（`dumpbin /exports` 确认，无 C++ 修饰名） |
| 反向验证 | 见下方说明 |

**反向验证过程发现了一个真实的测试盲区**（如实记录）：

第一轮 4 个场景只有 1 个变红。排查发现根因不是代码问题，而是**测试设计缺陷**：
每个用例都新建 `CApiHandle`（新 Op 实例），而 `ImageSearchAlgorithms::_x1/_y1`
在新实例里恰好是 0，于是"with_mem_region 忘记 `set_offset(0,0)`"这个 bug
**测不出来**——删掉那行代码全部用例仍然绿。

补了两个针对性用例：
- `RepeatedCallsDoNotAccumulateOffset`：同一实例内连续查不同子区域，
  验证坐标不累积偏移（这是真实使用场景：脚本对同一句柄反复调用）
- `DegenerateRegionIsRejected`：宽/高为 0 的区域必须不执行识别

之后重新指向这些用例，反向验证才具备判别力。

#### 6. 未做

- `OpOcrFromMem`（无逐字数据的旧形态）：`OcrFromMemEx2` 已覆盖且信息更全
- 找块的 `ExS` 变体：只做信息最全的 `Ex`
- **未发布、未同步发布件、未构建 x86**（沿用用户要求）

### 2026-11-21 第四十五批（feat：音频音量模块，WASAPI 会话级 + 系统级）

承接第四十四批。按用户要求实现音量模块。
方案与实测记录：`docs/2026-11/音量模块_方案_20261121.md`

#### 1. 缺口实证：模块完全不存在

```
仓库内 *audio*/*volume*/*sound* 相关文件：0
libop.h / op_c_api.h / op.idl 里 Volume|Audio|Sound|Peak|Mute 命中：0
```

本期是**从零实现**（不是优化）。

#### 2. 技术路线（沿用规划 §8.1 定稿）

```
MMDeviceEnumerator
  -> GetDefaultAudioEndpoint(eRender, eConsole)
  -> IAudioSessionManager2 -> 按 PID 匹配 IAudioSessionControl2
       -> ISimpleAudioVolume       （滑块音量 / 静音，可写）
       -> IAudioMeterInformation   （GetPeakValue 实时响度，只读）
  -> IAudioEndpointVolume           （系统主音量 / 系统静音，可写）
```

**为什么是会话级**：需求是"**某个游戏**有没有声音"。全局音量分不清是哪个进程。

#### 3. 新增接口（三层 8 个符号，COM DISPID 456~463）

| 接口 | 作用 |
|---|---|
| `OpAudioQueryWindow(hwnd)` | 按窗口：取其 PID 再查会话 |
| `OpAudioQueryPid(pid)` | 按 PID 直接查 |
| `OpAudioGetPidFromHwnd(hwnd)` | 纯取 PID（不碰 COM） |
| `OpAudioSetSessionVolume(pid, v)` / `OpAudioSetSessionMute(pid, m)` | 会话音量/静音 |
| `OpAudioGetSystemVolume()` / `OpAudioSetSystemVolume(v)` / `OpAudioSetSystemMute(m)` | **系统主音量（规划外增项）** |

> 返回 JSON 而非规划原设想的 POD 结构体：op 全系列已统一 JSON，COM 层传结构体需额外封送。

#### 4. 三个关键设计决策

- **每次调用重新枚举，不缓存任何 COM 指针**：游戏重启 PID 变化，缓存会话指针会指向
  已失效对象（规划里 Python 版踩过的真机坑之一）。枚举成本 <2ms。
- **COM 初始化 RAII 且只释放自己成功那次**：接受 `RPC_E_CHANGED_MODE`。
  op 是插件，宿主可能已在 STA 里初始化过 COM，此时 `CoUninitialize` 会破坏宿主状态。
- **DLL 无状态**：峰值保持/衰减/阈值判定留给调用方（规划明确要求）。

#### 5. 真机验证（本机有音频设备，全部闭环）

用子进程播放 440Hz 循环音频创建真实会话：

```json
{"ok":1,"code":0,"found":true,"pid":33596,"muted":false,"playing":true,
 "volume":1,"peak":0.194206073880196,"error":""}
```
`SetSessionVolume(0.42)` → 读回 `0.420`（写入读回一致）。

> **这组数据同时印证了本模块最重要的语义**：`volume=1`（滑块满格）而 `peak=0.194`
> —— **滑块值与出声大小确实无关**，判断"现在有没有声音"必须看 `peak`。
> 这正是规划 §8.3 定的验收标准"滑块值不随出声变化"。

其他路径：系统音量 ok、自身进程无会话时 `found=false/ok=1`、
PID=0 时 `code=-4`、不存在 PID 时 `found=false`、HWND=0 时 `code=-4` —— 全部符合预期。

#### 6. 验证

| 项 | 结果 |
|---|---|
| `AudioTest.*` | **11/11 PASS**（含真机读写闭环 + STA 场景） |
| 全量 `op_test.exe` | **520 PASS / 5 FAILED（既有环境项）** |
| 反向验证 | **4/4 全部如愿变红** |

反向验证（`scripts/probes/reverse_verify_audio.ps1`）：
`found` 恒真 → RED ✓；非法 PID 不校验 → RED ✓；`volume`/`peak` 写颠倒 → RED ✓；
`ComGuard` 把 `RPC_E_CHANGED_MODE` 算作自己初始化 → RED ✓（落在新增 STA 用例上）。

> **RV-A4 值得单独说**：COM 初始化语义在 MTA 主线程测不出来（`owned=true` 时
> 有无条件释放表现相同）。为此新增 `StaHostKeepsComUsableAfterCalls`：
> 先让线程以 STA 初始化（模拟宿主），连续调接口，最后自己 `CoCreateInstance`
> 确认 COM 仍可用。**这个用例把 RV-A4 从"抓不到"变成"能抓到"。**

#### 7. 自己制造并修掉的一个测试缺陷（如实记录）

`StaHostKeepsComUsableAfterCalls` 第一版在开头无条件 `CoUninitialize()` 想"确保干净"，
结果扣掉了后续用例依赖的 COM 计数 —— `RealSessionReadWriteRoundTrip` 变得偶发失败
（单独跑则通过）。**这是测试自身制造的污染，不是产品缺陷。**
改为用探针判断当前线程 COM 状态、只在真正拥有时才释放，之后 11/11 稳定全绿。

#### 8. 未做

峰值保持/衰减（按规划留调用方）、音频采集/环回（`IAudioClient` 属独立能力）、
麦克风（eCapture）侧。
- **未发布、未同步发布件、未构建 x86**（沿用用户要求）

### 2026-11-21 第四十四批（feat：YOLO 结果过滤/截断 + 坐标口径修正 + JSON 改 DOM）

承接第四十三批。按用户要求进入 YOLO 模块优化。
方案与实测记录：`docs/2026-11/YOLO模块优化_缺口与方案_20261121.md`

#### 1. 缺口盘点

引擎侧质量已很好（**类别感知 NMS**、v8/v11 anchor-free 解析、ultralytics metadata
labels 自动加载、异常保护全覆盖），**缺口全在 API 层**：

| # | 缺口 | 后果 |
|---|---|---|
| Y1 | 无类别过滤 | 80 类模型想只取"人"要调用方自己遍历 JSON |
| Y2 | 无最大结果数 | 密集场景可能返回上百条 |
| Y4 | **坐标缺客户区补偿** | 只加了截图偏移，窗口模式下与 OCR/找图**坐标错位** |
| Y5 | **JSON 手拼字符串** | 与 P0/P1 已统一的 `op::json` DOM 不一致，改结构易漏转义 |

#### 2. 新增接口（三层，COM DISPID 454/455）

| 接口 | 作用 |
|---|---|
| `OpYoloDetectEx2(x1..y2, conf, iou, json_options)` | 屏幕版，带过滤/截断 |
| `OpYoloDetectFromFileEx2(file, conf, iou, json_options)` | **文件版，本轮新增** |

`json_options` = `{"class_ids":[0,2],"labels":["person"],"max_results":20}`：
- `class_ids` 与 `labels` 取**并集**（满足任一即保留）——取交集会让"以为能命中"变空结果
- `max_results` 按 confidence **降序**截断（要"最可信的 N 个"，不是"原序前 N 个"）
- 非法 options（坏 JSON/未知字段/类型错）返回 nullptr / -1，与"没检测到"区分

Ex2 的 JSON 比旧接口多：`total`（过滤前）/ `returned`（过滤后）/ `index` / `cx` / `cy` / `w` / `h`。

> **为什么加文件版 Ex2**：屏幕版依赖"绑定窗口后截图"，测试机没有可绑定窗口，
> 过滤逻辑无法闭环验证。文件版让过滤/截断/JSON 契约**能用真实模型验证**。

#### 3. 两处修正

**① 坐标口径**：`it.left_top.x += x1` → `+= x1 + _dx`
原实现只有截图偏移，绑定窗口时坐标会与 OCR/找图整体错位 `(_dx,_dy)`。
> **这是行为变更**：非绑定窗口 `_dx/_dy` 为 0 不受影响；绑定窗口下 `OpYoloDetect` 的
> 坐标会平移 —— 这是**修正**，CHANGELOG 明确标注。

**② JSON 改 `op::json` DOM**：原实现逐段拼字符串（`retjson += L"{\"class_id\":"`），
结构改动易漏转义；改用 DOM 后由 `Stringify` 统一负责。
旧接口的**字段集合不变**（不加 Ex2 专属字段），有用例断言守门。

#### 4. 验证

| 项 | 结果 |
|---|---|
| `Yolo*` 全组 | **17 PASS / 1 SKIPPED** |
| 全量 `op_test.exe` | **509 PASS / 5 FAILED（既有环境项）** |
| 反向验证 | **3/3 全部如愿变红** |

**真实模型闭环验证**（`tests/testdata/yolo_meta_test.onnx`）：

| 用例 | 内容 | 结果 |
|---|---|---|
| `ClassIdsFilterKeepsOnlyMatching` | `[1]` 保留 / `[9999]` 全滤掉 / `total` 恒为全量 | PASS |
| `LabelsFilterAndUnionSemantics` | label 匹配 + **并集**两个方向 | PASS |
| `MaxResultsTruncatesAndReportsTotal` | **SKIPPED** | 见 §5 |

反向验证（`scripts/probes/reverse_verify_yolo.ps1`）：
`keep_detection` 恒真 → RED ✓；`total` 报成过滤后条数 → RED ✓；并集改交集 → RED ✓。

#### 5. 诚实记录：一个**没能闭环**的验证点

`yolo_meta_test.onnx` 是脚本生成的极简模型，**NMS 后恒定只输出 1 条**。
实测 320×240 / 1280×960 / 1280×1280 四块拼贴、conf 低到 `0.0001`，始终 `total=1`。
因此 **`max_results` 的"截断到小于总数"无法用真实数据验证**。
该用例已改为：`total>1` 时断言真实截断（换台有多条结果的机器会自动生效，不假绿），
`total==1` 时 `GTEST_SKIP` 并写明原因。

#### 6. 过程中发现一个真实导出缺陷（重要，已写进 CLAUDE.md）

`OpYoloDetectFromFileEx2` 起初被追加在 `op_c_api.h` 的 **`extern "C"` 块之外**，
x64 下变成 **C++ 修饰名导出**：

```
?OpYoloDetectFromFileEx2@@YAPEB_WPEAUop_c_context@@PEB_WNN1PEAH@Z
```

后果：**C++ 测试照常链接下来全绿，但 Python/易语言按裸名 `GetProcAddress` 调不到** ——
测试全绿而功能不可用。x86 靠 `.def` 生成裸名，**只坑 x64**。

已修正（声明移进 `extern "C"` 块、实现补包裹），`dumpbin /exports` 确认现在是裸名。

#### 7. 未做

D1 DirectML / D3 多模型热切换 / D4 训练链闭环 —— 属**新增能力**或基建级变更，需单独排期。
- **未发布、未同步发布件、未构建 x86**（沿用用户要求）

### 2026-11-21 第四十三批（feat：图像句柄注册表，内存直操作一期地基）

承接第四十二批。按用户要求进入内存模块优化。
方案与实测记录：`docs/2026-11/内存模块优化_图像句柄注册表_方案_20261121.md`

#### 1. 缺口实证：图像句柄注册表完全不存在

检索 `include/op_c_api.h` + `include/libop.h` + `libop/com/op.idl`：
`OpLoadImageFromMem` / `OpLoadImage` / `OpFreeImage` / `OpGetImageData` /
`OpCropImage` / `FromMem` / `FromPtr` / `ImageHandle` **全部 0 命中**。

后果：所有识别入口（OCR / 找图 / 找色 / YOLO）要么吃"屏幕区域"，要么吃"文件路径"，
调用方**无法把自己手上已有的像素直接喂进来**。从游戏内存或其他采集工具拿到像素后，
必须先落盘成 bmp 再让 op 读盘（该链路实测 50~200ms，内存注册 <5ms）。

> 内存读写侧（`OpReadData`/`OpFindData` 全家桶）本身质量已很好，不需要动：
> `FindData` 有分块读（16MB）、跨块防漏检（多读 m-1 字节）、锚点优化、
> 地址回绕保护、按需分配缓冲。本期**只补图像句柄这一块地基**。

#### 2. 新增接口（三层 9 个符号，COM DISPID 445~453）

| 接口 | 作用 |
|---|---|
| `OpLoadImageMem(data, w, h, stride, fmt)` | 从原始像素注册（fmt: bgra/bgr/gray） |
| `OpLoadImageBmp(data, size)` | 从 BMP 字节流注册 |
| `OpFreeImage(handle)` / `OpFreeAllImages()` | 释放单个 / 全部 |
| `OpGetImageSize(handle)` | 宽高 + 通道数 |
| `OpGetImageData(handle, fmt, buf, cap)` | 读回像素（raw / bmp） |
| `OpCropImage(handle, x, y, w, h)` | 裁剪为新句柄 |
| `OpFindStrMem(handle, json_targets, sim)` | **首个消费者**：在句柄图像上跑 P1 FindStrBatch |
| `OpGetImageCount()` | 诊断用 |

句柄形态 `img:<n>`，与既有 `pic:<路径>` 风格一致 → C/COM/Python 各层都是普通字符串。

#### 3. 关键设计决策

- **上限满时拒绝新增，不淘汰既有句柄**。与 `g_pic_cache`（满了整体清空）有意不同：
  图像句柄是调用方**显式创建**的，静默清空会让对方手里的句柄突然失效，是更糟的失败模式。
- **注册后像素不可变**。句柄可被多线程并发读；允许就地写会引入数据竞争。
  要变体就新建句柄（`CropImage` 即如此）。
- **shared_ptr 快照**：读的同时别的线程 Free 也不会悬垂（沿用 `g_pic_cache` 的策略）。
- **未知格式/非法 stride 显式失败**，不猜。
- **GetImageData 容量不足返回 0 且不写任何字节**（截断的 BMP 是坏数据，静默截断更危险）。

#### 4. 验证

| 项 | 结果 |
|---|---|
| 新增 `ImageRegistryTest.*` + `ImageRegistryFindStr.*` | **11/11 PASS** |
| OCR/FindStr 全组（31） + OpenCV 全组（35） | **66/66 PASS** |
| 全量 `op_test.exe` | **502 PASS / 5 FAILED（均为既有环境项）** |
| 反向验证 | **4/4 全部如愿变红** |

反向验证（`scripts/probes/reverse_verify_image_registry.ps1`）：

| 场景 | 改错内容 | 结果 |
|---|---|---|
| RV-M1 | `copy_to_bgra` 忽略 stride | RED ✓ |
| RV-M2 | `crop_image` 源偏移漏掉 `x0` | RED ✓ |
| RV-M3 | 注册表满时静默清空重存 | RED ✓ |
| RV-M4 | `find_str_mem` 不校验句柄 | RED ✓ |

5 个全量失败：`MouseKeyTest.BindWindowDx...`、`WindowStateTest.DxBindToSameIntegrity...`、
`HookCaptureTest.BindLoadsMissingGraphics...`、`WgcTest.NormalDxgiMaximize...`、
`WgcTest.RepeatedBindUnbind...`（后者单独跑 PASS，既有 flaky）。
其中 `WgcTest.NormalDxgiMaximize...` 已用 `git stash` 在干净基线复现为 FAIL，与本轮无关。

#### 5. 过程中踩的两个坑（已写进方案文档 §8.4）

**① C API 字符串返回值是复用缓冲区，下一次调用就失效**
`OpLoadImageMem` 返回的 `const wchar_t*` 指向 `handle->string_result`，
任何后续 C API 调用都会清空重写它。测试里若先拿句柄再调别的接口，
句柄指针就变成空串，表现极像"句柄传递丢了"。**正确做法：立刻复制成 `std::wstring`。**

**② 行号编辑脚本两次差点毁文件**
一次 `$lines` 为空导致 `ImageSearchService.cpp` 被覆盖成 274 行（git checkout 救回）；
一次 PowerShell 引号转义把脚本自身解析坏。
改用 Python 脚本插入（`scripts/probes/insert_image_registry*.py`），
内置"读入校验 → 备份 → 写入复检 → 自动回滚"三道保护。

#### 6. 未做（明确，需单独排期）

二期全家桶 `OpOcrFromMem` / `OpFindPicInMem` / `OpGetColorFromMem` / `OpYoloDetectFromMem`。
它们属于**新增功能**而非单模块优化，规模远超本轮，且会牵动 OCR/YOLO/找图全部路径。
本期已把地基做好（`acquire_image` + 现有屏幕版实现即可复用），二期接上去成本很低。

- **未发布、未同步发布件、未构建 x86**（沿用用户要求）

### 2026-11-21 第四十二批（perf：OpenCV 尺度精修接入金字塔，满屏匹配显著提速）

承接第四十一批。按用户要求进入 OpenCV 模块优化。详细实测记录见
`docs/2026-11/OpenCV模块优化_实测记录与结论_20261121.md`。

#### 1. 先量后改：三次假设全被实测推翻

| 假设 | 实测结论 |
|---|---|
| "尺度粗筛没实现" | **错**。`probeAutomaticScaleCandidates` / `prepareScaleProbeSourceCache` / 自适应降采样 / 快路径 / 强探针跳过**全部已存在** |
| "自动模式调用次数太多（10 次）" | **错**。实测只做 **3 次**全分辨率精修 |
| "探针阶段慢" | **错**。探针仅 35ms，占 1029ms 的 3% |

**真正根因**：单次全分辨率匹配要 **330ms**（1920×1200 区域 × 144×144 模板），
而同仓库 `MatchTemplate(named)` 走金字塔只要 76ms —— 差 4.3 倍。
差别纯粹在"是否用金字塔定位"。`refineScaleCandidate` 调的是
`findBestPreparedMatch`（纯暴力全分辨率），**尺度精修这条路从未接过金字塔**。

#### 2. 两处改动

**① 尺度精修接入金字塔**（`refineScaleCandidate`）
`shouldTryPyramid` 成立时改走 `pyramidFindFirstMatch`；否则逐字节回退原路径。
金字塔返回 ROI 内坐标，必须加回 `roi.x/roi.y`。`definitive_miss` 为真时直接判不命中。

**② `pyramidFindFirstMatch` 候选数 12 → 4**（新增常量 `kPyramidFirstMatchCandidates`）
原实现只要一个最佳命中，却传 12 个候选，level-0 要做 12 次局部精修只用第 1 个。
返回前经 `dedupe + suppressOverlappingMatchResults`（按 score 降序），故 `front()` 即全局最高分。

#### 3. 实测收益（同机同进程 median）

| 场景 | 优化前 | 优化后 | 变化 |
|---|---|---|---|
| `bench_real_named_match` | 76ms | **43ms** | -43% |
| `bench_hard_scale_auto` | 331ms | **60ms** | **-82%** |
| `bench_real_scale_manual` | 718ms | **337ms** | -53% |
| `bench_real_scale_auto` | 1208ms | **755ms** | **-37%** |
| `bench_real_direct_candidates` | 371ms | **261ms** | -30% |
| `bench_game_coin_all` | 621ms | **447ms** | -28% |

#### 4. 反向验证发现一个真实测试盲区（重要）

第一次跑反向验证时，**故意把金字塔坐标的 ROI 原点写错，全部 34 个 OpenCv 用例仍然 GREEN**。
排查发现：唯一相关用例用 `18x18` 源图 + `4x4` 模板，`shouldTryPyramid` 不成立，
**金字塔分支从未被执行**。

补测又踩了两坑：
- 96×96 模板 + 1.5 倍贴图 → x 偏 109px（条纹图案 1.5 倍后周期非整数）
- 原样贴图但 **ROI = 整图** → sabotage 也通过（**整图时 `roi.x` 恒为 0**，天然测不出偏移）

最终新增 `PyramidMatchKeepsAccurateCoordinatesOnLargeImage`：
1920×1080 大图 + 96×96 模板原样贴 (1500,700)，**ROI 带偏移 (900,400,1000,640)**，
断言坐标误差 ≤4px。**反向验证：ROI 原点写错 → 偏差正好 900px → 用例 RED**（已实测）。

#### 5. 为什么停在这里

`scale_auto` 剩余 755ms 的绝大部分是"在 1080p 整屏上做 3 次带金字塔的精确匹配"，
属**算法固有成本**，不是实现缺陷。再做数量级改善只能重编 OpenCV（OpenCL/AVX2），
属基建级变更（改第三方库与构建链、影响体积/依赖/全量回归），**超出模块优化范围，本轮不做**。
真实游戏找图几乎总有明确 ROI（任务面板 220×236、血条 400×20），
那些规模下 `shouldTryPyramid` 往往不触发，走的是轻量路径。

#### 6. 验证

- `OpenCv*` + `*Cv*` **35/35 PASS**（新增 1 条金字塔坐标精度用例）
- 反向验证脚本：`scripts/probes/reverse_verify_opencv.ps1`
- **未发布、未同步发布件、未构建 x86**（沿用用户要求）

### 2026-11-21 第四十一批（feat：P1 FindStr 增强 + P3 OCR 分项耗时自省）

承接第四十批（P2）。本轮实现交接文档 §五 的 P1 与 P3 两项，并在过程中发现并修复
一个影响所有人的**构建系统缺陷**（详见本批 §4）。

方案文档：`docs/2026-11/P1_FindStr增强与P3耗时自省_实施方案.md`

#### 1. P1：FindStr 增强（新增 3 层 × 2 个接口）

**现状问题**（读代码后修正交接文档的一处描述）：

| 痛点 | 后果 |
|---|---|
| 旧 `FindStr`/`FindStrEx` 是**纯子串包含** | 找 `909` 会命中 `1909`/`9090`；找 `5/5` 会命中 `15/5` |
| 只能返回**整行** left_top | 在 `击倒机关兽(909m)0/5` 里找 `909`，拿不到 `909` 自己的框 |
| 无正则、无形近容错 | 形近字误识（`割喉台`→`割喉合`）直接失败 |

> ⚠ 交接文档 §五 写「N 个目标要跑 N 次全图 OCR」——**这对 `FindStrEx` 不成立**。
> 旧 `FindStrEx` 已支持 `a|b|c` 一次传入、一次 OCR、引擎内循环。P1 的真实价值是
> **按目标独立配置 + 返回字符级坐标 + 返回全部命中**，而不是"少跑 N 次"。

**新增符号**：

| 层 | 符号 | 说明 |
|---|---|---|
| C API | `OpFindStrBatch(handle, x1,y1,x2,y2, json_targets, color, sim)` | 多目标，JSON 数组入参 |
| C API | `OpFindStrEx2(handle, x1,y1,x2,y2, pattern, color, sim, flags)` | 单目标，标量入参（易语言友好） |
| C API | `OpOcrLastProfile(handle)` | P3，见 §2 |
| C++ | `op::Op::FindStrBatch` / `FindStrEx2` / `OcrLastProfile` | libop.h |
| COM | `FindStrBatch`=**DISPID 442**、`FindStrEx2`=**443**、`OcrLastProfile`=**444** | op.idl |

**匹配模式**（`match`）：`contains`（默认）/ `exact` / `prefix` / `suffix` / `regex`；
另有 `fuzzy`（编辑距离 ≤1/2/3，与 regex 互斥）、`ci`（仅 ASCII 折叠）、
`max_hits`、`confirmed_only`（只看未贴边裁切的行）。

**`flags` 位**（`OpFindStrEx2` / COM `FindStrEx2`）：
`1`=regex、`2`=exact、`4`=ci、`64`=fuzzy≤1、`128`=fuzzy≤2、`256`=confirmed_only；
位 8/16/32 预留。位 1/2/64/128 互斥，同时给多个 **返回 nullptr / -1**（不静默降级）。

**核心新增价值：字符级定位**。复用 P0 的逐字坐标，把命中片段定位到字符级：

```json
{"targets":1,"found":1,"hits":1,"lines":1,
 "results":[{"id":"0","text":"909","match":"contains","found":true,"count":1,
   "hits":[{"line":0,"x":0,"y":36,"x2":388,"y2":70,
            "cx1":247,"cx2":344,"char_precise":true,
            "ed":0,"exact":true,"partial":false,
            "begin":5,"end":8,"line_text":"击倒机关兽909米"}]}]}
```

实测（COM 后期绑定，`workbench/verify_com_call.py`）：行宽 0~388，而 `909` 精确落在
**247~344**，`begin=5/end=8` 与 `line_text` 完全对应。

坐标口径：
- `x,y` = **行框左上角**（与旧 `FindStr` 完全一致，便于新旧互校）
- `x2,y2` = 行框右下角
- `cx1,cx2` = **命中片段的字符级水平范围**；逐字不可用（旋转降级 / 已装载字库）时
  退化为行框，并置 `char_precise=false`（坐标仍合法可用）

**匹配不跨行**：命中片段必须完整落在同一行内。旧实现把全文拼成一个长串，
`OK` 可能横跨两个不同 UI 元素；新接口按行约束，语义明确。

**实现要点 / 踩过的坑**：
- `chars[].x1/x2` 已是**原图绝对坐标**，只能加区域偏移 `off_x`，**绝不能再加 det 框原点**
  （P0 修过的坐标成倍越界 bug 的同类陷阱）
- 模糊匹配必须"**同长度优先**"：`fuzzy=1` 找 `割喉台`(3字) 时，`割喉`(2字) 的编辑距离
  也是 1（删一字），纯按 ed 最小会报出明显不属于目标的 2 字命中。排序键改为
  `(ed, |候选长度-目标长度|, 起始位置)`
- 逐字条目数 ≠ 行文本长度时**主动退化**为行框，不给可能错位的字符级坐标
- 阅读序重写了一份（`ImageSearchAlgorithms.cpp` 的同名逻辑在匿名 namespace 内不可见），
  口径必须与旧 `FindStr` 完全一致，否则两者 `line` 下标无法互相换算

**保持不变**：旧 `FindStr` / `FindStrEx` **一行未改**，输出逐字节不变；两者共用同一套
匹配内核，结论一致（有用例交叉校验）。

#### 2. P3：OCR 分项耗时自省

`OpOcrLastProfile` / COM `OcrLastProfile`(444) 返回上一次 OCR 的分项耗时：

```json
{"valid":true,"total_ms":169.99,"pre_ms":3.16,"det_ms":125.08,"cls_ms":2.28,
 "rec_ms":22.82,"post_ms":0.02,"boxes":1,"lines":1,"chars":9,
 "det_calls":1,"rec_calls":1,"cls_calls":1,"runs_failed":0,
 "upscale":true,"oscale":2,"rec_width":576}
```

- `ort_run` 加可选出参计时（默认 `nullptr`，旧调用点零改动）
- 纯读取，**不触发新的 OCR**（连续读两次数值不变，有用例守门）
- 无锁（"最后写入者胜"）：profile 是诊断信息，加锁采样会污染计时本身；
  并发时数值对应"任意一次"调用，已在头文件写明
- `OP_OCR_PROFILE=0` 可关闭（省两次 clock 读取）
- `rec_width` 顺带把 P2 的动态宽度变成可观测值

#### 3. 新增测试 `tests/find_str_batch_test.cpp`（22 项）

| 组 | 数量 | 是否需要引擎 |
|---|---|---|
| `StrMatchTest.*`（纯匹配内核） | 12 | 否 |
| `FindStrBatchTest.*`（端到端） | 7 | 是 |
| `OcrProfileTest.*` | 3 | 是 |

**反向验证 5/5 全部如愿变红**（`workbench/reverse_verify.ps1`）：

| 场景 | 改错内容 | 结果 |
|---|---|---|
| RV1 | `exact` 位置约束恒真（退化为 contains） | RED ✓ |
| RV2 | `cx1/cx2` 直接用行框（逐字定位退化） | RED ✓ |
| RV3 | 逐字 x 上重复加一次 det 框原点 | RED ✓ |
| RV4 | 模糊判据恒真（不比对编辑距离） | RED ✓ |
| RV5 | det 计时不累加 | RED ✓ |

> 第一次跑时 3/5 "改错后仍全绿"，一度以为断言恒真，实际是**改头文件不触发重编译**（见 §4）。

#### 4. 附带发现并修复：构建系统缺陷「改头文件不触发重新编译」

**根因**（已完全定位）：`cl /showIncludes` 的输出是 **UTF-8**，而 CMake 写进 `build.make`
的 `--filter-prefix` 是 **GBK**（`注意:  包含文件:  `）。两者字节不同 →
`cmake -E cmake_cl_compile_depends` 一行都匹配不到 → `*.obj.d` 恒为 0 字节 →
**头文件不在依赖图里** → 改 `.h` 不触发任何重编。

实测：`build/nmake-x64-Release` 下 233 个 `.obj.d` 里有 **86 个是 0 字节**；
非 0 的都是 2026-10-14/15 生成的（说明该缺陷是后来才出现的）。

**修复**：`scripts/build/_wb_build.py` 加入 dep-guard——
构建前扫描所有 `.obj.d`，0 字节的删掉对应 `.obj` 强制重编；另加"任何 `.h` 比 `.obj` 新
就删该 obj"的保险。`OP_NO_DEP_GUARD=1` 可关闭。

实测生效：`dep-guard: forced rebuild of 86 obj with empty .obj.d`，
头文件改动后 `find_str_batch_test.cpp.obj` 时间戳正常更新。

详见 `docs/2026-11/构建缺陷_改头文件不触发重编译_20261121.md`。

#### 5. 验证结果

| 项 | 结果 |
|---|---|
| `OcrEx2Test.*`（P0 回归） | **9/9 PASS** |
| 新增 `StrMatchTest` + `FindStrBatchTest` + `OcrProfileTest` | **22/22 PASS** |
| OCR 相关合计（含 OcrTest） | **31/31 PASS** |
| 真实素材 `workbench/test_gmplug.py` | **PASSED 全部校验通过（A1/A2/A3/A5/A6 零违规）** |
| 全量 `op_test.exe` | 491 PASS / 4 FAILED（**均为既有环境项**，见下） |
| COM 后期绑定（DISPID 442/443/444） | **全部可达并返回正确数据**（`workbench/verify_com_dispids.py` + `verify_com_call.py`） |

**4 个全量失败均为既有问题**（已用 `git stash` 在干净基线上逐个复现确认）：

```
MouseKeyTest.BindWindowDxSuffixDoesNotPolluteSessionAttr   baseline FAIL
WindowStateTest.DxBindToSameIntegrityWindowStillSucceeds   baseline FAIL
HookCaptureTest.BindLoadsMissingGraphicsAndInputModulesOnDemand baseline FAIL
WgcTest.RepeatedBindUnbindAndMaximizedRepeatedCapture      单独跑 PASS（既有 flaky，交接文档坑 6）
```

另发现 `WindowServiceTest.RunAppLaunchesShortcut` 在本机会**访问冲突崩溃**
（`0xC0000005`，clean baseline 同样崩溃），故全量回归时用
`--gtest_filter=-WindowServiceTest.RunAppLaunchesShortcut` 排除。

#### 6. 明确未做（范围外）

- x86 构建（用户明确 x86 失败可接受）
- `D:\AutoPro\OPTool\sync_op_dll.py` 发布件同步（用户要求先不发布）
- `api_reference.html` 手册重生成（需单独确认口径）
- 手册/文档未覆盖的 `fuzzy` 与 `ci` 组合的启发式调优


### 2026-11-20 第四十批（feat：P2 动态 rec 长宽比，超长行不再被压扁）

`OnnxOcrEngine::rec_images` 的 rec 输入宽度原先**固定 320**（48×320 ≈ 6.67:1），
超过约 40 字的长行会被横向压扁、字宽趋于 1~2px，识别精度显著下降。

改为按**本批最大长宽比**动态决定：

```
RW = clamp(align32(max(320, ceil(48 * ratio_max))), 320, 960)
```

- 短行（绝大多数，ratio ≤ 6.67）RW 仍为 320，**行为与改动前完全一致**
- 仅当批次内存在超宽行时加宽，同批共用同一 RW（batch 张量须同形）
- rec 模型本身就是动态 T 输入，ONNX 原生支持，无需重新导出模型
- 上限 960 与 det 的 960 限制对齐；32 对齐便于 ORT 走优化 kernel

**实测收益**（`workbench/test_p2_wide.py`，字高 20px 递增字数）：

| 样本 | 长宽比 | 固定 320 | 动态宽度 |
|---|---|---|---|
| 短行 9 字 | 4.4 | 100% | 100% |
| 中行 17 字 | 7.6 | 100% | 100% |
| 长行 25 字 | 10.6 | 100% | 100% |
| **超长行 38 字** | **15.7** | **76.3%**（丢字+错字） | **100%** |

**验证**：新增单元测试 `VeryWideLineKeepsAllChars`（断言字符数不变 + 逐位错字 ≤1，
避开形近字误识的干扰）。反向验证：把 RW 强制回 320 后该用例确实 FAIL（错 2 字），
证明断言非恒真。单元测试 9/9（OCR 组）、全量 11/11。

### 2026-11-20 第三十九批（feat：OCR 颜色路径智能选路 + 颜色顺序口径更正）

承接第三十八批。用 `D:\GMPLUG\DmTools\Dict` 下 8 张真实小图（文件名即真值）做了 v6/v4 × 原图/颜色 四路对比，
报告见 `docs/2026-11/Dict9-19识别效果评估.md` 与 `docs/2026-11/指定颜色二值化识别对比.md`。

**① 颜色顺序口径更正（重要，影响所有传色调用）**

颜色串是 **RGB 顺序** `RRGGBB-DDDDDD`，不是 BGR。依据 `libop/image/Color.h::try_str2color`：
`swscanf(L"%02X%02X%02X", &rv, &gv, &bv)` → 前两位进 `rv`（红）、末两位进 `bv`（蓝）。
实测佐证：红色像素 RGB(224,17,17) 只有传 `e01111` 才命中，传 `1111e0` 全部返回 0 行。
⚠ 交接记录 B10 注释"BGR hex（黄色写 00ffff）"**有误**，以本条为准。

**② 颜色路径内置智能选路（调用方无需改动）**

`ocr_auto_color_ex2` 新增前置探测：`count_color_hits()` 扫描图中命中目标色（逐通道容差，
复用 `str2colordfs` 与既有颜色路径同口径）的像素数；占比 < 1/1000 时二值化必得全背景图、
识别恒空，此时**自动回退原图直识**。特殊写法（`@000000` 反白等无法逐色比对）返回 -1，保守沿用颜色路径。

**效果（8 张真实小图）**：v6 完全正确数 **3/8 → 8/8**（原本失败的三张白字图自动回退原图）；
v4 3/8 → 3/8（v4 在颜色路径下会把 `[` 识别成全角 `［`，属其字典局限，建议颜色路径固定用 v6）。

**③ 关键实测结论**

- 坐标类文本（`断臂崖[-1219,-1864]`，红色字）：原图路径 23%~94%，**颜色路径 v6 全部 100%**。
  颜色二值化同时修掉了原图路径的系统性「逗号丢失」（`[-1219,-1864]` → `[-1219-1864]`）。
- 纯汉字名（`青螺山割喉者`，白色字）：原图 100%，传色则恒空——这正是智能选路要解决的场景。
- 逐字坐标质量：22 组（11 图 × 2 档）**A1/A2/A3/A5/A6 零违例**。

**验证**：新增 2 条单元测试
`AutoColorEx2SkipsBinarizeWhenTargetColorAbsent`（无目标色必须回退原图）与
`AutoColorEx2UsesBinarizeWhenTargetColorPresent`（有目标色须走颜色路径）。
反向验证：把选路分支改成 `if (false && ...)` 后前者确实 FAIL（count=0、返回空串），证明断言非恒真。
单元测试 10/10、真实素材回归全绿。

**发布注意**：`OcrAutoColorEx2` 的调用方若按旧 BGR 习惯传色会静默失效（智能选路会回退原图，
结果不空但与预期颜色过滤不符），升级后需核对颜色串顺序；COM 侧仍需重新 `regsvr32`。

### 2026-11-20 第三十八批（feat：B4 逐字置信度 + 逐字坐标 JSON 输出，C API + COM 双出）

第二波第一项，方案见 `docs/2026-11/P0_逐字坐标JSON_实施方案.md`（四项评审决策见该文 §7.5）。新增 2 个对外接口 ×2 层：
C API `OpOcrEx2` / `OpOcrAutoColorEx2`，COM `OcrEx2`(DISPID 440) / `OcrAutoColorEx2`(441)。

**输出格式**（JSON 数组，坐标为原图像素系，含入口放大自动除回）：
`[{"text","conf","is_partial",["conf_partial",]"box":[x1,y1,x2,y2],"partial_chars","chars":[{"ch","conf","x1","x2"}]}]`

- **口径声明（重要）**：整行 `conf` 与逐字 `chars[].conf` **口径不同、不可互推**。行级沿用历史口径（全部时间步含 blank 的均值，与旧 API 完全一致，零漂移）；字级只统计该字符占用步。`is_partial=true` 时额外给 `conf_partial = conf*0.8`，是否采用由调用方决定（JSON 里 `conf` 永远是引擎原值）。
- **旋转行降级**：PCA 倾斜校正过的行无法把逐字 x 精确回映射到轴对齐框，此时 `partial_chars=true` 且 `chars` 的 x1/x2 退化为整行框边界（ch/conf 仍逐字给出）——宁可退化也不给错误坐标。
- **实现要点（两个实测坑，均在方案文档 §2.3 预判）**：
  1. `ctc_greedy` 原本丢弃字符的 t 区间，新增 `chars` 可选出参加 `CharSpan` 结构回填；旧调用路径走同一函数但 `chars=nullptr`，行级 `conf` 与文本**逐字节不变**。
  2. 时间步→像素的映射分母是**该行自己的 `tw`**，不是 `T` 或 320（每 ROI 各自缩放到 tw 再右侧补零到 320）；且 CTC 步只铺在**墨迹**上，不铺在整个 det 框上——按 `[0,tw]` 映射会把每个字心整体平移一个左边距（实测 CJK 行偏移 ~11px）。最终用 `ink_extent()`（列级背景色众数 + 非背景占比 >20%）先锚定墨迹范围，再把字心按序号均匀铺在墨迹内。
  3. 实测发现该模型 **T=40 但每个字符只占 1 个时间步**（5 字行步位 5/12/19/26），故原始 `[t0,t1+1)` 跨度是"字心"而非"字宽"（直接当宽度只有 2-4px 细条）。改用相邻字心中点切分 + 首末字外扩半个平均字距。

**验证**：新增 `tests/ocr_ex2_test.cpp` 5 条用例（A1 落框内 / A2 单调不重叠 / A3 chars 拼回 text / A4 字心落在真实字形邻域 / A5 旧 `OpOcrEx` 文本一致 / A6 行级 conf 与旧 API 同源），连续 3 轮全绿。
**反向验证（CLAUDE.md 强制）**：把 `x2` 映射改成 `x2=x1` 后 `CharCentersLandOnRealGlyphs` 必须 FAIL —— 实测确实 FAIL（`char 3 center 86 left of glyph range [105,136)`），证明 A4 断言非恒真。

**发布注意**：COM 方法追加在 `IOpAutomation` 尾部（DISPID 440/441），`LIBID_opLib` 与 `version(1.0)` **未改动**，旧 DISPID 1~439 行为不变；但 `.tlb` 打进 `op.rc` 资源，**用户机必须重新 `regsvr32 op_x64.dll`** 才能在易语言「引用」中看到新方法（仅覆盖 DLL 文件不重新注册会报"找不到方法"）。

### 2026-11-09 第三十七批（ops：线上备份刷新至最新 HEAD + 新运行件快照）

用户确认「刷线上备份」。**零代码 / 零二进制改动**，纯发布运维：把 `wenxingdi/op` 的 Release `backup-2026-11-09`（id 438882958）5 个附件，从 16:26 那份快照刷到本次 HEAD 与当前发布件。

- **漂移实证**：`verify_assets.py` 对旧目录判 **5/5 全等**（线上与旧本地逐字节一致，不是上传失败）。但旧 `op-repo.bundle` 的 `refs/heads/master` = `b62383b8730f`，落后 2 个提交（`7346518`、`b1e6a78`）；旧 `runtime-snapshot.zip` 内 6 处 `op_x64.dll` 全是 `f0d19abf891e`（第三十四批产物），而现网 8 主目标 + 2 运行时目录已是 `8d547767f8ea`（第三十六批版本资源修复后重链）；`op_c_api_x64.dll` 仍 `5c01d5e8fd87`，未变。
- **路径选择**：不用 `refresh_bundle.py`——它只补 bundle，脚本头明确写「若二进制也变了，应重跑 `make_backup.py` 生成新备份而不是用本脚本打补丁」。本轮二进制变了，故**整份重打**，保证 `manifest.json` / `恢复说明.md` / `runtime-snapshot.zip` 内嵌 manifest 与 bundle 同源、不留半新半旧。
- **顺序（铁律）**：先追加本条并提交推送 → 再 `make_backup.py` 生成 `2026-11-09_stable_2` → 本地 `--verify` + 抽验 zip 内 DLL sha1 → `replace_assets.py` 逐件 DELETE+上传 5 个附件 → `verify_assets.py` 按 sha256+size 判 5/5。旧目录 `2026-11-09_stable/` 原地保留，作为线上被替换附件的唯一本地回滚副本。
- **Release 正文**：`release_assets.py` 创建 Release 时把 `| op | b62383b8730f |` 写进了 body；本次同步 PATCH 到最新 commit 并标注 v2，避免正文与附件口径分叉。
- **风险与兜底**：`replace_assets.py` 先 DELETE 后上传，中途失败会短暂缺件；`release_assets.py` 幂等补齐可重传补件。**唯一判据是 `verify_assets.py` 的 sha256+size**，不认上传返回值、不认时间戳（刚上传完 API 可能返回缓存旧 digest，脚本内置 3 轮重查）。

### 2026-11-09 第三十六批（对外暴露面收敛：版本资源 / 注册路径 / 机器码口径）

用户确认「都修」，对应上一轮只读盘点的 P1 + P2a + P2b。**零 C++ 逻辑改动**；仅改 COM 资源脚本、文档生成器、C API 手册，新增 1 个发布注册脚本。

- **P1｜COM DLL 版本资源是 VS 模板占位符**（`libop/com/op.rc`；UTF-16 资源脚本，git 视为二进制、diff 不可读，故逐条列值）。改前 `op_x64.dll` / `op_x86.dll` 对外宣称 `0.4.8.3`（上游 fork 基线）、公司名 `TODO: <公司名>`，与同目录 `op_c_api_*.dll`（`5.2.0.0`）及 `OpVer()`（`5.2.0`）三处口径不一致，右键属性即可见 `TODO:`。
  - `FILEVERSION` / `PRODUCTVERSION`：`0,4,8,3` → `5,2,0,0`
  - `CompanyName` / `ProductName`：`TODO: <公司名>` / `TODO: <产品名>` → `op` / `op`
  - `FileDescription`：`TODO: <文件说明>` → `op COM DLL`（与 C API 侧 `op C API DLL` 对称）
  - `FileVersion` / `ProductVersion`：`0.4.8.3` → `5.2.0.0`
  - 删除 `LegalCopyright` 的 `TODO: (C) <公司名>。  保留所有权利。`（`op_c_api.rc` 本就无此字段；版权声明以仓库 `LICENSE` 为准）
  - `InternalName` / `OriginalFilename` 保留逻辑名 `op.dll`：架构后缀由构建决定，与 C API 侧 `op_c_api.dll` 同口径，不为 x64/x86 各写一份
  - 判据：4 个 DLL 版本资源全部 `Company=op / Product=op / 5.2.0.0 / Copyright 空`；二进制内 `TODO` 字符串 **0**；改前备份 `workbench/op_rc_utf16_before_20261109.bak`（workbench 在 .gitignore）
- **P2a｜注册表开发机绝对路径**：查明是 **COM 规范硬要求**，`InprocServer32`、`TypeLib\1.0\0\win32` 必须是绝对路径，`HELPDIR` 由 ATL 写入 DLL 所在目录；`regsvr32` 从哪个目录执行就写哪个路径。删掉或改相对路径会导致 COM 加载失败 ⇒ **不改注册代码、不动本机注册表**。已核实 DLL 二进制内 **0 本地绝对路径 / 0 PDB 路径**，路径只存在于注册表、不随文件传播。
  - 新增 `scripts/register_release.bat`（`install` / `uninstall` / `query`）：要求先把 DLL 放到最终中性目录再注册，`query` 打印三处注册值便于核对；`install`/`uninstall` 需管理员，`query` 只读。
  - 验证：`query` EXIT=0、`usage` EXIT=1（设计值）。⚠ 本机安全策略把 `reg.exe` 列入黑名单，`query` 的实际键值输出在本轮沙箱内取不到（键值已另用 PowerShell `Get-ItemProperty` 核实为 `D:\AutoPro\op-master\op\bin\x64\op_x64.dll` 等）；脚本在普通 Windows 环境正常。
- **P2b｜`GetMachineCode()` 机器指纹标注**：该 API 读 `HKLM\SOFTWARE\Microsoft\Cryptography\MachineGuid`（64 位视图），是 Windows 安装时生成的**设备唯一标识**。
  - `scripts/gen_api_reference.py` 的 `DESC_OVERRIDE` 增一条无条件描述覆盖（不动 `include/libop.h` 注释，避免无谓全量 C++ 重编），`docs/api_reference.html` / `api_llm.md` / `api_llm.json` 重生成；`docs/2026-10/OP_API手册_20261015.md` 的 C API 条目补同口径提示：勿直接外传、勿写日志/请求体，对外标识请加盐哈希或改用业务 ID。
  - 已核实该 API **未被任何网络模块自动调用**（仅 COM/C API 出口 + `OpRuntime.cpp` 实现三处）；OCR/YOLO HTTP UA 固定 `op-ocr-client/1.0` / `op-yolo-client/1.0`，无遥测、无自动外联。
  - 判据：重生成后 310 函数、参数注解 1177/1177(100%)、`py_compile` OK；除 `GetMachineCode` 描述与生成时间戳外手册正文零漂移。

**构建与回归（实测）**：双架构增量构建 EXIT=0（x86 日志明确只重编 `op.rc.res` + 重链接，未重编 C++）；新 sha1 x64 `8d547767f8ea` / `5c01d5e8fd87`（C API DLL 未变）、x86 `04d922b3b4ac` / `8d679355f231`（C API DLL 未变）。全链 8 主目标 + 2 运行时目录 + GMAJ **DRIFT_COUNT=0**；发布目录冒烟 **18/18**；OPTool `GuiSmoke.exe` **EXIT=0 / 447 OK / 0 FAIL**。
全量回归 A/B：RUN1 480 项 / 478 过 / 1 SKIP / 1 FAILED = `WindowServiceTest.GetCmdStrReturnsPartialOutputOnTimeout`；隔离单跑 **3/3 PASS**，RUN2 **480 / 479 过 / 1 SKIP / 0 FAILED** ⇒ 负载敏感时序 flake，加入已知环境项（该用例本身即 timeout 语义）。本轮零 C++ 逻辑改动，非改动引入。

**观察项（未改）**：① 二进制内有静态链入的第三方库 `getBuildInformation()` 字符串 `Version control: 0.4.8.3-120-g8cd3579-dirty`（x64 为 `0.4.8.3-dirty`），是上游库编译期 git describe 输出，不含本机路径/身份，需重编依赖才能消除，成本>收益；② `op.rgs` 仍注册 ATL 模板残留的 `CompReg` CLSID `{54ca0535-…}`（IDL 里 coclass 已注释、TypeLib GUID 与主库不一致），属无效公开注册项，删除需改注册行为并回归，本轮不动。

### 2026-11-09 第三十五批（docs：API 手册三处漂移更正 + 生成器措辞回灌）

无 C++ / 二进制改动，无新增导出。修的是上一轮「API 手册函数面核对」查出的 3 处文档漂移；全部按 **v1→v2 更正**发布（保留原值 + 写明依据），不静默改。

- **漂移① 手册头部计数**：`docs/2026-10/OP_API手册_20261015.md` 原记「318 个 OP_CALL 导出」。实据：`include/op_c_api.h` **316** 个 `OP_CALL` 声明、手册 316 条签名、20 分区计数全对；318 是 `libop/com/op.idl` 的 COM 方法数（318 个 `id(...)`，DISPID 1~439、编号不连续），口径不同。改为 316，函数清单零改动；下一行「op.idl 318 id」本就正确，保留。
- **漂移② 索引统计**：`docs/INDEX.md:12` 原记「253 个接口 / 966/988 参数（97.8%）」，系 9 月旧统计。按当前 `include/libop.h` 实测 **310 个接口 / 1177/1177 参数（100%）**，已校正并附 v1→v2 说明。
- **漂移③ 生成器与手工修订分叉（实质隐患）**：10-17 `edaba15` 对 `docs/api_reference.html` 的 6 条 `fn-desc` 做了 OCR 容差场景化手工修订，未回灌数据源 ⇒ 重跑 `scripts/gen_api_reference.py` 会退回 10-16 版，丢失别名门面语义、58 张实测偏色结论、短段/非法段加固、免字库 `color_format` 说明。本批在生成器新增 `DESC_OVERRIDE`（6 条，共享 `_OCR_COLOR_TOL` 常量）**无条件覆盖** `desc`，与「desc 为空才启用」的 `FN_DESC` 兜底区分开。**不动 `include/libop.h` 头注释**：那会触发全量 C++ 重编 + 重同步发布链，成本远大于收益；待头注释同步后可删该表。
- **验证（重跑安全性）**：先重生成到 `workbench/_apigen_check/`，除生成时间戳外正文与当前 HTML **逐字一致**（`BODY_EQUAL=True`），函数 id 集合 310 零差异，参数注解 1177/1177（100%）。再正式重生成 docs 三件：`api_reference.html` 正文不变（仅时间戳 → 2026-11-09 16:37），`api_llm.md` / `api_llm.json` 同步补上 10-17 措辞。函数面复核：COM 310 ↔ HTML 310、C API 316 ↔ 手册 316，**0 缺 0 多 0 重**。
- **附带修掉的格式漂移**：`emit_llm_json()` 原写 `indent=1`，而仓库既有 `docs/api_llm.json` 是 2 空格缩进 ⇒ 重跑会产出 4.4 万行纯排版 diff（语义完全等价）。恢复 `indent=2` 后整批 diff 从 22274/22197 行收敛到 **104/24 行**；JSON 语义核对：键集合不变、310 函数不变，仅 `meta.generated` 与 OCR 组描述变化。
- **判据变更**：`scripts/gen_api_reference.py` 现在可安全重跑；`docs/api_reference.html` 继续「勿手改」，改描述走 `DESC_OVERRIDE` 或 `include/libop.h` 注释。
- **未做**：线上 `backup-2026-11-09`（id 438882958）的 `op-repo.bundle` 是本批提交之前的快照；若要与最新 master 对齐，另跑 `refresh_bundle.py` + `replace_assets.py`（后者会先 DELETE 旧附件，属外部写，需单独确认）。运行件二进制未变，恢复使用不受影响。**→ 2026-11-09 第三十七批闭环更正**：用户已确认刷新；因第三十六批又改了 COM 版本资源（运行件二进制**已变**），最终不是 `refresh_bundle.py` 补 bundle，而是整份重打 `make_backup.py` 并替换线上 5 附件，本条「运行件二进制未变」仅适用于第三十五批当时时点。

### 2026-11-09 第三十四批（fix(window)：LayoutWindows「假成功」修复，全量回归归零）

修掉第三十三批留下的红灯 `WindowStateTest.LayoutWindowsCascadeStepsWindows`。**有 C++ 二进制改动**，无新增导出。

- **根因**：`WindowLayout.cpp::Apply()` 阶段2 在 `anchor_mode=0`（窗口外框）分支只 `MatchesTargetSize` 校验尺寸、**不校验位置**；`SetWindowPos` 返回成功但位置被外部一次性回弹 / 系统异步布局拉回时，函数照样返 1。调用方拿到"成功"却没布局，测试才在 `GetWindowRect` 翻红（窗口 0 停在默认 (100,100)、期望 (200,200)）。`anchor_mode=Client` 分支本来就有 `MatchesTargetClientRect`，是 Window 分支漏了对称校验。
- **修法**：阶段2 补位置校验（±2 容差），不匹配则重发一次 `SetWindowPos` + `Delay(50)` 复检，仍不匹配才 `setlog` 并返回 0（不再谎报成功）。Client 分支保持原样，正常路径零额外开销。
- **判别力用例**：新增 `WindowStateTest.LayoutWindowsRetriesWhenPositionBounced`——子类化窗口，在首次 `WM_WINDOWPOSCHANGED` 把窗口拉回原点模拟干扰。**反向验证**：旧库 `FAIL(now.left=100 / 期望 300, ret=1)`（精确复现红灯数值），新库 `PASS`。
- **定位教训（如实记录）**：先怀疑 `geo_lock_worker` 残留条目 + hwnd 复用，写了一条「锁→销毁→复用」用例，但反向验证失败原因是「未能复用 hwnd」（58s、无判别力）；复核 `g_geo_locks` 只在 `OpWindow.cpp` 匿名 namespace，6 个前置用例全走 `window_service` 不碰它、加锁用例还排在目标之后 ⇒ 假设撤销、用例删除。改用「库返回成功但位置没生效」角度才定位到真因。**断言靶子选不对就是白写**。
- **回归 A/B**：修前全量 3/3 稳定复现红灯（479 项 / 477 过 / 1 SKIP / 1 FAILED）。修后 **480 项**（+1 新用例）：RUN1 478 过 / 1 SKIP / 1 FAILED（`MouseKeyTest.DxModeDeliversAdvancedMouseButtonsAndWheel`，单跑 PASS，偶发环境项），RUN2 **479 过 / 1 SKIP / 0 FAILED**；两次里 `LayoutWindowsCascadeStepsWindows` 与新用例均 PASS。
- **二进制与发布链**：双架构重建——`op_x64`=`f0d19abf891e`、`op_c_api_x64`=`5c01d5e8fd87`、`op_x86`=`9e4e5ae57c9a`、`op_c_api_x86`=`8d679355f231`。8 处主目标 + 2 处运行时目录 sha1 复核 **DRIFT_COUNT=0**（含 GMAJ 两件，本次未被占用）；发布目录 `bin/x64/op_c_api_x64.dll` 冒烟 **18/18**。
- **已知项变更**：从「已知全量上下文失败项」移除 `LayoutWindowsCascadeStepsWindows`；新增 `MouseKeyTest.DxModeDeliversAdvancedMouseButtonsAndWheel` 为偶发环境项（RUN1 翻红、RUN2 与单跑全绿）。

### 2026-10-17 第三十三批（fix(OCR) 颜色容差 + fix(color) 解析加固 + 冒烟沉淀；2026-11-09 补记）

承接第三十二批之后的六个提交（`9a1111a`…`edaba15`）。**有 C++ 二进制改动**，无新增导出（仍 316，`op_c_api.h` 仅注释）。

- **fix(OCR) 免字库颜色二值化默认容差 0x60**（`9a1111a`）：`ocr_auto_color/line/ex` 无显式偏色段时从精确匹配改为 0x60——实测抗锯齿小字号零容差字形碎裂、0x40 半边缘更糟，0x60 包全笔画且背景色差 >200 不误包；显式偏色段仍按用户值（`str2binaryfbk` 增 `implicit_df_override`）。`OpAutoOcrLine/Ex/FromFile` 三个废弃别名补与 `OpAutoOcr` 同款空颜色门面（此前空颜色直转 `OcrAutoColor*` → 全背景二值图恒空）；`OpAutoOcrEx` 空颜色转发 `OpOcrEx`，两种分支坐标串格式不同，头文件注释已标明。
- **docs(OCR) 颜色容差场景化结论**（`4d04e7e`/`d7e07e1`/`962c3d8`/`e84514b`）：58 张游戏实拍批次实测默认 0x60 仅 5% 合格、双色枚举 58/58 全对；`api_llm.md/json`、`api_reference.html` 同步容差措辞与空颜色门面语义；大模型对接示例补 agnes 文本模型清单核对结论。
- **fix(color) `str2color` 短段/非法段静默错解析加固**（`edaba15`）：`Color.h` 新增 `try_str2color` 宽/窄两版，只接受恰好 6 位 hex（容忍首尾空白与小写），空串视为零颜色，其余拒绝并置 000000；`ImageSearchService.cpp` 四处调用点（`prepare_find_pic`/`str2colordfs`/`str2colors` 等）切到 try 版 + `setlog` 报错，文案指明正确写法并落 `__op.log`。旧 `str2color` 改为委托调用，保持兼容。
- **test/smoke 沉淀**：新增 gtest 2 条（12 项解析判据 + 非法偏色段行为级对拍），`ImageColorTest` 全套 92 条通过；`tests/smoke/` 新增 `smoke_dll.py`（18 项无头冒烟）/`ocr_batch_score.py`/`README.md`，替代早年丢失的 GuiSmoke。
- **双架构重建**：`op_c_api_x64` = `ac9be6b1823a`、`op_x64` = `85ca96a1c1d8`、`op_c_api_x86` = `223e35cabcfd`、`op_x86` = `3bb6b6f7b5b6`（10-17 09:01~09:10）。

**2026-11-09 补记（发布件收口）**：复盘发现上批"已同步 OPTool 四副本 + GMPLUG"只覆盖 C API 门面的部分目录——`bin/x64`、`bindings/python/op/bin/x64`、`optool_verify/.../Dll` 三处门面仍是旧版，且 `op_x64.dll`/`op_x86.dll` **全链无一处**等于 10-17 源产物（OPTool/GMAJ 停留在 10-14 版）。按 `_sync_release_b2.py` + `sync_extra_copies.py` 全量重同步，8 处主目标 + 2 处运行时目录逐处 sha1 复核 **DRIFT_COUNT=0**；旧版本按 sha1 去重备份于 `workbench/backup_20261109_dll/`（10 个唯一版本 + 清单）。发布目录 `bin/x64/op_c_api_x64.dll` 跑 `smoke_dll.py` **18/18 通过**（含非法偏色段写 `__op.log` 的加固钉死项；Pillow 临时装于 `workbench/_pydeps`，未污染全局 Python）。

**全量回归（2026-11-09 补跑，两轮 A/B 同结论）**：`scripts/probes/run_optest.py` 全量 **479 项 / 477 过 / 1 SKIP / 1 FAILED**，两轮 113.4s / 111.4s，结果逐字一致。SKIP 为 `IntegrationTest.BindUnbindFurMarkIfPresent`（本机无 FurMark，既有）。FAILED 为 `WindowStateTest.LayoutWindowsCascadeStepsWindows`：窗口 0 停在默认 (100,100)、期望 (200,200)（差 100），窗口 1/2 位置正确。**不是随机 flake**——两轮全量稳定复现，但隔离单跑 3/3 通过、`WindowStateTest.*` 整套 17/17 通过 ⇒ 全量上下文的测试隔离/窗口位置异步生效问题，非本批代码回归（本轮零 C++ 改动，二进制仍是 10-17 09:03 产物）。
- **定位**：`WindowLayout.cpp::Apply()` 在 `anchor_mode=0`（窗口外框）分支只校验尺寸（`MatchesTargetSize`），**不校验位置**；`SetWindowPos` 返回成功但位置未生效时函数仍返 1，测试直到 `GetWindowRect` 才翻红。只有 `anchor_mode=Client` 分支有 `MatchesTargetClientRect` 位置校验。
- **处置（够用为主，本轮不改代码）**：记为**已知全量上下文失败项**，与 VK133 / WGC / DownCpu 并列，回归判据继续只比对 FAILED 集合。下轮若要消红灯，最小方案二选一：①测试侧 `LayoutWindows` 后跑一次消息泵 / 等位置生效再断言；②库侧 `Apply()` 的 Window 分支补 `GetWindowRect` 位置校验，让"未移动"不再被报成功。两者都需重新构建 + 重同步全链，另开一轮。**→ 2026-11-09 更正：第三十四批已按方案②修复；根因是库「假成功」而非测试隔离，本条处置作废。**
- 产物：`workbench/_last_optest.txt`（第二轮全量）、`workbench/_optest_full_20261109.txt`（第一轮备份）。`tests/smoke/smoke_dll.py` 18/18 通过。

### 2026-10-16 第三十二批（feat(bind)：ctypes 绑定补齐 55 方法 → 310/310 全覆盖）

兑现第三十批遗留"bindings/python 落后 libop.h 68 个函数"：`op/_ffi.py` 补 46 条 C 导出
签名（含漏登记的 OpSortPosDistance/OpFindNearestFeasiblePoint 两条），`op/api.py` 补 55
个方法包装，新增 File system / QR code / JSON / HTTP 四个分区；`_PY_SNAKE_SPECIAL` 收录
手写命名 17 条实际映射（set_astar_map/unbind_window/xbutton1_click/hwheel/autoocr/
decode_qrcode 等），手册 `in_ctypes_binding` 标注与覆盖率核对统一走该表。

- **ctypes 覆盖 242→310/310**：HTML 橙色"未覆盖"标注清零，api_llm.json 逐函数
  `in_ctypes_binding: true`。注解覆盖仍 100%（1177/1177）。
- **chore(test) 同步门禁补 ctypes 拦截**：`check_swig_sync.py` 新增第二段——
  libop.h 方法提取从 void-only 正则（304，漏 long/指针/string 返回的 6 个）升级为
  全返回型（310，含 JsonIsValid/SetOcrEngine/Ver），swig 三段与 ctypes 段共用该
  集合；api.py 缺任一期望方法即漂移退出（run_tests.ps1 既有 exit 4 拦下），
  多出的公开方法（close/handle、C 层废弃别名包装）只 WARN 不拦截。
  命名特殊表 `_PY_SNAKE_SPECIAL` 与 gen_api_reference.py 保持一致（两处同步改）。
- **chore(release) 打 stable-2 标签 + 冷备份**：`v2026.10.16-stable-2`（op→9c3629e，
  OPTool 无新提交同点续标），备份 `backup/2026-10-16_stable_3`——manifest 47 项
  sha1 校验通过，op-repo.bundle `git bundle verify` 完整历史可用。
- **收尾验证：全量回归 477 项 474 过**（0 实质失败）——首轮 2 个失败
  （WgcTest.NormalDxgiFirstCaptureAfterBindUsesFreshFrame /
  CaptureModeTest.DownCpuAddsDelayAfterEachCapture）单跑重试全过，与第三十批记录
  一致确认为既有环境 flake（WGC 本机偶发不稳 + 时序用例受并行负载干扰）；
  1 项跳过（BindUnbindFurMarkIfPresent，本机无 FurMark）；同步门禁新 ctypes 段
  在回归入口实测拦截生效、全绿。
- **真机抽验（bin/x64/op_c_api_x64.dll，ctypes 路径）**：Md5/Sha1/Base64 与标准值一致；
  JSON 族 11 函数（valid/str/num/bool/size/keys/set×3/append/delete）行为全对；
  文件族 write/read/exists/size/name flag0~3/copy/folder 全对；get_window_scale 真实
  hwnd 返回 "1.50"；ocr_warmup 触发懒加载成功（keys=6623 全字典）。
- **两处刻意设计**：`json_is_valid` 返回 0 是正常答案，改用 `_call_int` 不抛异常；
  `sort_pos_distance`/`get_file_list` 初始探针疑失败，经与 pyop 同参对照确认为
  DLL 既有行为（t=0 空串、wildcard 需 "*.txt" 语法），绑定层如实透传。
- **无二进制改动**（纯绑定层+生成器），全量回归不必重跑。

### 2026-10-16 第三十一批（docs(api)：颜色/DPI/OCR 全局约定实证落地）

无新增导出（仍为 316）。本批把源码实证的三项全局约定写入手册，消除"实际行为 vs
文档"的最后灰区（此前用户口头确认"都更新吧"的三项结论）。**无二进制改动，注解
覆盖保持 100%（1177/1177），total 310 不变**。

- **docs(api) 颜色格式全局一致**：PARAM_DOCS `color` 全局注解补实证结论——全库
  统一 RGB hex `RRGGBB`，解析收敛于单一入口 `color_t::str2color`（找色/多点找色/
  找图透明色/OCR 二值化背景色/Draw 标注同入口，`GetColor` 输出闭环一致）；唯一
  例外 `CvInRange` 的 lower/upper 按 `color_space` 参数声明的通道序（BGR/HSV/gray），
  属参数化设计非不一致。
- **docs(api) DPI 感知策略**：`GetDPI`/`GetWindowScale` 补函数级注解——前者为进程级
  系统值（System-DPI 感知，主显示器，本机 144=150%），后者为窗口级实际缩放
  （GetDpiForWindow→Monitor→96 三级退化，两位小数）；多屏混合 DPI 时两者可不同
  （设计如此）。大模型 JSON 的 meta.usage.note 与 HTML 排错区同补两条操作要点：
  ①坐标全物理像素，坐标操作前先建 Op 实例（首个 Op 构造时一次性提升 DPI 感知）；
  ②混合 DPI 多屏用 GetWindowScale 实测自行换算。
- **docs(api) OCR 引擎免配置**：`SetOcrEngine` 注解补"懒加载免配置"——首次
  Ocr/AutoOcr/OcrWarmup 任一即自动 init 内置 OnnxOcrEngine，字典内嵌 DLL
  （PP-OCRv4 全量）；白名单 `--charset` 默认不设=全字典识别，仅形近误识场景按需
  收窄（缺字符静默吞字警告已有）。

### 2026-10-16 第三十批（feat(bind)：swig/python 绑定补齐 + CMake 探测修复）

无新增导出（仍为 316）。本批兑现上批遗留"swig/python 绑定待补"：绑定层从
10-15 14:15 后**漂移 53 个方法**（JSON 族 11 / HTTP 族 3 / 文件系统 / Draw /
QR / 算法辅助 / 进程内存等全部批次），pip 包 `op-plugins` 静默缺 API 达一天。
**收尾验证：全量回归 441/441 通过（0 失败）**；首轮跑出的 WGC 套件 5 失败 +
MouseKey/Clipboard 2 失败经单跑重试与历史记录比对，确认为既有环境 flake
（WGC 捕获本机偶发不稳、MouseKey 物理鼠标态依赖、剪贴板竞态），与本批无关。

- **docs(api) Python 对照使用**：手册（HTML/JSON）每函数新增
  `python_example`（pyop 主路径，含返回值注释，310 全覆盖，真机抽验
  可执行）+ `python_ctypes_name`/`in_ctypes_binding`（缩写感知 snake 换算
  与 bindings/python 全量核对：242 覆盖/68 未覆盖如实标注，HTML 未覆盖标橙）。
  速览区改 pyop/ctypes 双路径。**暴露 bindings/python 落后 libop.h 68 个
  函数（近三批新增），补齐列入待办**。
- **docs(api) 明确性审计归零**：系统性审计 api_llm.json vs libop.h——
  结构完整性无问题（310/310 全覆盖，SAL 方向解析正确，抽查 EnumWindow/
  ClientToScreen/GetClientRect 的 tool_schema 与真身逐一对上）；真实缺口在
  明确性：64 函数无描述、53 参数无注解。补 FN_DESC 兜底表（语义经 op.idl/
  源码逐条核对）+ PARAM_DOCS 尾部批次注解，**注解覆盖率 100%（1177/1177），
  五项终检（无描述/无注解/返回无语义/schema 缺入参/裸类型残留）全零**。
  抽验 Md5(abc)/GetFileName flag0~3/PointInPolygon/SortPosDistance 真实行为
  与文档一致。tag 移至 22d14d2，冷备份随之刷新（2026-10-16_stable_2，47 项校验通过）。
- **fix(docs)**: API 目录补收 `Ver`——`parse_header` 原只认 void/long 返回型，
  `std::wstring Ver()` 漏收（309→310）。**function-calling 真机闭环验证暴露**：
  api_llm.json 的 6 工具子集驱动 agnes-2.5-flash 三轮自主决策，pyop 实机执行
  Ver=5.2.0 / 屏宽 3840 / 随机数 / JSON 校验取值全对；HTTP 步模型传字面量
  `${OP_LLM_KEY}` 被服务端拒——OP 侧按文档语义返回 ret=0+错误体，闭环本身成立。
  探针用完即删，key 不落仓库。
- **chore(test)**: 回归脚本前置绑定同步门禁——`run_tests.ps1` 跑 op_test 前先跑
  `check_swig_sync.py`，漂移 exit 4 拦下；python 探测三级兜底（PATH shim 实测可执行 /
  py 启动器 / 常见安装位），全失效才降级警告。踩坑记录：PS 数组 `$a[1..0]` 是降序取值
  （得 $null+$a[0]）、原生 stderr 在 Stop 偏好下直接抛异常、ps1 编辑后必须保留 BOM。
- **docs(api)**: 新增大模型 function-calling 版 API 目录——`gen_api_reference.py`
  同步产出 `docs/api_llm.json`（310 接口分组，每函数带 OpenAI/Anthropic 通用
  tool_schema，出参聚成返回值不入 properties）+ `docs/api_llm.md`（21KB 紧凑速查，
  适合整体塞上下文）。JSON 族 11 + HTTP 族 3 参数语义全补齐（大模型对接主通道），
  注解覆盖率 94.0→95.8%。接口面变更后重跑脚本三产物一并刷新。
- **docs(llm)**: function-calling 进阶章节写入大模型对接示例（三段式可抄代码 +
  OpenAI 包装层 400 坑 + 工具子集裁剪建议），示例逐字实跑通过；INDEX 摘要同步。
- **chore(tool)**: swig 装机走 `pip install "swig==4.4.1"`（pip 自带 Windows
  二进制）。本机踩坑记录：winget 的 msstore 源连不上、sourceforge 直链
  16KB/120s 级慢、清华/USTC 镜像无 swig 目录、GitHub API 拉不到资产——pip 是唯一可靠源。
- **fix(cmake)**: `build_swig_py` 探测块原本在 `project()` 之前，NMake 生成器下
  `_op_target_is_64bit` 恒 FALSE（位数信号未就绪），x64 被误判 x86 → pyop 永不编。
  整块移到 project() 之后的位数重判（第 169 行）之后。这也是 minhook 当初同款坑，
  修过 minhook 没修到 swig 块。
- **feat(bind)**: swig 4.4.1 重新生成 `op_wrap.cxx`/`pyop.py`/`_binding.py`，
  `check_swig_sync.py` 四层全绿（304 方法全覆盖，pyop def 330 / wrapper 324）。
  x64 实编 `_pyop.pyd`（链本机 Python 3.12，PYTHON64_ROOT 显式指定防链错），
  install 落 `bin/x64`；真机 `import pyop` 通过：OpVer 5.2.0、JSON 族
  （JsonIsValid 真假样本行为正确）、HTTP 族符号齐、AutoOcr* 废弃别名与
  OcrAutoColor* 新名并存、连接失败路径返回 `['',0]` 解释器存活。
- **docs**: BUILD_GUIDE 新增 §3.1 Python 绑定（装机/再生成/自检/编译/批次流程五要素），
  "libop.h 变更必须同批带绑定产物"写入流程。
- 绑定重新生成 + `check_swig_sync.py` 零漂移，自本批起纳入批次验收流程。

### 2026-10-16 第二十九批（完整性维护批：x86 更新 + api_reference 重生成 + WaitKeyScanAll 修复）

无新增导出（仍为 316）。全量回归 442 ran / **441 PASS 0 FAILED**——套件自基线迭代以来
首次全绿（此前恒失败的 WaitKeyScanAll 已修，仅剩 DownCpu 时序 flake 本轮未复现）。

- **chore(x86)**: 重跑 `_wb_build_op_x86.py` 产线（需把 cmake 加入 PATH），
  op_x86.dll / op_c_api_x86.dll 从 9-30 断档追平到本批，dumpbin 核到 316 导出与
  x64 完全一致；bin/x64+新建 bin/x86 与 OPTool 交付目录全部刷新。
  x86 固有约束不变：ONNX Runtime 无 32 位包，内置 OCR/YOLO 按架构探测编译出
  （OP_HAS_ONNX=0），x86 走外挂模型路径。
- **docs(api)**: api_reference.html 重生成（落后 5 批 17 接口 → 309 条目全量覆盖
  第二十四~二十八批）。脚本 `scripts/gen_api_reference.py`，接口面变更后重跑，勿手改。
- **fix(test)**: WaitKeyScanAllWithWaitFindsKey 恒失败根因——非注入被吞，而是
  WaitKey(0) 语义是"返回调用瞬间第一个按下的键"（i=1..254 顺序扫），本机环境有
  滞留键 VK 133/179 常驻，调用瞬间立即命中返回，永远等不到 100ms 后的左键点击。
  修成轮询扫描窗口忽略无关命中只认 LBUTTON（点击窗口内扫描从 i=1 起必然先命中），
  生产语义不动。根因是诊断脚本实测确认的（点击窗口内左键可见、133/179 全程按下）。

遗留同前批：swig/python 与 Go 绑定待补（本机无 swig，需装）。

### 2026-10-16 第二十八批（P3 第二项：HTTP 小族 OpHttp* 3 接口，feat）

承接 OLA 对比 P3 批排期，新增 3 接口（Op → C API → COM idl 437-439 → 测试四层），
导出总数 313 → 316。**P3 清单按"体积小只留高必要性"原则收敛后，JSON 与 HTTP
为保留项，其余（热键监听/注册表/XML）砍掉**，本批收官 P3。
全量回归 442 ran / 439 PASS（失败为已实证基线：WaitKeyScanAll 恒失败、
DownCpuAddsDelay 时序 flake，非本批引入）。**真实大模型 API 实测通过**：
ctypes 走 op_c_api_x64.dll 对 agnes-2.5-flash 与 deepseek-flash 各发一次
chat/completions 并用 OpJsonGetString 取出回复（'pong' / reasoning+正文），
OpHttpPost + JSON 族闭环成立。

- **feat(op): HttpGet/HttpPost/HttpDownloadFile**：系统 WinHTTP 直连（零第三方
  依赖，HTTPS/TLS 与系统代理自动继承），请求/响应体 UTF-8；headers_json 为
  JSON 对象文本（复用本仓库 JSON 族解析器，设计自洽）。非 2xx 也返回响应体
  （错误 JSON 可见），传输失败空串。
- **feat(network): 新增 HttpRequest.h/.cpp**（与旧 HttpClient——ANSI 版、已移出
  构建的 OCR/YOLO 远程后端——完全独立，旧文件不动）。下载走原始字节流式落盘；
  超时四阶段同值（钳 1000-300000）。
- **实现坑**（已记入手册/注释）：(a) WinHttpQueryHeaders 带 WINHTTP_QUERY_FLAG_NUMBER
  时输出 DWORD 不是字符串，按 wchar 读会拿到乱码状态码导致下载必失败；
  (b) WinHTTP 四阶段超时对"已连接但服务器不吐首字节"的等待不生效（本机实测
  1000ms 超时配 4s 延迟服务器仍等满 4s），测试改用 TEST-NET 黑洞地址验证连接
  阶段超时，首字节限制写进手册"约定与限制"；(c) c_api 字符串返回共享
  string_result 缓冲——HTTP 返回值立刻接 JSON 族调用会被覆盖，测试侧先拷贝
  （对 C API 用户是通用已知约定）。
- **test**: http_request_test.cpp 新增 8 用例：进程内嵌 WinSock 回环 HTTP 服务器
  （127.0.0.1 动态端口，回显请求行/头/体供断言）。覆盖 GET 往返、自定义头透传
  （Authorization/X-Custom）、POST UTF-8 中文体 + Content-Type + JSON 族闭环取
  字段、非 2xx 带响应体、连接超时、64KB 二进制下载字节比对、非法输入（空
  URL/非法 headers/拒连）、空句柄契约。
- 空句柄生成器重跑：3 函数自动纳入。

遗留同前批：swig/python 与 Go 绑定待补（本机无 swig）。

### 2026-10-16 第二十七批（P3 第一批：JSON 族 OpJson* 11 接口，feat）

承接 OLA 对比 P3 批排期，新增 11 接口（Op → C API → COM idl 426-436 → 测试四层），
导出总数 302 → 313。全量回归 434 ran / 431 PASS（失败为已实证基线：
WaitKeyScanAll 恒失败、DownCpuAddsDelayAfterEachCapture 时序 flake 单独复跑通过，
非本批引入）。

- **feat(op): Json* 11 接口**（对齐 OLA JSON 模块用途，18 接口压到 11）：采用
  无句柄路径直取式设计——所有函数收 JSON 文本 + 路径（`a.b[0].c`，兼容 `a.b.0`，
  空路径=根），无需解析句柄与释放。OLA 的 JsonStringify/JsonFree/JsonGetArrayItem
  等被路径语义吸收。核心用途：给 OP 自身几十个 JSON 返回值接口（YOLO/CV/OCR/
  模块列表）补解析侧，脚本宿主无 JSON 库时调用链闭合。
- **feat(json): 新增 libop/json/JsonValue.h/.cpp**：自包含递归下降解析器 + DOM +
  序列化 + 路径导航，不引第三方库。对象保插入序、重复键原地覆盖；Number 统一
  double，整数无损时按整数输出（42.0 → 42）；\uXXXX 解析含代理对拼合（wchar_t
  16 位平台存 UTF-16 码元对）；深度上限 200 防栈溢出；序列化字符串复用
  internal::json::EscapeString（控制字符 \u00XX，兼容严格服务端）。
- **语义要点**：Set 系路径不存在自动创建中间对象/数组（Null 节点原地转型，
  数组越界 Null 填充），null/空输入文本视为空文档可从零构建；Append 元素经
  完整 JSON 校验；Delete 数组 erase 下标；GetSize 数组长度/对象键数，-1 非集合
  （空句柄按 null-handle 统一惯例返 0，两者分层）。写类失败一律返回空串。
- **test**: json_value_test.cpp 新增 8 用例：IsValid 正反（尾随内容/尾逗号/
  前导零/非法转义）、类型化路径直取（含 .0 兼容）、\u4e2d\u6587 + emoji 代理对
  往返、GetSize/GetKeys、Set 自动建路径 + 转义往返 + 整数序列化、Append 建数组
  + 非法元素拒收、Delete 键/元素/越界、空句柄 11 函数契约。
  **实现坑**：(a) ParsePath 段首 flush 遗漏——'.' 时必须先落盘当前键否则
  "user.name" 黏成 "username"；(b) gtest EXPECT_EQ 对 `const wchar_t*` 比的是
  指针不是内容，字符串断言一律 EXPECT_STREQ。
- 空句柄生成器重跑：11 函数自动纳入（走 call_string，失败值空串分类正确）。

遗留同前批：swig/python 与 Go 绑定待补（本机无 swig）。

### 2026-10-16 第二十六批（P2 #12：OCR 预热 OpOcrWarmup，feat）

承接 OLA 对比 P2 批排期，新增 1 接口（Op → C API → COM idl 425 → 测试四层），
OCR 系测试经显式 `-Filter "OcrWarmupTest.*"` 验证 2/2 PASS（run_tests.ps1
默认过滤 `-*Ocr*:-*OCR*:-*Yolo*`，须显式指定才执行）；全量回归 426 ran /
422 PASS（失败均为已实证的环境/时序 flake：WaitKeyScanAll、
DownCpuAddsDelay、WgcTest.NormalDxgiFirstCapture，单独复跑通过，非本批引入）。

- **feat(op): OcrWarmup**（OLA 无直接对等，属执行效率项）：触发 OCR 引擎懒
  加载 + 一次 16x16 纯白 BGRA 小图推理，消除首次真实调用时的模型加载延迟，
  适合 SetOcrEngine 之后、批量识别之前调用。走 lazy_engine 复用既有懒加载
  路径，幂等。
- **实现两坑**（已记入代码注释）：(a) 引擎 ocr() 的 bpp 参数是**每像素字节数**
  （1/3/4），不是位深——传 32 会被参数校验拒成 -1；(b) ocr() 返回值是识别
  **文本条数**不是布尔，0/正数都是成功，负数才是错误，warmup 按 `>= 0` 判成功。
- **test**: ocr_warmup_test.cpp 新增 2 用例：显式 SetOcrEngine("onnx") 后
  warmup 返回 1 且幂等；空句柄返回 0；经 `test_support::GetEnvString` 查
  OP_SKIP_OCR_TESTS 环境变量支持跳过。

遗留同前批：swig/python 与 Go 绑定待补（本机无 swig）。

### 2026-10-16 第二十五批（P2 #11：鼠标光标图像 OpGetCursorImage，feat）

承接 OLA 对比 P2 批排期，新增 1 接口（Op → C API → COM idl 424 → 测试四层），
全量回归 426 ran / 423 PASS（失败为基线环境 flake：WaitKeyScanAll、
DownCpuAddsDelayAfterEachCapture 时序 flake）。

- **feat(op): GetCursorImage**（欧拉 GetCursorImage 对等）：当前系统光标
  渲染为 32bpp BMP（top-down BGRA 含 alpha），Base64 输出——文本安全，
  COM/python 绑定免 SAFEARRAY。光标不可见/无桌面会话返回空串；宽高/热点
  等元数据继续用 GetCursorShape 配套取。
- **refactor(input)**: CursorShape.cpp 抽出 render_cursor_bgra 渲染核心
  （CopyIcon → GetIconInfo → 32bpp DIB → DrawIconEx → BGRA），FromCursor
  （哈希路径）与新增 cursor_image::FromSystem（BMP 路径）共用；新增
  wrap_bgra_as_bmp 序列化。单色光标（掩码高度=2x）与非单色走同一渲染。
- **test**: cursor_image_test.cpp 新增 2 用例：Base64 解码后按固定偏移解析
  BMP 头（魔数/偏移/尺寸/32bpp/top-down/像素区长度），宽高与
  GetCursorShape 元数据交叉验证；空句柄返回空串。无桌面会话允许 SKIP。
  实现坑：测试侧 #pragma pack(1) 结构体在本编译单元未生效（sizeof 与
  BMP 实际布局不符），改用偏移手工解析，不依赖打包指令。

遗留同前批：swig/python 与 Go 绑定待补（本机无 swig）。

### 2026-10-16 第二十四批（P2 #8：卡屏检测 OpIsDisplayDead，feat）

承接 OLA 对比 P2 批排期，新增 1 接口（Op → C API → COM idl 423 → 测试四层），
全量回归 424 ran / 421 PASS（失败为基线环境 flake：WaitKeyScanAll；
DownCpuAddsDelayAfterEachCapture 为时序 flake，单独复跑通过）。

- **feat(op): IsDisplayDead**（欧拉同名对等）：复用 with_captured_region 截图链，
  对区域连续 check_times 次截图（间隔 interval_ms）做 FNV-1a 64 帧哈希比对，
  全同=卡死 1、任一帧变化=存活 0、截图失败保守返回 0。次数默认 3（钳 2-20），
  间隔默认 500ms（钳 50-10000）。
- **test**: display_dead_test.cpp 新增 3 用例。关键设计：IsDisplayDead 内部
  Sleep 期间主线程无法泵消息，动画对照窗口必须建在**专用工作线程**跑消息循环
  （WM_TIMER 每 120ms 换色 + WM_PAINT 重绘都在工作线程完成）；静态用例加
  300ms 首帧绘制等待——否则首帧是未绘制黑底、后续帧才是红色，帧间哈希不一致
  被误判存活（全量回归高负载下实证）。另修正一处测试预期：未绑定不报错，
  按 check_bind 既有约定静默回退桌面截图，返回 1 属正确行为。

遗留同前批：swig/python 与 Go 绑定待补（本机无 swig）。

### 2026-10-15 第二十三批（P2：图像变换 OpCvRotate/OpCvFlip，feat）

承接 OLA 对比 P2 批排期 #7，新增 2 接口（Op → C API → COM idl 421-422 →
测试四层），全量回归 421 ran / 419 PASS（唯一失败为基线环境 flake
MouseKeyTest.WaitKeyScanAllWithWaitFindsKey；MouseTrajectoryJitterBendsPath
在全量并发下偶发时序 flake，单独复跑 48/48 通过）。

- **feat(op): CvRotate**（欧拉 Rotate 对等）：角度制、正角逆时针。
  归一化到 [0,360) 后 90 的倍数走 cv::rotate 无损路径（无插值无白边，
  旋转模板找图场景保真）；任意角按 RotatedRect 外接矩形扩画布 +
  warpAffine BORDER_CONSTANT 白边（黑边会干扰找图匹配）。helper 落
  opcv::helpers::rotateImage（OpenCvHelpers），opcv::Rotate 转发。
- **feat(op): CvFlip**（欧拉 Flip 对等）：mode 0 上下（绕 x 轴）/ 1 左右
  （绕 y 轴）/ 2 双向（flipCode -1，=旋转 180°），其余 mode 返回失败。
- **test**: cv_transform_test.cpp 新增 3 用例：4x2 非对称四角彩图（红绿蓝黄
  互异）像素级断言——三种 flip 的角映射、90°/180°/360° 尺寸互换与角
  落映射、45° 任意角扩画布面积严格增大、非法 mode/非法源文件返回 0。
  两处断言修正属测试自身预期错误（逆时针 90° 的 TR→左上而非右上；
  扁平图 45° 单维因外接矩形截断可不减），实现行为经 OpenCV 语义核对无误。

遗留同前批：swig/python 与 Go 绑定待补（本机无 swig）。

### 2026-10-15 第二十二批（P2：内存三件套 + 模块列表，feat）

承接 OLA 对比 P2 批排期 #6，新增 4 接口（Op → C API → COM idl 417-420 →
测试四层），全量回归 418 ran / 416 PASS（唯一失败为基线环境 flake
MouseKeyTest.WaitKeyScanAllWithWaitFindsKey，BindUnbindFurMark 因无测试
目标跳过）。

- **feat(op): GetModuleSize**（欧拉同名对等）：psapi EnumProcessModules
  按基名大小写不敏感匹配（GetModuleBaseNameW），GetModuleInformation 取
  SizeOfImage；失败/未找到返回 0。本地走 GetCurrentProcess 伪句柄，远程
  复用 BlackBone Attach 句柄（PROCESS_ALL_ACCESS）。
- **feat(op): GetModuleInfoList**（欧拉同名对等）：模块列表 JSON
  {"ok":1,"modules":[{"name","path","base":"HEX","size"}...]}，name/path
  经 internal::json::EscapeString 转义。
- **feat(op): VirtualProtectEx / VirtualAllocEx**（欧拉同名对等）：
  address 复用 str2address 表达式（十六进制/四则/<module>/多级指针），
  alloc_type/protect 传 0 用默认 MEM_COMMIT|MEM_RESERVE / PAGE_READWRITE。
  psapi 以 pragma comment 补链（共享 onnx 分支 CMake 不链系统库，同
  OpCrypto 先例）。
- **test**: memory_ext_test.cpp 新增 3 用例，全部走本进程闭环（无需
  外部目标进程）：模块大小自身 exe 断言 + 缺失模块返回 0；模块列表
  JSON 含自身；分配→写读→改保护(NOACCESS 读失败)→改回→读恢复全链路。
  用例坑（同第二十一批 Base64）：c_api 字符串返回共用 string_result
  缓冲，OpVirtualAllocEx 的返回地址必须先拷贝再喂给 call_string 系
  （OpReadData 会 clear 缓冲），否则读的是空地址。
- **fix(gen)**: gen_c_api_null_handle_test.py 的 JSON 分类原用定长 700
  字符窗口扫描，相邻短函数插入会把别家的 call_json_string 误算进来
  （本次实证 OpGetModuleInfoList 插入后 OpGetModuleBaseAddr 被误判、
  空句柄测试假失败）；改为花括号配对截取本函数体再判断。空句柄生成物
  重跑覆盖 4 新接口（297 声明）。

遗留同前批：swig/python 与 Go 绑定待补（本机无 swig）。

### 2026-10-15 第二十一批（P2：摘要/编码三件套 + 屏幕绘制最小组，feat）

承接 OLA 对比的 P2 批排期，新增 9 接口（Op → C API → COM idl 408-416 →
测试四层），全量回归 415 ran / 413 PASS（唯一失败为基线环境 flake
MouseKeyTest.WaitKeyScanAllWithWaitFindsKey，BindUnbindFurMark 因无测试
目标跳过）。

- **feat(op): Md5 / Sha1**（欧拉同名对等）：输入宽串按 UTF-8 编码后走
  WinCrypt（advapi32），输出小写 hex（32/40 字符），空输入返回空串。
  实现坑：HP_HASHSIZE 查询在本机 Win11 CSP 上对小缓冲直接返回
  ERROR_MORE_DATA(234)，digest 长度改用算法常量（16/20），不再查询。
- **feat(op): Base64Encode / Base64Decode**（欧拉同名对等）：UTF-8 字节流
  编码（CRYPT_STRING_BASE64|NOCRLF）；解码两段式 CryptStringToBinaryW +
  BASE64_ANY（容忍空白，非法串返回空串）。实现坑：CryptBinaryToStringW
  各版本 len 是否含 NUL 不一致，统一按返回 len resize 后从尾剥 '\0'
  （'=' 是有效字符不能误删）。
- **feat(op): DrawRect / DrawLine / DrawText / DrawClear / DrawSetVisible**
  （欧拉屏幕绘制对等）：进程级单例 DrawOverlay，专用 detached 线程建
  全屏分层窗口（WS_EX_LAYERED|TRANSPARENT|TOPMOST|NOACTIVATE|TOOLWINDOW），
  GDI+ 渲到 32bpp ARGB Bitmap → LockBits 拷 top-down DIB →
  UpdateLayeredWindow(ULW_ALPHA) 合成；穿透点击、置顶，图元 vector+mutex，
  变更 PostMessage(WM_APP+71) 才触发重绘（非高帧率设计）。颜色只收
  "RRGGBB"（与找色同格式），非法颜色返回 0。首次调用惰性建窗，工作线程
  经 ready_event_（manual-reset，ensure_started 侧 WaitForSingleObject 5s）
  同步，所有出口（含失败路径）都 SetEvent，修掉启动竞态。
  实现坑：UNICODE 下 DrawText 宏变 DrawTextW，libop.h / op_c_api.cpp /
  OpAutomation.h 三处 #undef（同 CopyFile 先例）；libop 目标未定义
  UNICODE，OpDraw.cpp 定义处不用 undef。
- **test**: crypto_draw_test.cpp 新增 4 用例（MD5/SHA1 已知向量含 RFC 1321 /
  FIPS 测试组、Base64 往返+非法串+中文 UTF-8 保真；overlay 隐藏模式验证
  命令返回值与非法颜色拒绝，无桌面会话允许 SKIP）。空句柄生成物重跑覆盖
  9 新接口（293 声明）。
  用例坑：c_api 字符串返回值共用 string_result 缓冲（有效至下一次字符串
  调用），跨调用使用必须先拷贝——测试曾直接把 Encode 返回指针喂给
  Decode，clear() 把输入清空导致假失败。

遗留同前批：swig/python 与 Go 绑定待补（本机无 swig）。

### 2026-10-15 第二十批·补（AStarFindPathWay 建图复用，perf）

O3 落地：`astar_segment` 拆为 build_astar + astar_segment_on，多点途经寻路
由"每段 set_map_grid 整表拷贝障碍网格"（N 段 = N 次拷贝 + N 份堆分配）改为
整条只建图一次、逐段复用同一 AStar 实例（findpath 只读 `_walls`，逐段
g_score/parents 本为局部分配，复用安全）。单段 AStarFindPathBM 行为不变。
回归 411 ran / 409 PASS。

### 2026-10-15 第二十批（算法/系统补充：可行点吸附 + 坐标排序 + 调试权限 + 错误文本，feat）

承接第十九批的欧拉算法/综合功能复查结论，新增 4 接口（Op → C API → COM
idl 404-407 → 测试四层），另落地两处综合模块优化。全量回归 411 ran / 409
PASS（唯一失败为基线环境 flake MouseKeyTest.WaitKeyScanAllWithWaitFindsKey）。

- **feat(op): FindNearestFeasiblePoint**（欧拉同名对等）：目标点落障碍格时
  从该格四方向 BFS 扩散吸附最近可走格（曼哈顿最近，首遇即返），界外起点
  钳到界内最近边；游戏里目标被怪/障碍挡住时先吸附再寻路，成功率大幅提升。
  网格已在内存，新增 pathtools::nearest_unblocked（PathTools.h）。
- **feat(op): SortPosDistance**：坐标项按与基准点距离平方升序（stable_sort，
  等距保序），格式与 FindNearestPos 相同（type 1 无 name / 0 带 name）。
- **feat(op): EnableDebugPrivilege**：AdjustTokenPrivileges 启用
  SeDebugPrivilege，内存模块读高权限进程的前置自救；部分生效用
  ERROR_NOT_ALL_ASSIGNED 区分。
- **feat(op): GetLastErrorString**：FormatMessageW 取当前线程错误码文本
  （方法首语句先捕获 GetLastError，去尾随换行）。
- **perf(op): FindNearestPos 去 wregex（O1）**：原实现每次调用构造
  std::wregex + regex_replace 仅为逗号换空格；改单次扫描 split + swscanf，
  顺带修掉 (-1,-1) 最近点被哨兵值吞掉的边角。SortPosDistance 与
  FindNearestPos 共用 parse_pos_items。
- **fix(op): OpRuntime 随机引擎 thread_local 化（O2）**：公开随机 API
  进程级共享 mt19937 有跨线程数据竞争，对齐 Utils::thread_rng 口径。
- **test**: algorithm_test.cpp 新增 4 用例（吸附/排序/调试权限可调用/
  错误文本往返）；空句柄生成物重跑覆盖 4 新接口。

遗留同第十九批：swig/python 与 Go 绑定待补。

### 2026-10-15 第十九批（P1 功能落地：文件模块 + 组合键 + 窗口 DPI + 进程终止 + 二维码，feat）

按 `docs/2026-10/OP_vs_OLA全模块对比_20261015.md` 的 P1 建议，对照 OLA
常用子集新增 19 个接口，Op 类 → C API → COM（idl）→ 测试四层全落地，
全部经构建与全量回归（407 ran / 405 PASS，唯一失败为基线环境 flake
MouseKeyTest.WaitKeyScanAllWithWaitFindsKey）。

- **feat(op): 文件模块 12 接口（F1，新文件 OpFile.cpp）**：
  FileExists / CreateFolder（多级递归，已存在视为成功）/ DeleteFolder（递归
  删树）/ GetFileList（全路径 `|` 分隔，空通配符 = `*`）/ CopyFile / MoveFile /
  DeleteFile / GetFileSize（int64 出参）/ ReadFileString（UTF-8 剔 BOM）/
  WriteStringToFile（UTF-8 带 BOM 覆盖写）/ GetFileName（flag 0 全名/1 主名/
  2 扩展/3 目录）/ ToAbsolutePath。新增共享头 `libop/ipc/ProcessTree.h`。
- **feat(op): KeyPressHotkey 组合键（F2）**：`"ctrl+alt+a"` 式组合串，
  修饰键解析去重、字符自带 shift 态（如 `!`）并入修饰集，复用 key_combo_press。
- **feat(op): GetWindowScale 窗口 DPI 缩放（F3）**：GetDpiForWindow 直取，
  退化 Shcore.dll 动态加载 GetDpiForMonitor，返回 `"%.2f"` 字符串。
- **feat(op): TerminateProcess / TerminateProcessTree（F4）**：OpenProcess
  (TERMINATE|SYNCHRONIZE) + TerminateProcess + 等 1s；树杀复用
  `op::proctree::terminate_process_tree`（Pipe.cpp 本地副本已收编为共享头），
  以进程不可再打开判定成功。
- **feat(opencv): 二维码 Decode/Create（F5）**：DecodeQRCode（区域截图链 +
  QRCodeDetector::detectAndDecode）/ DecodeQRCodeFromFile（filesystem 路径
  同 loadImageFromFile 口径）/ CreateQRCode（QRCodeEncoder → INTER_NEAREST
  缩放到指定边长，<=0 用 256 → imwrite PNG）。
- **fix(Windows 宏冲突)**：CopyFile/MoveFile/DeleteFile 宏会把
  `Op::CopyFile` 声明、IOpAutomation 纯虚与 C API 调用点改写为 *W 后缀
  （C2039/C2259 连锁）；随 FindWindow 先例在 libop.h、OpAutomation.h、
  op_c_api.cpp 三处局部 `#undef`。
- **fix(opencv): OpenCV 5 头适配**——`encode` 改 OutputArray 两参形态；
  `createMatView` 在 `opcv::helpers` 命名空间。
- **test**: 新增 tests/file_api_test.cpp（FileApiTest 5 用例：目录增删/
  UTF-8 往返/拷贝移动删除+大小/通配遍历/路径解析）；空句柄测试生成物
  经 gen_c_api_null_handle_test.py 重跑覆盖 19 个新接口。
- **docs**: API 手册 261 → 280；对比文档 P1 表标注已落地。

遗留：swig/python 绑定（op.i/op_wrap.cxx/pyop）与 Go 绑定未同步——本机无
swig 二进制，C API 与 COM 完整，待有 swig 环境补齐。

### 2026-10-15 第十八批（algorithm/ 收官：A* 惰性删除 + 建图去逐像素除法，refactor）

逐模块分析与优化第 14 模块（algorithm/，逐模块专项收官弹），分析文档
`docs/2026-10/algorithm模块分析_20261015.md`。三个 header-only 530 行，
无 bug；本批两处效率项 + 一处同构收拢，测试网（tests/algorithm_test.cpp +
op_algorithm_windows_test.cpp）在位。

- **refactor(algorithm): AStar::findpath 惰性删除取代 closed[]（AL2）**：
  启发式（八方向等代价 + Chebyshev）是 consistent 的（每步 h 恰降 1 =
  代价 1），节点首次弹出即最优，队列残留旧条目按 `current.g > g_score[idx]`
  判陈旧跳过即可；邻接侧原 closed 检查由 `next_g >= g_score[next]` 天然
  涵盖。删一份 vector<bool> 辅助数组（64M 格上限时 8MB 分配+位清扫），
  辅助内存 3 份变 2 份。等价性论证写进代码注释。
- **refactor(algorithm): build_astar_map_from_bgra 消除逐像素整数除（AL1）**：
  `x / scale` 改"格内剩余列数"游标累进 + 行指针步进，1920×1080 图约省
  200 万次整数除（≈20-40ms，SetAStarMap 为同步用户 API）；y 侧原本已按行
  提升。x 非负时游标与除法逐点等价，scale>img_w 的 ceil 语义不变。
- **refactor(algorithm): set_map/set_map_grid 同构前导收拢（AL3）**：
  提 prepare_map（置尺寸/算 cells/判非法+失败清墙），set_map_grid 的
  blocked.size() 不匹配分支单独保留清墙语义。
- **回归**：构建零错误；全量 401 ran / 399 PASS / 1 FAILED（MouseKeyTest.
  WaitKeyScanAllWithWaitFindsKey 已知环境 flake）/ 1 SKIPPED（FurMark 缺席），
  algorithm 用例全绿；DLL 同步副本全部一致。净 +20 行（+43/-23，游标与
  归因注释开销大于所删行数）。

### 2026-10-15 第十七批（ipc/+network/ 清尾：Pipe 关闭清单去重，refactor）

逐模块分析与优化第 13 模块（ipc/ + network/，逐模块专项收尾弹），分析文档
`docs/2026-10/ipc_network模块分析_20261015.md`。两模块合计 816 行，无 bug、
无效率热点；network/ 369 行为 2026-09-18 决策（OCR/YOLO 不走 HTTP 远程后端）
有意保留的死代码，不动。

- **refactor(ipc): Pipe::close 收尾关闭清单去重（IN1）**：`_hwrite2`/`_hread2`
  在 close() 开头已关（含 open 失败路径 -4 的兜底职责），收尾扫荡再关两行
  纯属幂等冗余，删除并留归因注释（失败路径 -2/-3 的 `_hwrite` 靠收尾扫荡，
  必须保留）。净 -2 行代码 +4 行注释。
- **不做**：IN2（Pipe 六枚裸句柄 unique_handle 化，-25 行但动句柄生命周期/
  继承正确性路径，唯一使用方为跑外部命令的冷路径，性价比不如不动）。
- **回归**：构建零错误；全量 401 ran / 399 PASS / 1 FAILED（MouseKeyTest.
  WaitKeyScanAllWithWaitFindsKey 已知环境 flake）/ 1 SKIPPED（FurMark 缺席）；
  DLL 同步副本全部一致。

### 2026-10-15 第十六批（com/+c_api/ 门面：GetScreenDataBmp x86 空指针校验修复，fix）

逐模块分析与优化第 12 模块（com/ + c_api/），分析文档
`docs/2026-10/com_c_api模块分析_20261015.md`。门面层整体已是薄封装
（c_api 217/227 走 call_* 骨架，COM 出参封送已外移 ComVariant.h 并挂测试），
清单仅一项真 bug，CB2/CB3（宏化 83 处字符串出参 / 四处手写 try 收拢）经
评估损可检索性、收益中性，按用户裁定跳过。

- **fix(com): GetScreenDataBmp 空指针校验移出 OP64 分支（CB1）**：校验原先
  只在 `#if OP64` 里，x86 分支直接写 `data->vt`——32 位下调用方传 null
  VARIANT* 即在目标进程 AV（x86 DLL 为实际发布产物）。移到条件编译之前，
  与 GetScreenData 对齐；非空路径逐字节不变。
- **回归**：构建零错误（x64）；全量 401 ran / 399 PASS / 1 FAILED（MouseKeyTest.
  WaitKeyScanAllWithWaitFindsKey 已知环境 flake）/ 1 SKIPPED（FurMark 缺席）；
  DLL 同步副本全部一致。x86 ninja 目标因工具链路径失效未能重跑，改动仅移动
  既有校验语句、arch 分支函数体未动，无语法风险（分析文档已如实记录）。
  净 +3 行。

### 2026-10-15 第十五批（hook 注入引擎：热路径缓存+RPC骨架收拢+共享帧写入统一+D3D12设备失效，refactor/fix）

逐模块分析与优化第 11 模块（hook），分析文档
`docs/2026-10/hook模块分析_20261015.md`。本模块代码运行在目标进程内，
改动按"语义可证明等价 / 成功结果缓存"标准实施。

- **refactor(hook): 设备种类缓存（HK1）**：hkGetDeviceState/hkGetDeviceData
  热路径原先每帧走一次 GetDeviceInfo（COM 虚调用 + 字符串拷贝），改为 8 槽
  round-robin 指针→种类缓存（mutex 保护，release 时清空）。清单原述的 vtable
  优先方案经分析否决（mouse/keyboard 设备 vtable 很可能相同，hook_dinput 的
  按 vtable 去重分支为证）；残余风险（设备地址复用误命中）已写入代码注释。
- **refactor(hook): InputHookClient 五处 RPC 骨架收拢（HK2）**：提
  `attach_target` + `call_hook_export` 公共骨架，call_release_input_hook /
  call_set_input_lock / call_set_input_attr / call_cursor_shape 四处收拢。
  call_ping_hook 例外保留（导出存在但返回 0 与导出不存在需区分）。
- **refactor(hook): gl_capture/egl_capture 合并（HK3）**：收为
  `gl_capture_common(slots, dll, tag)`，两路各留一行转发；删除 egl 路径
  一段 misplaced 的 DEBUG_HOOK 死块。
- **refactor+fix(hook): 写共享帧收拢为 SharedFrameWriter RAII（HK4）**：
  五后端重复块收为一次构造 + prepare() 调用 + 析构解锁；**行为统一**：
  d3d9/10/12 打开共享内存失败从静默跳过改为记日志+关捕获（对齐多数派策略）。
  原 helper 保留（测试在用）。
- **fix(hook): D3D12Capture 设备变化失效重建（HK5）**：缓存 device，指针变化
  时整套 Reset copyQueue/fence/commandAllocator/readbackResource（对齐 D3D11
  N1 已论证的 TDR/换卡场景，防跨设备命令提交静默错帧）。
- **refactor(hook): 键态/鼠标态微合并（HK6）**：hkGetKeyState/hkGetAsyncKeyState
  收为 key_state_with_mirror 一行转发；fill_mouse_state 双分支合并为
  DIMOUSESTATE2 + min(size, sizeof) memcpy。
- **回归**：构建零错误；全量 401 ran / 399 PASS / 1 FAILED（MouseKeyTest.
  WaitKeyScanAllWithWaitFindsKey 已知环境 flake）/ 1 SKIPPED（FurMark 缺席）；
  DLL 同步副本全部一致。代码净 +52 行（+297/-245，新增缓存与 RAII 类的一次性
  结构开销，消除五处写帧块/五处 RPC 骨架/整份 gl-egl 重复）。

### 2026-10-15 第十四批（opencv 找图引擎：同构代码收拢 ×4，refactor）

逐模块分析与优化第 10 模块（opencv），分析文档
`docs/2026-10/opencv模块分析_20261015.md`。

- **refactor(opencv): gray 前导 ×4 收拢 + 三处并行 worker 统一 + 删冗余
  缩放探测重载 + 细化双份合并**（CV1-CV4）
  CV1 MatchTemplate/MatchTemplateRotated/MatchAnyTemplate/MatchAllTemplates 四处
  逐行相同的"裁 ROI + 转灰度 + origin 回加"前导收为 `prepareGraySearchSource`，
  失败出口保留在各调用方；CV2 findAnyNamedMatchParallel/findAnyStripMatch/
  findAnyNamedStripMatchParallel 三处"命中即停"worker 循环收为泛型
  `runFirstHitParallel`，顺带清掉未使用的 worker 形参；CV3 删除
  `probeScaleCandidate` 独立旧重载及 fallback 分支（前提与缓存构建相同、不可达），
  调用点只走 ScaleProbeSourceCache 版；CV4 Zhang-Suen/Guo-Hall 细化外壳收为
  `thinMatIterative`（谓词 lambda 注入，谓词表达式逐字节保留）。
  代码净 -150 行（+144/-294）。
- **不做**：CV6 金字塔粗层全量收集换峰值版——粗层面积有界（≤ 约 50 万像素），
  成本占比小，属行为邻近改动，按用户"非必要不做"裁定跳过。
- **回归**：全量 401 ran / 399 PASS / 1 FAILED（MouseKeyTest.WaitKeyScanAllWithWaitFindsKey
  已知环境 flake）/ 1 SKIPPED（FurMark 缺席）；DLL 同步副本全部一致。

### 2026-10-15 第十三批（base 地基：双份实现收拢 + 日志输出修正，refactor/fix）

逐模块分析与优化第 9 模块（base），分析文档 `docs/2026-10/base模块分析_20261015.md`。

- **refactor(base): split/大小写宽窄双份模板化 + PTY/PTX 与 GET_RENDER_* 统一 +
  setlog 双换行修正**（提交 e5722e9，-38/+43）
  B1 六函数收为 split_impl/case_convert_impl 内部模板（split 尾空段丢弃语义保持；
  窄串经 unsigned char 转发消 UB）。B2 删 Utils.h 重复拆包 helper PTY/PTX，
  image 系 16 处调用统一为 GET_RENDER_TYPE/FLAG。B3 setlog 删 stringstream 内
  重复 endl（原日志每条间多空一行）。B4 GetLastErrorAsString 对
  FormatMessageA 失败加 nullptr 防御。
- **回归**：Utils 专项 15 条全过；全量 401 ran / 399 PASS / 1 FAILED（MouseKey
  已知环境 flake）/ 1 SKIPPED；DLL 同步副本全部一致。

### 2026-10-15 第十二批（op 主接口层：同构代码收拢 + SetPath bug 修复，refactor/fix）

逐模块分析与优化第 8 模块（op 主接口层），分析文档 `docs/2026-10/op模块分析_20261015.md`。

- **fix(runtime): SetPath 相对路径成功分支写入解析结果而非原始串**（OP8）
  `OpRuntime.cpp` 第二成功分支原写 `curr_path = path`（原始入参），首分支写
  `= fpath`（`/`→`\` 规范化后）。相对路径 SetPath("sub") 成功后 GetPath 会返回
  "sub" 而非 "C:\base\sub"，后续 Path2GlobalPath 相对解析基准错误。该分支无测试
  钉住，属行为修正。改 `curr_path = fpath`。
- **refactor(op): 同构代码五处收拢**（提交 89de555，-407/+359，净 -48）
  OP4 OpMemory 15 个包装提取 `memory_call` 模板助手（hwnd 归一 + ProcessMemory
  临时对象 + 异常兜底）；OP5 OpWindow 几何锁三函数提取 `geo_lock_entry_locked`/
  `geo_lock_drop_locked` 锁内助手（disable 不新建空条目语义保持）；OP1 五个
  parse_cv_* 模式解析器收为静态 {别名,枚举值} 表 + `match_cv_alias`；OP2
  cv_pipeline_apply_step 七组无参步骤别名 if 链收为别名→函数指针映射表；OP3
  两个 build_cv_*_json 合并为 `build_cv_results_json` 框架 + 元素 lambda，
  8 个 MatchTemplate 变体提取 `cv_match_capture_run` 骨架。
- **回归**：OpenCv/Memory/WindowState 专项 65 条全过；全量 401 ran / 399 PASS /
  1 FAILED（MouseKey 已知环境 flake，边距一致）/ 1 SKIPPED（FurMark 缺席）。
  DLL 同步副本全部一致。

### 2026-10-15 第十一批（YOLO/OCR：BGR 工具链单源化 + yolo 推理输入零拷贝，refactor/perf）

逐模块分析与优化第 7 模块（YOLO），分析文档 `docs/2026-10/Yolo模块分析_20261015.md`。

- **refactor(yolo/ocr): 极简 BGR 工具链单源化 + yolo ort_run 去 4.7MB 拷贝**
  （提交 035fefe，-146/+113）
  Y1 新建 `libop/algorithm/MiniImage.h`（op::img）：BGR/make_bgr/to_bgr/
  resize_bilinear/utf8_to_wstring 五件自 OnnxOcrEngine 与 OnnxYoloEngine 匿名
  命名空间收拢——原两份 byte 级相同（逐函数对比实证），纯搬运零行为变化。
  Y2 yolo ort_run 输入 const_cast 借用（同 OCR 第八批 O1 依据），每次 detect
  省约 4.7MB memcpy。OCR 自用图像件与 YOLO letterbox 各留本地。
- **回归**：YOLO+OCR 合并专项 63 条全过；全量 401 ran / 398 PASS / 2 FAILED
  （已知环境 flake）/ 1 SKIPPED。

### 2026-10-15 第十批（截图模块：帧头写入收拢基类 + 护栏/复位块收拢，refactor）

逐模块分析与优化第 6 模块（截图），分析文档 `docs/2026-10/截图模块分析_20261015.md`。

- **refactor(capture): fmtFrameInfo 收拢基类 + 护栏/复位块收拢 + 死代码清理**
  （`libop/capture/`，提交 0aaf7e7，-149/+98）
  C1 帧头写入收拢：`ICaptureBackend::writeFrameInfo` 统一 Gdi/Dxgi/Wgc 三份私有
  实现；`FrameInfo::format` 加 inc 参数、修 32 位 GetTickCount 49 天回绕（统一
  tick64），死代码转为唯一核心。C2 删 GdiCapture `_bfh` 死写入 + setlog 格式串修正。
  C3 BindEx 三分支并两个。C4 提取 `with_attached_process`，HookCapture 四条
  try{Attach…Detach}catch 路径收拢（日志措辞统一，功能语义等价）。C5 提取
  `resetCaptureState`，WGC 两个 UnBind 路径 18 行重复复位收拢。
- **实施插曲**：Wgc `resetCaptureState` 首漏头文件声明（C2065 ×11，补声明即过）；
  教训同 O5——新增成员函数先查声明。
- **回归**：全量 401 ran / 398 PASS / 2 FAILED（MouseKey 与 CaptureMode 均为改动前
  即存在的已知环境 flake，边距一致）/ 1 SKIPPED；WgcTest/Dxgi/GDI 后端用例全过。

### 2026-10-15 第九批（OCR 提速：rec 批量推理 + PCA 惰性化，perf）

逐模块分析与优化第 5 模块（OCR）提速方案落地，分析文档 `docs/2026-10/OCR模块分析_20261015.md` 末节。

- **perf(ocr): rec 批量推理 + PCA 惰性化**（`libop/ocr/OnnxOcrEngine.cpp`，提交 9be106a，+76/-17）
  ① `rec_images` 批量接口：N 个检测框 ROI 复用单框同款缩放/归一化代码 pad 到 48×320 后
  叠成 `{N,3,48,320}` 一次 session.Run，输出按行切片逐行 CTC 解码（`ctc_greedy` 首参改
  `const float*`）。原逐框各跑一次 Run（约 10-15ms/次），文本密集场景 N=10 预计
  100-150ms → 20-30ms。行为差异：单框 Run 失败原跳过该框，现整批失败返回 -3（注释注明）。
  ② PCA 惰性化：`pca_angle` 挪进 `w>1.3h` 旋转守卫内（ocr()/ocr_line() 两处），旋转守卫
  本就含该条件，纯等价移动；非扁矩形框省三趟 double 全像素遍历。
- **回归**：OCR 专跑 53 条全过；全量 401 ran / 398 PASS / 2 FAILED（MouseKey 已知 flake +
  CaptureMode 基线截图 156ms vs 阈值 150ms 的机器负载边际 flake，均与 OCR 链路无关）/
  1 SKIPPED（FurMark 缺席）。

### 2026-10-15 第八批（OCR 模块：推理输入零拷贝 + 懒初始化收拢 + 字库读取收拢，perf/refactor）

逐模块分析与优化第 5 模块（OCR），分析文档 `docs/2026-10/OCR模块分析_20261015.md`。

- **perf(ocr): 识别引擎热路径与字库维护精简**（`libop/ocr/`，提交 c03aee1，-77/+59）
  O1 `ort_run` 输入张量由拷贝改 `const_cast` 借用（ORT Run 不写输入，det 每次省约 11MB
  memcpy）；O2 `HttpOcrService` 懒初始化收拢为 `lazy_engine(caller)`，`ocr()`/`ocr_line()`
  各缩至 4 行，锁纪律注释保留；O3 `db_postprocess` 删死参数 sx/sy + 内层遮蔽变量改名
  pad_x/pad_y；O7 `word1_t::operator==` data 比较改 memcmp（细读确认 info 前置过滤已使
  常数极小，O(n²) 无实际危害，**不加索引**——避免过度设计）；O8 提取
  `read_text_dict_stream` 模板收拢 `read_dict_dm`/`read_memory_dict_dm` 两个同构函数。
- **O5 尝试后回退（记录）**：`is_removed_remote_backend` 手写 trim+tolower 本想换 Utils
  助手，但 `to_lower_copy/trim_copy` 定义于 `network/HttpClient.h`，network 模块已移出
  构建，`#else` 分支拿不到（原"自包含实现"注释是对的）。恢复原手写版并升级注释。
  教训：跨模块助手调用前须确认该模块仍在构建内。
- **提速空间分析入档**（文档末节，随用户 17:34 追加要求记录）：最大杠杆为 rec 批量
  推理（N 框一次 Run，文本密集场景约 100-150ms → 20-30ms，行为邻近需拍板）；零行为
  微项为 PCA 惰性化（挪进 w>1.3h 守卫内）；中项（crop/resize 融合、det 融合、bpp=3
  零拷贝=O6）留 O1 落地后再评估。
- **回归**：全量 401 ran / 398 PASS / 2 FAILED（已知环境 flake）/ 1 SKIPPED（FurMark
  缺席）；OCR 专跑 53 条全过（run_tests.ps1 过滤器排除 *Ocr*，单独执行）。

### 2026-10-15 第七批（窗口/内存模块：EnumWindowInternal 表驱动重构 + 特征化测试网，refactor/test）

逐模块分析与优化第 4 模块（窗口/内存），分析文档 `docs/2026-10/窗口内存模块分析_20261015.md`。

- **test(window): EnumWindow/EnumWindowByProcess 特征化测试 ×25**
  （`tests/window_enum_test.cpp`，提交 fd2427f / dba3066）
  重构前置网：自建窗口树（顶层/子/孙/隐藏/带 owner 各一）+ 父窗口级「精确集合」断言 +
  桌面级「成员资格」断言，覆盖代表性 filter 组合与全部已知历史怪癖——进程版 filter=1-3
  不递归（怪癖①）、filter 1-3 只对「自身匹配」的窗口递归致孙窗口不可达（怪癖②）、
  case 16 无视传入 parent 强制桌面、case 0 与进程名互斥拒绝、filter>32 减 32 的 Z 序
  标记解析（32/负值拒绝）。bit2/3/4 交叉组合（12/20/24/28 × 有无进程）补拍至全覆盖。
  编写过程实抓 2 处认知偏差（filter=20 无 owner 位 / case 3 递归条件），按现状行为钉死。
- **refactor(window): EnumWindowInternal 32 分支 switch 收拢为位标志单循环**
  （`libop/window/WindowService.cpp`，提交 174b277，-1433/+88）
  filter 0-31 共 32 个 case（约 1450 行）逐 case 通读核对后收拢为「位标志 + text_match
  谓词 + 递归策略」单循环（约 110 行）。25 条特征化测试重构前后对拍全过；重构中实抓
  1 处回归（filter=32 落入泛化路径，已按原 default 语义补 0-31 越界拒绝）。
  归一化一处：case 6/7 的「首个进程」记账统一为其余 14 个 case 的 processpid!=pid
  前置守卫写法——仅影响「≥2 个同名进程」场景，该场景所有变体的只取首进程语义本就因
  ClearHwndText 被破坏（分析文档 W1 节有推演）。
- **refactor(window): FindWindowByProcess 双分支合并 + FindChildWnd 去重 + SendString 统一**
  （提交 8c89eb7，-213/+101）
  W2 process_name 分支与 Pid 分支各 ~50 行近重复 → 进程匹配谓词 + 同一循环；
  W3 FindChildWnd 4 份重复的「进程校验 + AppendHwndText/return」收拢为 on_match lambda
  （顺手确认 skip 分支推进用的是 GW_HWNDNEXT，仅入口归一化是 GW_HWNDFIRST）；
  W5 SendString/SendStringIme 提取 SendStringImpl(bool)（差异仅 WM_IME_CHAR 兜底是否限
  >0x7f，接口不变）；顺手项 GetWindow flag=7 赋值写入 while 条件改显式判断。
- **新发现记录（行为保持未修，待用户决策）**：FindChildWnd 查找模式（retstring=NULL，
  FindWindowByProcess 子窗口查找用）深层命中被 `break; return nullptr;` 丢弃，
  实际只能命中入口节点的直接子级——疑似上游缺陷。
- **内存模块结论**：ProcessMemory.cpp 801 行通读无实质问题（地址表达式解析/FindData
  分块扫描近年已有加固）；`parse_hex_word` 失败返回 0、`checkaddress` 只查方括号配对
  两条历史语义微项记录不动。W4（get_cpu_usage 双开句柄）收益可忽略，不动。
- **回归**：全量 gtest 401 ran / 397 PASS（+23 新用例）/ 3 失败均为环境/时序 flake
  （2 条已知基线项 + WgcTest.NormalDxgiFirstCaptureAfterBindUsesFreshFrame 单跑即过，
  与本批改动无涉——未触碰捕获链路）/ 1 SKIPPED（FurMark 缺席）。

### 2026-10-15 第六批（键鼠输入模块：空句柄防护 + 死代码清理 + 拟人化落地核对入档，fix/refactor/docs）

逐模块分析与优化第 3 模块（键鼠输入，重点核对拟人化落地），分析文档 `docs/2026-10/键鼠输入模块分析_20261015.md`。

- **fix(input): WinMouse 两条空句柄未定义行为路径封堵**（`libop/input/mouse/WinMouse.cpp`）
  ① `send_wheel` IN_WINDOWS 分支 `ClientToScreen(_hwnd,...)` 补 `if (_hwnd)` 守卫（对齐
  MoveTo/sync_system_cursor 风格，D2 修复后经公开 API 已不可达，属防御纵深）；
  ② `Bind` 加 `IsWindow` 校验（对齐 WinKeyboard）——原 Bind(NULL, IN_WINDOWS) 后
  `SendMessageTimeout(NULL,...)` 会**广播全部顶层窗口**。新增
  `MouseKeyTest.WinMouseBindRejectsInvalidHwnd`（空/伪句柄拒绑）；op_test 直接编入
  WinMouse/WinKeyboard/KeyboardBackend/AutomationModes 四个实现文件
  （op_com SHARED 只导出 op.def 符号，内部类链不进去，与 CursorShape 同做法）。
- **refactor(input): KeyboardBackend.cpp 删 ~45 行注释死代码**（oem_code 扫描码表 + 注释版 Bind）。
- **docs: 拟人化落地逐项核对入档**（`项目全面分析_20261014.md` + 新分析文档）：
  贝塞尔轨迹/步内抖动/时长抖动/落点偏移/参数验证全部确认落地；H1（参数族零验证）与
  H2（落点随机偏移）系文档过时实际已关闭；H3 补代码层结论（dx 通道多态复用轨迹、
  MoveTo 逐点 OP_WM_MOUSEMOVE 会逐条发）；更正"时长随机区间"表述（实现为钳制，随机性来自步内抖动）。
- **docs: 后台绑定模块分析补输入后端交叉核对**（四后端 Bind 异同表、B3 前提完整核验、
  dx 通道拟人化轨迹链路）。
- **回归**：全量 gtest 374 PASS（+1 新用例）/ 2 条已知基线项（环境 flake + 时序 flaky，单跑已复核）。

### 2026-10-15 第五批（找图/颜色模块：上限 off-by-one 修正 + 样板收拢，fix/refactor）

逐模块分析与优化第 2 模块（找图/颜色），分析文档 `docs/2026-10/找图颜色模块分析_20261015.md`。

- **fix(image): `_max_return_obj_ct` 上限 off-by-one 漏网 ×4**（`libop/image/ImageSearchAlgorithms.cpp`）
  `FindColorBlockEx`/`FindColorBlockExS`/`FindStrEx`/`OcrEx` 字库路径原用 `cnt > 1800`/`cnt <= 1800`
  判停，先追加第 1801 条再停，实返上限+1（第一批只修了服务层 2 处，此为同族漏网）。
  统一改为先判 `>=` 再收集，与 FindColorEx 等已修正路径对齐（大漠契约上限 1800）；
  顺手去掉 FindColorBlockEx/FindStrEx 的 `goto _quick_return`（同第一批 FindColorNum 风格）。
  新增 `ImageColorTest.FindColorBlockExCapsResultsAtMaxReturnCount`（2048 锚点恰截 1800、
  恰好 1800 不截断、ExS mode=0 一致）。
- **refactor(image): 免字库 OCR 样板收拢**（`ImageSearchService.cpp`）
  新增 `clamp_sim_default`（0.7）/`clamp_sim_exact`（1.0）/`engine_ocr_filtered`（引擎调用+
  置信度过滤一体）三助手，收拢 OcrFree/OCR/OcrEx/ocr_auto_color(_line/_ex)/OcrFromFile/
  FindStr/FindStrEx 等 8 处 sim 钳制与 6 处引擎调用样板；`ocr_auto_color_line` 走 ocr_line
  不收拢，仅复用钳制。
- **refactor(image): FindPic/FindPicEx 入口准备合并**（`ImageSearchService.cpp/.h`）
  新增 `prepare_find_pic` + `find_pic_ctx_t`，两入口的 files2mats/delta 偏色/sim 变换
  样板单源化；`str2binaryfbk(color)` 委托 `(color, 1.0)`（隐式偏色展开为 0，逐位等价）。
- **refactor(image): 死代码清理**（`ImageSearchAlgorithms.cpp`）
  删 `_bin_ocr` 被遮蔽的死变量 `int k`、2 处 `// results.push_back(r);`、`// x = y = -1;`
  残留注释、binshadowx/y 冗余 memset（vector resize 已零初始化）。
- **perf(image): FindLine 三角表进程级缓存**（cos/sin 360 项改 magic static，一次初始化）。
- **回归**：全量 gtest 373 PASS（+1 新用例，1 条已知环境项不变）；`_t_dict_ocr.py` 49 PASS/0 FAIL。
  C5（FindPicExTh 全量收集）/C6（_bin_ocr 双实现）/C7（get_rois 宽度比阈值等）按分析文档列观察项不动。

### 2026-10-15 第四批（后台绑定模块：死代码清理 + 表单化 + 回退提效 + 异常护栏，refactor/perf/fix）

逐模块分析与优化第 1 模块（后台绑定），分析文档 `docs/2026-10/后台绑定模块分析_20261015.md`。

- **refactor(binding): 删除 BindingSession 注释死代码约 50 行**（`libop/binding/BindingSession.cpp/.h`）
  `GetCursorPos`/`GetScreenData` 整段注释块、RectConvert 两处注释块；顺手删除不再使用的 `<tuple>` include。
- **refactor(binding): display 模式串 15 项映射表单化**（`BindingSession.cpp`）
  新增 `kDisplayModes[]`（name↔RDT_* 单源静态表）+ 三个查表函数，替换 15 连 if-else 解析和
  `display_mode_name_full` 的手写 15 项 switch，消除双份手写表双向漂移风险。
- **perf(binding): normal.auto 回退循环只重建 capture**（`BindingSession.cpp`）
  原实现 mouse/keypad 后端随每个 display 候选重复创建+绑定（它们与显示后端无关，回退到第 2/3 候选时
  白做一轮跨进程键鼠绑定）；改为循环外绑定一次输入后端，循环内仅按候选重建 capture。
  dx 注入的 PingHook/SetInputAttr 也移到输入绑定后一次执行。
- **perf(binding): prefers_wgc 消除重复小写**（`BindingSession.cpp`）
  class_name 只 `to_lower` 一次，匹配数组字面量统一小写。
- **perf(image): Image 补移动语义**（`libop/image/Image.h`）
  新增 noexcept move 构造/赋值，`set_display_method` 两处 `_pic = image` 改 `std::move`，
  SetDisplay(pic:) 省一次全图深拷贝。
  注：本轮曾将 pic/mem 截图的逐行 memcpy 合并为单次 memcpy，回归发现**子矩形宽 < 整图宽时行不连续**，
  已由 `ImageColorTest.FetchWordUsesProvidedWordName` 捕获并回退为逐行拷贝（见下"回归"）。
- **refactor(capture): GdiCapture::BindEx 合并重复尺寸初始化**（`libop/capture/backends/GdiCapture.cpp`）
  RDT_NORMAL/GDI/GDI_DX2 分支仅保留 GetDC 差异，其余尺寸初始化合并；删除 SetProp layered 试验残留的
  ~13 行注释死代码。
- **fix(capture): HookCapture 注入路径补异常护栏 + 抽共用助手**（`libop/capture/backends/HookCapture.cpp`）
  ① BindEx 的 Attach/注入/RPC 原无 try/catch（UnBindEx 有），直连 libop 的宿主遇 blackbone 抛异常会崩，
  现补齐对等护栏（BindNox/UnBindNox 同样补上）；② 删除 124-125 死空分支；
  ③ BindEx/BindNox 重复的"注入+SetDisplayHook"约 50 行抽为 `attach_display_hook()` 共用；
  ④ BindNox 的裸 HWND RPC 改用 `CallHookHwndIntFn`，修正 x64 宿主→x86 目标的句柄宽度错配。
- **回归**：全量 gtest 372 PASS / 1 已知环境项失败（MouseKeyTest.WaitKeyScanAllWithWaitFindsKey）。
  WgcTest 套件级联失败（9/10）经旧构建（4d57932）对照复现，确认为**既有环境问题**：
  Win10 WGC 首次使用即在进程内 SEH 0xC0000005 一次，被 WgcCapture 的防护机制锁存后后续绑定 fast-fail，
  与本批改动无关。过程中由 FetchWord 偏移用例捕获并回退了 B5 的单次 memcpy 误优化。

### 2026-10-15 第三批（免字库 OCR 归一入口 AutoOcr，feat）

- **新增归一入口 `AutoOcr(x1,y1,x2,y2,color,sim)`**：color 为空 → 原图直识别（等同 `OcrAuto`）；
  color 非空 → 按颜色二值化（等同 `OcrAutoColor`，含字库协同）。
  两分支行为与显式入口**完全一致**，已有脚本可无缝换用；唯一行为变化是空颜色从"返回空串"变为有用的原图识别。
  显式入口 `OcrAuto* / OcrAutoColor*` 全部保留（调试抓手与字库协同场景）。
- **改动面**：`include/libop.h` + `libop/op/OpOcr.cpp`（门面分发）、C API `OpAutoOcr`（由废弃别名升级为正主名）、
  COM idl 新 dispid 384 + `OpAutomation`、`swig/op.i`（去掉 AutoOcr %extend 别名，AutoOcr 改为 libop.h 真实方法，
  三层重生成）、`bindings/python/op`（新增 `autoocr()`）、`bindings/go`（新增 `AutoOcr`）。
- **测试**：新增 `ImageColorTest.AutoOcrFacadeDispatchesByColor`（非空色≡OcrAutoColor 且命中、空色≡OcrAuto、
  nullptr≡空串）；空句柄测试 OpAutoOcr 改标归一入口。
- **回归**：全量 gtest 372 PASS（+1 新用例，2 条已知环境项不变）；`_t_dict_ocr.py` 49 PASS/0 FAIL；
  `check_swig_sync.py` 三层同步通过；`api_reference.html` 已重新生成（995 接口条目）。

### 2026-10-15 第二批（OCR 命名规范化：AutoOcr* → OcrAutoColor*，refactor）

- **背景**：免字库 OCR 存在两套命名混用且语义不同——`OcrAuto/OcrAutoFromFile`（原图直识别，无颜色参数）
  与 `AutoOcr/AutoOcrLine/AutoOcrEx/AutoOcrFromFile`（先按颜色二值化再识别，必须给颜色）。
  `autoocr`/`ocrauto` 字面近似，调用方极易用错族。
- **新命名**（按大漠风格 Ocr 前缀 + Color 后缀精确表达"带颜色二值化"语义）：
  `OcrAutoColor` / `OcrAutoColorLine` / `OcrAutoColorEx` / `OcrAutoColorFromFile`；
  Service 层 snake_case `ocr_auto_color(_line/_ex/_from_file)`；`OcrAuto` 系保持不动。
- **改动面**：`include/libop.h`（C++ 契约）、`libop/op/OpOcr.cpp`、`libop/image/ImageSearchService.h/.cpp`、
  `include/op_c_api.h` + `libop/c_api/op_c_api.cpp`（新增 `OpOcrAutoColor*`）、
  `libop/com/op.idl`（新 dispid 380-383）+ `OpAutomation.h/.cpp`、
  `swig/op.i`（旧名 %extend 废弃别名）+ 重生成 `swig/pyop.py`/`op_wrap.cxx`/`python/pyop/_binding.py`（SWIG 4.4.1）、
  `bindings/python/op`（新名 + `autoocr_line/ex` 转 deprecated alias）、`bindings/go`（新增 `OcrAutoColorLine/Ex`，旧名转转发）、
  C++ 测试改用新名，`c_api_null_handle_test` 新旧名并测（别名回归）。
- **兼容**：C API 旧名 `OpAutoOcr*` 保留为废弃别名（一行转发）；COM 旧 dispid 265/266 不动；
  pyop/ctypes/Go 旧方法名保留。已有脚本与 OPTool 零迁移。
- **回归**：全量 gtest 371 PASS（同批次 2 条已知环境/flaky 项）；`OcrFixture`+新名用例 28/28；
  `_t_dict_ocr.py` 49 PASS/0 FAIL（D5 组已用新名）；`check_swig_sync.py` 三层同步通过。
  `api_reference.html` 已重新生成（含 4 个新接口）。

### 2026-10-15（OCR 并发解锁 + 找图死代码精简 + OcrEx 上限修正，perf/fix/refactor）

- **perf(ocr): 管理器锁外推，并发 OCR 不再串行化**（`libop/ocr/OcrService.cpp/.h`）
  原实现 `HttpOcrService::ocr()/ocr_line()` 从入口到返回全程持有 `m_mutex`，130ms+ 的推理本体被锁包住，
  多线程/多 Op 实例并发 OCR 被完全串行化（实施文档原设计即"引擎可重入、锁外调用"，但代码未落实）。
  现改为：锁内只做引擎选择/懒初始化 + `shared_ptr` 快照（`m_engine` 从 unique_ptr 升级），
  推理在锁外执行；并发 `release()`/重 `init` 不会销毁在飞的引擎实例。
- **fix(image): `OcrEx` 免字库路径返回上限 off-by-one**（`libop/image/ImageSearchService.cpp`）
  原"先拼串收集、后判 `find_ct > _max_return_obj_ct`"实际可返回上限+1 条；
  改与同文件 `autoocr_ex` 一致的先判后收。5.2.0 修 FindColorEx 同款时漏网的一条。
- **refactor(image): 删除找图死代码变体**（`libop/image/ImageSearchAlgorithms.cpp/.h`，净 -120 行）
  服务层只走 `FindPicTh/FindPicExTh` 的 `PicMatchTemplate*`（预处理+线程池）重载；
  非线程版 `FindPic/FindPicEx`、裸 `Image*` 双重重载及 `prepare_pic_views` 在 libop/tests/bindings
  全仓无调用方，删除。消除双份维护源（旧实现是 Th 版的陈旧副本，行为漂移风险）。
- **style(image): `FindColorNum` 去 goto**（`libop/image/ImageSearchAlgorithms.cpp`）
  `goto _quick_break` 改为 64 位计数 + 循环条件早退，行为不变。
- **test(探针): 新增 `scripts/probes/_t_ocr_concurrency.py`**（E-A 回归，A/B 反向验证已坐实）
  `--threads=1` 判别器：无锁时两线程单线程段天然重叠（实测比值 1.54~1.62 PASS），
  锁回归时严格 ≈2（同探针打旧 DLL 实测 1.87 FAIL）。
  注意：本机 i5-13400 单路 ORT 默认占满 16 逻辑核即近内存带宽饱和（numpy 4 线程对照也只有 ~2×），
  **默认线程数下并发提速在本机测不出**，需 `--threads=1/2` 或有余量的机器才体现；
  锁外推的价值首先是消除人为串行点与锁代价。
- **回归**：全量 gtest 371 PASS（2 条已知环境项：键鼠域 1 条 + WGC 历史 flaky 1 条，均有 9 月记录佐证）；
  `OcrFixture` 内置引擎 25/25；`ImageColorTest` AutoOcr/FindPic/FindColorNum 6/6；
  `_t_dict_ocr.py` 49 PASS/0 FAIL；`run_optest.py` 仅键鼠域已知环境项 1 条 FAIL。
  构建后已跑 `OPTool/sync_op_dll.py` 同步三处发布件。

### 2026-10-14（版本号 5.2.0 + 绑定诊断闭环 + 轨迹参数族验证，feat）

- **版本号升到 5.2.0**（`Ver()` 返回 `5.2.0`）：`libop/CMakeLists.txt` 的 `OP_VERSION` 定义（构建生效值）、
  `base/AutomationModes.h` 兜底宏（5,2,0,0）、`c_api/op_c_api.rc` 文件/产品版本（5.2.0.0）、
  `pyproject.toml` 与 `bindings/python/pyproject.toml`、`scripts/gen_api_reference.py` 示例输出。
  README/CHANGELOG 中的「上游基线 0.4.8.3」是历史事实，保持不变。
- **绑定失败可诊断（新增）**：
  - **失败原因码**：`BindWindowEx` 的 6 类失败（无效句柄 / display 模式非法 / mouse / keypad / UIPI 完整性 /
    DXGI 或 WGC 的 OS 版本不足 / 后端创建或 Bind 失败）此前**只进 setlog**，调用者拿不到，查 `GetLastError`
    得到的是无关 Win32 噪声。现在每个失败点同步 `::SetLastError(BindFailReason)`（0x2001 起，避开系统错误码段），
    成功路径清零避免残留。解绑后写入（UnBindWindow 内部会调 Win32 API 覆盖 last-error）。
  - **新增接口 `GetDisplayMethod(retstr)`**：返回当前**实际生效**的图色模式名（`normal`/`gdi2`/`dx2`/
    `dx.d3d11`/`normal.wgc`/`opengl.nox`…），未绑定返回空串，`normal.auto` 返回自动选中并成功的那一个。
    截图黑屏 / 找图错位时先查它确认走的哪条链路。走核心→C API→COM(idl 108)→Python ctypes 全链路；
    `BindingSession::GetDisplay()` 此前零调用者，本次改为对外透出（配套 `display_mode_name_full` 完整映射，
    原匿名 namespace 里的 `display_mode_name` 只覆盖 normal.auto 回退涉及的三种）。
- **键鼠拟人化补验证（H1）**：`SetMouseTrajectory` 参数族此前零验证。新增 3 条判别力用例——
  `max_duration` 封顶（请求 1000ms / max=100，未封顶的错误实现必然跑满 → FAIL）、
  `start_delay` 前置延时、`jitter` 弯曲（jitter=0 应笔直 / jitter=60 应偏离，参数未接线时恒弯 → FAIL）。
- **构建修复（F2）**：`CMakeLists.txt:50-55` 的 64 位判定在 NMake Makefiles 下失效
  （`CMAKE_GENERATOR_PLATFORM` 为空 + `CMAKE_SIZEOF_VOID_P` 未入缓存）→ 误判 x86 → `build_swig_py` 被关，
  本地 nmake 构建永远编不出 pyop。新增 `CMAKE_CL_64` 与 `CMAKE_CXX_COMPILER_ARCHITECTURE_ID` 两级兜底并打日志。
- **顺手项**：`libop.h` 类注释补并发约定（单 Op 实例非线程安全，多线程请每线程一个实例；与大漠单线程语义一致）。
  `FindColorEx`/`FindMultiColorEx` 的 `_max_return_obj_ct` off-by-one 复查确认**已修**（先判上限再拼串）。
- **文档**：新增 `docs/2026-10/项目全面分析_20261014.md`（四维度盘点 + 拍板清单）、
  `docs/2026-10/工程卫生与32位冻结约定.md`（x86 链路冻结边界、仓库根脚本说明、WindowState.cpp 非死代码复查）。

### 2026-09-30（收口复核：部署副本陈旧导致早期验证不可信 —— 已重编双架构 + 重部署 + 重新运行时验证）

- **复核发现的真问题（比 bug 更隐蔽）**：本轮收口时 `bin/x64/*.dll`、`bindings/python/op/bin/x64/*.dll`、发布镜像 `op-bin-x64/*.dll` 仍停留在 **09-29** 人工拷贝的旧件；而 `_wb_build.py` **没有部署步骤**（产物只留在 `build/`），导致 python 包 `_ffi.load_dll` 的候选路径第 1 顺位就命中旧 `bin/x64` 副本。
  - 后果：本轮此前那批探针（含 `ocr_auto`/`cv_edge` 修复的"验证通过"）实际加载的是 **09-29 旧 DLL**，两个修复**并未被真正运行时验证**。
  - 当场求证：`op._ffi.load_dll().path` = `bindings/python/op/bin/x64/op_c_api_x64.dll`（mtime 09-29 16:19），确为旧件。
- **纠正动作**：
  1. **x86（32 位注入 DLL）本轮从未重编** → 跑 `scripts/build/_wb_build_op_x86.py`，`build/ninja-x86-Release/libop/op_c_api_x86.dll` 重编至 07:26/27（含 `ImageSearchService.cpp` 的 `ocr_auto` 修复）。
  2. x64 新鲜件 `build/nmake-x64-Release/libop/op_c_api_x64.dll`（07:01）+ x86 新鲜件 → 部署到三处：`bin/x64/`、`bindings/python/op/bin/x64/`、`scripts/backup/2026-09-29_stable_3/op-bin-x64/`（已全量对齐，统一 07:30/31）。
  3. ⚠️ 部署踩坑：`build/nmake-x64-Release/libop/` 内的 `op_c_api_x86.dll`/`op_x86.dll` 是 **09-29 的旧件**（x64 构建只重编 x64 侧），误用其覆盖会回退 x86；正确源是 `build/ninja-x86-Release/libop/`，已纠正。
  4. `docs/api_reference.html` 由 `scripts/gen_api_reference.py` 重新生成（07:28，252 API / 参数注解 97.8%），与当前源码同步。
- **重新运行时验证（新鲜 DLL + 在线真机 GameViewer.exe）**：
  - `_t_dict_ocr.py` **49 PASS / 0 FAIL**，且 `ocr_auto`/`ocr_auto_from_file` 正确返回 `'AB12'`（旧 DLL 下这些断言会失败）—— `ocr_auto` 修复**现在才真正运行时坐实**。
  - `_t_opencv_api.py` V5,V6（cv_edge 退化反向验证）**14 PASS / 0 FAIL**。
  - `_t_input_full.py`（dx 绑定向 32 位蜀门注入 x86 新鲜件）**74 PASS / 0 FAIL**。
  - 结论：64 位宿主 DLL 与 32 位注入 DLL **现已均基于 `70537b2` 重编、部署、运行时验证通过**。
- **发布件同步**：`runtime-snapshot.zip` 用含新鲜 `op-bin-x64` 的镜像重打并待 `replace_assets` 重传；`verify_assets` 其余 4/5 附件（bundle/manifest/RESTORE）仍 5/5 ALL MATCH。

### 2026-09-30（续：字库/OCR 域修 `ocr_auto` 空串 + 内存/收尾域 C API 端到端补全）

- **fix: `ocr_auto` / `ocr_auto_from_file` 加载字库后返回空串**（`libop/image/ImageSearchService.cpp/.h`）
  现象：字库非空时 `ocr_auto()` 恒返回 `''`，而同区域 `ocr(color='000000')` 能出 `'AB12'`。
  根因：旧实现 `OcrAuto` 复用 `OCR(L"", sim, …)`，而 `OCR()` 在有字库时走
  `str2pointbinaryfbk(L"", …)` ⇒ 空 color → 0 个颜色 → `bgr2binary` 产出**全背景**的 `_binary`
  ⇒ 字库识别在空图上找不到任何点 ⇒ 静默返回空串。
  修法：抽 `OcrFree(sim)` 免字库分支（OnnxOcrEngine 直吃 `_src` 原图，不按颜色二值化），
  供 `OCR()` 无字库兜底、`OcrAuto`/`OcrAutoFromFile` 共用。**Auto 系（无 color 参数）语义 = 免字库**
  （与大漠同名接口同义），故直接走 `OcrFree`；`OCR()` 有字库时仍走 `ImageSearchAlgorithms::Ocr(*dict,…)`。
  无字库时两条路径等价（都走 `OcrFree`），不改变既有用例行为。
  **反向验证（决定性）**：有字库时 `ocr_auto` 从 `''` → `'AB12'`（`workbench/_crop2.txt` 实证）。
- **新增探针 `scripts/probes/_t_dict_ocr.py`（字库/OCR 域，49 PASS / 0 FAIL）**：
  自建 Tk 靶子画 `AB12` → `extract_word_rects` 取字框 → `fetch_words` 造字 → `use_dict`/`ocr`/`find_str` 回读
  → `save_dict` 落盘 → `clear_dict` 反向。覆盖 D1 字框与造字 / D2 字库识别（含清空字库反向）/ D3 字库文件
  （save/set/mem/add/use）/ D4 字库串工具（preview/check/normalize/rename）/ D5 免字库路径
  （autoocr_line / ocr_from_file / autoocr_from_file）。
  探针**自我纠错**（非插件缺陷）：① `fetch_words` 的 `words` 是**连续串**（第 i 字符对应第 i 字框，
  非 `"A|B|1|2"`）；② `ocr` 空字库按设计走 ONNX 兜底 ⇒ "清空字库必须识别不出" 这条反向判据本身错。
- **新增探针 `scripts/probes/_t_memory_api.py`（内存域，52 PASS / 0 FAIL）**：
  以**探针自身进程**为安全靶子（不碰外部游戏），覆盖 `read/write_int` / `read/write_float` /
  `read/write_double` / `read/write_string` / `read/write_data` / `find_data(_ex)` / `get_module_base_addr`。
  写已知值→读回断言相等；`find_data` 扫描已知字节特征；反向：错误地址/类型 → 失败。
- **新增探针 `scripts/probes/_t_misc_api.py`（收尾批，34 PASS / 0 FAIL / 1 SKIP）**：
  覆盖普查剩下的 12 个无端到端证据的 C API（X1 窗口枚举/鼠标点窗口 `OpEnumWindowByProcess`/
  `OpGetMousePointWindow`/`OpBindWindowEx`；X2 `OpAutoOcr`/`OpAutoOcrFromFile`；X3 `OpSendStringIme`/
  `OpDownCpu`/`OpSetDxAttr`/`OpGetDxAttr`/`OpGetBinaryPreview`；X4 YOLO `OpSetYoloEngine`/`OpYoloDetect`）。
  YOLO 2 条因**本机无模型文件**记 SKIP（环境前置缺失，非缺陷）。
  **探针自我纠错**：`enum_window_by_process` 返回的是**十进制** hwnd 串（`436213918` == `0x1A00189E`），
  按 `int(s,16)` 解析会错判，改 `int(s)` 后通过。
- **C API 运行时覆盖缺口收敛**：117（上轮普查）→ 12（补窗口/杂项探针）→ **0**（255/255 全部有端到端调用证据）。
- **回归**：全量 401 用例 = **398 PASS / 1 SKIP / 2 FAILED**。2 FAILED 同前轮判为已知环境项
  （VK 0x85 幽灵键、`WgcTest` DXGI 抖动），与本轮代码零交集。

### 2026-09-30（修 `cv_edge_match_template` 伪命中 + 键鼠域/高级图色域 C API 端到端补全）

- **fix: `cv_edge_match_template` 伪命中**（`libop/opencv/TemplateMatcher.cpp`）
  现象：命中点恒等于**搜索窗左上角**、score 恒 1.0、与模板内容无关。
  根因：`TM_CCOEFF_NORMED` 在**模板方差=0** 时分母为 0，OpenCV 把该位置写成 **1.0** ⇒
  每个位置都是满分 ⇒ `minMaxLoc`（并列取行优先首个）落在窗左上。
  典型触发：低对比度模板 ⇒ Canny 边缘图全零。
  修法：新增 `runMatchTemplate()` 统一入口 —— 归一化相关法（CCOEFF/CCORR_NORMED）遇到
  **退化模板**直接判"模板无信息 ⇒ 不命中"（安全方向）；SQDIFF 系不加此判据
  （那里"平模板找平区域"是**合法**语义，raw=0 ⇒ 相似度 1.0）。4 处调用点全部收敛。
  保留 CCOEFF_NORMED 本身：它对边缘图微小差异更宽容，gtest
  `EdgeMatchTemplateFindsOutline`（6x6 小图）依赖这份容错 —— 中途试过换
  `TM_SQDIFF_NORMED`，该用例立刻失败（相似度对边缘图差异过敏感）⇒ 回退换法，改为加判据。
- **反向验证（决定性 A/B）**：同一靶子只换「模板是否退化」——
  无判据版：退化模板 `ok=1 score=1.0`、命中点随搜索窗平移（`(0,0)`/`(120,90)`）；
  加判据版：退化模板一律 `ok=0`，对照（黑十字非退化模板）仍精确命中 `(300,238)` score=1.0。
  新增 V5（退化模板）/ V6（大面积平坦区，480x360 纯白 + 右下黑十字）两组常驻回归。
  ⚠ V6 同时证伪了上一版判据：V4 靶子每个窗口都含边缘，**碰巧没有退化窗口**，
  光跑 V4 会误判"已修复"。
- **新增探针 `scripts/probes/_t_input_full.py`（键鼠域，74/74 PASS）**：
  原生 Win32 靶子 + WndProc 直读消息（Windows 模式是消息式，`GetCursorPos`/Tk `<Motion>` 均无判别力）。
  覆盖 W1 按键族 10（含 xbutton1/2 双击）/ W2 滚轮 4 / W3 轨迹与延时 7 / W4 键盘 5 / W5 lock_input。
  语义定性（写进探针注释，勿再踩）：
  · 双击序列 = `DOWN→UP→DBLCLK→UP`（Windows 标准序列，不是 DOWN×2）；
  · 延时走 `DelayJitter(base, ±40%)` ⇒ 300ms 实测 255~311ms，判据必须用 A/B 差值而非绝对值；
  · `lock_input` 只对 **dx 通道**生效（windows 模式恒 False，设计如此）且**只拦物理输入**，
    op 自身合成输入照常送达（大漠同口径）。验锁定生效须注入物理层 `keybd_event`
    （用 VK_F15，避免误触发应用）+ **必须跑消息泵**（物理输入是投递到队列的，
    不像 `SendMessage` 同步直调 WndProc —— 漏了泵会让对照组也是 0，"锁定生效"成空洞结论）。
- **新增探针 `scripts/probes/_t_advimg_api.py`（高级图色域，43/43 PASS）**：
  A1 `find_multi_color/_ex` / A2 `find_color_block_ex(_s)` / A3 `find_line(_ex)(_ex_s)` /
  A4 `find_pic_ex(_ex_s)` + 图片缓存池 / A5 `capture_pre`+`get_screen_data_bmp`。
  语义定性：· 偏移色串格式 = **`dx|dy|颜色`，多段用英文逗号分隔**（写成 `dx,dy,color` 会被
  **静默整段丢弃**，退化成"只找锚点色"，返回值仍是 1 —— 静默失败隐患，已记录）；
  · `find_color_block*` 是**滑动窗口**语义（窗口 w×h 内匹配像素 ≥ count），
  故命中坐标可以落在真值块**外上方**；要严格约束须取 `count = w*h`；
  · `find_pic` 返回元组首元素是**命中的图片序号**（0 起，未找到 -1），不是成功标志；
  · `find_line` 返回 `"角度,距离"`（霍夫参数，水平线 = `90,<y>`），不是端点。
- **新增工具 `scripts/probes/coverage_gaps.py`**：以 `include/op_c_api.h` 导出面为主键，
  自动统计"无任何端到端调用证据"的 API（排除自动生成的空句柄冒烟测试；
  Python 侧靠 `bindings/python/op/api.py` 函数体里的 `"OpXxx"` 字面量建映射，
  因为产品口径名 `autoocr_ex` 与 C 名 `OpAutoOcrEx` 不是简单蛇形转换）。
  当前：**255 个导出，已覆盖 138，缺口 117**。
- **回归**：全量 401 用例 = **398 PASS / 1 SKIP / 2 FAILED**。2 FAILED 判定非本轮引入：
  ① `MouseKeyTest.WaitKeyScanAllWithWaitFindsKey` —— 本机幽灵键 VK 0x85 环境项（基线一致）；
  ② `WgcTest.NormalDxgiMaximizeAfterBindCapturesClippedClientArea` —— 环境项：基线记录
  （`docs/test-records/2026-09/_last_optest.txt`，399 PASS）该用例通过，而自基线以来
  `libop/` **仅有注释改动**（32bf802），与本轮零交集；同组其余 9 条（含 maximize 类）全绿。

### 2026-09-29（OpenCV 域 C API 导出层验证：36/36 全覆盖 + 抓到 `cv_edge_match_template` 伪命中缺陷）

- **缺口定位**：`OpCv*` 共 36 个（COM / C API / Python 三层完全对齐），但既有 gtest `tests/opencv_test.cpp`
  （30 用例全绿）**只直接调用了 3 个 `OpCv*`**，其余走 C++ 内部 `opcv::` API ⇒ **绕过了 C API 导出层**。
  而导出层正是 Python 绑定 / OPlug / GMAJ / OPTool 的实际调用面。本轮在**导出层**做端到端验证。
- **新增探针 `scripts/probes/_t_opencv_api.py`**（4 组）：V1 模板库 CRUD(9) / V2 文件型预处理(17) /
  V3 JSON 返回型(2) / V4 捕获型匹配(8)。**36/36 全覆盖，PASS=109 FAIL=0 INFO=6**。
- **方法**：自生成 ground-truth 合成图（红→灰 76 / 绿→灰 150 为 BT.601 精确值、`cv_crop_valid`
  输出 360x280 = 预测包围盒、连通域恰好 3 个方块）⇒ 像素级判据；每步带反向验证。
- ⚠ **缺陷（未修，待拍板）：`cv_edge_match_template` 恒返回搜索窗左上角，score 恒 1.0**
  —— 单变量 A/B（只平移搜索窗，模板与画面不变）：`(0,0)→(0,0)`、`(120,90)→(120,90)`，与模板无关。
  根因 `TemplateMatcher.cpp`：`TM_CCOEFF_NORMED` 在**平坦区（局部方差≈0）退化为 1.0**，
  与真位置的 1.0 并列，而 `minMaxLoc` 并列取**行优先首个** ⇒ 永远落在窗左上。
  建议修法：换 `TM_SQDIFF_NORMED`，或对 `match_result` 做方差掩膜剔除退化位置。
- **语义记录（非缺陷）**：匹配类函数返回的是**首个超阈值命中**而非全局最优
  （`th0.90→(298,238) score0.9074`，`th0.99→(300,238) score1.0`），与 gtest 用例名
  `MatchTemplateReturnsFirstThresholdHit` 一致；调参须知。
- **软项**：`cv_shape_match_template` 在多色合成图上恒 `ok:0` —— `toShapeMask` 走 OTSU 得到大色块
  轮廓而非目标形状，属**适用性问题**（需 alpha 掩膜或干净前景），不判缺陷。
- **自身判据缺陷修正（3 处，记录以免重犯）**：①BMP 解析只支持 24/32bpp，而 op 对单通道结果写
  **8bpp+调色板 BMP** ⇒ 行尾越界，9 个 FAIL 全是解析器问题；②模板裁在纯色区中心 → 多解 → 命中
  退化为搜索窗左上角（与真机 G3 `find_pic` 同一个坑），修法 = 裁到含颜色交界处 + 加**唯一性自检**；
  ③靶子仍不够唯一（0.99 阈值下有第二个 score=0.990 位置）⇒ 加全画面唯一黑十字特征后才拿精确命中。
- 报告：`docs/2026-09/验证_OpenCV域C_API导出层_20260929.md`。

### 2026-09-29（真机验收：键鼠通路闭环 + B 组 charset 白名单闭环）

- **G4 键鼠真机（唯一需真实游戏窗口的项）**：`dx/dx/dx` 绑定蜀门（32 位）调用面全通
  （移动系 + `get_cursor_shape` + `key_down/up/press` + `get_key_state`），零点击；解绑后进程存活。
- **G4b 键鼠硬判据（新增）**：自建**原生 Win32 窗口 + 自定义 WndProc** 直读消息 lParam ——
  `move_to(119,72)` → 收到 `WM_MOUSEMOVE(119,72)` **精确一致**；`left_click` → `WM_LBUTTONDOWN(119,72)`；
  `key_down/up` → `WM_KEYDOWN/UP(VK=16)`。**键鼠通路真机可用**，且点击只落自建窗口 ⇒ 对游戏零副作用。
- **靶子方法学（连续三次纠正，可复用）**：①系统 `GetCursorPos` 回读**无效**（`WinMouse.cpp:300-303`
  证实 `windows` 模式为消息式 `SendTimeout(_hwnd, WM_MOUSEMOVE, ...)`，物理光标不动，实测读到的是
  操作者自己的鼠标）；②Tk `<Motion>` 绑定**无效**（Tk 依真实光标位置生成事件，消息式不触发，
  靶子不适配非 op 缺陷）；③原生 WndProc **有效**。⇒ 验「后台消息式输入是否到达」**必须**读 lParam。
- **B 组 charset 白名单闭环（此前探针 0 覆盖，自查缺口）**：`--charset=@zh0123456789[],-+` 全识别；
  `@zh` 结果空串（判据改为「只含中文/空格」以保留区分度）。**记录**：`@zh` 下数字确被屏蔽但中文
  亦消失，疑为屏蔽后 CTC 步退化（`ctc_greedy` 对 `mask[c]==0` 直接 `continue`）；`@zh` 属极端白名单、
  实用罕用，**不判缺陷**。**待办**：`build_mask()` 增打放行类别数（现日志只打 keys 总数，无法区分配置）。
- **真机覆盖缺口普查**（272 方法 / 11 域，探针实覆盖 43）：完全未测域 = OpenCV `cv_*`(36)、
  字库 OCR(17)、内存读写(11)、A\*(12)、高级图色(18)、YOLO(3)、`gl.*`；`dx.d3d12` 用户明确关闭。
  优先级：OpenCV（无阻塞可立即做）→ 高级图色/字库 → A\*/内存 → 窗口管理补齐 → YOLO/gl（待资源）。
- 报告：`docs/2026-09/真机验收_键鼠与charset白名单_20260929.md`。

### 2026-09-29（备份链路修正：`refresh_bundle.py` 相对路径 bug + 线上附件同步）

- **`refresh_bundle.py` 路径 bug（真机暴露）**：`tmp = bk / (name + ".new")` 用**相对路径**，
  而其 `git bundle create` 子进程的 `cwd` 是 **repo**（optool = `D:\AutoPro\OPTool`），
  不是备份目录所在仓库 → 路径被解析到 optool 下、目录不存在 →
  `fatal: Unable to create '...\OPTool\scripts\backup\2026-09-29_stable_3\optool-repo.bundle.new.lock'`。
  op 侧因进程 cwd 恰好 == op 仓库根而**未暴露**（典型「环境巧合掩盖 bug」）。
  修：`refresh_one()` 与 `main()` 统一 `Path(...).resolve()`。
- **线上附件同步**：master `32bf802` 后重打 `op-repo.bundle`（→ `32bf802`，sha1 `d41e6a5b168f`），
  Release `backup-2026-09-29` 替换 `op-repo.bundle` + `RESTORE.md` + `manifest.json`（后者因
  refresh 刷新了 commit/sha1 与 `post_backup_refresh` 字段，从 8344 → 8370 字节）。
  **硬校验 5/5 全等**（GitHub API `digest`(sha256) + `size`，三次重查；首次查询可能命缓存旧 digest）。
- 注：`optool-repo.bundle` 未变（optool 仓库本轮无提交，`bundle_head == master` 走"跳过重打"分支）。
- **`push.py` 入库 + 跟踪引用修正**：原推送脚本只在 `workbench/`（`.gitignore` 内，
  **不在任何备份里**），迁入 `scripts/push.py`（用 `scripts/build/_root.py:repo_root()` 定位仓库）。
  同时修一个长期隐患：**内联 auth URL 推送不会更新本地 `refs/remotes/origin/master`**
  （git 视其为匿名 URL），实测本地跟踪引用停在 `5dc431f` 而 master 已到 `5e6eab0`
  → `git bundle create --all` 会把这个**过期引用**打进冷备份。现推送成功后显式 `update-ref`。
- **`verify_assets.py`（新增）**：把「本地备份目录 vs 线上 Release 附件」的硬校验固化
  （此前每轮都手写内联脚本，已重复 3 次）。判据 = asset `digest`(sha256) **且** `size`
  对本地逐字节 sha256；**只认 digest/size，不认上传返回值与时间戳**；刚上传后 API 可能返回
  缓存旧 digest → 内置 3 轮重试（间隔 8s）。本轮实测 **5/5 全等**。

### 2026-09-29（真机验收：颜色口径 = RGB、绑定坐标 = 客户区、免字库 OCR 颜色语义）

- **颜色字节序定性（决定性实验）**：受控 Tk 目标（白底 `RED` #ff0000 / `BLUE` #0000ff）——
  `color='ff0000'` 只出 `RED`、`'0000ff'` 只出 `BLUE`、`'ff0000|0000ff'` 出 `REDBLUE`
  ⇒ **op 对外颜色 = `RRGGBB`（RGB 顺序）**，与 `Color.h:38-47` `swscanf("%02X%02X%02X",&r,&g,&b)` 一致。
  内部 `color_t{b,g,r,alpha}` 是 BGRA **内存布局**，与对外口径分层，不矛盾。
  ⚠ 用户侧取色器若输出 BGR（实测用户报 `1111e0` 为**红** → 其取色源为 BGR），**非对称色会红蓝错位、静默失效**
  （对称色如 `33ee33` 两口径相同，不暴露问题）。
- **绑定态坐标定性**：受控窗口整体平移 `+300/+200`，`autoocr_ex` / `find_color` 返回坐标**零位移**
  ⇒ **绑定态坐标 = 客户区坐标**（非屏幕绝对）。代码依据：`RectConvert` 的「客户区→屏幕」偏移**整段被注释**、
  只剩裁剪；`_dx/_dy` 全仓库仅构造置 0、无赋值点。**修正 8 处权威接口文档**：
  `libop.h` / `op_c_api.h` / `ImageSearchService.{h,cpp}` / `OpOcr.cpp` / `op.idl` /
  `bindings/python/op/api.py` / `bindings/go/ocr_windows.go`（`WindowState.cpp` 的 2 处讲 Win32
  `GetWindowRect`，语义**正确保留**）；`gen_api_reference.py` 同步 → `api_reference.html` 重生成。
- **免字库 OCR 颜色语义（修正一处长期误判）**：空串**不是**"恒不匹配"——
  `str2colordfs` 对空串 `return 1` → `bgr2binarybk` 的 `bk_colors.empty()` 分支走「灰度 + 自动取背景色」
  **反白**路径 ⇒ **仍能识别**（实测 `成都［258,-507]`，混入全角 `［`）。正确口径：
  空串能识别但稍杂 / 给对色去噪最干净 / **给错色（区域内无该色）→ 前景空 → 空串**（看似"识别不了"，实为输入口径错）。
- **字库路径对负号不可靠（真机实证）**：同帧同区域 —— 免字库 `autoocr_line` + 用户色 = `成都[258,-507]`
  （**目视 6× 放大核对：负号确实存在且识别正确**）；而 `ocr_auto` / `ocr` / `ocr_from_file`
  = `成都[258,507]` / `成都[258,3507]`（**负号丢失或错成 3**，多次跑还不太稳定）。
  ⇒ **读游戏坐标必须用免字库 + 正确颜色**。
- **六通道矩阵（含「截图前前台化」改进）**：`normal` 是桌面级捕获，被遮挡时会截到遮挡者 →
  G1 改为每通道截图前先 `set_window_state(hwnd,1)` 前台化。效果：`normal` 唯一色数
  **3314（截到遮挡者）→ 388402（真画面）**。六通道（32 位蜀门，DPI-aware 1360×768）：
  `gdi`/`gdi2`/`normal`/`dx`/`dx·dx·dx` 均 bind=1 且 capture ret=1；`dx.d3d11` bind=1 但
  **capture ret=0** —— 与预测一致（同一个 `Present` hook，但取图需 `ID3D11Resource`，
  对 D3D9 游戏「绑得上、取不到帧」）。
- **新增探针（5 个，入库）**：`_t_real_shumen.py`（6 组真机验收）、`_t_ocr_coord.py`（坐标决定性实验）、
  `_t_color_order.py`（字节序决定性判定）、`_t_autoocr_color.py`（颜色必要性矩阵，可 `--rect/--color/--sim` 调参）、
  `_t_color_bgr_rgb.py`（用户串 BGR/RGB 对照 + 区域像素构成 Top-12 + 放大图）。
- **工具/判据修正**：`workbench/_bmp2png.py` 由「仅 32bpp」扩展为 **24/32bpp**（放大图落盘所需）；
  `_t_real_shumen.py` G3 的 OCR 判据由「恒真 `isinstance(v,str)`」改为「**非空才 PASS**」
  （原判据对 `count=0` 也判 PASS，无区分度）。
- **`find_pic` 判据靶子修正（消除"无区分度"断言）**：原 G3 在**游戏动态画面**上断言
  「命中 == 模板原点」，实测漂 `(448,366) vs (453,384)` —— 根因是画面持续动画
  （`frame_info` 逐捕获推进）+ 中部 `B0FFFF` 浅色区纹理重复 → **该靶子不适合坐标精确性判据**，
  已降为 INFO。改为在 **G5 静态 Tk 靶子**上验证：模板刻意裁在**客户区中心**
  `(207,19,120,40)`（含 521 个黑像素，**非搜索窗左上角**，避免"只返回左上角"的伪实现蒙对）
  → 命中 `(207,19)`，**零漂移**。判据强度来自「模板位置非平凡 + 画面静止」两个条件同时成立。
- **报告**：`docs/2026-09/真机验收_免字库OCR颜色口径与坐标语义_20260929.md`。
- **遗留**：G4 键鼠真机（`--input` 门控，会发真实输入，待批准）；`gl.*` 子模式（需 OpenGL 目标）；
  x64 真 D3D10/D3D12 载体像素级验证。

### 2026-09-29（脚本与测试记录归档入库 + 备份链路两处修正）

- **动机**：`build/` 与 `workbench/` 都在 .gitignore 内 → `_wb_build*.py`、全部探针脚本、
  历史测试记录**既不在 git 也不在 bundle**，属"唯一副本却零备份"，本机坏盘即永久丢失。
- **脚本归档（移动，非复制）**：
  - `build/_wb_*.py|bat` + `_sync_release_b2.py` → `scripts/build/`（12 个，含新增共享模块 `_root.py`）
  - `workbench/` 顶层 `*.py|ps1|c|cpp|vbs` → `scripts/probes/`（48 个）；产物目录（`probes/*.exe`、
    `matrix_shots/`、`real_machine/`、`dumps/` 等）原地不动
  - `.gitignore` 补 `!scripts/build/` + `!scripts/build/**` 白名单（否则被第 19 行 `Build` 规则吃掉）
- **x86 构建脚本仓库根推导修复**：6 个脚本原先 `dirname(dirname(__file__))` 硬依赖"自己在
  `<repo>/build/` 下"，归档后失准 → 改用 `_root.repo_root()`（向上找 `.git`）；静态验证 6/6
  解析为 `D:\AutoPro\op-master\op`。
- **历史测试记录入库**：45 份结论性输出 → `docs/test-records/2026-09/`（896 KB，附索引 README）；
  `docs/CHANGELOG.md` 与 `docs/2026-09/*.md` 属历史记录，**不改写**（保留当时真实路径）。
- **`make_backup.py` TAG 漂移 bug**：`TAG` 常量停在 `v2026.09.23-stable`，致 09-28 / 09-29 两份
  备份的 manifest 与恢复说明都写错 tag（照做 `git checkout` 会回到 09-23）→ 改为 `detect_tag()`
  按仓库探测 HEAD 上的 `*-stable`，并如实呈现 OPTool 的 predev 锚点。
- **`release_assets.py` 附件名 bug**：GitHub Release 附件名**不支持非 ASCII** —— `恢复说明.md`
  连续三次备份都被剥离成 `default.md`（`RESTORE-恢复说明.md` 更被吃成 `RESTORE-.md`）→ 上传名
  映射为 `RESTORE.md` + 上传后按 asset id 校验纠正；三个历史 release 一并改名。
- **备份点**：tag `v2026.09.29-stable`、release `backup-2026-09-29`（5 附件 373.9 MB：
  `op-repo.bundle` 118.4 MB + `runtime-snapshot.zip` 248.6 MB）。
- **验证**：`scripts/probes/run_optest.py --filter CApiNullHandle.*` → 2/2 PASS（新位置可用）；
  归档的 48 + 12 个脚本 `compile()` 全绿。

### 2026-09-29（备份链路补完：bundle 重打 + 两个新维护工具 + 线上附件对齐）

- **动机**：`backup-2026-09-29` 的 `op-repo.bundle` 是**归档提交之前**打的（停在 `14c5a2a`），
  冷备份里缺本次入库的脚本与 45 份测试记录 —— 恰好是"要能下载复查"的那部分。
- **`scripts/backup/refresh_bundle.py`（新增）**：把某备份目录的 `*-repo.bundle` 重打至仓库
  当前 master，并同步刷新 `manifest.json`（commit/describe/tag/文件 sha1）与恢复说明补录节。
  只需 bundle 与元数据，**不重打运行时快照**（二进制未变时）。
- **`scripts/backup/replace_assets.py`（新增）**：**强制替换**已发布 Release 上的指定附件
  （DELETE → 上传 → 复核），与幂等补齐的 `release_assets.py` 分工不同。tag 由目录名日期推导。
- **`git bundle` 字节不确定（本次实测）**：同一 refs 连续两次 `bundle create`，sha1 不同
  （`ed41ee8f` → `02108d1c`，pack 头含时间戳）。⇒ 若每次都无条件重打，manifest 里的 sha1 会
  与线上附件持续漂移。`refresh_bundle.py` 因此改为**先比对 bundle 内 `refs/heads/master`，
  已是最新则跳过重打**（实测二次运行 sha1 稳定不变）。
- **附件对齐 + 硬校验**：`op-repo.bundle` / `manifest.json` / `RESTORE.md` 重传后，以 GitHub
  API 的 `digest`（sha256）+ `size` 逐项比对本地文件，**5/5 全等**：
  `op-repo.bundle` 124,304,251 B、`runtime-snapshot.zip` 260,726,426 B、
  `optool-repo.bundle` 7,154,697 B。
- **文档索引补全**：`docs/INDEX.md` 增 `docs/test-records/`、`scripts/backup/` 两节。
- **口径澄清**：tag `v2026.09.29-stable` = `14c5a2a`（x86 真机验证通过的二进制点）**不变**；
  `master` 其后仅 1 个 chore 提交（`5dc431f`，脚本/记录归档，无二进制变更）。
  恢复说明与 manifest 均显式标注该差异，不改 tag 避免破坏"锚点即验证点"的语义。

### 2026-09-29（dx 靶子体系：x86 受控载体 + DirectInput 闭环 + 屏保路线验证）

- **动机**：hook 注入要求 dll 位数匹配**目标进程**；32 位 dx 通道此前只能拿真实游戏当靶子
  （状态不可控、`dinput8` 未加载时 input 侧必然失败），x86 图形验证被游戏可用性绑架。
- **`build_dx_carrier.py --arch x86`（新增能力）**：`build_dx_target.py:find_cl(arch)` 支持
  `bin/Hostx64/{x64,x86}/cl.exe` 交叉编译（该目录自带 link.exe，**无需 vcvars**）；
  x86 走 `/MT` 静态 CRT 免 x86 运行库依赖。产物 `workbench/probes/dx_carrier_x86.exe`
  （PE Machine 已核 = 0x14C）。构建：`python scripts/build_dx_carrier.py --arch x86`。
- **载体新增 `--dinput`**：加载 dinput8 + 创建 `SysMouse`/`SysKeyboard` 设备，
  每帧 `GetDeviceState`/`Poll`（hook 必须被真的调用过才算可用）。默认**关闭**，不改变既有用例
  的可绑定预期；`--report` 增 `dinput=` 字段。`tests/CMakeLists.txt` 补 `dinput8.lib dxguid.lib`。
- **32 位 dx 端到端验证（全程不依赖游戏）**：

  | 靶子 | 模式 | bind | 像素校验 |
  |---|---|---|---|
  | `dx_carrier_x86 --backend d3d9` | `dx/windows/windows` | 1 | 四象限 TL=FF0000 TR=00FF00 BL=0000FF BR=FFFFFF ✅ |
  | `dx_carrier_x86 --backend d3d9 --dinput` | `dx/dx/dx` | 1 | 同上 ✅ |
  | `dx_carrier_x86 --backend d3d11` | `dx.d3d11/windows/windows` | 1 | 同上 ✅ |
  | `dx_carrier.exe --backend d3d9 --dinput`（x64 对照） | `dx/dx/dx` | 1 | 同上 ✅ |

- **`dx/dx/dx` 返回 0 的闭环定性**：同一 x86 d3d9 载体，**无** `--dinput` → bind=0
  （display `dx` 成功、input 无 DirectInput 设备可挂）；**加** `--dinput` → bind=1 + 像素精确。
  唯一变量就是目标进程是否已加载 `dinput8.dll` ⇒ 反向确认蜀门「版本检查」界面
  `SetInputHook` 返回 0 的定性成立，且**不是缺陷**。
- **第三方靶子判定**：`AJ绑定测试工具Ex.exe`（x86，导入 d3d11）`dx.d3d11` bind=1、进程存活，
  但连续 4 次 `OpGetScreenData` 全 ret=0 —— 它只把 d3d11/dxgi 当显卡探测用，窗口类
  `VolWinForm` 是 GDI，**不产生 Present 帧**，不是合格 DXGI 靶子。x86 DXGI 通道由
  `dx_carrier_x86 --backend d3d11` 取得干净证据。
- **屏保路线验证通过（`workbench/_t_scr_probe.py`）**：`Bubbles.scr /p <hwnd>` 在宿主窗口内创建
  `class=D3DSaverWndClass`（标题「气泡」）子窗口，屏保进程加载 `d3d9.dll`；op 绑该子窗口
  `dx/windows/windows` **bind=1 + capture uniq=2015**（真实气泡画面）。⇒ 免安装的第三方
  D3D9 渲染靶子可行。注：本机 `SysWOW64` 只有 `PhotoScreensaver.scr`/`scrnsave.scr`（均不导
  `d3d9`），**32 位仍以自建载体为准**。
- **回归**：`HookCapture*` 12 PASS / 1 SKIP（`D3D10Channel…` 环境项），与基线一致。
- **遗留（新发现，本轮不改行为）**：`ResolveApi` 只做 `GetModuleHandleA`、**不 LoadLibrary** ⇒
  目标进程尚未加载 `dinput8.dll` 时 op 直接放弃整个 input 绑定。理论上 op 可自行加载
  dinput8 补齐该场景（游戏随后加载会复用同一模块、vtable 一致，hook 仍有效）——待决议。
- **⚠ 归因修正（2026-09-29 晚，按需加载落地时实测）**：上文「无 `--dinput` → bind=0、
  唯一变量是目标进程是否已加载 `dinput8.dll`」的结论**不成立**。`dx_carrier`（x64/x86 同源）
  **静态导入** `DINPUT8.dll`（`pe_imports.py` 实测导入表：`DINPUT8.dll, GDI32.dll, KERNEL32.dll,
  OPENGL32.dll, USER32.dll, d3d11.dll, d3d9.dll`），"无 `--dinput`"时 dinput8 **本来就在**
  进程里 —— "是否加载"根本不是那组实验的变量。历史那次 bind=0 的确切成因**已定位**：
  那组 A/B 的两侧**不是同一份二进制**（加 `--dinput` 特性时同步在 `dx_carrier.cpp` 里链了
  `dinput8.lib`，PE 导入表自此多出 `DINPUT8.dll`），变量**从一开始就没被隔离** ——
  加该特性**之前**的构建确实不导入 dinput8，bind=0 对它而言是真实结果。
  教训升级：**A/B 两侧必须是同一份二进制**，否则"单变量"只是自我欺骗。
  **对蜀门的定性不受影响**：蜀门 `client.exe` 经 `_t_mods.py` 实测确实**没有**加载
  `dinput8.dll`，而 `ResolveApi` 只 `GetModuleHandleA` ⇒ `hook_dinput()` 失败 ⇒
  `InputHook::setup` 返回 0 这条链条本身成立 —— 且本轮已用按需加载把它消除（见下节）。
  教训：**靶子的静态导入表要先看再下结论**，否则会把"一直加载着"当成"未加载"。

### 2026-09-29（hook 按需模块加载：目标尚未加载 d3d9/dinput8 时的兜底）

- **动机**：`ResolveApi` 与 kiero 的 locate 全程只用 `GetModuleHandleA`、**不主动加载** ⇒
  "目标进程此刻尚未加载 d3d9.dll / dinput8.dll"与"目标永远不用这条 API"被混为一谈。
  后果最重的是 input 侧：`hook_dinput()` 失败会让 `InputHook::setup` 按 P1-9 **中止整个输入
  绑定** —— 而 op 还有 win32 键状态 / Raw Input / 窗口过程三条通道可用，为一条尚未就绪的
  通道整体失败是更差的结果（蜀门「版本检查」界面 bind=0 即此类）。
- **实现**（`libop/hook/ApiResolver.{h,cpp}`）：
  - `LoadApiModule(mod)`：`GetModuleHandleA` 未命中时 `LoadLibraryExA(mod, nullptr,
    LOAD_LIBRARY_SEARCH_SYSTEM32)` —— **只从 System32/SysWOW64 找**，不查 cwd/PATH；
    老系统（无 KB2533623）该 flag 失败时退回 `LoadLibraryA` 并记日志。**永不 FreeLibrary**：
    目标随后自行加载会复用同一模块并自增引用计数，vtable/函数地址完全一致；我们提前释放
    反而可能打穿引用计数导致模块被卸载。
  - `ResolveApiLazy(mod, fn)`：先按原语义解析，失败再加载重试。模块已加载时与原
    `ResolveApi` 行为完全一致（不引入新语义）。
  - **遮蔽防护** `ModuleShadowedByTarget`：目标 exe 目录 / cwd 下若存在**同名** DLL
    （d3d9 wrapper / ReShade / 手柄映射用的 dinput8 包装器），**拒绝加载** —— 否则模块名被
    我们占住，目标随后 `LoadLibrary("d3d9.dll")` 会拿到我们这份，等于静默替换它的图形栈，
    比"绑不上"严重得多。**例外**：目标 exe 本身落在系统目录时不算遮蔽 —— 这是实测踩到的坑：
    `SysWOW64` 里本来就有 `dinput8.dll`，不加例外则按需加载对系统目录里的目标永久失效
    （记事本实测 bind=0，且无任何加载记录）。
  - **关闭方式**：环境变量 `OP_NO_ONDEMAND_LOAD=1`（注入侧读**目标进程**的环境块）。
    默认**开启**。
- **接入点**：`DisplayHook::locate_render_method` 前按 render_type 预加载
  （`d3d9` / `d3d10+d3d11+d3d12+dxgi` / `opengl32`）；**`libEGL.dll` 故意不加载** —— 它是
  模拟器/运行时自带的私有库，System32 里没有正品可加载，fallback 搜索反而可能把我们自己
  找来的那份抢先塞进目标进程、顶替它本该用的。input 侧 `load_dinput_vtables` 改走
  `ResolveApiLazy`。
- **验证 A（display 侧，模块级硬证据）**：`dx_carrier.exe --backend d3d9`（导入表里**没有**
  d3d12/d3d10）绑 `dx.d3d12` → 目标进程模块表 **`d3d12.dll` 从无到有**且 bind=1；
  绑 `dx.d3d10` → **`d3d10.dll` + `d3d10core.dll` 从无到有**且 bind=1
  （顺带把本机此前恒失败的 `dx.d3d10` 通道打通：旧日志 `locate D3D10 failed error=2`）。
- **验证 B（input + display 合并，gtest 端到端）**：新增素载体
  `scripts/plain_carrier.cpp`（产物 `tests/plain_carrier.exe`，导入表只有
  `GDI32/KERNEL32/USER32`）—— `dx_carrier` 静态导入 d3d9/d3d11/dinput8，"目标尚未加载"
  这个前提在它身上**永远不成立**，必须另起靶子。用例
  `HookCaptureTest.BindLoadsMissingGraphicsAndInputModulesOnDemand`：
  启动素载体 → `ASSERT_FALSE` 两个库都不在（前提检查）→ 绑 `dx.d3d9/dx/dx`
  → `ASSERT_EQ(ret, 1)` → 断言 `d3d9.dll` **与** `dinput8.dll` 都已出现在目标进程
  （两条断言分开写：display/input 各走各的加载点，坏哪侧一目了然）。
- **反向验证（A/B，零代码改动）**：同一用例在 `OP_NO_ONDEMAND_LOAD=1` 下 **FAIL**
  （`hook_capture_test.cpp:671` 的 `ASSERT_EQ(ret,1)` 实得 0）⇒ 用例具备真实判别力，
  不是恒真摆设。
- **已知取舍**：加载成功 ≠ 该通道一定能拦到东西。目标若根本不走这条 API（例如只用 Raw Input
  的游戏），hook 装上了也不会被调用 —— 所以每次按需加载都记 `loaded on demand` 日志，
  让"绑上了但一帧都没有"可被追溯，而不是又一次"谎报成功"。
- **验证 C（x86 真机，蜀门，当晚补做）**：`workbench/_t_dx32_shumen.py` 在蜀门 `client.exe`
  （32 位，停在「蜀门 | 当前游戏版本 Ver8.2.06」界面，绑前 `dinput8.dll` **未加载**）上
  **`dx/dx/dx` bind ret=1 / is_bind=1**，`OpGetScreenData` ret=1 且唯一色 13935 / 13114（真画面）；
  绑定后 `_t_mods.py` 实测目标进程 `dinput8.dll` **从「未加载」变为「已加载」**
  ⇒ 按需加载在**跨位数 32 位目标**上生效的模块级硬证据，与历史「版本检查界面 bind=0」构成前后对照。
- **⚠ 工具链同步盲区（当晚踩到，已修）**：`build/nmake-x64-Release/libop/` 是
  `workbench/_t_dx32_*.py` / `_t_bind_any.py` / `_t_dx32_notepad.py` 的 `DLL_DIR`
  （blackbone 只在该目录找 `op_c_api_x86.dll`），但它**原先不在任何同步脚本的 TARGETS 里** ——
  x86 件停在旧版（15:24，不含按需加载），于是"x86 侧按需加载不生效"被误读为功能问题
  （实测症状：蜀门 `dx/dx/dx` 一直 bind=0，而同一时刻 `build/ninja-x86-Release/libop/` 里已是新版）。
  修复：`build/_sync_release_b2.py` 的 TARGETS 增加该目录（**只补 x86**，x64 件本就由
  `_wb_build.py` 写在那里）。**新旧件判据**：`grep -c "on demand" <dll>`（旧件 0、新件 2）。
  教训：**凡"注入 dll 会被 op 按目录查找"的位置都算运行时目录**，必须进同步清单。
- **回归**：全量见本轮末尾（`workbench/_t_full_regress_ondemand.txt`）。

### 2026-09-29（x86 hook 真机 P0 修复：跨位数 RPC 调用约定 + 句柄传参宽度）

- **P0① 跨位数远程调用约定错误（cdecl stub 调 stdcall 函数）**：blackbone 的
  `RemoteFunction<R(__stdcall*)(...)>` 特化只在 `USE32`（32 位 blackbone 构建）下编译
  （RemoteFunction.hpp 原注：“Under AMD64 these will be same declarations as __cdecl”）——
  x64 宿主上 `__stdcall` 被归一化，落进 `__cdecl` 特化 → `RemoteFunctionBase<cc_cdecl>` →
  跨 WoW64 时 AsmHelper32 生成 **cdecl stub 调 stdcall 导出** → 每参 4 字节栈漂移。
  修复：绕过特化体系，统一 `RemoteFunctionBase<cc_stdcall, R, Args...>`
  （`libop/hook/HookRemoteCall.h`；x64 目标 AsmHelper64 忽略约定，行为不变）。
  同源症状一并消除：`SetDllDirectoryW` 跨 Wow64「取结果抛 unknown exception」的既有噪音。
- **P0② 跨位数句柄传参宽度（真正致崩的那一条）**：`AsmVariant` 依**宿主**
  `sizeof(T)` 决定参数宽度——x64 宿主下 `sizeof(HWND)=8`，`PrepareCallAssembly` 对
  「imm 且 size>4」的 x86 参数做 `imm → dataStruct` 转换（8 字节按值压栈）：
  ① 后续参数整体串位（`render_type` 实际收到 struct 高 4 字节，**恒为 0**）；
  ② 栈布局不符真实 32 位 ABI → 远程 stub 收尾踩坏栈 → 目标进程 0xC0000005。
  修复：`CallHookHwndIntFn` 按目标位数选句柄宽度（32 位 → `uint32_t`，64 位 → `HWND`），
  `HookCapture`/`InputHookClient` 两处调用点统一改走它。`SetDllDirectoryW(nullptr)`
  恢复调用改传**裸 4 字节立即数 0**（nullptr_t 在 x64 宿主上同样 size=8 → 误走 dataStruct）。
- **定位判据（可复用）**：注入侧 `setlog` 落**目标进程 cwd**，崩溃前最后一行就在那；
  对照实验「kernel32 0 参 / 3 个 int / 注入 DLL 1 参均干净返回，只有带 HWND 的调用崩」
  一步锁定句柄宽度；`ReleaseDisplayHook` 返回 `0xC000010A`(PROCESS_IS_TERMINATING)
  说明目标已在上一 RPC 收尾期间死亡。
- **验证**：32 位记事本 `SetDisplayHook` 修复前稳定 0xC0000005 → 修复后 3ms 干净返回；
  蜀门真机 `bind_window(hwnd,"dx","windows","windows")` **ret=1**，
  `OpGetScreenData` **ret=1 / 200×150 唯一色 13172**（真实游戏画面，非黑帧），
  游戏进程存活——历史崩溃场景（自建 x86 hook 挂真实 32 位游戏）**彻底闭环**。
- **全量回归（`workbench/run_optest.py`，cwd=仓库根）**：400 条 / 395 PASS / 2 SKIP / 3 FAILED。
  3 条 FAILED 均经 A/B 判定非本轮回归：`MouseKeyTest.WaitKeyScanAllWithWaitFindsKey`（本机 VK133
  幽灵按键环境项）、`WgcTest.NormalDxgiFirstCaptureAfterBindUsesFreshFrame`（DXGI 抓桌面合成，
  前台被占即不复现；**改动前备份二进制同样失败**）、`CaptureModeTest.DownCpuAddsDelayAfterEachCapture`
  （阈值仅 30ms 余量的已知抖动项，单跑 3/3 PASS）。A/B 工具：`workbench/_t_ab_run.py`。
- **`dx/dx/dx` 绑定 ret=0 定性（非缺陷）**：目标进程未加载 `dinput8.dll`（判据
  `workbench/_t_mods.py` 跨位数模块枚举：版本检查界面 `d3d9.dll` 已在、`dinput8.dll` 未在）→
  `hook_dinput()` 无目标可挂 → 按 P1-9 诚实返回 0（RPC `status=0x0`，未崩溃）。待游戏进真实场景复验。
- **发布件 x86 分发收口**：`build/_sync_release_b2.py` 按文件名分派两棵构建树并纳入 x86 四件套；
  `workbench/sync_extra_copies.py` x86 源存在即补建。6 处主副本 + 2 处运行时目录 sha1 全一致。
- **版本注**：`OpGetScreenData` 第 6 个出参是 **ret**（1=成功）不是 size；像素缓冲需按
  请求宽高自行解读（w*h*4，BGRA 自上而下）。探针曾把它当 size 误判「capture 失败」。

### 2026-09-29（run_app 双启动链：exe 路径直启修复 + mode 语义扩展）

- **RunAppPath.h 真 bug（第二次）：`end == n` 语义混叠**——`.exe` 恰在串尾时 end 命中后
  同样等于 n，被误判为「未找到扩展名」→ 走「第一个空白」fallback →
  `D:\Program Files (x86)\shumen\game.exe` 推导出 **`D:\`**。旧 9 条单测全 PASS 是因为
  用例全是无空格路径（fallback 找不到空白，碰巧蒙对）；蜀门带空格路径首次暴露。
  修复 = 独立 `bool hit_ext` 判命中；新增用例 `UnquotedPathWithSpacesAndParentheses` 钉住。
  **教训：新增用例必须覆盖「命中结果等于哨兵值」的边界，哨兵值复用判定是定时炸弹。**
- **run_app 双启动链（方案 A+）**：exe/.lnk/文档/网址统一走 ShellExecuteExW（对齐大漠
  RunApp——蜀门引导器对裸 CreateProcessW 报 "ucfile/render.lua 没找到"，经 Shell 启动链
  正常，真机四路径实测）；mode 扩展为「启动链 + 工作目录」双轴：
  0=Shell+继承目录 / 1=Shell+程序目录 / 2=CreateProcess+继承目录 / 3=CreateProcess+程序目录。
  CreateProcess 路径保留（控制台/裸进程场景）。带空格无引号路径整串传 lpFile 不拆参数
  （按空白拆会把 `D:\Program Files\...` 拆成 `D:\Program`——真机复现过）。
- **排查过程 3 个假象（判据）**：① 探针只跟踪返回 pid——蜀门引导器会进程接力
  （Shell 返回 1512，「我的客户端」窗口属于新 pid 10152），pid 失效≠启动失败；
  ② 单实例互斥弹的「错误」框与 ucfile 报错同文案，必须 tasklist 确认干净再复测；
  ③ Git Bash heredoc 写 C++ 字面量 `\\` 会落盘成 `//`（转义链污染），字面量诊断程序
  必须**逐字符构造**（否则诊断结论全是幻觉——本次微程序 n=41/正斜杠 dir 全是假数据）。
- **验证**：RunApp 单测 12/12；蜀门真机 `run_app("D:\Program Files (x86)\shumen\game.exe", 1)`
  → 「我的客户端」正常出现（此前同路径必弹 ucfile 错误）；lnk/引号/裸文件名端到端全保留。

### 2026-09-29（x86 32 位双 DLL 构建链路，提交 c8e318a）

- **op_x86.dll（COM，282 导出）+ op_c_api_x86.dll（268 导出）可从源码完整构建**，
  32 位真宿主三探针（SEH / selftest / stress）全绿：LoadLibrary、Ver/Create/GetID/
  GetPath/GetBasePath/GetScreenWidth/FindWindow/Destroy 全链 OK，静态 CRT 自包含
  零 VC 运行时依赖。详见 `docs/2026-09/x86构建链路_20260929.md`。
- **四件套差异**：① OpenCV x86 配置须与 x64 对齐（`WITH_ITT/WEBP/TIFF/OPENJPEG/JASPER=OFF`
  + /MD，缺一即对应 LNK2019）；② MinHook 1.3.4 CMP0091 OLD → 直接在 FLAGS_RELEASE 写 /MT；
  ③ x86 SEH 专属断链 `__except_handler4_common` → `/NODEFAULTLIB:MSVCRT`；
  ④ x86 `__stdcall` 导出名带 `@N` 装饰 → CMakeLists 从 op_c_api.h 自动生成 .def（256 裸名）。
- **ONNX 条件化**：x86 无 32 位 onnxruntime 包 → `OP_HAS_ONNX` 按位数探测置 0，
  Onnx 源文件剔除 + 头文件整类守卫 + 调用点编译期守卫（x64 恒 1 行为不变）。
- **OpContext 布局错位（ODR 级，x86 独发）**：个别文件单独 /std:c++20 与默认标准混编 →
  MSVC STL 布局差异致成员偏移错位（x86 实测 curr_path 差 24 字节 → OpGetPath 必崩）→
  libop 目标统一 `CXX_STANDARD 20`（x64 本已全局生效，无行为变化）。
- **最深教训**：探针 cdecl 调 stdcall → 每次带参调用栈漂移 4 字节 → 垃圾返回值 +
  延迟崩溃，症状极像 DLL bug；x86 DLL 本身自始至终没有 bug。typedef 正确形式
  `typedef void *(__stdcall *T)(void)`（括号包住 `__stdcall *`），一处漏写即全盘崩。
- **x64 回归**：全量 399 = 396 PASS / 2 SKIP / 1 FAIL（FAIL = 基线排除的本机幽灵按键
  VK133 环境项）→ 对 x64 零影响。

### 2026-09-29（COM 出参挂回归网 + 真机阶段 5 + OPTool 补齐 11 个 API）

- **COM late-binding 出参有了回归网**：`libop/com/ComVariant.h`（header-only，从 `OpAutomation.cpp`
  匿名命名空间抽出的 `InLong`/`OutLong`/`SetOutValue`/`RunCvRetOnly`）+ `tests/com_variant_test.cpp` **15 条**。
  COM 是易语言/VBScript/PowerShell 的真实入口，09-19 两个 late-binding 出参 bug 都出在
  「`VT_BYREF|VT_I4` 要写穿包装 / `VT_BYREF|VT_VARIANT` 要解一层」，原先这些判据住在依赖 ATL 的 cpp 里测不到。
  反向验证：`OutLong` 改成覆写包装 → 如期 FAIL。
- **真机阶段 5（蜀门 `hwnd=41487740`，1360x768）**：37 PASS / 0 FAIL（`docs/2026-09/阶段5真机与OPTool同步_20260929.md`）。
  覆盖此前没在真实游戏上跑过的 `set_window_state` 14 步（Win32 状态独立校验）、真机裁块当模板的找图闭环、
  图片缓存开关前后一致性、OpenCV 含 rot、`ocr_auto` 多区域。
- **两次"我调用错了"的坑（判据）**：① `cv_match_template` 用 `method=0`（SQDIFF **未归一化**）时
  `threshold` 无意义 → 必 MISS；要用 `*_NORMED`（默认即是）。已知 rot 与非 rot 在未归一化方法上行为不一致，按够用原则记录不改。
  ② `set_window_state(7)` 是 `SW_SHOW`，**不解除最小化**（大漠语义），解除要用 `flag=12`（`SW_RESTORE`）—— 测试已反向钉住。
- **OPTool 补齐 11 个 API**（`Common/OpSoft.Algorithm.cs` + `OpSoft.OpenCv.cs`，分部类补，不动自动生成的 `OpSoft.cs`）。
  验证不只是编译：C# 端到端自检 **19 PASS / 0 FAIL**，`OPTestTool.sln` 0 错误，`GuiSmoke` EXIT=0（443 OK）。
- **回归**：全量 **399 = 397 PASS / 2 SKIP / 0 FAILED**（384 + 15）。

### 2026-09-28（出口层返回值契约收口：普查结论 + 契约网补漏，无行为改动）

- **普查结论：出口层已无"负错误码泄漏"遗留。** 双向对撞扫了一遍——正向扫 `libop/op/*.cpp` 的 **319 处 `internal::set_result`**（对透传型 expr 回溯被调方有无 `return -N`），反向扫全库 **73 处 `return -N`**（反推所属函数再看是否被 op 层透传）。两边只报出 `FindPic` / `FindStr` 两个透传点，互为印证。
- **对外的负值只剩 4 处，全是设计语义、全被既有测试钉住**（详见 `docs/2026-09/出口层契约收口_20260928.md`）：

  | 出口点 | 值 | 语义 | 钉住的既有用例 |
  |---|---|---|---|
  | `FindPic` / `OpFindPic` | -1 | 大漠**索引**：命中图片序号 | `ImageColorTest.FindPicReturnsMinusOneWhenTemplateIsMissing` |
  | `FindStr` | -1 | 大漠**索引**：命中字符串序号 | 同族（语义与 FindPic 一致） |
  | `IsLineBlocked` | -1 | **三态** 1=被挡 / 0=通 / -1=未设地图 | `AlgorithmTest.AStarBMUnreachableOrNoMapReturnsEmpty` |
  | `OpRequestCaptureForTest` | -1 / -2 | 测试钩子：-2 参数非法 / -1 模式设置失败 | `image_color_test.cpp:2694` 用 `< 0` 钉住 |

- **`IsLineBlocked` 的"待拍板"收敛为保持 -1**（此前在"改 1 还是 0"上悬着）：调用方按「非 0 = 被挡 = 走 A\*」判定，-1 与 1 行为完全等价，且 -1 保留了"忘记 SetAStarMap"的诊断信息；改 0 会把未设图误判成畅通 → 直线撞墙。已在 `OpAlgorithm.cpp` 写死注释。
- **新增三件防复发机制**（脚本均入库）：
  1. `scripts/return_contract_survey.py` —— 双向普查（改出口层后跑一遍）
  2. `scripts/gen_c_api_null_handle_test.py` → `tests/c_api_null_handle_test.cpp` —— **null-handle 契约冒烟**：256 个 C API 各挂一条回归（int → 0、`const wchar_t*` → 空串、JSON 型 → 含 `"ok":0`、索引语义 `OpFindPic` → -1）。补的是 `复查覆盖总览` 记的"211 个 C API 从未进 gtest"缺口
  3. `scripts/check_cmake_sources.py` —— CMake 显式源清单门禁（防新增 .cpp 忘登记 = 静默不编译），当前 70 + 23 个源文件 MISSING 0 / STALE 0
- **反向验证**：把 `OpGetID` 改成 `if (!handle) return 1;`（故意违反契约）→ `CApiNullHandle.AllHandleFunctionsReturnFailure` 如期 **FAIL**；还原后 PASS。
- **回归**：全量 **384 = 382 PASS / 2 SKIP / 0 FAILED**（基线 382 + 2 条新增，无新增失败）。

### 2026-09-28（fix：`run_app(cmd, mode=1)` 裸文件名必失败 —— 真机全量测阶段 3 暴露的缺陷 ②，已修）

- **症状**：`run_app("notepad.exe", 1)` 恒返回 pid=0；而 `mode=0` 或传全路径的 `mode=1` 都正常。失败原因只落在 `__op.log`，宿主侧看不到任何区别。
- **根因**：`libop/window/WindowProcess.cpp:314-328`。`mode==1` 时先 `pos = cmd.find(".exe")`，再**向前**找 `\` / `/`；**找不到时 `pos` 保持不变** → `curr_dir = cmd.substr(0, pos)` 把 `"notepad.exe"` 截成 **`"notepad"`** 当 `lpCurrentDirectory` 传给 `CreateProcessW` → ERROR_DIRECTORY(267)。
- **修法**：目录推导抽成 header-only 纯函数 `libop/window/RunAppPath.h`（`op::runapp::ExtractAppDirectory`，零 Windows 依赖 → 可编进测试）。**返回空串 = 无法确定 = 调用方传 `nullptr`**（子进程继承当前目录）。顺带修掉两个次生问题：循环条件 `i >= 1` 漏掉索引 0 的分隔符（`\notepad.exe`）；`C:\a.exe` 得到 `C:`（C 盘**当前目录**而非根）→ 补成 `C:\`。
- **测试**：新增 `tests/run_app_path_test.cpp`（9 条 = 7 边界 + 2 端到端真起 notepad，收尾 taskkill）。反向验证：改回"找不到分隔符就不重置 pos" → **3 条如期 FAIL**（含端到端 pid=0）。
- **回归**：全量 **382 = 380 PASS / 2 SKIP / 0 FAILED**（基线 373 + 9 新增，无新增失败）。发布件同步 21 处，逐处 sha1 通过（`op_c_api_x64.dll=7363be458ee1` / `op_x64.dll=908a5260745a`）。
- **修复后实测**：`run_app("notepad.exe", 1)` → pid=13000 且存活。

### 2026-09-28（判据补充：一次误判与回滚 —— `find_pic` 的 `-1` 不是缺陷）

同族排查（扫出口层负错误码）时把 `OpFindPic` 的 4 条 `-1` 路径按"布尔契约"改成了 0，**这是错的**：
`FindPic` 走**大漠索引语义**（返回命中的图片序号，`-1=未找到`），既有测试
`ImageColorTest.FindPicReturnsMinusOneWhenTemplateIsMissing` 明确钉住（连 `OpFindPic(nullptr)` 都断言 -1）。
改成 0 会让"未找到"与"命中第 0 张图"无法区分。已**回滚**为原行为，仅加澄清注释。

> **判据**：改出口层返回值前先判断它是**布尔**还是**索引/计数**。布尔 → 内部 `-N` 是私有错误码，
> 必须归一化到 0/1；索引/计数 → `-1` 往往是对外契约值，有测试钉着，不能按布尔改。

### 2026-09-28（fix：`inject_dll` 永远无法上报失败 —— 真机全量测阶段 3 暴露的缺陷 ①，已修）

- **症状**：`inject_dll(process, dll)` 在**任何**失败情况下都返回 True。实测 `inject_dll("no_such_process_xyz.exe", minhook.x64.dll)` → True、`inject_dll("python.exe", <不存在的 dll>)` → True。调用方完全无法判断注入是否成功。
- **根因**：`libop/op/OpProcess.cpp:41` 把 `DllInjector::InjectDll()` 的返回值**直接透传**给 `set_result`。而 `DllInjector::InjectDll`（`libop/window/DllInjector.cpp:85`）用 **1=成功、-1~-7=各类失败**（OpenProcess 失败 / VirtualAllocEx 失败 / WriteProcessMemory 失败 / 无 LoadLibraryW / 无远线程 / 等待超时 / LoadLibrary 返回 0）；对外（C API / COM / Python / 大漠）的约定却是「**0=失败、非 0=成功**」，`_ok()` 里的 `if value:` 于是把 **-1 判成成功**。唯一能返回 0 的路径只剩 `EnablePrivilege` 失败。
- **修法**：在 `op::Op::InjectDll` 里归一化为 `injected > 0 ? 1 : 0`；失败时把 `injector_ret` 与 `error_code` 落 `__op.log`（`set_show_error_msg(2)` 可见），不再静默。结构改成早返回（原 `if(EnablePrivilege)` 包体。）
- **同族排查**：脚本扫了 libop 全部 `return -<数字>` 的函数 —— `FindPic`/`FindStr`/`GdiCapture::BindEx` 的负值都在 service 层被 `if (ret < 0) return 0` 拦掉，**只有 InjectDll 这一条漏出**。
- **测试**：新增 `tests/process_inject_test.cpp`（4 条，已挂 `tests/CMakeLists.txt`）。核心不变式 `NeverLeaksNegativeErrorCode`（返回值必须 ∈ {0,1}）+ 两条反向（进程不存在 / dll 不存在 → 0）+ 一条正向（往**本进程**注入已加载模块 → 1；先 `OpenProcess(PROCESS_ALL_ACCESS)` 探权，受限环境 SKIP 以免污染基线）。
- **反向验证已做**：把修复改回透传后重建，3 条用例如期 FAIL 且**报出具体负码**（`-1` / `-7`），正向仍 PASS ⇒ 用例有判别力；改回修复后 4/4 全绿。
- **回归**：全量 **373 = 371 PASS / 2 SKIP / 0 FAILED**（基线 369，+4 条新增，无新增失败）。发布件同步 **18 处**副本，逐处 sha1 校验通过（`op_c_api_x64.dll`=`5e077551d1e8`、`op_x64.dll`=`1767b4766aaf`）。
- **真机复验**：修复后 `inject_dll` 的错误上报在蜀门窗口上按约定返回 0/1（不再是"永远 True"）。

### 2026-09-28（蜀门真机全量功能测试 · 阶段 3 + 2 个真缺陷，无代码改动）

- **性质**：纯测试与归档，**未改任何源码**。报告 `docs/2026-09/蜀门真机全量测试_20260928.md` 第 6 节；原始产物 `workbench/probes/shumen_fulltest_20260928/report_phase3.md`。
- **手法（把"需要用户配合"变成"可自主验证"）**：用 Python + ctypes 自建 Win32 窗口当靶子，WndProc 把收到的鼠标/键盘消息**记下来** → "点击有没有到达窗口"变成可直接读消息表；靶子**故意不激活**再绑 `mouse="windows"` → 直接证明后台消息投递；另建 3 个窗口测 `layout_windows`；靶子画**黑底白字 `AB12`**（Consolas 48px）→ 字库闭环做在自己的图上，`extract_word_rects` 稳定切 4 块。
- **结果 = 84 PASS / 3 FAIL / 4 NOTE**（3 FAIL 全部归因于下面 2 个真缺陷）：
  - **后台鼠标 12 项全部到达未激活窗口**：`left_click`/`left_double_click`/`right`/`middle`/`xbutton1,2` → 对应 `WM_*BUTTON*`；`wheel`/`wheel_up`/`wheel_down`→`WM_MOUSEWHEEL`；`hwheel`→`WM_MOUSEHWHEEL`；`drag_path`→ down/up 配对；`move_path` 通过。
  - **前台真实输入**：`key_down(0x41)` → `get_key_state(0x41)==1` → `key_up` → `==0`（按键**真的按下去**了，非返回值自证）；`key_press`/`key_press_str`/`key_*_char` 使前台窗口收到 `WM_KEYDOWN/CHAR`；**反向验证**：不打按键时消息表为空；`wait_key(VK_F12,60ms)` 55ms 快速超时（不挂死）；`send_string`/`send_string_ime` 可用。
  - **`layout_windows`**：GRID 2 列把 3 窗口摆到 `(100,100)/(532,100)/(100,466)`；反向：非法 hwnd 串 `"0"` 与非法 `layout_type=9` 均 False。
  - **字库完整闭环 21 项全绿**：`extract_word_rects(_ex)` → `get_words_no_dict` → `fetch_words` → `get_word_preview`（点阵图）→ `check_word_dict`(`0,1,x,26,31,353,44`) → `normalize_word_dict` → `rename_word_dict` → `add_dict` 逐条 → `get_dict_count`=4 → `get_dict(0,0)` → `save_dict` → `find_str`(单串 + 多串 `"x|zzz"`) → `find_str_ex` → `fetch_words_by_rects` → `fetch_words_ex` → `set_mem_dict` → `clear_dict`+`set_dict` 回读 → `use_dict`/`get_now_dict`；反向 `check_word_dict("garbage")`→`0,0,invalid`。
  - 工具坑（已固化）：`CreateFontW` 是 **14 参**，argtypes 少写一个时 ctypes 会在 WndProc 回调里抛异常 → 回调返 0 → **窗口安静地不画字**，最后表现成"字库功能全 FAIL"。故脚本加了自检：手写解析 BMP 数白像素（不依赖 PIL），实测 `亮像素=1564 / 唯一色 48` 通过后才继续。
- **🔴 缺陷 ①（待修）：`inject_dll` 永远无法上报失败** —— `libop/op/OpProcess.cpp:41` 把 `DllInjector::InjectDll(pid, dll, error_code)` 的返回值直接 `set_result`，而该函数失败时返回 **-1~-7**（`DllInjector.cpp:85` 起），C API / Python / 大漠约定却是「0=失败、非 0=成功」，`_ok()` 的 `if value:` 把 **-1 判成成功** → 唯一返 0 的路径只剩 `EnablePrivilege` 失败。实测 `inject_dll("no_such_process_xyz.exe", minhook.x64.dll)` → **True**、`inject_dll("python.exe", <不存在的 dll>)` → **True**（`error_code` 亦被 `op::Op::InjectDll` 丢弃）。最小修法：`set_result(ret, inject_ret > 0 ? 1 : 0)`。
- **🔴 缺陷 ②（待修）：`run_app(cmd, mode=1)` 裸文件名必失败** —— `libop/window/WindowProcess.cpp:314-328`，`mode==1` 用 `pos = cmd.find(".exe")` 反推工作目录，往前找不到 `\` 或 `/` 时 `pos` 不变 → `curr_dir = cmd.substr(0, pos)` 把 `"notepad.exe"` 截成 **`"notepad"`** 当 `lpCurrentDirectory` 传给 `CreateProcessW` → **ERROR_DIRECTORY(267)**（`__op.log` 实测）。实测矩阵：`("notepad.exe",1)`→pid 0 ❌ / `("notepad.exe",0)`→32120 ✅ / `(全路径,1)`→38300 ✅ / `("%windir%\system32\calc.exe",1)`→0（期望行为，`CreateProcessWW` 不展开环境变量）。最小修法：`pos` 落在分隔符上（或 `cmd.find_first_of("\\/") != npos`）才设 `curr_dir`，否则传 `nullptr` 继承当前目录。
- **"需要用户配合"清单从 21 项压到 4 类**：只剩蜀门窗口 `set_window_state(ACTIVATE/MINIMIZE/MINIMIZE_NO_ACTIVATE/RESTORE/HIDE/SHOW)`、游戏内真实点击（需用户指定安全坐标），以及两项需素材的（真实中文多字字库端到端 OCR、模板匹配完整组合）。
- **另记一条 filter 语义**：`enum_window_by_process` 必须给 `TOP_LEVEL(8)`/`VISIBLE(16)` 一类（实测 `filter=8` 命中），用 `TITLE(1)` + 空标题拿不到结果 —— 不是缺陷，是 filter 位语义。

### 2026-09-28（蜀门真机全量功能测试 —— 阶段 1/2 + hook，无代码改动）

- **性质**：纯测试与归档，**未改任何源码**。报告 `docs/2026-09/蜀门真机全量测试_20260928.md`；原始产物 `workbench/probes/shumen_fulltest_20260928/`（`report_phase1.md` / `report_phase2.md` / `report_diag2.md` + 截图 28 张）。
- **范围拍板（用户当日指令）**：① 32 位 dll 先隔离、主用 64 位；② hook 与后台绑定用蜀门窗口做全量测试；③ 其余功能（OpenCV 自截图、键鼠等）一并测、截图自行落盘。
- **阶段 1（非注入功能）= 139 PASS / 0 FAIL / 7 INFO**：基础（`version`=0.4.8.3）、窗口/进程、**7 种非注入绑定模式**（`normal`/`normal.dxgi`/`normal.wgc`/`normal.auto`/`gdi`/`gdi2`/`dx2` 全部 bind→is_bind→get_bind_window→capture 通过；`gdi`/`gdi2`/`dx2` 唯一色 3.3 万+ = 真实画面，`normal` 系唯一色 ~960/亮度 249 = 桌面 DC 覆盖层）、截图（含 `capture(0,0,0,0)`→False 正确拒绝）、图色（用截图实测颜色闭环）、图片缓存/找图（`set_display_input("pic:")` 锁静态输入 → 坐标确定性）、**OpenCV 36 个导出**（版本 5.0.0）、A\*、剪贴板。
- **阶段 2（改状态、逐项还原）= 115 PASS / 0 FAIL / 0 EXC / 21 SKIP**：窗口操作 8 类全改→校验→还原；鼠标移动像素级精确；**内存跨位数（x64 宿主 → i386 目标）读写实测可用**（可写页 `write_int`/`write_data` 写回读一致）；OCR 走内置 ONNX 引擎；**字库单条字形正向闭环打通**（`fetch_words` → 逐条 `add_dict` → `save_dict` → 清空 → `set_dict` 回读 → `find_str` 命中）。
- **首轮 9 FAIL + 2 EXC 全部定性为「我的调用/判定错」，无一条真缺陷**，并逐条补反向验证：
  - 签名类 4 条：`set_mouse_delay` / `set_keypad_delay` 首参是**字符串枚举**（传 int 返 False）；`set_mouse_trajectory` 是 6 参。非法 type 反向验证返 False。
  - 判定类 6 条：`get_window(PARENT=0)`→0（顶层无父）、`get_window(CHILD=1)`→0（该窗口**子窗口数 0**，用有 20 个子窗口的窗口对照证明 CHILD 路径有效）、`find_str_ex`→`''`（= 未命中，与 `find_str` 的 `(-1,-1,-1)` 同语义）、`fetch_words`→`''`（源码要求 `rects.size()==words.size()`）、`save_dict`→False（字库为空）、`autoocr_line` 全窗口→`''`（单行快模式误用；换单行区域返 `'池'`）。
  - `move_r` 相对位移偏差 = **系统指针加速**（倍率随幅度非线性 1.60→3.87，注册表 `MouseSpeed=1`）；`MoveTo` 走 `MOUSEEVENTF_ABSOLUTE` 像素级精确 → 使用约定：精确落点用 `move_to`，`move_r` 只当"大致挪一下"。
- **新增 4 条语义发现（非缺陷，易踩）**：① **`add_dict` 只吃单条 `$..$..$` 字形**，而 `fetch_words` 输出是**多行** → 整段喂进去必然 False（按 `$` 切分后段数错 → unknown），要逐条加或走文件；② **`set_ocr_engine` 忽略 `engine`/`dll` 参数**（`OnnxOcrEngine::init` 内 `(void)engine; (void)dllName;`），传不存在路径**仍返 True**，唯一拒绝路径 = `http*`/`tesseract`/`paddle` 别名（HTTP 后端未编译）；③ **本地字库优先级高于 AI 引擎**（`if (!dict) → AI else → 本地字库`）→ 字库 0 有残留会让后续测试整体换口径，测 AI 路径前必须 `clear_dict(0)`（本轮就踩到一次：D 段装完字库后 E 段全返 `'xxxx'`）；④ `write_int(0x400000)` 恒 False 是因该页为 PE **只读**镜像页（同址 `read_int` 正常），**不是跨位数不支持**。
- **hook 真机（64 位载体）= 7 PASS / 1 SKIP**：32 位蜀门的 `dx`/`opengl` 需注入 x86 dll 而手上那份是危险的上游预编译件（已隔离）→ 按拍板改走**同源 64 位载体** `dx_carrier.exe`。`HookCaptureTest.*` 8 条：D3D9/D3D11/OpenGL 像素级断言 + 反向验证用例（故意错期望必须 FAIL）+ 钉行为的 `LegacyDxAlias...` 全 PASS；1 SKIP = 本机 kiero `locate<D3D10>` 失败（记录事实）。全量基线仍 **369 = 366 PASS / 2 SKIP / 1 FAILED**（1 FAILED = 本机幽灵键 VK 0x85 环境项）。
- **工具**：新增工作区启动器 `run_optest.py` —— Git Bash 下 `PATH=...:$PATH ./op_test.exe` 的 PATH 转换**不可靠**（报 `op_c_api_x64.dll: cannot open shared object file`），改为 Python 显式拼 Windows 风格 PATH + 指定 cwd=仓库根，稳定且输出可重定向。
- **遗留（需人工确认时机 / 素材，用户配合后另起一轮）**：窗口 `ACTIVATE/MINIMIZE/HIDE`、`layout_windows`、鼠标 15 项点击/滚轮/拖拽、键盘 `key_*`/`wait_key`、`run_app`/`win_exec`/`inject_dll`；以及需素材的真实字库完整闭环与模板匹配完整组合。

### 2026-09-28（32 位目标 hook 导出名解析 —— 修复「所有注入类显示模式在 32 位游戏上绑定失败」，fix）

- **背景（真机实测暴露）**：用户提供蜀门游戏窗口句柄（`60035600` = `0x03941210`，`D:\Program Files (x86)\shumen\classic\client.exe`，**i386 + D3D9**，无任何反外挂特征模块）。实测 `dx` / `dx.d3d9` / `dx.d3d11` / `opengl` 绑定**全部失败**，日志：
  `remote function 'SetDisplayHook' not found in op_c_api_x86.dll`；而不注入的 `normal` / `gdi` 正常。日志里**没有** `Inject false`/`attach false` —— 说明注入本身成功，断的只是**远程函数名解析**。
- **根因**：`DLL_API` 展开为 `extern "C" __declspec(dllexport)`。`extern "C"` 只去掉 C++ 名字修饰，**不去掉 `__stdcall` 的 `_Name@<参数字节数>` 修饰**（x64 无此问题，所以只在 32 位目标暴露）。而 blackbone 的 `MakeRemoteFunction(proc, mod, name)` → `ProcessModules::GetExport` 是**精确名/序数**匹配，不做任何修饰处理。`libop/CMakeLists.txt` 只给 COM 目标挂了 `/DEF:com/op.def`，**C API / hook 目标没有 `.def`** → 32 位导出名必然被修饰（`dumpbin -exports` 实测 `_SetDisplayHook@8` / `_ReleaseDisplayHook@0` / `_SetInputHook@8` / `_SetInputLock@4`）。
- **修法（新增 2 个头，改 2 个 cpp，14 处调用点）**：
  - `libop/hook/HookExportName.h`（**零 blackbone 依赖**，纯 std + `setlog`，可直接进单测）：`IsStdcallDecoratedExportName`（判 `_plain@<十进制>`）、`PickRemoteExportName`（**未修饰名优先** > 修饰名 > 原样返回）、`ReadExportNames`（自写 PE32/PE32+ 导出表解析，无第三方依赖）、`ResolveRemoteExportName`（按 **dll 路径**缓存整张导出表 —— 一次绑定要解析 2~11 个名字，而 op 的 dll 是 10~30MB 量级，逐个名字重读会造成几百毫秒抖动）。
  - `libop/hook/HookRemoteCall.h`（blackbone 接线层）：`MakeHookRemoteFunction<T>(proc, dll_name, plain_name)`，按 `RuntimeEnvironment::getBasePath() + "\\" + dll_name` 定位本地文件读导出表后建远程函数对象。
  - `HookCapture.cpp` 5 处 + `InputHookClient.cpp` 9 处共 **14 处**统一改走该封装；`kernel32.dll` 那处（`SetDllDirectoryW`）**刻意保持原样** —— 系统模块不在 `m_opPath` 下且无需解析。
- **语义要点**：① 名字解析**失败不落终值**（读不到文件时返回原名且不写缓存），避免一次瞬时失败让整个进程后续都用不到正确名字；② 解析结果改写时打**一条**日志（缓存未命中才打，因为这段会被 ping / 光标轮询反复调用）；③ 自写 PE 解析里 `@` 位置检查与「后缀纯数字」检查**各挡不同误判，都不能省**（见下反向验证）。
- **新增 12 条用例**（`tests/hook_export_name_test.cpp`）：命名边界 22 组输入（真实 x86 形态 / 缺下划线 / 大小写 / 同前缀兄弟导出 / 只是前缀 / 无参数字节数 / 数字后带字符 / 空 plain 等）、优先级与回退 6 条、真实 PE 产物端到端（解析 `op_c_api_x64.dll` 断言含 `OpBindWindow` 且**不含** `_OpBindWindow@24` —— 这正是 x64 一直正常的原因；找不到产物则 SKIP）、失败语义（文件不存在 / 非 PE / 空名）。
- **反向验证（分两轮，第二轮才有判别力）**：第一轮同时改错三处（去掉 `@` 检查 + 反转 `Pick` 优先级 + 「文件不存在」报成功）→ 3 条 FAIL，**但 `StdcallDecorationBoundaries` 竟然 PASS**。原因：去掉 `@` 检查后 `_SetInputHookEx@8` 仍被后续「后缀纯数字」检查拦住，而用例里**缺了「无 `@` 但 plain 后是纯数字」这一形状**（`_Foo12`）—— 只有它才真正依赖 `@` 位置检查。补上该形状后第二轮只去掉 `@` 检查 → **恰好那两条 FAIL 并报出名字**，其余 11 条仍 PASS。**教训：「多条件防护」的用例必须覆盖每一条检查各自独有的输入形状，否则删掉某一条也测不出来（同 REFERENCE「用例必须能区分对错实现」）。**
- **回归**：全量 **369 = 366 PASS / 2 SKIP / 1 FAILED**（上基线 357 = 354/2/1，新增 12 条全绿）。2 SKIP 与 1 FAILED（幽灵键 `VK 0x85`）均为既有环境项，**0 新增失败**。发布件 **18 处**副本同步并逐处校验 sha1（`op_c_api_x64.dll`=`35684d94a22b`、`op_x64.dll`=`9cfe5e5ce032`）；`backup/`、`COP/`、`PPOCR_v6_ncnn/` 三处按约定不动。
- **真机结论（修复生效 + 一处挂账）**：
  - ✅ 解析链**已被真机证实生效** —— 宿主日志打出 `hook export name resolved: SetDisplayHook -> _SetDisplayHook@8`，且游戏进程内的 `__op.log` 出现了 `DisplayHook setup ...` 记录，证明远程调用**真的执行到了目标进程内**（修复前连这一步都到不了）。
  - ⚠️ 但**现有 `op_c_api_x86.dll` 挂不住蜀门**：游戏内日志 `DisplayHook setup locate failed hwnd=03941210 render_type=0 target=00000000 detour=00000000`（D3D9 定位失败 → 返回 0），**随后目标进程以 `0xc0000005`（ACCESS_VIOLATION，WER 类型 BEX、故障模块 unknown、偏移 0）崩溃**，转储落 `%LOCALAPPDATA%\CrashDumps\client.exe.8944.dmp`（52.9MB）。「偏移 0 + 模块 unknown」= **调用了空函数指针**。
  - **定性**：该 x86 dll 是 **2026-09-14 的上游预编译件**（7.8MB / 214 个导出，而本仓库 x64 构建是 27.8MB / 256 个导出），**早于本仓库全部 hook 加固** —— 包括 `c4420ae`(09-16)「DX 注入致 0xC0000005 崩溃——延迟加载失败钩子兜底」与 `9c0fa75`(09-28) 的 H2b「`setup` 先发布 trampoline 再 `MH_EnableHook`（原顺序有调空指针窗口）」。崩溃落在这些已修缺陷的形态内，**不属本轮改动引入**。
  - 🔴 **必须登记的行为变化（安全影响）**：本修复之前，32 位目标会**干净地失败**（解析不到名字 → 不注入、不调用）；修复之后宿主会**真的调用**那份旧 x86 dll 的 hook 代码 —— 即「干净失败」变成了「真的跑起来然后崩目标进程」。**在自建 x86（含本仓库全部加固）之前，不应再用这份旧 x86 dll 绑定任何真实 32 位游戏。**
  - **挂账（需自建 x86，属独立批次）**：`build.py` 原生支持 `-a x86`（`Win32` + `vcvarsall x86`）与 `--deps-arch both`，但 OpenCV **不是可选项**（无 `OP_ENABLE_OPENCV` 开关，CMake 硬要求 `build/_deps/opencv/install/<gen>-<arch>`），而 `_deps/BlackBone/build/` 与 `_deps/opencv/install/` 目前**都只有 x64** → 首次 x86 需源码构建 OpenCV x86，耗时较长。临时缓解手段：把旧 `op_c_api_x86.dll` 从各发布目录移出（缺文件时绑定会干净失败），或直接接受 32 位目标暂不可用。

### 2026-09-28（共享帧链路可测性重构 + 18 条纯函数单测 + D3D9 staging 缓存 + 测试 C++ 标准对齐，fix）

- **背景**：批 3 后的独立复扫指出，hook 捕获的**最终出口**（6 条写入路径把帧写进同一份共享内存 → 宿主用同一个函数校验读取）长期零单测 —— 因为它的实现住在 `HookCapture.cpp` 的匿名命名空间里，而该文件依赖 blackbone、编不进测试进程。于是「撕裂帧 / 半写帧」的唯一防线改错了没有任何用例会报。本轮把它变成可测的。
- **可测试性重构**：`HookFrameView` / `isHookFrameReady` / `makeHookFrameView` / `hookFrameRow` 从 `HookCapture.cpp` 的匿名命名空间搬进 `libop/hook/SharedFrame.h`（header-only、零 blackbone 依赖）；`make_shared_frame_span` / `write_shared_frame` 从 `D3D10Capture.cpp` 与 `D3D11Capture.cpp` 各一份**逐字重复**的副本收敛到同一处。纯搬运，行为未变。
- **H27 D3D9 staging 缓存**（`libop/hook/D3D9Capture.cpp`）：`dx9_capture` 原先每帧 `CreateTexture(D3DPOOL_SYSTEMMEM)` + `GetSurfaceLevel`，MSAA 时再 `CreateRenderTarget`。改为按 设备 + 尺寸/格式/采样数 复用，判据直接复用 H10 建的 `StagingCacheNeedsRebuild` / `StagingDescKey`。
  - **有意为之：只缓存 SYSTEMMEM 的 texture 与它的 surface，不缓存 MSAA 的 resolve 面。** resolve 面必须是 `D3DPOOL_DEFAULT`（`StretchRect` 要求与后备缓冲同池），而 `D3DPOOL_DEFAULT` 资源只要活着就阻止 `IDirect3DDevice9::Reset` —— 缓存它等于"截图代码让游戏无法切分辨率 / 无法从全屏退到窗口"。SYSTEMMEM 面在 Reset 时由运行时自动处理且对象仍有效，缓存安全。于是非 MSAA（多数）做到零创建，MSAA（少数）仍每帧建 resolve 面。
  - `StagingDescKey::format` 的类型是 `DXGI_FORMAT`（D3D10/11/12 共用），而 D3D9 用 `D3DFORMAT` —— 两套枚举值域不同。此处当**不透明标签**用（判据只关心"格式变没变"，`static_cast` 是一一映射），代码注释里已写明。
- **新增 18 条纯函数用例**（`tests/shared_frame_test.cpp`，已编入 `tests/CMakeLists.txt`）：帧尺寸与两条溢出保护、共享内存容量边界（按映射真实大小反推：恰好放得下通过、多一行拒绝）、帧可读性三重校验（校验和失配 / hwnd 不匹配 / 宽高为 0）、校验和幂等与五字段敏感性、行寻址偏移、写入侧帧头自洽 + 像素透传、sRGB 归一化透传。
- **测试 C++ 标准对齐（本轮最大的坑）**：根 `CMakeLists.txt` 只写 `CMAKE_CXX_STANDARD 17`，libop 长期能编 `std::span` 靠的是依赖链（OpenCV 等）带进来的 `cxx_std_20` compile feature 把它顶上去。重新生成后（实测 CMake 4.3）这份传播失效、真的落在 `-std:c++17`，表现为 `warning STL4038: The contents of <span> are available only with C++20 or later.` + `error C2039: "span": 不是 "std" 的成员` —— 源码看着完全正常却整片编不过。已在 `libop/CMakeLists.txt` 与 `tests/CMakeLists.txt` 顶部显式 `set(CMAKE_CXX_STANDARD 20)` + `CMAKE_CXX_STANDARD_REQUIRED ON`，不再依赖传播。
- **反向验证（一次构建改错四处，全部精确命中）**：① `isHookFrameReady` 去掉校验和自洽检查 → `RejectsTornFrameWithMismatchedChecksum` FAIL，**同 suite 其余 4 条仍 PASS**；② `hookFrameRow` 漏掉行项 → `ReturnsRequestedWindow` FAIL；③ D3D9 缓存判据恒假（永不重建）→ **两条 D3D9 真机用例 FAIL**；④ 删掉 `RequiredSharedFrameBytes` 的第一条溢出保护 → `RejectsWidthTimesHeightOverflow` FAIL（`Which is: 28` vs `0`），**同 suite `RejectsPixelBytesOverflowAgainstSizeT` 仍 PASS**。
- **反向验证暴露并修掉一个"假通过"用例**：`RejectsWidthTimesHeightOverflow` 原先用 `UINT64_MAX × 2` —— 乘积回绕成 `max-1`（仍然很大），会被**第二条**保护（像素字节数 vs size_t）兜住，于是"第一条被删掉"根本测不出来。改用 `(1<<63) × 2`：乘积回绕成 0，第二条拦不住，只有第一条能拦。**教训：两条保护覆盖同一输入时，用例测不出其中任一条。**
- **回归**：全量 **357 = 354 PASS / 2 SKIP / 1 FAILED**（上基线 339 = 336/2/1，新增 18 条全绿）。2 SKIP = FurMark 环境项 + D3D10 记录项；1 FAILED = 幽灵键 `VK 0x85` 环境项。D3D9 两条真机用例（含 MSAA）确认 H27 无回归。

### 2026-09-28（hook 层补遗：D3D11 设备重建静默错帧 + OpenGL API 指针缓存，fix）

- **背景**：批 3 闭环后另做一轮**独立热路径扫描**（不沿用台账结论），确认台账 26 条确已闭环，但台账外还有 5 项，其中 1 条是会造成静默错帧的真 bug。本批修 2 项，其余按"够用"原则登记（见文末）。
- **N1（H10 漏掉的一维）D3D11 设备重建后静默错帧**：`D3D11StagingCache` 的重建分支只 `Release` staging/resolve，**不 Release `context`**。设备被重建（驱动 TDR 恢复、切换独显/核显、独占全屏重建 D3D 栈）后，缓存里的旧 context 绑的是已销毁的设备，用它 `CopyResource` 新设备的纹理属于跨设备调用 —— 而 `ID3D11DeviceContext::CopyResource` / `ResolveSubresource` 返回 **void**，失败既无返回值也无日志，随后 `Map` 照样成功，于是把**未初始化的 staging 当帧写进共享内存**。又因缓存是进程级 static 且无复位入口，**重新绑定也救不回来，必须重启目标进程**。
  - 修：复用判据抽成 `StagingCacheNeedsRebuild(has_staging, device_changed, cached, want)`（`libop/hook/DxCaptureCommon.h`），**设备变化独立于 key** —— 换设备时交换链描述常常一字未变（分辨率/格式都没变），只看 key 会误判为可复用；重建分支补 `cache.context.Release()`（`D3D11Capture.cpp`）。
  - 顺便对齐 D3D10：它每帧现取 device 当即时上下文、缓存里没有独立 context，确认无此问题，但同样换用新判据。
- **N2 OpenGL API 指针每帧重解析**：`gl_capture` / `egl_capture` 原先每帧 3× `ResolveApi`（内部 `GetModuleHandleA` + `GetProcAddress`）。而 `gl_hkglBegin` 挂在 `glBegin` 上 —— immediate mode 渲染一帧可命中该 detour **数千次**，等于每帧上万次系统查询。
  - 修：新增 `CachedResolveApi`（`libop/hook/ApiResolver.h`），gl / egl 各 3 个 atomic 槽（`OpenGLCapture.cpp`）。**关键语义：解析失败不得当终值缓存** —— 目标进程可能尚未加载 opengl32.dll / libglesv2.dll，原实现靠每帧重试恰好兜住这一点，改缓存后必须显式保留（失败返回 null 且下次重试）。
- **新增 2 条用例**：`HookCaptureStagingKeyTest.DeviceChangeForcesRebuildEvenIfDescIsIdentical`（描述全同但设备变化必须重建）、`HookApiResolveCacheTest.CachesOnlyOnSuccessAndRetriesAfterFailure`（成功只解析一次 + 失败后仍重试）。
- **反向验证**：一次构建**叠加三个错法**（`StagingCacheNeedsRebuild` 去掉 `device_changed` + `CachedResolveApi` 删缓存命中短路 + 失败即终值）→ **2/2 FAIL**；同 suite 的 `AnyFieldChangeInvalidatesCachedStaging` 仍 PASS（精确命中而非整体崩坏），N2 的三条断言各自报出未被短路；恢复后全绿。
- **隐性约束固化**：`DisplayHook` 的绑定态发布顺序（先写 `render_hwnd`/`shared_res_name`，最后 `set_capture_enabled(true)`）依赖 `is_capture` 的 **seq_cst** 内存序构成 release/acquire 配对。这是**碰巧成立**的，代码里此前零说明 —— 谁把它"优化"成 relaxed 就是并发读写 `std::wstring` 的 UB。已在 `DisplayHook.cpp` 加注释固化。
- **登记未做（按"够用"原则，均不影响正确性）**：N3（5 个后端每帧 `SharedMemory::open` + `ProcessMutex::open`，每帧 2~3 次内核对象操作）、H27（`dx9_capture` 每帧 `CreateTexture` + `GetSurfaceLevel`，MSAA 时再加 `CreateRenderTarget`）、N4（D3D12 每帧 `CreateCommandList`，可缓存 + Reset）。

### 2026-09-28（hook 层批 3：D3D9 MSAA resolve + 注入侧导出护栏 + P3 卫生项，fix）

- **背景**：`docs/2026-09/hook与出口层复查_20260928.md` 的批 3 —— H3（D3D9 MSAA）+ H14（C API 异常覆盖，先做普查）+ H16 + H17~H26 卫生项。本批是**最后一次**收尾，其间 H14 的台账描述被普查推翻。
- **H3 D3D9 MSAA 后备缓冲无 resolve**（`libop/hook/D3D9Capture.cpp`）：MSAA 后备缓冲不能直接 `GetRenderTargetData`（恒返 `D3DERR_INVALIDCALL`=8876086C），D3D10/11 一直有 `SampleDesc.Count>1` 分支而 D3D9 缺失 —— 表现是"绑得上、一帧也截不到"。补上 `StretchRect` → 非 MSAA `CreateRenderTarget`（`D3DPOOL_DEFAULT`，与后备缓冲同池）→ 再 `GetRenderTargetData`。调用时机在原 `EndScene` 返回之后，不在 `Begin/EndScene` 之间，`StretchRect` 合法。顺带把 `HRESULT hr = NULL`（H22，值等于 `S_OK` 但语义混乱）改为 `S_OK`。
- **H3 真机判据**（`tests/hook_capture_test.cpp` + `scripts/dx_carrier.cpp`）：新增 `HookCaptureTest.Dx9MsaaBackbufferIsResolvedAndCaptured`，跑 `dx_carrier --backend d3d9 --msaa 4` 并断言四象限像素。载体回报文件新增 `backend=` / `msaa=`（**生效值**，非请求值）—— D3D9 设备不支持 MSAA 时会回退，若回报请求值，用例会在无 MSAA 的机器上恒真通过。用例读到 `msaa<4` 一律 SKIP 而非 PASS。
- **H14 普查结案 —— 台账前提不成立**（新增 `docs/2026-09/C_API异常覆盖普查_20260928.md` + `workbench/c_api_throw_survey.py`）：台账写「199 个 C 导出中仅 5 个有 try/catch」。`dumpbin` 交叉核对真实导出 **268** 个，其中宿主侧 C API 256 个里 **264 个已有护栏**（248 走 `call_int/call_ret/call_intptr/call_string/call_json_string/call_memory` 六个统一模板，16 个自带 try）；4 条裸露的里 2 条零风险（`OpDestroy` 的析构隐式 `noexcept`、`OpVer` 返回宏字面量）、1 条纯转发（`OpUnbindWindow` → `OpUnBindWindow`）、1 条测试专用（`OpRequestCaptureForTest`）。**结论：宿主侧无需加统一包裹**，收益≈0 而改动面覆盖 250+ 函数。另：原台账数字未计入 `OP_MOUSE_RET` / `OP_CV_FILE_RET` 两个宏批量生成的 29 个导出。
- **真正零护栏的是台账没提的注入侧 12 个导出**（新增 `libop/hook/ExportGuard.h`；改 `libop/hook/HookExport.cpp`）：`HookExport.cpp` 全部 12 个导出（`SetDisplayHook`/`ReleaseDisplayHook`/`SetInputHook`/`ReleaseInputHook`/`SetInputLock`/`SetInputAttr`/`GetInputCursorShape*` 六个）此前一个 try 都没有。它们随 hook DLL 注入到**目标进程**、由宿主 `MakeRemoteFunction` 远程调用，异常穿出 = `std::terminate` = **游戏直接消失**（宿主只看到 RPC 失败，因果完全对不上）。新增 `guarded<Ret>(name, fallback, func)` 模板（双 catch + `setlog` + 返回调用方指定的 fallback，口径与宿主侧 `call_int` 一致），12 个导出逐个包上，fallback 取各函数原有的"未生效"语义值。
- **H2b setup 侧同类竞态**（`libop/hook/DisplayHook.cpp`）：原实现 `MH_EnableHook` **成功之后**才 `old_address.store(trampoline)`。目标进程渲染线程随时可能命中新装的 detour，那几纳秒里 `old_address` 还是 `nullptr` → 跳板调用变成调空指针。改为**先发布 trampoline 再启用**（未启用前没人会进 detour，窗口消失）。同族问题的另一半。
- **H16 卸载线程的上下文与护栏**（`libop/hook/HookExport.cpp`）：`release_module_if_idle` 用 `FreeLibraryAndExitThread`（终止调用线程），只能运行在被注入进程的注入线程上。除补注释外加实际护栏：**绝不卸载进程主模块**（正常拿到的应是注入的 hook DLL），避免哪天被宿主本进程误调时把宿主线程当场干掉。
- **H17~H26 卫生项**：H18 删除 `D3D12Capture::CaptureFrames` 及其 `frameIndex_`/`maxFrames_`/`windowHandleToCapture_`/`folderToSaveFrames_`（kiero 示例残留，零调用点，却在 `CaptureFrame` 末尾留了一段"截够帧数就停"的死分支）；H19 删除 3 处未使用静态变量（`cnt`×2、`t`）；H20 首帧诊断标志从函数内 `static bool first`（活到进程结束，第二次 Bind 起永远沉默）抽成 `hook/HookDiagnostics.h` 的 `OncePerSession`，由 `DisplayHook::release()` 每次拆钩复位；H21 删除 `pglGetIntegerv`（解析了但零调用，只白添一个"解析失败就停捕获"的失败点，`gl_capture` / `egl_capture` 两处）；H23 `setup` 的绑定态字段（`render_hwnd`/`shared_res_name`/`mutex_name`/`render_type`）改为**钩子真正装上之后**才发布（原来一进函数就写，`locate` 失败返回 0 时状态已脏，之后所有日志都指着一个从未被 Hook 的窗口）；H24 `release` 补清 `shared_res_name`/`mutex_name`；H25 `InputHookClient::UnBind` 的 RPC 异常分支把**已递减的 refs 回滚**（否则条目停在 `refs<=0`：期间若发生 Bind，`refs>0` 判为假会再注入一次，而远端旧 Hook 还挂着）；H26 `libop/CMakeLists.txt` 的 `CMAKE_SIZEOF_VOID_P` 比较补 `DEFINED` 保护（与根 `CMakeLists.txt` 对齐，未定义时会误判 x86 选错 OpenCV 库目录）。H17 经查已在 `AutomationModes.h` 有完整注释（含"改名会导致新旧注入 DLL 互不认识"的说明），无需再改。
- **新增用例 7 条**：`hook_export_guard_test.cpp` 4 条（正常透传 / `std::exception` / 非 std 异常 / 非 `long` 返回类型），`HookOncePerSessionTest` 2 条（单次消费语义 + **复位必须生效**），`HookCaptureTest.Dx9MsaaBackbufferIsResolvedAndCaptured` 1 条真机。护栏用例的 fallback 特意取 `7`/`99` 而非 `0` —— 取 `0` 的话 `return fallback` 与 `return Ret{}` 结果相同，断言失去判别力。
- **反向验证成立**：① H3 —— 把 resolve 分支短路成 `if (false && ...)`，`Dx9Msaa…` 4 象限全 `000000`（0 帧）FAIL，而**非 MSAA 的 `Dx9EndScene…` 仍 PASS**（判别力定位精确，非整体崩）；② H14/H20 —— 一次构建同时改错两处（`guarded` 两处 `return fallback` → `return Ret{}`、`OncePerSession::reset()` 改空实现），4/4 FAIL 且"正常透传""单次消费"两条仍 PASS；恢复后全绿。
- **回归**：全量 **337 = 334 PASS / 2 SKIP / 1 FAILED**（上基线 330 = 326/2/2，新增 7 条全绿）。2 SKIP = FurMark 环境项 + D3D10 记录项；1 FAILED = 幽灵键 `VK 0x85` 环境项。上轮那条 `CaptureModeTest.DownCpuAddsDelayAfterEachCapture` 抖动本轮未复现，确认是环境抖动而非引入。
- **发布件**：6 处副本（`bin/x64`、`bindings/python/op/bin/x64`、OPTool 三处、工作区验证器）逐个 sha1 校验一致（`op_x64.dll`=dfda40fed878、`op_c_api_x64.dll`=63cc804c5d78）。
- **已知未做**：H27（新发现）—— `dx9_capture` 每帧 `CreateTexture`+`GetSurfaceLevel`（本轮新加的 resolve 面同样每帧建），与 H10 同类但台账未列，按"够用"原则仅记录不改；D3D12 真机仍无法验证（本机 `D3D12CreateDevice` 全 feature level 失败）；注入侧 `guarded` 的异常路径无真机端到端判据（载体不抛异常），保证限于"语义正确 + 12 个导出挂载完整"。

### 2026-09-28（hook 层批 2：解绑排空竞态 + staging 缓存 + fence 超时 + 静态析构，fix）

- **背景**：`docs/2026-09/hook与出口层复查_20260928.md` 的批 2（"需设计"组，台账建议顺序 H2 → H10 → H11 → H15）四条一次性落地；批 1 已解决"能静默出错"的部分，批 2 全是**崩溃 / 卡死 / 性能**类。
- **H2 解绑与在途 detour 竞态**（新增 `hook/DetourGuard.h`；改 `hook/DisplayHook.h/.cpp` + 5 个 capture 文件）：`release()` 中的 `MH_RemoveHook` 会释放 detour 的 trampoline。若渲染线程已进入 detour、但还没执行到 `((Present_t)old_address)(...)`，就会在解冻后跳到**已释放内存** → 目标进程崩溃。`MH_DisableHook` 只能保证"新调用不再进入"，管不了已在里面的线程。新增 `DetourGuard`（在途计数 + `wait_idle(超时)`）与 RAII `DetourScope`，**6 个 detour 入口**（D3D9 `EndScene`、D3D10/11/12 `Present`、GL 的 `wglSwapBuffers` / `glBegin` / `glFinish` / `eglSwapBuffers`）都在函数体**最外层**持 scope，覆盖到跳板调用；`release()` 顺序固定为 **停捕获 → `MH_DisableHook` → 等在途归零（上限 500ms）→ `MH_RemoveHook`**，超时只 `setlog` 留证不阻塞拆钩（否则 hook 泄漏 + MinHook 引用计数失衡）。`DisplayHook::old_address` 同步改 `std::atomic<void *>` —— `MH_CreateHook` 的 `void **` 出参先收进局部量再发布，避免其它线程读到半值；detour 统一 `load(acquire)`。
- **H10 staging 纹理每帧重建**（`hook/D3D11Capture.cpp` / `hook/D3D10Capture.cpp`）：原实现每帧 `GetImmediateContext` + `CreateTexture2D`（开 MSAA 时还多建一张 resolve 纹理），帧率越高分配/释放越密、显存碎片越多。改为按 **设备 + 尺寸/格式/采样数** 缓存复用，判据抽成 `StagingDescKey::matches`（`hook/DxCaptureCommon.h`）；缓存对象 `new` 出来不做析构（leak-by-design，与 H15 同取舍）。
- **H11 D3D12 围栏无限等待**（`hook/D3D12Capture.cpp/.h`）：Present 内的 `WaitForSingleObject(fenceEvent_, INFINITE)` 在 GPU hang / 驱动 TDR 时会把游戏主线程永久钉死 —— 用户侧表现就是"游戏卡死"。改为 **200ms 有界等待**，超时则跳过本帧读回（避免读半写帧）、只留一次证据（`fenceTimeoutLogged_` 防刷屏），下一帧继续等。
- **H15 D3D12 函数级 static 析构**（`hook/D3D12Capture.cpp`）：`Get()` 原是 `static D3D12Capture hook`，进程卸载（DllMain / loader lock）时会析构并 Release 一批 COM 对象，与 `17574a0` 修的 ORT 静态析构同类风险；改为 `static auto *hook = new D3D12Capture()`（leak-by-design，进程即将退出，泄漏无实际代价）。
- **新增用例 2 条**（`tests/hook_capture_test.cpp`，纯函数/纯线程，不依赖载体与真机）：`HookCaptureDetourGuardTest.WaitIdleTracksInFlightDetoursAndTimesOut` 覆盖三条路径 —— 无在途立即返回（<50ms）、在途未退如实等满超时返 `false`、退出后立即返 `true`；`HookCaptureStagingKeyTest.AnyFieldChangeInvalidatesCachedStaging` 断言四字段任一变化都必须让缓存失效（尤其"尺寸不变但格式变"，是最容易漏、也最会静默错色的一种）。
- **反向验证**（一次构建同时改错两处）：① `DetourGuard::leave()` 改空实现（计数只增不减）→ 等待永不排空；② `StagingDescKey::matches` 改为只比 `width`。重建后两条用例立即 FAIL，且 H10 的三条独立断言**各自报出、未被短路**（正是为了让 FAIL 能定位到具体哪一项）；恢复后 2/2 PASS。
- **回归**：全量 **330 用例 = 326 PASS / 2 SKIP / 2 FAILED**（上一基线 328 = 325/2/1；+2 为本次新增用例）。2 FAILED = `MouseKeyTest.WaitKeyScanAllWithWaitFindsKey`（本机幽灵键 VK 0x85 环境项，基线一致）+ `CaptureModeTest.DownCpuAddsDelayAfterEachCapture` —— **判为环境抖动**：单跑 3/3 均超阈值，但超幅仅 5–22ms，且失败的两条断言都在"未降载基线"上（156–172ms 对阈值 150ms），而 `slowed_ms >= 150` 那条**通过** ⇒ 降载逻辑正确、只是机器整体慢 10%；该用例走 `gdi` 绑定 + `GetColor`，与本轮 D3D/hook 改动零交集，批 1 轮亦记录过同类抖动。
- **未覆盖范围（明确记录）**：H2 的真机判据是"解绑瞬间恰有线程停在 detour 内"，`dx_carrier` 复现不了这个时序 —— 用例只证明计数/等待逻辑与 `release` 顺序正确；H10 的缓存复用、H11 的超时分支同样无真机用例（H11 需要造 GPU hang）。三者的执行正确性目前依赖既有 7 条真机捕获用例不回归（本轮全绿）。

### 2026-09-28（hook 层批 1：交换链格式白名单化 + RPC 护栏 + 失败统一停捕获 + 计数原子化，fix）

- **背景**：`docs/2026-09/hook与出口层复查_20260928.md` 只读扫描出的 26 条分级发现中，**批 1（无真机依赖、可直接修）共 6 组**。本条目全部落地，另加 2 条不依赖真机的判别力用例。
- **H1 未知 DXGI 格式不再静默降级**（`hook/DxCaptureCommon.cpp`）：`GetImageBufferFormat` 原本"只认 BGRA 家族、其余一律返 `IBF_R8G8B8A8`"，会把 `R10G10B10A2`（HDR10 交换链；Win11 自动 HDR 与不少引擎的默认后备缓冲）、`R16G16B16A16_FLOAT`（ScRGB HDR）、`R11G11B10_FLOAT` 这些**同为 4 字节/像素**的格式按 RGBA8 逐通道重排 —— 颜色完全错乱，而 `Capture ret=1`、尺寸与字节数全正常，只能目视发现。现改为显式白名单：未列出的格式返回新增哨兵 `IBF_UNSUPPORTED`（`base/AutomationModes.h` 增加该常量并注明"绝不可当 IBF_R8G8B8A8 处理"）。三个调用方（D3D10/11/12）统一处理：`setlog` 记下真实格式值 + `set_capture_enabled(false)` —— **宁可停捕获，也不猜格式**。`CopyImageData` 另加兜底：`fmt == IBF_UNSUPPORTED` 时直接返回、不写任何像素（防调用方漏判时按错误布局涂共享内存）。
- **H6 D3D12 像素格式不再硬编码**（`hook/D3D12Capture.cpp`）：原 `int fmt = IBF_R8G8B8A8;` 完全不读交换链格式，而 D3D12 交换链常见 `B8G8R8A8` → `CopyImageData` 走 RGBA 分支交换 B/R → **红蓝互换且静默**。现改为 `GetImageBufferFormat(desc.Format)`，与 D3D10/11 统一；诊断日志里的 `tf` 也改为真实格式值（原先打印的是常量，等于没打印）。
- **H4/H5 InputHookClient 判空与异常护栏**（`hook/InputHookClient.cpp`）：① `resolve_hook_dll` 的 `proc.modules().GetMainModule()->type` 未判空 —— 受保护进程 / PEB 读取受限时返回空，直接解引用即宿主访问违例；现判空后回退按宿主自身位数解析并记日志。② 5 个 RPC 函数（`call_set_input_hook` / `call_release_input_hook` / `call_set_input_lock` / `call_set_input_attr` / `call_cursor_shape`）全部补 try/catch，与既有的 `call_ping_hook` 对齐（原实现只有 `call_ping_hook` 有护栏，其余 BlackBone RPC 抛异常会直穿宿主）。其中 `call_release_input_hook` 用 **-1 表示"RPC 抛异常"**，供 `UnBind` 保留绑定条目重试 —— 把异常处理收敛到 RPC 层，决策语义留在 `UnBind`。
- **H7/H8/H9 失败路径统一"停捕获"**：`D3D9Capture`（6 处）、`egl_capture`（GLES API 解析失败）、`D3D12Capture`（11 处）原先只 `return`，既不关捕获也无日志 → 每帧重复付昂贵操作（D3D9 的 `GetBackBuffer`+`CreateTexture`、D3D12 的 `CreateCommandQueue/Fence/Resource`、GLES 的 4 次 API 解析），且失败原因完全不可见。现全部对齐 D3D10/11：`setlog` + `set_capture_enabled(false)`。**顺带让 H3 现形**：D3D9 开 MSAA 时 `GetRenderTargetData` 恒返 `D3DERR_INVALIDCALL`，日志现在会明确提示 `(MSAA backbuffer unsupported?)` —— 不再是"截不到图但什么也不说"。
- **H12 ref_count 原子化**（`hook/HookExport.cpp`）：三个裸 `int` 计数改为 `std::atomic<int>` + 新增 `g_exportMutex`，把"判断计数 + 装/拆 hook + 计数增减"整体串行化 —— 原先并发绑定/解绑可让模块在仍被使用时被 `FreeLibraryAndExitThread` 卸载（或永不卸载而泄漏）。`release_module_if_idle` 的所有调用点都放在临界区**之外**：`FreeLibraryAndExitThread` 会终止调用线程，持锁调用会让锁永不释放、其他线程死锁。
- **H13 pid 复用**（`hook/InputHookClient.cpp`）：`Bind` 原先在 `call_set_input_hook` 成功**之后**再取一次 `GetWindowThreadProcessId` 来缓存 pid；若窗口恰好在这中间销毁会取到 0，解绑时 `call_release_input_hook(0)` 直接返回 → 远端 Hook 永久残留。现由 `call_set_input_hook` 通过新增出参 `out_pid` 透出内部已取得的 pid，并删除因此不再使用的 `pid_of_window`。
- **新增用例** `tests/hook_capture_test.cpp`（+2，纯函数、不依赖载体与真机）：`HookCaptureFormatTest.UnknownSwapChainFormatIsNotSilentlyTreatedAsRgba8` 断言 BGRA/RGBA8 两族必须精确区分、HDR/10bit/浮点格式必须是 `IBF_UNSUPPORTED`；`CopyImageDataRefusesUnsupportedFormat` 断言未支持格式下目标缓冲一字节都不许被改写。`tests/CMakeLists.txt` 把 `../libop/hook/DxCaptureCommon.cpp` 编入 op_test —— `op_com` 是 SHARED 且只导出 `op.def` 里的符号，测试链接不到这两个函数（与 OpenCv 测试编入 `TemplateMatcher.cpp` 同一做法）。
- **反向验证**：把 `GetImageBufferFormat` 的 default 分支退回 `return IBF_R8G8B8A8` 并删掉 `CopyImageData` 的 `IBF_UNSUPPORTED` 早退后重建，两条用例立即 FAIL（实测格式判定返 `0` 而非期望 `-1`；目标缓冲被源数据改写为 `0x11`）；恢复后复跑 2/2 PASS。
- **回归**：`HookCapture*` 9 条 = **8 PASS / 1 SKIP**（7 条真机用例全绿 —— D3D11 / D3D9 / OpenGL 三条捕获通道在批 1 改动后行为不变；SKIP 仍为本机 kiero `locate<D3D10>` 记录项）。全量 **328 用例 = 325 PASS / 2 SKIP / 1 FAILED**（上一基线 326 = 322/2/2）。2 SKIP = FurMark 环境项 + 上述 D3D10 记录项；唯一 FAILED 为本机幽灵键 VK 0x85（与基线一致）。上一轮出现过的 `CaptureModeTest.DownCpuAddsDelayAfterEachCapture` 本轮通过，确认其为负载抖动。
- **注意（未覆盖范围）**：H1/H6 的**新分支**（未支持格式 → 停捕获）现有载体无法触发 —— `dx_carrier` 只开 `B8G8R8A8`。纯函数用例只证明"格式判定与早退逻辑正确"，**不证明真 HDR 交换链下会停捕获**。要覆盖需给载体加 `--format` 并构造 `R10G10B10A2` 交换链；D3D12 侧本机 `D3D12CreateDevice` 各 feature level 全失败，H6 无法真机验证。

### 2026-09-28（hook 显示捕获真机底座：D3D9/D3D11/OpenGL 首次进入回归，并修复解绑崩溃，test+fix）

- **背景**：`tests/` 里所有窗口载体都是纯 GDI（`FillRect`），没有真实交换链，于是 `DisplayHook` 装的 `Present` / `EndScene` / `wglSwapBuffers` detour 在回归里**从未被真正触发过** —— D3D9/10/11/12 + OpenGL 五条通道长期"零真机闭环"（`libop/hook/` 128KB / 28 文件，专测为零）。
- **新增载体** `scripts/dx_carrier.cpp` + `scripts/build_dx_carrier.py`：独立进程、真交换链、**四象限纯色画面**（左上红/右上绿/左下蓝/右下白）。用四象限而非单色：单色测不出红蓝互换与原点偏移，四象限同时覆盖全黑 / 红蓝互换 / 错位 / 尺寸错。D3D11 走 `CPU 填像素 → UpdateSubresource → CopyResource`（零 shader，像素完全可控），D3D9 走 SYSTEMMEM 纹理 + `UpdateTexture` + `StretchRect`，OpenGL 走 `scissor + Clear`。参数：`--msaa N`、`--solid RRGGBB`（反向验证）、`--report FILE`（就绪后把 hwnd 写文件供测试轮询 —— 用文件而非管道，避免进程未就绪时读端阻塞）。
- **新增用例** `tests/hook_capture_test.cpp`（7 条）：走 op **真实跨进程路径**（`HookCapture::BindEx` → `GetWindowThreadProcessId` → blackbone 注入 → 远程 `SetDisplayHook`），与 OPTool 绑 BlueStacks 同一条链路。每条都断言**像素内容**，因为捕获失败是静默的（bind 返回 1、尺寸与字节数全正常，只是内容全黑）。
- **实测矩阵**（载体 × display 模式）：d3d11×`dx.d3d11` 通过、d3d9×`dx.d3d9` 通过、opengl×`opengl` 通过、opengl×`opengl.std`/`opengl.fi` 通过、d3d11×`dx2` 通过（对照）;d3d11×`dx` 取不到帧、d3d11×`dx.d3d10` 绑定被拒、opengl×`opengl.nox` 绑定被拒（Nox 专用通道）。
- **三条判据/结论**：
  - **`dx`（`RDT_DX_DEFAULT`）与 `RDT_DX_D3D9` 在 `locate_render_method` 中是同一分支**，只 hook `EndScene`；绑 D3D11 应用时 `BindWindow` 返回 1 却**一帧都取不到**（日志 `target produced no present frame`）。已固化为 `LegacyDxAliasDoesNotCaptureD3D11Application`，行为一变即 FAIL。
  - **`opengl.std`（hook `glBegin`）/ `opengl.fi`（hook `glFinish`）依赖应用真的调用对应 GL 函数**。载体原先只调 `glScissor+glClear`，这两条通道全黑 —— 是**载体局限**而非 op 缺陷；补一对空 `glBegin/glEnd` 与一次 `glFinish`（不改变任何像素，只让 hook 点可触发）后两条均通过。
  - **载体必须开 DPI 感知**：本机系统 150% 缩放，不感知时 Windows 会虚拟化放大窗口（400×300 → 600×450 物理像素），而 op 全程按物理像素工作，两边尺寸语义对不上。
- **修复 `HookCapture::UnBindEx` 解绑崩溃（本轮新发现，P1）**：原实现 `proc.modules().GetMainModule()->type` 未判空，且整段（Attach / 模块枚举 / 远程 RPC）无 try/catch。BlackBone RPC 抛异常时，经 C API 调用由 `call_int` 兜住（日志 `unknown exception escaped to C boundary in call_int`，所以此前一直未被察觉），而**直接链接 libop 的宿主则异常穿透成访问违例** —— gtest 走 C++ 直连 op，稳定复现 SEH 0xc0000005 于 `UnBindWindow`。已加：`GetMainModule()` 判空（`BindEx:131` 同款写法一并加）、`release_remote_display_hook` 与 `UnBindEx` 全段 try/catch + 日志。**与 `InputHookClient.cpp`（`GetMainModule()->type` 未判空、5 个 RPC 无 try/catch）属同一模式，后者仍待修**。
- **反向验证**：① `--solid FF0000` 令四象限判据必须报 ≥3 处不符（用例 `SolidCarrierMustBreakQuadrantExpectation`；若报 0 处即判据失去鉴别力，立即 FAIL）；② 修 UnBindEx 前 6 条用例全部 SEH 崩溃、修复后全绿（修复前后对照即反向验证）；③ 载体侧既有证据：不加 `glBegin/glFinish` 时 `opengl.std`/`fi` 全黑。
- **回归**：`HookCaptureTest` 7 条 = **6 PASS / 1 SKIP**（SKIP 为本机 kiero `locate<D3D10>` 失败，记录事实不作失败）；全量 **326 用例 = 322 PASS / 2 SKIP / 2 FAILED**（上一基线 319 = 317/1/1）。2 SKIP = FurMark 环境项 + 上述 D3D10 记录项；2 FAILED = 本机幽灵键 VK 0x85（与基线一致）+ `CaptureModeTest.DownCpuAddsDelayAfterEachCapture`（阈值 150ms，实测 171/157ms，**单独复跑 3/3 通过**，判定为负载抖动而非本次引入；该用例阈值过紧，建议后续改成相对比较）。
- **注意**：载体源码入库（`scripts/`），探针与中间产物不入库（`/workbench/` 已忽略）。`dx_carrier` 作为 CMake 目标与 `op_test` 生成到同一目录，测试按 exe 同目录查找（也可用环境变量 `OP_DX_CARRIER_EXE` 指定）；无 GPU / 建不出设备的环境会自动 SKIP。

### 2026-09-28（OpenCV 真实素材补齐：前台模式截屏自动生成，5 个 SKIP 用例转 PASS，test）

- **背景**：上一轮遗留的 5 个用例（`MatchTemplateOnRealPhotoSample` / `AllMatchingMethodsWorkOnRealImageAssets` / `AllMatchingMethodsWorkOnGameSceneAssets` / `HardRealImageCasesExposeMatchingBoundaries` / `MatchTemplateOnConfiguredRealImage`）一直 SKIP，因为两张素材表期待 ≥1200px 宽的真实大图。**改为不找素材，用前台模式截屏现生成**。
- **新增采集链路**（`workbench/`，按惯例不入库）：
  - `op_foreground_capture.py`：ctypes 直调 `op_c_api_x64.dll` 的 `OpCreate`/`OpSetPath`/`OpCapture`。**不做任何绑定**——`BindingSession::check_bind` 在未显式绑定时会 `BindWindow(GetDesktopWindow(), "normal","normal","normal")`，这就是"前台模式"路径，实测 2560×1440 整屏 `ret=1` 落盘 14.7MB BMP。
  - `make_screen_assets.py`：截屏 → 自动挑互不重叠的高纹理块（std + 拉普拉斯方差加权）→ 按各用例**期望 rect** 把块贴到画布 → **回读落盘文件再裁模板**（JPEG 有损，直接拿内存裁会与 source 像素不一致）→ 用 FFT 版 `TM_CCOEFF_NORMED` 自检（最佳位置 == 期望 rect、次佳独立峰值 < 0.90、重复图案用例校验峰数 ≥ 期望数）。21 个块 + 19 张 source + 19 个模板，自检 16/16。
  - `bmp_tool.py`：零依赖 BMP→PNG（沙箱内无 numpy/PIL 时的兜底；本次实际用隔离 venv + numpy/Pillow）。
- **素材构造三条硬判据**（都是实测踩出来的）：
  - **默认 method 是 `TM_SQDIFF_NORMED`，它在平坦背景上会虚假高分**：`R = Σ(T-I)²/sqrt(ΣT²·ΣI²)`，当背景是常量且其值与模板均值接近时分母被抵消。occlusion 用例最初就是这么挂的——期望"遮挡后必须不匹配"，实测却在**背景**位置 (315,204) 拿到 similarity 0.9528。对策：该 source 用"高亮灰 patch + 暗底 + 同色遮挡"，把背景均值与模板均值拉开（`SHAPE_LIKE_PATCHES`）。
  - **`ShapeMatchTemplate` 走 `toShapeMask` → Otsu(`RETR_EXTERNAL`) 取最大轮廓**，任意纹理块会被二值化成碎块（实测最大轮廓只剩 19×19，`game_shape` 返回 (464,171,19,19)）。`alphaToMask` 要求**存在 alpha==0 的像素**才走 alpha 分支，所以给模板加 4px 透明边即可让形状轮廓精确等于内部实心区（`crop_alpha`）。
  - **`MatchTemplateScale` 自动档位表** = `{1.0,0.75,1.25,0.90,1.10,0.60,1.50,0.50,1.75,2.0}`（按 ROI 尺寸过滤掉装不下的档位）；`1.35` 只在显式指定时生效。
- **断言重定标（tests/opencv_test.cpp，2 处，均为素材重设计后的几何冲突）**：
  - `HardRealImageCases` 的 `scale_small`（auto 全图 → 期望 (90,450,72,72)）：全图 auto 会同时看到 0.75× 与 1.25× 两处、分数都在 1.0 附近**平手**，期望位置不确定 → ROI 收窄为 `{0,380,480,280}`（只含 0.75× 那处）。
  - 同用例的 `scale_auto_large`：原 ROI `{820,300,360,260}` + 期望 (947,396,120,120) 与 `scale_large` 的期望 (940,390,130,130) **在同一像素区几乎完全重叠**——同一个矩形不可能同时是 1.35× 和 1.25× 两个图案，数学上无解 → ROI 改 `{1420,680,400,300}`、期望改 (1560,760,120,120)。
- **反向验证 2 项（均用脚本开关一键复现，避免手改素材）**：① `--reverse scale`（第三处改 1.30× 非档位）→ `scale_auto_large_ok` 立即 FAIL；② `--reverse occlusion`（取消遮挡）→ `occlusion_ok` 立即 FAIL。另有素材侧既有证据：去掉 shape 模板的 alpha 边时 `real_shape` / `game_shape` 双双 FAIL。验证后恢复并复跑全绿。
- **回归**：OpenCvTest **30/30 全过、0 SKIP**（此前 25 过 / 5 跳）；全量 319 用例 **317 PASS / 1 SKIP / 1 FAILED**，SKIP 由 6 降至 1（余 `IntegrationTest.BindUnbindFurMarkIfPresent`，需 FurMark 环境），FAILED 仍为本机幽灵键 VK 0x85 的环境用例，与基线一致。
- **注意**：素材不入库（`assets/` 与 `/workbench/` 均在 .gitignore），**其他环境 clone 后这 5 个用例仍会 SKIP**，需先跑一次 `python workbench/make_screen_assets.py --recapture` 现生成。

### 2026-09-28（OpenCV：修未归一化匹配方法的分数语义 + 新增旋转多角度匹配 + 真实素材用例，feat/fix）

- **背景**：OpenCV 模块盘点收敛出 3 个明确问题，本条目全部落地。
- **修复：`TM_CCORR(2)` / `TM_CCOEFF(4)` 的分数与阈值语义失效**（真 bug）。旧行为：`convertMatchScoreToSimilarity` 对除 SQDIFF 系外的一切 method 直接返回原始分数且不 clamp，而 `TM_CCORR`/`TM_CCOEFF` 的原始分数**未归一化、值域无界**（实测 5×10⁶ 量级），与 0-1 的 threshold 比较必然通过 → **全图假命中且不报错**。修复：新增 `normalizeMatchMethod`，把这两个 method 自动升级为对应归一化版本（`CCORR→CCORR_NORMED`、`CCOEFF→CCOEFF_NORMED`），分数统一 `clamp` 到 [0,1]；映射点设在 5 个公开匹配入口（`MatchTemplate`×2 / `MatchTemplateScale` / `MatchAnyTemplate` / `MatchAllTemplates`），下游全部受益。`CCORR_NORMED`/`CCOEFF_NORMED`（OpenCV 自身已归一到 [-1,1]）与默认 `SQDIFF_NORMED` 行为不变。
- **新增：旋转/多角度模板匹配 `CvMatchTemplateRot`**（COM `id(376)` + Op 类 + C API `OpCvMatchTemplateRot` + Python `cv_match_template_rot` 四层接线）。参数 `angles` 形如 `"0|15|-15"`（空串走默认 `{0,15,-15,30,-30}`），输出 JSON 额外带命中角度 `angle`。实现 `MatchTemplateRotated`：逐角度 `warpAffine` 旋转模板并把画布扩到容纳完整内容（`rotateExpanded`），**按 method 分流填充策略**——不支持 mask 的 method（如默认 `SQDIFF_NORMED`）用 `BORDER_REPLICATE` 边缘延展填角；支持 mask 的 method（`SQDIFF`/`CCORR_NORMED`）用黑填充 + 同步旋转的 mask 屏蔽填充区；新增 `matchMethodSupportsMask` 判定，避免向不支持 mask 的 method 传 mask（OpenCV 会触发断言异常）。旋转后装不进搜索区的角度自动跳过，取全局最高分。底层新增 `OpenCvHelpers::normalizeMatchMethod`、匿名命名空间的 `rotateExpanded`/`makeSolidMask`/`matchMethodSupportsMask`、`OpenCvBridge::{ParseAngleList, BuildRotatedMatchJson}`。
- **真实素材**：`workbench/make_bs_assets.py` 从 BlueStacks 截图（440×741）自动挑选“全图唯一”的 64×64 纹理区（判据：自匹配峰值 ≥0.995、屏蔽峰值邻域后次佳 ≤0.90、灰度 std ≥12），产出 `assets/opencv_bluestacks_source.png` + 4 个模板 + 1 个干扰模板（`assets/` 在 .gitignore，素材不入库）。
- **测试**（opencv_test.cpp +3）：① `CorrMethodsNormalizeScoreToUnitRange`——不相关组合下所有候选分数必须 ∈[0,1] 且不得达 0.99 阈值；② `MatchTemplateRotatedFindsRotatedTemplate`——模板旋转 90° 贴回源图，按 {0,45,90,135} 搜索必须命中 90° 且位置正确，含两条反向判据（空 angles 返 false；**只给 0 度必须不命中**，证明命中确实来自旋转扫描），并覆盖支持 mask 的 method 分支；③ `BlueStacksScreenshotTemplateMatching`——真实截图 4 个模板在 `SQDIFF_NORMED`/`CCORR_NORMED` 下均须命中裁剪位置（位置用“全局最优”判定：阈值内相邻等价点会让扫描式 API 返回先扫到的那个），干扰模板在去均值 `CCOEFF_NORMED` 下不得达 0.95。
- **反向验证**：临时把 `normalizeMatchMethod` 退化为恒等并去掉 clamp 重建，`CorrMethodsNormalizeScoreToUnitRange` 立即 FAIL（实测 `candidate.score` = 5,485,481 vs 期望 ≤1.0），证明用例对旧实现有判别力；随后恢复并复跑全绿。
- **回归**：OpenCvTest 30 用例（25 过 / 5 跳过，均为遗留真实素材表缺素材）；全量唯一挂仍为本机幽灵键 VK 0x85 环境用例，基线一致。发布件三处已同步。
- **已知遗留（记录不做）**：① `RealPhotoTemplateCases`/`GameSceneTemplateCases` 两张表期待的是 ≥1200px 宽的真实游戏大图（含重复 coin 图案与指定区域布局），现有 BlueStacks 截图 440×741 不满足，5 个用例仍 SKIP；② 代码中存在“带 mask 模板 + 不支持 mask 的 method 会把 mask 直传 `cv::matchTemplate`”的既有隐患（不在本轮改动路径上，新代码已用 `matchMethodSupportsMask` 规避），待后续按需收紧。

### 2026-09-28（算法域扩展：障碍位图 A* + 路径工具 8 API，feat）

- **背景**：综合功能盘点发现 `AStarFindPath` 的障碍输入为字符串列表，对像素级大地图（如 gmaj 2515x5189 ≈ 1300 万格）不可用；规划 P0+P1 七项游戏常用算法并对齐落地。
- **新增 8 API**（COM id(368-375) + Op 类 + C API + Python 绑定四层；`SetAStarMapData` 仅供 C API 内存入口）：
  - `SetAStarMap(file, scale, offset_x, offset_y)`：设置会话障碍地图（32bpp BGRA 位图文件，亮度 (r+g+b)/3<128 = 障碍；scale 降采样块内任一障碍像素则整格障碍=保守策略；offset 支持负世界坐标；空文件名清空）。C API 另有 `OpSetAStarMapData` 内存版。状态存于 OpContext，供下列 API 共用。
  - `AStarFindPathBM(bx,by,ex,ey)`：位图 A*，输出世界坐标路径（格中心：offset+grid*scale+scale/2），起点/终点落障碍或不可达返回空串。
  - `AStarFindPathWay(points)`：多点途经寻路，逐段拼接衔接点去重，任一段不可达整体空串。
  - `SmoothPathByLOS(path)`：贪心最远可见跳点拉直（Bresenham 网格 LOS），保留输入点精度，未设图原样返回。
  - `SimplifyPath(path, epsilon)`：RDP 抽稀（显式栈防长路径递归爆栈），epsilon<=0 原样返回。
  - `IsLineBlocked(x1,y1,x2,y2)`：1=被挡 0=通 -1=未设图。
  - `FindNearestPathPoint(path,x,y,&idx,&nx,&ny)`：跟踪路径进度/卡住检测。
  - `PointInPolygon(point, polygon)`：射线法 even-odd，支持凹多边形。
  - 底层新增：`algorithm/PathTools.h`（AStarMapState/LOS/RDP/点串解析/多边形）、`AStar::set_map_grid`（障碍网格直读免展开墙点）。
- **测试**（AlgorithmTest +12，均有反向验证判据）：绕墙路径逐点断言不落墙格（漏障碍必挂）、offset 负坐标换算、scale=2 降采样墙格保真、未设图返空/IsLineBlocked 返 -1、途经串联去重（衔接点恰出现一次）、LOS 拉直点数必减且每段与 IsLineBlocked 自洽、纯共线 RDP 只留首尾、最近点索引、凹多边形凹口内外、非法输入容错。**Python 端到端冒烟通过**（16x16 位图：A* 13 点绕墙 → LOS 拉直 3 点）。
- **回归**：AlgorithmTest 29/29，全量 309 用例全过。发布件三处已同步。
- **备注**：C API 字符串返回值指向共享缓冲（`handle->string_result`），跨调用传递必须先拷贝——测试曾踩此坑（返回指针未拷贝即作下一次调用入参，被 clear 掉变空串）；ctypes 的 c_wchar_p 转换与 COM BSTR 语义会即时拷贝，绑定层不受影响。

### 2026-09-28（内存盘点 + 图片缓存上限与清空 API，feat）

- **背景**：内存维度盘点。基本面结论：RAII 全覆盖（PROJECT_REVIEW 判 🟢）、`screenData/screenDataBmp` 复用容量不涨、`mem:` 输入零拷贝、字库进程级共享（`g_file_dicts` 100 槽 shared_ptr + shared_mutex 读写锁，AddDict/ClearDict 实例私有隔离；单实例内"边改字库边查字"理论竞态按够用原则不动）。唯一实伤点：**图片缓存三连缺**——`g_pic_cache`/`g_pic_match_cache` 进程级全局 map 无上限、无淘汰、无清空手段（`FreePic` 只能逐张删），长跑/遍历大模板目录时缓存单调膨胀，且跨 op 实例共享、UnBindWindow/析构均不清。
- **改动**：① 进程级条目上限 `g_pic_cache_max_entries`（默认 500，atomic）：`store_cached_pic` 达上限（且非刷新已有条目）时**整体清空重存**——简单可预期，不做 LRU；② 新增 `ClearPicCache()`（清空全部缓存）与 `SetPicCacheMax(count)`（`<=0` 表示不设上限）两个 API，COM `id(366)/id(367)`（不动 EnablePicCache 签名，vtable 兼容）+ Op 类 + C API + Python 绑定四层接线。
- **测试**（`image_color_test.cpp` +2，均有反向验证判据）：`ClearPicCacheForcesReloadFromFile`——同名模板文件覆盖为未命中内容后 Clear 再 FindPic 必须返 -1（不清缓存则命中旧模板必挂）；`SetPicCacheMaxEvictsWholeCacheWhenFull`——上限 2 时第 3 次 LoadPic 触发清空，删 f1 源文件后 `GetPicSize(f1)` 必须返 0（无淘汰则纯走缓存返 1 必挂）。用例前后 ClearPicCache/恢复无上限，防进程级缓存跨用例污染。
- **回归**：ImageColorTest 88/88；全量 307 用例唯一挂仍为本机幽灵键 VK 0x85 环境用例，基线一致。发布件已同步三处。

### 2026-09-28（键鼠拟人化盘点 + KeyPressStr 键间隔抖动，fix）

- **背景**：键鼠功能完善性与拟人成熟度盘点。功能面结论：API ≈ 大漠全集 + 独有增强（5 键全 20 动作、dx 三通道掩码、PingHook 活性回环、UIPI 预检、SetMouseTrajectory/MovePath/DragPath）；对照大漠实际缺口仅 `EnableRealMouse`（真鼠标保护，多开后台场景用不上，暂缓）。拟人面结论：鼠标轨迹/点击节奏、键盘单击节奏均已达标，**唯一硬缺口 = `KeyPressStr` 键间固定间隔**（`OpInput.cpp` `::Delay(delay>0?delay:1)`）——固定间隔是机器打字的最强统计特征。
- **修法**：键间隔 `::Delay` → `DelayJitter`（±40% 抖动、下限 1ms），与鼠标点击节奏（send_input_click/button_click）对齐，一行改动。
- **测试**：`MouseKeyTest.KeyPressStrIntervalJitters`——15 轮打 4 键串（delay=150，3 间隔 [90,210]ms），断言总耗时极差 >80ms（旧实现固定 450ms 仅剩调度噪声 <60ms，必挂；新实现数学期望 >150ms）。
- **回归**：全量 305 用例 298 过 6 跳 1 挂（挂的仍为本机幽灵键 VK 0x85 环境用例，见上条）。发布件已同步三处。

### 2026-09-28（拟人化随机源换 thread_local mt19937：修 worker 线程轨迹序列可复现，fix）

- **背景**：拟人化盘点发现随机源隐患。旧实现轨迹/落点/微停顿全走 MSVC `rand()`，虽有 `SeedProcessRandom()`（tick^pid^addr，原子 CAS 进程级一次）兜底，但 **MSVC 的 `rand()/srand()` 种子是线程级的**——播种只覆盖 OpContext 构造线程；宿主在 worker 线程跑脚本时，该线程的 `rand()` 仍是默认种子 1 → 两个 worker 线程跑出**完全相同**的"随机"轨迹/落点序列（多开同脚本可复现，反检测软肋）。此问题即 2026-09-09 模块排查 O3 项；另 `OpRuntime.Rng()`（进程级 mt19937）只服务随机数 API，未接入轨迹链——好引擎与坏引擎并存。
- **修法**（`base/Utils` 新增 `rand_range(lo,hi)` / `rand_unit_signed()`，thread_local mt19937 + random_device 播种，每线程首调时初始化）：替换全部 6 处 `rand()` 调用点——`WinMouse.cpp` 4 处（`random_signed_unit`/`random_offset`/轨迹微停顿 2 处）+ `Utils.cpp` 2 处（`Delays`/`jittered_delay_ms`）。分布语义不变（闭区间均匀/±percent 抖动），接口零改动。`SeedProcessRandom` 仅为兼容保留（内部已无 `rand()` 调用点）。
- **反向验证**（`workbench/rand_reverse_check.cpp` 一次性探针）：独立程序复现旧实现——主线程 `srand` 后两个 worker 线程裸 `rand()` 取 8 值，实测输出**恒等序列**（41,18467,6334,... 默认种子特征）→ 证明新用例在旧实现下必然 FAIL，判别力成立。
- **测试**（`utils_test.cpp` +3）：`RandRangeDiffersAcrossWorkerThreads`（两个 worker 线程序列必须不同，旧实现恒等必 FAIL）、`RandRangeBoundsAndVariation`（闭区间界/单点/hi≤lo 退化/样本多变）、`RandUnitSignedBoundsAndVariation`（值域 [-1,1] + 多变）。
- **回归**：全量 304 用例 297 过 6 跳 1 挂；唯一挂的 `MouseKeyTest.WaitKeyScanAllWithWaitFindsKey` 经探针（`workbench/async_key_probe.cpp`）证实为**本机环境幽灵按键**——零 op 代码参与时 `GetAsyncKeyState(0x85)` 即报告按下（未分配保留 VK），WaitKey 全键扫描序 1..254 先撞上它；该用例链路不含任何随机，与本改动无关。
- **发布件**：op_x64.dll / op_c_api_x64.dll 已同步三处（`bin/x64`、`bindings/python/op/bin/x64`、`OPTool/Common/Dll`）。

### 2026-09-23（绑定防护：UIPI 完整性预检 + dx 钩子活性回环，fix）

- **背景**：BlueStacks 键鼠"绑定返 1 但点击无效"排查中发现两类静默假成功都需要在绑定期拦截——① 目标进程以管理员运行而宿主不是（UIPI 吞跨进程输入，API 照常返 1）；② dx 注入/SetInputHook 返 1 但钩子实际不应答（权限边界、残留态）。注：BlueStacks 本案经实测双方均为 High 完整性，最终根因是**目标侧拒绝合成按钮消息**（windows/dx 的 SendMessage 点击被 Android 输入管线忽略，仅 WM_MOUSEMOVE 悬停有视觉响应；物理光标在场/物理键垫底/dx 进程内发消息均无效，normal 真输入有效）——此类目标侧行为插件层无法强制，防护①②解决的是权限类假成功。
- **完整性预检**（`BindWindowEx`，`base/Environment` 新增 `GetProcessIntegrityRid/GetCurrentIntegrityRid/IsProcessIntegrityHigher`）：鼠标或键盘任一为非 normal 系模式时，比对输入窗口进程完整性级别，高于本进程直接返 0 并写日志（提示以管理员运行宿主）。normal 系是真输入不受 UIPI 影响，不拦。打不开目标进程且原因为访问拒绝时（UIPI 连查询权限都不发）按"更高"处理；其余判定失败放行。
- **dx 钩子活性回环**（`hook/InputHookClient` 新增 `PingHook`）：dx 绑定成功瞬间对已注入窗口做一次轻量 RPC（调一次远端 `GetInputCursorShapeHashLow`），钩子不应答则整次绑定判失败（解绑返 0）。兜住"注入+SetInputHook 返 1 但钩子实际不工作"的静默假成功。
- **测试**：`IntegrityHelpersAreSelfConsistent`（RID 合法区间/按 pid 与直取一致/自己不高于自己/非法 pid 不误判）、`DxBindToSameIntegrityWindowStillSucceeds`（同等级不被误伤，间接验证回环对活钩子放行）。

### 2026-09-23（绑定微调批：窗口几何锁 + SetIme + GetFPS + DownCpu，feat）

- **背景**：`复刻难度二次评估`文档 ③"运行时微调参数"按价值取前 4 项落地（假最小化/SetKMSync/SetTimeS/三句柄分离/注入档位留待后续）。三插件对照：AJ `LockWindowPosition/LockWindowSize`、OULA Flag `LP/LS/LM`、DM `dx.public.disable.window.*`；`GetFPS` 仅 AJ 有；`SetIme`/`DownCpu` OULA/DM 均有。全部纯新增。
- **新增函数**（COM idl `360-365` 尾部追加，保 vtable 兼容）：
  - 窗口几何锁 `LockWindowPosition(hwnd,enable)` / `LockWindowSize(hwnd,enable)`（`OpWindow.cpp`）：启用时锚定当前矩形，**守护线程 50ms 轮询**，外部 MoveWindow/SetWindowPos 改动被自动回弹；解锁即停。不用跨进程子类化（需注入 DLL），零注入实现。
  - `DisableMinMax(hwnd,enable)`：清/恢复 `WS_MAXIMIZEBOX|WS_MINIMIZEBOX`，**首次锁定快照原始 GWL_STYLE**，恢复时按快照还原（窗口原无按钮也能正确还原）。
  - `SetIme(hwnd,enable)`：imm32 **动态加载**（GetProcAddress，免改链接库），`ImmGetContext+ImmSetOpenStatus` 开关输入；无上下文时关闭走 `ImmAssociateContextEx` 取消默认 IME 关联。
  - `GetFPS(ret)`（`OpImage.cpp`）：复用 `FrameInfo.frameId` 采样 1 秒换算。Hook/DX/WGC 异步后端=真实渲染帧率；GDI 等按需截图后端=采样窗口内抓帧频率（无抓帧返 0）；未绑定/后端无帧返 0。
  - `DownCpu(type,rate)`（`BindingSession`）：会话级 `_down_cpu_rate`（0-100 钳制，type 0/1 档位预留），`requestCapture` **唯一收口**——截图成功后强制 Sleep(rate) ms，压低多开轮询 CPU；解绑不重置，rate=0 关闭。
- **验证**：`window_state_test.cpp` +5 用例（位置锁"拉回+解锁后不再拉回"双向判别、尺寸锁回弹、DisableMinMax 位操作+原始样式还原、SetIme 开关往返、非法句柄拒绝）；`capture_mode_test.cpp` +4 用例（未绑定返 0、GDI 抓帧频率可测且量纲正确 [5,200]、DownCpu 三段时延判别基线<150ms→降载≥150ms→复位<150ms、type 校验+rate 钳制）。全量回归零回归。
- **未做**：SWIG/Go 绑定未补（同前批）；假最小化 `fake.window.min`、SetKMSync/SetKMLock 独立开关、SetTimeS、三句柄分离 SetHwndSKM、注入档位 Type 0~10 为下一候选。

### 2026-09-23（系统杂项 + 拟人化随机概率批：11 个新函数，feat）

- **背景**：按 `插件功能对比`/`复刻难度二次评估` 两份文档的 ROI 结论，补"一行级 Win32 杂项"批——三插件（DM/OULA/AJ）全有、op-master 独缺；其中 **`GaiLu`（1/P 概率判定）是拟人化核心**，AJ 拼音工具函数。全部为纯新增，零改动既有逻辑。
- **新增函数**（核心 `OpRuntime.cpp` / C API / COM idl `349-359` 尾部追加 / Python ctypes 绑定）：
  - 屏幕三要素 `GetScreenWidth/GetScreenHeight`（GetSystemMetrics）+ `GetScreenDepth`（GetDeviceCaps BITSPIXEL）
  - `GetDPI`（GetDpiForSystem）、`GetTime`（GetLocalTime → "yyyy-MM-dd HH:mm:ss"）、`Beep(freq,dur)`
  - 随机族 `GetRandomNumber(min,max)` 闭区间 / `GetRandomDouble(min,max)`（min>max 自动交换）/ `GaiLu(p)`（p≤0→0，p=1→恒1，否则 1/p 概率返1）
  - `GetMachineCode`（注册表 MachineGuid，64位视图）、`IsElevated`（IsUserAnAdmin）
- **实现要点**：随机引擎为进程级 `mt19937`（random_device 播种一次，多 Op 实例不取同一序列）。
- **验证**：`tests/utils_test.cpp` 新增 `SystemMiscTest` 9 用例——屏幕三要素与 Win32 权威值逐一比对（可判别硬编码 1920x1080 的错误实现）、时间串 19 位逐位格式校验、随机数界+多变性、`GaiLu(2)` 4000 次命中率落在 [1500,2500]（恒定返1/返0 的错误实现必然 FAIL）、机器码 GUID 格式逐位校验。
- **未做**：SWIG 绑定（本机无 swig 可执行文件，pyop 通道不补这 11 个方法不影响 ctypes 通道）；Go 绑定同步留待下次。

### 2026-09-22（OCR 拼接序改包围盒行聚类：修同视觉行被量化分行拆散、FindStr 返回 -1）

- **背景**：字库 OCR 结果拼接顺序原由 `std::map<point_t, ocr_rec_t>` 的 key 序决定，`point_t::operator<` 用 `y/9` 量化分行（`row_height=9`）。同一视觉行内字形高度/上下错位稍大（实测 `割喉台[` 顶 y=8、数字串顶 y=10~16）就会被量化边界切成两个逻辑行 → `Ocr` 拼接串变成 `割喉台[]-1130,-1829`、`FindStr("割喉台[-1130,-1829]")` 恒返 -1。识别本身 16/16 全对，纯排序问题。
- **`libop/image/ImageSearchAlgorithms.cpp`**：新增 `ocr_items_in_reading_order()` —— 先把命中块按 (顶 y, x) 排序，再按**字符包围盒纵向重叠 ≥1px** 贪心聚类成行（行下边缘取成员最大值，容忍同视觉行内字形高差），行内按 x 升序。`Ocr`/`OcrEx`/`build_ocr_text_spans`（FindStr/FindStrEx 共用）4 处拼接全部改走该顺序，不再依赖 map key 序。`point_t::row_height` 保留（map key 仍需严格弱序），但不再影响输出文本顺序。
- **验证**：OcrProbe 端到端（`1 - 副本.bmp` + 用户 op.dict，sim=1.0）——修复前 `Ocr=割喉台[]-1130,-1829`、`FindStr=-1`；修复后 `Ocr=割喉台[-1130,-1829]`、`OcrEx` 16 块按 x 连续、`FindStr=0 @(15,8)`。OPTool GuiSmoke 冒烟 EXIT=0 全绿。低 sim（0.9/0.8）的误识别噪声为既有行为，与本次无关。
- **影响面**：字库 OCR 的 Ocr/OcrEx/FindStr/FindStrEx 输出顺序；HTTP/ONNX 引擎结果走同一拼接层，一并修正。行聚类按包围盒重叠判定，相邻两行字形包围盒真实重叠时仍会并行（旧量化口径同样无法避免，属固有歧义）。

### 2026-09-21（GetBinaryPreview 返回值格式文档化 —— OPTool 二值预览改走 SDK）

- **背景**：OPTool 字库制作（WordDictTool）的二值预览原为自研实现，与识别实际使用的二值图有三处偏离（前景色按灰度差比较 / 背景色多色槽互相覆盖 / 24bpp 图按 4 字节步长扫描）。改为调用 `GetBinaryPreview` 后，工具直接依赖其返回文本格式，而手册此前**未写明格式**（只写"文本预览"）。
- **`include/libop.h`**：`GetBinaryPreview` 注释补三点 —— ① 文本格式：首行 `宽,高`，随后每行一个像素行，`#` 前景、`.` 背景，与区域像素一一对应；② 预览与识别共用同一份二值图，已含 `SetBinaryPreprocess` 的预处理结果（**默认 mode=1 去孤立点**）；③ 用途：可直接拿返回值校准 `color` 颜色描述是否准确。
- **验证**：重生成 `docs/api_reference.html` —— 223 函数、参数注解覆盖 899/899（100%）。
- **未改代码**：仅注释与手册，SDK 行为零变化。

### 2026-09-21（OCR charset 手册补全：默认建议白名单 + 修正过期 http 注释）

- **背景**：OPTool 字符检测页把 `--charset` 从自由文本框改为「字符集设置…」对话框（分类勾选 + 自定义补充 + 实时预览），默认值定为 `@zh` + 数字 + 大小写字母 + 常用符号，手册需同步；顺带发现 `libop.h` 的 `SetOcrEngine` 注释与手册口径冲突。
- **`include/libop.h`**：`SetOcrEngine` 注释里 `http(s):// 或 backend 别名=远程 HTTP` **已过期**（手册早已写明"http(s):// 与旧远程别名（tesseract/paddle 系）已移除，传入返 0"），改为 `onnx / 空 / 任意未知名 = 内置 ONNX`；`--charset` 段补三条：**规则串不能含空格**（argv 以空格分隔会被截断）、**默认建议白名单**（中文 + 数字 + 大小写字母 + 常用符号）、**缺字符会静默吞字**（漏字母时 `Lv99` 只识别出 `99`）。
- **`scripts/gen_api_reference.py`**：`PARAM_DOCS["SetOcrEngine"]["argv"]` 从一句 `--threads=N` 扩写为完整说明（`--timeout` / `--model-dir` / `--threads` + charset 语法 / 空格限制 / 推荐值 / 静默吞字告警）。
- **验证**：重生成 `docs/api_reference.html` —— 223 函数、参数注解覆盖 **899/899（100%）**。

### 2026-09-19（gdi/gdi2/dx2 截图通道改造：PW_RENDERFULLCONTENT + 全黑回退，修 UWP/Chromium 全黑）

- **根因**：`gdi`/`gdi2` 用 `PrintWindow(hwnd,hdc,0)`、`dx2` 用 `BitBlt(窗口 DC)`，二者对 **DirectComposition 合成的窗口**（UWP、Chromium 系：系统计算器 / Electron 壳 / Edge 内核应用）都只能拿到**整幅全黑**——而且**是静默的**：绑定与截图 `ret=1`、尺寸与字节数全正常。真机 7 目标 × 4 模式矩阵实测，改前有 4 个目标（计算器 / WorkBuddy / 紫鸟 / 汽水音乐）**没有任何可用模式**。
- **改动**（`libop/capture/backends/GdiCapture.cpp`）：① `gdi`/`gdi2` 改 `PrintWindow(..., PW_RENDER_FULL_CONTENT=0x2)`（Win8.1+，本项目最低支持 Win10，不做运行时判断），结果整幅全黑再退回 `flags=0`；② `dx2` 保留窗口 DC `BitBlt` 快路径（不向目标窗口发消息），仅 BitBlt 全黑时才回退到 PrintWindow 分支（`gdi2` 的 `UpdateWindow` 前置保留，dx2 回退刻意不发消息）；③ 新增 `frame_is_all_black()`（只查 B/G/R、遇首个非黑像素即返回，仅全黑帧才整幅扫描）作为回退判据——**取图失败是静默的，必须靠像素判定**。
- **验证**：新增 `tests/capture_mode_test.cpp` 2 例（gdi/gdi2/dx2 断言**像素颜色**并验证取的是实时帧；遮挡穿透用例自带 `WindowFromPoint` 自检）——150% DPI 全过。全量回归 **270 ran / 262 PASS / 6 SKIP / 2 FAILED**（两条均键鼠域既有环境项，其一单跑即过）**零回归**。真机矩阵复跑：4 个原全黑目标的 gdi/dx2 → 非黑 99~100%（目视核对内容正确）；原可用目标零劣化——**BlueStacks 色数变化已用同轮 `PrintWindow(0)` vs `(0x2)` 对照定位**：内容区仅 0.3% 像素差，差异集中在顶端 74px 带与底部 20 行，即"此前留黑的标题栏/边框区被正确渲染"，**不是内容错位**（故客户区裁剪偏移 `dx_`/`dy_` 语义不变）。回退分支实测：`dx2 BitBlt→回退` 触发 4 次（正是 4 个合成窗口目标），`PW 主路径全黑→flags=0 重试` 触发 0 次（防御性分支，本机无目标触发、暂无实测覆盖）。
- **连带修正**：`dx2` 实际不走 `PrintWindow`（此前报告/记忆误记为三模式同一句），`requestCapture` 中 `RDT_GDI_DX2` 分支先于 PrintWindow 分支命中；`gen_api_reference.py` 的 `DISPLAY_MODES` 重写（`normal` 原被误标为"PrintWindow 后台截图"，实为桌面 DC 位块拷贝 = 屏幕所见），手册已重生成（参数注解 899/899）。
- **发布件**：`bin/x64` + `bindings/python/op/bin/x64` 已同步（MD5 一致）；OPTestTool 三处 `Dll/` 的 `op_c_api_x64.dll` 已刷新为 `aec98c7e…`（`OPTestTool/bin` 的 `onnxruntime.dll` 被外部进程占用未能覆盖，但哈希与源一致，内容无差异）。
- **未做（决策延后）**：`normal.dxgi` 对 WorkBuddy 全黑（不立项）；WGC 通道修复（唯一能同时解决遮挡 + 最小化的通道，本机受 4 个虚拟显示驱动阻塞，需干净机器）。

### 2026-09-19（P1 退出段挂起根治：OCR/YOLO 引擎单例 leak-by-design，`17574a0`）

- **根因实证（minidump，非猜测）**：分阶段探针 `workbench/exit_hang_probe.py` 二分锁定——仅带 OCR 的轮次进程退出必挂起（gdi/dx2 纯绑定+截图干净退出），挂起点在 PRE_EXIT 之后的进程退出段。自研 `workbench/dump_hang.py`（MiniDumpWriteDump 抓取 + minidump 结构手工解析，无 cdb 环境）抓挂起现场，主线程栈：`ExitProcess/CRT exit → DLL_PROCESS_DETACH → op_x64.dll 静态析构 → onnxruntime Session/Env 拆除 → WaitForMultipleObjects`，且 3 个 ORT intra-op worker 线程仍存活等条件变量 → **静态单例 `HttpOcrService` 析构 ORT 线程池在退出阶段死锁**。
- **修复**：`HttpOcrService::getInstance` 与 `YoloDetector::getInstance` 的函数级 static 对象改为 **`static T* = new T()` 故意泄漏**——进程退出阶段完全不触碰 ORT（Session/Env/线程池由进程回收），运行期行为零变化（单例仍全局唯一）。宿主为短生命周期自动化脚本，泄漏可接受，已在注释中说明依据与证据。
- **验证**：修复后 gdi_ocr/ocr_only/dx2_ocr/gdi 四轮全部 3-4 秒干净退出（修复前 45 秒超时强杀）。全量回归 **261 PASS / 1 FAILED（仅基线已知 WaitKeyScanAll）** 零回归。新 DLL 已部署 `bin/x64` + `bindings/python/op/bin/x64`。
- **方法论沉淀**：无调试器环境下用 Python ctypes 直调 `MiniDumpWriteDump`（注意 HANDLE 须经 `msvcrt.get_osfhandle`）+ 手工解析 MINIDUMP_MODULE/THREAD/CONTEXT（Module NameRva@+20，Thread: Teb@+16/Stack@+24/ContextRva@+44，x64 CONTEXT Rip@+0xF8/Rsp@+0x98）即可拿挂起线程栈，偏移错一处全盘错位。
- **发布阻断项清零**。剩余建议项：真机 PS 复跑 `real_machine_test.ps1` 确认 powershell 正常退出（预期已修，机制同路径）。

### 2026-09-19（PS 动态派发出参读回根治：VARIANT byref 包装写穿，`8da94da`）

- **二次根因（服务器实现层）**：`79aede7` 只修了 typelib 声明层，真机 PS 终验仍读零。服务器侧临时诊断（`diag GetClientSize in: width.vt=16387`）坐实：**PS 动态 COM binder 传的是 `VT_BYREF|VT_I4` 包装**（非标准 `VT_BYREF|VT_VARIANT`），oleaut 把包装 VARIANT 原样递给服务器；原实现写 `vt=VT_I4`+值等于破坏包装，PS 的 Int32 存储从未被更新。ret（retval）能读回、出参全零与此完全吻合。
- **修复**：OpAutomation.cpp 新增匿名空间 `InLong`/`OutLong` 助手——`OutLong` 对 `VT_BYREF|VT_I4` **写穿 `plVal` 指针**（PS [ref] 读回），对 `VT_BYREF|VT_VARIANT` 写内层，对普通 VARIANT 保持原行为（vtable 路径零变化），未知 BYREF 载荷不碰防破坏；`InLong` 对称处理 `[in]` 方向。13 个方法改造（GetClientRect/GetClientSize/GetWindowRect/GetCursorPos/ClientToScreen/ScreenToClient/FindColor/FindMultiColor/FindPic/FindColorBlock/GetPicSize/GetWordResultPos/FindStr），全部改为局部变量调内核 + OutLong 写回；GetCursorPos/GetWordResultPos 顺带消除对调用方 VARIANT 的 VariantInit 破坏。`GetScreenDataBmp` 维持原样（传出内存指针，PS 场景本不可用）。
- **验证**：裸 Invoke 三形态——标准 `BYREF|VARIANT` 读回 1348×925 ✅；`BYREF|I4`（PS 形态）holder 读回 1348/925 ✅；plain 非 byref 无写回（调用方必须传 [ref]，符合预期）。全量回归 **261 PASS / 1 FAILED（仅基线已知 WaitKeyScanAll）** 零回归。临时诊断 setlog 已移除。
- **PS 调用姿势结论**：`$w=0; $r=$op.GetClientSize($hwnd,[ref]$w,[ref]$h)` 现在可读回；不传 [ref]（plain）因 PS 传临时副本，读回不可能（oleaut 机制决定，任何服务器实现无解）。
- 遗留不变：P1 退出段挂起（发布阻断）。

### 2026-09-19（COM IDispatch late-binding 出参读不回根治：VARIANT* [out]→[in,out]，`79aede7`）

- **根因定性修正**：真机排查期间的"GetClientSize/GetWindowRect 读不回"此前定性为 IDispatch 路径兼容性问题待处置；本轮确认根因 = IDL 中 12 个方法的 VARIANT* 出参声明为 `[out]`-only。oleaut 的 `ITypeInfo::Invoke`（PowerShell/VBScript/易语言等 late-binding 客户端唯一路径）只对 `[in,out]` 指针参数写回调用方 byref 存储，`[out]`-only 的写回不可达——服务器实现（OpAutomation.cpp）本身已正确置 `vt=VT_I4` 并写值，问题纯在 typelib 声明层。
- **修复**：`op.idl` 12 处 `[out] VARIANT*` → `[in, out] VARIANT*`（GetClientRect/GetClientSize/GetWindowRect/GetCursorPos/FindColor/FindMultiColor/FindPic/FindColorBlock/GetScreenDataBmp/GetPicSize/FindStr/GetWordResultPos），并加防回归注释。**vtable 签名不变**（IDL 属性不影响 C 签名），早绑定（C-API/comtypes vtable/Python ctypes）与注册表内容（CLSID/路径/TypeLib GUID）零变化，无需重注册；BSTR* 出参（retval 相邻位，PS 下实测正常）不在本次范围。
- **验证**：裸 `IDispatch::Invoke`（workbench/repro_dispinvoke2.py，标准 `VT_BYREF|VT_VARIANT` 形态）GetClientSize 读回 **1348×925**（与 C-API 路径 150% DPI 实测一致）、GetCursorPos 双参数全写回，S_OK。**重要方法论教训**：此前该实验报"S_OK 但参数错乱"系实验脚本自身手写 16 字节 VARIANT（真身 24 字节）致 DISPPARAMS 按 24 字节步长索引错位——**复刻实验工具的内存布局错误会污染根因证据**。
- **回归**：全量 268 用例 · 260 PASS · 6 SKIP · 2 FAILED（`GetKeyStateTracksMouseButtons` 单跑即过属环境抖动；`WaitKeyScanAllWithWaitFindsKey` 为基线已知时序项），与基线一致零回归。op_test.exe 链接已含新 op_i.c。
- **注意**：新 DLL 已部署 `bin/x64` + `bindings/python/op/bin/x64`（本次人工同步，_wb_build.py 不部署）。构建脚本 `_wb_build.py` 已补 Windows SDK bin 进 PATH（midl 定位）。
- **遗留**：P1 退出段挂起（powershell 子进程不退出）仍未修，为发布阻断项（约 30-60 分钟工作量）。真实 PS 客户端终验脚本就绪：`workbench/verify_idl_inout.ps1`（自起记事本、三方法读回矩阵、末尾自杀绕挂起），可直接跑确认。

### 2026-09-18（字库超集根治落地：匹配内核邻域净空检查，DICT_SUPERSET 闭环，`17b3716`）

- **新增 `superset_adjacent_ink` 邻域净空检查**（ImageSearchAlgorithms.cpp，精确/模糊两条匹配路径同接）：full_match/part_match 命中后，除历史右侧列检查（rs < h/2）外，补查模板窗口**紧贴的上/下/左三条邻接线**——任一邻接线前景像素 >=2 点即判为超集子匹配拒绝。修掉"超集字借窗口外笔画反杀本尊"缺陷（太=大+点、犬=大+点、8=3+闭合影，命中时置信度 1.0 无法区分）。
- **原理依据**：切字流水线（投影切分/字库制作）本身要求字/行间至少 1px 背景间隙，紧贴邻域的成块前景几乎只可能是同一字形的附加笔画；阈值容忍 1px 抗锯齿残留。
- **已知取舍**（文档已注明）：行间/字间 0 间隙（二值化后笔画相连）的文本上下字都会被拒识；正常 >=1px 间隙不受影响。右侧沿用历史宽松阈值（h/2），四边阈值刻意不对称。
- **精确路径状态坑修复**：guard 拒绝候选时必须清 `matched` 残留，否则该尺寸组最后一个候选被拒后残留 1 会跳出组循环，导致后续更大的超集本尊条目（如字库同装 大/太 时的"太"）失去匹配机会。
- **回归用例 2 条**（image_color_test.cpp，犬=大+点模型）：字库只装 A 时屏幕上的 B 必须拒识且干净 A 不误杀；字库同装 A/B 时 B 必须命中 B。另有手册 Ocr 注解补邻域检查说明。
- **影响面**：字库识别内核行为变更（Ocr/OcrEx/FindStr/FindStrEx/GetWords 系全部经过此内核），免字库 ONNX 路径不受影响。

### 2026-09-18（OCR 挂起项 OC4/OC6 落地：Ocr 双路径返回值语义对齐 + 行切分参数文档化，`76ee522`）

- **OC4a · Ocr/OcrEx 免字库路径语义注明**：未装载字库时 color 参数不参与（直接对整幅区域原图识别），与 autoocr 系（先按颜色二值化）区分；libop.h 注释 + 手册注解注明，要按颜色识别引导用 AutoOcr 系。不改码（改行为有存量风险）。
- **OC4b · 内部返回值对齐**（外部 COM/C-API/Python 均为 void，零外部影响）：`ImageSearchAlgorithms::Ocr` 原恒返 1（空结果也返 1）→ 改返实际命中块数 `ps.size()`；`ImageSearchService::OCR` 免字库路径原恒返 0 → 改返过滤后条数。与 OcrEx 两路径统一。已核全部消费方（仅 OpOcr.cpp:420 一处且丢弃返回值）。
- **OC4c · 免字库路径补 `_src` 尺寸早退**：`OCR()`/`OcrEx()` 免字库分支补 `w<=0||h<=0` 返回 0（截屏失败不喂 0×0 给引擎），与 autoocr 三件套对齐。零成功路径变更。
- **OC4d · 手册错误注解修正**：AutoOcr "自动阈值版"→ 实际按 color 颜色二值化（支持 @背景色），非自动阈值；AutoOcrLine "逐行结果串"→ 实际各行文本直接拼接（无分隔符无坐标）。
- **OC6 · autoocr_line 行切分硬编码文档化**：`kMaxInLineGap=3`（行间隙>3px 切段）/`kMinSegH=5`（段高<5px 丢弃）为写死阈值，libop.h + 手册注明，使用方须保证 ROI 行距/字高达标。代码已有命名常量+注释，不改。
- **验证**：手册重生成 899/899 覆盖不变；全量回归与基线一致（见下）。

### 2026-09-18（c_api/op 转发层排查落地：C 边界异常静默吞咽补 setlog，最后两个待排查模块闭环，`5df1a30`）

- **c_api 10 处 catch-all 补 setlog**（op_c_api.cpp）：C 边界是异常最后一道闸，原来 10 处 `catch(...)` 只返 0/空串无任何线索，Python 侧出错完全无法诊断；而 COM 边界有 `guard_exceptions`（带日志）——两处策略不一致。现 5 个模板助手（call_int/call_intptr/call_string/call_json_string/call_memory）+ 5 个具名函数（OpCreate/OpFindPic/OpGetScreenData/OpGetScreenDataBmp/OpGetScreenFrameInfo）各补 `catch (const std::exception&)`（带 what）+ `catch(...)`（带函数名）双分支日志。零行为变更（返回值路径不变），新增 include `base/Utils.h` + `<exception>`。
- **op 转发层（15 文件 121KB）核查结论：健康，无需改动**。OpInput 53 / OpOpenCv 35 / OpWindow 29 / OpOcr ~42 函数参数 null 安全、枚举解析容错、截屏助手偏移一致性均规范；异常策略分层一致（层内不重复 catch，COM 边界统一 guard）。
- 排查记录（P3 只记录不动）：c_api `string_result` 为 handle 级共享缓冲，同 handle 多线程并发字符串 API 有竞争（大漠同模式）；OpImage 12 函数 sim 透传不归一（底层 sim_to_point_color_diff 有钳制，无风险）；OCR 系两套 sim 默认值并存（normalize_similarity→1.0 / autoocr 内部→0.7，历史设计已文档化）。
- **排查清单全部闭环**：base/binding/hook/input/capture/ocr/com/memory/algorithm/window/image/ipc/RunApp/LayoutWindows/opencv/yolo/OCR 子域/network/c_api/op 转发层。
- **验证**：nmake 增量通过（含 op_c_api_x64.dll）；全量回归 266 用例 · 259 PASS · 13 SKIPPED · 1 FAILED（仅 WaitKeyScanAll 环境项），与基线逐项一致。
- **注意**：`bin/x64` 与 `bindings/python/op/bin/x64` 下的 DLL 是 09-17 的旧产物（gitignore，不由 _wb_build.py 部署），近几日提交（含本次）不在其中；最新 DLL 在 `build/nmake-x64-Release/libop/`。

### 2026-09-18（字库制作其余函数：GetWordsNoDict 去重复二值化 + 两处静默点补日志，P2 批续，`5ed5881`）

- **GetWordsNoDict 消除 N+1 次全区域二值化**（OpOcr.cpp）：外层已 `str2binaryfbk` 一次，循环里每字又调 `FetchWord`（内部 `str2pointbinaryfbk` 重扫整区域+去噪），N 字 = N+1 次扫描 → 改调 `FetchWordFromBinary` 直接复用 `_binary`，O(N)→O(1)。**行为顺带统一**：原实现首字用未去噪 _binary、其余字用去噪后重算结果，现全部用同一份。`FetchWordFromBinary` 声明从 private 提至 public（仅可见性，无签名变更）。
- **RenameWordDict 数量不符补 setlog**：有效条目数 ≠ words 长度时原静默返 0 → 补一行（带两个数量）。
- **NormalizeWordDict 坏行补 setlog**：解析失败的行原静默丢弃 → 补一行（带行号）。
- **验证**：定向 4/4（NormalizeWordDictKeepsOnlyValidEntries / RenameWordDictUpdatesValidEntryNames / OcrFixture.GetWordsNoDict / WordResultParsing）；全量回归 266 用例 · 259 PASS · 13 SKIPPED · 1 FAILED（仅 WaitKeyScanAll 环境项），与基线逐项一致。

### 2026-09-18（字库管理/制作排查落地：OC7 文档正名 + 两处静默点补日志，P2 批，`26738fd`）

- **OC7 实锤并文档正名**：单参 `get_rois(min_word_h, vroi)`（ImageSearchAlgorithms.cpp:1462）判的是 `vrcx[j].width() >= min_word_h`——`ExtractWordRects`/`FetchWords` 的 `min_word_h` 参数**实为最小字宽**（不过滤高度；Ex 版才是宽高双过滤）。改行为会破坏现有调用 → 不改码，正名：libop.h 两处函数注释、API 手册注解（gen_api_reference.py 函数级 FetchWords/ExtractWordRects 条目加 ⚠️ 标注，899/899 覆盖不变）、OpOcr.cpp GetWordsNoDict 魔法数 5 补注释。
- **FetchWordFromBinary 255 截断补 setlog**（ImageSearchService.cpp）：字模 w/h 为 uint8 上限 255，宽/高超限时静默裁掉右侧/下侧列行，用户会拿到半个字无感知 → 两个分支各补一行 setlog（提示收窄取模区域）。
- **FetchWords 系列字数不符补 setlog**：`FetchWords` 与 `FetchWordsFromBinary`（覆盖 FetchWordsEx/FetchWordsByRects）在"切出字数 ≠ words 长度"时原来静默返空 → 各补一行 setlog（带两个数量）。零行为变更。
- **排查记录（P3 只记录不动）**：SetDict 失败路径不清私有槽（与"失败不动当前字库"语义一致）；文件版 read_binary_dict 缺内存版那样的头部预校验（损坏文件慢但不崩）；实例级字库成员无锁（大漠也不保证）；ClearDict 会遮蔽全局文件字库。
- **验证**：nmake 增量通过；全量回归 266 用例 · 259 PASS · 6 SKIPPED · 1 FAILED（仅 WaitKeyScanAll 时序环境项），与基线逐项一致零回归。

### 2026-09-18（OCR/YOLO HTTP 远程后端整体隐藏：YOLO 定调自训 ONNX 模型，`196df8c`）

- **决策**：YOLO 后期只依赖自训模型（`SetYoloEngine("xxx.onnx", ...)` 统一入口），不使用 HTTP 远程推理；OCR 同理（内置 PP-OCRv4 内嵌模型已够用）。HTTP 接口模式现阶段确定不需要，整体隐藏但**物理保留**，后期需要可一行恢复。
- **隐藏方式（注释/条件宏，不删代码）**：
  - `libop/CMakeLists.txt`：`network/HttpClient.cpp`、`yolo/HttpYoloEngine.cpp` 移出源列表（注释保留）；winhttp/crypt32 依赖随 HttpClient.cpp 的 `#pragma comment(lib)` 一并摘除。
  - `OcrService.h/.cpp`：`HttpOcrEngine` 类与实现、`try_resolve_ocr_backend`、endpoint 常量全部包进 `#ifdef OP_ENABLE_HTTP_OCR_BACKEND`。
  - `YoloDetector.h/.cpp`：默认引擎 HttpYoloEngine → OnnxYoloEngine（YOLO 有内嵌资源段模型，空路径即可用）；`release()` 回到未加载态 ONNX 引擎；HTTP 分支以 `OP_ENABLE_HTTP_YOLO_BACKEND` 保留。
  - `HttpClient.h`、`HttpYoloEngine.h` 顶部加"已隐藏"说明注释（含恢复步骤）。
- **对外行为（隐藏期的显式拒绝，防静默跑偏）**：`SetOcrEngine`/`SetYoloEngine` 传 http(s):// 或旧远程别名（OCR: tesseract/paddle 系；YOLO: yolo/yolo11/yolo_http/yolo_server）→ init 返 0 + cout 一行提示（"HTTP backend removed ... define OP_ENABLE_HTTP_*_BACKEND to restore"）。OCR 侧 dll_name 位也检查（旧写法允许经 dll_name 传 URL）；YOLO 侧 dll_name 本就当模型路径，http URL 文件不存在自然失败。
- **测试**：`OcrTest::SetUp/TearDown` 去掉 winhttp 健康检查门（`IsOcrServerHealthy`/`GetConfiguredOcrEndpoint` 及 winhttp include/pragma 删除），恒 `SetOcrEngine("onnx")` ——原先 25 个"无 OCR 服务"SKIP 的用例转真跑。ocr_test 6 个 SetOcrEngine 用例改为断言拒绝语义；yolo_test 远程用例改 `RejectsRemoteUrlAndAliasArgs` / `RemoteAliasAfterFailedOnnxInitRejectedNoCrash`。
- **文档**：API 手册 SetOcrEngine/SetYoloEngine 注解更新（http 与别名已移除说明），重新生成 api_reference.html。
- **连带消项**：network 模块（原待排查清单 366 行）整体移出构建，待排查模块只剩 c_api、op 转发层。

### 2026-09-18（免字库 OCR 引擎懒初始化：默认开箱即用，`9c4e585`）

- **背景**：免字库三入口要求脚本先显式 `SetOcrEngine`，否则 `HttpOcrService::ocr` 因 `m_engine` 为空静默返回 -1 → 上层拼空串，不报错不弹框不写日志，排查时极易误判为颜色/二值化问题。全库无任何自动初始化路径（OpContext 构造/COM 注册/ImageSearchService 均查证）。
- **落地**：`HttpOcrService::ocr/ocr_line` 在 `m_engine` 为空时懒初始化内置 ONNX 引擎（`init_unlocked(L"",L"",{})`，空=内置语义不变）。为此把 `init` 拆出锁内复用的 `init_unlocked`（调用方持锁），避免 `lock_guard` 下同线程重复加锁死锁。懒初始化失败只试一次（`m_lazy_failed` 标志），后续调用快速返回 -1 并打印一行提示；显式 `SetOcrEngine` 成功会清除失败记忆（`m_lazy_failed=false`）。加载失败的引擎实例同步 `reset` 不留（内部 ok=false 只会持续 -1）。
- **行为变化**：忘调 init 的存量脚本从"静默空结果"变为"自动就绪"——纯收益；已显式 init 的脚本路径完全不变（m_engine 非空直接走原路径）。
- **回归用例**：`ImageColorTest.AutoOcrLazyInitsBuiltInEngine`——独立进程跑（引擎必为未初始化态）+ mem BMP 黑底白字 6× 缩放字形，首次 `AutoOcr` 隐式加载（日志 `OnnxOcrEngine: models loaded, keys=6623`）并产出识别结果。注意：像素字体具体字符不作硬断言（块状的 A 偶被读成 H，属模型行为），只断言"懒初始化就绪 + 管线出结果 + 不崩溃"。sim 须用默认档 0.7（onnx conf≈0.85+，传 1.0 全滤掉）。
- 记忆修正：此前会话一直以为"autoocr 不需人工初始化"，经用户质疑后查证为误记，已更正。

### 2026-09-18（免字库 OCR 支持 @背景色反白格式 + API 手册颜色格式统一，`d22a272`）

- **免字库三入口支持 @背景色（A 项）**：autoocr / autoocr_line / autoocr_ex 原先裸调 `str2colordfs+bgr2binary`，`@` 前缀被剥掉后背景色被当前景色匹配 → 黑底白字图二值完全反转 → 字库兜底与免字库均识别不出（白字深底/反白 UI 场景不可用）。统一改走 `str2binaryfbk(color)`（按 `@` 自动分流 `bgr2binarybk`），与字库制作同一入口。零接口变化、无 @ 的前景色语义不变。
- **回归用例**：`ImageColorTest.AutoOcrEntriesSupportBackgroundColorFormat`——mem BMP 黑底白字 + @000000 取模入字典，三入口 @ 格式均识别 "A"；对照1 前景格式不回归；对照2 无 @ 的 "000000" 按前景语义解析（二值反转识别不出），钉死语义不漂移。
- **API 手册颜色格式纠错（C 项）**：全局 `color` 注解原写"OCR 系支持 前景-背景 如 9f2e3f-000000"——错误，`-` 后实为**偏色容差**（str2colordfs 按 `-` 切分，后段解析为容差）。已改"颜色-偏色（如 9f2e3f-303030），@ 开头为背景色模式"，OcrFromFile 的 color_format 同步修正。delta_color 两处"16 进制 BGR"错误标注已于上一轮改为 RGB hex RRGGBB 并附"与大漠相反"警告。
- 过程自纠：同文件 3 处 Edit 并行发出触发写回竞态（项目记忆 15a 规则），仅 1 处落盘且测试半小时"修了但行为没变" → 改串行重发后正常。教训复验：**同文件多 Edit 必须串行 + 改完 Grep 复核**。

### 2026-09-18（OCR 免字库/字库制作子域排查落地：OC1-OC3 + OC5，`e015d4d`）

- **OC1 模糊 OCR 加速**：`_bin_ocr(dict, sim)` 从"每个像素点遍历全字库"（O(W×H×N)）改为与精确版同构的加速结构——`sort_dict` 保证 (h desc, w desc, bit_cnt asc) 有序，按 (h,w) 分组后组内 bit_cnt 升序，先组级容限窗口过滤、再二分定位 `[cnt_src-tol, cnt_src+tol]` 候选窗口，只对窗口内候选做 `part_match`。字库越大收益越大，判定语义与旧版逐词版完全等价（窗口条件 = 旧版 `abs(cnt-bit_cnt) > tol` 的补集）。顺手删除残留未用变量 `int k = 0;`。
- **OC2 字库加载线程安全**：`Dictionary::read_dict_dm` / `read_memory_dict_dm` 每行 `setlocale(LC_ALL, "")` + `mbstowcs`（setlocale 是进程全局状态，多线程同时加载字库互相干扰）→ 改 `MultiByteToWideChar(CP_ACP)`（与 `_string2ws` 同路，线程安全、零全局状态、失败行跳过）。Windows.h 经 `Utils.h → Types.h` 已可用。
- **OC3 免字库转换去重**：autoocr / autoocr_line / autoocr_ex 三处"二值图→白字黑底 BGRA"各写一遍 → 抽匿名命名空间助手 `binary_to_white_on_black_bgra(bin, w, h, buf)`（含 autoocr_line 的行段子缓冲场景）。
- **OC5 右邻列判定统一**：模糊版 `rs <= h/2` → `rs < h/2`，与精确版一致（仅 rs 恰等于 h/2 的边界变化；语义=右列墨水少于半数视为背景）。
- 可选未做（记录在案）：OC4（OCR() 字库/免字库返回值语义混乱）· OC6（autoocr_line 行切分参数硬编码）· OC7（get_rois 参数名 min_word_h 实际过滤宽度）。
- **基线**：Ocr*/ImageColorTest 83/83（含 sim=0.7~0.9 模糊路径真实字库用例）；全量 **264 用例 · 232 PASS · 31 SKIP · 1 FAILED**（唯一 FAILED=WaitKeyScanAll 已知时序环境项），1m31s 与上基线逐项一致零回归。

### 2026-09-18（YOLO 方案B 落地：类别名自动识别 + 修复 ONNX detect 恒失败的 ok 门禁 bug，`02983ac`）

- **类别名自动识别（方案B 第 1 步）**：`OnnxYoloEngine::load` 成功创建会话后，自动读模型 metadata 的 `names` 键（ORT 1.19 `LookupCustomMetadataMapAllocated`），解析 ultralytics 嵌入的类别名字典（`{0: 'a', 1: 'b'}` / `{"0": "a"}` 两种 repr 兼容，UTF-8，索引空洞留空，≥4096 索引防御）填充标签表。显式 `--labels` 优先；无 metadata（旧模型/其他框架导出）保持空，JSON 只给 `class_id`。
- **🔴 顺手修复潜伏 bug**：`Impl::ok` 从未被置 true，`detect()` 门禁 `if (!m_impl->ok) return -1` 导致 **ONNX 引擎加载成功后 detect 恒返 -1**（静默 ret=0）——自 ONNX 引擎引入以来该路径从未真正跑通过，旧测试全走失败分支所以零暴露。修复 = `load()` 成功路径 `ok = true`。
- **端到端测试资产**：`scripts/gen_yolo_meta_test_model.py`（onnx+numpy 托管 venv 生成）产出 `tests/testdata/yolo_meta_test.onnx`——单 Constant 节点输出固定 [1,84,8400] v8 布局（全 anchor 类别 1 分数 0.99），metadata 嵌 `names`。新用例 `YoloOnnxTest.EndToEndAutoLoadsLabelsFromModelMetadata`：统一入口加载（无 --labels）→ detect → 断言 `class_id=1` 且 `label="target_cls"`。**YoloTest 10/10 PASS**。
- 过程自纠：`sregex_iterator` 是 string 迭代器 typedef，直接喂 `const char*` 编译失败 → 先包 `std::string` 再迭代（独立小程序验证 8 组解析场景全过后才进主代码）。
- 同步：`libop.h` 注释 · `doc/yolo.md`（detect 按标签过滤 Python 一行示例）· API 手册注解（899/899 覆盖保持）。
- **基线**：**264 用例 · 232 PASS · 31 SKIP · 1 FAILED**（唯一 FAILED=WaitKeyScanAll 已知时序环境项），全量 1m26s 零回归。

### 2026-09-17（YOLO 统一入口：SetYoloEngine 直接吃 .onnx 模型路径，零接口变化，`7eb879a`）

- **统一入口**：`SetYoloEngine("D:/xx/best.onnx", "", "--labels=...")` 一步到位——第一参数以 `.onnx` 结尾（大小写不敏感、兼容正反斜杠）且 `dll_name` 为空时，自动切进程内 ONNX 引擎并以该路径为模型文件，等价于旧写法 `SetYoloEngine("onnx", 模型路径, ...)`。旧写法/HTTP 模式（URL、yolo/yolo_http 别名）完全不受影响；`dll_name` 非空时保持旧语义（优先作模型路径）。
- 实现：`OpYolo.cpp` SetYoloEngine 入口做扩展名识别与参数改写（+`has_onnx_model_extension` 助手），YoloDetector/引擎层不动。
- 同步：`libop.h` 函数注释、`doc/yolo.md`（改为"统一入口推荐 + HTTP 模式"两节）、API 手册 SetYoloEngine 注解（`scripts/gen_api_reference.py`）。
- 测试：新增 `YoloOnnxTest.UnifiedEntryAcceptsOnnxModelPathDirectly`——缺失路径/大写扩展名/乱码模型均优雅失败 ret=0，且 dll_name 非空时旧语义不被改写。YoloTest 9/9 PASS。
- 接口面：COM 223 / C-API 227 / Python 225 三层零变化（api_surface_diff 校验通过）。

### 2026-09-17（opencv 模块排查闭环：CV1-CV4 + OpenCV 测试链修复，`55d5a65`）

- **排查结论**：无 P0。线程安全设计扎实（模板缓存 shared_mutex 读写分离 / ORB thread_local / 线程池 magic static），六条匹配路径（直搜/金字塔/条带/缩放/特征/边缘/形状）架构清晰，测试素材覆盖真实照片。发现 4 项落地：
- **CV1（P1 性能）**：`collectRegionThresholdMatches` 逐像素全扫描 → 复用峰值抑制版 `collectPeakCandidates`，低阈值下不再产生海量相邻命中点（后续 suppressOverlapping 反正要合并）。**首版引入两个 bug 均已修**：①`reserve(SIZE_MAX)` 触发 vector too long——预分配改有界 `min(max, 4096)`；②见 CV3。
- **CV2（P1 内存）**：`TemplateEntry::scaled_templates` 无界增长（自动缩放模式试 10 档、每档 color+gray+mask 三份像素常驻）→ 每模板上限 16 档，超限整体清空重填。
- **CV3（P1 性能）**：gray 模式三入口（MatchTemplate/MatchAnyTemplate/MatchAllTemplates）原先整图 toGray 再搜 ROI → 先裁 ROI 再转灰度。**坐标系陷阱**：裁剪后结果坐标是 ROI 局部坐标，出函数前须加回 origin 偏移（8 个出口点逐一核对，金字塔/直搜/条带/并行/merge 全覆盖）；color 模式 origin=0 天然无影响。
- **CV4（P2 注释）**：MatchAnyTemplate 头注释承诺"模板之间并行"与实现不符（非条带是串行金字塔预筛+必要时并行回退），已改写。
- **测试链修复（本次关键发现）**：tests/CMakeLists.txt 硬编码 `x64/vc18/staticlib`，本机 OpenCV 安装是 vc17 → **OpenCvTest 26 用例自 a6fbe45 起从未编进 op_test**，此前基线 245 从未包含它们。修法：工具集目录 vc18→vc17 自动探测。重新编入后 22/22 PASS（含新增 MatchTemplateScaleEvictsStaleCache：单调用传 21+1 档 scale 触发逐出后仍命中）。
- **基线**：全量（-WgcTest.*）**262 用例 · 230 PASS · 31 SKIP · 1 FAILED**（唯一 FAILED=MouseKeyTest.WaitKeyScanAllWithWaitFindsKey，已知 WaitKey 家族时序环境项；5 个 OpenCvTest 真实素材用例因素材缺失 SKIP 与 OCR 一致）。上一基线 245/218/26/1 → 差值 +17（OpenCvTest 新编入 22 − 素材 SKIP 5）。零 API 变化。

### 2026-09-17（API 参考手册参数注解层补齐：全函数 100% 覆盖，`490cb29`；生成器初版 `6a3754c`）

- **背景**：上一版（`1a86b71`）注解只覆盖 37 个函数的 63 个参数格，用户要求全部函数加上。
- **生成器改动**（`scripts/gen_api_reference.py`，仅文档生成层，零 API/代码变化）：
  - 新增 `GLOBAL_PARAM_DOCS`（28 个通用参数名兜底：ret/坐标/sim/dir/color/hwnd/file_name/address/conf/iou 等），渲染时"函数级 → 参数名兜底"两级查找。
  - `PARAM_DOCS` 从 37 个函数扩到 187 个（223 接口中无参或全兜底函数不重复列），覆盖全部 10 服务组；注解数据以源码为准逐项核对（EnumWindow filter/WindowState flag/DX_ATTR 位掩码/OpenCV 字符串模式 erode|dilate|zhang_suen|gaussian|binary|otsu|bgr|hsv 等/Memory type 0-6/FindPicEx 序号 vs FindPicExS 文件名/SetBinaryPreprocess 四参数/Wheel ±120）。
  - 修正旧版错误参数名：SetDict/UseDict 的 `index`→`idx`；SetMouseDelay/SetKeypadDelay 的 `t`→`type`+`delay`；WaitKey 的 `key_code`→`vk_code`+`time_out`。
  - main 输出注解覆盖率统计（本次 899/899=100%）。
- **验证**：生成 `docs/api_reference.html`（223 接口/292KB），AST 查重零重复键，参数覆盖脚本断言 missing=[]。
- 注意：个别描述性条目（如 CvLoadTemplateList 整体失败行为、GetScreenFrameInfo）以源码实现为准；接口面变更后重跑本脚本即可。

### 2026-09-17（ipc 模块排查闭环：IP1-IP4，纯卫生零行为变化，`29160c3`）

- **排查结论**：无 P0/P1。重点设计项核查均健康——多开按 `op_*_<hwnd>` 命名隔离不串数据；宿主崩溃残锁靠 `FrameInfo` 校验和 + hwnd/宽高三重校验兜底（撕裂帧过不了校验和即判"无帧"）；Pipe reader 阻塞 ReadFile + `CancelSynchronousIo` 防孙进程继承句柄致 join 挂死；CommandRunner 超时 `terminate_process_tree` 杀整棵进程树不留孤儿。
- **IP1**：`Pipe.cpp` 删除重复 SAFE_DELETE（死代码）。
- **IP2**：`Pipe.h` 删除拷贝构造/赋值（持有裸句柄+线程指针，防双重 close/join）。
- **IP3**：`ProcessMutex::unlock()` assert 挪到空值守卫之后——op_test 构建（无 NDEBUG，assert 生效）下"unlock 未 open 的锁"从测试中止变安全返回；`was_abandoned()` 补注释说明读取侧靠校验和兜底故不逐个查询。
- **IP4**：删除 `SharedMemory::at<T>` 死代码（全库零调用，实现按字节索引强转怪异；`data<T>` 保留）。
- **遗留记录**：Pipe 基类本身全库零调用（仅 CommandRunner 派生用），上游大漠遗留"连接外部识别程序"设计，本仓库已内置 OCR/YOLO——保留不动，未来可考虑整体移除。

### 2026-09-17（image 模块排查闭环：I1-I3，`3aff4aa`）

- **I1（P1）异常穿出 COM 边界**：`Image::create` 尺寸非法/溢出/realloc 失败时 `throw(const char*)`、`ImageBin::create` 抛 `bad_alloc`，全库仅 OpImage 一处局部 catch，截图链与直调入口均无兜底 → 异常穿出 COM 方法 = 宿主进程 terminate。修法：①`OpCaptureHelpers.h` 新增 `guard_exceptions`（catch std::exception/const char*/...，setlog 后吞掉，出参保持调用方已初始化值）；②`capture_region` 整体包裹（覆盖全部截图链入口）；③直调图像入口逐个包裹——OpImage 的 LoadPic/LoadMemPic/GetPicSize/MatchPicName、OpOcr 的 OcrFromFile/AutoOcrFromFile/OcrAutoFromFile（经核查字典解析无 throw，SetDict 系不用包）。
- **I2（P1）FindPic 系模板缺失静默**：`files2mats` 路径解析失败/解码失败/建模板失败三处 continue，调用方无法区分 ret=-1 是"没找到"还是"模板根本没加载"。三处补 setlog（含解析后全路径）。注意 .mem 前缀（LoadMemPic 名）路径解析失败也走第一条日志，属正常语义。
- **I3（P1）parse_multi_color_args 偏移未初始化**：`pt_cr_df_t tp;` 的 x/y 未初始化，sscanf 失败时垃圾偏移入 vector → 同一串输入不同调用间行为不确定。修法：tp 清零 + 校验 sscanf==2 + 畸形段跳过（旧实现对"有偏移无颜色"段是 break，会吞掉后续合法段，一并改 skip）。
- **文档化不改**（I4）：sim 越界语义各家族不一致——找色系 sim<0 钳 1.0（变精确匹配）、OCR 系回退 0.7、找图系内部 `0.5+sim/2`。已写入 libop.h image 区注释。
- **文档化不改**（I5）：`get_rois(1参)` 用 `width >= min_word_h` 比宽度对高度阈值（窄字跳过 cut 带留白），3 参重载正确分 w/h。够用原则，修则 OCR 切字行为变化需重做判别力验证。
- **记录不排期**（I6）：`record_sum/region_sum` int 累加，5K+ 屏幕灰度和溢出 21.4 亿 → FindPic quick-check 误判。当前 4K 内安全。
- **测试**：image_color_test.cpp +3——FindMultiColorSkipsMalformedOffsetSegments（畸形段跳过且结果确定，setlog 实测可见）、FindPicWithMissingTemplateDoesNotMatch、DirectImageEntriesFailSoft。零 API 变化。

### 2026-09-17（LayoutWindows 加固 + 层叠布局，`25eab13`）

- **层叠布局（layout_type=2，Cascade）**：第 i 个窗口左上角 = 起点 + i×(gap_x, gap_y)，尺寸取各自值；gap 语义转为层叠步距（经典值 32，标题栏逐层露出便于点击切换）。`Type` 枚举 + `Calculate` 分支 + parse case，**接口签名零变化**（layout_type 本就 long 透传，COM/idl/C-API/Python 全不动）。
- **#1 全路径 setlog**：非法 layout_type/size_mode/anchor_mode、句柄串空/含非法项/含 0 或负值、Uniform 尺寸 <50×50、Apply 每窗 IsWindow/SetWindowPos/尺寸/位置校验失败——原先全部静默 ret=0，现在原因落 `__op.log`（失败时注明"前 k 个可能已移动"）。
- **#2 拒绝 HWND 0**：`_wcstoi64("0")` 解析成 HWND 0 原先能过 parse 关，摆到它才 `IsWindow` 失败造成半应用；现 parse 阶段拦截。
- **#3 两阶段 Apply**：先全量 SetWindowPos（记录移动前 insets）→ `Delay(100)` 一次 → 统一逐窗校验。校验语义与逐窗交错版严格一致，N 窗口等待从 N×100ms 降到 100ms，且裸 Sleep 换消息泵 Delay。
- **测试**：`window_state_test.cpp` +3——Cascade 步距判别力（3 窗实测左上角 = 起点+i×32）、句柄串含 0 拒绝、非法 layout_type 拒绝。WindowStateTest 10/10。
- libop.h LayoutWindows 注释补格式/失败语义/半应用说明。

### 2026-09-17（RunApp 支持 .lnk 快捷方式，`2be989e`）

- **背景**：RunApp 底层直调 `CreateProcessW`，不解析 .lnk（非 PE 文件），实测传快捷方式 mode=0/1 均 ret=0。用户拍板走 ShellExecuteEx 方案。
- **实现**（`WindowProcess.cpp` `RunApp` 开头分支）：检测后缀 `.lnk`（不区分大小写、容忍尾部引号/空格）→ `ShellExecuteExW`（`SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI`，verb=open）由 Shell 解析目标/参数/工作目录。非 .lnk 路径原逻辑一行不动。
- **语义边界**（已在 libop.h 注释写明）：mode 对 .lnk 不生效（工作目录由快捷方式自带）；Shell 能拿到进程句柄时（exe 目标）pid 为真实 pid，否则 **pid=0 但 ret=1**（如 .bat/协议类目标）；失败 ret=0 + setlog（原始 err）。
- **测试**：`WindowServiceTest.RunAppLaunchesShortcut`——IShellLinkW 现场建 .lnk 指向 notepad → RunApp → ret=1 + pid 进程存活验证 + 清理。定向 RunApp* 2/2 PASS。
- **验证**：修复前 .lnk ret=0/0 → 修复后 ret=1/1，真机 Super Browser.lnk 实际拉起 ziniaobrowser.exe（pid=0 属预期语义）。

### 2026-09-17（window 模块排查闭环，`74f8e70`）

- **排查结论**：2 个真缺陷（W1/W2，均继承自上游大漠）+ 6 项建议。WindowService 为 OpContext 成员（每实例独立）；DllInjector/RunApp/Clipboard 全 RAII 无泄漏面。
- **W1（P1 修复）SetWindowTransparent 覆写扩展样式**：原 `SetWindowLong(hwnd, GWL_EXSTYLE, 0x80001)` 直接赋值，调一次透明窗口已有的 WS_EX_TOPMOST（置顶）/TOOLWINDOW 等全部丢失。改为「读旧值 `| WS_EX_LAYERED`」+ `SetWindowLongPtrW`（宽字符/指针安全）。
- **W2（P1 修复）GetMousePointWindow 回退矩形判定**：原 `rc.right >= point.x - rc.left` 把屏幕绝对坐标与相对坐标混比，改为与 `point` 直接比较（回退路径，仅在 `WindowFromPoint` 失败时走）。
- **W3 SendPaste 目标解析对齐**：与 SendString/SendStringIme 一致走 `ResolveInputTargetWindow`，焦点在子控件（编辑框）时不再静默无效。
- **W4 GetProcessInfo CPU 失败值**：`get_cpu_usage` 失败返回 -1 强转 DWORD 得 4294967295，改为 <0 时输出 0。
- **W6 错误日志**：RunApp CreateProcessW 失败 / EnumProcess 无匹配 / SetWindowTransparent 失败或非法 hwnd 三处 setlog。
- **W5/W7 注释**：bZwindow 语义标记（GW_HWNDFIRST 枚举即 Z 序，无需排序）；EnumWindowByProcess filter=0 拒绝语义；EnumProcessbyName type=1 模糊匹配当前无内部调用方。
- **W8 测试**：新建 `tests/window_state_test.cpp`（8 条）。SetWindowTransparent 保留 TOPMOST/TOOLWINDOW + alpha=200（W1 判别力）、非法 hwnd 拒绝、GetWindowState 五 flag、最大化/恢复、禁用/启用、剪贴板往返、SendPaste 投递焦点子控件（W3 判别力）。
- **验证**：window 定向 19/19（7 新 + 12 旧）；全量 **238 / 205 / 26 / 7**，FAILED 与基线同名同数，零回归，1m31s 自行退完

### 2026-09-17（algorithm 模块排查闭环，`97386a0`）

- **排查结论**：无 P0/P1。AStar.h 实现正确（切比雪夫启发式与 8 方向等代价步进精确一致；f 相同按大 g 优先；禁对角穿墙；父指针回溯）。栈上实例纯计算无资源面，天然线程安全。
- **A2/A5 地图尺寸上限**：`set_map` 新增 64M 格上限（约 576MB 临时数组），超出返回 false（`_walls` 置空 = 全图视为墙）→ Op 层 setlog 拒绝寻路。原实现 w×h 无上限，insane 尺寸直接 bad_alloc 崩溃；int 索引溢出边角一并覆盖。
- **A4 错误日志**：非法尺寸、disable_points 非法项（break 截断语义留痕）、超上限 三处 setlog（经 `set_show_error_msg(2)` 落 `__op.log`）。
- **A3 文档化**：libop.h 注释写明输出格式——路径 `"x,y|x,y"`（起点→终点）、不可达返回空串；FindNearestPos 返回 `"name,x,y"` 或 `"x,y"`，点名不含空格/逗号，等距取先出现。
- **A1 测试补齐**：新建 `tests/algorithm_test.cpp`（新增 17 条；排查记录"无专测"不准，实有 3 条散落于 `op_algorithm_windows_test.cpp`）。新增用例按确定性行为推演（不依赖优先队列等价节点弹出序）：走廊逼迁/禁穿墙角/部分墙绕行/malformed 截断语义/越界墙忽略/非法与超限尺寸/不可达空串/最近点 type1·2·等距·裸点跳过。
- **验证**：AlgorithmTest 定向 20/20（17 新 + 3 旧）；全量 231/198/26/7，FAILED 回到基线 7 条（上轮多挂的 1 条 WGC 时序敏感本轮自愈），零回归。

### 2026-09-17（memory 模块排查闭环，`c4eac12`）

- **背景**：memory 模块（`ProcessMemory` 844 行 + `OpMemory` 185 行，13 API）按五步闭环排查。结论：**无 P0/P1**——每次调用新建实例零全局状态（并发 ✅）、FindData 的 OpenProcess 全路径无泄漏（资源 ✅）。必修 0 项，落地 4 项建议加固 + 1 份新测试 + 1 处文档化。
- **M1 测试补齐**：新建 `tests/memory_readwrite_test.cpp`（10 条）。此前 FindData/GetModuleBaseAddr 有 6 条专测，但 Read/Write × Int/Float/Double/String/Data 十函数**零覆盖**。全部本进程自测（免注入沙箱可跑）：Int 全 7 类型往返、Float/Double 往返、String 三编码往返、Data 十六进制往返（输出恒大写）、地址表达式（`<kernel32.dll>` 读 PE MZ 魔数、`[[p2]]` 二级指针）。String 类用例用 VirtualAlloc 双页布局把缓冲区放第二页页首——auto-len 整页 4KB 读确定性不越界（静态变量缓冲区读后 4KB 是否已提交不可控，会引入随机失败）。
- **M2 WriteData 静默零填充留痕**（`ProcessMemory.cpp` `WriteData`）：size 超出 data 实际字节时按大漠兼容行为补零写入，但静默补零会掩盖 size 手滑（多写一位就往目标进程写一串 0）→ 补零发生时 `setlog` 留痕。行为不变。
- **M3 ReadString 显式 len 上限**（`ReadString`）：len≤0 本有 4096 自动上限，但显式 len 无上限（len=10 亿 ≈ 1GB 一次分配）→ 截断到 16MB + `setlog` 留痕。
- **M4 FindData lazy 分配**（`FindData`）：原每次无条件预分配 16MB chunk，搜小范围也是 16MB → 按 range 实际大小（`min(16MB, span)`）分配。
- **M5 错误分支日志**（对照 capture 批次标准）：Attach 失败、模块 `<mod>` 未找到、非法特征码/范围、无效句柄、OpenProcess 失败，全部 `setlog`（经 `set_show_error_msg(2)` 落 `__op.log`）。
- **M6 文档化**：libop.h 内存段 + `OpMemory.cpp` 注释明确——**Op 层 hwnd=0 优先作用于已绑定窗口**（未绑定才读本进程），与 ProcessMemory 底层"空=当前进程"的视角差异。
- **验证**：memory 定向 **17/17**；全量 **214 / 180 PASS / 26 SKIP / 8 FAILED**（FAILED 全为已知环境项：6+1 WGC 首例 SEH 熔断连带 + WaitKey，无 memory 相关），90.7s 自行退完，零回归。首编因 `HexOf` 未接受 volatile 指针 C2664 返工一次；`StringRoundTrip` 曾误断言 UTF-8 写入可按 UTF-16 读回（实际返回 `\x6261` 乱码是正确行为），已修正断言。

### 2026-09-17（键鼠拟人化批次，`f389b6a`）

- **背景**：键鼠已有贝塞尔轨迹 + smoothstep 加减速 + jitter 弯曲打底，但存在 1 个真缺陷 + 4 个机器统计特征。全部零 API 变更（`SetMouseDelay`/`SetKeypadDelay` 语义从"精确值"变"基准值"）。
- **真缺陷 · 随机数从未播种**（`libop/op/OpContext.cpp` + `libop/base/Utils.*`）：全库无 `srand()`，`rand()` 默认种子固定 → 每次进程启动"随机"轨迹/落点序列完全相同，多开同脚本等于明文自动化。修法：新增 `SeedProcessRandom()`（原子 CAS 保证进程级一次，种子 = tick^pid^地址），`OpContext` 构造时调用。
- **点击/按键时长抖动**（`WinMouse.cpp` `send_input_click`/`button_click`、`DxMouse.cpp` 5 处 `MOUSE_DX_DELAY`、`WinKeyboard.cpp` 3 处 `KEYPAD_*`、`DxKeyboard.cpp` `KEYPAD_DX_DELAY`）：固定 30/10/50ms → 每次 ±40%。新增 `jittered_delay_ms(base, percent)`（下限 1ms 防按下/弹起被合并，base<=0 保持无延时）+ `DelayJitter()` 包装。
- **轨迹时间轴抖动**（`WinMouse.cpp` `run_mouse_path`）：原每步等步长（duration/(n-1)）是机器移动最强统计特征 → 每步 ±30% 抖动 + 5% 概率微停 20~60ms。
- **双击间隔抖动**（`normal_double_click`/`button_double_click`/`xbutton_double_click` + DxMouse 对应路径）：固定间隔 → ±40%。
- **测试**：`utils_test.cpp` +3 用例——`JitteredDelayStaysWithinBoundsAndVaries`（200 样本全落在 [60,140] 且样本数>1）、`JitteredDelayFloorAndZeroBase`（下限 1ms / base<=0 返回 0）、`SeedProcessRandomSeedsAtMostOnce`（至多一次播种；时序类行为断言易受 15.6ms 系统计时量化影响，故只测纯函数 + 幂等语义，不测行为时序）。
- **验证**：`UtilsTest` 10/10（3 条新用例全 PASS）；`MouseKeyTest.*` 42 RUN / 41 PASS / 1 FAILED（FAILED = 既有 `WaitKeyScanAllWithWaitFindsKey` 环境项）；全量 **203 用例 / 170 PASS / 26 SKIP / 7 FAILED**，FAILED 与基线**同名同数**（6 WGC + WaitKey），且 203-200=3 差值恰为 3 条新用例 → 零回归。全量 1m30s 自行退完（上一轮 1h6m 为环境偶发，未复现）。首编曾因 `DelayJitter` 声明缺默认参数 C2660 返工一次。
- **备注**：首轮回全量后 `git status` 发现键盘两文件漏改（`WinKeyboard.cpp`/`DxKeyboard.cpp` 共 4 处 `KEYPAD_*` 仍是 `::Delay`），已补改并重编重跑，最终数字为补改后结果。

### 2026-09-17（测试进程退出挂起修复，`60fc909`）

- **现象（系统性，非偶发）**：op_test 全量/部分套件跑完后 gtest 总结已打印、结果已落盘，但进程不退出（此前多轮全量均为手动杀进程）。逐套件二分定位：**HandleCompatTest / MouseKeyTest / ImageColorTest / WgcTest** 四个建"可见+焦点窗口"的套件挂起（HandleCompatTest 最稳，5 挂 4），纯逻辑套件全正常。
- **根因（环境）**：窗口抢焦点后 Windows 把本机 IME（**搜狗 SogouPY.ime**）+ TextInputFramework 载入测试进程；挂起进程 tasklist /V 显示 `OleMainThreadWndName / Not Responding`——COM/OLE 在 ExitProcess 分离阶段被第三方 IME 卡死。op 代码本身无缺陷。
- **修法（仅测试进程）**：`tests/main.cpp` 在 `RUN_ALL_TESTS` 返回、结果已落盘后 `fflush` + `TerminateProcess` 自决退出，绕开第三方 IME 的 detach 挂起。生产宿主无焦点窗口不受影响。
- **验证**：修复前 `ForegroundWindowHandleFitsInLongOnlyWhenNoTruncation` 3/3 挂；修复后该用例 5/5 退出，四个挂起套件各 2/2 退出；全量回归见本节回填。
- **遗留**：本次挂起遗留在系统中的僵尸 op_test.exe（PID 16552，内核态杀不掉）持有 `tests/op_test.exe` 文件锁 → **需重启系统释放**；重启前增量链接会 LNK1104，验证用的是临时改名目标 `op_test_new.exe`（已还原，CMakeLists 无残留）。

## [Unreleased] — 2026-09

### 2026-12-10（收尾 · 4-A 收尾验证 + 冷备份基线 + 指南更正）

**背景**：15:23 有一次未收尾的构建（`op_c_api_x64.dll` 全量重编但未跑回归、未同步 release、未重新部署），
且 `三版本对照与恢复指南` 有三处过时结论。本轮按序收尾。

**1) 4-A 构建验证（onedll 分支）**
- 回归实测：**807 用例 / 791 PASS / 15 SKIP / 1 FAILED**，耗时 125 s。
- 15 SKIP 全为环境项：`IntegrationTest.BindUnbindFurMarkIfPresent` 1 + `WgcTest.*` 8（Win10 进程级熔断，有意设计）+ `OpenCvTest.*` 6（缺真实照片素材）。
- 唯一 FAILED `RegistryApiTest.StringAndDwordRoundTrip` **定位为本机环境故障，非回归**：断言落在 `tests/crypto_draw_test.cpp` 的"清理后必须读不到"，而本机 `RegDeleteTreeW` / `RegDeleteKeyW` 对 HKCU 任意子键恒返回 `31`（ERROR_GEN_FAILURE，"A device attached to the system is not functioning."），`reg.exe` 与 PowerShell `Remove-Item` 同样失败——该键根本删不掉，测试末尾断言必然红。同一用例在 `op` 分支因环境判据命中而 SKIP。`op` 与 `onedll` 的测试源码 `diff --strip-trailing-cr` 为 **0 行**，排除新增回归。
- 产物时间线核对（PE TimeDateStamp）：线上部署件与 `smoke_isolated` 均为 06:25:47 同款；15:23 构建为 07:24:04 全量重编。`release-2026-12-10/` 里留的是 11:14 早期件（65.9 MB），未被覆盖。
- 已同步 release 并重新部署 5 处，sha1 全为 `a9c8d0c04b71acf9ae450c668d49a663efa3a1e5`。
- **冷加载验证**：仅含 `op_c_api_x64.dll` + `op_x64.dll` + `op_test.exe` 的临时目录内跑 `OpTest.VersionIsNotEmpty` → `Version: 5.2.0`，4/4 PASS。（只拷 `op_c_api_x64.dll` 一个会 `0xC0000135`，因 `op_test.exe` 还依赖 `op_x64.dll`。）

**2) 新冷备份基线**
- `backup/make_backup.py` 扩展：新增 `onedll-bin/` 快照源（此前只备 `op/bin/x64`，即 master 分支产物，**与线上部署件不是同一个东西**）；manifest 增加 `branch_refs`，记录 master / perf / min / onedll 四条平行分支各自的 commit 与 worktree 路径；`worktree` 名与分支名不同名（`op-perf` / `op-min`），用显式映射表而非字符串拼接。
- 产物 `backup/2026-12-10_stable/`：1010 MB / 50 项，`--verify` 通过 0 异常；两个 bundle 均 `records a complete history`。

**3) 指南更正（提交 4292417）**
- HEAD 锚点：master `539229c`→`99ad158`，onedll `3a0f3ff`→`a882379`；删除"`3a0f3ff` 待补推"（四条分支均已与远端逐 sha 一致）。
- 补记 master 与 perf 是**平行**关系（非父子），三条变体分支各落后 master 7 个提交、都不含 `9e4b93c`/`e077f5c`/`3e0d05d` 三个录制提交 —— 因此变体 DLL 没有 `OpInputRecordSystem*` 符号，是设计取舍而非回归。
- 回归口径统一，附 SKIP 构成与 FAILED 定性。
- 部署路径更正为 `D:\AutoPro\OPTool`（迁移后 `D:\GMPLUG\GMAJ\_dev\OPTool\` 已不存在，原记录的 `_smoke_extra` 路径未重建）。
- 铁律由 3 条增至 5 条：新增"`op_test.exe` 冷加载需两个 DLL"与"本机 HKCU 子键删不掉"。


### 2026-12-10（第八批 · 键鼠录制：录真人操作 + 轨迹补点）

**背景**：用户反馈"目前的键鼠录制只能是 OP 自身的事件输入，通用性太低，我需要的是录制用户的随机键鼠操作，并且完美复原轨迹"。核查确认原 `InputRecord` 只录 OP 自己调用输入 API 产生的事件（事件源在 `WinMouse::trace_move` / `KeyboardBackend::trace_key` 的出口），用户手动操作时 OP 不在调用栈上，**一条都录不到** —— 不是参数问题，是事件来源接错了。

- **新增 `libop/input/SystemInputRecorder.{h,cpp}`**：进程级低级钩子采集器（`WH_MOUSE_LL` + `WH_KEYBOARD_LL`），装钩子后用户在任何窗口里的操作都能录到。双通道设计：钩子主通道 + 光标轮询补通道（默认 8ms），后者补回被 Windows 消息队列合并掉的中间点。采集到的事件走 `emit_input_event(-1, ...)` 汇入**同一条总线**，因此回放、`SetInputMonitor` 监听、主从同步全部自动可用，不需要第二套机制。
  - 注入事件（`LLMHF_INJECTED`/`LLKHF_INJECTED`）默认**过滤**：否则边放边录会自激放大；需要时用 `capture_injected=1` 打开。
  - 钩子必须装在有消息泵的专用线程上（`PeekMessage`/`WaitMessage` 循环）——无消息泵的线程上 `SetWindowsHookEx` 会返回非空但回调永远不来（踩过）。
  - 每条事件额外带**屏幕坐标** `sx/sy` 与录制时的**前台窗口** `hwnd_fg`：原 `x/y` 是客户区坐标、依赖当时的绑定窗口，而用户操作时鼠标可落在任意窗口。`InputEvent::external()` 判定是否具备屏幕语义。
- **新增 `libop/input/TrajectoryResample.{h,cpp}`**：回放前对移动段做 **Catmull-Rom** 补点。低级钩子约 100~125Hz，快速划动时相邻采样点能差 40~70px，直接逐点放出是**折线**，一眼就是机器人。
  - Catmull-Rom 过所有控制点，补出来的曲线**必然穿过原始采样点** —— 原始轨迹完整保留，只是中间变密。
  - 时间按段长比例分配，**总时长不变**，速度曲线保持原样（平均分配会把快甩压成匀速，正是判伪特征）。
  - **遇非移动事件断笔画**：补点绝不跨过一次点击，点击落点必须逐像素精确。
  - 参数：`max_step_px=6`（人眼光滑阈值 3~8px 取中）、`max_steps=24`（防 2000px 跳变被拆成上百点把节奏撑慢）、`min_step_px=2`（静止抖动不补）。
- **接入**：`InputEventBus::playback_run` 在时间轴推进前补点；新增 `set_trajectory_smooth(bool)` / `trajectory_smooth()` / `playback_expanded_count()`。
- **C API（4 个新导出，裸名已验）**：`OpInputRecordSystem`（START/STOP/STATE）、`OpInputRecordSystemEx`（UTF-8 JSON 选项 + 落盘路径）、`OpSetPlaybackSmooth`、`OpGetPlaybackSmooth`；`include/libop.h` 同步 `InputRecordSystem` / `InputRecordSystemEx` / `SetPlaybackSmooth` / `GetPlaybackSmooth`。
- **顺带修的真缺陷**：`Op::InputRecordSystem`（非 Ex 版）把 `InputRecordSystemEx` 产出的 JSON 丢掉了 —— C API 只返回一个字符串，STATE 的 `running` 字段、STOP 的 `events`/`path` 全都看不到，调用方永远拿到空串。改为 STATE/STOP 时返回 JSON。
- **测试**：新增 `tests/system_input_recorder_test.cpp`（14 条：消息映射 11 + 钩子生命周期/注入过滤/端到端落盘 3）、`tests/trajectory_resample_test.cpp`（12 条：过点性/单调性/总时长/点击断段/屏幕坐标插值等）、`tests/input_timeline_batch_test.cpp` 新增 4 条（C API 端到端落盘、STATE 往返、补点开关往返、`PlaybackDensifiesSparseTrajectory` 集成）。
- **反向验证（故意改错 → 必须红，实测已红再恢复）**：①滚轮偏移不按 `SHORT` 解释 → `WheelDeltaSignPreserved` FAILED；②去掉 `LLKHF_EXTENDED` 映射 → `ExtendedKeyKeepsExtendedFlag` FAILED；③注入过滤取反 → `InjectedEventsFilteredByDefault` FAILED；④笔画收集跳过中间的按键 → `ClickSplitsDensificationPerStroke` FAILED。
- **验证**：全量 **806 用例 / 801 PASS**，2 FAILED 均为既有项（`HookCaptureTest.BindLoadsMissingGraphicsAndInputModulesOnDemand` 环境项；`CaptureModeTest.DownCpuAddsDelayAfterEachCapture` 时序抖动，单跑 3/3 PASS）→ 零回归。
- **踩坑**：①`InjectedEventsFilteredByDefault` 原断言 `EXPECT_EQ(0u, cap_.size())` 单跑绿、全量偶发红（拿到 2 条）——采集器推进的是**进程级共享总线**，其他用例的真实输入也会被监听回调看到，属测试隔离问题，改为只钉 `injected_skipped > 0` + 正向闭环；②`MemorySearchTest.FindDataWildcardMatches` 在全量串跑时让进程崩溃、单跑 6/6 PASS，与既有 `RunAppLaunchesShortcut` 同类套件间隔离问题，非本批引入（本批未触及内存搜索）；③`_wb_build.py` 退出码 1 是**假报**（GBK 控制台遇 `\ufffd` 抛 `UnicodeEncodeError`），真实错误须读 `build/nmake-x64-Release/_wb_build_out.txt`。

### 2026-09-17（键鼠增强与加固批次，`156015f`）

- **dx 字符输入补齐**（`libop/hook/InputHook.cpp`）：`OP_WM_CHAR` 不再受 WINDOWMSG 通道开关约束——该开关只约束鼠标/键盘事件的窗口消息镜像，而 WM_CHAR 是向 GDI/Qt 类目标输入文本的唯一载体。修复前绑 `dx.dinput`/`dx.raw` 后 `KeyPressStr` 返回 1 但目标收不到字符（静默无效）。新用例 `DxModeKeyPressStrDeliversCharOutsideWindowMsgChannel`。
- **bind 后缀防污染**（`libop/binding/BindingSession.*`）：新增 `_dx_attr_from_suffix` 来源标记，上次带后缀的绑定不再把掩码残留到下一次纯 `dx` 绑定（无后缀且有标 → 回默认全开；`SetDxAttr` 显式设置优先）。新用例 `BindWindowDxSuffixDoesNotPolluteSessionAttr`。
- **远端 Hook 自愈重绑**（`libop/hook/HookExport.cpp` `SetInputHook`）：`is_hooked && input_hwnd != 新hwnd`（宿主异常退出残留）时先 `release()` 再 `setup()`，不再永久拒绝——正常路径（`bb98e92` pid 缓存解绑）不受影响。
- **验证**：`MouseKeyTest.*` 42 RUN / **41 PASS** / 0 SKIP / 1 FAILED（FAILED = 已知 `WaitKey` 环境项）；全量 **200 用例 / 167 PASS / 26 SKIP / 7 FAILED**，FAILED 与既有基线同名同数（6 WGC 环境项 + WaitKey），3 条新用例全 PASS → 零回归。

### 2026-09-17（键鼠域 · MoveR 跨模式一致性核查收口，`d285b83`）

- **背景**：阶段①报告 🔴 待查项「`WinMouse::MoveR` 的 `_x/_y` 与 `_button_state` 跨模式一致性」。
- **核查结论：无生产缺陷，不改代码**。① 跨模式污染不存在——每次 `BindWindowEx` 都新建鼠标/键盘对象（`BindingSession.cpp:310-311` + `createMouse/createKeypad:689-702`），`_x/_y/_button_state` 零跨绑残留；② 三条记账路径（`WinMouse::MoveR:254-255` 手动累加 / `WinMouse::MoveTo:299` / `DxMouse::MoveTo:78` 无条件回填）统一为「记最后请求位置」的意图语义，失败也记账是**一致设计**，按够用总原则不动；③ IN_NORMAL 无自动测试是**结构性限制**（驱动真实系统光标，会抢用户鼠标），非疏漏。
- **改动（仅测试 +40 行）**：新增 `MouseKeyTest.RebindResetsMousePositionState`——钉住「重绑后账本清零、首个 MoveR 落在 (rx,ry)」的重置语义，防回归。
- **验证**：`MouseKeyTest.*` 40 RUN / 39 PASS / 0 SKIP / 1 FAILED（FAILED = 已知 `WaitKeyScanAllWithWaitFindsKey` 环境项）；全量 **198 用例 / 164 PASS / 26 SKIP / 8 FAILED**，与上一基线（197/164/26/7）差值 = +1 新用例 PASS 且 1 条 WGC 时序敏感用例翻转（`NormalDxgiFirstCaptureAfterBindUsesFreshFrame`，本机既有不稳定，非回归）→ 键鼠域零回归。
- **教训**：后台全量测试进程常驻会持有 `op_test.exe` 文件锁 → 增量链接 LNK1104；跑测试期间勿构建，构建前 `tasklist` 确认无残留。

### 2026-09-17（键鼠域 · dx Hook 生命周期修复，`bb98e92`）

- **背景**：键鼠域排查（阶段①报告 `键鼠域_阶段1发现_20260916.md`）发现 9 条 `MouseKeyTest.DxMode*` 用例长期 SKIP，旧结论「环境不支持」被推翻——**单跑即 PASS（1278ms）、全量必 SKIP（34ms）**，是测试间的顺序状态污染。
- **根因**：`InputHookClient.cpp` 的引用计数表只存 `HWND`，解绑时用 `GetWindowThreadProcessId(hwnd)` 现取 pid；当收尾顺序是「目标窗口销毁 → 再解绑」（对象析构 / 脚本退出）时 pid 取到 0 → 远端 `ReleaseInputHook` 不执行 → 目标进程内 `is_hooked` 永久为 true、MinHook 未卸；目标进程仍存活时后续重新绑定被 `HookExport.cpp` 的 `is_hooked && input_hwnd != 新hwnd` 直接挡掉（`return 0`）。
- **真机影响**：脚本绑 dx 后若**目标程序先退出 / 窗口先关闭**才解绑 → 该进程内 dx 永久失效，且**重启脚本无效**（Hook 在目标进程内）。此前的真机验证都是「干净绑定 → 验证 → 退出」，从未覆盖「解绑后重绑」，故该洞一直未暴露。
- **改动**（2 文件 +45/-12）：① 引用计数表值 `long` → `struct HookBindRef { long refs; DWORD pid; }`，绑定成功时即固定 pid；`call_release_input_hook` 改收 pid，解绑不再依赖 hwnd 是否仍然有效。② 测试 `BindWindowDxSuffix{DefaultsToAll,NarrowsToDinput,CombinesMouseKeypad}` 三条补显式 `UnBindWindow`。
- **验证（阶段④）**：nmake rc=0（仅既存 D9025）；`MouseKeyTest.*` **39 RUN / 29 PASS / 9 SKIP → 39 RUN / 38 PASS / 0 SKIP**——9 条 `DxMode*` 首次全部真跑 PASS，解锁 dx 三通道开关 / `LockInput` / `CursorShape` / buffered DirectInput / `KeyPressStr` Unicode 回退的回归覆盖；全量 **197 用例 / 164 PASS / 26 SKIP / 7 FAILED**，FAILED 与基线**同名同数** → 零回归。
- **文档**：`scripts/DX_INPUT_CHANNEL_REPORT.md` 新增 §8（9 条已知限制与设计取舍，含「dx 非 windowmsg 通道下字符输入不可达」等）、§9（本次修复）；并更正 §7 旧说法「本机 DX 注入在测试后期可能偶发不可用」——实为 hook 残留污染，非环境问题。

### 2026-09-16（晚 · 四处静默失败补日志 + DPI 检测，`896f3af`）

- **背景**：真机复盘中确认四类失败**全程无声**（返回 False 或哨兵值，无日志、无异常、无错误码），使用者只能反复试错。本次统一策略：**只加日志，不改任何返回值与控制流** → 零兼容风险。共 4 文件 +64/-4 行。
- **① capture 落盘失败**（`image/ImageSearchService.cpp` `Capture()`）：记录完整路径 + 尺寸 + "检查扩展名与目录"。真因：`CImage::Save` 按扩展名查 GDI+ 编码器，无扩展名/未知扩展名直接返回非 `S_OK` → `capture` 返回 0 且无提示（**抓屏其实早已成功**，失败的只是写文件）。
- **② hook 显示模式无帧**（`capture/backends/HookCapture.cpp` `requestCapture()`）：记录 hwnd + "目标未产生 present 帧" + 建议改用 `normal`/`gdi`/`dx2`。`dx` 显示模式依赖目标自身的 Present/SwapBuffers 调用，纯 GDI/Qt 渲染窗口（如 BlueStacks）永不产生该类帧，表现为 **bind 成功但图色全空**。
- **③ 窗口最小化**（`op/OpWindow.cpp` `GetClientRect()`）：记录一行提示 `-32000` 哨兵值。该值会被调用方当作正常尺寸继续参与坐标换算/裁剪，结果是巨大负数。窗口恢复后**不误报**（已实测）。
- **④ DPI 检测（新增）**（`op/OpContext.cpp` 构造函数）：记录提升前后 DPI 状态 + 系统 DPI + 缩放比。**机制查清**：`::SetProcessDPIAware()` 是进程级一次性调用（属**有意设计**，与类大漠一致：统一物理像素），会把宿主进程坐标语义从"被系统虚拟化的缩放后坐标"改为"物理像素"；脚本混用提升前的坐标即整体偏移一个缩放比（150% → 偏 1.5 倍），现场表现"点了没中"。**子进程隔离 A/B 铁证**：同一 HWND 未加载 OP 时线程 `UNAWARE` / `GetClientRect=293×494`，加载后 `SYSTEM_AWARE` / `440×741`，逐项**精确 ×1.5**（`LOGPIXELS=144`）。因提升只发生在首个实例（那时日志通常尚未打开），后续实例继续记录当前状态，保证信息随时可取。
- **验证（BlueStacks 5 真机，四条全部命中）**：`dpi: process is DPI-aware, system dpi=144 (scale 150%)...` / `capture write failed: ...\noext (160x120), check the file extension...` / `hook frame not ready: hwnd=... no present frame...` / `get_client_rect: hwnd=... is minimized, the rect is a -32000 sentinel...`
- **回归**：`op_test` **197 用例 / 155 PASS / 7 FAILED**，与改动前**同名同数**（`MouseKeyTest.WaitKeyScanAllWithWaitFindsKey` + `WgcTest` 6 项，均为已知环境问题）→ **零回归**。

### 2026-09-16（DX 注入崩溃闭环 + 绑定层收口，4 提交）

- **背景**：DX 输入通道（mouse/keypad 含 `dx`）绑定时注入宿主 `op_c_api_x64.dll`，其隐式依赖 `onnxruntime.dll`。上一轮 `/DELAYLOAD` 只把「加载期失败 `0xC0000135`」推迟成「运行期失败」—— 目标进程执行 `InputHook::setup` 触碰 ONNX 符号时，延迟加载在**目标进程**内搜不到 onnxruntime → **目标进程 `0xC0000005` 崩溃**。唯一变量对照：目标目录有/无 `onnxruntime.dll` → bind=1+存活 / bind=0+崩溃。
- **修复（方案 A1）`c4420ae`**：新增 `libop/hook/DliFailureHook.cpp` 实现 `__pfnDliFailureHook2` —— `dliFailLoadLib` 时改用**本模块所在目录**（op 安装目录）的绝对路径 + `LOAD_WITH_ALTERED_SEARCH_PATH` 兜底加载；非 onnxruntime 的失败一律不干预。两个 `/DELAYLOAD` 目标各编入一份，故显式列入 `OP_COM_SOURCES` / `OP_C_API_SOURCES`。**坑**：`delayimp.h` 默认把该符号声明为 `const`，覆写须先 `#define DELAYIMP_INSECURE_WRITABLE_HOOKS`；实测无 LNK2005（delayimp.lib 的默认钩子是弱符号）。修复后**目标进程不再需要自带 onnxruntime.dll**。
- **验证（真机，自控目标 `dx_target.exe` 置于不含 onnxruntime 的目录）**：绑定矩阵 **10/10 bind=1**（修复前该场景 bind=0 且目标崩溃）；端到端送达 `MoveTo+LeftClick` → move=1 down=1 up=1、`KeyPress(F1)` → key=1；目标进程全程存活。
- **回归**：`op_test` 197 用例 **155 PASS / 35 SKIP / 7 FAILED**。其中 WGC 6 项经 **A/B 判别**（换回修复前 DLL 跑同一 `--gtest_filter=WgcTest.*` → 同样 6 FAILED + 同样 `WgcCapture::Init SEH fault 0xC0000005`）确认为**本机既有 WGC 环境问题**（首个用例 SEH 后熔断连带），与本次改动无因果；另 1 项为已知 `MouseKeyTest.WaitKey` 环境失败。
- **绑定层收口**：`21108d6` Go 补 `SetDxAttr`/`GetDxAttr`（本机无 Go 工具链，未 `go build`）；`6b0af21` SWIG 4.4.1 重新生成，补齐落后契约的 **12 个方法**（wrapper `_wrap_Op_*` 223→235，`_pyop.pyd` 424,960 B，`import _pyop` 后 235 个 `Op_*` 全可见）；`228751a` 四类验证工具入库（`api_surface_diff.py` / `five_layer_matrix.py` / `check_swig_sync.py` / `dx_probe.py` / `dx_target.cpp` + `build_dx_target.py`）。
- **DX 门槛 B（按"够用"原则降级为文档化，未做）**：目标进程须已加载 `dinput8.dll`，否则 `hook_dinput()` 失败即**整体拒绝**输入绑定（`InputHook.cpp:883-890`，P1-9 引入），无辜牵连 `dx.raw` / `dx.win`。改"按需判定"需先把期望通道掩码传进 `SetInputHook`（现第二参数被忽略），属**增强而非必需**。

### 2026-09-16（base 修复补针对性测试 + 判别力验证，2文件，`71cf822`）

- **背景**：73dce39 的四项修复此前只有"编译 + 全量回归"验证（证明未引入回归，未证明修复行为生效）；原 `tests/utils_test.cpp` 仅 2 个 happy-path 用例（ThreadPool(4) / divideBlock(2)）。
- **新增 5 个回归用例**（utils_test.cpp 2→7）：S3 `ThreadPool(0)`（用 wait_for 防挂死）、S1 `count<=0` 清空 + `count>span` clamp、S2 hex2bin 小写、B1 setlog 宽版不再二次解析（**比对 `__op.log` 内容而非返回值**——旧实现同样返回 1）。
- **tests/CMakeLists.txt**：`../libop/base/Utils.cpp` + `Environment.cpp` 编入测试目标（`setlog` 未从 DLL 导出，直接 include 会 LNK2019，跟随 WindowLayout/CursorShape 既有模式），补链接 `shlwapi.lib`。
- **判别力验证（回退对照，实证）**：`git restore --source=73dce39^` 回退 base 重编实测 —— B1 用例**进程中断**（UB 实致崩溃，非理论风险）、S1 zero-count 触发 `Assertion failed: count > 0`（Types.h:99，EXIT=3）、S1 count>span FAIL（size=20≠10 + 20 个 0 宽块）、S2 FAIL（'a'=42/'f'=47 恰为 c-'A'+10）、S3 FAIL（wait_for 5s 超时）。恢复后 7/7 PASS。**5/5 捕获旧缺陷，判别力成立**。
- **附带发现**：op_test（`/MT`、**无 NDEBUG**）与生产（`/MD`、`/DNDEBUG`）编译标志不一致 → S1 在测试中表现 assert 中止、生产中才是除零（报告"release 除零"表述成立）；测试对跨 DLL 内存传递无覆盖（观察项）。
- 验证：全量回归 **187 用例 / 151 PASS / 35 SKIP / 1 FAILED（已知 MouseKey）= 零回归**。

### 2026-09-17（文档/整理类提交 hash 汇总补记）

> 以下提交的内容本身就是文档/整理动作（多数已并入上方各批次条目正文），不单独展开，集中登记提交号：

| 提交 | 内容 |
|------|------|
| `fb447e2` | 模块排查总纲——逐模块五步闭环，17 模块档案+体检清单 A-H+严格金字塔四批序 |
| `cd9199c` | 收官小结——27 提交/106 文件/+6193-1078，A-D 真机闭环，P1/P2 清零 |
| `967c413` | WgcCapture 批3 改动真机复核 10/10 PASS 关闭遗留 |
| `7d1b56e` | SWIG 通道保留作编译型备选（用户拍板，不退役） |
| `ea54241` | CHANGELOG 记 op-capi DLL 预置 6dd9e57（双绑定澄清+可安装化） |
| `2c48143` | doc2 验收记录(md) 纳入 git 版本历史 |
| `2abc08d` | CHANGELOG 记录四处静默失败补日志 + DPI 检测（内容见 2026-09-16 条目） |
| `a08e36b` | CHANGELOG 记录 DX 注入崩溃闭环(方案A1) + 绑定层收口（内容见 2026-09-16 条目） |
| `aae4c38` | 回填 MoveR 收口条目提交号与全量回归终值（内容见 MoveR 收口条目） |
| `5b4cbc6` | 记录 2026-09-17 dx Hook 生命周期修复与测试基线更新（内容见 dx Hook 条目） |
| `6a8a155` | 回填 window 排查批次 hash 74f8e70 |
| `38ff75e` | CHANGELOG 补记 RunApp .lnk 支持 |
| `6007ee6` | CHANGELOG 补记 LayoutWindows 层叠与加固 |
| `c945fb0` | CHANGELOG 补记 image 模块排查闭环 |
| `6b113be` | 全项目整理——docs/ 时间线归档 + workbench/ 中间产物隔离 |

### 2026-09-09（模块排查·批1 base 修复，4文件 +54/-30）

- **base 模块体检（doc2/模块排查_base_2026-09-09.md）后执行 B1+S1+S2+S3**：
  - **B1** `setlog(wchar)` 二次格式化 UB（崩溃级，触发面 58 处宽版调用）——抽 `setlog_text()` 内部输出体，宽/窄两版均"格式化一次→落盘"，不再把已展开文本当 format 二次 va_start/vsprintf_s（日志含 `%` 字面即 UB，`%s` 展开内容含百分号时可能崩）。
  - **S1** `rect_t::divideBlock` release 除零 + 0 尺寸块——入口 `count<=0` 早退 clear、`count>span` clamp 到 span。
  - **S2** `hex2bin` 不认小写 a-f（ProcessMemory.cpp:552 直调未 towupper 解析错乱）——本体入口归一化小写，全局通吃。
  - **S3** `ThreadPool(0)` enqueue future 永不 ready——构造 `threads==0→1`（两调用方已防护，纯加固）。
  - 验证：nmake 全库重编（头文件改动）8m52s EXIT=0 / 0 error；op_test 回归 182 用例 146 PASS / 1 已知 MouseKey 环境 FAIL / 2 DISABLED = **零回归**。产物已同步 bin/x64。

### 2026-09-08（夜·WgcTest 崩溃 SEH 熔断闭环，026123a，2文件 +81/-10）

- **真机复跑（18:20）验证 P0 SEH 熔断生效**：EXIT_CODE=1（非崩溃码 -1073741819），WgcTest 全组 10 例**跑完不中断**。第 5 例 `NormalAutoUsesWgcForKnownBrowserClasses` 日志出现 `WgcCapture::Init SEH fault code=0xC0000005` → worker 正常收尾（init not ready）→ **FAIL 而非进程崩**；第 6-10 例 `BindEx: WGC broken by previous in-process SEH fault` 熔断快速失败。结果 4 PASSED / 6 FAILED 输出可读、根因明示。这是对 18362 WGC 系统组件崩溃（非我们代码 bug）的工程化兜底：**进程不亡、可判、可跑**，而非修复系统。
- 提交 026123a 含全套工作树改动：SEH 壳 `win10InitSehGuard`（__try/__except 规避 C2712）+ 进程级熔断 `s_win10WgcBroken`（BindEx/requestCapture 快速失败）+ A（applySessionOptions Borderless 轮询替代 .get() 无限阻塞）+ C（worker join 轮询+detach 兜底）+ 时序常量 300/200→2000 + Init 链 4 处阶段日志。
- C 组待办状态：窗口功能全序列前 4 例（静态/普通/DXGI 首帧/最大化裁剪）真机 PASS；后 6 例 FAIL 归因系统 WGC 崩溃 + 熔断连锁，**非功能缺陷**。若要全绿 → P1 进程隔离（验收脚本逐例独立跑 `--gtest_filter`），待用户拍板。
- **P1 进程隔离验证（18:31）——C 组完整闭环，10/10 全 PASS**：`doc2/run_wgc_isolated.bat`（逐例独立进程）10 例全过（exit=0，含第 5 例 NormalAutoUsesWgcForKnownBrowserClasses 与 6-10 例全部窗口场景）。**结论：WGC 功能实现零缺陷；崩溃纯属 18362 同进程背靠背会话系统 bug（kernelbase AV）；026123a 的 SEH 熔断兜底被证为正确且必要**（同进程跑保进程不亡，逐例跑证功能无损，两法互补）。真机验收 A/B/C 三组全部收官。

### 2026-09-08（晚·OCR 根因批，3c61c19，3文件 +66/-18）

- **AutoOcrLine 错字 + 耗时双根因坐实（代码级）**，真机 smoke B 组复盘：
  - 错字根因：`autoocr_line` 不做行定位、整区域直 rec，区域含上下留白被等比压扁（620x160 窗、文本行仅 35px → 字符缩到 ~10px 糊）→ '愿'→'原'、'树'重复、'-778'→'77'。det 版（autoocr_ex/ocr_from_file）先裁行所以全对，非遮挡、非截取差异。
  - 耗时根因：`SetIntraOpNumThreads(1)` 单线程推理（d10c796 首版即有，无演进理由）。67ms ≈ det~30 + rec~40（PP-OCRv4 单线程量级）；目标 9-13ms 是 rapidocr 多线程基准。
- 修复（2 文件）：
  - `OnnxOcrEngine.cpp`：线程参数化 `--threads=N`（缺省 min(4,核)；`--threads=0` 不设走 ORT 默认=全核），SessionOptions 设置移入 init（Impl 构造不再锁 1）。
  - `ImageSearchService.cpp` `autoocr_line`：二值图水平投影切行（行内空隙 ≤3px 合并、段高 <5px 滤噪）→ 每行独立直 rec → y 序拼接。跳过 det 的快路径语义保留，多行区域从"整窗压一行乱码"升级为逐行拼接。
- 沙箱验证：编译过（DLL 15:03）；排除 WGC 全量 **146 PASSED / 1 已知环境 FAIL（MouseKey）** 零回归。
- **真机复核（15:08）ALL PASSED 闭环**：`autoocr_line` '许原树材[320,77]' → **'许愿树[320,-778]12345'**（投影切行生效）；耗时 autoocr_line avg 49.8→**33.4ms**（含整窗截图）、ocr_from_file 67.3→**42.6ms**（det+rec 全流程）。仍高于 9-13ms 纯 rec 目标——剩余构成含截图/二值化/文件IO/小张量线程收益有限，留后续引擎热点核查（可选）。已提交 3c61c19。

### 2026-09-08（晚）

- **真机冒烟修复：GdiCapture 绑定后放大尺寸钳制（f0d689d，3文件 +85）**：真机冒烟 A 组暴露——绑定 320x200 后窗口放大到 920x720，整窗 Capture 产物仍为 320x200（diag 读文件头证实），新区域内 GetColor 越界返回 000000。
  - 根因：`RectConvert`（BindingSession.cpp:543）用 `get_width()/get_height()` 钳请求上限，且每帧先调 `_capture->refreshMetrics()`（:539）；但 **GdiCapture 未 override refreshMetrics**（基类空实现，WgcCapture 有同款），`_width/_height` 锁死绑定时刻值 → 放大后截取区域被钳到旧尺寸。6314cbd/b63fe74 只修了偏移与容量协商，未覆盖此上限刷新缺口。
  - 修复：`GdiCapture` override `refreshMetrics()`（GetClientRect 刷新 `_width/_height`，与 BindEx 初始化同款语义）。
  - 回归用例：`ImageColorTest.GdiCaptureRefreshesFrameSizeAfterEnlarge`（放大超绑定尺寸 → Capture 文件宽高==新客户区 + 新区域 GetColor 非黑）——现有 `GdiCaptureRefreshesClientOffsetAfterResize` 只取色 (60,60) 测不到钳制上限。
  - 验证：新用例沙箱 PASS（区分性，修复前必 FAIL）；排除 WGC 全量 **146 PASSED / 1 已知环境 FAIL（MouseKey）** 零回归。冒烟脚本同步改（root topmost+lift 防 BitBlt 屏幕 DC 遮挡截错；B 组补 ocr_from_file 纯 rec 计时对照）。
  - **真机闭环（2026-09-08 14:53）**：smoke_real.py A 组 normal/gdi 均 PASS（中心/右下角 FFFFFF），B 组 OCR PASS（autoocr_line 49.8ms 含整窗截图；ocr_from_file 纯 rec 67.3ms 仍高于 9-13ms 目标——留待引擎侧优化核查）。已提交 f0d689d。遗留观察：autoocr_line 绑定路径错字 '许原树材[320,77]' vs 文件版 '许愿树[320,-778]12345'，topmost 后仍现 → 疑绑定路径 BitBlt 截到内容与文件版不一致，后续核查（下节已坐实为不裁行所致）。

### 2026-09-08（下午）

- **全盘核查修复批次（6314cbd，12文件 +187/-46）**：4 路子代理分模块只读深扫 + 关键项人工复核（报告 `doc2/第二轮_全盘核查报告.md`）。
  - P0-1 **GdiCapture**：PrintWindow/normal 分支写共享段前 `ensureSharedFrameCapacity` 容量协商（镜像 HookCapture），窗口 resize 放大不再越界写穿共享段；恢复 `_pmutex` 帧锁；FrameInfo 头尺寸与整窗载荷一致。
  - P0-2 **D3D12Capture**：废弃 `commandQueueOffset_` 野指针取 queue（swapchain vtable 当 ID3D12CommandQueue 调 ExecuteCommandLists，D3D12 游戏必崩）；改 `device->CreateCommandQueue` 自建拷贝队列 + `ID3D12Fence` 围栏同步（Execute 后 Signal / 下帧 Wait），command allocator 每帧 Reset。
  - P0-3 `str2colordfs`/`str2colors`：颜色串空段（前导/连续 `|`）跳过，防空 vector 取下标 UB（CmpColor/FindColor 共用解析器）。
  - P0-4 `WindowService::FindWindowByProcess`：`titles = titles;` 自赋值→`titles = title;`（两处），子窗口搜索恢复标题过滤。
  - P0-5 `WinMouse`/`DxMouse::GetCursorPos`：POINT 初始化为 {0,0}，GetCursorPos/ScreenToClient 失败不再回垃圾栈值。
  - P1-6 FindWindow/FindWindowEx 入参 NULL 判空；FindWindowByProcess `wcsstr` 先判空再传（needle 不可为 NULL）。
  - P1-7 GetWindowState 语义对齐大漠：flag1（激活）`GetActiveWindow`→`GetForegroundWindow`（原跨进程恒 false）；flag5（置顶）→ `WS_EX_TOPMOST` 判定。
  - P1-12 `Image::read(内存路径)` 补 `IsSupportedImageFormat` 校验：拒绝 16bpp 等不支持格式，不再返回未初始化内存。
  - P1-13 FindColorEx/FindMultiColorEx/AutoOcrEx 结果上限 off-by-one（原 1800 上限实返 1801）：先判 `find_ct>=max` 再收集，集满即停。
  - E3 AutoOcrEx 输出按阅读序稳定排序（上→下、同行左→右）。
  - E4 YOLO `--labels=@file`：支持从 UTF-8 文件按行读类别（ultralytics classes.txt 格式）。
  - 验证：编译通过；回归 145 PASSED / 71 SKIP / 1 已知环境 FAIL（MouseKey），与基线一致无回归。
  - 复核排除误报：ProcessMemory FindData 无句柄泄漏（break 路径均汇聚 CloseHandle）。

### 2026-09-08

- **YOLO 内置化（70170dc）**：引擎抽象 `YoloEngine` + `HttpYoloEngine`（原 HTTP 平移）+ `OnnxYoloEngine`（pimpl，进程内 ONNX 推理）。`YoloDetector` 退化为引擎选择器，对外 `SetYoloEngine/YoloDetect` 接口不变。
  - **版本自适应**：按输出张量形状自动识别，无需版本参数——v5 `[1,3*8400,5+nc]`（obj×cls）/ v8-v11 `[1,4+nc,8400]` 通道在前 / `[1,8400,4+nc]` 转置；anchor 数由模型输入尺寸推得，nc 从形状推导。
  - 预处理 letterbox（灰114）+ /255 + RGB CHW；类别感知 NMS；argv：`--conf= / --iou= / --labels=`（UTF-8 逗号分隔）。
  - **方案B**：默认不内置模型（DLL 零增量）。`("onnx","",...)` 走资源段（构建期检测 `build/_deps/yolo_models/yolo.onnx` 存在才编入）；`("onnx","path.onnx",...)` 外挂任意自训模型。
  - 验证：Yolo 用例 8/8；全量回归 145 PASSED。

- **OCR 阶段2/3（6fcd028）**：`AutoOcrLine`（COM id265，单行整图直 rec 跳 det 快路径，bbox=整图）+ `AutoOcrEx`（id266，输出 `x1,y1,x2,y2,conf,text|...` 屏幕绝对坐标，返回行数）。全链路接线：COM/C-API/Python/Go。

### 2026-09-04

- **第二轮金字塔 L1+L2（6ea3ff3，24文件 +864）**：
  - L1 内存搜索：`FindData` / `FindDataEx` / `GetModuleBaseAddr`（COM id260-262）。特征码 `??` 通配、16MB 分块、首非通配字节 memchr 锚点、uintptr_t 全程。
  - L2 图色修正：`FindColorBlockExS`（id263，mode=1 并查集聚类重合窗口）+ `FindLineExS`（id264，Hough 直线 min_points 阈值根治幻觉线 + 孤立点去噪）。
  - 核验撤销两项：FindPicMT（FindPic 内部已是多线程默认路径）、DllInjector 超时（8e4bdca 已修）。

### 2026-09-03

- **OCR 解码期字符白名单（7de779d）**：`SetOcrEngine` argv 支持 `--charset=@zh0123456789[],-+`（`@zh`=字库内全部中文 U+4E00-9FFF）。ctc_greedy 加 mask：白名单外类别屏蔽、blank 恒允许、logits 子集 softmax 重归一；模型 6625 类 vs keys 6623 错位兼容。

### 2026-09-02

- **OCR 引擎内置化（d10c796）**：抽象 `OcrEngine` + `OnnxOcrEngine`（进程内默认，PP-OCRv4 det/rec 编入 DLL 资源段）+ `HttpOcrEngine`（远程兜底）；`HttpOcrService` 退化为引擎选择器。附带 `FindLineEx` 接线与默认去噪增强（`_binary_preprocess_mode` 默认删孤立单点，`SetBinaryPreprocess(0,0,2,1)` 关回）。
- DLL 体积 25.4MB（ONNX Runtime 共享链接 +2 DLL 随插件分发）。

## [0.4.8.3-p1] — 2026-08 金字塔评审修复轮

### 2026-08-05

- **b63fe74**：GdiCapture 每帧重算客户区偏移，消除窗口 resize 后 FindPic 错位。
- **9f197e5**：L2 逐功能解剖报告 + dx 输入三通道开关。

### 2026-08-04

- **8e4bdca**：P1-P3 优化（CPU 采样基准/注入超时资源释放/SWIG 异常/验证闭环/构建环境）。
- **6ffae1b**：L3 COM 接口层——Invoke try/catch（/EHa）+ 13 方法 NULL 检查 + 41 方法 CopyOutBstr。
- **8bec55e**：L2 修复 `DisplayHook::is_capture` 跨线程数据竞争（atomic）。
- **8e208c4**：L1 建议修 A/B/F（DllInjector + ProcessMemory）。
- **56f35d9**：L0/L1 缺陷修复 + minhook 静态链接（去 minhook DLL 依赖）。

## 测试基线

- **op_test 全量（2026-09-17 `bb98e92` 后实测，无 filter）：197 用例 / 164 PASS / 26 SKIP / 7 FAILED**。7 FAILED = WGC 6（首个用例 `WgcCapture::Init` SEH 0xC0000005 → 熔断连带，**已用 A/B 判别确认为既有环境问题**）+ `MouseKeyTest.WaitKey`（已知环境项）。SKIP 26 = `OcrFixture` 25（本环境无 OCR 服务）+ `IntegrationTest` 1。`MouseKeyTest.*` 单跑为 **39 RUN / 38 PASS / 0 SKIP**（仅已知 `WaitKey` 环境失败）。
- 上一基线（2026-09-16 A1 后）：197 / 155 PASS / 35 SKIP / 7 FAILED。**差值 = 9 条 `DxMode*` 由假 SKIP 转为真跑 PASS**（见 2026-09-17 条目），非回归。
- op_test 当前（2026-09-09 P1/P2 后实测，`--gtest_filter=-WgcTest.*`）：**182 用例，146 PASSED / 1 已知环境 FAIL（MouseKeyTest.WaitKey）/ 余为 SKIP，零回归**。WgcTest 需真机（沙箱无 WGC worker 会 segfault，非回归；真机隔离跑 `doc2/run_wgc_isolated.bat` 预期 10/10）。
- 运行方式：`scripts/run_tests.ps1`，或 Git Bash：`PATH+="build/nmake-x64-Release/libop" ./tests/op_test.exe`。

## 待办

- [x] 真机验收（验收包已就绪：`doc2/真机验收清单.md` + `doc2/smoke_real.py`，2026-09-08 产出）：
  - [x] A 组 P0-1 GDI/normal 放大超容 Capture（脚本一键，normal+gdi）—— **2026-09-08 14:53 真机 PASS，闭环 f0d689d**
  - [x] B 组 OCR 三件套：AutoOcrLine/AutoOcrEx/--charset + 耗时 —— **3c61c19 修复后复核 PASS**：错字消除（'许愿树[320,-778]12345'）；autoocr_line 33.4ms、ocr_from_file 42.6ms（仍高于 9-13ms 纯 rec 目标，剩余为截图/二值化/文件IO/小张量开销，可选后续核查）
  - [x] C 组 WgcTest 真机窗口组（最大化/最小化/resize 全序列）—— **026123a SEH 兜底 + P1 进程隔离双闭环**：同进程全组跑完不崩（前 4 PASS，后 6=系统崩溃+熔断连锁）；`run_wgc_isolated.bat` 逐例独立进程 **10/10 全 PASS** → WGC 功能零缺陷，崩因纯属 18362 背靠背会话系统 bug
  - [x] D 组 P0-2 D3D12 hook 截图 —— **2026-09-08 19:53 真机闭环（自建 d3d12_target.exe 载体 + 注入依赖治本 95fc42e）**：渲染 hook 链路**首次端到端跑通**。首个盲点=**注入依赖 0xC0000135**：HookCapture 注入模块按宿主同构选（c_api 宿主→op_c_api_x64.dll），其非系统依赖 onnxruntime.dll 在 libop 目录（m_opPath），目标进程 LoadLibrary 标准搜索序找不到 → 注入失败且 setlog 默认静默不可见（须 `set_show_error_msg(2)` 开 `__op.log`）。**治本 95fc42e**：注入前 MakeRemoteFunction 远端 SetDllDirectoryW(m_opPath)、Inject 后无条件恢复（RPC 执行成功但取结果抛异常被 catch 误报 false——实测目录已生效 Inject 成功，故恢复不依赖返回值）；BindEx/BindNox 双路径。冒烟层 cwd 规避已还原，**不带规避 ALL PASSED**（bind=True、三色 distinct=3、Capture 像素 PASS）。待查噪音：①unbind 报 OpUnBindWindow failed（无 setlog 不影响功能）；②SetDllDirectoryW RPC 取结果抛 unknown exception（降级无碍，根因未明）。DPI 注意：python 非 DPI aware，get_client_size 报虚拟坐标，断言用固定客户区。
  - [ ] E 组 YOLO 自训模型 v8/v11 转置路径 + --labels=@file —— **2026-09-08 挂起**：用户暂无自训模型，且外网全断（github/hf/pypi 全 000）无法取官方预训练 onnx 顶替。机制层代码已就绪（decode ch_first 转置自适应 + `--labels=@file` 按行读取，见 OnnxYoloEngine.cpp:269/355），成功路径未闭环。恢复条件：任一合法 yolo 检测 onnx（v8/v11 各一更佳）到位后，`smoke_real.py --yolo-model/--yolo-image/--yolo-labels` 三参重跑即验，无需改码。
- [x] 遗留观察：autoocr_line 绑定路径错字（'许原树材[320,77]'）vs ocr_from_file 全对 —— **已坐实**：非截取差异，autoocr_line 不裁行整窗直 rec 压扁字符所致；3c61c19 投影切行修复后真机复核正确。
- [x] L2 暂缓项拍板（2026-09-08）：① Capture 未绑定回退桌面截图——**实测已存在**（check_bind 自动 BindWindow(桌面)，137e948 起；probe 证未绑定 get_color 返真实桌面像素/capture 307KB），核查报告"未绑定空返回"不成立；残留风险=忘绑定静默打桌面，本次仅补 check_bind setlog 诊断（E5，用户批"维持+日志"）。② 去噪全局扩展——**维持分界不动**（E6，用户批"维持"）：色块三件套保 1px 语义、旧 FindLine 保原语义；找字/OCR 域已默认 mode=1 去噪；autoocr 系旁路属刻意，未接入。E5 改动已提交 **37fab58**。
- [x] **P1 竞态类六项（第二轮核查遗留，2026-09-09 三批闭环）**：批1 **a35eb3e**（P1-14 TemplateMatcher static ORB → thread_local 线程隔离；P1-10 InputHookClient UnBind 先远端释放后清引用+RPC 异常保留可重试）；批2 **af037b2**（P1-8 InputHook 状态镜像 m_mouseState/m_keyboardState/m_vkState/m_wheelDelta 新增 g_stateMutex 消除无锁 RMW——fill_mouse_state/consumeWheelDelta 读清原子化，m_inputLock/m_dxAttrs 转 atomic；P1-9 hook_dinput 全失败不再谎报成功，setup 中止输入绑定）；批3 **1be3057**（P1-11 Pipe close 对 reader 阻塞 ReadFile 调 CancelSynchronousIo，防子进程退出后孙进程持写端致 join 无限挂起；P1-15 WgcCapture 尺寸读写经 sharedResourceMutex_ 快照/写入 + getFrameInfo 覆写持资源锁——核查确认 GDI/Hook 后端 ensure 删重建全程持 _pmutex 无同病，仅 Wgc 独病）。每批 nmake+op_test(-Wgc) 零回归（仅已知 MouseKey 环境失败）。**WgcCapture 收帧/尺寸路径改动已真机复核**——2026-09-09 用户跑 `run_wgc_isolated.bat` **10/10 全 PASS 零崩溃**，含批3 核心路径用例 FirstFrameResizeAndCloseScenarios / RepeatedBindUnbindAndMaximizedRepeatedCapture / 最大化两例，无功能回归。
- [x] **P2 死代码清理（2026-09-09，提交 1bf2c89，10 文件 -403 行）**：删 TesseractOcr.{h,cpp}（从未编入 CMake 源列表）、ImageView.h（class ImageView 零引用，撞名 RawImageView 独立保留）、ImagePreprocessor.h（空壳转发头）4 个死文件；**#18 报告误判修正**：WindowState.cpp 实为 WindowService 的 9 个方法实现（8 个有 COM API 调用链），不能整文件删——只删唯一死的 `GetTopWindowSp`（0 调用，唯一引用 GdiCapture.cpp:107 注释代码；含 GetWindowLongA 不更新 i 的死循环缺陷，删定义+WindowService.h:45 声明）；WinKeyboard.cpp 删 file-static `oem_code`（8-33 含函数内局部码表，0 调用）；ImageSearchAlgorithms 删 `gen_next`（.h:47+.cpp:188）/`Connectivity`/`extractConnectivity`（.h:56+.cpp:263）及连带 `flood_connectivity`（仅被二者调用）。残留仅注释（GdiCapture.cpp:107、KeyboardBackend.cpp:6）与 l2_audit_out.txt 快照，非源码。op.rc TODO 占位**维持现状**（用户拍板，非死代码，UTF-16 留待填真实元数据）。每批 nmake+op_test(-Wgc) 零回归（182 用例 146 PASS 仅已知 MouseKey 环境失败）。
- [x] **OCR 耗时核查（2026-09-09，纯核查未改码，报告 doc2/OCR_性能核查.md + 剖析脚本 ocr_profile{,_2,_3}.py）**：沙箱复现 ocr_from_file 冷净 49ms（真机 42.6 同量级）、单行 1 次 rec；**同配置跨进程 49 vs 130-150ms 3 倍波动**——经冷却 60s 复测排除降频，归因共存负载（雷电 HD-Player 常驻/SearchIndexer/i5-13400 P-E 核调度），9-13ms 目标本机日常环境不可达不可复现。det 缩放实验（张量 160×608→32×160）仅省 26ms（20%）→ det 非绝对大头；autoocr_line 免 det 仍 33ms → rec 单行本机或 ≥20ms（未复现注释"4线程 10-15ms"）。threads 4 vs 1 省 46ms。**瓶颈归属无法外部定论（C-API 无 rec-only 文件入口），需引擎内 QPC 分段计时（已列建议，待拍板）。**
- [x] **pyop vs op 双绑定澄清 + op-capi 可安装化（2026-09-09，提交 6dd9e57）**：初判"pyop 是死代码"被推翻——`python/pyop/` 是 **SWIG 4.4.1 生成绑定**（依赖 `_pyop` C 扩展，CMake build_swig_py=ON 编译，根 pyproject 为 scikit-build-core 编译通道），`bindings/python/op/` 是 **ctypes 新绑定**（纯 .py 零编译，smoke/剖析实际使用）。**进一步核查推翻"改根 pyproject wheel.packages 指向 ctypes"方案**：`bindings/python/` 本就是独立发布单元（自带 pyproject.toml，name=op-capi，纯 setuptools，README 明写与 SWIG 相互独立）；`_ffi._candidate_paths()` 候选链第 3 位即包内 `op/bin/x64/`，架构完备仅 DLL 缺位。**落地**：DLL 预置 `bindings/python/op/bin/x64/`（op_c_api_x64.dll 26.6MB + onnxruntime.dll 11.2MB + providers_shared），.gitignore 增 `bindings/python/op/bin/` 防 37.9MB 入库；验证=仓库外 cwd 无参 `Op()` 构造成功自动命中包内 DLL（get_last_error=0）→ `pip install ./bindings/python` 开箱可用。**遗留**：SWIG 通道（根 pyproject+swig/+python/pyop/）**保留作编译型备选**（2026-09-09 用户拍板，不退役不删，需要编译型 wheel 或 C 扩展场景时仍可用）。
- [~] **push：暂缓**（2026-09-09 收尾时共 24 个提交，56f35d9 起最新见 `git log`）。2026-09-08/09 复测 github/gitee/gitcode/hf/pypi 全不可达（白名单式封锁）——2026-09-09 用户定调：先不 push、不做 bundle 备份，变更以本地记录为准（git 提交链 + 本 CHANGELOG + 项目 memory）。网络恢复后可推时无需特殊准备（提交链完整）。
