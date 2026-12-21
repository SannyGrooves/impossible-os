/* Impossible SDK: Windows UI Automation Fragment and FragmentRoot providers. Tier 1. */
#include "uia_internal.h"
#include <stddef.h>

static im_uia_provider *frag_to_prov(IRawElementProviderFragment *self) {
    return (im_uia_provider *)((char *)self - offsetof(im_uia_provider, fragment));
}

static im_uia_provider *root_to_prov(IRawElementProviderFragmentRoot *self) {
    return (im_uia_provider *)((char *)self - offsetof(im_uia_provider, fragment_root));
}

/* --- IRawElementProviderFragment --- */

static HRESULT STDMETHODCALLTYPE frag_qi(IRawElementProviderFragment *self, REFIID riid, void **ppv) {
    return im_uia_prov_qi(frag_to_prov(self), riid, ppv);
}
static ULONG STDMETHODCALLTYPE frag_addref(IRawElementProviderFragment *self) {
    return im_uia_prov_addref(frag_to_prov(self));
}
static ULONG STDMETHODCALLTYPE frag_release(IRawElementProviderFragment *self) {
    return im_uia_prov_release(frag_to_prov(self));
}

typedef struct nav_arg {
    enum NavigateDirection dir;
    IRawElementProviderFragment **out_frag;
} nav_arg;

static im_peer_id find_prev_or_last_child(const im_peer_tree *tree, im_peer_id parent, im_peer_id target, bool want_last) {
    im_peer_info pi;
    if (im_peer_get_info(tree, parent, &pi) != IM_PEER_OK) return IM_PEER_NONE;
    im_peer_id cur = pi.first_child;
    im_peer_id prev = IM_PEER_NONE;
    uint32_t guard = 0u;
    while (cur != IM_PEER_NONE && guard < 262144u) {
        if (!want_last && cur == target) return prev;
        im_peer_info ci;
        if (im_peer_get_info(tree, cur, &ci) != IM_PEER_OK) break;
        prev = cur;
        cur = ci.next_sibling;
        guard++;
    }
    return want_last ? prev : IM_PEER_NONE;
}

static HRESULT ui_frag_navigate(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    nav_arg *a = (nav_arg *)raw;
    *a->out_frag = NULL;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    im_peer_info info;
    im_peer_result r = im_peer_get_info(b->tree, prov->peer_id, &info);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);

    im_peer_id target = IM_PEER_NONE;
    switch (a->dir) {
    case NavigateDirection_Parent:
        if (!prov->is_root) target = info.parent;
        break;
    case NavigateDirection_NextSibling:
        if (!prov->is_root) target = info.next_sibling;
        break;
    case NavigateDirection_PreviousSibling:
        if (!prov->is_root && info.parent != IM_PEER_NONE) {
            target = find_prev_or_last_child(b->tree, info.parent, prov->peer_id, false);
        }
        break;
    case NavigateDirection_FirstChild:
        target = info.first_child;
        break;
    case NavigateDirection_LastChild:
        target = find_prev_or_last_child(b->tree, prov->peer_id, IM_PEER_NONE, true);
        break;
    default:
        return E_INVALIDARG;
    }

    if (target == IM_PEER_NONE || !im_peer_is_alive(b->tree, target)) {
        return S_OK;
    }
    im_uia_provider *np = im_uia_provider_create(b, target, target == b->tree->root);
    if (!np) return E_OUTOFMEMORY;
    *a->out_frag = &np->fragment;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE frag_navigate(IRawElementProviderFragment *self, enum NavigateDirection dir,
                                               IRawElementProviderFragment **out_frag) {
    if (!out_frag) return E_POINTER;
    *out_frag = NULL;
    nav_arg arg = { dir, out_frag };
    return im_uia_run_on_ui_thread(frag_to_prov(self), ui_frag_navigate, &arg);
}

