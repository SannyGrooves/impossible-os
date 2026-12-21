/* Impossible UI: D01 T01 s6 portable input routing, focus traversal, and two-ring focus visual tests. */
#include <impossible/base.h>
#include <impossible/file.h>
#include <impossible/text.h>
#include "button.h"
#include "dirty.h"
#include "draw.h"
#include "focus.h"
#include "input.h"
#include "layer.h"
#include "layout.h"
#include "unicode.h"
#include "resources.h"
#include "tree.h"
#include <windows.h>

static int g_fails = 0;

static void write_out(const char *s, size_t n) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)n, &written, NULL);
}

static void print_str(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    write_out(s, n);
}

static void print_i64(int64_t v) {
    char buf[32];
    int n = 0;
    uint64_t u;
    if (v < 0) {
        print_str("-");
        u = (uint64_t)(-(v + 1)) + 1u;
    } else {
        u = (uint64_t)v;
    }
    if (u == 0) buf[n++] = '0';
    while (u > 0) {
        buf[n++] = (char)('0' + (u % 10u));
        u /= 10u;
    }
    for (int i = n - 1; i >= 0; --i) write_out(&buf[i], 1);
}

static void check(bool cond, const char *msg) {
    if (!cond) {
        print_str("FAIL: ");
        print_str(msg);
        print_str("\n");
        g_fails++;
    }
}

typedef struct alloc_ctx {
    size_t live;
} alloc_ctx;

static void *t_alloc(void *ctx, size_t n) {
    alloc_ctx *c = (alloc_ctx *)ctx;
    void *p = im_alloc(n ? n : 1u);
    if (p && c) c->live++;
    return p;
}

static void *t_realloc(void *ctx, void *p, size_t old_n, size_t n) {
    alloc_ctx *c = (alloc_ctx *)ctx;
    if (!p) return t_alloc(ctx, n);
    void *np = im_alloc(n ? n : 1u);
    if (!np) return NULL;
    size_t cp = old_n < n ? old_n : n;
    for (size_t i = 0; i < cp; i++) ((uint8_t *)np)[i] = ((const uint8_t *)p)[i];
    im_free(p);
    (void)c;
    return np;
}

static void t_free(void *ctx, void *p, size_t old_n) {
    (void)old_n;
    if (!p) return;
    alloc_ctx *c = (alloc_ctx *)ctx;
    if (c && c->live > 0) c->live--;
    im_free(p);
}

static im_allocator make_alloc(alloc_ctx *c) {
    im_allocator a = { t_alloc, t_realloc, t_free, c };
    return a;
}

static im_node *add_btn(im_tree *tree, im_node *parent, const char *name,
                        im_fixed x, im_fixed y, im_fixed w, im_fixed h) {
    im_node *n = im_tree_create_node(tree, IM_ELEM_BUTTON, name);
    im_tree_append_child(tree, parent, n);
    n->absolute_rect = (im_rect){ x, y, x + w, y + h };
    n->corner_radius = (im_radii){ 4 * IM_ONE, 4 * IM_ONE, 4 * IM_ONE, 4 * IM_ONE };
    return n;
}

/* ---- Bubbling + self-detaching handler state ---- */
typedef struct bubble_log {
    im_node *visited[16];
    uint32_t count;
    im_node *consume_at;
    im_node *detach_on_event;
    im_tree *tree;
    uint32_t text_cps[8];
    uint32_t text_count;
    int32_t wheel_dx;
    int32_t wheel_dy;
} bubble_log;

static bool log_handler(im_routed_event *ev, void *ctx) {
    bubble_log *b = (bubble_log *)ctx;
    if (b->count < 16u) b->visited[b->count++] = ev->current_target;
    if (ev->input.kind == IM_INPUT_TEXT && ev->current_target == ev->original_target && b->text_count < 8u) {
        b->text_cps[b->text_count++] = ev->input.codepoint;
    }
    if (ev->input.kind == IM_INPUT_POINTER_WHEEL && ev->current_target == ev->original_target) {
        b->wheel_dx = ev->input.wheel_dx;
        b->wheel_dy = ev->input.wheel_dy;
    }
    if (b->detach_on_event && ev->current_target == b->detach_on_event && b->tree && b->detach_on_event->parent) {
        im_tree_remove_child(b->tree, b->detach_on_event->parent, b->detach_on_event);
        b->detach_on_event = NULL;
    }
    if (b->consume_at && ev->current_target == b->consume_at) {
        ev->handled = true;
        return true;
    }
    return false;
}

static void test_pointer_capture_click_touch_and_bubbling(void) {
    alloc_ctx ac = { 0 };
    im_tree tree;
    im_tree_init(&tree, make_alloc(&ac));
    im_node *root = im_tree_create_node(&tree, IM_ELEM_CANVAS, "root");
    root->absolute_rect = (im_rect){ 0, 0, 400 * IM_ONE, 300 * IM_ONE };
    tree.root = root;

    im_node *b1 = add_btn(&tree, root, "b1", 20 * IM_ONE, 20 * IM_ONE, 100 * IM_ONE, 32 * IM_ONE);
    im_node *b2 = add_btn(&tree, root, "b2", 140 * IM_ONE, 20 * IM_ONE, 100 * IM_ONE, 32 * IM_ONE);
    /* Template child inside b1 to verify template-child press targets owning control b1 */
    im_node *b1_inner = im_tree_create_node(&tree, IM_ELEM_CONTENT_PRESENTER, "b1_cp");
    b1_inner->templated_parent = b1;
    b1_inner->absolute_rect = b1->absolute_rect;
    im_tree_append_child(&tree, b1, b1_inner);

    im_focus_manager fm;
    im_input_router router;
    check(im_focus_init(&fm, &tree), "focus init");
    check(im_input_router_init(&router, &tree, &fm, IM_ONE), "router init");

    /* 1. Press inside b1 (hits b1_inner -> resolves owner b1) + release inside -> 1 click + pointer focus (no focus ring) */
    im_input_event dn = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_MOUSE, .pointer_id = 0,
                          .dev_x = 50 * IM_ONE, .dev_y = 35 * IM_ONE };
    im_input_event up = { .kind = IM_INPUT_POINTER_UP, .device = IM_DEVICE_MOUSE, .pointer_id = 0,
                          .dev_x = 50 * IM_ONE, .dev_y = 35 * IM_ONE };
    im_input_result r1 = im_input_route(&router, &dn);
    check(r1.outcome == IM_INPUT_OUTCOME_PRESS && r1.original_target == b1_inner && r1.target == b1,
          "Template-child press captures owning control while preserving original_target");
    check(im_focus_current(&fm) == b1 && b1->focus_state == IM_FOCUS_POINTER,
          "Pointer press sets IM_FOCUS_POINTER");
    check(im_input_captured_node(&router, 0) == b1 && im_input_is_pressed_inside(&router, 0),
          "Pointer capture active and inside");
    im_input_result r2 = im_input_route(&router, &up);
    check(r2.outcome == IM_INPUT_OUTCOME_CLICK && router.click_count == 1u && router.last_clicked == b1,
          "Inside release fires exactly one click");
    check(im_input_captured_node(&router, 0) == NULL, "Release clears capture");

    /* 2. Press -> leave -> release cancels click */
    im_input_route(&router, &dn);
    im_input_event mv_out = { .kind = IM_INPUT_POINTER_MOVE, .device = IM_DEVICE_MOUSE, .pointer_id = 0,
                              .dev_x = 300 * IM_ONE, .dev_y = 200 * IM_ONE };
    im_input_route(&router, &mv_out);
    check(!im_input_is_pressed_inside(&router, 0), "Move outside clears pressed-inside flag");
    im_input_event up_out = { .kind = IM_INPUT_POINTER_UP, .device = IM_DEVICE_MOUSE, .pointer_id = 0,
                              .dev_x = 300 * IM_ONE, .dev_y = 200 * IM_ONE };
    im_input_result rc = im_input_route(&router, &up_out);
    check(rc.outcome == IM_INPUT_OUTCOME_CANCEL && router.click_count == 1u,
          "Press, leave, and release cancels click");

    /* 3. Press -> leave -> reenter -> release fires click */
    im_input_route(&router, &dn);
    im_input_route(&router, &mv_out);
    im_input_event mv_in = { .kind = IM_INPUT_POINTER_MOVE, .device = IM_DEVICE_MOUSE, .pointer_id = 0,
                             .dev_x = 60 * IM_ONE, .dev_y = 35 * IM_ONE };
    im_input_route(&router, &mv_in);
    check(im_input_is_pressed_inside(&router, 0), "Re-entering restores pressed-inside");
    im_input_result rr = im_input_route(&router, &up);
    check(rr.outcome == IM_INPUT_OUTCOME_CLICK && router.click_count == 2u,
          "Press, leave, re-enter, and release fires click");

    /* 4. Stolen capture cancels press without firing click */
    im_input_route(&router, &dn);
    im_input_event cancel = { .kind = IM_INPUT_POINTER_CANCEL, .device = IM_DEVICE_MOUSE, .pointer_id = 0 };
    im_input_result rcan = im_input_route(&router, &cancel);
    check(rcan.outcome == IM_INPUT_OUTCOME_CANCEL && im_input_captured_node(&router, 0) == NULL,
          "Stolen capture cancels press cleanly");
    im_input_result rpost = im_input_route(&router, &up);
    check(rpost.outcome == IM_INPUT_OUTCOME_NONE && router.click_count == 2u,
          "Subsequent release after cancel produces no click");

    /* 5. Two simultaneous touch contacts: cancelling contact 1 leaves contact 2 intact and clicking */
    im_input_event t1_dn = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 101,
                             .dev_x = 50 * IM_ONE, .dev_y = 35 * IM_ONE };
    im_input_event t2_dn = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 102,
                             .dev_x = 180 * IM_ONE, .dev_y = 35 * IM_ONE };
    im_input_route(&router, &t1_dn);
    im_input_route(&router, &t2_dn);
    check(im_input_captured_node(&router, 101) == b1 && im_input_captured_node(&router, 102) == b2,
          "Two touch contacts hold independent captures");
    im_input_event t1_can = { .kind = IM_INPUT_POINTER_CANCEL, .device = IM_DEVICE_TOUCH, .pointer_id = 101 };
    im_input_route(&router, &t1_can);
    check(im_input_captured_node(&router, 101) == NULL && im_input_captured_node(&router, 102) == b2,
          "Cancelling touch contact 1 leaves touch contact 2 intact");
    im_input_event t2_up = { .kind = IM_INPUT_POINTER_UP, .device = IM_DEVICE_TOUCH, .pointer_id = 102,
                             .dev_x = 180 * IM_ONE, .dev_y = 35 * IM_ONE };
    im_input_result rt2 = im_input_route(&router, &t2_up);
    check(rt2.outcome == IM_INPUT_OUTCOME_CLICK && router.last_clicked == b2 && router.click_count == 3u,
          "Touch contact 2 still clicks after contact 1 cancelled");

    /* 6. Bubbling order + handled stops propagation + wheel + text delivery */
    bubble_log blog = { .consume_at = b1, .tree = &tree };
    im_input_router_set_handler(&router, log_handler, &blog);
    im_input_event wh = { .kind = IM_INPUT_POINTER_WHEEL, .device = IM_DEVICE_MOUSE,
                          .dev_x = 50 * IM_ONE, .dev_y = 35 * IM_ONE, .wheel_dx = -120, .wheel_dy = 240 };
    im_input_result rwh = im_input_route(&router, &wh);
    check(rwh.handled && blog.count == 2u && blog.visited[0] == b1_inner && blog.visited[1] == b1 &&
          blog.wheel_dx == -120 && blog.wheel_dy == 240,
          "Wheel event bubbles child->parent and stops when handled by b1");

    /* 7. Automatic cleanup when a focused & captured subtree is detached inside an event handler */
    blog.count = 0;
    blog.consume_at = NULL;
    im_focus_set(&fm, b2, IM_FOCUS_KEYBOARD);
    im_input_event b2_dn = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_MOUSE, .pointer_id = 0,
                             .dev_x = 180 * IM_ONE, .dev_y = 35 * IM_ONE };
    im_input_route(&router, &b2_dn);
    check(im_input_captured_node(&router, 0) == b2 && im_focus_current(&fm) == b2, "b2 captured and focused");
    blog.detach_on_event = b2;
    im_input_event txt = { .kind = IM_INPUT_TEXT, .codepoint = 'Z' };
    im_input_route(&router, &txt);
    check(im_focus_current(&fm) == NULL && im_input_captured_node(&router, 0) == NULL,
          "Detaching node inside event handler automatically clears focus and capture");
    /* Subsequent release, text, and Tab are safe with zero dangling access */
    im_input_route(&router, &up);
    im_input_route(&router, &txt);
    im_node *after_tab = im_focus_move_tab(&fm, true);
    check(after_tab == b1, "Tab after detaching focused node cleanly focuses remaining b1");
    im_tree_destroy_subtree(&tree, b2);

    /* 8. Disabling focused node automatically clears focus and capture */
    im_node_set_enabled(b1, false);
    check(im_focus_current(&fm) == NULL, "Disabling focused node automatically clears focus");
    im_node_set_enabled(b1, true);

    im_input_router_destroy(&router);
    im_focus_destroy(&fm);
    im_tree_destroy(&tree);
    check(ac.live == 0, "Zero leaks in pointer/touch/bubbling tests");
}

