/* A gradient with a spot of light under the pointer, plus live appearance-driven accent, contrast panel, and tree text.
   --one-frame draws once and leaves. */
#include <impossible/fonts.h>
#include <impossible/win_host.h>
#include <impossible/window.h>
#include "draw.h"
#include "font.h"
#include "host.h"
#include "layout.h"
#include "material.h"
#include "resources.h"
#include "states.h"
#include "text.h"
#include "tree.h"

typedef struct state {
    int x, y;
    uint32_t last_ms;
    im_host host;
    im_win_font_buffer font_buf;
    im_font font;
    bool has_font;
    im_tree tree;
    im_node *panel;
    im_node *label;
    bool has_tree;
} state;

static uint32_t lift(int base, int light) {
    int value = base + light;
    return (uint32_t)(value > 255 ? 255 : value);
}

static void fill_bar(im_canvas *canvas, int x0, int y0, int x1, int y1, uint32_t argb) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > canvas->width) x1 = canvas->width;
    if (y1 > canvas->height) y1 = canvas->height;
    for (int y = y0; y < y1; y++) {
        uint32_t *row = canvas->pixels + (size_t)y * (size_t)canvas->width;
        for (int x = x0; x < x1; x++) {
            row[x] = argb;
        }
    }
}

static void ensure_sample_ui(state *at) {
    if (!at->has_font) {
        if (im_win_fonts_find_family("Segoe UI", &at->font_buf) ||
            im_win_fonts_find_family("Consolas", &at->font_buf)) {
            if (im_font_init_face(&at->font, at->font_buf.data, at->font_buf.size, at->font_buf.face_index)) {
                at->has_font = true;
            } else {
                im_win_font_buffer_free(&at->font_buf);
            }
        }
    }
    if (!at->has_tree) {
        if (im_tree_init(&at->tree, im_host_allocator(&at->host))) {
            at->panel = im_tree_create_node(&at->tree, IM_ELEM_BORDER, "Panel");
            at->label = im_tree_create_node(&at->tree, IM_ELEM_TEXT_BLOCK, "Label");
            if (at->panel && at->label && im_tree_append_child(&at->tree, at->panel, at->label)) {
                at->panel->padding = (im_thickness){ 10 * IM_ONE, 10 * IM_ONE, 10 * IM_ONE, 10 * IM_ONE };
                at->panel->border_thickness = (im_thickness){ IM_ONE, IM_ONE, IM_ONE, IM_ONE };
                at->panel->margin = (im_thickness){ 16 * IM_ONE, 20 * IM_ONE, 16 * IM_ONE, 0 };
                at->panel->h_align = IM_ALIGN_STRETCH;
                at->panel->v_align = IM_ALIGN_START;
                at->label->font_size = 14 * IM_ONE;
                at->label->h_align = IM_ALIGN_STRETCH;
                if (at->has_font) {
                    im_node_set_text(at->label, &at->font, "Impossible SDK", 14u);
                }
                at->tree.root = at->panel;
                at->has_tree = true;
            } else {
                im_tree_destroy(&at->tree);
                at->panel = NULL;
                at->label = NULL;
            }
        }
    }
    if (at->has_tree && at->has_font && at->label && !at->label->text_font) {
        im_node_set_text(at->label, &at->font, "Impossible SDK", 14u);
    }
}

