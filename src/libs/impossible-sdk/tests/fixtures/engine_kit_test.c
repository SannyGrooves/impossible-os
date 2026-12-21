/* Test-driver adapter implementing tests/fixtures/engine_alt_test.h over the kit's real
   tree, focus, host, and resources engines. */
#include "engine_alt_test.h"
#include "focus.h"
#include "host.h"
#include "resources.h"
#include "tree.h"

#define KIT_CLIP_CAP 4096u

struct im_eng_test_ctx {
    im_allocator alloc;
    im_tree tree;
    im_node *root;
    im_focus_manager focus;
    im_host host;
    char clip[KIT_CLIP_CAP];
    size_t clip_len;
    bool fail_get;
    bool fail_set;
    bool bogus_len;
    uint32_t caret_blink_ms;
};

static void kit_zero(void *p, size_t n) {
    uint8_t *b = (uint8_t *)p;
    for (size_t i = 0u; i < n; i++) b[i] = 0u;
}

static void kit_copy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0u; i < n; i++) d[i] = s[i];
}

static im_host_result kit_clip_get(IM_CONTEXT void *vctx, char *buf, size_t cap, size_t *out_len) {
    im_eng_test_ctx *c = (im_eng_test_ctx *)vctx;
    if (!c) return IM_HOST_UNSUPPORTED;
    if (c->fail_get) return IM_HOST_FAILED;
    if (c->bogus_len) {
        if (out_len) *out_len = (size_t)-1;
        return IM_HOST_OK;
    }
    if (!buf) {
        if (out_len) *out_len = c->clip_len;
        return IM_HOST_OK;
    }
    if (cap == 0u) return IM_HOST_INVALID;
    size_t n = c->clip_len;
    if (n > cap - 1u) n = cap - 1u;
    if (n > 0u) kit_copy(buf, c->clip, n);
    buf[n] = '\0';
    if (out_len) *out_len = c->clip_len;
    return IM_HOST_OK;
}

static im_host_result kit_clip_set(IM_CONTEXT void *vctx, const char *utf8, size_t len) {
    im_eng_test_ctx *c = (im_eng_test_ctx *)vctx;
    if (!c) return IM_HOST_UNSUPPORTED;
    if (c->fail_set) return IM_HOST_FAILED;
    if (!utf8 && len > 0u) return IM_HOST_INVALID;
    if (len > KIT_CLIP_CAP) return IM_HOST_FAILED;
    if (len > 0u) kit_copy(c->clip, utf8, len);
    c->clip_len = len;
    return IM_HOST_OK;
}

static im_host_result kit_caret_blink(IM_CONTEXT void *vctx, uint32_t *out_ms) {
    im_eng_test_ctx *c = (im_eng_test_ctx *)vctx;
    if (!c || !out_ms) return IM_HOST_UNSUPPORTED;
    *out_ms = c->caret_blink_ms ? c->caret_blink_ms : IM_HOST_DEFAULT_CARET_BLINK_MS;
    return IM_HOST_OK;
}

bool im_eng_test_init(im_eng_test_ctx **out_ctx, im_allocator alloc, const im_palette *palette) {
    (void)palette;
    if (!out_ctx || !alloc.alloc || !alloc.free) return false;
    im_eng_test_ctx *c = (im_eng_test_ctx *)alloc.alloc(alloc.ctx, sizeof(*c));
    if (!c) return false;
    kit_zero(c, sizeof(*c));
    c->alloc = alloc;
    c->caret_blink_ms = IM_HOST_DEFAULT_CARET_BLINK_MS;
    if (!im_tree_init(&c->tree, alloc)) {
        alloc.free(alloc.ctx, c, sizeof(*c));
        return false;
    }
    c->root = im_tree_create_node(&c->tree, IM_ELEM_GRID, "root");
    if (!c->root || !im_focus_init(&c->focus, &c->tree)) {
        im_tree_destroy(&c->tree);
        alloc.free(alloc.ctx, c, sizeof(*c));
        return false;
    }
    c->tree.root = c->root;
    c->host.version = IM_HOST_VERSION;
    c->host.size = (uint32_t)sizeof(im_host);
    c->host.ctx = c;
    c->host.clipboard_get_utf8 = kit_clip_get;
    c->host.clipboard_set_utf8 = kit_clip_set;
    c->host.caret_blink_ms = kit_caret_blink;
    *out_ctx = c;
    return true;
}

