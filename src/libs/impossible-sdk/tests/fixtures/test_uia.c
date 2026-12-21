/* Impossible SDK: comprehensive Windows UI Automation integration, lifetime, and fault-injection test fixture. */
#define COBJMACROS
#define CINTERFACE
#define INITGUID
#include <windows.h>
#include <ole2.h>
#include <oleauto.h>
#include <uiautomation.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <math.h>
#include <impossible/window.h>
#include <impossible/uia.h>
#include "../../src/uia_internal.h"
#include "../../ui/peer.h"
#include "../../ui/controls/listview.h"
#include "../../ui/theme.h"

#define TEST_PEER_STATE_DEFAULT (IM_PEER_STATE_ENABLED | IM_PEER_STATE_CONTROL_ELEMENT | IM_PEER_STATE_CONTENT_ELEMENT)

void *im_alloc(size_t n) { return calloc(1, n ? n : 1); }
void im_free(void *p) { free(p); }

static void *test_alloc_fn(void *ctx, size_t n) { (void)ctx; return calloc(1, n ? n : 1); }
static void *test_realloc_fn(void *ctx, void *p, size_t o, size_t n) { (void)ctx; (void)o; return realloc(p, n ? n : 1); }
static void test_free_fn(void *ctx, void *p, size_t s) { (void)ctx; (void)s; free(p); }
static im_allocator test_allocator(void) {
    im_allocator a = { test_alloc_fn, test_realloc_fn, test_free_fn, NULL };
    return a;
}

static im_peer_id make_peer(im_peer_tree *t, im_peer_id parent, const im_peer_desc *d) {
    im_peer_id id = IM_PEER_NONE;
    (void)im_peer_create(t, parent, d, &id);
    return id;
}

static bool test_lv_row_provider(void *ctx, uint32_t index, im_list_item *out) {
    (void)ctx;
    static const char *rows[3] = { "Row 0", "Row 1", "Row 2" };
    memset(out, 0, sizeof(*out));
    if (index < 3u) {
        out->text = rows[index];
        out->text_len = strlen(rows[index]);
        return true;
    }
    return false;
}

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
        return 1; \
    } \
} while (0)

/* --- Shared UI-thread fixture state --- */

typedef struct uia_fixture {
    im_window win;
    im_peer_tree *tree;
    im_peer_id root;
    im_peer_id btn_invoke;
    im_peer_id btn_disabled;
    im_peer_id chk_toggle;
    im_peer_id txt_value;
    im_peer_id txt_readonly;
    im_peer_id txt_password;
    im_peer_id sld_range;
    im_peer_id cmb_expand;
    im_peer_id lst_select;
    im_peer_id lst_item0;
    im_peer_id lst_item1;
    im_peer_id tbl_grid;
    im_peer_id tbl_hdr_row0;
    im_peer_id tbl_hdr_col0;
    im_peer_id tbl_cell;
    im_peer_id drag_src;
    im_peer_id drop_tgt;
    im_peer_id parent_a;
    im_peer_id parent_b;
    im_peer_id child_reparent;
    im_peer_id lv_peer;
    im_listview lv;

    /* Mutable pattern backing state */
    volatile LONG invoke_count;
    volatile LONG disabled_invoke_count;
    volatile LONG modal_active;
    volatile LONG modal_finished;
    HANDLE modal_release_event;
    HANDLE stall_started_event;
    im_peer_toggle_state toggle_state;
    char value_buf[128];
    char password_buf[128];
    im_fixed range_val;
    im_peer_expand_state expand_state;
    bool sel0;
    bool sel1;
    im_fixed scroll_h;
    im_fixed scroll_v;
    bool scrolled_into_view;
    bool lv_realized[4];
    im_peer_window_visual_state win_vis;
    im_peer_window_interaction_state win_interact;
    bool win_closed_by_pattern;
    volatile LONG win_idle_ready;
    im_fixed win_x;
    im_fixed win_y;
    im_fixed win_w;
    im_fixed win_h;
    im_fixed win_rot;
    volatile LONG focus_cb_calls;
    im_peer_id focus_cb_last;
    volatile LONG unrelated_events;
    bool reentrant_close_on_invoke;
    bool reentrant_destroy_on_event;
} uia_fixture;

static void unrelated_listener(im_peer_tree *tree, const im_peer_event *ev, void *ctx) {
    (void)tree; (void)ev;
    uia_fixture *f = (uia_fixture *)ctx;
    if (f) {
        InterlockedIncrement(&f->unrelated_events);
        if (f->reentrant_destroy_on_event && f->tree) {
            f->reentrant_destroy_on_event = false;
            im_uia_detach(&f->win);
            im_peer_tree_destroy(f->tree);
            f->tree = NULL;
        }
    }
}

static bool fixture_focus_cb(im_window *w, im_peer_tree *t, im_peer_id id, void *ctx) {
    (void)w; (void)t;
    uia_fixture *f = (uia_fixture *)ctx;
    if (!f) return false;
    InterlockedIncrement(&f->focus_cb_calls);
    f->focus_cb_last = id;
    return true;
}

/* --- Pattern callbacks --- */

static im_peer_result cb_invoke(im_peer_tree *t, im_peer_id id, void *ctx) {
    (void)t;
    uia_fixture *f = (uia_fixture *)ctx;
    if (id == f->btn_disabled) {
        InterlockedIncrement(&f->disabled_invoke_count);
        return IM_PEER_ERR_DISABLED;
    }
    InterlockedIncrement(&f->invoke_count);
    if (f->reentrant_close_on_invoke) {
        f->reentrant_close_on_invoke = false;
        im_uia_detach(&f->win);
        im_window_close(&f->win);
        im_peer_tree_destroy(f->tree);
        f->tree = NULL;
        return IM_PEER_OK;
    }
    /* Simulate a modal wait released by the client AFTER Invoke returns, proving Invoke is async. */
    InterlockedExchange(&f->modal_active, 1);
    if (f->modal_release_event) {
        WaitForSingleObject(f->modal_release_event, 2000);
    }
    InterlockedExchange(&f->modal_active, 0);
    InterlockedExchange(&f->modal_finished, 1);
    return IM_PEER_OK;
}

static im_peer_result cb_toggle_get(im_peer_tree *t, im_peer_id id, void *ctx, im_peer_toggle_state *out) {
    (void)t; (void)id;
    *out = ((uia_fixture *)ctx)->toggle_state;
    return IM_PEER_OK;
}
static im_peer_result cb_toggle(im_peer_tree *t, im_peer_id id, void *ctx) {
    (void)t; (void)id;
    uia_fixture *f = (uia_fixture *)ctx;
    f->toggle_state = (im_peer_toggle_state)((f->toggle_state + 1) % 3);
    return IM_PEER_OK;
}

static im_peer_result cb_value_get(im_peer_tree *t, im_peer_id id, void *ctx, char *buf, size_t cap, size_t *out_len) {
    (void)t;
    uia_fixture *f = (uia_fixture *)ctx;
    const char *src = f->value_buf;
    if (id == f->txt_password) src = f->password_buf;
    if (id == f->txt_readonly) src = "locked";
    size_t n = strlen(src);
    if (out_len) *out_len = n;
    if (buf && cap > 0) {
        size_t c = n < cap - 1 ? n : cap - 1;
        memcpy(buf, src, c);
        buf[c] = '\0';
    }
    return IM_PEER_OK;
}
static im_peer_result cb_value_ro(im_peer_tree *t, im_peer_id id, void *ctx, bool *ro) {
    (void)t;
    uia_fixture *f = (uia_fixture *)ctx;
    if (ro) *ro = (id == f->txt_readonly);
    return IM_PEER_OK;
}
static im_peer_result cb_value_set(im_peer_tree *t, im_peer_id id, void *ctx, const char *val, size_t len) {
    uia_fixture *f = (uia_fixture *)ctx;
    if (id == f->txt_readonly) return IM_PEER_ERR_READONLY;
    char *dst = (id == f->txt_password) ? f->password_buf : f->value_buf;
    size_t c = len < 127 ? len : 127;
    memcpy(dst, val, c);
    dst[c] = '\0';
    im_peer_event ev = {0};
    ev.kind = IM_PEER_EVENT_PROPERTY_CHANGED;
    ev.peer = id;
    ev.property = IM_PEER_PROP_VALUE;
    im_peer_raise_event(t, &ev);
    return IM_PEER_OK;
}

static im_peer_result cb_range_get(im_peer_tree *t, im_peer_id id, void *ctx, im_peer_range_info *out) {
    (void)t; (void)id;
    uia_fixture *f = (uia_fixture *)ctx;
    out->value = f->range_val;
    out->minimum = 0;
    out->maximum = 100 * IM_ONE;
    out->small_change = 1 * IM_ONE;
    out->large_change = 10 * IM_ONE;
    out->is_read_only = false;
    return IM_PEER_OK;
}
static im_peer_result cb_range_set(im_peer_tree *t, im_peer_id id, void *ctx, im_fixed v) {
    (void)t; (void)id;
    uia_fixture *f = (uia_fixture *)ctx;
    if (v < 0 || v > 100 * IM_ONE) return IM_PEER_ERR_OUT_OF_RANGE;
    f->range_val = v;
    return IM_PEER_OK;
}

static im_peer_result cb_expand_get(im_peer_tree *t, im_peer_id id, void *ctx, im_peer_expand_state *out) {
    (void)t; (void)id;
    *out = ((uia_fixture *)ctx)->expand_state;
    return IM_PEER_OK;
}
static im_peer_result cb_expand(im_peer_tree *t, im_peer_id id, void *ctx) {
    (void)t; (void)id;
    ((uia_fixture *)ctx)->expand_state = IM_EXPAND_EXPANDED;
    return IM_PEER_OK;
}
static im_peer_result cb_collapse(im_peer_tree *t, im_peer_id id, void *ctx) {
    (void)t; (void)id;
    ((uia_fixture *)ctx)->expand_state = IM_EXPAND_COLLAPSED;
    return IM_PEER_OK;
}

static im_peer_result cb_sel_get(im_peer_tree *t, im_peer_id id, void *ctx, im_peer_selection_info *out) {
    (void)t; (void)id; (void)ctx;
    out->can_select_multiple = true;
    out->is_selection_required = false;
    return IM_PEER_OK;
}
static im_peer_result cb_sel_items(im_peer_tree *t, im_peer_id id, void *ctx, im_peer_id *buf, uint32_t cap, uint32_t *out_n) {
    (void)t; (void)id;
    uia_fixture *f = (uia_fixture *)ctx;
    uint32_t n = 0;
    if (f->sel0) { if (buf && n < cap) buf[n] = f->lst_item0; n++; }
    if (f->sel1) { if (buf && n < cap) buf[n] = f->lst_item1; n++; }
    if (out_n) *out_n = n;
    return IM_PEER_OK;
}

static im_peer_result cb_sitem_get(im_peer_tree *t, im_peer_id id, void *ctx, bool *out_sel, im_peer_id *out_container) {
    (void)t;
    uia_fixture *f = (uia_fixture *)ctx;
    if (out_sel) *out_sel = (id == f->lst_item0) ? f->sel0 : f->sel1;
    if (out_container) *out_container = f->lst_select;
    return IM_PEER_OK;
}
static im_peer_result cb_sitem_select(im_peer_tree *t, im_peer_id id, void *ctx) {
    (void)t;
    uia_fixture *f = (uia_fixture *)ctx;
    f->sel0 = (id == f->lst_item0);
    f->sel1 = (id == f->lst_item1);
    return IM_PEER_OK;
}
static im_peer_result cb_sitem_add(im_peer_tree *t, im_peer_id id, void *ctx) {
    (void)t;
    uia_fixture *f = (uia_fixture *)ctx;
    if (id == f->lst_item0) f->sel0 = true;
    if (id == f->lst_item1) f->sel1 = true;
    return IM_PEER_OK;
}
static im_peer_result cb_sitem_remove(im_peer_tree *t, im_peer_id id, void *ctx) {
    (void)t;
    uia_fixture *f = (uia_fixture *)ctx;
    if (id == f->lst_item0) f->sel0 = false;
    if (id == f->lst_item1) f->sel1 = false;
    return IM_PEER_OK;
}

static im_peer_result cb_scroll_get(im_peer_tree *t, im_peer_id id, void *ctx, im_peer_scroll_info *out) {
    (void)t; (void)id;
    uia_fixture *f = (uia_fixture *)ctx;
    out->horizontal_percent = f->scroll_h;
    out->vertical_percent = f->scroll_v;
    out->horizontal_view_size = 50 * IM_ONE;
    out->vertical_view_size = 50 * IM_ONE;
    out->horizontally_scrollable = true;
    out->vertically_scrollable = true;
    return IM_PEER_OK;
}
static im_peer_result cb_scroll(im_peer_tree *t, im_peer_id id, void *ctx, im_peer_scroll_amount h, im_peer_scroll_amount v) {
    (void)t; (void)id;
    uia_fixture *f = (uia_fixture *)ctx;
    if (h == IM_SCROLL_LARGE_INCREMENT) f->scroll_h = 25 * IM_ONE;
    if (v == IM_SCROLL_SMALL_INCREMENT) f->scroll_v = 10 * IM_ONE;
    return IM_PEER_OK;
}
static im_peer_result cb_scroll_set(im_peer_tree *t, im_peer_id id, void *ctx, im_fixed hp, im_fixed vp) {
    (void)t; (void)id;
    uia_fixture *f = (uia_fixture *)ctx;
    if (hp != IM_FIXED_AUTO) {
        if (hp < 0 || hp > 100 * IM_ONE) return IM_PEER_ERR_OUT_OF_RANGE;
        f->scroll_h = hp;
    }
    if (vp != IM_FIXED_AUTO) {
        if (vp < 0 || vp > 100 * IM_ONE) return IM_PEER_ERR_OUT_OF_RANGE;
        f->scroll_v = vp;
    }
    return IM_PEER_OK;
}
static im_peer_result cb_scroll_into_view(im_peer_tree *t, im_peer_id id, void *ctx) {
    (void)t; (void)id;
    ((uia_fixture *)ctx)->scrolled_into_view = true;
    return IM_PEER_OK;
}

