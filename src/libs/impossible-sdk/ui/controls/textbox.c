/* Impossible UI: compiled WinUI TextBox control with caret, selection, clipboard, undo/redo, and DeleteButton. Portable.
   Ported from pinned microsoft-ui-xaml (MIT):
   - controls/dev/CommonStyles/TextBox_themeresources.xaml
   - dxaml/xcp/core/text/TextBox/TextBoxHelpers.cpp
   - dxaml/xcp/core/text/TextBox/TextSelection.cpp
   - dxaml/xcp/core/text/TextBox/PlainTextPosition.cpp */
#include "controls/textbox.h"
#include "peer_internal.h"
#include "icon.h"
#include "layer.h"
#include "text.h"

/* Bound clipboard paste allocations so a faulty or untrusted engine length cannot overflow need + 1u. */
#define IM_TEXTBOX_MAX_CLIPBOARD_BYTES (16u * 1024u * 1024u)

static im_palette tb_safe_palette(const im_textbox *tb) {
    im_palette pal = { .theme = IM_DARK };
    if (!tb) return pal;
    if (!im_engine_states_palette(&tb->sm, &pal) || (pal.theme != IM_DARK && pal.theme != IM_LIGHT)) {
        im_palette fallback = { .theme = IM_DARK };
        return fallback;
    }
    return pal;
}

static void tb_memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
}

static im_fixed tb_scaled(im_fixed value, im_fixed scale) {
    return (im_fixed)(((int64_t)value * scale + IM_ONE / 2) >> 16);
}

static im_fixed tb_whole(im_fixed value) {
    return (value + IM_ONE / 2) & ~(IM_ONE - 1);
}

static im_fixed tb_dev_to_logical(im_fixed dev, im_fixed scale) {
    if (scale <= 0) return dev;
    return (im_fixed)(((int64_t)dev << 16) / (int64_t)scale);
}

