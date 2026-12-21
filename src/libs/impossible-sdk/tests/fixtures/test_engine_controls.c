/* Engine-agnostic four-control verification suite compiled once and linked against BOTH
   the kit engine (ui/engine_kit.c) and the independent second engine (tests/fixtures/engine_alt.c).
   Includes ONLY ui/engine.h, engine_alt_test.h, and ui/controls/ headers (zero kit engine headers). */
#include <impossible/base.h>
#include <windows.h>
#include "accent.h"
#include "controls/button.h"
#include "controls/listview.h"
#include "controls/textbox.h"
#include "controls/toggle.h"
#include "draw.h"
#include "engine.h"
#include "engine_alt_test.h"

#define FX(n) ((im_fixed)((int64_t)(n) * IM_ONE))

static int g_fail = 0;

static void out_str(DWORD h_id, const char *s) {
    HANDLE h = GetStdHandle(h_id);
    DWORD len = 0u;
    while (s[len]) len++;
    DWORD wr = 0u;
    WriteFile(h, s, len, &wr, NULL);
}

static void check(bool cond, const char *msg) {
    if (!cond) {
        out_str(STD_ERROR_HANDLE, "FAIL: ");
        out_str(STD_ERROR_HANDLE, msg);
        out_str(STD_ERROR_HANDLE, "\n");
        g_fail++;
    }
}

typedef struct test_heap {
    HANDLE heap;
    int fail_after; /* < 0: never fail; >= 0: fail when alloc_calls >= fail_after */
    int alloc_calls;
} test_heap;

static IM_MEMORY void *th_alloc(IM_CONTEXT void *vctx, size_t n) {
    test_heap *h = (test_heap *)vctx;
    int idx = h->alloc_calls++;
    if (h->fail_after >= 0 && idx >= h->fail_after) return NULL;
    return HeapAlloc(h->heap, 0, n ? n : 1u);
}

static IM_MEMORY void *th_realloc(IM_CONTEXT void *vctx, IM_MEMORY void *p, size_t o, size_t n) {
    (void)o;
    test_heap *h = (test_heap *)vctx;
    int idx = h->alloc_calls++;
    if (h->fail_after >= 0 && idx >= h->fail_after) return NULL;
    return p ? HeapReAlloc(h->heap, 0, p, n ? n : 1u) : HeapAlloc(h->heap, 0, n ? n : 1u);
}

static void th_free(IM_CONTEXT void *vctx, IM_MEMORY void *p, size_t n) {
    (void)n;
    test_heap *h = (test_heap *)vctx;
    if (p) HeapFree(h->heap, 0, p);
}

static bool streq_n(const char *a, size_t alen, const char *b) {
    size_t blen = 0u;
    while (b[blen]) blen++;
    if (alen != blen) return false;
    for (size_t i = 0u; i < alen; i++) {
        if (a[i] != b[i]) return false;
    }
    return true;
}

static void fill_px(uint32_t *buf, int n, uint32_t col) {
    for (int i = 0; i < n; i++) buf[i] = col;
}

static bool px_equal(const uint32_t *a, const uint32_t *b, int n) {
    for (int i = 0; i < n; i++) {
        if (a[i] != b[i]) return false;
    }
    return true;
}

static int px_changed(const uint32_t *a, uint32_t bg, int n) {
    int c = 0;
    for (int i = 0; i < n; i++) {
        if (a[i] != bg) c++;
    }
    return c;
}

static im_input_event ev_ptr(im_input_event_kind kind, int x, int y, uint32_t ts) {
    im_input_event e = {0};
    e.kind = kind;
    e.device = IM_DEVICE_MOUSE;
    e.dev_x = FX(x);
    e.dev_y = FX(y);
    e.timestamp_ms = ts;
    return e;
}

static im_input_event ev_key(im_input_event_kind kind, int32_t vk, uint32_t mods, uint32_t ts) {
    im_input_event e = {0};
    e.kind = kind;
    e.key = vk;
    e.mods = mods;
    e.timestamp_ms = ts;
    return e;
}

static im_input_event ev_text(uint32_t cp, uint32_t ts) {
    im_input_event e = {0};
    e.kind = IM_INPUT_TEXT;
    e.codepoint = cp;
    e.timestamp_ms = ts;
    return e;
}

static im_input_event ev_wheel(int x, int y, int32_t dy, uint32_t ts) {
    im_input_event e = {0};
    e.kind = IM_INPUT_POINTER_WHEEL;
    e.dev_x = FX(x);
    e.dev_y = FX(y);
    e.wheel_dy = dy;
    e.timestamp_ms = ts;
    return e;
}

