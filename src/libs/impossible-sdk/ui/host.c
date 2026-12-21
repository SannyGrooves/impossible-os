/* Impossible UI: versioned, sized host callback table wrappers and safe defaults. Portable. */
#include "host.h"

static bool str_eq(const char *a, const char *b) {
    if (a == b) return true;
    if (!a || !b) return false;
    while (*a && *b) {
        if (*a != *b) return false;
        a++;
        b++;
    }
    return *a == *b;
}

static bool host_header_ok(const im_host *host) {
    return host != NULL && host->version >= 1u && host->version <= IM_HOST_VERSION && host->size >= IM_HOST_MIN_SIZE;
}

static uint32_t host_effective_size(const im_host *host) {
    if (!host_header_ok(host)) return 0u;
    uint32_t cap = host->size;
    if (host->version == 1u && cap > IM_HOST_V1_SIZE) cap = IM_HOST_V1_SIZE;
    else if (host->version == 2u && cap > IM_HOST_V2_SIZE) cap = IM_HOST_V2_SIZE;
    else if (host->version == 3u && cap > IM_HOST_V3_SIZE) cap = IM_HOST_V3_SIZE;
    else if (host->version == 4u && cap > IM_HOST_V4_SIZE) cap = IM_HOST_V4_SIZE;
    else if (host->version == 5u && cap > IM_HOST_V5_SIZE) cap = IM_HOST_V5_SIZE;
    else if (host->version == 6u && cap > IM_HOST_V6_SIZE) cap = IM_HOST_V6_SIZE;
    return cap;
}

#define HOST_HAS(h, field) \
    (host_effective_size(h) >= (uint32_t)(offsetof(im_host, field) + sizeof((h)->field)) && (h)->field != NULL)

static bool host_has_memory_unit(const im_host *host) {
    return HOST_HAS(host, alloc) && HOST_HAS(host, realloc) && HOST_HAS(host, free);
}

im_host_result im_host_accept(const im_host *host, const char **out_reason) {
    if (!host) {
        if (out_reason) *out_reason = "host is NULL";
        return IM_HOST_INVALID;
    }
    if (host->version == 0u || host->version > IM_HOST_VERSION) {
        if (out_reason) *out_reason = "incompatible host version";
        return IM_HOST_INVALID;
    }
    if (host->size < IM_HOST_MIN_SIZE) {
        if (out_reason) *out_reason = "host size smaller than minimum header";
        return IM_HOST_INVALID;
    }
    if (out_reason) *out_reason = NULL;
    return IM_HOST_OK;
}

