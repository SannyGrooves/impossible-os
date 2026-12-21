/* Windows half of the gpu part: run-time loading of d3d11.dll and dxgi.dll (D09 T03 §5).
   Compiled with -include im_private.h so LoadLibraryW, GetProcAddress, GetModuleHandleW and
   GetModuleFileNameW remap to private import names in libim_win.a; never includes Windows or
   Direct3D SDK headers and never calls FreeLibrary. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <impossible/base.h>
#include <impossible/gpu.h>
#include <impossible/thread.h>
#include "im_d3d.h"

#ifdef IM_GPU_TEST_HOOKS
#include "gpu_hooks.h"
#endif

typedef intptr_t (IM_D3D_CALL *im_win_farproc)(void);

__declspec(dllimport) IM_D3D_HMODULE IM_D3D_CALL GetModuleHandleW(const wchar_t *name);
__declspec(dllimport) uint32_t IM_D3D_CALL GetModuleFileNameW(IM_D3D_HMODULE module, wchar_t *buf, uint32_t size);
__declspec(dllimport) IM_D3D_HMODULE IM_D3D_CALL LoadLibraryW(const wchar_t *name);
__declspec(dllimport) im_win_farproc IM_D3D_CALL GetProcAddress(IM_D3D_HMODULE module, const char *name);

struct im_gpu {
    IM_ID3D11Device *device;
    IM_ID3D11DeviceContext *context;
    IM_IDXGIFactory2 *factory;
    uint32_t feature_level;
};

static im_mutex g_gpu_loader_lock = IM_MUTEX_INIT;
static bool g_d3d11_loaded = false;
static bool g_dxgi_loaded = false;
static PFN_im_D3D11CreateDevice g_d3d11_create_device = NULL;
static PFN_im_CreateDXGIFactory1 g_dxgi_create_factory1 = NULL;

/* Loads "<System32>\\<dll_name>" from the already-loaded kernel32.dll directory so LoadLibraryW
   never searches the executable directory or current directory. Self-contained with no helper calls
   so tests/test_seed.py verifies its entire body verbatim alongside literal-basename call sites. */
static IM_D3D_HMODULE im_gpu_load_system_dll(const wchar_t *dll_name) {
    wchar_t path[512];
    if (!dll_name) return NULL;
    IM_D3D_HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (!k32) return NULL;
    uint32_t len = GetModuleFileNameW(k32, path, 512u);
    if (len == 0u || len >= 512u) return NULL;
    size_t slash = (size_t)-1;
    for (size_t i = 0u; i < (size_t)len; i++) {
        if (path[i] == L'\\' || path[i] == L'/') slash = i;
    }
    if (slash == (size_t)-1) return NULL;
    size_t pos = slash + 1u;
    size_t n = 0u;
    while (dll_name[n] != L'\0') n++;
    if (pos + n + 1u > 512u) return NULL;
    for (size_t i = 0u; i <= n; i++) path[pos + i] = dll_name[i];
    return LoadLibraryW(path);
}

#ifdef IM_GPU_TEST_HOOKS
static im_test_gpu_fault g_gpu_fault = IM_GPU_FAULT_NONE;
static im_test_gpu_stats g_gpu_stats = {0};

void im_test_gpu_set_open_fault(im_test_gpu_fault fault) {
    im_mutex_lock(&g_gpu_loader_lock);
    g_gpu_fault = fault;
    im_mutex_unlock(&g_gpu_loader_lock);
}

void im_test_gpu_reset_loader_cache(void) {
    im_mutex_lock(&g_gpu_loader_lock);
    g_d3d11_loaded = false;
    g_dxgi_loaded = false;
    g_d3d11_create_device = NULL;
    g_dxgi_create_factory1 = NULL;
    im_mutex_unlock(&g_gpu_loader_lock);
}

void im_test_gpu_get_stats(im_test_gpu_stats *out, bool reset) {
    im_mutex_lock(&g_gpu_loader_lock);
    if (out) *out = g_gpu_stats;
    if (reset) memset(&g_gpu_stats, 0, sizeof(g_gpu_stats));
    im_mutex_unlock(&g_gpu_loader_lock);
}

bool im_test_gpu_has_live_objects(const im_gpu *gpu, uint32_t *out_feature_level) {
    if (!gpu) return false;
    if (out_feature_level) *out_feature_level = gpu->feature_level;
    return gpu->device != NULL
        && gpu->context != NULL
        && gpu->factory != NULL
        && gpu->feature_level == IM_D3D_FEATURE_LEVEL_11_0;
}

