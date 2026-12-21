/* Impossible UI: WinUI PVL theme transitions, exit-visual ghost painter, and tree controller. Portable: no float, no libc. */
#include "transition.h"
#include "layer.h"
#include <stddef.h>

#define FX(n) ((im_fixed)((int64_t)(n) * IM_ONE))
/* Standard WinUI PVL scale constants in 16.16 fixed point (pinned ThemeTransitions.cpp:2859, 2925, 2945, 3009). */
#define SCALE_ADD_DELETE     ((im_fixed)55706) /* 0.85 */
#define SCALE_DRILL_IN       ((im_fixed)61604) /* 0.94 */
#define SCALE_DRILL_OUT      ((im_fixed)69468) /* 1.06 */
#define SCALE_DRILL_IN_AWAY  ((im_fixed)68157) /* 1.04 */
#define SCALE_DRILL_OUT_AWAY ((im_fixed)62915) /* 0.96 */

/* Source-precision Q30 cubic Bezier control points (round(v * 2^30)) for <= 1 raw 16.16 unit accuracy. */
#define Q30_ZERO  (0LL)
#define Q30_ONE   (1073741824LL) /* 1.0 */
#define Q30_0_1   (107374182LL)  /* 0.1 */
#define Q30_0_12  (128849019LL)  /* 0.12 */
#define Q30_0_17  (182536110LL)  /* 0.17 */
#define Q30_0_2   (214748365LL)  /* 0.2 */
#define Q30_0_5   (536870912LL)  /* 0.5 */
#define Q30_0_7   (751619277LL)  /* 0.7 */
#define Q30_0_9   (966367642LL)  /* 0.9 */

/* Pinned defaults: DependencyProperty.cpp:687, ThemeTransitions.h:328, ThemeTransitions.cpp:2859,2946,3180. */
static const im_transition_spec k_specs[IM_TRANS_KIND_COUNT] = {
    [IM_TRANS_ENTRANCE] = {
        IM_TRANS_ENTRANCE, "EntranceThemeTransition", 0u, 367u, 167u, 33u, 6u,
        0, FX(28), 0, 0, IM_ONE, IM_ONE, 0, IM_ONE, 0, 0,
        Q30_0_1, Q30_0_9, Q30_0_2, Q30_ONE,
        false, 0, 0, 0, 0, false
    },
    [IM_TRANS_POPUP_OPEN] = {
        IM_TRANS_POPUP_OPEN, "PopupThemeTransition", 0u, 167u, 83u, 0u, 0u,
        0, FX(40), 0, 0, IM_ONE, IM_ONE, 0, IM_ONE, 0, 0,
        Q30_0_1, Q30_0_9, Q30_0_2, Q30_ONE,
        false, 0, 0, 0, 0, false
    },
    [IM_TRANS_POPUP_CLOSE] = {
        IM_TRANS_POPUP_CLOSE, "PopupThemeTransition", 0u, 83u, 83u, 0u, 0u,
        0, 0, 0, 0, IM_ONE, IM_ONE, IM_ONE, 0, 0, 0,
        Q30_0_1, Q30_0_9, Q30_0_2, Q30_ONE,
        false, 0, 0, 0, 0, false
    },
    [IM_TRANS_ADD] = {
        IM_TRANS_ADD, "AddDeleteThemeTransition", 0u, 167u, 167u, 33u, 6u,
        0, 0, 0, 0, SCALE_ADD_DELETE, IM_ONE, 0, IM_ONE, IM_ONE / 2, IM_ONE / 2,
        Q30_0_1, Q30_0_9, Q30_0_2, Q30_ONE,
        false, 0, 0, 0, 0, false
    },
    [IM_TRANS_DELETE] = {
        IM_TRANS_DELETE, "AddDeleteThemeTransition", 0u, 167u, 167u, 0u, 0u,
        0, 0, 0, 0, IM_ONE, SCALE_ADD_DELETE, IM_ONE, 0, IM_ONE / 2, IM_ONE / 2,
        Q30_0_1, Q30_0_9, Q30_0_2, Q30_ONE,
        false, 0, 0, 0, 0, false
    },
    [IM_TRANS_REPOSITION] = {
        IM_TRANS_REPOSITION, "RepositionThemeTransition", 0u, 367u, 0u, 20u, 6u,
        0, 0, 0, 0, IM_ONE, IM_ONE, IM_ONE, IM_ONE, 0, 0,
        Q30_0_1, Q30_0_9, Q30_0_2, Q30_ONE,
        false, 0, 0, 0, 0, false
    },
    [IM_TRANS_REORDER] = {
        IM_TRANS_REORDER, "ReorderThemeTransition", 0u, 200u, 0u, 0u, 0u,
        0, 0, 0, 0, IM_ONE, IM_ONE, IM_ONE, IM_ONE, 0, 0,
        Q30_0_1, Q30_0_9, Q30_0_2, Q30_ONE,
        false, 0, 0, 0, 0, false
    },
    [IM_TRANS_CONTENT] = {
        IM_TRANS_CONTENT, "ContentThemeTransition", 0u, 367u, 167u, 0u, 0u,
        0, FX(28), 0, 0, IM_ONE, IM_ONE, 0, IM_ONE, 0, 0,
        Q30_0_1, Q30_0_9, Q30_0_2, Q30_ONE,
        false, 0, 0, 0, 0, false
    },
    [IM_TRANS_DRILL_IN] = {
        IM_TRANS_DRILL_IN, "NavigationThemeTransition", 0u, 783u, 333u, 0u, 0u,
        0, 0, 0, 0, SCALE_DRILL_IN, IM_ONE, 0, IM_ONE, IM_ONE / 2, IM_ONE / 2,
        Q30_0_1, Q30_0_9, Q30_0_2, Q30_ONE,
        true, Q30_0_17, Q30_0_17, Q30_ZERO, Q30_ONE, false
    },
    [IM_TRANS_DRILL_OUT] = {
        /* Pinned ThemeTransitions.cpp:2946-2947: BackNavigatingTo scale spline is (0.12, 0.0, 0.0, 1.0). */
        IM_TRANS_DRILL_OUT, "NavigationThemeTransition", 0u, 333u, 333u, 0u, 0u,
        0, 0, 0, 0, SCALE_DRILL_OUT, IM_ONE, 0, IM_ONE, IM_ONE / 2, IM_ONE / 2,
        Q30_0_12, Q30_ZERO, Q30_ZERO, Q30_ONE,
        true, Q30_0_17, Q30_0_17, Q30_ZERO, Q30_ONE, false
    },
    [IM_TRANS_DRILL_IN_AWAY] = {
        IM_TRANS_DRILL_IN_AWAY, "NavigationThemeTransition", 0u, 100u, 100u, 0u, 0u,
        0, 0, 0, 0, IM_ONE, SCALE_DRILL_IN_AWAY, IM_ONE, 0, IM_ONE / 2, IM_ONE / 2,
        Q30_0_1, Q30_0_9, Q30_0_2, Q30_ONE,
        true, Q30_0_17, Q30_0_17, Q30_ZERO, Q30_ONE, false
    },
    [IM_TRANS_DRILL_OUT_AWAY] = {
        IM_TRANS_DRILL_OUT_AWAY, "NavigationThemeTransition", 0u, 100u, 100u, 0u, 0u,
        0, 0, 0, 0, IM_ONE, SCALE_DRILL_OUT_AWAY, IM_ONE, 0, IM_ONE / 2, IM_ONE / 2,
        Q30_0_1, Q30_0_9, Q30_0_2, Q30_ONE,
        true, Q30_0_17, Q30_0_17, Q30_ZERO, Q30_ONE, false
    },
    /* Pinned ThemeTransitions.cpp:3180-3220: EntranceNavigationTransitionInfo (default for bare NavigationThemeTransition). */
    [IM_TRANS_NAV_ENTRANCE_TO] = {
        IM_TRANS_NAV_ENTRANCE_TO, "NavigationThemeTransition", 150u, 300u, 0u, 0u, 0u,
        0, FX(140), 0, 0, IM_ONE, IM_ONE, 0, IM_ONE, 0, 0,
        Q30_0_1, Q30_0_9, Q30_0_2, Q30_ONE,
        false, 0, 0, 0, 0, false
    },
    [IM_TRANS_NAV_ENTRANCE_AWAY] = {
        IM_TRANS_NAV_ENTRANCE_AWAY, "NavigationThemeTransition", 0u, 0u, 150u, 0u, 0u,
        0, 0, 0, 0, IM_ONE, IM_ONE, IM_ONE, 0, 0, 0,
        Q30_0_7, Q30_ZERO, Q30_ONE, Q30_0_5,
        true, Q30_0_7, Q30_ZERO, Q30_ONE, Q30_0_5, false
    },
    [IM_TRANS_NAV_ENTRANCE_BACK_TO] = {
        IM_TRANS_NAV_ENTRANCE_BACK_TO, "NavigationThemeTransition", 150u, 0u, 300u, 0u, 0u,
        0, 0, 0, 0, IM_ONE, IM_ONE, 0, IM_ONE, 0, 0,
        Q30_0_1, Q30_0_9, Q30_0_2, Q30_ONE,
        true, Q30_0_1, Q30_0_9, Q30_0_2, Q30_ONE, false
    },
    [IM_TRANS_NAV_ENTRANCE_BACK_AWAY] = {
        IM_TRANS_NAV_ENTRANCE_BACK_AWAY, "NavigationThemeTransition", 0u, 150u, 0u, 0u, 0u,
        0, 0, 0, FX(140), IM_ONE, IM_ONE, IM_ONE, 0, 0, 0,
        Q30_0_7, Q30_ZERO, Q30_ONE, Q30_0_5,
        false, 0, 0, 0, 0, true
    },
};

