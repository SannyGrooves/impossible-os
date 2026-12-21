/* Impossible UI: WinUI PVL theme transitions (entrance, popup, add/delete, reposition, reorder, content, drill). Portable. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "animate.h"
#include "dirty.h"
#include "draw.h"
#include "frame.h"
#include "template.h"
#include "transform.h"
#include "tree.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Named WinUI theme transition operations. */
typedef enum im_transition_kind {
    IM_TRANS_ENTRANCE = 0,
    IM_TRANS_POPUP_OPEN,
    IM_TRANS_POPUP_CLOSE,
    IM_TRANS_ADD,
    IM_TRANS_DELETE,
    IM_TRANS_REPOSITION,
    IM_TRANS_REORDER,
    IM_TRANS_CONTENT,
    IM_TRANS_DRILL_IN,
    IM_TRANS_DRILL_OUT,
    IM_TRANS_DRILL_IN_AWAY,
    IM_TRANS_DRILL_OUT_AWAY,
    IM_TRANS_NAV_ENTRANCE_TO,
    IM_TRANS_NAV_ENTRANCE_AWAY,
    IM_TRANS_NAV_ENTRANCE_BACK_TO,
    IM_TRANS_NAV_ENTRANCE_BACK_AWAY,
    IM_TRANS_KIND_COUNT
} im_transition_kind;

/* Static WinUI PVL timing and curve specification (Q30 control points) for one named theme transition. */
typedef struct im_transition_spec {
    im_transition_kind kind;
    const char *xaml_name;
    uint32_t initial_delay_ms;
    uint32_t move_duration_ms;
    uint32_t opacity_duration_ms;
    uint32_t stagger_delay_ms;
    uint32_t stagger_max_items;
    im_fixed default_from_x;
    im_fixed default_from_y;
    im_fixed default_to_x;
    im_fixed default_to_y;
    im_fixed from_scale;
    im_fixed to_scale;
    im_fixed from_opacity;
    im_fixed to_opacity;
    im_fixed origin_x;
    im_fixed origin_y;
    int64_t spline_x1_q30, spline_y1_q30, spline_x2_q30, spline_y2_q30;
    bool has_opacity_spline;
    int64_t op_spline_x1_q30, op_spline_y1_q30, op_spline_x2_q30, op_spline_y2_q30;
    bool discrete_opacity_at_end;
} im_transition_spec;

/* Sampled presentation values of a theme transition at one instant. */
typedef struct im_transition_sample {
    im_fixed translate_x;
    im_fixed translate_y;
    im_fixed scale;
    im_fixed opacity;
    im_fixed origin_x;
    im_fixed origin_y;
    bool active;
} im_transition_sample;

/* In-flight theme transition state with Q30 spline precision, endpoint-pair reversal, and live reduced-motion snapping. */
typedef struct im_transition {
    im_transition_kind kind;
    bool active;
    bool reduced_motion;
    uint32_t start_ms;
    uint32_t delay_ms;
    uint32_t move_duration_ms;
    uint32_t opacity_duration_ms;
    im_fixed from_x, to_x;
    im_fixed from_y, to_y;
    im_fixed from_scale, to_scale;
    im_fixed from_opacity, to_opacity;
    im_fixed anchor_from_x, anchor_to_x;
    im_fixed anchor_from_y, anchor_to_y;
    im_fixed anchor_from_scale, anchor_to_scale;
    im_fixed anchor_from_opacity, anchor_to_opacity;
    im_fixed origin_x, origin_y;
    int64_t spline_x1_q30, spline_y1_q30, spline_x2_q30, spline_y2_q30;
    bool has_opacity_spline;
    int64_t op_spline_x1_q30, op_spline_y1_q30, op_spline_x2_q30, op_spline_y2_q30;
    bool discrete_opacity_at_end;
} im_transition;

/* Maximum simultaneous outgoing exit visuals (detached/destroyed nodes finishing a delete or content-exit transition). */
#define IM_MAX_EXIT_GHOSTS 16

/* Self-contained exit-visual snapshot that owns its rendered BGRA pixels independently of the detached im_node. */
typedef struct im_transition_ghost {
    bool active;
    uint64_t tag_id;
    im_rect base_bounds;
    bool has_snap_rect;
    int32_t snap_x0, snap_y0, snap_x1, snap_y1;
    uint32_t fill_argb;
    im_fixed authored_opacity;
    uint32_t *pixels;
    uint32_t pix_w;
    uint32_t pix_h;
    bool pixels_have_alpha;
    im_allocator alloc;
    bool had_prev_dev_rect;
    int32_t prev_dev_left, prev_dev_top, prev_dev_right, prev_dev_bottom;
    im_transition transition;
} im_transition_ghost;

