/* Impossible UI: WinUI-compatible focus manager (Tab, XYFocus arrows, AccessKey). Portable. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "tree.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Directional focus movement axis matching WinUI FocusNavigationDirection. */
typedef enum im_focus_dir {
    IM_FOCUS_DIR_NONE = 0,
    IM_FOCUS_DIR_NEXT,
    IM_FOCUS_DIR_PREVIOUS,
    IM_FOCUS_DIR_UP,
    IM_FOCUS_DIR_DOWN,
    IM_FOCUS_DIR_LEFT,
    IM_FOCUS_DIR_RIGHT
} im_focus_dir;

/* Focus manager attached to one im_tree via automatic tree observer hooks. */
struct im_focus_manager {
    im_tree *tree;
    im_node *focused;
    im_focus_state state;
    /* Retained XYFocus history rect for successive perpendicular/ambiguous moves (XYFocus.cpp). */
    bool has_xy_history;
    im_rect xy_history_rect;
    im_focus_dir xy_last_dir;
    /* Access-key Alt mode buffer (up to 6 UTF-8 codepoints, matching AccessKey.cpp). */
    bool access_key_mode;
    bool turkic_casefold;
    char access_key_buf[28];
    uint32_t access_key_len;
    /* Optional change callback fired after focus moves (old_node -> new_node). */
    void (*on_focus_changed)(im_node *old_node, im_node *new_node, im_focus_state new_state, IM_CONTEXT void *ctx);
    IM_CONTEXT void *on_focus_ctx;
};

/* Initialize a focus manager and register its automatic detach/destroy/disable observer on tree. */
bool im_focus_init(im_focus_manager *fm, im_tree *tree);

/* Unregister observer hooks and clear focus state cleanly. */
void im_focus_destroy(im_focus_manager *fm);

/* Return true if node can currently receive focus (attached, visible, enabled, and is_tab_stop). */
bool im_focus_is_focusable(const im_node *node);

/* Return the currently focused node (or NULL). */
im_node *im_focus_current(const im_focus_manager *fm);

/* Move focus directly to target with the given acquisition state (Pointer, Programmatic, Keyboard).
   Passing NULL clears focus. Marks old and new focus visual bounds paint-dirty. */
bool im_focus_set(im_focus_manager *fm, im_node *target, im_focus_state state);

/* Move focus by Tab (forward=true) or Shift+Tab (forward=false) following WinUI TabIndex and
   Local/Cycle/Once container rules. Returns the newly focused node, or NULL if none exists. */
im_node *im_focus_move_tab(im_focus_manager *fm, bool forward);

/* Move focus directionally (Up/Down/Left/Right) following WinUI XYFocusKeyboardNavigation
   enablement, projection+history, and distance scoring rules. Respects RTL horizontal mirroring.
   Returns the newly focused node, or NULL if XYFocus is disabled or no candidate exists. */
im_node *im_focus_move_direction(im_focus_manager *fm, im_focus_dir dir);

/* Enter or exit Alt access-key mode (clears any buffered prefix). */
void im_focus_set_access_key_mode(im_focus_manager *fm, bool active);

/* Enable or disable Turkic I/ı and İ/i case folding for access keys (Turkish/Azerbaijani locales). */
void im_focus_set_turkic_casing(im_focus_manager *fm, bool turkic);

/* Process one ASCII/UTF-8 character while in Alt access-key mode (case-insensitive).
   Returns the activated node on exact match (focusing it with IM_FOCUS_KEYBOARD and exiting mode),
   or NULL when buffering a prefix or when no match exists (exiting mode on mismatch). */
im_node *im_focus_feed_access_key(im_focus_manager *fm, uint32_t codepoint);

/* Same as im_focus_feed_access_key, using explicit turkic casing without mutating fm->turkic_casefold. */
im_node *im_focus_feed_access_key_with_casing(im_focus_manager *fm, uint32_t codepoint, bool turkic);

/* Direct one-shot access-key lookup and activation (for Alt+<key> shortcuts).
   Returns the activated node (focused with IM_FOCUS_KEYBOARD), or NULL if none matches. */
im_node *im_focus_activate_access_key(im_focus_manager *fm, const char *key);

/* Direct one-shot access-key lookup and activation for one translated Unicode scalar (e.g. WM_SYSCHAR).
   Returns the activated node (focused with IM_FOCUS_KEYBOARD), or NULL if none matches. */
im_node *im_focus_activate_access_key_cp(im_focus_manager *fm, uint32_t codepoint);

/* Same as im_focus_activate_access_key_cp, using explicit turkic casing without mutating fm->turkic_casefold. */
im_node *im_focus_activate_access_key_cp_with_casing(im_focus_manager *fm, uint32_t codepoint, bool turkic);

#ifdef __cplusplus
}
#endif
