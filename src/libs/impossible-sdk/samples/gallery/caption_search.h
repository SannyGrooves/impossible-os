/* Accessibility for the caption search slot, owned by the hosting gallery. */
#pragma once
#include "controls/title_bar.h"

typedef struct caption_search_peers {
    im_peer_id viewport, placeholder, glyph;
} caption_search_peers;

static im_peer_result read_caption_text(im_peer_tree *tree, im_peer_id id, IM_CONTEXT void *ctx,
                                        char *buf, size_t cap, size_t *len) {
    (void)ctx;
    return im_peer_compute_name(tree,id,buf,cap,len);
}

/* The empty Search editor displays the full document in its content viewport. */
static im_peer_result search_scroll(im_peer_tree *tree, im_peer_id id, IM_CONTEXT void *ctx,
                                    im_peer_scroll_info *info) {
    (void)tree;
    (void)id;
    (void)ctx;
    *info = (im_peer_scroll_info){-IM_ONE,-IM_ONE,100*IM_ONE,100*IM_ONE,false,false};
    return IM_PEER_OK;
}

static im_rect search_glyph(im_rect bounds, bool rtl) {
    im_fixed mid = bounds.top + (bounds.bottom-bounds.top)/2;
    im_fixed start = rtl ? bounds.left+8*IM_ONE : bounds.right-24*IM_ONE;
    return (im_rect){start,mid-8*IM_ONE,start+16*IM_ONE,mid+8*IM_ONE};
}

static bool sync_search_peer(im_peer_tree *tree, im_peer_id parent, im_peer_id *id, im_peer_desc desc) {
    if (!*id || !im_peer_is_alive(tree,*id))
        return im_peer_create(tree,parent,&desc,id)==IM_PEER_OK;
    return im_peer_set_bounds(tree,*id,desc.bounds)==IM_PEER_OK &&
           im_peer_set_state_flags(tree,*id,desc.state_flags)==IM_PEER_OK;
}

static bool sync_caption_search(im_title_bar *bar, im_peer_id edit, caption_search_peers *ids,
                                bool empty, bool focused) {
    static const im_peer_pattern_ops text_ops = {.text_get_document=read_caption_text};
    static const im_peer_pattern_ops scroll_ops = {.scroll_get=search_scroll};
    im_peer_tree *tree = bar->tree;
    im_rect bounds = bar->layout.parts[IM_TITLE_CONTENT];
    bool visible = bounds.right-bounds.left > 2*IM_ONE && bounds.bottom-bounds.top > 2*IM_ONE;
    im_rect inner = visible ? (im_rect){bounds.left+IM_ONE,bounds.top+IM_ONE,bounds.right-IM_ONE,bounds.bottom-IM_ONE}
                            : (im_rect){0};
    im_peer_desc pane = {.role=IM_ROLE_PANE,.class_name="ScrollViewer",.automation_id="ContentElement",
                         .bounds=inner,.pattern_mask=IM_PAT_SCROLL,.pattern_ops=&scroll_ops,
                         .state_flags=IM_PEER_STATE_ENABLED | (visible ? 0 : IM_PEER_STATE_OFFSCREEN)};
    if (!sync_search_peer(tree,edit,&ids->viewport,pane)) return false;
    if (visible && empty) {
        im_peer_desc hint = {.role=IM_ROLE_TEXT,.class_name="TextBlock",.automation_id="PlaceholderTextContentPresenter",
                             .content_text="Search",.content_text_len=6,.bounds=inner,
                             .pattern_mask=IM_PAT_TEXT,.pattern_ops=&text_ops,
                             .state_flags=IM_PEER_STATE_ENABLED|IM_PEER_STATE_CONTROL_ELEMENT};
        if (!sync_search_peer(tree,edit,&ids->placeholder,hint)) return false;
    } else if (ids->placeholder) {
        if (im_peer_remove(tree,ids->placeholder)!=IM_PEER_OK) return false;
        ids->placeholder=IM_PEER_NONE;
    }
    bool show = visible && empty && !focused && bounds.right-bounds.left >= 108*IM_ONE;
    im_peer_desc image = {.role=IM_ROLE_IMAGE,.class_name="Image",
                          .state_flags=IM_PEER_STATE_ENABLED | (show ? 0 : IM_PEER_STATE_OFFSCREEN),
                          .bounds=show ? search_glyph(bounds,bar->options.flow_rtl) : (im_rect){0}};
    return sync_search_peer(tree,bar->peer,&ids->glyph,image) &&
           im_peer_move_after(tree,ids->glyph,edit)==IM_PEER_OK;
}