static bool str_eq(const char *a, const char *b) {
    if (a == b) return true;
    if (!a || !b) return false;
    while (*a && *b) { if (*a != *b) return false; a++; b++; }
    return *a == *b;
}

static void zero_mem(void *p, size_t n) {
    uint8_t *b = (uint8_t *)p;
    for (size_t i = 0; i < n; i++) b[i] = 0u;
}

const im_transition_spec *im_transition_spec_by_kind(im_transition_kind kind) {
    if (kind < 0 || kind >= IM_TRANS_KIND_COUNT) return NULL;
    return &k_specs[kind];
}

const im_transition_spec *im_transition_spec_by_name(const char *xaml_name) {
    if (!xaml_name) return NULL;
    for (int i = 0; i < IM_TRANS_KIND_COUNT; i++) {
        if (str_eq(k_specs[i].xaml_name, xaml_name)) return &k_specs[i];
    }
    return NULL;
}

void im_transition_start_offset(im_transition *tr, im_transition_kind kind,
                                im_fixed from_x, im_fixed from_y, im_fixed to_x, im_fixed to_y,
                                uint32_t now_ms, uint32_t stagger_index, bool reduced_motion) {
    if (!tr) return;
    const im_transition_spec *sp = im_transition_spec_by_kind(kind);
    if (!sp) {
        tr->active = false;
        return;
    }
    uint32_t capped = (sp->stagger_max_items > 0u && stagger_index > sp->stagger_max_items)
        ? sp->stagger_max_items : stagger_index;
    tr->kind = kind;
    tr->reduced_motion = reduced_motion;
    tr->start_ms = now_ms;
    tr->delay_ms = reduced_motion ? 0u : (sp->initial_delay_ms + capped * sp->stagger_delay_ms);
    tr->move_duration_ms = sp->move_duration_ms;
    tr->opacity_duration_ms = sp->opacity_duration_ms;
    tr->from_x = from_x;
    tr->to_x = to_x;
    tr->from_y = from_y;
    tr->to_y = to_y;
    tr->from_scale = sp->from_scale;
    tr->to_scale = sp->to_scale;
    tr->from_opacity = sp->from_opacity;
    tr->to_opacity = sp->to_opacity;
    tr->anchor_from_x = from_x;
    tr->anchor_to_x = to_x;
    tr->anchor_from_y = from_y;
    tr->anchor_to_y = to_y;
    tr->anchor_from_scale = sp->from_scale;
    tr->anchor_to_scale = sp->to_scale;
    tr->anchor_from_opacity = sp->from_opacity;
    tr->anchor_to_opacity = sp->to_opacity;
    tr->origin_x = sp->origin_x;
    tr->origin_y = sp->origin_y;
    tr->spline_x1_q30 = sp->spline_x1_q30;
    tr->spline_y1_q30 = sp->spline_y1_q30;
    tr->spline_x2_q30 = sp->spline_x2_q30;
    tr->spline_y2_q30 = sp->spline_y2_q30;
    tr->has_opacity_spline = sp->has_opacity_spline;
    tr->op_spline_x1_q30 = sp->op_spline_x1_q30;
    tr->op_spline_y1_q30 = sp->op_spline_y1_q30;
    tr->op_spline_x2_q30 = sp->op_spline_x2_q30;
    tr->op_spline_y2_q30 = sp->op_spline_y2_q30;
    tr->discrete_opacity_at_end = sp->discrete_opacity_at_end;
    tr->active = !reduced_motion && (tr->delay_ms > 0u || tr->move_duration_ms > 0u || tr->opacity_duration_ms > 0u);
}

void im_transition_start(im_transition *tr, im_transition_kind kind, uint32_t now_ms,
                         uint32_t stagger_index, bool reduced_motion) {
    const im_transition_spec *sp = im_transition_spec_by_kind(kind);
    if (!sp) {
        if (tr) tr->active = false;
        return;
    }
    im_transition_start_offset(tr, kind, sp->default_from_x, sp->default_from_y, sp->default_to_x, sp->default_to_y,
                               now_ms, stagger_index, reduced_motion);
}

static uint32_t total_duration_ms(const im_transition *tr) {
    uint32_t m = tr->move_duration_ms;
    uint32_t o = tr->opacity_duration_ms;
    return tr->delay_ms + (m > o ? m : o);
}

bool im_transition_is_active(const im_transition *tr, uint32_t now_ms) {
    if (!tr || !tr->active || tr->reduced_motion) return false;
    uint32_t total = total_duration_ms(tr);
    if (total == 0u) return false;
    return im_anim_elapsed_ms(tr->start_ms, now_ms) < total;
}

im_transition_sample im_transition_sample_at(const im_transition *tr, uint32_t now_ms) {
    im_transition_sample out = { 0, 0, IM_ONE, IM_ONE, 0, 0, false };
    if (!tr) return out;
    out.origin_x = tr->origin_x;
    out.origin_y = tr->origin_y;
    if (!tr->active || tr->reduced_motion) {
        out.translate_x = tr->to_x;
        out.translate_y = tr->to_y;
        out.scale = tr->to_scale;
        out.opacity = tr->to_opacity;
        out.active = false;
        return out;
    }
    uint32_t el = im_anim_elapsed_ms(tr->start_ms, now_ms);
    if (el < tr->delay_ms) {
        out.translate_x = tr->from_x;
        out.translate_y = tr->from_y;
        out.scale = tr->from_scale;
        out.opacity = tr->from_opacity;
        out.active = true;
        return out;
    }
    uint32_t t = el - tr->delay_ms;
    bool need_move = (tr->from_x != tr->to_x || tr->from_y != tr->to_y || tr->from_scale != tr->to_scale);
    if (!need_move || tr->move_duration_ms == 0u || t >= tr->move_duration_ms) {
        out.translate_x = tr->to_x;
        out.translate_y = tr->to_y;
        out.scale = tr->to_scale;
    } else {
        /* Solve the Q30 spline once per sample and reuse across X, Y, and scale. */
        int64_t pq = im_spline_eval_q30_ratio(tr->spline_x1_q30, tr->spline_y1_q30,
                                              tr->spline_x2_q30, tr->spline_y2_q30, t, tr->move_duration_ms);
        out.translate_x = (tr->from_x == tr->to_x) ? tr->to_x : im_lerp_fixed_q30(tr->from_x, tr->to_x, pq);
        out.translate_y = (tr->from_y == tr->to_y) ? tr->to_y : im_lerp_fixed_q30(tr->from_y, tr->to_y, pq);
        out.scale = (tr->from_scale == tr->to_scale) ? tr->to_scale : im_lerp_fixed_q30(tr->from_scale, tr->to_scale, pq);
    }
    uint32_t total = total_duration_ms(tr);
    if (tr->opacity_duration_ms == 0u) {
        if (tr->discrete_opacity_at_end && el < total) {
            out.opacity = tr->from_opacity;
        } else {
            out.opacity = tr->to_opacity;
        }
    } else if (t >= tr->opacity_duration_ms || tr->from_opacity == tr->to_opacity) {
        out.opacity = tr->to_opacity;
    } else if (tr->has_opacity_spline) {
        int64_t opq = im_spline_eval_q30_ratio(tr->op_spline_x1_q30, tr->op_spline_y1_q30,
                                               tr->op_spline_x2_q30, tr->op_spline_y2_q30, t, tr->opacity_duration_ms);
        out.opacity = im_lerp_fixed_q30(tr->from_opacity, tr->to_opacity, opq);
    } else {
        out.opacity = im_lerp_fixed_ratio(tr->from_opacity, tr->to_opacity, t, tr->opacity_duration_ms);
    }
    out.active = (el < total);
    return out;
}