static bool tb_rect_contains(im_rect r, im_fixed x, im_fixed y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

static bool tb_is_enabled(const im_textbox *tb) {
    return tb->is_enabled && (!tb->node || im_engine_node_is_effectively_enabled(tb->node));
}

/* Decode one UTF-8 scalar at s[pos..len]; returns byte length (1..4) or 0 on malformed sequence. */
static size_t tb_utf8_decode_strict(const char *s, size_t len, size_t pos, uint32_t *out_cp) {
    if (!s || pos >= len) return 0u;
    uint8_t b0 = (uint8_t)s[pos];
    if (b0 < 0x80u) {
        if (out_cp) *out_cp = b0;
        return 1u;
    }
    if ((b0 & 0xE0u) == 0xC0u) {
        if (pos + 1u >= len) return 0u;
        uint8_t b1 = (uint8_t)s[pos + 1u];
        if ((b1 & 0xC0u) != 0x80u) return 0u;
        uint32_t cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
        if (cp < 0x80u) return 0u;
        if (out_cp) *out_cp = cp;
        return 2u;
    }
    if ((b0 & 0xF0u) == 0xE0u) {
        if (pos + 2u >= len) return 0u;
        uint8_t b1 = (uint8_t)s[pos + 1u], b2 = (uint8_t)s[pos + 2u];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return 0u;
        uint32_t cp = ((uint32_t)(b0 & 0x0Fu) << 12) | ((uint32_t)(b1 & 0x3Fu) << 6) | (uint32_t)(b2 & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return 0u;
        if (out_cp) *out_cp = cp;
        return 3u;
    }
    if ((b0 & 0xF8u) == 0xF0u) {
        if (pos + 3u >= len) return 0u;
        uint8_t b1 = (uint8_t)s[pos + 1u], b2 = (uint8_t)s[pos + 2u], b3 = (uint8_t)s[pos + 3u];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return 0u;
        uint32_t cp = ((uint32_t)(b0 & 0x07u) << 18) | ((uint32_t)(b1 & 0x3Fu) << 12) |
                      ((uint32_t)(b2 & 0x3Fu) << 6) | (uint32_t)(b3 & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) return 0u;
        if (out_cp) *out_cp = cp;
        return 4u;
    }
    return 0u;
}

static bool tb_utf8_validate(const char *s, size_t len) {
    size_t pos = 0u;
    while (pos < len) {
        uint32_t cp = 0u;
        size_t n = tb_utf8_decode_strict(s, len, pos, &cp);
        if (n == 0u || cp == 0u) return false; /* reject malformed UTF-8 and embedded NUL */
        pos += n;
    }
    return true;
}

static size_t tb_utf8_encode(uint32_t cp, char out[4]) {
    if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) return 0u;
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
    out[0] = (char)(0xF0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4u;
}

uint32_t im_textbox_utf8_to_utf16(const char *utf8, size_t len, uint32_t byte_off) {
    if (!utf8 || len == 0u) return 0u;
    if (byte_off > (uint32_t)len) byte_off = (uint32_t)len;
    uint32_t u16 = 0u;
    size_t pos = 0u;
    while (pos < (size_t)byte_off) {
        uint32_t cp = 0u;
        size_t n = tb_utf8_decode_strict(utf8, len, pos, &cp);
        if (n == 0u) {
            pos++;
            u16++;
        } else {
            pos += n;
            u16 += (cp >= 0x10000u) ? 2u : 1u;
        }
    }
    return u16;
}

uint32_t im_textbox_utf16_to_utf8(const char *utf8, size_t len, uint32_t utf16_idx) {
    if (!utf8 || len == 0u) return 0u;
    uint32_t u16 = 0u;
    size_t pos = 0u;
    while (pos < len && u16 < utf16_idx) {
        uint32_t cp = 0u;
        size_t n = tb_utf8_decode_strict(utf8, len, pos, &cp);
        if (n == 0u) {
            pos++;
            u16++;
        } else {
            uint32_t step = (cp >= 0x10000u) ? 2u : 1u;
            if (u16 + step > utf16_idx) {
                /* Do not split a surrogate pair: snap to the leading boundary of the non-BMP scalar. */
                break;
            }
            pos += n;
            u16 += step;
        }
    }
    return (uint32_t)pos;
}

/* Resolve DeleteButton's nested DeleteButtonStyle from IM_ENGINE_TEMPLATE_TEXT_BOX via the engine boundary. */
static bool tb_resolve_delete_button_template(uint32_t *out_idx) {
    im_engine_template_id nested = IM_ENGINE_TEMPLATE_BUTTON;
    if (!im_engine_template_resolve_nested(IM_ENGINE_TEMPLATE_TEXT_BOX, "DeleteButton", "Style", &nested)) {
        return false;
    }
    if (out_idx) *out_idx = (uint32_t)nested;
    return true;
}

static void tb_free_snapshot(im_textbox *tb, im_textbox_snapshot *s) {
    if (s->text) {
        tb->alloc.free(tb->alloc.ctx, s->text, s->len + 1u);
        s->text = NULL;
    }
    s->len = 0u;
    s->anchor = 0u;
    s->active = 0u;
    s->kind = IM_TB_EDIT_NONE;
}

static void tb_clear_undo(im_textbox *tb) {
    for (uint32_t i = 0u; i < tb->undo_count; i++) {
        tb_free_snapshot(tb, &tb->undo_stack[i]);
    }
    tb->undo_count = 0u;
    tb->undo_cursor = 0u;
    tb->last_edit_kind = IM_TB_EDIT_NONE;
    tb->coalescing_active = false;
}

static void tb_drop_redo(im_textbox *tb) {
    while (tb->undo_count > tb->undo_cursor) {
        tb->undo_count--;
        tb_free_snapshot(tb, &tb->undo_stack[tb->undo_count]);
    }
}

static bool tb_prepare_snapshot(im_textbox *tb, im_textbox_edit_kind kind, im_textbox_snapshot *out) {
    out->text = NULL;
    out->len = tb->text_len;
    out->anchor = tb->nav.anchor.byte_offset;
    out->active = tb->nav.active.byte_offset;
    out->anchor_affinity = tb->nav.anchor.affinity;
    out->active_affinity = tb->nav.active.affinity;
    out->kind = kind;
    char *copy = (char *)tb->alloc.alloc(tb->alloc.ctx, tb->text_len + 1u);
    if (!copy) return false;
    if (tb->text_len > 0u && tb->text) tb_memcpy(copy, tb->text, tb->text_len);
    copy[tb->text_len] = '\0';
    out->text = copy;
    return true;
}

static void tb_commit_snapshot(im_textbox *tb, im_textbox_snapshot *snap) {
    tb_drop_redo(tb);
    if (tb->undo_count == IM_TEXTBOX_MAX_UNDO) {
        tb_free_snapshot(tb, &tb->undo_stack[0]);
        for (uint32_t i = 1u; i < IM_TEXTBOX_MAX_UNDO; i++) {
            tb->undo_stack[i - 1u] = tb->undo_stack[i];
        }
        tb->undo_count--;
        if (tb->undo_cursor > 0u) tb->undo_cursor--;
    }
    tb->undo_stack[tb->undo_count] = *snap;
    tb->undo_count++;
    tb->undo_cursor = tb->undo_count;
    snap->text = NULL;
}

static void tb_sync_states(im_textbox *tb, uint32_t now_ms) {
    const char *common = "Normal";
    if (!tb_is_enabled(tb)) {
        common = "Disabled";
    } else if (tb->focused) {
        common = "Focused";
    } else if (tb->pointer_over) {
        common = "PointerOver";
    }
    (void)im_engine_states_go_to(&tb->sm, common, now_ms);

    bool show_del = tb_is_enabled(tb) && tb->focused && !tb->is_read_only &&
                    !tb->accepts_return && tb->text_len > 0u;
    tb->delete_btn_visible = show_del;
    if (!show_del) {
        tb->delete_btn_over = false;
        tb->delete_btn_pressed = false;
    }
    (void)im_engine_states_go_to(&tb->sm, show_del ? "ButtonVisible" : "ButtonCollapsed", now_ms);
    if (tb->has_delete_btn_template) {
        const char *del_st = "Normal";
        if (!tb_is_enabled(tb)) del_st = "Disabled";
        else if (tb->delete_btn_pressed) del_st = "Pressed";
        else if (tb->delete_btn_over) del_st = "PointerOver";
        (void)im_engine_states_go_to(&tb->delete_btn_sm, del_st, now_ms);
    }
}

static bool tb_fire_text_changed(im_textbox *tb) {
    if (!tb) return true;
    if (!tb->suppress_peer_value_ev && tb->peer_tree && tb->peer_id != IM_PEER_NONE) {
        im_peer_event ev;
        for (size_t i = 0u; i < sizeof(ev); i++) ((unsigned char *)&ev)[i] = 0u;
        ev.kind = IM_PEER_EVENT_PROPERTY_CHANGED;
        ev.peer = tb->peer_id;
        ev.property = IM_PEER_PROP_VALUE;
        (void)im_peer_raise_event(tb->peer_tree, &ev);
    }
    if (!tb->on_text_changed) return true;
    bool destroyed = false;
    bool *prev = tb->in_callback_destroyed;
    tb->in_callback_destroyed = &destroyed;
    tb->on_text_changed(tb, tb->on_text_changed_ctx);
    if (destroyed) {
        if (prev) *prev = true;
        return false;
    }
    tb->in_callback_destroyed = prev;
    return true;
}

static bool tb_rebuild_paragraph(im_textbox *tb, im_fixed max_width, im_fixed scale, uint32_t fg_argb) {
    if (!tb->font) return false;
    if (scale <= 0) scale = IM_ONE;
    bool rtl = im_engine_node_is_rtl(tb->node);
    im_bidi_base_dir base_dir = rtl ? IM_BIDI_BASE_RTL : IM_BIDI_BASE_LTR;
    if (tb->para_valid && tb->last_layout_width == max_width && tb->last_layout_scale == scale &&
        tb->last_layout_base_dir == base_dir) return true;
    im_para_run run;
    for (size_t i = 0; i < sizeof(run); i++) ((uint8_t *)&run)[i] = 0u;
    run.byte_start = 0u;
    run.byte_end = (uint32_t)tb->text_len;
    run.font = tb->font;
    run.font_size = tb_scaled(tb->font_size > 0 ? tb->font_size : (14 * IM_ONE), scale);
    run.color = fg_argb;
    run.kerning = true;

    im_para_style st;
    for (size_t i = 0; i < sizeof(st); i++) ((uint8_t *)&st)[i] = 0u;
    st.wrap = tb->accepts_return ? IM_PARA_WRAP : IM_PARA_NO_WRAP;
    st.align = rtl ? IM_PARA_ALIGN_RIGHT : IM_PARA_ALIGN_LEFT;
    st.max_width = max_width > 0 ? max_width : (10000 * IM_ONE);
    st.base_dir = base_dir;
    im_paragraph tmp;
    if (im_paragraph_build(&tmp, tb->alloc, tb->text ? tb->text : "", tb->text_len, &run, 1u, &st)) {
        if (tb->para_valid) {
            im_paragraph_destroy(&tb->para);
        }
        tb->para = tmp;
        tb->para_valid = true;
        tb->last_layout_width = max_width;
        tb->last_layout_scale = scale;
        tb->last_layout_base_dir = base_dir;
        return true;
    }
    return false;
}

static void tb_invalidate_para(im_textbox *tb) {
    if (tb->para_valid) {
        im_paragraph_destroy(&tb->para);
        tb->para_valid = false;
    }
}

static uint32_t tb_sel_start(const im_textbox *tb) {
    return tb->nav.anchor.byte_offset < tb->nav.active.byte_offset
         ? tb->nav.anchor.byte_offset : tb->nav.active.byte_offset;
}

static uint32_t tb_sel_end(const im_textbox *tb) {
    return tb->nav.anchor.byte_offset > tb->nav.active.byte_offset
         ? tb->nav.anchor.byte_offset : tb->nav.active.byte_offset;
}

static uint32_t tb_clamp_pos(const im_textbox *tb, uint32_t pos) {
    if (pos > (uint32_t)tb->text_len) pos = (uint32_t)tb->text_len;
    if (tb->text_len == 0u || !tb->text) return 0u;
    /* Snap backward to a UTF-8 lead byte if in the middle of a multi-byte sequence. */
    while (pos > 0u && (((uint8_t)tb->text[pos] & 0xC0u) == 0x80u)) {
        pos--;
    }
    return pos;
}

/* Atomic text replacement of byte range [start, end) with ins[0..ins_len], recording undo if push_undo. */
static bool tb_replace_range(im_textbox *tb, uint32_t start, uint32_t end,
                             const char *ins, size_t ins_len,
                             im_textbox_edit_kind kind, bool push_undo, uint32_t now_ms) {
    if (start > end) {
        uint32_t tmp = start;
        start = end;
        end = tmp;
    }
    if (end > (uint32_t)tb->text_len) end = (uint32_t)tb->text_len;
    size_t del_len = (size_t)(end - start);
    size_t new_len = tb->text_len - del_len + ins_len;

    /* Prepare undo snapshot BEFORE any buffer mutation so OOM leaves everything untouched. */
    bool should_push = push_undo;
    if (should_push && kind == IM_TB_EDIT_TYPE && tb->coalescing_active && tb->last_edit_kind == IM_TB_EDIT_TYPE) {
        should_push = false;
    }
    im_textbox_snapshot snap = {0};
    if (should_push) {
        if (!tb_prepare_snapshot(tb, kind, &snap)) {
            return false;
        }
    }

    char *new_buf = tb->text;
    size_t new_cap = tb->text_cap;
    if (new_len + 1u > tb->text_cap) {
        size_t want = new_len + 1u;
        size_t grown = tb->text_cap ? tb->text_cap * 2u : 64u;
        while (grown < want) grown *= 2u;
        new_buf = (char *)tb->alloc.alloc(tb->alloc.ctx, grown);
        if (!new_buf) {
            tb_free_snapshot(tb, &snap);
            return false;
        }
        new_cap = grown;
        if (start > 0u && tb->text) tb_memcpy(new_buf, tb->text, start);
        if (ins_len > 0u && ins) tb_memcpy(new_buf + start, ins, ins_len);
        size_t tail = tb->text_len - end;
        if (tail > 0u && tb->text) tb_memcpy(new_buf + start + ins_len, tb->text + end, tail);
        new_buf[new_len] = '\0';
        if (tb->text) tb->alloc.free(tb->alloc.ctx, tb->text, tb->text_cap);
        tb->text = new_buf;
        tb->text_cap = new_cap;
    } else {
        /* Shift tail safely (handles both growing and shrinking in-place). */
        size_t tail = tb->text_len - end;
        if (ins_len > del_len) {
            for (size_t i = tail; i > 0u; i--) {
                tb->text[start + ins_len + i - 1u] = tb->text[end + i - 1u];
            }
        } else if (ins_len < del_len) {
            for (size_t i = 0u; i < tail; i++) {
                tb->text[start + ins_len + i] = tb->text[end + i];
            }
        }
        if (ins_len > 0u && ins) tb_memcpy(tb->text + start, ins, ins_len);
        tb->text[new_len] = '\0';
    }

    tb->text_len = new_len;
    if (should_push) {
        tb_commit_snapshot(tb, &snap);
    } else if (push_undo) {
        tb_drop_redo(tb);
    }
    tb->last_edit_kind = kind;
    tb->coalescing_active = (kind == IM_TB_EDIT_TYPE);

    im_caret_pos pos = { (uint32_t)(start + ins_len), IM_CARET_LEADING };
    im_caret_nav_init(&tb->nav, pos);
    tb_invalidate_para(tb);
    im_caret_blink_notify_activity(&tb->blink, now_ms);
    tb_sync_states(tb, now_ms);
    (void)tb_fire_text_changed(tb);
    return true;
}

/* Clamp insertion UTF-8 bytes so total text UTF-16 code units do not exceed max_length. */
static size_t tb_clamp_insert_len_max(const im_textbox *tb, uint32_t sel_start, uint32_t sel_end,
                                      const char *ins, size_t ins_len) {
    if (tb->max_length == 0u) return ins_len;
    uint32_t total_u16 = im_textbox_utf8_to_utf16(tb->text, tb->text_len, (uint32_t)tb->text_len);
    uint32_t sel_u16 = im_textbox_utf8_to_utf16(tb->text, tb->text_len, sel_end) -
                       im_textbox_utf8_to_utf16(tb->text, tb->text_len, sel_start);
    uint32_t kept_u16 = total_u16 - sel_u16;
    if (kept_u16 >= tb->max_length) return 0u;
    uint32_t budget = tb->max_length - kept_u16;
    size_t pos = 0u;
    uint32_t used = 0u;
    while (pos < ins_len) {
        uint32_t cp = 0u;
        size_t n = tb_utf8_decode_strict(ins, ins_len, pos, &cp);
        if (n == 0u) break;
        uint32_t step = (cp >= 0x10000u) ? 2u : 1u;
        if (used + step > budget) break;
        used += step;
        pos += n;
    }
    return pos;
}

static bool tb_do_undo(im_textbox *tb, uint32_t now_ms) {
    if (tb->is_read_only || tb->undo_cursor == 0u) return false;
    /* Allocate the restored text buffer FIRST before mutating undo_stack so OOM is 100% atomic. */
    uint32_t target_idx = tb->undo_cursor - 1u;
    const im_textbox_snapshot *snap = &tb->undo_stack[target_idx];
    char *buf = (char *)tb->alloc.alloc(tb->alloc.ctx, snap->len + 1u);
    if (!buf) return false;

    /* Prepare redo snapshot BEFORE mutating undo_stack if we are at the tip. */
    bool need_push_cur = (tb->undo_cursor == tb->undo_count);
    im_textbox_snapshot cur = {0};
    if (need_push_cur) {
        if (!tb_prepare_snapshot(tb, IM_TB_EDIT_NONE, &cur)) {
            tb->alloc.free(tb->alloc.ctx, buf, snap->len + 1u);
            return false;
        }
    }

    if (need_push_cur) {
        if (tb->undo_count == IM_TEXTBOX_MAX_UNDO) {
            tb_free_snapshot(tb, &tb->undo_stack[0]);
            for (uint32_t i = 1u; i < IM_TEXTBOX_MAX_UNDO; i++) {
                tb->undo_stack[i - 1u] = tb->undo_stack[i];
            }
            tb->undo_count--;
            tb->undo_cursor--;
            target_idx = tb->undo_cursor - 1u;
            snap = &tb->undo_stack[target_idx];
        }
        tb->undo_stack[tb->undo_count] = cur;
        tb->undo_count++;
    }

    if (snap->len > 0u && snap->text) tb_memcpy(buf, snap->text, snap->len);
    buf[snap->len] = '\0';
    if (tb->text) tb->alloc.free(tb->alloc.ctx, tb->text, tb->text_cap);
    tb->text = buf;
    tb->text_len = snap->len;
    tb->text_cap = snap->len + 1u;
    tb->undo_cursor = target_idx;
    tb->coalescing_active = false;
    tb->nav.anchor = (im_caret_pos){ snap->anchor, snap->anchor_affinity };
    tb->nav.active = (im_caret_pos){ snap->active, snap->active_affinity };
    tb->nav.has_preferred_x = false;
    tb_invalidate_para(tb);
    im_caret_blink_notify_activity(&tb->blink, now_ms);
    tb_sync_states(tb, now_ms);
    (void)tb_fire_text_changed(tb);
    return true;
}

static bool tb_do_redo(im_textbox *tb, uint32_t now_ms) {
    if (tb->is_read_only || tb->undo_cursor + 1u >= tb->undo_count) return false;
    uint32_t target_idx = tb->undo_cursor + 1u;
    const im_textbox_snapshot *snap = &tb->undo_stack[target_idx];
    char *buf = (char *)tb->alloc.alloc(tb->alloc.ctx, snap->len + 1u);
    if (!buf) return false;
    if (snap->len > 0u && snap->text) tb_memcpy(buf, snap->text, snap->len);
    buf[snap->len] = '\0';
    if (tb->text) tb->alloc.free(tb->alloc.ctx, tb->text, tb->text_cap);
    tb->text = buf;
    tb->text_len = snap->len;
    tb->text_cap = snap->len + 1u;
    tb->undo_cursor = target_idx;
    tb->coalescing_active = false;
    tb->nav.anchor = (im_caret_pos){ snap->anchor, snap->anchor_affinity };
    tb->nav.active = (im_caret_pos){ snap->active, snap->active_affinity };
    tb->nav.has_preferred_x = false;
    tb_invalidate_para(tb);
    im_caret_blink_notify_activity(&tb->blink, now_ms);
    tb_sync_states(tb, now_ms);
    (void)tb_fire_text_changed(tb);
    return true;
}

static bool tb_do_copy(const im_textbox *tb) {
    if (!tb || !tb->host) return false;
    uint32_t s = tb_sel_start(tb);
    uint32_t e = tb_sel_end(tb);
    if (e <= s) return false;
    return im_engine_host_clipboard_set_utf8(tb->host, tb->text + s, (size_t)(e - s)) == IM_HOST_OK;
}

/* Atomic Cut: prepare undo snapshot and write clipboard BEFORE deleting selection. */
static bool tb_do_cut(im_textbox *tb, uint32_t now_ms) {
    if (!tb || tb->is_read_only || !tb->host) return false;
    uint32_t s = tb_sel_start(tb);
    uint32_t e = tb_sel_end(tb);
    if (e <= s) return false;
    /* Pre-check undo allocation before touching the host clipboard. */
    im_textbox_snapshot snap = {0};
    if (!tb_prepare_snapshot(tb, IM_TB_EDIT_CUT, &snap)) {
        return false;
    }
    im_host_result hr = im_engine_host_clipboard_set_utf8(tb->host, tb->text + s, (size_t)(e - s));
    if (hr != IM_HOST_OK) {
        tb_free_snapshot(tb, &snap);
        return false;
    }
    /* Clipboard write succeeded and snapshot is already allocated: commit in-place deletion. */
    size_t tail = tb->text_len - e;
    for (size_t i = 0u; i < tail; i++) {
        tb->text[s + i] = tb->text[e + i];
    }
    tb->text_len -= (size_t)(e - s);
    tb->text[tb->text_len] = '\0';
    tb_commit_snapshot(tb, &snap);
    tb->last_edit_kind = IM_TB_EDIT_CUT;
    tb->coalescing_active = false;
    im_caret_nav_init(&tb->nav, (im_caret_pos){ s, IM_CARET_LEADING });
    tb_invalidate_para(tb);
    im_caret_blink_notify_activity(&tb->blink, now_ms);
    tb_sync_states(tb, now_ms);
    (void)tb_fire_text_changed(tb);
    return true;
}

/* Atomic Paste: bounded retry on growing clipboard, empty/zero-length no-op, strict UTF-8 validation. */
static bool tb_do_paste(im_textbox *tb, uint32_t now_ms) {
    if (!tb || tb->is_read_only || !tb->host) return false;
    char *raw = NULL;
    size_t raw_len = 0u;
    size_t raw_alloc_sz = 0u;
    bool got_ok = false;

    for (int attempt = 0; attempt < 3; attempt++) {
        size_t need = 0u;
        im_host_result r1 = im_engine_host_clipboard_get_utf8(tb->host, NULL, 0u, &need);
        if (r1 != IM_HOST_OK) return false;
        if (need == 0u || need > IM_TEXTBOX_MAX_CLIPBOARD_BYTES) {
            /* Empty clipboard or out-of-bounds engine length: no-op preserving selection, text, and undo. */
            return false;
        }
        char *buf = (char *)tb->alloc.alloc(tb->alloc.ctx, need + 1u);
        if (!buf) return false;
        size_t actual = 0u;
        im_host_result r2 = im_engine_host_clipboard_get_utf8(tb->host, buf, need + 1u, &actual);
        if (r2 != IM_HOST_OK) {
            tb->alloc.free(tb->alloc.ctx, buf, need + 1u);
            return false;
        }
        if (actual == 0u) {
            /* Clipboard became empty between size query and read: no-op preserving selection. */
            tb->alloc.free(tb->alloc.ctx, buf, need + 1u);
            return false;
        }
        if (actual > need) {
            /* Clipboard grew between size query and read (truncated): retry up to 3 times. */
            tb->alloc.free(tb->alloc.ctx, buf, need + 1u);
            continue;
        }
        buf[actual] = '\0';
        raw = buf;
        raw_len = actual;
        raw_alloc_sz = need + 1u;
        got_ok = true;
        break;
    }
    if (!got_ok || !raw) return false;

    if (!tb_utf8_validate(raw, raw_len)) {
        tb->alloc.free(tb->alloc.ctx, raw, raw_alloc_sz);
        return false;
    }

    /* Normalize line endings: single-line truncates at first CR/LF; multiline normalizes CRLF/CR to LF. */
    size_t norm_len = 0u;
    if (!tb->accepts_return) {
        while (norm_len < raw_len && raw[norm_len] != '\r' && raw[norm_len] != '\n') {
            norm_len++;
        }
    } else {
        for (size_t i = 0u; i < raw_len; i++) {
            if (raw[i] == '\r') {
                raw[norm_len++] = '\n';
                if (i + 1u < raw_len && raw[i + 1u] == '\n') i++;
            } else {
                raw[norm_len++] = raw[i];
            }
        }
    }

    if (norm_len == 0u) {
        /* Single-line paste starting with newline leaves zero chars: atomic no-op preserving selection, text, and undo. */
        tb->alloc.free(tb->alloc.ctx, raw, raw_alloc_sz);
        return false;
    }

    uint32_t s = tb_sel_start(tb);
    uint32_t e = tb_sel_end(tb);
    size_t fit_len = tb_clamp_insert_len_max(tb, s, e, raw, norm_len);
    if (fit_len == 0u) {
        tb->alloc.free(tb->alloc.ctx, raw, raw_alloc_sz);
        return false;
    }
    /* Copy allocator before tb_replace_range in case on_text_changed destroys tb. */
    im_allocator saved_alloc = tb->alloc;
    bool ok = tb_replace_range(tb, s, e, raw, fit_len, IM_TB_EDIT_PASTE, true, now_ms);
    saved_alloc.free(saved_alloc.ctx, raw, raw_alloc_sz);
    return ok;
}

/* Fallback pure-UTF-8 navigation when font/paragraph is not attached (uses ui/breaks.h). */
static void tb_move_fallback(im_textbox *tb, im_caret_move_kind kind, bool extend) {
    uint32_t cur = tb->nav.active.byte_offset;
    uint32_t s = tb_sel_start(tb);
    uint32_t e = tb_sel_end(tb);
    bool has_sel = (s != e);
    uint32_t next = cur;

    switch (kind) {
    case IM_CARET_MOVE_LEFT:
        if (!extend && has_sel) next = s;
        else next = (uint32_t)im_breaks_prev_grapheme(tb->text, tb->text_len, cur);
        break;
    case IM_CARET_MOVE_RIGHT:
        if (!extend && has_sel) next = e;
        else next = (uint32_t)im_breaks_next_grapheme(tb->text, tb->text_len, cur);
        break;
    case IM_CARET_MOVE_WORD_LEFT:
        next = (uint32_t)im_breaks_prev_word(tb->text, tb->text_len, cur);
        break;
    case IM_CARET_MOVE_WORD_RIGHT:
        next = (uint32_t)im_breaks_next_word(tb->text, tb->text_len, cur);
        break;
    case IM_CARET_MOVE_LINE_HOME:
        while (next > 0u && tb->text[next - 1u] != '\n') next--;
        break;
    case IM_CARET_MOVE_LINE_END:
        while (next < (uint32_t)tb->text_len && tb->text[next] != '\n') next++;
        break;
    case IM_CARET_MOVE_DOC_HOME:
    case IM_CARET_MOVE_PAGE_UP:
    case IM_CARET_MOVE_UP:
        if (kind == IM_CARET_MOVE_UP) {
            /* Move to previous line preserving byte column. */
            uint32_t line_start = cur;
            while (line_start > 0u && tb->text[line_start - 1u] != '\n') line_start--;
            uint32_t col = cur - line_start;
            if (line_start == 0u) {
                next = 0u;
            } else {
                uint32_t prev_end = line_start - 1u;
                uint32_t prev_start = prev_end;
                while (prev_start > 0u && tb->text[prev_start - 1u] != '\n') prev_start--;
                uint32_t prev_len = prev_end - prev_start;
                next = tb_clamp_pos(tb, prev_start + (col < prev_len ? col : prev_len));
            }
        } else {
            next = 0u;
        }
        break;
    case IM_CARET_MOVE_DOC_END:
    case IM_CARET_MOVE_PAGE_DOWN:
    case IM_CARET_MOVE_DOWN:
        if (kind == IM_CARET_MOVE_DOWN) {
            uint32_t line_start = cur;
            while (line_start > 0u && tb->text[line_start - 1u] != '\n') line_start--;
            uint32_t col = cur - line_start;
            uint32_t line_end = cur;
            while (line_end < (uint32_t)tb->text_len && tb->text[line_end] != '\n') line_end++;
            if (line_end >= (uint32_t)tb->text_len) {
                next = (uint32_t)tb->text_len;
            } else {
                uint32_t next_start = line_end + 1u;
                uint32_t next_end = next_start;
                while (next_end < (uint32_t)tb->text_len && tb->text[next_end] != '\n') next_end++;
                uint32_t next_len = next_end - next_start;
                next = tb_clamp_pos(tb, next_start + (col < next_len ? col : next_len));
            }
        } else {
            next = (uint32_t)tb->text_len;
        }
        break;
    default:
        break;
    }

    tb->nav.active = (im_caret_pos){ next, IM_CARET_LEADING };
    if (!extend) {
        tb->nav.anchor = tb->nav.active;
    }
    tb->nav.has_preferred_x = false;
}

static void tb_move(im_textbox *tb, im_caret_move_kind kind, bool extend, im_rect bounds, im_fixed scale, uint32_t now_ms) {
    tb->coalescing_active = false;
    im_palette safe_pal = tb_safe_palette(tb);
    const im_fixed *pad = im_value(&safe_pal, IM_VALUE_TextControlThemePadding);
    bool rtl = im_engine_node_is_rtl(tb->node);
    im_fixed pad_l = (rtl && tb->delete_btn_visible) ? tb_scaled(34 * IM_ONE, scale) : tb_scaled(pad[0], scale);
    im_fixed pad_r = (!rtl && tb->delete_btn_visible) ? tb_scaled(34 * IM_ONE, scale) : tb_scaled(pad[2], scale);
    im_fixed inner_w = tb_scaled(bounds.right - bounds.left, scale) - pad_l - pad_r;
    if (inner_w < 16 * IM_ONE) inner_w = 16 * IM_ONE;
    bool layout_current = tb_rebuild_paragraph(tb, inner_w, scale, im_brush_over(&safe_pal, IM_BRUSH_TextControlForeground, 0, IM_ONE, scale));
    if (layout_current) {
        int64_t vp_h = (int64_t)(bounds.bottom - bounds.top);
        if (!im_caret_move(&tb->para, &tb->nav, kind, extend, vp_h)) {
            tb_move_fallback(tb, kind, extend);
        }
    } else if (!tb->font) {
        tb_move_fallback(tb, kind, extend);
    }
    im_caret_blink_notify_activity(&tb->blink, now_ms);
}

bool im_textbox_init(im_textbox *tb, im_allocator alloc, const im_host *host, const im_palette *palette) {
    if (!tb || !alloc.alloc || !alloc.free) return false;
    for (size_t i = 0; i < sizeof(*tb); i++) ((uint8_t *)tb)[i] = 0u;
    tb->alloc = alloc;
    tb->host = host;
    tb->is_enabled = true;
    tb->font_size = 14 * IM_ONE;
    tb->text = (char *)alloc.alloc(alloc.ctx, 1u);
    if (!tb->text) return false;
    tb->text[0] = '\0';
    tb->text_len = 0u;
    tb->text_cap = 1u;

    im_engine_states_init(&tb->sm, IM_ENGINE_TEMPLATE_TEXT_BOX, palette);
    uint32_t del_idx = 0u;
    if (tb_resolve_delete_button_template(&del_idx)) {
        tb->has_delete_btn_template = true;
        tb->delete_btn_template_idx = del_idx;
        im_engine_states_init(&tb->delete_btn_sm, (im_engine_template_id)del_idx, palette);
        (void)im_engine_states_go_to(&tb->delete_btn_sm, "Normal", 0u);
    }
    im_caret_nav_init(&tb->nav, (im_caret_pos){ 0u, IM_CARET_LEADING });
    im_caret_blink_init(&tb->blink, host, 0u);
    tb_sync_states(tb, 0u);
    return true;
}

void im_textbox_destroy(im_textbox *tb) {
    if (!tb) return;
    if (tb->in_callback_destroyed) {
        *tb->in_callback_destroyed = true;
    }
    tb_invalidate_para(tb);
    tb_clear_undo(tb);
    if (tb->text && tb->alloc.free) {
        tb->alloc.free(tb->alloc.ctx, tb->text, tb->text_cap);
        tb->text = NULL;
    }
    tb->text_len = 0u;
    tb->text_cap = 0u;
    if (tb->peer_tree && tb->peer_id != IM_PEER_NONE) {
        im_peer_tree *pt = tb->peer_tree;
        im_peer_id pid = tb->peer_id;
        tb->peer_tree = NULL;
        tb->peer_id = IM_PEER_NONE;
        (void)im_peer_remove(pt, pid);
    }
    tb->on_text_changed = NULL;
    tb->on_text_changed_ctx = NULL;
    tb->node = NULL;
}

void im_textbox_attach_node(im_textbox *tb, im_node *node, const im_palette *window_palette) {
    if (!tb) return;
    tb->node = node;
    if (node) {
        im_engine_node_configure_focusable(node, true, true);
    }
    im_engine_states_set_resource_context(&tb->sm, node, window_palette);
    if (tb->has_delete_btn_template) {
        im_engine_states_set_resource_context(&tb->delete_btn_sm, node, window_palette);
    }
}

void im_textbox_set_font(im_textbox *tb, const im_font *font, im_fixed font_size_dip) {
    if (!tb) return;
    tb->font = font;
    tb->font_size = font_size_dip > 0 ? font_size_dip : (14 * IM_ONE);
    tb_invalidate_para(tb);
}

void im_textbox_set_labels(im_textbox *tb, const char *placeholder, size_t placeholder_len,
                           const char *header, size_t header_len) {
    if (!tb) return;
    tb->placeholder = placeholder;
    tb->placeholder_len = placeholder ? placeholder_len : 0u;
    tb->header = header;
    tb->header_len = header ? header_len : 0u;
    if (tb->peer_tree && tb->peer_id != IM_PEER_NONE) {
        (void)im_peer_set_header(tb->peer_tree, tb->peer_id, tb->header ? tb->header : "", tb->header_len);
    }
}

static void tb_sync_peer_state(im_textbox *tb) {
    if (!tb || !tb->peer_tree || tb->peer_id == IM_PEER_NONE) return;
    im_peer_info pi;
    if (im_peer_get_info(tb->peer_tree, tb->peer_id, &pi) != IM_PEER_OK) return;
    uint32_t f = pi.state_flags;
    f = tb->is_enabled ? (f | IM_PEER_STATE_ENABLED) : (f & ~IM_PEER_STATE_ENABLED);
    f = tb->is_read_only ? (f | IM_PEER_STATE_READONLY) : (f & ~IM_PEER_STATE_READONLY);
    (void)im_peer_set_state_flags(tb->peer_tree, tb->peer_id, f);
    if (tb->focused) {
        (void)im_peer_set_focus(tb->peer_tree, tb->peer_id);
    } else if (tb->peer_tree->focused_peer == tb->peer_id) {
        (void)im_peer_set_focus(tb->peer_tree, IM_PEER_NONE);
    }
}

bool im_textbox_set_text(im_textbox *tb, const char *utf8, size_t len, uint32_t now_ms) {
    if (!tb) return false;
    if (!utf8) len = 0u;
    if (len > 0u && !tb_utf8_validate(utf8, len)) return false;
    bool changed = (len != tb->text_len);
    if (!changed && len > 0u) {
        for (size_t i = 0u; i < len; i++) {
            if (!tb->text || tb->text[i] != utf8[i]) { changed = true; break; }
        }
    }
    char *buf = (char *)tb->alloc.alloc(tb->alloc.ctx, len + 1u);
    if (!buf) return false;
    if (len > 0u) tb_memcpy(buf, utf8, len);
    buf[len] = '\0';
    if (tb->text) tb->alloc.free(tb->alloc.ctx, tb->text, tb->text_cap);
    tb->text = buf;
    tb->text_len = len;
    tb->text_cap = len + 1u;
    tb_clear_undo(tb);
    im_caret_nav_init(&tb->nav, (im_caret_pos){ (uint32_t)len, IM_CARET_LEADING });
    tb->scroll_x = 0;
    tb->scroll_y = 0;
    tb_invalidate_para(tb);
    tb_sync_states(tb, now_ms);
    if (changed && tb->peer_tree && tb->peer_id != IM_PEER_NONE) {
        im_peer_event ev;
        for (size_t i = 0u; i < sizeof(ev); i++) ((unsigned char *)&ev)[i] = 0u;
        ev.kind = IM_PEER_EVENT_PROPERTY_CHANGED;
        ev.peer = tb->peer_id;
        ev.property = IM_PEER_PROP_VALUE;
        (void)im_peer_raise_event(tb->peer_tree, &ev);
    }
    return true;
}

const char *im_textbox_text(const im_textbox *tb, size_t *out_len) {
    if (!tb || !tb->text) {
        if (out_len) *out_len = 0u;
        return "";
    }
    if (out_len) *out_len = tb->text_len;
    return tb->text;
}

void im_textbox_selection_utf16(const im_textbox *tb, uint32_t *out_start, uint32_t *out_length) {
    if (!tb) {
        if (out_start) *out_start = 0u;
        if (out_length) *out_length = 0u;
        return;
    }
    uint32_t s = im_textbox_utf8_to_utf16(tb->text, tb->text_len, tb_sel_start(tb));
    uint32_t e = im_textbox_utf8_to_utf16(tb->text, tb->text_len, tb_sel_end(tb));
    if (out_start) *out_start = s;
    if (out_length) *out_length = e - s;
}

void im_textbox_set_selection_utf8(im_textbox *tb, uint32_t anchor, uint32_t active) {
    if (!tb) return;
    uint32_t old_a = tb->nav.anchor.byte_offset;
    uint32_t old_c = tb->nav.active.byte_offset;
    tb->nav.anchor = (im_caret_pos){ tb_clamp_pos(tb, anchor), IM_CARET_LEADING };
    tb->nav.active = (im_caret_pos){ tb_clamp_pos(tb, active), IM_CARET_LEADING };
    tb->nav.has_preferred_x = false;
    tb->coalescing_active = false;
    if ((tb->nav.anchor.byte_offset != old_a || tb->nav.active.byte_offset != old_c) &&
        tb->peer_tree && tb->peer_id != IM_PEER_NONE) {
        im_peer_event ev;
        for (size_t i = 0u; i < sizeof(ev); i++) ((unsigned char *)&ev)[i] = 0u;
        ev.kind = IM_PEER_EVENT_TEXT_SELECTION_CHANGED;
        ev.peer = tb->peer_id;
        (void)im_peer_raise_event(tb->peer_tree, &ev);
    }
}

void im_textbox_set_enabled(im_textbox *tb, bool enabled, uint32_t now_ms) {
    if (!tb) return;
    tb->is_enabled = enabled;
    if (tb->node) im_engine_node_set_enabled(tb->node, enabled);
    if (!enabled) {
        tb->pointer_over = false;
        tb->pointer_selecting = false;
        tb->delete_btn_over = false;
        tb->delete_btn_pressed = false;
        if (tb->focused) {
            tb->focused = false;
            im_caret_blink_set_focus(&tb->blink, tb->host, false, now_ms);
        }
    }
    tb_sync_peer_state(tb);
    tb_sync_states(tb, now_ms);
}

void im_textbox_set_read_only(im_textbox *tb, bool read_only, uint32_t now_ms) {
    if (!tb) return;
    tb->is_read_only = read_only;
    tb_sync_peer_state(tb);
    tb_sync_states(tb, now_ms);
}

void im_textbox_set_accepts_return(im_textbox *tb, bool accepts_return, uint32_t now_ms) {
    if (!tb) return;
    tb->accepts_return = accepts_return;
    tb_invalidate_para(tb);
    tb_sync_states(tb, now_ms);
}

void im_textbox_set_max_length(im_textbox *tb, uint32_t max_utf16_units) {
    if (!tb) return;
    tb->max_length = max_utf16_units;
}

void im_textbox_set_focus(im_textbox *tb, bool focused, uint32_t now_ms) {
    if (!tb) return;
    tb->focused = focused && tb_is_enabled(tb);
    if (!tb->focused) {
        tb->pointer_selecting = false;
        tb->delete_btn_pressed = false;
    }
    im_caret_blink_set_focus(&tb->blink, tb->host, tb->focused, now_ms);
    tb_sync_peer_state(tb);
    tb_sync_states(tb, now_ms);
}

bool im_textbox_refresh_theme(im_textbox *tb, const im_palette *window_palette, uint32_t now_ms) {
    if (!tb) return false;
    bool ch = im_engine_states_refresh_theme(&tb->sm, window_palette, now_ms);
    if (tb->has_delete_btn_template) {
        ch |= im_engine_states_refresh_theme(&tb->delete_btn_sm, window_palette, now_ms);
    }
    im_caret_blink_refresh_rate(&tb->blink, tb->host, now_ms);
    return ch;
}

bool im_textbox_set_hover(im_textbox *tb, bool hovered, uint32_t now_ms) {
    if (!tb) return false;
    bool prev = tb->pointer_over || tb->delete_btn_over;
    tb->pointer_over = hovered;
    if (!hovered) tb->delete_btn_over = false;
    tb_sync_states(tb, now_ms);
    return prev != hovered;
}

im_rect im_textbox_delete_button_rect(const im_textbox *tb, im_rect bounds) {
    if (!tb || !tb->delete_btn_visible) return (im_rect){ 0, 0, 0, 0 };
    im_fixed bw = 30 * IM_ONE;
    im_fixed bh = bounds.bottom - bounds.top - 4 * IM_ONE;
    if (bh < 0) bh = 0;
    if (bw > (bounds.right - bounds.left) / 2) bw = (bounds.right - bounds.left) / 2;
    if (im_engine_node_is_rtl(tb->node)) {
        return (im_rect){ bounds.left + 2 * IM_ONE, bounds.top + 2 * IM_ONE,
                          bounds.left + 2 * IM_ONE + bw, bounds.top + 2 * IM_ONE + bh };
    }
    return (im_rect){ bounds.right - bw - 2 * IM_ONE, bounds.top + 2 * IM_ONE,
                      bounds.right - 2 * IM_ONE, bounds.top + 2 * IM_ONE + bh };
}

static bool tb_hit_pos(im_textbox *tb, im_rect bounds, im_fixed scale, im_fixed lx, im_fixed ly,
                       im_caret_pos *out_pos) {
    if (scale <= 0) scale = IM_ONE;
    im_palette safe_pal = tb_safe_palette(tb);
    const im_fixed *pad = im_value(&safe_pal, IM_VALUE_TextControlThemePadding);
    bool rtl = im_engine_node_is_rtl(tb->node);
    im_fixed pad_l = (rtl && tb->delete_btn_visible) ? tb_scaled(34 * IM_ONE, scale) : tb_scaled(pad[0], scale);
    im_fixed pad_t = tb_scaled(pad[1], scale);
    im_fixed pad_r = (!rtl && tb->delete_btn_visible) ? tb_scaled(34 * IM_ONE, scale) : tb_scaled(pad[2], scale);
    im_fixed inner_w = tb_scaled(bounds.right - bounds.left, scale) - pad_l - pad_r;
    if (inner_w < 16 * IM_ONE) inner_w = 16 * IM_ONE;
    bool layout_current = tb_rebuild_paragraph(tb, inner_w, scale, im_brush_over(&safe_pal, IM_BRUSH_TextControlForeground, 0, IM_ONE, scale));
    if (layout_current) {
        im_caret_hit hit;
        int64_t px = (int64_t)(tb_scaled(lx - bounds.left, scale) - pad_l) + tb->scroll_x;
        int64_t py = (int64_t)(tb_scaled(ly - bounds.top, scale) - pad_t) + tb->scroll_y;
        if (im_caret_hit_test(&tb->para, px, py, &hit)) {
            *out_pos = hit.pos;
            return true;
        }
        return false;
    } else if (tb->font) {
        /* Font-backed TextBox whose paragraph rebuild failed under OOM (or stale config): refuse geometry hit-test safely. */
        return false;
    }
    /* Headless fallback when no font is attached: proportional estimate across bytes. */
    if (tb->text_len == 0u) {
        *out_pos = (im_caret_pos){ 0u, IM_CARET_LEADING };
        return true;
    }
    im_fixed rel_x = lx - (bounds.left + pad[0]);
    if (rel_x <= 0) {
        *out_pos = (im_caret_pos){ 0u, IM_CARET_LEADING };
        return true;
    }
    im_fixed approx_char = 8 * IM_ONE;
    uint32_t est = (uint32_t)(rel_x / approx_char);
    if (est > (uint32_t)tb->text_len) est = (uint32_t)tb->text_len;
    *out_pos = (im_caret_pos){ tb_clamp_pos(tb, est), IM_CARET_LEADING };
    return true;
}

bool im_textbox_handle_event(im_textbox *tb, const im_input_event *ev, im_rect bounds, im_fixed scale,
                             im_focus_manager *focus, uint32_t now_ms, bool *out_repaint) {
    if (out_repaint) *out_repaint = false;
    if (!tb || !ev) return false;

    if (ev->kind == IM_INPUT_FOCUS_LOST) {
        tb->pointer_over = false;
        tb->pointer_selecting = false;
        tb->delete_btn_over = false;
        tb->delete_btn_pressed = false;
        im_caret_blink_set_focus(&tb->blink, tb->host, false, now_ms);
        tb_sync_states(tb, now_ms);
        if (out_repaint) *out_repaint = true;
        return false;
    }
    if (ev->kind == IM_INPUT_POINTER_CANCEL) {
        if ((tb->pointer_selecting || tb->delete_btn_pressed) && ev->pointer_id != tb->active_pointer_id) {
            return false;
        }
        bool had = tb->pointer_selecting || tb->delete_btn_pressed;
        tb->pointer_selecting = false;
        tb->delete_btn_pressed = false;
        tb_sync_states(tb, now_ms);
        if (had && out_repaint) *out_repaint = true;
        return had;
    }

    if (!tb_is_enabled(tb)) return false;

    im_fixed lx = tb_dev_to_logical(ev->dev_x, scale);
    im_fixed ly = tb_dev_to_logical(ev->dev_y, scale);
    im_rect del_r = im_textbox_delete_button_rect(tb, bounds);

    switch (ev->kind) {
    case IM_INPUT_POINTER_MOVE: {
        bool inside = tb_rect_contains(bounds, lx, ly);
        bool over_del = tb->delete_btn_visible && tb_rect_contains(del_r, lx, ly);
        bool ch = (tb->pointer_over != inside) || (tb->delete_btn_over != over_del);
        tb->pointer_over = inside;
        tb->delete_btn_over = over_del;
        if (tb->pointer_selecting && ev->pointer_id == tb->active_pointer_id) {
            im_caret_pos pos;
            if (tb_hit_pos(tb, bounds, scale, lx, ly, &pos)) {
                tb->nav.active = pos;
                im_caret_blink_notify_activity(&tb->blink, now_ms);
                if (out_repaint) *out_repaint = true;
            }
            return true;
        }
        tb_sync_states(tb, now_ms);
        if (ch && out_repaint) *out_repaint = true;
        return tb->delete_btn_pressed;
    }

    case IM_INPUT_POINTER_DOWN: {
        if (!tb_rect_contains(bounds, lx, ly)) return false;
        if (focus && tb->node) {
            bool destroyed = false;
            bool *prev = tb->in_callback_destroyed;
            tb->in_callback_destroyed = &destroyed;
            (void)im_engine_focus_set(focus, tb->node, IM_FOCUS_POINTER);
            if (destroyed) {
                if (prev) *prev = true;
                return true;
            }
            tb->in_callback_destroyed = prev;
        }
        im_textbox_set_focus(tb, true, now_ms);
        del_r = im_textbox_delete_button_rect(tb, bounds);
        if (tb->delete_btn_visible && tb_rect_contains(del_r, lx, ly)) {
            tb->delete_btn_pressed = true;
            tb->delete_btn_over = true;
            tb->active_pointer_id = ev->pointer_id;
            tb_sync_states(tb, now_ms);
            if (out_repaint) *out_repaint = true;
            return true;
        }
        im_caret_pos pos;
        if (!tb_hit_pos(tb, bounds, scale, lx, ly, &pos)) {
            tb->active_pointer_id = ev->pointer_id;
            tb->coalescing_active = false;
            tb_sync_states(tb, now_ms);
            if (out_repaint) *out_repaint = true;
            return true;
        }
        if (ev->timestamp_ms != 0u && (uint32_t)(ev->timestamp_ms - tb->last_click_ms) <= 500u) {
            tb->click_streak = (tb->click_streak % 3u) + 1u;
        } else {
            tb->click_streak = 1u;
        }
        tb->last_click_ms = ev->timestamp_ms;
        if (tb->click_streak == 2u) {
            uint32_t ws = (uint32_t)im_breaks_prev_word(tb->text, tb->text_len, pos.byte_offset);
            uint32_t we = (uint32_t)im_breaks_next_word(tb->text, tb->text_len, ws);
            im_textbox_set_selection_utf8(tb, ws, we);
        } else if (tb->click_streak == 3u) {
            im_textbox_set_selection_utf8(tb, 0u, (uint32_t)tb->text_len);
        } else if (ev->mods & IM_INPUT_MOD_SHIFT) {
            tb->nav.active = pos;
            tb->pointer_selecting = true;
        } else {
            im_caret_nav_init(&tb->nav, pos);
            tb->pointer_selecting = true;
        }
        tb->active_pointer_id = ev->pointer_id;
        tb->coalescing_active = false;
        im_caret_blink_notify_activity(&tb->blink, now_ms);
        tb_sync_states(tb, now_ms);
        if (out_repaint) *out_repaint = true;
        return true;
    }

    case IM_INPUT_POINTER_UP: {
        if (tb->delete_btn_pressed && ev->pointer_id == tb->active_pointer_id) {
            bool inside_del = tb->delete_btn_visible && tb_rect_contains(del_r, lx, ly);
            tb->delete_btn_pressed = false;
            tb->delete_btn_over = inside_del;
            if (inside_del && !tb->is_read_only && tb->text_len > 0u) {
                (void)tb_replace_range(tb, 0u, (uint32_t)tb->text_len, "", 0u, IM_TB_EDIT_CLEAR, true, now_ms);
            } else {
                tb_sync_states(tb, now_ms);
            }
            if (out_repaint) *out_repaint = true;
            return true;
        }
        if (tb->pointer_selecting && ev->pointer_id == tb->active_pointer_id) {
            tb->pointer_selecting = false;
            if (out_repaint) *out_repaint = true;
            return true;
        }
        return false;
    }

    case IM_INPUT_TEXT: {
        if (tb->focused && !tb->blink.focused) {
            im_caret_blink_set_focus(&tb->blink, tb->host, true, now_ms);
        }
        if (tb->is_read_only) return false;
        uint32_t cp = ev->codepoint;
        if (cp < 0x20u || cp == 0x7Fu) return false;
        char utf8[4];
        size_t n = tb_utf8_encode(cp, utf8);
        if (n == 0u) return false;
        uint32_t s = tb_sel_start(tb);
        uint32_t e = tb_sel_end(tb);
        size_t fit = tb_clamp_insert_len_max(tb, s, e, utf8, n);
        if (fit == 0u) return true;
        if (tb_replace_range(tb, s, e, utf8, fit, IM_TB_EDIT_TYPE, true, now_ms)) {
            if (out_repaint) *out_repaint = true;
        }
        return true;
    }

    case IM_INPUT_KEY_DOWN: {
        if (tb->focused && !tb->blink.focused) {
            im_caret_blink_set_focus(&tb->blink, tb->host, true, now_ms);
        }
        bool ctrl = (ev->mods & IM_INPUT_MOD_CTRL) != 0u;
        bool shift = (ev->mods & IM_INPUT_MOD_SHIFT) != 0u;
        bool alt = (ev->mods & IM_INPUT_MOD_ALT) != 0u;
        if (alt) return false;

        if (ctrl && !shift && (ev->key == 'A' || ev->key == 'a')) {
            im_textbox_set_selection_utf8(tb, 0u, (uint32_t)tb->text_len);
            im_caret_blink_notify_activity(&tb->blink, now_ms);
            if (out_repaint) *out_repaint = true;
            return true;
        }
        if ((ctrl && (ev->key == 'C' || ev->key == 'c')) || (ctrl && ev->key == IM_VK_INSERT)) {
            (void)tb_do_copy(tb);
            return true;
        }
        if ((ctrl && (ev->key == 'X' || ev->key == 'x')) || (shift && ev->key == IM_VK_DELETE)) {
            if (tb_do_cut(tb, now_ms) && out_repaint) *out_repaint = true;
            return true;
        }
        if ((ctrl && (ev->key == 'V' || ev->key == 'v')) || (shift && ev->key == IM_VK_INSERT)) {
            if (tb_do_paste(tb, now_ms) && out_repaint) *out_repaint = true;
            return true;
        }
        if (ctrl && !shift && (ev->key == 'Z' || ev->key == 'z')) {
            if (tb_do_undo(tb, now_ms) && out_repaint) *out_repaint = true;
            return true;
        }
        if ((ctrl && (ev->key == 'Y' || ev->key == 'y')) || (ctrl && shift && (ev->key == 'Z' || ev->key == 'z'))) {
            if (tb_do_redo(tb, now_ms) && out_repaint) *out_repaint = true;
            return true;
        }

        switch (ev->key) {
        case IM_VK_LEFT:
            tb_move(tb, ctrl ? IM_CARET_MOVE_WORD_LEFT : IM_CARET_MOVE_LEFT, shift, bounds, scale, now_ms);
            if (out_repaint) *out_repaint = true;
            return true;
        case IM_VK_RIGHT:
            tb_move(tb, ctrl ? IM_CARET_MOVE_WORD_RIGHT : IM_CARET_MOVE_RIGHT, shift, bounds, scale, now_ms);
            if (out_repaint) *out_repaint = true;
            return true;
        case IM_VK_UP:
            tb_move(tb, IM_CARET_MOVE_UP, shift, bounds, scale, now_ms);
            if (out_repaint) *out_repaint = true;
            return true;
        case IM_VK_DOWN:
            tb_move(tb, IM_CARET_MOVE_DOWN, shift, bounds, scale, now_ms);
            if (out_repaint) *out_repaint = true;
            return true;
        case IM_VK_HOME:
            tb_move(tb, ctrl ? IM_CARET_MOVE_DOC_HOME : IM_CARET_MOVE_LINE_HOME, shift, bounds, scale, now_ms);
            if (out_repaint) *out_repaint = true;
            return true;
        case IM_VK_END:
            tb_move(tb, ctrl ? IM_CARET_MOVE_DOC_END : IM_CARET_MOVE_LINE_END, shift, bounds, scale, now_ms);
            if (out_repaint) *out_repaint = true;
            return true;
        case IM_VK_PRIOR:
            tb_move(tb, IM_CARET_MOVE_PAGE_UP, shift, bounds, scale, now_ms);
            if (out_repaint) *out_repaint = true;
            return true;
        case IM_VK_NEXT:
            tb_move(tb, IM_CARET_MOVE_PAGE_DOWN, shift, bounds, scale, now_ms);
            if (out_repaint) *out_repaint = true;
            return true;
        case IM_VK_BACK: {
            if (tb->is_read_only) return true;
            uint32_t s = tb_sel_start(tb);
            uint32_t e = tb_sel_end(tb);
            if (s == e) {
                if (s == 0u) return true;
                s = ctrl ? (uint32_t)im_breaks_prev_word(tb->text, tb->text_len, e)
                         : (uint32_t)im_breaks_prev_grapheme(tb->text, tb->text_len, e);
            }
            if (tb_replace_range(tb, s, e, "", 0u, IM_TB_EDIT_DELETE, true, now_ms)) {
                if (out_repaint) *out_repaint = true;
            }
            return true;
        }
        case IM_VK_DELETE: {
            if (tb->is_read_only) return true;
            uint32_t s = tb_sel_start(tb);
            uint32_t e = tb_sel_end(tb);
            if (s == e) {
                if (e >= (uint32_t)tb->text_len) return true;
                e = ctrl ? (uint32_t)im_breaks_next_word(tb->text, tb->text_len, s)
                         : (uint32_t)im_breaks_next_grapheme(tb->text, tb->text_len, s);
            }
            if (tb_replace_range(tb, s, e, "", 0u, IM_TB_EDIT_DELETE, true, now_ms)) {
                if (out_repaint) *out_repaint = true;
            }
            return true;
        }
        case IM_VK_RETURN: {
            if (!tb->accepts_return || tb->is_read_only) return false;
            uint32_t s = tb_sel_start(tb);
            uint32_t e = tb_sel_end(tb);
            size_t fit = tb_clamp_insert_len_max(tb, s, e, "\n", 1u);
            if (fit == 1u && tb_replace_range(tb, s, e, "\n", 1u, IM_TB_EDIT_TYPE, true, now_ms)) {
                if (out_repaint) *out_repaint = true;
            }
            return true;
        }
        default:
            return false;
        }
    }

    default:
        return false;
    }
}

bool im_textbox_step_timers(im_textbox *tb, uint32_t now_ms, bool *out_repaint) {
    if (out_repaint) *out_repaint = false;
    if (!tb) return false;
    bool dirty = false;
    (void)im_caret_blink_step(&tb->blink, now_ms, &dirty, NULL, NULL, NULL);
    if (dirty && out_repaint) *out_repaint = true;
    return dirty;
}

bool im_textbox_next_delay_ms(const im_textbox *tb, uint32_t now_ms, uint32_t *out_delay_ms) {
    if (!tb || !out_delay_ms) return false;
    bool has = false;
    uint32_t best = 0u;
    uint32_t blink_ms = 0u;
    if (im_caret_blink_next_delay_ms(&tb->blink, now_ms, &blink_ms)) {
        best = blink_ms;
        has = true;
    }
    if (im_engine_states_is_animating(&tb->sm, now_ms)) {
        if (!has || 16u < best) best = 16u;
        has = true;
    }
    if (has) *out_delay_ms = best;
    return has;
}

void im_textbox_draw(im_textbox *tb, im_surface *surface, im_rect bounds, uint32_t now_ms) {
    if (!tb || !surface) return;
    im_fixed s = surface->scale;
    const im_fixed *corner = im_value(&surface->palette, IM_VALUE_ControlCornerRadius);
    im_radii radii = {
        tb_scaled(corner[0], s), tb_scaled(corner[1], s),
        tb_scaled(corner[2], s), tb_scaled(corner[3], s)
    };
    im_fixed bthick = tb_whole(tb_scaled(IM_ONE, s));
    if (bthick < IM_ONE) bthick = IM_ONE;

    uint32_t bg = im_engine_states_sample_color(&tb->sm, "BorderElement", "Background", now_ms,
                                                im_brush_over(&surface->palette, IM_BRUSH_TextControlBackground, 0, IM_ONE, s));
    uint32_t bd = im_engine_states_sample_color(&tb->sm, "BorderElement", "BorderBrush", now_ms,
                                         im_brush_over(&surface->palette, IM_BRUSH_TextControlBorderBrush, 0, IM_ONE, s));
    im_rect inner = im_inset(bounds, bthick);
    im_radii inner_r = im_grow(radii, -bthick / 2);
    im_fill_argb(surface, inner, inner_r, bg);
    im_stroke_argb(surface, bounds, radii, bthick, bd);

    /* Focused bottom 2 px accent elevation bar matching TextBox_themeresources.xaml. */
    if (tb->focused && tb_is_enabled(tb)) {
        im_fixed bar_h = tb_whole(tb_scaled(2 * IM_ONE, s));
        if (bar_h < IM_ONE) bar_h = IM_ONE;
        uint32_t accent = im_brush_over(&surface->palette, IM_BRUSH_TextControlElevationBorderFocusedBrush, 0, IM_ONE, s);
        im_rect bar = { bounds.left + bthick, bounds.bottom - bar_h, bounds.right - bthick, bounds.bottom };
        im_fill_argb(surface, bar, (im_radii){ 0, 0, radii.bottom_right, radii.bottom_left }, accent);
    }

    const im_fixed *pad = im_value(&surface->palette, IM_VALUE_TextControlThemePadding);
    bool rtl = im_engine_node_is_rtl(tb->node);
    im_fixed pad_l = (rtl && tb->delete_btn_visible) ? tb_scaled(34 * IM_ONE, s) : tb_scaled(pad[0], s);
    im_fixed pad_t = tb_scaled(pad[1], s);
    im_fixed pad_r = (!rtl && tb->delete_btn_visible) ? tb_scaled(34 * IM_ONE, s) : tb_scaled(pad[2], s);
    im_fixed text_w = (bounds.right - bounds.left) - pad_l - pad_r;
    if (text_w < IM_ONE) text_w = IM_ONE;

    /* Clip text, selection, and caret strictly to the inner text viewport so scrolled content never overflows. */
    im_layer_ctx local_layers;
    bool created_layers = false;
    bool clip_pushed = false;
    im_rect text_clip = { bounds.left + pad_l, bounds.top + bthick, bounds.right - pad_r, bounds.bottom - bthick };
    if (text_clip.right > text_clip.left && text_clip.bottom > text_clip.top) {
        if (!surface->layers) {
            if (im_layer_init(&local_layers, surface, tb->alloc, 0u)) {
                created_layers = true;
            }
        }
        if (surface->layers) {
            clip_pushed = im_layer_push_clip_rect(surface->layers, text_clip);
        }
    }

    if (tb->font) {
        if (tb->text_len == 0u && tb->placeholder && tb->placeholder_len > 0u) {
            uint32_t ph_col = im_engine_states_sample_color(&tb->sm, "PlaceholderTextContentPresenter", "Foreground", now_ms,
                                                     im_brush_over(&surface->palette, IM_BRUSH_TextControlPlaceholderForeground, 0, IM_ONE, s));
            im_fixed fs = tb_scaled(tb->font_size > 0 ? tb->font_size : 14 * IM_ONE, s);
            im_text_style tst = {
                .font = tb->font,
                .font_size = fs,
                .line_height = 0,
                .max_width = text_w,
                .align = rtl ? IM_TEXT_ALIGN_RIGHT : IM_TEXT_ALIGN_LEFT,
                .wrap = IM_TEXT_NO_WRAP,
                .color = ph_col,
                .kerning = true,
                .base_dir = rtl ? IM_BIDI_BASE_RTL : IM_BIDI_BASE_LTR
            };
            im_text_layout layout;
            if (im_text_layout_build(&layout, tb->alloc, tb->placeholder, tb->placeholder_len, &tst)) {
                im_fixed y = bounds.top + pad_t;
                if (!tb->accepts_return && layout.height < bounds.bottom - bounds.top)
                    y = bounds.top + (bounds.bottom - bounds.top - layout.height) / 2;
                (void)im_text_layout_draw(surface, tb->alloc, &layout, &tst, bounds.left + pad_l, y);
                im_text_layout_destroy(&layout);
            }
        }
        if (tb->text_len > 0u) {
            uint32_t fg = im_engine_states_sample_color(&tb->sm, "ContentElement", "Foreground", now_ms,
                                                 im_brush_over(&surface->palette, IM_BRUSH_TextControlForeground, 0, IM_ONE, s));
            tb_rebuild_paragraph(tb, text_w, s, fg);
            if (tb->para_valid) {
                /* Scroll caret into view horizontally on single-line TextBox. */
                im_caret_rect cr;
                if (im_caret_rect_for_pos(&tb->para, tb->nav.active, IM_ONE, &cr)) {
                    if (cr.x - tb->scroll_x > (int64_t)text_w - 2 * IM_ONE) {
                        tb->scroll_x = cr.x - (int64_t)text_w + 2 * IM_ONE;
                    }
                    if (cr.x - tb->scroll_x < 0) {
                        tb->scroll_x = cr.x;
                    }
                    int64_t line_min_x = 0;
                    if (tb->para.line_count > 0u) {
                        const im_para_line *l0 = &tb->para.lines[0];
                        int64_t trail_w = (l0->base_level != 0u && l0->full_width > l0->width) ? (l0->full_width - l0->width) : 0;
                        line_min_x = l0->x - trail_w;
                    }
                    if (cr.x < line_min_x) line_min_x = cr.x;
                    int64_t min_scroll = (line_min_x < 0) ? line_min_x : 0;
                    if (tb->scroll_x < min_scroll) tb->scroll_x = min_scroll;
                }
                int64_t ox = (int64_t)(bounds.left + pad_l) - tb->scroll_x;
                int64_t oy = (int64_t)(bounds.top + pad_t) - tb->scroll_y;
                if (tb->nav.anchor.byte_offset != tb->nav.active.byte_offset) {
                    uint32_t sel_col = im_brush_over(&surface->palette, IM_BRUSH_TextControlSelectionHighlightColor, 0, IM_ONE, s);
                    (void)im_caret_draw_selection(surface, &tb->para, tb->nav.anchor, tb->nav.active, ox, oy, sel_col);
                }
                (void)im_paragraph_draw(surface, tb->alloc, &tb->para, ox, oy);
                if (tb->focused && tb->blink.visible) {
                    im_fixed cw = tb_whole(tb_scaled(IM_ONE, s));
                    if (cw < IM_ONE) cw = IM_ONE;
                    (void)im_caret_draw_caret(surface, &tb->para, tb->nav.active, cw, ox, oy, fg);
                }
            }
        } else if (tb->focused && tb->blink.visible) {
            /* Empty focused TextBox caret (rendered even when PlaceholderText is also shown). */
            im_fixed cw = tb_whole(tb_scaled(IM_ONE, s));
            if (cw < IM_ONE) cw = IM_ONE;
            im_fixed ch = tb_scaled(16 * IM_ONE, s);
            uint32_t fg = im_brush_over(&surface->palette, IM_BRUSH_TextControlForeground, 0, IM_ONE, s);
            im_fixed cx = rtl ? (bounds.right - pad_r - cw) : (bounds.left + pad_l);
            im_rect cr = { cx, bounds.top + pad_t, cx + cw, bounds.top + pad_t + ch };
            im_fill_argb(surface, cr, (im_radii){ 0, 0, 0, 0 }, fg);
        }
    }

    if (clip_pushed && surface->layers) {
        im_layer_pop_clip(surface->layers);
    }
    if (created_layers) {
        im_layer_destroy(&local_layers);
    }

    /* Draw nested DeleteButton when ButtonVisible. */
    if (tb->delete_btn_visible && tb->has_delete_btn_template) {
        im_rect dr_log = im_textbox_delete_button_rect(tb, (im_rect){
            tb_dev_to_logical(bounds.left, s), tb_dev_to_logical(bounds.top, s),
            tb_dev_to_logical(bounds.right, s), tb_dev_to_logical(bounds.bottom, s)
        });
        im_rect dr = {
            tb_scaled(dr_log.left, s), tb_scaled(dr_log.top, s),
            tb_scaled(dr_log.right, s), tb_scaled(dr_log.bottom, s)
        };
        uint32_t dbg = im_engine_states_sample_color(&tb->delete_btn_sm, "ButtonLayoutGrid", "Background", now_ms, 0u);
        if ((dbg >> 24) > 0u) {
            im_fill_argb(surface, dr, radii, dbg);
        }
        uint32_t dfg = im_engine_states_sample_color(&tb->delete_btn_sm, "GlyphElement", "Foreground", now_ms,
                                              im_brush_over(&surface->palette, IM_BRUSH_TextControlButtonForeground, 0, IM_ONE, s));
        im_fixed icon_sz = 12 * IM_ONE; /* im_icon_draw scales logical bounds. */
        im_rect ir = {
            dr_log.left + ((dr_log.right - dr_log.left) - icon_sz) / 2,
            dr_log.top + ((dr_log.bottom - dr_log.top) - icon_sz) / 2,
            dr_log.left + ((dr_log.right - dr_log.left) - icon_sz) / 2 + icon_sz,
            dr_log.top + ((dr_log.bottom - dr_log.top) - icon_sz) / 2 + icon_sz
        };
        (void)im_icon_draw(surface, tb->alloc, IM_ICON_CANCEL, IM_ICON_REGULAR, ir, dfg, dfg, false);
    }

    if (im_engine_node_shows_focus_visual(tb->node)) {
        (void)im_engine_input_draw_focus_visual(surface, tb->node);
    }
}

static bool tb_peer_validate_utf8(const char *s, size_t len) {
    size_t i = 0u;
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80u) {
            i++;
        } else if ((c & 0xE0u) == 0xC0u) {
            if (i + 1u >= len) return false;
            unsigned char c1 = (unsigned char)s[i + 1u];
            if ((c1 & 0xC0u) != 0x80u) return false;
            uint32_t cp = ((uint32_t)(c & 0x1Fu) << 6) | (uint32_t)(c1 & 0x3Fu);
            if (cp < 0x80u) return false;
            i += 2u;
        } else if ((c & 0xF0u) == 0xE0u) {
            if (i + 2u >= len) return false;
            unsigned char c1 = (unsigned char)s[i + 1u];
            unsigned char c2 = (unsigned char)s[i + 2u];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) return false;
            uint32_t cp = ((uint32_t)(c & 0x0Fu) << 12) | ((uint32_t)(c1 & 0x3Fu) << 6) | (uint32_t)(c2 & 0x3Fu);
            if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
            i += 3u;
        } else if ((c & 0xF8u) == 0xF0u) {
            if (i + 3u >= len) return false;
            unsigned char c1 = (unsigned char)s[i + 1u];
            unsigned char c2 = (unsigned char)s[i + 2u];
            unsigned char c3 = (unsigned char)s[i + 3u];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u || (c3 & 0xC0u) != 0x80u) return false;
            uint32_t cp = ((uint32_t)(c & 0x07u) << 18) | ((uint32_t)(c1 & 0x3Fu) << 12) |
                          ((uint32_t)(c2 & 0x3Fu) << 6) | (uint32_t)(c3 & 0x3Fu);
            if (cp < 0x10000u || cp > 0x10FFFFu) return false;
            i += 4u;
        } else {
            return false;
        }
    }
    return true;
}