static bool load_bundled_font(im_font *out_font, uint8_t **out_buf, size_t *out_len) {
    *out_buf = NULL;
    *out_len = 0u;
    HANDLE f = CreateFileA("fonts\\selawk.ttf", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        f = CreateFileA("fonts/selawk.ttf", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    }
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz = {0};
    if (!GetFileSizeEx(f, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 8 * 1024 * 1024) {
        CloseHandle(f);
        return false;
    }
    size_t n = (size_t)sz.QuadPart;
    uint8_t *buf = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, n);
    if (!buf) { CloseHandle(f); return false; }
    DWORD rd = 0u;
    bool ok = ReadFile(f, buf, (DWORD)n, &rd, NULL) && rd == (DWORD)n;
    CloseHandle(f);
    if (!ok || !im_font_init(out_font, buf, n)) {
        HeapFree(GetProcessHeap(), 0, buf);
        return false;
    }
    *out_buf = buf;
    *out_len = n;
    return true;
}

static bool px_region_equal(const uint32_t *a, const uint32_t *b, int stride, int x0, int y0, int x1, int y1) {
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            if (a[y * stride + x] != b[y * stride + x]) return false;
        }
    }
    return true;
}

static int px_region_changed(const uint32_t *a, uint32_t bg, int stride, int x0, int y0, int x1, int y1) {
    int c = 0;
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            if (a[y * stride + x] != bg) c++;
        }
    }
    return c;
}

/* ---------- 1. Storage validation and NULL/invalid boundary checks ---------- */
static void test_storage_and_null_guards(void) {
    check(im_engine_state_validate(IM_ENGINE_STATE_BYTES, IM_ENGINE_STATE_ALIGN), "valid state storage passes");
    check(!im_engine_state_validate(16u, IM_ENGINE_STATE_ALIGN), "undersized storage refused");
    check(!im_engine_state_validate(IM_ENGINE_STATE_BYTES, 0u), "zero align refused");
    check(!im_engine_state_validate(IM_ENGINE_STATE_BYTES, 3u), "non-power-of-two align refused");
    check(!im_engine_state_validate(IM_ENGINE_STATE_BYTES, 1u), "misaligned (1) storage refused");

    /* Optional NULL arguments and required-pointer refusal paths must not crash. */
    im_engine_node_configure_focusable(NULL, true, true);
    im_engine_node_set_enabled(NULL, false);
    check(!im_engine_node_is_effectively_enabled(NULL), "NULL node is not effectively enabled");
    check(!im_engine_node_shows_focus_visual(NULL), "NULL node shows no focus visual");
    check(!im_engine_node_is_rtl(NULL), "NULL node is not RTL");
    check(!im_engine_focus_set(NULL, NULL, IM_FOCUS_KEYBOARD), "NULL focus manager refused");
    check(!im_engine_input_draw_focus_visual(NULL, NULL), "NULL focus visual refused");
    check(!im_engine_input_draw_focus_visual_rect(NULL, NULL, (im_rect){0, 0, FX(10), FX(10)}), "NULL rect focus visual refused");
    im_engine_states_init(NULL, IM_ENGINE_TEMPLATE_BUTTON, NULL);
    check(!im_engine_states_go_to(NULL, "Normal", 0u), "NULL sm go_to refused");
    check(!im_engine_states_is_animating(NULL, 0u), "NULL sm not animating");
    im_palette out_pal = {0};
    check(!im_engine_states_palette(NULL, &out_pal), "NULL sm palette refused");
    check(!im_engine_states_palette(NULL, NULL), "NULL sm + out_pal refused");
    check(im_engine_host_clipboard_get_utf8(NULL, NULL, 0u, NULL) == IM_HOST_INVALID, "NULL host clip get invalid");
    check(im_engine_host_clipboard_set_utf8(NULL, "a", 1u) == IM_HOST_INVALID, "NULL host clip set invalid");
    uint32_t ms = 0u;
    check(im_engine_host_caret_blink_ms(NULL, &ms) == IM_HOST_INVALID, "NULL host blink invalid");
}

/* ---------- 2. Button: press, cancel, keyboard, repeat, disabled, focus visual, theme/subtree, teardown ---------- */
typedef struct btn_cb_ctx {
    int clicks;
    bool destroy_on_click;
} btn_cb_ctx;

static void on_btn_click(im_button *b, IM_CONTEXT void *vctx) {
    btn_cb_ctx *c = (btn_cb_ctx *)vctx;
    c->clicks++;
    if (c->destroy_on_click) {
        im_button_destroy(b);
    }
}

