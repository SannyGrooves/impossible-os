/* Impossible UI: WinUI-compatible focus manager (Tab, XYFocus arrows, AccessKey). Portable. */
#include "focus.h"
#include "unicode.h"
#include "dirty.h"
#include "input.h"
#include <limits.h>

static bool node_in_subtree(const im_node *root, const im_node *target) {
    if (!root || !target) return false;
    for (const im_node *cur = target; cur != NULL; cur = cur->parent) {
        if (cur == root) return true;
    }
    return false;
}

static bool node_attached_to_tree(const im_tree *tree, const im_node *node) {
    if (!tree || !tree->root || !node) return false;
    const im_node *cur = node;
    while (cur->parent) cur = cur->parent;
    return cur == tree->root;
}

/* Iterative pre-order tree cursor: O(1) per step (O(N) total) for depths <= 64,
   falling back to parent-scan only beyond depth 64 so arbitrary depth never overflows stack. */
typedef struct tree_cursor {
    const im_node *stop_root;
    im_node *node;
    uint32_t depth;
    uint32_t idx_stack[64];
} tree_cursor;

static void cursor_init(tree_cursor *c, im_node *root) {
    c->stop_root = root;
    c->node = root;
    c->depth = 0;
}

static im_node *cursor_next(tree_cursor *c, bool descend) {
    im_node *cur = c->node;
    if (!cur) return NULL;
    if (descend && cur->child_count > 0u) {
        if (c->depth < 64u) c->idx_stack[c->depth] = 0u;
        c->depth++;
        c->node = cur->children[0];
        return c->node;
    }
    while (cur != c->stop_root && cur->parent != NULL) {
        im_node *p = cur->parent;
        if (c->depth > 0u && c->depth <= 64u) {
            uint32_t next_i = c->idx_stack[c->depth - 1u] + 1u;
            if (next_i < p->child_count) {
                c->idx_stack[c->depth - 1u] = next_i;
                c->node = p->children[next_i];
                return c->node;
            }
            c->depth--;
            cur = p;
        } else {
            for (uint32_t i = 0; i < p->child_count; i++) {
                if (p->children[i] == cur) {
                    if (i + 1u < p->child_count) {
                        /* Moving sideways to next sibling preserves c->depth! */
                        c->node = p->children[i + 1u];
                        return c->node;
                    }
                    break;
                }
            }
            if (c->depth > 0u) c->depth--;
            cur = p;
        }
    }
    c->node = NULL;
    return NULL;
}

/* UTF-8 decoding and case-folding (ASCII + Latin-1 Supplement uppercase) for localized AccessKeys. */
static uint32_t utf8_next_cp(const char **p) {
    const uint8_t *s = (const uint8_t *)(*p);
    if (!s || !*s) return 0u;
    uint8_t b0 = s[0];
    if (b0 < 0x80u) {
        *p += 1;
        return (uint32_t)b0;
    }
    if ((b0 & 0xE0u) == 0xC0u && (s[1] & 0xC0u) == 0x80u) {
        *p += 2;
        return ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(s[1] & 0x3Fu);
    }
    if ((b0 & 0xF0u) == 0xE0u && (s[1] & 0xC0u) == 0x80u && (s[2] & 0xC0u) == 0x80u) {
        *p += 3;
        return ((uint32_t)(b0 & 0x0Fu) << 12) | ((uint32_t)(s[1] & 0x3Fu) << 6) | (uint32_t)(s[2] & 0x3Fu);
    }
    if ((b0 & 0xF8u) == 0xF0u && (s[1] & 0xC0u) == 0x80u &&
        (s[2] & 0xC0u) == 0x80u && (s[3] & 0xC0u) == 0x80u) {
        *p += 4;
        return ((uint32_t)(b0 & 0x07u) << 18) | ((uint32_t)(s[1] & 0x3Fu) << 12) |
               ((uint32_t)(s[2] & 0x3Fu) << 6) | (uint32_t)(s[3] & 0x3Fu);
    }
    *p += 1;
    return 0xFFFDu;
}

static size_t utf8_encode_cp(uint32_t cp, char out[4]) {
    if (cp < 0x80u) {
        out[0] = (char)cp;
        return 1u;
    }
    if (cp < 0x800u) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2u;
    }
    if (cp < 0x10000u) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3u;
    }
    if (cp <= 0x10FFFFu) {
        out[0] = (char)(0xF0u | (cp >> 18));
        out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[3] = (char)(0x80u | (cp & 0x3Fu));
        return 4u;
    }
    return 0u;
}