static im_peer_result cb_grid_get(im_peer_tree *t, im_peer_id id, void *ctx, int32_t *out_rows, int32_t *out_cols) {
    (void)t; (void)id; (void)ctx;
    if (out_rows) *out_rows = 2;
    if (out_cols) *out_cols = 2;
    return IM_PEER_OK;
}
static im_peer_result cb_grid_item(im_peer_tree *t, im_peer_id id, void *ctx, int32_t r, int32_t c, im_peer_id *out) {
    (void)t; (void)id;
    uia_fixture *f = (uia_fixture *)ctx;
    if (r == 1 && c == 1) { *out = f->tbl_cell; return IM_PEER_OK; }
    return IM_PEER_ERR_OUT_OF_RANGE;
}
static im_peer_result cb_gitem_get(im_peer_tree *t, im_peer_id id, void *ctx, im_peer_grid_item_info *out) {
    (void)t; (void)id;
    uia_fixture *f = (uia_fixture *)ctx;
    out->row = 1; out->column = 1; out->row_span = 1; out->column_span = 1;
    out->containing_grid = f->tbl_grid;
    return IM_PEER_OK;
}
static im_peer_result cb_table_major(im_peer_tree *t, im_peer_id id, void *ctx, im_peer_row_or_column_major *out) {
    (void)t; (void)id; (void)ctx;
    *out = IM_TABLE_ROW_MAJOR;
    return IM_PEER_OK;
}
static im_peer_result cb_table_hdrs(im_peer_tree *t, im_peer_id id, void *ctx, bool col_hdrs, im_peer_id *buf, uint32_t cap, uint32_t *out_n) {
    (void)t; (void)id;
    uia_fixture *f = (uia_fixture *)ctx;
    if (buf && cap >= 1) buf[0] = col_hdrs ? f->tbl_hdr_col0 : f->tbl_hdr_row0;
    if (out_n) *out_n = 1;
    return IM_PEER_OK;
}

static const char *g_drag_effects[] = { "Move", "Copy" };
static im_peer_result cb_drag_get(im_peer_tree *t, im_peer_id id, void *ctx, im_peer_drag_info *out) {
    (void)t; (void)id; (void)ctx;
    out->is_grabbed = true;
    out->drop_effect = "Move";
    out->drop_effects = g_drag_effects;
    out->drop_effect_count = 2u;
    return IM_PEER_OK;
}
static im_peer_result cb_drag_grabbed(im_peer_tree *t, im_peer_id id, void *ctx, im_peer_id *buf, uint32_t cap, uint32_t *out_n) {
    (void)t; (void)id;
    uia_fixture *f = (uia_fixture *)ctx;
    if (buf && cap >= 1) buf[0] = f->drag_src;
    if (out_n) *out_n = 1u;
    return IM_PEER_OK;
}
static const char *g_drop_effects[] = { "Copy" };
static im_peer_result cb_drop_get(im_peer_tree *t, im_peer_id id, void *ctx, im_peer_drop_target_info *out) {
    (void)t; (void)id; (void)ctx;
    out->drop_target_effect = "Copy";
    out->drop_target_effects = g_drop_effects;
    out->drop_target_effect_count = 1u;
    return IM_PEER_OK;
}

static im_peer_result cb_win_get(im_peer_tree *t, im_peer_id id, void *ctx, im_peer_window_info *out) {
    (void)t; (void)id;
    uia_fixture *f = (uia_fixture *)ctx;
    out->can_maximize = true;
    out->can_minimize = true;
    out->is_modal = false;
    out->is_topmost = false;
    out->visual_state = f->win_vis;
    out->interaction_state = f->win_interact;
    return IM_PEER_OK;
}
static im_peer_result cb_win_set_vis(im_peer_tree *t, im_peer_id id, void *ctx, im_peer_window_visual_state s) {
    (void)t; (void)id;
    ((uia_fixture *)ctx)->win_vis = s;
    return IM_PEER_OK;
}
static im_peer_result cb_win_close(im_peer_tree *t, im_peer_id id, void *ctx) {
    (void)t; (void)id;
    ((uia_fixture *)ctx)->win_closed_by_pattern = true;
    return IM_PEER_OK;
}
static im_peer_result cb_win_wait_idle(im_peer_tree *t, im_peer_id id, void *ctx, int32_t ms, bool *out_idle) {
    (void)t; (void)id; (void)ms;
    uia_fixture *f = (uia_fixture *)ctx;
    *out_idle = (InterlockedCompareExchange(&f->win_idle_ready, 0, 0) != 0);
    return IM_PEER_OK;
}

static im_peer_result cb_xform_get(im_peer_tree *t, im_peer_id id, void *ctx, im_peer_transform_info *out) {
    (void)t; (void)id; (void)ctx;
    out->can_move = true; out->can_resize = true; out->can_rotate = true;
    return IM_PEER_OK;
}
static im_peer_result cb_xform_move(im_peer_tree *t, im_peer_id id, void *ctx, im_fixed x, im_fixed y) {
    (void)t; (void)id;
    uia_fixture *f = (uia_fixture *)ctx;
    f->win_x = x; f->win_y = y;
    return IM_PEER_OK;
}
static im_peer_result cb_xform_resize(im_peer_tree *t, im_peer_id id, void *ctx, im_fixed w, im_fixed h) {
    (void)t; (void)id;
    uia_fixture *f = (uia_fixture *)ctx;
    f->win_w = w; f->win_h = h;
    return IM_PEER_OK;
}
static im_peer_result cb_xform_rotate(im_peer_tree *t, im_peer_id id, void *ctx, im_fixed deg) {
    (void)t; (void)id;
    ((uia_fixture *)ctx)->win_rot = deg;
    return IM_PEER_OK;
}

static void dummy_paint(im_window *w, im_canvas *c) { (void)w; (void)c; }

static bool fixture_init(uia_fixture *f) {
    memset(f, 0, sizeof(*f));
    strcpy(f->value_buf, "hello");
    strcpy(f->password_buf, "TopSecret42!");
    f->range_val = 20 * IM_ONE;
    f->expand_state = IM_EXPAND_COLLAPSED;
    f->sel0 = true;
    f->scroll_h = 0;
    f->scroll_v = 0;
    f->win_vis = IM_WINDOW_VISUAL_NORMAL;
    f->win_interact = IM_WINDOW_INTERACTION_READY_FOR_USER_INTERACTION;
    f->modal_release_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    f->stall_started_event = CreateEventW(NULL, TRUE, FALSE, NULL);

    memset(&f->win, 0, sizeof(f->win));
    f->win.title = L"UIA Test Fixture";
    f->win.width = 640;
    f->win.height = 480;
    f->win.paint = dummy_paint;
    if (!im_window_open(&f->win, true)) return false;

    f->tree = (im_peer_tree *)calloc(1, sizeof(im_peer_tree));
    if (!f->tree || im_peer_tree_init(f->tree, test_allocator()) != IM_PEER_OK) return false;

    im_peer_desc d = {0};
    d.role = IM_ROLE_WINDOW; d.explicit_name = "UIA Test Fixture"; d.automation_id = "fixture_root";
    d.state_flags = TEST_PEER_STATE_DEFAULT | IM_PEER_STATE_KEYBOARD_FOCUSABLE;
    d.bounds = (im_rect){ 0, 0, 640 * IM_ONE, 480 * IM_ONE };
    f->root = make_peer(f->tree, IM_PEER_NONE, &d);

    /* Root Window + Transform patterns */
    static const im_peer_pattern_ops root_ops = {
        .window_get = cb_win_get,
        .window_set_visual_state = cb_win_set_vis,
        .window_close = cb_win_close,
        .window_wait_for_input_idle = cb_win_wait_idle,
        .transform_get = cb_xform_get,
        .transform_move = cb_xform_move,
        .transform_resize = cb_xform_resize,
        .transform_rotate = cb_xform_rotate,
    };
    im_peer_set_patterns(f->tree, f->root, IM_PAT_WINDOW | IM_PAT_TRANSFORM, &root_ops, f);

    /* Invoke button */
    d = (im_peer_desc){0};
    d.role = IM_ROLE_BUTTON; d.explicit_name = "Run Action"; d.automation_id = "btn_invoke";
    d.state_flags = TEST_PEER_STATE_DEFAULT | IM_PEER_STATE_KEYBOARD_FOCUSABLE;
    d.bounds = (im_rect){ 20 * IM_ONE, 20 * IM_ONE, 140 * IM_ONE, 60 * IM_ONE };
    f->btn_invoke = make_peer(f->tree, f->root, &d);
    static const im_peer_pattern_ops inv_ops = { .invoke = cb_invoke };
    im_peer_set_patterns(f->tree, f->btn_invoke, IM_PAT_INVOKE, &inv_ops, f);

    /* Disabled button */
    d.explicit_name = "Disabled Action"; d.automation_id = "btn_disabled";
    d.state_flags = IM_PEER_STATE_CONTROL_ELEMENT | IM_PEER_STATE_CONTENT_ELEMENT; /* ENABLED cleared */
    d.bounds = (im_rect){ 160 * IM_ONE, 20 * IM_ONE, 280 * IM_ONE, 60 * IM_ONE };
    f->btn_disabled = make_peer(f->tree, f->root, &d);
    im_peer_set_patterns(f->tree, f->btn_disabled, IM_PAT_INVOKE, &inv_ops, f);

    /* Toggle checkbox */
    d = (im_peer_desc){0};
    d.role = IM_ROLE_CHECKBOX; d.explicit_name = "Enable Feature"; d.automation_id = "chk_toggle";
    d.state_flags = TEST_PEER_STATE_DEFAULT | IM_PEER_STATE_KEYBOARD_FOCUSABLE;
    d.bounds = (im_rect){ 20 * IM_ONE, 80 * IM_ONE, 180 * IM_ONE, 110 * IM_ONE };
    f->chk_toggle = make_peer(f->tree, f->root, &d);
    static const im_peer_pattern_ops tog_ops = { .get_toggle_state = cb_toggle_get, .toggle = cb_toggle };
    im_peer_set_patterns(f->tree, f->chk_toggle, IM_PAT_TOGGLE, &tog_ops, f);

    /* Value edit, readonly edit, password edit */
    static const im_peer_pattern_ops val_ops = { .get_value = cb_value_get, .set_value = cb_value_set, .value_is_readonly = cb_value_ro };
    d = (im_peer_desc){0};
    d.role = IM_ROLE_EDIT; d.explicit_name = "Plain Input"; d.automation_id = "txt_value";
    d.state_flags = TEST_PEER_STATE_DEFAULT | IM_PEER_STATE_KEYBOARD_FOCUSABLE;
    d.bounds = (im_rect){ 20 * IM_ONE, 120 * IM_ONE, 200 * IM_ONE, 150 * IM_ONE };
    f->txt_value = make_peer(f->tree, f->root, &d);
    im_peer_set_patterns(f->tree, f->txt_value, IM_PAT_VALUE, &val_ops, f);

    d.explicit_name = "Readonly Input"; d.automation_id = "txt_readonly";
    d.bounds = (im_rect){ 210 * IM_ONE, 120 * IM_ONE, 380 * IM_ONE, 150 * IM_ONE };
    f->txt_readonly = make_peer(f->tree, f->root, &d);
    im_peer_set_patterns(f->tree, f->txt_readonly, IM_PAT_VALUE, &val_ops, f);

    d.explicit_name = "Password Input"; d.automation_id = "txt_password";
    d.state_flags = TEST_PEER_STATE_DEFAULT | IM_PEER_STATE_KEYBOARD_FOCUSABLE | IM_PEER_STATE_PASSWORD;
    d.bounds = (im_rect){ 390 * IM_ONE, 120 * IM_ONE, 560 * IM_ONE, 150 * IM_ONE };
    f->txt_password = make_peer(f->tree, f->root, &d);
    im_peer_set_patterns(f->tree, f->txt_password, IM_PAT_VALUE, &val_ops, f);

    /* RangeValue slider */
    d = (im_peer_desc){0};
    d.role = IM_ROLE_SLIDER; d.explicit_name = "Volume"; d.automation_id = "sld_range";
    d.state_flags = TEST_PEER_STATE_DEFAULT | IM_PEER_STATE_KEYBOARD_FOCUSABLE;
    d.bounds = (im_rect){ 20 * IM_ONE, 160 * IM_ONE, 220 * IM_ONE, 190 * IM_ONE };
    f->sld_range = make_peer(f->tree, f->root, &d);
    static const im_peer_pattern_ops rng_ops = { .range_get = cb_range_get, .range_set_value = cb_range_set };
    im_peer_set_patterns(f->tree, f->sld_range, IM_PAT_RANGE_VALUE, &rng_ops, f);

    /* ExpandCollapse combobox */
    d = (im_peer_desc){0};
    d.role = IM_ROLE_COMBOBOX; d.explicit_name = "Options"; d.automation_id = "cmb_expand";
    d.state_flags = TEST_PEER_STATE_DEFAULT | IM_PEER_STATE_KEYBOARD_FOCUSABLE;
    d.bounds = (im_rect){ 20 * IM_ONE, 200 * IM_ONE, 220 * IM_ONE, 230 * IM_ONE };
    f->cmb_expand = make_peer(f->tree, f->root, &d);
    static const im_peer_pattern_ops exp_ops = { .get_expand_state = cb_expand_get, .expand = cb_expand, .collapse = cb_collapse };
    im_peer_set_patterns(f->tree, f->cmb_expand, IM_PAT_EXPAND_COLLAPSE, &exp_ops, f);

    /* Selection + Scroll list with 2 items (SelectionItem + ScrollItem) */
    d = (im_peer_desc){0};
    d.role = IM_ROLE_LIST; d.explicit_name = "Items"; d.automation_id = "lst_select";
    d.state_flags = TEST_PEER_STATE_DEFAULT;
    d.bounds = (im_rect){ 20 * IM_ONE, 240 * IM_ONE, 220 * IM_ONE, 320 * IM_ONE };
    f->lst_select = make_peer(f->tree, f->root, &d);
    static const im_peer_pattern_ops lst_ops = {
        .selection_get = cb_sel_get, .selection_get_items = cb_sel_items,
        .scroll_get = cb_scroll_get, .scroll = cb_scroll, .scroll_set_percent = cb_scroll_set,
    };
    im_peer_set_patterns(f->tree, f->lst_select, IM_PAT_SELECTION | IM_PAT_SCROLL, &lst_ops, f);

    static const im_peer_pattern_ops sitem_ops = {
        .selection_item_is_selected = cb_sitem_get, .selection_item_select = cb_sitem_select,
        .selection_item_add = cb_sitem_add, .selection_item_remove = cb_sitem_remove,
        .scroll_into_view = cb_scroll_into_view,
    };
    d.role = IM_ROLE_LISTITEM; d.explicit_name = "Item Zero"; d.automation_id = "lst_item0";
    d.bounds = (im_rect){ 24 * IM_ONE, 244 * IM_ONE, 216 * IM_ONE, 276 * IM_ONE };
    f->lst_item0 = make_peer(f->tree, f->lst_select, &d);
    im_peer_set_patterns(f->tree, f->lst_item0, IM_PAT_SELECTION_ITEM | IM_PAT_SCROLL_ITEM, &sitem_ops, f);
    d.explicit_name = "Item One"; d.automation_id = "lst_item1";
    d.bounds = (im_rect){ 24 * IM_ONE, 280 * IM_ONE, 216 * IM_ONE, 312 * IM_ONE };
    f->lst_item1 = make_peer(f->tree, f->lst_select, &d);
    im_peer_set_patterns(f->tree, f->lst_item1, IM_PAT_SELECTION_ITEM | IM_PAT_SCROLL_ITEM, &sitem_ops, f);

    /* Table + Grid + TableItem + GridItem with row/col headers */
    d = (im_peer_desc){0};
    d.role = IM_ROLE_TABLE; d.explicit_name = "Metrics"; d.automation_id = "tbl_grid";
    d.state_flags = TEST_PEER_STATE_DEFAULT;
    d.bounds = (im_rect){ 240 * IM_ONE, 200 * IM_ONE, 500 * IM_ONE, 320 * IM_ONE };
    f->tbl_grid = make_peer(f->tree, f->root, &d);
    static const im_peer_pattern_ops tbl_ops = {
        .grid_get = cb_grid_get, .grid_get_item = cb_grid_item,
        .table_get_major = cb_table_major, .table_get_headers = cb_table_hdrs,
    };
    im_peer_set_patterns(f->tree, f->tbl_grid, IM_PAT_GRID | IM_PAT_TABLE, &tbl_ops, f);

    d.role = IM_ROLE_HEADERITEM; d.explicit_name = "RowHdr0"; d.automation_id = "tbl_hdr_row0";
    f->tbl_hdr_row0 = make_peer(f->tree, f->tbl_grid, &d);
    d.explicit_name = "ColHdr0"; d.automation_id = "tbl_hdr_col0";
    f->tbl_hdr_col0 = make_peer(f->tree, f->tbl_grid, &d);
    d.role = IM_ROLE_DATAITEM; d.explicit_name = "Cell 1,1"; d.automation_id = "tbl_cell";
    f->tbl_cell = make_peer(f->tree, f->tbl_grid, &d);
    static const im_peer_pattern_ops cell_ops = {
        .grid_item_get = cb_gitem_get,
        .table_item_get_headers = cb_table_hdrs,
    };
    im_peer_set_patterns(f->tree, f->tbl_cell, IM_PAT_GRID_ITEM | IM_PAT_TABLE_ITEM, &cell_ops, f);

    /* Drag + DropTarget */
    d = (im_peer_desc){0};
    d.role = IM_ROLE_GROUP; d.explicit_name = "Drag Source"; d.automation_id = "drag_src";
    d.state_flags = TEST_PEER_STATE_DEFAULT;
    d.bounds = (im_rect){ 240 * IM_ONE, 330 * IM_ONE, 340 * IM_ONE, 370 * IM_ONE };
    f->drag_src = make_peer(f->tree, f->root, &d);
    static const im_peer_pattern_ops drg_ops = {
        .drag_get = cb_drag_get, .drag_get_grabbed_items = cb_drag_grabbed,
    };
    im_peer_set_patterns(f->tree, f->drag_src, IM_PAT_DRAG, &drg_ops, f);

    d.explicit_name = "Drop Target"; d.automation_id = "drop_tgt";
    d.bounds = (im_rect){ 360 * IM_ONE, 330 * IM_ONE, 460 * IM_ONE, 370 * IM_ONE };
    f->drop_tgt = make_peer(f->tree, f->root, &d);
    static const im_peer_pattern_ops drp_ops = { .drop_target_get = cb_drop_get };
    im_peer_set_patterns(f->tree, f->drop_tgt, IM_PAT_DROP_TARGET, &drp_ops, f);

    /* Real ListView (ItemContainer + VirtualizedItem) */
    im_palette pal = {0};
    im_listview_init(&f->lv, test_allocator(), &pal);
    im_listview_set_items(&f->lv, 3u, test_lv_row_provider, f);
    im_listview_set_row_count(&f->lv, 3u, 32 * IM_ONE); /* Row 0 realized, Row 1/2 unrealized! */
    f->lv_peer = IM_PEER_NONE;
    if (im_listview_create_peer(&f->lv, f->tree, f->root, &f->lv_peer) == IM_PEER_OK) {
        im_peer_set_name(f->tree, f->lv_peer, "Virtual List", 12u);
        im_peer_set_automation_id(f->tree, f->lv_peer, "lv_peer", 7u);
    }

    /* Reparenting / descendant effective-state test containers */
    d = (im_peer_desc){0};
    d.role = IM_ROLE_GROUP; d.explicit_name = "Parent A"; d.automation_id = "parent_a";
    d.state_flags = TEST_PEER_STATE_DEFAULT;
    f->parent_a = make_peer(f->tree, f->root, &d);

    d.explicit_name = "Parent B"; d.automation_id = "parent_b";
    d.state_flags = IM_PEER_STATE_CONTROL_ELEMENT | IM_PEER_STATE_CONTENT_ELEMENT; /* disabled! */
    f->parent_b = make_peer(f->tree, f->root, &d);

    d.role = IM_ROLE_BUTTON; d.explicit_name = "Moving Child"; d.automation_id = "child_reparent";
    d.state_flags = TEST_PEER_STATE_DEFAULT;
    f->child_reparent = make_peer(f->tree, f->parent_a, &d);

    return true;
}

