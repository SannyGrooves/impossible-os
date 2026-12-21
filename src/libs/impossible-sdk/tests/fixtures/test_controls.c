/* Tier 0 comprehensive test suite and visual case renderer for the first four controls (D01 T01 §7). */
#include <impossible/base.h>
#include "button.h"
#include "controls/button.h"
#include "controls/listview.h"
#include "controls/textbox.h"
#include "controls/toggle.h"
#include "draw.h"
#include "focus.h"
#include "frame.h"
#include "host.h"
#include "input.h"
#include "theme.h"
#include "tree.h"

#define FX(n) ((im_fixed)((n) * IM_ONE))

static int g_failures = 0;

static void check(bool cond, const char *msg) {
    if (!cond) {
        (void)im_print("FAIL: ");
        (void)im_print(msg);
        (void)im_print("\n");
        g_failures++;
    }
}

static bool streq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (*a != *b) return false;
        a++;
        b++;
    }
    return *a == *b;
}

/* Simple counting + OOM-injecting allocator backed by a static arena pool (freestanding Tier 0). */
#define POOL_SLOTS 256
#define POOL_SLOT_SIZE 4096

typedef struct test_alloc_state {
    uint8_t mem[POOL_SLOTS][POOL_SLOT_SIZE];
    bool used[POOL_SLOTS];
    size_t sizes[POOL_SLOTS];
    int live_allocs;
    int total_allocs;
    int fail_after; /* < 0: never fail; 0: fail next alloc; > 0: decrement */
} test_alloc_state;

static test_alloc_state g_pool;

static void pool_reset(int fail_after) {
    for (int i = 0; i < POOL_SLOTS; i++) {
        g_pool.used[i] = false;
        g_pool.sizes[i] = 0u;
    }
    g_pool.live_allocs = 0;
    g_pool.total_allocs = 0;
    g_pool.fail_after = fail_after;
}

static IM_MEMORY void *pool_alloc(IM_CONTEXT void *ctx, size_t size) {
    test_alloc_state *st = (test_alloc_state *)ctx;
    if (size == 0u || size > POOL_SLOT_SIZE) return NULL;
    if (st->fail_after == 0) return NULL;
    if (st->fail_after > 0) st->fail_after--;
    for (int i = 0; i < POOL_SLOTS; i++) {
        if (!st->used[i]) {
            st->used[i] = true;
            st->sizes[i] = size;
            st->live_allocs++;
            st->total_allocs++;
            return st->mem[i];
        }
    }
    return NULL;
}

static IM_MEMORY void *pool_realloc(IM_CONTEXT void *ctx, IM_MEMORY void *ptr, size_t old_size, size_t new_size) {
    void *np = pool_alloc(ctx, new_size);
    if (!np) return NULL;
    if (ptr) {
        size_t cp = old_size < new_size ? old_size : new_size;
        uint8_t *d = (uint8_t *)np;
        const uint8_t *s = (const uint8_t *)ptr;
        for (size_t i = 0; i < cp; i++) d[i] = s[i];
        test_alloc_state *st = (test_alloc_state *)ctx;
        for (int i = 0; i < POOL_SLOTS; i++) {
            if (st->used[i] && st->mem[i] == ptr) {
                st->used[i] = false;
                st->live_allocs--;
                break;
            }
        }
    }
    return np;
}

static void pool_free(IM_CONTEXT void *ctx, IM_MEMORY void *ptr, size_t size) {
    (void)size;
    if (!ptr) return;
    test_alloc_state *st = (test_alloc_state *)ctx;
    for (int i = 0; i < POOL_SLOTS; i++) {
        if (st->used[i] && st->mem[i] == ptr) {
            st->used[i] = false;
            st->live_allocs--;
            return;
        }
    }
}

static im_allocator make_alloc(void) {
    return (im_allocator){ .alloc = pool_alloc, .realloc = pool_realloc, .free = pool_free, .ctx = &g_pool };
}

/* Mock host for clipboard contention, growth, empty, malformed, and unsupported testing. */
typedef struct mock_clip {
    char data[512];
    size_t len;
    im_host_result set_result;
    im_host_result get_result;
    int grow_reads_remaining;
    bool clear_on_second_read;
    int get_calls;
    int set_calls;
} mock_clip;

static im_host_result mock_clip_set(IM_CONTEXT void *ctx, const char *utf8, size_t len) {
    mock_clip *m = (mock_clip *)ctx;
    m->set_calls++;
    if (m->set_result != IM_HOST_OK) return m->set_result;
    if (len >= sizeof(m->data)) return IM_HOST_FAILED;
    for (size_t i = 0; i < len; i++) m->data[i] = utf8[i];
    m->data[len] = '\0';
    m->len = len;
    return IM_HOST_OK;
}

static im_host_result mock_clip_get(IM_CONTEXT void *ctx, char *buf, size_t cap, size_t *out_len) {
    mock_clip *m = (mock_clip *)ctx;
    m->get_calls++;
    if (m->get_result != IM_HOST_OK) return m->get_result;
    if (!buf || cap == 0u) {
        if (out_len) *out_len = m->len;
        return IM_HOST_OK;
    }
    if (m->clear_on_second_read) {
        m->clear_on_second_read = false;
        if (out_len) *out_len = 0u;
        return IM_HOST_OK;
    }
    if (m->grow_reads_remaining > 0) {
        m->grow_reads_remaining--;
        /* Simulate clipboard growing between size query and read. */
        if (out_len) *out_len = m->len + 10u;
        return IM_HOST_OK;
    }
    size_t cp = m->len < (cap - 1u) ? m->len : (cap - 1u);
    for (size_t i = 0; i < cp; i++) buf[i] = m->data[i];
    buf[cp] = '\0';
    if (out_len) *out_len = m->len;
    return IM_HOST_OK;
}

static im_host make_mock_host(mock_clip *mc) {
    im_host h;
    for (size_t i = 0; i < sizeof(h); i++) ((uint8_t *)&h)[i] = 0u;
    h.version = IM_HOST_VERSION;
    h.size = sizeof(h);
    h.ctx = mc;
    h.clipboard_get_utf8 = mock_clip_get;
    h.clipboard_set_utf8 = mock_clip_set;
    return h;
}

static im_palette make_dark_palette(void) {
    im_appearance app;
    im_appearance_defaults(&app);
    return app.palette;
}

/* ---- 1. Button & RepeatButton tests ---- */
typedef struct btn_cb_ctx {
    int clicks;
    bool destroy_on_click;
} btn_cb_ctx;

static void on_btn_click(im_button *b, IM_CONTEXT void *ctx) {
    btn_cb_ctx *c = (btn_cb_ctx *)ctx;
    c->clicks++;
    if (c->destroy_on_click) {
        im_button_destroy(b);
    }
}

static void test_button_behaviour_and_repeat(void) {
    im_palette pal = make_dark_palette();
    im_rect r = { FX(10), FX(10), FX(130), FX(42) };
    im_button b1, b2;
    btn_cb_ctx c1 = {0}, c2 = {0};
    im_button_init(&b1, IM_BUTTON, &pal);
    im_button_init(&b2, IM_BUTTON_SUBTLE, &pal);
    b1.on_click = on_btn_click; b1.on_click_ctx = &c1;
    b2.on_click = on_btn_click; b2.on_click_ctx = &c2;

    bool rep = false;
    /* Release mode: press inside -> leave -> release outside cancels click. */
    im_input_event ev = {0};
    ev.kind = IM_INPUT_POINTER_DOWN; ev.dev_x = FX(50); ev.dev_y = FX(20);
    check(im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 100u, &rep), "btn down consumed");
    check(im_button_visual_state(&b1) == IM_PRESSED, "btn pressed");
    ev.kind = IM_INPUT_POINTER_MOVE; ev.dev_x = FX(200); ev.dev_y = FX(20);
    (void)im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 110u, &rep);
    check(im_button_visual_state(&b1) == IM_REST, "btn leave returns Normal");
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 120u, &rep);
    check(c1.clicks == 0, "btn leave+release cancels click");

    /* Press inside -> leave -> re-enter -> release inside fires click once. */
    ev.kind = IM_INPUT_POINTER_DOWN; ev.dev_x = FX(50); ev.dev_y = FX(20);
    (void)im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 200u, &rep);
    ev.kind = IM_INPUT_POINTER_MOVE; ev.dev_x = FX(200); ev.dev_y = FX(20);
    (void)im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 210u, &rep);
    ev.dev_x = FX(50);
    (void)im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 220u, &rep);
    check(im_button_visual_state(&b1) == IM_PRESSED, "btn re-enter Pressed");
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 230u, &rep);
    check(c1.clicks == 1 && c2.clicks == 0, "btn re-enter click once; b2 isolated");

    /* Pointer cancel suppresses click. */
    ev.kind = IM_INPUT_POINTER_DOWN; ev.dev_x = FX(50); ev.dev_y = FX(20);
    (void)im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 300u, &rep);
    ev.kind = IM_INPUT_POINTER_CANCEL;
    (void)im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 310u, &rep);
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 320u, &rep);
    check(c1.clicks == 1, "btn cancel suppresses click");

    /* Space hold-release vs Escape cancel; Enter immediate on KeyDown. */
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_SPACE };
    (void)im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 400u, &rep);
    check(im_button_visual_state(&b1) == IM_PRESSED && c1.clicks == 1, "Space down holds Pressed");
    ev.kind = IM_INPUT_KEY_UP;
    (void)im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 410u, &rep);
    check(c1.clicks == 2, "Space up fires click");

    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_SPACE };
    (void)im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 420u, &rep);
    ev.key = IM_VK_ESCAPE;
    (void)im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 430u, &rep);
    ev = (im_input_event){ .kind = IM_INPUT_KEY_UP, .key = IM_VK_SPACE };
    (void)im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 440u, &rep);
    check(c1.clicks == 2, "Escape cancels Space click");

    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_RETURN };
    (void)im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 450u, &rep);
    check(c1.clicks == 3, "Enter fires immediately on KeyDown");

    /* Press and Hover click modes. */
    im_button_set_click_mode(&b2, IM_CLICK_PRESS);
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(50), .dev_y = FX(20) };
    (void)im_button_handle_event(&b2, &ev, r, IM_ONE, NULL, 500u, &rep);
    check(c2.clicks == 1, "ClickMode Press fires on down");
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_button_handle_event(&b2, &ev, r, IM_ONE, NULL, 510u, &rep);
    check(c2.clicks == 1, "ClickMode Press does not double fire on up");

    im_button_set_click_mode(&b2, IM_CLICK_HOVER);
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_MOVE, .dev_x = FX(200), .dev_y = FX(20) };
    (void)im_button_handle_event(&b2, &ev, r, IM_ONE, NULL, 520u, &rep);
    ev.dev_x = FX(50);
    (void)im_button_handle_event(&b2, &ev, r, IM_ONE, NULL, 530u, &rep);
    check(c2.clicks == 2, "ClickMode Hover fires on enter");

    /* RepeatButton: 250ms delay, 33ms interval, pause on leave, cancel on IM_INPUT_FOCUS_LOST. */
    im_button_set_click_mode(&b1, IM_CLICK_RELEASE);
    im_button_set_repeat(&b1, true, 0u, 0u);
    check(b1.repeat_delay_ms == 250u && b1.repeat_interval_ms == 33u, "Repeat defaults 250/33");
    c1.clicks = 0;
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_SPACE };
    (void)im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 1000u, &rep);
    check(c1.clicks == 1, "Repeat Space fires initial click");
    uint32_t delay = 0u;
    check(im_button_next_delay_ms(&b1, 1000u, &delay) && delay == 16u, "Repeat next_delay == 16ms during 83ms BrushTransition");
    check(im_button_next_delay_ms(&b1, 1100u, &delay) && delay == 150u, "Repeat next_delay == 150ms after transition settles");
    check(!im_button_step_repeat(&b1, 1249u, &rep) && c1.clicks == 1, "Repeat does not fire before 250ms");
    check(im_button_step_repeat(&b1, 1250u, &rep) && c1.clicks == 2, "Repeat fires at 250ms");
    check(im_button_step_repeat(&b1, 1283u, &rep) && c1.clicks == 3, "Repeat fires at +33ms");

    /* Window deactivation (IM_INPUT_FOCUS_LOST) cancels Space repeat without waiting for key-up! */
    ev = (im_input_event){ .kind = IM_INPUT_FOCUS_LOST };
    (void)im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 1290u, &rep);
    check(!im_button_step_repeat(&b1, 1400u, &rep) && c1.clicks == 3, "FOCUS_LOST stops repeat without key-up");
    check(!im_button_next_delay_ms(&b1, 1400u, &delay), "No repeat timer armed after FOCUS_LOST");

    /* Disabled suppression & teardown during callback. */
    im_button_set_enabled(&b1, false, 1500u);
    check(im_button_visual_state(&b1) == IM_DISABLED, "Disabled state");
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_RETURN };
    (void)im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 1510u, &rep);
    check(c1.clicks == 3, "Disabled ignores Enter");

    im_button_set_enabled(&b1, true, 1600u);
    im_button_set_repeat(&b1, false, 0u, 0u);
    c1.destroy_on_click = true;
    (void)im_button_handle_event(&b1, &ev, r, IM_ONE, NULL, 1610u, &rep);
    check(c1.clicks == 4 && b1.on_click == NULL, "Teardown inside on_click is safe");
    im_button_destroy(&b2);
}

