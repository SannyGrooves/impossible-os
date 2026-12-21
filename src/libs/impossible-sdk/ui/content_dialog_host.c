/* Modal lifetime and result ordering from pinned WinUI ContentDialog_Partial.cpp (MIT). */
#include "content_dialog_internal.h"
#include "command.h"
#include "popup.h"
#include "text.h"
#include "access_key_utf8.h"

static bool valid_text(const char *text) {
    if (!text) return true;
    size_t n=0;
    while (text[n]) if (++n>UINT32_MAX) return false;
    for (size_t i=0; i<n;) {
        uint32_t cp;
        size_t used=im_utf8_decode(text+i,n-i,&cp);
        if (!used || (cp==0xfffdu && used!=3)) return false;
        i+=used;
    }
    return true;
}

void im_content_dialog_init(im_content_dialog *d) {
    if (d) *d=(im_content_dialog){0};
}

static im_dialog_response notify(im_content_dialog *d, im_dialog_event event) {
    d->stage=event;
    ++d->token;
    if (!d->token) ++d->token;
    return d->options.notify ? d->options.notify(d,event,d->result,d->token,d->options.ctx) : IM_DIALOG_ALLOW;
}

static bool automation_close(void *ctx) {
    im_content_dialog *d=ctx;
    uint64_t generation=d->generation;
    return im_content_dialog_hide(d) && (generation!=d->generation || d->hiding);
}

static void popup_closed(im_popup_id id, im_popup_close_reason reason, void *ctx) {
    (void)reason;
    im_content_dialog *d=ctx;
    if (id==d->popup) {
        d->popup=IM_POPUP_NONE;
        im_content_dialog_destroy(d);
    }
}

/* Popup::TruncateAutomationName limits fallback content to one line and twenty words. */
static char *content_name(im_allocator alloc, const char *text, size_t *bytes) {
    size_t end=0, words=0, i=0;
    bool space=true;
    for (;text[i];++i) {
        char c=text[i];
        if (c=='\n' || c=='\r') break;
        bool blank=c==' ' || c=='\t' || c=='\v' || c=='\f';
        if (space && !blank && ++words>20) {
            i=end;
            break;
        }
        if (!space && blank) end=i;
        space=blank;
    }
    if (!text[i]) return NULL;
    *bytes=i+4;
    char *name=alloc.alloc(alloc.ctx,*bytes);
    if (!name) return NULL;
    for (size_t j=0;j<i;++j) name[j]=text[j];
    name[i]=name[i+1]=name[i+2]='.';
    name[i+3]=0;
    return name;
}

bool im_content_dialog_resize_popup(im_content_dialog *d) {
    return d && d->owner && d->popup &&
           im_popup_mgr_set_overlay_bounds(d->owner->manager,d->popup,d->layout.bounds);
}

static void disconnect_actions(im_content_dialog *d) {
    for (unsigned i=0;i<3;++i) {
        if (d->observers[i]) {
            im_command_remove_observer(d->options.buttons[i].command,d->observers[i]);
            d->observers[i]=0;
        }
    }
}

static void command_changed(im_command *command, uint32_t changes, void *ctx) {
    im_content_dialog *d=ctx;
    if (!(changes & (IM_CMD_CHANGED_ENABLED|IM_CMD_CHANGED_CAN_EXECUTE|IM_CMD_CHANGED_DESTROYED))) return;
    if (changes & IM_CMD_CHANGED_DESTROYED) {
        for (unsigned i=0;i<3;++i) {
            im_dialog_action *action=&d->options.buttons[i];
            if (action->command!=command) continue;
            action->command=NULL;
            action->disabled=true;
            d->observers[i]=0;
        }
    }
    if (d->updating_actions) return;
    uint64_t generation=d->generation;
    d->updating_actions=true;
    for (unsigned i=0;i<3;++i) {
        im_dialog_action *action=&d->options.buttons[i];
        if (!d->actions[i]) continue;
        bool enabled=!action->disabled && (!action->command ||
            im_command_can_execute(action->command,action->parameter));
        if (generation!=d->generation) return;
        uint32_t flags=IM_PEER_STATE_CONTROL_ELEMENT|IM_PEER_STATE_CONTENT_ELEMENT;
        if (enabled && !action->disabled && (!action->command || action->command->enabled))
            flags|=IM_PEER_STATE_ENABLED|IM_PEER_STATE_KEYBOARD_FOCUSABLE;
        (void)im_peer_set_state_flags(d->tree,d->actions[i],flags);
        if (generation!=d->generation) return;
    }
    d->updating_actions=false;
}