static void retarget_internal(im_transition *tr, im_fixed new_to_x, im_fixed new_to_y,
                              im_fixed new_to_scale, im_fixed new_to_opacity, uint32_t now_ms,
                              bool update_anchors) {
    im_transition_sample cur = im_transition_sample_at(tr, now_ms);
    tr->from_x = cur.translate_x;
    tr->from_y = cur.translate_y;
    tr->from_scale = cur.scale;
    tr->from_opacity = cur.opacity;
    tr->to_x = new_to_x;
    tr->to_y = new_to_y;
    tr->to_scale = new_to_scale;
    tr->to_opacity = new_to_opacity;
    tr->discrete_opacity_at_end = false;
    if (update_anchors) {
        tr->anchor_from_x = cur.translate_x;
        tr->anchor_from_y = cur.translate_y;
        tr->anchor_from_scale = cur.scale;
        tr->anchor_from_opacity = cur.opacity;
        tr->anchor_to_x = new_to_x;
        tr->anchor_to_y = new_to_y;
        tr->anchor_to_scale = new_to_scale;
        tr->anchor_to_opacity = new_to_opacity;
    }
    if (tr->from_opacity != tr->to_opacity && tr->opacity_duration_ms == 0u) {
        tr->opacity_duration_ms = tr->move_duration_ms ? tr->move_duration_ms : 167u;
    }
    if ((tr->from_x != tr->to_x || tr->from_y != tr->to_y || tr->from_scale != tr->to_scale) &&
        tr->move_duration_ms == 0u) {
        tr->move_duration_ms = tr->opacity_duration_ms ? tr->opacity_duration_ms : 167u;
    }
    tr->start_ms = now_ms;
    tr->delay_ms = 0u;
    if (tr->reduced_motion) {
        tr->active = false;
    } else {
        bool any_diff = (tr->from_x != tr->to_x) || (tr->from_y != tr->to_y) ||
                        (tr->from_scale != tr->to_scale) || (tr->from_opacity != tr->to_opacity);
        tr->active = any_diff && (tr->move_duration_ms > 0u || tr->opacity_duration_ms > 0u);
    }
}

void im_transition_retarget(im_transition *tr, im_fixed new_to_x, im_fixed new_to_y,
                            im_fixed new_to_scale, im_fixed new_to_opacity, uint32_t now_ms) {
    if (!tr) return;
    retarget_internal(tr, new_to_x, new_to_y, new_to_scale, new_to_opacity, now_ms, true);
}

void im_transition_reverse(im_transition *tr, uint32_t now_ms) {
    if (!tr) return;
    im_fixed tx = tr->anchor_from_x; tr->anchor_from_x = tr->anchor_to_x; tr->anchor_to_x = tx;
    im_fixed ty = tr->anchor_from_y; tr->anchor_from_y = tr->anchor_to_y; tr->anchor_to_y = ty;
    im_fixed ts = tr->anchor_from_scale; tr->anchor_from_scale = tr->anchor_to_scale; tr->anchor_to_scale = ts;
    im_fixed to = tr->anchor_from_opacity; tr->anchor_from_opacity = tr->anchor_to_opacity; tr->anchor_to_opacity = to;
    retarget_internal(tr, tr->anchor_to_x, tr->anchor_to_y, tr->anchor_to_scale, tr->anchor_to_opacity, now_ms, false);
}

bool im_transition_set_reduced_motion(im_transition *tr, bool reduced_motion, uint32_t now_ms) {
    if (!tr) return false;
    bool was_active = im_transition_is_active(tr, now_ms);
    tr->reduced_motion = reduced_motion;
    if (reduced_motion && was_active) {
        tr->active = false;
        return true;
    }
    return false;
}

bool im_transition_apply_to_node(im_transition *tr, im_node *node, uint32_t now_ms) {
    if (!tr || !node) return false;
    im_transition_sample s = im_transition_sample_at(tr, now_ms);
    bool is_identity = (s.translate_x == 0 && s.translate_y == 0 && s.scale == IM_ONE && s.opacity == IM_ONE);
    if (!s.active) {
        tr->active = false;
        if (is_identity) {
            im_node_clear_transition_presentation(node);
            return false;
        }
        im_transform ttr;
        if (!im_transform_composite(0, 0, s.scale, s.scale, 0, 0, 0, s.translate_x, s.translate_y, &ttr)) {
            im_node_clear_transition_presentation(node);
            return false;
        }
        bool has_tr = (s.translate_x != 0 || s.translate_y != 0 || s.scale != IM_ONE);
        im_node_set_transition_presentation(node, has_tr, &ttr, s.origin_x, s.origin_y, s.opacity);
        return false;
    }
    im_transform ttr;
    if (!im_transform_composite(0, 0, s.scale, s.scale, 0, 0, 0, s.translate_x, s.translate_y, &ttr)) {
        tr->active = false;
        im_node_clear_transition_presentation(node);
        return false;
    }
    bool has_tr = (s.translate_x != 0 || s.translate_y != 0 || s.scale != IM_ONE);
    im_node_set_transition_presentation(node, has_tr, &ttr, s.origin_x, s.origin_y, s.opacity);
    return true;
}

static const im_transition_decl *find_decl_scoped(const im_node *owner, im_transition_scope scope, im_element_kind kind) {
    if (!owner) return NULL;
    for (uint32_t i = 0; i < owner->transition_decl_count; i++) {
        if (owner->transition_decls[i].kind == kind && owner->transition_decls[i].scope == scope) {
            return &owner->transition_decls[i];
        }
    }
    return NULL;
}

static const im_transition_decl *find_decl_any(const im_node *owner, im_element_kind kind) {
    if (!owner) return NULL;
    for (uint32_t i = 0; i < owner->transition_decl_count; i++) {
        if (owner->transition_decls[i].kind == kind) return &owner->transition_decls[i];
    }
    return NULL;
}

bool im_transition_on_enter_scoped(const im_node *owner, im_transition_scope scope, im_transition *tr,
                                   uint32_t now_ms, uint32_t stagger_index, bool reduced_motion) {
    const im_transition_decl *d = find_decl_scoped(owner, scope, IM_ELEM_ENTRANCE_THEME_TRANSITION);
    if (!d) return false;
    const im_transition_spec *sp = &k_specs[IM_TRANS_ENTRANCE];
    im_fixed fx = d->has_from_h ? d->from_h : sp->default_from_x;
    im_fixed fy = d->has_from_v ? d->from_v : sp->default_from_y;
    im_transition_start_offset(tr, IM_TRANS_ENTRANCE, fx, fy, 0, 0, now_ms,
                               d->is_staggering ? stagger_index : 0u, reduced_motion);
    return true;
}

bool im_transition_on_enter(const im_node *owner, im_transition *tr, uint32_t now_ms,
                            uint32_t stagger_index, bool reduced_motion) {
    const im_transition_decl *d = find_decl_any(owner, IM_ELEM_ENTRANCE_THEME_TRANSITION);
    if (!d) return false;
    const im_transition_spec *sp = &k_specs[IM_TRANS_ENTRANCE];
    im_fixed fx = d->has_from_h ? d->from_h : sp->default_from_x;
    im_fixed fy = d->has_from_v ? d->from_v : sp->default_from_y;
    im_transition_start_offset(tr, IM_TRANS_ENTRANCE, fx, fy, 0, 0, now_ms,
                               d->is_staggering ? stagger_index : 0u, reduced_motion);
    return true;
}

