/* Impossible SDK: Windows UI Automation root provider, bridge lifecycle, and UI-thread marshaling. Tier 1. */
#define INITGUID
#include "uia_internal.h"

/* Exact System32 DLL loader verified verbatim by tests/test_seed.py. */
static HMODULE im_win_load_system_dll(const wchar_t *dll_name) {
    wchar_t path[512];
    if (!dll_name) return NULL;
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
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

static im_uia_api g_uia_api;
static int g_uia_api_once = 0; /* 0 = uninit, 1 = loading, 2 = done */

#ifdef IM_UIA_TEST_HOOKS
static im_uia_test_hooks g_uia_hooks;
static int32_t g_uia_bstr_calls = 0;
static int32_t g_uia_sa_calls = 0;
static LONG g_uia_notify_count = 0;
static LONG g_uia_focus_event_count = 0;

void im_uia_set_test_hooks(const im_uia_test_hooks *hooks) {
    if (hooks) {
        g_uia_hooks = *hooks;
    } else {
        memset(&g_uia_hooks, 0, sizeof(g_uia_hooks));
    }
    g_uia_bstr_calls = 0;
    g_uia_sa_calls = 0;
    __atomic_store_n(&g_uia_notify_count, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_uia_focus_event_count, 0, __ATOMIC_RELEASE);
}

void im_uia_reset_api_for_test(void) {
    memset(&g_uia_api, 0, sizeof(g_uia_api));
    __atomic_store_n(&g_uia_api_once, 0, __ATOMIC_RELEASE);
}

void im_uia_test_check_post_invoke(BOOL *out_ok) {
    if (out_ok && g_uia_hooks.force_post_invoke_fail) *out_ok = FALSE;
}

void im_uia_test_record_notify(void) {
    __atomic_add_fetch(&g_uia_notify_count, 1, __ATOMIC_RELAXED);
}

int32_t im_uia_test_get_notify_count(void) {
    return (int32_t)__atomic_load_n(&g_uia_notify_count, __ATOMIC_ACQUIRE);
}

void im_uia_test_record_focus_event(void) {
    __atomic_add_fetch(&g_uia_focus_event_count, 1, __ATOMIC_RELAXED);
}

int32_t im_uia_test_get_focus_event_count(void) {
    return (int32_t)__atomic_load_n(&g_uia_focus_event_count, __ATOMIC_ACQUIRE);
}
#endif

static void uia_load_dlls(im_uia_api *tmp) {
    HMODULE uia = im_win_load_system_dll(L"uiautomationcore.dll");
    if (uia) {
        void *f0 = (void *)GetProcAddress(uia, "UiaReturnRawElementProvider");
        void *f1 = (void *)GetProcAddress(uia, "UiaHostProviderFromHwnd");
        void *f2 = (void *)GetProcAddress(uia, "UiaClientsAreListening");
        void *f3 = (void *)GetProcAddress(uia, "UiaRaiseAutomationEvent");
        void *f4 = (void *)GetProcAddress(uia, "UiaRaiseAutomationPropertyChangedEvent");
        void *f5 = (void *)GetProcAddress(uia, "UiaRaiseStructureChangedEvent");
        void *f6 = (void *)GetProcAddress(uia, "UiaRaiseNotificationEvent");
        void *f7 = (void *)GetProcAddress(uia, "UiaDisconnectProvider");
        void *f8 = (void *)GetProcAddress(uia, "UiaDisconnectAllProviders");
        tmp->return_raw = (im_uia_return_raw_fn)f0;
        tmp->host_from_hwnd = (im_uia_host_from_hwnd_fn)f1;
        tmp->clients_listening = (im_uia_clients_listening_fn)f2;
        tmp->raise_event = (im_uia_raise_event_fn)f3;
        tmp->raise_prop = (im_uia_raise_prop_fn)f4;
        tmp->raise_struct = (im_uia_raise_struct_fn)f5;
        tmp->raise_notify = (im_uia_raise_notify_fn)f6;
        tmp->disconnect = (im_uia_disconnect_fn)f7;
        tmp->disconnect_all = (im_uia_disconnect_all_fn)f8;
    }
    HMODULE ole = im_win_load_system_dll(L"oleaut32.dll");
    if (ole) {
        void *g0 = (void *)GetProcAddress(ole, "SysAllocStringLen");
        void *g1 = (void *)GetProcAddress(ole, "SysFreeString");
        void *g2 = (void *)GetProcAddress(ole, "SafeArrayCreateVector");
        void *g3 = (void *)GetProcAddress(ole, "SafeArrayPutElement");
        void *g4 = (void *)GetProcAddress(ole, "SafeArrayDestroy");
        tmp->sys_alloc_len = (im_ole_sys_alloc_len_fn)g0;
        tmp->sys_free = (im_ole_sys_free_fn)g1;
        tmp->sa_create_vec = (im_ole_sa_create_vec_fn)g2;
        tmp->sa_put = (im_ole_sa_put_fn)g3;
        tmp->sa_destroy = (im_ole_sa_destroy_fn)g4;
    }
    if (uia && ole) {
#ifdef IM_UIA_TEST_HOOKS
        if (g_uia_hooks.hide_notify_export) tmp->raise_notify = NULL;
#endif
        tmp->ok = (tmp->return_raw && tmp->host_from_hwnd && tmp->clients_listening &&
                   tmp->raise_event && tmp->raise_prop && tmp->raise_struct &&
                   tmp->disconnect && tmp->disconnect_all && tmp->sys_alloc_len && tmp->sys_free &&
                   tmp->sa_create_vec && tmp->sa_put && tmp->sa_destroy);
    }
}

const im_uia_api *im_uia_get_api(void) {
    if (__atomic_load_n(&g_uia_api_once, __ATOMIC_ACQUIRE) != 2) {
        int expected = 0;
        if (__atomic_compare_exchange_n(&g_uia_api_once, &expected, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            im_uia_api tmp;
            memset(&tmp, 0, sizeof(tmp));
            tmp.initialized = true;
            bool skip_load = false;
#ifdef IM_UIA_TEST_HOOKS
            skip_load = g_uia_hooks.force_dll_load_fail;
#endif
            if (!skip_load) {
                uia_load_dlls(&tmp);
            }
            g_uia_api = tmp;
            __atomic_store_n(&g_uia_api_once, 2, __ATOMIC_RELEASE);
        } else {
            while (__atomic_load_n(&g_uia_api_once, __ATOMIC_ACQUIRE) != 2) {
#if defined(__x86_64__) || defined(__i386__)
                __builtin_ia32_pause();
#endif
            }
        }
    }
    return &g_uia_api;
}

static void *uia_heap_alloc(size_t n) {
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1u);
}

static void uia_heap_free(void *p) {
    if (p) HeapFree(GetProcessHeap(), 0, p);
}

void im_uia_bridge_addref(im_uia_bridge *b) {
    if (b) __atomic_add_fetch(&b->refcount, 1, __ATOMIC_RELAXED);
}

void im_uia_bridge_release(im_uia_bridge *b) {
    if (!b) return;
    if (__atomic_sub_fetch(&b->refcount, 1, __ATOMIC_ACQ_REL) == 0) {
        uia_heap_free(b);
    }
}

HRESULT im_uia_peer_result_to_hr(im_peer_result r) {
    switch (r) {
    case IM_PEER_OK:                return S_OK;
    case IM_PEER_ERR_REMOVED:       return UIA_E_ELEMENTNOTAVAILABLE;
    case IM_PEER_ERR_TREE_MISMATCH: return UIA_E_ELEMENTNOTAVAILABLE;
    case IM_PEER_ERR_DISABLED:      return UIA_E_ELEMENTNOTENABLED;
    case IM_PEER_ERR_READONLY:      return UIA_E_INVALIDOPERATION;
    case IM_PEER_ERR_OUT_OF_RANGE:  return E_INVALIDARG;
    case IM_PEER_ERR_INVALID:       return E_INVALIDARG;
    case IM_PEER_ERR_UNSUPPORTED:   return UIA_E_INVALIDOPERATION;
    case IM_PEER_ERR_NO_MEMORY:     return E_OUTOFMEMORY;
    case IM_PEER_ERR_NOT_FOUND:     return S_OK;
    default:                        return E_FAIL;
    }
}

static size_t uia_utf8_decode_one(const char *s, size_t len, uint32_t *out_cp) {
    const uint8_t *p = (const uint8_t *)s;
    if (len == 0u) { *out_cp = 0u; return 0u; }
    uint8_t b0 = p[0];
    if (b0 < 0x80u) { *out_cp = b0; return 1u; }
    if ((b0 & 0xE0u) == 0xC0u && len >= 2u && (p[1] & 0xC0u) == 0x80u) {
        uint32_t cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(p[1] & 0x3Fu);
        if (cp >= 0x80u) { *out_cp = cp; return 2u; }
    } else if ((b0 & 0xF0u) == 0xE0u && len >= 3u &&
               (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u) {
        uint32_t cp = ((uint32_t)(b0 & 0x0Fu) << 12) | ((uint32_t)(p[1] & 0x3Fu) << 6) | (uint32_t)(p[2] & 0x3Fu);
        if (cp >= 0x800u && !(cp >= 0xD800u && cp <= 0xDFFFu)) { *out_cp = cp; return 3u; }
    } else if ((b0 & 0xF8u) == 0xF0u && len >= 4u &&
               (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u && (p[3] & 0xC0u) == 0x80u) {
        uint32_t cp = ((uint32_t)(b0 & 0x07u) << 18) | ((uint32_t)(p[1] & 0x3Fu) << 12) |
                      ((uint32_t)(p[2] & 0x3Fu) << 6) | (uint32_t)(p[3] & 0x3Fu);
        if (cp >= 0x10000u && cp <= 0x10FFFFu) { *out_cp = cp; return 4u; }
    }
    *out_cp = 0xFFFDu;
    return 1u;
}

BSTR im_uia_utf8_to_bstr(const char *utf8, size_t len) {
    const im_uia_api *api = im_uia_get_api();
    if (!api || !api->ok) return NULL;
#ifdef IM_UIA_TEST_HOOKS
    if (g_uia_hooks.fail_bstr_after > 0) {
        if (++g_uia_bstr_calls >= g_uia_hooks.fail_bstr_after) return NULL;
    }
#endif
    if (!utf8 || len == 0u) {
        return api->sys_alloc_len(L"", 0u);
    }
    size_t wlen = 0u;
    size_t i = 0u;
    while (i < len) {
        uint32_t cp = 0u;
        size_t adv = uia_utf8_decode_one(utf8 + i, len - i, &cp);
        wlen += (cp > 0xFFFFu) ? 2u : 1u;
        i += adv;
    }
    if (wlen > (size_t)UINT_MAX) return NULL;
    BSTR b = api->sys_alloc_len(NULL, (UINT)wlen);
    if (!b) return NULL;
    size_t wpos = 0u;
    i = 0u;
    while (i < len) {
        uint32_t cp = 0u;
        size_t adv = uia_utf8_decode_one(utf8 + i, len - i, &cp);
        if (cp <= 0xFFFFu) {
            b[wpos++] = (OLECHAR)cp;
        } else {
            uint32_t u = cp - 0x10000u;
            b[wpos++] = (OLECHAR)(0xD800u + (u >> 10));
            b[wpos++] = (OLECHAR)(0xDC00u + (u & 0x3FFu));
        }
        i += adv;
    }
    b[wpos] = L'\0';
    return b;
}

char *im_uia_bstr_to_utf8(const OLECHAR *ws, size_t *out_len) {
    if (out_len) *out_len = 0u;
    if (!ws || ws[0] == L'\0') {
        return (char *)uia_heap_alloc(1u);
    }
    size_t cap = 0u;
    for (size_t i = 0u; ws[i] != L'\0'; ) {
        uint32_t w = (uint16_t)ws[i++];
        uint32_t cp = w;
        if (w >= 0xD800u && w <= 0xDBFFu && ws[i] >= 0xDC00u && ws[i] <= 0xDFFFu) {
            uint32_t lo = (uint16_t)ws[i++];
            cp = 0x10000u + (((w - 0xD800u) << 10) | (lo - 0xDC00u));
        } else if (w >= 0xD800u && w <= 0xDFFFu) {
            cp = 0xFFFDu;
        }
        if (cp < 0x80u) cap += 1u;
        else if (cp < 0x800u) cap += 2u;
        else if (cp < 0x10000u) cap += 3u;
        else cap += 4u;
    }
    char *buf = (char *)uia_heap_alloc(cap + 1u);
    if (!buf) return NULL;
    size_t pos = 0u;
    for (size_t i = 0u; ws[i] != L'\0'; ) {
        uint32_t w = (uint16_t)ws[i++];
        uint32_t cp = w;
        if (w >= 0xD800u && w <= 0xDBFFu && ws[i] >= 0xDC00u && ws[i] <= 0xDFFFu) {
            uint32_t lo = (uint16_t)ws[i++];
            cp = 0x10000u + (((w - 0xD800u) << 10) | (lo - 0xDC00u));
        } else if (w >= 0xD800u && w <= 0xDFFFu) {
            cp = 0xFFFDu;
        }
        if (cp < 0x80u) {
            buf[pos++] = (char)cp;
        } else if (cp < 0x800u) {
            buf[pos++] = (char)(0xC0u | (cp >> 6));
            buf[pos++] = (char)(0x80u | (cp & 0x3Fu));
        } else if (cp < 0x10000u) {
            buf[pos++] = (char)(0xE0u | (cp >> 12));
            buf[pos++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            buf[pos++] = (char)(0x80u | (cp & 0x3Fu));
        } else {
            buf[pos++] = (char)(0xF0u | (cp >> 18));
            buf[pos++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
            buf[pos++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            buf[pos++] = (char)(0x80u | (cp & 0x3Fu));
        }
    }
    buf[pos] = '\0';
    if (out_len) *out_len = pos;
    return buf;
}

SAFEARRAY *im_uia_make_runtime_id(uint64_t win_instance_id, im_peer_id peer_id) {
    const im_uia_api *api = im_uia_get_api();
    if (!api || !api->ok) return NULL;
#ifdef IM_UIA_TEST_HOOKS
    if (g_uia_hooks.fail_sa_after > 0 && ++g_uia_sa_calls >= g_uia_hooks.fail_sa_after) return NULL;
#endif
    int rtid[5];
    rtid[0] = UiaAppendRuntimeId;
    rtid[1] = (int)(uint32_t)(win_instance_id & 0xFFFFFFFFu);
    rtid[2] = (int)(uint32_t)(win_instance_id >> 32);
    rtid[3] = (int)(uint32_t)(peer_id & 0xFFFFFFFFu);
    rtid[4] = (int)(uint32_t)(peer_id >> 32);
    SAFEARRAY *sa = api->sa_create_vec(VT_I4, 0, 5u);
    if (!sa) return NULL;
    for (LONG i = 0; i < 5; i++) {
        if (FAILED(api->sa_put(sa, &i, &rtid[i]))) {
            api->sa_destroy(sa);
            return NULL;
        }
    }
    return sa;
}

SAFEARRAY *im_uia_make_provider_array(im_uia_bridge *bridge, const im_peer_id *ids, uint32_t count) {
    const im_uia_api *api = im_uia_get_api();
    if (!api || !api->ok) return NULL;
#ifdef IM_UIA_TEST_HOOKS
    if (g_uia_hooks.fail_sa_after > 0 && ++g_uia_sa_calls >= g_uia_hooks.fail_sa_after) return NULL;
#endif
    SAFEARRAY *sa = api->sa_create_vec(VT_UNKNOWN, 0, (ULONG)count);
    if (!sa) return NULL;
    for (uint32_t i = 0u; i < count; i++) {
        bool is_root = (bridge && bridge->tree && ids[i] == bridge->tree->root);
        im_uia_provider *p = im_uia_provider_create(bridge, ids[i], is_root);
        if (!p) {
            api->sa_destroy(sa);
            return NULL;
        }
        LONG idx = (LONG)i;
        IUnknown *unk = (IUnknown *)&p->simple;
#ifdef IM_UIA_TEST_HOOKS
        if (g_uia_hooks.fail_sa_after > 0 && ++g_uia_sa_calls >= g_uia_hooks.fail_sa_after) {
            im_uia_prov_release(p);
            api->sa_destroy(sa);
            return NULL;
        }
#endif
        HRESULT hr = api->sa_put(sa, &idx, unk);
        im_uia_prov_release(p); /* SafeArrayPutElement AddRefs VT_UNKNOWN */
        if (FAILED(hr)) {
            api->sa_destroy(sa);
            return NULL;
        }
    }
    return sa;
}

SAFEARRAY *im_uia_make_bstr_array(const char *const *strs, uint32_t count) {
    const im_uia_api *api = im_uia_get_api();
    if (!api || !api->ok) return NULL;
#ifdef IM_UIA_TEST_HOOKS
    if (g_uia_hooks.fail_sa_after > 0 && ++g_uia_sa_calls >= g_uia_hooks.fail_sa_after) return NULL;
#endif
    SAFEARRAY *sa = api->sa_create_vec(VT_BSTR, 0, (ULONG)count);
    if (!sa) return NULL;
    for (uint32_t i = 0u; i < count; i++) {
        const char *s = (strs && strs[i]) ? strs[i] : "";
        BSTR b = im_uia_utf8_to_bstr(s, im_uia_strlen(s));
        if (!b) {
            api->sa_destroy(sa);
            return NULL;
        }
        LONG idx = (LONG)i;
        HRESULT hr = api->sa_put(sa, &idx, b);
        api->sys_free(b); /* SafeArrayPutElement copies BSTR */
        if (FAILED(hr)) {
            api->sa_destroy(sa);
            return NULL;
        }
    }
    return sa;
}

double im_uia_fixed_to_double(im_fixed fx) {
    return (double)fx / (double)IM_ONE;
}

bool im_uia_double_to_fixed(double v, im_fixed *out_fx) {
    if (!out_fx || (v != v) || ((v - v) != 0.0)) return false;
    double scaled = v * (double)IM_ONE;
    if (scaled < (double)INT32_MIN || scaled > (double)INT32_MAX) return false;
    double rounded = (scaled >= 0.0) ? (scaled + 0.5) : (scaled - 0.5);
    *out_fx = (im_fixed)(int64_t)rounded;
    return true;
}

void im_uia_dip_rect_to_screen(const im_uia_bridge *bridge, im_rect dip, struct UiaRect *out_rc) {
    if (!out_rc) return;
    out_rc->left = 0.0; out_rc->top = 0.0; out_rc->width = 0.0; out_rc->height = 0.0;
    if (!bridge || !bridge->hwnd) return;
    double scale = 1.0;
    if (bridge->window && bridge->window->state && bridge->window->state->current_dpi > 0) {
        scale = (double)bridge->window->state->current_dpi / 96.0;
    }
    POINT origin = { 0, 0 };
    ClientToScreen(bridge->hwnd, &origin);
    double l = (double)origin.x + im_uia_fixed_to_double(dip.left) * scale;
    double t = (double)origin.y + im_uia_fixed_to_double(dip.top) * scale;
    double r = (double)origin.x + im_uia_fixed_to_double(dip.right) * scale;
    double b = (double)origin.y + im_uia_fixed_to_double(dip.bottom) * scale;
    out_rc->left = l;
    out_rc->top = t;
    out_rc->width = (r > l) ? (r - l) : 0.0;
    out_rc->height = (b > t) ? (b - t) : 0.0;
}

bool im_uia_screen_to_dip(const im_uia_bridge *bridge, double sx, double sy, im_fixed *out_x, im_fixed *out_y) {
    if (!bridge || !bridge->hwnd || !out_x || !out_y) return false;
    if ((sx != sx) || ((sx - sx) != 0.0) || (sy != sy) || ((sy - sy) != 0.0)) return false;
    if (sx < -32768.0 || sx > 32767.0 || sy < -32768.0 || sy > 32767.0) return false;
    double scale = 1.0;
    if (bridge->window && bridge->window->state && bridge->window->state->current_dpi > 0) {
        scale = (double)bridge->window->state->current_dpi / 96.0;
    }
    POINT origin = { 0, 0 };
    ClientToScreen(bridge->hwnd, &origin);
    double dx = (sx - (double)origin.x) / scale;
    double dy = (sy - (double)origin.y) / scale;
    return im_uia_double_to_fixed(dx, out_x) && im_uia_double_to_fixed(dy, out_y);
}

/* Marshaling helper: runs fn(bridge, prov, arg) on the UI thread using a validated pending-request token. */
HRESULT im_uia_run_on_ui_thread(im_uia_provider *prov, im_uia_ui_op_fn fn, void *arg) {
    if (!prov || !prov->bridge || !fn) return E_INVALIDARG;
    im_uia_bridge *b = prov->bridge;
    AcquireSRWLockExclusive(&b->lock);
    if (!b->alive || !b->hwnd || !b->tree) {
        ReleaseSRWLockExclusive(&b->lock);
        return UIA_E_ELEMENTNOTAVAILABLE;
    }
    DWORD ui_tid = b->ui_thread_id;
    HWND hwnd = b->hwnd;
    if (GetCurrentThreadId() == ui_tid) {
        ReleaseSRWLockExclusive(&b->lock);
        return fn(b, prov, arg);
    }
    im_uia_pending_req req;
    memset(&req, 0, sizeof(req));
    req.token = ++b->next_req_token;
    if (req.token == 0u) req.token = ++b->next_req_token;
    req.prov = prov;
    req.fn = fn;
    req.arg = arg;
    req.result = UIA_E_ELEMENTNOTAVAILABLE;
    req.next = b->pending_head;
    b->pending_head = &req;
    im_uia_bridge_addref(b);
    ReleaseSRWLockExclusive(&b->lock);

    /* Never hold b->lock across SendMessageW. */
    (void)SendMessageW(hwnd, IM_MSG_UIA_CALL, (WPARAM)(uintptr_t)req.token, (LPARAM)(uintptr_t)(req.token >> 32));

    AcquireSRWLockExclusive(&b->lock);
    im_uia_pending_req **pp = &b->pending_head;
    while (*pp) {
        if (*pp == &req) {
            *pp = req.next;
            break;
        }
        pp = &(*pp)->next;
    }
    HRESULT hr = req.completed ? req.result : UIA_E_ELEMENTNOTAVAILABLE;
    ReleaseSRWLockExclusive(&b->lock);
    im_uia_bridge_release(b);
    return hr;
}

static void uia_pending_req_release(im_uia_pending_req *req) {
    if (!req || !req->async_owned) return;
    if (__atomic_sub_fetch(&req->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        if (req->done_event) CloseHandle(req->done_event);
        uia_heap_free(req);
    }
}

HRESULT im_uia_run_on_ui_thread_timed(im_uia_provider *prov, im_uia_ui_op_fn fn, void *arg,
                                      uint32_t timeout_ms, bool *out_timed_out) {
    if (out_timed_out) *out_timed_out = false;
    if (!prov || !prov->bridge || !fn) return UIA_E_ELEMENTNOTAVAILABLE;
    im_uia_bridge *b = prov->bridge;
    AcquireSRWLockExclusive(&b->lock);
    if (!b->alive || !b->hwnd || !b->tree) {
        ReleaseSRWLockExclusive(&b->lock);
        return UIA_E_ELEMENTNOTAVAILABLE;
    }
    DWORD ui_tid = b->ui_thread_id;
    HWND hwnd = b->hwnd;
    if (GetCurrentThreadId() == ui_tid) {
        ReleaseSRWLockExclusive(&b->lock);
        return fn(b, prov, arg);
    }
    im_uia_pending_req *req = (im_uia_pending_req *)uia_heap_alloc(sizeof(im_uia_pending_req));
    if (!req) {
        ReleaseSRWLockExclusive(&b->lock);
        return E_OUTOFMEMORY;
    }
    req->done_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!req->done_event) {
        ReleaseSRWLockExclusive(&b->lock);
        uia_heap_free(req);
        return E_OUTOFMEMORY;
    }
    req->token = ++b->next_req_token;
    if (req->token == 0u) req->token = ++b->next_req_token;
    req->prov = prov;
    req->fn = fn;
    req->arg = arg;
    req->result = UIA_E_ELEMENTNOTAVAILABLE;
    req->async_owned = true;
    req->refs = 2; /* caller + pending_head */
    req->next = b->pending_head;
    b->pending_head = req;
    im_uia_bridge_addref(b);
    ReleaseSRWLockExclusive(&b->lock);

    if (!PostMessageW(hwnd, IM_MSG_UIA_CALL, (WPARAM)(uintptr_t)req->token, (LPARAM)(uintptr_t)(req->token >> 32))) {
        AcquireSRWLockExclusive(&b->lock);
        im_uia_pending_req **pp = &b->pending_head;
        bool unlinked = false;
        while (*pp) {
            if (*pp == req) {
                *pp = req->next;
                unlinked = true;
                break;
            }
            pp = &(*pp)->next;
        }
        ReleaseSRWLockExclusive(&b->lock);
        if (unlinked) uia_pending_req_release(req);
        uia_pending_req_release(req);
        im_uia_bridge_release(b);
        return UIA_E_ELEMENTNOTAVAILABLE;
    }

    DWORD wr = WaitForSingleObject(req->done_event, (DWORD)timeout_ms);
    AcquireSRWLockExclusive(&b->lock);
    im_uia_pending_req **pp = &b->pending_head;
    bool unlinked = false;
    while (*pp) {
        if (*pp == req) {
            *pp = req->next;
            unlinked = true;
            break;
        }
        pp = &(*pp)->next;
    }
    bool done = req->completed;
    HRESULT hr = done ? req->result : UIA_E_ELEMENTNOTAVAILABLE;
    ReleaseSRWLockExclusive(&b->lock);
    if (unlinked) uia_pending_req_release(req);
    if (!done && wr == WAIT_TIMEOUT && out_timed_out) {
        *out_timed_out = true;
        hr = S_OK;
    }
    uia_pending_req_release(req);
    im_uia_bridge_release(b);
    return hr;
}

static bool uia_execute_pending_req(im_uia_bridge *b, uint64_t token) {
    if (!b || token == 0u) return false;
    AcquireSRWLockExclusive(&b->lock);
    im_uia_pending_req *found = NULL;
    for (im_uia_pending_req *cur = b->pending_head; cur; cur = cur->next) {
        if (cur->token == token && !cur->claimed && !cur->completed) {
            found = cur;
            found->claimed = true; /* Atomically claim before releasing lock so nested messages cannot re-run it. */
            if (found->async_owned) __atomic_add_fetch(&found->refs, 1, __ATOMIC_RELAXED);
            break;
        }
    }
    if (!found) {
        ReleaseSRWLockExclusive(&b->lock);
        return false; /* Reject unsolicited, unknown, expired, or already-claimed IM_MSG_UIA_CALL. */
    }
    bool alive = b->alive && b->tree != NULL;
    im_uia_ui_op_fn fn = found->fn;
    im_uia_provider *prov = found->prov;
    void *arg = found->arg;
    HANDLE ev = found->done_event;
    bool is_async = found->async_owned;
    ReleaseSRWLockExclusive(&b->lock);

    HRESULT hr = alive ? fn(b, prov, arg) : UIA_E_ELEMENTNOTAVAILABLE;

    AcquireSRWLockExclusive(&b->lock);
    found->result = hr;
    found->completed = true;
    ReleaseSRWLockExclusive(&b->lock);
    if (ev) SetEvent(ev);
    if (is_async) uia_pending_req_release(found);
    return true;
}

/* Module-global deferred disconnect queue that survives window teardown and last-window shutdown. */
static SRWLOCK g_deferred_disc_lock = SRWLOCK_INIT;
static im_uia_deferred_disc *g_deferred_disc_head = NULL;
static LONG g_deferred_disc_worker_active = 0;
static uint32_t g_deferred_disc_pending_count = 0u;
#ifdef IM_UIA_TEST_HOOKS
static uint32_t g_deferred_disc_completed_count = 0u;
uint32_t im_uia_test_deferred_disc_pending(void) {
    AcquireSRWLockExclusive(&g_deferred_disc_lock);
    uint32_t c = g_deferred_disc_pending_count;
    ReleaseSRWLockExclusive(&g_deferred_disc_lock);
    return c;
}
uint32_t im_uia_test_deferred_disc_completed(void) {
    AcquireSRWLockExclusive(&g_deferred_disc_lock);
    uint32_t c = g_deferred_disc_completed_count;
    ReleaseSRWLockExclusive(&g_deferred_disc_lock);
    return c;
}
#endif

static DWORD WINAPI uia_deferred_disconnect_worker(LPVOID unused) {
    (void)unused;
    const im_uia_api *api = im_uia_get_api();
    for (;;) {
        AcquireSRWLockExclusive(&g_deferred_disc_lock);
        im_uia_deferred_disc *node = g_deferred_disc_head;
        if (node) {
            g_deferred_disc_head = node->next;
        } else {
            __atomic_store_n(&g_deferred_disc_worker_active, 0, __ATOMIC_RELEASE);
        }
        ReleaseSRWLockExclusive(&g_deferred_disc_lock);
        if (!node) break;
        if (api && api->ok && node->prov) {
            (void)api->disconnect(&node->prov->simple);
        }
        if (node->prov) im_uia_prov_release(node->prov);
        uia_heap_free(node);
        AcquireSRWLockExclusive(&g_deferred_disc_lock);
        if (g_deferred_disc_pending_count > 0u) g_deferred_disc_pending_count--;
#ifdef IM_UIA_TEST_HOOKS
        g_deferred_disc_completed_count++;
#endif
        ReleaseSRWLockExclusive(&g_deferred_disc_lock);
    }
    return 0;
}

static void uia_enqueue_deferred_disconnect(im_uia_provider *prov) {
    if (!prov) return;
    im_uia_deferred_disc *dn = (im_uia_deferred_disc *)uia_heap_alloc(sizeof(im_uia_deferred_disc));
    if (!dn) {
        im_uia_prov_release(prov);
        return;
    }
    dn->prov = prov; /* takes caller's ref */
    AcquireSRWLockExclusive(&g_deferred_disc_lock);
    dn->next = g_deferred_disc_head;
    g_deferred_disc_head = dn;
    g_deferred_disc_pending_count++;
    bool launch = (__atomic_exchange_n(&g_deferred_disc_worker_active, 1, __ATOMIC_ACQ_REL) == 0);
    ReleaseSRWLockExclusive(&g_deferred_disc_lock);

    if (launch) {
        HANDLE th = CreateThread(NULL, 0, uia_deferred_disconnect_worker, NULL, 0, NULL);
        if (th) {
            CloseHandle(th);
        } else {
            /* Thread launch failed: drain synchronously as last resort so refs never leak. */
            uia_deferred_disconnect_worker(NULL);
        }
    }
}

long im_uia_heading_to_uia(im_peer_heading_level level) {
    if (level >= IM_HEADING_LEVEL1 && level <= IM_HEADING_LEVEL9) {
        return 80050L + (long)level; /* HeadingLevel_None=80050, Level1=80051..Level9=80059 */
    }
    return 80050L;
}

long im_uia_landmark_to_uia(im_peer_landmark landmark) {
    static const long lm_map[] = { 0L, 80000L, 80001L, 80002L, 80003L, 80004L };
    if ((size_t)landmark < sizeof(lm_map) / sizeof(lm_map[0])) {
        return lm_map[landmark];
    }
    return 0L;
}

static long role_to_uia_control_type(im_peer_role role) {
    switch (role) {
    case IM_ROLE_BUTTON:       return UIA_ButtonControlTypeId;
    case IM_ROLE_CALENDAR:     return UIA_CalendarControlTypeId;
    case IM_ROLE_CHECKBOX:     return UIA_CheckBoxControlTypeId;
    case IM_ROLE_COMBOBOX:     return UIA_ComboBoxControlTypeId;
    case IM_ROLE_EDIT:         return UIA_EditControlTypeId;
    case IM_ROLE_HYPERLINK:    return UIA_HyperlinkControlTypeId;
    case IM_ROLE_IMAGE:        return UIA_ImageControlTypeId;
    case IM_ROLE_LISTITEM:     return UIA_ListItemControlTypeId;
    case IM_ROLE_LIST:         return UIA_ListControlTypeId;
    case IM_ROLE_MENU:         return UIA_MenuControlTypeId;
    case IM_ROLE_MENUBAR:      return UIA_MenuBarControlTypeId;
    case IM_ROLE_MENUITEM:     return UIA_MenuItemControlTypeId;
    case IM_ROLE_PROGRESSBAR:  return UIA_ProgressBarControlTypeId;
    case IM_ROLE_RADIOBUTTON:  return UIA_RadioButtonControlTypeId;
    case IM_ROLE_SCROLLBAR:    return UIA_ScrollBarControlTypeId;
    case IM_ROLE_SLIDER:       return UIA_SliderControlTypeId;
    case IM_ROLE_SPINNER:      return UIA_SpinnerControlTypeId;
    case IM_ROLE_STATUSBAR:    return UIA_StatusBarControlTypeId;
    case IM_ROLE_TAB:          return UIA_TabControlTypeId;
    case IM_ROLE_TABITEM:      return UIA_TabItemControlTypeId;
    case IM_ROLE_TEXT:         return UIA_TextControlTypeId;
    case IM_ROLE_TOOLBAR:      return UIA_ToolBarControlTypeId;
    case IM_ROLE_TOOLTIP:      return UIA_ToolTipControlTypeId;
    case IM_ROLE_TREE:         return UIA_TreeControlTypeId;
    case IM_ROLE_TREEITEM:     return UIA_TreeItemControlTypeId;
    case IM_ROLE_GROUP:        return UIA_GroupControlTypeId;
    case IM_ROLE_THUMB:        return UIA_ThumbControlTypeId;
    case IM_ROLE_DATAGRID:     return UIA_DataGridControlTypeId;
    case IM_ROLE_DATAITEM:     return UIA_DataItemControlTypeId;
    case IM_ROLE_DOCUMENT:     return UIA_DocumentControlTypeId;
    case IM_ROLE_SPLITBUTTON:  return UIA_SplitButtonControlTypeId;
    case IM_ROLE_WINDOW:       return UIA_WindowControlTypeId;
    case IM_ROLE_PANE:         return UIA_PaneControlTypeId;
    case IM_ROLE_HEADER:       return UIA_HeaderControlTypeId;
    case IM_ROLE_HEADERITEM:   return UIA_HeaderItemControlTypeId;
    case IM_ROLE_TABLE:        return UIA_TableControlTypeId;
    case IM_ROLE_TITLEBAR:     return UIA_TitleBarControlTypeId;
    case IM_ROLE_SEPARATOR:    return UIA_SeparatorControlTypeId;
    case IM_ROLE_SEMANTICZOOM: return UIA_SemanticZoomControlTypeId;
    case IM_ROLE_APPBAR:       return UIA_AppBarControlTypeId;
    case IM_ROLE_TOGGLESWITCH: return UIA_ButtonControlTypeId;
    default:                   return UIA_CustomControlTypeId;
    }
}

/* --- IRawElementProviderSimple implementation --- */

static bool im_uia_prov_try_addref(im_uia_provider *prov) {
    if (!prov) return false;
    LONG cur = __atomic_load_n(&prov->refcount, __ATOMIC_ACQUIRE);
    while (cur > 0) {
        if (__atomic_compare_exchange_n(&prov->refcount, &cur, cur + 1, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return true;
        }
    }
    return false;
}

ULONG STDMETHODCALLTYPE im_uia_prov_addref(im_uia_provider *prov) {
    if (!prov) return 0u;
    return (ULONG)__atomic_add_fetch(&prov->refcount, 1, __ATOMIC_RELAXED);
}

ULONG STDMETHODCALLTYPE im_uia_prov_release(im_uia_provider *prov) {
    if (!prov) return 0u;
    LONG r = __atomic_sub_fetch(&prov->refcount, 1, __ATOMIC_ACQ_REL);
    if (r == 0) {
        im_uia_bridge *b = prov->bridge;
        if (b) {
            AcquireSRWLockExclusive(&b->lock);
            if (prov->prev) prov->prev->next = prov->next;
            else if (b->providers_head == prov) b->providers_head = prov->next;
            if (prov->next) prov->next->prev = prov->prev;
            if (b->live_providers > 0u) b->live_providers--;
            ReleaseSRWLockExclusive(&b->lock);
            im_uia_bridge_release(b);
        }
        uia_heap_free(prov);
    }
    return (ULONG)r;
}

HRESULT STDMETHODCALLTYPE im_uia_prov_qi(im_uia_provider *prov, REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    *ppv = NULL;
    if (!prov || !riid) return E_INVALIDARG;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IRawElementProviderSimple)) {
        *ppv = &prov->simple;
        im_uia_prov_addref(prov);
        return S_OK;
    }
    if (IsEqualIID(riid, &IID_IRawElementProviderFragment)) {
        *ppv = &prov->fragment;
        im_uia_prov_addref(prov);
        return S_OK;
    }
    if (prov->is_root && IsEqualIID(riid, &IID_IRawElementProviderFragmentRoot)) {
        *ppv = &prov->fragment_root;
        im_uia_prov_addref(prov);
        return S_OK;
    }
    /* Pattern IIDs are exposed through GetPatternProvider, and also via QI for standard COM identity. */
    struct { const IID *iid; void *iface; } pat_map[] = {
        { &IID_IInvokeProvider,          &prov->p_invoke },
        { &IID_IToggleProvider,          &prov->p_toggle },
        { &IID_IValueProvider,           &prov->p_value },
        { &IID_IRangeValueProvider,      &prov->p_range },
        { &IID_IExpandCollapseProvider,  &prov->p_expand },
        { &IID_ISelectionProvider,       &prov->p_selection },
        { &IID_ISelectionItemProvider,   &prov->p_sel_item },
        { &IID_IScrollProvider,          &prov->p_scroll },
        { &IID_IScrollItemProvider,      &prov->p_scroll_item },
        { &IID_IGridProvider,            &prov->p_grid },
        { &IID_IGridItemProvider,        &prov->p_grid_item },
        { &IID_ITableProvider,           &prov->p_table },
        { &IID_ITableItemProvider,       &prov->p_table_item },
        { &IID_IItemContainerProvider,   &prov->p_item_container },
        { &IID_IVirtualizedItemProvider, &prov->p_virt_item },
        { &IID_IDragProvider,            &prov->p_drag },
        { &IID_IDropTargetProvider,      &prov->p_drop_target },
        { &IID_IWindowProvider,          &prov->p_window },
        { &IID_ITransformProvider,       &prov->p_transform },
    };
    for (size_t i = 0u; i < sizeof(pat_map) / sizeof(pat_map[0]); i++) {
        if (IsEqualIID(riid, pat_map[i].iid)) {
            *ppv = pat_map[i].iface;
            im_uia_prov_addref(prov);
            return S_OK;
        }
    }
    return E_NOINTERFACE;
}

static HRESULT STDMETHODCALLTYPE simple_qi(IRawElementProviderSimple *self, REFIID riid, void **ppv) {
    return im_uia_prov_qi((im_uia_provider *)self, riid, ppv);
}
static ULONG STDMETHODCALLTYPE simple_addref(IRawElementProviderSimple *self) {
    return im_uia_prov_addref((im_uia_provider *)self);
}
static ULONG STDMETHODCALLTYPE simple_release(IRawElementProviderSimple *self) {
    return im_uia_prov_release((im_uia_provider *)self);
}

static HRESULT ui_simple_check_alive(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    (void)raw;
    if (!b->tree || !im_peer_is_alive(b->tree, prov->peer_id)) return UIA_E_ELEMENTNOTAVAILABLE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE simple_get_options(IRawElementProviderSimple *self, enum ProviderOptions *out_opts) {
    if (!out_opts) return E_POINTER;
    *out_opts = (enum ProviderOptions)0;
    im_uia_provider *prov = (im_uia_provider *)self;
    if (!prov || !prov->bridge) return UIA_E_ELEMENTNOTAVAILABLE;
    AcquireSRWLockExclusive(&prov->bridge->lock);
    bool alive = prov->bridge->alive;
    ReleaseSRWLockExclusive(&prov->bridge->lock);
    if (!alive) return UIA_E_ELEMENTNOTAVAILABLE;
    *out_opts = ProviderOptions_ServerSideProvider;
    return S_OK;
}

typedef struct get_pat_arg {
    PATTERNID pattern_id;
    IUnknown **out_unk;
} get_pat_arg;

static HRESULT ui_get_pattern(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    get_pat_arg *a = (get_pat_arg *)raw;
    *a->out_unk = NULL;
    if (!b->tree || !im_peer_is_alive(b->tree, prov->peer_id)) return UIA_E_ELEMENTNOTAVAILABLE;
    return im_uia_get_pattern_interface(prov, a->pattern_id, a->out_unk);
}

static HRESULT STDMETHODCALLTYPE simple_get_pattern(IRawElementProviderSimple *self, PATTERNID pattern_id, IUnknown **out_unk) {
    if (!out_unk) return E_POINTER;
    *out_unk = NULL;
    get_pat_arg arg = { pattern_id, out_unk };
    return im_uia_run_on_ui_thread((im_uia_provider *)self, ui_get_pattern, &arg);
}

typedef struct get_prop_arg {
    PROPERTYID prop_id;
    VARIANT *out_val;
} get_prop_arg;

static HRESULT set_var_bstr(VARIANT *v, const char *s, size_t len) {
    BSTR b = im_uia_utf8_to_bstr(s, len);
    if (!b) return E_OUTOFMEMORY;
    v->vt = VT_BSTR;
    v->bstrVal = b;
    return S_OK;
}

static HRESULT ui_get_property(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    get_prop_arg *a = (get_prop_arg *)raw;
    VARIANT *v = a->out_val;
    v->vt = VT_EMPTY;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    im_peer_info info;
    im_peer_result r = im_peer_get_info(b->tree, prov->peer_id, &info);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);

    switch (a->prop_id) {
    case UIA_ControlTypePropertyId:
        v->vt = VT_I4;
        v->lVal = role_to_uia_control_type(info.role);
        return S_OK;
    case UIA_NamePropertyId: {
        char stack_buf[512];
        size_t full_len = 0u;
        if (im_peer_compute_name(b->tree, prov->peer_id, stack_buf, sizeof(stack_buf), &full_len) != IM_PEER_OK) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        if (full_len < sizeof(stack_buf)) {
            return set_var_bstr(v, stack_buf, full_len);
        }
        char *heap_buf = (char *)uia_heap_alloc(full_len + 1u);
        if (!heap_buf) return E_OUTOFMEMORY;
        (void)im_peer_compute_name(b->tree, prov->peer_id, heap_buf, full_len + 1u, &full_len);
        HRESULT hr = set_var_bstr(v, heap_buf, full_len);
        uia_heap_free(heap_buf);
        return hr;
    }
    case UIA_AutomationIdPropertyId:
        if (info.automation_id && info.automation_id[0]) {
            return set_var_bstr(v, info.automation_id, im_uia_strlen(info.automation_id));
        }
        return S_OK;
    case UIA_ClassNamePropertyId:
        if (info.class_name && info.class_name[0]) {
            return set_var_bstr(v, info.class_name, im_uia_strlen(info.class_name));
        }
        return S_OK;
    case UIA_HelpTextPropertyId:
        if (info.help_text && info.help_text[0]) {
            return set_var_bstr(v, info.help_text, im_uia_strlen(info.help_text));
        }
        return S_OK;
    case UIA_ItemStatusPropertyId:
        if (info.item_status && info.item_status[0]) {
            return set_var_bstr(v, info.item_status, im_uia_strlen(info.item_status));
        }
        return S_OK;
    case UIA_ItemTypePropertyId:
        if (info.item_type && info.item_type[0]) {
            return set_var_bstr(v, info.item_type, im_uia_strlen(info.item_type));
        }
        return S_OK;
    case UIA_AcceleratorKeyPropertyId:
        if (info.accelerator_key && info.accelerator_key[0]) {
            return set_var_bstr(v, info.accelerator_key, im_uia_strlen(info.accelerator_key));
        }
        return S_OK;
    case UIA_AccessKeyPropertyId:
        if (info.access_key && info.access_key[0]) {
            return set_var_bstr(v, info.access_key, im_uia_strlen(info.access_key));
        }
        return S_OK;
    case UIA_IsEnabledPropertyId:
        v->vt = VT_BOOL;
        v->boolVal = (info.effective_state_flags & IM_PEER_STATE_ENABLED) ? VARIANT_TRUE : VARIANT_FALSE;
        return S_OK;
    case UIA_HasKeyboardFocusPropertyId:
        v->vt = VT_BOOL;
        v->boolVal = (info.effective_state_flags & IM_PEER_STATE_FOCUSED) ? VARIANT_TRUE : VARIANT_FALSE;
        return S_OK;
    case UIA_IsKeyboardFocusablePropertyId:
        v->vt = VT_BOOL;
        v->boolVal = (info.effective_state_flags & IM_PEER_STATE_KEYBOARD_FOCUSABLE) ? VARIANT_TRUE : VARIANT_FALSE;
        return S_OK;
    case UIA_IsOffscreenPropertyId:
        v->vt = VT_BOOL;
        v->boolVal = (info.effective_state_flags & IM_PEER_STATE_OFFSCREEN) ? VARIANT_TRUE : VARIANT_FALSE;
        return S_OK;
    case UIA_IsPasswordPropertyId:
        v->vt = VT_BOOL;
        v->boolVal = (info.effective_state_flags & IM_PEER_STATE_PASSWORD) ? VARIANT_TRUE : VARIANT_FALSE;
        return S_OK;
    case UIA_IsRequiredForFormPropertyId:
        v->vt = VT_BOOL;
        v->boolVal = (info.effective_state_flags & IM_PEER_STATE_REQUIRED) ? VARIANT_TRUE : VARIANT_FALSE;
        return S_OK;
    case UIA_IsControlElementPropertyId:
        v->vt = VT_BOOL;
        v->boolVal = (info.state_flags & IM_PEER_STATE_CONTROL_ELEMENT) ? VARIANT_TRUE : VARIANT_FALSE;
        return S_OK;
    case UIA_IsContentElementPropertyId:
        v->vt = VT_BOOL;
        v->boolVal = (info.state_flags & IM_PEER_STATE_CONTENT_ELEMENT) ? VARIANT_TRUE : VARIANT_FALSE;
        return S_OK;
    case UIA_ProcessIdPropertyId:
        /* Supplied automatically by the HWND HostRawElementProvider. */
        return S_OK;
    case UIA_NativeWindowHandlePropertyId:
        if (prov->is_root && b->hwnd) {
            v->vt = VT_I4;
            v->lVal = (LONG)(intptr_t)b->hwnd;
        }
        return S_OK;
    case UIA_PositionInSetPropertyId:
        if (info.position_in_set != IM_PEER_UNSET_INT) {
            v->vt = VT_I4;
            v->lVal = (LONG)info.position_in_set;
        }
        return S_OK;
    case UIA_SizeOfSetPropertyId:
        if (info.size_of_set != IM_PEER_UNSET_INT) {
            v->vt = VT_I4;
            v->lVal = (LONG)info.size_of_set;
        }
        return S_OK;
    case UIA_LevelPropertyId:
        if (info.level != IM_PEER_UNSET_INT) {
            v->vt = VT_I4;
            v->lVal = (LONG)info.level;
        }
        return S_OK;
    case UIA_LiveSettingPropertyId:
        v->vt = VT_I4;
        v->lVal = (LONG)info.live_setting;
        return S_OK;
    case UIA_HeadingLevelPropertyId:
        v->vt = VT_I4;
        v->lVal = (LONG)im_uia_heading_to_uia(info.heading_level);
        return S_OK;
    case UIA_LandmarkTypePropertyId:
        if (info.landmark != IM_LANDMARK_NONE) {
            long lm = im_uia_landmark_to_uia(info.landmark);
            if (lm != 0L) {
                v->vt = VT_I4;
                v->lVal = (LONG)lm;
            }
        }
        return S_OK;
    case UIA_LocalizedLandmarkTypePropertyId:
        if (info.localized_landmark && info.localized_landmark[0]) {
            return set_var_bstr(v, info.localized_landmark, im_uia_strlen(info.localized_landmark));
        }
        return S_OK;
    case UIA_LabeledByPropertyId:
        if (info.labeled_by != IM_PEER_NONE && im_peer_is_alive(b->tree, info.labeled_by)) {
            im_uia_provider *lp = im_uia_provider_create(b, info.labeled_by, info.labeled_by == b->tree->root);
            if (!lp) return E_OUTOFMEMORY;
            v->vt = VT_UNKNOWN;
            v->punkVal = (IUnknown *)&lp->simple;
        }
        return S_OK;
    default:
        return S_OK;
    }
}

static HRESULT STDMETHODCALLTYPE simple_get_property(IRawElementProviderSimple *self, PROPERTYID prop_id, VARIANT *out_val) {
    if (!out_val) return E_POINTER;
    out_val->vt = VT_EMPTY;
    get_prop_arg arg = { prop_id, out_val };
    return im_uia_run_on_ui_thread((im_uia_provider *)self, ui_get_property, &arg);
}

static HRESULT STDMETHODCALLTYPE simple_get_host(IRawElementProviderSimple *self, IRawElementProviderSimple **out_host) {
    if (!out_host) return E_POINTER;
    *out_host = NULL;
    im_uia_provider *prov = (im_uia_provider *)self;
    if (!prov || !prov->bridge) return UIA_E_ELEMENTNOTAVAILABLE;
    HRESULT ahr = im_uia_run_on_ui_thread(prov, ui_simple_check_alive, NULL);
    if (FAILED(ahr)) return ahr;
    if (!prov->is_root) return S_OK;
    AcquireSRWLockExclusive(&prov->bridge->lock);
    bool alive = prov->bridge->alive;
    HWND hwnd = prov->bridge->hwnd;
    ReleaseSRWLockExclusive(&prov->bridge->lock);
    if (!alive || !hwnd) return UIA_E_ELEMENTNOTAVAILABLE;
    const im_uia_api *api = im_uia_get_api();
    if (!api || !api->ok) return E_FAIL;
    return api->host_from_hwnd(hwnd, out_host);
}

static const IRawElementProviderSimpleVtbl g_im_uia_simple_vtbl = {
    simple_qi,
    simple_addref,
    simple_release,
    simple_get_options,
    simple_get_pattern,
    simple_get_property,
    simple_get_host
};

im_uia_provider *im_uia_provider_create(im_uia_bridge *bridge, im_peer_id peer_id, bool is_root) {
    if (!bridge || peer_id == IM_PEER_NONE) return NULL;
    im_uia_provider *p = (im_uia_provider *)uia_heap_alloc(sizeof(im_uia_provider));
    if (!p) return NULL;
    p->simple.lpVtbl = (IRawElementProviderSimpleVtbl *)&g_im_uia_simple_vtbl;
    p->fragment.lpVtbl = (IRawElementProviderFragmentVtbl *)&g_im_uia_fragment_vtbl;
    p->fragment_root.lpVtbl = (IRawElementProviderFragmentRootVtbl *)&g_im_uia_fragment_root_vtbl;
    im_uia_init_pattern_vtables(p);
    p->refcount = 1;
    p->bridge = bridge;
    p->peer_id = peer_id;
    p->is_root = is_root;
    im_uia_bridge_addref(bridge);

    AcquireSRWLockExclusive(&bridge->lock);
    p->next = bridge->providers_head;
    if (bridge->providers_head) bridge->providers_head->prev = p;
    bridge->providers_head = p;
    bridge->live_providers++;
    ReleaseSRWLockExclusive(&bridge->lock);
    return p;
}

/* --- Window hooks installed on im_window_state by im_uia_attach --- */

static LRESULT uia_hook_getobject(void *ctx, HWND hwnd, WPARAM wparam, LPARAM lparam, bool *out_handled) {
    if (out_handled) *out_handled = false;
    im_uia_bridge *b = (im_uia_bridge *)ctx;
    if (!b || (LONG)lparam != (LONG)UiaRootObjectId) return 0;

    AcquireSRWLockExclusive(&b->lock);
    bool alive = b->alive && b->tree != NULL;
    im_peer_id root_id = (alive && b->tree) ? b->tree->root : IM_PEER_NONE;
    ReleaseSRWLockExclusive(&b->lock);
    if (!alive || root_id == IM_PEER_NONE) return 0;

    const im_uia_api *api = im_uia_get_api();
    if (!api || !api->ok) return 0;

    im_uia_provider *root = im_uia_provider_create(b, root_id, true);
    if (!root) return 0;

    AcquireSRWLockExclusive(&b->lock);
    b->activated = true;
    ReleaseSRWLockExclusive(&b->lock);

    LRESULT lr = api->return_raw(hwnd, wparam, lparam, &root->simple);
    im_uia_prov_release(root);
    if (out_handled) *out_handled = true;
    return lr;
}

static LRESULT uia_hook_dispatch(void *ctx, HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    (void)hwnd;
    im_uia_bridge *b = (im_uia_bridge *)ctx;
    if (!b) return 0;
    if (msg == IM_MSG_UIA_CALL) {
        uint64_t tok = (uint64_t)(uintptr_t)wparam | (((uint64_t)(uintptr_t)lparam) << 32);
        return uia_execute_pending_req(b, tok) ? 1 : 0;
    }
    if (msg == IM_MSG_UIA_INVOKE) {
        uint64_t tok = (uint64_t)(uintptr_t)wparam | (((uint64_t)(uintptr_t)lparam) << 32);
        im_uia_dispatch_async_invoke(b, tok);
        return 1;
    }
    if (msg == IM_MSG_UIA_DEFERRED_DISCONNECT) {
        return 1;
    }
    return 0;
}

static void uia_disconnect_bridge(im_uia_bridge *b) {
    if (!b) return;
    AcquireSRWLockExclusive(&b->lock);
    bool was_activated = b->activated;
    HWND hwnd = b->hwnd;
    im_peer_tree *tree = b->tree;
    uint64_t listener_id = b->listener_id;
    b->alive = false;
    b->epoch++;
    b->tree = NULL;
    b->listener_id = 0u;
    b->window = NULL;
    b->hwnd = NULL;

    /* Snapshot live providers using non-resurrecting try_addref so a concurrent final release
       that already hit refcount==0 can never be resurrected into the disconnect snapshot. */
    uint32_t count = b->live_providers;
    im_uia_provider **snap = NULL;
    uint32_t snap_n = 0u;
    if (count > 0u) {
        snap = (im_uia_provider **)uia_heap_alloc((size_t)count * sizeof(im_uia_provider *));
        if (snap) {
            for (im_uia_provider *p = b->providers_head; p && snap_n < count; p = p->next) {
                if (!p->disconnected && im_uia_prov_try_addref(p)) {
                    p->disconnected = true;
                    snap[snap_n++] = p;
                }
            }
        }
    }
    ReleaseSRWLockExclusive(&b->lock);

    if (tree && listener_id != 0u) {
        (void)im_peer_remove_listener(tree, listener_id);
    }
    im_uia_drain_queued_invokes(b);

    if (was_activated) {
        const im_uia_api *api = im_uia_get_api();
        if (api && api->ok) {
            if (hwnd) {
                (void)api->return_raw(hwnd, 0, 0, NULL);
            }
            for (uint32_t i = 0u; i < snap_n; i++) {
                HRESULT hr = S_OK;
#ifdef IM_UIA_TEST_HOOKS
                if (g_uia_hooks.force_disconnect_inputsync) {
                    hr = RPC_E_CANTCALLOUT_ININPUTSYNCCALL;
                } else
#endif
                {
                    hr = api->disconnect(&snap[i]->simple);
                }
                if (hr == RPC_E_CANTCALLOUT_ININPUTSYNCCALL) {
                    /* Transfer snap ref to module-global deferred worker that survives window teardown. */
                    uia_enqueue_deferred_disconnect(snap[i]);
                    snap[i] = NULL;
                }
            }
        }
    }
    if (snap) {
        for (uint32_t i = 0u; i < snap_n; i++) {
            if (snap[i]) im_uia_prov_release(snap[i]);
        }
        uia_heap_free(snap);
    }
}

static void uia_hook_detach(void *ctx) {
    im_uia_bridge *b = (im_uia_bridge *)ctx;
    if (!b) return;
    uia_disconnect_bridge(b);
    im_uia_bridge_release(b);
}

/* --- Public API --- */

bool im_uia_attach(struct im_window *window, struct im_peer_tree *tree) {
    if (!window || !window->state || !tree || window->state->closing || !window->state->native) {
        return false;
    }
    /* Detach any prior bridge cleanly before attaching a new/replacement tree. */
    if (window->state->uia_ctx) {
        im_uia_detach(window);
    }
    im_uia_bridge *b = (im_uia_bridge *)uia_heap_alloc(sizeof(im_uia_bridge));
    if (!b) return false;
    b->refcount = 1;
    /* b->lock is zero-initialized by HEAP_ZERO_MEMORY (SRWLOCK_INIT). */
    b->alive = true;
    b->activated = false;
    b->epoch = 1u;
    b->window_instance_id = window->state->instance_id;
    b->ui_thread_id = GetCurrentThreadId();
    b->hwnd = window->state->native;
    b->window = window;
    b->tree = tree;

    uint64_t lid = 0u;
    if (im_peer_add_listener(tree, im_uia_peer_listener, b, &lid) != IM_PEER_OK) {
        im_uia_bridge_release(b);
        return false;
    }
    b->listener_id = lid;
    window->state->uia_ctx = b;
    window->state->uia_getobject_fn = uia_hook_getobject;
    window->state->uia_dispatch_fn = uia_hook_dispatch;
    window->state->uia_detach_fn = uia_hook_detach;
    return true;
}

void im_uia_detach(struct im_window *window) {
    if (!window || !window->state || !window->state->uia_detach_fn) return;
    void (*fn)(void *) = window->state->uia_detach_fn;
    void *ctx = window->state->uia_ctx;
    window->state->uia_getobject_fn = NULL;
    window->state->uia_dispatch_fn = NULL;
    window->state->uia_detach_fn = NULL;
    window->state->uia_ctx = NULL;
    fn(ctx);
}

void im_uia_set_focus_callback(struct im_window *window, im_uia_focus_request_fn fn, IM_CONTEXT void *ctx) {
    if (!window || !window->state || !window->state->uia_ctx) return;
    im_uia_bridge *b = (im_uia_bridge *)window->state->uia_ctx;
    AcquireSRWLockExclusive(&b->lock);
    b->focus_fn = fn;
    b->focus_ctx = ctx;
    ReleaseSRWLockExclusive(&b->lock);
}

bool im_uia_is_active(const struct im_window *window) {
    if (!window || !window->state || !window->state->uia_ctx) return false;
    im_uia_bridge *b = (im_uia_bridge *)window->state->uia_ctx;
    AcquireSRWLockExclusive(&b->lock);
    bool act = b->activated;
    ReleaseSRWLockExclusive(&b->lock);
    return act;
}

uint32_t im_uia_provider_count(const struct im_window *window) {
    if (!window || !window->state || !window->state->uia_ctx) return 0u;
    im_uia_bridge *b = (im_uia_bridge *)window->state->uia_ctx;
    AcquireSRWLockExclusive(&b->lock);
    uint32_t n = b->live_providers;
    ReleaseSRWLockExclusive(&b->lock);
    return n;
}

void im_uia_disconnect_window(struct im_window *window) {
    im_uia_detach(window);
}