static bool host_open(im_content_dialog *d, im_popup_manager *manager) {
    uint64_t generation=d->generation;
    im_peer_tree *tree=manager->peer_tree;
    if (!tree || !im_content_dialog_arrange(d,d->options.measure)) return false;
    const char *name=d->options.accessible_name;
    if (!name || !*name) name=d->options.title;
    size_t bytes=0;
    char *shortened=NULL;
    im_allocator alloc=tree->alloc;
    if (!name && d->options.content) {
        name=d->options.content;
        shortened=content_name(alloc,name,&bytes);
        if (bytes && !shortened) return false;
        if (shortened) name=shortened;
    }
    im_popup_desc desc={.modal=true,.move_focus_in=true,.trap_focus=true,.draw_overlay=true,
        .title_utf8=name,.bounds=d->layout.bounds,
        .reduced_motion=d->options.reduced_motion,.request_close=automation_close,.on_closed=popup_closed,
        .fallback_focus_peer=manager->peer_parent,.user_ctx=d};
    im_popup_id id=IM_POPUP_NONE;
    bool opened=im_popup_mgr_open(manager,&desc,0,&id);
    if (shortened) {
        /* The peer owns its copy. Do not retain the temporary name in the popup descriptor. */
        for (uint32_t i=0;i<manager->count;++i)
            if (manager->stack[i].id==id) manager->stack[i].desc.title_utf8=NULL;
        alloc.free(alloc.ctx,shortened,bytes);
    }
    if (!opened) return false;
    if (generation!=d->generation) {
        (void)im_popup_mgr_close(manager,id,IM_POPUP_CLOSE_PROGRAMMATIC);
        return false;
    }
    d->popup=id;
    d->tree=tree;
    for (uint32_t i=0;i<manager->count;++i)
        if (manager->stack[i].id==id) d->peer=manager->stack[i].peer_id;
    if (!d->peer) return false;
    if (!im_content_dialog_create_peer(d) || d->generation!=generation) return false;
    for (unsigned i=0;i<3;++i) {
        im_command *command=d->options.buttons[i].command;
        if (!command || !d->actions[i]) continue;
        d->observers[i]=im_command_add_observer(command,command_changed,d);
        if (!d->observers[i]) return false;
    }
    return true;
}

im_dialog_status im_content_dialog_show(im_content_dialog *d, im_dialog_window *window,
                                       const im_dialog_options *options) {
    if (!d || !window || !options) return IM_DIALOG_INVALID;
    if (window->current || d->owner) return IM_DIALOG_ALREADY_OPEN;
    if ((unsigned)options->default_button>IM_DIALOG_DEFAULT_CLOSE) return IM_DIALOG_INVALID;
    if (!valid_text(options->title) || !valid_text(options->content) || !valid_text(options->accessible_name))
        return IM_DIALOG_INVALID;
    for (unsigned i=0; i<3; ++i) {
        char encoded[4];
        uint32_t key=options->buttons[i].access_key;
        if (!valid_text(options->buttons[i].label) || (key && !access_key_utf8(key,encoded))) return IM_DIALOG_INVALID;
    }
    *d=(im_content_dialog){.owner=window,.options=*options,.hover=IM_DIALOG_ROOT,.generation=d->generation+1,.token=d->token};
    window->current=d;
    uint64_t generation=d->generation;
    d->focus=options->content_focusable ? IM_DIALOG_CONTENT : IM_DIALOG_ROOT;
    if (d->focus==IM_DIALOG_ROOT) {
        for (int i=-1; i<3; ++i) {
            im_dialog_button candidate=(im_dialog_button)(i<0 ? (int)d->options.default_button-1 : i);
            bool available=im_content_dialog_enabled(d,candidate);
            if (d->generation!=generation) return IM_DIALOG_OK;
            if (available) {
                d->focus=candidate;
                break;
            }
        }
    }
    if (window->manager && !host_open(d,window->manager)) {
        if (d->generation==generation) {
            disconnect_actions(d);
            im_popup_id id=d->popup;
            d->popup=IM_POPUP_NONE;
            if (id) (void)im_popup_mgr_close(window->manager,id,IM_POPUP_CLOSE_PROGRAMMATIC);
            if (generation==d->generation) {
                window->current=NULL;
                d->owner=NULL;
                d->tree=NULL;
            }
        }
        return IM_DIALOG_FAILED;
    }
    if (generation==d->generation) (void)notify(d,IM_DIALOG_OPENED);
    return IM_DIALOG_OK;
}

