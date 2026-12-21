/* Impossible UI: compiled WinUI virtualized ListView control with 64-bit scroll and four selection modes. Portable.
   Ported from pinned microsoft-ui-xaml (MIT):
   - controls/dev/CommonStyles/ListViewItem_themeresources.xaml
   - dxaml/xcp/core/inc/ListViewBaseItem.h
   - dxaml/xcp/core/inc/ListViewItemChrome.h */
#include "controls/listview.h"
#include "peer_internal.h"
#include "controls/textbox.h"
#include "icon.h"
#include "layer.h"
#include "text.h"

static im_fixed lv_scaled(im_fixed value, im_fixed scale) {
    return (im_fixed)(((int64_t)value * scale + IM_ONE / 2) >> 16);
}

static im_fixed lv_whole(im_fixed value) {
    return (value + IM_ONE / 2) & ~(IM_ONE - 1);
}

static im_fixed lv_dev_to_logical(im_fixed dev, im_fixed scale) {
    if (scale <= 0) return dev;
    return (im_fixed)(((int64_t)dev << 16) / (int64_t)scale);
}

static bool lv_rect_contains(im_rect r, im_fixed x, im_fixed y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

static bool lv_is_enabled(const im_listview *lv) {
    return lv->is_enabled && (!lv->node || im_engine_node_is_effectively_enabled(lv->node));
}

static int64_t lv_max_scroll(const im_listview *lv, im_fixed viewport_h) {
    if (lv->row_count == 0u || lv->row_height <= 0) return 0;
    int64_t total = (int64_t)lv->row_count * (int64_t)lv->row_height;
    int64_t vp = viewport_h > 0 ? (int64_t)viewport_h : 0;
    return total > vp ? (total - vp) : 0;
}

static void lv_clamp_scroll(im_listview *lv, im_fixed viewport_h) {
    int64_t mx = lv_max_scroll(lv, viewport_h);
    if (lv->scroll_y < 0) lv->scroll_y = 0;
    if (lv->scroll_y > mx) lv->scroll_y = mx;
}

static bool lv_in_range(const im_listview *lv, uint32_t idx) {
    return lv->has_range && idx >= lv->range_start && idx <= lv->range_end;
}

/* Binary search sparse sorted array; returns true if found and writes index/insertion point to *out_pos. */
static bool lv_sparse_find(const im_listview *lv, uint32_t idx, uint32_t *out_pos) {
    uint32_t lo = 0u, hi = lv->sparse_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (lv->sparse[mid] < idx) lo = mid + 1u;
        else hi = mid;
    }
    if (out_pos) *out_pos = lo;
    return lo < lv->sparse_count && lv->sparse[lo] == idx;
}

static bool lv_sparse_toggle(im_listview *lv, uint32_t idx) {
    uint32_t pos = 0u;
    if (lv_sparse_find(lv, idx, &pos)) {
        for (uint32_t i = pos + 1u; i < lv->sparse_count; i++) {
            lv->sparse[i - 1u] = lv->sparse[i];
        }
        lv->sparse_count--;
        return true;
    }
    if (lv->sparse_count == lv->sparse_cap) {
        uint32_t new_cap = lv->sparse_cap ? lv->sparse_cap * 2u : 16u;
        uint32_t *nb = (uint32_t *)lv->alloc.alloc(lv->alloc.ctx, (size_t)new_cap * sizeof(uint32_t));
        if (!nb) return false;
        for (uint32_t i = 0u; i < lv->sparse_count; i++) nb[i] = lv->sparse[i];
        if (lv->sparse) lv->alloc.free(lv->alloc.ctx, lv->sparse, (size_t)lv->sparse_cap * sizeof(uint32_t));
        lv->sparse = nb;
        lv->sparse_cap = new_cap;
    }
    for (uint32_t i = lv->sparse_count; i > pos; i--) {
        lv->sparse[i] = lv->sparse[i - 1u];
    }
    lv->sparse[pos] = idx;
    lv->sparse_count++;
    return true;
}

static bool lv_row_disabled(const im_listview *lv, uint32_t idx) {
    if (!lv->get_item || idx >= lv->row_count) return false;
    im_list_item item = {0};
    if (!lv->get_item(lv->get_item_ctx, idx, &item)) return false;
    return item.disabled;
}

static bool lv_fire_selection_changed(im_listview *lv) {
    if (!lv || !lv->on_selection_changed) return true;
    bool destroyed = false;
    bool *prev = lv->in_callback_destroyed;
    lv->in_callback_destroyed = &destroyed;
    lv->on_selection_changed(lv, lv->on_selection_changed_ctx);
    if (destroyed) {
        if (prev) *prev = true;
        return false;
    }
    lv->in_callback_destroyed = prev;
    return true;
}

static bool lv_fire_activated(im_listview *lv, uint32_t idx) {
    if (!lv || !lv->on_item_activated) return true;
    bool destroyed = false;
    bool *prev = lv->in_callback_destroyed;
    lv->in_callback_destroyed = &destroyed;
    lv->on_item_activated(lv, idx, lv->on_item_activated_ctx);
    if (destroyed) {
        if (prev) *prev = true;
        return false;
    }
    lv->in_callback_destroyed = prev;
    return true;
}

bool im_listview_init(im_listview *lv, im_allocator alloc, const im_palette *palette) {
    if (!lv || !alloc.alloc || !alloc.free) return false;
    for (size_t i = 0; i < sizeof(*lv); i++) ((uint8_t *)lv)[i] = 0u;
    lv->alloc = alloc;
    if (palette) lv->palette = *palette;
    lv->row_height = IM_LISTVIEW_DEFAULT_ROW_HEIGHT_DIP * IM_ONE;
    lv->is_enabled = true;
    lv->scroll_lines = IM_APPEARANCE_DEFAULT_SCROLL_LINES;
    lv->selection_mode = IM_LIST_SELECT_SINGLE;
    lv->focused_index = IM_LISTVIEW_NO_INDEX;
    lv->anchor_index = IM_LISTVIEW_NO_INDEX;
    lv->hovered_index = IM_LISTVIEW_NO_INDEX;
    lv->pressed_index = IM_LISTVIEW_NO_INDEX;
    return true;
}

void im_listview_destroy(im_listview *lv) {
    if (!lv) return;
    if (lv->in_callback_destroyed) {
        *lv->in_callback_destroyed = true;
    }
    if (lv->sparse && lv->alloc.free) {
        lv->alloc.free(lv->alloc.ctx, lv->sparse, (size_t)lv->sparse_cap * sizeof(uint32_t));
        lv->sparse = NULL;
    }
    lv->sparse_count = 0u;
    lv->sparse_cap = 0u;
    if (lv->peer_tree && lv->peer_id != IM_PEER_NONE) {
        im_peer_tree *pt = lv->peer_tree;
        im_peer_id pid = lv->peer_id;
        lv->peer_tree = NULL;
        lv->peer_id = IM_PEER_NONE;
        (void)im_peer_remove(pt, pid);
    }
    lv->on_selection_changed = NULL;
    lv->on_selection_changed_ctx = NULL;
    lv->on_item_activated = NULL;
    lv->on_item_activated_ctx = NULL;
    lv->node = NULL;
}

void im_listview_attach_node(im_listview *lv, im_node *node, const im_palette *window_palette) {
    if (!lv) return;
    lv->node = node;
    if (node) {
        im_engine_node_configure_focusable(node, true, true);
    }
    if (window_palette) lv->palette = *window_palette;
}

void im_listview_set_font(im_listview *lv, const im_font *font) {
    if (!lv) return;
    lv->font = font;
}

