/* Portable self-test suite for D05 T01 s4: commands, accelerators, access keys, lists, view models, selection. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef IM_HOST_TEST
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#else
#include <impossible/base.h>
#include <windows.h>
#endif

#include "accelerator.h"
#include "access_key.h"
#include "command.h"
#include "icon.h"
#include "list.h"
#include "list_view_model.h"
#include "selection_model.h"
#include "strings/commands.h"
#include "tree.h"

#ifdef IM_HOST_TEST
static void test_print(const char *s) { fputs(s, stdout); }
static void *raw_alloc(size_t n) { return malloc(n ? n : 1u); }
static void raw_free(void *p) { free(p); }
#else
static void test_print(const char *s) { im_print(s); }
static void *raw_alloc(size_t n) { return im_alloc(n ? n : 1u); }
static void raw_free(void *p) { im_free(p); }
#endif

static bool str_eq(const char *a, const char *b) {
    if (!a || !b) return a == b;
    while (*a && *b) {
        if (*a != *b) return false;
        a++;
        b++;
    }
    return *a == *b;
}

/* Tracking allocator with optional deterministic OOM injection. */
typedef struct track_alloc_ctx {
    uint64_t live_allocs;
    uint64_t total_allocs;
    int64_t fail_after; /* < 0: never fail; 0: fail next alloc; > 0: countdown */
} track_alloc_ctx;

static void *track_alloc_fn(void *ctx, size_t n) {
    track_alloc_ctx *t = (track_alloc_ctx *)ctx;
    if (t->fail_after == 0) return NULL;
    if (t->fail_after > 0) t->fail_after--;
    void *p = raw_alloc(n);
    if (p) {
        t->live_allocs++;
        t->total_allocs++;
    }
    return p;
}

static void track_free_fn(void *ctx, void *p, size_t size) {
    (void)size;
    track_alloc_ctx *t = (track_alloc_ctx *)ctx;
    if (!p) return;
    if (t->live_allocs > 0u) t->live_allocs--;
    raw_free(p);
}

static void *track_realloc_fn(void *ctx, void *p, size_t old_size, size_t new_size) {
    track_alloc_ctx *t = (track_alloc_ctx *)ctx;
    if (new_size == 0u) {
        if (p) track_free_fn(ctx, p, old_size);
        return NULL;
    }
    if (t->fail_after == 0) return NULL;
    if (t->fail_after > 0) t->fail_after--;
    void *np = raw_alloc(new_size);
    if (!np) return NULL;
    if (p) {
        size_t copy_n = old_size < new_size ? old_size : new_size;
        uint8_t *d = (uint8_t *)np;
        const uint8_t *s = (const uint8_t *)p;
        for (size_t i = 0u; i < copy_n; i++) d[i] = s[i];
        raw_free(p);
    } else {
        t->live_allocs++;
    }
    t->total_allocs++;
    return np;
}

static im_allocator make_track_alloc(track_alloc_ctx *ctx) {
    ctx->live_allocs = 0u;
    ctx->total_allocs = 0u;
    ctx->fail_after = -1;
    im_allocator a;
    a.alloc = track_alloc_fn;
    a.realloc = track_realloc_fn;
    a.free = track_free_fn;
    a.ctx = ctx;
    return a;
}

static uint32_t g_rng = 0x13579BDFu;
static uint32_t rng_next(void) {
    uint32_t x = g_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rng = x;
    return x;
}

#define CHECK(cond, msg)                                  \
    do {                                                  \
        if (!(cond)) {                                    \
            test_print("FAIL: " msg "\n");                \
            return false;                                 \
        }                                                 \
    } while (0)

/* -------------------------------------------------------------------------
 * 1. im_command + StandardUICommandKind
 * ------------------------------------------------------------------------- */

typedef struct cmd_obs_log {
    uint32_t calls;
    uint32_t last_flags;
    uint32_t all_flags;
    uint32_t self_id;
    bool remove_self;
    bool add_new_on_call;
    bool destroy_cmd_on_call;
    uint32_t added_id;
} cmd_obs_log;

static void cmd_obs_cb(im_command *cmd, uint32_t flags, void *ctx);

static void cmd_obs_extra_cb(im_command *cmd, uint32_t flags, void *ctx) {
    (void)cmd;
    (void)flags;
    uint32_t *cnt = (uint32_t *)ctx;
    (*cnt)++;
}

static uint32_t g_extra_obs_calls = 0u;

static void cmd_obs_cb(im_command *cmd, uint32_t flags, void *ctx) {
    cmd_obs_log *log = (cmd_obs_log *)ctx;
    log->calls++;
    log->last_flags = flags;
    log->all_flags |= flags;
    if (log->remove_self && log->self_id != 0u) {
        log->remove_self = false;
        (void)im_command_remove_observer(cmd, log->self_id);
    }
    if (log->add_new_on_call) {
        log->add_new_on_call = false;
        log->added_id = im_command_add_observer(cmd, cmd_obs_extra_cb, &g_extra_obs_calls);
    }
    if (log->destroy_cmd_on_call) {
        log->destroy_cmd_on_call = false;
        im_command_destroy(cmd);
    }
}

typedef struct cmd_exec_state {
    bool allow;
    uint32_t exec_count;
    void *last_param;
} cmd_exec_state;

static bool cmd_can_exec_cb(const im_command *cmd, void *param, void *ctx) {
    (void)cmd;
    (void)param;
    return ((cmd_exec_state *)ctx)->allow;
}

static void cmd_exec_cb(im_command *cmd, void *param, void *ctx) {
    (void)cmd;
    cmd_exec_state *st = (cmd_exec_state *)ctx;
    st->exec_count++;
    st->last_param = param;
}

static bool test_commands(void) {
    track_alloc_ctx tc;
    im_allocator alloc = make_track_alloc(&tc);

    /* All 17 StandardUICommandKind entries + invalid kind refusal. */
    for (int k = 0; k < (int)IM_STD_CMD_COUNT; k++) {
        im_command c;
        CHECK(im_command_init_standard(&c, alloc, (im_standard_command_kind)k), "init_standard valid");
        CHECK(c.standard_kind == (im_standard_command_kind)k, "standard_kind stored");
        if (k == IM_STD_CMD_NONE) {
            CHECK(c.label[0] == '\0' && c.icon == IM_ICON_NONE && c.key_count == 0u, "std None empty");
        } else {
            CHECK(c.label[0] != '\0', "std label non-empty");
            CHECK(c.description[0] != '\0', "std desc non-empty");
            CHECK(c.icon != IM_ICON_NONE, "std icon from Impossible Symbols");
            CHECK(c.access_key[0] != '\0', "std access key non-empty");
        }
        im_command_destroy(&c);
    }
    {
        im_command bad;
        CHECK(!im_command_init_standard(&bad, alloc, IM_STD_CMD_COUNT), "refuse IM_STD_CMD_COUNT");
        CHECK(!im_command_init_standard(&bad, alloc, (im_standard_command_kind)999), "refuse out-of-range kind");
        CHECK(!im_command_init_standard(NULL, alloc, IM_STD_CMD_COPY), "refuse NULL cmd");
    }

    /* Spot-check WinUI StandardUICommand keys and icons. */
    {
        im_command cut, copy, paste, sel_all, del, undo, redo, save, open_c, close_c, fwd, back;
        CHECK(im_command_init_standard(&cut, alloc, IM_STD_CMD_CUT), "std cut");
        CHECK(cut.key_count == 1u && cut.keys[0].key == 'X' && cut.keys[0].modifiers == IM_INPUT_MOD_CTRL, "cut Ctrl+X");
        CHECK(cut.icon == IM_ICON_CUT, "cut icon");

        CHECK(im_command_init_standard(&copy, alloc, IM_STD_CMD_COPY), "std copy");
        CHECK(copy.key_count == 1u && copy.keys[0].key == 'C' && copy.keys[0].modifiers == IM_INPUT_MOD_CTRL, "copy Ctrl+C");
        CHECK(copy.icon == IM_ICON_COPY, "copy icon");

        CHECK(im_command_init_standard(&paste, alloc, IM_STD_CMD_PASTE), "std paste");
        CHECK(paste.key_count == 1u && paste.keys[0].key == 'V' && paste.keys[0].modifiers == IM_INPUT_MOD_CTRL, "paste Ctrl+V");

        CHECK(im_command_init_standard(&sel_all, alloc, IM_STD_CMD_SELECT_ALL), "std select all");
        CHECK(sel_all.key_count == 1u && sel_all.keys[0].key == 'A' && sel_all.keys[0].modifiers == IM_INPUT_MOD_CTRL, "select all Ctrl+A");

        CHECK(im_command_init_standard(&del, alloc, IM_STD_CMD_DELETE), "std delete");
        CHECK(del.key_count == 1u && del.keys[0].key == 0x2Eu && del.keys[0].modifiers == 0u, "delete VK_DELETE");

        CHECK(im_command_init_standard(&undo, alloc, IM_STD_CMD_UNDO), "std undo");
        CHECK(undo.key_count == 1u && undo.keys[0].key == 'Z' && undo.keys[0].modifiers == IM_INPUT_MOD_CTRL, "undo Ctrl+Z");

        CHECK(im_command_init_standard(&redo, alloc, IM_STD_CMD_REDO), "std redo");
        CHECK(redo.key_count == 1u && redo.keys[0].key == 'Y' && redo.keys[0].modifiers == IM_INPUT_MOD_CTRL, "redo Ctrl+Y");

        CHECK(im_command_init_standard(&save, alloc, IM_STD_CMD_SAVE), "std save");
        CHECK(save.key_count == 1u && save.keys[0].key == 'S' && save.keys[0].modifiers == IM_INPUT_MOD_CTRL, "save Ctrl+S");

        CHECK(im_command_init_standard(&open_c, alloc, IM_STD_CMD_OPEN), "std open");
        CHECK(open_c.key_count == 1u && open_c.keys[0].key == 'O' && open_c.keys[0].modifiers == IM_INPUT_MOD_CTRL, "open Ctrl+O");

        CHECK(im_command_init_standard(&close_c, alloc, IM_STD_CMD_CLOSE), "std close");
        CHECK(close_c.key_count == 1u && close_c.keys[0].key == 'W' && close_c.keys[0].modifiers == IM_INPUT_MOD_CTRL, "close Ctrl+W");

        CHECK(im_command_init_standard(&fwd, alloc, IM_STD_CMD_FORWARD), "std forward");
        CHECK(fwd.key_count == 0u && fwd.icon == IM_ICON_FORWARD, "fwd has no default accelerator in WinUI");

        CHECK(im_command_init_standard(&back, alloc, IM_STD_CMD_BACKWARD), "std backward");
        CHECK(back.key_count == 0u && back.icon == IM_ICON_BACK, "back has no default accelerator in WinUI");

        /* Enum integer values must match WinUI StandardUICommandKind 1:1. */
        CHECK((int)IM_STD_CMD_SHARE == 6 && (int)IM_STD_CMD_SAVE == 7 && (int)IM_STD_CMD_OPEN == 8 &&
              (int)IM_STD_CMD_CLOSE == 9 && (int)IM_STD_CMD_PAUSE == 10 && (int)IM_STD_CMD_PLAY == 11 &&
              (int)IM_STD_CMD_STOP == 12 && (int)IM_STD_CMD_FORWARD == 13 && (int)IM_STD_CMD_BACKWARD == 14 &&
              (int)IM_STD_CMD_UNDO == 15 && (int)IM_STD_CMD_REDO == 16, "StandardUICommandKind values match WinUI");

        im_command_destroy(&cut);
        im_command_destroy(&copy);
        im_command_destroy(&paste);
        im_command_destroy(&sel_all);
        im_command_destroy(&del);
        im_command_destroy(&undo);
        im_command_destroy(&redo);
        im_command_destroy(&save);
        im_command_destroy(&open_c);
        im_command_destroy(&close_c);
        im_command_destroy(&fwd);
        im_command_destroy(&back);
    }

    /* Multi-observer propagation, execute/can_execute refusal, re-entrancy, deferred destroy. */
    im_command cmd;
    im_command_init(&cmd, alloc);
    cmd_obs_log obs_btn = {0}, obs_menu = {0};
    obs_btn.self_id = im_command_add_observer(&cmd, cmd_obs_cb, &obs_btn);
    obs_menu.self_id = im_command_add_observer(&cmd, cmd_obs_cb, &obs_menu);
    CHECK(obs_btn.self_id != 0u && obs_menu.self_id != 0u, "add two observers");

    CHECK(im_command_set_label(&cmd, "Save As"), "set label");
    CHECK(obs_btn.calls == 1u && obs_menu.calls == 1u, "both observers notified");
    CHECK(obs_btn.last_flags == IM_CMD_CHANGED_LABEL, "label flag");
    /* No-op set emits zero notifications. */
    CHECK(im_command_set_label(&cmd, "Save As"), "no-op label");
    CHECK(obs_btn.calls == 1u, "no-op label zero notify");

    CHECK(im_command_set_icon(&cmd, IM_ICON_SAVE), "set icon");
    im_command_set_checkable(&cmd, true);
    im_command_set_checked(&cmd, true);
    CHECK(obs_btn.calls == 3u && (obs_btn.last_flags & IM_CMD_CHANGED_CHECKED), "checked propagated");
    CHECK(obs_menu.calls == 3u && cmd.checked, "checked on menu observer");

    cmd_exec_state ex = { .allow = false, .exec_count = 0u, .last_param = NULL };
    int payload = 42;
    im_command_set_handlers(&cmd, cmd_exec_cb, &ex, cmd_can_exec_cb, &ex);
    CHECK(!im_command_can_execute(&cmd, &payload), "predicate false -> cannot execute");
    CHECK(!im_command_execute(&cmd, &payload), "execute refused when predicate false");
    CHECK(ex.exec_count == 0u, "exec_count still 0");

    ex.allow = true;
    im_command_notify_can_execute_changed(&cmd);
    CHECK(obs_btn.last_flags == IM_CMD_CHANGED_CAN_EXECUTE, "can_execute_changed flag");
    CHECK(im_command_can_execute(&cmd, &payload), "predicate true -> can execute");
    CHECK(im_command_execute(&cmd, &payload), "execute succeeds");
    CHECK(ex.exec_count == 1u && ex.last_param == &payload, "exact once with param");

    im_command_set_enabled(&cmd, false);
    CHECK(!im_command_can_execute(&cmd, &payload), "disabled -> cannot execute");
    CHECK(!im_command_execute(&cmd, &payload), "disabled -> execute refused");
    CHECK(ex.exec_count == 1u, "disabled did not invoke");

    /* Re-entrancy: obs_btn removes self AND adds new observer during dispatch (new observer skipped this turn). */
    g_extra_obs_calls = 0u;
    obs_btn.remove_self = true;
    obs_btn.add_new_on_call = true;
    im_command_set_enabled(&cmd, true);
    CHECK(g_extra_obs_calls == 0u, "observer added during dispatch skipped for current event");
    CHECK(obs_btn.added_id != 0u, "new observer added");
    uint32_t btn_before = obs_btn.calls;
    im_command_set_checked(&cmd, false);
    CHECK(obs_btn.calls == btn_before, "removed observer not called again");
    CHECK(g_extra_obs_calls == 1u, "newly added observer called on next event");

    /* Deferred destroy during dispatch. */
    obs_menu.destroy_cmd_on_call = true;
    im_command_set_label(&cmd, "Closing");
    CHECK(tc.live_allocs == 0u, "command zero leaks after deferred destroy");

    /* OOM on add_observer leaves state unchanged. */
    im_command oom_cmd;
    im_command_init(&oom_cmd, alloc);
    tc.fail_after = 0;
    CHECK(im_command_add_observer(&oom_cmd, cmd_obs_cb, &obs_btn) == 0u, "OOM add_observer returns 0");
    tc.fail_after = -1;
    im_command_destroy(&oom_cmd);
    CHECK(tc.live_allocs == 0u, "command OOM zero leaks");
    return true;
}

