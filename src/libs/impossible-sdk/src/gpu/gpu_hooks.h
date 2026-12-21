/* Test-only loader fault and telemetry hooks for src/gpu/gpu_win.c.
   Compiled only when IM_GPU_TEST_HOOKS is defined (ImpossibleGpuTest); never linked into shipping targets. */
#pragma once
#include <impossible/gpu.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum im_test_gpu_fault {
    IM_GPU_FAULT_NONE = 0,
    IM_GPU_FAULT_LOAD_D3D11 = 1,
    IM_GPU_FAULT_EXPORT_D3D11 = 2,
    IM_GPU_FAULT_LOAD_DXGI = 3,
    IM_GPU_FAULT_EXPORT_DXGI = 4,
    IM_GPU_FAULT_FEATURE_LEVEL = 5,
    IM_GPU_FAULT_FACTORY = 6,
    IM_GPU_FAULT_ALLOC = 7
} im_test_gpu_fault;

typedef struct im_test_gpu_stats {
    uint32_t load_d3d11_calls;
    uint32_t lookup_d3d11_calls;
    uint32_t load_dxgi_calls;
    uint32_t lookup_dxgi_calls;
    uint32_t create_device_calls;
    uint32_t create_factory_calls;
    uint32_t device_acquired;
    uint32_t context_acquired;
    uint32_t factory_acquired;
    uint32_t device_released;
    uint32_t context_released;
    uint32_t factory_released;
} im_test_gpu_stats;

/* Arms one-shot fault injection at the specified loader/creation operation boundary. */
void im_test_gpu_set_open_fault(im_test_gpu_fault fault);

/* Resets the cached module/export pointers so subsequent calls re-enter LoadLibraryW/GetProcAddress. */
void im_test_gpu_reset_loader_cache(void);

/* Copies and optionally zeroes the accumulated loader and COM ownership counters. */
void im_test_gpu_get_stats(im_test_gpu_stats *out, bool reset);

/* Returns true when gpu holds a non-null D3D11 device, immediate context, and DXGI factory at feature level 11.0. */
bool im_test_gpu_has_live_objects(const im_gpu *gpu, uint32_t *out_feature_level);

#ifdef __cplusplus
}
#endif
