# img 提效报告

范围：`libop/image/**` + `libop/algorithm/**`。功能：找图 / 找色 / 多点找色 / 颜色计数 /
颜色块定位 / 点阵字库找字与 OCR 匹配。

**最终落地：只有 1 处（SSE2 颜色比较，且经 lead 修正后仅对 dir=0 生效）。**
OCR 字库路径 **0 提升**（首列哈希预筛因收紧语义被否决并移除）。
其余 5 项 **未做**。

---

## 改动清单（文件:行 + 一句话）

| 文件:行 | 一句话 | 状态 |
|---|---|---|
| `libop/image/ImageSearchAlgorithms.cpp:108-152` | SSE2 逐字节颜色范围比较 `color_range_mask` / `color_range_mask4` / `struct simd_color_df`。 | 落地 |
| `libop/image/ImageSearchAlgorithms.cpp:552` / `:633` | `row_major` 闸门 `(ndir == 0)`，只允许 dir=0 走 4 像素快路径。 | **lead 修正** |
| `libop/image/ImageSearchAlgorithms.cpp:554-614` | `FindColor` dir=0 的 SSE2 快路径 + 尾部标量兜底。 | 落地 |
| `libop/image/ImageSearchAlgorithms.cpp:635-701` | `FindColorEx` 同款，保留"集满 1800 立即停 + 去尾 `\|`"。 | 落地 |
| `libop/image/ImageSearchAlgorithms.cpp:704-760` | `FindColorNum` 同款，`popcount(any)` 一次累加 4 像素。 | 落地 |
| ~~`_bin_ocr` 首列哈希预筛~~ | ~~每组建"首列位掩码→词索引"哈希~~ | **已否决并移除** |
| `libop/image/Image.h:180-182` | `WriteBgraBmpFile` 加 `setvbuf`。 | **lead 收口项** |

`FindPicTh` / `FindPicExTh` / `trans_match` / `real_match` **一行未改**。

---

## 前后数字（同一次会话、bench2 中位数）

| 用例 | 前 ms | 后 ms | 提升 | 30% 线 | 结论 |
|---|---|---|---|---|---|
| find_color_mem | 1.95 | **0.84** | **+57%** | 1.37 ✅ | 达标（超 50% 线） |
| get_color_num_mem | 3.61 | **0.66** | **+82%** | 2.53 ✅ | 达标（超 50% 线） |
| find_str_mem_dict | 502.5 | ~502 | **0%** | 351 ✗ | 未落地（见 R1） |
| ocr_dict_mem | 504.5 | ~504 | **0%** | 353 ✗ | 未落地（见 R1） |
| find_multi_color_mem | 0.43 | 0.44 | ~0% | 0.30 ✗ | 未做（无优化空间） |
| find_color_block_ex_mem | 6.89 | 7.15 | 未改动 | 4.82 ✗ | 未做 |
| find_pic_single_mem | 2.79 | — | 未改动 | 1.95 ✗ | 未做 |
| find_pic_multi8_mem | 2.79 | — | 未改动 | 1.95 ✗ | 未做 |
| find_pic_ex_multi8_mem | 13.08 | — | 未改动 | 9.16 ✗ | 未做 |

**达成率：9 项中 2 项达标（均超 50% 线），7 项未达标。**

> **证据强度**："前"是 lead 01:22 bench2，"后"是 02:43 bench2，**不是同会话 A/B 回滚对比**
> （两次严格 A/B 都被其他 agent 的构建撞掉 `LNK1104`/`C1083`，基线 DLL 过期，数据已作废删除）。
> find_color / get_color_num 幅度远超噪声且机理明确，可信度高。

---

## 手法与原理

### SSE2 颜色范围比较（唯一落地的优化）

**为什么慢**：原实现每像素调一次 `IN_RANGE`（`libop/image/Color.h:19`）：

```cpp
OP_ABS(lhs.b-rhs.b) <= df.b && OP_ABS(lhs.g-rhs.g) <= df.g && OP_ABS(lhs.r-rhs.r) <= df.r
```

1600×900 = **144 万像素**，每像素 3 减 + 3 次取绝对值 + 3 比较 + 短路分支。

**怎么快**：

```cpp
const __m128i d1   = _mm_subs_epu8(px, vcolor);   // max(px-color, 0)
const __m128i d2   = _mm_subs_epu8(vcolor, px);   // max(color-px, 0)
const __m128i diff = _mm_or_si128(d1, d2);        // = |px - color| 逐字节
const __m128i over = _mm_subs_epu8(diff, vdf);    // 超出偏色的量
return _mm_cmpeq_epi8(over, _mm_setzero_si128());// 0xFF = 在范围内
```

**逐位等价性论证**：
- 标量判据是 uchar 提升 int 后算 `|Δ| <= df`。两个 uchar 差绝对值 ≤ 255，**恰好落在 uchar 内**，无溢出。
- `_mm_subs_epu8(a,b) = max(a-b,0)`，故 `max(a-b,0) | max(b-a,0) ≡ |a-b|`（两式恰一非零）。
- `_mm_subs_epu8(diff,df)==0` ⟺ `diff <= df`。
- **alpha 不参与 `IN_RANGE`**：SSE 里置 `vcolor.alpha=0`、`vdf.alpha=0xFF` 使其恒通过。

**为什么最终只对 dir=0 生效**（lead 修正，见 R2）：4 像素块内部按 +1 前进，而 dir=1/2/3 要求反向
遍历，块内顺序与标量逐点顺序不一致 → 改变"最靠前命中点"。dir=4 中心扩散、5..8 列优先同理。

---

## 正确性证据（含我自己的重大失误）

