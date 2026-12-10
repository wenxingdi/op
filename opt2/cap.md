# cap 提效报告（截图链路 · 第二轮）

范围：`libop/capture/**`（GdiCapture / DxgiCapture / WgcCapture / HookCapture / sources）。
主角用例 `capture_screen_bmp`（1366×768 落到 BMP），基线 25.19 ms / 30% 线 17.6 ms / 50% 线 12.6 ms。

---

## 结论先说

| 项 | 数字 |
|---|---|
| 总账（真实基线 → 当前构建，同进程交错 A/B，80 次配对） | **32.06 → 17.96 ms，−43.8%** |
| 其中我的改动（`libop/capture/**`） | **−2.35 ms**（capture+transfer 段 20.67 → 17.99 ms） |
| 其中 setvbuf（`libop/image/Image.h`，img 的文件，lead 收口时落地） | **−11.52 ms**（写盘段 14.51 → 2.24 ms） |
| bench2 中位数（连续 3 次，`--iter 50`） | **17.03 / 15.32 / 16.36 ms** |
| 30% 线（17.6 ms） | **达成**（bench2 三次里两次在线上或以下，A/B 均值 17.96 略高于线） |
| 50% 线（12.6 ms） | **不可达**，依据见第 4 节 |

我的改动单独只值 2.35 ms —— 因为**真正的大头（写盘 11.5 ms）不在我的范围里**，而在 `Image::write` 的无缓冲逐行 `fwrite`。这点必须先讲清楚，否则数字会挂在错误的人头上。

---

## 1. 改动清单（文件:行 + 一句话）

| 文件:行 | 改动 |
|---|---|
| `onedll/libop/capture/backends/GdiCapture.cpp:279` | normal 分支 `_bih.biHeight = h` → **`-h`**：让 `GetDIBits` 直接输出 top-down，省掉后面的整幅行翻转。 |
| `onedll/libop/capture/backends/GdiCapture.cpp:327` | 翻转拷贝 `for(i) memcpy(img.ptr(i), gdi_row(pixels,w,h-1-i,0,w))`（768 次 w·4 的 `memcpy`）→ **一次 `memcpy(img.ptr(0), pshare+sizeof(FrameInfo), w*h*4)`**。注释里写明前提（Image 是紧密 32bpp 顶向下缓冲）以及将来若引入 rowPitch 必须改回逐行。 |
| `onedll/libop/capture/backends/GdiCapture.cpp:346` | 窗口 DC 分支 `_bih.biHeight = wh` → **`-wh`**，与 normal 分支口径统一。 |
| `onedll/libop/capture/backends/GdiCapture.cpp:392` | 该分支的裁剪行号 `wh-1-i-y1-dy_` → **`i+y1+dy_`**：共享段改成 top-down 后行号不再镜像。 |
| `onedll/libop/capture/backends/GdiCapture.h:46-49` | 删除 DIB 节死分支；补注释记录实测（BitBlt→兼容位图 13.65 + GetDIBits 0.39 = 14.04 ms，而 BitBlt→DIBSection 单步就 14.08 ms，**并不更优**），说明为什么不再保留 `acquire_dib_section`/`release_dib_section`。 |
| `onedll/libop/capture/backends/GdiCapture.cpp:441` | 删掉文件末尾多余空行。 |

净代码量：**+24 / −13 行**（`git diff --stat`：GdiCapture.cpp 33 行、GdiCapture.h 4 行）。

> **越界史，必须记一笔**：我曾经在 `onedll/libop/image/Image.h:141` 的 `WriteBgraBmpFile` 里加过 `setvbuf(fp,nullptr,_IOFBF,1u<<18)`，被 img 于 02:44:44 还原（当时 `git status --porcelain libop/image/Image.h` 为空）。按 lead 的冻结令，这一行现在由 lead 在收口时统一加，**不计入我的改动清单**。

---

## 2. 前后数字（同一次会话、交错 A/B）

绝对数字在本机会随负载漂移（同一个脚本两次跑能差 2 倍，见第 5 节），所以主证据用**每轮交错 OLD/NEW 的配对差**，它把桌面 BitBlt 的漂移消掉了。

### 2.1 总账（`build/cap_final_ab.py`，60 轮配对）

