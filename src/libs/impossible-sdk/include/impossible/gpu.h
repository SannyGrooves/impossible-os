/* Impossible SDK: Direct3D 11 and DXGI run-time loader and GPU status. Tier 6. */
#pragma once
#include <impossible/base.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* An open GPU session holding the Direct3D 11 device, context and DXGI factory. */
typedef struct im_gpu im_gpu;

/* The result of opening or checking the GPU part. */
typedef enum im_gpu_status {
    IM_GPU_OK = 0,               /* The GPU device and DXGI factory are ready at feature level 11.0. */
    IM_GPU_NO_DLL = 1,           /* d3d11.dll or dxgi.dll could not be loaded at run time. */
    IM_GPU_NO_EXPORT = 2,        /* A required export (D3D11CreateDevice or CreateDXGIFactory1) is missing. */
    IM_GPU_NO_FEATURE_LEVEL = 3, /* No adapter offers D3D_FEATURE_LEVEL_11_0 or device creation failed. */
    IM_GPU_NO_MEMORY = 4,        /* The SDK could not allocate the im_gpu state. */
    IM_GPU_INVALID = 5           /* A null output pointer or invalid argument was passed. */
} im_gpu_status;

/* Loads d3d11.dll and dxgi.dll at run time and opens a Direct3D 11.0 device and DXGI factory.
   On any failure, sets *out to NULL (when out is non-NULL) and returns a status without aborting;
   when im_gpu_status_is_no_gpu(status) is true, the program falls back to its CPU path. */
im_gpu_status im_gpu_open(im_gpu **out);

/* Releases the Direct3D 11 device, context and DXGI factory held by gpu and frees it.
   im_gpu_close(NULL) does nothing. */
void im_gpu_close(im_gpu *gpu);

/* Returns a stable ASCII name for a GPU status value, or "unknown" when out of range. */
const char *im_gpu_status_name(im_gpu_status status);

/* True when status means no usable GPU is available and the program should take its CPU path
   (IM_GPU_NO_DLL, IM_GPU_NO_EXPORT or IM_GPU_NO_FEATURE_LEVEL). False for IM_GPU_OK,
   IM_GPU_NO_MEMORY, IM_GPU_INVALID and any out-of-range value. */
bool im_gpu_status_is_no_gpu(im_gpu_status status);

#ifdef __cplusplus
}
#endif
