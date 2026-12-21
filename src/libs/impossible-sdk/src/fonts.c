/* Impossible SDK: Windows host font discovery using pure Tier-0 kernel32 APIs. */
#include <impossible/fonts.h>
#include "fallback.h"
#include "fontset.h"
#include <windows.h>

static char wf_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static bool wf_ieq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (wf_lower(*a) != wf_lower(*b)) return false;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

static size_t wf_wlen(const wchar_t *s) {
    size_t n = 0;
    while (s && s[n]) n++;
    return n;
}

static bool wf_has_font_ext(const wchar_t *name) {
    size_t n = wf_wlen(name);
    if (n < 5u) return false;
    if (name[n - 4] != L'.') return false;
    wchar_t a = name[n - 3], b = name[n - 2], c = name[n - 1];
    if (a >= L'A' && a <= L'Z') a = (wchar_t)(a + 32);
    if (b >= L'A' && b <= L'Z') b = (wchar_t)(b + 32);
    if (c >= L'A' && c <= L'Z') c = (wchar_t)(c + 32);
    return (a == L't' && b == L't' && (c == L'f' || c == L'c')) ||
           (a == L'o' && b == L't' && c == L'f');
}

static bool wf_join_path(wchar_t *dst, size_t cap, const wchar_t *dir, const wchar_t *leaf) {
    size_t dl = wf_wlen(dir);
    size_t ll = wf_wlen(leaf);
    bool need_sep = (dl > 0 && dir[dl - 1] != L'\\' && dir[dl - 1] != L'/');
    if (dl + (need_sep ? 1u : 0u) + ll + 1u > cap) return false;
    size_t pos = 0;
    for (size_t i = 0; i < dl; i++) dst[pos++] = dir[i];
    if (need_sep) dst[pos++] = L'\\';
    for (size_t i = 0; i < ll; i++) dst[pos++] = leaf[i];
    dst[pos] = L'\0';
    return true;
}