static void test_button_on_engine(im_eng_test_ctx *ectx, im_allocator alloc, const im_palette *dark, const im_palette *light) {
    im_rect b = { FX(10), FX(10), FX(110), FX(42) };
    im_node *parent = im_eng_test_create_node(ectx, NULL, (im_rect){0, 0, FX(140), FX(80)});
    im_node *node = im_eng_test_create_node(ectx, parent, b);
    im_focus_manager *fm = im_eng_test_focus(ectx);

    im_button btn;
    im_button_init(&btn, IM_BUTTON_ACCENT, dark);
    im_button_attach_node(&btn, node, dark);
    btn_cb_ctx c = { 0, false };
    btn.on_click = on_btn_click;
    btn.on_click_ctx = &c;

    /* Press + release inside -> click + focus acquired. */
    bool rep = false;
    im_input_event e = ev_ptr(IM_INPUT_POINTER_DOWN, 50, 25, 10u);
    check(im_button_handle_event(&btn, &e, b, IM_ONE, fm, 10u, &rep), "btn press consumed");
    check(im_eng_test_focused_node(ectx) == node, "btn press focuses node");
    check(im_button_visual_state(&btn) == IM_PRESSED, "btn visual state Pressed");
    e = ev_ptr(IM_INPUT_POINTER_UP, 50, 25, 20u);
    check(im_button_handle_event(&btn, &e, b, IM_ONE, fm, 20u, &rep), "btn release consumed");
    check(c.clicks == 1, "btn click fired on release");

    /* Press + move outside + release -> cancelled (no click). */
    e = ev_ptr(IM_INPUT_POINTER_DOWN, 50, 25, 30u);
    im_button_handle_event(&btn, &e, b, IM_ONE, fm, 30u, &rep);
    e = ev_ptr(IM_INPUT_POINTER_MOVE, 200, 200, 35u);
    im_button_handle_event(&btn, &e, b, IM_ONE, fm, 35u, &rep);
    e = ev_ptr(IM_INPUT_POINTER_UP, 200, 200, 40u);
    im_button_handle_event(&btn, &e, b, IM_ONE, fm, 40u, &rep);
    check(c.clicks == 1, "btn drag-out cancels click");

    /* Keyboard Space activation. */
    check(im_engine_focus_set(fm, node, IM_FOCUS_KEYBOARD), "focus btn via keyboard");
    e = ev_key(IM_INPUT_KEY_DOWN, IM_VK_SPACE, 0u, 50u);
    check(im_button_handle_event(&btn, &e, b, IM_ONE, fm, 50u, &rep), "btn Space down");
    e = ev_key(IM_INPUT_KEY_UP, IM_VK_SPACE, 0u, 60u);
    check(im_button_handle_event(&btn, &e, b, IM_ONE, fm, 60u, &rep), "btn Space up");
    check(c.clicks == 2, "btn Space fires click");

    /* Focus visual rendering: keyboard-focused draw differs from unfocused draw. */
    uint32_t px_foc[140 * 64], px_unfoc[140 * 64];
    fill_px(px_foc, 140 * 64, 0x00181818u);
    fill_px(px_unfoc, 140 * 64, 0x00181818u);
    im_surface sf = { px_foc, 140, 64, 140, *dark, IM_ONE, NULL, NULL, NULL, false };
    im_surface su = { px_unfoc, 140, 64, 140, *dark, IM_ONE, NULL, NULL, NULL, false };
    im_button_draw(&btn, &sf, b, alloc, 60u);
    check(im_engine_focus_set(fm, NULL, IM_FOCUS_UNFOCUSED), "clear focus");
    im_button_draw(&btn, &su, b, alloc, 60u);
    check(px_changed(px_unfoc, 0x00181818u, 140 * 64) > 200, "btn draws visible pixels");
    check(!px_equal(px_foc, px_unfoc, 140 * 64), "btn keyboard focus visual visibly paints ring");

    /* Theme refresh + subtree override visibly change rendered pixels. */
    uint32_t px_light[140 * 64];
    fill_px(px_light, 140 * 64, 0x00181818u);
    im_button btn_std;
    im_button_init(&btn_std, IM_BUTTON, dark);
    im_button_attach_node(&btn_std, node, dark);
    fill_px(px_unfoc, 140 * 64, 0x00181818u);
    im_button_draw(&btn_std, &su, b, alloc, 60u);
    check(im_button_refresh_theme(&btn_std, light, 65u), "btn refresh theme Dark->Light");
    im_surface sl = { px_light, 140, 64, 140, *light, IM_ONE, NULL, NULL, NULL, false };
    im_button_draw(&btn_std, &sl, b, alloc, 65u);
    check(!px_equal(px_unfoc, px_light, 140 * 64), "btn Dark vs Light theme differs visually");
    im_button_destroy(&btn_std);

    /* RepeatButton firing. */
    im_button_set_repeat(&btn, true, 100u, 50u);
    e = ev_ptr(IM_INPUT_POINTER_DOWN, 50, 25, 100u);
    im_button_handle_event(&btn, &e, b, IM_ONE, fm, 100u, &rep);
    check(c.clicks == 3, "repeat btn fires immediate click on press");
    check(im_button_step_repeat(&btn, 200u, &rep), "repeat btn fires after delay");
    check(c.clicks == 4, "repeat btn incremented click count");
    e = ev_ptr(IM_INPUT_POINTER_UP, 50, 25, 210u);
    im_button_handle_event(&btn, &e, b, IM_ONE, fm, 210u, &rep);

    /* Inherited disabled parent blocks clicks. */
    im_button_set_repeat(&btn, false, 0u, 0u);
    im_engine_node_set_enabled(parent, false);
    check(im_button_visual_state(&btn) == IM_DISABLED, "btn disabled when parent disabled");
    e = ev_ptr(IM_INPUT_POINTER_DOWN, 50, 25, 220u);
    check(!im_button_handle_event(&btn, &e, b, IM_ONE, fm, 220u, &rep), "disabled btn ignores press");
    im_engine_node_set_enabled(parent, true);

    /* Callback self-teardown safety. */
    c.destroy_on_click = true;
    e = ev_ptr(IM_INPUT_POINTER_DOWN, 50, 25, 230u);
    im_button_handle_event(&btn, &e, b, IM_ONE, fm, 230u, &rep);
    e = ev_ptr(IM_INPUT_POINTER_UP, 50, 25, 240u);
    im_button_handle_event(&btn, &e, b, IM_ONE, fm, 240u, &rep);
    check(c.clicks == 5, "btn self-teardown inside on_click safe");
}