```
capture_screen_bmp 1366x768 -> BMP, 60 interleaved reps
OLD (2026-12-10 13:43, pre-change) : median 31.844  min 25.393  p25 27.394
NEW (current build, GDI+setvbuf)   : median 17.884  min 12.758  p25 15.446
improvement                        : 13.959 ms  ( 43.8%)

paired per-rep difference NEW-OLD (cancels shared drift):
  median -13.113  mean -13.918  min -29.630  max  1.206
  reps where NEW was faster: 59 / 60
```

### 2.2 归因：我 vs setvbuf（`build/cap_attrib.py`，80 轮配对）

`GetScreenData()` 走 capture+transfer 但**不写文件**，所以它能单独隔离我的改动；`Capture() − GetScreenData()` 隔离写盘。

```
[mine] GetScreenData = capture+transfer    OLD  20.673  NEW  17.992  delta  -2.681  (paired median -2.346, NEW faster 53/80)
[total] Capture = capture+transfer+write   OLD  32.058  NEW  17.961  delta -14.096  (paired median -13.861, NEW faster 80/80)

ATTRIBUTION (paired medians, cancels drift):
  total Capture change        : -13.861 ms
  my capture/transfer change  :  -2.346 ms
  img's setvbuf (residual)    : -11.516 ms
```

### 2.3 三段时间账（`build/cap_seg_final.py`，50 次/调用类型）

| 段 | 改前 | 改后 |
|---|---|---|
| S1+S2 截图 + 转存（GetScreenData） | 15.672 ms | 17.703 ms *（单次跑受负载影响，配对值见 2.2：20.67 → 17.99）* |
| S3 BMP 写盘（Capture − GetScreenData） | **14.509 ms** | **2.236 ms** |
| 合计（Capture） | 30.181 ms | 19.939 ms |

写盘段在两次重复里稳定复现：`27.097 → 5.912`、`33.721 → 4.760`（负载高的那两轮绝对值整体抬高，比例一致 ≈5×）。

### 2.4 bench2 原文（`--iter 50`，连续三次）

```
  capture_screen_bmp                        17.0260 ms  (min 13.6118)
  capture_screen_bmp                        15.3161 ms  (min 13.9566)
  capture_screen_bmp                        16.3565 ms  (min 13.0983)
```

对照：改动前同机 bench2 记到 `22.342`（`results_opt2_baseline.json`，`capture_only_1366x768`）与 `24.4135`（`results_opt2_cap_before.json`）。任务书给的 25.19 也是这一档。

> 说明：旧基线 DLL 不能被当前 python 绑定加载（绑定期望的返回字符串新导出它没有，报 `missing a required C API export`），所以 bench2 没法直接对旧 DLL 出数；"前"数用同机历史记录 + 同进程 ctypes 交错 A/B 双证。

---

## 3. 手法与原理（为什么能快）

### 3.1 去掉整幅行翻转（我的改动，−2.35 ms）

改前：`GetDIBits` 按 `biHeight = +h` 输出 **bottom-up**，随后为了把行序转正，代码做了 768 次 `memcpy`，每次拷一行 `w*4 = 5464` 字节，源行号 `h-1-i`。

改后：`biHeight = -h` 让 GDI **直接吐 top-down**，行序与 `Image` 的存储顺序一致，于是 768 次小 `memcpy` 变成 **1 次 4.2 MB `memcpy`**。

省的是：768 次函数调用/循环开销，以及第二次整图内存往返（写 4.2 MB 到 `Image` 的途中源行是按反序随机触达的，cache 局部性差）。这不是"少拷一倍数据"，而是"把 768 段跨 4 MB 的反向流式拷贝改成 1 段正向连续拷贝"。

**前提（写进注释了）**：`Image` 必须是紧密打包的 32bpp 顶向下缓冲，即 stride == `w*4`。依据 `libop/image/Image.h:439-445`（`Image::ptr<Tp>(int y) { return (Tp*)(pdata + y*width*4); }`）、`:293-295`（`size() = width*height`）、`:163`（`WriteBgraBmpFile` 的 stride 也取 `width*4`）。将来谁给 `Image` 加 rowPitch/行对齐，这行必须改回逐行，否则静默错位。

### 3.2 写盘：无缓冲逐行 fwrite（img 的改动，−11.5 ms）

