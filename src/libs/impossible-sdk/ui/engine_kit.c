/* Impossible UI: kit engine adapter implementing ui/engine.h over tree, resources,
   states, template_data, focus, input, and host. Portable: zero OS calls, zero floats, zero libc. */
#include "engine.h"
#include "focus.h"
#include "host.h"
#include "input.h"
#include "path.h"
#include "resources.h"
#include "states.h"
#include "template_data.h"
#include "text.h"
#include "tree.h"

_Static_assert(sizeof(im_state_machine) <= sizeof(im_engine_state),
               "im_engine_state storage too small for kit im_state_machine");
_Static_assert(_Alignof(im_state_machine) <= _Alignof(im_engine_state),
               "im_engine_state alignment insufficient for kit im_state_machine");
_Static_assert((int)IM_ENGINE_TEMPLATE_BUTTON == (int)IM_TEMPLATE_BUTTON, "template id mismatch: BUTTON");
_Static_assert((int)IM_ENGINE_TEMPLATE_BUTTON_ACCENT == (int)IM_TEMPLATE_BUTTON_ACCENT, "template id mismatch: BUTTON_ACCENT");
_Static_assert((int)IM_ENGINE_TEMPLATE_BUTTON_SUBTLE == (int)IM_TEMPLATE_BUTTON_SUBTLE, "template id mismatch: BUTTON_SUBTLE");
_Static_assert((int)IM_ENGINE_TEMPLATE_TOGGLE_SWITCH == (int)IM_TEMPLATE_TOGGLE_SWITCH, "template id mismatch: TOGGLE_SWITCH");
_Static_assert((int)IM_ENGINE_TEMPLATE_TEXT_BOX == (int)IM_TEMPLATE_TEXT_BOX, "template id mismatch: TEXT_BOX");
_Static_assert((int)IM_ENGINE_TEMPLATE_LIST_VIEW == (int)IM_TEMPLATE_LIST_VIEW, "template id mismatch: LIST_VIEW");
_Static_assert((int)IM_ENGINE_TEMPLATE_LIST_VIEW_ITEM == (int)IM_TEMPLATE_LIST_VIEW_ITEM, "template id mismatch: LIST_VIEW_ITEM");
_Static_assert((int)IM_ENGINE_TEMPLATE_LIST_VIEW_ITEM_EXPANDED == (int)IM_TEMPLATE_LIST_VIEW_ITEM_EXPANDED, "template id mismatch: LIST_VIEW_ITEM_EXPANDED");
_Static_assert((int)IM_ENGINE_TEMPLATE_TOOL_TIP == (int)IM_TEMPLATE_TOOL_TIP, "template id mismatch: TOOL_TIP");
_Static_assert((int)IM_ENGINE_TEMPLATE_TITLE_BAR == (int)IM_TEMPLATE_TITLE_BAR, "template id mismatch: TITLE_BAR");
_Static_assert((int)IM_ENGINE_TEMPLATE_MENU_ITEM == (int)IM_TEMPLATE_MENU_ITEM, "template id mismatch: MENU_ITEM");
_Static_assert((int)IM_ENGINE_TEMPLATE_MENU_TOGGLE == (int)IM_TEMPLATE_MENU_TOGGLE, "template id mismatch: MENU_TOGGLE");
_Static_assert((int)IM_ENGINE_TEMPLATE_MENU_SUB_ITEM == (int)IM_TEMPLATE_MENU_SUB_ITEM, "template id mismatch: MENU_SUB_ITEM");
_Static_assert((int)IM_ENGINE_TEMPLATE_MENU_SPLIT == (int)IM_TEMPLATE_MENU_SPLIT, "template id mismatch: MENU_SPLIT");
_Static_assert((int)IM_ENGINE_TEMPLATE_MENU_SEPARATOR == (int)IM_TEMPLATE_MENU_SEPARATOR, "template id mismatch: MENU_SEPARATOR");
_Static_assert((int)IM_ENGINE_TEMPLATE_MENU_PRESENTER == (int)IM_TEMPLATE_MENU_PRESENTER, "template id mismatch: MENU_PRESENTER");
_Static_assert((int)IM_ENGINE_TEMPLATE_MENU_RADIO == (int)IM_TEMPLATE_MENU_RADIO, "template id mismatch: MENU_RADIO");
_Static_assert((int)IM_ENGINE_TEMPLATE_CONTENT_DIALOG == (int)IM_TEMPLATE_CONTENT_DIALOG, "template id mismatch: CONTENT_DIALOG");