/* Case-insensitive key for one scalar: Unicode 16 simple case folding (CaseFolding.txt statuses C and S) for general
   locales, plus Turkic I/ı and İ/i rules when turkic is true so non-Turkic simple pairs (e.g. ẞ/ß) still match. */
static uint32_t cp_fold(uint32_t cp, bool turkic) {
    if (turkic) {
        if (cp == 'I') return 0x0131u;
        if (cp == 0x0130u) return 'i';
    } else if (cp == 0x0130u) {
        return 'i';
    }
    uint32_t out = cp;
    size_t n = 0;
    if (im_unicode_casefold(IM_CASEFOLD_SIMPLE, &cp, 1u, &out, 1u, &n) != IM_UNICODE_OK || n != 1u) return cp;
    return out;
}

static bool str_ieq(const char *a, const char *b, bool turkic) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (cp_fold(utf8_next_cp(&a), turkic) != cp_fold(utf8_next_cp(&b), turkic)) return false;
    }
    return *a == '\0' && *b == '\0';
}

static bool str_iprefix(const char *prefix, const char *full, bool turkic) {
    if (!prefix || !full) return false;
    while (*prefix) {
        if (!*full) return false;
        if (cp_fold(utf8_next_cp(&prefix), turkic) != cp_fold(utf8_next_cp(&full), turkic)) return false;
    }
    return true;
}

static void record_focus_ring_damage(im_tree *tree, im_node *node) {
    if (!tree || !node) return;
    im_tree_invalidate_paint(node);
    im_rect fb;
    if (im_node_focus_visual_bounds(node, &fb)) {
        im_tree_queue_damage(tree, fb);
    }
}

bool im_focus_is_focusable(const im_node *node) {
    if (!node) return false;
    if (!node->owner_tree || !node_attached_to_tree(node->owner_tree, node)) return false;
    if (!node->is_tab_stop) return false;
    if (!im_node_is_effectively_visible(node)) return false;
    if (!im_node_is_effectively_enabled(node)) return false;
    return true;
}

static void focus_tree_observer(im_tree *tree, im_node *node, im_tree_obs_kind kind, IM_CONTEXT void *ctx) {
    im_focus_manager *fm = (im_focus_manager *)ctx;
    if (!fm || !node) return;
    if (fm->focused && node_in_subtree(node, fm->focused)) {
        if (kind == IM_TREE_OBS_DETACH || kind == IM_TREE_OBS_DESTROY || !im_focus_is_focusable(fm->focused)) {
            im_node *old = fm->focused;
            old->is_focused = false;
            old->focus_state = IM_FOCUS_UNFOCUSED;
            record_focus_ring_damage(fm->tree, old);
            fm->focused = NULL;
            fm->state = IM_FOCUS_UNFOCUSED;
            fm->has_xy_history = false;
            fm->xy_last_dir = IM_FOCUS_DIR_NONE;
            if (fm->on_focus_changed) {
                fm->on_focus_changed(old, NULL, IM_FOCUS_UNFOCUSED, fm->on_focus_ctx);
            }
        }
    }
    if (kind == IM_TREE_OBS_DESTROY && tree && node == tree->root) {
        fm->focused = NULL;
        fm->state = IM_FOCUS_UNFOCUSED;
        fm->has_xy_history = false;
        fm->xy_last_dir = IM_FOCUS_DIR_NONE;
    }
}

bool im_focus_init(im_focus_manager *fm, im_tree *tree) {
    if (!fm || !tree) return false;
    fm->tree = tree;
    fm->focused = NULL;
    fm->state = IM_FOCUS_UNFOCUSED;
    fm->has_xy_history = false;
    fm->xy_history_rect = (im_rect){ 0, 0, 0, 0 };
    fm->xy_last_dir = IM_FOCUS_DIR_NONE;
    fm->access_key_mode = false;
    fm->turkic_casefold = false;
    for (size_t i = 0; i < sizeof(fm->access_key_buf); i++) fm->access_key_buf[i] = '\0';
    fm->access_key_len = 0;
    fm->on_focus_changed = NULL;
    fm->on_focus_ctx = NULL;
    return im_tree_add_observer(tree, focus_tree_observer, fm);
}