static void lv_invalidate_row_peers(im_listview *lv) {
    if (!lv) return;
    lv->items_generation++;
    if (!lv->peer_tree || lv->peer_id == IM_PEER_NONE) return;
    im_peer_slot *ps = NULL;
    if (im_peer_resolve_slot(lv->peer_tree, lv->peer_id, &ps) != IM_PEER_OK || !ps) return;
    while (ps->first_child != IM_PEER_NONE) {
        im_peer_id ch = ps->first_child;
        (void)im_peer_remove(lv->peer_tree, ch);
        if (im_peer_resolve_slot(lv->peer_tree, lv->peer_id, &ps) != IM_PEER_OK || !ps) break;
    }
}

void im_listview_set_items(im_listview *lv, uint32_t row_count, im_list_get_item_fn fn, IM_CONTEXT void *ctx) {
    if (!lv) return;
    lv->get_item = fn;
    lv->get_item_ctx = ctx;
    im_listview_set_row_count(lv, row_count, 0);
}

void im_listview_set_row_count(im_listview *lv, uint32_t row_count, im_fixed viewport_height_dip) {
    if (!lv) return;
    lv_invalidate_row_peers(lv);
    lv->row_count = row_count;
    if (row_count == 0u) {
        lv->has_range = false;
        lv->sparse_count = 0u;
        lv->focused_index = IM_LISTVIEW_NO_INDEX;
        lv->anchor_index = IM_LISTVIEW_NO_INDEX;
        lv->hovered_index = IM_LISTVIEW_NO_INDEX;
        lv->pressed_index = IM_LISTVIEW_NO_INDEX;
        lv->scroll_y = 0;
        return;
    }
    if (lv->has_range) {
        if (lv->range_start >= row_count) {
            lv->has_range = false;
        } else if (lv->range_end >= row_count) {
            lv->range_end = row_count - 1u;
        }
    }
    while (lv->sparse_count > 0u && lv->sparse[lv->sparse_count - 1u] >= row_count) {
        lv->sparse_count--;
    }
    if (lv->focused_index != IM_LISTVIEW_NO_INDEX && lv->focused_index >= row_count) {
        lv->focused_index = row_count - 1u;
    }
    if (lv->anchor_index != IM_LISTVIEW_NO_INDEX && lv->anchor_index >= row_count) {
        lv->anchor_index = row_count - 1u;
    }
    if (lv->hovered_index != IM_LISTVIEW_NO_INDEX && lv->hovered_index >= row_count) {
        lv->hovered_index = IM_LISTVIEW_NO_INDEX;
    }
    if (lv->pressed_index != IM_LISTVIEW_NO_INDEX && lv->pressed_index >= row_count) {
        lv->pressed_index = IM_LISTVIEW_NO_INDEX;
    }
    if (viewport_height_dip > 0) {
        lv_clamp_scroll(lv, viewport_height_dip);
    } else {
        int64_t max_all = (int64_t)row_count * (int64_t)lv->row_height;
        if (lv->scroll_y > max_all) lv->scroll_y = max_all;
    }
}

void im_listview_set_row_height(im_listview *lv, im_fixed row_height_dip) {
    if (!lv || row_height_dip <= 0) return;
    lv->row_height = row_height_dip;
}

void im_listview_set_selection_mode(im_listview *lv, im_list_selection_mode mode) {
    if (!lv) return;
    lv->selection_mode = mode;
    if (mode == IM_LIST_SELECT_NONE) {
        im_listview_clear_selection(lv);
    } else if (mode == IM_LIST_SELECT_SINGLE && im_listview_selected_count(lv) > 1u) {
        uint32_t keep = (lv->focused_index < lv->row_count && im_listview_is_selected(lv, lv->focused_index))
                      ? lv->focused_index : IM_LISTVIEW_NO_INDEX;
        im_listview_clear_selection(lv);
        if (keep != IM_LISTVIEW_NO_INDEX) (void)im_listview_select_single(lv, keep);
    }
}

static void lv_sync_peer_state(im_listview *lv) {
    if (!lv || !lv->peer_tree || lv->peer_id == IM_PEER_NONE) return;
    im_peer_info pi;
    if (im_peer_get_info(lv->peer_tree, lv->peer_id, &pi) != IM_PEER_OK) return;
    uint32_t f = pi.state_flags;
    f = lv->is_enabled ? (f | IM_PEER_STATE_ENABLED) : (f & ~IM_PEER_STATE_ENABLED);
    (void)im_peer_set_state_flags(lv->peer_tree, lv->peer_id, f);
    if (lv->focused) {
        (void)im_peer_set_focus(lv->peer_tree, lv->peer_id);
    } else if (lv->peer_tree->focused_peer == lv->peer_id) {
        (void)im_peer_set_focus(lv->peer_tree, IM_PEER_NONE);
    }
}

void im_listview_set_enabled(im_listview *lv, bool enabled) {
    if (!lv) return;
    lv->is_enabled = enabled;
    if (lv->node) im_engine_node_set_enabled(lv->node, enabled);
    if (!enabled) {
        lv->pointer_pressed = false;
        lv->touch_dragging = false;
        lv->hovered_index = IM_LISTVIEW_NO_INDEX;
        lv->pressed_index = IM_LISTVIEW_NO_INDEX;
    }
    lv_sync_peer_state(lv);
}

void im_listview_set_focus(im_listview *lv, bool focused) {
    if (!lv) return;
    lv->focused = focused && lv_is_enabled(lv);
    if (lv->focused && lv->focused_index == IM_LISTVIEW_NO_INDEX && lv->row_count > 0u) {
        lv->focused_index = 0u;
    }
    lv_sync_peer_state(lv);
}

void im_listview_refresh_appearance(im_listview *lv, const im_appearance *app) {
    if (!lv || !app) return;
    lv->palette = app->palette;
    lv->scroll_lines = app->scroll_lines;
}

bool im_listview_set_hover(im_listview *lv, bool hovered) {
    if (!lv || hovered) return false;
    bool had = lv->hovered_index != IM_LISTVIEW_NO_INDEX;
    lv->hovered_index = IM_LISTVIEW_NO_INDEX;
    return had;
}

bool im_listview_is_selected(const im_listview *lv, uint32_t index) {
    if (!lv || index >= lv->row_count) return false;
    bool in_r = lv_in_range(lv, index);
    bool in_s = lv_sparse_find(lv, index, NULL);
    if (!(in_r ^ in_s)) return false;
    /* Disabled rows are never selectable even when inside a range selection. */
    if (lv->has_range && lv_row_disabled(lv, index)) return false;
    return true;
}

uint32_t im_listview_selected_count(const im_listview *lv) {
    if (!lv || lv->row_count == 0u) return 0u;
    uint32_t count = lv->has_range ? (lv->range_end - lv->range_start + 1u) : 0u;
    for (uint32_t i = 0u; i < lv->sparse_count; i++) {
        if (lv_in_range(lv, lv->sparse[i])) count--;
        else count++;
    }
    return count;
}

void im_listview_clear_selection(im_listview *lv) {
    if (!lv) return;
    lv->has_range = false;
    lv->sparse_count = 0u;
}

bool im_listview_select_single(im_listview *lv, uint32_t index) {
    if (!lv || index >= lv->row_count || lv->selection_mode == IM_LIST_SELECT_NONE) return false;
    if (lv_row_disabled(lv, index)) return false;
    lv->has_range = true;
    lv->range_start = index;
    lv->range_end = index;
    lv->sparse_count = 0u;
    lv->anchor_index = index;
    lv->focused_index = index;
    return true;
}

static bool lv_select_range(im_listview *lv, uint32_t a, uint32_t b) {
    if (a >= lv->row_count || b >= lv->row_count) return false;
    uint32_t lo = a < b ? a : b;
    uint32_t hi = a < b ? b : a;
    lv->has_range = true;
    lv->range_start = lo;
    lv->range_end = hi;
    lv->sparse_count = 0u;
    return true;
}