static void kit_bytes_copy(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    for (size_t i = 0u; i < n; i++) d[i] = s[i];
}

static void kit_sm_load(im_state_machine *out, const im_engine_state *sm) {
    kit_bytes_copy(out, sm->opaque, sizeof(*out));
}

static void kit_sm_store(im_engine_state *sm, const im_state_machine *in) {
    kit_bytes_copy(sm->opaque, in, sizeof(*in));
}

static bool eng_streq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (*a != *b) return false;
        a++;
        b++;
    }
    return *a == *b;
}

bool im_engine_state_validate(size_t storage_bytes, size_t storage_align) {
    if (storage_align == 0u || (storage_align & (storage_align - 1u)) != 0u) return false;
    return storage_bytes >= sizeof(im_state_machine) && storage_align >= _Alignof(im_state_machine);
}

void im_engine_node_configure_focusable(im_node *node, bool is_tab_stop, bool use_system_focus_visuals) {
    if (!node) return;
    node->is_tab_stop = is_tab_stop;
    node->use_system_focus_visuals = use_system_focus_visuals;
}

void im_engine_node_set_enabled(im_node *node, bool enabled) {
    if (!node) return;
    node->is_enabled = enabled;
}

bool im_engine_node_is_effectively_enabled(const im_node *node) {
    return im_node_is_effectively_enabled(node);
}

bool im_engine_node_shows_focus_visual(const im_node *node) {
    return node != NULL && node->focus_state == IM_FOCUS_KEYBOARD && node->use_system_focus_visuals;
}

bool im_engine_node_is_rtl(const im_node *node) {
    return node != NULL && im_node_effective_flow_direction(node) == IM_FLOW_RTL;
}

bool im_engine_focus_set(im_focus_manager *focus, im_node *node, im_focus_state state) {
    if (!focus) return false;
    return im_focus_set(focus, node, state);
}

bool im_engine_input_draw_focus_visual(im_surface *surface, const im_node *node) {
    if (!surface || !node) return false;
    return im_input_draw_focus_visual(surface, node);
}

bool im_engine_input_draw_focus_visual_rect(im_surface *surface, const im_node *node, im_rect logical_rect) {
    if (!surface || !node) return false;
    im_node row_node = *node;
    row_node.absolute_rect = logical_rect;
    row_node.parent = NULL;
    row_node.has_render_transform = false;
    return im_input_draw_focus_visual(surface, &row_node);
}

/* Draw the shared keyboard focus visual for a virtual button. */
bool im_engine_input_draw_button_focus(im_surface *surface, im_rect logical_rect) {
    im_node button = {.kind = IM_ELEM_BUTTON, .visibility = IM_VIS_VISIBLE,
                      .focus_state = IM_FOCUS_KEYBOARD, .absolute_rect = logical_rect};
    im_node_init_focus_visual(&button);
    return im_input_draw_focus_visual(surface, &button);
}

void im_engine_resources_resolve_value(const im_node *node, const im_palette *window_palette,
                                       enum im_value_id id, im_fixed out[4]) {
    if (!out) return;
    im_resources_resolve_value(node, window_palette, id, out);
}

void im_engine_states_init(im_engine_state *sm, im_engine_template_id id, const im_palette *palette) {
    if (!sm) return;
    im_state_machine local;
    im_states_init(&local, (im_template_id)id, palette);
    kit_sm_store(sm, &local);
}

void im_engine_states_set_resource_context(im_engine_state *sm, const im_node *node,
                                           const im_palette *window_palette) {
    if (!sm) return;
    im_state_machine local;
    kit_sm_load(&local, sm);
    im_states_set_resource_context(&local, node, window_palette);
    kit_sm_store(sm, &local);
}

void im_engine_states_set_reduced_motion(im_engine_state *sm, bool reduced_motion, uint32_t now_ms) {
    if (!sm) return;
    im_state_machine local;
    kit_sm_load(&local, sm);
    im_states_set_reduced_motion(&local, reduced_motion, now_ms);
    kit_sm_store(sm, &local);
}