static void test_tab_xyfocus_and_access_keys(void) {
    alloc_ctx ac = { 0 };
    im_tree tree;
    im_tree_init(&tree, make_alloc(&ac));
    im_node *root = im_tree_create_node(&tree, IM_ELEM_CANVAS, "root");
    root->absolute_rect = (im_rect){ 0, 0, 400 * IM_ONE, 300 * IM_ONE };
    tree.root = root;

    /* Conflicting insertion order vs TabIndex + tied indices + disabled + Once + Cycle containers */
    im_node *a = add_btn(&tree, root, "A", 10 * IM_ONE, 10 * IM_ONE, 80 * IM_ONE, 32 * IM_ONE);
    im_node *b = add_btn(&tree, root, "B", 110 * IM_ONE, 10 * IM_ONE, 80 * IM_ONE, 32 * IM_ONE);
    im_node *c = add_btn(&tree, root, "C", 210 * IM_ONE, 10 * IM_ONE, 80 * IM_ONE, 32 * IM_ONE);
    im_node *dis = add_btn(&tree, root, "DIS", 310 * IM_ONE, 10 * IM_ONE, 80 * IM_ONE, 32 * IM_ONE);
    im_node_set_tab_index(a, 20);
    im_node_set_tab_index(b, 5);
    im_node_set_tab_index(c, 5); /* tied with b -> b before c by tree order */
    im_node_set_enabled(dis, false);

    im_node *once_box = im_tree_create_node(&tree, IM_ELEM_STACK_PANEL, "once");
    im_node_set_tab_navigation(once_box, IM_TAB_NAV_ONCE);
    im_tree_append_child(&tree, root, once_box);
    im_node *o1 = add_btn(&tree, once_box, "O1", 10 * IM_ONE, 60 * IM_ONE, 80 * IM_ONE, 32 * IM_ONE);
    im_node *o2 = add_btn(&tree, once_box, "O2", 110 * IM_ONE, 60 * IM_ONE, 80 * IM_ONE, 32 * IM_ONE);
    im_node_set_tab_index(o1, 10);
    im_node_set_tab_index(o2, 11);

    im_focus_manager fm;
    im_input_router router;
    im_focus_init(&fm, &tree);
    im_input_router_init(&router, &tree, &fm, IM_ONE);

    /* Forward Tab order: B(5) -> C(5) -> O1(once,10) -> A(20) -> wrap to B(5) (DIS and O2 skipped!) */
    check(im_focus_move_tab(&fm, true) == b, "Tab 1 -> B (TabIndex 5, first)");
    check(im_focus_move_tab(&fm, true) == c, "Tab 2 -> C (TabIndex 5, tie broken by tree order)");
    check(im_focus_move_tab(&fm, true) == o1, "Tab 3 -> O1 (Once container forward entry)");
    check(im_focus_move_tab(&fm, true) == a, "Tab 4 -> A (Once container exits without visiting O2)");
    check(im_focus_move_tab(&fm, true) == b, "Tab 5 -> wraps to B (DIS skipped)");
    /* Reverse Shift+Tab: B -> A -> O2 (Once container backward entry!) -> C -> B */
    check(im_focus_move_tab(&fm, false) == a, "Shift+Tab -> A");
    check(im_focus_move_tab(&fm, false) == o2, "Shift+Tab -> O2 (Once container backward entry)");
    check(im_focus_move_tab(&fm, false) == c, "Shift+Tab -> C");
    check(im_focus_move_tab(&fm, false) == b, "Shift+Tab -> B");

    /* Cycle container traps Tab inside itself */
    im_node *cyc = im_tree_create_node(&tree, IM_ELEM_STACK_PANEL, "cycle");
    im_node_set_tab_navigation(cyc, IM_TAB_NAV_CYCLE);
    im_tree_append_child(&tree, root, cyc);
    im_node *c1 = add_btn(&tree, cyc, "C1", 10 * IM_ONE, 120 * IM_ONE, 80 * IM_ONE, 32 * IM_ONE);
    im_node *c2 = add_btn(&tree, cyc, "C2", 110 * IM_ONE, 120 * IM_ONE, 80 * IM_ONE, 32 * IM_ONE);
    im_focus_set(&fm, c1, IM_FOCUS_KEYBOARD);
    check(im_focus_move_tab(&fm, true) == c2, "Cycle container: C1 -> C2");
    check(im_focus_move_tab(&fm, true) == c1, "Cycle container: C2 wraps back to C1");

    /* XYFocus: disabled by default (Auto -> arrow moves nothing) */
    im_focus_set(&fm, a, IM_FOCUS_KEYBOARD);
    check(im_focus_move_direction(&fm, IM_FOCUS_DIR_RIGHT) == NULL,
          "XYFocus Auto defaults to disabled for keyboard arrows");

    /* Enable XYFocus on root -> Right: A -> B -> C; Down from B -> O2; RTL reverses Left/Right */
    im_node_set_xy_focus_navigation(root, IM_XY_FOCUS_ENABLED);
    check(im_focus_move_direction(&fm, IM_FOCUS_DIR_RIGHT) == b, "XYFocus Right: A -> B");
    check(im_focus_move_direction(&fm, IM_FOCUS_DIR_RIGHT) == c, "XYFocus Right: B -> C");
    check(im_focus_move_direction(&fm, IM_FOCUS_DIR_LEFT) == b, "XYFocus Left: C -> B");
    check(im_focus_move_direction(&fm, IM_FOCUS_DIR_DOWN) == o2, "XYFocus Down: B -> O2");

    /* RTL mirroring on root reverses Left/Right */
    im_node_set_flow_direction(root, IM_FLOW_RTL);
    im_focus_set(&fm, b, IM_FOCUS_KEYBOARD);
    check(im_focus_move_direction(&fm, IM_FOCUS_DIR_LEFT) == c, "RTL XYFocus Left moves right to C");
    im_node_set_flow_direction(root, IM_FLOW_LTR);

    /* Access keys: single-char Alt+S, multi-char Alt-mode "OP", ordinary typing untouched, Alt+F4 unhandled */
    im_node_set_access_key(a, "S");
    im_node_set_access_key(c, "OP");
    im_focus_set(&fm, b, IM_FOCUS_KEYBOARD);

    bubble_log tlog = { .tree = &tree };
    im_input_router_set_handler(&router, log_handler, &tlog);
    im_input_event plain_s = { .kind = IM_INPUT_TEXT, .codepoint = 's' };
    im_input_route(&router, &plain_s);
    check(im_focus_current(&fm) == b && tlog.text_count == 1u && tlog.text_cps[0] == 's',
          "Ordinary typing 's' goes to focused control and does NOT trigger AccessKey");

    im_input_event alt_s = { .kind = IM_INPUT_KEY_DOWN, .key = 'S', .codepoint = 'S', .mods = IM_INPUT_MOD_ALT };
    im_input_result ras = im_input_route(&router, &alt_s);
    check(ras.outcome == IM_INPUT_OUTCOME_ACCESS_KEY && im_focus_current(&fm) == a && a->focus_state == IM_FOCUS_KEYBOARD,
          "Alt+S activates single-char AccessKey with keyboard focus");

    im_input_event alt_f4 = { .kind = IM_INPUT_KEY_DOWN, .key = 0x73 /* VK_F4 */, .mods = IM_INPUT_MOD_ALT };
    im_input_result rf4 = im_input_route(&router, &alt_f4);
    check(!rf4.handled, "Unhandled Alt+F4 stays unhandled so Windows closes window");

    /* Multi-char Alt mode: standalone Alt press+release enters mode -> 'o' buffers -> 'p' activates C */
    im_input_event alt_dn = { .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_MENU, .mods = IM_INPUT_MOD_ALT };
    im_input_event alt_up = { .kind = IM_INPUT_KEY_UP, .key = IM_VK_MENU };
    im_input_route(&router, &alt_dn);
    im_input_route(&router, &alt_up);
    check(fm.access_key_mode, "Alt release enters access-key mode");
    im_input_event ch_o = { .kind = IM_INPUT_TEXT, .codepoint = 'o' };
    im_input_event ch_p = { .kind = IM_INPUT_TEXT, .codepoint = 'p' };
    im_input_result ro = im_input_route(&router, &ch_o);
    check(ro.target == NULL && fm.access_key_mode, "Prefix 'o' buffers in access-key mode");
    im_input_result rp = im_input_route(&router, &ch_p);
    check(rp.target == c && im_focus_current(&fm) == c && !fm.access_key_mode,
          "Multi-char AccessKey 'OP' activates C and exits mode");

    im_input_router_destroy(&router);
    im_focus_destroy(&fm);
    im_tree_destroy(&tree);
    check(ac.live == 0, "Zero leaks in focus/XYFocus/AccessKey tests");
}

