/* Shared test-harness helpers for running the four-control suite on BOTH the kit engine
   (ui/engine_kit.c) and the independent second engine (tests/fixtures/engine_alt.c). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "engine.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque test-driver fixture context backed by either the kit engine or the alternate engine. */
typedef struct im_eng_test_ctx im_eng_test_ctx;

/* Initialize a test engine context using allocator alloc and initial palette. */
bool im_eng_test_init(im_eng_test_ctx **out_ctx, im_allocator alloc, const im_palette *palette);

/* Destroy a test engine context and free all resources. */
void im_eng_test_destroy(im_eng_test_ctx *ctx);

/* Create a node (optional parent) with logical arranged rect. */
im_node *im_eng_test_create_node(im_eng_test_ctx *ctx, im_node *parent, im_rect logical_rect);

/* Set a node's RTL flow direction. */
void im_eng_test_node_set_rtl(im_eng_test_ctx *ctx, im_node *node, bool rtl);

/* Set a subtree theme override on a node. */
void im_eng_test_node_set_theme(im_eng_test_ctx *ctx, im_node *node, enum im_theme theme);

/* Set a per-node ControlCornerRadius override (4 corners). */
void im_eng_test_node_set_corner_radius(im_eng_test_ctx *ctx, im_node *node, im_fixed r);

/* Return the focus manager owned by ctx. */
im_focus_manager *im_eng_test_focus(im_eng_test_ctx *ctx);

/* Return the currently focused node (or NULL). */
im_node *im_eng_test_focused_node(im_eng_test_ctx *ctx);

/* Return the host services table owned by ctx. */
im_host *im_eng_test_host(im_eng_test_ctx *ctx);

/* Seed the host's in-memory clipboard with utf8[0..len-1]. */
void im_eng_test_clipboard_seed(im_eng_test_ctx *ctx, const char *utf8, size_t len);

/* Read back the host's in-memory clipboard into buf[0..cap-1]; returns byte length. */
size_t im_eng_test_clipboard_read(im_eng_test_ctx *ctx, char *buf, size_t cap);

/* Configure clipboard fault injection: fail_get, fail_set, or return bogus_len (e.g. SIZE_MAX) on size query. */
void im_eng_test_clipboard_fault(im_eng_test_ctx *ctx, bool fail_get, bool fail_set, bool bogus_len);

/* Configure host caret blink period in ms. */
void im_eng_test_set_caret_blink_ms(im_eng_test_ctx *ctx, uint32_t ms);

#ifdef __cplusplus
}
#endif
