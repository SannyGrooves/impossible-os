/* Impossible SDK: Windows UI Automation 19 pattern providers in C over ui/peer.h. Tier 1. */
#include "uia_internal.h"
#include <math.h>
#include <stddef.h>
#include <string.h>

#define DEFINE_PAT_IUNK(prefix, iface_type, field) \
static im_uia_provider *prefix##_to_prov(iface_type *self) { \
    return (im_uia_provider *)((char *)self - offsetof(im_uia_provider, field)); \
} \
static HRESULT STDMETHODCALLTYPE prefix##_qi(iface_type *self, REFIID riid, void **ppv) { \
    return im_uia_prov_qi(prefix##_to_prov(self), riid, ppv); \
} \
static ULONG STDMETHODCALLTYPE prefix##_addref(iface_type *self) { \
    return im_uia_prov_addref(prefix##_to_prov(self)); \
} \
static ULONG STDMETHODCALLTYPE prefix##_release(iface_type *self) { \
    return im_uia_prov_release(prefix##_to_prov(self)); \
}

static void *pat_alloc(size_t n) {
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1u);
}

static void pat_free(void *p) {
    if (p) HeapFree(GetProcessHeap(), 0, p);
}

/* --- 1. IInvokeProvider (asynchronous via PostMessageW with rollback and detach drain) --- */
DEFINE_PAT_IUNK(inv, IInvokeProvider, p_invoke)

static HRESULT ui_invoke_validate(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    (void)raw;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    im_peer_info info;
    im_peer_result r = im_peer_get_info(b->tree, prov->peer_id, &info);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    if ((info.pattern_mask & IM_PAT_INVOKE) == 0u) return UIA_E_INVALIDOPERATION;
    if ((info.effective_state_flags & IM_PEER_STATE_ENABLED) == 0u) return UIA_E_ELEMENTNOTENABLED;
    return S_OK;
}

HRESULT im_uia_queue_async_invoke(im_uia_provider *prov) {
    if (!prov || !prov->bridge) return UIA_E_ELEMENTNOTAVAILABLE;
    /* Validate target eligibility synchronously before returning S_OK. */
    HRESULT vhr = im_uia_run_on_ui_thread(prov, ui_invoke_validate, NULL);
    if (FAILED(vhr)) return vhr;

    im_uia_bridge *b = prov->bridge;
    im_uia_invoke_node *node = (im_uia_invoke_node *)pat_alloc(sizeof(im_uia_invoke_node));
    if (!node) return E_OUTOFMEMORY;

    AcquireSRWLockExclusive(&b->lock);
    if (!b->alive || !b->hwnd) {
        ReleaseSRWLockExclusive(&b->lock);
        pat_free(node);
        return UIA_E_ELEMENTNOTAVAILABLE;
    }
    uint64_t tok = ++b->next_req_token;
    if (tok == 0u) tok = ++b->next_req_token;
    HWND hwnd = b->hwnd;
    node->token = tok;
    node->bridge = b;
    node->peer_id = prov->peer_id;
    node->epoch = b->epoch;
    node->next = b->invoke_head;
    b->invoke_head = node;
    im_uia_bridge_addref(b);
    ReleaseSRWLockExclusive(&b->lock);

    BOOL posted = TRUE;
#ifdef IM_UIA_TEST_HOOKS
    /* Allow deterministic PostMessageW failure injection. */
    extern void im_uia_test_check_post_invoke(BOOL *out_ok);
    im_uia_test_check_post_invoke(&posted);
#endif
    if (posted) {
        posted = PostMessageW(hwnd, IM_MSG_UIA_INVOKE, (WPARAM)(uintptr_t)tok, (LPARAM)(uintptr_t)(tok >> 32));
    }
    if (!posted) {
        DWORD err = GetLastError();
        /* Roll back node and bridge ref cleanly on PostMessageW failure. */
        AcquireSRWLockExclusive(&b->lock);
        im_uia_invoke_node **pp = &b->invoke_head;
        bool unlinked = false;
        while (*pp) {
            if (*pp == node) {
                *pp = node->next;
                unlinked = true;
                break;
            }
            pp = &(*pp)->next;
        }
        ReleaseSRWLockExclusive(&b->lock);
        if (unlinked) {
            pat_free(node);
            im_uia_bridge_release(b);
        }
        return err ? HRESULT_FROM_WIN32(err) : E_FAIL;
    }
    return S_OK;
}

void im_uia_dispatch_async_invoke(im_uia_bridge *b, uint64_t token) {
    if (!b || token == 0u) return;
    AcquireSRWLockExclusive(&b->lock);
    im_uia_invoke_node **pp = &b->invoke_head;
    im_uia_invoke_node *found = NULL;
    while (*pp) {
        if ((*pp)->token == token) {
            found = *pp;
            *pp = found->next;
            break;
        }
        pp = &(*pp)->next;
    }
    bool run = (found != NULL && b->alive && b->tree != NULL && found->epoch == b->epoch);
    im_peer_tree *tree = run ? b->tree : NULL;
    im_peer_id pid = found ? found->peer_id : IM_PEER_NONE;
    ReleaseSRWLockExclusive(&b->lock);

    if (!found) return;
    if (run && tree && im_peer_is_alive(tree, pid)) {
        (void)im_peer_invoke(tree, pid);
    }
    pat_free(found);
    im_uia_bridge_release(b);
}

void im_uia_drain_queued_invokes(im_uia_bridge *b) {
    if (!b) return;
    for (;;) {
        AcquireSRWLockExclusive(&b->lock);
        im_uia_invoke_node *node = b->invoke_head;
        if (node) b->invoke_head = node->next;
        ReleaseSRWLockExclusive(&b->lock);
        if (!node) break;
        pat_free(node);
        im_uia_bridge_release(b);
    }
}

static HRESULT STDMETHODCALLTYPE inv_invoke(IInvokeProvider *self) {
    return im_uia_queue_async_invoke(inv_to_prov(self));
}

static const IInvokeProviderVtbl g_inv_vtbl = {
    inv_qi, inv_addref, inv_release, inv_invoke
};

/* --- 2. IToggleProvider --- */
DEFINE_PAT_IUNK(tog, IToggleProvider, p_toggle)

static HRESULT ui_tog_toggle(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    (void)raw;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    return im_uia_peer_result_to_hr(im_peer_toggle(b->tree, prov->peer_id));
}
static HRESULT STDMETHODCALLTYPE tog_toggle(IToggleProvider *self) {
    return im_uia_run_on_ui_thread(tog_to_prov(self), ui_tog_toggle, NULL);
}

