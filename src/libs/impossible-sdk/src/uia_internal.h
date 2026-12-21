/* Impossible SDK: private UI Automation bridge internals shared across src/uia*.c. */
#pragma once
#define COBJMACROS
#define CINTERFACE
#include <windows.h>
#include <oleauto.h>
#include <uiautomation.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <impossible/uia.h>
#include <impossible/window.h>
#include "window_state.h"
#include "../ui/peer.h"

/* Private window messages for UIA UI-thread marshaling and async Invoke. */
#define IM_MSG_UIA_CALL                (WM_APP + 5)
#define IM_MSG_UIA_INVOKE              (WM_APP + 6)
#define IM_MSG_UIA_DEFERRED_DISCONNECT (WM_APP + 7)

static inline size_t im_uia_strlen(const char *s) {
    if (!s) return 0u;
    size_t n = 0u;
    while (s[n] != '\0') n++;
    return n;
}

/* Standard HRESULT / UIA error codes (fallback definitions for MinGW headers). */
#ifndef UIA_E_ELEMENTNOTENABLED
#define UIA_E_ELEMENTNOTENABLED        ((HRESULT)0x80040200L)
#endif
#ifndef UIA_E_ELEMENTNOTAVAILABLE
#define UIA_E_ELEMENTNOTAVAILABLE      ((HRESULT)0x80040201L)
#endif
#ifndef UIA_E_NOCLICKABLEPOINT
#define UIA_E_NOCLICKABLEPOINT         ((HRESULT)0x80040202L)
#endif
#ifndef UIA_E_INVALIDOPERATION
#define UIA_E_INVALIDOPERATION         ((HRESULT)0x80040204L)
#endif
#ifndef RPC_E_CANTCALLOUT_ININPUTSYNCCALL
#define RPC_E_CANTCALLOUT_ININPUTSYNCCALL ((HRESULT)0x8001010DL)
#endif
#ifndef UIA_ScrollPatternNoScroll
#define UIA_ScrollPatternNoScroll (-1.0)
#endif

/* Runtime-resolved uiautomationcore.dll + oleaut32.dll function pointers (Tier 1 resolved). */
typedef LRESULT (WINAPI *im_uia_return_raw_fn)(HWND, WPARAM, LPARAM, IRawElementProviderSimple *);
typedef HRESULT (WINAPI *im_uia_host_from_hwnd_fn)(HWND, IRawElementProviderSimple **);
typedef BOOL    (WINAPI *im_uia_clients_listening_fn)(void);
typedef HRESULT (WINAPI *im_uia_raise_event_fn)(IRawElementProviderSimple *, EVENTID);
typedef HRESULT (WINAPI *im_uia_raise_prop_fn)(IRawElementProviderSimple *, PROPERTYID, VARIANT, VARIANT);
typedef HRESULT (WINAPI *im_uia_raise_struct_fn)(IRawElementProviderSimple *, enum StructureChangeType, int *, int);
typedef HRESULT (WINAPI *im_uia_raise_notify_fn)(IRawElementProviderSimple *, enum NotificationKind,
                                                 enum NotificationProcessing, BSTR, BSTR);
typedef HRESULT (WINAPI *im_uia_disconnect_fn)(IRawElementProviderSimple *);
typedef HRESULT (WINAPI *im_uia_disconnect_all_fn)(void);

typedef BSTR       (WINAPI *im_ole_sys_alloc_len_fn)(const OLECHAR *, UINT);
typedef void       (WINAPI *im_ole_sys_free_fn)(BSTR);
typedef SAFEARRAY *(WINAPI *im_ole_sa_create_vec_fn)(VARTYPE, LONG, ULONG);
typedef HRESULT    (WINAPI *im_ole_sa_put_fn)(SAFEARRAY *, LONG *, void *);
typedef HRESULT    (WINAPI *im_ole_sa_destroy_fn)(SAFEARRAY *);