static bool im_gpu_take_fault(im_test_gpu_fault expected) {
    im_mutex_lock(&g_gpu_loader_lock);
    bool matched = (g_gpu_fault == expected);
    if (matched) g_gpu_fault = IM_GPU_FAULT_NONE;
    im_mutex_unlock(&g_gpu_loader_lock);
    return matched;
}

/* COM vtable spies observe Release() at the real COM vtable dispatch boundary so omitting
   any IM_*_Release call in production fails the balance check. */
typedef struct im_gpu_dev_spy {
    const IM_ID3D11DeviceVtbl *lpVtbl;
    IM_ID3D11Device *real;
} im_gpu_dev_spy;

typedef struct im_gpu_ctx_spy {
    const IM_ID3D11DeviceContextVtbl *lpVtbl;
    IM_ID3D11DeviceContext *real;
} im_gpu_ctx_spy;

typedef struct im_gpu_fac_spy {
    const IM_IDXGIFactory2Vtbl *lpVtbl;
    IM_IDXGIFactory2 *real;
} im_gpu_fac_spy;

static uint32_t IM_D3D_CALL im_spy_dev_release(IM_ID3D11Device *self) {
    im_gpu_dev_spy *spy = (im_gpu_dev_spy *)(void *)self;
    uint32_t rc = IM_ID3D11Device_Release(spy->real);
    im_mutex_lock(&g_gpu_loader_lock);
    g_gpu_stats.device_released++;
    im_mutex_unlock(&g_gpu_loader_lock);
    im_free(spy);
    return rc;
}

static uint32_t IM_D3D_CALL im_spy_ctx_release(IM_ID3D11DeviceContext *self) {
    im_gpu_ctx_spy *spy = (im_gpu_ctx_spy *)(void *)self;
    uint32_t rc = IM_ID3D11DeviceContext_Release(spy->real);
    im_mutex_lock(&g_gpu_loader_lock);
    g_gpu_stats.context_released++;
    im_mutex_unlock(&g_gpu_loader_lock);
    im_free(spy);
    return rc;
}

static uint32_t IM_D3D_CALL im_spy_fac_release(IM_IDXGIFactory2 *self) {
    im_gpu_fac_spy *spy = (im_gpu_fac_spy *)(void *)self;
    uint32_t rc = IM_IDXGIFactory2_Release(spy->real);
    im_mutex_lock(&g_gpu_loader_lock);
    g_gpu_stats.factory_released++;
    im_mutex_unlock(&g_gpu_loader_lock);
    im_free(spy);
    return rc;
}

static const IM_ID3D11DeviceVtbl g_spy_dev_vtbl = { .Release = im_spy_dev_release };
static const IM_ID3D11DeviceContextVtbl g_spy_ctx_vtbl = { .Release = im_spy_ctx_release };
static const IM_IDXGIFactory2Vtbl g_spy_fac_vtbl = { .Release = im_spy_fac_release };

static IM_ID3D11Device *im_spy_wrap_device(IM_ID3D11Device *real) {
    im_gpu_dev_spy *spy = (im_gpu_dev_spy *)im_alloc(sizeof(*spy));
    if (!spy) return real;
    spy->lpVtbl = &g_spy_dev_vtbl;
    spy->real = real;
    return (IM_ID3D11Device *)(void *)spy;
}

static IM_ID3D11DeviceContext *im_spy_wrap_context(IM_ID3D11DeviceContext *real) {
    im_gpu_ctx_spy *spy = (im_gpu_ctx_spy *)im_alloc(sizeof(*spy));
    if (!spy) return real;
    spy->lpVtbl = &g_spy_ctx_vtbl;
    spy->real = real;
    return (IM_ID3D11DeviceContext *)(void *)spy;
}

static IM_IDXGIFactory2 *im_spy_wrap_factory(IM_IDXGIFactory2 *real) {
    im_gpu_fac_spy *spy = (im_gpu_fac_spy *)im_alloc(sizeof(*spy));
    if (!spy) return real;
    spy->lpVtbl = &g_spy_fac_vtbl;
    spy->real = real;
    return (IM_IDXGIFactory2 *)(void *)spy;
}
#endif