bool im_transition_on_add(const im_node *owner, im_transition *tr, uint32_t now_ms,
                          uint32_t stagger_index, bool reduced_motion) {
    const im_transition_decl *d = find_decl_any(owner, IM_ELEM_ADD_DELETE_THEME_TRANSITION);
    if (!d) return false;
    im_transition_start(tr, IM_TRANS_ADD, now_ms, stagger_index, reduced_motion);
    return true;
}

bool im_transition_on_reposition(const im_node *owner, im_transition *tr, im_rect old_rect, im_rect new_rect,
                                 uint32_t now_ms, uint32_t stagger_index, bool reduced_motion) {
    const im_transition_decl *d = find_decl_any(owner, IM_ELEM_REPOSITION_THEME_TRANSITION);
    if (!d) d = find_decl_any(owner, IM_ELEM_ADD_DELETE_THEME_TRANSITION);
    if (!d) return false;
    int64_t dx64 = (int64_t)old_rect.left - (int64_t)new_rect.left;
    int64_t dy64 = (int64_t)old_rect.top - (int64_t)new_rect.top;
    if (dx64 == 0 && dy64 == 0) return false;
    if (dx64 < INT32_MIN || dx64 > INT32_MAX || dy64 < INT32_MIN || dy64 > INT32_MAX) return false;
    im_transition_start_offset(tr, IM_TRANS_REPOSITION, (im_fixed)dx64, (im_fixed)dy64, 0, 0, now_ms,
                               d->is_staggering ? stagger_index : 0u, reduced_motion);
    return true;
}

bool im_transition_on_reorder(const im_node *owner, im_transition *tr, im_rect old_rect, im_rect new_rect,
                              uint32_t now_ms, bool reduced_motion) {
    if (!find_decl_any(owner, IM_ELEM_REORDER_THEME_TRANSITION)) return false;
    int64_t dx64 = (int64_t)old_rect.left - (int64_t)new_rect.left;
    int64_t dy64 = (int64_t)old_rect.top - (int64_t)new_rect.top;
    if (dx64 == 0 && dy64 == 0) return false;
    if (dx64 < INT32_MIN || dx64 > INT32_MAX || dy64 < INT32_MIN || dy64 > INT32_MAX) return false;
    im_transition_start_offset(tr, IM_TRANS_REORDER, (im_fixed)dx64, (im_fixed)dy64, 0, 0, now_ms, 0u, reduced_motion);
    return true;
}

bool im_transition_on_popup_open(const im_node *owner, im_transition *tr, uint32_t now_ms, bool reduced_motion) {
    const im_transition_decl *d = find_decl_any(owner, IM_ELEM_POPUP_THEME_TRANSITION);
    if (!d) return false;
    const im_transition_spec *sp = &k_specs[IM_TRANS_POPUP_OPEN];
    im_fixed fx = d->has_from_h ? d->from_h : sp->default_from_x;
    im_fixed fy = d->has_from_v ? d->from_v : sp->default_from_y;
    im_transition_start_offset(tr, IM_TRANS_POPUP_OPEN, fx, fy, 0, 0, now_ms, 0u, reduced_motion);
    return true;
}

bool im_transition_on_popup_close(const im_node *owner, im_transition *tr, uint32_t now_ms, bool reduced_motion) {
    const im_transition_decl *d = find_decl_any(owner, IM_ELEM_POPUP_THEME_TRANSITION);
    if (!d) return false;
    im_transition_start(tr, IM_TRANS_POPUP_CLOSE, now_ms, 0u, reduced_motion);
    return true;
}

bool im_transition_on_content_change(const im_node *owner, im_transition *tr, uint32_t now_ms, bool reduced_motion) {
    const im_transition_decl *d = find_decl_any(owner, IM_ELEM_CONTENT_THEME_TRANSITION);
    if (!d) return false;
    const im_transition_spec *sp = &k_specs[IM_TRANS_CONTENT];
    im_fixed fx = d->has_from_h ? d->from_h : sp->default_from_x;
    im_fixed fy = d->has_from_v ? d->from_v : sp->default_from_y;
    im_transition_start_offset(tr, IM_TRANS_CONTENT, fx, fy, 0, 0, now_ms, 0u, reduced_motion);
    return true;
}

bool im_transition_on_navigate_ex(const im_node *owner, im_transition *incoming_tr, im_transition *outgoing_tr,
                                  im_node *target_node, bool is_back, uint32_t now_ms, bool reduced_motion) {
    const im_transition_decl *d = find_decl_any(owner, IM_ELEM_NAVIGATION_THEME_TRANSITION);
    if (!d) return false;
    if (d->nav_info == IM_ELEM_SUPPRESS_NAV_INFO) {
        if (incoming_tr) incoming_tr->active = false;
        if (outgoing_tr) outgoing_tr->active = false;
        if (target_node) im_node_clear_transition_presentation(target_node);
        return false;
    }
    if (d->nav_info == IM_ELEM_DRILL_IN_NAV_INFO) {
        if (incoming_tr) {
            im_transition_start(incoming_tr, is_back ? IM_TRANS_DRILL_OUT : IM_TRANS_DRILL_IN, now_ms, 0u, reduced_motion);
        }
        if (outgoing_tr) {
            im_transition_start(outgoing_tr, is_back ? IM_TRANS_DRILL_OUT_AWAY : IM_TRANS_DRILL_IN_AWAY, now_ms, 0u, reduced_motion);
        }
        return true;
    }
    /* Pinned ThemeTransitions.cpp:233,3180: bare NavigationThemeTransition selects EntranceNavigationTransitionInfo. */
    if (incoming_tr) {
        im_transition_start(incoming_tr, is_back ? IM_TRANS_NAV_ENTRANCE_BACK_TO : IM_TRANS_NAV_ENTRANCE_TO,
                            now_ms, 0u, reduced_motion);
    }
    if (outgoing_tr) {
        im_transition_start(outgoing_tr, is_back ? IM_TRANS_NAV_ENTRANCE_BACK_AWAY : IM_TRANS_NAV_ENTRANCE_AWAY,
                            now_ms, 0u, reduced_motion);
    }
    return true;
}

bool im_transition_on_navigate(const im_node *owner, im_transition *tr, bool is_back,
                               uint32_t now_ms, bool reduced_motion) {
    return im_transition_on_navigate_ex(owner, tr, NULL, NULL, is_back, now_ms, reduced_motion);
}

static void ghost_free_pixels(im_transition_ghost *g) {
    if (g && g->pixels && g->alloc.free) {
        size_t bytes = (size_t)g->pix_w * (size_t)g->pix_h * sizeof(uint32_t);
        g->alloc.free(g->alloc.ctx, g->pixels, bytes);
    }
    if (g) {
        g->pixels = NULL;
        g->pix_w = 0u;
        g->pix_h = 0u;
        g->pixels_have_alpha = false;
        g->has_snap_rect = false;
    }
}

static void ghost_dev_rect_from_bounds(im_rect bounds, im_fixed scale, int32_t out[4]) {
    int64_t sl = (int64_t)bounds.left * (int64_t)scale;
    int64_t st = (int64_t)bounds.top * (int64_t)scale;
    int64_t sr = (int64_t)bounds.right * (int64_t)scale;
    int64_t sb = (int64_t)bounds.bottom * (int64_t)scale;
    const int64_t unit32 = (1LL << 32);
    out[0] = (int32_t)(sl >= 0 ? (sl >> 32) : -(((-sl) + unit32 - 1) >> 32));
    out[1] = (int32_t)(st >= 0 ? (st >> 32) : -(((-st) + unit32 - 1) >> 32));
    out[2] = (int32_t)(sr >= 0 ? ((sr + unit32 - 1) >> 32) : -((-sr) >> 32));
    out[3] = (int32_t)(sb >= 0 ? ((sb + unit32 - 1) >> 32) : -((-sb) >> 32));
}