typedef struct im_uia_api {
    bool initialized;
    bool ok;
    im_uia_return_raw_fn return_raw;
    im_uia_host_from_hwnd_fn host_from_hwnd;
    im_uia_clients_listening_fn clients_listening;
    im_uia_raise_event_fn raise_event;
    im_uia_raise_prop_fn raise_prop;
    im_uia_raise_struct_fn raise_struct;
    im_uia_raise_notify_fn raise_notify; /* optional on Windows 10 < 1709 */
    im_uia_disconnect_fn disconnect;
    im_uia_disconnect_all_fn disconnect_all;
    im_ole_sys_alloc_len_fn sys_alloc_len;
    im_ole_sys_free_fn sys_free;
    im_ole_sa_create_vec_fn sa_create_vec;
    im_ole_sa_put_fn sa_put;
    im_ole_sa_destroy_fn sa_destroy;
} im_uia_api;

typedef struct im_uia_bridge im_uia_bridge;
typedef struct im_uia_provider im_uia_provider;

/* Bridge-owned pending synchronous UI-thread call record (keyed by monotonic request_token). */
typedef HRESULT (*im_uia_ui_op_fn)(im_uia_bridge *bridge, im_uia_provider *prov, void *arg);

typedef struct im_uia_pending_req {
    uint64_t token;
    im_uia_provider *prov;
    im_uia_ui_op_fn fn;
    void *arg;
    HRESULT result;
    bool claimed;
    bool completed;
    bool async_owned; /* true when heap-allocated for bounded-timeout WaitForInputIdle */
    HANDLE done_event;
    LONG refs;
    struct im_uia_pending_req *next;
} im_uia_pending_req;

/* Bridge-owned asynchronous Invoke queue node (retains a bridge reference until dispatched or drained). */
typedef struct im_uia_invoke_node {
    uint64_t token;
    im_uia_bridge *bridge;
    im_peer_id peer_id;
    uint32_t epoch;
    struct im_uia_invoke_node *next;
} im_uia_invoke_node;

/* Deferred provider disconnect node for RPC_E_CANTCALLOUT_ININPUTSYNCCALL during synchronous WM_CLOSE. */
typedef struct im_uia_deferred_disc {
    im_uia_provider *prov;
    struct im_uia_deferred_disc *next;
} im_uia_deferred_disc;

/* Atomically refcounted bridge between one im_window and one im_peer_tree. */
struct im_uia_bridge {
    LONG refcount;
    SRWLOCK lock;
    bool alive;
    bool activated;
    uint32_t epoch;
    uint64_t window_instance_id;
    DWORD ui_thread_id;
    HWND hwnd;
    im_window *window;
    im_peer_tree *tree;
    uint64_t listener_id;
    im_uia_focus_request_fn focus_fn;
    void *focus_ctx;
    uint32_t live_providers;
    im_uia_provider *providers_head;
    uint64_t next_req_token;
    im_uia_pending_req *pending_head;
    im_uia_invoke_node *invoke_head;
};

/* One COM UIA provider representing a single generation-counted im_peer_id.
   Primary vtable is IRawElementProviderSimple; Fragment, FragmentRoot, and all 19 pattern interfaces
   are embedded sub-objects at fixed offsets so IUnknown delegates cleanly to the owning provider. */
struct im_uia_provider {
    IRawElementProviderSimple simple;
    IRawElementProviderFragment fragment;
    IRawElementProviderFragmentRoot fragment_root;
    IInvokeProvider p_invoke;
    IToggleProvider p_toggle;
    IValueProvider p_value;
    IRangeValueProvider p_range;
    IExpandCollapseProvider p_expand;
    ISelectionProvider p_selection;
    ISelectionItemProvider p_sel_item;
    IScrollProvider p_scroll;
    IScrollItemProvider p_scroll_item;
    IGridProvider p_grid;
    IGridItemProvider p_grid_item;
    ITableProvider p_table;
    ITableItemProvider p_table_item;
    IItemContainerProvider p_item_container;
    IVirtualizedItemProvider p_virt_item;
    IDragProvider p_drag;
    IDropTargetProvider p_drop_target;
    IWindowProvider p_window;
    ITransformProvider p_transform;

    LONG refcount;
    im_uia_bridge *bridge;
    im_peer_id peer_id;
    bool is_root;
    bool disconnected;
    im_uia_provider *next;
    im_uia_provider *prev;
};