void im_focus_destroy(im_focus_manager *fm) {
    if (!fm) return;
    if (fm->focused) {
        fm->focused->is_focused = false;
        fm->focused->focus_state = IM_FOCUS_UNFOCUSED;
        fm->focused = NULL;
    }
    if (fm->tree) {
        im_tree_remove_observer(fm->tree, focus_tree_observer, fm);
        fm->tree = NULL;
    }
    fm->state = IM_FOCUS_UNFOCUSED;
    fm->has_xy_history = false;
    fm->access_key_mode = false;
    fm->access_key_len = 0;
}

im_node *im_focus_current(const im_focus_manager *fm) {
    return fm ? fm->focused : NULL;
}

bool im_focus_set(im_focus_manager *fm, im_node *target, im_focus_state state) {
    if (!fm || !fm->tree) return false;
    if (!target) {
        if (!fm->focused) return true;
        im_node *old = fm->focused;
        old->is_focused = false;
        old->focus_state = IM_FOCUS_UNFOCUSED;
        record_focus_ring_damage(fm->tree, old);
        fm->focused = NULL;
        fm->state = IM_FOCUS_UNFOCUSED;
        fm->has_xy_history = false;
        fm->xy_last_dir = IM_FOCUS_DIR_NONE;
        if (fm->on_focus_changed) {
            fm->on_focus_changed(old, NULL, IM_FOCUS_UNFOCUSED, fm->on_focus_ctx);
        }
        return true;
    }
    if (state == IM_FOCUS_UNFOCUSED) return false;
    if (!node_attached_to_tree(fm->tree, target)) return false;
    if (!im_focus_is_focusable(target)) return false;

    im_node *old = fm->focused;
    if (old == target && fm->state == state) return true;
    if (old && old != target) {
        old->is_focused = false;
        old->focus_state = IM_FOCUS_UNFOCUSED;
        record_focus_ring_damage(fm->tree, old);
    }
    target->is_focused = true;
    target->focus_state = (uint8_t)state;
    fm->focused = target;
    fm->state = state;
    record_focus_ring_damage(fm->tree, target);
    if (old != target) {
        fm->has_xy_history = false;
        fm->xy_last_dir = IM_FOCUS_DIR_NONE;
    }
    if (fm->on_focus_changed) {
        fm->on_focus_changed(old, target, state, fm->on_focus_ctx);
    }
    return true;
}

/* ---- Tab traversal (WinUI TabIndex + Local / Cycle / Once, O(1) stack, unbounded tree size) ---- */

typedef struct tab_key {
    im_node *node;
    int32_t tab_index;
    uint32_t tree_order;
} tab_key;

static bool tab_key_less(tab_key a, tab_key b) {
    if (a.tab_index != b.tab_index) return a.tab_index < b.tab_index;
    return a.tree_order < b.tree_order;
}

/* Find the single entry descendant inside a Once container: first in (tab_index, tree_order)
   when entering forward, or last when entering backward (matching WinUI 3 Once navigation). */
static im_node *find_once_entry(im_node *once_container, bool forward, int32_t *out_tab_index) {
    im_node *best_node = NULL;
    int32_t best_ti = forward ? INT32_MAX : INT32_MIN;
    uint32_t best_seq = 0;
    uint32_t seq = 0;

    for (uint32_t ci = 0; ci < once_container->child_count; ci++) {
        tree_cursor tc;
        cursor_init(&tc, once_container->children[ci]);
        im_node *cur = tc.node;
        while (cur) {
            bool active = (cur->visibility != IM_VIS_COLLAPSED) && cur->is_enabled;
            if (active && cur->is_tab_stop) {
                uint32_t s = seq++;
                bool better = !best_node;
                if (!better) {
                    if (forward) {
                        better = (cur->tab_index < best_ti) || (cur->tab_index == best_ti && s < best_seq);
                    } else {
                        better = (cur->tab_index > best_ti) || (cur->tab_index == best_ti && s > best_seq);
                    }
                }
                if (better) {
                    best_node = cur;
                    best_ti = cur->tab_index;
                    best_seq = s;
                }
            }
            cur = cursor_next(&tc, active);
        }
    }
    if (best_node && out_tab_index) {
        *out_tab_index = best_ti;
    }
    return best_node;
}

