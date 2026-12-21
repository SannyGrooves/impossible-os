/* Portable half of the gpu part: status names and CPU-fallback classification. */
#include <impossible/gpu.h>

const char *im_gpu_status_name(im_gpu_status status) {
    switch (status) {
    case IM_GPU_OK:
        return "ok";
    case IM_GPU_NO_DLL:
        return "no_dll";
    case IM_GPU_NO_EXPORT:
        return "no_export";
    case IM_GPU_NO_FEATURE_LEVEL:
        return "no_feature_level";
    case IM_GPU_NO_MEMORY:
        return "no_memory";
    case IM_GPU_INVALID:
        return "invalid";
    default:
        return "unknown";
    }
}

bool im_gpu_status_is_no_gpu(im_gpu_status status) {
    return status == IM_GPU_NO_DLL
        || status == IM_GPU_NO_EXPORT
        || status == IM_GPU_NO_FEATURE_LEVEL;
}
