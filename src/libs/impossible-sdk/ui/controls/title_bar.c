/* Pinned WinUI TitleBar.cpp, TitleBar.xaml and TitleBarAutomationPeer.cpp (MIT). */
#include "controls/title_bar.h"
#include "paragraph.h"
#include "layer.h"

const char *im_template_title_bar(void) {
    return IM_TITLE_BAR_TEMPLATE_KEY;
}

static size_t length(const char *text) {
    size_t n = 0;
    if (text) while (text[n]) ++n;
    return n;
}

static bool valid_text(const char *text) {
    size_t n = length(text);
    for (size_t i = 0; i < n;) {
        uint32_t cp;
        size_t used = im_utf8_decode(text + i, n - i, &cp);
        if (!used || (cp == 0xfffdu && (used != 3 || (unsigned char)text[i] != 0xefu))) return false;
        i += used;
    }
    return true;
}

static void clicked(im_button *button, IM_CONTEXT void *ctx) {
    im_title_bar *bar = (im_title_bar *)ctx;
    if (bar->request) bar->request(button == bar->buttons ? IM_TITLE_BACK : IM_TITLE_PANE, bar->ctx);
}

void im_title_bar_init(im_title_bar *bar) {
    if (!bar) return;
    for (size_t i = 0; i < sizeof(*bar); ++i) ((unsigned char *)bar)[i] = 0;
    bar->options.text_scale = 100;
    bar->focus = IM_TITLE_OUTSIDE;
    im_engine_states_init(&bar->states, IM_ENGINE_TEMPLATE_TITLE_BAR, &bar->options.palette);
    for (int i = 0; i < 2; ++i) {
        im_button *b = &bar->buttons[i];
        im_button_init(b, IM_BUTTON_SUBTLE, &bar->options.palette);
        b->on_click = clicked;
        b->on_click_ctx = bar;
        const char *label = i == IM_TITLE_BACK ? "Go back" : "Toggle navigation";
        im_button_set_label(b, NULL, label, length(label));
        im_button_set_enabled(b, false, 0);
    }
}

static void release_snapshot(im_title_bar *bar) {
    if (bar->snapshot) {
        im_allocator a = bar->options.alloc;
        a.free(a.ctx, bar->snapshot, bar->options.region_count * sizeof(*bar->snapshot));
        bar->snapshot = NULL;
    }
}

void im_title_bar_destroy(im_title_bar *bar) {
    if (!bar) return;
    if (bar->tree) (void)im_peer_remove(bar->tree, bar->peer);
    for (int i = 0; i < 2; ++i) im_button_destroy(&bar->buttons[i]);
    release_snapshot(bar);
    bar->options.region_count = 0;
    bar->request = NULL;
}

static bool valid_regions(const im_title_region *regions, size_t count) {
    if (count > INT32_MAX || count > SIZE_MAX / sizeof(*regions) || (count && !regions)) return false;
    for (size_t i = 0; i < count; ++i) {
        const im_title_region *r = &regions[i];
        if (r->parent < -1 || r->parent >= (int)i || (unsigned)r->drag > IM_TITLE_INTERACTIVE ||
            r->bounds.left > r->bounds.right || r->bounds.top > r->bounds.bottom) return false;
    }
    return true;
}

static bool set_regions(im_title_bar *bar, const im_title_bar_options *o) {
    im_title_region *copy = NULL;
    if (!o->auto_refresh && o->region_count) {
        im_allocator a = o->alloc;
        if (!a.alloc || !a.free) return false;
        copy = a.alloc(a.ctx, o->region_count * sizeof(*copy));
        if (!copy) return false;
        for (size_t i = 0; i < o->region_count; ++i) copy[i] = o->regions[i];
    }
    release_snapshot(bar);
    bar->snapshot = copy;
    bar->options = *o;
    return true;
}

bool im_title_bar_recompute(im_title_bar *bar, const im_title_region *regions, size_t count) {
    if (!bar || !valid_regions(regions, count)) return false;
    im_title_bar_options options = bar->options;
    options.regions = regions;
    options.region_count = count;
    return set_regions(bar, &options);
}

const char *im_title_bar_tooltip(const im_title_bar *bar, im_title_part part) {
    if (!bar || (unsigned)part > IM_TITLE_PANE) return NULL;
    im_rect r = bar->layout.parts[part];
    return r.right > r.left ? bar->buttons[part].label : NULL;
}

static bool valid_slot(im_title_slot slot) {
    return slot.width >= 0 && slot.height >= 0;
}

static im_fixed lesser(im_fixed a, im_fixed b) { return a < b ? a : b; }

static im_rect place(im_fixed x, im_fixed width, im_fixed height, im_fixed bar_height) {
    im_fixed y = (bar_height - height) / 2;
    return (im_rect){x, y, x + width, y + height};
}