void im_listview_visible_range(const im_listview *lv, im_fixed viewport_height_dip,
                               uint32_t *out_first, uint32_t *out_count) {
    if (!lv || lv->row_count == 0u || lv->row_height <= 0 || viewport_height_dip <= 0) {
        if (out_first) *out_first = 0u;
        if (out_count) *out_count = 0u;
        return;
    }
    int64_t rh = (int64_t)lv->row_height;
    int64_t sy = lv->scroll_y < 0 ? 0 : lv->scroll_y;
    int64_t first64 = sy / rh;
    if (first64 >= (int64_t)lv->row_count) {
        if (out_first) *out_first = lv->row_count;
        if (out_count) *out_count = 0u;
        return;
    }
    int64_t end64 = (sy + (int64_t)viewport_height_dip + rh - 1) / rh;
    if (end64 > (int64_t)lv->row_count) end64 = (int64_t)lv->row_count;
    uint32_t first = (uint32_t)first64;
    uint32_t count = end64 > first64 ? (uint32_t)(end64 - first64) : 0u;
    if (out_first) *out_first = first;
    if (out_count) *out_count = count;
}

void im_listview_scroll_into_view(im_listview *lv, uint32_t index, im_fixed viewport_height_dip) {
    if (!lv || index >= lv->row_count || lv->row_height <= 0 || viewport_height_dip <= 0) return;
    int64_t row_top = (int64_t)index * (int64_t)lv->row_height;
    int64_t row_bot = row_top + (int64_t)lv->row_height;
    if (row_top < lv->scroll_y) {
        lv->scroll_y = row_top;
    } else if (row_bot > lv->scroll_y + (int64_t)viewport_height_dip) {
        lv->scroll_y = row_bot - (int64_t)viewport_height_dip;
    }
    lv_clamp_scroll(lv, viewport_height_dip);
}

static uint32_t lv_hit_row(const im_listview *lv, im_rect bounds, im_fixed ly) {
    if (lv->row_count == 0u || lv->row_height <= 0) return IM_LISTVIEW_NO_INDEX;
    int64_t y_in_list = (int64_t)(ly - bounds.top) + lv->scroll_y;
    if (y_in_list < 0) return IM_LISTVIEW_NO_INDEX;
    int64_t idx64 = y_in_list / (int64_t)lv->row_height;
    if (idx64 < 0 || idx64 >= (int64_t)lv->row_count) return IM_LISTVIEW_NO_INDEX;
    return (uint32_t)idx64;
}

static bool lv_apply_row_click(im_listview *lv, uint32_t idx, uint32_t mods, bool known_enabled) {
    if (idx >= lv->row_count) return false;
    if (!known_enabled && lv_row_disabled(lv, idx)) return false;
    lv->focused_index = idx;
    bool ctrl = (mods & IM_INPUT_MOD_CTRL) != 0u;
    bool shift = (mods & IM_INPUT_MOD_SHIFT) != 0u;

    switch (lv->selection_mode) {
    case IM_LIST_SELECT_NONE:
        return false;
    case IM_LIST_SELECT_SINGLE:
        if (ctrl && im_listview_is_selected(lv, idx)) {
            im_listview_clear_selection(lv);
            return true;
        }
        lv->has_range = true;
        lv->range_start = idx;
        lv->range_end = idx;
        lv->sparse_count = 0u;
        lv->anchor_index = idx;
        lv->focused_index = idx;
        return true;
    case IM_LIST_SELECT_MULTIPLE:
        lv->anchor_index = idx;
        return lv_sparse_toggle(lv, idx);
    case IM_LIST_SELECT_EXTENDED:
        if (shift && lv->anchor_index < lv->row_count) {
            return lv_select_range(lv, lv->anchor_index, idx);
        }
        if (ctrl) {
            lv->anchor_index = idx;
            return lv_sparse_toggle(lv, idx);
        }
        lv->has_range = true;
        lv->range_start = idx;
        lv->range_end = idx;
        lv->sparse_count = 0u;
        lv->anchor_index = idx;
        lv->focused_index = idx;
        return true;
    default:
        return false;
    }
}

