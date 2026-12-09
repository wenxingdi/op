#ifndef OP_ONNX_DML_DEVICE_H_
#define OP_ONNX_DML_DEVICE_H_

// DirectML 适配器参数的解析与文案（2026-12-09，功能增强规划 阶段一 #3）。
//
// 本文件**不引入 onnxruntime 头**，只做"字符串 → 设备选择"的纯逻辑，
// 这样它既能被 libop 内部的 DmlEp.cpp 用，也能被 op_test 直接编进去单测。
// ORT 相关的动态 provider 追加在 DmlEp.h（那份必须带 ORT 头，测试侧不碰）。
//
// 语义与 YOLO 的 --device=N 保持一致（见 include/libop.h SetYoloEngine 注释）：
//   --device=0..N   启用 DirectML 第 N 号适配器
//   --device=cpu    显式回 CPU（覆盖上一次加载粘住的 GPU 配置）
//   缺省            不追加任何 EP，走 ORT 默认 CPU

#include <string>

namespace op::onnx {

enum class DeviceKind {
    Absent, // 未给 --device=
    Cpu,    // --device=cpu / --device=-1
    Dml     // --device=N（N >= 0）
};

struct DeviceSelection {
    DeviceKind kind = DeviceKind::Absent;
    // 仅 kind == Dml 时有效。
    int adapter = -1;
};

// 解析单个 argv 项。非 "--device=" 前缀返回 false（表示"不是本参数"）。
// 前缀匹配但值非法时返回 true 且 out.kind 保持不变、*valid 置 false ——
// 调用方必须把"非法值"当失败而非静默 CPU，否则用户以为开了 GPU 其实没开。
bool ParseDeviceArg(const std::string &arg, DeviceSelection &out, bool *valid);

// 人类可读的设备描述，用于日志（"cpu" / "dml:0" / "absent"）。
std::string DescribeDevice(const DeviceSelection &sel);

// DirectML 追加失败的原因码 → 日志文案。集中在这里是为了让 OCR 与 YOLO
// 报同一套话，避免同一故障在两处日志里长得不一样、排查时以为是两个问题。
enum class DmlApplyStatus {
    Applied,        // 成功追加
    ApiUnavailable, // 当前 onnxruntime.dll 不是 DML 版（GetExecutionProviderApi("DML") 失败）
    SehCrash,       // 追加时访问违例（provider 初始化要执行外部 DLL）
    Rejected,       // ORT 明确拒绝（适配器不存在/驱动不匹配）
    Exception       // 其它异常
};

const char *DescribeDmlStatus(DmlApplyStatus status);

} // namespace op::onnx

#endif // OP_ONNX_DML_DEVICE_H_
