/* The gallery supplies the same model, typography and events as a hosted dialog. */
#include "ui/controls/content_dialog.h"

bool gallery_page_content_dialog(im_surface *s, const im_dialog_options *options, const im_dialog_paint *paint,
                                 const im_input_event *events, size_t count, uint32_t elapsed,
                                 im_dialog_window *owner, bool (*inspect)(im_content_dialog *)) {
    if (!s || !options || !options->measure || !paint || (count && !events)) return false;
    im_dialog_window window={0};
    im_content_dialog dialog;
    im_content_dialog_init(&dialog);
    if (im_content_dialog_show(&dialog,owner ? owner : &window,options)!=IM_DIALOG_OK) return false;
    bool ok=dialog.owner && (dialog.tree || im_content_dialog_arrange(&dialog,options->measure));
    for (size_t i=0;ok && dialog.owner && i<count;++i)
        ok=im_content_dialog_input(&dialog,&events[i],false);
    if (ok) ok=im_content_dialog_draw(&dialog,s,paint,elapsed);
    if (ok && inspect) ok=inspect(&dialog);
    im_content_dialog_destroy(&dialog);
    return ok;
}
