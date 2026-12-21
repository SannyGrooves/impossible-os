/* Independent, portable second host engine implementing ui/engine.h with ZERO kit engine linkage.
   Zero OS calls, zero floating point, zero libc. Compiled with the exact same portable rules as ui/. */
#include "engine.h"
#include "accent.h"
#include "engine_alt_test.h"

static bool alt_streq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (*a != *b) return false;
        a++;
        b++;
    }
    return *a == *b;
}

static void alt_zero(void *p, size_t n) {
    uint8_t *b = (uint8_t *)p;
    for (size_t i = 0u; i < n; i++) b[i] = 0u;
}

static void alt_copy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0u; i < n; i++) d[i] = s[i];
}

struct im_node {
    struct im_node *parent;
    bool is_enabled;
    bool is_tab_stop;
    bool use_system_focus_visuals;
    im_focus_state focus_state;
    bool rtl;
    im_rect logical_rect;
    bool has_theme_override;
    enum im_theme theme_override;
    bool has_corner_override;
    im_fixed corner_override;
};

struct im_focus_manager {
    im_node *focused;
};

#define ALT_CLIP_CAP 4096u

struct im_host {
    char clip[ALT_CLIP_CAP];
    size_t clip_len;
    bool fail_get;
    bool fail_set;
    bool bogus_len;
    uint32_t caret_blink_ms;
};

typedef struct alt_state_machine {
    uint32_t magic;
    im_engine_template_id tmpl_id;
    im_palette palette;
    const im_node *res_node;
    bool has_window_palette;
    im_palette window_palette;
    bool reduced_motion;

    uint8_t common;     /* 0=Normal, 1=PointerOver, 2=Pressed, 3=Disabled, 4=Focused, 5=Selected, 6=PointerOverSelected */
    uint8_t toggle;     /* 0=Off, 1=On, 2=Dragging */
    bool on_content;
    bool multi_select;
    bool disabled_row;
    bool placeholder_row;
    bool delete_visible;

    im_fixed binding_knob_x;
    bool anim_active;
    uint32_t anim_start_ms;
    uint32_t anim_duration_ms;
    im_fixed anim_from_x;
    im_fixed anim_to_x;
} alt_state_machine;

#define ALT_SM_MAGIC 0x414C5431u

_Static_assert(sizeof(alt_state_machine) <= sizeof(im_engine_state),
               "im_engine_state storage too small for alt_state_machine");
_Static_assert(_Alignof(alt_state_machine) <= _Alignof(im_engine_state),
               "im_engine_state alignment insufficient for alt_state_machine");

static void alt_sm_load(alt_state_machine *out, const im_engine_state *sm) {
    alt_copy(out, sm->opaque, sizeof(*out));
}

static void alt_sm_store(im_engine_state *sm, const alt_state_machine *in) {
    alt_copy(sm->opaque, in, sizeof(*in));
}

static im_palette alt_effective_palette(const im_node *node, const im_palette *base) {
    im_palette out = base ? *base : (im_palette){ .theme = IM_DARK };
    const im_node *cur = node;
    while (cur) {
        if (cur->has_theme_override) {
            uint32_t acc = out.slot[0] ? out.slot[0] : 0xFF0078D4u;
            out.theme = cur->theme_override;
            im_accent_fill_palette(&out, acc);
            break;
        }
        cur = cur->parent;
    }
    return out;
}

bool im_engine_state_validate(size_t storage_bytes, size_t storage_align) {
    if (storage_align == 0u || (storage_align & (storage_align - 1u)) != 0u) return false;
    return storage_bytes >= sizeof(alt_state_machine) && storage_align >= _Alignof(alt_state_machine);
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
    if (!node) return false;
    const im_node *cur = node;
    while (cur) {
        if (!cur->is_enabled) return false;
        cur = cur->parent;
    }
    return true;
}