bool im_listview_handle_event(im_listview *lv, const im_input_event *ev, im_rect bounds, im_fixed scale,
                              im_focus_manager *focus, uint32_t now_ms, bool *out_repaint) {
    (void)now_ms;
    if (out_repaint) *out_repaint = false;
    if (!lv || !ev) return false;

    if (ev->kind == IM_INPUT_FOCUS_LOST || ev->kind == IM_INPUT_POINTER_CANCEL) {
        if (ev->kind == IM_INPUT_POINTER_CANCEL && (lv->pointer_pressed || lv->touch_dragging) &&
            ev->pointer_id != lv->active_pointer_id) {
            return false;
        }
        bool had = lv->pointer_pressed || lv->touch_dragging;
        lv->pointer_pressed = false;
        lv->touch_dragging = false;
        lv->pressed_index = IM_LISTVIEW_NO_INDEX;
        if (ev->kind == IM_INPUT_FOCUS_LOST) {
            lv->hovered_index = IM_LISTVIEW_NO_INDEX;
            return false;
        }
        if (had && out_repaint) *out_repaint = true;
        return had;
    }

    if (!lv_is_enabled(lv)) return false;

    im_fixed lx = lv_dev_to_logical(ev->dev_x, scale);
    im_fixed ly = lv_dev_to_logical(ev->dev_y, scale);
    im_fixed vp_h = bounds.bottom - bounds.top;

    switch (ev->kind) {
    case IM_INPUT_POINTER_WHEEL: {
        if (!lv_rect_contains(bounds, lx, ly)) return false;
        if (lv->row_count == 0u || ev->wheel_dy == 0 || lv->scroll_lines == 0u) return false;
        int64_t prev = lv->scroll_y;
        /* Positive wheel_dy scrolls up (decreases scroll_y). Honours scroll_lines and preserves fractional remainders. */
        int64_t step_unit = (lv->scroll_lines == IM_APPEARANCE_SCROLL_PAGE)
                          ? (int64_t)(vp_h > lv->row_height ? vp_h : lv->row_height)
                          : ((int64_t)lv->scroll_lines * (int64_t)lv->row_height);
        if (ev->wheel_is_precise) {
            int64_t num = (int64_t)ev->wheel_dy * step_unit + lv->wheel_rem_y;
            int64_t step_px = num / 120;
            lv->wheel_rem_y = num - step_px * 120;
            lv->scroll_y -= step_px;
        } else {
            int64_t total_num = (int64_t)ev->wheel_dy + lv->wheel_rem_y;
            int64_t detents = total_num / 120;
            lv->wheel_rem_y = total_num - detents * 120;
            lv->scroll_y -= detents * step_unit;
        }
        lv_clamp_scroll(lv, vp_h);
        if (lv->scroll_y != prev) {
            if (out_repaint) *out_repaint = true;
        }
        return true;
    }

    case IM_INPUT_POINTER_MOVE: {
        bool inside = lv_rect_contains(bounds, lx, ly);
        if (lv->pointer_pressed && ev->pointer_id == lv->active_pointer_id && ev->device == IM_DEVICE_TOUCH) {
            int64_t dy64 = (int64_t)ly - (int64_t)lv->touch_start_y;
            int64_t abs_dy64 = dy64 < 0 ? -dy64 : dy64;
            if (!lv->touch_dragging && abs_dy64 >= (int64_t)(4 * IM_ONE)) {
                lv->touch_dragging = true;
                lv->pressed_index = IM_LISTVIEW_NO_INDEX;
            }
            if (lv->touch_dragging) {
                lv->scroll_y = lv->touch_start_scroll_y - dy64;
                lv_clamp_scroll(lv, vp_h);
                if (out_repaint) *out_repaint = true;
                return true;
            }
        }
        uint32_t next_hover = inside ? lv_hit_row(lv, bounds, ly) : IM_LISTVIEW_NO_INDEX;
        if (next_hover != lv->hovered_index) {
            lv->hovered_index = next_hover;
            if (out_repaint) *out_repaint = true;
        }
        return lv->pointer_pressed;
    }

    case IM_INPUT_POINTER_DOWN: {
        if (!lv_rect_contains(bounds, lx, ly)) return false;
        if (focus && lv->node) {
            bool destroyed = false;
            bool *prev = lv->in_callback_destroyed;
            lv->in_callback_destroyed = &destroyed;
            (void)im_engine_focus_set(focus, lv->node, IM_FOCUS_POINTER);
            if (destroyed) {
                if (prev) *prev = true;
                return true;
            }
            lv->in_callback_destroyed = prev;
        }
        im_listview_set_focus(lv, true);
        uint32_t idx = lv_hit_row(lv, bounds, ly);
        lv->pointer_pressed = true;
        lv->touch_dragging = false;
        lv->active_pointer_id = ev->pointer_id;
        lv->touch_start_y = ly;
        lv->touch_start_scroll_y = lv->scroll_y;
        lv->pressed_index = (idx < lv->row_count && !lv_row_disabled(lv, idx)) ? idx : IM_LISTVIEW_NO_INDEX;
        if (out_repaint) *out_repaint = true;
        return true;
    }

    case IM_INPUT_POINTER_UP: {
        if (!lv->pointer_pressed || ev->pointer_id != lv->active_pointer_id) return false;
        uint32_t pressed = lv->pressed_index;
        bool was_drag = lv->touch_dragging;
        lv->pointer_pressed = false;
        lv->touch_dragging = false;
        lv->pressed_index = IM_LISTVIEW_NO_INDEX;
        if (!was_drag && lv_rect_contains(bounds, lx, ly)) {
            uint32_t up_idx = lv_hit_row(lv, bounds, ly);
            if (up_idx != IM_LISTVIEW_NO_INDEX && up_idx == pressed) {
                /* pressed was already verified enabled on POINTER_DOWN; avoid redundant provider calls. */
                bool sel_changed = lv_apply_row_click(lv, up_idx, ev->mods, true);
                if (out_repaint) *out_repaint = true;
                if (sel_changed) {
                    if (!lv_fire_selection_changed(lv)) return true;
                }
                if (!lv_fire_activated(lv, up_idx)) return true;
                return true;
            }
        }
        if (out_repaint) *out_repaint = true;
        return true;
    }

    case IM_INPUT_KEY_DOWN: {
        if (lv->row_count == 0u) return false;
        bool ctrl = (ev->mods & IM_INPUT_MOD_CTRL) != 0u;
        bool shift = (ev->mods & IM_INPUT_MOD_SHIFT) != 0u;
        if (ctrl && (ev->key == 'A' || ev->key == 'a')) {
            if (lv->selection_mode == IM_LIST_SELECT_MULTIPLE || lv->selection_mode == IM_LIST_SELECT_EXTENDED) {
                lv->has_range = true;
                lv->range_start = 0u;
                lv->range_end = lv->row_count - 1u;
                lv->sparse_count = 0u;
                if (out_repaint) *out_repaint = true;
                (void)lv_fire_selection_changed(lv);
                return true;
            }
            return false;
        }
        uint32_t cur = lv->focused_index < lv->row_count ? lv->focused_index : 0u;
        uint32_t next = cur;
        uint32_t page_rows = (vp_h > lv->row_height) ? (uint32_t)(vp_h / lv->row_height) : 1u;
        bool nav_key = true;
        switch (ev->key) {
        case IM_VK_UP:    next = cur > 0u ? cur - 1u : 0u; break;
        case IM_VK_DOWN:  next = cur + 1u < lv->row_count ? cur + 1u : lv->row_count - 1u; break;
        case IM_VK_HOME:  next = 0u; break;
        case IM_VK_END:   next = lv->row_count - 1u; break;
        case IM_VK_PRIOR: next = cur > page_rows ? cur - page_rows : 0u; break;
        case IM_VK_NEXT:  next = (cur + page_rows < lv->row_count) ? (cur + page_rows) : (lv->row_count - 1u); break;
        case IM_VK_SPACE:
        case IM_VK_RETURN: {
            nav_key = false;
            bool sel_ch = lv_apply_row_click(lv, cur, ev->mods, false);
            if (out_repaint) *out_repaint = true;
            if (sel_ch) {
                if (!lv_fire_selection_changed(lv)) return true;
            }
            if (ev->key == IM_VK_RETURN && !lv_row_disabled(lv, cur)) {
                (void)lv_fire_activated(lv, cur);
            }
            return true;
        }
        default:
            nav_key = false;
            break;
        }
        if (nav_key) {
            lv->focused_index = next;
            im_listview_scroll_into_view(lv, next, vp_h);
            bool sel_ch = false;
            if (lv->selection_mode == IM_LIST_SELECT_SINGLE && !ctrl) {
                sel_ch = im_listview_select_single(lv, next);
            } else if (lv->selection_mode == IM_LIST_SELECT_EXTENDED) {
                if (shift) {
                    if (lv->anchor_index >= lv->row_count) lv->anchor_index = cur;
                    sel_ch = lv_select_range(lv, lv->anchor_index, next);
                } else if (!ctrl) {
                    sel_ch = im_listview_select_single(lv, next);
                }
            }
            if (out_repaint) *out_repaint = true;
            if (sel_ch) (void)lv_fire_selection_changed(lv);
            return true;
        }
        return false;
    }

    default:
        return false;
    }
}