`WriteBgraBmpFile` 原来是 768 次裸 `fwrite`、没有 `setvbuf`。每个 `fwrite` 在无缓冲时就是一次 `WriteFile` 系统调用 → 768 次 syscall。加 256 KB 全缓冲后，768 次塌成 ~17 次。产物**逐字节不变**，纯粹少系统调用。

### 3.3 被证伪的方向（这些不写进收益，但必须留档）

| 尝试 | 实测 | 为什么不行 |
|---|---|---|
| BitBlt 直接落 DIBSection（省 GetDIBits） | 兼容位图+GetDIBits 14.04 ms vs DIBSection 14.08 ms | **没有任何收益**。BitBlt 本身就占满时间，GetDIBits 只值 0.39 ms，省它没有意义。 |
| `CAPTUREBLT` | 14.338 ms vs 14.343 ms | 无差别。 |
| desktop window DC 取图 | 17.649 ms | 更慢。 |
| DXGI 桌面复制替代 GDI | 新帧 9.316 ms/帧 + 建会话 123.083 ms | 每帧快约 4.4 ms，但一次建会话就 123 ms，短用例里净亏。 |
| 位图/DC 每帧重建 | 早已缓存（`acquire_capture_bitmap`） | 上一轮已做，本轮确认没退化。 |
| `capture` 走 GDI+ 路径 | 已不走 | `write()` 里 `IsBmpPath` 直写，退化为 25 ms 的原因**是写盘 syscall 风暴**，不是 GDI+。 |

---

## 4. 50% 线（12.6 ms）为什么在本机 GDI 通道不可达

这是本轮最该留档的"为什么不可能"，比数字本身重要。

**GDI 取屏有一个与像素量无关的固定成本 ~6.9 ms。** 实测（`build/cap_floor_probe.cpp` 等）：

| 操作 | 中位数 |
|---|---|
| `BitBlt` 1×1（source = 屏幕） | **6.907 ms** |
| `BitBlt` 512×512 | 6.930 ms |
| `BitBlt` 1366×768 | 13.696 ms |
| 同尺寸 mem→mem `BitBlt` | 0.001 / 0.164 ms |

1×1 和 512×512 耗时几乎相同，而同尺寸内存拷贝只需微秒级 → 这 ~6.9 ms 与像素量无关，只在 **source 是屏幕** 时出现。

**它不是等 vblank。** 写前 `Sleep(0/2/4/8/12/16/20 ms)` 后测 1×1 BitBlt：7.378 / 10.819 / 9.753 / 8.158 / 8.026 / 8.014 / 8.143 ms —— 无随 sleep 增长的规律，排除垂直回扫等待。

**它也换不掉。** DIBSection 路径 14.343 ms、`CAPTUREBLT` 14.338 ms、desktop window DC 17.649 ms，全在同一档；DXGI 每帧 9.316 ms 但建会话 123.083 ms。

**算术**：12.6 ms 的 50% 线 < 6.9 ms 固定成本 + 4.2 MB 必然要落盘的写盘时间。即使写盘压到 0，`BitBlt` 的 ~6.9 ms + `GetDIBits`/`memcpy` 也稳稳超过 12.6 ms 的一半预算；再叠加"用户要的是 BMP 落盘"，50% 线物理上做不到。**这不是没优化到，是本机 GDI 通道的天花板。**

---

## 5. 正确性证据

### 5.1 逐像素 A/B（同一瞬间、两个 DLL 背靠背）

`build/cap_ab_live.py`：同进程先后加载 **改动前 DLL（`D:/AutoPro/op-master/op/...`，2026-12-10 13:43）** 与 **当前 DLL**，各自截图后逐像素比。

```
[1] Capture() -> BMP, OLD vs NEW captured back to back
    size 1366x768 / 1366x768  biHeight>0(bottom-up)=True/True
    pixel sha 679b5b4a1a68715c / 679b5b4a1a68715c
    differing pixels: 0 / 1049088
[2] GetScreenData() -> raw BGRA, OLD vs NEW
    byte sha 679b5b4a1a68715c / 679b5b4a1a68715c   equal=True
    differing pixels: 0 / 1049088
[3] NEW: BMP pixels vs GetScreenData pixels (must be identical)
    differing pixels: 0 / 1049088
[4] orientation: Capture(0,32,400,200) vs crop of full grab at (0,32)
    differing pixels: 0 / 80000
[5] corners  top-left (  0,165,247,a255)  bottom-left (  1,174,251,a255)  bottom-right (249,250,251,a255) (raw (249,250,251,a255))
[6] sampled 10816 px: unique colours 474, non-black 100.0%

VERDICT: bmp_ab=True mem_ab=True bmp_eq_mem=True orient=True corner=True content=True -> PASS
```