bool im_engine_node_shows_focus_visual(const im_node *node) {
#ifdef ALT_ENGINE_PLANT_BAD_STATE
    (void)node;
    return false;
#else
    return node != NULL && node->focus_state == IM_FOCUS_KEYBOARD && node->use_system_focus_visuals;
#endif
}

bool im_engine_node_is_rtl(const im_node *node) {
    const im_node *cur = node;
    while (cur) {
        if (cur->rtl) return true;
        cur = cur->parent;
    }
    return false;
}

bool im_engine_focus_set(im_focus_manager *focus, im_node *node, im_focus_state state) {
    if (!focus) return false;
    if (node && (!node->is_tab_stop || !im_engine_node_is_effectively_enabled(node))) {
        return false;
    }
    if (focus->focused && focus->focused != node) {
        focus->focused->focus_state = IM_FOCUS_UNFOCUSED;
    }
    focus->focused = node;
    if (node) {
        node->focus_state = state;
    }
    return true;
}

static bool alt_draw_focus_rect(im_surface *surface, im_rect logical_rect) {
    if (!surface || !surface->pixels) return false;
    im_fixed s = (surface->scale > 0) ? surface->scale : IM_ONE;
    im_rect dev = {
        (im_fixed)(((int64_t)logical_rect.left * s + IM_ONE / 2) >> 16),
        (im_fixed)(((int64_t)logical_rect.top * s + IM_ONE / 2) >> 16),
        (im_fixed)(((int64_t)logical_rect.right * s + IM_ONE / 2) >> 16),
        (im_fixed)(((int64_t)logical_rect.bottom * s + IM_ONE / 2) >> 16)
    };
    im_radii r = { 4 * s, 4 * s, 4 * s, 4 * s };
    uint32_t outer = (surface->palette.theme == IM_LIGHT) ? 0xE4000000u : 0xFFFFFFFFu;
    im_stroke_argb(surface, dev, r, 2 * s, outer);
    return true;
}

bool im_engine_input_draw_focus_visual(im_surface *surface, const im_node *node) {
    if (!surface || !node) return false;
    return alt_draw_focus_rect(surface, node->logical_rect);
}

bool im_engine_input_draw_focus_visual_rect(im_surface *surface, const im_node *node, im_rect logical_rect) {
    if (!surface || !node) return false;
    return alt_draw_focus_rect(surface, logical_rect);
}

/* Draw the shared keyboard focus visual for a virtual button. */
bool im_engine_input_draw_button_focus(im_surface *surface, im_rect logical_rect) {
    return surface && alt_draw_focus_rect(surface, logical_rect);
}

void im_engine_resources_resolve_value(const im_node *node, const im_palette *window_palette,
                                       enum im_value_id id, im_fixed out[4]) {
    if (!out) return;
    im_palette pal = alt_effective_palette(node, window_palette);
    const im_fixed *vals = im_value(&pal, id);
    for (int i = 0; i < 4; i++) out[i] = vals[i];
    if (id == IM_VALUE_ControlCornerRadius && node && node->has_corner_override) {
        for (int i = 0; i < 4; i++) out[i] = node->corner_override;
    }
}

void im_engine_states_init(im_engine_state *sm, im_engine_template_id id, const im_palette *palette) {
    if (!sm) return;
    alt_state_machine a;
    alt_zero(&a, sizeof(a));
    a.magic = ALT_SM_MAGIC;
    a.tmpl_id = id;
    if (palette) {
        a.palette = *palette;
    } else {
        a.palette.theme = IM_DARK;
        im_accent_fill_palette(&a.palette, 0xFF0078D4u);
    }
    a.anim_duration_ms = 100u;
    alt_sm_store(sm, &a);
}

void im_engine_states_set_resource_context(im_engine_state *sm, const im_node *node,
                                           const im_palette *window_palette) {
    if (!sm) return;
    alt_state_machine a;
    alt_sm_load(&a, sm);
    if (a.magic != ALT_SM_MAGIC) return;
    a.res_node = node;
    if (window_palette) {
        a.has_window_palette = true;
        a.window_palette = *window_palette;
    }
    a.palette = alt_effective_palette(node, a.has_window_palette ? &a.window_palette : &a.palette);
    alt_sm_store(sm, &a);
}