/* --- Mode 1: Idle zero-DLL-load + unrelated listener preservation --- */
static int run_mode_idle(void) {
    uia_fixture f;
    CHECK(fixture_init(&f), "fixture_init");
    uint64_t ulid = 0;
    CHECK(im_peer_add_listener(f.tree, unrelated_listener, &f, &ulid) == IM_PEER_OK, "add unrelated listener");
    CHECK(im_uia_attach(&f.win, f.tree), "im_uia_attach");
    CHECK(!im_uia_is_active(&f.win), "must be inactive while idle");
    CHECK(im_uia_provider_count(&f.win) == 0u, "must allocate 0 providers while idle");
    CHECK(GetModuleHandleW(L"uiautomationcore.dll") == NULL, "must not load uiautomationcore.dll while idle");

    im_peer_set_name(f.tree, f.btn_invoke, "Updated While Idle", 18u);
    CHECK(f.unrelated_events >= 1, "unrelated listener must still fire while UIA attached");
    CHECK(!im_uia_is_active(&f.win), "still inactive after peer mutations");
    CHECK(im_uia_provider_count(&f.win) == 0u, "still 0 providers after peer mutations");
    CHECK(GetModuleHandleW(L"uiautomationcore.dll") == NULL, "still no uiautomationcore.dll loaded");

    LONG before = f.unrelated_events;
    im_uia_detach(&f.win);
    im_peer_set_name(f.tree, f.btn_invoke, "Updated After Detach", 20u);
    CHECK(f.unrelated_events > before, "unrelated listener must survive im_uia_detach");

    im_window_close(&f.win);
    im_peer_tree_destroy(f.tree);
    printf("UIA_IDLE_OK\n");
    return 0;
}

/* --- Mode 2: Full IUIAutomation client + all 19 patterns + events --- */

typedef struct ev_counts {
    IUIAutomationPropertyChangedEventHandler prop_iface;
    IUIAutomationStructureChangedEventHandler struct_iface;
    IUIAutomationFocusChangedEventHandler focus_iface;
    IUIAutomationEventHandler auto_ev_iface;
    IUIAutomationNotificationEventHandler notify_iface;
    LONG refcount;
    volatile LONG prop_bounds_hits;
    volatile LONG prop_bounds_valid;
    volatile LONG prop_enabled_hits;
    volatile LONG prop_offscreen_hits;
    volatile LONG prop_value_hits;
    volatile LONG prop_password_leaked;
    volatile LONG struct_added_hits;
    volatile LONG struct_removed_hits;
    volatile LONG struct_removed_rtid_ok;
    volatile LONG prop_has_focus_hits;
    volatile LONG focus_event_hits;
    volatile LONG invoke_event_hits;
    volatile LONG notify_client_hits;
    volatile LONG notify_payload_ok;
} ev_counts;

static HRESULT STDMETHODCALLTYPE ev_prop_qi(IUIAutomationPropertyChangedEventHandler *s, REFIID riid, void **ppv) {
    ev_counts *c = (ev_counts *)s;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IUIAutomationPropertyChangedEventHandler)) {
        InterlockedIncrement(&c->refcount); *ppv = &c->prop_iface; return S_OK;
    }
    *ppv = NULL; return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE ev_prop_addref(IUIAutomationPropertyChangedEventHandler *s) {
    return (ULONG)InterlockedIncrement(&((ev_counts *)s)->refcount);
}
static ULONG STDMETHODCALLTYPE ev_prop_release(IUIAutomationPropertyChangedEventHandler *s) {
    return (ULONG)InterlockedDecrement(&((ev_counts *)s)->refcount);
}
static HRESULT STDMETHODCALLTYPE ev_prop_handle(IUIAutomationPropertyChangedEventHandler *s, IUIAutomationElement *sender, PROPERTYID pid, VARIANT newVal) {
    (void)sender;
    ev_counts *c = (ev_counts *)s;
    if (pid == UIA_BoundingRectanglePropertyId) {
        InterlockedIncrement(&c->prop_bounds_hits);
        if (newVal.vt == (VT_R8 | VT_ARRAY) && newVal.parray) {
            LONG lb = 0, ub = -1;
            if (SUCCEEDED(SafeArrayGetLBound(newVal.parray, 1, &lb)) &&
                SUCCEEDED(SafeArrayGetUBound(newVal.parray, 1, &ub)) && (ub - lb + 1) == 4) {
                double w = 0.0, h = 0.0;
                LONG i2 = lb + 2, i3 = lb + 3;
                SafeArrayGetElement(newVal.parray, &i2, &w);
                SafeArrayGetElement(newVal.parray, &i3, &h);
                if (w > 100.0 && h > 30.0) InterlockedIncrement(&c->prop_bounds_valid);
            }
        }
    }
    if (pid == UIA_IsEnabledPropertyId) InterlockedIncrement(&c->prop_enabled_hits);
    if (pid == UIA_IsOffscreenPropertyId) InterlockedIncrement(&c->prop_offscreen_hits);
    if (pid == UIA_HasKeyboardFocusPropertyId) InterlockedIncrement(&c->prop_has_focus_hits);
    if (pid == UIA_ValueValuePropertyId) {
        InterlockedIncrement(&c->prop_value_hits);
        if (newVal.vt == VT_BSTR && newVal.bstrVal && wcsstr(newVal.bstrVal, L"Secret") != NULL) {
            InterlockedIncrement(&c->prop_password_leaked);
        }
    }
    return S_OK;
}
static IUIAutomationPropertyChangedEventHandlerVtbl g_ev_prop_vtbl = {
    ev_prop_qi, ev_prop_addref, ev_prop_release, ev_prop_handle
};

static ev_counts *struct_to_c(IUIAutomationStructureChangedEventHandler *s) {
    return (ev_counts *)((char *)s - offsetof(ev_counts, struct_iface));
}
static HRESULT STDMETHODCALLTYPE ev_struct_qi(IUIAutomationStructureChangedEventHandler *s, REFIID riid, void **ppv) {
    ev_counts *c = struct_to_c(s);
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IUIAutomationStructureChangedEventHandler)) {
        InterlockedIncrement(&c->refcount); *ppv = &c->struct_iface; return S_OK;
    }
    *ppv = NULL; return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE ev_struct_addref(IUIAutomationStructureChangedEventHandler *s) {
    return (ULONG)InterlockedIncrement(&struct_to_c(s)->refcount);
}
static ULONG STDMETHODCALLTYPE ev_struct_release(IUIAutomationStructureChangedEventHandler *s) {
    return (ULONG)InterlockedDecrement(&struct_to_c(s)->refcount);
}
static HRESULT STDMETHODCALLTYPE ev_struct_handle(IUIAutomationStructureChangedEventHandler *s, IUIAutomationElement *sender, enum StructureChangeType ct, SAFEARRAY *rtid) {
    (void)sender;
    ev_counts *c = struct_to_c(s);
    if (ct == StructureChangeType_ChildAdded) InterlockedIncrement(&c->struct_added_hits);
    if (ct == StructureChangeType_ChildRemoved) {
        InterlockedIncrement(&c->struct_removed_hits);
        if (rtid) {
            LONG lb = 0, ub = -1;
            if (SUCCEEDED(SafeArrayGetLBound(rtid, 1, &lb)) &&
                SUCCEEDED(SafeArrayGetUBound(rtid, 1, &ub)) && (ub - lb + 1) >= 4) {
                InterlockedIncrement(&c->struct_removed_rtid_ok);
            }
        }
    }
    return S_OK;
}
static IUIAutomationStructureChangedEventHandlerVtbl g_ev_struct_vtbl = {
    ev_struct_qi, ev_struct_addref, ev_struct_release, ev_struct_handle
};

