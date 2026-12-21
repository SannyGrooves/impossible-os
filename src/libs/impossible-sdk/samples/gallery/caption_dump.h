/* Read the attached tree and arranged rectangles from the same caption instance. */
#pragma once
#include "controls/title_bar.h"

typedef bool (*caption_writer)(const void *data, size_t size);

static size_t caption_string_length(const char *s) {
    size_t n = 0;
    while (s[n]) ++n;
    return n;
}

static bool emit_peer_children(caption_writer write, im_peer_tree *tree, const im_peer_info *parent) {
    im_peer_info info;
    char name[256];
    size_t len;
    if (!write(&parent->child_count, sizeof(parent->child_count))) return false;
    for (im_peer_id id = parent->first_child; id; id = info.next_sibling) {
        if (im_peer_get_info(tree, id, &info) != IM_PEER_OK || info.parent != parent->id ||
            im_peer_compute_name(tree, id, name, sizeof(name), &len) != IM_PEER_OK) return false;
        const char *role = info.role == IM_ROLE_EDIT ? "Edit" : info.role == IM_ROLE_BUTTON ? "Button" :
                           info.role == IM_ROLE_PANE ? "Pane" :
                           info.role == IM_ROLE_IMAGE ? "Image" : info.role == IM_ROLE_TEXT ? "Text" : NULL;
        const char *aid = info.automation_id ? info.automation_id : "";
        uint32_t flags[] = { !!(info.effective_state_flags & IM_PEER_STATE_ENABLED),
                             !!(info.effective_state_flags & IM_PEER_STATE_FOCUSED), info.pattern_mask };
        if (!role || !write(&info.bounds, sizeof(info.bounds)) || !write(flags, sizeof(flags)) ||
            !write(role, caption_string_length(role)+1) || !write(aid, caption_string_length(aid)+1) ||
            !write(name, len+1) || !emit_peer_children(write, tree, &info)) return false;
    }
    return true;
}

/* Optional binary preamble in front of the same frame. Read from the
   rendered instance so a different layout or peer cannot pass by accident. */
static bool gallery_dump_caption(im_title_bar *bar, caption_writer write) {
    im_peer_tree *tree = bar->tree;
    im_peer_id peer = bar->peer;
    im_peer_info info;
    char name[256];
    size_t len;
    bool ok = im_peer_get_info(tree, peer, &info) == IM_PEER_OK &&
              im_peer_compute_name(tree, peer, name, sizeof(name), &len) == IM_PEER_OK &&
              info.role == IM_ROLE_TITLEBAR && info.inventory_id && info.class_name;
    if (ok) {
        uint32_t flags[] = { !!(info.effective_state_flags & IM_PEER_STATE_ENABLED),
                             !!(info.effective_state_flags & IM_PEER_STATE_FOCUSED), info.pattern_mask };
        const char *aid = info.automation_id ? info.automation_id : "";
        ok = write(bar->layout.parts, sizeof(bar->layout.parts)) &&
             write(&info.bounds, sizeof(info.bounds)) && write(flags, sizeof(flags)) &&
             write(info.inventory_id, caption_string_length(info.inventory_id)+1) &&
             write(info.class_name, caption_string_length(info.class_name)+1) &&
             write(aid, caption_string_length(aid)+1) && write(name, len+1);
    }
    return ok && emit_peer_children(write, tree, &info);
}
