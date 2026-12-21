/* Impossible UI: compiled WinUI TextBox control with caret, selection, clipboard, undo/redo, and DeleteButton. Portable.
   Behaviour ported from pinned microsoft-ui-xaml (MIT):
   - controls/dev/CommonStyles/TextBox_themeresources.xaml
   - dxaml/xcp/core/text/TextBox/TextBoxHelpers.cpp
   - dxaml/xcp/core/text/TextBox/TextSelection.cpp
   - dxaml/xcp/core/text/TextBox/PlainTextPosition.cpp */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "breaks.h"
#include "caret.h"
#include "engine.h"
#include "font.h"
#include "paragraph.h"
#include "peer.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Source-qualified inventory identifier for TextBox (inventory.json). */
#define IM_TEXTBOX_INVENTORY_ID "controls:TextBox"

/* Maximum number of bounded undo/redo snapshots retained per TextBox instance. */
#define IM_TEXTBOX_MAX_UNDO 64u

/* Portable virtual keys used by TextBox editing and navigation. */
#define IM_VK_BACK   0x08
#define IM_VK_PRIOR  0x21 /* PageUp */
#define IM_VK_NEXT   0x22 /* PageDown */
#define IM_VK_END    0x23
#define IM_VK_HOME   0x24
#define IM_VK_INSERT 0x2D
#define IM_VK_DELETE 0x2E

/* Edit category used for typing coalescing in the undo stack. */
typedef enum im_textbox_edit_kind {
    IM_TB_EDIT_NONE = 0,
    IM_TB_EDIT_TYPE,
    IM_TB_EDIT_DELETE,
    IM_TB_EDIT_PASTE,
    IM_TB_EDIT_CUT,
    IM_TB_EDIT_CLEAR,
    IM_TB_EDIT_PROGRAMMATIC
} im_textbox_edit_kind;

/* One allocator-owned undo/redo snapshot preserving exact text and selection. */
typedef struct im_textbox_snapshot {
    char *text;
    size_t len;
    uint32_t anchor;
    uint32_t active;
    im_caret_affinity anchor_affinity;
    im_caret_affinity active_affinity;
    im_textbox_edit_kind kind;
} im_textbox_snapshot;

/* Stateful TextBox driven by compiled IM_TEMPLATE_TEXT_BOX and its resolved DeleteButtonStyle. */
typedef struct im_textbox {
    im_allocator alloc;
    const im_host *host;
    im_engine_state sm;
    im_engine_state delete_btn_sm;
    bool has_delete_btn_template;
    uint32_t delete_btn_template_idx;
    im_node *node;

    const im_font *font;
    im_fixed font_size;
    im_paragraph para;
    bool para_valid;
    im_fixed last_layout_width;
    im_fixed last_layout_scale;
    im_bidi_base_dir last_layout_base_dir;

    char *text;
    size_t text_len;
    size_t text_cap;
    uint32_t max_length; /* UTF-16 code units; 0 = unlimited */
    bool is_read_only;
    bool accepts_return;
    bool is_enabled;

    const char *placeholder;
    size_t placeholder_len;
    const char *header;
    size_t header_len;

    im_caret_nav nav;
    im_caret_blink blink;
    int64_t scroll_x; /* 48.16 logical horizontal scroll */
    int64_t scroll_y; /* 48.16 logical vertical scroll */

    im_textbox_snapshot undo_stack[IM_TEXTBOX_MAX_UNDO];
    uint32_t undo_count;
    uint32_t undo_cursor; /* index of current state in undo_stack when redoing, or == undo_count */
    im_textbox_edit_kind last_edit_kind;
    bool coalescing_active;

    bool focused;
    bool pointer_over;
    bool pointer_selecting;
    uint32_t active_pointer_id;
    bool delete_btn_visible;
    bool delete_btn_over;
    bool delete_btn_pressed;
    uint32_t last_click_ms;
    uint32_t click_streak;

    void (*on_text_changed)(struct im_textbox *tb, IM_CONTEXT void *ctx);
    IM_CONTEXT void *on_text_changed_ctx;
    bool *in_callback_destroyed;
    im_peer_tree *peer_tree;
    im_peer_id peer_id;
    bool suppress_peer_value_ev;
} im_textbox;

/* Convert a UTF-8 byte offset within utf8[0..len] into a WinUI UTF-16 code-unit index. */
uint32_t im_textbox_utf8_to_utf16(const char *utf8, size_t len, uint32_t byte_off);

/* Convert a WinUI UTF-16 code-unit index into a UTF-8 byte offset (never splitting a surrogate pair). */
uint32_t im_textbox_utf16_to_utf8(const char *utf8, size_t len, uint32_t utf16_idx);

