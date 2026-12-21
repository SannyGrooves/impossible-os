/* Impossible UI: compiled WinUI virtualized ListView control with 64-bit scroll and four selection modes. Portable.
   Behaviour ported from pinned microsoft-ui-xaml (MIT):
   - controls/dev/CommonStyles/ListViewItem_themeresources.xaml
   - dxaml/xcp/core/inc/ListViewBaseItem.h
   - dxaml/xcp/core/inc/ListViewItemChrome.h
   Note: ReorderHintStates (5) and DragStates (11) are deferred to D05 T01 §50. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "engine.h"
#include "font.h"
#include "peer.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Source-qualified inventory identifier for ListView (inventory.json). */
#define IM_LISTVIEW_INVENTORY_ID "controls:ListView"

/* Default row height matching ListViewItemMinHeight (40 DIPs). */
#define IM_LISTVIEW_DEFAULT_ROW_HEIGHT_DIP 40

/* Sentinel index representing no row. */
#define IM_LISTVIEW_NO_INDEX UINT32_MAX

/* WinUI ListViewSelectionMode. */
typedef enum im_list_selection_mode {
    IM_LIST_SELECT_NONE = 0,
    IM_LIST_SELECT_SINGLE,
    IM_LIST_SELECT_MULTIPLE,
    IM_LIST_SELECT_EXTENDED
} im_list_selection_mode;

/* Data supplied by the caller's virtual row provider for one visible row. */
typedef struct im_list_item {
    const char *text;
    size_t text_len;
    bool disabled;
    bool is_placeholder; /* true renders DataPlaceholder visual state */
} im_list_item;

/* Virtual row callback; return false if row data is unavailable (renders DataPlaceholder). */
typedef bool (*im_list_get_item_fn)(IM_CONTEXT void *ctx, uint32_t index, im_list_item *out_item);

/* Stateful virtualized ListView driven by compiled IM_TEMPLATE_LIST_VIEW_ITEM_EXPANDED. */
typedef struct im_listview {
    im_allocator alloc;
    im_palette palette;
    im_node *node;
    const im_font *font;
    im_fixed row_height; /* 16.16 logical DIPs (> 0) */
    bool is_enabled;

    uint32_t row_count;
    im_list_get_item_fn get_item;
    IM_CONTEXT void *get_item_ctx;

    im_list_selection_mode selection_mode;
    /* O(1) range + sparse sorted toggle overrides for arbitrary 100,000+ row selections. */
    bool has_range;
    uint32_t range_start;
    uint32_t range_end; /* inclusive */
    uint32_t *sparse;
    uint32_t sparse_count;
    uint32_t sparse_cap;

    uint32_t focused_index;
    uint32_t anchor_index;
    uint32_t hovered_index;
    uint32_t pressed_index;
    bool focused;
    bool pointer_pressed;
    bool touch_dragging;
    uint32_t active_pointer_id;
    im_fixed touch_start_y;
    int64_t touch_start_scroll_y;

    /* 48.16 logical vertical scroll offset so 100,000+ rows never overflow signed 16.16. */
    int64_t scroll_y;
    int64_t wheel_rem_y;
    uint32_t scroll_lines; /* 0 = off, IM_APPEARANCE_SCROLL_PAGE = page, default 3 */

    /* Per-frame virtualization telemetry for falsifiable tests. */
    uint32_t last_first_visible;
    uint32_t last_visible_count;
    uint32_t last_drawn_rows;
    uint32_t last_provider_calls;

    void (*on_selection_changed)(struct im_listview *lv, IM_CONTEXT void *ctx);
    IM_CONTEXT void *on_selection_changed_ctx;
    void (*on_item_activated)(struct im_listview *lv, uint32_t index, IM_CONTEXT void *ctx);
    IM_CONTEXT void *on_item_activated_ctx;
    bool *in_callback_destroyed;
    im_peer_tree *peer_tree;
    im_peer_id peer_id;
    uint64_t items_generation;
} im_listview;