/* -------------------------------------------------------------------------
 * 2. im_accelerator_table (200+ presses, scope precedence, fallthrough, detach)
 * ------------------------------------------------------------------------- */

typedef struct accel_log {
    uint32_t hits;
    uint32_t last_id;
    bool mark_handled;
    im_accelerator_table *table;
    uint32_t remove_id;
} accel_log;

static void accel_cb(im_accelerator_invoked_args *args, void *ctx) {
    accel_log *log = (accel_log *)ctx;
    log->hits++;
    log->last_id = args->accelerator_id;
    args->handled = log->mark_handled;
    if (log->remove_id != 0u && log->table) {
        uint32_t rid = log->remove_id;
        log->remove_id = 0u;
        (void)im_accelerator_remove(log->table, rid);
    }
}

static bool test_accelerators(void) {
    track_alloc_ctx tc;
    im_allocator alloc = make_track_alloc(&tc);

    im_tree tree;
    CHECK(im_tree_init(&tree, alloc), "tree init");
    im_node *root = im_tree_create_node(&tree, IM_ELEM_STACK_PANEL, "root");
    im_node *pane_a = im_tree_create_node(&tree, IM_ELEM_STACK_PANEL, "pane_a");
    im_node *pane_b = im_tree_create_node(&tree, IM_ELEM_STACK_PANEL, "pane_b");
    im_node *btn_a1 = im_tree_create_node(&tree, IM_ELEM_BUTTON, "btn_a1");
    im_node *btn_a2 = im_tree_create_node(&tree, IM_ELEM_BUTTON, "btn_a2");
    im_node *btn_b1 = im_tree_create_node(&tree, IM_ELEM_BUTTON, "btn_b1");
    CHECK(root && pane_a && pane_b && btn_a1 && btn_a2 && btn_b1, "nodes created");
    tree.root = root;
    CHECK(im_tree_append_child(&tree, root, pane_a), "append pane_a");
    CHECK(im_tree_append_child(&tree, root, pane_b), "append pane_b");
    CHECK(im_tree_append_child(&tree, pane_a, btn_a1), "append btn_a1");
    CHECK(im_tree_append_child(&tree, pane_a, btn_a2), "append btn_a2");
    CHECK(im_tree_append_child(&tree, pane_b, btn_b1), "append btn_b1");

    im_accelerator_table tbl;
    im_accelerator_table_init(&tbl, alloc);
    CHECK(im_accelerator_table_attach_tree(&tbl, &tree), "attach tree");

    im_command cmd_global, cmd_pane_a, cmd_btn_a1, cmd_pane_b;
    im_command_init(&cmd_global, alloc);
    im_command_init(&cmd_pane_a, alloc);
    im_command_init(&cmd_btn_a1, alloc);
    im_command_init(&cmd_pane_b, alloc);
    cmd_exec_state ex_g = { true, 0u, NULL }, ex_pa = { true, 0u, NULL },
                   ex_ba1 = { true, 0u, NULL }, ex_pb = { true, 0u, NULL };
    im_command_set_handlers(&cmd_global, cmd_exec_cb, &ex_g, cmd_can_exec_cb, &ex_g);
    im_command_set_handlers(&cmd_pane_a, cmd_exec_cb, &ex_pa, cmd_can_exec_cb, &ex_pa);
    im_command_set_handlers(&cmd_btn_a1, cmd_exec_cb, &ex_ba1, cmd_can_exec_cb, &ex_ba1);
    im_command_set_handlers(&cmd_pane_b, cmd_exec_cb, &ex_pb, cmd_can_exec_cb, &ex_pb);

    im_key_chord ctrl_s = { 'S', IM_INPUT_MOD_CTRL };
    im_key_chord ctrl_shift_s = { 'S', IM_INPUT_MOD_CTRL | IM_INPUT_MOD_SHIFT };
    im_key_chord ctrl_d = { 'D', IM_INPUT_MOD_CTRL };

    uint32_t id_g = im_accelerator_add(&tbl, ctrl_s, NULL, NULL, &cmd_global, NULL, NULL, NULL);
    uint32_t id_pa = im_accelerator_add(&tbl, ctrl_s, pane_a, pane_a, &cmd_pane_a, NULL, NULL, NULL);
    uint32_t id_ba1 = im_accelerator_add(&tbl, ctrl_s, btn_a1, btn_a1, &cmd_btn_a1, NULL, NULL, NULL);
    uint32_t id_pb = im_accelerator_add(&tbl, ctrl_s, pane_b, pane_b, &cmd_pane_b, NULL, NULL, NULL);
    CHECK(id_g && id_pa && id_ba1 && id_pb, "added scoped Ctrl+S");

    /* Exact modifier mismatch does not fire Ctrl+S. */
    im_accelerator_result r = im_accelerator_resolve(&tbl, btn_a1, ctrl_shift_s, false, false);
    CHECK(!r.matched && !r.handled, "Ctrl+Shift+S does not match Ctrl+S");

    /* Already-handled event does not fire. */
    r = im_accelerator_resolve(&tbl, btn_a1, ctrl_s, false, true);
    CHECK(!r.matched && r.handled && ex_ba1.exec_count == 0u, "already handled skipped");

    /* Focused btn_a1 -> btn_a1 beats pane_a beats global. */
    r = im_accelerator_resolve(&tbl, btn_a1, ctrl_s, false, false);
    CHECK(r.matched && r.handled && r.accelerator_id == id_ba1 && ex_ba1.exec_count == 1u, "focused wins");

    /* Focused btn_a2 (sibling inside pane_a) -> pane_a beats global. */
    r = im_accelerator_resolve(&tbl, btn_a2, ctrl_s, false, false);
    CHECK(r.matched && r.handled && r.accelerator_id == id_pa && ex_pa.exec_count == 1u, "ancestor scope wins");

    /* Focused btn_b1 -> pane_b wins. */
    r = im_accelerator_resolve(&tbl, btn_b1, ctrl_s, false, false);
    CHECK(r.matched && r.handled && r.accelerator_id == id_pb && ex_pb.exec_count == 1u, "pane_b scope wins");

    /* Focused root -> global wins (pane_a/pane_b ScopeOwners do not contain root). */
    r = im_accelerator_resolve(&tbl, root, ctrl_s, false, false);
    CHECK(r.matched && r.handled && r.accelerator_id == id_g && ex_g.exec_count == 1u, "global wins at root");

    /* Fallthrough when highest-precedence command cannot execute. */
    ex_ba1.allow = false;
    r = im_accelerator_resolve(&tbl, btn_a1, ctrl_s, false, false);
    CHECK(r.matched && r.accelerator_id == id_pa && ex_pa.exec_count == 2u, "fallthrough from can_execute=false");
    ex_ba1.allow = true;

    /* Disabled/collapsed target or ancestor skipped. */
    btn_a1->is_enabled = false;
    r = im_accelerator_resolve(&tbl, btn_a1, ctrl_s, false, false);
    CHECK(r.matched && r.accelerator_id == id_pa, "disabled btn_a1 skipped");
    btn_a1->is_enabled = true;

    pane_a->visibility = IM_VIS_COLLAPSED;
    r = im_accelerator_resolve(&tbl, btn_a1, ctrl_s, false, false);
    CHECK(r.matched && r.accelerator_id == id_g, "collapsed pane_a skips pane_a and btn_a1 -> global");
    pane_a->visibility = IM_VIS_VISIBLE;

    /* Repeat suppression + callback fallthrough + re-entrant remove. */
    accel_log log1 = { 0u, 0u, false, &tbl, 0u };
    accel_log log2 = { 0u, 0u, true, &tbl, 0u };
    uint32_t id_d1 = im_accelerator_add(&tbl, ctrl_d, btn_a1, NULL, NULL, NULL, accel_cb, &log1);
    uint32_t id_d2 = im_accelerator_add(&tbl, ctrl_d, btn_a1, NULL, NULL, NULL, accel_cb, &log2);
    CHECK(id_d1 && id_d2, "added collision Ctrl+D");
    CHECK(im_accelerator_set_allow_repeat(&tbl, id_d1, false), "disallow repeat on d1");
    CHECK(im_accelerator_set_allow_repeat(&tbl, id_d2, false), "disallow repeat on d2");
    r = im_accelerator_resolve(&tbl, btn_a1, ctrl_d, true, false);
    CHECK(!r.matched && log1.hits == 0u && log2.hits == 0u, "repeat suppressed");

    /* Non-repeat: d1 leaves handled=false and removes itself; d2 handles it. */
    log1.remove_id = id_d1;
    r = im_accelerator_resolve(&tbl, btn_a1, ctrl_d, false, false);
    CHECK(r.matched && r.accelerator_id == id_d2 && log1.hits == 1u && log2.hits == 1u, "fallthrough + re-entrant remove");

    /* 200 recorded presses across all scopes and states. */
    im_node *focus_cycle[4] = { btn_a1, btn_a2, btn_b1, root };
    uint32_t want_ids[4] = { id_ba1, id_pa, id_pb, id_g };
    for (uint32_t step = 0u; step < 200u; step++) {
        uint32_t slot = step & 3u;
        im_accelerator_result sr = im_accelerator_resolve(&tbl, focus_cycle[slot], ctrl_s, false, false);
        CHECK(sr.matched && sr.handled && sr.accelerator_id == want_ids[slot], "200-step scope script");
    }

    /* Detaching btn_b1 auto-removes any entry referencing btn_b1. */
    uint32_t id_b1_only = im_accelerator_add(&tbl, (im_key_chord){ 'K', IM_INPUT_MOD_CTRL }, btn_b1, btn_b1, &cmd_pane_b, NULL, NULL, NULL);
    CHECK(id_b1_only != 0u, "add btn_b1 binding");
    CHECK(im_tree_remove_child(&tree, pane_b, btn_b1), "detach btn_b1");
    r = im_accelerator_resolve(&tbl, btn_b1, (im_key_chord){ 'K', IM_INPUT_MOD_CTRL }, false, false);
    CHECK(!r.matched, "detached node binding auto-removed");
    im_tree_destroy_subtree(&tree, btn_b1);

    im_accelerator_table_destroy(&tbl);
    im_command_destroy(&cmd_global);
    im_command_destroy(&cmd_pane_a);
    im_command_destroy(&cmd_btn_a1);
    im_command_destroy(&cmd_pane_b);
    im_tree_destroy(&tree);
    CHECK(tc.live_allocs == 0u, "accelerator zero leaks");
    return true;
}