/* ---------- 3. ToggleSwitch: drag, RTL, cancel, animation, reduced motion ---------- */
static void on_toggle_cb(im_toggle *t, bool is_on, IM_CONTEXT void *vctx) {
    (void)t;
    int *p = (int *)vctx;
    *p = is_on ? (*p + 1) : (*p - 1);
}

static void test_toggle_on_engine(im_eng_test_ctx *ectx, im_allocator alloc, const im_palette *dark, const im_font *font) {
    im_rect b = { FX(10), FX(10), FX(120), FX(42) };
    im_node *rtl_parent = im_eng_test_create_node(ectx, NULL, (im_rect){0, 0, FX(140), FX(64)});
    im_node *node = im_eng_test_create_node(ectx, rtl_parent, b);
    im_focus_manager *fm = im_eng_test_focus(ectx);

    im_toggle tg;
    im_toggle_init(&tg, dark);
    im_toggle_attach_node(&tg, node, dark);
    im_toggle_set_labels(&tg, font, NULL, 0u, "On", 2u, "Off", 3u);
    int toggled_score = 0;
    tg.on_toggled = on_toggle_cb;
    tg.on_toggled_ctx = &toggled_score;

    /* Verify OnContent / OffContent state transitions on the engine state machine. */
    check(im_engine_states_go_to(&tg.sm, "OnContent", 50u), "tg engine transitions to OnContent");
    check(im_engine_states_go_to(&tg.sm, "OffContent", 60u), "tg engine transitions back to OffContent");

    /* LTR drag right past midpoint turns toggle On and triggers animation. */
    bool rep = false;
    im_input_event e = ev_ptr(IM_INPUT_POINTER_DOWN, 18, 22, 100u);
    check(im_toggle_handle_event(&tg, &e, b, IM_ONE, fm, 100u, &rep), "tg drag down");
    e = ev_ptr(IM_INPUT_POINTER_MOVE, 36, 22, 110u);
    im_toggle_handle_event(&tg, &e, b, IM_ONE, fm, 110u, &rep);
    e = ev_ptr(IM_INPUT_POINTER_UP, 36, 22, 120u);
    im_toggle_handle_event(&tg, &e, b, IM_ONE, fm, 120u, &rep);
    check(tg.is_on && toggled_score == 1, "tg drag past midpoint toggles On");
    check(im_engine_states_is_animating(&tg.sm, 130u), "tg animates after toggle");
    check(!im_engine_states_is_animating(&tg.sm, 1000u), "tg animation completes");

    /* Reduced motion suppresses animation. */
    im_engine_states_set_reduced_motion(&tg.sm, true, 1000u);
    e = ev_key(IM_INPUT_KEY_DOWN, IM_VK_SPACE, 0u, 1010u);
    im_toggle_handle_event(&tg, &e, b, IM_ONE, fm, 1010u, &rep);
    e = ev_key(IM_INPUT_KEY_UP, IM_VK_SPACE, 0u, 1020u);
    im_toggle_handle_event(&tg, &e, b, IM_ONE, fm, 1020u, &rep);
    check(!tg.is_on, "tg Space toggles Off");
    check(!im_engine_states_is_animating(&tg.sm, 1025u), "tg reduced motion snaps without animating");

    /* Inherited RTL reverses drag direction: dragging LEFT turns On. */
    im_eng_test_node_set_rtl(ectx, rtl_parent, true);
    e = ev_ptr(IM_INPUT_POINTER_DOWN, 40, 22, 1100u);
    im_toggle_handle_event(&tg, &e, b, IM_ONE, fm, 1100u, &rep);
    e = ev_ptr(IM_INPUT_POINTER_MOVE, 18, 22, 1110u);
    im_toggle_handle_event(&tg, &e, b, IM_ONE, fm, 1110u, &rep);
    e = ev_ptr(IM_INPUT_POINTER_UP, 18, 22, 1120u);
    im_toggle_handle_event(&tg, &e, b, IM_ONE, fm, 1120u, &rep);
    check(tg.is_on, "tg inherited RTL drag left toggles On");

    /* Pointer cancel aborts drag without changing state. */
    e = ev_ptr(IM_INPUT_POINTER_DOWN, 20, 22, 1200u);
    im_toggle_handle_event(&tg, &e, b, IM_ONE, fm, 1200u, &rep);
    e = ev_ptr(IM_INPUT_POINTER_MOVE, 42, 22, 1210u);
    im_toggle_handle_event(&tg, &e, b, IM_ONE, fm, 1210u, &rep);
    e = ev_ptr(IM_INPUT_POINTER_CANCEL, 42, 22, 1220u);
    im_toggle_handle_event(&tg, &e, b, IM_ONE, fm, 1220u, &rep);
    check(tg.is_on, "tg pointer cancel preserves state");

    /* Render On vs Off in LTR and verify the content-label region (x=54..130) differs visually. */
    im_eng_test_node_set_rtl(ectx, rtl_parent, false);
    uint32_t px_on[140 * 64], px_off[140 * 64];
    fill_px(px_on, 140 * 64, 0x00181818u);
    fill_px(px_off, 140 * 64, 0x00181818u);
    im_surface s_on = { px_on, 140, 64, 140, *dark, IM_ONE, NULL, NULL, NULL, false };
    im_surface s_off = { px_off, 140, 64, 140, *dark, IM_ONE, NULL, NULL, NULL, false };
    im_toggle_set_on(&tg, true, 1250u);
    im_toggle_draw(&tg, &s_on, b, alloc, 1250u);
    im_toggle_set_on(&tg, false, 1260u);
    im_toggle_draw(&tg, &s_off, b, alloc, 1260u);
    check(px_changed(px_on, 0x00181818u, 140 * 64) > 200, "tg draws visible pixels");
    check(px_region_changed(px_on, 0x00181818u, 140, 54, 10, 130, 44) > 20, "tg On content label paints visible pixels");
    check(px_region_changed(px_off, 0x00181818u, 140, 54, 10, 130, 44) > 20, "tg Off content label paints visible pixels");
    check(!px_region_equal(px_on, px_off, 140, 54, 10, 130, 44), "tg On vs Off content label region differs visually");
    im_toggle_destroy(&tg);
}

