/* TitleBar, based on controls/dev/TitleBar/TitleBar.idl and TitleBar.xaml (MIT). */
#pragma once
#include "controls/button.h"
#include "icon.h"
#include "picture.h"
#include "text.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Inventory identity, template key and complete pinned state list. */
#define IM_TITLE_BAR_INVENTORY_ID "controls:TitleBar"
#define IM_TITLE_BAR_TEMPLATE_KEY "DefaultTitleBarStyle"
#define IM_TITLE_BAR_STATES "BackButtonCollapsed,BackButtonVisible,BackButtonDeactivated,PaneToggleButtonCollapsed,PaneToggleButtonVisible,PaneToggleButtonDeactivated,LeftHeaderCollapsed,LeftHeaderVisible,LeftHeaderDeactivated,IconCollapsed,IconVisible,IconDeactivated,TitleTextCollapsed,TitleTextVisible,TitleTextDeactivated,SubtitleTextCollapsed,SubtitleTextVisible,SubtitleTextDeactivated,ContentCollapsed,ContentVisible,ContentDeactivated,RightHeaderCollapsed,RightHeaderVisible,RightHeaderDeactivated,CompactHeight,ExpandedHeight,Expanded,Compact,DefaultSpacing,NegativeInsetSpacing"
#ifndef IM_TOUCH_MIN_DIP
#define IM_TOUCH_MIN_DIP 40
#endif
#define IM_THEME_HIGH_CONTRAST 2

/* The first eight entries index layout rectangles. The remaining hit results route to the window or client. */
typedef enum im_title_part {
    IM_TITLE_BACK, IM_TITLE_PANE, IM_TITLE_LEFT, IM_TITLE_ICON, IM_TITLE_TEXT,
    IM_TITLE_SUBTITLE, IM_TITLE_CONTENT, IM_TITLE_RIGHT, IM_TITLE_PART_COUNT,
    IM_TITLE_DRAG, IM_TITLE_CLIENT, IM_TITLE_NATIVE, IM_TITLE_OUTSIDE
} im_title_part;

/* Inherit input policy, force window dragging, or reserve an interactive child. */
typedef enum im_title_drag {
    IM_TITLE_INHERIT, IM_TITLE_DRAGGABLE, IM_TITLE_INTERACTIVE
} im_title_drag;

/* Preorder content tree. Each parent is an earlier index or -1. Bounds are
   physical, relative to the content slot, in 16.16 DIPs. */
typedef struct im_title_region {
    im_rect bounds;
    int parent;
    im_title_drag drag;
    bool control, disabled, hidden, ignore_input;
} im_title_region;

/* Preferred size of a hosted element. Absent slots reserve no space. */
typedef struct im_title_slot {
    bool present;
    im_fixed width, height;
} im_title_slot;

/* Caller owns all strings, fonts and content through the next update or destroy.
   All geometry is in logical 16.16 DIPs, with physical left and right insets. */
typedef struct im_title_bar_options {
    im_fixed width, left_inset, right_inset;
    im_title_slot left, content, right;
    /* Optional slot renderer. Bounds are device pixels, clipped by the bar. */
    bool (*draw_slot)(im_title_part part, im_surface *surface, im_rect bounds, IM_CONTEXT void *ctx);
    IM_CONTEXT void *slot_ctx;
    const char *title, *subtitle, *name;
    im_icon_id icon;
    bool back, back_disabled, pane, inactive, flow_rtl, reduced_motion;
    bool fullscreen, tablet, accent_title_bars;
    /* Borrow the current region array for live hits. Otherwise snapshot it
       with alloc at update and explicit recompute time. */
    bool auto_refresh;
    int density;
    unsigned text_scale;
    im_palette palette;
    im_text_style caption;
    im_allocator alloc;
    const im_title_region *regions;
    size_t region_count;
    /* Borrow a premultiplied application image instead of a symbol. Leave icon at IM_ICON_NONE. */
    const im_picture *icon_picture;
} im_title_bar_options;

/* Arranged rectangles and caption height in logical DIPs. Empty rectangles are collapsed. */
typedef struct im_title_layout {
    im_rect parts[IM_TITLE_PART_COUNT];
    im_fixed height, compact_threshold;
    bool compact;
} im_title_layout;

/* Per-window state. Keep it at a stable address and set request to receive button actions. */
typedef struct im_title_bar {
    im_title_bar_options options;
    im_title_layout layout;
    im_title_region *snapshot;
    im_engine_state states;
    im_button buttons[2];
    im_title_part focus;
    bool keyboard_focus;
    im_peer_tree *tree;
    im_peer_id peer, visuals[3];
    void (*request)(im_title_part part, IM_CONTEXT void *ctx);
    IM_CONTEXT void *ctx;
} im_title_bar;

/* Return the compiled template key. */
const char *im_template_title_bar(void);

/* Initialize at a stable address before setting options or dispatching input. */
void im_title_bar_init(im_title_bar *bar);

/* Release peers and captures before releasing the control or its borrowed data. */
void im_title_bar_destroy(im_title_bar *bar);

/* Preview the proposed layout without publishing peers or changing input routing. */
bool im_title_bar_measure(const im_title_bar_options *options, im_title_layout *out);

/* Measure and arrange all parts. Invalid input leaves the prior layout intact. */
bool im_title_bar_update(im_title_bar *bar, const im_title_bar_options *options, uint32_t now);

/* Recompute nested hit regions after content layout. */
bool im_title_bar_recompute(im_title_bar *bar, const im_title_region *regions, size_t count);

/* Return the visible button's tooltip for the host ToolTipService. */
const char *im_title_bar_tooltip(const im_title_bar *bar, im_title_part part);

/* Classify a logical point for native, caption, icon or client routing. */
im_title_part im_title_bar_hit(const im_title_bar *bar, im_fixed x, im_fixed y, im_pointer_device device);

/* Move keyboard or automation focus to a visible enabled caption button. */
bool im_title_bar_focus(im_title_bar *bar, im_title_part part, uint32_t now);

/* Invoke the focused Back or Pane button through the same path as Enter. */
bool im_title_bar_activate(im_title_bar *ctl);

/* Consume a portable input event. Unhandled system keys go to the native frame. */
bool im_title_bar_input(im_title_bar *bar, const im_input_event *event, im_fixed scale);

/* Paint the built-in parts in device pixels. Supply draw_slot for automatic clipping and inactive opacity. */
bool im_title_bar_draw(const im_title_bar *bar, im_surface *surface);

/* Publish the named TitleBar peer and its visible button, image and text peers. */
im_peer_result im_title_bar_create_peer(im_title_bar *bar, im_peer_tree *tree, im_peer_id parent, im_peer_id *out_id);
#ifdef __cplusplus
}
#endif