/* ---- 2. ToggleSwitch tests ---- */
typedef struct tg_cb_ctx {
    int count;
    bool last_on;
    bool destroy_on_cb;
} tg_cb_ctx;

static void on_tg_toggled(im_toggle *t, bool is_on, IM_CONTEXT void *ctx) {
    tg_cb_ctx *c = (tg_cb_ctx *)ctx;
    c->count++;
    c->last_on = is_on;
    if (c->destroy_on_cb) im_toggle_destroy(t);
}

static void test_toggle_drag_and_boundaries(void) {
    im_palette pal = make_dark_palette();
    im_rect r = { FX(0), FX(0), FX(80), FX(28) };
    im_toggle t1, t2;
    tg_cb_ctx c1 = {0}, c2 = {0};
    im_toggle_init(&t1, &pal);
    im_toggle_init(&t2, &pal);
    t1.on_toggled = on_tg_toggled; t1.on_toggled_ctx = &c1;
    t2.on_toggled = on_tg_toggled; t2.on_toggled_ctx = &c2;
    bool rep = false;

    /* Click Off -> On -> Off. */
    im_input_event ev = { .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(10), .dev_y = FX(14) };
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 10u, &rep);
    ev.kind = IM_INPUT_POINTER_UP; ev.dev_x = FX(12); /* < 4 DIP threshold = click */
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 20u, &rep);
    check(t1.is_on && c1.count == 1 && !t2.is_on && c2.count == 0, "Toggle click Off->On once; t2 isolated");

    ev.kind = IM_INPUT_POINTER_DOWN; ev.dev_x = FX(30);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 30u, &rep);
    ev.kind = IM_INPUT_POINTER_UP; ev.dev_x = FX(30);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 40u, &rep);
    check(!t1.is_on && c1.count == 2, "Toggle click On->Off once");

    /* Exact 4-DIP drag threshold: 3 DIP stays a click (toggles), exact 4 DIP enters drag & <10 midpoint snaps back without toggling. */
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(10), .dev_y = FX(14) };
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 42u, &rep);
    ev.kind = IM_INPUT_POINTER_MOVE; ev.dev_x = FX(13); /* 3 DIP < 4 DIP threshold */
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 43u, &rep);
    check(!t1.dragging, "Toggle 3 DIP move does not enter drag");
    ev.kind = IM_INPUT_POINTER_UP; ev.dev_x = FX(13);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 44u, &rep);
    check(t1.is_on && c1.count == 3, "Toggle 3 DIP release acts as click");
    im_toggle_set_on(&t1, false, 45u);

    ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(10), .dev_y = FX(14) };
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 46u, &rep);
    ev.kind = IM_INPUT_POINTER_MOVE; ev.dev_x = FX(14); /* exact 4 DIP threshold */
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 47u, &rep);
    check(t1.dragging && t1.drag_offset == FX(4), "Toggle exact 4 DIP enters drag");
    ev.kind = IM_INPUT_POINTER_UP; ev.dev_x = FX(14);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 48u, &rep);
    check(!t1.is_on && !t1.dragging && c1.count == 3, "Toggle exact 4 DIP release (<10 midpoint) snaps back without toggling");

    /* Drag Off -> 9 DIP (< 10 midpoint) stays Off without firing callback. */
    ev.kind = IM_INPUT_POINTER_DOWN; ev.dev_x = FX(10);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 50u, &rep);
    ev.kind = IM_INPUT_POINTER_MOVE; ev.dev_x = FX(19);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 60u, &rep);
    check(t1.dragging && t1.drag_offset == FX(9), "Toggle dragging at 9 DIP");
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 70u, &rep);
    check(!t1.is_on && c1.count == 3, "Toggle release <10 DIP stays Off");

    /* Drag Off -> 15 DIP then reverse back to 6 DIP stays Off. */
    ev.kind = IM_INPUT_POINTER_DOWN; ev.dev_x = FX(10);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 80u, &rep);
    ev.kind = IM_INPUT_POINTER_MOVE; ev.dev_x = FX(25);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 90u, &rep);
    ev.dev_x = FX(16);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 100u, &rep);
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 110u, &rep);
    check(!t1.is_on && c1.count == 3, "Toggle drag reversal stays Off");

    /* Drag Off -> 10 DIP (midpoint) commits On once. */
    ev.kind = IM_INPUT_POINTER_DOWN; ev.dev_x = FX(10);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 120u, &rep);
    ev.kind = IM_INPUT_POINTER_MOVE; ev.dev_x = FX(20);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 130u, &rep);
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 140u, &rep);
    check(t1.is_on && c1.count == 4, "Toggle drag >=10 DIP commits On once");

    /* Drag On -> cancel mid-drag stays On. */
    ev.kind = IM_INPUT_POINTER_DOWN; ev.dev_x = FX(30);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 150u, &rep);
    ev.kind = IM_INPUT_POINTER_MOVE; ev.dev_x = FX(12);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 160u, &rep);
    ev.kind = IM_INPUT_POINTER_CANCEL;
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 170u, &rep);
    check(t1.is_on && !t1.dragging && c1.count == 4, "Toggle cancel preserves state");

    /* On -> Off drag boundaries: 10 DIP stays On (0 cb), 9 DIP commits Off (1 cb), reversal stays On. */
    ev.kind = IM_INPUT_POINTER_DOWN; ev.dev_x = FX(30);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 172u, &rep);
    ev.kind = IM_INPUT_POINTER_MOVE; ev.dev_x = FX(20); /* 20 - 10 = 10 DIP >= midpoint -> stays On */
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 174u, &rep);
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 175u, &rep);
    check(t1.is_on && c1.count == 4, "Toggle On->Off drag to 10 DIP stays On");

    ev.kind = IM_INPUT_POINTER_DOWN; ev.dev_x = FX(30);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 176u, &rep);
    ev.kind = IM_INPUT_POINTER_MOVE; ev.dev_x = FX(15); /* 5 DIP, then reverse to 14 DIP */
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 177u, &rep);
    ev.dev_x = FX(24);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 178u, &rep);
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 179u, &rep);
    check(t1.is_on && c1.count == 4, "Toggle On->Off drag reversal stays On");

    /* Disabled mid-drag cancels without toggling; fresh disabled pointer gesture & Space are suppressed. */
    ev.kind = IM_INPUT_POINTER_DOWN; ev.dev_x = FX(30);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 179u, &rep);
    ev.kind = IM_INPUT_POINTER_MOVE; ev.dev_x = FX(12);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 179u, &rep);
    im_toggle_set_enabled(&t1, false, 179u);
    check(t1.is_on && !t1.dragging && c1.count == 4, "Toggle disabled mid-drag cancels");
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(30), .dev_y = FX(14) };
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 179u, &rep);
    ev.kind = IM_INPUT_POINTER_MOVE; ev.dev_x = FX(10);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 179u, &rep);
    ev.kind = IM_INPUT_POINTER_UP; ev.dev_x = FX(10);
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 179u, &rep);
    check(t1.is_on && !t1.dragging && !t1.pointer_pressed && c1.count == 4, "Toggle fresh disabled pointer gesture suppressed");
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_SPACE };
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 179u, &rep);
    ev.kind = IM_INPUT_KEY_UP;
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 179u, &rep);
    check(t1.is_on && c1.count == 4, "Toggle disabled ignores Space");
    im_toggle_set_enabled(&t1, true, 179u);

    /* On -> Off drag to 9 DIP (< 10 midpoint) commits Off once, then turn back On for RTL/Space tests. */
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(30), .dev_y = FX(14) };
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 179u, &rep);
    ev.kind = IM_INPUT_POINTER_MOVE; ev.dev_x = FX(19); /* 20 - 11 = 9 DIP < 10 -> commits Off */
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 179u, &rep);
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 179u, &rep);
    check(!t1.is_on && c1.count == 5, "Toggle On->Off drag to 9 DIP commits Off once");
    im_toggle_set_on(&t1, true, 179u);

    /* RTL drag: moving LEFT (-12 DIP) turns Off -> On. */
    im_toggle_set_rtl(&t2, true);
    ev.kind = IM_INPUT_POINTER_DOWN; ev.dev_x = FX(60);
    (void)im_toggle_handle_event(&t2, &ev, r, IM_ONE, NULL, 180u, &rep);
    ev.kind = IM_INPUT_POINTER_MOVE; ev.dev_x = FX(48);
    (void)im_toggle_handle_event(&t2, &ev, r, IM_ONE, NULL, 190u, &rep);
    check(t2.dragging && t2.drag_offset == FX(12), "Toggle RTL drag left increases offset");
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_toggle_handle_event(&t2, &ev, r, IM_ONE, NULL, 200u, &rep);
    check(t2.is_on && c2.count == 1, "Toggle RTL commits On");

    /* Space key + Escape cancel + IM_INPUT_FOCUS_LOST cancel + teardown in callback. */
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_SPACE };
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 210u, &rep);
    ev.key = IM_VK_ESCAPE;
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 220u, &rep);
    ev = (im_input_event){ .kind = IM_INPUT_KEY_UP, .key = IM_VK_SPACE };
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 230u, &rep);
    check(t1.is_on && c1.count == 5, "Toggle Space+Escape cancels");

    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_SPACE };
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 232u, &rep);
    ev = (im_input_event){ .kind = IM_INPUT_FOCUS_LOST };
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 234u, &rep);
    ev = (im_input_event){ .kind = IM_INPUT_KEY_UP, .key = IM_VK_SPACE };
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 236u, &rep);
    check(t1.is_on && c1.count == 5, "Toggle Space+FOCUS_LOST cancels");

    c1.destroy_on_cb = true;
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_SPACE };
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 240u, &rep);
    ev.kind = IM_INPUT_KEY_UP;
    (void)im_toggle_handle_event(&t1, &ev, r, IM_ONE, NULL, 250u, &rep);
    check(c1.count == 6 && t1.on_toggled == NULL, "Toggle Space toggles and safe destroy in callback");
    im_toggle_destroy(&t2);
}