/* ---------- 4. TextBox: edit, selection, clipboard faults + SIZE_MAX overflow, undo/redo, OOM, caret, DeleteButton ---------- */
static void test_textbox_on_engine(im_eng_test_ctx *ectx, test_heap *th, im_allocator alloc, const im_palette *dark) {
    im_rect b = { FX(10), FX(10), FX(210), FX(42) };
    im_node *node = im_eng_test_create_node(ectx, NULL, b);
    im_focus_manager *fm = im_eng_test_focus(ectx);
    im_host *host = im_eng_test_host(ectx);
    im_eng_test_set_caret_blink_ms(ectx, 420u);
    check(im_engine_host_caret_blink_ms(host, NULL) == IM_HOST_INVALID, "valid host + NULL out_ms refused");

    im_textbox tb;
    check(im_textbox_init(&tb, alloc, host, dark), "tb init");
    im_textbox_attach_node(&tb, node, dark);
    check(tb.has_delete_btn_template, "tb resolved nested DeleteButton template via engine");
    check(tb.blink.period_ms == 420u, "tb caret blink period read via engine host");

    bool rep = false;
    im_textbox_set_focus(&tb, true, 10u);
    im_input_event e = ev_text('H', 10u);
    im_textbox_handle_event(&tb, &e, b, IM_ONE, fm, 10u, &rep);
    e = ev_text('i', 20u);
    im_textbox_handle_event(&tb, &e, b, IM_ONE, fm, 20u, &rep);
    check(streq_n(tb.text, tb.text_len, "Hi"), "tb typed Hi");

    /* Select all + copy -> verify clipboard. */
    e = ev_key(IM_INPUT_KEY_DOWN, 'A', IM_INPUT_MOD_CTRL, 30u);
    im_textbox_handle_event(&tb, &e, b, IM_ONE, fm, 30u, &rep);
    e = ev_key(IM_INPUT_KEY_DOWN, 'C', IM_INPUT_MOD_CTRL, 40u);
    im_textbox_handle_event(&tb, &e, b, IM_ONE, fm, 40u, &rep);
    char clip[64];
    size_t clen = im_eng_test_clipboard_read(ectx, clip, sizeof(clip));
    check(streq_n(clip, clen, "Hi"), "tb Ctrl+C wrote Hi to engine clipboard");

    /* Clipboard fault injection: fail_get and bogus SIZE_MAX length must not crash or corrupt text! */
    im_eng_test_clipboard_fault(ectx, true, false, false);
    e = ev_key(IM_INPUT_KEY_DOWN, 'V', IM_INPUT_MOD_CTRL, 50u);
    im_textbox_handle_event(&tb, &e, b, IM_ONE, fm, 50u, &rep);
    check(streq_n(tb.text, tb.text_len, "Hi"), "tb failed paste preserves text");

    im_eng_test_clipboard_fault(ectx, false, false, true);
    e = ev_key(IM_INPUT_KEY_DOWN, 'V', IM_INPUT_MOD_CTRL, 60u);
    im_textbox_handle_event(&tb, &e, b, IM_ONE, fm, 60u, &rep);
    check(streq_n(tb.text, tb.text_len, "Hi"), "tb bogus SIZE_MAX clipboard length safely refused");

    /* Normal paste + undo + redo. */
    im_eng_test_clipboard_fault(ectx, false, false, false);
    im_eng_test_clipboard_seed(ectx, "World", 5u);
    e = ev_key(IM_INPUT_KEY_DOWN, 'V', IM_INPUT_MOD_CTRL, 70u);
    im_textbox_handle_event(&tb, &e, b, IM_ONE, fm, 70u, &rep);
    check(streq_n(tb.text, tb.text_len, "World"), "tb Ctrl+V pasted World");

    e = ev_key(IM_INPUT_KEY_DOWN, 'Z', IM_INPUT_MOD_CTRL, 80u);
    im_textbox_handle_event(&tb, &e, b, IM_ONE, fm, 80u, &rep);
    check(streq_n(tb.text, tb.text_len, "Hi"), "tb Ctrl+Z undid paste");

    e = ev_key(IM_INPUT_KEY_DOWN, 'Y', IM_INPUT_MOD_CTRL, 90u);
    im_textbox_handle_event(&tb, &e, b, IM_ONE, fm, 90u, &rep);
    check(streq_n(tb.text, tb.text_len, "World"), "tb Ctrl+Y redid paste");

    /* OOM during typing preserves exact existing text cleanly. */
    th->fail_after = th->alloc_calls;
    e = ev_text('!', 100u);
    im_textbox_handle_event(&tb, &e, b, IM_ONE, fm, 100u, &rep);
    th->fail_after = -1;
    check(streq_n(tb.text, tb.text_len, "World"), "tb OOM preserves exact text without corruption");

    /* DeleteButton click clears text cleanly. */
    e = ev_ptr(IM_INPUT_POINTER_DOWN, 198, 25, 105u);
    im_textbox_handle_event(&tb, &e, b, IM_ONE, fm, 105u, &rep);
    e = ev_ptr(IM_INPUT_POINTER_UP, 198, 25, 108u);
    im_textbox_handle_event(&tb, &e, b, IM_ONE, fm, 108u, &rep);
    check(tb.text_len == 0u, "tb DeleteButton click clears text");

    /* Oversized Cut (> 4096 bytes) fails atomically: preserves exact bytes, selection bounds, and existing clipboard. */
    static char big_text[4200];
    for (int i = 0; i < 4200; i++) big_text[i] = (char)('a' + (i % 26));
    check(im_textbox_set_text(&tb, big_text, 4200u, 109u), "tb set 4200-byte text");
    im_eng_test_clipboard_seed(ectx, "KEEP", 4u);
    e = ev_key(IM_INPUT_KEY_DOWN, 'A', IM_INPUT_MOD_CTRL, 109u);
    im_textbox_handle_event(&tb, &e, b, IM_ONE, fm, 109u, &rep);
    e = ev_key(IM_INPUT_KEY_DOWN, 'X', IM_INPUT_MOD_CTRL, 109u);
    im_textbox_handle_event(&tb, &e, b, IM_ONE, fm, 109u, &rep);
    check(tb.text_len == 4200u, "tb oversized Ctrl+X preserves full 4200-byte length");
    bool big_exact = (tb.text != NULL && tb.text_len == 4200u);
    for (int i = 0; big_exact && i < 4200; i++) {
        if (tb.text[i] != big_text[i]) big_exact = false;
    }
    check(big_exact, "tb oversized Ctrl+X preserves every byte of text");
    uint32_t sel_start = 999u, sel_len = 0u;
    im_textbox_selection_utf16(&tb, &sel_start, &sel_len);
    check(sel_start == 0u && sel_len == 4200u, "tb oversized Ctrl+X preserves full selection");
    clen = im_eng_test_clipboard_read(ectx, clip, sizeof(clip));
    check(streq_n(clip, clen, "KEEP"), "tb oversized Ctrl+X preserves prior clipboard");

    /* Uninitialized / NULL-palette state machine must not crash on click or arrow navigation. */
    im_textbox bad_tb;
    check(im_textbox_init(&bad_tb, alloc, host, dark), "bad_tb init");
    check(im_textbox_set_text(&bad_tb, "abc", 3u, 110u), "bad_tb set text");
    for (size_t i = 0u; i < sizeof(bad_tb.sm.opaque); i++) bad_tb.sm.opaque[i] = 0u;
    im_palette chk_pal = {0};
    check(!im_engine_states_palette(&bad_tb.sm, &chk_pal), "zeroed sm returns false palette");
    im_textbox_set_focus(&bad_tb, true, 110u);
    e = ev_ptr(IM_INPUT_POINTER_DOWN, 20, 25, 110u);
    im_textbox_handle_event(&bad_tb, &e, b, IM_ONE, fm, 110u, &rep);
    e = ev_key(IM_INPUT_KEY_DOWN, IM_VK_LEFT, 0u, 111u);
    im_textbox_handle_event(&bad_tb, &e, b, IM_ONE, fm, 111u, &rep);
    im_textbox_destroy(&bad_tb);

    /* Draw textbox with keyboard focus visual. */
    check(im_engine_focus_set(fm, node, IM_FOCUS_KEYBOARD), "focus tb via keyboard");
    uint32_t px[240 * 64];
    fill_px(px, 240 * 64, 0x00181818u);
    im_surface surf = { px, 240, 64, 240, *dark, IM_ONE, NULL, NULL, NULL, false };
    im_textbox_draw(&tb, &surf, b, 110u);
    check(px_changed(px, 0x00181818u, 240 * 64) > 200, "tb draws visible pixels");
    im_textbox_destroy(&tb);
}

