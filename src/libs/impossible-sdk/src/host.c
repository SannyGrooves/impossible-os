/* Impossible SDK: Windows Tier 0/1 implementation of the portable im_host callback table. */
#include <impossible/appearance.h>
#include <impossible/settings.h>
#include <impossible/win_host.h>
#include "accent.h"
#include "gesture.h"
#include "host.h"
#include "input.h"
#include "window_state.h"
#include <windows.h>

static void *win_alloc(void *ctx, size_t size) {
    (void)ctx;
    if (size == 0u) return NULL;
    HANDLE heap = GetProcessHeap();
    if (!heap) return NULL;
    return HeapAlloc(heap, HEAP_ZERO_MEMORY, size);
}

static void *win_realloc(void *ctx, void *ptr, size_t old_size, size_t new_size) {
    (void)ctx;
    (void)old_size;
    HANDLE heap = GetProcessHeap();
    if (!heap) return NULL;
    if (new_size == 0u) {
        if (ptr) HeapFree(heap, 0, ptr);
        return NULL;
    }
    if (!ptr) {
        return HeapAlloc(heap, HEAP_ZERO_MEMORY, new_size);
    }
    return HeapReAlloc(heap, HEAP_ZERO_MEMORY, ptr, new_size);
}

static void win_free(void *ctx, void *ptr, size_t size) {
    (void)ctx;
    (void)size;
    if (!ptr) return;
    HANDLE heap = GetProcessHeap();
    if (heap) HeapFree(heap, 0, ptr);
}

static uint32_t win_now_ms(void *ctx) {
    (void)ctx;
    LARGE_INTEGER freq, count;
    if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0) return 0u;
    if (!QueryPerformanceCounter(&count) || count.QuadPart < 0) return 0u;
    uint64_t c = (uint64_t)count.QuadPart;
    uint64_t f = (uint64_t)freq.QuadPart;
    uint64_t sec = c / f;
    uint64_t rem = c % f;
    uint64_t ms = sec * 1000ULL + (rem * 1000ULL) / f;
    return (uint32_t)ms;
}

HCURSOR im_win_cursor_for_kind(int kind) {
    LPCWSTR id = (LPCWSTR)IDC_ARROW;
    switch (kind) {
    case IM_CURSOR_ARROW: id = (LPCWSTR)IDC_ARROW; break;
    case IM_CURSOR_IBEAM: id = (LPCWSTR)IDC_IBEAM; break;
    case IM_CURSOR_HAND: id = (LPCWSTR)IDC_HAND; break;
    case IM_CURSOR_SIZE_WE: id = (LPCWSTR)IDC_SIZEWE; break;
    case IM_CURSOR_SIZE_NS: id = (LPCWSTR)IDC_SIZENS; break;
    case IM_CURSOR_WAIT: id = (LPCWSTR)IDC_WAIT; break;
    default: return NULL;
    }
    return LoadCursorW(NULL, id);
}

static im_host_result win_set_cursor(void *ctx, im_cursor cursor) {
    if (cursor < IM_CURSOR_ARROW || cursor > IM_CURSOR_WAIT) {
        return IM_HOST_INVALID;
    }
    HCURSOR hcur = im_win_cursor_for_kind((int)cursor);
    if (!hcur) return IM_HOST_FAILED;
    if (ctx) {
        im_window *window = (im_window *)ctx;
        window->cursor_kind = (int)cursor;
        if (window->state) {
            window->state->cursor = hcur;
            if (window->state->hide_cursor || window->state->preview) return IM_HOST_OK;
        }
    }
    SetCursor(hcur);
    return IM_HOST_OK;
}

/* The window backdrop a frame asks for: the window-backdrop region that covers the whole client, unless the user's
   settings force its fallback; no such region asks for none. */
static im_backdrop_kind backdrop_for_frame(RECT client, const im_material_region *regions, uint32_t count) {
    for (uint32_t i = count; i-- > 0u;) { /* the last recorded window background wins */
        const im_material_region *r = &regions[i];
        if (!im_material_region_covers_client(r, client.right, client.bottom)) continue;
        if (r->forced_fallback) return IM_BACKDROP_NONE;
        if (r->kind == IM_MATERIAL_MICA) return IM_BACKDROP_MICA;
        if (r->kind == IM_MATERIAL_MICA_ALT) return IM_BACKDROP_MICA_ALT;
        return IM_BACKDROP_ACRYLIC;
    }
    return IM_BACKDROP_NONE;
}