void im_listview_draw(im_listview *lv, im_surface *surface, im_rect bounds, uint32_t now_ms) {
    if (!lv || !surface) return;
    im_fixed s = surface->scale;
    im_fixed vp_h_log = lv_dev_to_logical(bounds.bottom - bounds.top, s);
    lv_clamp_scroll(lv, vp_h_log);

    uint32_t first = 0u, vis_count = 0u;
    im_listview_visible_range(lv, vp_h_log, &first, &vis_count);
    lv->last_first_visible = first;
    lv->last_visible_count = vis_count;
    lv->last_drawn_rows = 0u;
    lv->last_provider_calls = 0u;

    const im_fixed *corner = im_value(&surface->palette, IM_VALUE_ControlCornerRadius);
    im_radii item_radii = {
        lv_scaled(corner[0], s), lv_scaled(corner[1], s),
        lv_scaled(corner[2], s), lv_scaled(corner[3], s)
    };
    const im_fixed *cb_corner = im_value(&surface->palette, IM_VALUE_ListViewItemCheckBoxCornerRadius);
    im_radii cb_radii = {
        lv_scaled(cb_corner[0], s), lv_scaled(cb_corner[1], s),
        lv_scaled(cb_corner[2], s), lv_scaled(cb_corner[3], s)
    };
    im_fixed pad_x = lv_scaled(4 * IM_ONE, s);
    im_fixed pad_y = lv_scaled(2 * IM_ONE, s);
    bool multi = (lv->selection_mode == IM_LIST_SELECT_MULTIPLE);
    bool list_en = lv_is_enabled(lv);

    /* Clip partial top/bottom scrolled rows strictly to the ListView viewport bounds. */
    im_layer_ctx local_layers;
    bool created_layers = false;
    bool clip_pushed = false;
    if (bounds.right > bounds.left && bounds.bottom > bounds.top) {
        if (!surface->layers) {
            if (im_layer_init(&local_layers, surface, lv->alloc, 0u)) {
                created_layers = true;
            }
        }
        if (surface->layers) {
            clip_pushed = im_layer_push_clip_rect(surface->layers, bounds);
        }
    }

    im_engine_state item_sm;
    im_engine_states_init(&item_sm, IM_ENGINE_TEMPLATE_LIST_VIEW_ITEM_EXPANDED, &surface->palette);
    im_engine_states_set_reduced_motion(&item_sm, true, now_ms);
    if (lv->node) {
        im_engine_states_set_resource_context(&item_sm, lv->node, &surface->palette);
    }

    for (uint32_t i = 0u; i < vis_count; i++) {
        uint32_t idx = first + i;
        im_list_item item = {0};
        bool avail = false;
        if (lv->get_item) {
            lv->last_provider_calls++;
            avail = lv->get_item(lv->get_item_ctx, idx, &item);
        }
        bool is_ph = !avail || item.is_placeholder;
        bool row_en = list_en && !item.disabled;
        bool sel = !is_ph && (lv_in_range(lv, idx) ^ lv_sparse_find(lv, idx, NULL));
        bool hov = row_en && (idx == lv->hovered_index);
        bool prs = row_en && (idx == lv->pressed_index);

        const char *common = "Normal";
        if (sel && prs) common = "PressedSelected";
        else if (sel && hov) common = "PointerOverSelected";
        else if (sel) common = "Selected";
        else if (prs) common = "Pressed";
        else if (hov) common = "PointerOver";

        (void)im_engine_states_go_to(&item_sm, common, now_ms);
        (void)im_engine_states_go_to(&item_sm, row_en ? "Enabled" : "Disabled", now_ms);
        (void)im_engine_states_go_to(&item_sm, multi ? "MultiSelectEnabled" : "MultiSelectDisabled", now_ms);
        (void)im_engine_states_go_to(&item_sm, is_ph ? "DataPlaceholder" : "DataAvailable", now_ms);

        int64_t row_y_log = (int64_t)idx * (int64_t)lv->row_height - lv->scroll_y;
        im_fixed ry0 = bounds.top + lv_scaled((im_fixed)row_y_log, s);
        im_fixed ry1 = bounds.top + lv_scaled((im_fixed)(row_y_log + (int64_t)lv->row_height), s);
        if (ry1 <= bounds.top || ry0 >= bounds.bottom) continue;

        im_rect item_r = { bounds.left + pad_x, ry0 + pad_y, bounds.right - pad_x, ry1 - pad_y };
        if (item_r.right <= item_r.left || item_r.bottom <= item_r.top) continue;

        uint32_t bg = im_engine_states_sample_color(&item_sm, "BorderBackground", "Fill", now_ms, 0u);
        im_fixed bg_op = im_engine_states_sample_fixed(&item_sm, "BorderBackground", "Opacity", now_ms, (sel || hov || prs) ? IM_ONE : 0);
        if (bg_op < 0) bg_op = 0;
        if (bg_op > IM_ONE) bg_op = IM_ONE;
        uint32_t bg_a = ((bg >> 24) * (uint32_t)bg_op + (uint32_t)(IM_ONE / 2)) >> 16;
        if (bg_a > 0u) {
            uint32_t eff_bg = (bg_a << 24) | (bg & 0x00FFFFFFu);
            im_fill_argb(surface, item_r, item_radii, eff_bg);
        }

        /* Left accent selection indicator pill (3x16 DIPs) matching WinUI ListViewItemPresenter. */
        if (sel) {
            im_fixed pill_w = lv_whole(lv_scaled(3 * IM_ONE, s));
            if (pill_w < IM_ONE) pill_w = IM_ONE;
            im_fixed pill_h = lv_scaled(16 * IM_ONE, s);
            im_fixed py = item_r.top + ((item_r.bottom - item_r.top) - pill_h) / 2;
            im_rect pill = { item_r.left, py, item_r.left + pill_w, py + pill_h };
            im_fixed pr = pill_w / 2;
            uint32_t pill_col = im_brush_over(&surface->palette, IM_BRUSH_ListViewItemSelectionIndicatorBrush, 0, IM_ONE, s);
            im_fill_argb(surface, pill, (im_radii){ pr, pr, pr, pr }, pill_col);
        }

        bool rtl_item = im_engine_node_is_rtl(lv->node);
        im_fixed text_left = item_r.left + lv_scaled(12 * IM_ONE, s);
        im_fixed text_right = item_r.right - lv_scaled(8 * IM_ONE, s);
        if (multi) {
            im_fixed cb_sz = lv_scaled(20 * IM_ONE, s);
            im_fixed cb_x = rtl_item
                ? (item_r.right - lv_scaled(10 * IM_ONE, s) - cb_sz)
                : (item_r.left + lv_scaled(10 * IM_ONE, s));
            im_fixed cb_y = item_r.top + ((item_r.bottom - item_r.top) - cb_sz) / 2;
            im_rect cb = { cb_x, cb_y, cb_x + cb_sz, cb_y + cb_sz };
            im_fixed bthick = lv_whole(lv_scaled(IM_ONE, s));
            if (bthick < IM_ONE) bthick = IM_ONE;
            uint32_t cb_bg = sel ? im_brush_over(&surface->palette, IM_BRUSH_ListViewItemCheckBoxBrush, 0, IM_ONE, s)
                                 : im_brush_over(&surface->palette, IM_BRUSH_ListViewItemBackground, 0, IM_ONE, s);
            uint32_t cb_bd = im_brush_over(&surface->palette, IM_BRUSH_ListViewItemCheckBoxBorderBrush, 0, IM_ONE, s);
            im_fill_argb(surface, cb, cb_radii, cb_bg);
            im_stroke_argb(surface, cb, cb_radii, bthick, cb_bd);
            if (sel) {
                im_rect ir = im_inset(cb, lv_scaled(4 * IM_ONE, s));
                uint32_t ck = im_brush_over(&surface->palette, IM_BRUSH_ListViewItemCheckBrush, 0, IM_ONE, s);
                (void)im_icon_draw(surface, lv->alloc, IM_ICON_CHECKMARK, IM_ICON_REGULAR, ir, ck, ck, false);
            }
            if (rtl_item) {
                text_right = cb.left - lv_scaled(10 * IM_ONE, s);
            } else {
                text_left = cb.right + lv_scaled(10 * IM_ONE, s);
            }
        }

        if (is_ph) {
            uint32_t ph_col = im_brush_over(&surface->palette, IM_BRUSH_ListViewItemPlaceholderBackground, 0, IM_ONE, s);
            im_rect pr = { text_left, item_r.top + lv_scaled(10 * IM_ONE, s),
                           text_right - lv_scaled(12 * IM_ONE, s), item_r.bottom - lv_scaled(10 * IM_ONE, s) };
            if (pr.right > pr.left && pr.bottom > pr.top) {
                im_fill_argb(surface, pr, item_radii, ph_col);
            }
        } else if (lv->font && item.text && item.text_len > 0u) {
            uint32_t fg = row_en
                ? im_engine_states_sample_color(&item_sm, "ContentPresenter", "Foreground", now_ms,
                                         im_brush_over(&surface->palette, IM_BRUSH_ListViewItemForeground, 0, IM_ONE, s))
                : im_brush_over(&surface->palette, IM_BRUSH_TextFillColorDisabledBrush, 0, IM_ONE, s);
            im_fixed fs = lv_scaled(14 * IM_ONE, s);
            im_fixed avail_w = text_right - text_left;
            if (avail_w > 0) {
                im_text_style tst = {
                    .font = lv->font,
                    .font_size = fs,
                    .line_height = 0,
                    .max_width = avail_w,
                    .align = rtl_item ? IM_TEXT_ALIGN_RIGHT : IM_TEXT_ALIGN_LEFT,
                    .wrap = IM_TEXT_NO_WRAP,
                    .color = fg,
                    .kerning = true,
                    .base_dir = rtl_item ? IM_BIDI_BASE_RTL : IM_BIDI_BASE_LTR
                };
                im_text_layout layout;
                if (im_text_layout_build(&layout, lv->alloc, item.text, item.text_len, &tst)) {
                    im_fixed ty = item_r.top + ((item_r.bottom - item_r.top) - layout.height) / 2;
                    (void)im_text_layout_draw(surface, lv->alloc, &layout, &tst, text_left, ty);
                    im_text_layout_destroy(&layout);
                }
            }
        }

        /* Keyboard focus visual on the focused row. */
        if (lv->focused && idx == lv->focused_index && im_engine_node_shows_focus_visual(lv->node)) {
            im_rect row_logical = {
                lv_dev_to_logical(item_r.left, s), lv_dev_to_logical(item_r.top, s),
                lv_dev_to_logical(item_r.right, s), lv_dev_to_logical(item_r.bottom, s)
            };
            (void)im_engine_input_draw_focus_visual_rect(surface, lv->node, row_logical);
        }

        lv->last_drawn_rows++;
    }

    if (clip_pushed && surface->layers) {
        im_layer_pop_clip(surface->layers);
    }
    if (created_layers) {
        im_layer_destroy(&local_layers);
    }
}