/* The Windows setting stops at 225%. Explicit control scaling can go to 300%. */
static im_text_style caption_style(const im_title_bar_options *o) {
    im_text_style t = o->caption;
    if (o->text_scale <= IM_APPEARANCE_TEXT_SCALE_MAX) {
        t = im_text_style_scaled(&o->caption, o->text_scale);
    } else {
        t.font_size = (im_fixed)(((int64_t)t.font_size * o->text_scale + 50) / 100);
        t.line_height = (im_fixed)(((int64_t)t.line_height * o->text_scale + 50) / 100);
    }
    if (!t.line_height && t.font && t.font->hhea_height)
        t.line_height = im_font_scale_units(t.font, t.font->hhea_height, t.font_size);
    return t;
}

static bool measure(const im_title_bar_options *o, const char *text, im_fixed *width, im_fixed *line) {
    *width = *line = 0;
    if (!text || !*text) return true;
    if (!o->caption.font || !o->alloc.alloc || !o->alloc.realloc || !o->alloc.free) return false;
    im_text_style style = caption_style(o);
    style.max_width = 0;
    style.wrap = IM_TEXT_NO_WRAP;
    return im_text_layout_measure(o->alloc, text, length(text), &style, width, line) && *width >= 0 && *line >= 0;
}

static bool expanded_height(const im_title_bar_options *o) {
    return o->content.present || o->left.present || o->right.present || o->tablet;
}

static bool arrange(const im_title_bar_options *o, im_title_layout *layout) {
    if (o->width < 0 || o->left_inset < 0 || o->right_inset < 0 ||
        o->left_inset > o->width - o->right_inset || (unsigned)o->palette.theme > IM_CONTRAST ||
        (unsigned)o->icon >= IM_ICON_COUNT || (unsigned)o->density > 1 ||
        o->text_scale < 100 || o->text_scale > 300 || o->caption.font_size < 0 ||
        o->caption.font_size > INT32_MAX / 3 || o->caption.line_height < 0 ||
        o->caption.line_height > INT32_MAX / 3 || !valid_slot(o->left) ||
        !valid_slot(o->right) || !valid_slot(o->content) || !valid_regions(o->regions, o->region_count) ||
        !valid_text(o->title) || !valid_text(o->subtitle) || !valid_text(o->name)) return false;
    const im_picture *image = o->icon_picture;
    if (image && (o->icon != IM_ICON_NONE || !image->pixels || image->width <= 0 ||
                  image->height <= 0 || image->stride_pixels < image->width)) return false;
    im_fixed title, subtitle, title_line, subtitle_line;
    if (!measure(o, o->title, &title, &title_line) || !measure(o, o->subtitle, &subtitle, &subtitle_line)) return false;

    const im_palette *p = &o->palette;
    im_fixed h = im_value(p, expanded_height(o) ? IM_VALUE_TitleBarExpandedHeight : IM_VALUE_TitleBarCompactHeight)[0];
    if (title_line > h) h = title_line;
    if (subtitle_line > h) h = subtitle_line;
    layout->height = o->fullscreen ? 0 : h;
    if (o->fullscreen) return true;
    /* TitleBar::UpdatePadding replaces the two XAML column widths with
       the window insets, including zero. Button margins are additional. */
    im_fixed x = o->flow_rtl ? o->right_inset : o->left_inset;
    im_fixed end = o->width - (o->flow_rtl ? o->left_inset : o->right_inset);
    im_rect *r = layout->parts;
    end -= lesser(end - x, im_value(p, IM_VALUE_TitleBarMinDragRegionWidth)[0]);
    if (o->right.present) {
        im_fixed w = lesser(end - x, o->right.width);
        end -= w;
        r[IM_TITLE_RIGHT] = place(end, w, lesser(h, o->right.height), h);
    }
    for (int i = 0; i < 2; ++i) {
        if (!(i == IM_TITLE_BACK ? o->back : o->pane)) continue;
        im_fixed m = 2 * IM_ONE; /* Both button styles have Margin=2. */
        x += lesser(end - x, m);
        im_fixed w = lesser(end - x, im_value(p, i == IM_TITLE_BACK ?
            IM_VALUE_TitleBarBackButtonWidth : IM_VALUE_TitleBarPaneToggleButtonWidth)[0]);
        if (w < IM_TOUCH_MIN_DIP * IM_ONE) break;
        r[i] = place(x, w, h - 2 * m, h);
        x += w;
        x += lesser(end - x, m);
    }
    if (o->left.present) {
        im_fixed w = lesser(end - x, o->left.width);
        r[IM_TITLE_LEFT] = place(x, w, lesser(h, o->left.height), h);
        x += w;
    }
    x += lesser(end - x, im_value(p, !o->density && o->back == o->pane ? IM_VALUE_TitleBarLeftHeaderPaddingWidth :
                                 IM_VALUE_TitleBarHeaderNegativeInsetPaddingWidth)[0]);
    if (o->icon_picture || o->icon != IM_ICON_NONE) {
        im_fixed w = lesser(end - x, im_value(p, IM_VALUE_TitleBarIconMaxWidth)[0]);
        r[IM_TITLE_ICON] = place(x, w, w, h);
        x += w;
        x += lesser(end - x, im_value(p, IM_VALUE_TitleBarIconMargin)[2]);
    }
    im_fixed label_start = x;
    for (int i = IM_TITLE_TEXT; i <= IM_TITLE_SUBTITLE; ++i) {
        im_fixed w = i == IM_TITLE_TEXT ? title : subtitle;
        if (!w) continue;
        w = lesser(w, end - x);
        im_fixed line = i == IM_TITLE_TEXT ? title_line : subtitle_line;
        r[i] = place(x, w, line, h);
        x += w;
        /* The XAML Auto column reserves a whole DIP for the final fraction. */
        if (w % IM_ONE) x += lesser(end - x, IM_ONE - w % IM_ONE);
        x += lesser(end - x, im_value(p, i == IM_TITLE_TEXT ? IM_VALUE_TitleBarTitleMargin :
                                     IM_VALUE_TitleBarSubtitleMargin)[2]);
    }
    if (o->content.present) {
        if (o->content.width >= end - x) {
            layout->compact = true;
            layout->compact_threshold = o->width;
            x = label_start;
            r[IM_TITLE_TEXT] = r[IM_TITLE_SUBTITLE] = (im_rect){0};
            end -= lesser(end - x, im_value(p, IM_VALUE_TitleBarCompactContentMargin)[2]);
        }
        im_fixed w = lesser(end - x, o->content.width);
        if (!layout->compact) x += (end - x - w) / 2;
        r[IM_TITLE_CONTENT] = place(x, w, lesser(h, o->content.height), h);
    }
    if (o->flow_rtl) {
        for (int i = 0; i < IM_TITLE_PART_COUNT; ++i) {
            if (r[i].right == 0) continue;
            im_fixed left = r[i].left;
            r[i].left = o->width - r[i].right;
            r[i].right = o->width - left;
        }
    }
    return true;
}