void im_engine_states_set_reduced_motion(im_engine_state *sm, bool reduced_motion, uint32_t now_ms) {
    (void)now_ms;
    if (!sm) return;
    alt_state_machine a;
    alt_sm_load(&a, sm);
    if (a.magic != ALT_SM_MAGIC) return;
    a.reduced_motion = reduced_motion;
    if (reduced_motion) a.anim_active = false;
    alt_sm_store(sm, &a);
}

bool im_engine_states_go_to(im_engine_state *sm, const char *state_name, uint32_t now_ms) {
    if (!sm || !state_name) return false;
    alt_state_machine a;
    alt_sm_load(&a, sm);
    if (a.magic != ALT_SM_MAGIC) return false;

    bool ch = false;
    if (alt_streq(state_name, "Normal")) {
        ch = (a.common != 0u);
        a.common = 0u;
    } else if (alt_streq(state_name, "PointerOver")) {
        ch = (a.common != 1u);
        a.common = 1u;
    } else if (alt_streq(state_name, "Pressed")) {
        ch = (a.common != 2u);
        a.common = 2u;
    } else if (alt_streq(state_name, "Disabled")) {
        ch = (a.common != 3u);
        a.common = 3u;
        a.disabled_row = true;
    } else if (alt_streq(state_name, "Enabled")) {
        ch = a.disabled_row;
        a.disabled_row = false;
    } else if (alt_streq(state_name, "Focused")) {
        ch = (a.common != 4u);
        a.common = 4u;
    } else if (alt_streq(state_name, "Selected")) {
        ch = (a.common != 5u);
        a.common = 5u;
    } else if (alt_streq(state_name, "PointerOverSelected") || alt_streq(state_name, "PressedSelected")) {
        ch = (a.common != 6u);
        a.common = 6u;
    } else if (alt_streq(state_name, "Off") || alt_streq(state_name, "On") || alt_streq(state_name, "Dragging")) {
        uint8_t next = alt_streq(state_name, "On") ? 1u : (alt_streq(state_name, "Dragging") ? 2u : 0u);
        ch = (a.toggle != next);
        if (ch && next != 2u && !a.reduced_motion && now_ms > 0u) {
            a.anim_active = true;
            a.anim_start_ms = now_ms;
            a.anim_from_x = (a.toggle == 1u) ? (20 * IM_ONE) : ((a.toggle == 2u) ? a.binding_knob_x : 0);
            a.anim_to_x = (next == 1u) ? (20 * IM_ONE) : 0;
        } else if (next == 2u || a.reduced_motion) {
            a.anim_active = false;
        }
        a.toggle = next;
    } else if (alt_streq(state_name, "OnContent")) {
#ifdef ALT_ENGINE_PLANT_BAD_CONTENT
        ch = false;
#else
        ch = !a.on_content;
        a.on_content = true;
#endif
    } else if (alt_streq(state_name, "OffContent")) {
#ifdef ALT_ENGINE_PLANT_BAD_CONTENT
        ch = false;
#else
        ch = a.on_content;
        a.on_content = false;
#endif
    } else if (alt_streq(state_name, "MultiSelectEnabled")) {
#ifdef ALT_ENGINE_PLANT_BAD_CONTENT
        ch = false;
#else
        ch = !a.multi_select;
        a.multi_select = true;
#endif
    } else if (alt_streq(state_name, "MultiSelectDisabled")) {
#ifdef ALT_ENGINE_PLANT_BAD_CONTENT
        ch = false;
#else
        ch = a.multi_select;
        a.multi_select = false;
#endif
    } else if (alt_streq(state_name, "ButtonVisible")) {
        ch = !a.delete_visible;
        a.delete_visible = true;
    } else if (alt_streq(state_name, "ButtonCollapsed")) {
        ch = a.delete_visible;
        a.delete_visible = false;
    } else if (alt_streq(state_name, "DataPlaceholder")) {
#ifdef ALT_ENGINE_PLANT_BAD_CONTENT
        ch = false;
#else
        ch = !a.placeholder_row;
        a.placeholder_row = true;
#endif
    } else if (alt_streq(state_name, "DataAvailable")) {
#ifdef ALT_ENGINE_PLANT_BAD_CONTENT
        ch = false;
#else
        ch = a.placeholder_row;
        a.placeholder_row = false;
#endif
    }
    alt_sm_store(sm, &a);
    return ch;
}