static uint32_t g_fb[160 * 64];

static void test_two_ring_focus_visual(void) {
    alloc_ctx ac = { 0 };
    im_tree tree;
    im_tree_init(&tree, make_alloc(&ac));
    im_node *root = im_tree_create_node(&tree, IM_ELEM_CANVAS, "root");
    root->absolute_rect = (im_rect){ 0, 0, 160 * IM_ONE, 64 * IM_ONE };
    tree.root = root;
    im_node *btn = add_btn(&tree, root, "btn", 20 * IM_ONE, 16 * IM_ONE, 120 * IM_ONE, 32 * IM_ONE);
    im_focus_manager fm;
    im_focus_init(&fm, &tree);

    im_surface surf = { g_fb, 160, 64, 160, { .theme = IM_DARK }, IM_ONE, NULL, NULL, NULL, false };

    /* 1. Unfocused, Pointer focus, Programmatic focus, and use_system_focus_visuals=false draw ZERO pixels */
    for (int i = 0; i < 160 * 64; i++) g_fb[i] = 0x00202020u;
    check(!im_input_draw_focus_visual(&surf, btn), "Unfocused button draws no focus visual");
    im_focus_set(&fm, btn, IM_FOCUS_POINTER);
    check(!im_input_draw_focus_visual(&surf, btn), "Pointer-focused button draws no focus visual");
    im_focus_set(&fm, btn, IM_FOCUS_PROGRAMMATIC);
    check(!im_input_draw_focus_visual(&surf, btn), "Programmatic-focused button draws no focus visual");
    im_focus_set(&fm, btn, IM_FOCUS_KEYBOARD);
    im_node_set_use_system_focus_visuals(btn, false);
    check(!im_input_draw_focus_visual(&surf, btn), "use_system_focus_visuals=false draws no focus visual");
    im_node_set_use_system_focus_visuals(btn, true);

    /* 2. Keyboard focus draws BOTH distinct rings in Dark theme:
       btn rect = [20..140) x [16..48), margin = -3 => outer ring [17..143) x [13..51),
       primary (outer, white) thickness 2 => y=13,14; secondary (inner, black) thickness 1 => y=15 */
    for (int i = 0; i < 160 * 64; i++) g_fb[i] = 0x00202020u;
    check(im_input_draw_focus_visual(&surf, btn), "Keyboard-focused button draws focus visual");
    uint32_t outer_px = g_fb[13 * 160 + 80] & 0x00FFFFFFu;
    uint32_t inner_px = g_fb[15 * 160 + 80] & 0x00FFFFFFu;
    uint32_t bg_px = g_fb[5 * 160 + 80] & 0x00FFFFFFu;
    check(outer_px == 0x00FFFFFFu, "Dark outer ring pixel at y=13 is white (FocusStrokeColorOuterBrush)");
    check(inner_px != outer_px && inner_px != bg_px, "Dark inner ring pixel at y=15 differs from outer ring and background");
    check((inner_px & 0xFFu) < 0x20u, "Dark inner ring pixel at y=15 is dark (FocusStrokeColorInnerBrush)");

    /* 3. Light theme reverses outer (dark) vs inner (white) */
    surf.palette.theme = IM_LIGHT;
    for (int i = 0; i < 160 * 64; i++) g_fb[i] = 0x00F3F3F3u;
    check(im_input_draw_focus_visual(&surf, btn), "Light keyboard focus visual draws");
    uint32_t l_outer = g_fb[13 * 160 + 80] & 0x00FFFFFFu;
    uint32_t l_inner = g_fb[15 * 160 + 80] & 0x00FFFFFFu;
    check((l_outer & 0xFFu) < 0x40u, "Light outer ring is dark");
    check((l_inner & 0xFFu) > 0xD0u, "Light inner ring is bright");

    /* 4. Square zero-radius corners remain square (pixel at corner (17,13) is lit!) */
    surf.palette.theme = IM_DARK;
    im_node_set_corner_radius(btn, (im_radii){ 0, 0, 0, 0 });
    for (int i = 0; i < 160 * 64; i++) g_fb[i] = 0x00202020u;
    check(im_input_draw_focus_visual(&surf, btn), "Square-corner focus visual draws");
    check((g_fb[13 * 160 + 17] & 0x00FFFFFFu) == 0x00FFFFFFu,
          "Square zero-radius control preserves sharp outer focus corner at (17,13)");

    /* 5. Focus move records dirty bounds covering old node A's outer ring so repaint erases it */
    tree.pending_damage_count = 0;
    im_focus_set(&fm, NULL, IM_FOCUS_UNFOCUSED);
    check(tree.pending_damage_count >= 1u && tree.pending_damage[0].left == 17 * IM_ONE &&
          tree.pending_damage[0].top == 13 * IM_ONE,
          "Clearing focus queues outer focus ring bounds in tree pending_damage");

    im_focus_destroy(&fm);
    im_tree_destroy(&tree);
    check(ac.live == 0, "Zero leaks in two-ring focus visual tests");
}

static bool str_eq(const char *a, const char *b) {
    while (*a && *b) { if (*a != *b) return false; a++; b++; }
    return *a == *b;
}

static int parse_args(char argv_buf[4][256]) {
    const wchar_t *cmd = GetCommandLineW();
    int argc = 0;
    while (*cmd && argc < 4) {
        while (*cmd == L' ' || *cmd == L'\t') ++cmd;
        if (!*cmd) break;
        bool q = (*cmd == L'"');
        if (q) ++cmd;
        int wn = 0;
        while (*cmd && wn < 255) {
            if (q && *cmd == L'"') { ++cmd; break; }
            if (!q && (*cmd == L' ' || *cmd == L'\t')) break;
            argv_buf[argc][wn++] = (char)(*cmd & 0x7Fu);
            ++cmd;
        }
        argv_buf[argc][wn] = '\0';
        argc++;
    }
    return argc;
}