im_host_result im_host_require(const im_host *host, const char *callback_name, const char **out_missing_name) {
    if (!callback_name) {
        if (out_missing_name) *out_missing_name = NULL;
        return IM_HOST_INVALID;
    }
    if (im_host_accept(host, NULL) != IM_HOST_OK) {
        if (out_missing_name) *out_missing_name = callback_name;
        return IM_HOST_INVALID;
    }

    bool ok = false;
    const char *missing = callback_name;

    if (str_eq(callback_name, "memory")) {
        if (!HOST_HAS(host, alloc)) missing = "alloc";
        else if (!HOST_HAS(host, realloc)) missing = "realloc";
        else if (!HOST_HAS(host, free)) missing = "free";
        else ok = true;
    } else if (str_eq(callback_name, "alloc")) {
        ok = host_has_memory_unit(host);
        if (!ok && HOST_HAS(host, alloc)) missing = !HOST_HAS(host, realloc) ? "realloc" : "free";
    } else if (str_eq(callback_name, "realloc")) {
        ok = host_has_memory_unit(host);
        if (!ok && HOST_HAS(host, realloc)) missing = !HOST_HAS(host, alloc) ? "alloc" : "free";
    } else if (str_eq(callback_name, "free")) {
        ok = host_has_memory_unit(host);
        if (!ok && HOST_HAS(host, free)) missing = !HOST_HAS(host, alloc) ? "alloc" : "realloc";
    } else if (str_eq(callback_name, "now_ms")) {
        ok = HOST_HAS(host, now_ms);
    } else if (str_eq(callback_name, "clipboard_get_utf8")) {
        ok = HOST_HAS(host, clipboard_get_utf8);
    } else if (str_eq(callback_name, "clipboard_set_utf8")) {
        ok = HOST_HAS(host, clipboard_set_utf8);
    } else if (str_eq(callback_name, "set_cursor")) {
        ok = HOST_HAS(host, set_cursor);
    } else if (str_eq(callback_name, "caret_blink_ms")) {
        ok = HOST_HAS(host, caret_blink_ms);
    } else if (str_eq(callback_name, "ime_set_rect")) {
        ok = HOST_HAS(host, ime_set_rect);
    } else if (str_eq(callback_name, "open_url")) {
        ok = HOST_HAS(host, open_url);
    } else if (str_eq(callback_name, "play_sound")) {
        ok = HOST_HAS(host, play_sound);
    } else if (str_eq(callback_name, "file_pick")) {
        ok = HOST_HAS(host, file_pick);
    } else if (str_eq(callback_name, "announce")) {
        ok = HOST_HAS(host, announce);
    } else if (str_eq(callback_name, "present_materials")) {
        ok = HOST_HAS(host, present_materials);
    } else if (str_eq(callback_name, "transparency_enabled")) {
        ok = HOST_HAS(host, transparency_enabled);
    } else if (str_eq(callback_name, "system_palette")) {
        ok = HOST_HAS(host, system_palette);
    } else if (str_eq(callback_name, "popup_open")) {
        ok = HOST_HAS(host, popup_open) && HOST_HAS(host, popup_close);
        if (!ok && HOST_HAS(host, popup_open)) missing = "popup_close";
    } else if (str_eq(callback_name, "popup_move")) {
        ok = HOST_HAS(host, popup_move);
    } else if (str_eq(callback_name, "popup_close")) {
        ok = HOST_HAS(host, popup_close);
    } else if (str_eq(callback_name, "appearance")) {
        ok = HOST_HAS(host, appearance);
    } else if (str_eq(callback_name, "number_format")) {
        ok = HOST_HAS(host, number_format);
    } else {
        if (out_missing_name) *out_missing_name = callback_name;
        return IM_HOST_INVALID;
    }

    if (!ok) {
        if (out_missing_name) *out_missing_name = missing;
        return IM_HOST_UNSUPPORTED;
    }
    if (out_missing_name) *out_missing_name = NULL;
    return IM_HOST_OK;
}

static void *null_alloc(void *ctx, size_t size) {
    (void)ctx;
    (void)size;
    return NULL;
}

static void *null_realloc(void *ctx, void *ptr, size_t old_size, size_t new_size) {
    (void)ctx;
    (void)ptr;
    (void)old_size;
    (void)new_size;
    return NULL;
}

static void null_free(void *ctx, void *ptr, size_t size) {
    (void)ctx;
    (void)ptr;
    (void)size;
}

im_allocator im_host_allocator(const im_host *host) {
    if (host_has_memory_unit(host)) {
        return (im_allocator){host->alloc, host->realloc, host->free, host->ctx};
    }
    return (im_allocator){null_alloc, null_realloc, null_free, NULL};
}

void *im_host_alloc(const im_host *host, size_t size) {
    if (!host_has_memory_unit(host) || size == 0u) return NULL;
    return host->alloc(host->ctx, size);
}

void *im_host_realloc(const im_host *host, void *ptr, size_t old_size, size_t new_size) {
    if (!host_has_memory_unit(host)) return NULL;
    return host->realloc(host->ctx, ptr, old_size, new_size);
}

void im_host_free(const im_host *host, void *ptr, size_t size) {
    if (!ptr || !host_has_memory_unit(host)) return;
    host->free(host->ctx, ptr, size);
}