/* ---- 3. TextBox tests ---- */
static void test_textbox_editing_clipboard_undo_oom(void) {
    pool_reset(-1);
    im_allocator alloc = make_alloc();
    mock_clip mc = { .set_result = IM_HOST_OK, .get_result = IM_HOST_OK };
    im_host host = make_mock_host(&mc);
    im_palette pal = make_dark_palette();
    im_rect r = { FX(0), FX(0), FX(240), FX(32) };

    im_textbox tb;
    check(im_textbox_init(&tb, alloc, &host, &pal), "textbox init");
    check(tb.has_delete_btn_template && tb.delete_btn_template_idx == 5u, "DeleteButtonStyle resolved via Style prop (idx 5)");
    im_textbox_set_focus(&tb, true, 10u);
    check(!tb.delete_btn_visible, "Empty TextBox starts ButtonCollapsed");

    /* Type "Hi" + non-BMP emoji U+1F600 (4 UTF-8 bytes, 2 UTF-16 code units). */
    bool rep = false;
    uint32_t cps[] = { 'H', 'i', 0x1F600u };
    for (int i = 0; i < 3; i++) {
        im_input_event ev = { .kind = IM_INPUT_TEXT, .codepoint = cps[i] };
        (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 20u + (uint32_t)i, &rep);
    }
    size_t len = 0u;
    const char *txt = im_textbox_text(&tb, &len);
    check(len == 6u && tb.delete_btn_visible, "TextBox typed 6 UTF-8 bytes and shows DeleteButton");
    uint32_t u16_s = 0u, u16_l = 0u;
    im_textbox_selection_utf16(&tb, &u16_s, &u16_l);
    check(u16_s == 4u && u16_l == 0u, "UTF-16 caret == 4 (H=1, i=1, emoji=2)");
    /* Never split surrogate pair on UTF-16 -> UTF-8 conversion. */
    check(im_textbox_utf16_to_utf8(txt, len, 3u) == 2u, "utf16_to_utf8(3) snaps before surrogate pair");

    /* Shift+Left selects the emoji (2 UTF-16 units) as reversed selection, then Ctrl+C copies it. */
    im_input_event ev = { .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_LEFT, .mods = IM_INPUT_MOD_SHIFT };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 30u, &rep);
    im_textbox_selection_utf16(&tb, &u16_s, &u16_l);
    check(u16_s == 2u && u16_l == 2u, "Shift+Left selects non-BMP emoji (2 UTF-16 units)");

    /* Failed Cut (clipboard busy) MUST NOT lose selection or text! */
    mc.set_result = IM_HOST_FAILED;
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'X', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 40u, &rep);
    check(tb.text_len == 6u, "Failed cut preserves text");
    im_textbox_selection_utf16(&tb, &u16_s, &u16_l);
    check(u16_s == 2u && u16_l == 2u, "Failed cut preserves selection");

    /* Empty clipboard paste (IM_HOST_OK len=0) MUST NOT erase selection! */
    mc.set_result = IM_HOST_OK;
    mc.len = 0u; mc.data[0] = '\0';
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'V', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 50u, &rep);
    check(tb.text_len == 6u, "Empty paste preserves text and selection");

    /* Single-line paste starting with CRLF -> 0 chars -> atomic no-op preserving selection! */
    mc.data[0] = '\r'; mc.data[1] = '\n'; mc.data[2] = 'Z'; mc.data[3] = '\0'; mc.len = 3u;
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 55u, &rep);
    check(tb.text_len == 6u, "Single-line leading CRLF paste preserves selection");

    /* Malformed UTF-8 clipboard paste refused atomically. */
    mc.data[0] = (char)0xFFu; mc.data[1] = '\0'; mc.len = 1u;
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 58u, &rep);
    check(tb.text_len == 6u, "Malformed UTF-8 paste refused atomically");

    /* Exhausted growing clipboard retries (3) refused atomically. */
    mc.data[0] = 'A'; mc.data[1] = '\0'; mc.len = 1u;
    mc.grow_reads_remaining = 5;
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 60u, &rep);
    check(tb.text_len == 6u, "Exhausted growing clipboard paste refused atomically");
    mc.grow_reads_remaining = 0;

    /* Successful Cut removes emoji and Ctrl+Z restores exact text + selection! */
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'X', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 70u, &rep);
    check(streq(im_textbox_text(&tb, &len), "Hi") && mc.len == 4u, "Successful cut removes emoji to clipboard");
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'Z', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 80u, &rep);
    check(tb.text_len == 6u, "Undo after cut restores emoji");
    im_textbox_selection_utf16(&tb, &u16_s, &u16_l);
    check(u16_s == 2u && u16_l == 2u, "Undo after cut restores exact selection");

    /* DeleteButton click clears text, transitions to ButtonCollapsed, ignores 2nd click, typing restores ButtonVisible! */
    im_rect del_r = im_textbox_delete_button_rect(&tb, r);
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = del_r.left + FX(4), .dev_y = del_r.top + FX(4) };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 90u, &rep);
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 95u, &rep);
    check(tb.text_len == 0u && !tb.delete_btn_visible && tb.focused, "DeleteButton clears, collapses, keeps focus");
    uint32_t undo_after_clear = tb.undo_count;
    /* Clicking the collapsed DeleteButton area must NOT push an extra edit or clear anything. */
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = del_r.left + FX(4), .dev_y = del_r.top + FX(4) };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 96u, &rep);
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 97u, &rep);
    check(tb.undo_count == undo_after_clear && !tb.delete_btn_visible, "Collapsed DeleteButton ignores click");
    /* Retyping transitions back to ButtonVisible, then Undo returns to empty, Undo again restores emoji! */
    ev = (im_input_event){ .kind = IM_INPUT_TEXT, .codepoint = 'X' };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 98u, &rep);
    check(tb.delete_btn_visible && streq(im_textbox_text(&tb, &len), "X"), "Typing after clear restores ButtonVisible");
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'Z', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 99u, &rep);
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 100u, &rep);
    check(tb.text_len == 6u && tb.delete_btn_visible, "Undo twice restores original text and ButtonVisible");

    /* Combining mark (e + U+0301) grapheme move, reverse selection & delete, multiline navigation, read-only copy, and dual instance. */
    im_textbox tb2;
    check(im_textbox_init(&tb2, alloc, &host, &pal), "second textbox init (dual instance isolation)");
    im_textbox_set_accepts_return(&tb2, true, 10u);
    im_textbox_set_focus(&tb2, true, 10u);
    uint32_t multi_cps[] = { 'e', 0x0301u, 'x' };
    for (int i = 0; i < 3; i++) {
        ev = (im_input_event){ .kind = IM_INPUT_TEXT, .codepoint = multi_cps[i] };
        (void)im_textbox_handle_event(&tb2, &ev, r, IM_ONE, NULL, 20u + (uint32_t)i, &rep);
    }
    check(tb2.text_len == 4u && tb2.nav.active.byte_offset == 4u, "Combining sequence UTF-8 length is 4 bytes");
    /* Move Left over 'x' (byte 3), then Left over whole grapheme 'e'+U+0301 (byte 0), then Right back to byte 3. */
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_LEFT };
    (void)im_textbox_handle_event(&tb2, &ev, r, IM_ONE, NULL, 23u, &rep);
    check(tb2.nav.active.byte_offset == 3u, "Left moves over 'x' to byte 3");
    (void)im_textbox_handle_event(&tb2, &ev, r, IM_ONE, NULL, 24u, &rep);
    check(tb2.nav.active.byte_offset == 0u, "Left steps over combining grapheme cluster in one move");
    ev.key = IM_VK_RIGHT;
    (void)im_textbox_handle_event(&tb2, &ev, r, IM_ONE, NULL, 24u, &rep);
    check(tb2.nav.active.byte_offset == 3u, "Right steps over combining grapheme cluster in one move");
    /* Reverse selection (Shift+Left -> anchor=3, active=0), then Backspace deletes entire combining cluster. */
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_LEFT, .mods = IM_INPUT_MOD_SHIFT };
    (void)im_textbox_handle_event(&tb2, &ev, r, IM_ONE, NULL, 24u, &rep);
    check(tb2.nav.anchor.byte_offset == 3u && tb2.nav.active.byte_offset == 0u, "Shift+Left creates reverse selection over grapheme");
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_BACK };
    (void)im_textbox_handle_event(&tb2, &ev, r, IM_ONE, NULL, 24u, &rep);
    check(streq(im_textbox_text(&tb2, &len), "x") && len == 1u, "Backspace deletes selected combining cluster cleanly");
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_END };
    (void)im_textbox_handle_event(&tb2, &ev, r, IM_ONE, NULL, 24u, &rep);
    /* Exact multiline Up/Down byte-offset check on "abc\ndef" (byte 5 'e' -> Up -> byte 1 'b' -> Down -> byte 5 'e'). */
    (void)im_textbox_set_text(&tb2, "abc\ndef", 7u, 25u);
    im_textbox_set_selection_utf8(&tb2, 5u, 5u);
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_UP };
    (void)im_textbox_handle_event(&tb2, &ev, r, IM_ONE, NULL, 26u, &rep);
    check(tb2.nav.active.byte_offset == 1u && tb.text_len == 6u, "Multiline Up moves to exact column byte 1 and tb1 stays isolated");
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_DOWN };
    (void)im_textbox_handle_event(&tb2, &ev, r, IM_ONE, NULL, 27u, &rep);
    check(tb2.nav.active.byte_offset == 5u, "Multiline Down moves back to exact column byte 5");
    /* Read-only copy succeeds while Backspace is refused. */
    im_textbox_set_read_only(&tb2, true, 28u);
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'A', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb2, &ev, r, IM_ONE, NULL, 29u, &rep);
    mc.len = 0u;
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'C', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb2, &ev, r, IM_ONE, NULL, 30u, &rep);
    size_t ro_len = tb2.text_len;
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_BACK };
    (void)im_textbox_handle_event(&tb2, &ev, r, IM_ONE, NULL, 31u, &rep);
    check(mc.len == ro_len && tb2.text_len == ro_len, "Read-only Ctrl+C succeeds and Backspace refused");
    im_textbox_destroy(&tb2);

    /* Caret blink suspends on IM_INPUT_FOCUS_LOST. */
    ev = (im_input_event){ .kind = IM_INPUT_FOCUS_LOST };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 110u, &rep);
    check(!tb.blink.visible && !tb.blink.focused, "IM_INPUT_FOCUS_LOST suspends caret blink");

    im_textbox_destroy(&tb);
    check(g_pool.live_allocs == 0, "TextBox destroy frees all allocations (0 leaks)");

    /* OOM during init, edit, and undo leaves state intact and zero leaks. */
    pool_reset(0);
    check(!im_textbox_init(&tb, alloc, &host, &pal), "TextBox init fails cleanly on OOM");
    check(g_pool.live_allocs == 0, "TextBox init OOM leaks 0");

    /* OOM during undo leaves text and undo_cursor intact. */
    pool_reset(-1);
    check(im_textbox_init(&tb, alloc, &host, &pal), "TextBox re-init for undo OOM");
    im_textbox_set_focus(&tb, true, 10u);
    ev = (im_input_event){ .kind = IM_INPUT_TEXT, .codepoint = 'A' };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 20u, &rep);
    uint32_t saved_cursor = tb.undo_cursor;
    g_pool.fail_after = 0; /* fail next alloc in tb_do_undo */
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'Z', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 30u, &rep);
    check(streq(im_textbox_text(&tb, &len), "A") && tb.undo_cursor == saved_cursor, "Undo OOM leaves text and undo_cursor intact");
    /* Pre-existing redo history preservation on BOTH failed-cut OOM and failed-cut clipboard write. */
    g_pool.fail_after = -1;
    /* Break typing coalescing with End key, then type 'B' (separate undo group), then Ctrl+Z to "A" so redo holds "AB". */
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_END };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 2490u, &rep);
    ev = (im_input_event){ .kind = IM_INPUT_TEXT, .codepoint = 'B' };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 2500u, &rep);
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'Z', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 2510u, &rep);
    check(streq(im_textbox_text(&tb, &len), "A") && tb.undo_cursor < tb.undo_count, "Redo stack holds pre-existing 'AB' before failed cut");
    im_textbox_set_selection_utf8(&tb, 0u, 1u);
    int prev_set_calls = mc.set_calls;
    uint32_t cut_saved_cursor = tb.undo_cursor;
    uint32_t cut_saved_count = tb.undo_count;
    g_pool.fail_after = 0;
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'X', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 2520u, &rep);
    check(streq(im_textbox_text(&tb, &len), "A") && mc.set_calls == prev_set_calls &&
          tb.nav.anchor.byte_offset == 0u && tb.nav.active.byte_offset == 1u &&
          tb.undo_cursor == cut_saved_cursor && tb.undo_count == cut_saved_count,
          "Cut undo OOM preserves text, selection, pre-existing redo history, and skips clipboard");
    g_pool.fail_after = -1;
    /* Also fail clipboard write with pre-existing redo history intact. */
    mc.set_result = IM_HOST_FAILED;
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'X', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 2525u, &rep);
    mc.set_result = IM_HOST_OK;
    check(streq(im_textbox_text(&tb, &len), "A") &&
          tb.nav.anchor.byte_offset == 0u && tb.nav.active.byte_offset == 1u &&
          tb.undo_cursor == cut_saved_cursor && tb.undo_count == cut_saved_count,
          "Failed clipboard cut preserves text, selection, and pre-existing redo history");
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'Y', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 2530u, &rep);
    check(streq(im_textbox_text(&tb, &len), "AB"), "Pre-existing Redo still restores 'AB' after both failed cuts");
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'Z', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 2540u, &rep);
    check(streq(im_textbox_text(&tb, &len), "A"), "Undo still restores 'A' after both failed cuts");
    im_textbox_destroy(&tb);
    check(g_pool.live_allocs == 0, "TextBox undo/cut OOM cleanup leaks 0");
}