/* Manager for detached exit-visual ghosts (safe across immediate im_tree_destroy_subtree, reinsertion, and cancellation). */
typedef struct im_transition_ghosts {
    im_transition_ghost items[IM_MAX_EXIT_GHOSTS];
} im_transition_ghosts;

/* Maximum simultaneous active node transitions managed by an im_transition_controller. */
#define IM_MAX_ACTIVE_TRANSITIONS 32

/* One node-bound active transition slot inside an im_transition_controller. */
typedef struct im_transition_entry {
    bool active;
    im_node *node;
    im_transition transition;
} im_transition_entry;

/* Optional isolated-subtree render callback for exit-ghost snapshots: renders only outgoing onto a
   zero-initialized transparent BGRA buffer (alpha in top byte) so no background or sibling pixels are captured. */
typedef void (*im_transition_render_fn)(const im_node *outgoing, im_surface *isolated_dst, IM_CONTEXT void *ctx);

/* Tree-connected transition controller: listens to im_tree mutations, steps active runners and exit ghosts,
   and drives an optional im_frame_scheduler and live reduced-motion state across all active and future transitions. */
typedef struct im_transition_controller {
    im_tree *tree;
    im_frame_scheduler *scheduler;
    im_allocator alloc;
    const im_surface *snapshot_canvas;
    im_fixed snapshot_scale;
    im_transition_render_fn render_node;
    IM_CONTEXT void *render_ctx;
    bool reduced_motion;
    uint32_t now_ms;
    uint32_t batch_stagger_index;
    im_transition_entry entries[IM_MAX_ACTIVE_TRANSITIONS];
    im_transition_ghosts ghosts;
} im_transition_controller;

/* Look up the WinUI PVL specification for a theme transition kind. */
const im_transition_spec *im_transition_spec_by_kind(im_transition_kind kind);

/* Look up the WinUI PVL specification by XAML element name (e.g. "EntranceThemeTransition"). Returns NULL if unknown. */
const im_transition_spec *im_transition_spec_by_name(const char *xaml_name);

/* Start a theme transition at now_ms (with optional stagger_index and reduced_motion). */
void im_transition_start(im_transition *tr, im_transition_kind kind, uint32_t now_ms,
                         uint32_t stagger_index, bool reduced_motion);

/* Start a theme transition with explicit from/to translation offsets (e.g. Reposition/Reorder/Entrance/Content/Popup). */
void im_transition_start_offset(im_transition *tr, im_transition_kind kind,
                                im_fixed from_x, im_fixed from_y, im_fixed to_x, im_fixed to_y,
                                uint32_t now_ms, uint32_t stagger_index, bool reduced_motion);

/* Sample translation, scale, origin, and opacity at now_ms. Returns active status. */
im_transition_sample im_transition_sample_at(const im_transition *tr, uint32_t now_ms);

/* Return true while the transition is still animating at now_ms. */
bool im_transition_is_active(const im_transition *tr, uint32_t now_ms);

/* Retarget a running transition smoothly from its exact current sampled state at now_ms (zero jump),
   updating the reversal endpoint pair to (current, new_to). */
void im_transition_retarget(im_transition *tr, im_fixed new_to_x, im_fixed new_to_y,
                            im_fixed new_to_scale, im_fixed new_to_opacity, uint32_t now_ms);

/* Reverse a running transition smoothly from its exact current sampled state toward the opposite anchor endpoint. */
void im_transition_reverse(im_transition *tr, uint32_t now_ms);

/* Toggle reduced motion live; enabling snaps an active transition to its endpoint, disabling leaves settled ones settled. */
bool im_transition_set_reduced_motion(im_transition *tr, bool reduced_motion, uint32_t now_ms);

/* Sample tr at now_ms and apply its distinct presentation transform and opacity to node.
   On settlement, clears presentation for identity endpoints and preserves exact non-identity endpoints.
   Returns true while active (caller keeps frame scheduler ticking), false when settled or on composition failure. */
bool im_transition_apply_to_node(im_transition *tr, im_node *node, uint32_t now_ms);