typedef struct tab_scan_state {
    bool has_cur;
    tab_key cur_key;
    bool has_first;
    tab_key first_key;
    bool has_last;
    tab_key last_key;
    bool has_next;
    tab_key next_key;
    bool has_prev;
    tab_key prev_key;
} tab_scan_state;

static void tab_scan_emit(tab_scan_state *st, im_node *node, int32_t tab_index, uint32_t seq, bool pass2) {
    tab_key k = { node, tab_index, seq };
    if (!pass2) {
        if (!st->has_first || tab_key_less(k, st->first_key)) {
            st->has_first = true;
            st->first_key = k;
        }
        if (!st->has_last || tab_key_less(st->last_key, k)) {
            st->has_last = true;
            st->last_key = k;
        }
        return;
    }
    if (tab_key_less(st->cur_key, k)) {
        if (!st->has_next || tab_key_less(k, st->next_key)) {
            st->has_next = true;
            st->next_key = k;
        }
    } else if (tab_key_less(k, st->cur_key)) {
        if (!st->has_prev || tab_key_less(st->prev_key, k)) {
            st->has_prev = true;
            st->prev_key = k;
        }
    }
}

static void tab_walk_scope(im_node *scope, const im_node *current, bool forward, tab_scan_state *st, bool pass2) {
    uint32_t seq = 0;
    tree_cursor tc;
    cursor_init(&tc, scope);
    im_node *cur = tc.node;
    while (cur) {
        bool active = (cur->visibility != IM_VIS_COLLAPSED) && cur->is_enabled;
        if (!active) {
            cur = cursor_next(&tc, false);
            continue;
        }
        if (cur->is_tab_stop) {
            uint32_t s = seq++;
            if (!pass2 && cur == current) {
                st->has_cur = true;
                st->cur_key = (tab_key){ cur, cur->tab_index, s };
            }
            tab_scan_emit(st, cur, cur->tab_index, s, pass2);
        }
        if (cur != scope && cur->tab_navigation == IM_TAB_NAV_ONCE) {
            if (current && node_in_subtree(cur, current)) {
                if (current != cur) {
                    int32_t ti = current->tab_index;
                    uint32_t s = seq++;
                    if (!pass2) {
                        st->has_cur = true;
                        st->cur_key = (tab_key){ (im_node *)current, ti, s };
                    }
                    tab_scan_emit(st, (im_node *)current, ti, s, pass2);
                }
            } else {
                int32_t ti = INT32_MAX;
                im_node *entry = find_once_entry(cur, forward, &ti);
                if (entry) {
                    uint32_t s = seq++;
                    tab_scan_emit(st, entry, ti, s, pass2);
                }
            }
            cur = cursor_next(&tc, false);
            continue;
        }
        cur = cursor_next(&tc, true);
    }
}

static im_node *find_nearest_cycle_ancestor(im_node *node) {
    for (im_node *cur = node ? node->parent : NULL; cur != NULL; cur = cur->parent) {
        if (cur->tab_navigation == IM_TAB_NAV_CYCLE) return cur;
    }
    return NULL;
}

im_node *im_focus_move_tab(im_focus_manager *fm, bool forward) {
    if (!fm || !fm->tree || !fm->tree->root) return NULL;
    im_node *scope = fm->tree->root;
    if (fm->focused) {
        im_node *cycle = find_nearest_cycle_ancestor(fm->focused);
        if (cycle) scope = cycle;
    }

    tab_scan_state st;
    st.has_cur = false;
    st.has_first = false;
    st.has_last = false;
    st.has_next = false;
    st.has_prev = false;

    /* Pass 1: locate first, last, and current's (tab_index, tree_order) key. */
    tab_walk_scope(scope, fm->focused, forward, &st, false);
    if (!st.has_first) return NULL;

    im_node *next = NULL;
    if (!st.has_cur) {
        next = forward ? st.first_key.node : st.last_key.node;
    } else {
        /* Pass 2: locate immediate successor and predecessor of cur_key. */
        tab_walk_scope(scope, fm->focused, forward, &st, true);
        if (forward) {
            next = st.has_next ? st.next_key.node : st.first_key.node;
        } else {
            next = st.has_prev ? st.prev_key.node : st.last_key.node;
        }
    }
    if (next && im_focus_set(fm, next, IM_FOCUS_KEYBOARD)) {
        /* If on_focus_changed destroyed or detached next, focus_tree_observer cleared fm->focused. */
        return (fm->focused == next) ? next : NULL;
    }
    return NULL;
}