static bool on_delete_snapshot_impl(const im_node *owner, im_transition_ghosts *ghosts, const im_node *outgoing,
                                    uint64_t tag_id, uint32_t fill_argb, const im_surface *source_surface,
                                    im_transition_render_fn render_node, IM_CONTEXT void *render_ctx,
                                    im_fixed scale, im_allocator alloc, im_dirty_list *dl,
                                    uint32_t now_ms, bool reduced_motion) {
    if (!ghosts || !outgoing || !find_decl_any(owner, IM_ELEM_ADD_DELETE_THEME_TRANSITION)) return false;
    if (reduced_motion) return false;
    if (scale <= 0) scale = IM_ONE;

    im_transition_ghost *slot = NULL;
    bool reusing_same_tag = false;
    for (int i = 0; i < IM_MAX_EXIT_GHOSTS; i++) {
        if (ghosts->items[i].active && ghosts->items[i].tag_id == tag_id) {
            slot = &ghosts->items[i];
            reusing_same_tag = true;
            break;
        }
        if (!ghosts->items[i].active && !slot) slot = &ghosts->items[i];
    }
    if (!slot) return false;

    uint32_t *cloned = NULL;
    uint32_t cw = 0u, ch = 0u;
    bool has_snap = false;
    bool has_alpha = false;
    int32_t sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
    if (render_node && alloc.alloc) {
        int32_t dr[4];
        ghost_dev_rect_from_bounds(outgoing->absolute_rect, scale, dr);
        if (dr[2] > dr[0] && dr[3] > dr[1]) {
            cw = (uint32_t)(dr[2] - dr[0]);
            ch = (uint32_t)(dr[3] - dr[1]);
            if (cw > 4096u || ch > 4096u) return false;
            size_t bytes = (size_t)cw * (size_t)ch * sizeof(uint32_t);
            cloned = (uint32_t *)alloc.alloc(alloc.ctx, bytes);
            if (!cloned) return false;
            zero_mem(cloned, bytes);
            im_surface iso = {
                .pixels = cloned, .width = (int)cw, .height = (int)ch, .stride = (int)cw,
                .palette = source_surface ? source_surface->palette : (im_palette){ .theme = IM_DARK },
                .scale = scale, .transform = NULL, .layers = NULL,
            };
            render_node(outgoing, &iso, render_ctx);
            has_snap = true;
            has_alpha = true;
            sx0 = dr[0]; sy0 = dr[1]; sx1 = dr[2]; sy1 = dr[3];
        }
    } else if (source_surface && source_surface->pixels && alloc.alloc) {
        int32_t dr[4];
        ghost_dev_rect_from_bounds(outgoing->absolute_rect, scale, dr);
        int32_t x0 = dr[0] < 0 ? 0 : dr[0];
        int32_t y0 = dr[1] < 0 ? 0 : dr[1];
        int32_t x1 = dr[2] > source_surface->width ? source_surface->width : dr[2];
        int32_t y1 = dr[3] > source_surface->height ? source_surface->height : dr[3];
        if (x1 > x0 && y1 > y0) {
            cw = (uint32_t)(x1 - x0);
            ch = (uint32_t)(y1 - y0);
            if (cw > 4096u || ch > 4096u) return false;
            size_t bytes = (size_t)cw * (size_t)ch * sizeof(uint32_t);
            cloned = (uint32_t *)alloc.alloc(alloc.ctx, bytes);
            if (!cloned) return false;
            for (uint32_t ry = 0; ry < ch; ry++) {
                const uint32_t *src_row = source_surface->pixels + (size_t)(y0 + (int32_t)ry) * (size_t)source_surface->stride + (size_t)x0;
                uint32_t *dst_row = cloned + (size_t)ry * (size_t)cw;
                for (uint32_t rx = 0; rx < cw; rx++) dst_row[rx] = src_row[rx];
            }
            has_snap = true;
            has_alpha = false;
            sx0 = x0; sy0 = y0; sx1 = x1; sy1 = y1;
        }
    }

    if (reusing_same_tag) {
        if (dl && slot->had_prev_dev_rect) {
            im_dirty_add(dl, (im_irect){ slot->prev_dev_left, slot->prev_dev_top, slot->prev_dev_right, slot->prev_dev_bottom });
            slot->had_prev_dev_rect = false;
        }
        ghost_free_pixels(slot);
    } else {
        slot->had_prev_dev_rect = false;
        slot->pixels = NULL;
        slot->pix_w = 0u;
        slot->pix_h = 0u;
        slot->pixels_have_alpha = false;
        slot->has_snap_rect = false;
    }

    slot->active = true;
    slot->tag_id = tag_id;
    slot->base_bounds = outgoing->absolute_rect;
    slot->has_snap_rect = has_snap;
    slot->snap_x0 = sx0; slot->snap_y0 = sy0; slot->snap_x1 = sx1; slot->snap_y1 = sy1;
    slot->fill_argb = fill_argb;
    /* Cloned/isolated surface pixels already include outgoing->opacity; avoid double-multiplying authored opacity. */
    slot->authored_opacity = cloned ? IM_ONE : outgoing->opacity;
    slot->pixels = cloned;
    slot->pix_w = cw;
    slot->pix_h = ch;
    slot->pixels_have_alpha = has_alpha;
    slot->alloc = alloc;
    im_transition_start(&slot->transition, IM_TRANS_DELETE, now_ms, 0u, false);
    return true;
}

bool im_transition_on_delete_snapshot(const im_node *owner, im_transition_ghosts *ghosts, const im_node *outgoing,
                                      uint64_t tag_id, uint32_t fill_argb, const im_surface *source_surface,
                                      im_fixed scale, im_allocator alloc, im_dirty_list *dl,
                                      uint32_t now_ms, bool reduced_motion) {
    return on_delete_snapshot_impl(owner, ghosts, outgoing, tag_id, fill_argb, source_surface,
                                   NULL, NULL, scale, alloc, dl, now_ms, reduced_motion);
}

bool im_transition_on_delete_isolated(const im_node *owner, im_transition_ghosts *ghosts, const im_node *outgoing,
                                      uint64_t tag_id, uint32_t fill_argb,
                                      im_transition_render_fn render_node, IM_CONTEXT void *render_ctx,
                                      im_fixed scale, im_allocator alloc, im_dirty_list *dl,
                                      uint32_t now_ms, bool reduced_motion) {
    return on_delete_snapshot_impl(owner, ghosts, outgoing, tag_id, fill_argb, NULL,
                                   render_node, render_ctx, scale, alloc, dl, now_ms, reduced_motion);
}

bool im_transition_on_delete(const im_node *owner, im_transition_ghosts *ghosts, const im_node *outgoing,
                             uint64_t tag_id, uint32_t fill_argb, uint32_t now_ms, bool reduced_motion) {
    im_allocator no_alloc = { NULL, NULL, NULL, NULL };
    return im_transition_on_delete_snapshot(owner, ghosts, outgoing, tag_id, fill_argb, NULL, IM_ONE, no_alloc, NULL, now_ms, reduced_motion);
}

static void ghost_effective_dev_rect(const im_transition_ghost *g, im_fixed scale, int32_t out[4]) {
    if (g->has_snap_rect) {
        out[0] = g->snap_x0; out[1] = g->snap_y0; out[2] = g->snap_x1; out[3] = g->snap_y1;
    } else {
        ghost_dev_rect_from_bounds(g->base_bounds, scale, out);
    }
}

bool im_transition_ghosts_step(im_transition_ghosts *ghosts, im_dirty_list *dl, im_fixed scale, uint32_t now_ms) {
    if (!ghosts) return false;
    if (scale <= 0) scale = IM_ONE;
    bool any = false;
    for (int i = 0; i < IM_MAX_EXIT_GHOSTS; i++) {
        im_transition_ghost *g = &ghosts->items[i];
        if (!g->active) continue;
        im_transition_sample s = im_transition_sample_at(&g->transition, now_ms);
        if (dl && g->had_prev_dev_rect) {
            im_dirty_add(dl, (im_irect){ g->prev_dev_left, g->prev_dev_top, g->prev_dev_right, g->prev_dev_bottom });
        }
        if (!s.active) {
            ghost_free_pixels(g);
            g->active = false;
            g->had_prev_dev_rect = false;
            continue;
        }
        int32_t dr[4];
        ghost_effective_dev_rect(g, scale, dr);
        if (dl) im_dirty_add(dl, (im_irect){ dr[0], dr[1], dr[2], dr[3] });
        g->prev_dev_left = dr[0]; g->prev_dev_top = dr[1];
        g->prev_dev_right = dr[2]; g->prev_dev_bottom = dr[3];
        g->had_prev_dev_rect = true;
        any = true;
    }
    return any;
}