static void paint(im_window *window, im_canvas *canvas) {
    state *at = window->user;
    at->last_ms = im_host_now_ms(&at->host);
    ensure_sample_ui(at);
    im_appearance app;
    (void)im_host_appearance(&at->host, &app);
    bool transparency = app.transparency_enabled;
    im_palette pal = app.palette;
    im_material_region reg;
    im_material_resolve(IM_MATERIAL_MICA, NULL, &pal, transparency, window->backdrop_active, &reg);
    reg.bounds = reg.device_bounds = (im_rect){0, 0, canvas->width * IM_ONE, canvas->height * IM_ONE};
    reg.clip_left = reg.clip_top = 0;
    reg.clip_right = canvas->width;
    reg.clip_bottom = canvas->height;
    reg.opacity = 255u;
    /* The whole client is the window's Mica: the host asks Windows for it, or keeps the fallback colour. */
    im_material_list frame = {.items = &reg, .count = 1u, .cap = 1u};
    (void)im_host_present_materials(&at->host, &frame);
    bool see_through = window->backdrop_active && !reg.uses_fallback;
    uint32_t base_rgb = reg.fallback_argb & 0x00FFFFFFu;
    int br = (int)((base_rgb >> 16) & 0xFFu);
    int bg = (int)((base_rgb >> 8) & 0xFFu);
    int bb = (int)(base_rgb & 0xFFu);
    int reach = (int)(180.0f * canvas->scale);
    for (int y = 0; y < canvas->height; y++) {
        for (int x = 0; x < canvas->width; x++) {
            long long dx = x - at->x, dy = y - at->y, limit = (long long)reach * reach;
            long long near = limit - dx * dx - dy * dy;
            int light = near > 0 && limit ? (int)(near * 90 / limit) : 0;
            uint32_t *px = &canvas->pixels[(size_t)y * (size_t)canvas->width + (size_t)x];
            if (see_through) {
                /* Premultiplied white light over the Mica Windows draws behind the client. */
                uint32_t a = (uint32_t)light;
                *px = a << 24 | a << 16 | a << 8 | a;
            } else {
                *px = 0xFF000000u | lift(br, light) << 16 | lift(bg, light) << 8 | lift(bb, light);
            }
        }
    }
    /* Accent header bar, contrast-aware panel with border, and tree-scaled text driven by im_resources_apply_appearance. */
    uint32_t accent = (pal.theme == IM_CONTRAST) ? pal.slot[IM_SLOT_COLOR_HIGHLIGHT] : pal.slot[IM_SLOT_ACCENT];
    uint32_t panel_bg = (pal.theme == IM_CONTRAST) ? pal.slot[IM_SLOT_COLOR_WINDOW]
                        : (pal.theme == IM_LIGHT ? 0xFFF9F9F9u : 0xFF2B2B2Bu);
    uint32_t panel_border = (pal.theme == IM_CONTRAST) ? pal.slot[IM_SLOT_COLOR_WINDOW_TEXT]
                            : (pal.theme == IM_LIGHT ? 0xFFE5E5E5u : 0xFF3F3F3Fu);
    int bar_h = (int)(8.0f * canvas->scale + 0.5f);
    if (bar_h < 2) bar_h = 2;
    fill_bar(canvas, 0, 0, canvas->width, bar_h, 0xFF000000u | (accent & 0x00FFFFFFu));

    if (at->has_tree) {
        im_fixed dpi_scale = (im_fixed)(canvas->scale * (float)IM_ONE + 0.5f);
        if (dpi_scale <= 0) dpi_scale = IM_ONE;
        im_fixed avail_w = (im_fixed)((((int64_t)canvas->width << 32)) / (int64_t)dpi_scale);
        im_fixed avail_h = (im_fixed)((((int64_t)canvas->height << 32)) / (int64_t)dpi_scale);
        (void)im_resources_apply_appearance(&at->tree, at->panel, &app, at->last_ms);
        im_layout_run(&at->tree, at->panel, avail_w, avail_h, dpi_scale);
        int px0 = (int)(((int64_t)at->panel->absolute_rect.left * (int64_t)dpi_scale + (1LL << 31)) >> 32);
        int py0 = (int)(((int64_t)at->panel->absolute_rect.top * (int64_t)dpi_scale + (1LL << 31)) >> 32);
        int px1 = (int)(((int64_t)at->panel->absolute_rect.right * (int64_t)dpi_scale + (1LL << 31)) >> 32);
        int py1 = (int)(((int64_t)at->panel->absolute_rect.bottom * (int64_t)dpi_scale + (1LL << 31)) >> 32);
        int bdr = (int)(1.0f * canvas->scale + 0.5f);
        if (bdr < 1) bdr = 1;
        fill_bar(canvas, px0, py0, px1, py1, 0xFF000000u | (panel_border & 0x00FFFFFFu));
        fill_bar(canvas, px0 + bdr, py0 + bdr, px1 - bdr, py1 - bdr, 0xFF000000u | (panel_bg & 0x00FFFFFFu));
        im_surface surf = {
            .pixels = canvas->pixels,
            .width = canvas->width,
            .height = canvas->height,
            .stride = canvas->width,
            .scale = dpi_scale,
        };
        (void)im_states_draw_text_node(&pal, at->label, &surf, im_host_allocator(&at->host));
    }
}

static bool event(im_window *window, const im_event *event) {
    /* Leaving IM_THEME_CHANGED unhandled triggers the default full-client repaint for the new palette. */
    if (event->kind != IM_POINTER_MOVE) return false;
    state *at = window->user;
    at->x = event->x;
    at->y = event->y;
    im_host_set_cursor(&at->host, IM_CURSOR_HAND);
    return true;
}

int im_main(void) {
    state at = {.x = 240, .y = 160};
    im_window window = {
        .title = L"Impossible SDK", .width = 640, .height = 400,
        .user = &at, .paint = paint, .event = event, .backdrop = IM_BACKDROP_MICA
    };
    im_win_host_init(&at.host, &window);
    if (im_host_set_cursor(&at.host, IM_CURSOR_ARROW) != IM_HOST_OK ||
        im_host_require(&at.host, "now_ms", NULL) != IM_HOST_OK) return 1;
    bool ok = im_window_run(&window, im_has_argument(L"--one-frame"));
    if (at.has_tree) im_tree_destroy(&at.tree);
    if (at.has_font) im_win_font_buffer_free(&at.font_buf);
    return ok ? 0 : 1;
}