static im_host_result win_present_materials(void *ctx, const im_material_region *regions, uint32_t count) {
    im_window *window = (im_window *)ctx;
    if (!window) return IM_HOST_INVALID;
    if (count > 0u && !regions) return IM_HOST_INVALID;
    RECT client = {0, 0, 0, 0};
    if (window->state && window->state->native && !GetClientRect(window->state->native, &client)) {
        window->backdrop_active = false;
        return IM_HOST_UNSUPPORTED;
    }
    im_backdrop_kind want = backdrop_for_frame(client, regions, count);
    if (want == window->applied_backdrop && (want == IM_BACKDROP_NONE) == !window->backdrop_active) return IM_HOST_OK;
    if (im_window_set_backdrop(window, want)) return IM_HOST_OK;
    /* Refused (older Windows, or DWM failed): the frame keeps its fallback colours. */
    window->backdrop_active = false;
    return IM_HOST_UNSUPPORTED;
}

static im_host_result win_caret_blink_ms(void *ctx, uint32_t *out_ms) {
    if (!out_ms) return IM_HOST_INVALID;
    im_window *window = (im_window *)ctx;
    im_appearance snap;
    if (!im_appearance_read_window(window, &snap)) {
        *out_ms = IM_HOST_DEFAULT_CARET_BLINK_MS;
        return IM_HOST_UNSUPPORTED;
    }
    *out_ms = snap.caret_blink_ms;
    return IM_HOST_OK;
}

static im_host_result win_transparency_enabled(void *ctx, bool *out_enabled) {
    if (!out_enabled) return IM_HOST_INVALID;
    im_window *window = (im_window *)ctx;
    im_appearance snap;
    if (!im_appearance_read_window(window, &snap)) return IM_HOST_UNSUPPORTED;
    *out_enabled = snap.transparency_enabled;
    return IM_HOST_OK;
}

static im_host_result win_system_palette(void *ctx, im_palette *out_palette) {
    if (!out_palette) return IM_HOST_INVALID;
    im_window *window = (im_window *)ctx;
    im_appearance snap;
    if (!im_appearance_read_window(window, &snap)) return IM_HOST_UNSUPPORTED;
    *out_palette = snap.palette;
    return IM_HOST_OK;
}

static im_host_result win_appearance(void *ctx, im_appearance *out) {
    if (!out) return IM_HOST_INVALID;
    im_window *window = (im_window *)ctx;
    if (!im_appearance_read_window(window, out)) return IM_HOST_UNSUPPORTED;
    return IM_HOST_OK;
}

/* Round a 16.16 fixed-point DIP coordinate to device pixels at dpi in one step (signed round-to-nearest). */
static int fixed_dip_to_dev_px(im_fixed v, int dpi) {
    if (dpi <= 0) dpi = 96;
    int64_t denom = (int64_t)96 * (int64_t)IM_ONE;
    int64_t num = (int64_t)v * (int64_t)dpi;
    return (int)((num >= 0 ? (num + denom / 2) : (num - denom / 2)) / denom);
}

static im_popup_bounds host_anchor_to_screen(im_window *window, im_rect anchor_dip) {
    HWND hwnd = window->state->native;
    int dpi = (int)GetDpiForWindow(hwnd);
    if (dpi <= 0) dpi = 96;
    POINT tl = {fixed_dip_to_dev_px(anchor_dip.left, dpi), fixed_dip_to_dev_px(anchor_dip.top, dpi)};
    POINT br = {fixed_dip_to_dev_px(anchor_dip.right, dpi), fixed_dip_to_dev_px(anchor_dip.bottom, dpi)};
    ClientToScreen(hwnd, &tl);
    ClientToScreen(hwnd, &br);
    return (im_popup_bounds){(int)tl.x, (int)tl.y, (int)br.x, (int)br.y};
}

typedef struct host_popup_bridge {
    im_window *owner;
    void *user;
    void (*paint)(im_host_popup_handle handle, void *user, im_surface *surface);
    bool (*event)(im_host_popup_handle handle, void *user, const im_input_event *event);
    void (*on_dismiss)(void *user, im_host_popup_handle handle);
} host_popup_bridge;

static void win_host_popup_paint_thunk(im_popup_handle handle, void *raw, im_canvas *canvas) {
    host_popup_bridge *br = (host_popup_bridge *)raw;
    if (!br || !br->paint || !canvas || !canvas->pixels) return;
    im_palette pal = {.theme = IM_DARK};
    if (br->owner && br->owner->state && br->owner->state->has_palette) {
        pal = br->owner->state->last_palette;
    }
    im_surface surface = {
        .pixels = canvas->pixels,
        .width = canvas->width,
        .height = canvas->height,
        .stride = canvas->width,
        .palette = pal,
        .scale = (im_fixed)(canvas->scale * (float)IM_ONE + 0.5f),
        .premul_alpha = (br->owner && br->owner->backdrop_active),
    };
    br->paint((im_host_popup_handle)handle, br->user, &surface);
}