static uint32_t blend_rgb_over(uint32_t dst_rgb, uint32_t src_rgb, uint32_t alpha255) {
    if (alpha255 == 0u) return dst_rgb;
    if (alpha255 >= 255u) return src_rgb & 0x00FFFFFFu;
    uint32_t inv = 255u - alpha255;
    uint32_t sr = (src_rgb >> 16) & 0xFFu, sg = (src_rgb >> 8) & 0xFFu, sb = src_rgb & 0xFFu;
    uint32_t dr = (dst_rgb >> 16) & 0xFFu, dg = (dst_rgb >> 8) & 0xFFu, db = dst_rgb & 0xFFu;
    uint32_t r = (sr * alpha255 + dr * inv + 127u) / 255u;
    uint32_t g = (sg * alpha255 + dg * inv + 127u) / 255u;
    uint32_t b = (sb * alpha255 + db * inv + 127u) / 255u;
    return (r << 16) | (g << 8) | b;
}

void im_transition_ghosts_draw(const im_transition_ghosts *ghosts, im_surface *dst, im_fixed scale, uint32_t now_ms) {
    if (!ghosts || !dst || !dst->pixels || dst->width <= 0 || dst->height <= 0) return;
    if (scale <= 0) scale = IM_ONE;
    for (int i = 0; i < IM_MAX_EXIT_GHOSTS; i++) {
        const im_transition_ghost *g = &ghosts->items[i];
        if (!g->active) continue;
        im_transition_sample s = im_transition_sample_at(&g->transition, now_ms);
        if (!s.active) continue;
        int64_t eff_op = ((int64_t)g->authored_opacity * (int64_t)s.opacity + (IM_ONE / 2)) >> 16;
        if (eff_op <= 0) continue;
        if (eff_op > IM_ONE) eff_op = IM_ONE;
        uint32_t op255 = (uint32_t)((eff_op * 255LL + (IM_ONE / 2)) >> 16);
        if (op255 == 0u) continue;

        int32_t base_dr[4];
        ghost_effective_dev_rect(g, scale, base_dr);
        int32_t bw = base_dr[2] - base_dr[0];
        int32_t bh = base_dr[3] - base_dr[1];
        if (bw <= 0 || bh <= 0) continue;

        int64_t sw = ((int64_t)bw * (int64_t)s.scale + (IM_ONE / 2)) >> 16;
        int64_t sh = ((int64_t)bh * (int64_t)s.scale + (IM_ONE / 2)) >> 16;
        if (sw <= 0 || sh <= 0) continue;
        int32_t cx = base_dr[0] + (int32_t)(((int64_t)bw * (int64_t)s.origin_x) >> 16);
        int32_t cy = base_dr[1] + (int32_t)(((int64_t)bh * (int64_t)s.origin_y) >> 16);
        int32_t x0 = cx - (int32_t)(((int64_t)sw * (int64_t)s.origin_x) >> 16);
        int32_t y0 = cy - (int32_t)(((int64_t)sh * (int64_t)s.origin_y) >> 16);
        int32_t x1 = x0 + (int32_t)sw;
        int32_t y1 = y0 + (int32_t)sh;

        int32_t dl_l = 0, dl_t = 0, dl_r = dst->width, dl_b = dst->height;
        if (dst->layers) {
            im_layer_draw_bounds(dst->layers, &dl_l, &dl_t, &dl_r, &dl_b);
        }
        int32_t cx0 = x0 < dl_l ? dl_l : x0;
        int32_t cy0 = y0 < dl_t ? dl_t : y0;
        int32_t cx1 = x1 > dl_r ? dl_r : x1;
        int32_t cy1 = y1 > dl_b ? dl_b : y1;
        if (cx1 <= cx0 || cy1 <= cy0) continue;

        if (g->pixels && g->pix_w > 0u && g->pix_h > 0u) {
            for (int32_t y = cy0; y < cy1; y++) {
                uint32_t sy = (uint32_t)(((int64_t)(y - y0) * (int64_t)g->pix_h) / sh);
                if (sy >= g->pix_h) sy = g->pix_h - 1u;
                uint32_t *drow = dst->pixels + (size_t)y * (size_t)dst->stride;
                const uint32_t *srow = g->pixels + (size_t)sy * (size_t)g->pix_w;
                for (int32_t x = cx0; x < cx1; x++) {
                    uint32_t sx = (uint32_t)(((int64_t)(x - x0) * (int64_t)g->pix_w) / sw);
                    if (sx >= g->pix_w) sx = g->pix_w - 1u;
                    uint32_t spx = srow[sx];
                    uint32_t eff = op255;
                    if (g->pixels_have_alpha) {
                        uint32_t sa = (spx >> 24) & 0xFFu;
                        if (sa == 0u) continue;
                        eff = (op255 * sa + 127u) / 255u;
                    }
                    uint32_t cov = dst->layers ? im_clip_pixel_coverage(&dst->layers->clips, x, y) : 255u;
                    if (cov == 0u) continue;
                    if (cov < 255u) eff = (eff * cov + 127u) / 255u;
                    if (eff == 0u) continue;
                    drow[x] = blend_rgb_over(drow[x], spx, eff);
                }
            }
        } else {
            uint32_t fa = (g->fill_argb >> 24) & 0xFFu;
            uint32_t eff_a = (fa * op255 + 127u) / 255u;
            for (int32_t y = cy0; y < cy1; y++) {
                uint32_t *drow = dst->pixels + (size_t)y * (size_t)dst->stride;
                for (int32_t x = cx0; x < cx1; x++) {
                    uint32_t cov = dst->layers ? im_clip_pixel_coverage(&dst->layers->clips, x, y) : 255u;
                    if (cov == 0u) continue;
                    uint32_t eff = (cov < 255u) ? (eff_a * cov + 127u) / 255u : eff_a;
                    if (eff == 0u) continue;
                    drow[x] = blend_rgb_over(drow[x], g->fill_argb, eff);
                }
            }
        }
    }
}

static bool ghosts_cancel_ex(im_transition_ghosts *ghosts, uint64_t tag_id, im_dirty_list *dl, im_tree *tree) {
    if (!ghosts) return false;
    for (int i = 0; i < IM_MAX_EXIT_GHOSTS; i++) {
        im_transition_ghost *g = &ghosts->items[i];
        if (!g->active || g->tag_id != tag_id) continue;
        if (g->had_prev_dev_rect) {
            if (dl) im_dirty_add(dl, (im_irect){ g->prev_dev_left, g->prev_dev_top, g->prev_dev_right, g->prev_dev_bottom });
            if (tree) im_tree_add_pending_dev_damage(tree, g->prev_dev_left, g->prev_dev_top, g->prev_dev_right, g->prev_dev_bottom);
        }
        ghost_free_pixels(g);
        g->active = false;
        g->had_prev_dev_rect = false;
        return true;
    }
    return false;
}

bool im_transition_ghosts_cancel(im_transition_ghosts *ghosts, uint64_t tag_id, im_dirty_list *dl) {
    return ghosts_cancel_ex(ghosts, tag_id, dl, NULL);
}

void im_transition_ghosts_destroy(im_transition_ghosts *ghosts) {
    if (!ghosts) return;
    for (int i = 0; i < IM_MAX_EXIT_GHOSTS; i++) {
        ghost_free_pixels(&ghosts->items[i]);
        ghosts->items[i].active = false;
        ghosts->items[i].had_prev_dev_rect = false;
    }
}

/* --- Tree-connected im_transition_controller --- */

static im_transition_entry *controller_slot_for(im_transition_controller *ctrl, im_node *node, bool create) {
    if (!ctrl || !node) return NULL;
    im_transition_entry *free_slot = NULL;
    for (int i = 0; i < IM_MAX_ACTIVE_TRANSITIONS; i++) {
        if (ctrl->entries[i].active && ctrl->entries[i].node == node) return &ctrl->entries[i];
        if (!ctrl->entries[i].active && !free_slot) free_slot = &ctrl->entries[i];
    }
    if (create && free_slot) {
        free_slot->active = true;
        free_slot->node = node;
        zero_mem(&free_slot->transition, sizeof(free_slot->transition));
        return free_slot;
    }
    return NULL;
}