/* ---- 4. Virtualized ListView tests (100,000 rows + 4 selection modes) ---- */
typedef struct lv_provider_ctx {
    uint32_t calls;
    uint32_t indices[32];
    uint32_t index_count;
    uint32_t placeholder_row;
    uint32_t disabled_row;
    char buf[32];
} lv_provider_ctx;

static bool lv_provider(IM_CONTEXT void *ctx, uint32_t index, im_list_item *out_item) {
    lv_provider_ctx *p = (lv_provider_ctx *)ctx;
    if (p->index_count < 32u) p->indices[p->index_count++] = index;
    p->calls++;
    if (index == p->placeholder_row) {
        return false; /* DataPlaceholder */
    }
    p->buf[0] = 'R'; p->buf[1] = 'o'; p->buf[2] = 'w'; p->buf[3] = '\0';
    out_item->text = p->buf;
    out_item->text_len = 3u;
    out_item->disabled = (index == p->disabled_row);
    out_item->is_placeholder = false;
    return true;
}

static uint32_t g_fb[160 * 200];

typedef struct lv_router_ctx {
    im_listview *lv;
    im_rect vp;
    im_focus_manager *focus;
    uint32_t now_ms;
} lv_router_ctx;

static bool lv_router_handler(im_routed_event *ev, IM_CONTEXT void *ctx) {
    lv_router_ctx *rc = (lv_router_ctx *)ctx;
    bool rep = false;
    return im_listview_handle_event(rc->lv, &ev->input, rc->vp, IM_ONE, rc->focus, rc->now_ms, &rep);
}