static bool lv_row_is_disabled(const im_listview *lv, uint32_t index) {
    if (!lv || !lv->get_item || index >= lv->row_count) return true;
    im_list_item item;
    im_peer_memzero(&item, sizeof(item));
    if (!lv->get_item(lv->get_item_ctx, index, &item)) return true;
    return item.disabled || item.is_placeholder;
}

static im_peer_result lv_peer_sel_get(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                      im_peer_selection_info *out_info) {
    (void)tree;
    (void)peer;
    im_listview *lv = (im_listview *)ctx;
    if (!lv || !out_info) return IM_PEER_ERR_INVALID;
    out_info->can_select_multiple = (lv->selection_mode == IM_LIST_SELECT_MULTIPLE ||
                                     lv->selection_mode == IM_LIST_SELECT_EXTENDED);
    out_info->is_selection_required = false;
    out_info->selected_count = im_listview_selected_count(lv);
    return IM_PEER_OK;
}

static im_peer_result lv_peer_sel_get_items(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                            im_peer_id *out_ids, uint32_t cap, uint32_t *out_count) {
    im_listview *lv = (im_listview *)ctx;
    if (!lv || !out_count) return IM_PEER_ERR_INVALID;
    *out_count = 0u;
    im_peer_slot *ps = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, peer, &ps);
    if (r != IM_PEER_OK) return r;
    uint32_t total = 0u;
    im_peer_id cur = ps->first_child;
    while (cur != IM_PEER_NONE) {
        im_peer_slot *cs = NULL;
        if (im_peer_resolve_slot(tree, cur, &cs) != IM_PEER_OK || !cs) break;
        if (cs->item_generation == lv->items_generation && cs->item_index < lv->row_count &&
            im_listview_is_selected(lv, cs->item_index)) {
            if (out_ids && total < cap) out_ids[total] = cur;
            total++;
        }
        cur = cs->next_sibling;
    }
    *out_count = total;
    return IM_PEER_OK;
}

static int64_t lv_mul_div_i64(int64_t a, int64_t b, int64_t c) {
    if (c <= 0 || a <= 0 || b <= 0) return 0;
    /* Overflow-safe (a * b) / c for large row counts (e.g. 1,000,000 rows * 40 DIPs). */
    int64_t q = a / c;
    int64_t r = a % c;
    /* Scale remainder down if r * b would exceed INT64_MAX. */
    if (b > 0 && r > INT64_MAX / b) {
        int64_t scale = 65536;
        return q * b + ((r / scale) * b) / (c / scale > 0 ? c / scale : 1);
    }
    return q * b + (r * b) / c;
}

static void lv_sync_row_peer_geometry(im_listview *lv, im_peer_tree *tree) {
    if (!lv || !tree || lv->peer_id == IM_PEER_NONE) return;
    im_peer_info lpi;
    im_rect lb = {0, 0, 200 * IM_ONE, 200 * IM_ONE};
    if (im_peer_get_info(tree, lv->peer_id, &lpi) == IM_PEER_OK && lpi.bounds.bottom > lpi.bounds.top) {
        lb = lpi.bounds;
    }
    int64_t vh = (int64_t)(lb.bottom - lb.top);
    im_peer_id ch = lpi.first_child;
    uint32_t guard = 0u;
    while (ch != IM_PEER_NONE && guard < IM_PEER_MAX_SLOTS) {
        im_peer_slot *cs = NULL;
        if (im_peer_resolve_slot(tree, ch, &cs) != IM_PEER_OK || !cs) break;
        im_peer_id next = cs->next_sibling;
        if (cs->item_generation == lv->items_generation && cs->item_index < lv->row_count) {
            int64_t top_off = (int64_t)cs->item_index * (int64_t)lv->row_height - lv->scroll_y;
            int64_t bot_off = top_off + (int64_t)lv->row_height;
            bool offscreen = (bot_off <= 0 || top_off >= vh);
            im_rect rb = {lb.left, lb.top + (im_fixed)top_off, lb.right, lb.top + (im_fixed)bot_off};
            (void)im_peer_set_bounds(tree, ch, rb);
            uint32_t fl = cs->state_flags;
            fl = offscreen ? (fl | IM_PEER_STATE_OFFSCREEN) : (fl & ~IM_PEER_STATE_OFFSCREEN);
            fl = im_listview_is_selected(lv, cs->item_index) ? (fl | IM_PEER_STATE_SELECTED) : (fl & ~IM_PEER_STATE_SELECTED);
            (void)im_peer_set_state_flags(tree, ch, fl);
        }
        ch = next;
        guard++;
    }
}

static im_peer_result lv_peer_scroll_get(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                         im_peer_scroll_info *out_info) {
    (void)tree;
    (void)peer;
    im_listview *lv = (im_listview *)ctx;
    if (!lv || !out_info) return IM_PEER_ERR_INVALID;
    im_peer_memzero(out_info, sizeof(*out_info));
    int64_t total_h = (int64_t)lv->row_count * (int64_t)lv->row_height;
    im_peer_info lpi;
    int64_t view_h = (im_peer_get_info(tree, peer, &lpi) == IM_PEER_OK && lpi.bounds.bottom > lpi.bounds.top)
                         ? (int64_t)(lpi.bounds.bottom - lpi.bounds.top)
                         : (int64_t)(200 * IM_ONE);
    if (view_h <= 0) view_h = (int64_t)(200 * IM_ONE);
    int64_t max_scroll = total_h > view_h ? (total_h - view_h) : 0;
    out_info->vertically_scrollable = (max_scroll > 0);
    if (max_scroll > 0) {
        int64_t pct = lv_mul_div_i64(lv->scroll_y, (int64_t)(100 * IM_ONE), max_scroll);
        if (pct < 0) pct = 0;
        if (pct > 100 * IM_ONE) pct = 100 * IM_ONE;
        out_info->vertical_percent = (im_fixed)pct;
        int64_t vs = lv_mul_div_i64(view_h, (int64_t)(100 * IM_ONE), total_h);
        if (vs > 100 * IM_ONE) vs = 100 * IM_ONE;
        out_info->vertical_view_size = (im_fixed)vs;
    } else {
        out_info->vertical_percent = 0;
        out_info->vertical_view_size = 100 * IM_ONE;
    }
    out_info->horizontal_view_size = 100 * IM_ONE;
    return IM_PEER_OK;
}

static im_peer_result lv_peer_scroll(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                     im_peer_scroll_amount h_amt, im_peer_scroll_amount v_amt) {
    (void)tree;
    (void)peer;
    (void)h_amt;
    im_listview *lv = (im_listview *)ctx;
    if (!lv) return IM_PEER_ERR_INVALID;
    int64_t step = (int64_t)lv->row_height;
    int64_t delta = 0;
    if (v_amt == IM_SCROLL_SMALL_INCREMENT) delta = step;
    else if (v_amt == IM_SCROLL_LARGE_INCREMENT) delta = step * 4;
    else if (v_amt == IM_SCROLL_SMALL_DECREMENT) delta = -step;
    else if (v_amt == IM_SCROLL_LARGE_DECREMENT) delta = -(step * 4);
    int64_t total_h = (int64_t)lv->row_count * step;
    im_peer_info lpi;
    int64_t view_h = (im_peer_get_info(tree, peer, &lpi) == IM_PEER_OK && lpi.bounds.bottom > lpi.bounds.top)
                         ? (int64_t)(lpi.bounds.bottom - lpi.bounds.top)
                         : (int64_t)(200 * IM_ONE);
    if (view_h <= 0) view_h = (int64_t)(200 * IM_ONE);
    int64_t max_scroll = total_h > view_h ? (total_h - view_h) : 0;
    int64_t next = lv->scroll_y + delta;
    if (next < 0) next = 0;
    if (next > max_scroll) next = max_scroll;
    lv->scroll_y = next;
    lv_sync_row_peer_geometry(lv, tree);
    return IM_PEER_OK;
}