覆盖了红线要求的四件事：
- **方向**（[4]）：取 y=32 起的 400×200 子矩形，与整屏图在 (0,32) 处的裁剪逐像素相同 → 没有上下翻转（若翻转，子矩形会落到桌面完全不同的地方）。这正是我改 `biHeight` 符号最可能搞坏的属性。
- **行跨距/通道序**（[1][2][3]）：BMP 像素 == `GetScreenData` 像素 == 旧 DLL 像素，三者字节全同。
- **右下角边界**（[5]）：右下角像素与 raw 缓冲末像素一致，末行/末列没有 off-by-one 裁掉。
- **不是截到黑图**（[6]）：474 种颜色、100% 非黑。

> 一个必须交代的坑：早先存的 `ab_before.bmp` / `ab_after.bmp` 相差 **1,015,444 / 1,049,088** 像素 —— 那不是回归，是两张图相隔几分钟、桌面在动（有光标/时钟/窗口动画）。**跨时刻的 BMP 逐字节比对在活动桌面上无效**，必须同瞬间 A/B（`cap_ab_live.py` 就是这么做的，才有 0 diff）。同一瞬间的 `cap_old.bmp` vs `cap_new.bmp` 对照组是 0 diff。

### 5.2 变异自查（`build/cap_mutation_check.py`）

拿当前构建产出的好图，注入这次改动最可能引入的错误，确认比对逻辑会红：

```
mutation                        diff pixels    verdict
M6 identity (must PASS)                   0       PASS
M1 vertical flip                    1015444   DETECTED
M2 row shift by 1                    230614   DETECTED
M3 stride error (+4)                 967685   DETECTED
M4 BGR->RGB swap                    1024110   DETECTED
M5 corner 1px corrupt                     1   DETECTED

all mutations detected, identity accepted: YES
```

M5 特意只改右下角 1 个像素的 2 个字节，仍然被抓到（diff=1），说明边界处没有漏检。

另有一次**源码级**变异（早前轮次）：把 `biHeight` 临时改回 `+h` 而保留整块 `memcpy` —— 产物 raw buffer sha `866c626c718e87f7` 恰好等于正确版 BMP 的**像素** sha，即整幅垂直翻转，`【MUTATION】_DETECTED = True`；随后恢复并重建（`grep biHeight = -h` 确认 :279）。

### 5.3 gtest

```
$ ./build/nmake-x64-Release/tests/op_test.exe --gtest_filter="Capture*:*WindowState*"
[----------] 18 tests from WindowStateTest (4629 ms total)
[==========] 24 tests from 2 test suites ran. (9387 ms total)
[  PASSED  ] 24 tests.
```

**24 tests / 0 FAILED**。（TEMP 已指向 `workbench/tmp`；本机 dx 通道不可用属环境项，相关用例自带 SKIP 判据。）

### 5.4 构建确实吃到了改动

`.obj` 时间戳晚于源文件：`GdiCapture.cpp` 02:23:29 → `op_x64` 的 `.obj` 02:49:26、`libop` 的 `.obj` 02:50:12、DLL 02:50:49。不是"改了没重编"。

---

## 6. 我踩到/排掉的测量陷阱（留给后来人）