static bool wf_is_reparse_or_dir(const wchar_t *path) {
    DWORD attr = GetFileAttributesW(path);
    if (attr == INVALID_FILE_ATTRIBUTES) return true;
    return (attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0;
}

static bool wf_dir_is_reparse(const wchar_t *dir_path) {
    DWORD attr = GetFileAttributesW(dir_path);
    if (attr == INVALID_FILE_ATTRIBUTES) return true;
    if ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0) return true;
    return (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

/* Pin dir_path AND every existing ancestor directory against concurrent deletion/rename/junction
   replacement (holding open directory handles without FILE_SHARE_DELETE). Pure Tier 0. */
typedef struct wf_dir_pin {
    HANDLE handles[64];
    uint32_t count;
} wf_dir_pin;

static void wf_unpin_safe_dir(wf_dir_pin *pin) {
    if (!pin) return;
    for (uint32_t i = 0; i < pin->count; ++i) {
        if (pin->handles[i] != INVALID_HANDLE_VALUE) CloseHandle(pin->handles[i]);
    }
    pin->count = 0u;
}

static bool wf_pin_one_dir(wf_dir_pin *pin, const wchar_t *path) {
    if (pin->count >= 64u) return false;
    if (wf_dir_is_reparse(path)) return false;
    HANDLE h = CreateFileW(path, FILE_LIST_DIRECTORY,
                           FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    if (wf_dir_is_reparse(path)) {
        CloseHandle(h);
        return false;
    }
    pin->handles[pin->count++] = h;
    return true;
}

static bool wf_pin_safe_dir(const wchar_t *dir_path, wf_dir_pin *pin) {
    pin->count = 0u;
    if (!dir_path || !dir_path[0]) return false;
    size_t len = wf_wlen(dir_path);
    if (len >= MAX_PATH * 2) return false;
    wchar_t buf[MAX_PATH * 2];
    for (size_t i = 0; i <= len; ++i) buf[i] = dir_path[i];
    while (len > 3u && (buf[len - 1u] == L'\\' || buf[len - 1u] == L'/')) {
        buf[--len] = L'\0';
    }
    size_t start = 0u;
    if (len >= 3u && buf[1] == L':' && (buf[2] == L'\\' || buf[2] == L'/')) {
        start = 3u;
    } else if (len >= 2u && (buf[0] == L'\\' || buf[0] == L'/') && (buf[1] == L'\\' || buf[1] == L'/')) {
        size_t sep = 0u;
        for (size_t i = 2u; i < len; ++i) {
            if (buf[i] == L'\\' || buf[i] == L'/') {
                ++sep;
                if (sep == 2u) { start = i + 1u; break; }
            }
        }
        if (start == 0u) return wf_pin_one_dir(pin, buf);
    }
    for (size_t i = start; i < len; ++i) {
        if (buf[i] == L'\\' || buf[i] == L'/') {
            wchar_t saved = buf[i];
            buf[i] = L'\0';
            bool ok = wf_pin_one_dir(pin, buf);
            buf[i] = saved;
            if (!ok) {
                wf_unpin_safe_dir(pin);
                return false;
            }
        }
    }
    if (!wf_pin_one_dir(pin, buf)) {
        wf_unpin_safe_dir(pin);
        return false;
    }
    return true;
}

static void *wf_alloc(const im_allocator *alloc, size_t size) {
    if (alloc && alloc->alloc) return alloc->alloc(alloc->ctx, size);
    return im_alloc(size);
}

static void wf_free(const im_allocator *alloc, void *ptr, size_t size) {
    if (!ptr) return;
    if (alloc && alloc->free) alloc->free(alloc->ctx, ptr, size);
    else im_free(ptr);
}

static bool wf_read_file_ex(const wchar_t *path, const wchar_t *dir_path,
                            const im_allocator *alloc, im_win_font_buffer *out, bool *out_oom) {
    if (out_oom) *out_oom = false;
    if (dir_path && wf_dir_is_reparse(dir_path)) return false;
    if (wf_is_reparse_or_dir(path)) return false;
    /* Open with FILE_FLAG_OPEN_REPARSE_POINT so a TOCTOU swap to a symlink/junction never
       follows the reparse target, and re-verify directory and file attributes after open. */
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    if ((dir_path && wf_dir_is_reparse(dir_path)) || wf_is_reparse_or_dir(path)) {
        CloseHandle(f);
        return false;
    }
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(f, &sz) || sz.QuadPart < 12 || sz.QuadPart > (64LL * 1024LL * 1024LL)) {
        CloseHandle(f);
        return false;
    }
    size_t total = (size_t)sz.QuadPart;
    uint8_t *mem = (uint8_t *)wf_alloc(alloc, total);
    if (!mem) {
        CloseHandle(f);
        if (out_oom) *out_oom = true;
        return false;
    }
    size_t got = 0;
    while (got < total) {
        DWORD chunk = (total - got > 0x40000000u) ? 0x40000000u : (DWORD)(total - got);
        DWORD nread = 0;
        if (!ReadFile(f, mem + got, chunk, &nread, NULL) || nread == 0) {
            wf_free(alloc, mem, total);
            CloseHandle(f);
            return false;
        }
        got += (size_t)nread;
    }
    CloseHandle(f);
    out->data = mem;
    out->size = total;
    return true;
}

static bool wf_read_file(const wchar_t *path, im_win_font_buffer *out) {
    return wf_read_file_ex(path, NULL, NULL, out, NULL);
}

static bool wf_try_file_match(const wchar_t *full_path, const char *family_utf8, im_win_font_buffer *out_buf) {
    im_win_font_buffer cand = { NULL, 0u, 0u };
    if (!wf_read_file(full_path, &cand)) return false;
    uint32_t nfaces = im_fontset_face_count(cand.data, cand.size);
    for (uint32_t fi = 0u; fi < nfaces; fi++) {
        if (im_fontset_face_has_family(cand.data, cand.size, fi, family_utf8)) {
            cand.face_index = fi;
            *out_buf = cand;
            return true;
        }
    }
    im_win_font_buffer_free(&cand);
    return false;
}

void im_win_font_buffer_free(im_win_font_buffer *buf) {
    if (!buf) return;
    if (buf->data) im_free(buf->data);
    buf->data = NULL;
    buf->size = 0u;
    buf->face_index = 0u;
}

bool im_win_fonts_find_family_in_dir(const wchar_t *dir_path, const char *family_utf8, im_win_font_buffer *out_buf) {
    if (!dir_path || !dir_path[0] || !family_utf8 || !family_utf8[0] || !out_buf) return false;
    out_buf->data = NULL;
    out_buf->size = 0u;
    out_buf->face_index = 0u;
    wf_dir_pin dir_pin;
    if (!wf_pin_safe_dir(dir_path, &dir_pin)) return false;

    /* Fast path for well-known Windows system font filenames before scanning the directory. */
    static const struct { const char *family; const wchar_t *file; } k_fast[] = {
        { "Segoe UI Variable", L"SegUIVar.ttf" },
        { "Segoe UI",          L"segoeui.ttf" },
        { "Cascadia Code",     L"CascadiaCode.ttf" },
        { "Selawik",           L"selawk.ttf" },
    };
    wchar_t full[MAX_PATH * 2];
    for (size_t i = 0; i < sizeof(k_fast) / sizeof(k_fast[0]); i++) {
        if (wf_ieq(family_utf8, k_fast[i].family)) {
            if (wf_join_path(full, sizeof(full) / sizeof(full[0]), dir_path, k_fast[i].file)) {
                if (wf_try_file_match(full, family_utf8, out_buf)) {
                    wf_unpin_safe_dir(&dir_pin);
                    return true;
                }
            }
        }
    }

    wchar_t pattern[MAX_PATH * 2];
    if (!wf_join_path(pattern, sizeof(pattern) / sizeof(pattern[0]), dir_path, L"*")) {
        wf_unpin_safe_dir(&dir_pin);
        return false;
    }
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        wf_unpin_safe_dir(&dir_pin);
        return false;
    }
    bool found = false;
    do {
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if (!wf_has_font_ext(fd.cFileName)) continue;
        if (wf_join_path(full, sizeof(full) / sizeof(full[0]), dir_path, fd.cFileName)) {
            if (wf_try_file_match(full, family_utf8, out_buf)) {
                found = true;
                break;
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    wf_unpin_safe_dir(&dir_pin);
    return found;
}

bool im_win_fonts_find_family(const char *family_utf8, im_win_font_buffer *out_buf) {
    if (!family_utf8 || !family_utf8[0] || !out_buf) return false;
    out_buf->data = NULL;
    out_buf->size = 0u;
    out_buf->face_index = 0u;

    wchar_t env[MAX_PATH];
    wchar_t dir[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(L"WINDIR", env, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        if (wf_join_path(dir, sizeof(dir) / sizeof(dir[0]), env, L"Fonts")) {
            if (im_win_fonts_find_family_in_dir(dir, family_utf8, out_buf)) return true;
        }
    }
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", env, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        if (wf_join_path(dir, sizeof(dir) / sizeof(dir[0]), env, L"Microsoft\\Windows\\Fonts")) {
            if (im_win_fonts_find_family_in_dir(dir, family_utf8, out_buf)) return true;
        }
    }
    return false;
}

bool im_win_fonts_resolve_or_fallback(const wchar_t *override_dir, const char *family_utf8,
                                      const uint8_t *fallback_data, size_t fallback_size,
                                      im_win_font_buffer *out_buf, bool *out_used_fallback) {
    if (!out_buf) return false;
    out_buf->data = NULL;
    out_buf->size = 0u;
    out_buf->face_index = 0u;
    if (out_used_fallback) *out_used_fallback = false;

    bool found = override_dir
        ? im_win_fonts_find_family_in_dir(override_dir, family_utf8, out_buf)
        : im_win_fonts_find_family(family_utf8, out_buf);
    if (found) return true;

    if (!fallback_data || fallback_size < 12u) return false;
    im_font_face_info info;
    if (!im_fontset_inspect_face(fallback_data, fallback_size, 0u, &info)) return false;
    uint8_t *copy = (uint8_t *)im_alloc(fallback_size);
    if (!copy) return false;
    for (size_t i = 0; i < fallback_size; i++) copy[i] = fallback_data[i];
    out_buf->data = copy;
    out_buf->size = fallback_size;
    if (out_used_fallback) *out_used_fallback = true;
    return true;
}

void im_win_font_fallback_store_destroy(im_win_font_fallback_store *store) {
    if (!store) return;
    im_allocator a = { store->alloc_fn, NULL, store->free_fn, store->alloc_ctx };
    const im_allocator *ap = (a.free != NULL) ? &a : NULL;
    if (store->buffers) {
        for (uint32_t i = 0; i < store->count; ++i) {
            if (store->buffers[i].data) {
                wf_free(ap, store->buffers[i].data, store->buffers[i].size);
            }
            store->buffers[i].data = NULL;
            store->buffers[i].size = 0u;
            store->buffers[i].face_index = 0u;
        }
        wf_free(ap, store->buffers, (size_t)store->capacity * sizeof(im_win_font_buffer));
    }
    store->buffers = NULL;
    store->count = 0u;
    store->capacity = 0u;
    store->alloc_fn = NULL;
    store->free_fn = NULL;
    store->alloc_ctx = NULL;
}

typedef struct wf_family_slot {
    char family[64];
    bool resolved;
    bool exact_normal;
    uint32_t wws_dist;
    im_font font;
} wf_family_slot;

/* Deterministic WWS distance to Regular (weight=400, stretch=5, slope=NORMAL). */
static uint32_t wf_wws_distance(const im_font_face_info *info) {
    uint32_t dw = (info->weight >= 400u) ? (uint32_t)(info->weight - 400u) : (uint32_t)(400u - info->weight);
    uint32_t ds = (info->stretch >= IM_FONT_STRETCH_NORMAL)
        ? (uint32_t)(info->stretch - IM_FONT_STRETCH_NORMAL)
        : (uint32_t)(IM_FONT_STRETCH_NORMAL - info->stretch);
    uint32_t dp = (uint32_t)info->slope;
    return dp * 100000u + ds * 2000u + dw;
}

static bool wf_store_push(im_win_font_fallback_store *store, const im_allocator *alloc,
                          im_win_font_buffer buf, uint32_t *out_idx) {
    if (store->count >= store->capacity) {
        uint32_t ncap = store->capacity ? store->capacity * 2u : 8u;
        size_t old_bytes = (size_t)store->capacity * sizeof(im_win_font_buffer);
        size_t new_bytes = (size_t)ncap * sizeof(im_win_font_buffer);
        im_win_font_buffer *nb = (im_win_font_buffer *)wf_alloc(alloc, new_bytes);
        if (!nb) return false;
        for (uint32_t i = 0; i < store->count; ++i) nb[i] = store->buffers[i];
        if (store->buffers) wf_free(alloc, store->buffers, old_bytes);
        store->buffers = nb;
        store->capacity = ncap;
    }
    if (out_idx) *out_idx = store->count;
    store->buffers[store->count++] = buf;
    return true;
}

static bool wf_match_file_into_slots(const wchar_t *full_path, const wchar_t *dir_path,
                                     const im_allocator *alloc,
                                     wf_family_slot *slots, uint32_t slot_count,
                                     im_win_font_fallback_store *store, uint32_t *exact_remaining, bool *oom) {
    im_win_font_buffer cand = { NULL, 0u, 0u };
    if (!wf_read_file_ex(full_path, dir_path, alloc, &cand, oom)) return false;
    uint32_t nfaces = im_fontset_face_count(cand.data, cand.size);
    bool kept = false;
    /* Validate each face ONCE and reuse its metadata across all configured family slots. */
    for (uint32_t fi = 0u; fi < nfaces && *exact_remaining > 0u; ++fi) {
        im_font_face_info info;
        if (!im_fontset_inspect_face(cand.data, cand.size, fi, &info)) continue;
        uint32_t dist = wf_wws_distance(&info);
        for (uint32_t s = 0; s < slot_count; ++s) {
            if (slots[s].exact_normal) continue;
            if (!wf_ieq(info.family, slots[s].family) && !wf_ieq(info.legacy_family, slots[s].family)) continue;
            if (slots[s].resolved && dist >= slots[s].wws_dist) continue;
            im_font opened;
            if (!im_font_init_face(&opened, cand.data, cand.size, fi)) continue;
            if (!kept) {
                if (!wf_store_push(store, alloc, cand, NULL)) {
                    wf_free(alloc, cand.data, cand.size);
                    *oom = true;
                    return false;
                }
                kept = true;
            }
            slots[s].font = opened;
            slots[s].resolved = true;
            slots[s].wws_dist = dist;
            if (dist == 0u) {
                slots[s].exact_normal = true;
                --(*exact_remaining);
            }
        }
    }
    if (!kept) wf_free(alloc, cand.data, cand.size);
    return kept;
}

static void wf_scan_dir_for_slots(const wchar_t *dir_path, const im_allocator *alloc,
                                  wf_family_slot *slots, uint32_t slot_count,
                                  im_win_font_fallback_store *store, uint32_t *exact_remaining, bool *oom) {
    if (!dir_path || !dir_path[0] || *exact_remaining == 0u || *oom) return;
    wf_dir_pin dir_pin;
    if (!wf_pin_safe_dir(dir_path, &dir_pin)) return;

    static const struct { const char *family; const wchar_t *file; } k_fast[] = {
        { "Segoe UI Variable", L"SegUIVar.ttf" },
        { "Segoe UI",          L"segoeui.ttf" },
        { "Segoe UI Symbol",   L"seguisym.ttf" },
        { "Cambria Math",      L"cambria.ttc" },
        { "Arial",             L"arial.ttf" },
        { "Tahoma",            L"tahoma.ttf" },
        { "Nirmala UI",        L"Nirmala.ttc" },
        { "Microsoft YaHei UI",L"msyh.ttc" },
        { "Yu Gothic UI",      L"YuGothR.ttc" },
        { "Malgun Gothic",     L"malgun.ttf" },
        { "Leelawadee UI",     L"LeelawUI.ttf" },
        { "Cascadia Code",     L"CascadiaCode.ttf" },
        { "Selawik",           L"selawk.ttf" },
    };
    wchar_t full[MAX_PATH * 2];
    for (size_t i = 0; i < sizeof(k_fast) / sizeof(k_fast[0]) && *exact_remaining > 0u && !*oom; ++i) {
        bool want = false;
        for (uint32_t s = 0; s < slot_count; ++s) {
            if (!slots[s].exact_normal && wf_ieq(slots[s].family, k_fast[i].family)) {
                want = true;
                break;
            }
        }
        if (!want) continue;
        if (wf_join_path(full, sizeof(full) / sizeof(full[0]), dir_path, k_fast[i].file)) {
            wf_match_file_into_slots(full, dir_path, alloc, slots, slot_count, store, exact_remaining, oom);
        }
    }
    if (*exact_remaining == 0u || *oom) {
        wf_unpin_safe_dir(&dir_pin);
        return;
    }

    /* Single directory scan for any still-unresolved or non-exact-Regular families. */
    wchar_t pattern[MAX_PATH * 2];
    if (!wf_join_path(pattern, sizeof(pattern) / sizeof(pattern[0]), dir_path, L"*")) {
        wf_unpin_safe_dir(&dir_pin);
        return;
    }
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        wf_unpin_safe_dir(&dir_pin);
        return;
    }
    do {
        if (*exact_remaining == 0u || *oom) break;
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if (!wf_has_font_ext(fd.cFileName)) continue;
        if (wf_join_path(full, sizeof(full) / sizeof(full[0]), dir_path, fd.cFileName)) {
            wf_match_file_into_slots(full, dir_path, alloc, slots, slot_count, store, exact_remaining, oom);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    wf_unpin_safe_dir(&dir_pin);
}

bool im_win_fonts_load_fallback(im_win_font_fallback_store *out_store,
                                struct im_font_fallback *out_chain,
                                const struct im_allocator *alloc,
                                const char *fallback_json, size_t fallback_json_len,
                                const wchar_t *override_dir,
                                const struct im_fontset *bundled_fs) {
    if (!out_store || !out_chain || !alloc || !alloc->alloc || !alloc->realloc || !alloc->free) return false;
    if (!fallback_json || fallback_json_len == 0u) return false;

    im_fallback_list list;
    im_fallback_list_init(&list, *alloc);
    if (!im_fallback_list_parse_json(&list, *alloc, fallback_json, fallback_json_len)) {
        return false;
    }

    wf_family_slot *slots = NULL;
    size_t slots_bytes = 0u;
    uint32_t slot_count = 0u;
    if (list.count > 0u) {
        slots_bytes = (size_t)list.count * sizeof(wf_family_slot);
        slots = (wf_family_slot *)wf_alloc(alloc, slots_bytes);
        if (!slots) {
            im_fallback_list_destroy(&list);
            return false;
        }
        for (uint32_t i = 0; i < list.count; ++i) {
            bool dup = false;
            for (uint32_t j = 0; j < slot_count; ++j) {
                if (wf_ieq(slots[j].family, list.rules[i].family)) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                wf_family_slot *sl = &slots[slot_count++];
                for (size_t k = 0; k < 64u; ++k) sl->family[k] = list.rules[i].family[k];
                sl->resolved = false;
                sl->exact_normal = false;
                sl->wws_dist = UINT32_MAX;
            }
        }
    }

    im_win_font_fallback_store tmp_store = { NULL, 0u, 0u, alloc->alloc, alloc->free, alloc->ctx };
    im_font_fallback tmp_chain;
    im_font_fallback_init(&tmp_chain, *alloc);
    uint32_t remaining = slot_count;
    bool oom = false;

    if (remaining > 0u) {
        if (override_dir) {
            wf_scan_dir_for_slots(override_dir, alloc, slots, slot_count, &tmp_store, &remaining, &oom);
        } else {
            wchar_t env[MAX_PATH];
            wchar_t dir[MAX_PATH * 2];
            DWORD n = GetEnvironmentVariableW(L"WINDIR", env, MAX_PATH);
            if (n > 0 && n < MAX_PATH && wf_join_path(dir, sizeof(dir) / sizeof(dir[0]), env, L"Fonts")) {
                wf_scan_dir_for_slots(dir, alloc, slots, slot_count, &tmp_store, &remaining, &oom);
            }
            if (remaining > 0u && !oom) {
                n = GetEnvironmentVariableW(L"LOCALAPPDATA", env, MAX_PATH);
                if (n > 0 && n < MAX_PATH && wf_join_path(dir, sizeof(dir) / sizeof(dir[0]), env, L"Microsoft\\Windows\\Fonts")) {
                    wf_scan_dir_for_slots(dir, alloc, slots, slot_count, &tmp_store, &remaining, &oom);
                }
            }
        }
    }

    /* Fall back to optional bundled_fs only for families not found on the host (host takes precedence). */
    if (!oom && remaining > 0u && bundled_fs) {
        for (uint32_t s = 0; s < slot_count; ++s) {
            if (slots[s].resolved) continue;
            if (im_fontset_open_exact(bundled_fs, slots[s].family, 400u, IM_FONT_STRETCH_NORMAL,
                                      IM_FONT_SLOPE_NORMAL, &slots[s].font, NULL)) {
                slots[s].resolved = true;
                --remaining;
            }
        }
    }

    bool ok = !oom;
    for (uint32_t i = 0; ok && i < list.count; ++i) {
        for (uint32_t s = 0; s < slot_count; ++s) {
            if (wf_ieq(slots[s].family, list.rules[i].family)) {
                if (slots[s].resolved) {
                    if (!im_font_fallback_add_owned(&tmp_chain, list.rules[i].script_id,
                                                    list.rules[i].family, &slots[s].font)) {
                        ok = false;
                    }
                }
                break;
            }
        }
    }

    if (slots) wf_free(alloc, slots, slots_bytes);
    im_fallback_list_destroy(&list);

    if (!ok) {
        im_font_fallback_destroy(&tmp_chain);
        im_win_font_fallback_store_destroy(&tmp_store);
        return false;
    }

    im_font_fallback_destroy(out_chain);
    im_win_font_fallback_store_destroy(out_store);
    *out_store = tmp_store;
    *out_chain = tmp_chain;
    return true;
}