bool im_title_bar_measure(const im_title_bar_options *options, im_title_layout *out) {
    im_title_layout layout = {0};
    if (!options || !out || !arrange(options, &layout)) return false;
    *out = layout;
    return true;
}

static void im_state_title_bar(im_title_bar *bar, uint32_t now) {
    const im_title_bar_options *o = &bar->options;
    static const char *const names[IM_TITLE_PART_COUNT][3] = {
        {"BackButtonCollapsed", "BackButtonVisible", "BackButtonDeactivated"},
        {"PaneToggleButtonCollapsed", "PaneToggleButtonVisible", "PaneToggleButtonDeactivated"},
        {"LeftHeaderCollapsed", "LeftHeaderVisible", "LeftHeaderDeactivated"},
        {"IconCollapsed", "IconVisible", "IconDeactivated"},
        {"TitleTextCollapsed", "TitleTextVisible", "TitleTextDeactivated"},
        {"SubtitleTextCollapsed", "SubtitleTextVisible", "SubtitleTextDeactivated"},
        {"ContentCollapsed", "ContentVisible", "ContentDeactivated"},
        {"RightHeaderCollapsed", "RightHeaderVisible", "RightHeaderDeactivated"}
    };
    for (int i = 0; i < IM_TITLE_PART_COUNT; ++i) {
        im_rect r = bar->layout.parts[i];
        unsigned state = r.right <= r.left ? 0u : o->inactive ? 2u : 1u;
        im_engine_states_go_to(&bar->states, names[i][state], now);
    }
    im_engine_states_go_to(&bar->states, expanded_height(o) ?
                           "ExpandedHeight" : "CompactHeight", now);
    im_engine_states_go_to(&bar->states, bar->layout.compact ? "Compact" : "Expanded", now);
    im_engine_states_go_to(&bar->states, !o->density && o->back == o->pane ? "DefaultSpacing" : "NegativeInsetSpacing", now);
}

static void set_focus(im_title_bar *bar, im_title_part part, uint32_t now) {
    if (bar->focus != part && (unsigned)bar->focus <= IM_TITLE_PANE)
        im_button_on_focus_lost(&bar->buttons[bar->focus], now);
    bar->focus = part;
    if (part == IM_TITLE_OUTSIDE) bar->keyboard_focus = false;
    im_peer_tree *tree = bar->tree;
    if (!tree) return;
    if ((unsigned)part <= IM_TITLE_PANE)
        (void)im_peer_set_focus(tree, bar->buttons[part].peer_id);
    else if (tree->focused_peer == bar->buttons[0].peer_id || tree->focused_peer == bar->buttons[1].peer_id)
        (void)im_peer_set_focus(tree, IM_PEER_NONE);
}

static void cancel(im_title_bar *bar, uint32_t now) {
    for (int i = 0; i < 2; ++i) im_button_on_focus_lost(&bar->buttons[i], now);
    set_focus(bar, IM_TITLE_OUTSIDE, now);
}

static im_peer_result sync_children(im_title_bar *bar);