static ev_counts *focus_to_c(IUIAutomationFocusChangedEventHandler *s) {
    return (ev_counts *)((char *)s - offsetof(ev_counts, focus_iface));
}
static HRESULT STDMETHODCALLTYPE ev_focus_qi(IUIAutomationFocusChangedEventHandler *s, REFIID riid, void **ppv) {
    ev_counts *c = focus_to_c(s);
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IUIAutomationFocusChangedEventHandler)) {
        InterlockedIncrement(&c->refcount); *ppv = &c->focus_iface; return S_OK;
    }
    *ppv = NULL; return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE ev_focus_addref(IUIAutomationFocusChangedEventHandler *s) {
    return (ULONG)InterlockedIncrement(&focus_to_c(s)->refcount);
}
static ULONG STDMETHODCALLTYPE ev_focus_release(IUIAutomationFocusChangedEventHandler *s) {
    return (ULONG)InterlockedDecrement(&focus_to_c(s)->refcount);
}
static HRESULT STDMETHODCALLTYPE ev_focus_handle(IUIAutomationFocusChangedEventHandler *s, IUIAutomationElement *sender) {
    (void)sender;
    InterlockedIncrement(&focus_to_c(s)->focus_event_hits);
    return S_OK;
}
static IUIAutomationFocusChangedEventHandlerVtbl g_ev_focus_vtbl = {
    ev_focus_qi, ev_focus_addref, ev_focus_release, ev_focus_handle
};

static ev_counts *aev_to_c(IUIAutomationEventHandler *s) {
    return (ev_counts *)((char *)s - offsetof(ev_counts, auto_ev_iface));
}
static HRESULT STDMETHODCALLTYPE ev_auto_qi(IUIAutomationEventHandler *s, REFIID riid, void **ppv) {
    ev_counts *c = aev_to_c(s);
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IUIAutomationEventHandler)) {
        InterlockedIncrement(&c->refcount); *ppv = &c->auto_ev_iface; return S_OK;
    }
    *ppv = NULL; return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE ev_auto_addref(IUIAutomationEventHandler *s) {
    return (ULONG)InterlockedIncrement(&aev_to_c(s)->refcount);
}
static ULONG STDMETHODCALLTYPE ev_auto_release(IUIAutomationEventHandler *s) {
    return (ULONG)InterlockedDecrement(&aev_to_c(s)->refcount);
}
static HRESULT STDMETHODCALLTYPE ev_auto_handle(IUIAutomationEventHandler *s, IUIAutomationElement *sender, EVENTID eid) {
    (void)sender;
    if (eid == UIA_Invoke_InvokedEventId) InterlockedIncrement(&aev_to_c(s)->invoke_event_hits);
    return S_OK;
}
static IUIAutomationEventHandlerVtbl g_ev_auto_vtbl = {
    ev_auto_qi, ev_auto_addref, ev_auto_release, ev_auto_handle
};

static ev_counts *not_to_c(IUIAutomationNotificationEventHandler *s) {
    return (ev_counts *)((char *)s - offsetof(ev_counts, notify_iface));
}
static HRESULT STDMETHODCALLTYPE ev_not_qi(IUIAutomationNotificationEventHandler *s, REFIID riid, void **ppv) {
    ev_counts *c = not_to_c(s);
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IUIAutomationNotificationEventHandler)) {
        InterlockedIncrement(&c->refcount); *ppv = &c->notify_iface; return S_OK;
    }
    *ppv = NULL; return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE ev_not_addref(IUIAutomationNotificationEventHandler *s) {
    return (ULONG)InterlockedIncrement(&not_to_c(s)->refcount);
}
static ULONG STDMETHODCALLTYPE ev_not_release(IUIAutomationNotificationEventHandler *s) {
    return (ULONG)InterlockedDecrement(&not_to_c(s)->refcount);
}
static HRESULT STDMETHODCALLTYPE ev_not_handle(IUIAutomationNotificationEventHandler *s, IUIAutomationElement *sender,
                                               enum NotificationKind nk, enum NotificationProcessing np,
                                               BSTR display, BSTR activity) {
    (void)sender; (void)nk; (void)np;
    ev_counts *c = not_to_c(s);
    InterlockedIncrement(&c->notify_client_hits);
    if (display && wcscmp(display, L"Saved") == 0 && activity && wcscmp(activity, L"save-1") == 0) {
        InterlockedIncrement(&c->notify_payload_ok);
    }
    return S_OK;
}
static IUIAutomationNotificationEventHandlerVtbl g_ev_notify_vtbl = {
    ev_not_qi, ev_not_addref, ev_not_release, ev_not_handle
};

static IUIAutomationElement *find_string(IUIAutomation *uia, IUIAutomationElement *root, PROPERTYID prop, const wchar_t *aid) {
    VARIANT v; VariantInit(&v);
    v.vt = VT_BSTR;
    v.bstrVal = SysAllocString(aid);
    IUIAutomationCondition *cond = NULL;
    IUIAutomation_CreatePropertyCondition(uia, prop, v, &cond);
    VariantClear(&v);
    if (!cond) return NULL;
    IUIAutomationElement *el = NULL;
    IUIAutomationElement_FindFirst(root, TreeScope_Descendants, cond, &el);
    IUIAutomationCondition_Release(cond);
    return el;
}

static IUIAutomationElement *find_by_aid(IUIAutomation *uia, IUIAutomationElement *root, const wchar_t *aid) {
    return find_string(uia, root, UIA_AutomationIdPropertyId, aid);
}

typedef struct client_thread_ctx {
    uia_fixture *f;
    HWND hwnd;
    DWORD ui_tid;
    int rc;
} client_thread_ctx;

#define WM_UIA_TEST_MUTATE (WM_APP + 40)
#define WM_UIA_TEST_STALL  (WM_APP + 41)
#define WM_UIA_TEST_SETDPI (WM_APP + 42)