static HRESULT ui_frag_rtid(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    SAFEARRAY **out_sa = (SAFEARRAY **)raw;
    *out_sa = NULL;
    if (!b->tree || !im_peer_is_alive(b->tree, prov->peer_id)) return UIA_E_ELEMENTNOTAVAILABLE;
    if (prov->is_root) {
        return S_OK; /* HWND host provider supplies the fragment root's runtime ID. */
    }
    SAFEARRAY *sa = im_uia_make_runtime_id(b->window_instance_id, prov->peer_id);
    if (!sa) return E_OUTOFMEMORY;
    *out_sa = sa;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE frag_get_rtid(IRawElementProviderFragment *self, SAFEARRAY **out_sa) {
    if (!out_sa) return E_POINTER;
    *out_sa = NULL;
    return im_uia_run_on_ui_thread(frag_to_prov(self), ui_frag_rtid, out_sa);
}

static HRESULT ui_frag_bounds(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    struct UiaRect *out_rc = (struct UiaRect *)raw;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    im_peer_info info;
    im_peer_result r = im_peer_get_info(b->tree, prov->peer_id, &info);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    im_uia_dip_rect_to_screen(b, info.bounds, out_rc);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE frag_get_bounds(IRawElementProviderFragment *self, struct UiaRect *out_rc) {
    if (!out_rc) return E_POINTER;
    memset(out_rc, 0, sizeof(*out_rc));
    return im_uia_run_on_ui_thread(frag_to_prov(self), ui_frag_bounds, out_rc);
}

static HRESULT ui_frag_embedded_roots(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    (void)raw;
    if (!b->tree || !im_peer_is_alive(b->tree, prov->peer_id)) return UIA_E_ELEMENTNOTAVAILABLE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE frag_get_embedded_roots(IRawElementProviderFragment *self, SAFEARRAY **out_sa) {
    if (!out_sa) return E_POINTER;
    *out_sa = NULL;
    return im_uia_run_on_ui_thread(frag_to_prov(self), ui_frag_embedded_roots, NULL);
}

static HRESULT ui_frag_set_focus(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    (void)raw;
    if (!b->tree) return UIA_E_ELEMENTNOTAVAILABLE;
    im_peer_info info;
    im_peer_result r = im_peer_get_info(b->tree, prov->peer_id, &info);
    if (r != IM_PEER_OK) return im_uia_peer_result_to_hr(r);
    if ((info.effective_state_flags & IM_PEER_STATE_ENABLED) == 0u) return UIA_E_ELEMENTNOTENABLED;
    if ((info.effective_state_flags & IM_PEER_STATE_OFFSCREEN) != 0u) return E_INVALIDARG;

    AcquireSRWLockExclusive(&b->lock);
    im_uia_focus_request_fn ffn = b->focus_fn;
    void *fctx = b->focus_ctx;
    im_window *win = b->window;
    HWND hwnd = b->hwnd;
    ReleaseSRWLockExclusive(&b->lock);

    if (hwnd) {
        SetWindowPos(hwnd, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
    }
    if (ffn) {
        if (!ffn(win, b->tree, prov->peer_id, fctx)) {
            return UIA_E_INVALIDOPERATION;
        }
    }
    return im_uia_peer_result_to_hr(im_peer_set_focus(b->tree, prov->peer_id));
}

static HRESULT STDMETHODCALLTYPE frag_set_focus(IRawElementProviderFragment *self) {
    return im_uia_run_on_ui_thread(frag_to_prov(self), ui_frag_set_focus, NULL);
}

static HRESULT ui_frag_get_root(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    IRawElementProviderFragmentRoot **out_root = (IRawElementProviderFragmentRoot **)raw;
    *out_root = NULL;
    if (!b->tree || !im_peer_is_alive(b->tree, prov->peer_id) || b->tree->root == IM_PEER_NONE) {
        return UIA_E_ELEMENTNOTAVAILABLE;
    }
    if (prov->is_root) {
        im_uia_prov_addref(prov);
        *out_root = &prov->fragment_root;
        return S_OK;
    }
    im_uia_provider *rp = im_uia_provider_create(b, b->tree->root, true);
    if (!rp) return E_OUTOFMEMORY;
    *out_root = &rp->fragment_root;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE frag_get_root(IRawElementProviderFragment *self,
                                               IRawElementProviderFragmentRoot **out_root) {
    if (!out_root) return E_POINTER;
    *out_root = NULL;
    return im_uia_run_on_ui_thread(frag_to_prov(self), ui_frag_get_root, out_root);
}

const IRawElementProviderFragmentVtbl g_im_uia_fragment_vtbl = {
    frag_qi,
    frag_addref,
    frag_release,
    frag_navigate,
    frag_get_rtid,
    frag_get_bounds,
    frag_get_embedded_roots,
    frag_set_focus,
    frag_get_root
};

/* --- IRawElementProviderFragmentRoot --- */

static HRESULT STDMETHODCALLTYPE root_qi(IRawElementProviderFragmentRoot *self, REFIID riid, void **ppv) {
    return im_uia_prov_qi(root_to_prov(self), riid, ppv);
}
static ULONG STDMETHODCALLTYPE root_addref(IRawElementProviderFragmentRoot *self) {
    return im_uia_prov_addref(root_to_prov(self));
}
static ULONG STDMETHODCALLTYPE root_release(IRawElementProviderFragmentRoot *self) {
    return im_uia_prov_release(root_to_prov(self));
}

static bool rect_contains_dip(im_rect r, im_fixed x, im_fixed y) {
    return (r.right > r.left && r.bottom > r.top && x >= r.left && x < r.right && y >= r.top && y < r.bottom);
}

/* Front-most (last-child-first) recursive hit-test over non-offscreen peers. */
static im_peer_id hit_test_peer_rec(const im_peer_tree *tree, im_peer_id id, im_fixed x, im_fixed y, uint32_t depth) {
    if (!tree || id == IM_PEER_NONE || depth >= IM_PEER_MAX_TREE_DEPTH) return IM_PEER_NONE;
    im_peer_info info;
    if (im_peer_get_info(tree, id, &info) != IM_PEER_OK) return IM_PEER_NONE;
    if ((info.effective_state_flags & IM_PEER_STATE_OFFSCREEN) != 0u) return IM_PEER_NONE;

    uint32_t count = info.child_count;
    if (count > 0u) {
        im_peer_id stack_kids[64];
        im_peer_id *kids = stack_kids;
        bool heap_used = false;
        if (count > 64u) {
            kids = (im_peer_id *)HeapAlloc(GetProcessHeap(), 0, (size_t)count * sizeof(im_peer_id));
            if (kids) {
                heap_used = true;
            } else {
                kids = stack_kids;
                count = 64u;
            }
        }
        uint32_t got = 0u;
        if (im_peer_get_children(tree, id, kids, count, &got) == IM_PEER_OK) {
            uint32_t n = (got < count) ? got : count;
            for (uint32_t i = n; i > 0u; i--) {
                im_peer_id hit = hit_test_peer_rec(tree, kids[i - 1u], x, y, depth + 1u);
                if (hit != IM_PEER_NONE) {
                    if (heap_used) HeapFree(GetProcessHeap(), 0, kids);
                    return hit;
                }
            }
        }
        if (heap_used) HeapFree(GetProcessHeap(), 0, kids);
    }
    return rect_contains_dip(info.bounds, x, y) ? id : IM_PEER_NONE;
}

typedef struct hit_arg {
    double sx;
    double sy;
    IRawElementProviderFragment **out_frag;
} hit_arg;

static HRESULT ui_root_from_point(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    hit_arg *a = (hit_arg *)raw;
    *a->out_frag = NULL;
    if (!b->tree || !im_peer_is_alive(b->tree, prov->peer_id)) return UIA_E_ELEMENTNOTAVAILABLE;
    im_fixed dx = 0, dy = 0;
    if (!im_uia_screen_to_dip(b, a->sx, a->sy, &dx, &dy)) return E_INVALIDARG;
    im_peer_id hit = hit_test_peer_rec(b->tree, prov->peer_id, dx, dy, 0u);
    if (hit == IM_PEER_NONE) return S_OK;
    im_uia_provider *hp = im_uia_provider_create(b, hit, hit == b->tree->root);
    if (!hp) return E_OUTOFMEMORY;
    *a->out_frag = &hp->fragment;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE root_from_point(IRawElementProviderFragmentRoot *self, double x, double y,
                                                 IRawElementProviderFragment **out_frag) {
    if (!out_frag) return E_POINTER;
    *out_frag = NULL;
    hit_arg arg = { x, y, out_frag };
    return im_uia_run_on_ui_thread(root_to_prov(self), ui_root_from_point, &arg);
}

static HRESULT ui_root_get_focus(im_uia_bridge *b, im_uia_provider *prov, void *raw) {
    IRawElementProviderFragment **out_frag = (IRawElementProviderFragment **)raw;
    *out_frag = NULL;
    if (!b->tree || !im_peer_is_alive(b->tree, prov->peer_id)) return UIA_E_ELEMENTNOTAVAILABLE;
    im_peer_id fid = b->tree->focused_peer;
    if (fid == IM_PEER_NONE || !im_peer_is_alive(b->tree, fid)) return S_OK;
    im_uia_provider *fp = im_uia_provider_create(b, fid, fid == b->tree->root);
    if (!fp) return E_OUTOFMEMORY;
    *out_frag = &fp->fragment;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE root_get_focus(IRawElementProviderFragmentRoot *self,
                                                IRawElementProviderFragment **out_frag) {
    if (!out_frag) return E_POINTER;
    *out_frag = NULL;
    return im_uia_run_on_ui_thread(root_to_prov(self), ui_root_get_focus, out_frag);
}

const IRawElementProviderFragmentRootVtbl g_im_uia_fragment_root_vtbl = {
    root_qi,
    root_addref,
    root_release,
    root_from_point,
    root_get_focus
};
