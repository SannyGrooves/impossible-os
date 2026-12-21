/* Impossible UI: compiled WinUI Button and RepeatButton control. Portable.
   Ported from pinned microsoft-ui-xaml (MIT):
   - controls/dev/CommonStyles/Button_themeresources.xaml
   - controls/dev/CommonStyles/RepeatButton_themeresources.xaml
   - dxaml/xcp/dxaml/lib/ButtonBase_Partial.cpp
   - dxaml/xcp/dxaml/lib/RepeatButton_Partial.cpp */
#include "controls/button.h"
#include "text.h"

static im_fixed btn_scaled(im_fixed value, im_fixed scale) {
    return (im_fixed)(((int64_t)value * scale + IM_ONE / 2) >> 16);
}

/* A border is a whole number of pixels, as WinUI's layout rounding makes it. */
static im_fixed btn_whole(im_fixed value) {
    return (value + IM_ONE / 2) & ~(IM_ONE - 1);
}

static im_engine_template_id style_to_template(im_button_style style) {
    switch (style) {
    case IM_BUTTON_ACCENT: return IM_ENGINE_TEMPLATE_BUTTON_ACCENT;
    case IM_BUTTON_SUBTLE: return IM_ENGINE_TEMPLATE_BUTTON_SUBTLE;
    case IM_BUTTON:
    default:               return IM_ENGINE_TEMPLATE_BUTTON;
    }
}

static const char *state_to_name(im_button_state st) {
    switch (st) {
    case IM_HOVER:    return "PointerOver";
    case IM_PRESSED:  return "Pressed";
    case IM_DISABLED: return "Disabled";
    case IM_REST:
    default:          return "Normal";
    }
}