static void test_listview_virtual_and_selection(void) {
    pool_reset(-1);
    im_allocator alloc = make_alloc();
    im_palette pal = make_dark_palette();
    im_rect vp = { FX(0), FX(0), FX(160), FX(200) }; /* 200 DIP / 40 DIP = 5 visible rows */
    im_surface surf = { .pixels = g_fb, .width = 160, .height = 200, .stride = 160, .scale = IM_ONE, .palette = pal };

    im_listview lv;
    check(im_listview_init(&lv, alloc, &pal), "listview init");
    lv_provider_ctx prov = { .calls = 0u, .placeholder_row = 50000u, .disabled_row = 2u };
    im_listview_set_items(&lv, 100000u, lv_provider, &prov);

    /* Wire a real im_tree + im_focus_manager + im_input_router for routed virtualization proof. */
    im_tree tree;
    im_focus_manager focus;
    im_input_router router;
    check(im_tree_init(&tree, alloc), "lv tree init");
    im_node *root = im_tree_create_node(&tree, IM_ELEM_GRID, "LvRoot");
    im_node *n_lv = im_tree_create_node(&tree, IM_ELEM_BORDER, "LvNode");
    tree.root = root;
    im_tree_append_child(&tree, root, n_lv);
    root->absolute_rect = vp;
    n_lv->absolute_rect = vp;
    n_lv->is_tab_stop = true;
    im_focus_init(&focus, &tree);
    (void)im_focus_set(&focus, n_lv, IM_FOCUS_KEYBOARD);
    im_listview_set_focus(&lv, true);
    lv_router_ctx rctx = { .lv = &lv, .vp = vp, .focus = &focus, .now_ms = 0u };
    im_input_router_init(&router, &tree, &focus, IM_ONE);
    im_input_router_set_handler(&router, lv_router_handler, &rctx);

    /* Draw at top (row 0): O(visible) provider calls <= 7! */
    im_listview_draw(&lv, &surf, vp, 0u);
    check(lv.last_first_visible == 0u && lv.last_drawn_rows == 5u && prov.calls <= 7u,
          "100k ListView draws only 5 visible rows at top");

    /* Route End key through im_input_route (counting TOTAL provider calls across input + draw, never resetting before draw!). */
    bool rep = false;
    prov.calls = 0u;
    prov.index_count = 0u;
    im_input_event ev = { .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_END };
    rctx.now_ms = 10u;
    (void)im_input_route(&router, &ev);
    im_listview_draw(&lv, &surf, vp, 20u);
    check(lv.focused_index == 99999u && lv.last_first_visible == 99995u &&
          lv.last_drawn_rows == 5u && prov.calls <= 7u &&
          prov.indices[prov.index_count - 1u] == 99999u,
          "Routed End key + draw uses <=7 TOTAL provider calls for rows 99995..99999");

    /* Route wheel up (120 = 3 rows up) and exact 4-step precision wheel fractional accumulation + routed PageUp/PageDown + recycling selection survival. */
    prov.calls = 0u;
    rctx.now_ms = 30u;
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_WHEEL, .dev_x = FX(40), .dev_y = FX(40), .wheel_dy = 120 };
    (void)im_input_route(&router, &ev);
    uint32_t first = 0u, cnt = 0u;
    im_listview_visible_range(&lv, FX(200), &first, &cnt);
    im_listview_draw(&lv, &surf, vp, 30u);
    check(first == 99992u && lv.last_first_visible == 99992u && prov.calls <= 7u, "Routed wheel detent scrolls up 3 rows in <=7 total provider calls");
    /* Precision wheel: 4 sub-detent steps of +30 each advance scroll_y by exact 30 DIP (3/4 row) per step -> 120 DIP = 3 rows up -> 99989, drawing after every step. */
    int64_t base_sy = lv.scroll_y;
    for (int k = 1; k <= 4; k++) {
        prov.calls = 0u;
        rctx.now_ms = 30u + (uint32_t)k;
        ev = (im_input_event){ .kind = IM_INPUT_POINTER_WHEEL, .dev_x = FX(40), .dev_y = FX(40), .wheel_dy = 30, .wheel_is_precise = true };
        (void)im_input_route(&router, &ev);
        int64_t want_sy = base_sy - (int64_t)k * 30 * (int64_t)IM_ONE;
        uint32_t want_first = (uint32_t)(want_sy / (40 * (int64_t)IM_ONE));
        im_listview_draw(&lv, &surf, vp, 30u + (uint32_t)k);
        check(lv.scroll_y == want_sy && lv.last_first_visible == want_first && lv.last_drawn_rows <= 6u && prov.calls <= 7u,
              "Routed precision wheel step draws exact row position in <=7 total provider calls");
    }
    im_listview_visible_range(&lv, FX(200), &first, &cnt);
    check(first == 99989u && lv.last_first_visible == 99989u, "Routed precision wheel completes at row 99989");
    /* Routed PageUp (moves up 5 rows -> 99994) and PageDown (moves down 5 rows -> 99999), drawing after each without resetting provider counter before draw. */
    prov.calls = 0u;
    rctx.now_ms = 35u;
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_PRIOR };
    (void)im_input_route(&router, &ev);
    im_listview_draw(&lv, &surf, vp, 35u);
    check(lv.focused_index == 99994u && lv.last_first_visible == 99990u && prov.calls <= 7u,
          "Routed PageUp moves focus up 5 rows and draws in <=7 total provider calls");
    prov.calls = 0u;
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_NEXT };
    (void)im_input_route(&router, &ev);
    im_listview_draw(&lv, &surf, vp, 35u);
    check(lv.focused_index == 99999u && lv.last_first_visible == 99995u && prov.calls <= 7u,
          "Routed PageDown moves focus down 5 rows and reveals row 99999 in <=7 total provider calls");
    /* Routed touch drag up by 80 DIPs in two 40-DIP steps scrolls 1 row then 2 rows, drawing at midpoint and completion. */
    prov.calls = 0u;
    int64_t touch_base_sy = lv.scroll_y;
    rctx.now_ms = 36u;
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 7u, .dev_x = FX(40), .dev_y = FX(120) };
    (void)im_input_route(&router, &ev);
    rctx.now_ms = 37u;
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_MOVE, .device = IM_DEVICE_TOUCH, .pointer_id = 7u, .dev_x = FX(40), .dev_y = FX(160) };
    (void)im_input_route(&router, &ev);
    im_listview_draw(&lv, &surf, vp, 37u);
    check(lv.scroll_y == touch_base_sy - 40 * (int64_t)IM_ONE && lv.last_first_visible == 99994u && lv.last_drawn_rows == 5u && prov.calls <= 7u,
          "Routed touch drag midpoint moves exact 40 DIP (row 99994) and draws in <=7 total provider calls");
    prov.calls = 0u;
    rctx.now_ms = 38u;
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_MOVE, .device = IM_DEVICE_TOUCH, .pointer_id = 7u, .dev_x = FX(40), .dev_y = FX(200) };
    (void)im_input_route(&router, &ev);
    /* Cancelling unrelated pointer_id=8 must NOT cancel touch drag on pointer_id=7. */
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_CANCEL, .device = IM_DEVICE_TOUCH, .pointer_id = 8u };
    (void)im_input_route(&router, &ev);
    check(lv.touch_dragging, "Unrelated contact cancel preserves active ListView touch drag");
    rctx.now_ms = 39u;
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_UP, .device = IM_DEVICE_TOUCH, .pointer_id = 7u, .dev_x = FX(40), .dev_y = FX(200) };
    (void)im_input_route(&router, &ev);
    im_listview_draw(&lv, &surf, vp, 39u);
    check(lv.scroll_y == touch_base_sy - 80 * (int64_t)IM_ONE && lv.last_first_visible == 99993u && lv.last_drawn_rows == 5u && prov.calls <= 7u,
          "Routed touch drag completes at exact -80 DIP (row 99993) in <=7 total provider calls");
    /* Selection survival across full row recycling: select row 99999 -> Home (row 0, recycles all rows) -> End -> row 99999 still selected! */
    check(im_listview_select_single(&lv, 99999u), "select row 99999 before recycling");
    rctx.now_ms = 39u;
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_HOME };
    (void)im_input_route(&router, &ev);
    im_listview_draw(&lv, &surf, vp, 39u);
    check(lv.last_first_visible == 0u, "Home recycles viewport to row 0");
    /* Re-verify selection survival with Multiple mode so Home doesn't replace selection. */
    im_listview_set_selection_mode(&lv, IM_LIST_SELECT_MULTIPLE);
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(40), .dev_y = FX(60) };
    (void)im_input_route(&router, &ev);
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_input_route(&router, &ev);
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_END };
    (void)im_input_route(&router, &ev);
    im_listview_draw(&lv, &surf, vp, 39u);
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_HOME };
    (void)im_input_route(&router, &ev);
    im_listview_draw(&lv, &surf, vp, 39u);
    check(im_listview_is_selected(&lv, 1u) && lv.last_first_visible == 0u, "Selection survives full 100k row recycling");
    im_listview_set_selection_mode(&lv, IM_LIST_SELECT_SINGLE);

    /* Mid-list placeholder row 50000 renders DataPlaceholder without crashing. */
    im_listview_scroll_into_view(&lv, 50000u, FX(200));
    prov.calls = 0u;
    im_listview_draw(&lv, &surf, vp, 39u);
    check(lv.last_drawn_rows == 5u && prov.calls <= 7u, "Placeholder row 50000 draws in O(visible)");

    /* Dual ListView isolation + sparse selection OOM safety. */
    im_listview lv2;
    check(im_listview_init(&lv2, alloc, &pal), "second listview init");
    im_listview_set_items(&lv2, 100u, lv_provider, &prov);
    im_listview_set_selection_mode(&lv2, IM_LIST_SELECT_MULTIPLE);
    g_pool.fail_after = 0;
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(20), .dev_y = FX(10) };
    (void)im_listview_handle_event(&lv2, &ev, vp, IM_ONE, NULL, 39u, &rep);
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_listview_handle_event(&lv2, &ev, vp, IM_ONE, NULL, 39u, &rep);
    g_pool.fail_after = -1;
    check(im_listview_selected_count(&lv2) == 0u, "ListView sparse selection OOM leaves selection empty and safe");
    im_listview_destroy(&lv2);

    /* Route Home key back to row 0 through im_input_route, test all 4 selection modes + disabled row + Ctrl+A. */
    rctx.now_ms = 40u;
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_HOME };
    (void)im_input_route(&router, &ev);
    im_input_router_destroy(&router);
    im_tree_destroy(&tree);
    im_listview_set_selection_mode(&lv, IM_LIST_SELECT_EXTENDED);
    /* Click row 0, Shift+Click row 4 -> range [0..4] selected (5 rows). */
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(20), .dev_y = FX(10) };
    (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 50u, &rep);
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 55u, &rep);
    check(im_listview_selected_count(&lv) == 1u && im_listview_is_selected(&lv, 0u), "Extended click selects row 0");

    ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(20), .dev_y = FX(170), .mods = IM_INPUT_MOD_SHIFT };
    (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 60u, &rep);
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 65u, &rep);
    check(im_listview_selected_count(&lv) == 5u && im_listview_is_selected(&lv, 4u), "Extended Shift+Click selects 0..4");

    /* Ctrl+Click row 1 toggles it off. */
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(20), .dev_y = FX(50), .mods = IM_INPUT_MOD_CTRL };
    (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 70u, &rep);
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 75u, &rep);
    check(im_listview_selected_count(&lv) == 4u && !im_listview_is_selected(&lv, 1u), "Extended Ctrl+Click deselects row 1");

    /* Ctrl+A selects all 100,000 rows in O(1), while disabled row 2 still reports unselected! */
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'A', .mods = IM_INPUT_MOD_CTRL };
    (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 80u, &rep);
    check(im_listview_selected_count(&lv) == 100000u && !im_listview_is_selected(&lv, 2u),
          "Ctrl+A selects range in O(1) while disabled row 2 is excluded");

    /* Single-mode click + draw on 5-row viewport uses <= 7 provider calls (1 on down + 0 on up + 5 on draw = 6). */
    im_listview_set_selection_mode(&lv, IM_LIST_SELECT_SINGLE);
    im_listview_clear_selection(&lv);
    prov.calls = 0u;
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(20), .dev_y = FX(10) };
    (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 82u, &rep);
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 84u, &rep);
    im_listview_draw(&lv, &surf, vp, 86u);
    check(prov.calls <= 7u && im_listview_is_selected(&lv, 0u), "Single-mode click+draw uses <= 7 provider calls");

    /* Disabled row 2 cannot be selected in Single mode. */
    im_listview_clear_selection(&lv);
    check(!im_listview_select_single(&lv, 2u) && im_listview_selected_count(&lv) == 0u, "Disabled row 2 refuses selection");

    /* Multiple mode toggles independently. */
    im_listview_set_selection_mode(&lv, IM_LIST_SELECT_MULTIPLE);
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(20), .dev_y = FX(10) };
    (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 90u, &rep);
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 95u, &rep);
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(20), .dev_y = FX(130) };
    (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 100u, &rep);
    ev.kind = IM_INPUT_POINTER_UP;
    (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 105u, &rep);
    check(im_listview_selected_count(&lv) == 2u && im_listview_is_selected(&lv, 0u) && im_listview_is_selected(&lv, 3u),
          "Multiple mode toggles rows 0 and 3");

    /* Shrinking row_count clamps scroll, focus, and prunes out-of-range selections; 0 rows safe. */
    im_listview_set_row_count(&lv, 2u, FX(200));
    check(im_listview_selected_count(&lv) == 1u && !im_listview_is_selected(&lv, 3u), "Shrinking row_count prunes selection");
    im_listview_set_row_count(&lv, 0u, FX(200));
    im_listview_draw(&lv, &surf, vp, 110u);
    check(lv.last_drawn_rows == 0u && lv.focused_index == IM_LISTVIEW_NO_INDEX, "Zero-row ListView draws 0 cleanly");

    im_listview_destroy(&lv);
    check(g_pool.live_allocs == 0, "ListView destroy frees all allocations (0 leaks)");
}