/* ---------- 5. ListView: virtualization (100k rows), selection modes, disabled/placeholder, scroll, focus ---------- */
static bool lv_provider(IM_CONTEXT void *ctx, uint32_t idx, im_list_item *out) {
    const bool *row3_placeholder = (const bool *)ctx;
    if (idx == 2u) {
        out->text = "Disabled";
        out->text_len = 8u;
        out->disabled = true;
        out->is_placeholder = false;
        return true;
    }
    if (idx == 3u) {
        out->text = NULL;
        out->text_len = 0u;
        out->disabled = false;
        out->is_placeholder = (row3_placeholder && *row3_placeholder);
        return true;
    }
    out->text = "Row";
    out->text_len = 3u;
    out->disabled = false;
    out->is_placeholder = false;
    return true;
}

static void test_listview_on_engine(im_eng_test_ctx *ectx, im_allocator alloc, const im_palette *dark, const im_font *font) {
    im_rect b = { FX(0), FX(0), FX(200), FX(160) };
    im_node *node = im_eng_test_create_node(ectx, NULL, b);
    im_focus_manager *fm = im_eng_test_focus(ectx);

    bool row3_is_placeholder = true;
    im_listview lv;
    check(im_listview_init(&lv, alloc, dark), "lv init");
    im_listview_attach_node(&lv, node, dark);
    im_listview_set_font(&lv, font);
    im_listview_set_items(&lv, 100000u, lv_provider, &row3_is_placeholder);

    /* Verify MultiSelectEnabled / DataPlaceholder engine state transitions directly. */
    im_engine_state probe_sm;
    im_engine_states_init(&probe_sm, IM_ENGINE_TEMPLATE_LIST_VIEW_ITEM_EXPANDED, dark);
    check(im_engine_states_go_to(&probe_sm, "MultiSelectEnabled", 0u), "lv engine transitions to MultiSelectEnabled");
    check(im_engine_states_go_to(&probe_sm, "MultiSelectDisabled", 0u), "lv engine transitions to MultiSelectDisabled");
    check(im_engine_states_go_to(&probe_sm, "DataPlaceholder", 0u), "lv engine transitions to DataPlaceholder");
    check(im_engine_states_go_to(&probe_sm, "DataAvailable", 0u), "lv engine transitions to DataAvailable");
    /* Test all 4 selection modes: NONE, SINGLE, MULTIPLE, EXTENDED. */
    im_listview_set_selection_mode(&lv, IM_LIST_SELECT_NONE);
    bool rep = false;
    im_input_event e = ev_ptr(IM_INPUT_POINTER_DOWN, 40, 20, 5u);
    im_listview_handle_event(&lv, &e, b, IM_ONE, fm, 5u, &rep);
    e = ev_ptr(IM_INPUT_POINTER_UP, 40, 20, 6u);
    im_listview_handle_event(&lv, &e, b, IM_ONE, fm, 6u, &rep);
    check(!im_listview_is_selected(&lv, 0u), "lv NONE mode selects nothing");

    im_listview_set_selection_mode(&lv, IM_LIST_SELECT_SINGLE);
    e = ev_ptr(IM_INPUT_POINTER_DOWN, 40, 20, 7u);
    im_listview_handle_event(&lv, &e, b, IM_ONE, fm, 7u, &rep);
    e = ev_ptr(IM_INPUT_POINTER_UP, 40, 20, 8u);
    im_listview_handle_event(&lv, &e, b, IM_ONE, fm, 8u, &rep);
    check(im_listview_is_selected(&lv, 0u), "lv SINGLE mode selects row 0");
    e = ev_ptr(IM_INPUT_POINTER_DOWN, 40, 60, 9u);
    im_listview_handle_event(&lv, &e, b, IM_ONE, fm, 9u, &rep);
    e = ev_ptr(IM_INPUT_POINTER_UP, 40, 60, 10u);
    im_listview_handle_event(&lv, &e, b, IM_ONE, fm, 10u, &rep);
    check(!im_listview_is_selected(&lv, 0u) && im_listview_is_selected(&lv, 1u), "lv SINGLE mode replaces row 0 with row 1");

    im_listview_set_selection_mode(&lv, IM_LIST_SELECT_EXTENDED);
    e = ev_ptr(IM_INPUT_POINTER_DOWN, 40, 20, 11u);
    im_listview_handle_event(&lv, &e, b, IM_ONE, fm, 11u, &rep);
    e = ev_ptr(IM_INPUT_POINTER_UP, 40, 20, 12u);
    im_listview_handle_event(&lv, &e, b, IM_ONE, fm, 12u, &rep);
    check(im_listview_is_selected(&lv, 0u) && !im_listview_is_selected(&lv, 1u), "lv EXTENDED plain click selects row 0");

    im_listview_set_selection_mode(&lv, IM_LIST_SELECT_MULTIPLE);
    /* Click row 1 (additive) and disabled row 2 (ignored). */
    e = ev_ptr(IM_INPUT_POINTER_DOWN, 40, 60, 15u);
    im_listview_handle_event(&lv, &e, b, IM_ONE, fm, 15u, &rep);
    e = ev_ptr(IM_INPUT_POINTER_UP, 40, 60, 20u);
    im_listview_handle_event(&lv, &e, b, IM_ONE, fm, 20u, &rep);
    check(im_listview_is_selected(&lv, 0u) && im_listview_is_selected(&lv, 1u), "lv MULTIPLE keeps row 0 and selects row 1");

    e = ev_ptr(IM_INPUT_POINTER_DOWN, 40, 100, 30u);
    im_listview_handle_event(&lv, &e, b, IM_ONE, fm, 30u, &rep);
    e = ev_ptr(IM_INPUT_POINTER_UP, 40, 100, 40u);
    im_listview_handle_event(&lv, &e, b, IM_ONE, fm, 40u, &rep);
    check(!im_listview_is_selected(&lv, 2u), "lv disabled row 2 not selected");

    /* Keyboard focus visual on focused row + virtualization bound. */
    check(im_engine_focus_set(fm, node, IM_FOCUS_KEYBOARD), "focus lv via keyboard");
    im_listview_set_focus(&lv, true);
    uint32_t px_foc[200 * 160], px_unfoc[200 * 160];
    fill_px(px_foc, 200 * 160, 0x00181818u);
    fill_px(px_unfoc, 200 * 160, 0x00181818u);
    im_surface sf = { px_foc, 200, 160, 200, *dark, IM_ONE, NULL, NULL, NULL, false };
    im_surface su = { px_unfoc, 200, 160, 200, *dark, IM_ONE, NULL, NULL, NULL, false };
    im_listview_draw(&lv, &sf, b, 50u);
    check(lv.last_drawn_rows > 0u && lv.last_drawn_rows <= 6u, "lv virtualizes 100k rows to viewport");
    check(im_engine_focus_set(fm, NULL, IM_FOCUS_UNFOCUSED), "clear lv focus");
    im_listview_draw(&lv, &su, b, 50u);
    check(!px_equal(px_foc, px_unfoc, 200 * 160), "lv row focus visual visibly paints ring");

    /* Multi-select visuals differ from single-select visuals; compare the SAME empty row 3
       with is_placeholder=true vs is_placeholder=false to prove placeholder painting directly. */
    uint32_t px_single_ph[200 * 160], px_single_empty[200 * 160];
    fill_px(px_single_ph, 200 * 160, 0x00181818u);
    fill_px(px_single_empty, 200 * 160, 0x00181818u);
    im_surface ss_ph = { px_single_ph, 200, 160, 200, *dark, IM_ONE, NULL, NULL, NULL, false };
    im_surface ss_empty = { px_single_empty, 200, 160, 200, *dark, IM_ONE, NULL, NULL, NULL, false };
    im_listview_set_selection_mode(&lv, IM_LIST_SELECT_SINGLE);
    row3_is_placeholder = true;
    im_listview_draw(&lv, &ss_ph, b, 55u);
    row3_is_placeholder = false;
    im_listview_draw(&lv, &ss_empty, b, 55u);
    check(!px_equal(px_unfoc, px_single_ph, 200 * 160), "lv MULTIPLE vs SINGLE renders distinct multi-select visuals");
    int ph_px = px_region_changed(px_single_ph, 0x00181818u, 200, 0, 120, 200, 160);
    int empty_px = px_region_changed(px_single_empty, 0x00181818u, 200, 0, 120, 200, 160);
    check(empty_px == 0, "lv non-placeholder empty row 3 paints 0 pixels");
    check(ph_px > 200, "lv placeholder row 3 paints visible placeholder bar (>200 pixels)");
    check(!px_region_equal(px_single_ph, px_single_empty, 200, 0, 120, 200, 160),
          "lv same empty row 3 differs visually with vs without is_placeholder");

    /* Wheel scroll down advances scroll_y. */
    e = ev_wheel(40, 40, -120, 60u);
    im_listview_handle_event(&lv, &e, b, IM_ONE, fm, 60u, &rep);
    check(lv.scroll_y > 0, "lv wheel scrolls down");

    im_listview_destroy(&lv);
}

