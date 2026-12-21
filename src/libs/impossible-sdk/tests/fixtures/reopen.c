/* One im_window opened twice, after a failed open, and rejecting nested re-entry. */
#include <impossible/window.h>

typedef struct reopen_ctx {
    int frames;
    bool nested_rejected;
} reopen_ctx;

static void paint(im_window *window, im_canvas *canvas) {
    (void)canvas;
    reopen_ctx *ctx = (reopen_ctx *)window->user;
    if (ctx->frames == 0) {
        /* Calling im_window_run on an already-active window must fail without corrupting outer run. */
        ctx->nested_rejected = !im_window_run(window, true);
    }
    ++ctx->frames;
}

int im_main(void) {
    reopen_ctx ctx = {.frames = 0, .nested_rejected = false};
    im_window window = {.title = L"Reopen", .width = 0x7FFFFFFF, .height = 100, .user = &ctx, .paint = paint};
    /* Failure-then-retry on the same im_window value leaves state NULL and allows a valid open next. */
    if (im_window_run(&window, true)) return 3;
    if (window.state != NULL) return 4;
    if (im_window_run(NULL, true)) return 5;

    window.width = 160;
    if (!im_window_run(&window, true)) return 1;
    if (window.state != NULL) return 6;
    if (!ctx.nested_rejected) return 7;
    int first = ctx.frames;
    if (!im_window_run(&window, true)) return 2;
    if (window.state != NULL) return 8;
    return (first > 0 && ctx.frames > first) ? 0 : 9;
}