static DWORD WINAPI client_full_thread(LPVOID raw) {
    client_thread_ctx *ctx = (client_thread_ctx *)raw;
    uia_fixture *f = ctx->f;
    ctx->rc = 1;

    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr)) { fprintf(stderr, "CoInitializeEx failed 0x%08lx\n", (unsigned long)hr); return 1; }

    IUIAutomation *uia = NULL;
    hr = CoCreateInstance(&CLSID_CUIAutomation8, NULL, CLSCTX_INPROC_SERVER, &IID_IUIAutomation, (void **)&uia);
    if (FAILED(hr) || !uia) { fprintf(stderr, "CoCreateInstance CUIAutomation8 failed 0x%08lx\n", (unsigned long)hr); CoUninitialize(); return 1; }

    /* 1. Access root while NO event listeners are registered (UiaClientsAreListening() == FALSE). */
    IUIAutomationElement *root = NULL;
    hr = IUIAutomation_ElementFromHandle(uia, ctx->hwnd, &root);
    if (FAILED(hr) || !root) { fprintf(stderr, "ElementFromHandle failed 0x%08lx\n", (unsigned long)hr); goto done; }

    BSTR root_name = NULL;
    IUIAutomationElement_get_CurrentName(root, &root_name);
    if (!root_name || wcscmp(root_name, L"UIA Test Fixture") != 0) {
        fprintf(stderr, "root name mismatch\n");
        if (root_name) SysFreeString(root_name);
        goto done;
    }
    SysFreeString(root_name);

    /* Verify unsolicited / mismatched IM_MSG_UIA_CALL is rejected cleanly without crashing! */
    LRESULT bad_call = SendMessageW(ctx->hwnd, IM_MSG_UIA_CALL, (WPARAM)999999u, (LPARAM)0xDEADBEEFull);
    if (bad_call != 0) { fprintf(stderr, "unsolicited IM_MSG_UIA_CALL was not rejected\n"); goto done; }

    /* 2. Check Window + Transform patterns on root, including WaitForInputIdle timeout -> ready. */
    IUIAutomationWindowPattern *winp = NULL;
    if (FAILED(IUIAutomationElement_GetCurrentPatternAs(root, UIA_WindowPatternId, &IID_IUIAutomationWindowPattern, (void **)&winp)) || !winp) {
        fprintf(stderr, "WindowPattern missing on root\n"); goto done;
    }
    BOOL idle = TRUE;
    /* Set win_idle_ready = 1 BEFORE stalling so an immediate-FALSE bug cannot pass,
       wait for stall_started_event so the UI thread is confirmed inside Sleep(140),
       and assert BOTH lower (>= 25 ms) and upper (< 110 ms) bounds on WaitForInputIdle(40). */
    InterlockedExchange(&f->win_idle_ready, 1);
    ResetEvent(f->stall_started_event);
    PostMessageW(ctx->hwnd, WM_UIA_TEST_STALL, 140, 0);
    if (WaitForSingleObject(f->stall_started_event, 2000) != WAIT_OBJECT_0) {
        fprintf(stderr, "UI stall never started\n"); goto done;
    }
    ULONGLONG idle_t0 = GetTickCount64();
    hr = IUIAutomationWindowPattern_WaitForInputIdle(winp, 40, &idle);
    ULONGLONG idle_dt = GetTickCount64() - idle_t0;
    if (FAILED(hr) || idle != FALSE || idle_dt < 25u || idle_dt >= 110u) {
        fprintf(stderr, "WaitForInputIdle bounded timeout failed: hr=0x%08lx idle=%d dt=%llu ms\n",
                (unsigned long)hr, (int)idle, (unsigned long long)idle_dt);
        goto done;
    }
    Sleep(140); /* let stall finish */
    hr = IUIAutomationWindowPattern_WaitForInputIdle(winp, 100, &idle);
    if (FAILED(hr) || idle != TRUE) { fprintf(stderr, "WaitForInputIdle expected TRUE after stall\n"); goto done; }
    enum WindowInteractionState wis = WindowInteractionState_Running;
    IUIAutomationWindowPattern_get_CurrentWindowInteractionState(winp, &wis);
    if (wis != WindowInteractionState_ReadyForUserInteraction) { fprintf(stderr, "WindowInteractionState mismatch\n"); goto done; }
    IUIAutomationWindowPattern_SetWindowVisualState(winp, WindowVisualState_Maximized);
    if (f->win_vis != IM_WINDOW_VISUAL_MAXIMIZED) { fprintf(stderr, "SetWindowVisualState failed\n"); goto done; }
    IUIAutomationWindowPattern_Close(winp);
    if (!f->win_closed_by_pattern) { fprintf(stderr, "WindowPattern.Close failed\n"); goto done; }
    IUIAutomationWindowPattern_Release(winp);

    IUIAutomationTransformPattern *xfp = NULL;
    if (FAILED(IUIAutomationElement_GetCurrentPatternAs(root, UIA_TransformPatternId, &IID_IUIAutomationTransformPattern, (void **)&xfp)) || !xfp) {
        fprintf(stderr, "TransformPattern missing\n"); goto done;
    }
    IUIAutomationTransformPattern_Move(xfp, -10.0, 20.0);
    IUIAutomationTransformPattern_Resize(xfp, 500.0, 400.0);
    IUIAutomationTransformPattern_Rotate(xfp, 45.0);
    if (f->win_x != -10 * IM_ONE || f->win_y != 20 * IM_ONE || f->win_w != 500 * IM_ONE || f->win_rot != 45 * IM_ONE) {
        fprintf(stderr, "TransformPattern values mismatch\n"); goto done;
    }
    /* NaN rejection */
    hr = IUIAutomationTransformPattern_Move(xfp, NAN, 0.0);
    if (SUCCEEDED(hr)) { fprintf(stderr, "TransformPattern.Move accepted NaN\n"); goto done; }
    IUIAutomationTransformPattern_Release(xfp);

    /* 3. Invoke pattern (async non-blocking on modal dialog + disabled refusal). */
    IUIAutomationElement *el_btn = find_by_aid(uia, root, L"btn_invoke");
    IUIAutomationElement *el_dis = find_by_aid(uia, root, L"btn_disabled");
    if (!el_btn || !el_dis) {
        IUIAutomationTreeWalker *rw = NULL;
        IUIAutomation_get_RawViewWalker(uia, &rw);
        IUIAutomationElement *ch = NULL;
        HRESULT hr_fc = rw ? IUIAutomationTreeWalker_GetFirstChildElement(rw, root, &ch) : E_FAIL;
        fprintf(stderr, "Invoke buttons not found (root=%llu btn=%llu el_btn=%p el_dis=%p hr_fc=0x%08lx first_child=%p)\n",
                (unsigned long long)f->root, (unsigned long long)f->btn_invoke,
                (void *)el_btn, (void *)el_dis, (unsigned long)hr_fc, (void *)ch);
        int ci = 0;
        while (ch && ci < 20) {
            BSTR cn = NULL, caid = NULL;
            CONTROLTYPEID ct = 0;
            IUIAutomationElement_get_CurrentName(ch, &cn);
            IUIAutomationElement_get_CurrentAutomationId(ch, &caid);
            IUIAutomationElement_get_CurrentControlType(ch, &ct);
            fprintf(stderr, "  child[%d] ct=%d name=%ls aid=%ls\n", ci++, (int)ct, cn ? cn : L"(null)", caid ? caid : L"(null)");
            if (cn) SysFreeString(cn);
            if (caid) SysFreeString(caid);
            IUIAutomationElement *nx = NULL;
            IUIAutomationTreeWalker_GetNextSiblingElement(rw, ch, &nx);
            IUIAutomationElement_Release(ch);
            ch = nx;
        }
        if (ch) IUIAutomationElement_Release(ch);
        if (rw) IUIAutomationTreeWalker_Release(rw);
        goto done;
    }

    IUIAutomationInvokePattern *inv = NULL;
    if (FAILED(IUIAutomationElement_GetCurrentPatternAs(el_btn, UIA_InvokePatternId, &IID_IUIAutomationInvokePattern, (void **)&inv)) || !inv) {
        fprintf(stderr, "InvokePattern missing\n"); goto done;
    }
    ULONGLONG t0 = GetTickCount64();
    hr = IUIAutomationInvokePattern_Invoke(inv);
    ULONGLONG dt = GetTickCount64() - t0;
    LONG finished_at_return = InterlockedCompareExchange(&f->modal_finished, 0, 0);
    if (f->modal_release_event) SetEvent(f->modal_release_event);
    if (FAILED(hr)) { fprintf(stderr, "Invoke failed 0x%08lx\n", (unsigned long)hr); goto done; }
    if (finished_at_return != 0) { fprintf(stderr, "Invoke waited for modal callback (%llu ms)\n", (unsigned long long)dt); goto done; }
    for (int i = 0; i < 40 && !InterlockedCompareExchange(&f->modal_finished, 0, 0); i++) Sleep(10);
    if (!InterlockedCompareExchange(&f->modal_finished, 0, 0) || f->invoke_count != 1) {
        fprintf(stderr, "Async Invoke did not complete\n"); goto done;
    }
    IUIAutomationInvokePattern_Release(inv);

    IUIAutomationInvokePattern *inv_dis = NULL;
    IUIAutomationElement_GetCurrentPatternAs(el_dis, UIA_InvokePatternId, &IID_IUIAutomationInvokePattern, (void **)&inv_dis);
    hr = IUIAutomationInvokePattern_Invoke(inv_dis);
    if (hr != UIA_E_ELEMENTNOTENABLED || f->disabled_invoke_count != 0) {
        fprintf(stderr, "Disabled Invoke expected UIA_E_ELEMENTNOTENABLED, got 0x%08lx\n", (unsigned long)hr); goto done;
    }
    IUIAutomationInvokePattern_Release(inv_dis);

    /* SetFocus bidirectional sync + bounding rect + negative-coordinate move + boundary hit-test */
    hr = IUIAutomationElement_SetFocus(el_btn);
    if (FAILED(hr) || f->focus_cb_last != f->btn_invoke) {
        fprintf(stderr, "SetFocus sync failed hr=0x%08lx\n", (unsigned long)hr); goto done;
    }
    RECT rc_before = {0};
    if (FAILED(IUIAutomationElement_get_CurrentBoundingRectangle(el_btn, &rc_before)) ||
        (rc_before.right - rc_before.left) < 100 || (rc_before.bottom - rc_before.top) < 30) {
        fprintf(stderr, "btn_invoke bounding rect invalid\n"); goto done;
    }
    /* Move window to negative X coordinate and verify screen coordinates, DPI scaling, and ElementFromPoint identity */
    SetWindowPos(ctx->hwnd, NULL, -40, 20, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    RECT rc_after = {0};
    if (FAILED(IUIAutomationElement_get_CurrentBoundingRectangle(el_btn, &rc_after)) ||
        rc_after.left >= rc_before.left) {
        fprintf(stderr, "btn_invoke bounding rect did not track negative-X move\n"); goto done;
    }
    /* Verify exact DPI transition (96 -> 144 = 1.5x of 120x40 DIP -> exact 180x60 +-1 px -> restore 96) */
    SendMessageW(ctx->hwnd, WM_UIA_TEST_SETDPI, 144, 0);
    RECT rc_dpi = {0};
    if (FAILED(IUIAutomationElement_get_CurrentBoundingRectangle(el_btn, &rc_dpi)) ||
        abs((rc_dpi.right - rc_dpi.left) - 180) > 1 || abs((rc_dpi.bottom - rc_dpi.top) - 60) > 1) {
        fprintf(stderr, "btn_invoke 144 DPI rect expected 180x60, got %ldx%ld\n",
                (long)(rc_dpi.right - rc_dpi.left), (long)(rc_dpi.bottom - rc_dpi.top));
        goto done;
    }
    SendMessageW(ctx->hwnd, WM_UIA_TEST_SETDPI, 96, 0);
    SetWindowPos(ctx->hwnd, NULL, 40, 40, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    RECT rc_hit = {0};
    IUIAutomationElement_get_CurrentBoundingRectangle(el_btn, &rc_hit);
    /* Boundary hit-testing: inside top-left, inside bottom-right, and just outside left edge */
    POINT inside_pts[2] = {
        { rc_hit.left + 1, rc_hit.top + 1 },
        { rc_hit.right - 2, rc_hit.bottom - 2 },
    };
    for (int pi = 0; pi < 2; pi++) {
        IUIAutomationElement *hit_el = NULL;
        if (FAILED(IUIAutomation_ElementFromPoint(uia, inside_pts[pi], &hit_el)) || !hit_el) {
            fprintf(stderr, "ElementFromPoint failed on inside boundary %d\n", pi); goto done;
        }
        BSTR hit_aid = NULL;
        IUIAutomationElement_get_CurrentAutomationId(hit_el, &hit_aid);
        IUIAutomationElement_Release(hit_el);
        if (!hit_aid || wcscmp(hit_aid, L"btn_invoke") != 0) {
            fprintf(stderr, "ElementFromPoint boundary %d identity mismatch: %ls\n", pi, hit_aid ? hit_aid : L"(null)");
            if (hit_aid) SysFreeString(hit_aid);
            goto done;
        }
        SysFreeString(hit_aid);
    }
    POINT pt_out = { rc_hit.left - 3, rc_hit.top + 1 };
    IUIAutomationElement *out_el = NULL;
    if (SUCCEEDED(IUIAutomation_ElementFromPoint(uia, pt_out, &out_el)) && out_el) {
        BSTR out_aid = NULL;
        IUIAutomationElement_get_CurrentAutomationId(out_el, &out_aid);
        IUIAutomationElement_Release(out_el);
        if (out_aid && wcscmp(out_aid, L"btn_invoke") == 0) {
            fprintf(stderr, "ElementFromPoint outside left boundary hit btn_invoke\n");
            SysFreeString(out_aid);
            goto done;
        }
        if (out_aid) SysFreeString(out_aid);
    }
    IUIAutomationElement_Release(el_btn);
    IUIAutomationElement_Release(el_dis);

    /* 4. Toggle pattern */
    IUIAutomationElement *el_chk = find_by_aid(uia, root, L"chk_toggle");
    IUIAutomationTogglePattern *tog = NULL;
    if (!el_chk || FAILED(IUIAutomationElement_GetCurrentPatternAs(el_chk, UIA_TogglePatternId, &IID_IUIAutomationTogglePattern, (void **)&tog)) || !tog) {
        fprintf(stderr, "TogglePattern missing\n"); goto done;
    }
    enum ToggleState ts = ToggleState_Off;
    IUIAutomationTogglePattern_Toggle(tog);
    IUIAutomationTogglePattern_get_CurrentToggleState(tog, &ts);
    if (ts != ToggleState_On) { fprintf(stderr, "Toggle failed\n"); goto done; }
    IUIAutomationTogglePattern_Release(tog);
    IUIAutomationElement_Release(el_chk);

    /* 5. Value pattern (normal, read-only refusal, password E_ACCESSDENIED + IsPassword) */
    IUIAutomationElement *el_val = find_by_aid(uia, root, L"txt_value");
    IUIAutomationElement *el_ro = find_by_aid(uia, root, L"txt_readonly");
    IUIAutomationElement *el_pw = find_by_aid(uia, root, L"txt_password");
    if (!el_val || !el_ro || !el_pw) { fprintf(stderr, "Value elements missing\n"); goto done; }
    IUIAutomationValuePattern *vp = NULL;
    IUIAutomationElement_GetCurrentPatternAs(el_val, UIA_ValuePatternId, &IID_IUIAutomationValuePattern, (void **)&vp);
    BSTR bset = SysAllocString(L"world");
    IUIAutomationValuePattern_SetValue(vp, bset);
    SysFreeString(bset);
    BSTR bgot = NULL;
    IUIAutomationValuePattern_get_CurrentValue(vp, &bgot);
    if (!bgot || wcscmp(bgot, L"world") != 0) { fprintf(stderr, "Value roundtrip failed\n"); goto done; }
    SysFreeString(bgot);
    IUIAutomationValuePattern_Release(vp);

    IUIAutomationElement_GetCurrentPatternAs(el_ro, UIA_ValuePatternId, &IID_IUIAutomationValuePattern, (void **)&vp);
    bset = SysAllocString(L"nope");
    hr = IUIAutomationValuePattern_SetValue(vp, bset);
    SysFreeString(bset);
    if (SUCCEEDED(hr)) { fprintf(stderr, "ReadOnly Value accepted SetValue\n"); goto done; }
    IUIAutomationValuePattern_Release(vp);

    BOOL is_pw = FALSE;
    IUIAutomationElement_get_CurrentIsPassword(el_pw, &is_pw);
    if (!is_pw) { fprintf(stderr, "IsPassword not TRUE\n"); goto done; }
    IUIAutomationElement_GetCurrentPatternAs(el_pw, UIA_ValuePatternId, &IID_IUIAutomationValuePattern, (void **)&vp);
    bgot = NULL;
    hr = IUIAutomationValuePattern_get_CurrentValue(vp, &bgot);
    if (hr != E_ACCESSDENIED && !(SUCCEEDED(hr) && (!bgot || bgot[0] == L'\0'))) {
        fprintf(stderr, "Password get_Value leaked or unexpected hr=0x%08lx val=%ls\n",
                (unsigned long)hr, bgot ? bgot : L"(null)");
        if (bgot) SysFreeString(bgot);
        goto done;
    }
    if (bgot) SysFreeString(bgot);
    /* Also verify direct server-side IValueProvider::get_Value returns literal E_ACCESSDENIED. */
    {
        im_uia_bridge *b_pw = (im_uia_bridge *)f->win.state->uia_ctx;
        im_uia_provider *p_pw = im_uia_provider_create(b_pw, f->txt_password, false);
        IValueProvider *svp = NULL;
        BSTR sb = NULL;
        if (!p_pw || FAILED(IRawElementProviderSimple_QueryInterface(&p_pw->simple, &IID_IValueProvider, (void **)&svp))) {
            fprintf(stderr, "Direct QI IValueProvider failed\n"); goto done;
        }
        HRESULT shr = IValueProvider_get_Value(svp, &sb);
        IValueProvider_Release(svp);
        IRawElementProviderSimple_Release(&p_pw->simple);
        if (shr != E_ACCESSDENIED || sb != NULL) {
            fprintf(stderr, "Direct server IValueProvider::get_Value expected E_ACCESSDENIED, got 0x%08lx\n", (unsigned long)shr);
            if (sb) SysFreeString(sb);
            goto done;
        }
    }
    IUIAutomationValuePattern_Release(vp);
    IUIAutomationElement_Release(el_val);
    IUIAutomationElement_Release(el_ro);
    IUIAutomationElement_Release(el_pw);

    /* 6. RangeValue pattern */
    IUIAutomationElement *el_rng = find_by_aid(uia, root, L"sld_range");
    IUIAutomationRangeValuePattern *rp = NULL;
    IUIAutomationElement_GetCurrentPatternAs(el_rng, UIA_RangeValuePatternId, &IID_IUIAutomationRangeValuePattern, (void **)&rp);
    hr = IUIAutomationRangeValuePattern_SetValue(rp, 75.0);
    if (FAILED(hr) || f->range_val != 75 * IM_ONE) { fprintf(stderr, "RangeValue SetValue failed\n"); goto done; }
    hr = IUIAutomationRangeValuePattern_SetValue(rp, 250.0);
    if (SUCCEEDED(hr) || f->range_val != 75 * IM_ONE) { fprintf(stderr, "RangeValue out-of-range not rejected\n"); goto done; }
    IUIAutomationRangeValuePattern_Release(rp);
    IUIAutomationElement_Release(el_rng);

    /* 7. ExpandCollapse pattern */
    IUIAutomationElement *el_exp = find_by_aid(uia, root, L"cmb_expand");
    IUIAutomationExpandCollapsePattern *ep = NULL;
    IUIAutomationElement_GetCurrentPatternAs(el_exp, UIA_ExpandCollapsePatternId, &IID_IUIAutomationExpandCollapsePattern, (void **)&ep);
    IUIAutomationExpandCollapsePattern_Expand(ep);
    if (f->expand_state != IM_EXPAND_EXPANDED) { fprintf(stderr, "Expand failed\n"); goto done; }
    IUIAutomationExpandCollapsePattern_Collapse(ep);
    if (f->expand_state != IM_EXPAND_COLLAPSED) { fprintf(stderr, "Collapse failed\n"); goto done; }
    IUIAutomationExpandCollapsePattern_Release(ep);
    IUIAutomationElement_Release(el_exp);

    /* 8. Selection + SelectionItem + Scroll + ScrollItem */
    IUIAutomationElement *el_lst = find_by_aid(uia, root, L"lst_select");
    IUIAutomationElement *el_li1 = find_by_aid(uia, root, L"lst_item1");
    IUIAutomationSelectionItemPattern *sip = NULL;
    IUIAutomationElement_GetCurrentPatternAs(el_li1, UIA_SelectionItemPatternId, &IID_IUIAutomationSelectionItemPattern, (void **)&sip);
    IUIAutomationSelectionItemPattern_AddToSelection(sip);
    if (!f->sel1) { fprintf(stderr, "AddToSelection failed\n"); goto done; }
    IUIAutomationSelectionItemPattern_Release(sip);

    IUIAutomationScrollItemPattern *scip = NULL;
    IUIAutomationElement_GetCurrentPatternAs(el_li1, UIA_ScrollItemPatternId, &IID_IUIAutomationScrollItemPattern, (void **)&scip);
    IUIAutomationScrollItemPattern_ScrollIntoView(scip);
    if (!f->scrolled_into_view) { fprintf(stderr, "ScrollIntoView failed\n"); goto done; }
    IUIAutomationScrollItemPattern_Release(scip);

    IUIAutomationScrollPattern *scp = NULL;
    IUIAutomationElement_GetCurrentPatternAs(el_lst, UIA_ScrollPatternId, &IID_IUIAutomationScrollPattern, (void **)&scp);
    IUIAutomationScrollPattern_SetScrollPercent(scp, 50.0, UIA_ScrollPatternNoScroll);
    if (f->scroll_h != 50 * IM_ONE || f->scroll_v != 0) { fprintf(stderr, "SetScrollPercent NoScroll failed\n"); goto done; }
    IUIAutomationScrollPattern_Release(scp);

    IUIAutomationSelectionPattern *sp = NULL;
    IUIAutomationElement_GetCurrentPatternAs(el_lst, UIA_SelectionPatternId, &IID_IUIAutomationSelectionPattern, (void **)&sp);
    IUIAutomationElementArray *sel_arr = NULL;
    IUIAutomationSelectionPattern_GetCurrentSelection(sp, &sel_arr);
    int sel_len = 0;
    if (sel_arr) { IUIAutomationElementArray_get_Length(sel_arr, &sel_len); IUIAutomationElementArray_Release(sel_arr); }
    if (sel_len != 2) { fprintf(stderr, "GetCurrentSelection expected 2, got %d\n", sel_len); goto done; }
    IUIAutomationSelectionPattern_Release(sp);
    IUIAutomationElement_Release(el_li1);
    IUIAutomationElement_Release(el_lst);

    /* 9. Grid + GridItem + Table + TableItem */
    IUIAutomationElement *el_tbl = find_by_aid(uia, root, L"tbl_grid");
    IUIAutomationElement *el_cell = find_by_aid(uia, root, L"tbl_cell");
    IUIAutomationGridPattern *gp = NULL;
    IUIAutomationElement_GetCurrentPatternAs(el_tbl, UIA_GridPatternId, &IID_IUIAutomationGridPattern, (void **)&gp);
    int rows = 0, cols = 0;
    IUIAutomationGridPattern_get_CurrentRowCount(gp, &rows);
    IUIAutomationGridPattern_get_CurrentColumnCount(gp, &cols);
    if (rows != 2 || cols != 2) { fprintf(stderr, "Grid row/col count mismatch\n"); goto done; }
    IUIAutomationGridPattern_Release(gp);

    IUIAutomationTablePattern *tp = NULL;
    if (FAILED(IUIAutomationElement_GetCurrentPatternAs(el_tbl, UIA_TablePatternId, &IID_IUIAutomationTablePattern, (void **)&tp)) || !tp) {
        fprintf(stderr, "TablePattern missing\n"); goto done;
    }
    enum RowOrColumnMajor maj = RowOrColumnMajor_Indeterminate;
    IUIAutomationTablePattern_get_CurrentRowOrColumnMajor(tp, &maj);
    if (maj != RowOrColumnMajor_RowMajor) { fprintf(stderr, "Table RowOrColumnMajor mismatch\n"); goto done; }
    IUIAutomationElementArray *thdrs = NULL;
    int thlen = 0;
    IUIAutomationTablePattern_GetCurrentRowHeaders(tp, &thdrs);
    if (thdrs) { IUIAutomationElementArray_get_Length(thdrs, &thlen); IUIAutomationElementArray_Release(thdrs); }
    if (thlen != 1) { fprintf(stderr, "Table row headers expected 1, got %d\n", thlen); goto done; }
    thdrs = NULL; thlen = 0;
    IUIAutomationTablePattern_GetCurrentColumnHeaders(tp, &thdrs);
    if (thdrs) { IUIAutomationElementArray_get_Length(thdrs, &thlen); IUIAutomationElementArray_Release(thdrs); }
    if (thlen != 1) { fprintf(stderr, "Table col headers expected 1, got %d\n", thlen); goto done; }
    IUIAutomationTablePattern_Release(tp);

    IUIAutomationGridItemPattern *gip = NULL;
    IUIAutomationElement_GetCurrentPatternAs(el_cell, UIA_GridItemPatternId, &IID_IUIAutomationGridItemPattern, (void **)&gip);
    int cr = -1, cc = -1;
    IUIAutomationGridItemPattern_get_CurrentRow(gip, &cr);
    IUIAutomationGridItemPattern_get_CurrentColumn(gip, &cc);
    if (cr != 1 || cc != 1) { fprintf(stderr, "GridItem row/col mismatch\n"); goto done; }
    IUIAutomationGridItemPattern_Release(gip);

    IUIAutomationTableItemPattern *tip = NULL;
    IUIAutomationElement_GetCurrentPatternAs(el_cell, UIA_TableItemPatternId, &IID_IUIAutomationTableItemPattern, (void **)&tip);
    IUIAutomationElementArray *hdrs = NULL;
    int hlen = 0;
    IUIAutomationTableItemPattern_GetCurrentRowHeaderItems(tip, &hdrs);
    if (hdrs) { IUIAutomationElementArray_get_Length(hdrs, &hlen); IUIAutomationElementArray_Release(hdrs); }
    if (hlen != 1) { fprintf(stderr, "TableItem row headers expected 1, got %d\n", hlen); goto done; }
    hdrs = NULL; hlen = 0;
    IUIAutomationTableItemPattern_GetCurrentColumnHeaderItems(tip, &hdrs);
    if (hdrs) { IUIAutomationElementArray_get_Length(hdrs, &hlen); IUIAutomationElementArray_Release(hdrs); }
    if (hlen != 1) { fprintf(stderr, "TableItem col headers expected 1, got %d\n", hlen); goto done; }
    IUIAutomationTableItemPattern_Release(tip);
    IUIAutomationElement_Release(el_cell);
    IUIAutomationElement_Release(el_tbl);

    /* 10. ItemContainer + VirtualizedItem on real ListView (FindItemByProperty(NULL, 0, VT_EMPTY) enumeration!) */
    IUIAutomationElement *el_lv = find_by_aid(uia, root, L"lv_peer");
    IUIAutomationItemContainerPattern *icp = NULL;
    if (!el_lv || FAILED(IUIAutomationElement_GetCurrentPatternAs(el_lv, UIA_ItemContainerPatternId, &IID_IUIAutomationItemContainerPattern, (void **)&icp)) || !icp) {
        fprintf(stderr, "ItemContainerPattern missing on ListView\n"); goto done;
    }
    VARIANT empty_v; VariantInit(&empty_v);
    IUIAutomationElement *cur = NULL;
    int enum_count = 0;
    bool exhausted_cleanly = false;
    bool realized_row2 = false;
    static const wchar_t *k_expected_rows[3] = { L"Row 0", L"Row 1", L"Row 2" };
    for (int step = 0; step < 6; step++) {
        IUIAutomationElement *next = NULL;
        hr = IUIAutomationItemContainerPattern_FindItemByProperty(icp, cur, 0, empty_v, &next);
        if (cur) IUIAutomationElement_Release(cur);
        if (FAILED(hr)) { fprintf(stderr, "ItemContainer FindItemByProperty failed hr=0x%08lx\n", (unsigned long)hr); goto done; }
        if (!next) { exhausted_cleanly = true; break; }
        if (enum_count < 3) {
            BSTR rn = NULL;
            IUIAutomationElement_get_CurrentName(next, &rn);
            if (!rn || wcscmp(rn, k_expected_rows[enum_count]) != 0) {
                fprintf(stderr, "ItemContainer row %d name mismatch\n", enum_count);
                if (rn) SysFreeString(rn);
                IUIAutomationElement_Release(next);
                goto done;
            }
            SysFreeString(rn);
        }
        enum_count++;
        if (enum_count == 3) {
            /* Row 2 is unrealized: require VirtualizedItem::Realize to succeed! */
            IUIAutomationVirtualizedItemPattern *vip = NULL;
            if (FAILED(IUIAutomationElement_GetCurrentPatternAs(next, UIA_VirtualizedItemPatternId, &IID_IUIAutomationVirtualizedItemPattern, (void **)&vip)) || !vip) {
                fprintf(stderr, "VirtualizedItemPattern missing on unrealized Row 2\n");
                IUIAutomationElement_Release(next);
                goto done;
            }
            hr = IUIAutomationVirtualizedItemPattern_Realize(vip);
            IUIAutomationVirtualizedItemPattern_Release(vip);
            if (FAILED(hr)) {
                fprintf(stderr, "VirtualizedItem::Realize failed hr=0x%08lx\n", (unsigned long)hr);
                IUIAutomationElement_Release(next);
                goto done;
            }
            realized_row2 = true;
        }
        cur = next;
    }
    if (enum_count != 3 || !exhausted_cleanly || !realized_row2) {
        fprintf(stderr, "ItemContainer enumeration failed: count=%d exhausted=%d realized=%d\n",
                enum_count, (int)exhausted_cleanly, (int)realized_row2);
        goto done;
    }
    IUIAutomationItemContainerPattern_Release(icp);
    IUIAutomationElement_Release(el_lv);

    /* 11. Drag + DropTarget */
    IUIAutomationElement *el_drag = find_by_aid(uia, root, L"drag_src");
    IUIAutomationElement *el_drop = find_by_aid(uia, root, L"drop_tgt");
    IUIAutomationDragPattern *dp = NULL;
    if (!el_drag || FAILED(IUIAutomationElement_GetCurrentPatternAs(el_drag, UIA_DragPatternId, &IID_IUIAutomationDragPattern, (void **)&dp)) || !dp) {
        fprintf(stderr, "DragPattern missing\n"); goto done;
    }
    BOOL grabbed = FALSE;
    IUIAutomationDragPattern_get_CurrentIsGrabbed(dp, &grabbed);
    if (!grabbed) { fprintf(stderr, "Drag.IsGrabbed not TRUE\n"); goto done; }
    SAFEARRAY *effs = NULL;
    IUIAutomationDragPattern_get_CurrentDropEffects(dp, &effs);
    if (!effs) { fprintf(stderr, "Drag.DropEffects NULL\n"); goto done; }
    SafeArrayDestroy(effs);
    IUIAutomationElementArray *gitems = NULL;
    IUIAutomationDragPattern_GetCurrentGrabbedItems(dp, &gitems);
    int glen = 0;
    if (gitems) { IUIAutomationElementArray_get_Length(gitems, &glen); IUIAutomationElementArray_Release(gitems); }
    if (glen != 1) { fprintf(stderr, "Drag.GetGrabbedItems expected 1, got %d\n", glen); goto done; }
    IUIAutomationDragPattern_Release(dp);
    IUIAutomationElement_Release(el_drag);

    IUIAutomationDropTargetPattern *dtp = NULL;
    if (!el_drop || FAILED(IUIAutomationElement_GetCurrentPatternAs(el_drop, UIA_DropTargetPatternId, &IID_IUIAutomationDropTargetPattern, (void **)&dtp)) || !dtp) {
        fprintf(stderr, "DropTargetPattern missing\n"); goto done;
    }
    SAFEARRAY *dteffs = NULL;
    IUIAutomationDropTargetPattern_get_CurrentDropTargetEffects(dtp, &dteffs);
    if (!dteffs) { fprintf(stderr, "DropTarget.DropTargetEffects NULL\n"); goto done; }
    SafeArrayDestroy(dteffs);
    IUIAutomationDropTargetPattern_Release(dtp);
    IUIAutomationElement_Release(el_drop);

    /* 12. Events: Property (bounds, descendant enabled on flag & reparent, password silence), Structure, Focus */
    ev_counts evc;
    memset(&evc, 0, sizeof(evc));
    evc.prop_iface.lpVtbl = &g_ev_prop_vtbl;
    evc.struct_iface.lpVtbl = &g_ev_struct_vtbl;
    evc.focus_iface.lpVtbl = &g_ev_focus_vtbl;
    evc.auto_ev_iface.lpVtbl = &g_ev_auto_vtbl;
    evc.notify_iface.lpVtbl = &g_ev_notify_vtbl;
    evc.refcount = 1;

    PROPERTYID prop_ids[5] = {
        UIA_BoundingRectanglePropertyId, UIA_IsEnabledPropertyId,
        UIA_ValueValuePropertyId, UIA_HasKeyboardFocusPropertyId,
        UIA_IsOffscreenPropertyId
    };
    SAFEARRAY *psa = SafeArrayCreateVector(VT_I4, 0, 5);
    for (LONG i = 0; i < 5; i++) SafeArrayPutElement(psa, &i, &prop_ids[i]);
    IUIAutomation_AddPropertyChangedEventHandler(uia, root, TreeScope_Subtree, NULL, &evc.prop_iface, psa);
    SafeArrayDestroy(psa);
    IUIAutomation_AddStructureChangedEventHandler(uia, root, TreeScope_Subtree, NULL, &evc.struct_iface);
    if (FAILED(IUIAutomation_AddFocusChangedEventHandler(uia, NULL, &evc.focus_iface))) {
        fprintf(stderr, "AddFocusChangedEventHandler failed\n"); goto done;
    }
    if (FAILED(IUIAutomation_AddAutomationEventHandler(uia, UIA_Invoke_InvokedEventId, root, TreeScope_Subtree, NULL, &evc.auto_ev_iface))) {
        fprintf(stderr, "AddAutomationEventHandler(Invoke) failed\n"); goto done;
    }
    IUIAutomation5 *uia5 = NULL;
    if (FAILED(IUIAutomation_QueryInterface(uia, &IID_IUIAutomation5, (void **)&uia5)) || !uia5) {
        fprintf(stderr, "IUIAutomation5 unavailable for NotificationEventHandler\n"); goto done;
    }
    if (FAILED(IUIAutomation5_AddNotificationEventHandler(uia5, root, TreeScope_Subtree, NULL, &evc.notify_iface))) {
        IUIAutomation5_Release(uia5);
        fprintf(stderr, "AddNotificationEventHandler failed\n"); goto done;
    }

    /* Trigger mutations on UI thread (including unchanged-state no-ops to prove silence!) */
#ifdef IM_UIA_TEST_HOOKS
    int32_t focus_ev_before = im_uia_test_get_focus_event_count();
#endif
    SendMessageW(ctx->hwnd, WM_UIA_TEST_MUTATE, 0, 0);
    bool fg_owned = (GetForegroundWindow() == ctx->hwnd);
    for (int i = 0; i < 40; i++) {
        if (evc.prop_bounds_hits >= 1 && evc.prop_bounds_valid >= 1 && evc.prop_enabled_hits >= 2 &&
            evc.prop_offscreen_hits >= 4 && evc.struct_added_hits >= 3 &&
            evc.struct_removed_hits >= 3 && evc.struct_removed_rtid_ok >= 3 &&
            evc.prop_has_focus_hits >= 2 && evc.invoke_event_hits >= 1 &&
            (!fg_owned || evc.focus_event_hits >= 1) && evc.notify_payload_ok >= 1) break;
        Sleep(25);
    }
    Sleep(50); /* allow any spurious duplicate events to surface before exact assertions */
    IUIAutomation_RemoveAllEventHandlers(uia);
    IUIAutomation5_Release(uia5);

    if (evc.prop_bounds_hits != 1 || evc.prop_bounds_valid != 1) {
        fprintf(stderr, "BoundingRectangle expected exact 1/1, got %ld/%ld\n", evc.prop_bounds_hits, evc.prop_bounds_valid); goto done;
    }
    if (evc.prop_enabled_hits != 2) { fprintf(stderr, "Descendant IsEnabled expected exact 2, got %ld\n", evc.prop_enabled_hits); goto done; }
    if (evc.prop_offscreen_hits != 4) {
        /* parent_a + child_reparent each toggle OFFSCREEN true->false = 4 transitions (and unchanged no-op emits 0). */
        fprintf(stderr, "IsOffscreen expected exact 4, got %ld\n", evc.prop_offscreen_hits); goto done;
    }
    if (evc.prop_password_leaked != 0) { fprintf(stderr, "Password plaintext leaked in property event!\n"); goto done; }
    /* 2 reparents (parent_a->parent_b->parent_a) + 1 transient create/remove = exact 3 added, 3 removed, 3 RTIDs. */
    if (evc.struct_added_hits != 3 || evc.struct_removed_hits != 3 || evc.struct_removed_rtid_ok != 3) {
        fprintf(stderr, "StructureChanged expected exact 3/3/3, got %ld/%ld/%ld\n",
                evc.struct_added_hits, evc.struct_removed_hits, evc.struct_removed_rtid_ok); goto done;
    }
    /* Exact client receipt of UiaRaiseAutomationEvent (Invoke_Invoked) on every desktop. */
    if (evc.invoke_event_hits != 1) {
        fprintf(stderr, "Client Invoke_Invoked automation event expected exact 1, got %ld\n", evc.invoke_event_hits); goto done;
    }
    /* Separate exact assertions: 2 HasKeyboardFocus property transitions (T->F, F->T) AND exact 1 FocusChanged event!
       On an active input desktop (GetForegroundWindow() == hwnd), Windows delivers global FocusChanged to the client;
       on a non-input private desktop (GetForegroundWindow() == NULL), Windows suppresses global FocusChanged delivery
       even when UiaRaiseAutomationEvent(FocusChanged) succeeds with S_OK. */
    if (evc.prop_has_focus_hits != 2) {
        fprintf(stderr, "HasKeyboardFocus property expected exact 2, got %ld\n", evc.prop_has_focus_hits); goto done;
    }
    if (fg_owned) {
        /* Foreground desktop delivers our im_peer_set_focus event (plus optional initial HWND activation focus). */
        if (evc.focus_event_hits < 1 || evc.focus_event_hits > 2) {
            fprintf(stderr, "Client FocusChanged event expected 1..2 on foreground desktop, got %ld\n", evc.focus_event_hits); goto done;
        }
    } else if (evc.focus_event_hits > 1) {
        fprintf(stderr, "Duplicate client FocusChanged event: %ld\n", evc.focus_event_hits); goto done;
    }
#ifdef IM_UIA_TEST_HOOKS
    if ((im_uia_test_get_focus_event_count() - focus_ev_before) != 1) {
        fprintf(stderr, "UiaRaiseAutomationEvent(FocusChanged) expected exact 1, got %d\n",
                im_uia_test_get_focus_event_count() - focus_ev_before); goto done;
    }
#endif
    if (evc.notify_client_hits != 1 || evc.notify_payload_ok != 1) {
        fprintf(stderr, "Client Notification expected exact 1/1, got %ld/%ld\n", evc.notify_client_hits, evc.notify_payload_ok); goto done;
    }

    /* Synchronous cross-thread WM_CLOSE while retaining root element, verifying post-close failure HRESULT */
    if (ctx->hwnd) {
        SendMessageW(ctx->hwnd, WM_CLOSE, 0, 0);
        ctx->hwnd = NULL;
    }
    BSTR dead_name = NULL;
    HRESULT hr_dead = IUIAutomationElement_get_CurrentName(root, &dead_name);
    if (dead_name) SysFreeString(dead_name);
    if (SUCCEEDED(hr_dead)) {
        fprintf(stderr, "Retained root element unexpectedly succeeded after synchronous WM_CLOSE\n");
        goto done;
    }
    ctx->rc = 0;
done:
    if (ctx->hwnd) SendMessageW(ctx->hwnd, WM_CLOSE, 0, 0);
    if (ctx->ui_tid) PostThreadMessageW(ctx->ui_tid, WM_QUIT, 0, 0);
    if (root) IUIAutomationElement_Release(root);
    if (uia) IUIAutomation_Release(uia);
    CoUninitialize();
    return (DWORD)ctx->rc;
}

static LRESULT CALLBACK mutate_subclass_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, WNDPROC orig, uia_fixture *f) {
    if (msg == WM_UIA_TEST_STALL) {
        if (f && f->stall_started_event) SetEvent(f->stall_started_event);
        Sleep((DWORD)wParam);
        return 0;
    }
    if (msg == WM_UIA_TEST_SETDPI && f && f->win.state) {
        f->win.state->current_dpi = (uint32_t)wParam;
        return 0;
    }
    if (msg == WM_UIA_TEST_MUTATE && f && f->tree) {
        /* Bounds change + unchanged bounds no-op (must emit exactly 1 event) */
        im_rect moved = { 24 * IM_ONE, 24 * IM_ONE, 150 * IM_ONE, 64 * IM_ONE };
        im_peer_set_bounds(f->tree, f->btn_invoke, moved);
        im_peer_set_bounds(f->tree, f->btn_invoke, moved);
        /* Reparent child from enabled parent_a -> disabled parent_b, then back -> 2 descendant IsEnabled transitions */
        im_peer_reparent(f->tree, f->child_reparent, f->parent_b);
        im_peer_reparent(f->tree, f->child_reparent, f->parent_a);
        /* Ancestor OFFSCREEN flag toggle + unchanged no-op -> exact 4 transitions */
        im_peer_set_state_flags(f->tree, f->parent_a, TEST_PEER_STATE_DEFAULT | IM_PEER_STATE_OFFSCREEN);
        im_peer_set_state_flags(f->tree, f->parent_a, TEST_PEER_STATE_DEFAULT | IM_PEER_STATE_OFFSCREEN);
        im_peer_set_state_flags(f->tree, f->parent_a, TEST_PEER_STATE_DEFAULT);
        /* Password value change (must not leak plaintext!) */
        cb_value_set(f->tree, f->txt_password, f, "NewSecret99!", 12);
        /* Structure add + remove */
        im_peer_desc td = {0};
        td.role = IM_ROLE_TEXT; td.explicit_name = "Transient"; td.state_flags = TEST_PEER_STATE_DEFAULT;
        im_peer_id tmp = make_peer(f->tree, f->root, &td);
        im_peer_remove(f->tree, tmp);
        /* Invoke automation event + Focus + Notification */
        im_peer_event iev = {0};
        iev.kind = IM_PEER_EVENT_INVOKE;
        iev.peer = f->btn_invoke;
        im_peer_raise_event(f->tree, &iev);
        SetForegroundWindow(hwnd);
        SetFocus(hwnd);
        im_peer_set_focus(f->tree, f->chk_toggle);
        im_peer_raise_notification(f->tree, f->root, IM_NOTIFY_ACTION_COMPLETED, IM_NOTIFY_CURRENT_THEN_MOST_RECENT, "Saved", 5u, "save-1");
        return 0;
    }
    return CallWindowProcW(orig, hwnd, msg, wParam, lParam);
}