/* -------------------------------------------------------------------------
 * 3. im_access_key_manager (Alt key-tips, exact priority, visual-tree order, scopes)
 * ------------------------------------------------------------------------- */

typedef struct ak_tip_log {
    uint32_t show_count;
    uint32_t update_count;
    uint32_t hide_count;
    uint32_t last_count;
    char last_prefix[16];
} ak_tip_log;

static void ak_tip_cb(im_keytip_event_kind kind, const im_keytip_item *items, uint32_t count, const char *prefix, void *ctx) {
    (void)items;
    ak_tip_log *l = (ak_tip_log *)ctx;
    if (kind == IM_KEYTIP_SHOW) l->show_count++;
    else if (kind == IM_KEYTIP_UPDATE) l->update_count++;
    else if (kind == IM_KEYTIP_HIDE) l->hide_count++;
    l->last_count = count;
    size_t i = 0u;
    while (prefix && prefix[i] && i + 1u < sizeof(l->last_prefix)) {
        l->last_prefix[i] = prefix[i];
        i++;
    }
    l->last_prefix[i] = '\0';
}

typedef struct ak_invoke_log {
    uint32_t calls;
    im_node *last_target;
    bool last_is_scope;
} ak_invoke_log;

static void ak_invoke_cb(im_node *target, im_command *cmd, bool is_scope, void *ctx) {
    (void)cmd;
    ak_invoke_log *l = (ak_invoke_log *)ctx;
    l->calls++;
    l->last_target = target;
    l->last_is_scope = is_scope;
}

static bool test_access_keys(void) {
    track_alloc_ctx tc;
    im_allocator alloc = make_track_alloc(&tc);

    im_tree tree;
    CHECK(im_tree_init(&tree, alloc), "ak tree init");
    im_node *root = im_tree_create_node(&tree, IM_ELEM_STACK_PANEL, "root");
    im_node *n_a = im_tree_create_node(&tree, IM_ELEM_BUTTON, "a");
    im_node *n_ab = im_tree_create_node(&tree, IM_ELEM_BUTTON, "ab");
    im_node *n_fa = im_tree_create_node(&tree, IM_ELEM_BUTTON, "fa");
    im_node *n_fb = im_tree_create_node(&tree, IM_ELEM_BUTTON, "fb");
    im_node *n_d1 = im_tree_create_node(&tree, IM_ELEM_BUTTON, "d1");
    im_node *n_d2 = im_tree_create_node(&tree, IM_ELEM_BUTTON, "d2");
    im_node *n_menu = im_tree_create_node(&tree, IM_ELEM_STACK_PANEL, "menu");
    im_node *n_m_open = im_tree_create_node(&tree, IM_ELEM_BUTTON, "m_open");
    im_node *n_uni = im_tree_create_node(&tree, IM_ELEM_BUTTON, "uni");
    CHECK(root && n_a && n_ab && n_fa && n_fb && n_d1 && n_d2 && n_menu && n_m_open && n_uni, "ak nodes");
    tree.root = root;
    im_tree_append_child(&tree, root, n_a);
    im_tree_append_child(&tree, root, n_ab);
    im_tree_append_child(&tree, root, n_fa);
    im_tree_append_child(&tree, root, n_fb);
    im_tree_append_child(&tree, root, n_d1);
    im_tree_append_child(&tree, root, n_d2);
    im_tree_append_child(&tree, root, n_menu);
    im_tree_append_child(&tree, n_menu, n_m_open);
    im_tree_append_child(&tree, root, n_uni);

    im_access_key_manager mgr;
    im_access_key_init(&mgr, alloc);
    CHECK(im_access_key_attach_tree(&mgr, &tree), "ak attach tree");

    ak_tip_log tlog = {0};
    ak_invoke_log ilog = {0};
    im_access_key_set_tip_callback(&mgr, ak_tip_cb, &tlog);

    /* Register n_d2 BEFORE n_d1 to prove visual-tree pre-order beats registration order! */
    CHECK(im_access_key_register(&mgr, n_a, NULL, "A", false, NULL, NULL, ak_invoke_cb, &ilog), "reg A");
    CHECK(im_access_key_register(&mgr, n_ab, NULL, "AB", false, NULL, NULL, ak_invoke_cb, &ilog), "reg AB");
    CHECK(im_access_key_register(&mgr, n_fa, NULL, "FA", false, NULL, NULL, ak_invoke_cb, &ilog), "reg FA");
    CHECK(im_access_key_register(&mgr, n_fb, NULL, "FB", false, NULL, NULL, ak_invoke_cb, &ilog), "reg FB");
    CHECK(im_access_key_register(&mgr, n_d2, NULL, "D", false, NULL, NULL, ak_invoke_cb, &ilog), "reg D2");
    CHECK(im_access_key_register(&mgr, n_d1, NULL, "D", false, NULL, NULL, ak_invoke_cb, &ilog), "reg D1");
    CHECK(im_access_key_register(&mgr, n_menu, NULL, "M", true, NULL, NULL, ak_invoke_cb, &ilog), "reg Menu scope");
    CHECK(im_access_key_register(&mgr, n_m_open, n_menu, "O", false, NULL, NULL, ak_invoke_cb, &ilog), "reg Menu->O");
    CHECK(im_access_key_register(&mgr, n_uni, NULL, "\xC3\x89", false, NULL, NULL, ak_invoke_cb, &ilog), "reg U+00C9 E-acute");

    /* 1. Alt enters mode and shows tips. */
    im_access_key_result r = im_access_key_on_alt(&mgr);
    CHECK(r.outcome == IM_AK_OUTCOME_ENTERED && im_access_key_is_active(&mgr) && tlog.show_count == 1u, "Alt enters");

    /* 2. Exact single-char "A" takes immediate priority over "AB". */
    r = im_access_key_on_char(&mgr, 'a'); /* lowercase ASCII folds to 'A' */
    CHECK(r.outcome == IM_AK_OUTCOME_INVOKED && r.target == n_a && !im_access_key_is_active(&mgr), "A beats AB");
    CHECK(tlog.hide_count == 1u && ilog.last_target == n_a, "tips hidden on invoke");

    /* 3. Prefix filtering "F" -> "B" invokes FB; invalid char keeps valid prefix. */
    r = im_access_key_on_alt(&mgr);
    CHECK(r.outcome == IM_AK_OUTCOME_ENTERED, "re-enter Alt");
    r = im_access_key_on_char(&mgr, 'f');
    CHECK(r.outcome == IM_AK_OUTCOME_FILTERED && r.visible_tip_count == 2u, "F filters to FA, FB");
    r = im_access_key_on_char(&mgr, 'z');
    CHECK(r.outcome == IM_AK_OUTCOME_NO_MATCH && str_eq(im_access_key_typed_prefix(&mgr), "f"), "invalid char preserves prefix");
    r = im_access_key_on_char(&mgr, 'b');
    CHECK(r.outcome == IM_AK_OUTCOME_INVOKED && r.target == n_fb && !im_access_key_is_active(&mgr), "FB invoked");

    /* 4. Duplicate "D": visual-tree pre-order picks n_d1 (earlier in tree than n_d2). */
    im_access_key_on_alt(&mgr);
    r = im_access_key_on_char(&mgr, 'D');
    CHECK(r.outcome == IM_AK_OUTCOME_INVOKED && r.target == n_d1, "visual-tree order picks n_d1");

    /* Disabling n_d1 makes n_d2 win. */
    n_d1->is_enabled = false;
    im_access_key_on_alt(&mgr);
    r = im_access_key_on_char(&mgr, 'D');
    CHECK(r.outcome == IM_AK_OUTCOME_INVOKED && r.target == n_d2, "disabled n_d1 skipped -> n_d2 wins");
    n_d1->is_enabled = true;

    /* 5. Nested scope entry ("M" -> scope n_menu -> "O" invokes n_m_open; Escape pops scope). */
    im_access_key_on_alt(&mgr);
    r = im_access_key_on_char(&mgr, 'm');
    CHECK(r.outcome == IM_AK_OUTCOME_SCOPE_ENTERED && im_access_key_current_scope(&mgr) == n_menu, "entered menu scope");
    CHECK(r.visible_tip_count == 1u, "only n_m_open visible in menu scope");
    r = im_access_key_on_escape(&mgr);
    CHECK(r.outcome == IM_AK_OUTCOME_SCOPE_EXITED && im_access_key_current_scope(&mgr) == NULL && im_access_key_is_active(&mgr), "Escape pops to root scope");
    r = im_access_key_on_escape(&mgr);
    CHECK(r.outcome == IM_AK_OUTCOME_EXITED && !im_access_key_is_active(&mgr), "second Escape exits");

    /* Enter menu scope and invoke O. */
    im_access_key_on_alt(&mgr);
    im_access_key_on_char(&mgr, 'M');
    r = im_access_key_on_char(&mgr, 'o');
    CHECK(r.outcome == IM_AK_OUTCOME_INVOKED && r.target == n_m_open, "menu child O invoked");

    /* 6. Unicode case folding (U+00E9 'é' matches U+00C9 'É') and pointer-down cancellation. */
    im_access_key_on_alt(&mgr);
    r = im_access_key_on_char(&mgr, 0x00E9u);
    CHECK(r.outcome == IM_AK_OUTCOME_INVOKED && r.target == n_uni, "Unicode case folding");

    im_access_key_on_alt(&mgr);
    r = im_access_key_on_pointer_down(&mgr);
    CHECK(r.outcome == IM_AK_OUTCOME_EXITED && !im_access_key_is_active(&mgr), "pointer down exits");

    /* 7. Detaching active scope unwinds cleanly. */
    im_access_key_on_alt(&mgr);
    im_access_key_on_char(&mgr, 'M');
    CHECK(im_access_key_current_scope(&mgr) == n_menu, "in menu scope before detach");
    CHECK(im_tree_remove_child(&tree, root, n_menu), "detach n_menu");
    CHECK(im_access_key_current_scope(&mgr) == NULL, "detached scope unwound to root");
    im_tree_destroy_subtree(&tree, n_menu);

    im_access_key_destroy(&mgr);
    im_tree_destroy(&tree);
    CHECK(tc.live_allocs == 0u, "access_key zero leaks");
    return true;
}

