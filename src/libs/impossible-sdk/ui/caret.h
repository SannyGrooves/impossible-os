/* Impossible UI: caret geometry, hit testing, keyboard navigation, selection rectangles, and host-rate blinking. Portable. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "breaks.h"
#include "engine.h"
#include "paragraph.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Caret affinity at an ambiguous visual boundary (e.g. soft wrap line end vs next line start). */
typedef enum im_caret_affinity {
    IM_CARET_LEADING = 0,  /* attached to the character starting at byte_offset (next line start on soft wrap) */
    IM_CARET_TRAILING = 1  /* attached to the character ending at byte_offset (previous line end on soft wrap) */
} im_caret_affinity;

/* Logical text position with visual affinity for soft-wrap and future bidi disambiguation. */
typedef struct im_caret_pos {
    uint32_t byte_offset;
    im_caret_affinity affinity;
} im_caret_pos;

/* Caret rectangle in 48.16 paragraph-local coordinates. */
typedef struct im_caret_rect {
    int64_t x;
    int64_t y;
    im_fixed width;
    im_fixed height;
    uint32_t line_index;
} im_caret_rect;

/* Result of mapping a 48.16 paragraph-local point to a caret position. */
typedef struct im_caret_hit {
    im_caret_pos pos;
    uint32_t line_index;
    bool inside_line; /* true if point fell within the line's horizontal and vertical bounds */
    bool is_trailing; /* true if hit landed on the trailing half of the cluster or past line end */
} im_caret_hit;

/* One per-line selection rectangle in 48.16 paragraph-local coordinates. */
typedef struct im_caret_sel_rect {
    int64_t x;
    int64_t y;
    int64_t width;
    im_fixed height;
    uint32_t line_index;
} im_caret_sel_rect;

/* Keyboard navigation actions matching Windows / WinUI text controls. */
typedef enum im_caret_move_kind {
    IM_CARET_MOVE_LEFT = 0,
    IM_CARET_MOVE_RIGHT,
    IM_CARET_MOVE_WORD_LEFT,
    IM_CARET_MOVE_WORD_RIGHT,
    IM_CARET_MOVE_UP,
    IM_CARET_MOVE_DOWN,
    IM_CARET_MOVE_LINE_HOME,
    IM_CARET_MOVE_LINE_END,
    IM_CARET_MOVE_DOC_HOME,
    IM_CARET_MOVE_DOC_END,
    IM_CARET_MOVE_PARA_UP,
    IM_CARET_MOVE_PARA_DOWN,
    IM_CARET_MOVE_PAGE_UP,
    IM_CARET_MOVE_PAGE_DOWN
} im_caret_move_kind;

/* Mutable caret and selection navigation state with sticky horizontal target for vertical moves. */
typedef struct im_caret_nav {
    im_caret_pos anchor;
    im_caret_pos active;
    int64_t preferred_x;
    bool has_preferred_x;
} im_caret_nav;

/* Host-rate caret blink state machine with typing-pause reset and cooperative frame-wake scheduling. */
typedef struct im_caret_blink {
    uint32_t period_ms;        /* blink half-period in milliseconds; 0 or UINT32_MAX means steady (never blink) */
    uint32_t last_toggle_ms;   /* timestamp when visible state last toggled or was reset */
    uint32_t last_activity_ms; /* timestamp of most recent typing/navigation activity */
    uint32_t wake_deadline_ms; /* target timestamp of the currently armed one-shot wake */
    bool focused;              /* true while the text control has keyboard focus */
    bool visible;              /* true when caret should currently be painted */
    bool steady;               /* true when host disabled blinking (0 or UINT32_MAX) */
    bool wake_armed;           /* true when a delayed wake callback is currently armed */
} im_caret_blink;

/* Clamp and snap pos to a valid UTF-8 grapheme cluster boundary in para->text[0..para->text_len].
   Call after im_paragraph_edit to keep retained caret or selection endpoints valid. */
im_caret_pos im_caret_normalize_pos(const im_paragraph *para, im_caret_pos pos);

/* Compute the 48.16 paragraph-local caret rectangle for pos using caret_width (> 0; <= 0 defaults to 1 px).
   Returns false if para or out_rect is NULL or para has no laid-out lines. */
bool im_caret_rect_for_pos(const im_paragraph *para, im_caret_pos pos, im_fixed caret_width,
                           im_caret_rect *out_rect);

/* Hit-test a 48.16 paragraph-local point (x, y) into out_hit using grapheme-cluster midpoint splits
   (<= midpoint selects leading edge, > midpoint selects trailing edge) and band clamping past bounds.
   Synthetic ellipsis glyphs (byte_len == 0) snap to the trimmed boundary. Returns false on NULL/empty para. */