bool im_engine_states_is_animating(const im_engine_state *sm, uint32_t now_ms) {
    if (!sm) return false;
    alt_state_machine a;
    alt_sm_load(&a, sm);
    if (a.magic != ALT_SM_MAGIC || !a.anim_active || a.reduced_motion) return false;
    uint32_t elapsed = now_ms - a.anim_start_ms;
    return elapsed < a.anim_duration_ms;
}

bool im_engine_states_refresh_theme(im_engine_state *sm, const im_palette *window_palette, uint32_t now_ms) {
    (void)now_ms;
    if (!sm) return false;
    alt_state_machine a;
    alt_sm_load(&a, sm);
    if (a.magic != ALT_SM_MAGIC) return false;
    if (window_palette) {
        a.has_window_palette = true;
        a.window_palette = *window_palette;
    }
    im_palette next = alt_effective_palette(a.res_node, a.has_window_palette ? &a.window_palette : &a.palette);
    bool ch = (next.theme != a.palette.theme) || (next.slot[0] != a.palette.slot[0]);
    a.palette = next;
    alt_sm_store(sm, &a);
    return ch;
}

uint32_t im_engine_states_sample_color(const im_engine_state *sm, const char *target,
                                       const char *property, uint32_t now_ms, uint32_t fallback_argb) {
    (void)now_ms;
    if (!sm || !target || !property) return fallback_argb;
    alt_state_machine a;
    alt_sm_load(&a, sm);
    if (a.magic != ALT_SM_MAGIC) return fallback_argb;
    const im_palette *p = &a.palette;

    if (alt_streq(target, "ContentPresenter") && alt_streq(property, "Foreground")) {
        if (a.common == 3u || a.disabled_row || a.placeholder_row) return im_brush_over(p, IM_BRUSH_TextFillColorDisabled, 0, IM_ONE, IM_ONE);
        if (a.tmpl_id == IM_ENGINE_TEMPLATE_BUTTON_ACCENT) return im_brush_over(p, IM_BRUSH_TextOnAccentFillColorPrimary, 0, IM_ONE, IM_ONE);
        return im_brush_over(p, IM_BRUSH_TextFillColorPrimary, 0, IM_ONE, IM_ONE);
    }
    if ((alt_streq(target, "OnContentPresenter") || alt_streq(target, "OffContentPresenter")) && alt_streq(property, "Foreground")) {
        if (a.common == 3u) return im_brush_over(p, IM_BRUSH_TextFillColorDisabled, 0, IM_ONE, IM_ONE);
        return im_brush_over(p, IM_BRUSH_TextFillColorPrimary, 0, IM_ONE, IM_ONE);
    }
    if (alt_streq(target, "BorderBackground") && alt_streq(property, "Fill")) {
        if (a.common == 5u || a.common == 6u) return im_brush_over(p, IM_BRUSH_SubtleFillColorSecondary, 0, IM_ONE, IM_ONE);
        if (a.common == 1u) return im_brush_over(p, IM_BRUSH_SubtleFillColorSecondary, 0, IM_ONE, IM_ONE);
        if (a.common == 2u) return im_brush_over(p, IM_BRUSH_SubtleFillColorTertiary, 0, IM_ONE, IM_ONE);
        return 0u;
    }
    if (alt_streq(target, "SwitchKnobBounds") && alt_streq(property, "Fill")) {
        if (a.common == 3u) return im_brush_over(p, IM_BRUSH_ToggleSwitchFillOnDisabled, 0, IM_ONE, IM_ONE);
        if (a.common == 2u) return im_brush_over(p, IM_BRUSH_ToggleSwitchFillOnPressed, 0, IM_ONE, IM_ONE);
        if (a.common == 1u) return im_brush_over(p, IM_BRUSH_ToggleSwitchFillOnPointerOver, 0, IM_ONE, IM_ONE);
        return im_brush_over(p, IM_BRUSH_ToggleSwitchFillOn, 0, IM_ONE, IM_ONE);
    }
    if (alt_streq(target, "BorderElement") && alt_streq(property, "Background")) {
        if (a.common == 4u) return im_brush_over(p, IM_BRUSH_TextControlBackgroundFocused, 0, IM_ONE, IM_ONE);
        if (a.common == 3u) return im_brush_over(p, IM_BRUSH_TextControlBackgroundDisabled, 0, IM_ONE, IM_ONE);
        return im_brush_over(p, IM_BRUSH_TextControlBackground, 0, IM_ONE, IM_ONE);
    }
    return fallback_argb;
}