/* -------------------------------------------------------------------------
 * 4. im_data_list (exact deltas, replay oracle, re-entrancy, OOM, incremental load)
 * ------------------------------------------------------------------------- */

typedef struct replay_mirror {
    im_list_entry items[512];
    uint32_t count;
    uint32_t events;
    im_list_change last;
    bool try_nested_insert;
    bool nested_insert_ok;
} replay_mirror;

static void replay_cb(im_data_list *list, const im_list_change *ch, void *ctx) {
    replay_mirror *m = (replay_mirror *)ctx;
    m->events++;
    m->last = *ch;
    if (m->try_nested_insert) {
        m->try_nested_insert = false;
        m->nested_insert_ok = im_list_append(list, (void *)(uintptr_t)999u, NULL);
    }
    switch (ch->action) {
        case IM_LIST_INSERT:
            if (m->count < 512u && ch->new_index <= m->count) {
                for (uint32_t i = m->count; i > ch->new_index; i--) m->items[i] = m->items[i - 1u];
                m->items[ch->new_index].id = ch->new_id;
                m->items[ch->new_index].item = ch->new_item;
                m->count++;
            }
            break;
        case IM_LIST_REMOVE:
            if (ch->old_index < m->count) {
                for (uint32_t i = ch->old_index; i + 1u < m->count; i++) m->items[i] = m->items[i + 1u];
                m->count--;
            }
            break;
        case IM_LIST_MOVE:
            if (ch->old_index < m->count && ch->new_index < m->count) {
                im_list_entry mv = m->items[ch->old_index];
                if (ch->old_index < ch->new_index) {
                    for (uint32_t i = ch->old_index; i < ch->new_index; i++) m->items[i] = m->items[i + 1u];
                } else {
                    for (uint32_t i = ch->old_index; i > ch->new_index; i--) m->items[i] = m->items[i - 1u];
                }
                m->items[ch->new_index] = mv;
            }
            break;
        case IM_LIST_REPLACE:
            if (ch->new_index < m->count) {
                m->items[ch->new_index].id = ch->new_id;
                m->items[ch->new_index].item = ch->new_item;
            }
            break;
        case IM_LIST_RESET: {
            uint32_t n = im_list_count(list);
            m->count = (n < 512u) ? n : 512u;
            for (uint32_t i = 0u; i < m->count; i++) {
                (void)im_list_get(list, i, &m->items[i]);
            }
            break;
        }
        default:
            break;
    }
}

typedef struct inc_fetch_ctx {
    uint32_t fetch_calls;
    uint64_t last_gen;
    uint32_t last_page_size;
    uint32_t cleaned_items;
} inc_fetch_ctx;

static void inc_fetch_cb(im_data_list *list, uint64_t gen, uint32_t page_size, void *ctx) {
    (void)list;
    inc_fetch_ctx *f = (inc_fetch_ctx *)ctx;
    f->fetch_calls++;
    f->last_gen = gen;
    f->last_page_size = page_size;
}

static void inc_cleanup_cb(void *item, void *ctx) {
    (void)item;
    ((inc_fetch_ctx *)ctx)->cleaned_items++;
}

