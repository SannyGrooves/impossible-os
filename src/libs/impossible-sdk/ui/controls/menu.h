/* MenuFlyout and MenuFlyoutPresenter, pinned CommonStyles/MenuFlyout_themeresources.xaml (MIT). */
#pragma once
#include "engine.h"
#include "icon.h"
#include "text.h"
#include "peer.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef IM_TOUCH_MIN_DIP
/* Minimum touch target for each menu action, in logical pixels. */
#define IM_TOUCH_MIN_DIP 40
#endif
#define IM_THEME_HIGH_CONTRAST 2
#define IM_MENU_STATES "Normal,PointerOver,Pressed,Disabled,NoPlaceholder,CheckPlaceholder,IconPlaceholder,CheckAndIconPlaceholder,DefaultPadding,NarrowPadding,KeyboardAcceleratorTextCollapsed,KeyboardAcceleratorTextVisible,Unchecked,Checked,UncheckedWithIcon,CheckedWithIcon,SubMenuOpened,PrimaryPointerOver,PrimaryPressed,SecondaryPointerOver,SecondaryPressed"
#define IM_MENU_INVENTORY_ID "controls:MenuFlyout"
#define IM_MENU_TEMPLATE_KEY "DefaultMenuFlyoutPresenterStyle"

/* Name of the pinned presenter template. */
const char *im_template_menu(void);

/* A split item's primary action and submenu have separate hit regions. */
typedef enum im_menu_kind {
    IM_MENU_COMMAND, IM_MENU_TOGGLE, IM_MENU_RADIO, IM_MENU_SUBMENU, IM_MENU_SPLIT, IM_MENU_SEPARATOR
} im_menu_kind;

/* Bound validation work across all paths. A reused submenu counts once per occurrence. */
#define IM_MENU_MAX_TREE_ITEMS 65535u

/* Items, UTF-8 strings and child arrays belong to the application. */
typedef struct im_menu_item {
    im_menu_kind kind;
    const char *label, *hint;
    im_icon_id icon;
    uint32_t group, access_key;
    bool checked, disabled;
    const struct im_menu_item *children;
    size_t count;
    const char *access_sequence; /* UTF-8 key sequence registered by the command bridge. */
} im_menu_item;

/* Automatic padding follows the input device. Explicit densities apply to mouse and touch. */
typedef enum im_menu_density { IM_MENU_AUTO, IM_MENU_STANDARD, IM_MENU_COMPACT } im_menu_density;

/* Available work area in 16.16 DIPs. Text scale is a percentage independent of DPI. */
typedef struct im_menu_options {
    im_allocator alloc;
    const im_font *font;
    im_palette palette;
    im_fixed max_width, max_height;
    unsigned text_scale;
    im_menu_density density;
    bool rtl, touch, reduced_motion;
    /* Use WinUI's fixed submenu arrows and leave Home, End and bare letters to the host. */
    bool winui_navigation;
    /* Pointer focus on a split item stays on the container until a button takes focus. */
    bool pointer_open;
    /* Retain WinUI's inner touch minimum even when the viewport clips split buttons. */
    bool keep_touch_minimum;
} im_menu_options;

/* Rectangles are in unscrolled presenter coordinates. Absent parts are empty. */
typedef struct im_menu_row {
    im_rect bounds, primary, secondary, check, icon, label, hint, chevron;
    im_peer_id peer;
} im_menu_row;

/* Height is constrained to the work area. Extent includes the offscreen rows. */
typedef struct im_menu_layout {
    im_fixed width, height, extent;
    bool checks, icons;
    im_rect viewport;
} im_menu_layout;

/* Measure a menu tree's current level into count caller-owned rows. */
bool im_menu_measure(const im_menu_options *options, const im_menu_item *items, size_t count,
                     im_menu_layout *layout, im_menu_row *rows);

/* Recognize an unmodified Menu key or Shift-F10 on the first key down. */
bool im_menu_context_key(const im_input_event *event);

/* Request from a presenter. The owner opens and closes the actual popup stack. */
typedef enum im_menu_action {
    IM_MENU_EXECUTE, IM_MENU_EXPAND, IM_MENU_COLLAPSE, IM_MENU_DISMISS, IM_MENU_FOCUS
} im_menu_action;

/* One presenter per level, at a stable address until callbacks return. Initialize to zero.
   The caller owns the item array and count row records while open. */
typedef struct im_menu im_menu;
typedef bool (*im_menu_handler)(im_menu *menu, im_menu_action action, size_t index, IM_CONTEXT void *ctx);
struct im_menu {
    im_menu_options options;
    const im_menu_item *items;
    size_t count, focus, hover, pressed, expanded, pending;
    im_menu_row *rows;
    im_menu_layout layout;
    im_peer_tree *tree;
    im_peer_id peer;
    im_menu_handler handler;
    IM_CONTEXT void *ctx;
    im_fixed offset, pointer_y, pointer_x, peer_left, peer_top;
    uint32_t pointer, due, delay_ms;
    uint64_t generation;
    int edge, pressed_key;
    bool open, captured, secondary, panning, keyboard;
};

/* Initialize a new presenter before its first use. */
void im_menu_init(im_menu *ctl);

/* Show a measured level and choose the first enabled item. A failed open preserves the current view. */
bool im_menu_show(im_menu *menu, const im_menu_options *options, const im_menu_item *items,
                  size_t count, im_menu_row *rows, im_menu_handler handler, IM_CONTEXT void *ctx);

/* Invalidate outstanding timers and release the presenter's input state. */
void im_menu_close(im_menu *menu);

/* Paint a measured level at the given logical DIP origin. */
bool im_menu_draw(const im_menu *menu, im_surface *surface, im_fixed x, im_fixed y, uint32_t now_ms);

/* Dispatch one event in local device coordinates, with independent device scale. */
bool im_menu_input(im_menu *menu, const im_input_event *event, im_fixed scale);

/* Run pending hover or edge scrolling for the generation that scheduled it. */
bool im_menu_tick(im_menu *menu, uint64_t generation, uint32_t now_ms);

/* Move off a disabled command after refreshing a live menu, keeping focus inside the popup. */
bool im_menu_restore_selection(im_menu *menu);

/* Activate or expand the selected entry through the same path as pointer and keyboard input. */
bool im_menu_activate(im_menu *menu, size_t index, bool secondary);

/* Publish one Menu and its ordered MenuItem peers. All actions use the presenter. */
im_peer_result im_menu_create_peer(im_menu *menu, im_peer_tree *tree, im_peer_id parent, im_peer_id *out);

/* Update screen coordinates, enabled state and accessible labels after layout or scrolling. */
im_peer_result im_menu_sync_peers(im_menu *menu, im_fixed left, im_fixed top);

#ifdef __cplusplus
}
#endif