static int render_focus_case(const char *theme_name, const char *out_path) {
    alloc_ctx ac = { 0 };
    im_tree tree;
    im_tree_init(&tree, make_alloc(&ac));
    im_node *root = im_tree_create_node(&tree, IM_ELEM_CANVAS, "root");
    root->absolute_rect = (im_rect){ 0, 0, 160 * IM_ONE, 64 * IM_ONE };
    tree.root = root;
    im_node *btn = add_btn(&tree, root, "btn", 20 * IM_ONE, 16 * IM_ONE, 120 * IM_ONE, 32 * IM_ONE);
    im_focus_manager fm;
    im_focus_init(&fm, &tree);
    im_focus_set(&fm, btn, IM_FOCUS_KEYBOARD);

    bool is_light = str_eq(theme_name, "light");
    uint32_t bg = is_light ? 0x00F3F3F3u : 0x00202020u;
    for (int i = 0; i < 160 * 64; i++) g_fb[i] = bg;
    im_surface surf = { g_fb, 160, 64, 160, { .theme = is_light ? IM_LIGHT : IM_DARK }, IM_ONE, NULL, NULL, NULL, false };
    im_draw_button(&surf, btn->absolute_rect, IM_BUTTON, IM_REST);
    im_input_draw_focus_visual(&surf, btn);

    /* Convert 0x00RRGGBB to BGRA bytes (opaque alpha 0xFF) matching reference BGRA files. */
    uint8_t bgra[160 * 64 * 4];
    for (int i = 0; i < 160 * 64; i++) {
        uint32_t c = g_fb[i];
        bgra[i * 4 + 0] = (uint8_t)(c & 0xFFu);
        bgra[i * 4 + 1] = (uint8_t)((c >> 8) & 0xFFu);
        bgra[i * 4 + 2] = (uint8_t)((c >> 16) & 0xFFu);
        bgra[i * 4 + 3] = 0xFFu;
    }
    bool ok = (im_write(out_path, bgra, sizeof(bgra), true, "focus") == IM_OK);
    im_focus_destroy(&fm);
    im_tree_destroy(&tree);
    return ok ? 0 : 2;
}

/* CLI mode for live WinUI 3 oracle comparison: prints the exact SDK Tab sequence for the matched
   Once/Cycle/Collapsed/Empty scene so tests/test_live.py compares WinUI directly against SDK. */
static int run_tab_order_cli(const char *scene) {
    alloc_ctx ac = { 0 };
    im_tree tree;
    im_tree_init(&tree, make_alloc(&ac));
    im_node *root = im_tree_create_node(&tree, IM_ELEM_STACK_PANEL, "root");
    root->absolute_rect = (im_rect){ 0, 0, 360 * IM_ONE, 220 * IM_ONE };
    tree.root = root;

    im_focus_manager fm;
    im_focus_init(&fm, &tree);

    if (str_eq(scene, "main")) {
        im_node *a = add_btn(&tree, root, "A", 0, 0, 80 * IM_ONE, 32 * IM_ONE);
        im_node *b = add_btn(&tree, root, "B", 0, 36 * IM_ONE, 80 * IM_ONE, 32 * IM_ONE);
        im_node *c = add_btn(&tree, root, "C", 0, 72 * IM_ONE, 80 * IM_ONE, 32 * IM_ONE);
        im_node *dis = add_btn(&tree, root, "DIS", 0, 108 * IM_ONE, 80 * IM_ONE, 32 * IM_ONE);
        im_node *col = add_btn(&tree, root, "COL", 0, 144 * IM_ONE, 80 * IM_ONE, 32 * IM_ONE);
        im_node_set_tab_index(a, 20);
        im_node_set_tab_index(b, 5);
        im_node_set_tab_index(c, 5);
        im_node_set_enabled(dis, false);
        im_node_set_visibility(col, IM_VIS_COLLAPSED);

        bool dirs[6] = { true, true, true, true, false, false };
        for (int i = 0; i < 6; i++) {
            im_node *n = im_focus_move_tab(&fm, dirs[i]);
            print_str(n && n->name ? n->name : "NONE");
            print_str("\n");
        }
    } else if (str_eq(scene, "once")) {
        (void)add_btn(&tree, root, "X", 0, 0, 80 * IM_ONE, 32 * IM_ONE);
        im_node *once_box = im_tree_create_node(&tree, IM_ELEM_STACK_PANEL, "OnceBox");
        im_node_set_tab_navigation(once_box, IM_TAB_NAV_ONCE);
        im_tree_append_child(&tree, root, once_box);
        (void)add_btn(&tree, once_box, "O1", 0, 36 * IM_ONE, 80 * IM_ONE, 32 * IM_ONE);
        (void)add_btn(&tree, once_box, "O2", 84 * IM_ONE, 36 * IM_ONE, 80 * IM_ONE, 32 * IM_ONE);
        (void)add_btn(&tree, root, "Y", 0, 72 * IM_ONE, 80 * IM_ONE, 32 * IM_ONE);

        bool dirs[5] = { true, true, true, false, false };
        for (int i = 0; i < 5; i++) {
            im_node *n = im_focus_move_tab(&fm, dirs[i]);
            print_str(n && n->name ? n->name : "NONE");
            print_str("\n");
        }
    } else if (str_eq(scene, "cycle")) {
        im_node *cyc = im_tree_create_node(&tree, IM_ELEM_STACK_PANEL, "CycleBox");
        im_node_set_tab_navigation(cyc, IM_TAB_NAV_CYCLE);
        im_tree_append_child(&tree, root, cyc);
        im_node *c1 = add_btn(&tree, cyc, "C1", 0, 0, 80 * IM_ONE, 32 * IM_ONE);
        (void)add_btn(&tree, cyc, "C2", 84 * IM_ONE, 0, 80 * IM_ONE, 32 * IM_ONE);
        (void)add_btn(&tree, root, "OUT", 0, 40 * IM_ONE, 80 * IM_ONE, 32 * IM_ONE);
        im_focus_set(&fm, c1, IM_FOCUS_KEYBOARD);
        for (int i = 0; i < 3; i++) {
            im_node *n = im_focus_move_tab(&fm, true);
            print_str(n && n->name ? n->name : "NONE");
            print_str("\n");
        }
    } else if (str_eq(scene, "empty")) {
        im_node *dis = add_btn(&tree, root, "DIS", 0, 0, 80 * IM_ONE, 32 * IM_ONE);
        im_node_set_enabled(dis, false);
        im_node *n = im_focus_move_tab(&fm, true);
        print_str(n && n->name ? n->name : "NONE");
        print_str("\n");
    }

    im_focus_destroy(&fm);
    im_tree_destroy(&tree);
    return 0;
}

typedef struct r1_obs_ctx {
    int destroy_count;
} r1_obs_ctx;

static void r1_count_destroy(im_tree *tree, im_node *node, im_tree_obs_kind kind, IM_CONTEXT void *ctx) {
    (void)tree;
    (void)node;
    r1_obs_ctx *c = (r1_obs_ctx *)ctx;
    if (kind == IM_TREE_OBS_DESTROY) c->destroy_count++;
}

typedef struct r1_dispatch_ctx {
    im_tree *tree;
    im_node *destroy_on_down;
    im_node *collapse_on_up;
    bool consume_up;
    int visits;
    bool saw_null_orig;
    int text_count;
    uint32_t last_text_cp;
    im_fixed root_lx;
    im_fixed root_ly;
    im_node *root_node;
} r1_dispatch_ctx;

static bool r1_handler(im_routed_event *ev, IM_CONTEXT void *ctx) {
    r1_dispatch_ctx *c = (r1_dispatch_ctx *)ctx;
    c->visits++;
    if (ev->original_target == NULL) c->saw_null_orig = true;
    if (ev->current_target == c->root_node) {
        c->root_lx = ev->local_x;
        c->root_ly = ev->local_y;
    }
    if (ev->input.kind == IM_INPUT_POINTER_DOWN && c->destroy_on_down && ev->current_target == c->destroy_on_down) {
        im_node *victim = c->destroy_on_down;
        c->destroy_on_down = NULL;
        im_tree_destroy_subtree(c->tree, victim);
        return false;
    }
    if (ev->input.kind == IM_INPUT_POINTER_UP && c->collapse_on_up && ev->current_target == c->collapse_on_up) {
        im_node_set_visibility(c->collapse_on_up, IM_VIS_COLLAPSED);
        return false;
    }
    if (ev->input.kind == IM_INPUT_POINTER_UP && c->consume_up) {
        ev->handled = true;
        return true;
    }
    if (ev->input.kind == IM_INPUT_TEXT) {
        c->text_count++;
        c->last_text_cp = ev->input.codepoint;
        return true;
    }
    return false;
}

static uint32_t g_fb_full[160 * 64];
static uint32_t g_fb_dirty[160 * 64];
static uint32_t g_fb_scratch[160 * 64];

static void paint_focus_scene(uint32_t *fb, im_node *btn, bool is_light, im_fixed scale, const im_irect *clip) {
    uint32_t bg = is_light ? 0x00F3F3F3u : 0x00202020u;
    uint32_t *dst = clip ? g_fb_scratch : fb;
    for (int i = 0; i < 160 * 64; i++) dst[i] = bg;
    im_surface surf = { dst, 160, 64, 160, { .theme = is_light ? IM_LIGHT : IM_DARK }, scale, NULL, NULL, NULL, false };
    if (btn && im_node_is_effectively_visible(btn)) {
        im_rect drawn = btn->absolute_rect;
        if (btn->has_render_transform) {
            im_rect tb;
            if (im_node_transformed_logical_bounds(btn, &tb)) drawn = tb;
        }
        im_rect scaled_r = {
            (im_fixed)(((int64_t)drawn.left * scale) >> 16),
            (im_fixed)(((int64_t)drawn.top * scale) >> 16),
            (im_fixed)(((int64_t)drawn.right * scale) >> 16),
            (im_fixed)(((int64_t)drawn.bottom * scale) >> 16)
        };
        im_draw_button(&surf, scaled_r, IM_BUTTON, IM_REST);
        im_input_draw_focus_visual(&surf, btn);
    }
    if (clip) {
        int x0 = clip->left < 0 ? 0 : clip->left;
        int y0 = clip->top < 0 ? 0 : clip->top;
        int x1 = clip->right > 160 ? 160 : clip->right;
        int y1 = clip->bottom > 64 ? 64 : clip->bottom;
        for (int y = y0; y < y1; y++) {
            for (int x = x0; x < x1; x++) fb[y * 160 + x] = dst[y * 160 + x];
        }
    }
}