/* ---- 5. Per-control capture-loss, late-event, and callback-teardown lifecycle tests ---- */
typedef struct teardown_ctx {
    int fired;
} teardown_ctx;

static void on_btn_teardown(im_button *b, IM_CONTEXT void *ctx) {
    ((teardown_ctx *)ctx)->fired++;
    im_button_destroy(b);
}
static void on_toggle_teardown(im_toggle *t, bool is_on, IM_CONTEXT void *ctx) {
    (void)is_on;
    ((teardown_ctx *)ctx)->fired++;
    im_toggle_destroy(t);
}
static void on_tb_teardown(im_textbox *tb, IM_CONTEXT void *ctx) {
    ((teardown_ctx *)ctx)->fired++;
    im_textbox_destroy(tb);
}
static void on_lv_teardown(im_listview *lv, IM_CONTEXT void *ctx) {
    ((teardown_ctx *)ctx)->fired++;
    im_listview_destroy(lv);
}

static void test_per_control_lifecycle_and_teardown(void) {
    pool_reset(-1);
    im_allocator alloc = make_alloc();
    im_palette pal = make_dark_palette();
    im_rect r = { FX(0), FX(0), FX(160), FX(40) };
    im_rect vp = { FX(0), FX(0), FX(160), FX(160) };
    bool rep = false;

    /* A. Capture-loss + late POINTER_MOVE/POINTER_UP ignored on ALL FOUR controls. */
    im_button b;
    im_button_init(&b, IM_BUTTON, &pal);
    teardown_ctx bc = {0};
    b.on_click = on_btn_teardown; b.on_click_ctx = &bc;
    im_input_event ev = { .kind = IM_INPUT_POINTER_DOWN, .pointer_id = 3u, .dev_x = FX(20), .dev_y = FX(20) };
    (void)im_button_handle_event(&b, &ev, r, IM_ONE, NULL, 10u, &rep);
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_CANCEL, .pointer_id = 3u };
    (void)im_button_handle_event(&b, &ev, r, IM_ONE, NULL, 15u, &rep);
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_UP, .pointer_id = 3u, .dev_x = FX(20), .dev_y = FX(20) };
    (void)im_button_handle_event(&b, &ev, r, IM_ONE, NULL, 20u, &rep);
    check(bc.fired == 0, "Button late POINTER_UP after capture-loss is ignored");
    im_button_destroy(&b);

    im_toggle t;
    im_toggle_init(&t, &pal);
    teardown_ctx tc = {0};
    t.on_toggled = on_toggle_teardown; t.on_toggled_ctx = &tc;
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .pointer_id = 4u, .dev_x = FX(10), .dev_y = FX(14) };
    (void)im_toggle_handle_event(&t, &ev, r, IM_ONE, NULL, 10u, &rep);
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_CANCEL, .pointer_id = 4u };
    (void)im_toggle_handle_event(&t, &ev, r, IM_ONE, NULL, 15u, &rep);
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_MOVE, .pointer_id = 4u, .dev_x = FX(30), .dev_y = FX(14) };
    (void)im_toggle_handle_event(&t, &ev, r, IM_ONE, NULL, 18u, &rep);
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_UP, .pointer_id = 4u, .dev_x = FX(30), .dev_y = FX(14) };
    (void)im_toggle_handle_event(&t, &ev, r, IM_ONE, NULL, 20u, &rep);
    check(!t.is_on && !t.dragging && tc.fired == 0, "Toggle late MOVE/UP after capture-loss is ignored");
    im_toggle_destroy(&t);

    im_textbox tb;
    check(im_textbox_init(&tb, alloc, NULL, &pal), "lifecycle textbox init");
    im_textbox_set_focus(&tb, true, 0u);
    (void)im_textbox_set_text(&tb, "Hello", 5u, 5u);
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .pointer_id = 5u, .dev_x = FX(10), .dev_y = FX(14) };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 10u, &rep);
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_CANCEL, .pointer_id = 5u };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 15u, &rep);
    uint32_t tb_anc_after_cancel = tb.nav.anchor.byte_offset;
    uint32_t tb_act_after_cancel = tb.nav.active.byte_offset;
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_MOVE, .pointer_id = 5u, .dev_x = FX(120), .dev_y = FX(14) };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 18u, &rep);
    check(!tb.pointer_selecting && tb.nav.anchor.byte_offset == tb_anc_after_cancel &&
          tb.nav.active.byte_offset == tb_act_after_cancel,
          "TextBox late POINTER_MOVE after capture-loss does not mutate selection");
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_UP, .pointer_id = 5u, .dev_x = FX(120), .dev_y = FX(14) };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 20u, &rep);
    check(!tb.pointer_selecting && tb.nav.anchor.byte_offset == tb_anc_after_cancel &&
          tb.nav.active.byte_offset == tb_act_after_cancel,
          "TextBox late POINTER_UP after capture-loss preserves selection");
    im_textbox_destroy(&tb);

    im_listview lv;
    check(im_listview_init(&lv, alloc, &pal), "lifecycle listview init");
    lv_provider_ctx prov = { .placeholder_row = UINT32_MAX, .disabled_row = UINT32_MAX };
    im_listview_set_items(&lv, 20u, lv_provider, &prov);
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 6u, .dev_x = FX(20), .dev_y = FX(100) };
    (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 10u, &rep);
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_CANCEL, .device = IM_DEVICE_TOUCH, .pointer_id = 6u };
    (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 15u, &rep);
    int64_t sy_after_cancel = lv.scroll_y;
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_MOVE, .device = IM_DEVICE_TOUCH, .pointer_id = 6u, .dev_x = FX(20), .dev_y = FX(20) };
    (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 18u, &rep);
    ev = (im_input_event){ .kind = IM_INPUT_POINTER_UP, .device = IM_DEVICE_TOUCH, .pointer_id = 6u, .dev_x = FX(20), .dev_y = FX(20) };
    (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 20u, &rep);
    check(!lv.touch_dragging && lv.scroll_y == sy_after_cancel, "ListView late touch MOVE/UP after capture-loss is ignored");
    im_listview_destroy(&lv);

    /* B. Callback teardown (control destroyed inside its own callback) on ALL FOUR controls. */
    teardown_ctx td = {0};
    im_button_init(&b, IM_BUTTON, &pal);
    b.on_click = on_btn_teardown; b.on_click_ctx = &td;
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_RETURN };
    (void)im_button_handle_event(&b, &ev, r, IM_ONE, NULL, 30u, &rep);
    check(td.fired == 1, "Button self-teardown in on_click survives cleanly");

    im_toggle_init(&t, &pal);
    t.on_toggled = on_toggle_teardown; t.on_toggled_ctx = &td;
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_SPACE };
    (void)im_toggle_handle_event(&t, &ev, r, IM_ONE, NULL, 30u, &rep);
    ev.kind = IM_INPUT_KEY_UP;
    (void)im_toggle_handle_event(&t, &ev, r, IM_ONE, NULL, 35u, &rep);
    check(td.fired == 2, "ToggleSwitch self-teardown in on_toggled survives cleanly");

    check(im_textbox_init(&tb, alloc, NULL, &pal), "teardown textbox init");
    im_textbox_set_focus(&tb, true, 0u);
    tb.on_text_changed = on_tb_teardown; tb.on_text_changed_ctx = &td;
    ev = (im_input_event){ .kind = IM_INPUT_TEXT, .codepoint = 'Q' };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 40u, &rep);
    check(td.fired == 3, "TextBox self-teardown in on_changed survives cleanly");

    check(im_listview_init(&lv, alloc, &pal), "teardown listview init");
    im_listview_set_items(&lv, 4u, lv_provider, &prov);
    im_listview_set_focus(&lv, true);
    lv.on_selection_changed = on_lv_teardown; lv.on_selection_changed_ctx = &td;
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_SPACE };
    (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 50u, &rep);
    check(td.fired == 4, "ListView self-teardown in on_selection_changed survives cleanly");
    check(g_pool.live_allocs == 0, "Per-control teardown leaks 0 allocations");
}

typedef struct sched_rec { int reqs; int cancels; uint32_t last_delay; } sched_rec;
static bool sched_rec_req(IM_CONTEXT void *ctx, uint32_t delay_ms) {
    sched_rec *r = (sched_rec *)ctx; r->reqs++; r->last_delay = delay_ms; return true;
}
static void sched_rec_cancel(IM_CONTEXT void *ctx) {
    ((sched_rec *)ctx)->cancels++;
}

static void test_scheduler_pending_frame_retention(void) {
    sched_rec sr = {0};
    im_frame_scheduler sched;
    im_frame_init(&sched, 16u);
    im_caret_blink blink;
    im_caret_blink_init(&blink, NULL, 0u);
    bool bdirty = false;

    /* Arm an active animation frame at t=100 -> request_fn fires, sched.pending_request = true. */
    (void)im_caret_blink_step_with_frame(&blink, &sched, NULL, true, 100u, &bdirty, sched_rec_req, sched_rec_cancel, &sr);
    check(sr.reqs == 1 && sr.cancels == 0 && sched.pending_request, "Active animation arms pending frame");

    /* Rapid input at t=105 and t=110 (inside 16ms min-interval) MUST NOT cancel the pending frame! */
    (void)im_caret_blink_step_with_frame(&blink, &sched, NULL, true, 105u, &bdirty, sched_rec_req, sched_rec_cancel, &sr);
    (void)im_caret_blink_step_with_frame(&blink, &sched, NULL, true, 110u, &bdirty, sched_rec_req, sched_rec_cancel, &sr);
    check(sr.cancels == 0 && sched.pending_request, "Rapid events inside 16ms interval preserve pending frame (never cancel)");

    /* Paint completes at t=120, animation stops -> scheduler cancels cleanly once idle. */
    im_frame_on_painted(&sched, im_frame_begin_paint(&sched), 120u);
    (void)im_caret_blink_step_with_frame(&blink, &sched, NULL, false, 120u, &bdirty, sched_rec_req, sched_rec_cancel, &sr);
    im_frame_on_painted(&sched, im_frame_begin_paint(&sched), 140u);
    (void)im_caret_blink_step_with_frame(&blink, &sched, NULL, false, 140u, &bdirty, sched_rec_req, sched_rec_cancel, &sr);
    check(!sched.pending_request, "Idle animation stops pending frame cleanly");

    /* Caret-only wake armed then unfocused -> gallery guard (!want && !sched.pending_request) cancels idle wake without touching pending frames! */
    im_caret_blink_set_focus(&blink, NULL, true, 200u);
    (void)im_caret_blink_step_with_frame(&blink, &sched, NULL, false, 200u, &bdirty, sched_rec_req, sched_rec_cancel, &sr);
    check(blink.wake_armed, "Focused caret arms wake");
    int cancels_before = sr.cancels;
    im_caret_blink_set_focus(&blink, NULL, false, 210u);
    bool want_idle = im_caret_blink_step_with_frame(&blink, &sched, NULL, false, 210u, &bdirty, sched_rec_req, sched_rec_cancel, &sr);
    if (!want_idle && !sched.pending_request) sched_rec_cancel(&sr);
    check(!blink.wake_armed && !sched.pending_request && sr.cancels == cancels_before + 1, "Unfocused caret cancels idle wake safely");
}

