# Master 维护入口

日常开发目录为 `op/`，分支为 `master`。项目使用 Windows C++20，向外提供 COM、C ABI、C++ 和 Python 接口。

当前执行范围和验收顺序见 [x64 整合与单 DLL 任务清单](2026-12/x64整合与单DLL任务清单_20261213.md)。先完成 x64 成品与验证，再处理 x86。

**x64 成品状态（2026-12-14 当前）**：静态 C API 单 DLL `op_c_api_x64.dll` 已重建并完成 AVX2 专项、PE/资源、隔离 OCR、Python 包路径和发布副本哈希核验；当前全量回归为 986 注册 / 947 PASS / 30 SKIP / 2 FAIL / 7 DISABLED，失败为 WGC 颜色与 Hook 绑定，不能统称为通过。COM 因本机 `op.opsoft` 未注册未验证，旧工作树因缺失 `tests/system_input_recorder_test.cpp` 的 dirty 归档暂不删除。详见 [x64 AVX2 与静态单 DLL 当前验收](2026-12/x64_AVX2与静态单DLL当前验收_20261214.md)。

## 模块关系

```mermaid
flowchart TD
    C[调用方] --> COM[libop/com COM 入口]
    C --> ABI[libop/c_api C ABI]
    C --> PY[bindings/python ctypes]
    C --> SWIG[python/pyop SWIG]
    PY --> ABI
    SWIG --> CPP[公开 C++ 类 op::Op]
    CPP --> OP
    COM --> OP[libop/op 功能编排]
    ABI --> OP
    OP --> SESSION[binding 与 runtime 实例状态]
    OP --> CAP[capture GDI DXGI WGC Hook VMware VNC]
    OP --> INPUT[input 键鼠 录制 回放 同步]
    OP --> IMG[image 找图 找色 字库 OCR]
    OP --> CV[opencv 图像处理与句柄池]
    OP --> AI[ocr 与 yolo ONNX 推理]
    OP --> SYS[window memory network 文件与系统服务]
```

`libop` 是内部静态库，`op_x64.dll` 包含 COM 与 C++ 接口，`op_c_api_x64.dll` 提供 C ABI。Python ctypes 包加载 C ABI DLL，SWIG 包绑定 C++ 类。两个 DLL 各自嵌入 OCR 模型。`tools/` 提供辅助程序，`tests/` 为 GoogleTest 回归集，`benchmarks/` 用于同素材性能比较。

## 分支整合来源

| 历史目录 | 来源 | 整合内容 |
|---|---|---|
| op | master | 真人输入录制、轨迹补点、精确 OCR 位匹配、模型压缩 |
| op-perf | perf/2026-12-ocr-image | 模糊 OCR 位打包、SSE2 找图、灰度与积分图融合、图像借用、GDI 复用 |
| op-min | size/2026-12 | 函数与数据分段、链接期优化、重复代码折叠 |
| onedll | merge/opt2-into-master-20261212 | 批 A 至 F 的 81 个 C API、句柄池、第二与第三轮优化、字符集转换收口 |

合并提交 `68ca93a` 同时包含原 master 与 opt2 的历史。性能分支的改动经对应提交移植到单 DLL 分支。体积分支的 FP16 与 INT8 实验保留在历史记录中，发布构建使用 FP32 模型和无损压缩。当前 master 默认构建仍用动态 ORT；**静态单 DLL 成品已在独立目录 `build/nmake-x64-static-Release` 产出并验收**（`scripts/build/_build_onedll.py`），不影响动态流程。

## 构建与验证

从 `op/` 目录运行，`python` 必须指向可执行的 Python 3 安装。

```powershell
python scripts/build/_wb_build.py
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/run_tests.ps1 -Filter '*' -TimeoutSec 2400
python scripts/check_cmake_sources.py --strict
python scripts/check_swig_sync.py
python scripts/probes/py_cv_handle_smoke.py
```

构建默认包含 COM DLL、C ABI DLL 和测试程序，并返回真实的编译退出码。测试入口创建工作区临时目录，将最新 DLL 同步到测试程序目录，输出 `build/nmake-x64-Release/optest_results.xml` 以及 stdout、stderr 日志。构建与测试应串行运行。

模型资源默认采用 XPRESS-HUFF。解码后必须与原 FP32 文件逐字节相同，校验命令如下。

```powershell
python scripts/build/make_packed_models.py --check
```

## 文档位置

| 位置 | 内容 |
|---|---|
| docs/INDEX.md | 专题文档与历史报告索引 |
| docs/CHANGELOG.md | 变更记录 |
| docs/api_reference.html 与 api_llm.md | 由公开 C++ 头文件生成的 API 资料 |
| include/op_c_api.h 与 include/libop.h | 当前可调用接口与签名 |
| docs/2026-12/ | 性能、体积、功能增补与合并报告 |
| docs/test-records/ | 历史测试资料 |
| workbench/ | 本地日志、截图、临时素材 |
| ../backup/2026-12-13_pre-consolidation/ | 整合前全部分支 bundle、未提交文件快照、DLL 与哈希清单 |

历史文档中的接口数量、绝对目录和运行数据属于记录日期对应版本。当前测试与性能结论以本次整合报告及其原始结果为准。
