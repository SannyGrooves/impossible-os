/* Impossible UI: internal helpers shared across ui/peer*.c translation units. Portable. */
#pragma once
#include "peer.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Packing layout for 64-bit im_peer_id:
   bits 36..63 (28 bits): non-zero monotonic tree_token (268M trees, prevents cross-tree handle aliasing)
   bits 18..35 (18 bits): generation (1..IM_PEER_GEN_MAX; retired at IM_PEER_GEN_MAX to prevent ABA wrap)
   bits  0..17 (18 bits): slot_index + 1 (1..IM_PEER_MAX_SLOTS) */
#define IM_PEER_INDEX_MASK  ((uint64_t)0x3FFFFu)
#define IM_PEER_GEN_SHIFT   18u
#define IM_PEER_GEN_MASK    ((uint64_t)0x3FFFFu)
#define IM_PEER_GEN_MAX     ((uint32_t)0x3FFFFu)
#define IM_PEER_TOKEN_SHIFT 36u
#define IM_PEER_TOKEN_MASK  ((uint32_t)0x0FFFFFFFu)
#define IM_PEER_MAX_SLOTS   ((uint32_t)0x3FFFEu)

/* Build a 64-bit generation-counted, tree-tagged peer handle. */
static inline im_peer_id im_peer_make_id(uint32_t tree_token, uint32_t gen, uint32_t slot_index) {
    return ((((uint64_t)tree_token) & (uint64_t)IM_PEER_TOKEN_MASK) << IM_PEER_TOKEN_SHIFT) |
           ((((uint64_t)gen) & IM_PEER_GEN_MASK) << IM_PEER_GEN_SHIFT) |
           ((uint64_t)(slot_index + 1u) & IM_PEER_INDEX_MASK);
}

/* Portable byte-length helper (zero libc). */
static inline size_t im_peer_cstr_len(const char *s) {
    size_t n = 0u;
    if (!s) return 0u;
    while (s[n] != '\0') n++;
    return n;
}

/* Portable byte equality check (zero libc). */
static inline bool im_peer_bytes_eq(const char *a, size_t alen, const char *b, size_t blen) {
    if (alen != blen) return false;
    for (size_t i = 0u; i < alen; i++) {
        if (a[i] != b[i]) return false;
    }
    return true;
}

/* Portable byte copy (zero libc). */
static inline void im_peer_memcpy(IM_MEMORY void *dst, const IM_MEMORY void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    for (size_t i = 0u; i < n; i++) d[i] = s[i];
}

/* Portable byte zeroing (zero libc). */
static inline void im_peer_memzero(IM_MEMORY void *dst, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    for (size_t i = 0u; i < n; i++) d[i] = 0u;
}

/* Copy UTF-8 into buf (cap > 0 guarantees NUL-termination) without splitting a multi-byte UTF-8 codepoint.
   Writes the full untruncated byte length to out_len if non-NULL. */
size_t im_peer_copy_utf8(char *buf, size_t cap, const char *src, size_t src_len, size_t *out_len);

/* Resolve a handle in tree, distinguishing IM_PEER_ERR_INVALID, IM_PEER_ERR_TREE_MISMATCH, and IM_PEER_ERR_REMOVED. */
im_peer_result im_peer_resolve_slot(const im_peer_tree *tree, im_peer_id id, im_peer_slot **out_slot);

/* Compute effective state flags on slot (inheriting disabled and offscreen from ancestors, bounded depth). */
uint32_t im_peer_effective_flags(const im_peer_tree *tree, const im_peer_slot *slot);

/* Free an owned im_peer_str buffer. */
void im_peer_str_free(im_allocator alloc, im_peer_str *s);

/* Replace an owned im_peer_str buffer transactionally (leaves old buffer intact on OOM). */
im_peer_result im_peer_str_set(im_allocator alloc, im_peer_str *s, const char *utf8, size_t len, bool *out_changed);

/* Emit a property-change event with integer old/new values. */
void im_peer_emit_prop_int(im_peer_tree *tree, im_peer_id peer, im_peer_property prop, int64_t old_v, int64_t new_v);

/* Emit a property-change event with UTF-8 old/new text values. */
void im_peer_emit_prop_text(im_peer_tree *tree, im_peer_id peer, im_peer_property prop,
                            const char *old_s, size_t old_len, const char *new_s, size_t new_len);

/* Emit a bounding-rect property-change event with exact old and new rectangles. */
void im_peer_emit_prop_bounds(im_peer_tree *tree, im_peer_id peer, im_rect old_b, im_rect new_b);

/* Enter a re-entrant dispatch scope so nested destroy calls defer until the outermost scope unwinds. */
void im_peer_dispatch_enter(im_peer_tree *tree);

/* Leave a re-entrant dispatch scope; leaving the outermost scope compacts listeners and runs deferred destroy. */
void im_peer_dispatch_leave(im_peer_tree *tree);

#ifdef __cplusplus
}
#endif
