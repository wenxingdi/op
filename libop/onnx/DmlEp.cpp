#include "DmlEp.h"

namespace op::onnx {

namespace {

// OrtApi 里 GetExecutionProviderApi("DML") 返回的 v1 结构体只用到这一个成员。
// 不链 DML 导入库：DML 版与 CPU 版 onnxruntime.dll 的导出面不同，
// 链导入库会让 CPU 版部署直接加载失败。
struct DmlApiV1 {
    OrtStatus *(ORT_API_CALL *SessionOptionsAppendExecutionProvider_DML)(OrtSessionOptions *, int);
};

using DmlAppendFn = OrtStatus *(ORT_API_CALL *)(OrtSessionOptions *, int);

// provider 初始化会执行外部 DLL（DirectML.dll），本机实测在 DML 版 ORT 上
// append 仍可能抛访问违例；不在这层截住就会穿透到 C API 边界。
OrtStatus *call_dml_append_seh(DmlAppendFn fn, OrtSessionOptions *options, int device, DWORD *seh_code) {
    *seh_code = 0;
    __try {
        return fn(options, device);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *seh_code = GetExceptionCode();
        return nullptr;
    }
}

void set_detail(std::string *detail, const std::string &text) {
    if (detail)
        *detail = text;
}

} // namespace

DmlApplyStatus TryAppendDml(Ort::SessionOptions &options, int adapter, std::string *detail) {
    if (detail)
        detail->clear();

    try {
        const void *raw_api = nullptr;
        OrtStatus *st = Ort::GetApi().GetExecutionProviderApi("DML", ORT_API_VERSION, &raw_api);
        if (st) {
            const char *msg = Ort::GetApi().GetErrorMessage(st);
            set_detail(detail, msg ? msg : "unknown");
            Ort::GetApi().ReleaseStatus(st);
            return DmlApplyStatus::ApiUnavailable;
        }
        if (!raw_api) {
            set_detail(detail, "GetExecutionProviderApi returned null");
            return DmlApplyStatus::ApiUnavailable;
        }

        const auto *dml = static_cast<const DmlApiV1 *>(raw_api);
        DWORD seh = 0;
        // 注意：不能假设"加载了 DML 运行库 = 一定能用 GPU"——适配器/驱动/会话
        // 环境都可能让它失败，所以这里一律返回状态码交给调用方回退 CPU。
        st = call_dml_append_seh(dml->SessionOptionsAppendExecutionProvider_DML, options, adapter, &seh);
        if (seh != 0) {
            char buf[64] = {0};
            snprintf(buf, sizeof(buf), "SEH 0x%08lX", static_cast<unsigned long>(seh));
            set_detail(detail, buf);
            return DmlApplyStatus::SehCrash;
        }
        if (!st)
            return DmlApplyStatus::Applied;

        const char *msg = Ort::GetApi().GetErrorMessage(st);
        set_detail(detail, msg ? msg : "unknown");
        Ort::GetApi().ReleaseStatus(st);
        return DmlApplyStatus::Rejected;
    } catch (const std::exception &e) {
        set_detail(detail, e.what());
        return DmlApplyStatus::Exception;
    } catch (...) {
        set_detail(detail, "unknown exception");
        return DmlApplyStatus::Exception;
    }
}

} // namespace op::onnx