static HRESULT ui_tog_state(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    enum ToggleState *out = (enum ToggleState *)raw;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    im_peer_toggle_state st = IM_TOGGLE_STATE_OFF;
    im_peer_result r = im_peer_get_toggle_state(b->tree, prov->peer_id, &st);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    *out = (enum ToggleState)st;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE tog_get_state(IToggleProvider *self, enum ToggleState *out) {
    if (!out) return E_POINTER;
    *out = ToggleState_Off;
    return im_uia_run_on_ui_thread(tog_to_prov(self), ui_tog_state, out);
}

static const IToggleProviderVtbl g_tog_vtbl = {
    tog_qi, tog_addref, tog_release, tog_toggle, tog_get_state
};

/* --- 3. IValueProvider (refuses password reads) --- */
DEFINE_PAT_IUNK(val, IValueProvider, p_value)

typedef struct set_val_arg { const char *utf8; size_t len; } set_val_arg;

static HRESULT ui_val_set(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    set_val_arg *a = (set_val_arg *)raw;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    return im_uia_peer_result_to_hr(im_peer_set_value(b->tree, prov->peer_id, a->utf8, a->len));
}
static HRESULT STDMETHODCALLTYPE val_set_value(IValueProvider *self, LPCWSTR ws) {
    if (!ws) return E_INVALIDARG;
    size_t len = 0u;
    char *u8 = im_uia_bstr_to_utf8(ws, &len);
    if (!u8) return E_OUTOFMEMORY;
    set_val_arg arg = { u8, len };
    HRESULT hr = im_uia_run_on_ui_thread(val_to_prov(self), ui_val_set, &arg);
    pat_free(u8);
    return hr;
}

static HRESULT ui_val_get(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    BSTR *out = (BSTR *)raw;
    *out = NULL;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    im_peer_info info;
    im_peer_result ir = im_peer_get_info(b->tree, prov->peer_id, &info);
    if (ir != IM_PEER_OK) return im_uia_peer_result_to_hr(ir);
    if ((info.effective_state_flags & IM_PEER_STATE_PASSWORD) != 0u) {
        return E_ACCESSDENIED; /* Protected password content must never be disclosed. */
    }
    char sbuf[512];
    size_t full_len = 0u;
    im_peer_result r = im_peer_get_value(b->tree, prov->peer_id, sbuf, sizeof(sbuf), &full_len);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    if (full_len < sizeof(sbuf)) {
        *out = im_uia_utf8_to_bstr(sbuf, full_len);
        return *out ? S_OK : E_OUTOFMEMORY;
    }
    char *hbuf = (char *)pat_alloc(full_len + 1u);
    if (!hbuf) return E_OUTOFMEMORY;
    (void)im_peer_get_value(b->tree, prov->peer_id, hbuf, full_len + 1u, &full_len);
    *out = im_uia_utf8_to_bstr(hbuf, full_len);
    pat_free(hbuf);
    return *out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT STDMETHODCALLTYPE val_get_value(IValueProvider *self, BSTR *out) {
    if (!out) return E_POINTER;
    *out = NULL;
    return im_uia_run_on_ui_thread(val_to_prov(self), ui_val_get, out);
}

static HRESULT ui_val_ro(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    BOOL *out = (BOOL *)raw;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    bool ro = false;
    im_peer_result r = im_peer_value_is_readonly(b->tree, prov->peer_id, &ro);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    *out = ro ? TRUE : FALSE;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE val_get_ro(IValueProvider *self, BOOL *out) {
    if (!out) return E_POINTER;
    *out = FALSE;
    return im_uia_run_on_ui_thread(val_to_prov(self), ui_val_ro, out);
}

static const IValueProviderVtbl g_val_vtbl = {
    val_qi, val_addref, val_release, val_set_value, val_get_value, val_get_ro
};

/* --- 4. IRangeValueProvider --- */
DEFINE_PAT_IUNK(rng, IRangeValueProvider, p_range)

static HRESULT ui_rng_set(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    im_fixed fx = *(const im_fixed *)raw;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    return im_uia_peer_result_to_hr(im_peer_range_set_value(b->tree, prov->peer_id, fx));
}
static HRESULT STDMETHODCALLTYPE rng_set(IRangeValueProvider *self, double v) {
    im_fixed fx = 0;
    if (!im_uia_double_to_fixed(v, &fx)) return E_INVALIDARG;
    return im_uia_run_on_ui_thread(rng_to_prov(self), ui_rng_set, &fx);
}

static HRESULT ui_rng_info(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    im_peer_range_info *out = (im_peer_range_info *)raw;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    return im_uia_peer_result_to_hr(im_peer_range_get(b->tree, prov->peer_id, out));
}
static HRESULT STDMETHODCALLTYPE rng_get_val(IRangeValueProvider *self, double *out) {
    if (!out) return E_POINTER;
    *out = 0.0;
    im_peer_range_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(rng_to_prov(self), ui_rng_info, &info);
    if (SUCCEEDED(hr)) *out = im_uia_fixed_to_double(info.value);
    return hr;
}
static HRESULT STDMETHODCALLTYPE rng_get_ro(IRangeValueProvider *self, BOOL *out) {
    if (!out) return E_POINTER;
    *out = FALSE;
    im_peer_range_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(rng_to_prov(self), ui_rng_info, &info);
    if (SUCCEEDED(hr)) *out = info.is_read_only ? TRUE : FALSE;
    return hr;
}
static HRESULT STDMETHODCALLTYPE rng_get_max(IRangeValueProvider *self, double *out) {
    if (!out) return E_POINTER;
    *out = 0.0;
    im_peer_range_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(rng_to_prov(self), ui_rng_info, &info);
    if (SUCCEEDED(hr)) *out = im_uia_fixed_to_double(info.maximum);
    return hr;
}
static HRESULT STDMETHODCALLTYPE rng_get_min(IRangeValueProvider *self, double *out) {
    if (!out) return E_POINTER;
    *out = 0.0;
    im_peer_range_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(rng_to_prov(self), ui_rng_info, &info);
    if (SUCCEEDED(hr)) *out = im_uia_fixed_to_double(info.minimum);
    return hr;
}
static HRESULT STDMETHODCALLTYPE rng_get_large(IRangeValueProvider *self, double *out) {
    if (!out) return E_POINTER;
    *out = 0.0;
    im_peer_range_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(rng_to_prov(self), ui_rng_info, &info);
    if (SUCCEEDED(hr)) *out = im_uia_fixed_to_double(info.large_change);
    return hr;
}
static HRESULT STDMETHODCALLTYPE rng_get_small(IRangeValueProvider *self, double *out) {
    if (!out) return E_POINTER;
    *out = 0.0;
    im_peer_range_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(rng_to_prov(self), ui_rng_info, &info);
    if (SUCCEEDED(hr)) *out = im_uia_fixed_to_double(info.small_change);
    return hr;
}

static const IRangeValueProviderVtbl g_rng_vtbl = {
    rng_qi, rng_addref, rng_release, rng_set, rng_get_val, rng_get_ro,
    rng_get_max, rng_get_min, rng_get_large, rng_get_small
};

/* --- 5. IExpandCollapseProvider --- */
DEFINE_PAT_IUNK(expc, IExpandCollapseProvider, p_expand)

static HRESULT ui_expc_expand(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    (void)raw;
    return b->tree ? im_uia_peer_result_to_hr(im_peer_expand(b->tree, prov->peer_id)) : UIA_E_ELEMENTNOTAVAILABLE;
}
static HRESULT ui_expc_collapse(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    (void)raw;
    return b->tree ? im_uia_peer_result_to_hr(im_peer_collapse(b->tree, prov->peer_id)) : UIA_E_ELEMENTNOTAVAILABLE;
}
static HRESULT ui_expc_state(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    enum ExpandCollapseState *out = (enum ExpandCollapseState *)raw;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    im_peer_expand_state st = IM_EXPAND_COLLAPSED;
    im_peer_result r = im_peer_get_expand_state(b->tree, prov->peer_id, &st);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    *out = (enum ExpandCollapseState)st;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE expc_expand(IExpandCollapseProvider *self) {
    return im_uia_run_on_ui_thread(expc_to_prov(self), ui_expc_expand, NULL);
}
static HRESULT STDMETHODCALLTYPE expc_collapse(IExpandCollapseProvider *self) {
    return im_uia_run_on_ui_thread(expc_to_prov(self), ui_expc_collapse, NULL);
}
static HRESULT STDMETHODCALLTYPE expc_state(IExpandCollapseProvider *self, enum ExpandCollapseState *out) {
    if (!out) return E_POINTER;
    *out = ExpandCollapseState_Collapsed;
    return im_uia_run_on_ui_thread(expc_to_prov(self), ui_expc_state, out);
}

static const IExpandCollapseProviderVtbl g_expc_vtbl = {
    expc_qi, expc_addref, expc_release, expc_expand, expc_collapse, expc_state
};

/* --- 6. ISelectionProvider --- */
DEFINE_PAT_IUNK(sel, ISelectionProvider, p_selection)

static HRESULT ui_sel_get_items(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    SAFEARRAY **out = (SAFEARRAY **)raw;
    *out = NULL;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    uint32_t total = 0u;
    im_peer_result r = im_peer_selection_get_items(b->tree, prov->peer_id, NULL, 0u, &total);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    im_peer_id *ids = NULL;
    if (total > 0u) {
        ids = (im_peer_id *)pat_alloc((size_t)total * sizeof(im_peer_id));
        if (!ids) return E_OUTOFMEMORY;
        uint32_t got = 0u;
        r = im_peer_selection_get_items(b->tree, prov->peer_id, ids, total, &got);
        if (r != IM_PEER_OK) { pat_free(ids); return im_uia_peer_result_to_hr(r); }
        total = (got < total) ? got : total;
    }
    *out = im_uia_make_provider_array(b, ids, total);
    pat_free(ids);
    return *out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT ui_sel_info(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    im_peer_selection_info *out = (im_peer_selection_info *)raw;
    return b->tree ? im_uia_peer_result_to_hr(im_peer_selection_get(b->tree, prov->peer_id, out)) : UIA_E_ELEMENTNOTAVAILABLE;
}
static HRESULT STDMETHODCALLTYPE sel_get_selection(ISelectionProvider *self, SAFEARRAY **out) {
    if (!out) return E_POINTER;
    *out = NULL;
    return im_uia_run_on_ui_thread(sel_to_prov(self), ui_sel_get_items, out);
}
static HRESULT STDMETHODCALLTYPE sel_can_multi(ISelectionProvider *self, BOOL *out) {
    if (!out) return E_POINTER;
    *out = FALSE;
    im_peer_selection_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(sel_to_prov(self), ui_sel_info, &info);
    if (SUCCEEDED(hr)) *out = info.can_select_multiple ? TRUE : FALSE;
    return hr;
}
static HRESULT STDMETHODCALLTYPE sel_is_req(ISelectionProvider *self, BOOL *out) {
    if (!out) return E_POINTER;
    *out = FALSE;
    im_peer_selection_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(sel_to_prov(self), ui_sel_info, &info);
    if (SUCCEEDED(hr)) *out = info.is_selection_required ? TRUE : FALSE;
    return hr;
}

static const ISelectionProviderVtbl g_sel_vtbl = {
    sel_qi, sel_addref, sel_release, sel_get_selection, sel_can_multi, sel_is_req
};

/* --- 7. ISelectionItemProvider --- */
DEFINE_PAT_IUNK(seli, ISelectionItemProvider, p_sel_item)

static HRESULT ui_seli_select(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    (void)raw;
    return b->tree ? im_uia_peer_result_to_hr(im_peer_selection_item_select(b->tree, prov->peer_id)) : UIA_E_ELEMENTNOTAVAILABLE;
}
static HRESULT ui_seli_add(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    (void)raw;
    return b->tree ? im_uia_peer_result_to_hr(im_peer_selection_item_add(b->tree, prov->peer_id)) : UIA_E_ELEMENTNOTAVAILABLE;
}
static HRESULT ui_seli_rem(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    (void)raw;
    return b->tree ? im_uia_peer_result_to_hr(im_peer_selection_item_remove(b->tree, prov->peer_id)) : UIA_E_ELEMENTNOTAVAILABLE;
}
typedef struct seli_q_arg { bool sel; im_peer_id cont; IRawElementProviderSimple **out_cont; } seli_q_arg;
static HRESULT ui_seli_query(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    seli_q_arg *a = (seli_q_arg *)raw;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    im_peer_result r = im_peer_selection_item_is_selected(b->tree, prov->peer_id, &a->sel, &a->cont);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    if (a->out_cont) {
        *a->out_cont = NULL;
        if (a->cont != IM_PEER_NONE && im_peer_is_alive(b->tree, a->cont)) {
            im_uia_provider *cp = im_uia_provider_create(b, a->cont, a->cont == b->tree->root);
            if (!cp) return E_OUTOFMEMORY;
            *a->out_cont = &cp->simple;
        }
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE seli_select(ISelectionItemProvider *self) {
    return im_uia_run_on_ui_thread(seli_to_prov(self), ui_seli_select, NULL);
}
static HRESULT STDMETHODCALLTYPE seli_add(ISelectionItemProvider *self) {
    return im_uia_run_on_ui_thread(seli_to_prov(self), ui_seli_add, NULL);
}
static HRESULT STDMETHODCALLTYPE seli_rem(ISelectionItemProvider *self) {
    return im_uia_run_on_ui_thread(seli_to_prov(self), ui_seli_rem, NULL);
}
static HRESULT STDMETHODCALLTYPE seli_is_sel(ISelectionItemProvider *self, BOOL *out) {
    if (!out) return E_POINTER;
    *out = FALSE;
    seli_q_arg arg = { false, IM_PEER_NONE, NULL };
    HRESULT hr = im_uia_run_on_ui_thread(seli_to_prov(self), ui_seli_query, &arg);
    if (SUCCEEDED(hr)) *out = arg.sel ? TRUE : FALSE;
    return hr;
}
static HRESULT STDMETHODCALLTYPE seli_container(ISelectionItemProvider *self, IRawElementProviderSimple **out) {
    if (!out) return E_POINTER;
    *out = NULL;
    seli_q_arg arg = { false, IM_PEER_NONE, out };
    return im_uia_run_on_ui_thread(seli_to_prov(self), ui_seli_query, &arg);
}

static const ISelectionItemProviderVtbl g_seli_vtbl = {
    seli_qi, seli_addref, seli_release, seli_select, seli_add, seli_rem, seli_is_sel, seli_container
};

/* --- 8. IScrollProvider --- */
DEFINE_PAT_IUNK(scr, IScrollProvider, p_scroll)

typedef struct scr_arg { enum ScrollAmount h, v; } scr_arg;
static HRESULT ui_scr_scroll(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    scr_arg *a = (scr_arg *)raw;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    return im_uia_peer_result_to_hr(im_peer_scroll(b->tree, prov->peer_id,
                                                   (im_peer_scroll_amount)a->h, (im_peer_scroll_amount)a->v));
}
static HRESULT STDMETHODCALLTYPE scr_scroll(IScrollProvider *self, enum ScrollAmount h, enum ScrollAmount v) {
    scr_arg arg = { h, v };
    return im_uia_run_on_ui_thread(scr_to_prov(self), ui_scr_scroll, &arg);
}

typedef struct scr_pct_arg { im_fixed h, v; } scr_pct_arg;
static HRESULT ui_scr_set_pct(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    scr_pct_arg *a = (scr_pct_arg *)raw;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    return im_uia_peer_result_to_hr(im_peer_scroll_set_percent(b->tree, prov->peer_id, a->h, a->v));
}
static bool scroll_double_to_fixed(double d, im_fixed *out) {
    if (!isfinite(d)) return false;
    if (d == UIA_ScrollPatternNoScroll) {
        *out = IM_FIXED_AUTO;
        return true;
    }
    if (d < 0.0 || d > 100.0) return false;
    return im_uia_double_to_fixed(d, out);
}
static HRESULT STDMETHODCALLTYPE scr_set_pct(IScrollProvider *self, double h, double v) {
    scr_pct_arg arg = { 0, 0 };
    if (!scroll_double_to_fixed(h, &arg.h) || !scroll_double_to_fixed(v, &arg.v)) return E_INVALIDARG;
    return im_uia_run_on_ui_thread(scr_to_prov(self), ui_scr_set_pct, &arg);
}

static HRESULT ui_scr_info(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    im_peer_scroll_info *out = (im_peer_scroll_info *)raw;
    return b->tree ? im_uia_peer_result_to_hr(im_peer_scroll_get(b->tree, prov->peer_id, out)) : UIA_E_ELEMENTNOTAVAILABLE;
}
static HRESULT STDMETHODCALLTYPE scr_get_hpct(IScrollProvider *self, double *out) {
    if (!out) return E_POINTER;
    *out = UIA_ScrollPatternNoScroll;
    im_peer_scroll_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(scr_to_prov(self), ui_scr_info, &info);
    if (SUCCEEDED(hr)) *out = info.horizontally_scrollable ? im_uia_fixed_to_double(info.horizontal_percent) : UIA_ScrollPatternNoScroll;
    return hr;
}
static HRESULT STDMETHODCALLTYPE scr_get_vpct(IScrollProvider *self, double *out) {
    if (!out) return E_POINTER;
    *out = UIA_ScrollPatternNoScroll;
    im_peer_scroll_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(scr_to_prov(self), ui_scr_info, &info);
    if (SUCCEEDED(hr)) *out = info.vertically_scrollable ? im_uia_fixed_to_double(info.vertical_percent) : UIA_ScrollPatternNoScroll;
    return hr;
}
static HRESULT STDMETHODCALLTYPE scr_get_hview(IScrollProvider *self, double *out) {
    if (!out) return E_POINTER;
    *out = 100.0;
    im_peer_scroll_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(scr_to_prov(self), ui_scr_info, &info);
    if (SUCCEEDED(hr)) *out = im_uia_fixed_to_double(info.horizontal_view_size);
    return hr;
}
static HRESULT STDMETHODCALLTYPE scr_get_vview(IScrollProvider *self, double *out) {
    if (!out) return E_POINTER;
    *out = 100.0;
    im_peer_scroll_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(scr_to_prov(self), ui_scr_info, &info);
    if (SUCCEEDED(hr)) *out = im_uia_fixed_to_double(info.vertical_view_size);
    return hr;
}
static HRESULT STDMETHODCALLTYPE scr_get_hable(IScrollProvider *self, BOOL *out) {
    if (!out) return E_POINTER;
    *out = FALSE;
    im_peer_scroll_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(scr_to_prov(self), ui_scr_info, &info);
    if (SUCCEEDED(hr)) *out = info.horizontally_scrollable ? TRUE : FALSE;
    return hr;
}
static HRESULT STDMETHODCALLTYPE scr_get_vable(IScrollProvider *self, BOOL *out) {
    if (!out) return E_POINTER;
    *out = FALSE;
    im_peer_scroll_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(scr_to_prov(self), ui_scr_info, &info);
    if (SUCCEEDED(hr)) *out = info.vertically_scrollable ? TRUE : FALSE;
    return hr;
}

static const IScrollProviderVtbl g_scr_vtbl = {
    scr_qi, scr_addref, scr_release, scr_scroll, scr_set_pct,
    scr_get_hpct, scr_get_vpct, scr_get_hview, scr_get_vview, scr_get_hable, scr_get_vable
};

/* --- 9. IScrollItemProvider --- */
DEFINE_PAT_IUNK(scri, IScrollItemProvider, p_scroll_item)

static HRESULT ui_scri_into_view(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    (void)raw;
    return b->tree ? im_uia_peer_result_to_hr(im_peer_scroll_into_view(b->tree, prov->peer_id)) : UIA_E_ELEMENTNOTAVAILABLE;
}
static HRESULT STDMETHODCALLTYPE scri_into_view(IScrollItemProvider *self) {
    return im_uia_run_on_ui_thread(scri_to_prov(self), ui_scri_into_view, NULL);
}

static const IScrollItemProviderVtbl g_scri_vtbl = {
    scri_qi, scri_addref, scri_release, scri_into_view
};

/* --- 10. IGridProvider --- */
DEFINE_PAT_IUNK(grd, IGridProvider, p_grid)

typedef struct grd_item_arg { int row, col; IRawElementProviderSimple **out; } grd_item_arg;
static HRESULT ui_grd_item(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    grd_item_arg *a = (grd_item_arg *)raw;
    *a->out = NULL;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    im_peer_id cell = IM_PEER_NONE;
    im_peer_result r = im_peer_grid_get_item(b->tree, prov->peer_id, a->row, a->col, &cell);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    if (cell == IM_PEER_NONE || !im_peer_is_alive(b->tree, cell)) return S_OK;
    im_uia_provider *cp = im_uia_provider_create(b, cell, cell == b->tree->root);
    if (!cp) return E_OUTOFMEMORY;
    *a->out = &cp->simple;
    return S_OK;
}
typedef struct grd_dims_arg { int32_t rows, cols; } grd_dims_arg;
static HRESULT ui_grd_dims(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    grd_dims_arg *a = (grd_dims_arg *)raw;
    return b->tree ? im_uia_peer_result_to_hr(im_peer_grid_get(b->tree, prov->peer_id, &a->rows, &a->cols)) : UIA_E_ELEMENTNOTAVAILABLE;
}
static HRESULT STDMETHODCALLTYPE grd_get_item(IGridProvider *self, int row, int col, IRawElementProviderSimple **out) {
    if (!out) return E_POINTER;
    *out = NULL;
    grd_item_arg arg = { row, col, out };
    return im_uia_run_on_ui_thread(grd_to_prov(self), ui_grd_item, &arg);
}
static HRESULT STDMETHODCALLTYPE grd_row_count(IGridProvider *self, int *out) {
    if (!out) return E_POINTER;
    *out = 0;
    grd_dims_arg a = { 0, 0 };
    HRESULT hr = im_uia_run_on_ui_thread(grd_to_prov(self), ui_grd_dims, &a);
    if (SUCCEEDED(hr)) *out = (int)a.rows;
    return hr;
}
static HRESULT STDMETHODCALLTYPE grd_col_count(IGridProvider *self, int *out) {
    if (!out) return E_POINTER;
    *out = 0;
    grd_dims_arg a = { 0, 0 };
    HRESULT hr = im_uia_run_on_ui_thread(grd_to_prov(self), ui_grd_dims, &a);
    if (SUCCEEDED(hr)) *out = (int)a.cols;
    return hr;
}

static const IGridProviderVtbl g_grd_vtbl = {
    grd_qi, grd_addref, grd_release, grd_get_item, grd_row_count, grd_col_count
};

/* --- 11. IGridItemProvider --- */
DEFINE_PAT_IUNK(grdi, IGridItemProvider, p_grid_item)

typedef struct grdi_arg { im_peer_grid_item_info info; IRawElementProviderSimple **out_grid; } grdi_arg;
static HRESULT ui_grdi_get(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    grdi_arg *a = (grdi_arg *)raw;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    im_peer_result r = im_peer_grid_item_get(b->tree, prov->peer_id, &a->info);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    if (a->out_grid) {
        *a->out_grid = NULL;
        if (a->info.containing_grid != IM_PEER_NONE && im_peer_is_alive(b->tree, a->info.containing_grid)) {
            im_uia_provider *gp = im_uia_provider_create(b, a->info.containing_grid, a->info.containing_grid == b->tree->root);
            if (!gp) return E_OUTOFMEMORY;
            *a->out_grid = &gp->simple;
        }
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE grdi_row(IGridItemProvider *self, int *out) {
    if (!out) return E_POINTER;
    *out = 0;
    grdi_arg a = {0};
    HRESULT hr = im_uia_run_on_ui_thread(grdi_to_prov(self), ui_grdi_get, &a);
    if (SUCCEEDED(hr)) *out = (int)a.info.row;
    return hr;
}
static HRESULT STDMETHODCALLTYPE grdi_col(IGridItemProvider *self, int *out) {
    if (!out) return E_POINTER;
    *out = 0;
    grdi_arg a = {0};
    HRESULT hr = im_uia_run_on_ui_thread(grdi_to_prov(self), ui_grdi_get, &a);
    if (SUCCEEDED(hr)) *out = (int)a.info.column;
    return hr;
}
static HRESULT STDMETHODCALLTYPE grdi_row_span(IGridItemProvider *self, int *out) {
    if (!out) return E_POINTER;
    *out = 1;
    grdi_arg a = {0};
    HRESULT hr = im_uia_run_on_ui_thread(grdi_to_prov(self), ui_grdi_get, &a);
    if (SUCCEEDED(hr)) *out = (int)(a.info.row_span > 0 ? a.info.row_span : 1);
    return hr;
}
static HRESULT STDMETHODCALLTYPE grdi_col_span(IGridItemProvider *self, int *out) {
    if (!out) return E_POINTER;
    *out = 1;
    grdi_arg a = {0};
    HRESULT hr = im_uia_run_on_ui_thread(grdi_to_prov(self), ui_grdi_get, &a);
    if (SUCCEEDED(hr)) *out = (int)(a.info.column_span > 0 ? a.info.column_span : 1);
    return hr;
}
static HRESULT STDMETHODCALLTYPE grdi_grid(IGridItemProvider *self, IRawElementProviderSimple **out) {
    if (!out) return E_POINTER;
    *out = NULL;
    grdi_arg a = {0};
    a.out_grid = out;
    return im_uia_run_on_ui_thread(grdi_to_prov(self), ui_grdi_get, &a);
}

static const IGridItemProviderVtbl g_grdi_vtbl = {
    grdi_qi, grdi_addref, grdi_release, grdi_row, grdi_col, grdi_row_span, grdi_col_span, grdi_grid
};

/* --- 12. ITableProvider --- */
DEFINE_PAT_IUNK(tbl, ITableProvider, p_table)

typedef struct tbl_hdr_arg { bool cols; SAFEARRAY **out; } tbl_hdr_arg;
static HRESULT ui_tbl_headers(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    tbl_hdr_arg *a = (tbl_hdr_arg *)raw;
    *a->out = NULL;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    uint32_t total = 0u;
    im_peer_result r = im_peer_table_get_headers(b->tree, prov->peer_id, a->cols, NULL, 0u, &total);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    im_peer_id *ids = NULL;
    if (total > 0u) {
        ids = (im_peer_id *)pat_alloc((size_t)total * sizeof(im_peer_id));
        if (!ids) return E_OUTOFMEMORY;
        uint32_t got = 0u;
        r = im_peer_table_get_headers(b->tree, prov->peer_id, a->cols, ids, total, &got);
        if (r != IM_PEER_OK) { pat_free(ids); return im_uia_peer_result_to_hr(r); }
        total = (got < total) ? got : total;
    }
    *a->out = im_uia_make_provider_array(b, ids, total);
    pat_free(ids);
    return *a->out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT ui_tbl_major(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    enum RowOrColumnMajor *out = (enum RowOrColumnMajor *)raw;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    im_peer_row_or_column_major m = IM_TABLE_ROW_MAJOR;
    im_peer_result r = im_peer_table_get_major(b->tree, prov->peer_id, &m);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    *out = (enum RowOrColumnMajor)m;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE tbl_row_headers(ITableProvider *self, SAFEARRAY **out) {
    if (!out) return E_POINTER;
    *out = NULL;
    tbl_hdr_arg a = { false, out };
    return im_uia_run_on_ui_thread(tbl_to_prov(self), ui_tbl_headers, &a);
}
static HRESULT STDMETHODCALLTYPE tbl_col_headers(ITableProvider *self, SAFEARRAY **out) {
    if (!out) return E_POINTER;
    *out = NULL;
    tbl_hdr_arg a = { true, out };
    return im_uia_run_on_ui_thread(tbl_to_prov(self), ui_tbl_headers, &a);
}
static HRESULT STDMETHODCALLTYPE tbl_major(ITableProvider *self, enum RowOrColumnMajor *out) {
    if (!out) return E_POINTER;
    *out = RowOrColumnMajor_RowMajor;
    return im_uia_run_on_ui_thread(tbl_to_prov(self), ui_tbl_major, out);
}

static const ITableProviderVtbl g_tbl_vtbl = {
    tbl_qi, tbl_addref, tbl_release, tbl_row_headers, tbl_col_headers, tbl_major
};

/* --- 13. ITableItemProvider --- */
DEFINE_PAT_IUNK(tbli, ITableItemProvider, p_table_item)

static HRESULT ui_tbli_headers(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    tbl_hdr_arg *a = (tbl_hdr_arg *)raw;
    *a->out = NULL;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    uint32_t total = 0u;
    im_peer_result r = im_peer_table_item_get_headers(b->tree, prov->peer_id, a->cols, NULL, 0u, &total);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    im_peer_id *ids = NULL;
    if (total > 0u) {
        ids = (im_peer_id *)pat_alloc((size_t)total * sizeof(im_peer_id));
        if (!ids) return E_OUTOFMEMORY;
        uint32_t got = 0u;
        r = im_peer_table_item_get_headers(b->tree, prov->peer_id, a->cols, ids, total, &got);
        if (r != IM_PEER_OK) { pat_free(ids); return im_uia_peer_result_to_hr(r); }
        total = (got < total) ? got : total;
    }
    *a->out = im_uia_make_provider_array(b, ids, total);
    pat_free(ids);
    return *a->out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT STDMETHODCALLTYPE tbli_row_headers(ITableItemProvider *self, SAFEARRAY **out) {
    if (!out) return E_POINTER;
    *out = NULL;
    tbl_hdr_arg a = { false, out };
    return im_uia_run_on_ui_thread(tbli_to_prov(self), ui_tbli_headers, &a);
}
static HRESULT STDMETHODCALLTYPE tbli_col_headers(ITableItemProvider *self, SAFEARRAY **out) {
    if (!out) return E_POINTER;
    *out = NULL;
    tbl_hdr_arg a = { true, out };
    return im_uia_run_on_ui_thread(tbli_to_prov(self), ui_tbli_headers, &a);
}

static const ITableItemProviderVtbl g_tbli_vtbl = {
    tbli_qi, tbli_addref, tbli_release, tbli_row_headers, tbli_col_headers
};

/* --- 14. IItemContainerProvider --- */
DEFINE_PAT_IUNK(itmc, IItemContainerProvider, p_item_container)

typedef struct find_arg {
    IRawElementProviderSimple *start_after;
    PROPERTYID prop_id;
    const char *val_utf8;
    size_t val_len;
    IRawElementProviderSimple **out;
} find_arg;

static HRESULT ui_itmc_find(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    find_arg *a = (find_arg *)raw;
    *a->out = NULL;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    im_peer_id sa = IM_PEER_NONE;
    if (a->start_after) {
        /* Validate that start_after belongs to this bridge. */
        AcquireSRWLockExclusive(&b->lock);
        bool matched = false;
        for (im_uia_provider *p = b->providers_head; p; p = p->next) {
            if (&p->simple == a->start_after) {
                sa = p->peer_id;
                matched = true;
                break;
            }
        }
        ReleaseSRWLockExclusive(&b->lock);
        if (!matched) return E_INVALIDARG;
    }
    im_peer_property prop = IM_PEER_PROP_NONE;
    if (a->prop_id == 0) {
        prop = IM_PEER_PROP_NONE;
    } else if (a->prop_id == UIA_NamePropertyId) {
        prop = IM_PEER_PROP_NAME;
    } else if (a->prop_id == UIA_ValueValuePropertyId) {
        prop = IM_PEER_PROP_VALUE;
    } else {
        return E_INVALIDARG;
    }
    im_peer_id found = IM_PEER_NONE;
    im_peer_result r = im_peer_find_item_by_property(b->tree, prov->peer_id, sa, prop,
                                                     a->val_utf8, a->val_len, &found);
    if (r == IM_PEER_ERR_NOT_FOUND) return S_OK;
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    if (found == IM_PEER_NONE || !im_peer_is_alive(b->tree, found)) return S_OK;
    im_uia_provider *fp = im_uia_provider_create(b, found, found == b->tree->root);
    if (!fp) return E_OUTOFMEMORY;
    *a->out = &fp->simple;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE itmc_find(IItemContainerProvider *self, IRawElementProviderSimple *start_after,
                                           PROPERTYID prop_id, VARIANT val, IRawElementProviderSimple **out) {
    if (!out) return E_POINTER;
    *out = NULL;
    char *u8 = NULL;
    size_t u8_len = 0u;
    if (prop_id != 0) {
        if (val.vt != VT_BSTR) return E_INVALIDARG;
        u8 = im_uia_bstr_to_utf8(val.bstrVal, &u8_len);
        if (!u8) return E_OUTOFMEMORY;
    }
    find_arg arg = { start_after, prop_id, u8 ? u8 : "", u8_len, out };
    HRESULT hr = im_uia_run_on_ui_thread(itmc_to_prov(self), ui_itmc_find, &arg);
    pat_free(u8);
    return hr;
}

static const IItemContainerProviderVtbl g_itmc_vtbl = {
    itmc_qi, itmc_addref, itmc_release, itmc_find
};

/* --- 15. IVirtualizedItemProvider --- */
DEFINE_PAT_IUNK(virt, IVirtualizedItemProvider, p_virt_item)

static HRESULT ui_virt_realize(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    (void)raw;
    return b->tree ? im_uia_peer_result_to_hr(im_peer_realize(b->tree, prov->peer_id)) : UIA_E_ELEMENTNOTAVAILABLE;
}
static HRESULT STDMETHODCALLTYPE virt_realize(IVirtualizedItemProvider *self) {
    return im_uia_run_on_ui_thread(virt_to_prov(self), ui_virt_realize, NULL);
}

static const IVirtualizedItemProviderVtbl g_virt_vtbl = {
    virt_qi, virt_addref, virt_release, virt_realize
};

/* --- 16. IDragProvider --- */
DEFINE_PAT_IUNK(drg, IDragProvider, p_drag)

static HRESULT ui_drg_info(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    im_peer_drag_info *out = (im_peer_drag_info *)raw;
    return b->tree ? im_uia_peer_result_to_hr(im_peer_drag_get(b->tree, prov->peer_id, out)) : UIA_E_ELEMENTNOTAVAILABLE;
}
static HRESULT ui_drg_effect(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    BSTR *out = (BSTR *)raw;
    *out = NULL;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    im_peer_drag_info info = {0};
    im_peer_result r = im_peer_drag_get(b->tree, prov->peer_id, &info);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    const char *s = info.drop_effect ? info.drop_effect : "";
    *out = im_uia_utf8_to_bstr(s, im_uia_strlen(s));
    return *out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT ui_drg_effects(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    SAFEARRAY **out = (SAFEARRAY **)raw;
    *out = NULL;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    im_peer_drag_info info = {0};
    im_peer_result r = im_peer_drag_get(b->tree, prov->peer_id, &info);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    if (info.drop_effects && info.drop_effect_count > 0u) {
        *out = im_uia_make_bstr_array(info.drop_effects, info.drop_effect_count);
    } else if (info.drop_effect && info.drop_effect[0]) {
        const char *one[1] = { info.drop_effect };
        *out = im_uia_make_bstr_array(one, 1u);
    } else {
        *out = im_uia_make_bstr_array(NULL, 0u);
    }
    return *out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT ui_drg_grabbed(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    SAFEARRAY **out = (SAFEARRAY **)raw;
    *out = NULL;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    uint32_t total = 0u;
    im_peer_result r = im_peer_drag_get_grabbed_items(b->tree, prov->peer_id, NULL, 0u, &total);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    im_peer_id *ids = NULL;
    if (total > 0u) {
        ids = (im_peer_id *)pat_alloc((size_t)total * sizeof(im_peer_id));
        if (!ids) return E_OUTOFMEMORY;
        uint32_t got = 0u;
        r = im_peer_drag_get_grabbed_items(b->tree, prov->peer_id, ids, total, &got);
        if (r != IM_PEER_OK) { pat_free(ids); return im_uia_peer_result_to_hr(r); }
        total = (got < total) ? got : total;
    }
    *out = im_uia_make_provider_array(b, ids, total);
    pat_free(ids);
    return *out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT STDMETHODCALLTYPE drg_is_grabbed(IDragProvider *self, BOOL *out) {
    if (!out) return E_POINTER;
    *out = FALSE;
    im_peer_drag_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(drg_to_prov(self), ui_drg_info, &info);
    if (SUCCEEDED(hr)) *out = info.is_grabbed ? TRUE : FALSE;
    return hr;
}
static HRESULT STDMETHODCALLTYPE drg_effect(IDragProvider *self, BSTR *out) {
    if (!out) return E_POINTER;
    *out = NULL;
    return im_uia_run_on_ui_thread(drg_to_prov(self), ui_drg_effect, out);
}
static HRESULT STDMETHODCALLTYPE drg_effects(IDragProvider *self, SAFEARRAY **out) {
    if (!out) return E_POINTER;
    *out = NULL;
    return im_uia_run_on_ui_thread(drg_to_prov(self), ui_drg_effects, out);
}
static HRESULT STDMETHODCALLTYPE drg_grabbed(IDragProvider *self, SAFEARRAY **out) {
    if (!out) return E_POINTER;
    *out = NULL;
    return im_uia_run_on_ui_thread(drg_to_prov(self), ui_drg_grabbed, out);
}

static const IDragProviderVtbl g_drg_vtbl = {
    drg_qi, drg_addref, drg_release, drg_is_grabbed, drg_effect, drg_effects, drg_grabbed
};

/* --- 17. IDropTargetProvider --- */
DEFINE_PAT_IUNK(drp, IDropTargetProvider, p_drop_target)

static HRESULT ui_drp_effect(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    BSTR *out = (BSTR *)raw;
    *out = NULL;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    im_peer_drop_target_info info = {0};
    im_peer_result r = im_peer_drop_target_get(b->tree, prov->peer_id, &info);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    const char *s = info.drop_target_effect ? info.drop_target_effect : "";
    *out = im_uia_utf8_to_bstr(s, im_uia_strlen(s));
    return *out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT ui_drp_effects(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    SAFEARRAY **out = (SAFEARRAY **)raw;
    *out = NULL;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    im_peer_drop_target_info info = {0};
    im_peer_result r = im_peer_drop_target_get(b->tree, prov->peer_id, &info);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    if (info.drop_target_effects && info.drop_target_effect_count > 0u) {
        *out = im_uia_make_bstr_array(info.drop_target_effects, info.drop_target_effect_count);
    } else if (info.drop_target_effect && info.drop_target_effect[0]) {
        const char *one[1] = { info.drop_target_effect };
        *out = im_uia_make_bstr_array(one, 1u);
    } else {
        *out = im_uia_make_bstr_array(NULL, 0u);
    }
    return *out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT STDMETHODCALLTYPE drp_effect(IDropTargetProvider *self, BSTR *out) {
    if (!out) return E_POINTER;
    *out = NULL;
    return im_uia_run_on_ui_thread(drp_to_prov(self), ui_drp_effect, out);
}
static HRESULT STDMETHODCALLTYPE drp_effects(IDropTargetProvider *self, SAFEARRAY **out) {
    if (!out) return E_POINTER;
    *out = NULL;
    return im_uia_run_on_ui_thread(drp_to_prov(self), ui_drp_effects, out);
}

static const IDropTargetProviderVtbl g_drp_vtbl = {
    drp_qi, drp_addref, drp_release, drp_effect, drp_effects
};

/* --- 18. IWindowProvider --- */
DEFINE_PAT_IUNK(winp, IWindowProvider, p_window)

static HRESULT ui_winp_vis(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    enum WindowVisualState st = *(const enum WindowVisualState *)raw;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    return im_uia_peer_result_to_hr(im_peer_window_set_visual_state(b->tree, prov->peer_id, (im_peer_window_visual_state)st));
}
static HRESULT ui_winp_close(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    (void)raw;
    return b->tree ? im_uia_peer_result_to_hr(im_peer_window_close(b->tree, prov->peer_id)) : UIA_E_ELEMENTNOTAVAILABLE;
}
static HRESULT ui_winp_info(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    im_peer_window_info *out = (im_peer_window_info *)raw;
    return b->tree ? im_uia_peer_result_to_hr(im_peer_window_get(b->tree, prov->peer_id, out)) : UIA_E_ELEMENTNOTAVAILABLE;
}
typedef struct idle_arg { int32_t ms; bool idle; } idle_arg;
static HRESULT ui_winp_idle(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    idle_arg *a = (idle_arg *)raw;
    return b->tree ? im_uia_peer_result_to_hr(im_peer_window_wait_for_input_idle(b->tree, prov->peer_id, a->ms, &a->idle)) : UIA_E_ELEMENTNOTAVAILABLE;
}

static HRESULT STDMETHODCALLTYPE winp_set_vis(IWindowProvider *self, enum WindowVisualState st) {
    return im_uia_run_on_ui_thread(winp_to_prov(self), ui_winp_vis, &st);
}
static HRESULT STDMETHODCALLTYPE winp_close(IWindowProvider *self) {
    return im_uia_run_on_ui_thread(winp_to_prov(self), ui_winp_close, NULL);
}
static uint64_t uia_now_ms(void) {
    LARGE_INTEGER freq = {0}, cnt = {0};
    if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0) return 0u;
    if (!QueryPerformanceCounter(&cnt)) return 0u;
    return (uint64_t)((cnt.QuadPart * 1000LL) / freq.QuadPart);
}

static HRESULT STDMETHODCALLTYPE winp_wait_idle(IWindowProvider *self, int ms, BOOL *out) {
    if (!out) return E_POINTER;
    *out = FALSE;
    if (ms < 0) return E_INVALIDARG;
    im_uia_provider *prov = winp_to_prov(self);
    if (!prov || !prov->bridge) return UIA_E_ELEMENTNOTAVAILABLE;

    AcquireSRWLockExclusive(&prov->bridge->lock);
    bool same_thread = (GetCurrentThreadId() == prov->bridge->ui_thread_id);
    ReleaseSRWLockExclusive(&prov->bridge->lock);

    /* Never sleep on the UI thread: query readiness once immediately. */
    if (same_thread) {
        idle_arg arg = { 0, false };
        HRESULT hr = im_uia_run_on_ui_thread(prov, ui_winp_idle, &arg);
        if (SUCCEEDED(hr)) *out = arg.idle ? TRUE : FALSE;
        return hr;
    }

    /* Bounded off-UI-thread wait: each query uses PostMessageW + WaitForSingleObject(rem_ms)
       so a blocked UI thread can never exceed the caller's deadline. */
    uint64_t start = uia_now_ms();
    for (;;) {
        uint64_t elapsed = uia_now_ms() - start;
        uint32_t rem = (elapsed >= (uint64_t)ms) ? 0u : (uint32_t)((uint64_t)ms - elapsed);
        idle_arg arg = { 0, false };
        bool timed_out = false;
        HRESULT hr = im_uia_run_on_ui_thread_timed(prov, ui_winp_idle, &arg, rem, &timed_out);
        if (FAILED(hr)) return hr;
        if (timed_out) {
            *out = FALSE;
            return S_OK;
        }
        if (arg.idle) {
            *out = TRUE;
            return S_OK;
        }
        elapsed = uia_now_ms() - start;
        if (elapsed >= (uint64_t)ms) {
            *out = FALSE;
            return S_OK;
        }
        DWORD slice = (DWORD)((uint64_t)ms - elapsed);
        Sleep(slice < 10u ? slice : 10u);
    }
}
static HRESULT STDMETHODCALLTYPE winp_can_max(IWindowProvider *self, BOOL *out) {
    if (!out) return E_POINTER;
    *out = FALSE;
    im_peer_window_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(winp_to_prov(self), ui_winp_info, &info);
    if (SUCCEEDED(hr)) *out = info.can_maximize ? TRUE : FALSE;
    return hr;
}
static HRESULT STDMETHODCALLTYPE winp_can_min(IWindowProvider *self, BOOL *out) {
    if (!out) return E_POINTER;
    *out = FALSE;
    im_peer_window_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(winp_to_prov(self), ui_winp_info, &info);
    if (SUCCEEDED(hr)) *out = info.can_minimize ? TRUE : FALSE;
    return hr;
}
static HRESULT STDMETHODCALLTYPE winp_is_modal(IWindowProvider *self, BOOL *out) {
    if (!out) return E_POINTER;
    *out = FALSE;
    im_peer_window_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(winp_to_prov(self), ui_winp_info, &info);
    if (SUCCEEDED(hr)) *out = info.is_modal ? TRUE : FALSE;
    return hr;
}
static HRESULT STDMETHODCALLTYPE winp_get_vis(IWindowProvider *self, enum WindowVisualState *out) {
    if (!out) return E_POINTER;
    *out = WindowVisualState_Normal;
    im_peer_window_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(winp_to_prov(self), ui_winp_info, &info);
    if (SUCCEEDED(hr)) *out = (enum WindowVisualState)info.visual_state;
    return hr;
}
static HRESULT STDMETHODCALLTYPE winp_get_inter(IWindowProvider *self, enum WindowInteractionState *out) {
    if (!out) return E_POINTER;
    *out = WindowInteractionState_Running;
    im_peer_window_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(winp_to_prov(self), ui_winp_info, &info);
    if (SUCCEEDED(hr)) *out = (enum WindowInteractionState)info.interaction_state;
    return hr;
}
static HRESULT STDMETHODCALLTYPE winp_is_topmost(IWindowProvider *self, BOOL *out) {
    if (!out) return E_POINTER;
    *out = FALSE;
    im_peer_window_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(winp_to_prov(self), ui_winp_info, &info);
    if (SUCCEEDED(hr)) *out = info.is_topmost ? TRUE : FALSE;
    return hr;
}

static const IWindowProviderVtbl g_winp_vtbl = {
    winp_qi, winp_addref, winp_release, winp_set_vis, winp_close, winp_wait_idle,
    winp_can_max, winp_can_min, winp_is_modal, winp_get_vis, winp_get_inter, winp_is_topmost
};

/* --- 19. ITransformProvider --- */
DEFINE_PAT_IUNK(xform, ITransformProvider, p_transform)

typedef struct xform_pair_arg { im_fixed a, b; } xform_pair_arg;
static HRESULT ui_xform_move(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    xform_pair_arg *p = (xform_pair_arg *)raw;
    return b->tree ? im_uia_peer_result_to_hr(im_peer_transform_move(b->tree, prov->peer_id, p->a, p->b)) : UIA_E_ELEMENTNOTAVAILABLE;
}
static HRESULT ui_xform_resize(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    xform_pair_arg *p = (xform_pair_arg *)raw;
    return b->tree ? im_uia_peer_result_to_hr(im_peer_transform_resize(b->tree, prov->peer_id, p->a, p->b)) : UIA_E_ELEMENTNOTAVAILABLE;
}
static HRESULT ui_xform_rotate(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    im_fixed deg = *(const im_fixed *)raw;
    return b->tree ? im_uia_peer_result_to_hr(im_peer_transform_rotate(b->tree, prov->peer_id, deg)) : UIA_E_ELEMENTNOTAVAILABLE;
}
static HRESULT ui_xform_info(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    im_peer_transform_info *out = (im_peer_transform_info *)raw;
    return b->tree ? im_uia_peer_result_to_hr(im_peer_transform_get(b->tree, prov->peer_id, out)) : UIA_E_ELEMENTNOTAVAILABLE;
}
static HRESULT STDMETHODCALLTYPE xform_move(ITransformProvider *self, double x, double y) {
    xform_pair_arg p = { 0, 0 };
    if (!im_uia_double_to_fixed(x, &p.a) || !im_uia_double_to_fixed(y, &p.b)) return E_INVALIDARG;
    return im_uia_run_on_ui_thread(xform_to_prov(self), ui_xform_move, &p);
}
static HRESULT STDMETHODCALLTYPE xform_resize(ITransformProvider *self, double w, double h) {
    xform_pair_arg p = { 0, 0 };
    if (!im_uia_double_to_fixed(w, &p.a) || !im_uia_double_to_fixed(h, &p.b) || p.a < 0 || p.b < 0) return E_INVALIDARG;
    return im_uia_run_on_ui_thread(xform_to_prov(self), ui_xform_resize, &p);
}
static HRESULT STDMETHODCALLTYPE xform_rotate(ITransformProvider *self, double deg) {
    im_fixed d = 0;
    if (!im_uia_double_to_fixed(deg, &d)) return E_INVALIDARG;
    return im_uia_run_on_ui_thread(xform_to_prov(self), ui_xform_rotate, &d);
}
static HRESULT STDMETHODCALLTYPE xform_can_move(ITransformProvider *self, BOOL *out) {
    if (!out) return E_POINTER;
    *out = FALSE;
    im_peer_transform_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(xform_to_prov(self), ui_xform_info, &info);
    if (SUCCEEDED(hr)) *out = info.can_move ? TRUE : FALSE;
    return hr;
}
static HRESULT STDMETHODCALLTYPE xform_can_resize(ITransformProvider *self, BOOL *out) {
    if (!out) return E_POINTER;
    *out = FALSE;
    im_peer_transform_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(xform_to_prov(self), ui_xform_info, &info);
    if (SUCCEEDED(hr)) *out = info.can_resize ? TRUE : FALSE;
    return hr;
}
static HRESULT STDMETHODCALLTYPE xform_can_rotate(ITransformProvider *self, BOOL *out) {
    if (!out) return E_POINTER;
    *out = FALSE;
    im_peer_transform_info info = {0};
    HRESULT hr = im_uia_run_on_ui_thread(xform_to_prov(self), ui_xform_info, &info);
    if (SUCCEEDED(hr)) *out = info.can_rotate ? TRUE : FALSE;
    return hr;
}

static const ITransformProviderVtbl g_xform_vtbl = {
    xform_qi, xform_addref, xform_release, xform_move, xform_resize, xform_rotate,
    xform_can_move, xform_can_resize, xform_can_rotate
};

/* --- Vtable initialization and pattern dispatch --- */

void im_uia_init_pattern_vtables(im_uia_provider *p) {
    p->p_invoke.lpVtbl         = (IInvokeProviderVtbl *)&g_inv_vtbl;
    p->p_toggle.lpVtbl         = (IToggleProviderVtbl *)&g_tog_vtbl;
    p->p_value.lpVtbl          = (IValueProviderVtbl *)&g_val_vtbl;
    p->p_range.lpVtbl          = (IRangeValueProviderVtbl *)&g_rng_vtbl;
    p->p_expand.lpVtbl         = (IExpandCollapseProviderVtbl *)&g_expc_vtbl;
    p->p_selection.lpVtbl      = (ISelectionProviderVtbl *)&g_sel_vtbl;
    p->p_sel_item.lpVtbl       = (ISelectionItemProviderVtbl *)&g_seli_vtbl;
    p->p_scroll.lpVtbl         = (IScrollProviderVtbl *)&g_scr_vtbl;
    p->p_scroll_item.lpVtbl    = (IScrollItemProviderVtbl *)&g_scri_vtbl;
    p->p_grid.lpVtbl           = (IGridProviderVtbl *)&g_grd_vtbl;
    p->p_grid_item.lpVtbl      = (IGridItemProviderVtbl *)&g_grdi_vtbl;
    p->p_table.lpVtbl          = (ITableProviderVtbl *)&g_tbl_vtbl;
    p->p_table_item.lpVtbl     = (ITableItemProviderVtbl *)&g_tbli_vtbl;
    p->p_item_container.lpVtbl = (IItemContainerProviderVtbl *)&g_itmc_vtbl;
    p->p_virt_item.lpVtbl      = (IVirtualizedItemProviderVtbl *)&g_virt_vtbl;
    p->p_drag.lpVtbl           = (IDragProviderVtbl *)&g_drg_vtbl;
    p->p_drop_target.lpVtbl    = (IDropTargetProviderVtbl *)&g_drp_vtbl;
    p->p_window.lpVtbl         = (IWindowProviderVtbl *)&g_winp_vtbl;
    p->p_transform.lpVtbl      = (ITransformProviderVtbl *)&g_xform_vtbl;
}

HRESULT im_uia_get_pattern_interface(im_uia_provider *p, PATTERNID pattern_id, IUnknown **out_unk) {
    *out_unk = NULL;
    if (!p || !p->bridge || !p->bridge->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    im_peer_info info;
    im_peer_result r = im_peer_get_info(p->bridge->tree, p->peer_id, &info);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);

    struct { PATTERNID pid; uint32_t bit; void *iface; } table[] = {
        { UIA_InvokePatternId,          IM_PAT_INVOKE,           &p->p_invoke },
        { UIA_TogglePatternId,          IM_PAT_TOGGLE,           &p->p_toggle },
        { UIA_ValuePatternId,           IM_PAT_VALUE,            &p->p_value },
        { UIA_RangeValuePatternId,      IM_PAT_RANGE_VALUE,      &p->p_range },
        { UIA_ExpandCollapsePatternId,  IM_PAT_EXPAND_COLLAPSE,  &p->p_expand },
        { UIA_SelectionPatternId,       IM_PAT_SELECTION,        &p->p_selection },
        { UIA_SelectionItemPatternId,   IM_PAT_SELECTION_ITEM,   &p->p_sel_item },
        { UIA_ScrollPatternId,          IM_PAT_SCROLL,           &p->p_scroll },
        { UIA_ScrollItemPatternId,      IM_PAT_SCROLL_ITEM,      &p->p_scroll_item },
        { UIA_GridPatternId,            IM_PAT_GRID,             &p->p_grid },
        { UIA_GridItemPatternId,        IM_PAT_GRID_ITEM,        &p->p_grid_item },
        { UIA_TablePatternId,           IM_PAT_TABLE,            &p->p_table },
        { UIA_TableItemPatternId,       IM_PAT_TABLE_ITEM,       &p->p_table_item },
        { UIA_ItemContainerPatternId,   IM_PAT_ITEM_CONTAINER,   &p->p_item_container },
        { UIA_VirtualizedItemPatternId, IM_PAT_VIRTUALIZED_ITEM, &p->p_virt_item },
        { UIA_DragPatternId,            IM_PAT_DRAG,             &p->p_drag },
        { UIA_DropTargetPatternId,      IM_PAT_DROP_TARGET,      &p->p_drop_target },
        { UIA_WindowPatternId,          IM_PAT_WINDOW,           &p->p_window },
        { UIA_TransformPatternId,       IM_PAT_TRANSFORM,        &p->p_transform },
    };
    for (size_t i = 0u; i < sizeof(table) / sizeof(table[0]); i++) {
        if (table[i].pid == pattern_id) {
            if ((info.pattern_mask & table[i].bit) != 0u) {
                im_uia_prov_addref(p);
                *out_unk = (IUnknown *)table[i].iface;
            }
            return S_OK;
        }
    }
    return S_OK;
}