static void finish(im_content_dialog *d, im_dialog_result result) {
    uint64_t generation=++d->generation;
    disconnect_actions(d);
    im_popup_id id=d->popup;
    d->popup=IM_POPUP_NONE;
    d->tree=NULL;
    /* Removing the popup can restore focus and reenter the deferral API. */
    d->deferred=false;
    d->busy=true;
    if (id) (void)im_popup_mgr_close(d->owner->manager,id,IM_POPUP_CLOSE_PROGRAMMATIC);
    if (generation!=d->generation) return;
    d->owner->current=NULL;
    d->owner=NULL;
    d->captured=d->deferred=d->busy=d->hiding=false;
    d->result=result;
    (void)notify(d,IM_DIALOG_CLOSED);
}

void im_content_dialog_finish_exit(im_content_dialog *d) {
    if (d && d->owner && d->hiding) finish(d,d->result);
}

void im_content_dialog_destroy(im_content_dialog *d) {
    if (d && d->owner) finish(d,IM_DIALOG_RESULT_NONE);
}

static void advance(im_content_dialog *d, im_dialog_response response) {
    uint64_t generation=d->generation;
    while (d->generation==generation) {
        if (response==IM_DIALOG_DEFER) {
            d->deferred=true;
            return;
        }
        if (response!=IM_DIALOG_ALLOW) {
            d->busy=false;
            return;
        }
        if (d->stage==IM_DIALOG_CLOSING) {
            if (d->painted && !d->options.reduced_motion) d->hiding=true;
            else finish(d,d->result);
            return;
        }
        im_dialog_action action=d->options.buttons[d->button];
        if (action.command) {
            bool executed=im_command_execute(action.command,action.parameter);
            if (generation!=d->generation) return;
            if (!executed) {
                d->busy=false;
                return;
            }
        }
        response=notify(d,IM_DIALOG_CLOSING);
    }
}

static bool request(im_content_dialog *d, im_dialog_event event, im_dialog_result result) {
    uint64_t generation=d->generation;
    d->result=result;
    d->captured=d->space_pressed=false;
    d->busy=true;
    im_dialog_response response=notify(d,event);
    if (generation==d->generation) advance(d,response);
    return true;
}

bool im_content_dialog_enabled(im_content_dialog *d, im_dialog_button button) {
    if (!d || !d->owner || d->busy || (unsigned)button>IM_DIALOG_CLOSE) return false;
    im_dialog_action action=d->options.buttons[button];
    if (action.disabled || !action.label || !action.label[0]) return false;
    uint64_t generation=d->generation;
    if (!action.command) return true;
    d->busy=true;
    bool allowed=im_command_can_execute(action.command,action.parameter);
    if (d->generation!=generation) return false;
    d->busy=false;
    return allowed && action.command->enabled && !action.command->destroy_pending;
}

bool im_content_dialog_click(im_content_dialog *d, im_dialog_result result) {
    return request(d,IM_DIALOG_CLICK,result);
}

bool im_content_dialog_hide(im_content_dialog *d) {
    return d && d->owner && !d->busy && request(d,IM_DIALOG_CLOSING,IM_DIALOG_RESULT_NONE);
}

bool im_content_dialog_complete(im_content_dialog *d, uint64_t token, bool allow) {
    if (!d || !d->owner || !d->deferred || d->token!=token) return false;
    d->deferred=false;
    advance(d,allow ? IM_DIALOG_ALLOW : IM_DIALOG_CANCEL);
    return true;
}