/* ---- Directional XYFocus arrow navigation (ported from WinUI XYFocusAlgorithms.cpp) ---- */

static bool xy_focus_is_enabled_for(const im_node *node) {
    for (const im_node *cur = node; cur != NULL; cur = cur->parent) {
        if (cur->xy_focus_navigation == IM_XY_FOCUS_ENABLED) return true;
        if (cur->xy_focus_navigation == IM_XY_FOCUS_DISABLED) return false;
    }
    /* WinUI XYFocusKeyboardNavigationMode.Auto defaults to disabled for keyboard arrows
       unless an ancestor explicitly enables it (XYFocusKeyboardNavigationTests.cs:147). */
    return false;
}

static bool is_horizontal_dir(im_focus_dir d) {
    return d == IM_FOCUS_DIR_LEFT || d == IM_FOCUS_DIR_RIGHT;
}

static int64_t i64_abs(int64_t v) { return v < 0 ? -v : v; }
static int64_t i64_min(int64_t a, int64_t b) { return a < b ? a : b; }
static int64_t i64_max(int64_t a, int64_t b) { return a > b ? a : b; }

static bool node_xy_rect(const im_node *node, im_rect *out) {
    if (im_node_transformed_logical_bounds(node, out)) return true;
    if (node->absolute_rect.right > node->absolute_rect.left &&
        node->absolute_rect.bottom > node->absolute_rect.top) {
        *out = node->absolute_rect;
        return true;
    }
    return false;
}

static bool is_in_direction(im_rect src, im_rect cand, im_focus_dir dir) {
    int64_t scx = ((int64_t)src.left + (int64_t)src.right) / 2;
    int64_t scy = ((int64_t)src.top + (int64_t)src.bottom) / 2;
    int64_t ccx = ((int64_t)cand.left + (int64_t)cand.right) / 2;
    int64_t ccy = ((int64_t)cand.top + (int64_t)cand.bottom) / 2;
    switch (dir) {
    case IM_FOCUS_DIR_RIGHT: return cand.left >= src.right || (ccx > scx && cand.right > src.right);
    case IM_FOCUS_DIR_LEFT:  return cand.right <= src.left || (ccx < scx && cand.left < src.left);
    case IM_FOCUS_DIR_DOWN:  return cand.top >= src.bottom || (ccy > scy && cand.bottom > src.bottom);
    case IM_FOCUS_DIR_UP:    return cand.bottom <= src.top || (ccy < scy && cand.top < src.top);
    default: return false;
    }
}

static int64_t primary_gap(im_rect src, im_rect cand, im_focus_dir dir) {
    switch (dir) {
    case IM_FOCUS_DIR_RIGHT: return i64_max(0, (int64_t)cand.left - (int64_t)src.right);
    case IM_FOCUS_DIR_LEFT:  return i64_max(0, (int64_t)src.left - (int64_t)cand.right);
    case IM_FOCUS_DIR_DOWN:  return i64_max(0, (int64_t)cand.top - (int64_t)src.bottom);
    case IM_FOCUS_DIR_UP:    return i64_max(0, (int64_t)src.top - (int64_t)cand.bottom);
    default: return INT64_MAX;
    }
}

static int64_t shadow_overlap(im_rect ref, im_rect cand, im_focus_dir dir) {
    if (is_horizontal_dir(dir)) {
        int64_t top = i64_max((int64_t)ref.top, (int64_t)cand.top);
        int64_t bot = i64_min((int64_t)ref.bottom, (int64_t)cand.bottom);
        return bot > top ? (bot - top) : 0;
    }
    int64_t left = i64_max((int64_t)ref.left, (int64_t)cand.left);
    int64_t right = i64_min((int64_t)ref.right, (int64_t)cand.right);
    return right > left ? (right - left) : 0;
}

