/* In-memory display host for the same public consumer, without a desktop or system handles. */
#include "../../src/monitor_lookup.h"
#include <stdlib.h>

static struct im_window_state { int open; } state;
static im_monitor screens[] = {{-1920, -200, 1920, 1080, 144, false}, {0, 0, 2560, 1440, 60, true}};
static int count = 2;
static im_window *fullscreen;
static bool hidden;
static float painted_scale;

bool im_window_monitor(unsigned index, im_monitor *out) {
    monitor_lookup query = {.index = index};
    if (!out) return false;
    for (int i = 0; i < count; ++i) {
        im_monitor m = screens[i];
        if (!im_monitor_select(&query, m.primary)) continue;
        im_monitor_bounds(&query, m.x, m.y, m.x + m.width, m.y + m.height, m.refresh_hz);
        if (!query.result.width) return false;
        *out = query.result;
        return true;
    }
    return false;
}

bool im_window_pointer_position(int *x, int *y) {
    if (!x || !y) return false;
    *x = -100;
    *y = 30;
    return true;
}

static bool open_view(im_window *view, int width, int height, float scale) {
    if (!view || !view->paint || view->state || width <= 0 || height <= 0) return false;
    im_canvas canvas = {.width=width, .height=height, .scale=scale, .full_redraw=true};
    canvas.pixels = calloc((size_t)width * height, sizeof *canvas.pixels);
    if (!canvas.pixels) return false;
    view->state = &state;
    view->paint(view, &canvas);
    painted_scale = canvas.scale;
    free(canvas.pixels);
    return view->state != NULL;
}

bool im_window_open_fullscreen(im_window *view, unsigned index) {
    im_monitor m;
    if (!im_window_monitor(index, &m) || !open_view(view, m.width, m.height, m.primary ? 1.0f : 1.5f)) return false;
    fullscreen = view;
    return true;
}

bool im_window_open_child(im_window *view, uintptr_t parent) {
    return parent == 1 && open_view(view, 160, 120, 1);
}

bool im_window_open_owned(im_window *view, uintptr_t owner) {
    return owner == 1 && view && open_view(view, view->width, view->height, 1);
}

bool im_window_hide_cursor(im_window *view, bool hide) {
    if (!view || view != fullscreen) return false;
    hidden = hide;
    return true;
}

bool im_window_close(im_window *view) {
    if (!view || !view->state) return false;
    if (view == fullscreen) {
        fullscreen = NULL;
        hidden = false;
    }
    view->state = NULL;
    return true;
}

int main(void) {
    im_monitor m;
    if (!im_window_monitor(1, &m) || m.x != -1920 || m.y != -200 || m.primary || m.refresh_hz != 144) return 10;
    if (im_main() || painted_scale != 1.5f) return 14;
    screens[0] = (im_monitor){-1080, 0, 1080, 1920, 1, false};
    if (!im_window_monitor(1, &m) || m.width != 1080 || m.height != 1920 || m.refresh_hz != 0) return 11;
    screens[0] = screens[1];
    count = 1;
    if (im_window_monitor(1, &m) || m.height != 1920) return 12;
    int rc = im_main();
    return hidden || fullscreen ? 13 : rc;
}