static WNDPROC g_orig_wndproc = NULL;
static uia_fixture *g_active_fixture = NULL;
static LRESULT CALLBACK fixture_hook_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    return mutate_subclass_proc(hwnd, msg, wParam, lParam, g_orig_wndproc, g_active_fixture);
}

static int run_mode_client_full(void) {
    uia_fixture f;
    CHECK(fixture_init(&f), "fixture_init");
    CHECK(im_uia_attach(&f.win, f.tree), "im_uia_attach");
    im_uia_set_focus_callback(&f.win, fixture_focus_cb, &f);

    HWND hwnd = f.win.state->native;
    g_active_fixture = &f;
    g_orig_wndproc = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)fixture_hook_proc);

    client_thread_ctx ctx = { &f, hwnd, GetCurrentThreadId(), 1 };
    HANDLE th = CreateThread(NULL, 0, client_full_thread, &ctx, 0, NULL);
    CHECK(th != NULL, "CreateThread");

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        if (f.win.state == NULL || f.win.state->closing) break;
    }
    WaitForSingleObject(th, 10000);
    CloseHandle(th);
    im_uia_detach(&f.win);
    im_window_close(&f.win);
    im_peer_tree_destroy(f.tree);
    CHECK(ctx.rc == 0, "client_full_thread passed");
    printf("UIA_CLIENT_FULL_OK\n");
    return 0;
}