/* Initialize a virtualized ListView control with caller allocator and palette. */
bool im_listview_init(im_listview *lv, im_allocator alloc, const im_palette *palette);

/* Free sparse selection storage and cancel active capture/callbacks safely. */
void im_listview_destroy(im_listview *lv);

/* Attach an im_node and window palette for focus visual and subtree theme resolution. */
void im_listview_attach_node(im_listview *lv, im_node *node, const im_palette *window_palette);

/* Set the font used to render visible row labels. */
void im_listview_set_font(im_listview *lv, const im_font *font);

/* Set the virtual row provider and total row count (clamps scroll, focus, and selection). */
void im_listview_set_items(im_listview *lv, uint32_t row_count, im_list_get_item_fn fn, IM_CONTEXT void *ctx);

/* Update row count (clamping scroll_y, focus, anchor, and pruning out-of-range selections). */
void im_listview_set_row_count(im_listview *lv, uint32_t row_count, im_fixed viewport_height_dip);

/* Set the uniform row height in logical 16.16 DIPs (default 40*IM_ONE). */
void im_listview_set_row_height(im_listview *lv, im_fixed row_height_dip);

/* Set the WinUI ListViewSelectionMode (None, Single, Multiple, Extended). */
void im_listview_set_selection_mode(im_listview *lv, im_list_selection_mode mode);

/* Enable or disable the ListView, cancelling active pointer press/drag when disabled. */
void im_listview_set_enabled(im_listview *lv, bool enabled);

/* Update keyboard focus state on the ListView. */
void im_listview_set_focus(im_listview *lv, bool focused);

/* Refresh palette and wheel scroll-lines preference after an appearance change. */
void im_listview_refresh_appearance(im_listview *lv, const im_appearance *app);

/* Clear or set pointer hover state when the pointer moves to another control. */
bool im_listview_set_hover(im_listview *lv, bool hovered);

/* Return true if row index is currently selected (O(log sparse_count)). */
bool im_listview_is_selected(const im_listview *lv, uint32_t index);

/* Return total number of currently selected rows in O(sparse_count). */
uint32_t im_listview_selected_count(const im_listview *lv);

/* Clear all selections. */
void im_listview_clear_selection(im_listview *lv);

/* Programmatically select a single row (respects mode and bounds); returns false on OOM or invalid. */
bool im_listview_select_single(im_listview *lv, uint32_t index);

/* Compute the visible row window [out_first, out_first + out_count) for viewport_height_dip in O(1). */
void im_listview_visible_range(const im_listview *lv, im_fixed viewport_height_dip,
                               uint32_t *out_first, uint32_t *out_count);

/* Scroll scroll_y so row index is fully visible inside viewport_height_dip. */
void im_listview_scroll_into_view(im_listview *lv, uint32_t index, im_fixed viewport_height_dip);

/* Process one portable input event (pointer, wheel, touch drag, keyboard); returns true if consumed. */
bool im_listview_handle_event(im_listview *lv, const im_input_event *ev, im_rect bounds, im_fixed scale,
                              im_focus_manager *focus, uint32_t now_ms, bool *out_repaint);

/* Draw ONLY the visible rows of the virtualized ListView using compiled ListViewItemExpanded states. */
void im_listview_draw(im_listview *lv, im_surface *surface, im_rect bounds, uint32_t now_ms);

/* Create an on-demand automation peer for lv bound to IM_ROLE_LIST, IM_LISTVIEW_INVENTORY_ID, Selection, Scroll, and ItemContainer. */
im_peer_result im_listview_create_peer(im_listview *lv, im_peer_tree *tree, im_peer_id parent, im_peer_id *out_id);

/* Create an on-demand generation-tagged row peer for row_index bound to SelectionItem, ScrollItem, and VirtualizedItem. */
im_peer_result im_listview_create_row_peer(im_listview *lv, im_peer_tree *tree, uint32_t row_index, im_peer_id *out_id);

#ifdef __cplusplus
}
#endif