/* Shared helpers in src/uia.c */
const im_uia_api *im_uia_get_api(void);
void im_uia_bridge_addref(im_uia_bridge *b);
void im_uia_bridge_release(im_uia_bridge *b);
im_uia_provider *im_uia_provider_create(im_uia_bridge *bridge, im_peer_id peer_id, bool is_root);
ULONG STDMETHODCALLTYPE im_uia_prov_addref(im_uia_provider *prov);
ULONG STDMETHODCALLTYPE im_uia_prov_release(im_uia_provider *prov);
HRESULT STDMETHODCALLTYPE im_uia_prov_qi(im_uia_provider *prov, REFIID riid, void **ppv);
HRESULT im_uia_run_on_ui_thread(im_uia_provider *prov, im_uia_ui_op_fn fn, void *arg);
HRESULT im_uia_run_on_ui_thread_timed(im_uia_provider *prov, im_uia_ui_op_fn fn, void *arg,
                                      uint32_t timeout_ms, bool *out_timed_out);
long im_uia_heading_to_uia(im_peer_heading_level level);
long im_uia_landmark_to_uia(im_peer_landmark landmark);
HRESULT im_uia_peer_result_to_hr(im_peer_result r);
BSTR im_uia_utf8_to_bstr(const char *utf8, size_t len);
char *im_uia_bstr_to_utf8(const OLECHAR *ws, size_t *out_len);
SAFEARRAY *im_uia_make_runtime_id(uint64_t win_instance_id, im_peer_id peer_id);
SAFEARRAY *im_uia_make_provider_array(im_uia_bridge *bridge, const im_peer_id *ids, uint32_t count);
SAFEARRAY *im_uia_make_bstr_array(const char *const *strs, uint32_t count);
void im_uia_dip_rect_to_screen(const im_uia_bridge *bridge, im_rect dip, struct UiaRect *out_rc);
bool im_uia_screen_to_dip(const im_uia_bridge *bridge, double sx, double sy, im_fixed *out_x, im_fixed *out_y);
bool im_uia_double_to_fixed(double v, im_fixed *out_fx);
double im_uia_fixed_to_double(im_fixed fx);

/* Vtables exported by src/uia_fragment.c and src/uia_patterns.c */
extern const IRawElementProviderFragmentVtbl     g_im_uia_fragment_vtbl;
extern const IRawElementProviderFragmentRootVtbl g_im_uia_fragment_root_vtbl;
void im_uia_init_pattern_vtables(im_uia_provider *prov);
HRESULT im_uia_get_pattern_interface(im_uia_provider *prov, PATTERNID pattern_id, IUnknown **out_unk);
HRESULT im_uia_queue_async_invoke(im_uia_provider *prov);
void im_uia_dispatch_async_invoke(im_uia_bridge *bridge, uint64_t token);
void im_uia_drain_queued_invokes(im_uia_bridge *bridge);

/* Event listener bridge in src/uia_events.c */
void im_uia_peer_listener(im_peer_tree *tree, const im_peer_event *ev, IM_CONTEXT void *ctx);

/* Test-only fault-injection seams (compiled only when IM_UIA_TEST_HOOKS is defined). */
#ifdef IM_UIA_TEST_HOOKS
typedef struct im_uia_test_hooks {
    bool force_dll_load_fail;
    bool hide_notify_export;
    bool force_post_invoke_fail;
    bool force_disconnect_inputsync;
    int32_t fail_bstr_after;   /* >0: fail Nth im_uia_utf8_to_bstr call */
    int32_t fail_sa_after;     /* >0: fail Nth SafeArray creation/put */
} im_uia_test_hooks;
void im_uia_set_test_hooks(const im_uia_test_hooks *hooks);
void im_uia_reset_api_for_test(void);
void im_uia_test_record_notify(void);
int32_t im_uia_test_get_notify_count(void);
void im_uia_test_record_focus_event(void);
int32_t im_uia_test_get_focus_event_count(void);
uint32_t im_uia_test_deferred_disc_pending(void);
uint32_t im_uia_test_deferred_disc_completed(void);
#endif
