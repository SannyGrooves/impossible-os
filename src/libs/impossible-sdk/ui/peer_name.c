/* Impossible UI: WinUI accessible-name computation with cycle guards and UTF-8 boundary truncation. Portable. */
#include "peer_internal.h"

static bool is_utf8_continuation(unsigned char b) {
    return (b & 0xC0u) == 0x80u;
}

size_t im_peer_copy_utf8(char *buf, size_t cap, const char *src, size_t src_len, size_t *out_len) {
    const char *s = src ? src : "";
    if (out_len) *out_len = src_len;
    if (!buf || cap == 0u) return 0u;
    size_t max_copy = cap - 1u;
    size_t n = src_len < max_copy ? src_len : max_copy;
    if (n < src_len && n > 0u) {
        /* Back up past any incomplete trailing UTF-8 multi-byte sequence so output stays valid UTF-8. */
        size_t pos = n;
        while (pos > 0u && is_utf8_continuation((unsigned char)s[pos])) {
            pos--;
        }
        if (pos < n) {
            /* s[pos] is a leading byte whose continuation bytes were cut at n; check its expected length. */
            unsigned char lead = (unsigned char)s[pos];
            size_t seq_len = 1u;
            if ((lead & 0xE0u) == 0xC0u) seq_len = 2u;
            else if ((lead & 0xF0u) == 0xE0u) seq_len = 3u;
            else if ((lead & 0xF8u) == 0xF0u) seq_len = 4u;
            if (pos + seq_len > n) {
                n = pos;
            }
        } else {
            /* s[n] is a leading byte (or ASCII); verify s[n-1] is not a lone multi-byte starter. */
            unsigned char prev = (unsigned char)s[n - 1u];
            if ((prev & 0x80u) != 0u && !is_utf8_continuation(prev)) {
                n--;
            }
        }
    }
    if (n > 0u) im_peer_memcpy(buf, s, n);
    buf[n] = '\0';
    return n;
}

/* Resolve accessible name according to WinUI AutomationProperties / FrameworkElementAutomationPeer precedence:
   1. Explicit AutomationProperties.Name (if non-empty)
   2. AutomationProperties.LabeledBy target's computed name (bounded depth + visited-ID cycle guard;
      stale/removed LabeledBy target falls through cleanly rather than failing)
   3. Control Header text (if non-empty)
   4. Control Content / Label text (if non-empty)
   5. ToolTip text (when non-empty and use_tooltip_as_name_fallback is set) */
static im_peer_result resolve_name_recursive(const im_peer_tree *tree, im_peer_id id,
                                             im_peer_id *visited, uint32_t depth,
                                             const char **out_ptr, size_t *out_len) {
    *out_ptr = "";
    *out_len = 0u;
    if (depth >= IM_PEER_MAX_LABEL_DEPTH) {
        return IM_PEER_OK;
    }
    for (uint32_t i = 0u; i < depth; i++) {
        if (visited[i] == id) {
            return IM_PEER_OK;
        }
    }
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;

    if (slot->explicit_name.len > 0u && slot->explicit_name.data) {
        *out_ptr = slot->explicit_name.data;
        *out_len = slot->explicit_name.len;
        return IM_PEER_OK;
    }

    if (slot->labeled_by != IM_PEER_NONE) {
        visited[depth] = id;
        const char *lbl_ptr = "";
        size_t lbl_len = 0u;
        im_peer_result lr = resolve_name_recursive(tree, slot->labeled_by, visited, depth + 1u, &lbl_ptr, &lbl_len);
        if (lr == IM_PEER_OK && lbl_len > 0u) {
            *out_ptr = lbl_ptr;
            *out_len = lbl_len;
            return IM_PEER_OK;
        }
    }

    if (slot->header_text.len > 0u && slot->header_text.data) {
        *out_ptr = slot->header_text.data;
        *out_len = slot->header_text.len;
        return IM_PEER_OK;
    }

    if (slot->content_text.len > 0u && slot->content_text.data) {
        *out_ptr = slot->content_text.data;
        *out_len = slot->content_text.len;
        return IM_PEER_OK;
    }

    if (slot->use_tooltip_as_name_fallback && slot->tooltip_text.len > 0u && slot->tooltip_text.data) {
        *out_ptr = slot->tooltip_text.data;
        *out_len = slot->tooltip_text.len;
        return IM_PEER_OK;
    }

    return IM_PEER_OK;
}

im_peer_result im_peer_compute_name(const im_peer_tree *tree, im_peer_id id,
                                    char *buf, size_t cap, size_t *out_len) {
    if (!tree) return IM_PEER_ERR_INVALID;
    if (!buf && cap > 0u) return IM_PEER_ERR_INVALID;
    im_peer_id visited[IM_PEER_MAX_LABEL_DEPTH];
    const char *ptr = "";
    size_t len = 0u;
    im_peer_result r = resolve_name_recursive(tree, id, visited, 0u, &ptr, &len);
    if (r != IM_PEER_OK) {
        if (buf && cap > 0u) buf[0] = '\0';
        if (out_len) *out_len = 0u;
        return r;
    }
    (void)im_peer_copy_utf8(buf, cap, ptr, len, out_len);
    return IM_PEER_OK;
}
