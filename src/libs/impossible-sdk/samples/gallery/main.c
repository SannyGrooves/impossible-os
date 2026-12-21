/* Impossible UI: gallery hosting the first four controls (Button, ToggleSwitch, TextBox, ListView).
   Supports --one-frame (render one frame and exit) and --walk (automated keyboard, focus, click-to-focus,
   clipboard, and timer-wakeup walk via production im_win_event_to_input routing). */
#include <impossible/base.h>
#include <impossible/clipboard.h>
#include <impossible/fonts.h>
#include <impossible/uia.h>
#include <impossible/win_host.h>
#include <impossible/window.h>
#include "controls/button.h"
#include "controls/listview.h"
#include "controls/textbox.h"
#include "controls/toggle.h"
#include "controls/title_bar.h"
#include "caption_dump.h"
#include "caption_search.h"
#include "controls/tooltip.h"
#include "draw.h"
#include "focus.h"
#include "font.h"
#include "frame.h"
#include "host.h"
#include "input.h"
#include "layout.h"
#include "peer.h"
#include "resources.h"
#include "tree.h"

#define FX(n) ((im_fixed)((n) * IM_ONE))

typedef struct walk_clip_buf {
    char data[256];
    size_t len;
} walk_clip_buf;

static im_host_result walk_clip_set(IM_CONTEXT void *ctx, const char *utf8, size_t len) {
    walk_clip_buf *c = (walk_clip_buf *)ctx;
    if (len >= sizeof(c->data)) return IM_HOST_FAILED;
    for (size_t i = 0; i < len; i++) c->data[i] = utf8[i];
    c->data[len] = '\0';
    c->len = len;
    return IM_HOST_OK;
}

static im_host_result walk_clip_get(IM_CONTEXT void *ctx, char *buf, size_t cap, size_t *out_len) {
    walk_clip_buf *c = (walk_clip_buf *)ctx;
    if (out_len) *out_len = c->len;
    if (!buf || cap == 0u) return IM_HOST_OK;
    size_t cp = c->len < (cap - 1u) ? c->len : (cap - 1u);
    for (size_t i = 0; i < cp; i++) buf[i] = c->data[i];
    buf[cp] = '\0';
    return IM_HOST_OK;
}

typedef struct gallery_state {
    im_window *window;
    im_host host;
    im_host walk_host;
    walk_clip_buf walk_clip;
    bool use_recording_clipboard;
    bool caption_probe, caption_reported;
    int caption_presentation;
    bool show_caption, caption_dirty, caption_ready, caption_painted, walk_caption, walk_failed;
    im_title_bar caption;
    im_tooltip_service tips;
    im_tooltip caption_tips[2];
    im_title_region search_region;
    const char *last_action;

    im_win_font_buffer font_buf;
    im_font font;
    bool has_font;

    im_tree tree;
    im_peer_tree peers;
    im_peer_id p_root;
    im_peer_id p_button;
    im_peer_id p_toggle;
    im_peer_id p_textbox;
    caption_search_peers search_peers;
    im_peer_id p_listview;
    bool has_peers;
    im_focus_manager focus;
    im_input_router router;
    im_frame_scheduler sched;
    bool has_tree;
    bool has_focus;
    bool has_router;
    bool has_textbox;
    bool has_listview;
    bool initialized;
    bool init_failed;
    im_appearance last_app;

    im_node *root;
    im_node *n_button;
    im_node *n_toggle;
    im_node *n_textbox;
    im_node *n_listview;
    im_node *last_hovered;

    im_button button;
    im_toggle toggle;
    im_textbox textbox;
    im_listview listview;

    int button_clicks;
    int toggle_changes;
    int list_sel_changes;
    char row_scratch[32];

    bool use_virtual_clock;
    uint32_t virtual_now_ms;
    bool timer_armed;
    uint32_t armed_delay_ms;
    uint32_t timer_requests;
    uint32_t timer_cancels;
    uint32_t tick_count;
} gallery_state;

static uint32_t gallery_now_ms(const gallery_state *st) {
    return (st && st->use_virtual_clock) ? st->virtual_now_ms : im_host_now_ms(&st->host);
}

static bool gallery_streq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (*a != *b) return false;
        a++;
        b++;
    }
    return *a == *b;
}