static bool test_lists_and_incremental(void) {
    track_alloc_ctx tc;
    im_allocator alloc = make_track_alloc(&tc);

    im_data_list list;
    im_list_init(&list, alloc);
    replay_mirror m = {0};
    uint32_t lid = im_list_add_listener(&list, replay_cb, &m);
    CHECK(lid != 0u, "add list listener");

    /* Exact delta checks + refused ops emit zero events. */
    im_list_item_id id0 = 0u, id1 = 0u, id2 = 0u;
    CHECK(im_list_insert(&list, 0u, (void *)(uintptr_t)10u, &id0), "insert 0");
    CHECK(m.events == 1u && m.last.action == IM_LIST_INSERT && m.last.new_index == 0u && m.last.new_id == id0, "insert delta");

    CHECK(!im_list_insert(&list, 99u, (void *)(uintptr_t)20u, NULL), "refuse OOB insert");
    CHECK(!im_list_remove(&list, 1u, NULL), "refuse OOB remove");
    CHECK(!im_list_move(&list, 0u, 5u), "refuse OOB move");
    CHECK(!im_list_replace(&list, 1u, (void *)(uintptr_t)30u, NULL, NULL), "refuse OOB replace");
    CHECK(m.events == 1u, "refused ops emitted zero events");

    CHECK(im_list_move(&list, 0u, 0u), "same-index move no-op");
    CHECK(m.events == 1u, "same-index move emitted zero events");

    /* Nested mutation refused during dispatch. */
    m.try_nested_insert = true;
    m.nested_insert_ok = true;
    CHECK(im_list_append(&list, (void *)(uintptr_t)20u, &id1), "append 1");
    CHECK(!m.nested_insert_ok, "nested insert refused during dispatch");

    CHECK(im_list_move(&list, 1u, 0u), "move 1->0");
    CHECK(m.last.action == IM_LIST_MOVE && m.last.old_index == 1u && m.last.new_index == 0u &&
          m.last.old_id == id1 && m.last.new_id == id1, "move delta exact");

    void *old_it = NULL;
    CHECK(im_list_replace(&list, 0u, (void *)(uintptr_t)99u, &old_it, &id2), "replace 0");
    CHECK(old_it == (void *)(uintptr_t)20u && id2 != id1 && m.last.action == IM_LIST_REPLACE &&
          m.last.old_id == id1 && m.last.new_id == id2, "replace delta exact");

    /* 1,000 random edits replayed purely from events equal the list. */
    for (uint32_t step = 0u; step < 1000u; step++) {
        uint32_t op = rng_next() % 10u;
        uint32_t n = im_list_count(&list);
        if (op < 4u && n < 80u) {
            uint32_t idx = rng_next() % (n + 1u);
            CHECK(im_list_insert(&list, idx, (void *)(uintptr_t)(step + 100u), NULL), "rand insert");
        } else if (op < 6u && n > 0u) {
            uint32_t idx = rng_next() % n;
            CHECK(im_list_remove(&list, idx, NULL), "rand remove");
        } else if (op < 8u && n > 1u) {
            uint32_t a = rng_next() % n, b = rng_next() % n;
            CHECK(im_list_move(&list, a, b), "rand move");
        } else if (op == 8u && n > 0u) {
            uint32_t idx = rng_next() % n;
            CHECK(im_list_replace(&list, idx, (void *)(uintptr_t)(step + 2000u), NULL, NULL), "rand replace");
        } else {
            void *seed[4] = { (void *)1u, (void *)2u, (void *)3u, (void *)4u };
            CHECK(im_list_reset(&list, seed, (rng_next() % 4u) + 1u), "rand reset");
        }
        CHECK(m.count == im_list_count(&list), "mirror count matches");
        for (uint32_t i = 0u; i < m.count; i++) {
            im_list_entry e;
            CHECK(im_list_get(&list, i, &e), "list get");
            CHECK(e.id == m.items[i].id && e.item == m.items[i].item, "mirror entry matches");
        }
    }

    /* Transactional OOM on reset leaves existing list intact. */
    uint32_t before_n = im_list_count(&list);
    uint32_t before_ev = m.events;
    void *oom_items[3] = { (void *)7u, (void *)8u, (void *)9u };
    tc.fail_after = 0;
    CHECK(!im_list_reset(&list, oom_items, 3u), "OOM reset returns false");
    tc.fail_after = -1;
    CHECK(im_list_count(&list) == before_n && m.events == before_ev, "OOM reset left list unchanged");

    /* Incremental loading: single fetch per page, stale generation rejection + cleanup, retry on failure. */
    inc_fetch_ctx fc = {0};
    im_list_reset(&list, NULL, 0u);
    im_list_set_incremental_source(&list, inc_fetch_cb, &fc, 3u, 2u, true, inc_cleanup_cb, &fc);
    CHECK(im_list_request_more_near_end(&list, 0u), "initial page requested");
    CHECK(fc.fetch_calls == 1u && im_list_is_loading(&list), "one fetch in flight");
    /* Repeated scroll calls while in flight suppress duplicate requests. */
    CHECK(!im_list_request_more_near_end(&list, 0u), "suppress duplicate 1");
    CHECK(!im_list_request_more_near_end(&list, 0u), "suppress duplicate 2");
    CHECK(fc.fetch_calls == 1u, "fetch_calls still 1");

    uint64_t gen1 = fc.last_gen;
    void *page1[3] = { (void *)101u, (void *)102u, (void *)103u };
    CHECK(im_list_complete_load(&list, gen1, page1, 3u, true), "complete page 1");
    CHECK(im_list_count(&list) == 3u && !im_list_is_loading(&list) && im_list_has_more(&list), "page 1 appended");
    CHECK(m.count == 3u, "append deltas synced mirror");

    /* Far from end (visible_end=0, count=3, threshold=2 -> 3-0=3 > 2): no fetch! */
    CHECK(!im_list_request_more_near_end(&list, 0u), "far from end does not fetch");
    /* Near end (visible_end=1, 3-1=2 <= 2): fetches page 2! */
    CHECK(im_list_request_more_near_end(&list, 1u), "near end fetches page 2");
    uint64_t gen2 = fc.last_gen;
    /* Fail page 2 -> retry succeeds. */
    CHECK(im_list_fail_load(&list, gen2) && !im_list_is_loading(&list) && im_list_has_more(&list), "fail load clears in-flight");
    CHECK(im_list_request_more_near_end(&list, 2u), "retry page 2");
    uint64_t gen3 = fc.last_gen;
    /* Reset invalidates gen3; delayed completion for gen3 is rejected and caller retains ownership
       (never invoking a replaced provider's cleanup callback!). */
    void *fresh[1] = { (void *)500u };
    CHECK(im_list_reset(&list, fresh, 1u), "reset during in-flight load");
    inc_fetch_ctx fc2 = {0};
    im_list_set_incremental_source(&list, inc_fetch_cb, &fc2, 3u, 2u, true, inc_cleanup_cb, &fc2);
    void *stale[2] = { (void *)601u, (void *)602u };
    CHECK(!im_list_complete_load(&list, gen3, stale, 2u, true), "stale generation rejected");
    CHECK(fc2.cleaned_items == 0u, "new provider cleanup NOT invoked on stale old-provider items");
    CHECK(im_list_count(&list) == 1u, "stale items not appended");

    /* Partial nonempty final page (2 items < page_size=3 with has_more=false) appends deltas and exhausts. */
    uint32_t ev_before_partial = m.events;
    CHECK(im_list_request_more_near_end(&list, 1u), "request partial final page");
    void *partial[2] = { (void *)701u, (void *)702u };
    CHECK(im_list_complete_load(&list, fc2.last_gen, partial, 2u, false), "partial final page completes");
    CHECK(im_list_count(&list) == 3u && m.count == 3u, "partial page appended 2 items");
    CHECK(m.events == ev_before_partial + 2u && m.last.action == IM_LIST_INSERT, "2 exact insert deltas for partial page");
    CHECK(!im_list_has_more(&list), "partial final page sets has_more=false");
    CHECK(!im_list_request_more_near_end(&list, 3u), "no more fetches after partial-page exhaustion");

    /* Empty page also exhausts has_more even if caller passes has_more=true. */
    im_list_set_incremental_source(&list, inc_fetch_cb, &fc2, 3u, 2u, true, inc_cleanup_cb, &fc2);
    CHECK(im_list_request_more_near_end(&list, 3u), "request final empty page");
    CHECK(im_list_complete_load(&list, fc2.last_gen, NULL, 0u, true), "empty page completes");
    CHECK(!im_list_has_more(&list), "empty page sets has_more=false");
    CHECK(!im_list_request_more_near_end(&list, 3u), "no more fetches after empty exhaustion");

    im_list_destroy(&list);
    CHECK(tc.live_allocs == 0u, "list zero leaks");
    return true;
}

/* -------------------------------------------------------------------------
 * 5. im_list_view_model (live sort/filter/group vs fresh oracle + OOM recovery)
 * ------------------------------------------------------------------------- */

typedef struct row_item {
    int32_t sort_key;
    uint64_t group_key;
    bool visible;
} row_item;

static bool row_filter(void *item, void *ctx) {
    (void)ctx;
    return ((const row_item *)item)->visible;
}

static int row_compare(void *a, void *b, void *ctx) {
    (void)ctx;
    int32_t ka = ((const row_item *)a)->sort_key;
    int32_t kb = ((const row_item *)b)->sort_key;
    return (ka < kb) ? -1 : ((ka > kb) ? 1 : 0);
}

static uint64_t row_group_key(void *item, void *ctx) {
    (void)ctx;
    return ((const row_item *)item)->group_key;
}

static bool verify_vm_matches_oracle(const im_data_list *src, const im_list_view_model *vm) {
    im_list_view_entry oracle[128];
    uint32_t n = 0u;
    uint32_t sc = im_list_count(src);
    for (uint32_t i = 0u; i < sc; i++) {
        im_list_entry se;
        if (!im_list_get(src, i, &se)) return false;
        if (vm->filter_fn && !vm->filter_fn(se.item, vm->filter_ctx)) continue;
        oracle[n].id = se.id;
        oracle[n].item = se.item;
        oracle[n].source_index = i;
        oracle[n].group_key = vm->group_key_fn ? vm->group_key_fn(se.item, vm->group_key_ctx) : 0u;
        n++;
    }
    /* Fresh insertion sort on oracle with exact same comparator + stable source_index tie-break. */
    for (uint32_t i = 1u; i < n; i++) {
        im_list_view_entry k = oracle[i];
        uint32_t j = i;
        while (j > 0u) {
            int cmp = 0;
            if (vm->group_key_fn) {
                if (k.group_key < oracle[j - 1u].group_key) cmp = -1;
                else if (k.group_key > oracle[j - 1u].group_key) cmp = 1;
            }
            if (cmp == 0 && vm->compare_fn) {
                cmp = vm->compare_fn(k.item, oracle[j - 1u].item, vm->compare_ctx);
            }
            if (cmp == 0) {
                cmp = (k.source_index < oracle[j - 1u].source_index) ? -1 : 1;
            }
            if (cmp >= 0) break;
            oracle[j] = oracle[j - 1u];
            j--;
        }
        oracle[j] = k;
    }

    if (im_list_view_model_count(vm) != n) return false;
    for (uint32_t i = 0u; i < n; i++) {
        im_list_view_entry got;
        if (!im_list_view_model_get(vm, i, &got)) return false;
        if (got.id != oracle[i].id || got.item != oracle[i].item ||
            got.source_index != oracle[i].source_index || got.group_key != oracle[i].group_key) {
            return false;
        }
    }
    /* Verify groups if grouping is enabled. */
    if (vm->group_key_fn) {
        uint32_t gcount = im_list_view_model_group_count(vm);
        uint32_t covered = 0u;
        for (uint32_t g = 0u; g < gcount; g++) {
            im_list_group grp;
            if (!im_list_view_model_group_get(vm, g, &grp)) return false;
            if (grp.start_index != covered || grp.count == 0u) return false;
            for (uint32_t k = 0u; k < grp.count; k++) {
                if (oracle[covered + k].group_key != grp.key) return false;
            }
            covered += grp.count;
        }
        if (covered != n) return false;
    } else {
        if (im_list_view_model_group_count(vm) != 0u) return false;
    }
    return true;
}