bool im_caret_hit_test(const im_paragraph *para, int64_t x, int64_t y, im_caret_hit *out_hit);

/* Initialize navigation state with a collapsed selection at pos and no sticky preferred_x. */
void im_caret_nav_init(im_caret_nav *nav, im_caret_pos pos);

/* Apply a keyboard navigation action to *nav against para.
   When extend_selection is false and a selection is active, Left/Right collapse to the min/max endpoint.
   viewport_height (48.16, > 0) sets the vertical page distance for PageUp/PageDown (<= 0 uses one line).
   Returns false if para or nav is NULL or para has no laid-out lines. */
bool im_caret_move(const im_paragraph *para, im_caret_nav *nav, im_caret_move_kind kind,
                   bool extend_selection, int64_t viewport_height);

/* Compute per-line 48.16 selection rectangles for the range between anchor and active (order-independent).
   Always writes the full required rectangle count to *out_count (0 when anchor.byte_offset == active.byte_offset).
   Pass out_rects == NULL to query the required count (returns true). When out_rects != NULL and cap < required,
   writes the required count to *out_count and returns false without claiming a complete selection. */
bool im_caret_selection_rects(const im_paragraph *para, im_caret_pos anchor, im_caret_pos active,
                              im_caret_sel_rect *out_rects, uint32_t cap, uint32_t *out_count);

/* Draw selection rectangles for [anchor, active] onto surface at 48.16 origin (origin_x, origin_y),
   clipping to the surface viewport before narrowing 48.16 coordinates to 16.16. */
bool im_caret_draw_selection(im_surface *surface, const im_paragraph *para,
                             im_caret_pos anchor, im_caret_pos active,
                             int64_t origin_x, int64_t origin_y, uint32_t argb);

/* Draw the caret rectangle for pos onto surface at 48.16 origin (origin_x, origin_y),
   clipping to the surface viewport before narrowing 48.16 coordinates to 16.16. */
bool im_caret_draw_caret(im_surface *surface, const im_paragraph *para,
                         im_caret_pos pos, im_fixed caret_width,
                         int64_t origin_x, int64_t origin_y, uint32_t argb);

/* Initialize blink state by querying im_host_caret_blink_ms(host, &ms), falling back to
   IM_HOST_DEFAULT_CARET_BLINK_MS (530 ms) when host is NULL or query fails; 0 or UINT32_MAX disables blinking. */
void im_caret_blink_init(im_caret_blink *blink, const im_host *host, uint32_t now_ms);

/* Update keyboard focus state, refreshing host blink rate on focus gain, resetting visible=true on focus gain,
   and hiding caret (visible=false) on focus loss. */
void im_caret_blink_set_focus(im_caret_blink *blink, const im_host *host, bool focused, uint32_t now_ms);

/* Refresh blink rate from host while preserving current focus state (e.g. on IM_THEME_CHANGED / appearance change).
   Resets visible=true and deadline when focused and blinking; disarms wake when switching to steady. */
void im_caret_blink_refresh_rate(im_caret_blink *blink, const im_host *host, uint32_t now_ms);

/* Notify blink state of typing or caret movement: keeps caret visible and restarts the full blink period. */
void im_caret_blink_notify_activity(im_caret_blink *blink, uint32_t now_ms);

/* Query whether a future blink toggle wake is needed at now_ms and, if so, write the remaining delay
   in milliseconds to *out_delay_ms so callers can merge min(frame_delay, caret_delay). */
bool im_caret_blink_next_delay_ms(const im_caret_blink *blink, uint32_t now_ms, uint32_t *out_delay_ms);

/* Advance blink state at now_ms: sets *out_dirty if visibility toggled, arms a delayed wake via request_fn
   (only advancing toggle state if focused and deadline reached; leaving wake_armed=false if request_fn fails),
   and calls cancel_fn only when this blink instance previously armed a wake that is no longer needed. */
bool im_caret_blink_step(im_caret_blink *blink, uint32_t now_ms, bool *out_dirty,
                         im_frame_request_fn request_fn, im_frame_cancel_fn cancel_fn,
                         IM_CONTEXT void *ctx);

/* Cooperatively advance both a window's im_frame_scheduler and im_caret_blink on one shared window timer:
   merges min(frame_delay, caret_delay) so earliest deadline wins, never cancels a pending repaint when the
   caret loses focus, and cancels the shared timer only when both frame and caret are idle. */
bool im_caret_blink_step_with_frame(im_caret_blink *blink, struct im_frame_scheduler *sched,
                                    const struct im_dirty_list *dirty, bool animating,
                                    uint32_t now_ms, bool *out_caret_dirty,
                                    im_frame_request_fn request_fn, im_frame_cancel_fn cancel_fn,
                                    IM_CONTEXT void *ctx);

#ifdef __cplusplus
}
#endif