uint32_t im_host_now_ms(const im_host *host) {
    if (!HOST_HAS(host, now_ms)) return 0u;
    return host->now_ms(host->ctx);
}

im_host_result im_host_clipboard_get_utf8(const im_host *host, char *buf, size_t cap, size_t *out_len) {
    if (out_len) *out_len = 0u;
    if (buf && cap > 0u) buf[0] = '\0';
    if (!host_header_ok(host)) return IM_HOST_INVALID;
    if (!HOST_HAS(host, clipboard_get_utf8)) return IM_HOST_UNSUPPORTED;
    im_host_result res = host->clipboard_get_utf8(host->ctx, buf, cap, out_len);
    if (res != IM_HOST_OK) {
        if (out_len) *out_len = 0u;
        if (buf && cap > 0u) buf[0] = '\0';
    }
    return res;
}

im_host_result im_host_clipboard_set_utf8(const im_host *host, const char *utf8, size_t len) {
    if (!host_header_ok(host)) return IM_HOST_INVALID;
    if (!utf8 && len > 0u) return IM_HOST_INVALID;
    if (!HOST_HAS(host, clipboard_set_utf8)) return IM_HOST_UNSUPPORTED;
    return host->clipboard_set_utf8(host->ctx, utf8, len);
}

im_host_result im_host_set_cursor(const im_host *host, im_cursor cursor) {
    if (!host_header_ok(host)) return IM_HOST_INVALID;
    if (!HOST_HAS(host, set_cursor)) return IM_HOST_UNSUPPORTED;
    return host->set_cursor(host->ctx, cursor);
}

im_host_result im_host_caret_blink_ms(const im_host *host, uint32_t *out_ms) {
    if (out_ms) *out_ms = IM_HOST_DEFAULT_CARET_BLINK_MS;
    if (!host_header_ok(host)) return IM_HOST_INVALID;
    if (!HOST_HAS(host, caret_blink_ms)) return IM_HOST_UNSUPPORTED;
    return host->caret_blink_ms(host->ctx, out_ms);
}

im_host_result im_host_ime_set_rect(const im_host *host, im_rect rect) {
    if (!host_header_ok(host)) return IM_HOST_INVALID;
    if (!HOST_HAS(host, ime_set_rect)) return IM_HOST_UNSUPPORTED;
    return host->ime_set_rect(host->ctx, rect);
}

im_host_result im_host_open_url(const im_host *host, const char *utf8_url) {
    if (!host_header_ok(host)) return IM_HOST_INVALID;
    if (!utf8_url) return IM_HOST_INVALID;
    if (!HOST_HAS(host, open_url)) return IM_HOST_UNSUPPORTED;
    return host->open_url(host->ctx, utf8_url);
}

im_host_result im_host_play_sound(const im_host *host, im_sound_id sound) {
    if (!host_header_ok(host)) return IM_HOST_INVALID;
    if (!HOST_HAS(host, play_sound)) return IM_HOST_UNSUPPORTED;
    return host->play_sound(host->ctx, sound);
}

im_host_result im_host_file_pick(const im_host *host, im_file_pick_kind kind, char *utf8_path, size_t cap, size_t *out_len) {
    if (out_len) *out_len = 0u;
    if (utf8_path && cap > 0u) utf8_path[0] = '\0';
    if (!host_header_ok(host)) return IM_HOST_INVALID;
    if (!HOST_HAS(host, file_pick)) return IM_HOST_UNSUPPORTED;
    im_host_result res = host->file_pick(host->ctx, kind, utf8_path, cap, out_len);
    if (res != IM_HOST_OK) {
        if (out_len) *out_len = 0u;
        if (utf8_path && cap > 0u) utf8_path[0] = '\0';
    }
    return res;
}