static im_peer_result tb_peer_get_value(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                        char *buf, size_t cap, size_t *out_len) {
    (void)tree;
    (void)peer;
    im_textbox *tb = (im_textbox *)ctx;
    if (!tb) return IM_PEER_ERR_INVALID;
    size_t len = 0u;
    const char *txt = im_textbox_text(tb, &len);
    (void)im_peer_copy_utf8(buf, cap, txt, len, out_len);
    return IM_PEER_OK;
}

static im_peer_result tb_peer_value_is_readonly(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                                bool *out_readonly) {
    (void)tree;
    (void)peer;
    im_textbox *tb = (im_textbox *)ctx;
    if (!tb || !out_readonly) return IM_PEER_ERR_INVALID;
    *out_readonly = tb->is_read_only;
    return IM_PEER_OK;
}

static im_peer_result tb_peer_set_value(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                        const char *utf8, size_t len) {
    (void)tree;
    (void)peer;
    im_textbox *tb = (im_textbox *)ctx;
    if (!tb || (!utf8 && len > 0u)) return IM_PEER_ERR_INVALID;
    if (!tb->is_enabled) return IM_PEER_ERR_DISABLED;
    if (tb->is_read_only) return IM_PEER_ERR_READONLY;
    const char *src = utf8 ? utf8 : "";
    if (!tb_peer_validate_utf8(src, len)) return IM_PEER_ERR_INVALID;

    size_t eff_len = len;
    if (!tb->accepts_return) {
        for (size_t i = 0u; i < eff_len; i++) {
            if (src[i] == '\r' || src[i] == '\n') {
                eff_len = i;
                break;
            }
        }
    }
    if (tb->max_length > 0u) {
        uint32_t clamped = im_textbox_utf16_to_utf8(src, eff_len, tb->max_length);
        if ((size_t)clamped < eff_len) eff_len = (size_t)clamped;
    }
    if (eff_len == tb->text_len && im_peer_bytes_eq(tb->text ? tb->text : "", tb->text_len, src, eff_len)) {
        return IM_PEER_OK;
    }
    bool prev_sup = tb->suppress_peer_value_ev;
    tb->suppress_peer_value_ev = true;
    bool ok = tb_replace_range(tb, 0u, (uint32_t)tb->text_len, src, eff_len, IM_TB_EDIT_PROGRAMMATIC, true, 0u);
    if (im_peer_is_alive(tree, peer)) tb->suppress_peer_value_ev = prev_sup;
    if (!ok) return IM_PEER_ERR_NO_MEMORY;
    return IM_PEER_OK;
}