/* Trigger EntranceThemeTransition from owner's compiled transition_decls (matching scope); returns false if undeclared. */
bool im_transition_on_enter_scoped(const im_node *owner, im_transition_scope scope, im_transition *tr,
                                   uint32_t now_ms, uint32_t stagger_index, bool reduced_motion);

/* Trigger EntranceThemeTransition from owner's compiled transition_decls; returns false if undeclared. */
bool im_transition_on_enter(const im_node *owner, im_transition *tr, uint32_t now_ms, uint32_t stagger_index, bool reduced_motion);

/* Trigger AddDeleteThemeTransition (add) from owner's compiled transition_decls; returns false if undeclared. */
bool im_transition_on_add(const im_node *owner, im_transition *tr, uint32_t now_ms, uint32_t stagger_index, bool reduced_motion);

/* Trigger RepositionThemeTransition (or AddDelete reposition) from old_rect to new_rect; returns false if undeclared. */
bool im_transition_on_reposition(const im_node *owner, im_transition *tr, im_rect old_rect, im_rect new_rect,
                                 uint32_t now_ms, uint32_t stagger_index, bool reduced_motion);

/* Trigger ReorderThemeTransition from old_rect to new_rect; returns false if undeclared. */
bool im_transition_on_reorder(const im_node *owner, im_transition *tr, im_rect old_rect, im_rect new_rect,
                              uint32_t now_ms, bool reduced_motion);

/* Trigger PopupThemeTransition (open) from owner's compiled transition_decls; returns false if undeclared. */
bool im_transition_on_popup_open(const im_node *owner, im_transition *tr, uint32_t now_ms, bool reduced_motion);

/* Trigger PopupThemeTransition (close) from owner's compiled transition_decls; returns false if undeclared. */
bool im_transition_on_popup_close(const im_node *owner, im_transition *tr, uint32_t now_ms, bool reduced_motion);

/* Trigger ContentThemeTransition from owner's compiled transition_decls; returns false if undeclared. */
bool im_transition_on_content_change(const im_node *owner, im_transition *tr, uint32_t now_ms, bool reduced_motion);

/* Trigger NavigationThemeTransition (bare -> EntranceNavigationTransitionInfo per ThemeTransitions.cpp:233,3180,
   DrillIn -> DrillIn/DrillOut + outgoing track, Suppress -> clears target presentation and returns false). */
bool im_transition_on_navigate_ex(const im_node *owner, im_transition *incoming_tr, im_transition *outgoing_tr,
                                  im_node *target_node, bool is_back, uint32_t now_ms, bool reduced_motion);

/* Trigger NavigationThemeTransition from owner's declarations (convenience wrapper over im_transition_on_navigate_ex). */
bool im_transition_on_navigate(const im_node *owner, im_transition *tr, bool is_back, uint32_t now_ms, bool reduced_motion);

/* Snapshot an outgoing node (with optional BGRA surface clone) into ghosts for a delete/exit transition.
   Preserves prior dirty damage when reusing an active tag_id; returns false cleanly on pool exhaustion or OOM. */
bool im_transition_on_delete_snapshot(const im_node *owner, im_transition_ghosts *ghosts, const im_node *outgoing,
                                      uint64_t tag_id, uint32_t fill_argb, const im_surface *source_surface,
                                      im_fixed scale, im_allocator alloc, im_dirty_list *dl,
                                      uint32_t now_ms, bool reduced_motion);

/* Snapshot an outgoing node into ghosts for a delete/exit transition (safe even if outgoing is immediately destroyed). */
bool im_transition_on_delete(const im_node *owner, im_transition_ghosts *ghosts, const im_node *outgoing,
                             uint64_t tag_id, uint32_t fill_argb, uint32_t now_ms, bool reduced_motion);

/* Advance all active exit ghosts at now_ms, appending old/new device-pixel dirty rects to dl. Returns true if any active. */
bool im_transition_ghosts_step(im_transition_ghosts *ghosts, im_dirty_list *dl, im_fixed scale, uint32_t now_ms);

/* Paint all active exit ghosts scaled and faded onto dst at now_ms. */
void im_transition_ghosts_draw(const im_transition_ghosts *ghosts, im_surface *dst, im_fixed scale, uint32_t now_ms);

/* Cancel an exit ghost by tag_id (e.g. on item reinsertion or explicit cancellation), emitting its cleanup dirty rect. */
bool im_transition_ghosts_cancel(im_transition_ghosts *ghosts, uint64_t tag_id, im_dirty_list *dl);