static bool win_host_popup_event_thunk(im_popup_handle handle, void *raw, const im_event *ev) {
    host_popup_bridge *br = (host_popup_bridge *)raw;
    if (!br || !br->event || !ev) return false;
    im_input_event iev;
    if (!im_win_event_to_input(ev, &iev)) return false;
    return br->event((im_host_popup_handle)handle, br->user, &iev);
}

static void win_host_popup_dismiss_thunk(im_popup_handle handle, void *raw) {
    host_popup_bridge *br = (host_popup_bridge *)raw;
    if (!br) return;
    void *user = br->user;
    void (*cb)(void *, im_host_popup_handle) = br->on_dismiss;
    HeapFree(GetProcessHeap(), 0, br);
    if (cb) cb(user, (im_host_popup_handle)handle);
}

static im_host_result win_popup_open(void *ctx, const im_host_popup_desc *desc, im_host_popup_handle *out_handle) {
    if (out_handle) *out_handle = 0u;
    im_window *window = (im_window *)ctx;
    if (!window || !desc || !out_handle || desc->width_dip <= 0 || desc->height_dip <= 0) {
        return IM_HOST_INVALID;
    }
    if (!window->state || !window->state->native || window->state->closing) {
        return IM_HOST_FAILED;
    }
    host_popup_bridge *br = NULL;
    if (desc->paint || desc->event || desc->on_dismiss) {
        br = (host_popup_bridge *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*br));
        if (!br) return IM_HOST_FAILED;
        br->owner = window;
        br->user = desc->user;
        br->paint = desc->paint;
        br->event = desc->event;
        br->on_dismiss = desc->on_dismiss;
    }
    im_popup_config cfg = {
        .anchor = host_anchor_to_screen(window, desc->anchor_dip),
        .width_dip = desc->width_dip,
        .height_dip = desc->height_dip,
        .placement = (im_popup_edge)desc->placement,
        .anchor_is_client_dip = false,
        .user = br,
        .paint = (br && br->paint) ? win_host_popup_paint_thunk : NULL,
        .event = (br && br->event) ? win_host_popup_event_thunk : NULL,
        .on_dismiss = br ? win_host_popup_dismiss_thunk : NULL,
    };
    im_popup_handle h = im_popup_open(window, &cfg);
    if (h == 0u) {
        if (br) HeapFree(GetProcessHeap(), 0, br);
        return IM_HOST_FAILED;
    }
    *out_handle = (im_host_popup_handle)h;
    return IM_HOST_OK;
}

static im_host_result win_popup_move(void *ctx, im_host_popup_handle handle, im_rect anchor_dip,
                                     int32_t width_dip, int32_t height_dip, im_popup_placement placement) {
    im_window *window = (im_window *)ctx;
    if (!window || handle == 0u || width_dip <= 0 || height_dip <= 0) return IM_HOST_INVALID;
    if (!window->state || !window->state->native) return IM_HOST_FAILED;
    if (!im_win_popup_owned_by((im_popup_handle)handle, window)) return IM_HOST_INVALID;
    im_popup_bounds b = host_anchor_to_screen(window, anchor_dip);
    return im_popup_move((im_popup_handle)handle, b, width_dip, height_dip, (im_popup_edge)placement, false)
        ? IM_HOST_OK : IM_HOST_FAILED;
}

static im_host_result win_popup_close(void *ctx, im_host_popup_handle handle) {
    im_window *window = (im_window *)ctx;
    if (!window || handle == 0u) return IM_HOST_INVALID;
    if (!im_win_popup_owned_by((im_popup_handle)handle, window)) return IM_HOST_INVALID;
    return im_popup_close((im_popup_handle)handle) ? IM_HOST_OK : IM_HOST_FAILED;
}

static im_host_result win_number_format(void *ctx, im_number_format *out) {
    if (!out) return IM_HOST_INVALID;
    const im_window *window = (const im_window *)ctx;
    return im_number_format_read_window(window, out) ? IM_HOST_OK : IM_HOST_FAILED;
}