static bool gallery_row_provider(IM_CONTEXT void *ctx, uint32_t index, im_list_item *out_item) {
    gallery_state *st = (gallery_state *)ctx;
    /* Format "Item <index>" without libc. */
    char *p = st->row_scratch;
    p[0] = 'I'; p[1] = 't'; p[2] = 'e'; p[3] = 'm'; p[4] = ' ';
    char digits[16];
    int n = 0;
    uint32_t v = index;
    do {
        digits[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v > 0u && n < 15);
    int k = 5;
    while (n > 0) p[k++] = digits[--n];
    p[k] = '\0';
    out_item->text = st->row_scratch;
    out_item->text_len = (size_t)k;
    out_item->disabled = false;
    out_item->is_placeholder = false;
    return true;
}

static void on_gallery_btn_click(im_button *b, IM_CONTEXT void *ctx) {
    (void)b;
    ((gallery_state *)ctx)->button_clicks++;
}

static void on_gallery_toggle(im_toggle *t, bool is_on, IM_CONTEXT void *ctx) {
    (void)t; (void)is_on;
    ((gallery_state *)ctx)->toggle_changes++;
}

static void on_gallery_list_sel(im_listview *lv, IM_CONTEXT void *ctx) {
    (void)lv;
    ((gallery_state *)ctx)->list_sel_changes++;
}

static void gallery_schedule_timers(gallery_state *st, uint32_t now_ms);

static void on_gallery_focus_changed(im_node *old_n, im_node *new_n, im_focus_state fstate, IM_CONTEXT void *ctx) {
    (void)fstate;
    gallery_state *st = (gallery_state *)ctx;
    uint32_t now_ms = gallery_now_ms(st);
    if (old_n == st->n_button) im_button_on_focus_lost(&st->button, now_ms);
    if (old_n == st->n_toggle) im_toggle_on_focus_lost(&st->toggle, now_ms);
    im_textbox_set_focus(&st->textbox, new_n == st->n_textbox, now_ms);
    im_listview_set_focus(&st->listview, new_n == st->n_listview);
    if (st->has_peers) {
        im_peer_id fp = IM_PEER_NONE;
        if (new_n == st->n_button) fp = st->p_button;
        else if (new_n == st->n_toggle) fp = st->p_toggle;
        else if (new_n == st->n_textbox) fp = st->p_textbox;
        else if (new_n == st->n_listview) fp = st->p_listview;
        (void)im_peer_set_focus(&st->peers, fp);
        if (st->caption_probe && old_n == st->n_textbox && new_n != old_n)
            (void)im_print("LostFocus\n");
        if (st->caption_probe && new_n == st->n_textbox && st->peers.focused_peer == st->p_textbox)
            (void)im_print("SearchFocused\n");
    }
    gallery_schedule_timers(st, now_ms);
}

static void gallery_tip_focus(gallery_state *st, im_title_part part, uint32_t now) {
    for (int i = 0; i < 2; ++i)
        (void)im_tooltip_on_owner_focus(&st->caption_tips[i], part == (im_title_part)i, now);
}

static bool on_gallery_uia_focus_request(struct im_window *window, struct im_peer_tree *tree,
                                         uint64_t peer_id, IM_CONTEXT void *ctx) {
    (void)window;
    (void)tree;
    gallery_state *st = (gallery_state *)ctx;
    if (!st || !st->has_focus) return false;
    im_node *target = NULL;
    if (peer_id == st->p_button) target = st->n_button;
    else if (peer_id == st->p_toggle) target = st->n_toggle;
    else if (peer_id == st->p_textbox) target = st->n_textbox;
    else if (peer_id == st->p_listview) target = st->n_listview;
    if (st->caption_ready && peer_id && tree == &st->peers) {
        uint32_t now = gallery_now_ms(st);
        for (int i = 0; i < 2; ++i) {
            if (peer_id != st->caption.buttons[i].peer_id) continue;
            if (!st->caption.buttons[i].is_enabled) return false;
            (void)im_focus_set(&st->focus, NULL, IM_FOCUS_PROGRAMMATIC);
            if (!im_title_bar_focus(&st->caption, (im_title_part)i, now) ||
                tree->focused_peer != peer_id || st->caption.focus != (im_title_part)i) return false;
            gallery_tip_focus(st, st->caption.focus, now);
            (void)im_window_invalidate(window, 0, 0, 4096, 256);
            return true;
        }
        if (target) {
            im_input_event lost = {.kind=IM_INPUT_FOCUS_LOST, .timestamp_ms=now};
            (void)im_title_bar_input(&st->caption, &lost, st->router.scale);
            gallery_tip_focus(st, IM_TITLE_OUTSIDE, now);
        }
    }
    if (!target) return false;
    return im_focus_set(&st->focus, target, IM_FOCUS_PROGRAMMATIC);
}

static bool gallery_frame_req(IM_CONTEXT void *ctx, uint32_t delay_ms) {
    gallery_state *st = (gallery_state *)ctx;
    st->timer_requests++;
    st->timer_armed = st->use_virtual_clock || (st->window && im_window_request_frame(st->window, delay_ms));
    st->armed_delay_ms = st->timer_armed ? delay_ms : 0u;
    return st->timer_armed;
}

static void gallery_frame_cancel(IM_CONTEXT void *ctx) {
    gallery_state *st = (gallery_state *)ctx;
    st->timer_armed = false;
    st->armed_delay_ms = 0u;
    st->timer_cancels++;
    if (!st->use_virtual_clock && st->window) (void)im_window_cancel_frame(st->window);
}

static void gallery_schedule_timers(gallery_state *st, uint32_t now_ms) {
    bool animating = im_engine_states_is_animating(&st->button.sm, now_ms) ||
                     im_engine_states_is_animating(&st->toggle.sm, now_ms) ||
                     im_engine_states_is_animating(&st->textbox.sm, now_ms);
    if (st->caption_ready) {
        for (int i = 0; i < 2; ++i) {
            im_tooltip *tip = &st->caption_tips[i];
            animating |= tip->is_pending || (tip->is_open && (tip->opened_by_keyboard ||
                          im_tooltip_open_progress(tip, now_ms) < IM_ONE));
        }
    }
    uint32_t btn_delay = 0u;
    bool has_btn = im_button_next_delay_ms(&st->button, now_ms, &btn_delay);
    bool blink_dirty = false;
    bool want = im_caret_blink_step_with_frame(&st->textbox.blink, &st->sched, NULL, animating || has_btn,
                                               now_ms, &blink_dirty, gallery_frame_req, gallery_frame_cancel, st);
    if (!want && !st->sched.pending_request && st->timer_armed) {
        gallery_frame_cancel(st);
    }
}

static void gallery_clear_hover_on(gallery_state *st, im_node *n, uint32_t now_ms) {
    if (!n) return;
    if (n == st->n_button) (void)im_button_set_hover(&st->button, false, now_ms);
    else if (n == st->n_toggle) (void)im_toggle_set_hover(&st->toggle, false, now_ms);
    else if (n == st->n_textbox) (void)im_textbox_set_hover(&st->textbox, false, now_ms);
    else if (n == st->n_listview) (void)im_listview_set_hover(&st->listview, false);
}

static void gallery_refresh_appearance(gallery_state *st, const im_appearance *app, uint32_t now_ms) {
    if (!st || !app || im_appearance_equal(&st->last_app, app)) return;
    st->last_app = *app;
    st->caption_dirty = true;
    (void)im_button_refresh_theme(&st->button, &app->palette, now_ms);
    (void)im_toggle_refresh_theme(&st->toggle, &app->palette, now_ms);
    (void)im_textbox_refresh_theme(&st->textbox, &app->palette, now_ms);
    im_listview_refresh_appearance(&st->listview, app);
    im_input_router_apply_appearance(&st->router, app);
}

static bool gallery_router_handler(im_routed_event *ev, IM_CONTEXT void *ctx) {
    gallery_state *st = (gallery_state *)ctx;
    if (!ev || !st) return false;
    uint32_t now_ms = ev->input.timestamp_ms ? ev->input.timestamp_ms : gallery_now_ms(st);
    bool rep = false;
    bool handled = false;
    im_fixed scale = st->router.scale > 0 ? st->router.scale : IM_ONE;

    if (ev->input.kind == IM_INPUT_APPEARANCE_CHANGED) {
        im_appearance app;
        if (im_host_appearance(&st->host, &app) == IM_HOST_OK) {
            gallery_refresh_appearance(st, &app, now_ms);
        }
        return false;
    }

    if (ev->input.kind == IM_INPUT_POINTER_MOVE && ev->current_target != st->last_hovered) {
        gallery_clear_hover_on(st, st->last_hovered, now_ms);
        st->last_hovered = ev->current_target;
    }

    if (ev->input.kind == IM_INPUT_FOCUS_LOST) {
        st->last_hovered = NULL;
        (void)im_button_handle_event(&st->button, &ev->input, st->n_button->absolute_rect, scale, &st->focus, now_ms, &rep);
        (void)im_toggle_handle_event(&st->toggle, &ev->input, st->n_toggle->absolute_rect, scale, &st->focus, now_ms, &rep);
        (void)im_textbox_handle_event(&st->textbox, &ev->input, st->n_textbox->absolute_rect, scale, &st->focus, now_ms, &rep);
        (void)im_listview_handle_event(&st->listview, &ev->input, st->n_listview->absolute_rect, scale, &st->focus, now_ms, &rep);
        gallery_schedule_timers(st, now_ms);
        return false;
    }

    if (ev->current_target == st->n_button) {
        handled = im_button_handle_event(&st->button, &ev->input, st->n_button->absolute_rect, scale, &st->focus, now_ms, &rep);
    } else if (ev->current_target == st->n_toggle) {
        handled = im_toggle_handle_event(&st->toggle, &ev->input, st->n_toggle->absolute_rect, scale, &st->focus, now_ms, &rep);
    } else if (ev->current_target == st->n_textbox) {
        handled = im_textbox_handle_event(&st->textbox, &ev->input, st->n_textbox->absolute_rect, scale, &st->focus, now_ms, &rep);
    } else if (ev->current_target == st->n_listview) {
        handled = im_listview_handle_event(&st->listview, &ev->input, st->n_listview->absolute_rect, scale, &st->focus, now_ms, &rep);
    }
    if (rep || handled) {
        gallery_schedule_timers(st, now_ms);
    }
    return handled;
}

static void gallery_destroy_ui(gallery_state *st);

static bool gallery_init_ui(gallery_state *st, im_window *window) {
    if (st->initialized) return true;
    if (st->init_failed) return false;
    st->window = window;
    im_win_host_init(&st->host, window);
    (void)im_win_host_add_clipboard(&st->host);

    const im_host *active_host = &st->host;
    if (st->use_recording_clipboard) {
        st->walk_host = st->host;
        st->walk_host.ctx = &st->walk_clip;
        st->walk_host.clipboard_set_utf8 = walk_clip_set;
        st->walk_host.clipboard_get_utf8 = walk_clip_get;
        active_host = &st->walk_host;
    }

    /* Match the hosted reference's explicit family without relying on installed fonts. */
    bool loaded = st->caption_probe
        ? im_win_fonts_find_family_in_dir(L"fonts", "Selawik", &st->font_buf)
        : im_win_fonts_find_family("Segoe UI", &st->font_buf) || im_win_fonts_find_family("Consolas", &st->font_buf);
    if (loaded) {
        if (im_font_init_face(&st->font, st->font_buf.data, st->font_buf.size, st->font_buf.face_index)) {
            st->has_font = true;
        } else {
            im_win_font_buffer_free(&st->font_buf);
        }
    }

    im_allocator alloc = im_host_allocator(&st->host);
    im_appearance app;
    (void)im_host_appearance(&st->host, &app);
    st->last_app = app;
    if (!im_tree_init(&st->tree, alloc)) goto fail;
    st->has_tree = true;

    st->root = im_tree_create_node(&st->tree, IM_ELEM_GRID, "GalleryRoot");
    st->n_button = im_tree_create_node(&st->tree, IM_ELEM_BUTTON, "GalleryButton");
    st->n_toggle = im_tree_create_node(&st->tree, IM_ELEM_BORDER, "GalleryToggle");
    st->n_textbox = im_tree_create_node(&st->tree, IM_ELEM_BORDER, "GalleryTextBox");
    st->n_listview = im_tree_create_node(&st->tree, IM_ELEM_BORDER, "GalleryListView");
    if (!st->root || !st->n_button || !st->n_toggle || !st->n_textbox || !st->n_listview) goto fail;
    if (!im_tree_append_child(&st->tree, st->root, st->n_button) ||
        !im_tree_append_child(&st->tree, st->root, st->n_toggle) ||
        !im_tree_append_child(&st->tree, st->root, st->n_textbox) ||
        !im_tree_append_child(&st->tree, st->root, st->n_listview)) {
        goto fail;
    }
    st->tree.root = st->root;

    /* Fixed gallery layout rectangles in logical DIPs. */
    st->root->absolute_rect = (im_rect){ FX(0), FX(0), FX(480), FX(420) };
    st->n_button->absolute_rect   = (im_rect){ FX(24), FX(24),  FX(184), FX(56) };
    st->n_toggle->absolute_rect   = (im_rect){ FX(24), FX(76),  FX(144), FX(104) };
    st->n_textbox->absolute_rect  = (im_rect){ FX(24), FX(124), FX(324), FX(156) };
    st->n_listview->absolute_rect = (im_rect){ FX(24), FX(176), FX(324), FX(376) };

    if (st->show_caption) {
        im_node_set_tab_index(st->n_textbox, 0);
        im_tooltip_service_init(&st->tips);
        for (int i = 0; i < 2; ++i) {
            im_tooltip_init(&st->caption_tips[i], &app.palette, &st->tips);
            im_tooltip_set_allocator(&st->caption_tips[i], alloc);
        }
        st->root->absolute_rect = (im_rect){0, 0, FX(720), FX(452)};
        for (uint32_t i = 0; i < st->root->child_count; ++i) {
            im_node *n = st->root->children[i];
            n->absolute_rect.top += FX(32);
            n->absolute_rect.bottom += FX(32);
        }
    }

    if (!im_focus_init(&st->focus, &st->tree)) goto fail;
    st->has_focus = true;
    st->focus.on_focus_changed = on_gallery_focus_changed;
    st->focus.on_focus_ctx = st;
    if (!im_input_router_init(&st->router, &st->tree, &st->focus, IM_ONE)) goto fail;
    st->has_router = true;
    im_input_router_set_handler(&st->router, gallery_router_handler, st);

    im_frame_init(&st->sched, 16u);

    im_button_init(&st->button, IM_BUTTON_ACCENT, &app.palette);
    im_button_attach_node(&st->button, st->n_button, &app.palette);
    if (st->has_font) im_button_set_label(&st->button, &st->font, "Press me", 8u);
    st->button.on_click = on_gallery_btn_click;
    st->button.on_click_ctx = st;

    im_toggle_init(&st->toggle, &app.palette);
    im_toggle_attach_node(&st->toggle, st->n_toggle, &app.palette);
    if (st->has_font) im_toggle_set_labels(&st->toggle, &st->font, NULL, 0u, "On", 2u, "Off", 3u);
    st->toggle.on_toggled = on_gallery_toggle;
    st->toggle.on_toggled_ctx = st;

    if (!im_textbox_init(&st->textbox, alloc, active_host, &app.palette)) goto fail;
    st->has_textbox = true;
    im_textbox_attach_node(&st->textbox, st->n_textbox, &app.palette);
    if (st->has_font) im_textbox_set_font(&st->textbox, &st->font, FX(14));
    if (st->show_caption) im_textbox_set_labels(&st->textbox, "Search", 6u, NULL, 0u);
    else im_textbox_set_labels(&st->textbox, "Type here", 9u, NULL, 0u);

    if (!im_listview_init(&st->listview, alloc, &app.palette)) goto fail;
    st->has_listview = true;
    im_listview_attach_node(&st->listview, st->n_listview, &app.palette);
    if (st->has_font) im_listview_set_font(&st->listview, &st->font);
    im_listview_set_items(&st->listview, 100000u, gallery_row_provider, st);
    st->listview.on_selection_changed = on_gallery_list_sel;
    st->listview.on_selection_changed_ctx = st;

    if (im_peer_tree_init(&st->peers, alloc) == IM_PEER_OK) {
        st->has_peers = true;
        (void)im_peer_tree_attach_ui_tree(&st->peers, &st->tree);
        im_peer_desc rdesc = {0};
        rdesc.role = IM_ROLE_WINDOW;
        rdesc.state_flags = IM_PEER_STATE_ENABLED | IM_PEER_STATE_CONTROL_ELEMENT | IM_PEER_STATE_CONTENT_ELEMENT;
        rdesc.bounds = st->root->absolute_rect;
        rdesc.ui_node = st->root;
        rdesc.explicit_name = "Impossible UI Gallery";
        rdesc.automation_id = "GalleryRoot";
        rdesc.class_name = "ImpossibleGalleryWindow";
        if (im_peer_create(&st->peers, IM_PEER_NONE, &rdesc, &st->p_root) == IM_PEER_OK) {
            if (st->show_caption) {
                im_peer_id peer;
                if (im_title_bar_create_peer(&st->caption, &st->peers, st->p_root, &peer) != IM_PEER_OK)
                    goto fail;
            }
            if (im_button_create_peer(&st->button, &st->peers, st->p_root, &st->p_button) == IM_PEER_OK) {
                (void)im_peer_set_bounds(&st->peers, st->p_button, st->n_button->absolute_rect);
                (void)im_peer_set_name(&st->peers, st->p_button, "Press me", 8u);
                (void)im_peer_set_automation_id(&st->peers, st->p_button, "GalleryButton", 13u);
            }
            if (im_toggle_create_peer(&st->toggle, &st->peers, st->p_root, &st->p_toggle) == IM_PEER_OK) {
                (void)im_peer_set_bounds(&st->peers, st->p_toggle, st->n_toggle->absolute_rect);
                (void)im_peer_set_name(&st->peers, st->p_toggle, "Toggle", 6u);
                (void)im_peer_set_automation_id(&st->peers, st->p_toggle, "GalleryToggle", 13u);
            }
            if (im_textbox_create_peer(&st->textbox, &st->peers, st->p_root, &st->p_textbox) == IM_PEER_OK) {
                (void)im_peer_set_bounds(&st->peers, st->p_textbox, st->n_textbox->absolute_rect);
                (void)im_peer_set_name(&st->peers, st->p_textbox, st->show_caption ? "Search" : "Type here", st->show_caption ? 6u : 9u);
                (void)im_peer_set_automation_id(&st->peers, st->p_textbox, st->show_caption ? "CaptionSearch" : "GalleryTextBox", st->show_caption ? 13u : 14u);
            }
            if (im_listview_create_peer(&st->listview, &st->peers, st->p_root, &st->p_listview) == IM_PEER_OK) {
                (void)im_peer_set_bounds(&st->peers, st->p_listview, st->n_listview->absolute_rect);
                (void)im_peer_set_name(&st->peers, st->p_listview, "Items", 5u);
                (void)im_peer_set_automation_id(&st->peers, st->p_listview, "GalleryListView", 15u);
            }
            if (window && im_uia_attach(window, &st->peers)) {
                im_uia_set_focus_callback(window, on_gallery_uia_focus_request, st);
            }
        }
    }

    st->initialized = true;
    return true;

fail:
    st->init_failed = true;
    gallery_destroy_ui(st);
    return false;
}

static void gallery_destroy_ui(gallery_state *st) {
    if (st->window) {
        im_uia_detach(st->window);
    }
    if (st->show_caption) {
        for (int i = 0; i < 2; ++i) im_tooltip_destroy(&st->caption_tips[i]);
        im_title_bar_destroy(&st->caption);
    }
    im_button_destroy(&st->button);
    im_toggle_destroy(&st->toggle);
    if (st->has_textbox) {
        im_textbox_destroy(&st->textbox);
        st->has_textbox = false;
    }
    if (st->has_listview) {
        im_listview_destroy(&st->listview);
        st->has_listview = false;
    }
    if (st->has_peers) {
        im_peer_tree_destroy(&st->peers);
        st->has_peers = false;
    }
    if (st->has_router) {
        im_input_router_destroy(&st->router);
        st->has_router = false;
    }
    if (st->has_focus) {
        im_focus_destroy(&st->focus);
        st->has_focus = false;
    }
    if (st->has_tree) {
        im_tree_destroy(&st->tree);
        st->has_tree = false;
    }
    if (st->has_font) {
        im_win_font_buffer_free(&st->font_buf);
        st->has_font = false;
    }
    st->initialized = false;
}

static im_rect scale_rect(im_rect r, im_fixed scale) {
    return (im_rect){
        (im_fixed)(((int64_t)r.left * scale + IM_ONE / 2) >> 16),
        (im_fixed)(((int64_t)r.top * scale + IM_ONE / 2) >> 16),
        (im_fixed)(((int64_t)r.right * scale + IM_ONE / 2) >> 16),
        (im_fixed)(((int64_t)r.bottom * scale + IM_ONE / 2) >> 16)
    };
}

static im_fixed caption_dips(int px, unsigned dpi) {
    int64_t value = (int64_t)px * 96 * IM_ONE / dpi;
    return value > INT32_MAX ? INT32_MAX : (im_fixed)value;
}

static im_caption_hit gallery_caption_hit(const im_window *window, int x, int y, unsigned dpi) {
    gallery_state *st = window->user;
    im_title_part part = im_title_bar_hit(&st->caption, caption_dips(x, dpi), caption_dips(y, dpi), IM_DEVICE_MOUSE);
    if (part == IM_TITLE_ICON) return IM_CAPTION_ICON;
    return part == IM_TITLE_DRAG ? IM_CAPTION_DRAG : IM_CAPTION_CLIENT;
}

static void gallery_caption_action(im_title_part part, IM_CONTEXT void *ctx) {
    gallery_state *st = ctx;
    if (st->caption_probe) {
        (void)im_print(part == IM_TITLE_BACK ? "BackRequested\n" : "PaneRequested\n");
        if (part == IM_TITLE_PANE && !im_window_close(st->window)) st->walk_failed = true;
        return;
    }
    st->last_action = part == IM_TITLE_BACK ? "Back requested" : "Navigation requested";
    (void)im_window_invalidate(st->window, 0, 0, 4096, 256);
}

static bool gallery_apply_caption(gallery_state *st, im_title_bar_options options, uint32_t now) {
    im_title_layout next;
    if (!im_title_bar_measure(&options, &next)) return false;
    int height = (int)(((int64_t)next.height + IM_ONE - 1) / IM_ONE);
    bool was_fullscreen = st->caption.options.fullscreen;
    st->caption_dirty = true;
    if (was_fullscreen != options.fullscreen &&
        !im_window_set_caption_fullscreen(st->window, options.fullscreen)) return false;
    if (!options.fullscreen && !im_window_set_caption(st->window, height, gallery_caption_hit)) {
        if (was_fullscreen) (void)im_window_set_caption_fullscreen(st->window, true);
        return false;
    }
    if (!im_title_bar_update(&st->caption, &options, now)) {
        if (was_fullscreen != options.fullscreen)
            (void)im_window_set_caption_fullscreen(st->window, was_fullscreen);
        return false;
    }
    /* In the standalone caption window the bar owns initial focus until
       the user navigates into a slot. The full gallery has other controls. */
    if (st->caption_probe && !st->caption_reported &&
        im_peer_set_focus(&st->peers,st->caption.peer) != IM_PEER_OK) return false;
    st->caption_dirty = false;
    for (int i = 0; i < 2; ++i) {
        im_tooltip *tip = &st->caption_tips[i];
        im_button *button = &st->caption.buttons[i];
        (void)im_tooltip_on_pointer_press(tip, now);
        tip->is_enabled = button->is_enabled;
        tip->owner_rect = st->caption.layout.parts[i];
        tip->work_area = st->root->absolute_rect;
        im_tooltip_set_reduced_motion(tip, options.reduced_motion);
        im_tooltip_set_text(tip, &st->font, button->label, button->label_len);
    }
    st->n_textbox->absolute_rect = st->caption.layout.parts[IM_TITLE_CONTENT];
    if (st->p_textbox) {
        if (st->caption.peer && im_peer_reparent(&st->peers, st->p_textbox, st->caption.peer) != IM_PEER_OK)
            return false;
        (void)im_peer_set_bounds(&st->peers, st->p_textbox, st->n_textbox->absolute_rect);
    }
    return true;
}

/* Keep the binary tree in a separate line from the application event log. */
static bool print_caption_bytes(const void *data, size_t size) {
    const unsigned char *bytes = data;
    const char hex[] = "0123456789abcdef";
    char line[129];
    while (size) {
        size_t n = size > 64 ? 64 : size;
        for (size_t i=0; i<n; ++i) {
            line[2*i] = hex[bytes[i]>>4];
            line[2*i+1] = hex[bytes[i]&15];
        }
        line[2*n] = 0;
        if (!im_print(line)) return false;
        size -= n;
        bytes += n;
    }
    return true;
}

static bool gallery_caption_paint(gallery_state *st, im_surface *surface, uint32_t now) {
    if (!st->has_font) return false;
    im_caption_metrics m;
    if (st->caption.options.fullscreen)
        return !im_window_caption_metrics(st->window, &m) && st->caption.layout.height == 0;
    if (!im_window_caption_metrics(st->window, &m)) return false;
    const im_appearance *app = &st->last_app;
    st->search_region = (im_title_region){.bounds = {0,0,FX(160),FX(32)}, .parent = -1, .control = true};
    im_title_bar_options options = {
        .content = {true, FX(160), FX(32)},
        .auto_refresh = true, .regions = &st->search_region, .region_count = 1,
        .alloc = im_host_allocator(&st->host), .palette = app->palette,
        .width = caption_dips(surface->width, m.dpi),
        .left_inset = caption_dips(m.left_inset, m.dpi), .right_inset = caption_dips(m.right_inset, m.dpi),
        .title = st->caption_probe ? "Calculator" : "Impossible UI Gallery", .subtitle = st->last_action,
        .caption = {.font = &st->font, .font_size = im_type_ramp(IM_TYPE_CAPTION)->font_size,
                    .kerning = true},
        .text_scale = app->text_scale_percent, .reduced_motion = app->reduced_animation,
        .inactive = !im_window_is_active(st->window), .accent_title_bars = app->accent_title_bars,
        .back = true, .pane = true, .icon = st->caption_probe ? IM_ICON_NONE : IM_ICON_CALCULATOR
    };
    if (st->caption_presentation) {
        options.content.present = false;
        options.tablet = st->caption_presentation == 2;
    }
    const im_title_bar_options *old = &st->caption.options;
    if (old->width != options.width || old->left_inset != options.left_inset ||
        old->right_inset != options.right_inset || old->inactive != options.inactive ||
        old->subtitle != options.subtitle || old->text_scale != options.text_scale ||
        old->reduced_motion != options.reduced_motion || old->accent_title_bars != options.accent_title_bars ||
        st->caption_dirty) {
        if (!gallery_apply_caption(st, options, now)) return false;
    }
    if (st->caption.tree) {
        size_t length;
        (void)im_textbox_text(&st->textbox,&length);
        if (!st->p_textbox || !sync_caption_search(&st->caption,st->p_textbox,&st->search_peers,
                                                   !length,st->textbox.focused)) return false;
    }
    if (!im_title_bar_draw(&st->caption, surface)) return false;
    if (st->caption_probe && !st->caption_reported) {
        char name[80];
        size_t length;
        im_peer_info info;
        im_peer_id id = st->caption.peer;
        if (!id || im_peer_get_info(&st->peers, id, &info) != IM_PEER_OK || info.role != IM_ROLE_TITLEBAR ||
            im_peer_compute_name(&st->peers, id, name, sizeof(name), &length) != IM_PEER_OK) return false;
        if (!gallery_streq(info.inventory_id, IM_TITLE_BAR_INVENTORY_ID)) return false;
        if (!im_print("CaptionTree=") || !gallery_dump_caption(&st->caption,print_caption_bytes) ||
            !im_print("\n")) return false;
        (void)im_print("TitleBar=");
        (void)im_print(name);
        (void)im_print("\n");
        (void)im_print(info.effective_state_flags & IM_PEER_STATE_ENABLED ? "Enabled=True\n" : "Enabled=False\n");
        (void)im_print(info.effective_state_flags & IM_PEER_STATE_FOCUSED ? "Focused=True\n" : "Focused=False\n");
        st->caption_reported = true;
    }
    return true;
}

static bool gallery_event(im_window *window, const im_event *wev);

static bool gallery_caption_walk(gallery_state *st) {
    im_window *w = st->window;
    im_title_bar *bar = &st->caption;
    im_fixed scale = st->router.scale;
    int x = (int)(20LL * scale / IM_ONE), y = (int)(16LL * scale / IM_ONE);
    int bx = (int)(50LL * scale / IM_ONE), by = (int)(80LL * scale / IM_ONE);
    int errors = 0;
#define EXPECT(expr) do { if (!(expr)) { (void)im_print("caption failure: " #expr "\n"); ++errors; } } while (0)
#define EVENT(...) (void)gallery_event(w, &(im_event){__VA_ARGS__})
    im_peer_info edit, viewport, placeholder, glyph;
    EXPECT(im_peer_get_info(&st->peers,st->p_textbox,&edit)==IM_PEER_OK && edit.parent==bar->peer &&
           edit.child_count==2 &&
           im_peer_get_info(&st->peers,edit.first_child,&viewport)==IM_PEER_OK &&
           viewport.role==IM_ROLE_PANE && viewport.pattern_mask==IM_PAT_SCROLL &&
           im_peer_get_info(&st->peers,viewport.next_sibling,&placeholder)==IM_PEER_OK &&
           placeholder.role==IM_ROLE_TEXT && placeholder.pattern_mask==IM_PAT_TEXT &&
           im_peer_get_info(&st->peers,edit.next_sibling,&glyph)==IM_PEER_OK && glyph.role==IM_ROLE_IMAGE);
    for (int cancel = 0; cancel < 2; ++cancel) {
        EVENT(.kind=IM_POINTER_DOWN, .x=bx, .y=by);
        EXPECT(im_input_captured_node(&st->router, 0) == st->n_button);
        EVENT(.kind=cancel ? IM_POINTER_CANCEL : IM_POINTER_UP, .x=x, .y=y);
        EXPECT(!im_input_captured_node(&st->router, 0) && !st->button.pointer_pressed && !st->button_clicks);
    }
    EVENT(.kind=IM_KEY_DOWN, .key=IM_VK_TAB, .mods=IM_INPUT_MOD_SHIFT);
    EXPECT(st->focus.focused == st->n_textbox);
    EVENT(.kind=IM_KEY_DOWN, .key=IM_VK_TAB, .mods=IM_INPUT_MOD_SHIFT);
    EXPECT(bar->focus == IM_TITLE_PANE && !st->focus.focused && st->caption_tips[1].is_open);
    EVENT(.kind=IM_KEY_DOWN, .key=IM_VK_TAB);
    EXPECT(st->focus.focused == st->n_textbox && !st->caption_tips[1].is_open);
    EVENT(.kind=IM_KEY_DOWN, .key=IM_VK_TAB);
    EXPECT(st->focus.focused == st->n_button && bar->focus == IM_TITLE_OUTSIDE);
    EVENT(.kind=IM_POINTER_MOVE, .x=x, .y=y);
    EXPECT(bar->buttons[0].pointer_over);
    /* A recent keyboard tip can permit immediate reshow. */
    (void)im_tooltip_step_timers(&st->caption_tips[0], st->caption_tips[0].pending_since_ms + st->tips.initial_delay_ms);
    EXPECT(st->caption_tips[0].is_open && st->caption_tips[0].placed_rect.right > 0);
    EVENT(.kind=IM_POINTER_LEAVE);
    EXPECT(!bar->buttons[0].pointer_over && !st->caption_tips[0].is_open);
    const im_event interruptions[] = {
        {.kind=IM_POINTER_CANCEL}, {.kind=IM_WINDOW_FOCUS_LOST},
        {.kind=IM_DPI_CHANGED, .dpi=(int)(scale*96/IM_ONE)}, {.kind=IM_WINDOW_ACTIVE_CHANGED, .active=false}
    };
    for (unsigned i=0; i<sizeof(interruptions)/sizeof(interruptions[0]); ++i) {
        EVENT(.kind=IM_POINTER_DOWN, .x=x, .y=y);
        EXPECT(bar->buttons[0].pointer_pressed);
        (void)gallery_event(w, &interruptions[i]);
        EXPECT(!bar->buttons[0].pointer_pressed);
        EVENT(.kind=IM_POINTER_UP, .x=x, .y=y);
        EXPECT(!st->last_action);
    }
    im_rect slot = bar->layout.parts[IM_TITLE_CONTENT];
    x = (int)(((int64_t)slot.left + slot.right) * scale / (2LL * IM_ONE * IM_ONE));
    EXPECT(slot.right > slot.left && gallery_caption_hit(w,x,y,(unsigned)((int64_t)scale*96/IM_ONE)) == IM_CAPTION_CLIENT);
    EVENT(.kind=IM_POINTER_DOWN, .x=x, .y=y);
    EXPECT(im_input_captured_node(&st->router, 0) == st->n_textbox);
    EVENT(.kind=IM_POINTER_MOVE, .x=bx, .y=by);
    EVENT(.kind=IM_POINTER_UP, .x=bx, .y=by);
    EXPECT(!im_input_captured_node(&st->router, 0));
    EVENT(.kind=IM_TEXT_INPUT, .codepoint='Q');
    EVENT(.kind=IM_TEXT_INPUT, .codepoint='Z');
    EVENT(.kind=IM_KEY_DOWN, .key=IM_VK_LEFT, .mods=IM_INPUT_MOD_SHIFT);
    uint32_t start, selected;
    im_textbox_selection_utf16(&st->textbox, &start, &selected);
    EXPECT(start == 1 && selected == 1);
    EVENT(.kind=IM_KEY_DOWN, .key=0x08);
    size_t length;
    EXPECT(st->textbox.focused && gallery_streq(im_textbox_text(&st->textbox,&length),"Q"));
    EVENT(.kind=IM_KEY_DOWN, .key=IM_VK_LEFT, .mods=IM_INPUT_MOD_ALT);
    EXPECT(st->last_action && gallery_streq(st->last_action,"Back requested") && st->textbox.focused);
    EXPECT(bar->focus == IM_TITLE_OUTSIDE && st->peers.focused_peer == st->p_textbox);
    for (int i=0; i<2; ++i) {
        im_peer_id id = bar->buttons[i].peer_id;
        EXPECT(on_gallery_uia_focus_request(w, &st->peers, id, st));
        EXPECT(st->peers.focused_peer == id && bar->focus == (im_title_part)i && st->caption_tips[i].is_open);
        st->last_action = NULL;
        EXPECT(im_peer_invoke(&st->peers, id) == IM_PEER_OK);
        EXPECT(gallery_streq(st->last_action, i ? "Navigation requested" : "Back requested"));
    }
    im_title_bar_options original = bar->options;
    im_title_bar_options mode = original;
    mode.pane = false;
    mode.content.present = false;
    /* Refuse a frame transition and verify the previous layout is still live. */
    im_window closed = {0};
    st->window = &closed;
    EXPECT(!gallery_apply_caption(st, mode, 99));
    st->window = w;
    EXPECT(bar->options.pane && bar->buttons[1].is_enabled && bar->layout.height == FX(48));
    EXPECT(gallery_apply_caption(st, mode, 100) && !st->caption_tips[1].is_open);
    EXPECT(bar->layout.height == FX(32) && !bar->layout.parts[IM_TITLE_CONTENT].right);
    EVENT(.kind=IM_TOUCH_DOWN, .pointer_kind=IM_POINTER_KIND_TOUCH, .pointer_id=7,
          .x=(int)(10LL * scale / IM_ONE), .y=(int)(35LL * scale / IM_ONE));
    EXPECT(bar->buttons[0].pointer_pressed);
    EVENT(.kind=IM_TOUCH_CANCEL, .pointer_kind=IM_POINTER_KIND_TOUCH, .pointer_id=7);
    EXPECT(!bar->buttons[0].pointer_pressed);
    mode.tablet = true;
    EXPECT(gallery_apply_caption(st, mode, 110) && bar->layout.height == FX(48));
    EXPECT(on_gallery_uia_focus_request(w, &st->peers, bar->buttons[0].peer_id, st));
    mode.back_disabled = true;
    EXPECT(gallery_apply_caption(st, mode, 120) && !st->caption_tips[0].is_open);
    EXPECT(!on_gallery_uia_focus_request(w, &st->peers, bar->buttons[0].peer_id, st));
    mode.tablet = false;
    EXPECT(gallery_apply_caption(st, mode, 130) && bar->layout.height == FX(32));
    mode.fullscreen = true;
    im_caption_metrics m;
    EXPECT(gallery_apply_caption(st, mode, 140) && !bar->layout.height && !im_window_caption_metrics(w,&m));
    EXPECT(gallery_apply_caption(st, original, 150) && bar->layout.height == FX(48));
    EXPECT(im_window_caption_metrics(w,&m) && m.right_inset > 0);
    EXPECT(gallery_caption_hit(w,x,y,m.dpi) == IM_CAPTION_CLIENT);
#undef EVENT
#undef EXPECT
    if (!errors) (void)im_print("gallery --walk-caption: ok\n");
    return !errors;
}

static void gallery_paint(im_window *window, im_canvas *canvas) {
    gallery_state *st = (gallery_state *)window->user;
    if (!gallery_init_ui(st, window)) return;
    uint32_t now_ms = gallery_now_ms(st);
    uint64_t paint_gen = im_frame_begin_paint(&st->sched);
    im_appearance app;
    (void)im_host_appearance(&st->host, &app);
    if (st->caption_probe) {
        app.palette.theme = IM_LIGHT;
        app.accent_title_bars = false;
    }
    gallery_refresh_appearance(st, &app, now_ms);
    im_fixed scale = (im_fixed)(canvas->scale * (float)IM_ONE + 0.5f);
    if (scale <= 0) scale = IM_ONE;
    st->router.scale = scale;

    uint32_t bg = window->backdrop_active
                      ? 0x00000000u
                      : im_brush_over(&app.palette, IM_BRUSH_ApplicationPageBackgroundThemeBrush, 0, IM_ONE, scale);
    int total = canvas->width * canvas->height;
    for (int i = 0; i < total; i++) canvas->pixels[i] = bg;

    im_surface surf = {
        .pixels = canvas->pixels, .width = canvas->width, .height = canvas->height,
        .stride = canvas->width, .scale = scale, .palette = app.palette,
        .premul_alpha = window->backdrop_active
    };
    im_allocator alloc = im_host_allocator(&st->host);
    if (st->show_caption) {
        if (!st->caption_ready) {
            st->caption_ready = im_window_set_caption(window, 48, gallery_caption_hit);
            if (st->caption_ready && st->caption_probe)
                st->caption_ready = im_window_set_client_size(window, window->width, window->height);
        }
        st->caption_painted = st->caption_ready && gallery_caption_paint(st, &surf, now_ms);
        if (st->caption_painted && st->walk_caption) {
            st->walk_caption = false;
            st->walk_failed = !gallery_caption_walk(st);
        }
    }
    if (!st->caption_probe) {
        im_button_draw(&st->button, &surf, scale_rect(st->n_button->absolute_rect, scale), alloc, now_ms);
        im_toggle_draw(&st->toggle, &surf, scale_rect(st->n_toggle->absolute_rect, scale), alloc, now_ms);
    }
    if (!st->caption_presentation)
        im_textbox_draw(&st->textbox, &surf, scale_rect(st->n_textbox->absolute_rect, scale), now_ms);
    if (st->caption_painted && !st->textbox.focused) {
        size_t length;
        (void)im_textbox_text(&st->textbox, &length);
        im_rect r = st->n_textbox->absolute_rect;
        if (!length && r.right - r.left >= FX(108)) {
            im_rect glyph = search_glyph(r,st->caption.options.flow_rtl);
            uint32_t color = im_brush_over(&app.palette, IM_BRUSH_TextControlPlaceholderForeground, 0, r.bottom, scale);
            st->caption_painted = im_icon_draw(&surf, alloc, IM_ICON_SEARCH, IM_ICON_REGULAR, glyph, color, color, false);
        }
    }
    if (!st->caption_probe) im_listview_draw(&st->listview, &surf, scale_rect(st->n_listview->absolute_rect, scale), now_ms);
    if (st->caption_ready)
        for (int i = 0; i < 2; ++i) im_tooltip_paint(&st->caption_tips[i], &surf, now_ms);
    im_frame_on_painted(&st->sched, paint_gen, now_ms);
    gallery_schedule_timers(st, now_ms);
}

static bool gallery_event(im_window *window, const im_event *wev) {
    gallery_state *st = (gallery_state *)window->user;
    if (!gallery_init_ui(st, window)) return false;
    im_title_bar *bar = &st->caption;
    if (st->caption_probe && wev->kind == IM_KEY_DOWN && wev->key >= 0x7e && wev->key <= 0x81) {
        /* F15 through F18 select tall, standard, tablet and fullscreen on the same window. */
        int mode = wev->key - 0x7e;
        im_title_bar_options next = bar->options;
        next.content.present = mode == 0;
        next.tablet = mode == 2;
        next.fullscreen = mode == 3;
        if (!gallery_apply_caption(st, next, wev->timestamp_ms)) {
            st->walk_failed = true;
            return false;
        }
        st->caption_presentation = mode;
        st->caption_dirty = true;
        return im_window_invalidate(window, 0, 0, 4096, 4096);
    }
    /* A probe key queued after the native menu loop samples all three focus owners. */
    if (st->caption_probe && wev->kind == IM_KEY_DOWN && (wev->key == 0x7c || wev->key == 0x7d)) {
        bool search = st->peers.focused_peer == st->p_textbox && st->textbox.focused &&
                      st->focus.focused == st->n_textbox && bar->focus == IM_TITLE_OUTSIDE;
        (void)im_print(wev->key == 0x7c ? "RightClick=" : "AltSpace=");
        (void)im_print(search ? "TextBox:CaptionSearch\n" : "Other\n");
        return true;
    }
    if (st->caption_ready && wev->kind == IM_WINDOW_ACTIVE_CHANGED && !wev->active) {
        im_input_event lost = {.kind = IM_INPUT_FOCUS_LOST, .timestamp_ms = wev->timestamp_ms};
        (void)im_title_bar_input(bar, &lost, st->router.scale);
        gallery_tip_focus(st, IM_TITLE_OUTSIDE, wev->timestamp_ms);
        return false;
    }
    if (st->caption_ready && wev->kind == IM_POINTER_LEAVE) {
        bool repaint = im_button_set_hover(&bar->buttons[0], false, wev->timestamp_ms);
        repaint |= im_button_set_hover(&bar->buttons[1], false, wev->timestamp_ms);
        for (int i = 0; i < 2; ++i) repaint |= im_tooltip_on_pointer_leave(&st->caption_tips[i], wev->timestamp_ms);
        if (repaint) (void)im_window_invalidate(window, 0, 0, 4096, 256);
        if (st->last_hovered) {
            gallery_clear_hover_on(st, st->last_hovered, wev->timestamp_ms);
            st->last_hovered = NULL;
            (void)im_window_invalidate(window, 0, 0, 4096, 4096);
        }
        return false;
    }
    im_input_event iev;
    if (!im_win_event_to_input(wev, &iev)) return false;
    if (st->caption_ready) {
        bool pointer = iev.kind == IM_INPUT_POINTER_DOWN || iev.kind == IM_INPUT_POINTER_UP ||
                       iev.kind == IM_INPUT_POINTER_MOVE || iev.kind == IM_INPUT_POINTER_CANCEL;
        bool client_capture = pointer && im_input_captured_node(&st->router, iev.pointer_id);
        bool captured = bar->buttons[0].pointer_pressed || bar->buttons[1].pointer_pressed;
        bool hovered = bar->buttons[0].pointer_over || bar->buttons[1].pointer_over;
        bool inside = pointer && iev.dev_y >= 0 && iev.dev_y < (int64_t)bar->layout.height * st->router.scale / IM_ONE;
        if (pointer && !inside && iev.device == IM_DEVICE_TOUCH && iev.dev_x >= 0 && iev.dev_y >= 0) {
            im_title_part target = im_title_bar_hit(bar, (im_fixed)((int64_t)iev.dev_x * IM_ONE / st->router.scale),
                                                    (im_fixed)((int64_t)iev.dev_y * IM_ONE / st->router.scale), iev.device);
            inside = target == IM_TITLE_BACK || target == IM_TITLE_PANE;
        }
        bool tab = iev.kind == IM_INPUT_KEY_DOWN && iev.key == IM_VK_TAB &&
                   !(iev.mods & (IM_INPUT_MOD_ALT | IM_INPUT_MOD_CTRL));
        bool reverse = (iev.mods & IM_INPUT_MOD_SHIFT) != 0;
        bool enter = tab && (!st->focus.focused || (reverse ? st->focus.focused == st->n_textbox :
                                                               st->focus.focused == st->n_listview));
        bool back = iev.kind == IM_INPUT_KEY_DOWN && (iev.mods & IM_INPUT_MOD_ALT) &&
                    !(iev.mods & (IM_INPUT_MOD_CTRL | IM_INPUT_MOD_SHIFT)) && iev.key == IM_VK_LEFT;
        for (int i = 0; i < 2; ++i) {
            im_tooltip *tip = &st->caption_tips[i];
            bool changed = false;
            if (iev.kind == IM_INPUT_POINTER_MOVE && (inside || tip->is_open || tip->is_pending))
                changed = im_tooltip_on_pointer_move(tip, (im_fixed)((int64_t)iev.dev_x * IM_ONE / st->router.scale),
                                                    (im_fixed)((int64_t)iev.dev_y * IM_ONE / st->router.scale), iev.timestamp_ms);
            if (iev.kind == IM_INPUT_POINTER_DOWN || iev.kind == IM_INPUT_FOCUS_LOST || iev.kind == IM_INPUT_DPI_CHANGED)
                changed = im_tooltip_on_pointer_press(tip, iev.timestamp_ms);
            if (iev.kind == IM_INPUT_KEY_DOWN) changed = im_tooltip_on_key_down(tip, iev.key, iev.timestamp_ms);
            if (changed) (void)im_window_invalidate(window, 0, 0, 4096, 256);
        }
        if (enter) (void)im_focus_set(&st->focus, NULL, IM_FOCUS_PROGRAMMATIC);
        if (!client_capture && ((pointer && (inside || captured || hovered)) ||
                                (!pointer && (bar->focus != IM_TITLE_OUTSIDE || enter || back)))) {
            if (iev.kind == IM_INPUT_POINTER_DOWN && inside && !captured)
                (void)im_focus_set(&st->focus, NULL, IM_FOCUS_PROGRAMMATIC);
            im_button_state back_before = im_button_visual_state(&bar->buttons[0]);
            im_button_state pane_before = im_button_visual_state(&bar->buttons[1]);
            bool handled = im_title_bar_input(bar, &iev, st->router.scale);
            if (!window->state) return handled;
            if (tab) gallery_tip_focus(st, bar->focus, iev.timestamp_ms);
            if (back && st->caption_probe) {
                bool search = st->peers.focused_peer == st->p_textbox && st->textbox.focused &&
                              st->focus.focused == st->n_textbox && bar->focus == IM_TITLE_OUTSIDE;
                (void)im_print(search ? "AfterBack=TextBox:CaptionSearch\n" : "AfterBack=Other\n");
            }
            bool repaint = iev.kind != IM_INPUT_POINTER_MOVE ||
                           back_before != im_button_visual_state(&bar->buttons[0]) ||
                           pane_before != im_button_visual_state(&bar->buttons[1]);
            if (repaint) (void)im_window_invalidate(window, 0, 0, 4096, 256);
            if (handled || (pointer && captured)) return handled && repaint;
        }
        if (iev.kind == IM_INPUT_POINTER_DOWN && bar->focus != IM_TITLE_OUTSIDE) {
            im_input_event lost = {.kind = IM_INPUT_FOCUS_LOST, .timestamp_ms = iev.timestamp_ms};
            (void)im_title_bar_input(bar, &lost, st->router.scale);
        }
    }
    im_input_result res = im_input_route(&st->router, &iev);
    if (res.needs_repaint) {
        (void)im_window_invalidate(window, 0, 0, 4096, 4096);
    }
    return res.handled;
}

static void gallery_tick(im_window *window) {
    gallery_state *st = (gallery_state *)window->user;
    if (!st->initialized) return;
    /* Windows has consumed the one-shot even when the host clock is short
       of its deadline. Let the scheduler request the remaining time. */
    st->timer_armed = false;
    st->sched.pending_request = false;
    st->textbox.blink.wake_armed = false;
    st->tick_count++;
    uint32_t now_ms = gallery_now_ms(st);
    bool rep = false, r1 = false, r2 = false;
    (void)im_button_step_repeat(&st->button, now_ms, &r1);
    (void)im_textbox_step_timers(&st->textbox, now_ms, &r2);
    rep = r1 || r2 || im_engine_states_is_animating(&st->button.sm, now_ms) ||
          im_engine_states_is_animating(&st->toggle.sm, now_ms) ||
          im_engine_states_is_animating(&st->textbox.sm, now_ms);
    if (st->caption_ready) {
        for (int i = 0; i < 2; ++i) {
            im_tooltip *tip = &st->caption_tips[i];
            rep |= im_tooltip_step_timers(tip, now_ms);
            rep |= tip->is_open && now_ms - tip->opened_ms <= 100u;
        }
    }
    if (rep && !st->use_virtual_clock) {
        (void)im_window_invalidate(window, 0, 0, 4096, 4096);
    } else {
        im_frame_on_painted(&st->sched, im_frame_begin_paint(&st->sched), now_ms);
    }
    gallery_schedule_timers(st, now_ms);
}

static uint32_t pump_gallery_ticks(gallery_state *st, im_window *window, uint32_t max_ms, uint32_t max_steps) {
    uint32_t elapsed = 0u;
    uint32_t steps = 0u;
    while (st->timer_armed && elapsed < max_ms && steps < max_steps) {
        uint32_t d = st->armed_delay_ms ? st->armed_delay_ms : 16u;
        st->virtual_now_ms += d;
        elapsed += d;
        steps++;
        st->timer_armed = false;
        gallery_tick(window);
    }
    return steps;
}

static bool dispatch_win(gallery_state *st, im_event wev) {
    if (st->use_virtual_clock && wev.timestamp_ms) st->virtual_now_ms = wev.timestamp_ms;
    im_input_event iev;
    if (!im_win_event_to_input(&wev, &iev)) return false;
    (void)im_input_route(&st->router, &iev);
    return true;
}

static void walk_check(int *fail, bool cond, const char *msg) {
    if (!cond) {
        (void)im_print("gallery --walk FAIL: ");
        (void)im_print(msg);
        (void)im_print("\n");
        (*fail)++;
    }
}

static int run_gallery_walk(bool native_clipboard) {
    gallery_state st = {0};
    st.use_recording_clipboard = !native_clipboard;
    st.use_virtual_clock = true;
    st.virtual_now_ms = 10u;
    im_window window = {
        .title = L"Impossible UI Gallery", .width = 480, .height = 420,
        .user = &st, .paint = gallery_paint, .event = gallery_event, .tick = gallery_tick
    };
    if (!gallery_init_ui(&st, &window)) {
        (void)im_print("gallery --walk: init failed\n");
        return 1;
    }

    int fail = 0;
    /* 1. Forward Tab walk: Button -> Toggle -> TextBox -> ListView (all IM_FOCUS_KEYBOARD). */
    dispatch_win(&st, (im_event){ .kind = IM_KEY_DOWN, .key = IM_VK_TAB, .timestamp_ms = 10u });
    if (im_focus_current(&st.focus) != st.n_button || st.n_button->focus_state != IM_FOCUS_KEYBOARD) fail++;

    /* Space press + release fires Button click once; Space + Escape cancels without click. */
    dispatch_win(&st, (im_event){ .kind = IM_KEY_DOWN, .key = IM_VK_SPACE, .timestamp_ms = 20u });
    dispatch_win(&st, (im_event){ .kind = IM_KEY_UP,   .key = IM_VK_SPACE, .timestamp_ms = 30u });
    dispatch_win(&st, (im_event){ .kind = IM_KEY_DOWN, .key = IM_VK_SPACE, .timestamp_ms = 40u });
    dispatch_win(&st, (im_event){ .kind = IM_KEY_DOWN, .key = IM_VK_ESCAPE, .timestamp_ms = 45u });
    dispatch_win(&st, (im_event){ .kind = IM_KEY_UP,   .key = IM_VK_SPACE, .timestamp_ms = 50u });
    if (st.button_clicks != 1) fail++;

    /* Tab to ToggleSwitch -> Space toggles On. */
    dispatch_win(&st, (im_event){ .kind = IM_KEY_DOWN, .key = IM_VK_TAB, .timestamp_ms = 60u });
    if (im_focus_current(&st.focus) != st.n_toggle) fail++;
    dispatch_win(&st, (im_event){ .kind = IM_KEY_DOWN, .key = IM_VK_SPACE, .timestamp_ms = 70u });
    dispatch_win(&st, (im_event){ .kind = IM_KEY_UP,   .key = IM_VK_SPACE, .timestamp_ms = 80u });
    if (!st.toggle.is_on || st.toggle_changes != 1) fail++;

    /* Click-to-focus on ALL FOUR controls followed immediately by keyboard activation (no intervening Tab). */
    /* A. Click Button -> Enter fires click. */
    dispatch_win(&st, (im_event){ .kind = IM_POINTER_DOWN, .x = 40, .y = 40, .timestamp_ms = 82u });
    dispatch_win(&st, (im_event){ .kind = IM_POINTER_UP,   .x = 40, .y = 40, .timestamp_ms = 84u });
    if (im_focus_current(&st.focus) != st.n_button || st.button_clicks != 2) fail++;
    dispatch_win(&st, (im_event){ .kind = IM_KEY_DOWN, .key = IM_VK_RETURN, .timestamp_ms = 85u });
    if (st.button_clicks != 3) fail++;

    /* B. Click ToggleSwitch -> Space toggles back. */
    dispatch_win(&st, (im_event){ .kind = IM_POINTER_DOWN, .x = 40, .y = 88, .timestamp_ms = 86u });
    dispatch_win(&st, (im_event){ .kind = IM_POINTER_UP,   .x = 40, .y = 88, .timestamp_ms = 87u });
    if (im_focus_current(&st.focus) != st.n_toggle || st.toggle.is_on) fail++;
    dispatch_win(&st, (im_event){ .kind = IM_KEY_DOWN, .key = IM_VK_SPACE, .timestamp_ms = 88u });
    dispatch_win(&st, (im_event){ .kind = IM_KEY_UP,   .key = IM_VK_SPACE, .timestamp_ms = 89u });
    if (!st.toggle.is_on) fail++;

    /* C. Click-to-focus on TextBox directly (without Tab) followed immediately by typing + Ctrl+A + Ctrl+C + Ctrl+V + Ctrl+Z. */
    dispatch_win(&st, (im_event){ .kind = IM_POINTER_DOWN, .x = 40, .y = 140, .timestamp_ms = 90u });
    dispatch_win(&st, (im_event){ .kind = IM_POINTER_UP,   .x = 40, .y = 140, .timestamp_ms = 95u });
    if (im_focus_current(&st.focus) != st.n_textbox || !st.textbox.focused) fail++;
    dispatch_win(&st, (im_event){ .kind = IM_TEXT_INPUT, .codepoint = 'O', .timestamp_ms = 100u });
    dispatch_win(&st, (im_event){ .kind = IM_TEXT_INPUT, .codepoint = 'K', .timestamp_ms = 105u });
    dispatch_win(&st, (im_event){ .kind = IM_KEY_DOWN, .key = 'A', .mods = IM_INPUT_MOD_CTRL, .timestamp_ms = 110u });
    dispatch_win(&st, (im_event){ .kind = IM_KEY_DOWN, .key = 'C', .mods = IM_INPUT_MOD_CTRL, .timestamp_ms = 115u });
    dispatch_win(&st, (im_event){ .kind = IM_KEY_DOWN, .key = IM_VK_RIGHT, .timestamp_ms = 120u });
    dispatch_win(&st, (im_event){ .kind = IM_KEY_DOWN, .key = 'V', .mods = IM_INPUT_MOD_CTRL, .timestamp_ms = 125u });
    size_t tlen = 0u;
    const char *ttxt = im_textbox_text(&st.textbox, &tlen);
    if (!gallery_streq(ttxt, "OKOK")) fail++;
    dispatch_win(&st, (im_event){ .kind = IM_KEY_DOWN, .key = 'Z', .mods = IM_INPUT_MOD_CTRL, .timestamp_ms = 130u });
    if (!gallery_streq(im_textbox_text(&st.textbox, &tlen), "OK")) fail++;

    /* Autonomous caret blink timer progression via gallery_tick wakeups (never calling im_textbox_step_timers directly). */
    st.virtual_now_ms = 130u;
    gallery_schedule_timers(&st, st.virtual_now_ms);
    if (!st.textbox.blink.steady) {
        bool vis_before = st.textbox.blink.visible;
        bool saw_flip = false;
        uint32_t blink_budget = (st.textbox.blink.period_ms ? st.textbox.blink.period_ms : 530u) + 64u;
        walk_check(&fail, st.timer_armed, "blink timer armed");
        uint32_t elapsed = 0u, steps = 0u;
        while (st.timer_armed && elapsed < blink_budget && steps < 80u && !saw_flip) {
            uint32_t d = st.armed_delay_ms ? st.armed_delay_ms : 16u;
            st.virtual_now_ms += d;
            elapsed += d;
            steps++;
            st.timer_armed = false;
            gallery_tick(&window);
            if (st.textbox.blink.visible != vis_before) saw_flip = true;
        }
        walk_check(&fail, steps > 0u && saw_flip, "blink timer flipped via gallery_tick");
    }

    /* Autonomous RepeatButton execution via gallery_tick wakeups (initial press + 250ms delay + 33ms repeats). */
    im_button_set_repeat(&st.button, true, 250u, 33u);
    int clicks_before_repeat = st.button_clicks;
    st.virtual_now_ms = 1000u;
    dispatch_win(&st, (im_event){ .kind = IM_POINTER_DOWN, .x = 40, .y = 40, .timestamp_ms = 1000u });
    walk_check(&fail, st.timer_armed, "repeat timer armed");
    walk_check(&fail, st.button_clicks == clicks_before_repeat + 1, "repeat initial click");
    (void)pump_gallery_ticks(&st, &window, 360u, 60u);
    walk_check(&fail, st.button_clicks >= clicks_before_repeat + 3, "repeat autonomous ticks fired clicks");
    dispatch_win(&st, (im_event){ .kind = IM_POINTER_UP, .x = 40, .y = 40, .timestamp_ms = st.virtual_now_ms + 5u });
    im_button_set_repeat(&st.button, false, 0u, 0u);

    /* Autonomous animation completion via gallery_tick wakeups on ToggleSwitch transition. */
    st.virtual_now_ms += 10u;
    dispatch_win(&st, (im_event){ .kind = IM_POINTER_DOWN, .x = 40, .y = 88, .timestamp_ms = st.virtual_now_ms });
    dispatch_win(&st, (im_event){ .kind = IM_POINTER_UP, .x = 40, .y = 88, .timestamp_ms = st.virtual_now_ms + 5u });
    st.virtual_now_ms += 5u;
    (void)pump_gallery_ticks(&st, &window, 600u, 80u);
    walk_check(&fail, !im_engine_states_is_animating(&st.toggle.sm, st.virtual_now_ms), "toggle animation completed");

    /* D. Click-to-focus on ListView -> End jumps to row 99,999 -> Space selects it. */
    uint32_t lv_ts = st.virtual_now_ms + 10u;
    dispatch_win(&st, (im_event){ .kind = IM_POINTER_DOWN, .x = 40, .y = 190, .timestamp_ms = lv_ts });
    dispatch_win(&st, (im_event){ .kind = IM_POINTER_UP,   .x = 40, .y = 190, .timestamp_ms = lv_ts + 2u });
    walk_check(&fail, im_focus_current(&st.focus) == st.n_listview, "listview click focus");
    dispatch_win(&st, (im_event){ .kind = IM_KEY_DOWN, .key = IM_VK_END, .timestamp_ms = lv_ts + 10u });
    walk_check(&fail, st.listview.focused_index == 99999u && im_listview_is_selected(&st.listview, 99999u), "listview end key");

    /* Shift+Tab walks backward to TextBox. */
    dispatch_win(&st, (im_event){ .kind = IM_KEY_DOWN, .key = IM_VK_TAB, .mods = IM_INPUT_MOD_SHIFT, .timestamp_ms = lv_ts + 20u });
    walk_check(&fail, im_focus_current(&st.focus) == st.n_textbox, "shift-tab back to textbox");

    /* DPI change + window focus loss through production adapter -> autonomous scheduler shutdown (no armed timers). */
    dispatch_win(&st, (im_event){ .kind = IM_DPI_CHANGED, .dpi = 144, .scale = 1.5f, .timestamp_ms = lv_ts + 30u });
    walk_check(&fail, st.router.scale == (3 * IM_ONE) / 2, "dpi change 144");
    st.virtual_now_ms = lv_ts + 40u;
    dispatch_win(&st, (im_event){ .kind = IM_WINDOW_FOCUS_LOST, .timestamp_ms = st.virtual_now_ms });
    walk_check(&fail, !st.textbox.blink.visible, "focus lost hides caret");
    (void)pump_gallery_ticks(&st, &window, 600u, 80u);
    walk_check(&fail, !st.timer_armed && st.timer_cancels > 0u, "idle scheduler shutdown");
    uint32_t idle_d = 0u;
    walk_check(&fail, !im_textbox_next_delay_ms(&st.textbox, st.virtual_now_ms, &idle_d), "textbox no next delay");

    /* With animations idle, deliver a one-shot just before a known blink deadline. */
    im_caret_blink_set_focus(&st.textbox.blink, &st.host, true, st.virtual_now_ms);
    st.textbox.blink.steady = false;
    st.textbox.blink.period_ms = 500u;
    gallery_schedule_timers(&st, st.virtual_now_ms);
    walk_check(&fail, st.timer_armed && st.armed_delay_ms == 500u, "next blink wake armed");
    st.virtual_now_ms += 499u;
    gallery_tick(&window);
    walk_check(&fail, st.textbox.blink.visible, "early wake preserved caret");
    walk_check(&fail, st.timer_armed && st.armed_delay_ms == 1u, "early wake rearmed remaining millisecond");
    st.virtual_now_ms++;
    gallery_tick(&window);
    walk_check(&fail, !st.textbox.blink.visible, "rearmed deadline flipped caret");
    im_caret_blink_set_focus(&st.textbox.blink, &st.host, false, st.virtual_now_ms);
    gallery_schedule_timers(&st, st.virtual_now_ms);
    walk_check(&fail, !st.timer_armed, "rearmed caret stopped on focus loss");

    gallery_destroy_ui(&st);
    if (fail > 0) {
        (void)im_print("gallery --walk: FAILED\n");
        return 1;
    }
    (void)im_print("gallery --walk: ok (button=3 toggle=on text=OK list=99999 dpi=144)\n");
    return 0;
}

/* ---- Production Windows timer delivery walk (--walk-timed) ---- */
typedef struct timed_walk_state {
    gallery_state g;
    int stage;
    int clicks_before;
    uint32_t stage_start_ms;
    bool blink_initial_vis;
    bool saw_repeat_clicks;
    bool saw_blink_or_steady;
    bool saw_idle_cancel;
    bool passed;
} timed_walk_state;

static void timed_walk_paint(im_window *window, im_canvas *canvas) {
    timed_walk_state *tw = (timed_walk_state *)window->user;
    gallery_paint(window, canvas);
    if (tw->stage == 0 && tw->g.initialized) {
        uint32_t now_ms = im_host_now_ms(&tw->g.host);
        tw->stage = 1;
        tw->stage_start_ms = now_ms;
        /* Stage 1: hold RepeatButton through production router so real Windows WM_TIMER delivers repeat clicks. */
        im_button_set_repeat(&tw->g.button, true, 120u, 33u);
        tw->clicks_before = tw->g.button_clicks;
        int bx = (int)(40.0f * canvas->scale + 0.5f);
        int by = (int)(40.0f * canvas->scale + 0.5f);
        im_event down = { .kind = IM_POINTER_DOWN, .x = bx, .y = by, .timestamp_ms = now_ms };
        (void)gallery_event(window, &down);
    } else if (tw->stage == 3 && !tw->g.timer_armed && !window->frame_timer_active && !tw->g.sched.pending_request) {
        tw->saw_idle_cancel = true;
        tw->passed = tw->saw_repeat_clicks && tw->saw_blink_or_steady && tw->saw_idle_cancel;
        (void)im_window_close(window);
    } else if (tw->stage >= 1 && (im_host_now_ms(&tw->g.host) - tw->stage_start_ms) > 3000u) {
        (void)im_window_close(window);
    }
}

static bool timed_walk_event(im_window *window, const im_event *wev) {
    /* Ignore ambient OS input/focus events during scripted --walk-timed (e.g. desktop WM_MOUSEMOVE pausing RepeatButton). */
    (void)window;
    (void)wev;
    return false;
}

static void timed_walk_begin_stage3(timed_walk_state *tw, im_window *window, uint32_t now_ms) {
    tw->saw_blink_or_steady = true;
    /* Stage 3: send IM_WINDOW_FOCUS_LOST, let any focus-out transition finish, then verify idle scheduler shutdown. */
    tw->stage = 3;
    tw->stage_start_ms = now_ms;
    im_event lost = { .kind = IM_WINDOW_FOCUS_LOST, .timestamp_ms = now_ms };
    (void)gallery_event(window, &lost);
    if (!tw->g.timer_armed && !window->frame_timer_active && !tw->g.sched.pending_request) {
        tw->saw_idle_cancel = true;
        tw->passed = tw->saw_repeat_clicks && tw->saw_blink_or_steady && tw->saw_idle_cancel;
        (void)im_window_close(window);
    } else if (tw->g.sched.pending_request) {
        (void)im_window_invalidate(window, 0, 0, 4096, 4096);
    }
}

static void timed_walk_tick(im_window *window) {
    timed_walk_state *tw = (timed_walk_state *)window->user;
    gallery_tick(window);
    uint32_t now_ms = im_host_now_ms(&tw->g.host);
    if (tw->stage == 1) {
        if (tw->g.button_clicks >= tw->clicks_before + 3) {
            tw->saw_repeat_clicks = true;
            float sc = tw->g.router.scale > 0 ? (float)tw->g.router.scale / (float)IM_ONE : 1.0f;
            int bx = (int)(40.0f * sc + 0.5f), by = (int)(40.0f * sc + 0.5f);
            int tx = (int)(40.0f * sc + 0.5f), ty = (int)(140.0f * sc + 0.5f);
            im_event up = { .kind = IM_POINTER_UP, .x = bx, .y = by, .timestamp_ms = now_ms };
            (void)gallery_event(window, &up);
            im_button_set_repeat(&tw->g.button, false, 0u, 0u);
            /* Stage 2: focus TextBox and wait for real Windows timer caret blink (or steady mode). */
            im_event clk = { .kind = IM_POINTER_DOWN, .x = tx, .y = ty, .timestamp_ms = now_ms };
            (void)gallery_event(window, &clk);
            clk.kind = IM_POINTER_UP;
            (void)gallery_event(window, &clk);
            tw->blink_initial_vis = tw->g.textbox.blink.visible;
            tw->stage = 2;
            tw->stage_start_ms = now_ms;
            if (tw->g.textbox.blink.steady) {
                timed_walk_begin_stage3(tw, window, now_ms);
            }
        } else if (now_ms - tw->stage_start_ms > 2000u) {
            (void)im_window_close(window);
        }
    } else if (tw->stage == 2) {
        if (tw->g.textbox.blink.steady || tw->g.textbox.blink.visible != tw->blink_initial_vis) {
            timed_walk_begin_stage3(tw, window, now_ms);
        } else if (now_ms - tw->stage_start_ms > 2500u) {
            (void)im_window_close(window);
        }
    } else if (tw->stage == 3) {
        if (!tw->g.timer_armed && !window->frame_timer_active && !tw->g.sched.pending_request) {
            tw->saw_idle_cancel = true;
            tw->passed = tw->saw_repeat_clicks && tw->saw_blink_or_steady && tw->saw_idle_cancel;
            (void)im_window_close(window);
        } else if (now_ms - tw->stage_start_ms > 1500u) {
            (void)im_window_close(window);
        }
    }
}

static void print_u32_local(uint32_t v);

static int run_gallery_walk_timed(void) {
    timed_walk_state tw = {0};
    im_window window = {
        .title = L"Impossible UI Gallery (Timed)", .width = 480, .height = 420,
        .user = &tw, .paint = timed_walk_paint, .event = timed_walk_event, .tick = timed_walk_tick
    };
    bool ok = im_window_run(&window, false);
    gallery_destroy_ui(&tw.g);
    if (!ok || !tw.passed) {
        (void)im_print("gallery --walk-timed: FAILED (ok=");
        print_u32_local(ok ? 1u : 0u);
        (void)im_print(" stage="); print_u32_local((uint32_t)tw.stage);
        (void)im_print(" clicks="); print_u32_local((uint32_t)tw.g.button_clicks);
        (void)im_print(" ticks="); print_u32_local(tw.g.tick_count);
        (void)im_print(" armed="); print_u32_local(tw.g.timer_armed ? 1u : 0u);
        (void)im_print(" pend="); print_u32_local(tw.g.sched.pending_request ? 1u : 0u);
        if (!tw.saw_repeat_clicks) (void)im_print(" no-repeat");
        if (!tw.saw_blink_or_steady) (void)im_print(" no-blink");
        if (!tw.saw_idle_cancel) (void)im_print(" no-idle-cancel");
        (void)im_print(")\n");
        return 1;
    }
    (void)im_print("gallery --walk-timed: ok\n");
    return 0;
}

/* ---- Native Windows clipboard 5-payload TextBox probe (--textbox-native-probe) ---- */
static void print_u32_local(uint32_t v) {
    char buf[16];
    int n = 0;
    do { buf[n++] = (char)('0' + (v % 10u)); v /= 10u; } while (v > 0u && n < 15);
    char out[16];
    for (int i = 0; i < n; i++) out[i] = buf[n - 1 - i];
    out[n] = '\0';
    (void)im_print(out);
}

static void print_json_escaped(const char *s, size_t len) {
    char one[2] = { 0, 0 };
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"') (void)im_print("\\\"");
        else if (c == '\\') (void)im_print("\\\\");
        else if (c == '\r') (void)im_print("\\r");
        else if (c == '\n') (void)im_print("\\n");
        else { one[0] = (char)c; (void)im_print(one); }
    }
}