bool im_title_bar_update(im_title_bar *bar, const im_title_bar_options *o, uint32_t now) {
    im_title_layout layout = {0};
    if (!bar || !o || !arrange(o, &layout)) return false;
    im_title_part focus = bar->focus;
    if (layout.compact && bar->layout.compact && o->width <= bar->layout.compact_threshold)
        layout.compact_threshold = bar->layout.compact_threshold;
    if (!set_regions(bar, o)) return false;
    for (int i = 0; i < 2; ++i) {
        im_rect a = bar->layout.parts[i], b = layout.parts[i];
        if (a.left != b.left || a.top != b.top || a.right != b.right || a.bottom != b.bottom || o->inactive)
            im_button_on_focus_lost(&bar->buttons[i], now);
    }
    bar->layout = layout;
    im_engine_states_refresh_theme(&bar->states, &o->palette, now);
    im_engine_states_set_reduced_motion(&bar->states, o->reduced_motion, now);
    im_state_title_bar(bar, now);
    for (int i = 0; i < 2; ++i) {
        im_button *b = &bar->buttons[i];
        im_button_refresh_theme(b, &o->palette, now);
        im_engine_states_set_reduced_motion(&b->sm, o->reduced_motion, now);
        im_button_set_enabled(b, layout.parts[i].right > layout.parts[i].left && (i == IM_TITLE_BACK ? o->back && !o->back_disabled : o->pane), now);
    }
    if ((unsigned)focus <= IM_TITLE_PANE && (o->inactive || !bar->buttons[focus].is_enabled))
        set_focus(bar, IM_TITLE_OUTSIDE, now);
    if (bar->tree) {
        im_peer_tree *tree = bar->tree;
        im_peer_id id = bar->peer;
        uint32_t flags = IM_PEER_STATE_CONTROL_ELEMENT | IM_PEER_STATE_ENABLED;
        if (o->fullscreen) flags |= IM_PEER_STATE_OFFSCREEN;
        if (im_peer_set_name(tree, id, o->name, length(o->name)) != IM_PEER_OK ||
            im_peer_set_content(tree, id, o->title, length(o->title)) != IM_PEER_OK ||
            im_peer_set_bounds(tree, id, (im_rect){0, 0, o->width, layout.height}) != IM_PEER_OK ||
            im_peer_set_state_flags(tree, id, flags) != IM_PEER_OK || sync_children(bar) != IM_PEER_OK) {
            (void)im_peer_remove(tree, id);
            return false;
        }
    }
    return true;
}