static int64_t secondary_center_dist(im_rect ref, im_rect cand, im_focus_dir dir) {
    if (is_horizontal_dir(dir)) {
        int64_t rcy = ((int64_t)ref.top + (int64_t)ref.bottom) / 2;
        int64_t ccy = ((int64_t)cand.top + (int64_t)cand.bottom) / 2;
        return i64_abs(ccy - rcy);
    }
    int64_t rcx = ((int64_t)ref.left + (int64_t)ref.right) / 2;
    int64_t ccx = ((int64_t)cand.left + (int64_t)cand.right) / 2;
    return i64_abs(ccx - rcx);
}

/* WinUI XYFocusAlgorithms::GetScore (XYFocusAlgorithms.cpp:14-85, higher is better):
   - PrimaryAxisDistanceWeight = 15 (doubled to 30 when current shadow >= 25%), unclamped primary distance
   - SecondaryAxisDistanceWeight = 1 (zeroed once current shadow >= 2%)
   - PercentInShadowWeight = 50 (set to 1.0 once current shadow >= 25%)
   - PercentInHistoryShadowWeight = 10000 (computed ONLY after current shadow >= 2%) */
static int64_t xy_compute_score(im_rect src, im_rect hist_ref, im_rect cand, im_focus_dir dir) {
    int64_t pgap_dip = primary_gap(src, cand, dir) >> 12; /* 1/16 DIP units, unclamped */
    int64_t sdist_dip = secondary_center_dist(src, cand, dir) >> 12;

    int64_t src_ext = is_horizontal_dir(dir)
        ? ((int64_t)src.bottom - (int64_t)src.top)
        : ((int64_t)src.right - (int64_t)src.left);
    int64_t hist_ext = is_horizontal_dir(dir)
        ? ((int64_t)hist_ref.bottom - (int64_t)hist_ref.top)
        : ((int64_t)hist_ref.right - (int64_t)hist_ref.left);
    int64_t cand_ext = is_horizontal_dir(dir)
        ? ((int64_t)cand.bottom - (int64_t)cand.top)
        : ((int64_t)cand.right - (int64_t)cand.left);

    int64_t cur_ov = shadow_overlap(src, cand, dir);
    int64_t cur_min = i64_min(src_ext, cand_ext);
    /* Shadow fraction in permille [0..1000]: 2% = 20, 25% = 250. */
    int64_t cur_pct = (cur_min > 0 && cur_ov > 0) ? ((cur_ov * 1000) / cur_min) : 0;
    if (cur_pct > 1000) cur_pct = 1000;

    int64_t hist_pct = 0;
    int64_t primary_weight = 15;
    if (cur_pct >= 20) {
        sdist_dip = 0;
        int64_t hist_ov = shadow_overlap(hist_ref, cand, dir);
        int64_t hist_min = i64_min(hist_ext, cand_ext);
        hist_pct = (hist_min > 0 && hist_ov > 0) ? ((hist_ov * 1000) / hist_min) : 0;
        if (hist_pct > 1000) hist_pct = 1000;
        if (cur_pct >= 250) {
            cur_pct = 1000;
            primary_weight = 30;
        }
    }
    return (hist_pct * 10000) + (cur_pct * 50) - (pgap_dip * primary_weight) - sdist_dip;
}

static im_xy_focus_strategy xy_focus_strategy_for(const im_node *node) {
    for (const im_node *cur = node; cur != NULL; cur = cur->parent) {
        if (cur->xy_focus_strategy == IM_XY_STRATEGY_DISTANCE) return IM_XY_STRATEGY_DISTANCE;
        if (cur->xy_focus_strategy == IM_XY_STRATEGY_PROJECTION) return IM_XY_STRATEGY_PROJECTION;
    }
    return IM_XY_STRATEGY_PROJECTION;
}

static int64_t xy_compute_distance_score(im_rect src, im_rect cand, im_focus_dir dir) {
    int64_t dp = primary_gap(src, cand, dir) >> 10;
    int64_t ds = secondary_center_dist(src, cand, dir) >> 10;
    return -(dp * dp + ds * ds);
}