void im_win_host_init(im_host *host, im_window *window) {
    if (!host) return;
    memset(host, 0, sizeof(*host));
    host->version = IM_HOST_VERSION;
    host->size = (uint32_t)sizeof(*host);
    host->ctx = window;
    host->alloc = win_alloc;
    host->realloc = win_realloc;
    host->free = win_free;
    host->now_ms = win_now_ms;
    host->set_cursor = win_set_cursor;
    host->caret_blink_ms = win_caret_blink_ms;
    host->present_materials = win_present_materials;
    host->transparency_enabled = win_transparency_enabled;
    host->system_palette = win_system_palette;
    host->popup_open = win_popup_open;
    host->popup_move = win_popup_move;
    host->popup_close = win_popup_close;
    host->appearance = win_appearance;
    host->number_format = win_number_format;
}

typedef LANGID (WINAPI *get_thread_ui_lang_fn)(void);

#ifdef IM_WORKER_TEST_HOOKS
static uint32_t g_host_load_calls = 0u;
#endif

static bool win_thread_uses_turkic_casing(void) {
    static int once_state = 0; /* 0 = uninit, 1 = loading, 2 = done */
    static void *cached_fn = NULL;
    if (__atomic_load_n(&once_state, __ATOMIC_ACQUIRE) != 2) {
        int expected = 0;
        if (__atomic_compare_exchange_n(&once_state, &expected, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            HMODULE k32 = LoadLibraryW(L"kernel32.dll");
            void *fn = k32 ? (void *)GetProcAddress(k32, "GetThreadUILanguage") : NULL;
#ifdef IM_WORKER_TEST_HOOKS
            __atomic_add_fetch(&g_host_load_calls, 1u, __ATOMIC_RELAXED);
#endif
            __atomic_store_n(&cached_fn, fn ? fn : (void *)(uintptr_t)1, __ATOMIC_RELEASE);
            __atomic_store_n(&once_state, 2, __ATOMIC_RELEASE);
        } else {
            while (__atomic_load_n(&once_state, __ATOMIC_ACQUIRE) != 2) {
#if defined(__x86_64__) || defined(__i386__)
                __builtin_ia32_pause();
#endif
            }
        }
    }
    void *p = __atomic_load_n(&cached_fn, __ATOMIC_ACQUIRE);
    if (!p || p == (void *)(uintptr_t)1) return false;
    uint16_t primary = (uint16_t)(((get_thread_ui_lang_fn)p)() & 0x3FFu);
    return primary == 0x1Fu /* LANG_TURKISH */ || primary == 0x2Cu /* LANG_AZERI */;
}

#ifdef IM_WORKER_TEST_HOOKS
uint32_t im_host_test_probe_resolver(void) {
    (void)win_thread_uses_turkic_casing();
    return __atomic_load_n(&g_host_load_calls, __ATOMIC_ACQUIRE);
}
#endif

static bool win_gesture_request_frame(IM_CONTEXT void *ctx, uint32_t delay_ms) {
    im_window *window = (im_window *)ctx;
    if (!window) return false;
    return im_window_request_frame(window, delay_ms);
}

void im_win_gesture_bind_window(im_gesture_recognizer *rec, im_window *window) {
    if (!rec) return;
    rec->request_frame = window ? win_gesture_request_frame : NULL;
    rec->request_frame_ctx = window;
}

static bool translate_input(const im_event *wev, im_input_event *out, bool menu) {
    if (!wev || !out) return false;
    memset(out, 0, sizeof(*out));
    /* Never wrap a menu hit to the opposite edge. Cancellation and leave
       still release their contacts even without a representable position. */
    bool positioned = wev->kind == IM_POINTER_MOVE || wev->kind == IM_POINTER_DOWN ||
                      wev->kind == IM_POINTER_UP || wev->kind == IM_POINTER_WHEEL ||
                      wev->kind == IM_TOUCH_DOWN || wev->kind == IM_TOUCH_MOVE || wev->kind == IM_TOUCH_UP;
    if (menu && positioned && (wev->x < INT32_MIN/IM_ONE || wev->x > INT32_MAX/IM_ONE ||
                               wev->y < INT32_MIN/IM_ONE || wev->y > INT32_MAX/IM_ONE)) return false;
    out->dev_x = (im_fixed)((int64_t)wev->x * (int64_t)IM_ONE);
    out->dev_y = (im_fixed)((int64_t)wev->y * (int64_t)IM_ONE);
    out->wheel_dx = wev->dx;
    out->wheel_dy = wev->dy;
    out->key = wev->key;
    out->codepoint = wev->codepoint;
    out->pointer_id = wev->pointer_id;
    out->mods = wev->mods;
    out->timestamp_ms = wev->timestamp_ms;
    out->pointer_valid_mask = wev->pointer_valid_mask;
    out->pressure = wev->pressure;
    out->tilt_x = wev->tilt_x;
    out->tilt_y = wev->tilt_y;
    out->pen_flags = wev->pen_flags;
    out->wheel_is_precise = wev->wheel_is_precise;
    /* Zero-initialized IM_TOUCH_* events (pointer_kind == 0) remain IM_DEVICE_TOUCH for compatibility. */
    im_pointer_device contact_dev = (wev->pointer_kind == IM_POINTER_KIND_PEN)
                                  ? IM_DEVICE_PEN : IM_DEVICE_TOUCH;
    if (menu && wev->kind == IM_POINTER_LEAVE) {
        out->kind = IM_INPUT_POINTER_LEAVE;
        out->device = wev->pointer_kind == IM_POINTER_KIND_PEN ? IM_DEVICE_PEN : IM_DEVICE_MOUSE;
        return true;
    }
    if (menu && wev->mouse_button == IM_MOUSE_BUTTON_SECONDARY &&
        (wev->kind == IM_POINTER_DOWN || wev->kind == IM_POINTER_UP)) {
        out->kind = wev->kind == IM_POINTER_DOWN ? IM_INPUT_SECONDARY_DOWN : IM_INPUT_SECONDARY_UP;
        out->device = IM_DEVICE_MOUSE;
        out->pointer_id = 0;
        return true;
    }
    switch (wev->kind) {
    case IM_POINTER_MOVE:
        out->kind = IM_INPUT_POINTER_MOVE;
        out->device = IM_DEVICE_MOUSE;
        out->pointer_id = 0u;
        return true;
    case IM_POINTER_DOWN:
        if (wev->mouse_button != IM_MOUSE_BUTTON_NONE && wev->mouse_button != IM_MOUSE_BUTTON_PRIMARY) {
            return false;
        }
        out->kind = IM_INPUT_POINTER_DOWN;
        out->device = IM_DEVICE_MOUSE;
        out->pointer_id = 0u;
        return true;
    case IM_POINTER_UP:
        if (wev->mouse_button != IM_MOUSE_BUTTON_NONE && wev->mouse_button != IM_MOUSE_BUTTON_PRIMARY) {
            return false;
        }
        out->kind = IM_INPUT_POINTER_UP;
        out->device = IM_DEVICE_MOUSE;
        out->pointer_id = 0u;
        return true;
    case IM_POINTER_CANCEL:
        out->kind = IM_INPUT_POINTER_CANCEL;
        out->device = IM_DEVICE_MOUSE;
        out->pointer_id = 0u;
        return true;
    case IM_POINTER_WHEEL:
        out->kind = IM_INPUT_POINTER_WHEEL;
        out->device = IM_DEVICE_MOUSE;
        out->pointer_id = 0u;
        return true;
    case IM_TOUCH_DOWN:
        out->kind = IM_INPUT_POINTER_DOWN;
        out->device = contact_dev;
        return true;
    case IM_TOUCH_MOVE:
        out->kind = IM_INPUT_POINTER_MOVE;
        out->device = contact_dev;
        return true;
    case IM_TOUCH_UP:
        out->kind = IM_INPUT_POINTER_UP;
        out->device = contact_dev;
        return true;
    case IM_TOUCH_CANCEL:
        out->kind = IM_INPUT_POINTER_CANCEL;
        out->device = contact_dev;
        return true;
    case IM_KEY_DOWN:
        out->kind = IM_INPUT_KEY_DOWN;
        out->key_repeat = wev->key_repeat;
        return true;
    case IM_KEY_UP:
        out->kind = IM_INPUT_KEY_UP;
        return true;
    case IM_TEXT_INPUT:
        out->kind = IM_INPUT_TEXT;
        if (win_thread_uses_turkic_casing()) out->mods |= IM_INPUT_MOD_TURKIC;
        return true;
    case IM_DPI_CHANGED:
        out->kind = IM_INPUT_DPI_CHANGED;
        out->new_scale = wev->dpi > 0
            ? (im_fixed)(((int64_t)wev->dpi * (int64_t)IM_ONE + 48) / 96)
            : IM_ONE;
        return true;
    case IM_THEME_CHANGED:
        out->kind = IM_INPUT_APPEARANCE_CHANGED;
        return true;
    case IM_NUMBER_FORMAT_CHANGED:
        out->kind = IM_INPUT_NUMBER_FORMAT_CHANGED;
        return true;
    case IM_WINDOW_FOCUS_LOST:
        out->kind = IM_INPUT_FOCUS_LOST;
        return true;
    default:
        return false;
    }
}

bool im_win_event_to_menu_input(const im_event *wev, im_input_event *out) {
    return translate_input(wev, out, true);
}

bool im_win_event_to_input(const im_event *wev, im_input_event *out) {
    return translate_input(wev, out, false);
}