static im_gpu_status im_gpu_ensure_loaded(
    PFN_im_D3D11CreateDevice *out_create_device,
    PFN_im_CreateDXGIFactory1 *out_create_factory) {
    im_gpu_status status = IM_GPU_OK;
    im_mutex_lock(&g_gpu_loader_lock);

    /* Load dxgi.dll from System32 before d3d11.dll: d3d11.dll imports dxgi.dll by basename, so
       having System32\dxgi.dll already loaded prevents Windows from resolving it to an app-local decoy. */
    if (!g_dxgi_loaded) {
        bool allow_load = true;
        void *raw_dxgi = NULL;
        IM_D3D_HMODULE dxgi_mod = NULL;
#ifdef IM_GPU_TEST_HOOKS
        g_gpu_stats.load_dxgi_calls++;
        if (g_gpu_fault == IM_GPU_FAULT_LOAD_DXGI) {
            g_gpu_fault = IM_GPU_FAULT_NONE;
            allow_load = false;
        }
#endif
        if (allow_load) {
            IM_D3D_HMODULE loaded_dxgi = im_gpu_load_system_dll(L"dxgi.dll");
            if (loaded_dxgi) raw_dxgi = (void *)GetProcAddress(loaded_dxgi, "CreateDXGIFactory1");
            dxgi_mod = loaded_dxgi;
        }
        if (!dxgi_mod) {
            status = IM_GPU_NO_DLL;
            goto unlock;
        }
        g_dxgi_loaded = true;
        PFN_im_CreateDXGIFactory1 fn_dxgi = (PFN_im_CreateDXGIFactory1)raw_dxgi;
#ifdef IM_GPU_TEST_HOOKS
        g_gpu_stats.lookup_dxgi_calls++;
        if (g_gpu_fault == IM_GPU_FAULT_EXPORT_DXGI) {
            g_gpu_fault = IM_GPU_FAULT_NONE;
            fn_dxgi = NULL;
        }
#endif
        g_dxgi_create_factory1 = fn_dxgi;
    }
    if (!g_dxgi_create_factory1) {
        status = IM_GPU_NO_EXPORT;
        goto unlock;
    }

    if (!g_d3d11_loaded) {
        bool allow_load = true;
        void *raw_d3d = NULL;
        IM_D3D_HMODULE d3d11_mod = NULL;
#ifdef IM_GPU_TEST_HOOKS
        g_gpu_stats.load_d3d11_calls++;
        if (g_gpu_fault == IM_GPU_FAULT_LOAD_D3D11) {
            g_gpu_fault = IM_GPU_FAULT_NONE;
            allow_load = false;
        }
#endif
        if (allow_load) {
            IM_D3D_HMODULE loaded_d3d = im_gpu_load_system_dll(L"d3d11.dll");
            if (loaded_d3d) raw_d3d = (void *)GetProcAddress(loaded_d3d, "D3D11CreateDevice");
            d3d11_mod = loaded_d3d;
        }
        if (!d3d11_mod) {
            status = IM_GPU_NO_DLL;
            goto unlock;
        }
        g_d3d11_loaded = true;
        PFN_im_D3D11CreateDevice fn_d3d = (PFN_im_D3D11CreateDevice)raw_d3d;
#ifdef IM_GPU_TEST_HOOKS
        g_gpu_stats.lookup_d3d11_calls++;
        if (g_gpu_fault == IM_GPU_FAULT_EXPORT_D3D11) {
            g_gpu_fault = IM_GPU_FAULT_NONE;
            fn_d3d = NULL;
        }
#endif
        g_d3d11_create_device = fn_d3d;
    }
    if (!g_d3d11_create_device) {
        status = IM_GPU_NO_EXPORT;
        goto unlock;
    }

    *out_create_device = g_d3d11_create_device;
    *out_create_factory = g_dxgi_create_factory1;

unlock:
    im_mutex_unlock(&g_gpu_loader_lock);
    return status;
}

