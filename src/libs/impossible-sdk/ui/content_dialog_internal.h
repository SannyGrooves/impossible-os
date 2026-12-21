/* Shared interface between the modal host and the portable ContentDialog control. */
#pragma once
#include "controls/content_dialog.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Bind child providers to the popup's live Window peer before the Opened notification. */
bool im_content_dialog_create_peer(im_content_dialog *dialog);

/* Complete dismissal after the last visible frame. */
void im_content_dialog_finish_exit(im_content_dialog *dialog);

/* Start the click deferral after the control has validated its selected action. */
bool im_content_dialog_click(im_content_dialog *dialog, im_dialog_result result);

#ifdef __cplusplus
}
#endif