static bool test_list_view_model(void) {
    track_alloc_ctx tc;
    im_allocator alloc = make_track_alloc(&tc);

    row_item pool[128];
    for (uint32_t i = 0u; i < 128u; i++) {
        pool[i].sort_key = (int32_t)(rng_next() % 10u); /* frequent ties! */
        pool[i].group_key = (uint64_t)(rng_next() % 4u);
        pool[i].visible = (rng_next() % 3u) != 0u;
    }

    im_data_list src;
    im_list_init(&src, alloc);
    im_list_view_model vm;
    CHECK(im_list_view_model_init(&vm, alloc, &src), "vm init");
    CHECK(im_list_view_model_set_filter(&vm, row_filter, NULL), "set filter");
    CHECK(im_list_view_model_set_compare(&vm, row_compare, NULL), "set compare");
    CHECK(im_list_view_model_set_grouping(&vm, row_group_key, NULL, NULL, NULL), "set grouping");

    /* 500 random edits including in-place notify_item_changed, comparing against fresh oracle every step! */
    for (uint32_t step = 0u; step < 500u; step++) {
        uint32_t op = rng_next() % 12u;
        uint32_t n = im_list_count(&src);
        if (op < 4u && n < 64u) {
            row_item *it = &pool[rng_next() % 128u];
            CHECK(im_list_insert(&src, rng_next() % (n + 1u), it, NULL), "vm rand insert");
        } else if (op < 6u && n > 0u) {
            CHECK(im_list_remove(&src, rng_next() % n, NULL), "vm rand remove");
        } else if (op < 8u && n > 1u) {
            CHECK(im_list_move(&src, rng_next() % n, rng_next() % n), "vm rand move");
        } else if (op < 10u && n > 0u) {
            row_item *it = &pool[rng_next() % 128u];
            CHECK(im_list_replace(&src, rng_next() % n, it, NULL, NULL), "vm rand replace");
        } else if (op == 10u && n > 0u) {
            uint32_t idx = rng_next() % n;
            row_item *it = (row_item *)im_list_item_at(&src, idx);
            it->sort_key = (int32_t)(rng_next() % 10u);
            it->group_key = (uint64_t)(rng_next() % 4u);
            it->visible = !it->visible;
            /* Note: if the same pool pointer appears multiple times, only mutate unique ones or rebuild.
               Use a fresh pool slot via replace for aliased safety, or mutate a dedicated slot below. */
            it->visible = !it->visible; /* restore */
            CHECK(im_list_notify_item_changed(&src, idx), "notify item changed");
        } else {
            void *seed[5];
            for (uint32_t k = 0u; k < 5u; k++) seed[k] = &pool[k];
            CHECK(im_list_reset(&src, seed, 5u), "vm rand reset");
        }
        CHECK(verify_vm_matches_oracle(&src, &vm), "vm matches fresh sort+filter+group oracle");
    }

    /* Dedicated in-place notify_item_changed test (unique items changing filter, sort key, and group). */
    im_list_reset(&src, NULL, 0u);
    row_item u[4] = {
        { 5, 1u, true },
        { 2, 1u, true },
        { 8, 2u, false },
        { 1, 2u, true }
    };
    for (uint32_t i = 0u; i < 4u; i++) CHECK(im_list_append(&src, &u[i], NULL), "append unique");
    CHECK(verify_vm_matches_oracle(&src, &vm), "unique initial");
    u[2].visible = true;
    CHECK(im_list_notify_item_changed(&src, 2u), "u[2] becomes visible");
    CHECK(verify_vm_matches_oracle(&src, &vm), "u[2] included");
    u[0].group_key = 0u;
    u[0].sort_key = 99;
    CHECK(im_list_notify_item_changed(&src, 0u), "u[0] moves to new group 0");
    CHECK(verify_vm_matches_oracle(&src, &vm) && im_list_view_model_group_count(&vm) == 3u, "group 0 created");
    u[0].visible = false;
    CHECK(im_list_notify_item_changed(&src, 0u), "u[0] filtered out");
    CHECK(verify_vm_matches_oracle(&src, &vm) && im_list_view_model_group_count(&vm) == 2u, "empty group 0 removed");

    /* Live reconfiguration: turn off filter & grouping. */
    CHECK(im_list_view_model_set_filter(&vm, NULL, NULL), "clear filter");
    CHECK(verify_vm_matches_oracle(&src, &vm), "no filter oracle");
    CHECK(im_list_view_model_set_grouping(&vm, NULL, NULL, NULL, NULL), "clear grouping");
    CHECK(verify_vm_matches_oracle(&src, &vm), "no grouping oracle");

    /* Injected OOM on observer growth marks needs_rebuild=true; rebuild recovers cleanly. */
    CHECK(im_list_view_model_set_grouping(&vm, row_group_key, NULL, NULL, NULL), "re-enable grouping");
    /* Force vm_sync_groups allocation to fail on next insert (src already has capacity >= 8). */
    tc.fail_after = 0;
    CHECK(im_list_append(&src, &u[0], NULL), "src append succeeds within cap");
    tc.fail_after = -1;
    CHECK(im_list_view_model_needs_rebuild(&vm), "vm marked needs_rebuild after observer OOM");
    CHECK(im_list_view_model_rebuild(&vm), "vm rebuild recovers");
    CHECK(!im_list_view_model_needs_rebuild(&vm), "needs_rebuild cleared");
    CHECK(verify_vm_matches_oracle(&src, &vm), "post-recovery vm matches oracle");

    im_list_view_model_destroy(&vm);
    im_list_destroy(&src);
    CHECK(tc.live_allocs == 0u, "view_model zero leaks");
    return true;
}

/* -------------------------------------------------------------------------
 * 6. im_selection_model (4 modes, 10,000 random edits identity oracle, OOM)
 * ------------------------------------------------------------------------- */

typedef struct sel_oracle {
    im_list_item_id ids[256];
    uint32_t count;
    im_list_item_id current_id;
    im_list_item_id anchor_id;
} sel_oracle;

static bool sel_oracle_contains(const sel_oracle *o, im_list_item_id id) {
    for (uint32_t i = 0u; i < o->count; i++) {
        if (o->ids[i] == id) return true;
    }
    return false;
}

static void sel_oracle_add(sel_oracle *o, im_list_item_id id) {
    if (id == 0u || sel_oracle_contains(o, id) || o->count >= 256u) return;
    o->ids[o->count++] = id;
}

static void sel_oracle_remove(sel_oracle *o, im_list_item_id id) {
    for (uint32_t i = 0u; i < o->count; i++) {
        if (o->ids[i] == id) {
            for (uint32_t j = i; j + 1u < o->count; j++) o->ids[j] = o->ids[j + 1u];
            o->count--;
            return;
        }
    }
}

static bool sel_matches_oracle(const im_selection_model *sm, const sel_oracle *o) {
    if (im_selection_count(sm) != o->count) return false;
    if (im_selection_current_id(sm) != o->current_id) return false;
    if (im_selection_anchor_id(sm) != o->anchor_id) return false;
    for (uint32_t i = 0u; i < o->count; i++) {
        if (!im_selection_is_selected_id(sm, o->ids[i])) return false;
    }
    return true;
}

static bool test_selection_model(void) {
    track_alloc_ctx tc;
    im_allocator alloc = make_track_alloc(&tc);

    im_data_list list;
    im_list_init(&list, alloc);
    im_list_item_id ids[6];
    for (uint32_t i = 0u; i < 6u; i++) {
        CHECK(im_list_append(&list, (void *)(uintptr_t)(i + 1u), &ids[i]), "seed sel list");
    }

    im_selection_model sm;
    CHECK(im_selection_model_init_list(&sm, alloc, &list, IM_SELECT_EXTENDED), "init extended");

    /* Range, toggle, mode transitions, fallback on remove/replace. */
    CHECK(im_selection_select_range(&sm, 1u, 3u, false), "select range 1..3");
    CHECK(im_selection_count(&sm) == 3u && im_selection_current_id(&sm) == ids[3] &&
          im_selection_anchor_id(&sm) == ids[1], "range state");

    /* Move selected item ids[2] from index 2 to index 5: stays selected and follows index 5! */
    CHECK(im_list_move(&list, 2u, 5u), "move selected item");
    CHECK(im_selection_is_selected_id(&sm, ids[2]) && im_selection_is_selected_index(&sm, 5u), "moved item still selected at new index");

    /* Remove current item ids[3] (now at index 2): current falls back deterministically to index 2 (ids[4]). */
    uint32_t cur_idx_before = im_selection_current_index(&sm);
    CHECK(cur_idx_before == 2u, "current moved to index 2");
    CHECK(im_list_remove(&list, cur_idx_before, NULL), "remove current");
    CHECK(im_selection_current_id(&sm) == ids[4] && im_selection_current_index(&sm) == 2u, "current fallback after remove");

    /* Mode transition Extended -> Single keeps current if selected, else first selected. */
    CHECK(im_selection_select_all(&sm), "select all");
    CHECK(im_selection_count(&sm) == im_list_count(&list), "all selected");
    im_selection_set_mode(&sm, IM_SELECT_SINGLE);
    CHECK(im_selection_count(&sm) == 1u && im_selection_is_selected_id(&sm, ids[4]), "Single kept current");
    im_selection_set_mode(&sm, IM_SELECT_NONE);
    CHECK(im_selection_count(&sm) == 0u, "None cleared all");
    CHECK(!im_selection_select(&sm, 0u) && im_selection_count(&sm) == 0u, "None refuses select");

    /* 10,000 random edits across all 4 modes verifying exact identity retention against oracle! */
    im_selection_mode modes[4] = { IM_SELECT_NONE, IM_SELECT_SINGLE, IM_SELECT_MULTIPLE, IM_SELECT_EXTENDED };
    for (uint32_t m_idx = 0u; m_idx < 4u; m_idx++) {
        im_list_reset(&list, NULL, 0u);
        for (uint32_t i = 0u; i < 20u; i++) {
            CHECK(im_list_append(&list, (void *)(uintptr_t)(i + 1u), NULL), "seed 20");
        }
        im_selection_set_mode(&sm, modes[m_idx]);
        sel_oracle ora = {0};

        /* Seed non-empty selection for selectable modes. */
        if (modes[m_idx] == IM_SELECT_NONE) {
            CHECK(im_selection_set_current(&sm, 3u), "seed none current");
            ora.current_id = im_list_id_at(&list, 3u);
            ora.anchor_id = 0u;
        } else if (modes[m_idx] == IM_SELECT_SINGLE) {
            CHECK(im_selection_select(&sm, 5u), "seed single");
            im_list_item_id sid = im_list_id_at(&list, 5u);
            sel_oracle_add(&ora, sid);
            ora.current_id = sid;
            ora.anchor_id = sid;
        } else if (modes[m_idx] == IM_SELECT_MULTIPLE || modes[m_idx] == IM_SELECT_EXTENDED) {
            for (uint32_t k = 2u; k < 16u; k += 3u) {
                CHECK(im_selection_add(&sm, k), "seed multi");
                im_list_item_id sid = im_list_id_at(&list, k);
                sel_oracle_add(&ora, sid);
                ora.current_id = sid;
                ora.anchor_id = sid;
            }
        }

        for (uint32_t step = 0u; step < 2500u; step++) {
            uint32_t n = im_list_count(&list);
            uint32_t op = rng_next() % 13u;
            if (op < 3u && n < 60u) {
                uint32_t idx = rng_next() % (n + 1u);
                CHECK(im_list_insert(&list, idx, (void *)(uintptr_t)(step + 1u), NULL), "10k insert");
            } else if (op < 5u && n > 4u) {
                uint32_t idx = rng_next() % n;
                im_list_item_id gone = im_list_id_at(&list, idx);
                CHECK(im_list_remove(&list, idx, NULL), "10k remove");
                sel_oracle_remove(&ora, gone);
                uint32_t nn = im_list_count(&list);
                if (ora.current_id == gone) {
                    ora.current_id = (nn > 0u) ? im_list_id_at(&list, (idx < nn) ? idx : (nn - 1u)) : 0u;
                }
                if (ora.anchor_id == gone) {
                    ora.anchor_id = ora.current_id;
                }
            } else if (op < 8u && n > 1u) {
                uint32_t a = rng_next() % n, b = rng_next() % n;
                CHECK(im_list_move(&list, a, b), "10k move");
            } else if (op < 10u && n > 0u) {
                uint32_t idx = rng_next() % n;
                im_list_item_id gone = im_list_id_at(&list, idx);
                im_list_item_id fresh_id = 0u;
                CHECK(im_list_replace(&list, idx, (void *)(uintptr_t)(step + 50000u), NULL, &fresh_id), "10k replace");
                sel_oracle_remove(&ora, gone);
                if (ora.current_id == gone) ora.current_id = fresh_id;
                if (ora.anchor_id == gone) ora.anchor_id = fresh_id;
            } else if (op == 10u && n > 0u && modes[m_idx] != IM_SELECT_NONE) {
                uint32_t idx = rng_next() % n;
                im_list_item_id tid = im_list_id_at(&list, idx);
                CHECK(im_selection_toggle(&sm, idx), "10k toggle");
                if (sel_oracle_contains(&ora, tid)) {
                    sel_oracle_remove(&ora, tid);
                } else {
                    if (modes[m_idx] == IM_SELECT_SINGLE) ora.count = 0u;
                    sel_oracle_add(&ora, tid);
                }
                ora.current_id = tid;
                ora.anchor_id = tid;
            } else if (op == 11u && n > 0u && modes[m_idx] == IM_SELECT_EXTENDED) {
                uint32_t a = rng_next() % n, b = rng_next() % n;
                CHECK(im_selection_select_range(&sm, a, b, false), "10k range");
                ora.count = 0u;
                uint32_t lo = a < b ? a : b, hi = a < b ? b : a;
                for (uint32_t k = lo; k <= hi; k++) sel_oracle_add(&ora, im_list_id_at(&list, k));
                ora.anchor_id = im_list_id_at(&list, a);
                ora.current_id = im_list_id_at(&list, b);
            } else if (op == 12u && (step % 250u) == 0u) {
                /* Populated reset inside the 10k loop: old IDs are pruned and current/anchor fall back to index 0. */
                void *rseed[6] = { (void *)11u, (void *)12u, (void *)13u, (void *)14u, (void *)15u, (void *)16u };
                CHECK(im_list_reset(&list, rseed, 6u), "10k populated reset");
                ora.count = 0u;
                if (ora.current_id != 0u) ora.current_id = im_list_id_at(&list, 0u);
                if (ora.anchor_id != 0u) ora.anchor_id = ora.current_id;
            }
            CHECK(sel_matches_oracle(&sm, &ora), "10k selection+current+anchor oracle match");
        }
    }

    /* Transactional OOM on selection growth leaves previous selection unchanged. */
    im_selection_model_destroy(&sm);
    im_selection_model sm2;
    CHECK(im_selection_model_init_list(&sm2, alloc, &list, IM_SELECT_MULTIPLE), "init sm2");
    tc.fail_after = 0;
    CHECK(!im_selection_select(&sm2, 0u), "OOM select returns false");
    CHECK(im_selection_count(&sm2) == 0u, "OOM select left selection empty");
    tc.fail_after = -1;
    im_selection_model_destroy(&sm2);

    /* Selection over im_list_view_model follows filtered/sorted view cleanly. */
    row_item vrows[4] = { { 30, 0u, true }, { 10, 0u, true }, { 20, 0u, true }, { 5, 0u, false } };
    void *vptrs[4] = { &vrows[0], &vrows[1], &vrows[2], &vrows[3] };
    CHECK(im_list_reset(&list, vptrs, 4u), "reset for view selection");
    im_list_view_model vm;
    CHECK(im_list_view_model_init(&vm, alloc, &list), "vm for sel");
    CHECK(im_list_view_model_set_filter(&vm, row_filter, NULL), "vm filter");
    CHECK(im_list_view_model_set_compare(&vm, row_compare, NULL), "vm compare");
    im_selection_model sm_vm;
    CHECK(im_selection_model_init_view(&sm_vm, alloc, &vm, IM_SELECT_SINGLE), "sm over vm");
    /* Sorted view is [10 (id at 0), 20 (id at 1), 30 (id at 2)]. Select 20 (view idx 1). */
    im_list_item_id id_20 = im_list_view_model_id_at(&vm, 1u);
    CHECK(im_selection_select(&sm_vm, 1u), "select 20 in view");
    /* Make vrows[3] (sort_key=5) visible -> inserted at view idx 0, pushing 20 to view idx 2! */
    vrows[3].visible = true;
    CHECK(im_list_notify_item_changed(&list, 3u), "unfilter 5");
    CHECK(im_selection_current_id(&sm_vm) == id_20 && im_selection_current_index(&sm_vm) == 2u, "view selection followed sort shift");

    im_selection_model_destroy(&sm_vm);
    im_list_view_model_destroy(&vm);
    im_list_destroy(&list);
    CHECK(tc.live_allocs == 0u, "selection_model zero leaks");
    return true;
}

