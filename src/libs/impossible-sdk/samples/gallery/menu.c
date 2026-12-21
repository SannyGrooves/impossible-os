/* Render an open presenter. The gallery supplies the item model and can inspect
   the same rows and peer tree after the frame is drawn. */
#include "ui/controls/menu.h"
#include "ui/menu_flyout.h"

static bool preview_action(im_menu *menu, im_menu_action action, size_t index, void *context) {
    (void)menu;
    (void)index;
    (void)context;
    return action==IM_MENU_FOCUS;
}

bool gallery_page_menu(im_surface *surface, const im_menu_options *options, const im_menu_item *items,
                       size_t count, const im_input_event *events, size_t event_count,
                       bool (*inspect)(im_menu *menu)) {
    if (!surface || !options || !options->alloc.alloc || !options->alloc.free ||
        !count || count > SIZE_MAX/sizeof(im_menu_row) || (event_count && !events)) return false;
    /* An inline thumbnail needs neither an owner window nor a popup stack. */
    if (!inspect && !event_count) {
        im_allocator alloc=options->alloc;
        size_t bytes=count*sizeof(im_menu_row);
        im_menu_row *rows=alloc.alloc(alloc.ctx,bytes);
        if (!rows) return false;
        im_menu preview;
        im_menu_init(&preview);
        bool painted=im_menu_show(&preview,options,items,count,rows,preview_action,NULL) &&
                     im_menu_draw(&preview,surface,0,0,1000);
        im_menu_close(&preview);
        alloc.free(alloc.ctx,rows,bytes);
        return painted;
    }
    im_peer_tree tree;
    if (im_peer_tree_init(&tree,options->alloc)!=IM_PEER_OK) return false;
    im_popup_manager manager;
    im_popup_manager_init(&manager,options->alloc,1024*1024,&tree,IM_PEER_NONE);
    im_menu_flyout flyout={.manager=&manager,.source=items,.count=count,.options=*options,
        .work={0,0,900*IM_ONE,700*IM_ONE}};
    bool ok=im_menu_flyout_open(&flyout,(im_rect){400*IM_ONE,0,401*IM_ONE,IM_ONE},0);
    for (size_t i=0; ok && i<event_count; ++i)
        ok=flyout.depth && im_menu_input(&flyout.levels[0]->menu,&events[i],surface->scale);
    if (ok && flyout.depth) {
        im_menu *menu=&flyout.levels[0]->menu;
        ok=im_menu_draw(menu,surface,0,0,1000) && (!inspect || inspect(menu));
    } else ok=false;
    im_menu_flyout_close(&flyout);
    im_popup_manager_destroy(&manager);
    im_peer_tree_destroy(&tree);
    return ok;
}
