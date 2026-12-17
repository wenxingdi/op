# x64 C API 与 OPTool 本机冒烟补充记录

> 日期：2026-12-14。补充 `x64_AVX2与静态单DLL当前验收_20261214.md`，记录后续改过测试门控后的全量回归，以及单 DLL 的本机 Python 和 OPTool 消费端验证。

## 本机 64 位 Python 与静态 DLL

- Python：`D:/Program Files/Python312/python.exe`，Python 3.12.10，64-bit AMD64。
- 目标 DLL：`build/nmake-x64-static-Release/libop/op_c_api_x64.dll`，61,846,016 bytes，SHA-256 `5e90768327b001cf6916d39f2bcaf79ce8b8c1a57009081917592f94baa36b54`。
- `scripts/probes/verify_x64_onedll.py` 对照整合前 474 个导出的基线通过：现 DLL 552 个裸名导出，缺失 0；普通与延迟导入没有第三方 sidecar；OCRMODEL 资源无损解码与原 FP32 字节一致；仅含 DLL 的临时目录中加载、`OpCreate` 和 `OpDestroy` 通过。JSON：`workbench/onedll_verify_native_python.json`。
- `scripts/probes/verify_x64_onedll_ocr.py` 用 ctypes 在只含 DLL 的隔离目录执行，42 PASS / 0 FAIL。真实样本 `青螺山割喉者` 六字逐字正确、字符框有效；第二样本识别为 `魔化雪怪`；纯白空白图返回空；图像句柄、内存图、找色、找图、裁剪、释放 API 均通过。DLL 旁没有出现 sidecar。JSON：`workbench/onedll_verify_iso_ocr_native_python.json`。

## OPTool 同步与消费端冒烟

- 静态 DLL 已同步。构建源、`OPTool/Common/Dll`、`OPTestTool/.../Dll`、`WordDictTool/.../Dll`、`_smoke_extra/out/Dll` 五份 SHA-256 全部一致：`5e90768327b001cf6916d39f2bcaf79ce8b8c1a57009081917592f94baa36b54`。
- 在 `D:/AutoPro/OPTool/_smoke_extra/out` 运行 `SmokeExtra.exe`，19 项 C# `OpSoft` P/Invoke 检查全通过（输出 `ALL PASS`），覆盖字典、汇编/反汇编、UIA、YOLO 元数据、输入同步及指针接口。

## 最新全量回归和优化清单判定

- 后续全量回归：执行 979 项（986 注册，含 7 disabled），946 PASS、31 SKIP、2 FAIL。`CaptureModeTest.DownCpuAddsDelayAfterEachCapture` 属提效/延迟门槛失败，按用户决定暂时接受；`AudioTest.RealSessionReadWriteRoundTrip` 全量中未观察到播放态，但单项复跑 1/1 PASS，尚不足以确认功能缺陷。
- 前次全量中 WGC 普通窗口颜色和 Hook 按需绑定的两个失败经测试前置条件修订后，WGC 覆盖 PASS；Hook 在宿主 DirectInput8Create 返回 `0x80004005` 时按能力门控 SKIP，生产绑定失败语义仍保持严格。
- 本轮没有新增已证实功能缺陷，因此不新增优化清单条目。既有清单中的 OCR 偶发空结果、OCR evict/推理竞态、BMP 行跨距溢出仍保留为待复核遗留项；性能失败按上述用户决定处理。

CONTENT: 本机 Python ctypes 对静态单 DLL 的隔离实测、OPTool 五处副本哈希及 19 项 P/Invoke 冒烟结果；记录全量回归后续结果和缺陷清单判定。