/* -------------------------------------------------------------------------
 * 7. Round-1 review regressions (P1 #1..#5, P2 #7..#13)
 * ------------------------------------------------------------------------- */

typedef struct destroy_on_insert_ctx {
    bool destroyed;
    uint32_t seen_destroyed_event;
} destroy_on_insert_ctx;

static void destroy_on_insert_cb(im_data_list *list, const im_list_change *ch, void *ctx) {
    destroy_on_insert_ctx *dc = (destroy_on_insert_ctx *)ctx;
    if (ch->action == IM_LIST_INSERT && !dc->destroyed) {
        dc->destroyed = true;
        im_list_destroy(list);
    } else if (ch->action == IM_LIST_DESTROYED) {
        dc->seen_destroyed_event++;
    }
}

typedef struct self_disabling_ctx {
    uint32_t can_exec_calls;
    uint32_t exec_calls;
    bool disable_in_can_exec;
} self_disabling_ctx;

static bool self_disabling_can_exec(const im_command *cmd, void *param, void *ctx) {
    (void)param;
    self_disabling_ctx *sc = (self_disabling_ctx *)ctx;
    sc->can_exec_calls++;
    if (sc->disable_in_can_exec) {
        im_command_set_enabled((im_command *)cmd, false);
    }
    return true;
}

static void self_disabling_exec(im_command *cmd, void *param, void *ctx) {
    (void)cmd;
    (void)param;
    ((self_disabling_ctx *)ctx)->exec_calls++;
}

typedef struct grow_ak_ctx {
    im_access_key_manager *mgr;
    im_node *node;
    bool grew;
} grow_ak_ctx;

static bool grow_ak_can_exec(const im_command *cmd, void *param, void *ctx) {
    (void)cmd;
    (void)param;
    grow_ak_ctx *gc = (grow_ak_ctx *)ctx;
    if (!gc->grew) {
        gc->grew = true;
        /* Grow mgr->entries array re-entrantly during can_execute! */
        for (uint32_t i = 0u; i < 16u; i++) {
            (void)im_access_key_register(gc->mgr, gc->node, NULL, "ZZ", false, NULL, NULL, NULL, NULL);
        }
    }
    return true;
}