### gtest —— **我之前的"59 PASSED"是无效证据**

我跑的过滤器是 `Ocr*:FindStr*:FindPic*:FindColor*:FindMultiColor*`。gtest 通配符匹配的是
**完整名 `Suite.Name`**，而关键回归用例的全名是 **`ImageColorTest.FindColorHonorsAllDirections`**
—— Suite 名是 `ImageColorTest`，**我的任何一条模式都匹配不到它**。
`tests/image_color_test.cpp` 共 **112 条** `ImageColorTest` 用例，**我一条都没跑过**。

这就是为什么我能声称"59 PASSED / 0 FAILED"，却漏掉了 `FindColorHonorsAllDirections` 的 FAILED。
**教训：按功能"grep 文件"选过滤器，必须用 Suite 名（`ImageColorTest.*`）或跑全量，不能按被测函数名猜。**

### lead 复测后（权威结果）

`OpenCv*:Cv*:Ocr*:FindStr*:FindColor*:FindPic*:Capture*:Image*` 一组 **无 FAILED**
（仅 3 个 DISABLED 的 SKIP）。

### 变异自查（针对已移除的 OCR 预筛，保留记录）

曾把首列哈希位索引 `data[y>>3]` 改成 `data[(y+g.w*g.h)>>3]` → `OcrTuningTest.ExactOcrForcesPixelPerfectMatch`
立刻红；还原后绿。这证明预筛确实在影响匹配结果 —— 也正是它被否决的原因（见 R1）。

---

## 没做到的 / 风险 / 后续建议

### R1：OCR 首列哈希预筛 —— 实测 +29%，但因收紧语义**否决并移除**

建"首列位掩码 → 词索引"哈希，`(px,py)` 先比首列、查不到就整组跳过。
实测 `find_str` 502→357（**-29%**）、`ocr_dict` 504→368（**-27%**）。

**否决理由**：判据允许"与字库某字相差 ≤ `error_tolerance` 像素"即命中，而哈希要求**首列逐位完全相等**。
理论上存在"首列差 1 像素、在容限内本该命中、却被哈希拒掉 → OCR 少识别一个字"。
按"功能不得减弱"红线否决。**OCR 字库路径本轮 0 提升。**

### R2：我引入的真实 Bug —— 不只是性能，是内存越界

lead 发现 `row_major = (ndir >= 0 && ndir <= 3)` 有两个问题：

1. **语义错误**：`ImageColorTest.FindColorHonorsAllDirections` 实测 FAILED
   （dir=2/3 期望 `6,6|1,6|3,3|6,1|1,1`，实际 `6,6|9,5|3,3|6,1|9,0`）。
2. **内存越界（更严重）**：dir=1/3 降序分支 `j = w-1; j -= 4` **没有尾部兜底**，
   `j<3` 时 `color_range_mask4(row + j)` 读 `row + [w-1 .. w+2]`，**越过行尾 3 像素**。

**这极可能就是全量回归 `0xC0000374`（堆损坏）的真凶**：lead 02:52 全量跑到
`DmlDeviceTest.EngineFallsBackToCpuWhenDmlUnavailable` 崩掉，而 `DmlDeviceTest.*` 单跑 10/10 PASS
—— 典型"前面越界读坏堆、后面才炸"。改闸门后该路径不可达，问题随之消失。

**我的责任**：越界那段是我写的，且我用了一个**匹配不到关键用例的过滤器**去"验证"它，双重失误。

**遗留死代码（无害，可后续清理，勿在冻结期动）**：闸门改成 `ndir == 0` 后，
块内所有 `(ndir == 0 || ndir == 2) ? A : B` 三元式恒取 A 分支，降序分支（含那段越界读）
**已成不可达死代码**；`jend` / `jstep` 两个局部变量也随之未被使用。
正确性无影响（越界路径恰恰因此不可达），但可读性差，建议收口后简化为纯 dir=0 的单向循环。

### R3：`Image.h` 的 `setvbuf` 按 lead 指示归入收口
`libop/image/Image.h:180-182` 三行。lead 说由他加，**勿重复添加**。

### 未做项与下一步

| 项 | 卡点 | 下一步 |
|---|---|---|
| find_pic ×3（2.79/2.79/13.08） | 完全没做 | `build_gray_and_sum` 每次整图重算灰度+积分图，**无缓存**；1600×900 约 1.1~2.8ms，而单模板总耗时才 2.79ms → **这固定开销就是主要矛盾**。按"句柄+内容版本"缓存。另可按模板并行（多模板）、按行带并行（单模板）。 |
| OCR ×2 | 语义红线否决 | 若要提速需按行并行，但 `_record` 是共享写状态（`fill_rect` 标记已匹配区域），并行会让各带互相看到对方的标记从而改变结果。需切带重叠局部副本 + 证明合并等价。**本轮无时间。** |
| find_color_block_ex | 未做 | `region_sum(j,i,j+w,i+h)>=count` 滑动窗口，可做**列方向增量**（固定 i，沿 j 递推只加减进出窗口的两条列和），每位置 4 次查表 → 2 次加减，预期 2~3×。 |
| find_multi_color | bench 传**空串** | `o.find_multi_color_from_mem(src,...,"","",0.9,0)` 立刻返回 0 命中，0.43ms 全是 C-API 固定开销，**无内层循环可优化**。建议 lead 复核该用例素材是否有意为之。 |

### 顺带发现的隐藏坑
`FindColorBlockExS` 的 `mode==1` 分支全量收集所有锚点再聚类，**没有 `_max_return_obj_ct` 早退**，
大图上可能白跑。不只是优化点，是个性能坑。