static im_peer_result lv_peer_scroll_set_pct(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                             im_fixed h_pct, im_fixed v_pct) {
    (void)tree;
    (void)peer;
    (void)h_pct;
    im_listview *lv = (im_listview *)ctx;
    if (!lv) return IM_PEER_ERR_INVALID;
    if (v_pct == IM_FIXED_AUTO) return IM_PEER_OK;
    int64_t total_h = (int64_t)lv->row_count * (int64_t)lv->row_height;
    im_peer_info lpi;
    int64_t view_h = (im_peer_get_info(tree, peer, &lpi) == IM_PEER_OK && lpi.bounds.bottom > lpi.bounds.top)
                         ? (int64_t)(lpi.bounds.bottom - lpi.bounds.top)
                         : (int64_t)(200 * IM_ONE);
    if (view_h <= 0) view_h = (int64_t)(200 * IM_ONE);
    int64_t max_scroll = total_h > view_h ? (total_h - view_h) : 0;
    lv->scroll_y = lv_mul_div_i64(max_scroll, (int64_t)v_pct, (int64_t)(100 * IM_ONE));
    lv_sync_row_peer_geometry(lv, tree);
    return IM_PEER_OK;
}

static im_peer_result lv_peer_find_item(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                        im_peer_id start_after, im_peer_property prop,
                                        const char *value_utf8, size_t value_len, im_peer_id *out_item) {
    im_listview *lv = (im_listview *)ctx;
    if (!lv || !out_item) return IM_PEER_ERR_INVALID;
    *out_item = IM_PEER_NONE;
    if ((prop != IM_PEER_PROP_NONE && prop != IM_PEER_PROP_NAME) || !lv->get_item) return IM_PEER_ERR_UNSUPPORTED;
    uint32_t start_idx = 0u;
    if (start_after != IM_PEER_NONE) {
        im_peer_slot *sa = NULL;
        if (im_peer_resolve_slot(tree, start_after, &sa) != IM_PEER_OK || !sa) return IM_PEER_ERR_REMOVED;
        if (sa->parent != peer) return IM_PEER_ERR_INVALID;
        if (sa->item_generation != lv->items_generation) return IM_PEER_ERR_REMOVED;
        start_idx = sa->item_index + 1u;
    }
    for (uint32_t i = start_idx; i < lv->row_count; i++) {
        im_list_item item;
        im_peer_memzero(&item, sizeof(item));
        if (!lv->get_item(lv->get_item_ctx, i, &item)) continue;
        if (prop == IM_PEER_PROP_NONE ||
            (item.text && im_peer_bytes_eq(item.text, item.text_len, value_utf8, value_len))) {
            /* Return existing live row peer for this generation + index before allocating a new one. */
            im_peer_info lpi;
            if (im_peer_get_info(tree, peer, &lpi) == IM_PEER_OK) {
                im_peer_id ch = lpi.first_child;
                uint32_t guard = 0u;
                while (ch != IM_PEER_NONE && guard < IM_PEER_MAX_SLOTS) {
                    im_peer_slot *cs = NULL;
                    if (im_peer_resolve_slot(tree, ch, &cs) != IM_PEER_OK || !cs) break;
                    if (cs->item_generation == lv->items_generation && cs->item_index == i) {
                        *out_item = ch;
                        return IM_PEER_OK;
                    }
                    ch = cs->next_sibling;
                    guard++;
                }
            }
            return im_listview_create_row_peer(lv, tree, i, out_item);
        }
    }
    return IM_PEER_ERR_NOT_FOUND;
}

static im_peer_result lv_row_resolve(im_peer_tree *tree, im_peer_id peer, im_listview *lv, uint32_t *out_index) {
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, peer, &slot);
    if (r != IM_PEER_OK) return r;
    if (!lv || slot->item_generation != lv->items_generation || slot->item_index >= lv->row_count) {
        return IM_PEER_ERR_REMOVED;
    }
    *out_index = slot->item_index;
    return IM_PEER_OK;
}

static im_peer_result lv_row_select(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx) {
    im_listview *lv = (im_listview *)ctx;
    uint32_t idx = 0u;
    im_peer_result r = lv_row_resolve(tree, peer, lv, &idx);
    if (r != IM_PEER_OK) return r;
    if (!lv->is_enabled || lv_row_is_disabled(lv, idx)) return IM_PEER_ERR_DISABLED;
    if (lv->selection_mode == IM_LIST_SELECT_NONE) return IM_PEER_ERR_UNSUPPORTED;
    if (!im_listview_select_single(lv, idx)) return IM_PEER_ERR_NO_MEMORY;
    lv_sync_row_peer_geometry(lv, tree);
    (void)lv_fire_selection_changed(lv);
    return IM_PEER_OK;
}

static im_peer_result lv_row_add_sel(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx) {
    im_listview *lv = (im_listview *)ctx;
    uint32_t idx = 0u;
    im_peer_result r = lv_row_resolve(tree, peer, lv, &idx);
    if (r != IM_PEER_OK) return r;
    if (!lv->is_enabled || lv_row_is_disabled(lv, idx)) return IM_PEER_ERR_DISABLED;
    if (lv->selection_mode == IM_LIST_SELECT_NONE) return IM_PEER_ERR_UNSUPPORTED;
    if (lv->selection_mode == IM_LIST_SELECT_SINGLE) {
        if (im_listview_selected_count(lv) > 0u && !im_listview_is_selected(lv, idx)) {
            return IM_PEER_ERR_INVALID;
        }
        return lv_row_select(tree, peer, ctx);
    }
    if (!im_listview_is_selected(lv, idx)) {
        if (!lv_sparse_toggle(lv, idx)) return IM_PEER_ERR_NO_MEMORY;
        lv_sync_row_peer_geometry(lv, tree);
        (void)lv_fire_selection_changed(lv);
    }
    return IM_PEER_OK;
}

static im_peer_result lv_row_remove_sel(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx) {
    im_listview *lv = (im_listview *)ctx;
    uint32_t idx = 0u;
    im_peer_result r = lv_row_resolve(tree, peer, lv, &idx);
    if (r != IM_PEER_OK) return r;
    if (!lv->is_enabled || lv_row_is_disabled(lv, idx)) return IM_PEER_ERR_DISABLED;
    if (lv->selection_mode == IM_LIST_SELECT_NONE) return IM_PEER_ERR_UNSUPPORTED;
    if (im_listview_is_selected(lv, idx)) {
        if (lv->selection_mode == IM_LIST_SELECT_SINGLE) {
            im_listview_clear_selection(lv);
        } else if (!lv_sparse_toggle(lv, idx)) {
            return IM_PEER_ERR_NO_MEMORY;
        }
        lv_sync_row_peer_geometry(lv, tree);
        (void)lv_fire_selection_changed(lv);
    }
    return IM_PEER_OK;
}

static im_peer_result lv_row_is_selected(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                         bool *out_selected, im_peer_id *out_container) {
    im_listview *lv = (im_listview *)ctx;
    uint32_t idx = 0u;
    im_peer_result r = lv_row_resolve(tree, peer, lv, &idx);
    if (r != IM_PEER_OK) return r;
    if (out_selected) *out_selected = im_listview_is_selected(lv, idx);
    if (out_container) *out_container = lv->peer_id;
    return IM_PEER_OK;
}