static void controller_unregister_subtree(im_transition_controller *ctrl, im_node *node, bool clear_presentation) {
    if (!ctrl || !node) return;
    for (int i = 0; i < IM_MAX_ACTIVE_TRANSITIONS; i++) {
        if (ctrl->entries[i].active && ctrl->entries[i].node == node) {
            if (clear_presentation) {
                im_transition_set_reduced_motion(&ctrl->entries[i].transition, true, ctrl->now_ms);
                im_transition_apply_to_node(&ctrl->entries[i].transition, node, ctrl->now_ms);
            }
            ctrl->entries[i].active = false;
            ctrl->entries[i].node = NULL;
        }
    }
    for (uint32_t c = 0; c < node->child_count; c++) {
        controller_unregister_subtree(ctrl, node->children[c], clear_presentation);
    }
}

static void controller_mark_dirty(im_transition_controller *ctrl) {
    if (ctrl && ctrl->scheduler) im_frame_mark_dirty(ctrl->scheduler);
}

static const im_transition_decl *find_child_decl(const im_node *parent, im_element_kind kind) {
    const im_transition_decl *d = find_decl_scoped(parent, IM_TRANS_SCOPE_ITEM_CONTAINER, kind);
    if (!d) d = find_decl_scoped(parent, IM_TRANS_SCOPE_CHILDREN, kind);
    return d;
}

/* Reserve slot BEFORE applying frame 0 so the 33rd simultaneous transition snaps settled instead of freezing invisible. */
static bool controller_start_on_node(im_transition_controller *ctrl, im_node *node, const im_transition *tr, uint32_t now_ms) {
    if (!ctrl || !node || !tr || node->owner_tree != ctrl->tree) return false;
    im_transition local = *tr;
    if (im_transition_is_active(&local, now_ms)) {
        im_transition_entry *slot = controller_slot_for(ctrl, node, true);
        if (!slot) {
            /* Pool exhausted: snap to settled endpoint so node is never left stuck at zero opacity. */
            im_transition_set_reduced_motion(&local, true, now_ms);
            im_transition_apply_to_node(&local, node, now_ms);
            controller_mark_dirty(ctrl);
            return false;
        }
        if (im_transition_apply_to_node(&local, node, now_ms)) {
            slot->transition = local;
        } else {
            slot->active = false;
            slot->node = NULL;
        }
    } else {
        im_transition_apply_to_node(&local, node, now_ms);
        im_transition_entry *existing = controller_slot_for(ctrl, node, false);
        if (existing) { existing->active = false; existing->node = NULL; }
    }
    controller_mark_dirty(ctrl);
    return true;
}

static void controller_on_tree_event(im_tree *tree, im_node *node, im_tree_obs_kind kind, IM_CONTEXT void *ctx) {
    im_transition_controller *ctrl = (im_transition_controller *)ctx;
    if (!ctrl || !node || tree != ctrl->tree) return;

    if (kind == IM_TREE_OBS_DESTROY) {
        controller_unregister_subtree(ctrl, node, false);
        return;
    }
    if (kind == IM_TREE_OBS_DETACH) {
        /* Settle/clear detached subtree presentations so no detached descendant freezes at zero opacity. */
        controller_unregister_subtree(ctrl, node, true);
        const im_node *parent = node->detached_from_parent;
        if (parent && find_child_decl(parent, IM_ELEM_ADD_DELETE_THEME_TRANSITION) && !ctrl->reduced_motion && ctrl->render_node) {
            /* Capture isolated per-pixel-alpha subtree snapshots via ctrl->render_node, using
               ctrl->snapshot_canvas strictly for palette context (never composited canvas copy,
               and never a synthetic gray rectangle when no isolated renderer is installed). */
            if (on_delete_snapshot_impl(parent, &ctrl->ghosts, node, node->node_uid, 0u,
                                        ctrl->snapshot_canvas, ctrl->render_node, ctrl->render_ctx,
                                        ctrl->snapshot_scale, ctrl->alloc, NULL, ctrl->now_ms, false)) {
                controller_mark_dirty(ctrl);
            }
        }
        return;
    }
    if (kind == IM_TREE_OBS_REPOSITION) {
        if (node->templated_parent != NULL) return;
        const im_node *parent = node->parent;
        im_transition tr;
        bool started = false;
        if (parent && find_child_decl(parent, IM_ELEM_REPOSITION_THEME_TRANSITION)) {
            started = im_transition_on_reposition(parent, &tr, node->prev_abs_rect, node->absolute_rect,
                                                  ctrl->now_ms, ctrl->batch_stagger_index, ctrl->reduced_motion);
            if (started) ctrl->batch_stagger_index++;
        } else if (find_decl_scoped(node, IM_TRANS_SCOPE_SELF, IM_ELEM_REPOSITION_THEME_TRANSITION)) {
            started = im_transition_on_reposition(node, &tr, node->prev_abs_rect, node->absolute_rect,
                                                  ctrl->now_ms, 0u, ctrl->reduced_motion);
        }
        if (started) {
            controller_start_on_node(ctrl, node, &tr, ctrl->now_ms);
        }
        return;
    }
    if (kind == IM_TREE_OBS_INSERT || kind == IM_TREE_OBS_REPLACE) {
        if (node->templated_parent != NULL) return;
        /* Reinsertion cancels any active exit ghost for this node_uid and queues its cleanup rect into tree->pending_dev_damage. */
        if (ghosts_cancel_ex(&ctrl->ghosts, node->node_uid, NULL, tree)) {
            controller_mark_dirty(ctrl);
        }
        const im_node *parent = node->parent;
        if (!parent) return;
        im_transition tr;
        if (kind == IM_TREE_OBS_REPLACE && im_transition_on_content_change(parent, &tr, ctrl->now_ms, ctrl->reduced_motion)) {
            controller_start_on_node(ctrl, node, &tr, ctrl->now_ms);
            return;
        }
        const im_transition_decl *d_add = find_child_decl(parent, IM_ELEM_ADD_DELETE_THEME_TRANSITION);
        const im_transition_decl *d_ent = find_child_decl(parent, IM_ELEM_ENTRANCE_THEME_TRANSITION);
        bool started = false;
        if (d_ent) {
            const im_transition_spec *sp = &k_specs[IM_TRANS_ENTRANCE];
            im_fixed fx = d_ent->has_from_h ? d_ent->from_h : sp->default_from_x;
            im_fixed fy = d_ent->has_from_v ? d_ent->from_v : sp->default_from_y;
            im_transition_start_offset(&tr, IM_TRANS_ENTRANCE, fx, fy, 0, 0, ctrl->now_ms,
                                       d_ent->is_staggering ? ctrl->batch_stagger_index : 0u, ctrl->reduced_motion);
            ctrl->batch_stagger_index++;
            started = true;
        } else if (d_add) {
            im_transition_start(&tr, IM_TRANS_ADD, ctrl->now_ms, ctrl->batch_stagger_index, ctrl->reduced_motion);
            ctrl->batch_stagger_index++;
            started = true;
        } else if (im_transition_on_enter_scoped(node, IM_TRANS_SCOPE_SELF, &tr, ctrl->now_ms, 0u, ctrl->reduced_motion)) {
            started = true;
        }
        if (started) {
            controller_start_on_node(ctrl, node, &tr, ctrl->now_ms);
        }
    }
}

bool im_transition_controller_init(im_transition_controller *ctrl, im_tree *tree, im_frame_scheduler *scheduler, im_allocator alloc) {
    if (!ctrl || !tree) return false;
    zero_mem(ctrl, sizeof(*ctrl));
    ctrl->tree = tree;
    ctrl->scheduler = scheduler;
    ctrl->alloc = alloc;
    ctrl->snapshot_scale = IM_ONE;
    return im_tree_add_observer(tree, controller_on_tree_event, ctrl);
}

