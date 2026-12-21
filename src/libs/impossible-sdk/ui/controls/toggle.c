/* Impossible UI: compiled WinUI ToggleSwitch control with pointer drag and keyboard rules. Portable.
   Ported from pinned microsoft-ui-xaml (MIT):
   - controls/dev/CommonStyles/ToggleSwitch_themeresources.xaml
   - dxaml/xcp/dxaml/lib/ToggleSwitch_Partial.cpp */
#include "controls/toggle.h"
#include "text.h"

static im_fixed tg_scaled(im_fixed value, im_fixed scale) {
    return (im_fixed)(((int64_t)value * scale + IM_ONE / 2) >> 16);
}

static im_fixed tg_whole(im_fixed value) {
    return (value + IM_ONE / 2) & ~(IM_ONE - 1);
}

static im_fixed tg_dev_to_logical(im_fixed dev, im_fixed scale) {
    if (scale <= 0) return dev;
    return (im_fixed)(((int64_t)dev << 16) / (int64_t)scale);
}

static bool tg_rect_contains(im_rect r, im_fixed x, im_fixed y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

static bool tg_is_rtl(const im_toggle *t) {
    if (t->rtl) return true;
    return im_engine_node_is_rtl(t->node);
}

static bool tg_is_enabled(const im_toggle *t) {
    return t->is_enabled && (!t->node || im_engine_node_is_effectively_enabled(t->node));
}

static void tg_set_binding_fixed(im_engine_state *sm, const char *name, im_fixed val) {
    (void)im_engine_states_set_binding_fixed(sm, name, val);
}

static void tg_sync_bindings(im_toggle *t) {
    im_fixed travel = IM_TOGGLE_KNOB_TRAVEL_DIP * IM_ONE;
    tg_set_binding_fixed(&t->sm, "TemplateSettings.KnobOffToOnOffset", -travel);
    tg_set_binding_fixed(&t->sm, "TemplateSettings.KnobOnToOffOffset", travel);
    tg_set_binding_fixed(&t->sm, "TemplateSettings.KnobCurrentToOnOffset", t->drag_offset - travel);
    tg_set_binding_fixed(&t->sm, "TemplateSettings.KnobCurrentToOffOffset", t->drag_offset);
    tg_set_binding_fixed(&t->sm, "TemplateSettings.CurtainOffToOnOffset", -travel);
    tg_set_binding_fixed(&t->sm, "TemplateSettings.CurtainOnToOffOffset", travel);
    tg_set_binding_fixed(&t->sm, "TemplateSettings.CurtainCurrentToOnOffset", t->drag_offset - travel);
    tg_set_binding_fixed(&t->sm, "TemplateSettings.CurtainCurrentToOffOffset", t->drag_offset);
}

static bool tg_sync_common(im_toggle *t, uint32_t now_ms) {
    const char *st = "Normal";
    if (!tg_is_enabled(t)) {
        st = "Disabled";
    } else if (t->space_pressed || t->pointer_pressed) {
        st = "Pressed";
    } else if (t->pointer_over) {
        st = "PointerOver";
    }
    return im_engine_states_go_to(&t->sm, st, now_ms);
}

static bool tg_sync_toggle_and_content(im_toggle *t, uint32_t now_ms) {
    bool changed = false;
    tg_sync_bindings(t);
    if (t->dragging) {
        changed |= im_engine_states_go_to(&t->sm, "Dragging", now_ms);
    } else {
        changed |= im_engine_states_go_to(&t->sm, t->is_on ? "On" : "Off", now_ms);
    }
    changed |= im_engine_states_go_to(&t->sm, t->is_on ? "OnContent" : "OffContent", now_ms);
    return changed;
}

static bool tg_fire_toggled(im_toggle *t) {
    if (!t || !t->on_toggled) return true;
    bool destroyed = false;
    bool *prev = t->in_callback_destroyed;
    t->in_callback_destroyed = &destroyed;
    t->on_toggled(t, t->is_on, t->on_toggled_ctx);
    if (destroyed) {
        if (prev) *prev = true;
        return false;
    }
    t->in_callback_destroyed = prev;
    return true;
}

static void tg_cancel_interaction(im_toggle *t, uint32_t now_ms, bool *out_repaint) {
    bool had = t->pointer_pressed || t->dragging || t->space_pressed;
    t->pointer_pressed = false;
    t->dragging = false;
    t->space_pressed = false;
    t->drag_offset = t->is_on ? (IM_TOGGLE_KNOB_TRAVEL_DIP * IM_ONE) : 0;
    bool ch = tg_sync_common(t, now_ms);
    ch |= tg_sync_toggle_and_content(t, now_ms);
    if ((ch || had) && out_repaint) *out_repaint = true;
}

void im_toggle_init(im_toggle *t, const im_palette *palette) {
    if (!t) return;
    for (size_t i = 0; i < sizeof(*t); i++) ((uint8_t *)t)[i] = 0u;
    t->is_enabled = true;
    t->on_content = "On";
    t->on_content_len = 2u;
    t->off_content = "Off";
    t->off_content_len = 3u;
    im_engine_states_init(&t->sm, IM_ENGINE_TEMPLATE_TOGGLE_SWITCH, palette);
    tg_sync_bindings(t);
    (void)im_engine_states_go_to(&t->sm, "Normal", 0u);
    (void)im_engine_states_go_to(&t->sm, "Off", 0u);
    (void)im_engine_states_go_to(&t->sm, "OffContent", 0u);
}

void im_toggle_destroy(im_toggle *t) {
    if (!t) return;
    if (t->in_callback_destroyed) {
        *t->in_callback_destroyed = true;
    }
    t->pointer_over = false;
    t->pointer_pressed = false;
    t->dragging = false;
    t->space_pressed = false;
    if (t->peer_tree && t->peer_id != IM_PEER_NONE) {
        im_peer_tree *pt = t->peer_tree;
        im_peer_id pid = t->peer_id;
        t->peer_tree = NULL;
        t->peer_id = IM_PEER_NONE;
        (void)im_peer_remove(pt, pid);
    }
    t->on_toggled = NULL;
    t->on_toggled_ctx = NULL;
    t->node = NULL;
}

void im_toggle_attach_node(im_toggle *t, im_node *node, const im_palette *window_palette) {
    if (!t) return;
    t->node = node;
    if (node) {
        im_engine_node_configure_focusable(node, true, true);
    }
    im_engine_states_set_resource_context(&t->sm, node, window_palette);
}

static void tg_raise_peer_toggle(im_toggle *t, bool prev_on, bool new_on) {
    if (!t || prev_on == new_on || !t->peer_tree || t->peer_id == IM_PEER_NONE) return;
    im_peer_event ev;
    for (size_t i = 0u; i < sizeof(ev); i++) ((unsigned char *)&ev)[i] = 0u;
    ev.kind = IM_PEER_EVENT_PROPERTY_CHANGED;
    ev.peer = t->peer_id;
    ev.property = IM_PEER_PROP_TOGGLE_STATE;
    ev.old_int = prev_on ? IM_TOGGLE_STATE_ON : IM_TOGGLE_STATE_OFF;
    ev.new_int = new_on ? IM_TOGGLE_STATE_ON : IM_TOGGLE_STATE_OFF;
    (void)im_peer_raise_event(t->peer_tree, &ev);
}

void im_toggle_set_labels(im_toggle *t, const im_font *font,
                          const char *header, size_t header_len,
                          const char *on_text, size_t on_len,
                          const char *off_text, size_t off_len) {
    if (!t) return;
    t->font = font;
    t->header = header;
    t->header_len = header ? header_len : 0u;
    t->on_content = on_text ? on_text : "On";
    t->on_content_len = on_text ? on_len : 2u;
    t->off_content = off_text ? off_text : "Off";
    t->off_content_len = off_text ? off_len : 3u;
    if (t->peer_tree && t->peer_id != IM_PEER_NONE) {
        (void)im_peer_set_header(t->peer_tree, t->peer_id, t->header ? t->header : "", t->header_len);
    }
}

void im_toggle_set_on(im_toggle *t, bool is_on, uint32_t now_ms) {
    if (!t) return;
    bool prev_on = t->is_on;
    t->is_on = is_on;
    t->dragging = false;
    t->drag_offset = is_on ? (IM_TOGGLE_KNOB_TRAVEL_DIP * IM_ONE) : 0;
    (void)tg_sync_toggle_and_content(t, now_ms);
    tg_raise_peer_toggle(t, prev_on, is_on);
}

void im_toggle_set_enabled(im_toggle *t, bool enabled, uint32_t now_ms) {
    if (!t) return;
    t->is_enabled = enabled;
    if (t->node) im_engine_node_set_enabled(t->node, enabled);
    if (t->peer_tree && t->peer_id != IM_PEER_NONE) {
        im_peer_info pi;
        if (im_peer_get_info(t->peer_tree, t->peer_id, &pi) == IM_PEER_OK) {
            uint32_t f = enabled ? (pi.state_flags | IM_PEER_STATE_ENABLED) : (pi.state_flags & ~IM_PEER_STATE_ENABLED);
            (void)im_peer_set_state_flags(t->peer_tree, t->peer_id, f);
        }
    }
    if (!enabled) {
        t->pointer_over = false;
        tg_cancel_interaction(t, now_ms, NULL);
    } else {
        (void)tg_sync_common(t, now_ms);
    }
}

void im_toggle_set_rtl(im_toggle *t, bool rtl) {
    if (!t) return;
    t->rtl = rtl;
}

bool im_toggle_refresh_theme(im_toggle *t, const im_palette *window_palette, uint32_t now_ms) {
    if (!t) return false;
    return im_engine_states_refresh_theme(&t->sm, window_palette, now_ms);
}

void im_toggle_on_focus_lost(im_toggle *t, uint32_t now_ms) {
    if (!t) return;
    tg_cancel_interaction(t, now_ms, NULL);
}

bool im_toggle_set_hover(im_toggle *t, bool hovered, uint32_t now_ms) {
    if (!t) return false;
    bool prev = t->pointer_over;
    t->pointer_over = hovered;
    return tg_sync_common(t, now_ms) || (prev != hovered);
}

bool im_toggle_handle_event(im_toggle *t, const im_input_event *ev, im_rect bounds, im_fixed scale,
                            im_focus_manager *focus, uint32_t now_ms, bool *out_repaint) {
    if (out_repaint) *out_repaint = false;
    if (!t || !ev) return false;

    if (ev->kind == IM_INPUT_FOCUS_LOST || ev->kind == IM_INPUT_POINTER_CANCEL) {
        if (ev->kind == IM_INPUT_POINTER_CANCEL && t->pointer_pressed &&
            ev->pointer_id != t->active_pointer_id) {
            return false;
        }
        if (ev->kind == IM_INPUT_FOCUS_LOST) {
            t->pointer_over = false;
            tg_cancel_interaction(t, now_ms, out_repaint);
            return false;
        }
        bool had = t->pointer_pressed || t->dragging;
        tg_cancel_interaction(t, now_ms, out_repaint);
        return had;
    }

    if (!tg_is_enabled(t)) return false;

    im_fixed lx = tg_dev_to_logical(ev->dev_x, scale);
    im_fixed ly = tg_dev_to_logical(ev->dev_y, scale);
    im_fixed travel = IM_TOGGLE_KNOB_TRAVEL_DIP * IM_ONE;
    im_fixed threshold = IM_TOGGLE_DRAG_THRESHOLD_DIP * IM_ONE;

    switch (ev->kind) {
    case IM_INPUT_POINTER_MOVE: {
        bool inside = tg_rect_contains(bounds, lx, ly);
        bool prev_over = t->pointer_over;
        t->pointer_over = inside;
        if (t->pointer_pressed && ev->pointer_id == t->active_pointer_id) {
            int64_t dx64 = (int64_t)lx - (int64_t)t->press_logical_x;
            if (tg_is_rtl(t)) dx64 = -dx64;
            int64_t abs_dx64 = dx64 < 0 ? -dx64 : dx64;
            if (!t->dragging && abs_dx64 >= (int64_t)threshold) {
                t->dragging = true;
            }
            if (t->dragging) {
                int64_t next64 = (int64_t)t->drag_start_offset + dx64;
                if (next64 < 0) next64 = 0;
                if (next64 > (int64_t)travel) next64 = (int64_t)travel;
                t->drag_offset = (im_fixed)next64;
                (void)tg_sync_toggle_and_content(t, now_ms);
                if (out_repaint) *out_repaint = true;
            }
            (void)tg_sync_common(t, now_ms);
            return true;
        }
        if (tg_sync_common(t, now_ms) || prev_over != inside) {
            if (out_repaint) *out_repaint = true;
        }
        return false;
    }

    case IM_INPUT_POINTER_DOWN: {
        if (!tg_rect_contains(bounds, lx, ly)) return false;
        if (focus && t->node) {
            bool destroyed = false;
            bool *prev = t->in_callback_destroyed;
            t->in_callback_destroyed = &destroyed;
            (void)im_engine_focus_set(focus, t->node, IM_FOCUS_POINTER);
            if (destroyed) {
                if (prev) *prev = true;
                return true;
            }
            t->in_callback_destroyed = prev;
        }
        t->pointer_over = true;
        t->pointer_pressed = true;
        t->dragging = false;
        t->active_pointer_id = ev->pointer_id;
        t->press_logical_x = lx;
        t->drag_start_offset = t->is_on ? travel : 0;
        t->drag_offset = t->drag_start_offset;
        (void)tg_sync_common(t, now_ms);
        if (out_repaint) *out_repaint = true;
        return true;
    }

    case IM_INPUT_POINTER_UP: {
        if (!t->pointer_pressed || ev->pointer_id != t->active_pointer_id) return false;
        bool inside = tg_rect_contains(bounds, lx, ly);
        bool was_dragging = t->dragging;
        bool old_on = t->is_on;
        bool new_on = old_on;
        if (was_dragging) {
            new_on = (t->drag_offset >= IM_TOGGLE_MIDPOINT_DIP * IM_ONE);
        } else if (inside) {
            new_on = !old_on;
        }
        t->pointer_pressed = false;
        t->dragging = false;
        t->pointer_over = inside;
        t->is_on = new_on;
        if (!was_dragging) {
            t->drag_offset = new_on ? travel : 0;
        }
        (void)tg_sync_common(t, now_ms);
        (void)tg_sync_toggle_and_content(t, now_ms);
        t->drag_offset = new_on ? travel : 0;
        if (out_repaint) *out_repaint = true;
        if (new_on != old_on) {
            tg_raise_peer_toggle(t, old_on, new_on);
            if (!tg_fire_toggled(t)) return true;
        }
        return true;
    }

    case IM_INPUT_KEY_DOWN: {
        if (ev->key == IM_VK_SPACE) {
            if (t->space_pressed) return true;
            t->space_pressed = true;
            (void)tg_sync_common(t, now_ms);
            if (out_repaint) *out_repaint = true;
            return true;
        }
        if (ev->key == IM_VK_ESCAPE && (t->space_pressed || t->pointer_pressed || t->dragging)) {
            tg_cancel_interaction(t, now_ms, out_repaint);
            return true;
        }
        return false;
    }

    case IM_INPUT_KEY_UP: {
        if (ev->key == IM_VK_SPACE && t->space_pressed) {
            t->space_pressed = false;
            bool old_on = t->is_on;
            t->is_on = !t->is_on;
            t->drag_offset = t->is_on ? travel : 0;
            (void)tg_sync_common(t, now_ms);
            (void)tg_sync_toggle_and_content(t, now_ms);
            if (out_repaint) *out_repaint = true;
            tg_raise_peer_toggle(t, old_on, t->is_on);
            if (!tg_fire_toggled(t)) return true;
            return true;
        }
        return false;
    }

    default:
        return false;
    }
}

bool im_toggle_next_delay_ms(const im_toggle *t, uint32_t now_ms, uint32_t *out_delay_ms) {
    if (!t || !out_delay_ms) return false;
    if (im_engine_states_is_animating(&t->sm, now_ms)) {
        *out_delay_ms = 16u;
        return true;
    }
    return false;
}

im_fixed im_toggle_knob_offset(const im_toggle *t, uint32_t now_ms) {
    if (!t) return 0;
    if (t->dragging) return t->drag_offset;
    im_fixed tx = im_engine_states_sample_fixed(&t->sm, "KnobTranslateTransform", "X", now_ms,
                                                t->is_on ? (IM_TOGGLE_KNOB_TRAVEL_DIP * IM_ONE) : 0);
    im_fixed rx = im_engine_states_sample_fixed(&t->sm, "SwitchKnob", "RepositionX", now_ms, 0);
    im_fixed off = tx + rx;
    if (off < 0) off = 0;
    if (off > IM_TOGGLE_KNOB_TRAVEL_DIP * IM_ONE) off = IM_TOGGLE_KNOB_TRAVEL_DIP * IM_ONE;
    return off;
}

void im_toggle_draw(const im_toggle *t, im_surface *surface, im_rect bounds,
                    im_allocator alloc, uint32_t now_ms) {
    if (!t || !surface) return;
    im_fixed s = surface->scale;
    im_fixed track_w = tg_scaled(IM_TOGGLE_TRACK_WIDTH_DIP * IM_ONE, s);
    im_fixed track_h = tg_scaled(IM_TOGGLE_TRACK_HEIGHT_DIP * IM_ONE, s);
    im_fixed track_r = track_h / 2;
    im_radii track_radii = { track_r, track_r, track_r, track_r };
    im_fixed border_thick = tg_whole(tg_scaled(IM_ONE, s));
    if (border_thick < IM_ONE) border_thick = IM_ONE;

    bool rtl = tg_is_rtl(t);
    im_fixed pill_y = bounds.top + ((bounds.bottom - bounds.top) - track_h) / 2;
    if (pill_y < bounds.top) pill_y = bounds.top;
    im_fixed pill_x = rtl ? (bounds.right - track_w) : bounds.left;
    im_rect pill = { pill_x, pill_y, pill_x + track_w, pill_y + track_h };

    im_fixed knob_off = im_toggle_knob_offset(t, now_ms);
    bool show_on = t->dragging ? (knob_off >= IM_TOGGLE_MIDPOINT_DIP * IM_ONE) : t->is_on;

    /* Resolve track fill, track stroke, and knob fill from the compiled ToggleSwitch state machine. */
    if (show_on) {
        uint32_t fill_on = im_engine_states_sample_color(&t->sm, "SwitchKnobBounds", "Fill", now_ms,
                                                         im_brush_over(&surface->palette, IM_BRUSH_ToggleSwitchFillOn, 0, IM_ONE, s));
        uint32_t stroke_on = im_engine_states_sample_color(&t->sm, "SwitchKnobBounds", "Stroke", now_ms,
                                                           im_brush_over(&surface->palette, IM_BRUSH_ToggleSwitchStrokeOn, 0, IM_ONE, s));
        im_fill_argb(surface, pill, track_radii, fill_on);
        if ((stroke_on >> 24) > 0u) {
            im_stroke_argb(surface, pill, track_radii, border_thick, stroke_on);
        }
    } else {
        uint32_t fill_off = im_engine_states_sample_color(&t->sm, "OuterBorder", "Fill", now_ms,
                                                          im_brush_over(&surface->palette, IM_BRUSH_ToggleSwitchFillOff, 0, IM_ONE, s));
        uint32_t stroke_off = im_engine_states_sample_color(&t->sm, "OuterBorder", "Stroke", now_ms,
                                                            im_brush_over(&surface->palette, IM_BRUSH_ToggleSwitchStrokeOff, 0, IM_ONE, s));
        im_rect inner = im_inset(pill, border_thick);
        im_radii inner_r = im_grow(track_radii, -border_thick / 2);
        im_fill_argb(surface, inner, inner_r, fill_off);
        im_stroke_argb(surface, pill, track_radii, border_thick, stroke_off);
    }

    /* Knob size from ToggleSwitch_themeresources.xaml: 12x12 rest, 14x14 PointerOver, 17x14 Pressed. */
    im_fixed kw_dip = 12 * IM_ONE;
    im_fixed kh_dip = 12 * IM_ONE;
    if (tg_is_enabled(t)) {
        if (t->space_pressed || t->pointer_pressed) {
            kw_dip = 17 * IM_ONE;
            kh_dip = 14 * IM_ONE;
        } else if (t->pointer_over) {
            kw_dip = 14 * IM_ONE;
            kh_dip = 14 * IM_ONE;
        }
    }
    im_fixed kw = tg_scaled(kw_dip, s);
    im_fixed kh = tg_scaled(kh_dip, s);
    im_fixed pad_x = tg_scaled(4 * IM_ONE, s);
    im_fixed travel_px = tg_scaled(IM_TOGGLE_KNOB_TRAVEL_DIP * IM_ONE, s);
    im_fixed off_px = tg_scaled(knob_off, s);
    im_fixed kx;
    if (rtl) {
        kx = pill.right - pad_x - kw - off_px;
        if (kx < pill.left + pad_x) kx = pill.left + pad_x;
    } else {
        kx = pill.left + pad_x + off_px;
        if (kx + kw > pill.right - pad_x) kx = pill.right - pad_x - kw;
        (void)travel_px;
    }
    im_fixed ky = pill.top + (track_h - kh) / 2;
    im_rect knob = { kx, ky, kx + kw, ky + kh };
    im_fixed kr = kh / 2;
    im_radii knob_radii = { kr, kr, kr, kr };
    uint32_t knob_col = show_on
        ? im_engine_states_sample_color(&t->sm, "SwitchKnobOn", "Background", now_ms,
                                        im_brush_over(&surface->palette, IM_BRUSH_ToggleSwitchKnobFillOn, 0, IM_ONE, s))
        : im_engine_states_sample_color(&t->sm, "SwitchKnobOff", "Fill", now_ms,
                                        im_brush_over(&surface->palette, IM_BRUSH_ToggleSwitchKnobFillOff, 0, IM_ONE, s));
    im_fill_argb(surface, knob, knob_radii, knob_col);

    /* Draw On/Off content label beside the pill. */
    const char *txt = t->is_on ? t->on_content : t->off_content;
    size_t txt_len = t->is_on ? t->on_content_len : t->off_content_len;
    if (t->font && txt && txt_len > 0u) {
        uint32_t fg = im_engine_states_sample_color(&t->sm, t->is_on ? "OnContentPresenter" : "OffContentPresenter",
                                             "Foreground", now_ms,
                                             im_brush_over(&surface->palette, IM_BRUSH_ToggleSwitchContentForeground, 0, IM_ONE, s));
        im_fixed fs = tg_scaled(14 * IM_ONE, s);
        im_fixed gap = tg_scaled(12 * IM_ONE, s);
        im_fixed avail_w = (bounds.right - bounds.left) - track_w - gap;
        if (avail_w > 0) {
            im_text_style tst = {
                .font = t->font,
                .font_size = fs,
                .line_height = 0,
                .max_width = avail_w,
                .align = IM_TEXT_ALIGN_LEFT,
                .wrap = IM_TEXT_NO_WRAP,
                .color = fg,
                .kerning = true,
                .base_dir = rtl ? IM_BIDI_BASE_RTL : IM_BIDI_BASE_LTR
            };
            im_text_layout layout;
            if (im_text_layout_build(&layout, alloc, txt, txt_len, &tst)) {
                im_fixed tx = rtl ? (pill.left - gap - layout.width) : (pill.right + gap);
                im_fixed ty = bounds.top + ((bounds.bottom - bounds.top) - layout.height) / 2;
                (void)im_text_layout_draw(surface, alloc, &layout, &tst, tx, ty);
                im_text_layout_destroy(&layout);
            }
        }
    }

    if (im_engine_node_shows_focus_visual(t->node)) {
        (void)im_engine_input_draw_focus_visual(surface, t->node);
    }
}

static im_peer_result tg_peer_toggle(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx) {
    (void)tree;
    (void)peer;
    im_toggle *t = (im_toggle *)ctx;
    if (!t) return IM_PEER_ERR_INVALID;
    if (!t->is_enabled) return IM_PEER_ERR_DISABLED;
    t->is_on = !t->is_on;
    t->drag_offset = t->is_on ? (IM_TOGGLE_KNOB_TRAVEL_DIP * IM_ONE) : 0;
    (void)tg_sync_common(t, 0u);
    (void)tg_sync_toggle_and_content(t, 0u);
    (void)tg_fire_toggled(t);
    return IM_PEER_OK;
}

static im_peer_result tg_peer_get_state(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                        im_peer_toggle_state *out_state) {
    (void)tree;
    (void)peer;
    im_toggle *t = (im_toggle *)ctx;
    if (!t || !out_state) return IM_PEER_ERR_INVALID;
    *out_state = t->is_on ? IM_TOGGLE_STATE_ON : IM_TOGGLE_STATE_OFF;
    return IM_PEER_OK;
}

static void tg_peer_on_removed(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx) {
    im_toggle *t = (im_toggle *)ctx;
    if (t && t->peer_tree == tree && t->peer_id == peer) {
        t->peer_tree = NULL;
        t->peer_id = IM_PEER_NONE;
    }
}

static const im_peer_pattern_ops g_toggle_peer_ops = {
    .toggle = tg_peer_toggle,
    .get_toggle_state = tg_peer_get_state
};

im_peer_result im_toggle_create_peer(im_toggle *t, im_peer_tree *tree, im_peer_id parent, im_peer_id *out_id) {
    if (!t || !tree || !out_id) return IM_PEER_ERR_INVALID;
    *out_id = IM_PEER_NONE;
    im_peer_tree *old_tree = NULL;
    im_peer_id old_id = IM_PEER_NONE;
    if (t->peer_tree && t->peer_id != IM_PEER_NONE && im_peer_is_alive(t->peer_tree, t->peer_id)) {
        if (t->peer_tree == tree) {
            *out_id = t->peer_id;
            return IM_PEER_OK;
        }
        old_tree = t->peer_tree;
        old_id = t->peer_id;
    }
    im_peer_desc desc;
    for (size_t i = 0u; i < sizeof(desc); i++) ((unsigned char *)&desc)[i] = 0u;
    desc.role = IM_ROLE_TOGGLESWITCH;
    desc.state_flags = IM_PEER_STATE_CONTROL_ELEMENT | IM_PEER_STATE_CONTENT_ELEMENT |
                       IM_PEER_STATE_KEYBOARD_FOCUSABLE | (t->is_enabled ? IM_PEER_STATE_ENABLED : 0u);
    desc.ui_node = t->node;
    desc.inventory_id = IM_TOGGLE_INVENTORY_ID;
    desc.class_name = "ToggleSwitch";
    if (t->header && t->header_len > 0u) {
        desc.header_text = t->header;
        desc.header_text_len = t->header_len;
    }
    desc.pattern_mask = IM_PAT_TOGGLE;
    desc.pattern_ops = &g_toggle_peer_ops;
    desc.pattern_ctx = t;
    desc.on_removed = tg_peer_on_removed;
    im_peer_id id = IM_PEER_NONE;
    im_peer_result r = im_peer_create(tree, parent, &desc, &id);
    if (r != IM_PEER_OK) return r;
    t->peer_tree = tree;
    t->peer_id = id;
    if (old_tree && old_id != IM_PEER_NONE) {
        (void)im_peer_remove(old_tree, old_id);
        if (!im_peer_is_alive(tree, id)) {
            if (t->peer_tree == tree && t->peer_id == id) {
                t->peer_tree = NULL;
                t->peer_id = IM_PEER_NONE;
            }
            return IM_PEER_ERR_REMOVED;
        }
    }
    *out_id = id;
    return IM_PEER_OK;
}