void im_eng_test_destroy(im_eng_test_ctx *ctx) {
    if (!ctx) return;
    im_allocator a = ctx->alloc;
    im_focus_destroy(&ctx->focus);
    im_tree_destroy(&ctx->tree);
    a.free(a.ctx, ctx, sizeof(*ctx));
}

im_node *im_eng_test_create_node(im_eng_test_ctx *ctx, im_node *parent, im_rect logical_rect) {
    if (!ctx) return NULL;
    im_node *n = im_tree_create_node(&ctx->tree, IM_ELEM_BORDER, "ctrl");
    if (!n) return NULL;
    if (!im_tree_append_child(&ctx->tree, parent ? parent : ctx->root, n)) return NULL;
    n->absolute_rect = logical_rect;
    return n;
}

void im_eng_test_node_set_rtl(im_eng_test_ctx *ctx, im_node *node, bool rtl) {
    (void)ctx;
    if (node) im_node_set_flow_direction(node, rtl ? IM_FLOW_RTL : IM_FLOW_LTR);
}

void im_eng_test_node_set_theme(im_eng_test_ctx *ctx, im_node *node, enum im_theme theme) {
    (void)ctx;
    if (node) im_node_set_requested_theme(node, (theme == IM_LIGHT) ? IM_REQ_THEME_LIGHT : IM_REQ_THEME_DARK);
}

void im_eng_test_node_set_corner_radius(im_eng_test_ctx *ctx, im_node *node, im_fixed r) {
    (void)ctx;
    if (!node) return;
    im_fixed vals[4] = { r, r, r, r };
    (void)im_resources_set_value_override(&ctx->tree, node, IM_REQ_THEME_DEFAULT, IM_VALUE_ControlCornerRadius, vals);
}

im_focus_manager *im_eng_test_focus(im_eng_test_ctx *ctx) {
    return ctx ? &ctx->focus : NULL;
}

im_node *im_eng_test_focused_node(im_eng_test_ctx *ctx) {
    return ctx ? ctx->focus.focused : NULL;
}

im_host *im_eng_test_host(im_eng_test_ctx *ctx) {
    return ctx ? &ctx->host : NULL;
}

void im_eng_test_clipboard_seed(im_eng_test_ctx *ctx, const char *utf8, size_t len) {
    if (!ctx) return;
    size_t n = (len < KIT_CLIP_CAP) ? len : KIT_CLIP_CAP;
    if (n > 0u && utf8) kit_copy(ctx->clip, utf8, n);
    ctx->clip_len = n;
}

size_t im_eng_test_clipboard_read(im_eng_test_ctx *ctx, char *buf, size_t cap) {
    if (!ctx) return 0u;
    size_t n = ctx->clip_len;
    if (buf && cap > 0u) {
        size_t c = (n < cap - 1u) ? n : (cap - 1u);
        if (c > 0u) kit_copy(buf, ctx->clip, c);
        buf[c] = '\0';
    }
    return n;
}

void im_eng_test_clipboard_fault(im_eng_test_ctx *ctx, bool fail_get, bool fail_set, bool bogus_len) {
    if (!ctx) return;
    ctx->fail_get = fail_get;
    ctx->fail_set = fail_set;
    ctx->bogus_len = bogus_len;
}

void im_eng_test_set_caret_blink_ms(im_eng_test_ctx *ctx, uint32_t ms) {
    if (ctx) ctx->caret_blink_ms = ms;
}