im_node *im_focus_move_direction(im_focus_manager *fm, im_focus_dir dir) {
    if (!fm || !fm->tree || !fm->tree->root) return NULL;
    if (dir != IM_FOCUS_DIR_UP && dir != IM_FOCUS_DIR_DOWN &&
        dir != IM_FOCUS_DIR_LEFT && dir != IM_FOCUS_DIR_RIGHT) {
        return NULL;
    }
    im_node *cur = fm->focused;
    if (!cur) return NULL;
    if (!xy_focus_is_enabled_for(cur)) return NULL;

    /* Respect RTL horizontal mirroring on the focused node's effective FlowDirection. */
    im_focus_dir eff_dir = dir;
    if (im_node_effective_flow_direction(cur) == IM_FLOW_RTL) {
        if (dir == IM_FOCUS_DIR_LEFT) eff_dir = IM_FOCUS_DIR_RIGHT;
        else if (dir == IM_FOCUS_DIR_RIGHT) eff_dir = IM_FOCUS_DIR_LEFT;
    }

    im_rect src;
    if (!node_xy_rect(cur, &src)) return NULL;

    /* WinUI NavigationHistory: keep the perpendicular projection interval across consecutive same-axis moves. */
    im_rect hist_ref = src;
    if (fm->has_xy_history && is_horizontal_dir(fm->xy_last_dir) == is_horizontal_dir(eff_dir)) {
        if (is_horizontal_dir(eff_dir)) {
            hist_ref.top = fm->xy_history_rect.top;
            hist_ref.bottom = fm->xy_history_rect.bottom;
        } else {
            hist_ref.left = fm->xy_history_rect.left;
            hist_ref.right = fm->xy_history_rect.right;
        }
    }

    im_xy_focus_strategy strategy = xy_focus_strategy_for(cur);
    im_node *best_node = NULL;
    im_rect best_rect = { 0, 0, 0, 0 };
    int64_t best_score = INT64_MIN;

    tree_cursor xyc;
    cursor_init(&xyc, fm->tree->root);
    im_node *walk = xyc.node;
    while (walk) {
        bool active = (walk->visibility != IM_VIS_COLLAPSED) && walk->is_enabled;
        if (!active) {
            walk = cursor_next(&xyc, false);
            continue;
        }
        if (walk != cur && walk->is_tab_stop && xy_focus_is_enabled_for(walk)) {
            im_rect cr;
            if (node_xy_rect(walk, &cr) && is_in_direction(src, cr, eff_dir)) {
                int64_t sc = (strategy == IM_XY_STRATEGY_DISTANCE)
                    ? xy_compute_distance_score(src, cr, eff_dir)
                    : xy_compute_score(src, hist_ref, cr, eff_dir);
                if (!best_node || sc > best_score) {
                    best_node = walk;
                    best_rect = cr;
                    best_score = sc;
                }
            }
        }
        walk = cursor_next(&xyc, true);
    }

    if (!best_node) return NULL;

    /* Update history rect by perpendicular intersection with best_rect (WinUI UpdateHistory):
       if the intersection is empty, reset history to best_rect. */
    im_rect new_hist = best_rect;
    if (is_horizontal_dir(eff_dir)) {
        im_fixed t = hist_ref.top > best_rect.top ? hist_ref.top : best_rect.top;
        im_fixed b = hist_ref.bottom < best_rect.bottom ? hist_ref.bottom : best_rect.bottom;
        if (b > t) {
            new_hist.top = t;
            new_hist.bottom = b;
        }
    } else {
        im_fixed l = hist_ref.left > best_rect.left ? hist_ref.left : best_rect.left;
        im_fixed r = hist_ref.right < best_rect.right ? hist_ref.right : best_rect.right;
        if (r > l) {
            new_hist.left = l;
            new_hist.right = r;
        }
    }

    if (!im_focus_set(fm, best_node, IM_FOCUS_KEYBOARD)) return NULL;
    if (fm->focused != best_node) return NULL;
    fm->has_xy_history = true;
    fm->xy_history_rect = new_hist;
    fm->xy_last_dir = eff_dir;
    return best_node;
}

/* ---- AccessKey activation (Alt mode + multi-char UTF-8 keys per AccessKey.cpp) ---- */

void im_focus_set_access_key_mode(im_focus_manager *fm, bool active) {
    if (!fm) return;
    fm->access_key_mode = active;
    fm->access_key_len = 0;
    for (size_t i = 0; i < sizeof(fm->access_key_buf); i++) fm->access_key_buf[i] = '\0';
}