im_host_result im_host_announce(const im_host *host, const char *utf8_text) {
    if (!host_header_ok(host)) return IM_HOST_INVALID;
    if (!utf8_text) return IM_HOST_INVALID;
    if (!HOST_HAS(host, announce)) return IM_HOST_UNSUPPORTED;
    return host->announce(host->ctx, utf8_text);
}

im_host_result im_host_present_materials(const im_host *host, const im_material_list *list) {
    if (!host_header_ok(host)) return IM_HOST_INVALID;
    if (!list || (list->count > 0u && !list->items)) return IM_HOST_INVALID;
    if (!HOST_HAS(host, present_materials)) return IM_HOST_UNSUPPORTED;
    return host->present_materials(host->ctx, list->items, list->count);
}

im_host_result im_host_transparency_enabled(const im_host *host, bool *out_enabled) {
    if (!out_enabled) return IM_HOST_INVALID;
    *out_enabled = true; /* Windows' default: transparency effects on */
    if (!host_header_ok(host)) return IM_HOST_INVALID;
    if (!HOST_HAS(host, transparency_enabled)) return IM_HOST_UNSUPPORTED;
    bool value = true;
    im_host_result res = host->transparency_enabled(host->ctx, &value);
    if (res == IM_HOST_OK) *out_enabled = value;
    return res;
}

im_host_result im_host_system_palette(const im_host *host, im_palette *out_palette) {
    if (!out_palette) return IM_HOST_INVALID;
    *out_palette = (im_palette){.theme = IM_DARK};
    if (!host_header_ok(host)) return IM_HOST_INVALID;
    if (!HOST_HAS(host, system_palette)) return IM_HOST_UNSUPPORTED;
    im_palette value = {.theme = IM_DARK};
    im_host_result res = host->system_palette(host->ctx, &value);
    if (res == IM_HOST_OK) *out_palette = value;
    return res;
}

im_host_result im_host_popup_open(const im_host *host, const im_host_popup_desc *desc, im_host_popup_handle *out_handle) {
    if (out_handle) *out_handle = 0u;
    if (!host_header_ok(host) || !desc || !out_handle) return IM_HOST_INVALID;
    if (desc->width_dip <= 0 || desc->height_dip <= 0) return IM_HOST_INVALID;
    if (!HOST_HAS(host, popup_open) || !HOST_HAS(host, popup_close)) return IM_HOST_UNSUPPORTED;
    im_host_popup_handle h = 0u;
    im_host_result res = host->popup_open(host->ctx, desc, &h);
    if (res == IM_HOST_OK && h != 0u) {
        *out_handle = h;
        return IM_HOST_OK;
    }
    *out_handle = 0u;
    return res == IM_HOST_OK ? IM_HOST_FAILED : res;
}

im_host_result im_host_popup_move(const im_host *host, im_host_popup_handle handle, im_rect anchor_dip,
                                  int32_t width_dip, int32_t height_dip, im_popup_placement placement) {
    if (!host_header_ok(host) || handle == 0u || width_dip <= 0 || height_dip <= 0) return IM_HOST_INVALID;
    if (!HOST_HAS(host, popup_move)) return IM_HOST_UNSUPPORTED;
    return host->popup_move(host->ctx, handle, anchor_dip, width_dip, height_dip, placement);
}

im_host_result im_host_popup_close(const im_host *host, im_host_popup_handle handle) {
    if (!host_header_ok(host) || handle == 0u) return IM_HOST_INVALID;
    if (!HOST_HAS(host, popup_close)) return IM_HOST_UNSUPPORTED;
    return host->popup_close(host->ctx, handle);
}