/* Free all pixel buffers owned by active exit ghosts and reset the pool. */
void im_transition_ghosts_destroy(im_transition_ghosts *ghosts);

/* Initialize a tree-connected transition controller and register its observer on tree. */
bool im_transition_controller_init(im_transition_controller *ctrl, im_tree *tree, im_frame_scheduler *scheduler, im_allocator alloc);

/* Unregister the controller from its tree, settle active node presentations, and free all exit-ghost snapshot buffers. */
void im_transition_controller_destroy(im_transition_controller *ctrl);

/* Capture an isolated BGRA+alpha exit-visual snapshot using render_node (no background or sibling pixels). */
bool im_transition_on_delete_isolated(const im_node *owner, im_transition_ghosts *ghosts, const im_node *outgoing,
                                      uint64_t tag_id, uint32_t fill_argb,
                                      im_transition_render_fn render_node, IM_CONTEXT void *render_ctx,
                                      im_fixed scale, im_allocator alloc, im_dirty_list *dl,
                                      uint32_t now_ms, bool reduced_motion);

/* Register the isolated-subtree renderer required for automatic exit-ghost capture on detach (per-pixel alpha, no sibling bleed). */
void im_transition_controller_set_renderer(im_transition_controller *ctrl,
                                           im_transition_render_fn render_node,
                                           IM_CONTEXT void *render_ctx);

/* Update the controller's current clock timestamp, palette surface context for isolated exit rendering, and DPI scale. */
void im_transition_controller_set_context(im_transition_controller *ctrl, uint32_t now_ms,
                                          const im_surface *snapshot_surface, im_fixed snapshot_scale);

/* Reset the batch stagger counter before inserting a new group of items. */
void im_transition_controller_begin_batch(im_transition_controller *ctrl);

/* Toggle reduced motion at the controller owner level: settles active/delayed nodes, clears ghosts with damage,
   requests a final repaint through scheduler, and governs all future operations. */
bool im_transition_controller_set_reduced_motion(im_transition_controller *ctrl, bool reduced_motion,
                                                 im_dirty_list *dl, uint32_t now_ms);

/* Advance all active node transitions and exit ghosts at now_ms; returns true while any animation remains active. */
bool im_transition_controller_step(im_transition_controller *ctrl, im_dirty_list *dl, im_fixed scale, uint32_t now_ms);

/* Draw all active exit ghosts owned by ctrl onto dst at now_ms. */
void im_transition_controller_draw_ghosts(const im_transition_controller *ctrl, im_surface *dst, im_fixed scale, uint32_t now_ms);

/* Trigger a self-scoped EntranceThemeTransition on node through the controller. */
bool im_transition_controller_enter_node(im_transition_controller *ctrl, im_node *node, uint32_t now_ms);

/* Trigger RepositionThemeTransition on child from old_rect to new_rect using parent's Children/ItemContainer/Self decl. */
bool im_transition_controller_reposition(im_transition_controller *ctrl, const im_node *owner, im_node *child,
                                         im_rect old_rect, im_rect new_rect, uint32_t stagger_index, uint32_t now_ms);

/* Trigger ReorderThemeTransition on child from old_rect to new_rect through the controller. */
bool im_transition_controller_reorder(im_transition_controller *ctrl, const im_node *owner, im_node *child,
                                      im_rect old_rect, im_rect new_rect, uint32_t now_ms);

/* Trigger PopupThemeTransition open or close on popup_node through the controller. */
bool im_transition_controller_popup(im_transition_controller *ctrl, const im_node *owner, im_node *popup_node,
                                    bool opening, uint32_t now_ms);

/* Trigger ContentThemeTransition on target_node through the controller. */
bool im_transition_controller_content_replace(im_transition_controller *ctrl, const im_node *owner,
                                              im_node *target_node, uint32_t now_ms);

/* Trigger NavigationThemeTransition on incoming_node (and optional outgoing_node) through the controller. */
bool im_transition_controller_navigate(im_transition_controller *ctrl, const im_node *owner,
                                       im_node *incoming_node, im_node *outgoing_node, bool is_back, uint32_t now_ms);

/* Return the number of currently active node transitions in ctrl. */
uint32_t im_transition_controller_active_count(const im_transition_controller *ctrl);

#ifdef __cplusplus
}
#endif