static void on_focus_enable_turkic(im_node *old_n, im_node *new_n, im_focus_state st, IM_CONTEXT void *ctx) {
    (void)old_n; (void)new_n; (void)st;
    im_focus_manager *fm = (im_focus_manager *)ctx;
    if (fm) im_focus_set_turkic_casing(fm, true);
}

static void test_round1_regressions(void) {
    /* 1. Poisoned stack-local im_tree must initialize observer_count=0 cleanly. */
    alloc_ctx ac = { 0 };
    im_tree tree;
    uint8_t *raw_tree = (uint8_t *)&tree;
    for (size_t i = 0; i < sizeof(tree); i++) raw_tree[i] = 0xA5u;
    check(im_tree_init(&tree, make_alloc(&ac)) && tree.observer_count == 0u,
          "R1-1: im_tree_init zeroes observer_count on poisoned stack memory");

    im_node *root = im_tree_create_node(&tree, IM_ELEM_CANVAS, "root");
    root->absolute_rect = (im_rect){ 0, 0, 400 * IM_ONE, 300 * IM_ONE };
    tree.root = root;

    /* 2. Single IM_TREE_OBS_DESTROY per im_tree_destroy_subtree (P3-1) + detached focusability (P3-4). */
    r1_obs_ctx oc = { 0 };
    check(im_tree_add_observer(&tree, r1_count_destroy, &oc), "R1: add destroy counter observer");
    im_node *det = im_tree_create_node(&tree, IM_ELEM_BUTTON, "det");
    check(!im_focus_is_focusable(det), "R1-P3-4: detached node is not focusable");
    im_tree_destroy_subtree(&tree, det);
    check(oc.destroy_count == 1, "R1-P3-1: im_tree_destroy_subtree notifies DESTROY exactly once");
    im_tree_remove_observer(&tree, r1_count_destroy, &oc);

    /* 3. Disabled overlay must NOT block enabled control underneath (#5). */
    im_node *under = add_btn(&tree, root, "under", 20 * IM_ONE, 20 * IM_ONE, 100 * IM_ONE, 32 * IM_ONE);
    im_node *over = add_btn(&tree, root, "over", 20 * IM_ONE, 20 * IM_ONE, 100 * IM_ONE, 32 * IM_ONE);
    im_node_set_enabled(over, false);
    im_node *hit_u = im_input_hit_test(root, IM_ONE, 50 * IM_ONE, 35 * IM_ONE, NULL, NULL);
    check(hit_u == under, "R1-5: disabled overlay lets hit-test reach enabled sibling underneath");

    /* 4. Handled PointerUp and collapsed-during-PointerUp both cancel click (#4). */
    im_focus_manager fm;
    im_input_router router;
    im_focus_init(&fm, &tree);
    im_input_router_init(&router, &tree, &fm, IM_ONE);
    r1_dispatch_ctx dc = { .tree = &tree, .root_node = root, .consume_up = true };
    im_input_router_set_handler(&router, r1_handler, &dc);

    im_input_event dn = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_MOUSE, .pointer_id = 0,
                          .dev_x = 50 * IM_ONE, .dev_y = 35 * IM_ONE };
    im_input_event up = { .kind = IM_INPUT_POINTER_UP, .device = IM_DEVICE_MOUSE, .pointer_id = 0,
                          .dev_x = 50 * IM_ONE, .dev_y = 35 * IM_ONE };
    im_input_route(&router, &dn);
    im_input_result r_up = im_input_route(&router, &up);
    check(r_up.outcome == IM_INPUT_OUTCOME_CANCEL && router.click_count == 0u,
          "R1-4a: handled PointerUp cancels click and does not increment click_count");
    check(dc.root_lx == 50 * IM_ONE && dc.root_ly == 35 * IM_ONE,
          "R1-P3-3: bubbled ancestor receives its own local coordinates");

    dc.consume_up = false;
    dc.collapse_on_up = under;
    im_input_route(&router, &dn);
    r_up = im_input_route(&router, &up);
    check(r_up.outcome == IM_INPUT_OUTCOME_CANCEL && router.click_count == 0u,
          "R1-4b: collapsing control during PointerUp cancels click");
    im_node_set_visibility(under, IM_VIS_VISIBLE);
    dc.collapse_on_up = NULL;

    /* 5. Ancestor is_hit_test_visible=false clears descendant capture (#12). */
    im_node *panel = im_tree_create_node(&tree, IM_ELEM_CANVAS, "panel");
    panel->absolute_rect = (im_rect){ 0, 0, 200 * IM_ONE, 100 * IM_ONE };
    im_tree_append_child(&tree, root, panel);
    im_node *child = add_btn(&tree, panel, "child", 10 * IM_ONE, 60 * IM_ONE, 80 * IM_ONE, 32 * IM_ONE);
    im_input_event dn2 = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_MOUSE, .pointer_id = 0,
                           .dev_x = 30 * IM_ONE, .dev_y = 75 * IM_ONE };
    im_input_route(&router, &dn2);
    check(im_input_captured_node(&router, 0) == child, "R1-12: child captured before ancestor hides hit-test");
    im_node_set_hit_test_visible(panel, false);
    check(im_input_captured_node(&router, 0) == NULL, "R1-12: ancestor is_hit_test_visible=false clears descendant capture");
    im_node_set_hit_test_visible(panel, true);

    /* 6. Handler destroying target during bubble_event must not UAF (#3) and clears last_clicked (#2). */
    im_input_event up2 = { .kind = IM_INPUT_POINTER_UP, .device = IM_DEVICE_MOUSE, .pointer_id = 0,
                           .dev_x = 30 * IM_ONE, .dev_y = 75 * IM_ONE };
    im_input_route(&router, &dn2);
    im_input_route(&router, &up2);
    check(router.last_clicked == child, "R1-2: last_clicked set before destroy");
    dc.destroy_on_down = child;
    dc.saw_null_orig = false;
    im_input_route(&router, &dn2);
    check(dc.saw_null_orig && router.last_clicked == NULL,
          "R1-2/3: destroying target during dispatch nulls original_target and clears last_clicked without UAF");

    /* 7. Alt+S chord followed by Alt release + typing 'x' delivers 'x' as text, not access-key mode (#9). */
    im_node_set_access_key(under, "S");
    im_node *loc_btn = add_btn(&tree, root, "loc", 150 * IM_ONE, 60 * IM_ONE, 80 * IM_ONE, 32 * IM_ONE);
    im_node_set_access_key(loc_btn, "\xC3\x89"); /* UTF-8 'É' */
    im_input_event alt_dn = { .kind = IM_INPUT_KEY_DOWN, .key = IM_VK_MENU, .mods = IM_INPUT_MOD_ALT };
    im_input_event alt_s  = { .kind = IM_INPUT_KEY_DOWN, .key = 'S', .codepoint = 'S', .mods = IM_INPUT_MOD_ALT };
    im_input_event alt_up = { .kind = IM_INPUT_KEY_UP, .key = IM_VK_MENU, .mods = 0 };
    im_input_event txt_x  = { .kind = IM_INPUT_TEXT, .codepoint = 'x' };
    im_input_route(&router, &alt_dn);
    im_input_result r_as = im_input_route(&router, &alt_s);
    check(r_as.outcome == IM_INPUT_OUTCOME_ACCESS_KEY && r_as.target == under, "R1-9: Alt+S activates S");
    im_input_route(&router, &alt_up);
    check(!fm.access_key_mode, "R1-9: Alt release after Alt+S chord does not toggle access-key mode");
    dc.text_count = 0;
    im_input_route(&router, &txt_x);
    check(dc.text_count == 1 && dc.last_text_cp == 'x', "R1-9: ordinary 'x' after Alt+S reaches focused control");

    /* 8. Localized UTF-8 access key 'É' typed via 'é' (U+00E9) in standalone Alt mode (#17). */
    im_input_route(&router, &alt_dn);
    im_input_route(&router, &alt_up);
    check(fm.access_key_mode, "R1-17: standalone Alt enters access-key mode");
    im_input_event txt_e = { .kind = IM_INPUT_TEXT, .codepoint = 0xE9u };
    im_input_result r_loc = im_input_route(&router, &txt_e);
    check(r_loc.outcome == IM_INPUT_OUTCOME_ACCESS_KEY && r_loc.target == loc_btn,
          "R1-17: localized UTF-8 access key 'É' matches typed 'é' (U+00E9)");

    /* 9. Tree destroy BEFORE focus/router destroy must not UAF (#2). */
    im_focus_set(&fm, under, IM_FOCUS_KEYBOARD);
    im_tree_destroy(&tree);
    check(fm.focused == NULL && router.hovered == NULL && router.last_clicked == NULL,
          "R1-2: im_tree_destroy notifies observers and clears focus/router pointers before freeing");
    im_input_router_destroy(&router);
    im_focus_destroy(&fm);
    check(ac.live == 0, "R1-2: zero leaks when tree destroyed before focus/router");

    /* 10. Wide tree (600 buttons, lowest TabIndex at index 599) + deep tree (160 levels) (#7, P3-2). */
    im_tree wt;
    im_tree_init(&wt, make_alloc(&ac));
    im_node *wroot = im_tree_create_node(&wt, IM_ELEM_CANVAS, "wroot");
    wt.root = wroot;
    im_node *last_btn = NULL;
    for (int i = 0; i < 600; i++) {
        im_node *b = add_btn(&wt, wroot, "wb", 0, 0, 10 * IM_ONE, 10 * IM_ONE);
        im_node_set_tab_index(b, 1000 - i);
        last_btn = b;
    }
    im_focus_manager wfm;
    im_focus_init(&wfm, &wt);
    check(im_focus_move_tab(&wfm, true) == last_btn,
          "R1-7: 600-control wide tree visits 600th control with lowest TabIndex first (no 512 cap)");
    im_focus_destroy(&wfm);
    im_tree_destroy(&wt);

    im_tree dt;
    im_tree_init(&dt, make_alloc(&ac));
    im_node *droot = im_tree_create_node(&dt, IM_ELEM_CANVAS, "droot");
    dt.root = droot;
    im_node *dcur = droot;
    for (int i = 0; i < 160; i++) {
        im_node *n = im_tree_create_node(&dt, IM_ELEM_CANVAS, "d");
        im_tree_append_child(&dt, dcur, n);
        dcur = n;
    }
    im_node *dleaf = add_btn(&dt, dcur, "dleaf", 0, 0, 20 * IM_ONE, 20 * IM_ONE);
    im_focus_manager dfm;
    im_input_router dr;
    im_focus_init(&dfm, &dt);
    im_input_router_init(&dr, &dt, &dfm, IM_ONE);
    check(im_focus_move_tab(&dfm, true) == dleaf, "R1-7: 160-deep tree Tab traversal succeeds with O(1) stack");
    r1_dispatch_ctx ddc = { .tree = &dt, .root_node = droot };
    im_input_router_set_handler(&dr, r1_handler, &ddc);
    im_input_event dk = { .kind = IM_INPUT_KEY_DOWN, .key = 'A' };
    im_input_route(&dr, &dk);
    check(ddc.visits == 162, "R1-P3-2: bubbling depth > 128 reaches root without truncation");
    im_input_router_destroy(&dr);
    im_focus_destroy(&dfm);
    im_tree_destroy(&dt);

    /* 11. Multi-frame dirty-rect erasure for focus visual (transform, margin shrink, use_system_focus_visuals=false)
           + right-only primary thickness + 150% scale (#10, #11). */
    im_tree ft;
    im_tree_init(&ft, make_alloc(&ac));
    im_node *froot = im_tree_create_node(&ft, IM_ELEM_CANVAS, "froot");
    froot->absolute_rect = (im_rect){ 0, 0, 160 * IM_ONE, 64 * IM_ONE };
    ft.root = froot;
    im_node *fbtn = add_btn(&ft, froot, "fbtn", 20 * IM_ONE, 16 * IM_ONE, 100 * IM_ONE, 32 * IM_ONE);
    im_focus_manager ffm;
    im_focus_init(&ffm, &ft);
    im_focus_set(&ffm, fbtn, IM_FOCUS_KEYBOARD);

    im_dirty_list dl;
    im_dirty_init(&dl, 160, 64);
    im_dirty_collect_tree(&dl, &ft, froot, IM_ONE);
    paint_focus_scene(g_fb_full, fbtn, false, IM_ONE, NULL);
    paint_focus_scene(g_fb_dirty, fbtn, false, IM_ONE, NULL);

    /* Translate focused button via RenderTransform -> dirty redraw must equal full redraw byte-for-byte. */
    im_transform tr = im_transform_translate(12 * IM_ONE, 0);
    im_node_set_render_transform(fbtn, &tr, 0, 0);
    im_dirty_clear(&dl);
    im_dirty_collect_tree(&dl, &ft, froot, IM_ONE);
    paint_focus_scene(g_fb_full, fbtn, false, IM_ONE, NULL);
    for (uint32_t i = 0; i < dl.count; i++) paint_focus_scene(g_fb_dirty, fbtn, false, IM_ONE, &dl.rects[i]);
    bool match_tr = true;
    for (int i = 0; i < 160 * 64; i++) if (g_fb_full[i] != g_fb_dirty[i]) { match_tr = false; break; }
    check(match_tr, "R1-10a: dirty-rect redraw after RenderTransform on focused button matches full redraw byte-for-byte");

    /* Disable use_system_focus_visuals -> dirty redraw erases outer ring cleanly. */
    im_node_set_use_system_focus_visuals(fbtn, false);
    im_dirty_clear(&dl);
    im_dirty_collect_tree(&dl, &ft, froot, IM_ONE);
    paint_focus_scene(g_fb_full, fbtn, false, IM_ONE, NULL);
    for (uint32_t i = 0; i < dl.count; i++) paint_focus_scene(g_fb_dirty, fbtn, false, IM_ONE, &dl.rects[i]);
    bool match_off = true;
    for (int i = 0; i < 160 * 64; i++) if (g_fb_full[i] != g_fb_dirty[i]) { match_off = false; break; }
    check(match_off, "R1-10b: dirty-rect redraw after disabling system focus visuals erases outer ring byte-for-byte");

    /* Right-only primary thickness draws on right edge instead of disappearing (#11) and preserves rounded corners (R2-5). */
    im_node_clear_render_transform(fbtn);
    im_node_set_use_system_focus_visuals(fbtn, true);
    im_node_set_focus_visual_thickness(fbtn, (im_thickness){ 0, 0, 2 * IM_ONE, 0 }, (im_thickness){ 0, 0, 0, 0 });
    paint_focus_scene(g_fb_full, fbtn, false, IM_ONE, NULL);
    /* Right edge of focus visual is at x = 120 + 3 = 123, so x=121,122 at y=32 should be white primary stroke. */
    check(g_fb_full[32 * 160 + 122] == 0x00FFFFFFu, "R1-11: right-only primary focus visual thickness renders on right edge");
    /* Rounded top-right corner of outer box at (122, 13) stays background because outer radius is nonzero! */
    check((g_fb_full[13 * 160 + 122] & 0x00FFFFFFu) == 0x00202020u,
          "R2-5: rounded button with right-only focus thickness preserves rounded outer corner");

    /* Visual-state collapse (im_node_set_state_visibility) clears focus and queues old ring damage (R2-2). */
    im_node_set_focus_visual_thickness(fbtn, (im_thickness){ 2 * IM_ONE, 2 * IM_ONE, 2 * IM_ONE, 2 * IM_ONE },
                                       (im_thickness){ IM_ONE, IM_ONE, IM_ONE, IM_ONE });
    im_focus_set(&ffm, fbtn, IM_FOCUS_KEYBOARD);
    im_node_set_state_visibility(fbtn, true, IM_VIS_COLLAPSED);
    check(im_focus_current(&ffm) == NULL, "R2-2: visual-state collapse clears focus via tree observer");
    im_node_set_state_visibility(fbtn, false, IM_VIS_VISIBLE);

    /* Greek 'Σ' (U+03A3), Polish 'Ł' (U+0141), Russian 'Ё' (U+0401), Ukrainian 'Ґ' (U+0490),
       Turkish 'İ' (U+0130), and 6-unit cap on 'ABCDEFG' (R2-7, R3-6/7, R4-6). */
    im_node_set_access_key(fbtn, "\xCE\xA3");
    im_focus_set_access_key_mode(&ffm, true);
    check(im_focus_feed_access_key(&ffm, 0x03C3u) == fbtn, "R2-7: Greek 'Σ' access key matches typed 'σ'");
    im_node_set_access_key(fbtn, "\xC5\x81"); /* Ł */
    im_focus_set_access_key_mode(&ffm, true);
    check(im_focus_feed_access_key(&ffm, 0x0142u) == fbtn, "R3-6: Polish 'Ł' access key matches typed 'ł'");
    im_node_set_access_key(fbtn, "\xD0\x81"); /* Ё */
    im_focus_set_access_key_mode(&ffm, true);
    check(im_focus_feed_access_key(&ffm, 0x0451u) == fbtn, "R3-6: Russian 'Ё' access key matches typed 'ё'");
    im_node_set_access_key(fbtn, "\xD2\x90"); /* Ґ */
    im_focus_set_access_key_mode(&ffm, true);
    check(im_focus_feed_access_key(&ffm, 0x0491u) == fbtn, "R4-6: Ukrainian 'Ґ' access key matches typed 'ґ'");
    im_node_set_access_key(fbtn, "\xC4\xB0"); /* İ */
    im_focus_set_access_key_mode(&ffm, true);
    check(im_focus_feed_access_key(&ffm, 'i') == fbtn, "R4-6: Turkish 'İ' access key matches typed 'i'");
    im_node_set_access_key(fbtn, "ABCDEFG");
    check(str_eq(fbtn->access_key, "ABCDEF"), "R3-7: AccessKey caps at WinUI 6 UTF-16 code units");

    /* Contrast theme + 150%/200%/300% scale: verify both FocusStrokeColorOuterBrush and InnerBrush pixels
       render AND verify real surface clip prevents any pixel from leaking outside the clip rect (R4-7). */
    im_focus_set(&ffm, fbtn, IM_FOCUS_KEYBOARD);
    im_fixed scales[3] = { IM_ONE + IM_ONE / 2, 2 * IM_ONE, 3 * IM_ONE };
    for (int si = 0; si < 3; si++) {
        for (int i = 0; i < 160 * 64; i++) g_fb_full[i] = 0x00112233u;
        im_surface sc_surf = { g_fb_full, 160, 64, 160, { 0 }, scales[si], NULL, NULL, NULL, false };
        im_palette_init_contrast(&sc_surf.palette, IM_CONTRAST_AQUATIC, 0xFF0078D4u);
        uint32_t exp_outer = im_brush_over(&sc_surf.palette, IM_BRUSH_FocusStrokeColorOuterBrush, 0, IM_ONE, scales[si]) & 0x00FFFFFFu;
        uint32_t exp_inner = im_brush_over(&sc_surf.palette, IM_BRUSH_FocusStrokeColorInnerBrush, 0, IM_ONE, scales[si]) & 0x00FFFFFFu;
        bool drew = im_input_draw_focus_visual(&sc_surf, fbtn);
        int outer_hits = 0, inner_hits = 0;
        for (int i = 0; i < 160 * 64; i++) {
            uint32_t px = g_fb_full[i] & 0x00FFFFFFu;
            if (px == exp_outer) outer_hits++;
            if (px == exp_inner) inner_hits++;
        }
        check(drew && outer_hits > 20 && inner_hits > 10,
              "R4-7: Contrast focus visual renders both exact outer and inner theme ring colors at 150-300% scale");
    }

    /* Real surface clip check: clip via im_layer_ctx to [0..60) x [0..64) and verify ZERO pixels written at x >= 60 (R4-7). */
    for (int i = 0; i < 160 * 64; i++) g_fb_full[i] = 0x00112233u;
    im_surface clip_surf = { g_fb_full, 160, 64, 160, { .theme = IM_DARK }, IM_ONE, NULL, NULL, NULL, false };
    im_layer_ctx lctx;
    im_layer_init(&lctx, &clip_surf, make_alloc(&ac), 0);
    im_layer_push_clip_rect(&lctx, (im_rect){ 0, 0, 60 * IM_ONE, 64 * IM_ONE });
    im_input_draw_focus_visual(&clip_surf, fbtn);
    im_layer_pop(&lctx);
    im_layer_destroy(&lctx);
    int leaked_outside = 0, drawn_inside = 0;
    for (int y = 0; y < 64; y++) {
        for (int x = 0; x < 160; x++) {
            if ((g_fb_full[y * 160 + x] & 0x00FFFFFFu) != 0x00112233u) {
                if (x >= 60) leaked_outside++;
                else drawn_inside++;
            }
        }
    }
    check(drawn_inside > 20 && leaked_outside == 0,
          "R4-7: real im_layer_ctx clip prevents focus visual from writing any pixel outside clip");

    /* Layout movement (absolute_rect change) dirty-rect erasure of exterior focus ring (R3-8). */
    fbtn->absolute_rect = (im_rect){ 20 * IM_ONE, 16 * IM_ONE, 100 * IM_ONE, 48 * IM_ONE };
    im_dirty_clear(&dl);
    im_dirty_collect_tree(&dl, &ft, froot, IM_ONE);
    paint_focus_scene(g_fb_full, fbtn, false, IM_ONE, NULL);
    paint_focus_scene(g_fb_dirty, fbtn, false, IM_ONE, NULL);
    fbtn->absolute_rect = (im_rect){ 40 * IM_ONE, 16 * IM_ONE, 120 * IM_ONE, 48 * IM_ONE };
    im_dirty_clear(&dl);
    im_dirty_collect_tree(&dl, &ft, froot, IM_ONE);
    paint_focus_scene(g_fb_full, fbtn, false, IM_ONE, NULL);
    for (uint32_t i = 0; i < dl.count; i++) paint_focus_scene(g_fb_dirty, fbtn, false, IM_ONE, &dl.rects[i]);
    bool match_move = true;
    for (int i = 0; i < 160 * 64; i++) if (g_fb_full[i] != g_fb_dirty[i]) { match_move = false; break; }
    check(match_move, "R3-8: dirty-rect redraw after layout movement erases old exterior focus ring byte-for-byte");

    /* Two-button A-to-B focus-transfer dirty-rect repaint: A's ring disappears and B's ring appears byte-for-byte (R5-10). */
    fbtn->absolute_rect = (im_rect){ 10 * IM_ONE, 16 * IM_ONE, 65 * IM_ONE, 48 * IM_ONE };
    im_node *fbtn2 = add_btn(&ft, froot, "fbtn2", 85 * IM_ONE, 16 * IM_ONE, 65 * IM_ONE, 32 * IM_ONE);
    im_focus_set(&ffm, fbtn, IM_FOCUS_KEYBOARD);
    im_dirty_clear(&dl);
    im_dirty_collect_tree(&dl, &ft, froot, IM_ONE);
    for (int i = 0; i < 160 * 64; i++) { g_fb_full[i] = 0x00202020u; g_fb_dirty[i] = 0x00202020u; }
    {
        im_surface s1 = { g_fb_full, 160, 64, 160, { .theme = IM_DARK }, IM_ONE, NULL, NULL, NULL, false };
        im_draw_button(&s1, fbtn->absolute_rect, IM_BUTTON, IM_REST);
        im_draw_button(&s1, fbtn2->absolute_rect, IM_BUTTON, IM_REST);
        im_input_draw_focus_visual(&s1, fbtn);
        im_input_draw_focus_visual(&s1, fbtn2);
        for (int i = 0; i < 160 * 64; i++) g_fb_dirty[i] = g_fb_full[i];
    }
    /* Before transfer: A has both outer (white) and inner (dark) rings at x=35, y=13/15; B has background at x=115, y=13. */
    check((g_fb_full[13 * 160 + 35] & 0x00FFFFFFu) == 0x00FFFFFFu &&
          (g_fb_full[15 * 160 + 35] & 0x000000FFu) < 0x20u &&
          (g_fb_full[13 * 160 + 115] & 0x00FFFFFFu) == 0x00202020u,
          "C-3: before Tab, A displays both focus rings and B is unfocused");
    check(im_focus_move_tab(&ffm, true) == fbtn2, "R5-10: Tab transfers focus from A to B");
    im_dirty_clear(&dl);
    im_dirty_collect_tree(&dl, &ft, froot, IM_ONE);
    {
        for (int i = 0; i < 160 * 64; i++) g_fb_full[i] = 0x00202020u;
        im_surface s2 = { g_fb_full, 160, 64, 160, { .theme = IM_DARK }, IM_ONE, NULL, NULL, NULL, false };
        im_draw_button(&s2, fbtn->absolute_rect, IM_BUTTON, IM_REST);
        im_draw_button(&s2, fbtn2->absolute_rect, IM_BUTTON, IM_REST);
        im_input_draw_focus_visual(&s2, fbtn);
        im_input_draw_focus_visual(&s2, fbtn2);
    }
    for (uint32_t di = 0; di < dl.count; di++) {
        im_irect r = dl.rects[di];
        im_surface sd = { g_fb_dirty, 160, 64, 160, { .theme = IM_DARK }, IM_ONE, NULL, NULL, NULL, false };
        im_layer_ctx dctx;
        im_layer_init(&dctx, &sd, make_alloc(&ac), 0);
        im_layer_push_clip_rect(&dctx, (im_rect){ r.left * IM_ONE, r.top * IM_ONE, r.right * IM_ONE, r.bottom * IM_ONE });
        for (int y = r.top; y < r.bottom; y++) {
            for (int x = r.left; x < r.right; x++) g_fb_dirty[y * 160 + x] = 0x00202020u;
        }
        im_draw_button(&sd, fbtn->absolute_rect, IM_BUTTON, IM_REST);
        im_draw_button(&sd, fbtn2->absolute_rect, IM_BUTTON, IM_REST);
        im_input_draw_focus_visual(&sd, fbtn);
        im_input_draw_focus_visual(&sd, fbtn2);
        im_layer_pop(&dctx);
        im_layer_destroy(&dctx);
    }
    /* After transfer: A's ring pixels restored to background, B has both outer and inner rings, and dirty == full. */
    check((g_fb_dirty[13 * 160 + 35] & 0x00FFFFFFu) == 0x00202020u &&
          (g_fb_dirty[15 * 160 + 35] & 0x00FFFFFFu) == 0x00202020u &&
          (g_fb_dirty[13 * 160 + 115] & 0x00FFFFFFu) == 0x00FFFFFFu &&
          (g_fb_dirty[15 * 160 + 115] & 0x000000FFu) < 0x20u,
          "C-3: after Tab, A's focus rings are erased to background and B shows both outer and inner rings");
    bool match_ab = true;
    for (int i = 0; i < 160 * 64; i++) if (g_fb_full[i] != g_fb_dirty[i]) { match_ab = false; break; }
    check(match_ab, "R5-10: A-to-B focus transfer dirty repaint erases A's ring and draws B's ring byte-for-byte");

    /* XYFocus strategy choice: uneven grid where Projection picks aligned farther button and Distance picks nearer offset button (C-2). */
    im_tree xt;
    im_tree_init(&xt, make_alloc(&ac));
    im_node *xroot = im_tree_create_node(&xt, IM_ELEM_CANVAS, "xroot");
    im_node_set_xy_focus_navigation(xroot, IM_XY_FOCUS_ENABLED);
    xt.root = xroot;
    im_node *xsrc = add_btn(&xt, xroot, "xsrc", 0, 100 * IM_ONE, 40 * IM_ONE, 32 * IM_ONE);
    im_node *xnear_off = add_btn(&xt, xroot, "xnear", 50 * IM_ONE, 150 * IM_ONE, 40 * IM_ONE, 32 * IM_ONE); /* gap 10, dy 50 */
    im_node *xfar_algn = add_btn(&xt, xroot, "xfar", 200 * IM_ONE, 100 * IM_ONE, 40 * IM_ONE, 32 * IM_ONE); /* gap 160, 100% shadow */
    im_focus_manager xfm;
    im_focus_init(&xfm, &xt);
    im_node_set_xy_focus_strategy(xroot, IM_XY_STRATEGY_PROJECTION);
    im_focus_set(&xfm, xsrc, IM_FOCUS_KEYBOARD);
    check(im_focus_move_direction(&xfm, IM_FOCUS_DIR_RIGHT) == xfar_algn,
          "C-2: XYFocus Projection strategy chooses shadow-aligned candidate");
    im_node_set_xy_focus_strategy(xroot, IM_XY_STRATEGY_DISTANCE);
    im_focus_set(&xfm, xsrc, IM_FOCUS_KEYBOARD);
    check(im_focus_move_direction(&xfm, IM_FOCUS_DIR_RIGHT) == xnear_off,
          "C-2: XYFocus Distance strategy chooses nearest Euclidean candidate");
    im_focus_destroy(&xfm);
    im_tree_destroy(&xt);

    /* Greek tonic vowel 'Ά' (U+0386) matches typed 'ά' (U+03AC) (R5-8). */
    im_node_set_access_key(fbtn, "\xCE\x86");
    im_focus_set_access_key_mode(&ffm, true);
    check(im_focus_feed_access_key(&ffm, 0x03ACu) == fbtn, "R5-8: Greek tonic 'Ά' matches typed 'ά'");

    /* Reconciliation 1 class regression: every scalar Unicode 16 simple case folding moves (Vietnamese Ạ, Armenian,
       Georgian Mtavruli, Cherokee, Deseret and every other pair), set as the access key, is activated by typing the
       scalar it folds to, and the reverse. A hand-written range list missed pairs five times. */
    {
        uint32_t pairs = 0u, misses = 0u, first_miss = 0u;
        for (uint32_t cp = 1u; cp <= 0x10FFFFu; cp++) {
            if (cp >= 0xD800u && cp <= 0xDFFFu) continue;
            uint32_t folded = cp;
            size_t n = 0;
            if (im_unicode_casefold(IM_CASEFOLD_SIMPLE, &cp, 1u, &folded, 1u, &n) != IM_UNICODE_OK || n != 1u ||
                folded == cp) continue;
            for (int dir = 0; dir < 2; dir++) {
                uint32_t key = dir ? folded : cp, typed = dir ? cp : folded;
                char utf8[5] = {0};
                if (key < 0x80u) utf8[0] = (char)key;
                else if (key < 0x800u) { utf8[0] = (char)(0xC0u | (key >> 6)); utf8[1] = (char)(0x80u | (key & 0x3Fu)); }
                else if (key < 0x10000u) {
                    utf8[0] = (char)(0xE0u | (key >> 12)); utf8[1] = (char)(0x80u | ((key >> 6) & 0x3Fu));
                    utf8[2] = (char)(0x80u | (key & 0x3Fu));
                } else {
                    utf8[0] = (char)(0xF0u | (key >> 18)); utf8[1] = (char)(0x80u | ((key >> 12) & 0x3Fu));
                    utf8[2] = (char)(0x80u | ((key >> 6) & 0x3Fu)); utf8[3] = (char)(0x80u | (key & 0x3Fu));
                }
                im_node_set_access_key(fbtn, utf8);
                im_focus_set_access_key_mode(&ffm, true);
                pairs++;
                if (im_focus_feed_access_key(&ffm, typed) != fbtn) {
                    if (!misses) first_miss = cp;
                    misses++;
                }
                im_focus_set_access_key_mode(&ffm, false);
            }
        }
        if (misses) { print_str("first missed case pair at U+"); print_i64((int64_t)first_miss); print_str("\n"); }
        check(pairs > 2800u && misses == 0u, "R1-2: every Unicode simple case-folding pair activates its access key");
        im_node_set_access_key(fbtn, "\xE1\xBA\xA0"); /* Vietnamese Ạ U+1EA0 */
        im_focus_set_access_key_mode(&ffm, true);
        check(im_focus_feed_access_key(&ffm, 0x1EA1u) == fbtn, "R1-2: Vietnamese 'Ạ' matches typed 'ạ'");

        /* Reconciliation 2-1 & 3-1..3: im_focus_init resets turkic_casefold, Turkish locale distinguishes I/ı from İ/i
           even when 'I' precedes 'İ' in tree order, AND Turkic mode preserves other simple pairs like ẞ/ß. */
        im_node *tr_i = add_btn(&ft, froot, "tr_i", 10 * IM_ONE, 70 * IM_ONE, 40 * IM_ONE, 20 * IM_ONE);
        im_node *tr_idot = add_btn(&ft, froot, "tr_idot", 60 * IM_ONE, 70 * IM_ONE, 40 * IM_ONE, 20 * IM_ONE);
        im_node *de_sz = add_btn(&ft, froot, "de_sz", 110 * IM_ONE, 70 * IM_ONE, 40 * IM_ONE, 20 * IM_ONE);
        im_node_set_access_key(tr_i, "I");
        im_node_set_access_key(tr_idot, "\xC4\xB0"); /* İ U+0130 */
        im_node_set_access_key(de_sz, "\xE1\xBA\x9E"); /* ẞ U+1E9E */

        /* R3-1: reinitializing a dirty im_focus_manager resets turkic_casefold to false (default 'i' picks first 'I'). */
        im_focus_manager dirty_fm;
        dirty_fm.turkic_casefold = true;
        check(im_focus_init(&dirty_fm, &ft) && !dirty_fm.turkic_casefold,
              "R3-1: im_focus_init initializes turkic_casefold to false");
        im_focus_set_access_key_mode(&dirty_fm, true);
        check(im_focus_feed_access_key(&dirty_fm, 'i') == tr_i,
              "R3-1: default focus manager folds 'I' to 'i' and picks earlier 'I'");
        im_focus_destroy(&dirty_fm);

        im_focus_set_turkic_casing(&ffm, true);
        im_focus_set_access_key_mode(&ffm, true);
        check(im_focus_feed_access_key(&ffm, 'i') == tr_idot, "R2-1: Turkish 'i' activates 'İ', not earlier 'I'");
        im_focus_set_access_key_mode(&ffm, true);
        check(im_focus_feed_access_key(&ffm, 0x0131u) == tr_i, "R2-1: Turkish dotless 'ı' activates 'I', not 'İ'");
        im_focus_set_access_key_mode(&ffm, true);
        check(im_focus_feed_access_key(&ffm, 0x00DFu) == de_sz, "R3-3: Turkish casing still matches simple pair 'ẞ'/'ß'");
        im_focus_set_turkic_casing(&ffm, false);
        im_focus_set_access_key_mode(&ffm, true);
        check(im_focus_feed_access_key(&ffm, 'i') == tr_i, "R3-1: turning Turkish casing off restores default 'I' match");

        /* R4-2: on_focus_changed calling im_focus_set_turkic_casing during im_input_route is NOT overwritten. */
        {
            im_input_router tr_router;
            im_input_router_init(&tr_router, &ft, &ffm, IM_ONE);
            ffm.on_focus_changed = on_focus_enable_turkic;
            ffm.on_focus_ctx = &ffm;

            im_focus_set_turkic_casing(&ffm, false);
            im_focus_set(&ffm, NULL, IM_FOCUS_UNFOCUSED);
            im_focus_set_turkic_casing(&ffm, false);
            im_input_event chord = { .kind = IM_INPUT_TEXT, .codepoint = 'i', .mods = IM_INPUT_MOD_ALT };
            im_input_result r1 = im_input_route(&tr_router, &chord);
            check(r1.outcome == IM_INPUT_OUTCOME_ACCESS_KEY && r1.target == tr_i && ffm.turkic_casefold,
                  "R4-2: direct Alt chord preserves turkic_casefold set by on_focus_changed");

            im_focus_set_turkic_casing(&ffm, false);
            im_focus_set(&ffm, NULL, IM_FOCUS_UNFOCUSED);
            im_focus_set_turkic_casing(&ffm, false);
            im_focus_set_access_key_mode(&ffm, true);
            im_input_event mode_ev = { .kind = IM_INPUT_TEXT, .codepoint = 'i', .mods = 0u };
            im_input_result r2 = im_input_route(&tr_router, &mode_ev);
            check(r2.outcome == IM_INPUT_OUTCOME_ACCESS_KEY && r2.target == tr_i && ffm.turkic_casefold,
                  "R4-2: Alt access-key mode preserves turkic_casefold set by on_focus_changed");

            ffm.on_focus_changed = NULL;
            ffm.on_focus_ctx = NULL;
            im_focus_set_turkic_casing(&ffm, false);
            im_input_router_destroy(&tr_router);
        }
    }

    im_focus_destroy(&ffm);
    im_tree_destroy(&ft);
    check(ac.live == 0, "R1: zero leaks across all Round 1+2 regressions");
}

int im_main(void) {
    char argv[4][256];
    int argc = parse_args(argv);
    if (argc >= 4 && str_eq(argv[1], "--render-focus")) {
        return render_focus_case(argv[2], argv[3]);
    }
    if (argc >= 3 && str_eq(argv[1], "--tab-order")) {
        return run_tab_order_cli(argv[2]);
    }
    test_pointer_capture_click_touch_and_bubbling();
    test_tab_xyfocus_and_access_keys();
    test_two_ring_focus_visual();
    test_round1_regressions();
    if (g_fails == 0) {
        print_str("test_input_focus: ALL PASSED\n");
        return 0;
    }
    print_str("test_input_focus: FAILED count=");
    print_i64(g_fails);
    print_str("\n");
    return 1;
}