static bool inside(im_rect r, im_fixed x, im_fixed y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

static bool interactive(const im_title_bar *bar, im_fixed x, im_fixed y) {
    const im_title_bar_options *o = &bar->options;
    const im_title_region *regions = bar->snapshot ? bar->snapshot : o->regions;
    for (size_t i = 0; i < o->region_count; ++i) {
        const im_title_region *r = regions + i;
        if (r->hidden || r->ignore_input || r->drag == IM_TITLE_DRAGGABLE ||
            !inside(r->bounds, x, y)) continue;
        bool explicit_client = r->drag == IM_TITLE_INTERACTIVE;
        if (!explicit_client && (!r->control || r->disabled)) continue;
        int j = r->parent;
        size_t limit = i;
        while (j >= 0 && (size_t)j < limit) {
            const im_title_region *parent = regions + j;
            if (parent->hidden || parent->ignore_input ||
                !inside(parent->bounds, x, y) ||
                (parent->drag == IM_TITLE_DRAGGABLE && (parent->control || !explicit_client))) break;
            limit = (size_t)j;
            j = parent->parent;
        }
        if (j == -1) return true;
    }
    return false;
}

static im_rect on_touch(im_rect r) {
    if (r.right > r.left && r.bottom - r.top < IM_TOUCH_MIN_DIP * IM_ONE) {
        r.bottom = IM_TOUCH_MIN_DIP * IM_ONE;
        r.top = 0;
    }
    return r;
}

im_title_part im_title_bar_hit(const im_title_bar *bar, im_fixed x, im_fixed y, im_pointer_device device) {
    if (!bar || x < 0 || x >= bar->options.width || y < 0 || !bar->layout.height) return IM_TITLE_OUTSIDE;
    const im_title_bar_options *o = &bar->options;
    const im_rect *r = bar->layout.parts;
    if (x < o->left_inset || x >= o->width - o->right_inset)
        return y < bar->layout.height ? IM_TITLE_NATIVE : IM_TITLE_OUTSIDE;
    for (int i = 0; i < 2; ++i) {
        im_rect bounds = device == IM_DEVICE_TOUCH ? on_touch(r[i]) : r[i];
        if (bar->buttons[i].is_enabled && inside(bounds, x, y)) return (im_title_part)i;
    }
    if (y >= bar->layout.height) return IM_TITLE_OUTSIDE;
    if (inside(r[IM_TITLE_ICON], x, y)) return IM_TITLE_ICON;
    if (inside(r[IM_TITLE_LEFT], x, y) || inside(r[IM_TITLE_RIGHT], x, y)) return IM_TITLE_CLIENT;
    im_rect content = r[IM_TITLE_CONTENT];
    if (inside(content, x, y) && interactive(bar, x - content.left, y - content.top)) return IM_TITLE_CLIENT;
    return IM_TITLE_DRAG;
}

bool im_title_bar_focus(im_title_bar *bar, im_title_part part, uint32_t now) {
    if (!bar || (unsigned)part > IM_TITLE_PANE || !bar->buttons[part].is_enabled ||
        !im_title_bar_tooltip(bar, part)) return false;
    bar->keyboard_focus = false;
    set_focus(bar, part, now);
    return true;
}

bool im_title_bar_activate(im_title_bar *ctl) {
    if (!ctl || ctl->focus > IM_TITLE_PANE || !ctl->buttons[ctl->focus].is_enabled) return false;
    im_input_event enter = {.kind = IM_INPUT_KEY_DOWN, .key = IM_VK_RETURN};
    return im_button_handle_event(&ctl->buttons[ctl->focus], &enter, ctl->layout.parts[ctl->focus],
                                  IM_ONE, NULL, 0, NULL);
}

static bool on_key(im_title_bar *bar, const im_input_event *ev) {
    if (ev->mods & IM_INPUT_MOD_ALT) {
        if (ev->kind != IM_INPUT_KEY_DOWN || ev->key != IM_VK_LEFT || !bar->buttons[0].is_enabled)
            return false; /* Alt-Space belongs to the window manager. */
        if (ev->mods & (IM_INPUT_MOD_CTRL | IM_INPUT_MOD_SHIFT)) return false;
        if (ev->key_repeat) return true;
        /* An accelerator invokes the action without moving keyboard focus. */
        im_input_event enter = {.kind = IM_INPUT_KEY_DOWN, .key = IM_VK_RETURN};
        return im_button_handle_event(&bar->buttons[0], &enter, bar->layout.parts[0],
                                      IM_ONE, NULL, ev->timestamp_ms, NULL);
    }
    if (ev->kind == IM_INPUT_KEY_DOWN && ev->key == IM_VK_TAB && !(ev->mods & IM_INPUT_MOD_CTRL)) {
        int step = ev->mods & IM_INPUT_MOD_SHIFT ? -1 : 1;
        int i = bar->focus <= IM_TITLE_PANE ? (int)bar->focus : (step > 0 ? -1 : 2);
        /* Move directly between buttons. Do not publish an intermediate
           focus-loss event while traversal still needs the control. */
        for (i += step; i >= 0 && i < 2; i += step) {
            if (bar->buttons[i].is_enabled) {
                bar->keyboard_focus = true;
                set_focus(bar, (im_title_part)i, ev->timestamp_ms);
                return true;
            }
        }
        cancel(bar, ev->timestamp_ms);
        return false;
    }
    if (bar->focus > IM_TITLE_PANE) return false;
    return im_button_handle_event(&bar->buttons[bar->focus], ev, bar->layout.parts[bar->focus],
                                  IM_ONE, NULL, ev->timestamp_ms, NULL);
}

static bool on_pen(const im_input_event *ev) {
    return !(ev->pointer_valid_mask & IM_POINTER_HAS_PEN_FLAGS) ||
           !(ev->pen_flags & (IM_PEN_FLAG_BARREL | IM_PEN_FLAG_ERASER));
}

static bool on_pointer(im_title_bar *bar, const im_input_event *ev, im_fixed scale) {
    for (int i = 0; i < 2; ++i)
        if (bar->buttons[i].pointer_pressed && bar->buttons[i].active_pointer_id != ev->pointer_id)
            return false;
    if (ev->device == IM_DEVICE_PEN && !on_pen(ev)) {
        cancel(bar, ev->timestamp_ms);
        return false;
    }
    int64_t x = (int64_t)ev->dev_x * IM_ONE / scale, y = (int64_t)ev->dev_y * IM_ONE / scale;
    im_title_part part = x < 0 || x > INT32_MAX || y < 0 || y > INT32_MAX ? IM_TITLE_OUTSIDE :
        im_title_bar_hit(bar, (im_fixed)x, (im_fixed)y, ev->device);
    for (int i = 0; i < 2; ++i) {
        im_button *b = &bar->buttons[i];
        if (b->pointer_pressed) {
            part = (im_title_part)i;
        } else if (part != (im_title_part)i) {
            im_button_set_hover(b, false, ev->timestamp_ms);
        }
    }
    if (part > IM_TITLE_PANE) return false;
    im_rect bounds = bar->layout.parts[part];
    if (ev->device == IM_DEVICE_TOUCH) bounds = on_touch(bounds);
    bool handled = im_button_handle_event(&bar->buttons[part], ev, bounds, scale, NULL, ev->timestamp_ms, NULL);
    /* Focus listeners can cancel the press or destroy the bar synchronously.
       Publish focus last so no pending press is armed after the callback. */
    if (handled && ev->kind == IM_INPUT_POINTER_DOWN) {
        bar->keyboard_focus = false;
        set_focus(bar, part, ev->timestamp_ms);
    }
    return handled;
}

bool im_title_bar_input(im_title_bar *bar, const im_input_event *ev, im_fixed scale) {
    if (!bar || !ev || scale <= 0) return false;
    switch (ev->kind) {
    case IM_INPUT_DPI_CHANGED:
    case IM_INPUT_FOCUS_LOST:
        cancel(bar, ev->timestamp_ms);
        return false;
    case IM_INPUT_KEY_DOWN:
    case IM_INPUT_KEY_UP:
        return on_key(bar, ev);
    case IM_INPUT_POINTER_DOWN:
    case IM_INPUT_POINTER_UP:
    case IM_INPUT_POINTER_MOVE:
    case IM_INPUT_POINTER_CANCEL:
        return on_pointer(bar, ev, scale);
    default: return false;
    }
}

static void removed(im_peer_tree *tree, im_peer_id id, IM_CONTEXT void *ctx) {
    im_title_bar *bar = (im_title_bar *)ctx;
    if (bar->tree == tree && bar->peer == id) {
        bar->tree = NULL;
        bar->peer = IM_PEER_NONE;
        for (int i=0; i<3; ++i) bar->visuals[i] = IM_PEER_NONE;
    }
}

static im_peer_result caption_document(im_peer_tree *tree, im_peer_id id, IM_CONTEXT void *ctx,
                                       char *buf, size_t cap, size_t *len) {
    (void)ctx;
    return im_peer_compute_name(tree,id,buf,cap,len);
}

static im_peer_result sync_children(im_title_bar *bar) {
    im_peer_tree *tree = bar->tree;
    im_peer_id previous = IM_PEER_NONE;
    for (int i = 0; i < 2; ++i) {
        im_button *button = bar->buttons + i;
        const char *tip = im_title_bar_tooltip(bar, (im_title_part)i);
        if (!tip) {
            if (button->peer_tree) {
                im_peer_result r = im_peer_remove(tree, button->peer_id);
                if (r != IM_PEER_OK) return r;
            }
            continue;
        }
        im_peer_id child;
        im_peer_result r = im_button_create_peer(button, tree, bar->peer, &child);
        if (r != IM_PEER_OK) return r;
        const char *part = i == IM_TITLE_BACK ? "PART_BackButton" : "PART_PaneToggleButton";
        r = im_peer_set_automation_id(tree, child, part, length(part));
        if (r != IM_PEER_OK) return r;
        r = im_peer_set_tooltip(tree, child, tip, length(tip), false);
        if (r != IM_PEER_OK) return r;
        r = im_peer_set_bounds(tree, child, bar->layout.parts[i]);
        if (r != IM_PEER_OK) return r;
        r = im_peer_move_after(tree,child,previous);
        if (r != IM_PEER_OK) return r;
        previous = child;
    }
    static const im_peer_pattern_ops label_ops = {.text_get_document=caption_document};
    for (int i=0; i<3; ++i) {
        im_rect bounds = bar->layout.parts[IM_TITLE_ICON+i];
        im_peer_id id = bar->visuals[i];
        bool alive = id && im_peer_is_alive(tree,id);
        im_peer_result r;
        if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) {
            if (alive && (r = im_peer_remove(tree,id)) != IM_PEER_OK) return r;
            bar->visuals[i] = IM_PEER_NONE;
            continue;
        }
        const char *text = i==1 ? bar->options.title : i==2 ? bar->options.subtitle : NULL;
        if (!alive) {
            im_peer_desc desc = {
                .role=i ? IM_ROLE_TEXT : IM_ROLE_IMAGE, .bounds=bounds,
                .class_name=i ? "TextBlock" : "Image",
                .automation_id=i==1 ? "PART_TitleText" : i==2 ? "PART_SubtitleText" : NULL,
                .state_flags=IM_PEER_STATE_ENABLED|IM_PEER_STATE_CONTROL_ELEMENT,
                .content_text=text, .content_text_len=length(text),
                .pattern_mask=i ? IM_PAT_TEXT : IM_PAT_NONE, .pattern_ops=i ? &label_ops : NULL
            };
            if ((r = im_peer_create(tree,bar->peer,&desc,&id)) != IM_PEER_OK) return r;
            bar->visuals[i] = id;
        } else {
            if ((r = im_peer_set_bounds(tree,id,bounds)) != IM_PEER_OK) return r;
            if (i && (r = im_peer_set_content(tree,id,text,length(text))) != IM_PEER_OK) return r;
        }
        if ((r = im_peer_move_after(tree,id,previous)) != IM_PEER_OK) return r;
        previous = id;
    }
    return IM_PEER_OK;
}