im_fixed im_engine_states_sample_fixed(const im_engine_state *sm, const char *target,
                                       const char *property, uint32_t now_ms, im_fixed fallback_val) {
    if (!sm || !target || !property) return fallback_val;
    alt_state_machine a;
    alt_sm_load(&a, sm);
    if (a.magic != ALT_SM_MAGIC) return fallback_val;

    if (alt_streq(target, "KnobTranslateTransform") && alt_streq(property, "X")) {
        if (a.toggle == 2u) return a.binding_knob_x;
        if (a.anim_active && !a.reduced_motion) {
            uint32_t elapsed = now_ms - a.anim_start_ms;
            if (elapsed < a.anim_duration_ms) {
                int64_t delta = (int64_t)a.anim_to_x - (int64_t)a.anim_from_x;
                return (im_fixed)((int64_t)a.anim_from_x + (delta * (int64_t)elapsed) / (int64_t)a.anim_duration_ms);
            }
        }
        return (a.toggle == 1u) ? (20 * IM_ONE) : 0;
    }
    if (alt_streq(target, "BorderBackground") && alt_streq(property, "Opacity")) {
        return (a.common == 1u || a.common == 2u || a.common == 5u || a.common == 6u) ? IM_ONE : 0;
    }
    return fallback_val;
}

bool im_engine_states_set_binding_fixed(im_engine_state *sm, const char *name, im_fixed value) {
    if (!sm || !name) return false;
    alt_state_machine a;
    alt_sm_load(&a, sm);
    if (a.magic != ALT_SM_MAGIC) return false;
    if (alt_streq(name, "KnobTranslateX")) {
        a.binding_knob_x = value;
        alt_sm_store(sm, &a);
        return true;
    }
    return false;
}

bool im_engine_states_palette(const im_engine_state *sm, im_palette *out_palette) {
    if (!sm || !out_palette) return false;
    alt_state_machine a;
    alt_sm_load(&a, sm);
    if (a.magic != ALT_SM_MAGIC) return false;
    *out_palette = a.palette;
    return true;
}