/* --- Mode 3: External IUIAutomation client against live gallery.exe on the same private desktop --- */
typedef struct find_pid_hwnd_ctx {
    DWORD pid;
    HWND hwnd;
} find_pid_hwnd_ctx;

static BOOL CALLBACK enum_pid_hwnd_proc(HWND h, LPARAM lp) {
    find_pid_hwnd_ctx *c = (find_pid_hwnd_ctx *)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == c->pid && IsWindowVisible(h)) {
        c->hwnd = h;
        return FALSE;
    }
    return TRUE;
}

static bool check_caption_buttons(IUIAutomation *uia, IUIAutomationElement *root) {
    const wchar_t *names[] = {L"Go back", L"Toggle navigation"};
    for (int i = 0; i < 2; ++i) {
        IUIAutomationElement *button = NULL;
        for (int n = 0; n < 40 && !button; ++n) {
            button = find_string(uia, root, UIA_NamePropertyId, names[i]);
            if (!button) Sleep(50);
        }
        if (!button) {
            fprintf(stderr, "missing caption button %ls\n", names[i]);
            return false;
        }
        BOOL focused = FALSE;
        IUIAutomationInvokePattern *invoke = NULL;
        bool ok = SUCCEEDED(IUIAutomationElement_SetFocus(button)) &&
                  SUCCEEDED(IUIAutomationElement_get_CurrentHasKeyboardFocus(button, &focused)) && focused &&
                  SUCCEEDED(IUIAutomationElement_GetCurrentPatternAs(button, UIA_InvokePatternId,
                            &IID_IUIAutomationInvokePattern, (void **)&invoke)) && invoke &&
                  SUCCEEDED(IUIAutomationInvokePattern_Invoke(invoke));
        if (invoke) IUIAutomationInvokePattern_Release(invoke);
        IUIAutomationElement_Release(button);
        if (!ok) {
            fprintf(stderr, "caption focus or invocation failed for %ls (focused=%d)\n", names[i], (int)focused);
            return false;
        }
    }
    return true;
}

static int run_mode_gallery_spawn(const char *gallery_path, bool caption) {
    int wlen = MultiByteToWideChar(CP_UTF8, 0, gallery_path, -1, NULL, 0);
    CHECK(wlen > 0 && wlen < 1024, "gallery path utf8");
    wchar_t wcmd[1024];
    MultiByteToWideChar(CP_UTF8, 0, gallery_path, -1, wcmd, 1024);

    STARTUPINFOW si = {0};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {0};
    wchar_t args[] = L"gallery.exe --title-bar";
    CHECK(CreateProcessW(wcmd, caption ? args : NULL, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi), "launch gallery.exe");

    HWND hwnd = NULL;
    for (int i = 0; i < 100 && !hwnd; i++) {
        find_pid_hwnd_ctx ctx = { pi.dwProcessId, NULL };
        EnumWindows(enum_pid_hwnd_proc, (LPARAM)&ctx);
        hwnd = ctx.hwnd;
        if (!hwnd) Sleep(50);
    }
    int rc = 1;
    if (hwnd) {
        if (SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED))) {
            IUIAutomation *uia = NULL;
            if (SUCCEEDED(CoCreateInstance(&CLSID_CUIAutomation, NULL, CLSCTX_INPROC_SERVER, &IID_IUIAutomation, (void **)&uia)) && uia) {
                IUIAutomationElement *root = NULL;
                HRESULT result = IUIAutomation_ElementFromHandle(uia, hwnd, &root);
                if (SUCCEEDED(result) && root && caption) {
                    if (check_caption_buttons(uia, root)) {
                        printf("CAPTION_UIA_OK buttons=2\n");
                        rc = 0;
                    }
                } else if (SUCCEEDED(result) && root) {
                    /* Walk exact direct children of gallery root via ControlViewWalker and verify exact sequence,
                       exact count (4 SDK peers excluding Win32 non-client TitleBar), non-empty rects, and focus readback. */
                    static const wchar_t *k_gal_ids[4] = {
                        L"GalleryButton", L"GalleryToggle", L"GalleryTextBox", L"GalleryListView"
                    };
                    IUIAutomationTreeWalker *walker = NULL;
                    IUIAutomation_get_ControlViewWalker(uia, &walker);
                    IUIAutomationElement *child = NULL;
                    int sdk_count = 0;
                    bool tree_exact = true;
                    BOOL focus_readback_ok = FALSE;
                    if (walker && SUCCEEDED(IUIAutomationTreeWalker_GetFirstChildElement(walker, root, &child))) {
                        while (child) {
                            CONTROLTYPEID ct = 0;
                            IUIAutomationElement_get_CurrentControlType(child, &ct);
                            if (ct != UIA_TitleBarControlTypeId) {
                                BSTR aid = NULL;
                                IUIAutomationElement_get_CurrentAutomationId(child, &aid);
                                if (sdk_count >= 4 || !aid || wcscmp(aid, k_gal_ids[sdk_count]) != 0) {
                                    fprintf(stderr, "gallery child[%d] mismatch: got %ls\n", sdk_count, aid ? aid : L"(null)");
                                    tree_exact = false;
                                }
                                if (aid) SysFreeString(aid);
                                RECT grc = {0};
                                if (FAILED(IUIAutomationElement_get_CurrentBoundingRectangle(child, &grc)) ||
                                    (grc.right - grc.left) <= 0 || (grc.bottom - grc.top) <= 0) {
                                    fprintf(stderr, "gallery child[%d] empty bounding rect\n", sdk_count);
                                    tree_exact = false;
                                }
                                if (sdk_count == 0) {
                                    HRESULT hr_sf = IUIAutomationElement_SetFocus(child);
                                    BOOL has_focus = FALSE;
                                    (void)IUIAutomationElement_get_CurrentHasKeyboardFocus(child, &has_focus);
                                    if (SUCCEEDED(hr_sf) && has_focus) focus_readback_ok = TRUE;
                                }
                                sdk_count++;
                            }
                            IUIAutomationElement *next = NULL;
                            IUIAutomationTreeWalker_GetNextSiblingElement(walker, child, &next);
                            IUIAutomationElement_Release(child);
                            child = next;
                        }
                    } else {
                        tree_exact = false;
                    }
                    if (walker) IUIAutomationTreeWalker_Release(walker);
                    if (sdk_count == 4 && tree_exact && focus_readback_ok) {
                        printf("GALLERY_UIA_OK children=%d\n", sdk_count);
                        rc = 0;
                    } else {
                        fprintf(stderr, "gallery UIA tree mismatch: sdk_count=%d tree_exact=%d focus_ok=%d\n",
                                sdk_count, (int)tree_exact, (int)focus_readback_ok);
                    }
                }
                if (root) IUIAutomationElement_Release(root);
                IUIAutomation_Release(uia);
            }
            CoUninitialize();
        }
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    } else {
        fprintf(stderr, "gallery.exe HWND never appeared\n");
    }
    if (WaitForSingleObject(pi.hProcess, 3000) != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 2000);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return rc;
}