im_host_result im_host_appearance(const im_host *host, im_appearance *out) {
    if (!out) return IM_HOST_INVALID;
    im_appearance_defaults(out);
    if (!host_header_ok(host)) return IM_HOST_INVALID;
    if (!HOST_HAS(host, appearance)) return IM_HOST_UNSUPPORTED;
    im_appearance tmp;
    im_appearance_defaults(&tmp);
    im_host_result res = host->appearance(host->ctx, &tmp);
    if (res != IM_HOST_OK) return res;
    if (tmp.text_scale_percent < IM_APPEARANCE_TEXT_SCALE_MIN) tmp.text_scale_percent = IM_APPEARANCE_TEXT_SCALE_MIN;
    if (tmp.text_scale_percent > IM_APPEARANCE_TEXT_SCALE_MAX) tmp.text_scale_percent = IM_APPEARANCE_TEXT_SCALE_MAX;
    *out = tmp;
    return IM_HOST_OK;
}

void im_number_format_default(im_number_format *out) {
    if (!out) return;
    uint8_t *b = (uint8_t *)out;
    for (size_t i = 0u; i < sizeof(*out); i++) b[i] = 0u;
    out->decimal_sep[0] = '.';
    out->decimal_sep[1] = '\0';
    out->grouping_sep[0] = ',';
    out->grouping_sep[1] = '\0';
    out->negative_sign[0] = '-';
    out->negative_sign[1] = '\0';
    for (uint32_t d = 0u; d < 10u; d++) {
        out->digits[d][0] = (char)('0' + d);
        out->digits[d][1] = '\0';
    }
    out->primary_group = 3u;
    out->secondary_group = 3u;
    out->digit_sub = IM_DIGIT_SUB_NONE;
}

bool im_number_format_parse_grouping(const char *sgrouping, uint8_t *out_primary, uint8_t *out_secondary) {
    if (!sgrouping || !out_primary || !out_secondary || sgrouping[0] == '\0') return false;
    uint8_t parts[8];
    uint32_t count = 0u;
    const char *p = sgrouping;
    while (*p != '\0') {
        if (*p < '0' || *p > '9') return false;
        uint32_t val = 0u;
        while (*p >= '0' && *p <= '9') {
            val = val * 10u + (uint32_t)(*p - '0');
            if (val > 9u) return false;
            p++;
        }
        if (count >= 8u) return false;
        parts[count++] = (uint8_t)val;
        if (*p == ';') {
            p++;
            if (*p == '\0') return false;
        } else if (*p != '\0') {
            return false;
        }
    }
    if (count == 0u) return false;
    if (parts[0] == 0u) {
        if (count != 1u) return false;
        *out_primary = 0u;
        *out_secondary = 0u;
        return true;
    }
    for (uint32_t i = 0u; i + 1u < count; i++) {
        if (parts[i] == 0u) return false;
    }
    if (count == 1u) {
        *out_primary = parts[0];
        *out_secondary = 0u;
        return true;
    }
    if (count == 2u && parts[1] == 0u) {
        *out_primary = parts[0];
        *out_secondary = parts[0];
        return true;
    }
    if (count == 3u && parts[2] == 0u) {
        *out_primary = parts[0];
        *out_secondary = parts[1];
        return true;
    }
    return false;
}

im_host_result im_host_number_format(const im_host *host, im_number_format *out) {
    if (!out) return IM_HOST_INVALID;
    im_number_format_default(out);
    if (!host_header_ok(host)) return IM_HOST_INVALID;
    if (!HOST_HAS(host, number_format)) return IM_HOST_UNSUPPORTED;
    im_number_format tmp;
    im_number_format_default(&tmp);
    im_host_result res = host->number_format(host->ctx, &tmp);
    if (res != IM_HOST_OK) return res;
    if (tmp.decimal_sep[0] == '\0') {
        tmp.decimal_sep[0] = '.';
        tmp.decimal_sep[1] = '\0';
    }
    if (tmp.negative_sign[0] == '\0') {
        tmp.negative_sign[0] = '-';
        tmp.negative_sign[1] = '\0';
    }
    if (tmp.digit_sub < IM_DIGIT_SUB_CONTEXT || tmp.digit_sub > IM_DIGIT_SUB_NATIONAL) {
        tmp.digit_sub = IM_DIGIT_SUB_NONE;
    }
    *out = tmp;
    return IM_HOST_OK;
}