void im_engine_states_draw_button(const im_engine_state *sm, im_surface *surface,
                                  im_rect bounds, uint32_t now_ms) {
    (void)now_ms;
    if (!sm || !surface) return;
    alt_state_machine a;
    alt_sm_load(&a, sm);
    if (a.magic != ALT_SM_MAGIC) return;

    im_fixed s = (surface->scale > 0) ? surface->scale : IM_ONE;
    im_fixed corner[4];
    im_engine_resources_resolve_value(a.res_node, &a.palette, IM_VALUE_ControlCornerRadius, corner);
    im_radii rad = {
        (im_fixed)(((int64_t)corner[0] * s + IM_ONE / 2) >> 16),
        (im_fixed)(((int64_t)corner[1] * s + IM_ONE / 2) >> 16),
        (im_fixed)(((int64_t)corner[2] * s + IM_ONE / 2) >> 16),
        (im_fixed)(((int64_t)corner[3] * s + IM_ONE / 2) >> 16)
    };
    enum im_brush_id bg_id = IM_BRUSH_ControlFillColorDefault;
    if (a.tmpl_id == IM_ENGINE_TEMPLATE_BUTTON_ACCENT) {
        bg_id = (a.common == 3u) ? IM_BRUSH_AccentFillColorDisabled
              : (a.common == 2u) ? IM_BRUSH_AccentFillColorTertiaryBrush
              : (a.common == 1u) ? IM_BRUSH_AccentFillColorSecondaryBrush
              : IM_BRUSH_AccentFillColorDefaultBrush;
    } else if (a.common == 3u) {
        bg_id = IM_BRUSH_ControlFillColorDisabled;
    } else if (a.common == 2u) {
        bg_id = IM_BRUSH_ControlFillColorTertiary;
    } else if (a.common == 1u) {
        bg_id = IM_BRUSH_ControlFillColorSecondary;
    }
    uint32_t bg = im_brush_over(&a.palette, bg_id, 0, IM_ONE, s);
    uint32_t bd = im_brush_over(&a.palette, IM_BRUSH_ControlStrokeColorDefault, 0, IM_ONE, s);
    im_fill_argb(surface, bounds, rad, bg);
    im_stroke_argb(surface, bounds, rad, s, bd);
}

bool im_engine_template_resolve_nested(im_engine_template_id id, const char *element_name,
                                       const char *prop_name, im_engine_template_id *out_nested_id) {
    if (!element_name || !prop_name) return false;
    if (id == IM_ENGINE_TEMPLATE_TEXT_BOX && alt_streq(element_name, "DeleteButton") && alt_streq(prop_name, "Style")) {
        if (out_nested_id) *out_nested_id = IM_ENGINE_TEMPLATE_BUTTON_SUBTLE;
        return true;
    }
    return false;
}

im_host_result im_engine_host_clipboard_get_utf8(const im_host *host, char *buf, size_t cap, size_t *out_len) {
    if (!host) return IM_HOST_INVALID;
    if (host->fail_get) return IM_HOST_FAILED;
    if (host->bogus_len) {
        if (out_len) *out_len = (size_t)-1;
        return IM_HOST_OK;
    }
    if (!buf) {
        if (out_len) *out_len = host->clip_len;
        return IM_HOST_OK;
    }
    if (cap == 0u) return IM_HOST_INVALID;
    size_t n = host->clip_len;
    if (n > cap - 1u) n = cap - 1u;
    alt_copy(buf, host->clip, n);
    buf[n] = '\0';
    if (out_len) *out_len = host->clip_len;
    return IM_HOST_OK;
}

im_host_result im_engine_host_clipboard_set_utf8(const im_host *host, const char *utf8, size_t len) {
    if (!host) return IM_HOST_INVALID;
    if (host->fail_set) return IM_HOST_FAILED;
    if (!utf8 && len > 0u) return IM_HOST_INVALID;
    if (len > ALT_CLIP_CAP) return IM_HOST_FAILED;
    im_host *mh = (im_host *)(uintptr_t)host;
    if (len > 0u) alt_copy(mh->clip, utf8, len);
    mh->clip_len = len;
    return IM_HOST_OK;
}

im_host_result im_engine_host_caret_blink_ms(const im_host *host, uint32_t *out_ms) {
    if (!host || !out_ms) return IM_HOST_INVALID;
    *out_ms = host->caret_blink_ms ? host->caret_blink_ms : IM_HOST_DEFAULT_CARET_BLINK_MS;
    return IM_HOST_OK;
}