static bool test_round1_regressions(void) {
    track_alloc_ctx tc;
    im_allocator alloc = make_track_alloc(&tc);

    /* P1 #1 & #5: destroying list inside IM_LIST_INSERT during multi-item complete_load
       must NOT NULL-deref, must clean up remaining unappended items, and must deliver IM_LIST_DESTROYED. */
    {
        im_data_list list;
        im_list_init(&list, alloc);
        inc_fetch_ctx fc = {0};
        destroy_on_insert_ctx dc = { false, 0u };
        im_list_set_incremental_source(&list, inc_fetch_cb, &fc, 3u, 1u, true, inc_cleanup_cb, &fc);
        CHECK(im_list_add_listener(&list, destroy_on_insert_cb, &dc) != 0u, "add destroy-on-insert listener");
        CHECK(im_list_request_more_near_end(&list, 0u), "request page for destroy test");
        uint64_t old_gen = fc.last_gen;
        void *page[3] = { (void *)1u, (void *)2u, (void *)3u };
        CHECK(im_list_complete_load(&list, old_gen, page, 3u, true), "complete_load survives re-entrant destroy");
        CHECK(dc.seen_destroyed_event == 1u, "deferred destroy still delivered IM_LIST_DESTROYED");
        CHECK(fc.cleaned_items == 3u, "all 3 items (1 appended + 2 remaining) cleaned up");

        /* P2 #8: reinitializing same list storage must NEVER reuse old_gen. */
        im_list_init(&list, alloc);
        CHECK(im_list_request_generation(&list) != old_gen, "reinit generation strictly monotonic");
        im_list_destroy(&list);
        CHECK(tc.live_allocs == 0u, "P1 #1/#5/#8 zero leaks");
    }

    /* P1 #2, #3, #4, P2 #10, #13: VK_F1 != 'P', input_router integration, live command key sync & destroy safety,
       tier precedence (parent target > child ScopeOwner-only), single can_execute evaluation. */
    {
        im_tree tree;
        CHECK(im_tree_init(&tree, alloc), "r1 tree init");
        im_node *root = im_tree_create_node(&tree, IM_ELEM_STACK_PANEL, "root");
        im_node *parent = im_tree_create_node(&tree, IM_ELEM_STACK_PANEL, "parent");
        im_node *child = im_tree_create_node(&tree, IM_ELEM_BUTTON, "child");
        CHECK(root && parent && child, "r1 nodes");
        tree.root = root;
        child->is_tab_stop = true;
        CHECK(im_tree_append_child(&tree, root, parent), "append parent");
        CHECK(im_tree_append_child(&tree, parent, child), "append child");

        im_focus_manager fm;
        CHECK(im_focus_init(&fm, &tree), "focus init");
        CHECK(im_focus_set(&fm, child, IM_FOCUS_PROGRAMMATIC), "focus child");
        im_input_router router;
        CHECK(im_input_router_init(&router, &tree, &fm, IM_ONE), "router init");

        im_accelerator_table tbl;
        im_accelerator_table_init(&tbl, alloc);
        CHECK(im_accelerator_table_attach_tree(&tbl, &tree), "accel attach");
        im_access_key_manager ak;
        im_access_key_init(&ak, alloc);
        CHECK(im_access_key_attach_tree(&ak, &tree), "ak attach");
        im_input_router_set_accelerators(&router, &tbl);
        im_input_router_set_access_keys(&router, &ak);

        /* P1 #2: 'P' (0x50) must NOT fire on VK_F1 (0x70). */
        im_command cmd_p;
        im_command_init(&cmd_p, alloc);
        self_disabling_ctx sc_p = { 0u, 0u, false };
        im_command_set_handlers(&cmd_p, self_disabling_exec, &sc_p, self_disabling_can_exec, &sc_p);
        im_key_chord key_p = { 'P', 0u };
        CHECK(im_command_set_keys(&cmd_p, &key_p, 1u), "set key P");
        CHECK(im_accelerator_add_command(&tbl, &cmd_p, NULL, NULL, NULL) == 1u, "add cmd_p");

        im_input_event ev_f1 = {0};
        ev_f1.kind = IM_INPUT_KEY_DOWN;
        ev_f1.key = 0x70; /* VK_F1 */
        im_input_result r_f1 = im_input_route(&router, &ev_f1);
        CHECK(!r_f1.handled && sc_p.exec_calls == 0u, "VK_F1 (0x70) must not trigger 'P' (0x50)");

        /* P1 #3 & P2 #13: route real 'P' through im_input_route -> executes once, can_execute called once! */
        im_input_event ev_p = {0};
        ev_p.kind = IM_INPUT_KEY_DOWN;
        ev_p.key = 'P';
        im_input_result r_p = im_input_route(&router, &ev_p);
        CHECK(r_p.handled && sc_p.exec_calls == 1u && sc_p.can_exec_calls == 1u, "router invokes accel once with 1 can_execute");

        /* P1 #4: changing cmd_p keys dynamically updates accelerator table! */
        im_key_chord key_q = { 'Q', IM_INPUT_MOD_CTRL };
        CHECK(im_command_set_keys(&cmd_p, &key_q, 1u), "rebind cmd_p to Ctrl+Q");
        CHECK(!im_input_route(&router, &ev_p).handled, "old 'P' binding removed after set_keys");
        im_input_event ev_cq = {0};
        ev_cq.kind = IM_INPUT_KEY_DOWN;
        ev_cq.key = 'Q';
        ev_cq.mods = IM_INPUT_MOD_CTRL;
        CHECK(im_input_route(&router, &ev_cq).handled && sc_p.exec_calls == 2u, "new Ctrl+Q binding works");

        /* P2 #13: can_exec_fn disabling cmd and returning true must NOT execute exec_fn. */
        sc_p.disable_in_can_exec = true;
        CHECK(!im_command_execute(&cmd_p, NULL) && sc_p.exec_calls == 2u, "self-disabling can_exec refuses execute");
        sc_p.disable_in_can_exec = false;
        im_command_set_enabled(&cmd_p, true);

        /* P1 #4: destroying cmd_p auto-detaches from accelerator table (zero UAF). */
        im_command_destroy(&cmd_p);
        CHECK(!im_input_route(&router, &ev_cq).handled && sc_p.exec_calls == 2u, "destroyed cmd detached from accel");

        /* P2 #10: parent target (tier 0, dist 1) beats ScopeOwner-only (tier 1, dist 0). */
        im_command cmd_parent, cmd_scope;
        im_command_init(&cmd_parent, alloc);
        im_command_init(&cmd_scope, alloc);
        cmd_exec_state ex_par = { true, 0u, NULL }, ex_scp = { true, 0u, NULL };
        im_command_set_handlers(&cmd_parent, cmd_exec_cb, &ex_par, cmd_can_exec_cb, &ex_par);
        im_command_set_handlers(&cmd_scope, cmd_exec_cb, &ex_scp, cmd_can_exec_cb, &ex_scp);
        im_key_chord ctrl_t = { 'T', IM_INPUT_MOD_CTRL };
        CHECK(im_accelerator_add(&tbl, ctrl_t, NULL, child, &cmd_scope, NULL, NULL, NULL) != 0u, "add scope-only on child");
        CHECK(im_accelerator_add(&tbl, ctrl_t, parent, NULL, &cmd_parent, NULL, NULL, NULL) != 0u, "add target on parent");
        im_accelerator_result ar_t = im_accelerator_resolve(&tbl, child, ctrl_t, false, false);
        CHECK(ar_t.handled && ar_t.command == &cmd_parent && ex_par.exec_count == 1u, "parent target beats scope-only");
        im_command_destroy(&cmd_parent);
        im_command_destroy(&cmd_scope);

        /* P1 #3, P2 #7, #11, #12: access keys via im_input_router + re-entrant growth + >128 keys + Unicode folding. */
        im_command cmd_ak;
        im_command_init(&cmd_ak, alloc);
        CHECK(im_command_set_access_key(&cmd_ak, "\xD0\x81"), "set Cyrillic Yo U+0401");
        grow_ak_ctx gc = { &ak, child, false };
        cmd_exec_state ex_ak = { true, 0u, NULL };
        im_command_set_handlers(&cmd_ak, cmd_exec_cb, &ex_ak, grow_ak_can_exec, &gc);
        CHECK(im_access_key_register(&ak, child, NULL, NULL, false, &cmd_ak, NULL, NULL, NULL) != 0u, "reg cmd_ak");
        /* Register 140 extra entries (> 128) to prove dynamic growth without truncation. */
        for (uint32_t i = 0u; i < 140u; i++) {
            char kbuf[8];
            kbuf[0] = 'X';
            kbuf[1] = (char)('0' + (i / 100u));
            kbuf[2] = (char)('0' + ((i / 10u) % 10u));
            kbuf[3] = (char)('0' + (i % 10u));
            kbuf[4] = '\0';
            CHECK(im_access_key_register(&ak, child, NULL, kbuf, false, NULL, NULL, NULL, NULL) != 0u, "reg >128 ak");
        }
        /* Standalone Alt key down + up enters access-key mode via im_input_route! */
        im_input_event ev_alt_d = {0};
        ev_alt_d.kind = IM_INPUT_KEY_DOWN;
        ev_alt_d.key = IM_VK_MENU;
        (void)im_input_route(&router, &ev_alt_d);
        im_input_event ev_alt_u = {0};
        ev_alt_u.kind = IM_INPUT_KEY_UP;
        ev_alt_u.key = IM_VK_MENU;
        CHECK(im_input_route(&router, &ev_alt_u).handled && im_access_key_is_active(&ak), "Alt entered access-key via router");
        /* Type Cyrillic lowercase 'ё' (U+0451) via IM_INPUT_TEXT -> matches 'Ё' (U+0401)! */
        im_input_event ev_yo = {0};
        ev_yo.kind = IM_INPUT_TEXT;
        ev_yo.codepoint = 0x0451u;
        CHECK(im_input_route(&router, &ev_yo).handled && ex_ak.exec_count == 1u && !im_access_key_is_active(&ak), "Unicode Cyrillic yo folded via unicode.h");

        im_command_destroy(&cmd_ak);
        im_input_router_destroy(&router);
        im_access_key_destroy(&ak);
        im_accelerator_table_destroy(&tbl);
        im_focus_destroy(&fm);
        im_tree_destroy(&tree);
        CHECK(tc.live_allocs == 0u, "P1 #2/#3/#4/#7/#10/#11/#12/#13 zero leaks");
    }

    /* P2 #9: view-model OOM during grouped remove notifies dependent selection model (needs_rebuild=true)
       and im_selection_model_rebuild recovers both! */
    {
        im_data_list src;
        im_list_init(&src, alloc);
        row_item rows[3] = { { 1, 1u, true }, { 2, 2u, true }, { 3, 3u, true } };
        for (uint32_t i = 0u; i < 3u; i++) CHECK(im_list_append(&src, &rows[i], NULL), "p2-9 seed");
        im_list_view_model vm;
        CHECK(im_list_view_model_init(&vm, alloc, &src), "p2-9 vm init");
        CHECK(im_list_view_model_set_grouping(&vm, row_group_key, NULL, NULL, NULL), "p2-9 grouping");
        im_selection_model sm;
        CHECK(im_selection_model_init_view(&sm, alloc, &vm, IM_SELECT_SINGLE), "p2-9 sm init");
        CHECK(im_selection_select(&sm, 1u), "p2-9 select row 1");
        /* Inject OOM so vm_sync_groups fails on remove of row 1. */
        tc.fail_after = 0;
        CHECK(im_list_remove(&src, 1u, NULL), "p2-9 remove succeeds in src");
        tc.fail_after = -1;
        CHECK(im_list_view_model_needs_rebuild(&vm), "p2-9 vm dirty");
        CHECK(im_selection_model_needs_rebuild(&sm), "p2-9 dependent sm also marked dirty");
        CHECK(im_selection_model_rebuild(&sm), "p2-9 sm rebuild recovers both");
        CHECK(!im_list_view_model_needs_rebuild(&vm) && !im_selection_model_needs_rebuild(&sm), "p2-9 both clean");
        CHECK(im_selection_count(&sm) == 0u, "p2-9 removed selection pruned after recovery");
        im_selection_model_destroy(&sm);
        im_list_view_model_destroy(&vm);
        im_list_destroy(&src);
        CHECK(tc.live_allocs == 0u, "P2 #9 zero leaks");
    }

    return true;
}

static void print_u32(uint32_t v) {
    char buf[16];
    uint32_t n = 0u;
    if (v == 0u) {
        test_print("0");
        return;
    }
    while (v > 0u && n < 15u) {
        buf[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    char rev[16];
    for (uint32_t i = 0u; i < n; i++) rev[i] = buf[n - 1u - i];
    rev[n] = '\0';
    test_print(rev);
}

static void dump_standard_commands(void) {
    track_alloc_ctx tc;
    im_allocator alloc = make_track_alloc(&tc);
    for (int k = 0; k < (int)IM_STD_CMD_COUNT; k++) {
        im_command c;
        if (!im_command_init_standard(&c, alloc, (im_standard_command_kind)k)) continue;
        im_fixed isz = (c.icon != IM_ICON_NONE) ? im_icon_intrinsic_size(c.icon) : 0;
        test_print("STD ");
        print_u32((uint32_t)k);
        test_print(" icon=");
        print_u32((uint32_t)c.icon);
        test_print(" size=");
        print_u32((uint32_t)(isz >> 16));
        test_print(" keys=");
        for (uint32_t i = 0u; i < c.key_count; i++) {
            if (i > 0u) test_print(",");
            print_u32(c.keys[i].key);
            test_print(":");
            print_u32(c.keys[i].modifiers);
        }
        test_print("\n");
        im_command_destroy(&c);
    }
}

static bool has_cli_flag(int argc, char **argv, const char *flag) {
    for (int i = 1; i < argc; i++) {
        if (str_eq(argv[i], flag)) return true;
    }
    return false;
}

static int run_entry(int argc, char **argv) {
    if (has_cli_flag(argc, argv, "--dump-standard")) {
        dump_standard_commands();
        return 0;
    }
    bool ok = test_commands() &&
              test_accelerators() &&
              test_access_keys() &&
              test_lists_and_incremental() &&
              test_list_view_model() &&
              test_selection_model() &&
              test_round1_regressions();
    if (!ok) {
        test_print("TEST_COMMANDS_LISTS FAILED\n");
        return 1;
    }
    test_print("TEST_COMMANDS_LISTS OK\n");
    return 0;
}

#ifdef IM_HOST_TEST
int main(int argc, char **argv) {
    return run_entry(argc, argv);
}
#else
int im_main(void) {
    const wchar_t *cmd = GetCommandLineW();
    char *argv[16];
    char buf[1024];
    int argc = 0;
    size_t bi = 0u;
    const wchar_t *p = cmd;
    while (p && *p && argc < 16) {
        while (*p == L' ' || *p == L'\t') ++p;
        if (!*p) break;
        bool q = (*p == L'"');
        if (q) ++p;
        argv[argc++] = &buf[bi];
        while (*p && (q ? (*p != L'"') : (*p != L' ' && *p != L'\t'))) {
            wchar_t wc = *p++;
            if (bi + 1u < sizeof(buf)) buf[bi++] = (wc < 128) ? (char)wc : '?';
        }
        if (q && *p == L'"') ++p;
        if (bi < sizeof(buf)) buf[bi++] = '\0';
    }
    return run_entry(argc, argv);
}
#endif
