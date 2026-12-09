#ifndef OP_ONNX_DML_EP_H_
#define OP_ONNX_DML_EP_H_

// 向 Ort::SessionOptions 追加 DirectML 执行提供者（2026-12-09，阶段一 #3）。
//
// 本文件**带 onnxruntime 头**，只允许 libop 内部的 ONNX 引擎翻译单元使用；
// 参数解析（可单测的那部分）在 DmlDevice.h，无 ORT 依赖。
//
// 为什么做成共用件而不是各引擎各写一份：YOLO 原本自己实现了一遍（动态
// GetExecutionProviderApi("DML") + SEH 护栏），OCR 要加同样的能力时再抄一份，
// 两条路径的失败判据、日志文案、SEH 处理必然漂移 —— 而这条链路的失败全都是
// "静默回退 CPU"，漂移了根本没人会发现。

#define NOMINMAX
#include <onnxruntime_cxx_api.h>
#include <windows.h>

#include <string>

#include "DmlDevice.h"

namespace op::onnx {

// 出错时的诊断文案（成功时留空）。调用方负责按自己的前缀打日志。
// detail 允许为 nullptr。
DmlApplyStatus TryAppendDml(Ort::SessionOptions &options, int adapter, std::string *detail);

} // namespace op::onnx

#endif // OP_ONNX_DML_EP_H_