1. **跨时刻 BMP 比对无效**（见 5.1）：活动桌面上两张相隔分钟级的截图几乎每个像素都不同。判回归必须同瞬间 A/B。
2. **两个独立 ~20 ms 序列的"中位数相减"在这个负载下不可用**：同一脚本连跑两次，一次给 15.7/17.7，另一次给 34.4/30.8（并发 agent 在编译）。正确做法是**每轮交错 OLD/NEW 取配对差**，漂移两边同吃。
3. **差值法量不出写盘**：`Capture − GetScreenData` 在"有 setvbuf"和"没 setvbuf"两个 DLL 上给出几乎一样的数（1.26 / 3.13 ms），却和孤立探针的 8.9 ms 对不上。原因是差值里 capture 段的噪声（±3 ms）比写盘本身还大。写成"写盘 = 差值"，结论会是错的。**孤立的 8.9 → 1.6 ms（同负载、同文件、25 次中位数）才是写盘真值。**
4. **隔离探针与端到端会不一致**：孤立测写盘 8.9 ms 无缓冲、1.6 ms 有缓冲，端到端却一度测不出差别 —— 因为当时拿来对照的"无 setvbuf" DLL 其实**也含 setvbuf**（两个 DLL 的 `dumpbin` 里都有 `mov r9d,40000h`，即 256 KB 那个常量；真正的旧基线 DLL 没有）。教训：**A/B 的对照组要用 dumpbin/符号确认真的不含被改的东西**，否则是在拿 A 和 A 比。
5. **bench2 的 `--iter 20` 对这个用例只采 5 个样本**（`iters = max(4, iter//4)`），中位数抖动很大。要稳定结论用 `--iter 50`（12~13 个样本）并跑 3 次。
6. **并行构建会污染计时**：某个 agent 未持锁编译时，`capture` 从 16 ms 跳到 42 ms。计时前先确认没人编译（`ps -W | grep -E "cl.exe|link.exe"`）。

---

## 7. 没做到的 / 风险 / 后续建议

**没做到**
- **50% 线（12.6 ms）不可达**，技术依据见第 4 节：GDI 取屏存在 ~6.9 ms 与像素量无关的固定成本（1×1 BitBlt 就要 6.907 ms），且 DIBSection / CAPTUREBLT / desktop DC / DXGI 四条替代路全部实测换不掉。
- **我的改动只值 2.35 ms**，不是 12 ms。真正的大头是 `Image::write` 的写盘（11.5 ms），归 img，已由 lead 统一落地。
- 没有把截图结果做成"共享缓冲 + 只读视图"零拷贝给下游（找图/找色/OCR）。机制上 `_shmem` 已经是共享段，但下游 `ImageSearchService` 拿 `Image` 而不是 view，接口改动跨 `libop/image/**`（属于 img），**不在我的范围**，未做。

**风险**
1. **`biHeight = -h` 的隐含契约**：整块 `memcpy` 依赖 `Image` 的 stride == `w*4`。已在 `GdiCapture.cpp:318-326` 写死前提和"将来必须改回逐行"的告警。若有人给 `Image` 引入 rowPitch，这里是静默错位（不崩、不出错码，图会斜切）。**这是我这次改动最脆的一处**，建议 img 若真要加 rowPitch 必须先搜这个注释。
2. **窗口 DC 分支（dx2/PrintWindow）的裁剪行号方向反转**（`:392` `wh-1-i-y1-dy_` → `i+y1+dy_`）在**本机无法端到端验证**：dx 通道整体不可用，`capture_via_window_dc()` 的命中路径和 PrintWindow 回退路径都跑不到真实窗口内容。已用 `cap_win_probe.cpp`（独立线程 + 独立窗口，PrintWindow 同线程必死锁）做过窗口 A/B，但**在有真实 dx 内容的机器上应复验一次**。这是本次改动里唯一没有被逐像素证据覆盖的分支。
3. `setvbuf` 会把用户态缓冲从 4 KB 提到 256 KB，单进程并发大量截图会多一点常驻内存（每文件 256 KB，`fclose` 释放）。可接受，但值得知道。

**后续建议（按收益）**
1. **`capture` 进一步压到 ~16 ms 附近已接近 GDI 通道下限**。若业务允许，把 `capture_screen_bmp` 换成分块/降采样语义，或让上层复用上一帧（截图类 API 的公共前置成本，一次截图服务多个用例），比继续抠 GDI 更划算。
2. 若必须再快：评估**常驻 DXGI 会话**（进程生命周期内建一次，摊掉 123 ms），每帧 9.316 ms 相比 13.7 ms 可省 ~4.4 ms。前提是允许长期持有 duplication（会影响同机其他截屏工具），需产品决定。
3. 把 `GetScreenData` 的共享段直接以只读 view 暴露给 `find_pic`/`find_color`/`ocr`，省掉下游那次 `Image` 深拷贝 —— 跨 img 范围，建议 lead 拉 img 一起定接口。