static void emit_probe_step(const char *name, const im_textbox *tb, bool comma) {
    uint32_t ss = 0u, sl = 0u;
    size_t tlen = 0u;
    const char *txt = im_textbox_text(tb, &tlen);
    im_textbox_selection_utf16(tb, &ss, &sl);
    if (comma) (void)im_print(",");
    (void)im_print("{\"step\":\""); (void)im_print(name);
    (void)im_print("\",\"text\":\""); print_json_escaped(txt, tlen);
    (void)im_print("\",\"sel_start\":"); print_u32_local(ss);
    (void)im_print(",\"sel_len\":"); print_u32_local(sl);
    (void)im_print("}");
}

static int run_textbox_native_probe(void) {
    im_window window = { .title = L"Probe", .width = 320, .height = 120 };
    im_host host;
    im_win_host_init(&host, &window);
    if (!im_win_host_add_clipboard(&host)) return 1;
    im_appearance app;
    im_appearance_defaults(&app);
    im_allocator alloc = im_host_allocator(&host);
    im_rect r = { (im_fixed)(0), (im_fixed)(0), (im_fixed)(200 * IM_ONE), (im_fixed)(32 * IM_ONE) };
    bool rep = false;

    im_textbox tb;
    if (!im_textbox_init(&tb, alloc, &host, &app.palette)) return 1;
    im_textbox_set_focus(&tb, true, 0u);
    (void)im_print("{\"steps\":[");

    /* 0. Empty real Windows clipboard paste: atomic no-op preserving selection and text. */
    (void)im_textbox_set_text(&tb, "Keep", 4u, 5u);
    im_input_event ev = { .kind = IM_INPUT_KEY_DOWN, .key = 'A', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 6u, &rep);
    ev.key = 'V';
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 7u, &rep);
    emit_probe_step("empty_clipboard_paste", &tb, false);

    /* 1. Hello: Ctrl+A -> Ctrl+X -> Ctrl+V -> Ctrl+Z -> Ctrl+Y through real Windows clipboard. */
    (void)im_textbox_set_text(&tb, "Hello", 5u, 10u);
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'A', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 20u, &rep);
    emit_probe_step("hello_sel_all", &tb, true);
    ev.key = 'X';
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 30u, &rep);
    emit_probe_step("hello_cut", &tb, true);
    ev.key = 'V';
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 40u, &rep);
    emit_probe_step("hello_paste", &tb, true);
    ev.key = 'Z';
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 50u, &rep);
    emit_probe_step("hello_undo", &tb, true);
    ev.key = 'Y';
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 60u, &rep);
    emit_probe_step("hello_redo", &tb, true);

    /* 2. Single-line CRLF truncation: seed real clipboard with "Line1\r\nLine2", paste into empty single-line TextBox -> "Line1". */
    (void)im_textbox_set_text(&tb, "", 0u, 70u);
    (void)im_host_clipboard_set_utf8(&host, "Line1\r\nLine2", 12u);
    ev = (im_input_event){ .kind = IM_INPUT_KEY_DOWN, .key = 'V', .mods = IM_INPUT_MOD_CTRL };
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 80u, &rep);
    emit_probe_step("crlf_single_line_paste", &tb, true);

    /* 3. Non-BMP supplementary UTF-16 surrogate pair: "A\xF0\x9F\x98\x80B" (4 UTF-16 code units). */
    const char nonbmp[] = "A\xF0\x9F\x98\x80" "B";
    (void)im_textbox_set_text(&tb, "", 0u, 90u);
    (void)im_host_clipboard_set_utf8(&host, nonbmp, 6u);
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 100u, &rep);
    ev.key = 'A';
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 110u, &rep);
    emit_probe_step("nonbmp_paste_sel_all", &tb, true);

    /* 4. MaxLength=4 clamping on paste of "123456" -> "1234". */
    im_textbox_set_max_length(&tb, 4u);
    (void)im_textbox_set_text(&tb, "", 0u, 120u);
    (void)im_host_clipboard_set_utf8(&host, "123456", 6u);
    ev.key = 'V';
    (void)im_textbox_handle_event(&tb, &ev, r, IM_ONE, NULL, 130u, &rep);
    emit_probe_step("maxlength_4_paste", &tb, true);
    im_textbox_set_max_length(&tb, 0u);

    (void)im_print("]}\n");
    im_textbox_destroy(&tb);
    return 0;
}