static im_peer_result tb_peer_text_get_sel(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                           uint32_t *out_start, uint32_t *out_end) {
    (void)tree;
    (void)peer;
    im_textbox *tb = (im_textbox *)ctx;
    if (!tb || !out_start || !out_end) return IM_PEER_ERR_INVALID;
    uint32_t a = tb->nav.anchor.byte_offset;
    uint32_t b = tb->nav.active.byte_offset;
    *out_start = a <= b ? a : b;
    *out_end = a <= b ? b : a;
    return IM_PEER_OK;
}

static im_peer_result tb_peer_text_set_sel(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                           uint32_t start, uint32_t end) {
    (void)tree;
    (void)peer;
    im_textbox *tb = (im_textbox *)ctx;
    if (!tb) return IM_PEER_ERR_INVALID;
    if (start > (uint32_t)tb->text_len || end > (uint32_t)tb->text_len) return IM_PEER_ERR_OUT_OF_RANGE;
    /* Update selection directly without double-raising TEXT_SELECTION_CHANGED (im_peer_text_set_selection owns it). */
    tb->nav.anchor = (im_caret_pos){ tb_clamp_pos(tb, start), IM_CARET_LEADING };
    tb->nav.active = (im_caret_pos){ tb_clamp_pos(tb, end), IM_CARET_LEADING };
    tb->nav.has_preferred_x = false;
    tb->coalescing_active = false;
    return IM_PEER_OK;
}