bool im_engine_states_go_to(im_engine_state *sm, const char *state_name, uint32_t now_ms) {
    if (!sm || !state_name) return false;
    im_state_machine local;
    kit_sm_load(&local, sm);
    bool ch = im_states_go_to(&local, state_name, now_ms);
    kit_sm_store(sm, &local);
    return ch;
}

bool im_engine_states_is_animating(const im_engine_state *sm, uint32_t now_ms) {
    if (!sm) return false;
    im_state_machine local;
    kit_sm_load(&local, sm);
    return im_states_is_animating(&local, now_ms);
}

bool im_engine_states_refresh_theme(im_engine_state *sm, const im_palette *window_palette, uint32_t now_ms) {
    if (!sm) return false;
    im_state_machine local;
    kit_sm_load(&local, sm);
    bool ch = im_states_refresh_theme(&local, window_palette, now_ms);
    kit_sm_store(sm, &local);
    return ch;
}

uint32_t im_engine_states_sample_color(const im_engine_state *sm, const char *target,
                                       const char *property, uint32_t now_ms, uint32_t fallback_argb) {
    if (!sm) return fallback_argb;
    im_state_machine local;
    kit_sm_load(&local, sm);
    return im_states_sample_color(&local, target, property, now_ms, fallback_argb);
}

im_fixed im_engine_states_sample_fixed(const im_engine_state *sm, const char *target,
                                       const char *property, uint32_t now_ms, im_fixed fallback_val) {
    if (!sm) return fallback_val;
    im_state_machine local;
    kit_sm_load(&local, sm);
    return im_states_sample_fixed(&local, target, property, now_ms, fallback_val);
}

bool im_engine_states_set_binding_fixed(im_engine_state *sm, const char *name, im_fixed value) {
    if (!sm || !name) return false;
    im_state_machine local;
    kit_sm_load(&local, sm);
    im_template_value v = {0};
    v.kind = IM_TVAL_FIXED;
    v.a = value;
    bool ok = im_states_set_binding(&local, name, v);
    kit_sm_store(sm, &local);
    return ok;
}

bool im_engine_states_palette(const im_engine_state *sm, im_palette *out_palette) {
    if (!sm || !out_palette) return false;
    im_state_machine local;
    kit_sm_load(&local, sm);
    if (!local.tmpl) return false;
    *out_palette = local.palette;
    return true;
}

void im_engine_states_draw_button(const im_engine_state *sm, im_surface *surface,
                                  im_rect bounds, uint32_t now_ms) {
    if (!sm || !surface) return;
    im_state_machine local;
    kit_sm_load(&local, sm);
    im_states_draw_button(&local, surface, bounds, now_ms);
}

bool im_engine_template_resolve_nested(im_engine_template_id id, const char *element_name,
                                       const char *prop_name, im_engine_template_id *out_nested_id) {
    if (!element_name || !prop_name || (int)id < 0 || (int)id >= (int)IM_TEMPLATE_COUNT) return false;
    const im_template *tmpl = &im_templates[(int)id];
    for (uint32_t i = 0u; i < tmpl->elem_count; i++) {
        const im_template_element *el = &im_template_elements[tmpl->elem_start + i];
        if (!eng_streq(el->name, element_name)) continue;
        for (uint32_t p = 0u; p < el->prop_count; p++) {
            const im_template_prop *pr = &im_template_props[el->prop_start + p];
            if (!eng_streq(pr->name, prop_name)) continue;
            if (pr->value.kind != IM_TVAL_NESTED_TEMPLATE) return false;
            if (pr->value.a < 0 || pr->value.a >= (int32_t)IM_TEMPLATE_COUNT) return false;
            if (out_nested_id) *out_nested_id = (im_engine_template_id)pr->value.a;
            return true;
        }
    }
    return false;
}

im_host_result im_engine_host_clipboard_get_utf8(const im_host *host, char *buf, size_t cap, size_t *out_len) {
    return im_host_clipboard_get_utf8(host, buf, cap, out_len);
}

im_host_result im_engine_host_clipboard_set_utf8(const im_host *host, const char *utf8, size_t len) {
    return im_host_clipboard_set_utf8(host, utf8, len);
}