/* ---------- Test-driver adapter (tests/fixtures/engine_alt_test.h) ---------- */

#define ALT_MAX_NODES 64u

struct im_eng_test_ctx {
    im_allocator alloc;
    im_node nodes[ALT_MAX_NODES];
    uint32_t node_count;
    im_focus_manager focus;
    im_host host;
};

bool im_eng_test_init(im_eng_test_ctx **out_ctx, im_allocator alloc, const im_palette *palette) {
    (void)palette;
    if (!out_ctx || !alloc.alloc || !alloc.free) return false;
    im_eng_test_ctx *c = (im_eng_test_ctx *)alloc.alloc(alloc.ctx, sizeof(*c));
    if (!c) return false;
    alt_zero(c, sizeof(*c));
    c->alloc = alloc;
    c->host.caret_blink_ms = IM_HOST_DEFAULT_CARET_BLINK_MS;
    *out_ctx = c;
    return true;
}

void im_eng_test_destroy(im_eng_test_ctx *ctx) {
    if (!ctx) return;
    im_allocator a = ctx->alloc;
    a.free(a.ctx, ctx, sizeof(*ctx));
}

im_node *im_eng_test_create_node(im_eng_test_ctx *ctx, im_node *parent, im_rect logical_rect) {
    if (!ctx || ctx->node_count >= ALT_MAX_NODES) return NULL;
    im_node *n = &ctx->nodes[ctx->node_count++];
    alt_zero(n, sizeof(*n));
    n->parent = parent;
    n->is_enabled = true;
    n->logical_rect = logical_rect;
    return n;
}

void im_eng_test_node_set_rtl(im_eng_test_ctx *ctx, im_node *node, bool rtl) {
    (void)ctx;
    if (node) node->rtl = rtl;
}

void im_eng_test_node_set_theme(im_eng_test_ctx *ctx, im_node *node, enum im_theme theme) {
    (void)ctx;
    if (!node) return;
    node->has_theme_override = true;
    node->theme_override = theme;
}

void im_eng_test_node_set_corner_radius(im_eng_test_ctx *ctx, im_node *node, im_fixed r) {
    (void)ctx;
    if (!node) return;
    node->has_corner_override = true;
    node->corner_override = r;
}

im_focus_manager *im_eng_test_focus(im_eng_test_ctx *ctx) {
    return ctx ? &ctx->focus : NULL;
}

im_node *im_eng_test_focused_node(im_eng_test_ctx *ctx) {
    return ctx ? ctx->focus.focused : NULL;
}

im_host *im_eng_test_host(im_eng_test_ctx *ctx) {
    return ctx ? &ctx->host : NULL;
}

void im_eng_test_clipboard_seed(im_eng_test_ctx *ctx, const char *utf8, size_t len) {
    if (!ctx) return;
    size_t n = (len < ALT_CLIP_CAP) ? len : ALT_CLIP_CAP;
    if (n > 0u && utf8) alt_copy(ctx->host.clip, utf8, n);
    ctx->host.clip_len = n;
}

size_t im_eng_test_clipboard_read(im_eng_test_ctx *ctx, char *buf, size_t cap) {
    if (!ctx) return 0u;
    size_t n = ctx->host.clip_len;
    if (buf && cap > 0u) {
        size_t c = (n < cap - 1u) ? n : (cap - 1u);
        if (c > 0u) alt_copy(buf, ctx->host.clip, c);
        buf[c] = '\0';
    }
    return n;
}

void im_eng_test_clipboard_fault(im_eng_test_ctx *ctx, bool fail_get, bool fail_set, bool bogus_len) {
    if (!ctx) return;
    ctx->host.fail_get = fail_get;
    ctx->host.fail_set = fail_set;
    ctx->host.bogus_len = bogus_len;
}

void im_eng_test_set_caret_blink_ms(im_eng_test_ctx *ctx, uint32_t ms) {
    if (ctx) ctx->host.caret_blink_ms = ms;
}