static void print_u32(uint32_t v) {
    char buf[16];
    int n = 0;
    do {
        buf[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v > 0u && n < 15);
    char out[16];
    for (int i = 0; i < n; i++) out[i] = buf[n - 1 - i];
    out[n] = '\0';
    (void)im_print(out);
}

static void print_tb_step(im_textbox *tb, bool comma) {
    uint32_t s = 0u, l = 0u;
    size_t tlen = 0u;
    im_textbox_selection_utf16(tb, &s, &l);
    if (comma) (void)im_print(",");
    (void)im_print("{\"text\":\""); (void)im_print(im_textbox_text(tb, &tlen));
    (void)im_print("\",\"sel_start\":"); print_u32(s);
    (void)im_print(",\"sel_len\":"); print_u32(l);
    (void)im_print("}");
}

static int run_textbox_script_oracle(void) {
    pool_reset(-1);
    im_allocator alloc = make_alloc();
    im_palette pal = make_dark_palette();
    mock_clip mc = {0};
    im_host host = make_mock_host(&mc);
    im_rect r = { FX(0), FX(0), FX(200), FX(32) };
    im_textbox tb;
    if (!im_textbox_init(&tb, alloc, &host, &pal)) return 1;
    im_textbox_set_focus(&tb, true, 0u);
    (void)im_textbox_set_text(&tb, "Hello", 5u, 10u);
    bool rep = false;

    (void)im_print("{\"steps\":[");
    /* Full editing/navigation/selection/clipboard/undo/redo script matching live WinUI 3 TextBox step-for-step. */
    /* Step 0: End -> Hello, 5:0 */
    im_input_event ev = { .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_END };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 12u, &rep);
    print_tb_step(&tb, false);
    /* Step 1: Shift+Left -> Hello, 4:1 (reversed selection of 'o') */
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_LEFT, .mods = IM_INPUT_MOD_SHIFT };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 14u, &rep);
    print_tb_step(&tb, true);
    /* Step 2: Backspace -> Hell, 4:0 */
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_BACK };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 16u, &rep);
    print_tb_step(&tb, true);
    /* Step 3: Home -> Hell, 0:0 */
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_HOME };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 18u, &rep);
    print_tb_step(&tb, true);
    /* Step 4: Delete -> ell, 0:0 */
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_DELETE };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 19u, &rep);
    print_tb_step(&tb, true);
    /* Step 5: Ctrl+A -> ell, 0:3 */
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'A', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 20u, &rep);
    print_tb_step(&tb, true);
    /* Step 6: Ctrl+X -> "", 0:0 (clipboard = "ell") */
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'X', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 30u, &rep);
    print_tb_step(&tb, true);
    /* Step 7: Ctrl+V -> "ell", 3:0 */
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'V', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 40u, &rep);
    print_tb_step(&tb, true);
    /* Step 8: Ctrl+Z -> "", 0:0 */
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'Z', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 50u, &rep);
    print_tb_step(&tb, true);
    /* Step 9: Ctrl+Y -> "ell", 3:0 */
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'Y', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 60u, &rep);
    print_tb_step(&tb, true);
    (void)im_print("],\"clipboard\":\"");
    (void)im_print(mc.data);
    (void)im_print("\"}\n");
    im_textbox_destroy(&tb);
    return 0;
}

typedef struct {
    int count;
    uint32_t masks[16];
} lv_notif_log;

static void on_lv_sel_record(im_listview *lv, IM_CONTEXT void *ctx) {
    lv_notif_log *log = (lv_notif_log *)ctx;
    if (!log || log->count >= 16) return;
    uint32_t mask = 0u;
    for (uint32_t i = 0u; i < 4u; i++) {
        if (im_listview_is_selected(lv, i)) mask |= (1u << i);
    }
    log->masks[log->count++] = mask;
}

static void print_lv_mask_array(uint32_t mask) {
    (void)im_print("[");
    bool first_s = true;
    for (uint32_t i = 0u; i < 4u; i++) {
        if (mask & (1u << i)) {
            if (!first_s) (void)im_print(",");
            print_u32(i);
            first_s = false;
        }
    }
    (void)im_print("]");
}

static void print_lv_sel_array(const im_listview *lv) {
    uint32_t mask = 0u;
    for (uint32_t i = 0u; i < 4u; i++) {
        if (im_listview_is_selected(lv, i)) mask |= (1u << i);
    }
    print_lv_mask_array(mask);
}

static int run_listview_script_oracle(void) {
    pool_reset(-1);
    im_allocator alloc = make_alloc();
    im_palette pal = make_dark_palette();
    im_rect vp = { FX(0), FX(0), FX(200), FX(160) };
    lv_provider_ctx prov = { .placeholder_row = UINT32_MAX, .disabled_row = UINT32_MAX };
    im_list_selection_mode modes[4] = { IM_LIST_SELECT_NONE, IM_LIST_SELECT_SINGLE, IM_LIST_SELECT_MULTIPLE, IM_LIST_SELECT_EXTENDED };
    const char *names[4] = { "None", "Single", "Multiple", "Extended" };
    (void)im_print("{");
    for (int m = 0; m < 4; m++) {
        im_listview lv;
        if (!im_listview_init(&lv, alloc, &pal)) return 1;
        lv_notif_log nlog = {0};
        lv.on_selection_changed = on_lv_sel_record;
        lv.on_selection_changed_ctx = &nlog;
        im_listview_set_items(&lv, 4u, lv_provider, &prov);
        im_listview_set_selection_mode(&lv, modes[m]);
        im_listview_set_focus(&lv, true);
        bool rep = false;
        im_input_event ev;
        if (modes[m] == IM_LIST_SELECT_NONE) {
            ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(100), .dev_y = FX(20) };
            (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 10u, &rep);
            ev.kind = IM_INPUT_POINTER_UP;
            (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 15u, &rep);
        } else if (modes[m] == IM_LIST_SELECT_SINGLE || modes[m] == IM_LIST_SELECT_MULTIPLE) {
            ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(100), .dev_y = FX(20) };
            (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 10u, &rep);
            ev.kind = IM_INPUT_POINTER_UP;
            (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 15u, &rep);
            ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(100), .dev_y = FX(60) };
            (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 20u, &rep);
            ev.kind = IM_INPUT_POINTER_UP;
            (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 25u, &rep);
        } else {
            /* Extended: click row 0, then Shift+Down extends to [0, 1]. */
            ev = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(100), .dev_y = FX(20) };
            (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 10u, &rep);
            ev.kind = IM_INPUT_POINTER_UP;
            (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 15u, &rep);
            ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_DOWN, .mods = IM_INPUT_MOD_SHIFT };
            (void)im_listview_handle_event(&lv, &ev, vp, IM_ONE, NULL, 20u, &rep);
        }
        if (m > 0) (void)im_print(",");
        (void)im_print("\""); (void)im_print(names[m]); (void)im_print("\":{\"steps\":[");
        for (int ni = 0; ni < nlog.count; ni++) {
            if (ni > 0) (void)im_print(",");
            print_lv_mask_array(nlog.masks[ni]);
        }
        (void)im_print("],\"selected_indices\":");
        print_lv_sel_array(&lv);
        (void)im_print(",\"focused_index\":");
        print_u32(lv.focused_index);
        (void)im_print("}");
        im_listview_destroy(&lv);
    }
    (void)im_print("}\n");
    return 0;
}

static int count_changed_in_rect(const uint32_t *fb, int w, int h, int x0, int y0, int x1, int y1, uint32_t bg, int *out_outside) {
    int inside = 0, outside = 0;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (fb[y * w + x] != bg) {
                if (x >= x0 && x < x1 && y >= y0 && y < y1) inside++;
                else outside++;
            }
        }
    }
    if (out_outside) *out_outside = outside;
    return inside;
}

static int run_render_check(void) {
    /* Independently render each of the four controls on its own clean surface across Dark, Light, and Contrast at 100%-300%. */
    pool_reset(-1);
    im_allocator alloc = make_alloc();
    im_theme themes[3] = { IM_DARK, IM_LIGHT, IM_CONTRAST };
    im_fixed scales[4] = { IM_ONE, (3 * IM_ONE) / 2, 2 * IM_ONE, 3 * IM_ONE };
    uint32_t bg = 0xFF101010u;
    for (int ti = 0; ti < 3; ti++) {
        im_appearance app;
        im_appearance_defaults(&app);
        app.palette.theme = themes[ti];
        for (int si = 0; si < 4; si++) {
            im_surface surf = { .pixels = g_fb, .width = 160, .height = 200, .stride = 160, .scale = scales[si], .palette = app.palette };
            int outside = 0;
            /* 1. Button independent surface + content rect */
            for (int k = 0; k < 160 * 200; k++) g_fb[k] = bg;
            im_button btn; im_button_init(&btn, IM_BUTTON_ACCENT, &app.palette);
            im_button_draw(&btn, &surf, (im_rect){ FX(10), FX(10), FX(130), FX(42) }, alloc, 0u);
            im_button_destroy(&btn);
            if (count_changed_in_rect(g_fb, 160, 200, 10, 10, 130, 42, bg, &outside) < 100 || outside != 0) return 2;

            /* 2. ToggleSwitch independent surface + content rect (40x20 DIP -> up to 120x60 px at 300%) */
            for (int k = 0; k < 160 * 200; k++) g_fb[k] = bg;
            im_toggle tg; im_toggle_init(&tg, &app.palette); im_toggle_set_on(&tg, true, 0u);
            im_toggle_draw(&tg, &surf, (im_rect){ FX(10), FX(10), FX(150), FX(80) }, alloc, 0u);
            im_toggle_destroy(&tg);
            if (count_changed_in_rect(g_fb, 160, 200, 10, 10, 150, 80, bg, &outside) < 80 || outside != 0) return 3;

            /* 3. TextBox independent surface + content rect */
            for (int k = 0; k < 160 * 200; k++) g_fb[k] = bg;
            im_textbox tb; if (!im_textbox_init(&tb, alloc, NULL, &app.palette)) return 1;
            im_textbox_set_focus(&tb, true, 0u);
            im_textbox_draw(&tb, &surf, (im_rect){ FX(10), FX(10), FX(150), FX(42) }, 0u);
            im_textbox_destroy(&tb);
            if (count_changed_in_rect(g_fb, 160, 200, 10, 10, 150, 42, bg, &outside) < 100 || outside != 0) return 4;

            /* 4. ListView independent surface + content rect */
            for (int k = 0; k < 160 * 200; k++) g_fb[k] = bg;
            im_listview lv; if (!im_listview_init(&lv, alloc, &app.palette)) return 1;
            lv_provider_ctx prov = { .placeholder_row = UINT32_MAX, .disabled_row = UINT32_MAX };
            im_listview_set_items(&lv, 4u, lv_provider, &prov);
            (void)im_listview_select_single(&lv, 0u);
            im_listview_draw(&lv, &surf, (im_rect){ FX(10), FX(10), FX(150), FX(170) }, 0u);
            im_listview_destroy(&lv);
            if (count_changed_in_rect(g_fb, 160, 200, 10, 10, 150, 170, bg, &outside) < 100 || outside != 0) return 5;
        }
    }
    (void)im_print("render-check: 12 theme/scale combinations x 4 isolated controls ok\n");
    return 0;
}