static bool rect_contains_point(im_rect r, im_fixed x, im_fixed y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

static im_fixed dev_to_logical(im_fixed dev, im_fixed scale) {
    if (scale <= 0) return dev;
    return (im_fixed)(((int64_t)dev << 16) / (int64_t)scale);
}

void im_button_geometry(const im_surface *surface, im_rect bounds, bool under_border,
    im_rect *fill_rect, im_radii *fill_radii, im_radii *stroke_radii, im_fixed *thickness) {
    const im_fixed *corner = im_value(&surface->palette, IM_VALUE_ControlCornerRadius);
    im_fixed thick = btn_whole(btn_scaled(im_value(&surface->palette, IM_VALUE_ButtonBorderThemeThickness)[0], surface->scale));
    im_radii corners = {
        btn_scaled(corner[0], surface->scale), btn_scaled(corner[1], surface->scale),
        btn_scaled(corner[2], surface->scale), btn_scaled(corner[3], surface->scale)
    };
    im_fixed in = under_border ? 0 : thick;
    *fill_rect = im_inset(bounds, in);
    *fill_radii = im_grow(corners, under_border ? thick / 2 : -thick / 2);
    *stroke_radii = corners;
    *thickness = thick;
}

void im_button_border_edges_for_node(const im_surface *surface, const struct im_node *node, const im_palette *window_palette,
    im_fixed out_edges[4]) {
    if (!surface || !out_edges) return;
    im_fixed bthick[4];
    const im_palette *wp = window_palette ? window_palette : &surface->palette;
    im_engine_resources_resolve_value(node, wp, IM_VALUE_ButtonBorderThemeThickness, bthick);
    for (int i = 0; i < 4; i++) {
        out_edges[i] = btn_whole(btn_scaled(bthick[i], surface->scale));
        if (out_edges[i] < 0) out_edges[i] = 0;
    }
}

void im_button_geometry_for_node(const im_surface *surface, const struct im_node *node, const im_palette *window_palette,
    im_rect bounds, bool under_border, im_rect *fill_rect, im_radii *fill_radii, im_radii *stroke_radii, im_fixed *thickness) {
    im_fixed corner[4], edges[4];
    const im_palette *wp = window_palette ? window_palette : &surface->palette;
    im_engine_resources_resolve_value(node, wp, IM_VALUE_ControlCornerRadius, corner);
    im_button_border_edges_for_node(surface, node, wp, edges);
    im_fixed thick = edges[0];
    im_radii corners = {
        btn_scaled(corner[0], surface->scale), btn_scaled(corner[1], surface->scale),
        btn_scaled(corner[2], surface->scale), btn_scaled(corner[3], surface->scale)
    };
    if (under_border) {
        *fill_rect = bounds;
    } else {
        im_rect fr = { bounds.left + edges[0], bounds.top + edges[1], bounds.right - edges[2], bounds.bottom - edges[3] };
        if (fr.right < fr.left) fr.right = fr.left;
        if (fr.bottom < fr.top) fr.bottom = fr.top;
        *fill_rect = fr;
    }
    *fill_radii = im_grow(corners, under_border ? thick / 2 : -thick / 2);
    *stroke_radii = corners;
    *thickness = thick;
}

/* Draw a settled button through the compiled WinUI template state machine (no duplicate brush table). */
void im_draw_button(im_surface *surface, im_rect bounds, im_button_style style, im_button_state state) {
    if (!surface) return;
    im_engine_state sm;
    im_engine_states_init(&sm, style_to_template(style), &surface->palette);
    im_engine_states_set_reduced_motion(&sm, true, 0u);
    (void)im_engine_states_go_to(&sm, state_to_name(state), 0u);
    im_engine_states_draw_button(&sm, surface, bounds, 0u);
}

void im_draw_button_for_node(im_surface *surface, const struct im_node *node, const im_palette *window_palette,
    im_rect bounds, im_button_style style, im_button_state state) {
    if (!surface) return;
    const im_palette *wp = window_palette ? window_palette : &surface->palette;
    im_engine_state sm;
    im_engine_states_init(&sm, style_to_template(style), wp);
    if (node || window_palette) {
        im_engine_states_set_resource_context(&sm, node, wp);
    }
    im_engine_states_set_reduced_motion(&sm, true, 0u);
    (void)im_engine_states_go_to(&sm, state_to_name(state), 0u);
    im_engine_states_draw_button(&sm, surface, bounds, 0u);
}

static bool sync_visual_state(im_button *btn, uint32_t now_ms) {
    return im_engine_states_go_to(&btn->sm, state_to_name(im_button_visual_state(btn)), now_ms);
}

static void cancel_interaction(im_button *btn, uint32_t now_ms, bool *out_repaint) {
    bool had = btn->pointer_pressed || btn->space_pressed || btn->repeat_armed;
    btn->pointer_pressed = false;
    btn->pointer_inside_press = false;
    btn->space_pressed = false;
    btn->repeat_armed = false;
    btn->repeat_paused = false;
    if (sync_visual_state(btn, now_ms) || had) {
        if (out_repaint) *out_repaint = true;
    }
}

static bool fire_click(im_button *btn) {
    if (!btn || !btn->on_click) return true;
    bool destroyed = false;
    bool *prev = btn->in_callback_destroyed;
    btn->in_callback_destroyed = &destroyed;
    btn->on_click(btn, btn->on_click_ctx);
    if (destroyed) {
        if (prev) *prev = true;
        return false;
    }
    btn->in_callback_destroyed = prev;
    return true;
}

void im_button_init(im_button *btn, im_button_style style, const im_palette *palette) {
    if (!btn) return;
    for (size_t i = 0; i < sizeof(*btn); i++) ((uint8_t *)btn)[i] = 0u;
    btn->style = style;
    btn->click_mode = IM_CLICK_RELEASE;
    btn->is_enabled = true;
    btn->repeat_delay_ms = IM_BUTTON_DEFAULT_REPEAT_DELAY_MS;
    btn->repeat_interval_ms = IM_BUTTON_DEFAULT_REPEAT_INTERVAL_MS;
    im_engine_states_init(&btn->sm, style_to_template(style), palette);
    (void)im_engine_states_go_to(&btn->sm, "Normal", 0u);
}

void im_button_destroy(im_button *btn) {
    if (!btn) return;
    if (btn->in_callback_destroyed) {
        *btn->in_callback_destroyed = true;
    }
    btn->pointer_over = false;
    btn->pointer_pressed = false;
    btn->pointer_inside_press = false;
    btn->space_pressed = false;
    btn->repeat_armed = false;
    btn->repeat_paused = false;
    if (btn->peer_tree && btn->peer_id != IM_PEER_NONE) {
        im_peer_tree *pt = btn->peer_tree;
        im_peer_id pid = btn->peer_id;
        btn->peer_tree = NULL;
        btn->peer_id = IM_PEER_NONE;
        (void)im_peer_remove(pt, pid);
    }
    btn->on_click = NULL;
    btn->on_click_ctx = NULL;
    btn->node = NULL;
}

void im_button_attach_node(im_button *btn, im_node *node, const im_palette *window_palette) {
    if (!btn) return;
    btn->node = node;
    if (node) {
        im_engine_node_configure_focusable(node, true, true);
    }
    im_engine_states_set_resource_context(&btn->sm, node, window_palette);
}

void im_button_set_label(im_button *btn, const im_font *font, const char *utf8, size_t len) {
    if (!btn) return;
    btn->font = font;
    btn->label = utf8;
    btn->label_len = utf8 ? len : 0u;
    if (btn->peer_tree && btn->peer_id != IM_PEER_NONE) {
        (void)im_peer_set_content(btn->peer_tree, btn->peer_id, btn->label ? btn->label : "", btn->label_len);
    }
}

void im_button_set_enabled(im_button *btn, bool enabled, uint32_t now_ms) {
    if (!btn) return;
    btn->is_enabled = enabled;
    if (btn->node) {
        im_engine_node_set_enabled(btn->node, enabled);
    }
    if (btn->peer_tree && btn->peer_id != IM_PEER_NONE) {
        im_peer_info pi;
        if (im_peer_get_info(btn->peer_tree, btn->peer_id, &pi) == IM_PEER_OK) {
            uint32_t f = enabled ? (pi.state_flags | IM_PEER_STATE_ENABLED) : (pi.state_flags & ~IM_PEER_STATE_ENABLED);
            (void)im_peer_set_state_flags(btn->peer_tree, btn->peer_id, f);
        }
    }
    if (!enabled) {
        btn->pointer_over = false;
        cancel_interaction(btn, now_ms, NULL);
    } else {
        (void)sync_visual_state(btn, now_ms);
    }
}

void im_button_set_repeat(im_button *btn, bool is_repeat, uint32_t delay_ms, uint32_t interval_ms) {
    if (!btn) return;
    btn->is_repeat = is_repeat;
    btn->repeat_delay_ms = delay_ms ? delay_ms : IM_BUTTON_DEFAULT_REPEAT_DELAY_MS;
    btn->repeat_interval_ms = interval_ms ? interval_ms : IM_BUTTON_DEFAULT_REPEAT_INTERVAL_MS;
    if (!is_repeat) {
        btn->repeat_armed = false;
        btn->repeat_paused = false;
    }
}

void im_button_set_click_mode(im_button *btn, im_button_click_mode mode) {
    if (!btn) return;
    btn->click_mode = mode;
}

bool im_button_refresh_theme(im_button *btn, const im_palette *window_palette, uint32_t now_ms) {
    if (!btn) return false;
    return im_engine_states_refresh_theme(&btn->sm, window_palette, now_ms);
}

void im_button_on_focus_lost(im_button *btn, uint32_t now_ms) {
    if (!btn) return;
    cancel_interaction(btn, now_ms, NULL);
}

bool im_button_set_hover(im_button *btn, bool hovered, uint32_t now_ms) {
    if (!btn) return false;
    bool prev = btn->pointer_over;
    btn->pointer_over = hovered;
    return sync_visual_state(btn, now_ms) || (prev != hovered);
}

im_button_state im_button_visual_state(const im_button *btn) {
    if (!btn) return IM_REST;
    if (!btn->is_enabled || (btn->node && !im_engine_node_is_effectively_enabled(btn->node))) {
        return IM_DISABLED;
    }
    if (btn->space_pressed || (btn->pointer_pressed && btn->pointer_inside_press)) {
        return IM_PRESSED;
    }
    if (btn->pointer_over) {
        return IM_HOVER;
    }
    return IM_REST;
}

bool im_button_handle_event(im_button *btn, const im_input_event *ev, im_rect bounds, im_fixed scale,
                            im_focus_manager *focus, uint32_t now_ms, bool *out_repaint) {
    if (out_repaint) *out_repaint = false;
    if (!btn || !ev) return false;

    if (ev->kind == IM_INPUT_FOCUS_LOST || ev->kind == IM_INPUT_POINTER_CANCEL) {
        if (ev->kind == IM_INPUT_POINTER_CANCEL && btn->pointer_pressed &&
            ev->pointer_id != btn->active_pointer_id) {
            return false;
        }
        if (ev->kind == IM_INPUT_FOCUS_LOST) {
            btn->pointer_over = false;
            cancel_interaction(btn, now_ms, out_repaint);
            return false;
        }
        bool was_pressed = btn->pointer_pressed;
        btn->pointer_pressed = false;
        btn->pointer_inside_press = false;
        if (!btn->space_pressed) {
            btn->repeat_armed = false;
            btn->repeat_paused = false;
        }
        if (sync_visual_state(btn, now_ms) || was_pressed) {
            if (out_repaint) *out_repaint = true;
        }
        return was_pressed;
    }

    if (!btn->is_enabled || (btn->node && !im_engine_node_is_effectively_enabled(btn->node))) {
        return false;
    }

    im_fixed lx = dev_to_logical(ev->dev_x, scale);
    im_fixed ly = dev_to_logical(ev->dev_y, scale);

    switch (ev->kind) {
    case IM_INPUT_POINTER_MOVE: {
        bool inside = rect_contains_point(bounds, lx, ly);
        bool prev_over = btn->pointer_over;
        btn->pointer_over = inside;
        if (btn->pointer_pressed && ev->pointer_id == btn->active_pointer_id) {
            bool prev_in = btn->pointer_inside_press;
            btn->pointer_inside_press = inside;
            if (btn->is_repeat && btn->repeat_armed) {
                if (!inside && !btn->repeat_paused) {
                    btn->repeat_paused = true;
                } else if (inside && btn->repeat_paused) {
                    btn->repeat_paused = false;
                    btn->repeat_next_ms = now_ms + btn->repeat_interval_ms;
                }
            }
            if (sync_visual_state(btn, now_ms) || prev_in != inside) {
                if (out_repaint) *out_repaint = true;
            }
            return true;
        }
        if (sync_visual_state(btn, now_ms) || prev_over != inside) {
            if (out_repaint) *out_repaint = true;
        }
        if (btn->click_mode == IM_CLICK_HOVER && inside && !prev_over) {
            if (!fire_click(btn)) return true;
        }
        return false;
    }

    case IM_INPUT_POINTER_DOWN: {
        if (!rect_contains_point(bounds, lx, ly)) return false;
        if (focus && btn->node) {
            bool destroyed = false;
            bool *prev = btn->in_callback_destroyed;
            btn->in_callback_destroyed = &destroyed;
            (void)im_engine_focus_set(focus, btn->node, IM_FOCUS_POINTER);
            if (destroyed) {
                if (prev) *prev = true;
                return true;
            }
            btn->in_callback_destroyed = prev;
        }
        btn->pointer_over = true;
        btn->pointer_pressed = true;
        btn->pointer_inside_press = true;
        btn->active_pointer_id = ev->pointer_id;
        (void)sync_visual_state(btn, now_ms);
        if (out_repaint) *out_repaint = true;
        if (btn->is_repeat) {
            btn->repeat_armed = true;
            btn->repeat_paused = false;
            btn->repeat_next_ms = now_ms + btn->repeat_delay_ms;
            if (btn->click_mode == IM_CLICK_PRESS) {
                if (!fire_click(btn)) return true;
            } else {
                /* WinUI RepeatButton fires immediately on press and then after Delay/Interval. */
                if (!fire_click(btn)) return true;
            }
        } else if (btn->click_mode == IM_CLICK_PRESS) {
            if (!fire_click(btn)) return true;
        }
        return true;
    }

    case IM_INPUT_POINTER_UP: {
        if (!btn->pointer_pressed || ev->pointer_id != btn->active_pointer_id) return false;
        bool inside = rect_contains_point(bounds, lx, ly);
        btn->pointer_pressed = false;
        btn->pointer_inside_press = false;
        btn->pointer_over = inside;
        if (!btn->space_pressed) {
            btn->repeat_armed = false;
            btn->repeat_paused = false;
        }
        (void)sync_visual_state(btn, now_ms);
        if (out_repaint) *out_repaint = true;
        if (inside && !btn->is_repeat && btn->click_mode == IM_CLICK_RELEASE) {
            if (!fire_click(btn)) return true;
        }
        return true;
    }

    case IM_INPUT_KEY_DOWN: {
        if (ev->key == IM_VK_SPACE) {
            if (btn->space_pressed) return true;
            btn->space_pressed = true;
            (void)sync_visual_state(btn, now_ms);
            if (out_repaint) *out_repaint = true;
            if (btn->is_repeat) {
                btn->repeat_armed = true;
                btn->repeat_paused = false;
                btn->repeat_next_ms = now_ms + btn->repeat_delay_ms;
                if (!fire_click(btn)) return true;
            } else if (btn->click_mode == IM_CLICK_PRESS) {
                if (!fire_click(btn)) return true;
            }
            return true;
        }
        if (ev->key == IM_VK_RETURN) {
            /* WinUI ButtonBase::OnKeyDown fires Enter immediately on KeyDown without holding Pressed. */
            if (!fire_click(btn)) return true;
            return true;
        }
        if (ev->key == IM_VK_ESCAPE && (btn->space_pressed || btn->pointer_pressed)) {
            cancel_interaction(btn, now_ms, out_repaint);
            return true;
        }
        return false;
    }

    case IM_INPUT_KEY_UP: {
        if (ev->key == IM_VK_SPACE && btn->space_pressed) {
            btn->space_pressed = false;
            if (!btn->pointer_pressed) {
                btn->repeat_armed = false;
                btn->repeat_paused = false;
            }
            (void)sync_visual_state(btn, now_ms);
            if (out_repaint) *out_repaint = true;
            if (!btn->is_repeat && btn->click_mode == IM_CLICK_RELEASE) {
                if (!fire_click(btn)) return true;
            }
            return true;
        }
        return false;
    }

    default:
        return false;
    }
}

bool im_button_step_repeat(im_button *btn, uint32_t now_ms, bool *out_repaint) {
    if (out_repaint) *out_repaint = false;
    if (!btn || !btn->is_repeat || !btn->repeat_armed || btn->repeat_paused || !btn->is_enabled) {
        return false;
    }
    if ((int32_t)(now_ms - btn->repeat_next_ms) < 0) {
        return false;
    }
    btn->repeat_next_ms = now_ms + btn->repeat_interval_ms;
    if (out_repaint) *out_repaint = true;
    (void)fire_click(btn);
    return true;
}

bool im_button_next_delay_ms(const im_button *btn, uint32_t now_ms, uint32_t *out_delay_ms) {
    if (!btn || !out_delay_ms) return false;
    bool has = false;
    uint32_t best = 0u;
    if (btn->is_repeat && btn->repeat_armed && !btn->repeat_paused && btn->is_enabled) {
        int32_t diff = (int32_t)(btn->repeat_next_ms - now_ms);
        best = diff > 0 ? (uint32_t)diff : 0u;
        has = true;
    }
    if (im_engine_states_is_animating(&btn->sm, now_ms)) {
        if (!has || 16u < best) best = 16u;
        has = true;
    }
    if (has) *out_delay_ms = best;
    return has;
}

void im_button_draw(const im_button *btn, im_surface *surface, im_rect bounds,
                    im_allocator alloc, uint32_t now_ms) {
    if (!btn || !surface) return;
    im_engine_states_draw_button(&btn->sm, surface, bounds, now_ms);

    if (btn->font && btn->label && btn->label_len > 0u) {
        uint32_t fg = im_engine_states_sample_color(&btn->sm, "ContentPresenter", "Foreground", now_ms,
                                             im_brush_over(&surface->palette, IM_BRUSH_ButtonForeground, 0, IM_ONE, surface->scale));
        im_fixed font_size = im_value(&surface->palette, IM_VALUE_ControlContentThemeFontSize)[0];
        if (font_size <= 0) font_size = 14 * IM_ONE;
        im_fixed scaled_fs = btn_scaled(font_size, surface->scale);
        im_text_style tst = {
            .font = btn->font,
            .font_size = scaled_fs,
            .line_height = 0,
            .max_width = bounds.right - bounds.left,
            .align = IM_TEXT_ALIGN_CENTER,
            .wrap = IM_TEXT_NO_WRAP,
            .color = fg,
            .kerning = true,
            .base_dir = im_engine_node_is_rtl(btn->node) ? IM_BIDI_BASE_RTL : IM_BIDI_BASE_LTR
        };
        im_text_layout layout;
        if (im_text_layout_build(&layout, alloc, btn->label, btn->label_len, &tst)) {
            im_fixed text_h = layout.height;
            im_fixed x = bounds.left; /* The layout already centres the glyphs within max_width. */
            im_fixed y = bounds.top + ((bounds.bottom - bounds.top) - text_h) / 2;
            (void)im_text_layout_draw(surface, alloc, &layout, &tst, x, y);
            im_text_layout_destroy(&layout);
        }
    }

    if (im_engine_node_shows_focus_visual(btn->node)) {
        (void)im_engine_input_draw_focus_visual(surface, btn->node);
    }
}

static im_peer_result btn_peer_invoke(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx) {
    (void)tree;
    (void)peer;
    im_button *btn = (im_button *)ctx;
    if (!btn) return IM_PEER_ERR_INVALID;
    if (!btn->is_enabled) return IM_PEER_ERR_DISABLED;
    (void)fire_click(btn);
    return IM_PEER_OK;
}

static void btn_peer_on_removed(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx) {
    im_button *btn = (im_button *)ctx;
    if (btn && btn->peer_tree == tree && btn->peer_id == peer) {
        btn->peer_tree = NULL;
        btn->peer_id = IM_PEER_NONE;
    }
}

static const im_peer_pattern_ops g_button_peer_ops = {
    .invoke = btn_peer_invoke
};

im_peer_result im_button_create_peer(im_button *btn, im_peer_tree *tree, im_peer_id parent, im_peer_id *out_id) {
    if (!btn || !tree || !out_id) return IM_PEER_ERR_INVALID;
    *out_id = IM_PEER_NONE;
    im_peer_tree *old_tree = NULL;
    im_peer_id old_id = IM_PEER_NONE;
    if (btn->peer_tree && btn->peer_id != IM_PEER_NONE && im_peer_is_alive(btn->peer_tree, btn->peer_id)) {
        if (btn->peer_tree == tree) {
            *out_id = btn->peer_id;
            return IM_PEER_OK;
        }
        old_tree = btn->peer_tree;
        old_id = btn->peer_id;
    }
    im_peer_desc desc;
    for (size_t i = 0u; i < sizeof(desc); i++) ((unsigned char *)&desc)[i] = 0u;
    desc.role = IM_ROLE_BUTTON;
    desc.state_flags = IM_PEER_STATE_CONTROL_ELEMENT | IM_PEER_STATE_CONTENT_ELEMENT |
                       IM_PEER_STATE_KEYBOARD_FOCUSABLE | (btn->is_enabled ? IM_PEER_STATE_ENABLED : 0u);
    desc.ui_node = btn->node;
    desc.inventory_id = IM_BUTTON_INVENTORY_ID;
    desc.class_name = btn->is_repeat ? "RepeatButton" : "Button";
    if (btn->label && btn->label_len > 0u) {
        desc.content_text = btn->label;
        desc.content_text_len = btn->label_len;
    }
    desc.pattern_mask = IM_PAT_INVOKE;
    desc.pattern_ops = &g_button_peer_ops;
    desc.pattern_ctx = btn;
    desc.on_removed = btn_peer_on_removed;
    im_peer_id id = IM_PEER_NONE;
    im_peer_result r = im_peer_create(tree, parent, &desc, &id);
    if (r != IM_PEER_OK) return r;
    btn->peer_tree = tree;
    btn->peer_id = id;
    if (old_tree && old_id != IM_PEER_NONE) {
        (void)im_peer_remove(old_tree, old_id);
        if (!im_peer_is_alive(tree, id)) {
            if (btn->peer_tree == tree && btn->peer_id == id) {
                btn->peer_tree = NULL;
                btn->peer_id = IM_PEER_NONE;
            }
            return IM_PEER_ERR_REMOVED;
        }
    }
    *out_id = id;
    return IM_PEER_OK;
}