int im_main(void) {
    bool one_frame = im_has_argument(L"--one-frame");
    bool walk = im_has_argument(L"--walk");
    bool native_clip = im_has_argument(L"--walk-native-clipboard");
    if (im_has_argument(L"--walk-timed")) {
        return run_gallery_walk_timed();
    }
    if (im_has_argument(L"--textbox-native-probe")) {
        return run_textbox_native_probe();
    }
    if (walk || native_clip) {
        return run_gallery_walk(native_clip);
    }
    gallery_state st = {0};
    im_window window = {
        .title = L"Impossible UI Gallery", .width = 480, .height = 420,
        .user = &st, .paint = gallery_paint, .event = gallery_event, .tick = gallery_tick
    };
    st.walk_caption = im_has_argument(L"--walk-caption") && one_frame;
    st.caption_probe = im_has_argument(L"--caption-probe");
    st.show_caption = im_has_argument(L"--title-bar");
    if (st.show_caption) {
        window.width = st.caption_probe ? 800 : 720;
        if (st.caption_probe) window.theme_mode = IM_WINDOW_THEME_LIGHT;
        window.height = 452;
        im_title_bar_init(&st.caption);
        st.caption.request = gallery_caption_action;
        st.caption.ctx = &st;
    }
    bool ok = im_window_run(&window, one_frame);
    if (st.show_caption) {
        ok = ok && st.caption_painted && !st.walk_caption && !st.walk_failed;
        if (ok && one_frame) (void)im_print("gallery --title-bar: ok\n");
    }
    gallery_destroy_ui(&st);
    return ok ? 0 : 1;
}