im_peer_result im_title_bar_create_peer(im_title_bar *bar, im_peer_tree *tree, im_peer_id parent, im_peer_id *out_id) {
    if (!bar || !tree || !out_id) return IM_PEER_ERR_INVALID;
    if (bar->tree) {
        if (bar->tree != tree) return IM_PEER_ERR_TREE_MISMATCH;
        *out_id = bar->peer;
        return IM_PEER_OK;
    }
    *out_id = IM_PEER_NONE;
    im_peer_desc desc = {0};
    desc.role = IM_ROLE_TITLEBAR;
    desc.class_name = "TitleBar";
    desc.inventory_id = IM_TITLE_BAR_INVENTORY_ID;
    desc.state_flags = IM_PEER_STATE_CONTROL_ELEMENT | IM_PEER_STATE_ENABLED;
    if (bar->options.fullscreen) desc.state_flags |= IM_PEER_STATE_OFFSCREEN;
    desc.explicit_name = bar->options.name;
    desc.content_text = bar->options.title;
    desc.content_text_len = length(bar->options.title);
    desc.bounds = (im_rect){0, 0, bar->options.width, bar->layout.height};
    desc.on_removed = removed;
    desc.pattern_ctx = bar;
    im_peer_result result = im_peer_create(tree, parent, &desc, &bar->peer);
    if (result != IM_PEER_OK) return result;
    bar->tree = tree;
    result = sync_children(bar);
    if (result != IM_PEER_OK) {
        (void)im_peer_remove(tree, bar->peer);
        return result;
    }
    *out_id = bar->peer;
    /* Focus notification can release the whole control synchronously. */
    if ((unsigned)bar->focus <= IM_TITLE_PANE) set_focus(bar, bar->focus, 0);
    return IM_PEER_OK;
}