void im_focus_set_turkic_casing(im_focus_manager *fm, bool turkic) {
    if (!fm) return;
    fm->turkic_casefold = turkic;
}

static im_node *focus_activate_access_key_impl(im_focus_manager *fm, const char *key, bool turkic) {
    if (!fm || !fm->tree || !fm->tree->root || !key || !key[0]) return NULL;
    tree_cursor akc;
    cursor_init(&akc, fm->tree->root);
    im_node *walk = akc.node;
    while (walk) {
        bool active = (walk->visibility != IM_VIS_COLLAPSED) && walk->is_enabled;
        if (!active) {
            walk = cursor_next(&akc, false);
            continue;
        }
        if (walk->access_key[0] != '\0' && str_ieq(walk->access_key, key, turkic)) {
            im_focus_set_access_key_mode(fm, false);
            if (im_focus_is_focusable(walk)) {
                im_focus_set(fm, walk, IM_FOCUS_KEYBOARD);
                return (fm->focused == walk) ? walk : NULL;
            }
            return walk;
        }
        walk = cursor_next(&akc, true);
    }
    return NULL;
}

im_node *im_focus_activate_access_key(im_focus_manager *fm, const char *key) {
    if (!fm) return NULL;
    return focus_activate_access_key_impl(fm, key, fm->turkic_casefold);
}

im_node *im_focus_activate_access_key_cp_with_casing(im_focus_manager *fm, uint32_t codepoint, bool turkic) {
    if (!fm || codepoint < 0x20u || codepoint == 0x7Fu || codepoint > 0x10FFFFu) return NULL;
    char enc[5] = { 0 };
    size_t n = utf8_encode_cp(codepoint, enc);
    if (n == 0u) return NULL;
    enc[n] = '\0';
    return focus_activate_access_key_impl(fm, enc, turkic);
}

im_node *im_focus_activate_access_key_cp(im_focus_manager *fm, uint32_t codepoint) {
    if (!fm) return NULL;
    return im_focus_activate_access_key_cp_with_casing(fm, codepoint, fm->turkic_casefold);
}

im_node *im_focus_feed_access_key_with_casing(im_focus_manager *fm, uint32_t codepoint, bool turkic) {
    if (!fm || !fm->access_key_mode || !fm->tree || !fm->tree->root) return NULL;
    if (codepoint < 0x20u || codepoint == 0x7Fu || codepoint > 0x10FFFFu) {
        im_focus_set_access_key_mode(fm, false);
        return NULL;
    }
    char enc[4];
    size_t enc_len = utf8_encode_cp(codepoint, enc);
    if (enc_len == 0u || fm->access_key_len + enc_len >= sizeof(fm->access_key_buf)) {
        im_focus_set_access_key_mode(fm, false);
        return NULL;
    }
    for (size_t i = 0; i < enc_len; i++) {
        fm->access_key_buf[fm->access_key_len++] = enc[i];
    }
    fm->access_key_buf[fm->access_key_len] = '\0';

    im_node *exact = NULL;
    bool has_longer_prefix = false;
    tree_cursor akc;
    cursor_init(&akc, fm->tree->root);
    im_node *walk = akc.node;
    while (walk) {
        bool active = (walk->visibility != IM_VIS_COLLAPSED) && walk->is_enabled;
        if (!active) {
            walk = cursor_next(&akc, false);
            continue;
        }
        if (walk->access_key[0] != '\0') {
            if (str_ieq(walk->access_key, fm->access_key_buf, turkic)) {
                if (!exact) exact = walk;
            } else if (str_iprefix(fm->access_key_buf, walk->access_key, turkic)) {
                has_longer_prefix = true;
            }
        }
        walk = cursor_next(&akc, true);
    }
    if (exact) {
        im_focus_set_access_key_mode(fm, false);
        if (im_focus_is_focusable(exact)) {
            im_focus_set(fm, exact, IM_FOCUS_KEYBOARD);
            return (fm->focused == exact) ? exact : NULL;
        }
        return exact;
    }
    if (!has_longer_prefix) {
        im_focus_set_access_key_mode(fm, false);
    }
    return NULL;
}

im_node *im_focus_feed_access_key(im_focus_manager *fm, uint32_t codepoint) {
    if (!fm) return NULL;
    return im_focus_feed_access_key_with_casing(fm, codepoint, fm->turkic_casefold);
}