void im_transition_controller_destroy(im_transition_controller *ctrl) {
    if (!ctrl) return;
    /* Settle any active node transitions before disconnecting so surviving tree nodes never freeze mid-flight. */
    for (int i = 0; i < IM_MAX_ACTIVE_TRANSITIONS; i++) {
        if (ctrl->entries[i].active && ctrl->entries[i].node) {
            im_transition_set_reduced_motion(&ctrl->entries[i].transition, true, ctrl->now_ms);
            im_transition_apply_to_node(&ctrl->entries[i].transition, ctrl->entries[i].node, ctrl->now_ms);
        }
    }
    if (ctrl->tree) {
        im_tree_remove_observer(ctrl->tree, controller_on_tree_event, ctrl);
        ctrl->tree = NULL;
    }
    im_transition_ghosts_destroy(&ctrl->ghosts);
    zero_mem(ctrl->entries, sizeof(ctrl->entries));
}

void im_transition_controller_set_renderer(im_transition_controller *ctrl,
                                           im_transition_render_fn render_node,
                                           IM_CONTEXT void *render_ctx) {
    if (!ctrl) return;
    ctrl->render_node = render_node;
    ctrl->render_ctx = render_ctx;
}

void im_transition_controller_set_context(im_transition_controller *ctrl, uint32_t now_ms,
                                          const im_surface *snapshot_surface, im_fixed snapshot_scale) {
    if (!ctrl) return;
    ctrl->now_ms = now_ms;
    ctrl->snapshot_canvas = snapshot_surface;
    ctrl->snapshot_scale = snapshot_scale > 0 ? snapshot_scale : IM_ONE;
}

void im_transition_controller_begin_batch(im_transition_controller *ctrl) {
    if (!ctrl) return;
    ctrl->batch_stagger_index = 0u;
}

bool im_transition_controller_set_reduced_motion(im_transition_controller *ctrl, bool reduced_motion,
                                                 im_dirty_list *dl, uint32_t now_ms) {
    if (!ctrl) return false;
    ctrl->reduced_motion = reduced_motion;
    ctrl->now_ms = now_ms;
    bool changed = false;
    for (int i = 0; i < IM_MAX_ACTIVE_TRANSITIONS; i++) {
        im_transition_entry *e = &ctrl->entries[i];
        if (!e->active || !e->node) continue;
        if (im_transition_set_reduced_motion(&e->transition, reduced_motion, now_ms)) {
            im_transition_apply_to_node(&e->transition, e->node, now_ms);
            e->active = false;
            e->node = NULL;
            changed = true;
        }
    }
    if (reduced_motion) {
        for (int i = 0; i < IM_MAX_EXIT_GHOSTS; i++) {
            im_transition_ghost *g = &ctrl->ghosts.items[i];
            if (!g->active) continue;
            if (g->had_prev_dev_rect) {
                if (dl) im_dirty_add(dl, (im_irect){ g->prev_dev_left, g->prev_dev_top, g->prev_dev_right, g->prev_dev_bottom });
                if (ctrl->tree) im_tree_add_pending_dev_damage(ctrl->tree, g->prev_dev_left, g->prev_dev_top, g->prev_dev_right, g->prev_dev_bottom);
            }
            ghost_free_pixels(g);
            g->active = false;
            g->had_prev_dev_rect = false;
            changed = true;
        }
    }
    if (changed) controller_mark_dirty(ctrl);
    return changed;
}

bool im_transition_controller_step(im_transition_controller *ctrl, im_dirty_list *dl, im_fixed scale, uint32_t now_ms) {
    if (!ctrl) return false;
    ctrl->now_ms = now_ms;
    bool any = false;
    for (int i = 0; i < IM_MAX_ACTIVE_TRANSITIONS; i++) {
        im_transition_entry *e = &ctrl->entries[i];
        if (!e->active || !e->node) continue;
        if (im_transition_apply_to_node(&e->transition, e->node, now_ms)) {
            any = true;
        } else {
            e->active = false;
            e->node = NULL;
            controller_mark_dirty(ctrl);
        }
    }
    if (im_transition_ghosts_step(&ctrl->ghosts, dl, scale, now_ms)) {
        any = true;
    }
    return any;
}

void im_transition_controller_draw_ghosts(const im_transition_controller *ctrl, im_surface *dst, im_fixed scale, uint32_t now_ms) {
    if (!ctrl) return;
    im_transition_ghosts_draw(&ctrl->ghosts, dst, scale, now_ms);
}

bool im_transition_controller_enter_node(im_transition_controller *ctrl, im_node *node, uint32_t now_ms) {
    if (!ctrl || !node || node->owner_tree != ctrl->tree) return false;
    im_transition tr;
    if (!im_transition_on_enter_scoped(node, IM_TRANS_SCOPE_SELF, &tr, now_ms, 0u, ctrl->reduced_motion)) return false;
    return controller_start_on_node(ctrl, node, &tr, now_ms);
}

bool im_transition_controller_reposition(im_transition_controller *ctrl, const im_node *owner, im_node *child,
                                         im_rect old_rect, im_rect new_rect, uint32_t stagger_index, uint32_t now_ms) {
    if (!ctrl || !owner || !child || owner->owner_tree != ctrl->tree || child->owner_tree != ctrl->tree) return false;
    im_transition tr;
    if (!im_transition_on_reposition(owner, &tr, old_rect, new_rect, now_ms, stagger_index, ctrl->reduced_motion)) return false;
    return controller_start_on_node(ctrl, child, &tr, now_ms);
}

bool im_transition_controller_reorder(im_transition_controller *ctrl, const im_node *owner, im_node *child,
                                      im_rect old_rect, im_rect new_rect, uint32_t now_ms) {
    if (!ctrl || !owner || !child || owner->owner_tree != ctrl->tree || child->owner_tree != ctrl->tree) return false;
    im_transition tr;
    if (!im_transition_on_reorder(owner, &tr, old_rect, new_rect, now_ms, ctrl->reduced_motion)) return false;
    return controller_start_on_node(ctrl, child, &tr, now_ms);
}

bool im_transition_controller_popup(im_transition_controller *ctrl, const im_node *owner, im_node *popup_node,
                                    bool opening, uint32_t now_ms) {
    if (!ctrl || !owner || !popup_node || owner->owner_tree != ctrl->tree || popup_node->owner_tree != ctrl->tree) return false;
    im_transition tr;
    bool ok = opening ? im_transition_on_popup_open(owner, &tr, now_ms, ctrl->reduced_motion)
                      : im_transition_on_popup_close(owner, &tr, now_ms, ctrl->reduced_motion);
    if (!ok) return false;
    return controller_start_on_node(ctrl, popup_node, &tr, now_ms);
}

bool im_transition_controller_content_replace(im_transition_controller *ctrl, const im_node *owner,
                                              im_node *target_node, uint32_t now_ms) {
    if (!ctrl || !owner || !target_node || owner->owner_tree != ctrl->tree || target_node->owner_tree != ctrl->tree) return false;
    im_transition tr;
    if (!im_transition_on_content_change(owner, &tr, now_ms, ctrl->reduced_motion)) return false;
    return controller_start_on_node(ctrl, target_node, &tr, now_ms);
}

bool im_transition_controller_navigate(im_transition_controller *ctrl, const im_node *owner,
                                       im_node *incoming_node, im_node *outgoing_node, bool is_back, uint32_t now_ms) {
    if (!ctrl || !owner || !incoming_node || owner->owner_tree != ctrl->tree || incoming_node->owner_tree != ctrl->tree) return false;
    if (outgoing_node && outgoing_node->owner_tree != ctrl->tree) return false;
    im_transition in_tr, out_tr;
    zero_mem(&in_tr, sizeof(in_tr));
    zero_mem(&out_tr, sizeof(out_tr));
    if (!im_transition_on_navigate_ex(owner, &in_tr, outgoing_node ? &out_tr : NULL, incoming_node, is_back, now_ms, ctrl->reduced_motion)) {
        controller_unregister_subtree(ctrl, incoming_node, true);
        controller_mark_dirty(ctrl);
        return false;
    }
    bool ok = controller_start_on_node(ctrl, incoming_node, &in_tr, now_ms);
    if (outgoing_node && out_tr.active) {
        controller_start_on_node(ctrl, outgoing_node, &out_tr, now_ms);
    }
    return ok;
}

uint32_t im_transition_controller_active_count(const im_transition_controller *ctrl) {
    if (!ctrl) return 0u;
    uint32_t n = 0u;
    for (int i = 0; i < IM_MAX_ACTIVE_TRANSITIONS; i++) {
        if (ctrl->entries[i].active) n++;
    }
    return n;
}
