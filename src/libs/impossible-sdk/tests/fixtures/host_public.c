/* This program is shared by the Windows SDK import test and the portable test host. */
#include <impossible/window.h>

static bool drew;
static void draw(im_window *window, im_canvas *canvas) {
    (void)window;
    drew = true;
    for (int i = 0; i < canvas->width * canvas->height; ++i) canvas->pixels[i] = 0x00202428u;
}

int im_main(void) {
    im_monitor display;
    im_window view = {.paint=draw};
    if (!im_window_monitor(0, &display) || !display.primary || display.width < 1 || display.height < 1) return 1;
    if (im_window_monitor(UINT32_MAX, &display) || !display.primary) return 2;
    int x = 9;
    if (im_window_pointer_position(&x, NULL) || x != 9) return 3;
    if (im_window_open_child(&view, 0) || im_window_open_owned(&view, 0)) return 4;
    if (im_window_open_fullscreen(&view, UINT32_MAX) || im_window_hide_cursor(&view, true)) return 5;
#ifdef _WIN32
    /* The private desktop is deliberately unable to acquire the foreground. */
    if (im_window_open_fullscreen(&view, 0) || !drew || view.state ||
        im_window_last_error(&view) != IM_WINDOW_ERR_CREATE_FAILED || im_window_hide_cursor(&view, true)) return 9;
    return 0;
#else
    unsigned index = im_window_monitor(1, &display) ? 1 : 0;
    if (!im_window_open_fullscreen(&view, index)) return 6;
    if (!drew || !im_window_hide_cursor(&view, true) || !im_window_hide_cursor(&view, false)) return 7;
    if (!im_window_close(&view) || im_window_hide_cursor(&view, true)) return 8;
    return 0;
#endif
}
