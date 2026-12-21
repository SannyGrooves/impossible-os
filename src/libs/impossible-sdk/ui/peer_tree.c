/* Impossible UI: element-tree (im_tree) observer bridge for portable automation peers. */
#include "tree.h"
#include "peer_internal.h"

static bool peer_node_is_in_subtree(const im_node *candidate, const im_node *root_node) {
    const im_node *cur = candidate;
    uint32_t depth = 0u;
    while (cur && depth < IM_PEER_MAX_TREE_DEPTH) {
        if (cur == root_node) return true;
        cur = cur->parent;
        depth++;
    }
    return false;
}

static void peer_ui_tree_observer(im_tree *ui_tree, im_node *node, im_tree_obs_kind kind, IM_CONTEXT void *ctx) {
    im_peer_tree *pt = (im_peer_tree *)ctx;
    if (!pt) return;
    if (!node) {
        if (kind == IM_TREE_OBS_DESTROY && pt->ui_tree == ui_tree) {
            pt->ui_tree = NULL;
            pt->ui_detach_fn = NULL;
            pt->ui_observer_attached = false;
        }
        return;
    }
    if (kind == IM_TREE_OBS_DETACH || kind == IM_TREE_OBS_DESTROY || kind == IM_TREE_OBS_REPLACE) {
        bool removed_any = true;
        while (removed_any) {
            removed_any = false;
            for (uint32_t i = 0u; i < pt->slot_count; i++) {
                im_peer_slot *s = &pt->slots[i];
                if (!s->alive || !s->ui_node) continue;
                if (s->ui_node_uid != 0u && s->ui_node == node && s->ui_node_uid != node->node_uid) continue;
                if (s->ui_node == node || peer_node_is_in_subtree(s->ui_node, node)) {
                    im_peer_id pid = im_peer_make_id(pt->tree_token, s->generation, i);
                    (void)im_peer_remove(pt, pid);
                    removed_any = true;
                    break;
                }
            }
        }
    } else if (kind == IM_TREE_OBS_STATE_CHANGE || kind == IM_TREE_OBS_REPOSITION) {
        for (uint32_t i = 0u; i < pt->slot_count; i++) {
            im_peer_slot *s = &pt->slots[i];
            if (!s->alive || !s->ui_node) continue;
            if (s->ui_node_uid != 0u && s->ui_node == node && s->ui_node_uid != node->node_uid) continue;
            if (s->ui_node == node || peer_node_is_in_subtree(s->ui_node, node)) {
                im_peer_id pid = im_peer_make_id(pt->tree_token, s->generation, i);
                (void)im_peer_sync_from_node(pt, pid);
            }
        }
    }
}

void im_peer_tree_detach_ui_tree(im_peer_tree *tree) {
    if (!tree) return;
    if (tree->ui_observer_attached && tree->ui_tree) {
        im_tree_remove_observer(tree->ui_tree, peer_ui_tree_observer, tree);
    }
    tree->ui_tree = NULL;
    tree->ui_detach_fn = NULL;
    tree->ui_observer_attached = false;
}

im_peer_result im_peer_tree_attach_ui_tree(im_peer_tree *tree, im_tree *ui_tree) {
    if (!tree || !ui_tree) return IM_PEER_ERR_INVALID;
    if (tree->ui_observer_attached && tree->ui_tree == ui_tree) return IM_PEER_OK;
    /* Register on the new tree BEFORE detaching the old tree so observer exhaustion preserves the old attachment. */
    if (!im_tree_add_observer(ui_tree, peer_ui_tree_observer, tree)) {
        return IM_PEER_ERR_NO_MEMORY;
    }
    if (tree->ui_observer_attached && tree->ui_tree) {
        im_tree_remove_observer(tree->ui_tree, peer_ui_tree_observer, tree);
    }
    tree->ui_tree = ui_tree;
    tree->ui_detach_fn = im_peer_tree_detach_ui_tree;
    tree->ui_observer_attached = true;
    return IM_PEER_OK;
}

im_peer_result im_peer_sync_from_node(im_peer_tree *tree, im_peer_id id) {
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    im_node *node = slot->ui_node;
    if (!node) return IM_PEER_OK;
    if (slot->ui_node_uid == 0u) {
        slot->ui_node_uid = node->node_uid;
    } else if (slot->ui_node_uid != node->node_uid) {
        return IM_PEER_ERR_REMOVED;
    }

    im_rect new_bounds = node->absolute_rect;
    uint32_t new_flags = slot->state_flags;
    bool node_enabled = true;
    bool node_collapsed = false;
    const im_node *cur = node;
    uint32_t depth = 0u;
    while (cur && depth < IM_PEER_MAX_TREE_DEPTH) {
        if (!cur->is_enabled) node_enabled = false;
        if (cur->visibility == IM_VIS_COLLAPSED) node_collapsed = true;
        cur = cur->parent;
        depth++;
    }
    if (node_enabled) new_flags |= IM_PEER_STATE_ENABLED;
    else new_flags &= ~IM_PEER_STATE_ENABLED;
    if (node_collapsed) new_flags |= IM_PEER_STATE_OFFSCREEN;
    else new_flags &= ~IM_PEER_STATE_OFFSCREEN;

    (void)im_peer_set_bounds(tree, id, new_bounds);
    return im_peer_set_state_flags(tree, id, new_flags);
}