static im_fixed pixels(im_fixed dip, im_fixed scale) {
    int64_t v = ((int64_t)dip * scale + IM_ONE / 2) / IM_ONE;
    return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (im_fixed)v;
}

static im_rect device_rect(im_rect r, im_fixed scale) {
    return (im_rect){pixels(r.left, scale), pixels(r.top, scale), pixels(r.right, scale), pixels(r.bottom, scale)};
}

static bool draw_label(const im_title_bar_options *o, im_surface *s, im_rect rect, const char *text,
                       enum im_brush_id brush) {
    im_text_style t = caption_style(o);
    size_t n = length(text);
    if (n > UINT32_MAX) return false;
    im_para_run run = {
        .byte_end = (uint32_t)n, .font = t.font, .font_size = pixels(t.font_size, s->scale),
        .color = im_brush_over(&o->palette, brush, 0, rect.bottom, s->scale),
        .kerning = t.kerning, .letter_spacing = pixels(t.letter_spacing, s->scale),
        .features = t.features, .feature_count = t.feature_count, .fallback = t.fallback,
        .lang_tag = t.lang_tag, .script_tag = t.script_tag
    };
    im_para_style style = {
        .max_width = rect.right - rect.left, .line_height = pixels(t.line_height, s->scale),
        .max_lines = 1, .trim = IM_PARA_TRIM_CHAR_ELLIPSIS, .wrap = IM_PARA_NO_WRAP,
        .align = o->flow_rtl ? IM_PARA_ALIGN_RIGHT : IM_PARA_ALIGN_LEFT,
        .base_dir = o->flow_rtl ? IM_BIDI_BASE_RTL : IM_BIDI_BASE_LTR
    };
    im_paragraph para;
    if (!im_paragraph_build(&para, o->alloc, text, n, &run, 1, &style)) return false;
    bool ok = im_paragraph_draw(s, o->alloc, &para, rect.left,
                                rect.top + (rect.bottom - rect.top - para.height) / 2);
    im_paragraph_destroy(&para);
    return ok;
}

static bool draw_button(const im_title_bar *bar, im_surface *s, int i, im_rect r) {
    static const enum im_brush_id background[2][4] = {
        {IM_BRUSH_TitleBarBackButtonBackground, IM_BRUSH_TitleBarBackButtonBackgroundPointerOver,
         IM_BRUSH_TitleBarBackButtonBackgroundPressed, IM_BRUSH_TitleBarBackButtonBackgroundDisabled},
        {IM_BRUSH_TitleBarPaneToggleButtonBackground, IM_BRUSH_TitleBarPaneToggleButtonBackgroundPointerOver,
         IM_BRUSH_TitleBarPaneToggleButtonBackgroundPressed, IM_BRUSH_TitleBarPaneToggleButtonBackgroundDisabled}
    };
    static const enum im_brush_id foreground[2][4] = {
        {IM_BRUSH_TitleBarBackButtonForeground, IM_BRUSH_TitleBarBackButtonForegroundPointerOver,
         IM_BRUSH_TitleBarBackButtonForegroundPressed, IM_BRUSH_TitleBarBackButtonForegroundDisabled},
        {IM_BRUSH_TitleBarPaneToggleButtonForeground, IM_BRUSH_TitleBarPaneToggleButtonForegroundPointerOver,
         IM_BRUSH_TitleBarPaneToggleButtonForegroundPressed, IM_BRUSH_TitleBarPaneToggleButtonForegroundDisabled}
    };
    const im_title_bar_options *o = &bar->options;
    im_button_state state = im_button_visual_state(bar->buttons + i);
    im_fixed radius = pixels(im_value(&o->palette, IM_VALUE_ControlCornerRadius)[0], s->scale);
    im_radii corners = {radius, radius, radius, radius};
    im_fill(s, r, corners, background[i][state]);
    if (o->palette.theme == IM_CONTRAST)
        im_stroke(s, r, corners, s->scale, IM_BRUSH_SystemControlForegroundBaseHighBrush);
    if (bar->keyboard_focus && bar->focus == (im_title_part)i && !o->inactive)
        (void)im_engine_input_draw_button_focus(s, bar->layout.parts[i]);
    enum im_brush_id fg = o->inactive && state == IM_REST ? IM_BRUSH_TitleBarDeactivatedForegroundBrush :
                         foreground[i][state];
    if (o->accent_title_bars && !o->inactive && o->palette.theme != IM_CONTRAST && state != IM_DISABLED)
        fg = IM_BRUSH_TextOnAccentFillColorPrimaryBrush;
    uint32_t color = im_brush_over(&o->palette, fg, 0, r.bottom, s->scale);
    r = bar->layout.parts[i]; /* The icon renderer takes DIPs. */
    im_fixed size = lesser(16 * IM_ONE, lesser(r.right - r.left, r.bottom - r.top));
    r.left += (r.right - r.left - size) / 2;
    r.top += (r.bottom - r.top - size) / 2;
    r.right = r.left + size;
    r.bottom = r.top + size;
    return im_icon_draw(s, o->alloc, i == IM_TITLE_BACK ? IM_ICON_BACK : IM_ICON_GLOBAL_NAV_BUTTON,
                        IM_ICON_REGULAR, r, color, color, o->flow_rtl);
}