im_gpu_status im_gpu_open(im_gpu **out) {
    if (!out) return IM_GPU_INVALID;
    *out = NULL;

    PFN_im_D3D11CreateDevice fn_create_device = NULL;
    PFN_im_CreateDXGIFactory1 fn_create_factory = NULL;
    im_gpu_status load_status = im_gpu_ensure_loaded(&fn_create_device, &fn_create_factory);
    if (load_status != IM_GPU_OK) return load_status;

    const uint32_t required_level = IM_D3D_FEATURE_LEVEL_11_0;
    uint32_t actual_level = 0u;
    IM_ID3D11Device *device = NULL;
    IM_ID3D11DeviceContext *context = NULL;
    IM_D3D_HRESULT hr = IM_DXGI_ERROR_UNSUPPORTED;

    bool inject_no_fl = false;
#ifdef IM_GPU_TEST_HOOKS
    im_mutex_lock(&g_gpu_loader_lock);
    g_gpu_stats.create_device_calls++;
    im_mutex_unlock(&g_gpu_loader_lock);
    inject_no_fl = im_gpu_take_fault(IM_GPU_FAULT_FEATURE_LEVEL);
#endif

    if (!inject_no_fl) {
        hr = fn_create_device(
            NULL,
            IM_D3D_DRIVER_TYPE_HARDWARE,
            NULL,
            0u,
            &required_level,
            1u,
            IM_D3D11_SDK_VERSION,
            &device,
            &actual_level,
            &context);
    }
    if (IM_D3D_FAILED(hr) || !device || !context || actual_level != IM_D3D_FEATURE_LEVEL_11_0) {
        if (context) {
            IM_ID3D11DeviceContext_Release(context);
            context = NULL;
        }
        if (device) {
            IM_ID3D11Device_Release(device);
            device = NULL;
        }
        actual_level = 0u;
        hr = IM_DXGI_ERROR_UNSUPPORTED;
        if (!inject_no_fl) {
            hr = fn_create_device(
                NULL,
                IM_D3D_DRIVER_TYPE_WARP,
                NULL,
                0u,
                &required_level,
                1u,
                IM_D3D11_SDK_VERSION,
                &device,
                &actual_level,
                &context);
        }
    }
    if (IM_D3D_FAILED(hr) || !device || !context || actual_level != IM_D3D_FEATURE_LEVEL_11_0) {
        if (context) IM_ID3D11DeviceContext_Release(context);
        if (device) IM_ID3D11Device_Release(device);
        return IM_GPU_NO_FEATURE_LEVEL;
    }
#ifdef IM_GPU_TEST_HOOKS
    device = im_spy_wrap_device(device);
    context = im_spy_wrap_context(context);
    im_mutex_lock(&g_gpu_loader_lock);
    g_gpu_stats.device_acquired++;
    g_gpu_stats.context_acquired++;
    im_mutex_unlock(&g_gpu_loader_lock);
#endif

    IM_IDXGIFactory2 *factory = NULL;
    hr = IM_DXGI_ERROR_UNSUPPORTED;
    bool inject_fac_fail = false;
#ifdef IM_GPU_TEST_HOOKS
    im_mutex_lock(&g_gpu_loader_lock);
    g_gpu_stats.create_factory_calls++;
    im_mutex_unlock(&g_gpu_loader_lock);
    inject_fac_fail = im_gpu_take_fault(IM_GPU_FAULT_FACTORY);
#endif
    if (!inject_fac_fail) {
        hr = fn_create_factory(&IM_IID_IDXGIFactory2, (void **)&factory);
    }
    if (IM_D3D_FAILED(hr) || !factory) {
        if (factory) IM_IDXGIFactory2_Release(factory);
        IM_ID3D11DeviceContext_Release(context);
        IM_ID3D11Device_Release(device);
        return IM_GPU_NO_FEATURE_LEVEL;
    }
#ifdef IM_GPU_TEST_HOOKS
    factory = im_spy_wrap_factory(factory);
    im_mutex_lock(&g_gpu_loader_lock);
    g_gpu_stats.factory_acquired++;
    im_mutex_unlock(&g_gpu_loader_lock);
#endif

    im_gpu *gpu = NULL;
    bool inject_alloc_fail = false;
#ifdef IM_GPU_TEST_HOOKS
    inject_alloc_fail = im_gpu_take_fault(IM_GPU_FAULT_ALLOC);
#endif
    if (!inject_alloc_fail) {
        gpu = (im_gpu *)im_alloc(sizeof(*gpu));
    }
    if (!gpu) {
        IM_IDXGIFactory2_Release(factory);
        IM_ID3D11DeviceContext_Release(context);
        IM_ID3D11Device_Release(device);
        return IM_GPU_NO_MEMORY;
    }

    gpu->device = device;
    gpu->context = context;
    gpu->factory = factory;
    gpu->feature_level = actual_level;
    *out = gpu;
    return IM_GPU_OK;
}

void im_gpu_close(im_gpu *gpu) {
    if (!gpu) return;
    if (gpu->factory) IM_IDXGIFactory2_Release(gpu->factory);
    if (gpu->context) IM_ID3D11DeviceContext_Release(gpu->context);
    if (gpu->device) IM_ID3D11Device_Release(gpu->device);
    gpu->factory = NULL;
    gpu->context = NULL;
    gpu->device = NULL;
    gpu->feature_level = 0u;
    im_free(gpu);
}