/* --- Mode 4: Lifetime stress (retained interfaces, re-entrant close/destroy, 1000 random cycles) --- */
static int run_mode_lifetime_stress(void) {
    /* 4a. Re-entrant destroy from inside an event listener */
    {
        uia_fixture f;
        CHECK(fixture_init(&f), "reentrant event fixture");
        uint64_t ulid = 0;
        CHECK(im_peer_add_listener(f.tree, unrelated_listener, &f, &ulid) == IM_PEER_OK, "add listener");
        CHECK(im_uia_attach(&f.win, f.tree), "attach");
        f.reentrant_destroy_on_event = true;
        im_peer_set_name(f.tree, f.btn_invoke, "Trigger Reentrant Destroy", 25u);
        CHECK(f.tree == NULL, "reentrant destroy ran");
        im_window_close(&f.win);
    }

    /* 4b. Re-entrant window close + im_peer_tree_destroy INSIDE a pattern callback (proves shared dispatch_depth) */
    {
        uia_fixture f;
        CHECK(fixture_init(&f), "reentrant pattern fixture");
        CHECK(im_uia_attach(&f.win, f.tree), "attach");
        f.reentrant_close_on_invoke = true;
        CHECK(im_peer_invoke(f.tree, f.btn_invoke) == IM_PEER_OK, "reentrant invoke with destroy");
        CHECK(f.tree == NULL, "tree destroyed inside invoke callback");
    }

    /* 4b2. Deferred disconnect survives window teardown (RPC_E_CANTCALLOUT_ININPUTSYNCCALL) */
#ifdef IM_UIA_TEST_HOOKS
    {
        uia_fixture f;
        CHECK(fixture_init(&f), "deferred disc fixture");
        CHECK(im_uia_attach(&f.win, f.tree), "attach");
        im_uia_bridge *b = (im_uia_bridge *)f.win.state->uia_ctx;
        im_uia_bridge_addref(b); /* keep bridge inspectable after window close */
        b->activated = true;
        im_uia_provider *p = im_uia_provider_create(b, f.btn_invoke, false);
        CHECK(p != NULL, "prov create");
        im_uia_test_hooks h = {0};
        h.force_disconnect_inputsync = true;
        im_uia_set_test_hooks(&h);
        uint32_t done_before = im_uia_test_deferred_disc_completed();
        im_window_close(&f.win);
        /* Release caller's local ref so ONLY the deferred worker holds a ref until it disconnects and releases p. */
        IRawElementProviderSimple_Release(&p->simple);
        for (int i = 0; i < 40 && (im_uia_test_deferred_disc_pending() > 0u || b->live_providers > 0u); i++) Sleep(10);
        CHECK(im_uia_test_deferred_disc_pending() == 0u, "deferred disconnect worker must drain after teardown");
        CHECK(im_uia_test_deferred_disc_completed() > done_before, "deferred disconnect worker must have executed >= 1 item");
        CHECK(b->live_providers == 0u, "deferred disconnect worker must release retained provider ref (live_providers == 0)");
        im_uia_set_test_hooks(NULL);
        im_uia_bridge_release(b);
        im_peer_tree_destroy(f.tree);
    }
#endif

    /* 4c. 1,000 random open/query/retain/close cycles with retained provider verification */
    uint32_t rng = 0x12345678u;
    for (int iter = 0; iter < 1000; iter++) {
        rng = rng * 1664525u + 1013904223u;
        im_window w = {0};
        w.title = L"Stress";
        w.width = 200;
        w.height = 120;
        w.paint = dummy_paint;
        CHECK(im_window_open(&w, false), "stress open");
        im_peer_tree *t = (im_peer_tree *)calloc(1, sizeof(im_peer_tree));
        CHECK(t && im_peer_tree_init(t, test_allocator()) == IM_PEER_OK, "stress tree init");
        im_peer_desc d = {0};
        d.role = IM_ROLE_WINDOW; d.explicit_name = "Root"; d.state_flags = TEST_PEER_STATE_DEFAULT;
        im_peer_id root = make_peer(t, IM_PEER_NONE, &d);
        d.role = IM_ROLE_BUTTON; d.explicit_name = "B";
        im_peer_id btn = make_peer(t, root, &d);
        CHECK(im_uia_attach(&w, t), "stress attach");

        /* Directly instantiate a retained server provider via bridge internals to avoid 1000 OS COM roundtrips */
        im_uia_bridge *b = (im_uia_bridge *)w.state->uia_ctx;
        im_uia_provider *p = im_uia_provider_create(b, btn, false);
        CHECK(p != NULL, "provider create");
        IRawElementProviderSimple *simp = &p->simple;

        /* Verify IUnknown::QueryInterface works before close */
        IRawElementProviderFragment *frag = NULL;
        CHECK(SUCCEEDED(IRawElementProviderSimple_QueryInterface(simp, &IID_IRawElementProviderFragment, (void **)&frag)), "QI before close");

        if ((rng & 3u) == 0u) {
            im_uia_detach(&w);
            im_window_close(&w);
        } else if ((rng & 3u) == 1u) {
            im_window_close(&w);
        } else if ((rng & 3u) == 2u) {
            im_peer_remove(t, btn);
            im_window_close(&w);
        } else {
            im_window_close(&w);
            im_uia_detach(&w);
        }

        /* Retained COM interface MUST still answer QueryInterface/AddRef/Release, and return ELEMENTNOTAVAILABLE on data calls */
        IUnknown *u2 = NULL;
        CHECK(SUCCEEDED(IRawElementProviderSimple_QueryInterface(simp, &IID_IUnknown, (void **)&u2)) && u2 != NULL, "QI after close");
        IUnknown_Release(u2);

        VARIANT v; VariantInit(&v);
        HRESULT hr = IRawElementProviderSimple_GetPropertyValue(simp, UIA_NamePropertyId, &v);
        CHECK(hr == UIA_E_ELEMENTNOTAVAILABLE, "GetPropertyValue after close must return UIA_E_ELEMENTNOTAVAILABLE");
        enum ProviderOptions opts = 0;
        CHECK(IRawElementProviderSimple_get_ProviderOptions(simp, &opts) == UIA_E_ELEMENTNOTAVAILABLE,
              "get_ProviderOptions after close must return UIA_E_ELEMENTNOTAVAILABLE");
        IRawElementProviderSimple *host = NULL;
        CHECK(IRawElementProviderSimple_get_HostRawElementProvider(simp, &host) == UIA_E_ELEMENTNOTAVAILABLE,
              "get_HostRawElementProvider after close must return UIA_E_ELEMENTNOTAVAILABLE");
        SAFEARRAY *eroots = NULL;
        CHECK(IRawElementProviderFragment_GetEmbeddedFragmentRoots(frag, &eroots) == UIA_E_ELEMENTNOTAVAILABLE,
              "GetEmbeddedFragmentRoots after close must return UIA_E_ELEMENTNOTAVAILABLE");

        IRawElementProviderFragment_Release(frag);
        IRawElementProviderSimple_Release(simp);
        im_peer_tree_destroy(t);
    }

    printf("UIA_LIFETIME_STRESS_OK\n");
    return 0;
}

/* --- Mode 5: Fault injection (optional notify missing, DLL load fail, post invoke fail, OOM) --- */
static int run_mode_fault_injection(void) {
#ifdef IM_UIA_TEST_HOOKS
    /* 5a. Missing UiaRaiseNotificationEvent */
    {
        im_uia_test_hooks h = {0};
        h.hide_notify_export = true;
        im_uia_set_test_hooks(&h);
        im_uia_reset_api_for_test();
        const im_uia_api *api = im_uia_get_api();
        CHECK(api->ok && api->raise_notify == NULL, "api must succeed without UiaRaiseNotificationEvent");
    }
    /* 5b. Required DLL load failure */
    {
        im_uia_test_hooks h = {0};
        h.force_dll_load_fail = true;
        im_uia_set_test_hooks(&h);
        im_uia_reset_api_for_test();
        uia_fixture f;
        CHECK(fixture_init(&f), "dll fail fixture");
        CHECK(im_uia_attach(&f.win, f.tree), "attach");
        LRESULT lr = SendMessageW(f.win.state->native, WM_GETOBJECT, 0, (LPARAM)UiaRootObjectId);
        CHECK(lr == 0 && !im_uia_is_active(&f.win), "WM_GETOBJECT must degrade cleanly when DLL fails");
        im_window_close(&f.win);
        im_peer_tree_destroy(f.tree);
    }
    /* 5c. Restore clean API, then test OOM in BSTR / SAFEARRAY and recovery */
    {
        im_uia_set_test_hooks(NULL);
        im_uia_reset_api_for_test();
        const im_uia_api *api = im_uia_get_api();
        CHECK(api->ok, "api restored");

        im_uia_test_hooks h = {0};
        h.fail_bstr_after = 2;
        im_uia_set_test_hooks(&h);
        const char *arr[3] = { "a", "b", "c" };
        SAFEARRAY *sa = im_uia_make_bstr_array(arr, 3u);
        CHECK(sa == NULL, "mid-array BSTR OOM must fail cleanly");

        im_uia_set_test_hooks(NULL);
        sa = im_uia_make_bstr_array(arr, 3u);
        CHECK(sa != NULL, "must recover after OOM hook cleared");
        api->sa_destroy(sa);

        /* Mid-collection SAFEARRAY OOM on provider array must clean up partial providers and recover */
        uia_fixture fp;
        CHECK(fixture_init(&fp), "sa oom fixture");
        CHECK(im_uia_attach(&fp.win, fp.tree), "attach");
        im_uia_bridge *bp = (im_uia_bridge *)fp.win.state->uia_ctx;
        im_peer_id ids[3] = { fp.btn_invoke, fp.chk_toggle, fp.txt_value };
        im_uia_test_hooks hs = {0};
        hs.fail_sa_after = 2;
        im_uia_set_test_hooks(&hs);
        SAFEARRAY *psa_fail = im_uia_make_provider_array(bp, ids, 3u);
        CHECK(psa_fail == NULL, "mid-array provider SAFEARRAY OOM must fail");
        CHECK(im_uia_provider_count(&fp.win) == 0u, "provider array OOM must leak 0 providers");
        im_uia_set_test_hooks(NULL);
        SAFEARRAY *psa_ok = im_uia_make_provider_array(bp, ids, 3u);
        CHECK(psa_ok != NULL, "provider array must recover after OOM cleared");
        api->sa_destroy(psa_ok);
        CHECK(im_uia_provider_count(&fp.win) == 0u, "destroying recovered provider array must release all providers");
        im_window_close(&fp.win);
        im_peer_tree_destroy(fp.tree);
    }
    /* 5d. Failed PostMessageW rollback on Invoke (verify node unlinked and bridge refcount restored) */
    {
        uia_fixture f;
        CHECK(fixture_init(&f), "post fail fixture");
        CHECK(im_uia_attach(&f.win, f.tree), "attach");
        im_uia_test_hooks h = {0};
        h.force_post_invoke_fail = true;
        im_uia_set_test_hooks(&h);
        im_uia_bridge *b = (im_uia_bridge *)f.win.state->uia_ctx;
        im_uia_provider *p = im_uia_provider_create(b, f.btn_invoke, false);
        CHECK(p != NULL, "prov create");
        LONG refs_before = __atomic_load_n(&b->refcount, __ATOMIC_ACQUIRE);
        IInvokeProvider *inv = NULL;
        CHECK(SUCCEEDED(IRawElementProviderSimple_QueryInterface(&p->simple, &IID_IInvokeProvider, (void **)&inv)), "QI invoke");
        HRESULT hr = IInvokeProvider_Invoke(inv);
        CHECK(FAILED(hr), "Invoke must fail when PostMessageW fails");
        CHECK(b->invoke_head == NULL, "failed PostMessageW must unlink invoke node");
        CHECK(__atomic_load_n(&b->refcount, __ATOMIC_ACQUIRE) == refs_before, "failed PostMessageW must release bridge ref");
        IInvokeProvider_Release(inv);
        IRawElementProviderSimple_Release(&p->simple);
        im_uia_set_test_hooks(NULL);
        im_window_close(&f.win);
        im_peer_tree_destroy(f.tree);
    }
#endif
    printf("UIA_FAULT_INJECTION_OK\n");
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: test_uia --mode <idle|client-full|gallery-spawn|caption-spawn|lifetime-stress|fault-injection>\n");
        return 2;
    }
    const char *mode = (argc >= 3 && strcmp(argv[1], "--mode") == 0) ? argv[2] : argv[1];
    if (strcmp(mode, "idle") == 0) return run_mode_idle();
    if (strcmp(mode, "client-full") == 0) return run_mode_client_full();
    if (strcmp(mode, "gallery-spawn") == 0 && argc >= 4) return run_mode_gallery_spawn(argv[3], false);
    if (strcmp(mode, "caption-spawn") == 0 && argc >= 4) return run_mode_gallery_spawn(argv[3], true);
    if (strcmp(mode, "lifetime-stress") == 0) return run_mode_lifetime_stress();
    if (strcmp(mode, "fault-injection") == 0) return run_mode_fault_injection();
    fprintf(stderr, "unknown mode: %s\n", mode);
    return 2;
}