static im_fixed part_opacity(const im_title_bar_options *o) {
    return o->inactive ? im_value(&o->palette, IM_VALUE_TitleBarDeactivatedOpacity)[0] : IM_ONE;
}

static bool draw_slot(const im_title_bar_options *o, im_title_part part, im_surface *surface, im_rect bounds) {
    if (part != IM_TITLE_ICON && !o->draw_slot) return true;
    im_layer_ctx local;
    bool own = !surface->layers;
    if (own && !im_layer_init(&local, surface, o->alloc, 16u * 1024u * 1024u)) return false;
    im_fixed alpha = part_opacity(o);
    uint8_t opacity = (uint8_t)((alpha * 255 + IM_ONE / 2) / IM_ONE);
    bool pushed = im_layer_push(surface->layers, bounds, opacity, true, (im_radii){0}) != IM_LAYER_ERR;
    bool ok = pushed && (part == IM_TITLE_ICON
        ? im_picture_draw(surface, o->icon_picture, bounds, IM_STRETCH_UNIFORM)
        : o->draw_slot(part, surface, bounds, o->slot_ctx));
    if (pushed) im_layer_pop(surface->layers);
    if (own) im_layer_destroy(&local);
    return ok;
}

bool im_title_bar_draw(const im_title_bar *bar, im_surface *surface) {
    if (!bar || !surface || !surface->pixels || surface->scale <= 0) return false;
    if (!bar->layout.height) return true;
    const im_title_bar_options *o = &bar->options;
    if (!o->alloc.alloc || !o->alloc.free || !o->alloc.realloc) return false;
    im_surface s = *surface;
    s.palette = o->palette;
    bool contrast = o->palette.theme == IM_THEME_HIGH_CONTRAST;
    bool accent = o->accent_title_bars && !o->inactive && !contrast;
    if (accent) {
        im_rect bounds = {0, 0, o->width, bar->layout.height};
        im_fill(&s, device_rect(bounds, s.scale), (im_radii){0}, IM_BRUSH_AccentFillColorDefaultBrush);
    }
    enum im_brush_id fg = o->inactive ? IM_BRUSH_TitleBarDeactivatedForegroundBrush : IM_BRUSH_TitleBarForegroundBrush;
    if (accent) fg = IM_BRUSH_TextOnAccentFillColorPrimaryBrush;
    for (int i = 0; i < IM_TITLE_PART_COUNT; ++i) {
        im_rect r = device_rect(bar->layout.parts[i], s.scale);
        if (r.right <= r.left || r.bottom <= r.top) continue;
        if (i == IM_TITLE_BACK || i == IM_TITLE_PANE) {
            if (!draw_button(bar, &s, i, r)) return false;
        } else if (i == IM_TITLE_LEFT || i == IM_TITLE_CONTENT || i == IM_TITLE_RIGHT ||
                   (i == IM_TITLE_ICON && o->icon_picture)) {
            if (!draw_slot(o, (im_title_part)i, &s, r)) return false;
        } else if (i == IM_TITLE_ICON) {
            enum im_brush_id ink = accent ? IM_BRUSH_TextOnAccentFillColorPrimaryBrush : IM_BRUSH_TitleBarForegroundBrush;
            uint32_t color = im_brush_over(&o->palette, ink, 0, r.bottom, s.scale);
            im_fixed opacity = part_opacity(o);
            if (!im_icon_draw_ex(&s, o->alloc, o->icon, IM_ICON_REGULAR, bar->layout.parts[i], color, color, NULL, NULL,
                                 opacity, IM_ONE, o->flow_rtl, false)) return false;
        } else if (i == IM_TITLE_TEXT) {
            if (!draw_label(o, &s, r, o->title, fg)) return false;
        } else if (i == IM_TITLE_SUBTITLE) {
            enum im_brush_id sub = o->inactive ? IM_BRUSH_TitleBarSubtitleDeactivatedForegroundBrush :
                                                 IM_BRUSH_TitleBarSubtitleForegroundBrush;
            if (accent) sub = IM_BRUSH_TextOnAccentFillColorPrimaryBrush;
            if (!draw_label(o, &s, r, o->subtitle, sub)) return false;
        }
    }
    return true;
}