static uint32_t g_render_bgra[480 * 240];

static void print_hex_bytes(const uint8_t *bytes, size_t n) {
    static const char hex[] = "0123456789abcdef";
    char chunk[257];
    size_t pos = 0u;
    while (pos < n) {
        size_t take = n - pos;
        if (take > 128u) take = 128u;
        for (size_t i = 0u; i < take; i++) {
            uint8_t b = bytes[pos + i];
            chunk[i * 2u] = hex[b >> 4];
            chunk[i * 2u + 1u] = hex[b & 0xFu];
        }
        chunk[take * 2u] = '\0';
        (void)im_print(chunk);
        pos += take;
    }
}

static int run_render_bgra(void) {
    /* Render independent BGRA buffers matching the live WinUI 3 visual cases for direct pixel comparison. */
    pool_reset(-1);
    im_allocator alloc = make_alloc();
    im_appearance dark_app, light_app;
    im_appearance_defaults(&dark_app);
    dark_app.palette.theme = IM_DARK;
    im_appearance_defaults(&light_app);
    light_app.palette.theme = IM_LIGHT;

    typedef struct bgra_case {
        const char *id;
        int w, h;
        im_fixed scale;
        im_theme theme;
        int kind; /* 0=btn_std, 1=btn_accent, 2=btn_subtle, 3=btn_disabled, 4=ts_on, 5=ts_off, 6=ts_disabled, 7=tb_placeholder, 8=tb_disabled, 9=lv_single, 10=lv_multi, 11=lv_disabled */
    } bgra_case;
    bgra_case cases[17] = {
        { "ctrl-btn-dark-100",            160,  64, IM_ONE,          IM_DARK,     0 },
        { "ctrl-btn-accent-dark-100",     160,  64, IM_ONE,          IM_DARK,     1 },
        { "ctrl-btn-subtle-dark-100",     160,  64, IM_ONE,          IM_DARK,     2 },
        { "ctrl-btn-disabled-dark-100",   160,  64, IM_ONE,          IM_DARK,     3 },
        { "ctrl-btn-light-150",           240,  96, (3 * IM_ONE)/2,  IM_LIGHT,    0 },
        { "ctrl-ts-dark-200",             320, 128, 2 * IM_ONE,      IM_DARK,     4 },
        { "ctrl-ts-off-light-100",        160,  64, IM_ONE,          IM_LIGHT,    5 },
        { "ctrl-ts-disabled-dark-100",    160,  64, IM_ONE,          IM_DARK,     6 },
        { "ctrl-tb-placeholder-dark-100", 240,  64, IM_ONE,          IM_DARK,     7 },
        { "ctrl-tb-disabled-light-100",   240,  64, IM_ONE,          IM_LIGHT,    8 },
        { "ctrl-lv-single-dark",          240, 200, IM_ONE,          IM_DARK,     9 },
        { "ctrl-lv-multi-dark",           240, 200, IM_ONE,          IM_DARK,    10 },
        { "ctrl-lv-disabled-dark",        240, 200, IM_ONE,          IM_DARK,    11 },
        { "hc-btn",                       160,  64, IM_ONE,          IM_CONTRAST, 0 },
        { "hc-ts",                        160,  64, IM_ONE,          IM_CONTRAST, 4 },
        { "hc-tb",                        240,  64, IM_ONE,          IM_CONTRAST, 7 },
        { "hc-lv",                        240, 200, IM_ONE,          IM_CONTRAST, 9 },
    };
    im_appearance hc_app;
    im_appearance_defaults(&hc_app);
    hc_app.palette.theme = IM_CONTRAST;
    (void)im_print("{");
    for (int i = 0; i < 17; i++) {
        im_palette pal = cases[i].theme == IM_LIGHT ? light_app.palette
                       : cases[i].theme == IM_CONTRAST ? hc_app.palette
                       : dark_app.palette;
        uint32_t bg = cases[i].theme == IM_LIGHT ? 0xFFF3F3F3u
                    : cases[i].theme == IM_CONTRAST ? 0xFF000000u
                    : 0xFF202020u;
        int w = cases[i].w, h = cases[i].h;
        for (int k = 0; k < w * h; k++) g_render_bgra[k] = bg;
        im_surface surf = { .pixels = g_render_bgra, .width = w, .height = h, .stride = w, .scale = cases[i].scale, .palette = pal };
        int k = cases[i].kind;
        if (k <= 3) {
            im_button_style bst = (k == 1) ? IM_BUTTON_ACCENT : (k == 2) ? IM_BUTTON_SUBTLE : IM_BUTTON;
            im_button b; im_button_init(&b, bst, &pal);
            if (k == 2) im_button_set_hover(&b, true, 0u);
            if (k == 3) im_button_set_enabled(&b, false, 0u);
            int bw = (120 * cases[i].scale) / IM_ONE;
            int bh = (32 * cases[i].scale) / IM_ONE;
            int bx = (w - bw) / 2, by = (h - bh) / 2;
            im_button_draw(&b, &surf, (im_rect){ FX(bx), FX(by), FX(bx + bw), FX(by + bh) }, alloc, 500u);
            im_button_destroy(&b);
        } else if (k <= 6) {
            im_toggle t; im_toggle_init(&t, &pal);
            if (k == 4) im_toggle_set_on(&t, true, 0u);
            if (k == 6) im_toggle_set_enabled(&t, false, 0u);
            int tw = (40 * cases[i].scale) / IM_ONE;
            int th = (20 * cases[i].scale) / IM_ONE;
            int tx = (w - tw) / 2, ty = (h - th) / 2;
            im_toggle_draw(&t, &surf, (im_rect){ FX(tx), FX(ty), FX(tx + tw), FX(ty + th) }, alloc, 0u);
            im_toggle_destroy(&t);
        } else if (k <= 8) {
            im_textbox tb; if (!im_textbox_init(&tb, alloc, NULL, &pal)) return 1;
            im_textbox_set_labels(&tb, "Type here", 9u, NULL, 0u);
            if (k == 8) im_textbox_set_enabled(&tb, false, 0u);
            im_textbox_draw(&tb, &surf, (im_rect){ FX(20), FX(16), FX(220), FX(48) }, 0u);
            im_textbox_destroy(&tb);
        } else {
            im_listview lv; if (!im_listview_init(&lv, alloc, &pal)) return 1;
            lv_provider_ctx prov = { .placeholder_row = UINT32_MAX, .disabled_row = UINT32_MAX };
            im_listview_set_items(&lv, 4u, lv_provider, &prov);
            if (k == 9) (void)im_listview_select_single(&lv, 1u);
            else if (k == 10) {
                im_listview_set_selection_mode(&lv, IM_LIST_SELECT_MULTIPLE);
                bool rtmp = false;
                im_rect lvp = { FX(20), FX(20), FX(220), FX(180) };
                im_input_event ce = { .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(40), .dev_y = FX(30) };
                (void)im_listview_handle_event(&lv, &ce, lvp, IM_ONE, NULL, 1u, &rtmp);
                ce.kind = IM_INPUT_POINTER_UP;
                (void)im_listview_handle_event(&lv, &ce, lvp, IM_ONE, NULL, 2u, &rtmp);
                ce = (im_input_event){ .kind = IM_INPUT_POINTER_DOWN, .dev_x = FX(40), .dev_y = FX(70) };
                (void)im_listview_handle_event(&lv, &ce, lvp, IM_ONE, NULL, 3u, &rtmp);
                ce.kind = IM_INPUT_POINTER_UP;
                (void)im_listview_handle_event(&lv, &ce, lvp, IM_ONE, NULL, 4u, &rtmp);
            } else {
                (void)im_listview_select_single(&lv, 0u);
                im_listview_set_enabled(&lv, false);
            }
            im_listview_draw(&lv, &surf, (im_rect){ FX(20), FX(20), FX(220), FX(180) }, 0u);
            im_listview_destroy(&lv);
        }
        if (i > 0) (void)im_print(",");
        (void)im_print("\""); (void)im_print(cases[i].id);
        (void)im_print("\":{\"w\":"); print_u32((uint32_t)w);
        (void)im_print(",\"h\":"); print_u32((uint32_t)h);
        (void)im_print(",\"bgra\":\"");
        print_hex_bytes((const uint8_t *)g_render_bgra, (size_t)w * (size_t)h * 4u);
        (void)im_print("\"}");
    }
    (void)im_print("}\n");
    return 0;
}

int im_main(void) {
    if (im_has_argument(L"--textbox-script")) return run_textbox_script_oracle();
    if (im_has_argument(L"--listview-script")) return run_listview_script_oracle();
    if (im_has_argument(L"--render-check")) return run_render_check();
    if (im_has_argument(L"--render-bgra")) return run_render_bgra();
    test_button_behaviour_and_repeat();
    test_toggle_drag_and_boundaries();
    test_textbox_editing_clipboard_undo_oom();
    test_listview_virtual_and_selection();
    test_per_control_lifecycle_and_teardown();
    test_scheduler_pending_frame_retention();
    if (g_failures > 0) {
        (void)im_print("test-controls: FAILED\n");
        return 1;
    }
    (void)im_print("test-controls: ok\n");
    return 0;
}
