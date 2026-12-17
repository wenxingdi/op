# OP 项目整理计划（2026-12-17）

> 目标：在保留当前未提交改动的前提下，将 OP 日常开发线收敛到 master，建立可恢复的当前快照，清理已无独立价值的本地分支，并让主线文档准确反映现状。功能问题（x86、WGC/Hook、COM、算法提效等）留到后续任务。

## 当前基线

- 工作树：`D:\AutoPro\op-master\op`，当前 master，HEAD `878f2e0c5e2fe81770fc546a93be9330c3af07de`，只有一个登记 worktree。
- 现有 dirty 改动和未跟踪补充文档必须先分类、保留并纳入恢复材料，不允许用 checkout/reset/clean 覆盖。
- `D:\AutoPro\op-master\backup\2026-12-13_pre-consolidation\all-branches.bundle` 已验证完整，但只到旧 master `cb719615`；本轮必须生成覆盖当前 HEAD 和 dirty 内容的专用 bundle/patch，并在删除 refs 前验证。

## 整理步骤

1. **审阅 dirty 改动**：按功能代码、构建/脚本、文档、测试和新增报告分类；记录每组目的、是否已进入 master、潜在风险和建议提交边界。
2. **建立恢复点**：创建本轮日期标签（指向当前 HEAD），生成包含所有 refs 的当前 Git bundle；另保存 dirty diff、未跟踪文件和必要的状态清单。对 bundle 执行 `git bundle verify`，确认能恢复当前 master、perf/size 独有历史及 tags。
3. **整理本地分支**：保留 `master` 作为唯一日常开发分支；删除已被 master 完全包含的本地临时分支。`perf/2026-12-ocr-image` 与 `size/2026-12` 的独有提交先由当前 bundle/tag 保护，再删除本地 refs；远端 origin refs 是否保留按恢复价值处理，不能误删 upstream refs。
4. **更新主线文档**：修正 `docs/MASTER.md`、`docs/2026-12/x64整合与单DLL任务清单_20261213.md` 以及必要的 README/API 文档中的分支、C++ 标准、x64 验收、dirty 归档和后续路线事实；保留功能待办，不在本轮实现功能。
5. **按逻辑提交**：将已审阅改动拆成可回溯的 docs/scripts/tests 主题提交；新增报告只有在内容与主线事实核对后才纳入。每个提交遵守中文 `docs:`/`fix:`/`feat:` 前缀，并按仓库约定更新 `docs/CHANGELOG.md`。若某 dirty 改动无法安全归类，保留为明确记录，不强行改写。
6. **最终复核**：检查 worktree、分支、worktree 列表、tag/bundle 可验证性和文档事实一致性；确认没有误删用户改动。因本轮只做整理且测试/构建会与当前目标冲突，不运行构建或功能回归；只做必要的 Git/文件完整性检查。

## 验收标准

- master 是唯一保留的本地日常开发分支，且当前 dirty 改动已被主题提交或被恢复材料明确保存。
- 当前 HEAD、全部历史分支和未提交内容均有可验证的恢复路径；bundle verify 成功。
- 文档不再把“只有一个 worktree”写成“只有一个 Git branch”，也不再把过期的 x64/分支状态当作当前事实。
- 最终状态报告列出实际删除的 refs、保留的远端 refs、创建的恢复材料、提交边界和未解决的功能待办。