#include "DmlDevice.h"

#include <cstdlib>
#include <cstring>

namespace op::onnx {

namespace {

constexpr const char *kPrefix = "--device=";
constexpr size_t kPrefixLen = 9; // strlen("--device=")

// 大小写不敏感比较：用户写 --device=CPU / --device=Dml 很常见，
// 大漠/易语言脚本里大小写更随意，这里放宽比让用户猜强。
bool iequals(const char *a, const char *b) {
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? char(*a - 'A' + 'a') : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? char(*b - 'A' + 'a') : *b;
        if (ca != cb)
            return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

} // namespace

bool ParseDeviceArg(const std::string &arg, DeviceSelection &out, bool *valid) {
    if (valid)
        *valid = true;
    if (arg.rfind(kPrefix, 0) != 0)
        return false;

    const std::string value = arg.substr(kPrefixLen);
    if (value.empty() || iequals(value.c_str(), "cpu") || value == "-1") {
        // 空值按 cpu 处理：--device= 的意图显然是"显式声明走 CPU"，
        // 报错反而让脚本要写两套。
        out.kind = DeviceKind::Cpu;
        out.adapter = -1;
        return true;
    }

    // 严格要求全数字：atoi("3abc") = 3 会静默接受脏值。
    for (char c : value) {
        if (c < '0' || c > '9') {
            if (valid)
                *valid = false;
            return true;
        }
    }
    const long n = strtol(value.c_str(), nullptr, 10);
    if (n < 0 || n > 64) { // 适配器序号上限：DirectML 实际远小于此
        if (valid)
            *valid = false;
        return true;
    }
    out.kind = DeviceKind::Dml;
    out.adapter = int(n);
    return true;
}

std::string DescribeDevice(const DeviceSelection &sel) {
    switch (sel.kind) {
    case DeviceKind::Cpu:
        return "cpu";
    case DeviceKind::Dml:
        return "dml:" + std::to_string(sel.adapter);
    case DeviceKind::Absent:
    default:
        return "absent";
    }
}

const char *DescribeDmlStatus(DmlApplyStatus status) {
    switch (status) {
    case DmlApplyStatus::Applied:
        return "applied";
    case DmlApplyStatus::ApiUnavailable:
        return "DirectML EP API unavailable (deploy the DirectML build of onnxruntime.dll)";
    case DmlApplyStatus::SehCrash:
        return "DirectML append raised a structured exception";
    case DmlApplyStatus::Rejected:
        return "DirectML provider rejected (adapter missing or driver mismatch)";
    case DmlApplyStatus::Exception:
    default:
        return "DirectML provider unavailable (exception)";
    }
}

} // namespace op::onnx