static im_peer_result lv_row_scroll_into_view(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx) {
    im_listview *lv = (im_listview *)ctx;
    uint32_t idx = 0u;
    im_peer_result r = lv_row_resolve(tree, peer, lv, &idx);
    if (r != IM_PEER_OK) return r;
    im_peer_info lpi;
    im_fixed vh = (im_peer_get_info(tree, lv->peer_id, &lpi) == IM_PEER_OK && lpi.bounds.bottom > lpi.bounds.top)
                      ? (lpi.bounds.bottom - lpi.bounds.top)
                      : (200 * IM_ONE);
    if (vh <= 0) vh = 200 * IM_ONE;
    im_listview_scroll_into_view(lv, idx, vh);
    lv_sync_row_peer_geometry(lv, tree);
    return IM_PEER_OK;
}

static void lv_peer_on_removed(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx) {
    im_listview *lv = (im_listview *)ctx;
    if (lv && lv->peer_tree == tree && lv->peer_id == peer) {
        lv->peer_tree = NULL;
        lv->peer_id = IM_PEER_NONE;
    }
}

static const im_peer_pattern_ops g_listview_peer_ops = {
    .selection_get = lv_peer_sel_get,
    .selection_get_items = lv_peer_sel_get_items,
    .scroll = lv_peer_scroll,
    .scroll_set_percent = lv_peer_scroll_set_pct,
    .scroll_get = lv_peer_scroll_get,
    .find_item_by_property = lv_peer_find_item
};

static const im_peer_pattern_ops g_listview_row_peer_ops = {
    .selection_item_select = lv_row_select,
    .selection_item_add = lv_row_add_sel,
    .selection_item_remove = lv_row_remove_sel,
    .selection_item_is_selected = lv_row_is_selected,
    .scroll_into_view = lv_row_scroll_into_view,
    .realize = lv_row_scroll_into_view
};

im_peer_result im_listview_create_peer(im_listview *lv, im_peer_tree *tree, im_peer_id parent, im_peer_id *out_id) {
    if (!lv || !tree || !out_id) return IM_PEER_ERR_INVALID;
    *out_id = IM_PEER_NONE;
    im_peer_tree *old_tree = NULL;
    im_peer_id old_id = IM_PEER_NONE;
    if (lv->peer_tree && lv->peer_id != IM_PEER_NONE && im_peer_is_alive(lv->peer_tree, lv->peer_id)) {
        if (lv->peer_tree == tree) {
            *out_id = lv->peer_id;
            return IM_PEER_OK;
        }
        old_tree = lv->peer_tree;
        old_id = lv->peer_id;
    }
    im_peer_desc desc;
    im_peer_memzero(&desc, sizeof(desc));
    desc.role = IM_ROLE_LIST;
    desc.state_flags = IM_PEER_STATE_CONTROL_ELEMENT | IM_PEER_STATE_CONTENT_ELEMENT |
                       IM_PEER_STATE_KEYBOARD_FOCUSABLE | (lv->is_enabled ? IM_PEER_STATE_ENABLED : 0u);
    desc.ui_node = lv->node;
    desc.inventory_id = IM_LISTVIEW_INVENTORY_ID;
    desc.class_name = "ListView";
    desc.pattern_mask = IM_PAT_SELECTION | IM_PAT_SCROLL | IM_PAT_ITEM_CONTAINER;
    desc.pattern_ops = &g_listview_peer_ops;
    desc.pattern_ctx = lv;
    desc.on_removed = lv_peer_on_removed;
    im_peer_id id = IM_PEER_NONE;
    im_peer_result r = im_peer_create(tree, parent, &desc, &id);
    if (r != IM_PEER_OK) return r;
    lv->peer_tree = tree;
    lv->peer_id = id;
    if (old_tree && old_id != IM_PEER_NONE) {
        (void)im_peer_remove(old_tree, old_id);
        if (!im_peer_is_alive(tree, id)) {
            if (lv->peer_tree == tree && lv->peer_id == id) {
                lv->peer_tree = NULL;
                lv->peer_id = IM_PEER_NONE;
            }
            return IM_PEER_ERR_REMOVED;
        }
    }
    *out_id = id;
    return IM_PEER_OK;
}

im_peer_result im_listview_create_row_peer(im_listview *lv, im_peer_tree *tree, uint32_t row_index, im_peer_id *out_id) {
    if (!lv || !tree || !out_id) return IM_PEER_ERR_INVALID;
    *out_id = IM_PEER_NONE;
    if (row_index >= lv->row_count) return IM_PEER_ERR_OUT_OF_RANGE;
    if (lv->peer_tree != tree || lv->peer_id == IM_PEER_NONE || !im_peer_is_alive(tree, lv->peer_id)) {
        return IM_PEER_ERR_INVALID;
    }
    uint32_t gen = lv->items_generation;
    im_list_item item;
    im_peer_memzero(&item, sizeof(item));
    bool avail = lv->get_item && lv->get_item(lv->get_item_ctx, row_index, &item);
    /* Revalidate generation and row_count after external get_item callback. */
    if (lv->items_generation != gen || row_index >= lv->row_count || !im_peer_is_alive(tree, lv->peer_id)) {
        return IM_PEER_ERR_REMOVED;
    }
    bool enabled = lv->is_enabled && avail && !item.disabled && !item.is_placeholder;

    im_peer_info lpi;
    im_rect lb = {0, 0, 200 * IM_ONE, 200 * IM_ONE};
    if (im_peer_get_info(tree, lv->peer_id, &lpi) == IM_PEER_OK && lpi.bounds.bottom > lpi.bounds.top) {
        lb = lpi.bounds;
    }
    int64_t vh = (int64_t)(lb.bottom - lb.top);
    int64_t top_off = (int64_t)row_index * (int64_t)lv->row_height - lv->scroll_y;
    int64_t bot_off = top_off + (int64_t)lv->row_height;
    bool offscreen = (bot_off <= 0 || top_off >= vh);

    im_peer_desc desc;
    im_peer_memzero(&desc, sizeof(desc));
    desc.role = IM_ROLE_LISTITEM;
    desc.state_flags = IM_PEER_STATE_CONTROL_ELEMENT | IM_PEER_STATE_CONTENT_ELEMENT |
                       (enabled ? IM_PEER_STATE_ENABLED : 0u) |
                       (im_listview_is_selected(lv, row_index) ? IM_PEER_STATE_SELECTED : 0u) |
                       (offscreen ? IM_PEER_STATE_OFFSCREEN : 0u);
    desc.bounds = (im_rect){lb.left, lb.top + (im_fixed)top_off, lb.right, lb.top + (im_fixed)bot_off};
    desc.class_name = "ListViewItem";
    if (avail && item.text && item.text_len > 0u) {
        desc.content_text = item.text;
        desc.content_text_len = item.text_len;
    }
    desc.position_in_set = (int32_t)(row_index + 1u);
    desc.size_of_set = (int32_t)lv->row_count;
    desc.level = 1;
    desc.pattern_mask = IM_PAT_SELECTION_ITEM | IM_PAT_SCROLL_ITEM | IM_PAT_VIRTUALIZED_ITEM;
    desc.pattern_ops = &g_listview_row_peer_ops;
    desc.pattern_ctx = lv;
    im_peer_id id = IM_PEER_NONE;
    im_peer_result r = im_peer_create(tree, lv->peer_id, &desc, &id);
    if (r != IM_PEER_OK) return r;
    im_peer_slot *slot = NULL;
    if (im_peer_resolve_slot(tree, id, &slot) == IM_PEER_OK && slot) {
        slot->item_generation = gen;
        slot->item_index = row_index;
    }
    *out_id = id;
    return IM_PEER_OK;
}