int main(void) {
    test_heap th = { GetProcessHeap(), -1, 0 };
    im_allocator alloc = { th_alloc, th_realloc, th_free, &th };
    im_palette dark = { .theme = IM_DARK };
    im_palette light = { .theme = IM_LIGHT };
    im_accent_fill_palette(&dark, 0xFF0078D4u);
    im_accent_fill_palette(&light, 0xFF0078D4u);

    im_font font = {0};
    uint8_t *font_buf = NULL;
    size_t font_len = 0u;
    check(load_bundled_font(&font, &font_buf, &font_len), "load bundled fonts/selawk.ttf");

    test_storage_and_null_guards();

    im_eng_test_ctx *ectx = NULL;
    check(im_eng_test_init(&ectx, alloc, &dark), "engine test ctx init");
    if (ectx) {
        test_button_on_engine(ectx, alloc, &dark, &light);
        test_toggle_on_engine(ectx, alloc, &dark, font_buf ? &font : NULL);
        test_textbox_on_engine(ectx, &th, alloc, &dark);
        test_listview_on_engine(ectx, alloc, &dark, font_buf ? &font : NULL);
        im_eng_test_destroy(ectx);
    }
    if (font_buf) HeapFree(GetProcessHeap(), 0, font_buf);

    if (g_fail > 0) {
        out_str(STD_ERROR_HANDLE, "test-engine-controls FAILED\n");
        return 1;
    }
    out_str(STD_OUTPUT_HANDLE, "test-engine-controls: ok\n");
    return 0;
}