static void tb_peer_on_removed(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx) {
    im_textbox *tb = (im_textbox *)ctx;
    if (tb && tb->peer_tree == tree && tb->peer_id == peer) {
        tb->peer_tree = NULL;
        tb->peer_id = IM_PEER_NONE;
    }
}

static const im_peer_pattern_ops g_textbox_peer_ops = {
    .get_value = tb_peer_get_value,
    .set_value = tb_peer_set_value,
    .value_is_readonly = tb_peer_value_is_readonly,
    .text_get_document = tb_peer_get_value,
    .text_get_selection = tb_peer_text_get_sel,
    .text_set_selection = tb_peer_text_set_sel
};

im_peer_result im_textbox_create_peer(im_textbox *tb, im_peer_tree *tree, im_peer_id parent, im_peer_id *out_id) {
    if (!tb || !tree || !out_id) return IM_PEER_ERR_INVALID;
    *out_id = IM_PEER_NONE;
    im_peer_tree *old_tree = NULL;
    im_peer_id old_id = IM_PEER_NONE;
    if (tb->peer_tree && tb->peer_id != IM_PEER_NONE && im_peer_is_alive(tb->peer_tree, tb->peer_id)) {
        if (tb->peer_tree == tree) {
            *out_id = tb->peer_id;
            return IM_PEER_OK;
        }
        old_tree = tb->peer_tree;
        old_id = tb->peer_id;
    }
    im_peer_desc desc;
    im_peer_memzero(&desc, sizeof(desc));
    desc.role = IM_ROLE_EDIT;
    desc.state_flags = IM_PEER_STATE_CONTROL_ELEMENT | IM_PEER_STATE_CONTENT_ELEMENT |
                       IM_PEER_STATE_KEYBOARD_FOCUSABLE |
                       (tb->is_enabled ? IM_PEER_STATE_ENABLED : 0u) |
                       (tb->is_read_only ? IM_PEER_STATE_READONLY : 0u);
    desc.ui_node = tb->node;
    desc.inventory_id = IM_TEXTBOX_INVENTORY_ID;
    desc.class_name = "TextBox";
    if (tb->header && tb->header_len > 0u) {
        desc.header_text = tb->header;
        desc.header_text_len = tb->header_len;
    }
    desc.pattern_mask = IM_PAT_VALUE | IM_PAT_TEXT;
    desc.pattern_ops = &g_textbox_peer_ops;
    desc.pattern_ctx = tb;
    desc.on_removed = tb_peer_on_removed;
    im_peer_id id = IM_PEER_NONE;
    im_peer_result r = im_peer_create(tree, parent, &desc, &id);
    if (r != IM_PEER_OK) return r;
    tb->peer_tree = tree;
    tb->peer_id = id;
    if (old_tree && old_id != IM_PEER_NONE) {
        (void)im_peer_remove(old_tree, old_id);
        if (!im_peer_is_alive(tree, id)) {
            if (tb->peer_tree == tree && tb->peer_id == id) {
                tb->peer_tree = NULL;
                tb->peer_id = IM_PEER_NONE;
            }
            return IM_PEER_ERR_REMOVED;
        }
    }
    *out_id = id;
    return IM_PEER_OK;
}