im_host_result im_engine_host_caret_blink_ms(const im_host *host, uint32_t *out_ms) {
    if (!host || !out_ms) return IM_HOST_INVALID;
    return im_host_caret_blink_ms(host, out_ms);
}

/* Kit tree-binding helpers kept out of ui/text.c and ui/path.c so those portable
   rendering translation units link cleanly against any replacement host engine. */
im_text_style im_text_style_for_node(const im_text_style *base, const struct im_node *node) {
    im_text_style out = {0};
    if (!base) return out;
    out = *base;
    if (!node) return out;
    im_fixed eff = im_node_effective_font_size(node);
    if (eff > 0) {
        if (base->line_height > 0 && node->font_size > 0 && eff != node->font_size) {
            int64_t lh = ((int64_t)base->line_height * (int64_t)eff + (int64_t)node->font_size / 2) / (int64_t)node->font_size;
            if (lh > INT32_MAX) lh = INT32_MAX;
            if (lh < 1) lh = 1;
            out.line_height = (im_fixed)lh;
        }
        out.font_size = eff;
    }
    return out;
}

static bool text_node_measure(im_allocator alloc, const struct im_node *node, im_fixed max_width,
                              bool wrap, im_fixed *out_width, im_fixed *out_height) {
    if (!node || !node->text_font || !node->text_utf8 || node->text_len == 0u) return false;
    bool rtl = (im_node_effective_flow_direction(node) == IM_FLOW_RTL);
    im_text_style base_ts = {
        .font = node->text_font,
        .font_size = (node->font_size > 0) ? node->font_size : (14 * IM_ONE),
        .line_height = 0,
        .max_width = wrap ? max_width : 0,
        .align = rtl ? IM_TEXT_ALIGN_RIGHT : IM_TEXT_ALIGN_LEFT,
        .wrap = wrap ? IM_TEXT_WRAP : IM_TEXT_NO_WRAP,
        .color = 0xFFFFFFFFu,
        .kerning = true,
        .base_dir = rtl ? IM_BIDI_BASE_RTL : IM_BIDI_BASE_LTR,
    };
    im_text_style ts = im_text_style_for_node(&base_ts, node);
    return im_text_layout_measure(alloc, node->text_utf8, node->text_len, &ts, out_width, out_height);
}

void im_node_set_text(struct im_node *node, const im_font *font, const char *utf8, size_t len) {
    if (!node) return;
    node->text_font = font;
    node->text_utf8 = utf8;
    node->text_len = len;
    node->text_measure = (font && utf8 && len > 0u) ? text_node_measure : NULL;
    im_tree_invalidate_measure(node);
    im_tree_invalidate_paint(node);
}

void im_node_set_path_intrinsic_bounds(struct im_node *node, const im_path_seg *segs,
                                       uint32_t start, uint32_t count) {
    if (!node) return;
    im_fixed nw = 0, nh = 0;
    if (segs && count > 0u) {
        im_path_data pd = { segs + start, count, (im_fill_rule)node->path_fill_rule };
        im_rect pb;
        if (im_path_bounds(&pd, &pb)) {
            int64_t half_st = (node->path_eff_has_stroke && node->path_eff_stroke_thickness > 0)
                ? ((int64_t)node->path_eff_stroke_thickness / 2) : 0;
            int64_t dw = 0, dh = 0;
            if (node->path_stretch == 0) {
                dw = (int64_t)pb.right + half_st;
                dh = (int64_t)pb.bottom + half_st;
            } else {
                dw = ((int64_t)pb.right - (int64_t)pb.left) + half_st * 2;
                dh = ((int64_t)pb.bottom - (int64_t)pb.top) + half_st * 2;
            }
            if (dw > 0) nw = (dw > INT32_MAX) ? INT32_MAX : (im_fixed)dw;
            if (dh > 0) nh = (dh > INT32_MAX) ? INT32_MAX : (im_fixed)dh;
        }
    }
    if (node->intrinsic_width != nw || node->intrinsic_height != nh) {
        node->intrinsic_width = nw;
        node->intrinsic_height = nh;
        im_tree_invalidate_measure(node);
    }
}