/* Initialize a TextBox control with caller-supplied allocator, optional host, and palette. */
bool im_textbox_init(im_textbox *tb, im_allocator alloc, const im_host *host, const im_palette *palette);

/* Free all allocator-owned text, paragraph, and undo buffers and cancel active interaction safely. */
void im_textbox_destroy(im_textbox *tb);

/* Attach an im_node and window palette so states resolve subtree resources and keyboard focus. */
void im_textbox_attach_node(im_textbox *tb, im_node *node, const im_palette *window_palette);

/* Set the TextBox font and logical font size (0 uses ControlContentThemeFontSize = 14 DIP). */
void im_textbox_set_font(im_textbox *tb, const im_font *font, im_fixed font_size_dip);

/* Set optional PlaceholderText and Header labels (caller retains string ownership). */
void im_textbox_set_labels(im_textbox *tb, const char *placeholder, size_t placeholder_len,
                           const char *header, size_t header_len);

/* Set TextBox text programmatically (clears undo/redo history, clamps caret to end); atomic on OOM. */
bool im_textbox_set_text(im_textbox *tb, const char *utf8, size_t len, uint32_t now_ms);

/* Return current NUL-terminated UTF-8 text pointer (always non-NULL after init) and length. */
const char *im_textbox_text(const im_textbox *tb, size_t *out_len);

/* Query selection start and length in WinUI UTF-16 code units (order-normalized start <= end). */
void im_textbox_selection_utf16(const im_textbox *tb, uint32_t *out_start, uint32_t *out_length);

/* Set selection in UTF-8 byte offsets (snapped to UTF-8 scalar/cluster boundaries). */
void im_textbox_set_selection_utf8(im_textbox *tb, uint32_t anchor, uint32_t active);

/* Enable or disable the TextBox, cancelling active selection drag and hiding DeleteButton when disabled. */
void im_textbox_set_enabled(im_textbox *tb, bool enabled, uint32_t now_ms);

/* Set read-only mode (allows navigation and Ctrl+C copy while refusing edits, cut, paste, and DeleteButton). */
void im_textbox_set_read_only(im_textbox *tb, bool read_only, uint32_t now_ms);

/* Set multiline AcceptsReturn mode (true allows Enter and normalizes CRLF to LF; false truncates paste at newline). */
void im_textbox_set_accepts_return(im_textbox *tb, bool accepts_return, uint32_t now_ms);

/* Set maximum text length in UTF-16 code units (0 = unlimited). */
void im_textbox_set_max_length(im_textbox *tb, uint32_t max_utf16_units);

/* Update keyboard focus state (refreshes caret blink, DeleteButton visibility, and Focused visual state). */
void im_textbox_set_focus(im_textbox *tb, bool focused, uint32_t now_ms);

/* Refresh palette after a window theme or accent change. */
bool im_textbox_refresh_theme(im_textbox *tb, const im_palette *window_palette, uint32_t now_ms);

/* Clear or set pointer hover state when the pointer moves to another control. */
bool im_textbox_set_hover(im_textbox *tb, bool hovered, uint32_t now_ms);

/* Process one portable input event for the TextBox; returns true if consumed. */
bool im_textbox_handle_event(im_textbox *tb, const im_input_event *ev, im_rect bounds, im_fixed scale,
                             im_focus_manager *focus, uint32_t now_ms, bool *out_repaint);

/* Advance caret blink timer at now_ms; sets *out_repaint when visibility toggles. */
bool im_textbox_step_timers(im_textbox *tb, uint32_t now_ms, bool *out_repaint);

/* Query remaining ms until the next caret blink or visual transition wake, if any. */
bool im_textbox_next_delay_ms(const im_textbox *tb, uint32_t now_ms, uint32_t *out_delay_ms);

/* Compute the logical rectangle of the DeleteButton inside bounds (empty when not visible). */
im_rect im_textbox_delete_button_rect(const im_textbox *tb, im_rect bounds);

/* Draw the TextBox background, border, bottom accent bar, text/placeholder, selection, caret, DeleteButton, and focus visual. */
void im_textbox_draw(im_textbox *tb, im_surface *surface, im_rect bounds, uint32_t now_ms);

/* Create an on-demand automation peer for tb bound to IM_ROLE_EDIT, IM_TEXTBOX_INVENTORY_ID, Value, and Text patterns. */
im_peer_result im_textbox_create_peer(im_textbox *tb, im_peer_tree *tree, im_peer_id parent, im_peer_id *out_id);

#ifdef __cplusplus
}
#endif
