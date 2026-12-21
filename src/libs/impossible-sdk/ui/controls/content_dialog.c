/* Keyboard routing follows pinned ContentDialog_Partial.cpp (MIT). */
#include "content_dialog_internal.h"
#include "button.h"
#include "paragraph.h"
#include "layer.h"
#include "transform.h"
#include "access_key_utf8.h"
#include "unicode.h"

const char *im_template_content_dialog(void) {
    return IM_CONTENT_DIALOG_TEMPLATE_KEY;
}

bool im_content_dialog_activate(im_content_dialog *ctl, im_dialog_button button) {
    im_content_dialog *d=ctl;
    if (!im_content_dialog_enabled(d,button)) return false;
    d->button=button;
    return im_content_dialog_click(d,button==IM_DIALOG_PRIMARY ? IM_DIALOG_RESULT_PRIMARY :
                   button==IM_DIALOG_SECONDARY ? IM_DIALOG_RESULT_SECONDARY : IM_DIALOG_RESULT_NONE);
}

static im_peer_result invoke(im_peer_tree *tree, im_peer_id peer, void *ctx) {
    im_content_dialog *d=ctx;
    if (d->owner && d->tree==tree)
        for (unsigned i=0;i<3;++i)
            if (d->actions[i]==peer)
                return im_content_dialog_activate(d,(im_dialog_button)i) ? IM_PEER_OK : IM_PEER_ERR_DISABLED;
    return IM_PEER_ERR_REMOVED;
}

bool im_content_dialog_create_peer(im_content_dialog *d) {
    if (!d || !d->owner || !d->tree || !d->peer) return false;
    im_peer_tree *tree=d->tree;
    im_peer_info info;
    if (im_peer_get_info(tree,d->peer,&info)!=IM_PEER_OK || info.role!=IM_ROLE_WINDOW ||
        !(info.effective_state_flags & IM_PEER_STATE_MODAL)) return false;
    uint64_t generation=d->generation;
    if (im_peer_set_inventory_id(tree,d->peer,IM_CONTENT_DIALOG_INVENTORY_ID,
                                 sizeof(IM_CONTENT_DIALOG_INVENTORY_ID)-1)!=IM_PEER_OK ||
        generation!=d->generation) return false;
    static const im_peer_pattern_ops ops={.invoke=invoke};
    for (unsigned i=0;i<3;++i) {
        const char *label=d->options.buttons[i].label;
        if (!label || !*label) continue;
        bool enabled=im_content_dialog_enabled(d,(im_dialog_button)i);
        if (generation!=d->generation) return false;
        im_peer_desc action={.role=IM_ROLE_BUTTON,.class_name="Button",.inventory_id="controls:Button",
            .explicit_name=label,.bounds=d->layout.buttons[i],.pattern_mask=IM_PAT_INVOKE,.pattern_ctx=d,
            .pattern_ops=&ops,.state_flags=IM_PEER_STATE_CONTROL_ELEMENT|IM_PEER_STATE_CONTENT_ELEMENT|
                (enabled ? IM_PEER_STATE_ENABLED|IM_PEER_STATE_KEYBOARD_FOCUSABLE : 0)};
        im_peer_id child;
        if (im_peer_create(tree,d->peer,&action,&child)!=IM_PEER_OK || generation!=d->generation) return false;
        d->actions[i]=child;
        char encoded[4];
        size_t n=access_key_utf8(d->options.buttons[i].access_key,encoded);
        if (n && (im_peer_set_access_key(tree,child,encoded,n)!=IM_PEER_OK || generation!=d->generation)) return false;
    }
    return d->focus>=IM_DIALOG_CONTENT || im_peer_set_focus(tree,d->actions[d->focus])==IM_PEER_OK;
}

static im_fixed clamp(int64_t value, im_fixed low, im_fixed high) {
    return value<low ? low : value>high ? high : (im_fixed)value;
}

static void scroll_by(im_content_dialog *d, int64_t amount) {
    d->offset=clamp(d->offset+amount,0,d->layout.limit);
}

static bool publish_bounds(im_content_dialog *d, const im_dialog_layout *next) {
    uint64_t generation=d->generation;
    d->arranging=true;
    im_dialog_layout previous=d->layout;
    d->layout=*next;
    bool ok=im_content_dialog_resize_popup(d);
    if (generation!=d->generation) return false;
    for (unsigned i=0;ok && i<3;++i) {
        if (!d->actions[i]) continue;
        ok=im_peer_set_bounds(d->tree,d->actions[i],next->buttons[i])==IM_PEER_OK;
        if (generation!=d->generation) return false;
    }
    /* A notification can remove even a child whose bounds were already set. */
    for (unsigned i=0;i<3;++i)
        if (d->actions[i] && !im_peer_is_alive(d->tree,d->actions[i])) ok=false;
    if (!ok) {
        d->layout=previous;
        (void)im_content_dialog_resize_popup(d);
        if (generation!=d->generation) return false;
        for (unsigned i=0;i<3;++i) {
            if (d->actions[i]) (void)im_peer_set_bounds(d->tree,d->actions[i],previous.buttons[i]);
            if (generation!=d->generation) return false;
        }
    }
    d->arranging=false;
    return ok;
}

static bool arrange(im_content_dialog *d, const im_dialog_measure *m, unsigned text_scale) {
    if (!d || !d->owner || !m || (unsigned)m->palette.theme>IM_CONTRAST ||
        d->arranging || m->scale<0 || m->scale>8*IM_ONE || m->width<=0 || m->height<=0 || m->desired_width<0 || m->title_height<0 ||
        m->title_width<0 || m->content_height<0 || m->button_height<0) return false;
    const im_palette *p=&m->palette;
    const im_fixed *pad=im_value(p,IM_VALUE_ContentDialogPadding);
    const im_fixed *border=im_value(p,IM_VALUE_ContentDialogBorderWidth);
    im_fixed gap=im_value(p,IM_VALUE_ContentDialogButtonSpacing)[0];
    im_fixed separator=im_value(p,IM_VALUE_ContentDialogSeparatorThickness)[3];
    im_fixed title=clamp(m->title_height,0,im_value(p,IM_VALUE_ContentDialogTitleMaxHeight)[0]);
    im_fixed margin=title ? im_value(p,IM_VALUE_ContentDialogTitleMargin)[3] : 0;
    int count=0;
    for (int i=0;i<3;++i) {
        const char *label=d->options.buttons[i].label;
        if (label && *label) ++count;
    }
    /* The template hosts ordinary buttons. A measured button includes its
       padding and border. Use the dialog default only when unmeasured. */
    im_fixed density=(m->density_compact || m->button_height) ? 24*IM_ONE :
        im_value(p,IM_VALUE_ContentDialogButtonMinHeight)[0];
    im_fixed line=im_type_ramp(IM_TYPE_BODY)->line_height;
    im_fixed base=clamp(m->button_height,density,INT32_MAX);
    im_fixed button=clamp(base+(int64_t)line*(text_scale-100)/100,0,INT32_MAX);
    int64_t bar=count ? (int64_t)button+pad[1]+pad[3] : 0;
    int64_t fixed=bar+border[1]+border[3]+pad[1]+pad[3]+separator+title+margin;
    im_fixed width=clamp(m->desired_width,im_value(p,IM_VALUE_ContentDialogMinWidth)[0],
                         im_value(p,IM_VALUE_ContentDialogMaxWidth)[0]);
    im_fixed height=clamp(m->full ? m->height : fixed+m->content_height,
                          im_value(p,IM_VALUE_ContentDialogMinHeight)[0],im_value(p,IM_VALUE_ContentDialogMaxHeight)[0]);
    if (width>m->width) width=m->width;
    if (height>m->height) height=m->height;
    int columns=count==3 ? 3 : 2;
    im_fixed space=width-border[0]-border[2]-pad[0]-pad[2]-(columns-1)*gap;
    if (height<fixed || space<columns*IM_TOUCH_MIN_DIP*IM_ONE) return false;
    im_dialog_layout l={.full=m->full};
    im_fixed x=(m->width-width)/2, y=(m->height-height)/2;
    l.bounds=(im_rect){x,y,x+width,y+height};
    im_fixed left=x+border[0]+pad[0], right=x+width-border[2]-pad[2];
    im_fixed top=y+border[1]+pad[1], bottom=y+height-border[3];
    if (title) {
        im_fixed span=m->title_width ? clamp(m->title_width,0,right-left) : right-left;
        im_fixed start=d->options.rtl ? right-span : left;
        l.title=(im_rect){start,top,start+span,top+title};
    }
    l.content=(im_rect){left,top+title+margin,right,bottom-(im_fixed)bar-separator-pad[3]};
    l.limit=clamp(m->content_height-(l.content.bottom-l.content.top),0,INT32_MAX);
    if (count) {
        bool mirror=d->options.rtl;
        l.commands=(im_rect){x+border[0],bottom-(im_fixed)bar,x+width-border[2],bottom};
        /* A single action occupies the trailing star column in WinUI. */
        int index=count==1 ? 1 : 0;
        for (int i=0;i<3;++i) {
            const char *label=d->options.buttons[i].label;
            if (!label || !*label) continue;
            int column=mirror ? columns-1-index : index;
            im_fixed start=left+column*gap+space*column/columns;
            im_fixed end=left+column*gap+space*(column+1)/columns;
            l.buttons[i]=(im_rect){start,bottom-pad[3]-button,end,bottom-pad[3]};
            ++index;
        }
    }
    l.scale=m->scale ? m->scale : IM_ONE;
    if (d->tree && !publish_bounds(d,&l)) return false;
    d->layout=l;
    d->measured=*m;
    d->text_scale=text_scale;
    d->captured=false;
    d->hover=IM_DIALOG_ROOT;
    scroll_by(d,0);
    return true;
}

bool im_content_dialog_arrange(im_content_dialog *d, const im_dialog_measure *m) {
    return arrange(d,m,d && d->text_scale ? d->text_scale : 100);
}

static void set_focus(im_content_dialog *d, im_dialog_button target) {
    d->space_pressed=false;
    d->focus=target;
    if (d->tree) (void)im_peer_set_focus(d->tree,target<IM_DIALOG_CONTENT ? d->actions[target] : d->peer);
}

static void move_focus(im_content_dialog *d, bool reverse, bool tab) {
    uint64_t generation=d->generation;
    int count=tab && d->options.content_focusable ? 4 : 3;
    int index=(int)d->focus;
    if (index>=count) index=reverse ? 0 : count-1;
    for (int i=0; i<count; ++i) {
        index=(index+(reverse ? count-1 : 1))%count;
        im_dialog_button next=(im_dialog_button)index;
        bool available=next==IM_DIALOG_CONTENT || im_content_dialog_enabled(d,next);
        if (generation!=d->generation) return;
        if (available) {
            set_focus(d,next);
            return;
        }
    }
}

static bool inside(im_rect r, int64_t x, int64_t y) {
    return x>=r.left && x<r.right && y>=r.top && y<r.bottom;
}

static bool on_pen(const im_input_event *e) {
    return !(e->pointer_valid_mask&IM_POINTER_HAS_PEN_FLAGS) ||
           !(e->pen_flags&(IM_PEN_FLAG_ERASER|IM_PEN_FLAG_BARREL));
}

static im_rect on_touch(im_rect r) {
    if (r.bottom-r.top<IM_TOUCH_MIN_DIP*IM_ONE) {
        r.top-=(IM_TOUCH_MIN_DIP*IM_ONE-(r.bottom-r.top))/2;
        r.bottom=r.top+IM_TOUCH_MIN_DIP*IM_ONE;
    }
    return r;
}

static void on_pointer(im_content_dialog *d, const im_input_event *e) {
    if (d->captured && e->pointer_id!=d->pointer) return;
    if (e->device==IM_DEVICE_PEN && !on_pen(e)) {
        d->captured=false;
        d->hover=IM_DIALOG_ROOT;
        return;
    }
    if (e->kind==IM_INPUT_POINTER_LEAVE) {
        d->hover=IM_DIALOG_ROOT;
        return;
    }
    if (!d->layout.scale) return;
    int64_t x=(int64_t)e->dev_x*IM_ONE/d->layout.scale;
    int64_t y=(int64_t)e->dev_y*IM_ONE/d->layout.scale;
    if (e->kind==IM_INPUT_POINTER_WHEEL) {
        if (inside(d->layout.content,x,y)) scroll_by(d,-(int64_t)e->wheel_dy*48*IM_ONE/120);
        return;
    }
    if (d->captured && d->pressed==IM_DIALOG_CONTENT) {
        if (e->kind==IM_INPUT_POINTER_MOVE) {
            scroll_by(d,d->drag_y-y);
            d->drag_y=y;
        }
        if (e->kind==IM_INPUT_POINTER_UP) d->captured=false;
        return;
    }
    im_dialog_button target=IM_DIALOG_ROOT;
    for (unsigned i=0;i<3;++i) {
        im_rect r=d->layout.buttons[i];
        if (r.right<=r.left) continue;
        if (e->device==IM_DEVICE_TOUCH) r=on_touch(r);
        if (inside(r,x,y)) target=(im_dialog_button)i;
    }
    d->hover=target;
    if (e->kind==IM_INPUT_POINTER_DOWN && !d->captured) {
        if (target==IM_DIALOG_ROOT && e->device==IM_DEVICE_TOUCH && inside(d->layout.content,x,y)) {
            target=IM_DIALOG_CONTENT;
            d->drag_y=y;
        } else if (!im_content_dialog_enabled(d,target)) return;
        d->captured=true;
        d->pointer=e->pointer_id;
        d->pressed=target;
        if (target!=IM_DIALOG_CONTENT) set_focus(d,target);
    } else if (e->kind==IM_INPUT_POINTER_UP && d->captured) {
        d->captured=false;
        if (d->pressed==target) (void)im_content_dialog_activate(d,target);
    }
}

static bool on_key(im_content_dialog *d, const im_input_event *event) {
    if (event->mods & (IM_INPUT_MOD_CTRL|IM_INPUT_MOD_ALT)) return true;
    switch (event->key) {
    case 0x21: case 0x22: {
        im_fixed page=d->layout.content.bottom-d->layout.content.top;
        scroll_by(d,event->key==0x21 ? -page : page);
        break;
    }
    case 9:
        move_focus(d,(event->mods & IM_INPUT_MOD_SHIFT)!=0,true);
        break;
    case 0x25: case 0x27:
        if (d->focus<IM_DIALOG_CONTENT) move_focus(d,(event->key==0x25)!=d->options.rtl,false);
        break;
    case 32:
        if (!event->key_repeat && d->focus<IM_DIALOG_CONTENT &&
            im_content_dialog_enabled(d,d->focus)) d->space_pressed=true;
        break;
    case 13:
        if (d->focus<IM_DIALOG_CONTENT) (void)im_content_dialog_activate(d,d->focus);
        else if (d->options.default_button)
            (void)im_content_dialog_activate(d,(im_dialog_button)(d->options.default_button-1));
        break;
    case 27: {
        if (d->space_pressed || d->captured) {
            d->space_pressed=d->captured=false;
            break;
        }
        uint64_t generation=d->generation;
        if (!im_content_dialog_activate(d,IM_DIALOG_CLOSE) && generation==d->generation)
            (void)im_content_dialog_hide(d);
        break;
    }
    }
    return true;
}

static uint32_t folded_key(uint32_t scalar) {
    uint32_t result;
    size_t n=0;
    if (im_unicode_casefold(IM_CASEFOLD_SIMPLE,&scalar,1,&result,1,&n)!=IM_UNICODE_OK || n!=1) return scalar;
    return result;
}

bool im_content_dialog_input(im_content_dialog *d, const im_input_event *event, bool content_handled) {
    if (!d || !d->owner || !event) return false;
    /* Session cleanup still applies when a child consumes the notification. */
    if (event->kind==IM_INPUT_FOCUS_LOST ||
        (event->kind==IM_INPUT_POINTER_CANCEL && (!d->captured || event->pointer_id==d->pointer))) {
        d->captured=d->space_pressed=false;
        d->hover=IM_DIALOG_ROOT;
        return true;
    }
    if (event->kind==IM_INPUT_KEY_UP && event->key==32 && d->space_pressed) {
        d->space_pressed=false;
        if (!content_handled && !d->busy) (void)im_content_dialog_activate(d,d->focus);
        return true;
    }
    if (d->busy || content_handled) return true;
    if (event->kind<=IM_INPUT_POINTER_WHEEL || event->kind==IM_INPUT_POINTER_LEAVE)
        on_pointer(d,event);
    if ((event->kind==IM_INPUT_KEY_DOWN || event->kind==IM_INPUT_TEXT) &&
        (event->mods & (IM_INPUT_MOD_CTRL|IM_INPUT_MOD_ALT))==IM_INPUT_MOD_ALT) {
        uint32_t cp=event->kind==IM_INPUT_TEXT ? event->codepoint : (uint32_t)event->key;
        if (!cp || event->key_repeat) return true;
        uint64_t generation=d->generation;
        for (unsigned i=0;i<3;++i) {
            uint32_t key=d->options.buttons[i].access_key;
            if (key && folded_key(key)==folded_key(cp) &&
                (im_content_dialog_activate(d,(im_dialog_button)i) || generation!=d->generation)) break;
        }
        return true;
    }
    if (event->kind!=IM_INPUT_KEY_DOWN) return true;
    return on_key(d,event);
}

static im_dialog_default visual_default(const im_content_dialog *d) {
    im_dialog_default button=d->options.default_button;
    if (d->focus<IM_DIALOG_CONTENT && d->focus+1!=button) return IM_DIALOG_DEFAULT_NONE;
    return button;
}

static bool im_state_content_dialog(im_content_dialog *d, im_engine_state *sm, const im_palette *p) {
    static const char *const masks[]={
        "NoneVisible","PrimaryVisible","SecondaryVisible","PrimaryAndSecondaryVisible",
        "CloseVisible","PrimaryAndCloseVisible","SecondaryAndCloseVisible","AllVisible"
    };
    static const char *const defaults[]={
        "NoDefaultButton","PrimaryAsDefaultButton","SecondaryAsDefaultButton","CloseAsDefaultButton"
    };
    unsigned mask=0;
    for (unsigned i=0;i<3;++i)
        if (d->layout.buttons[i].right) mask |= 1u<<i;
    im_engine_states_init(sm,IM_ENGINE_TEMPLATE_CONTENT_DIALOG,p);
    im_engine_states_set_reduced_motion(sm,d->options.reduced_motion,0);
    d->showing_state=!d->owner || d->hiding ? "DialogHidden" :
        d->options.in_place ? "DialogShowing" : "DialogShowingWithoutSmokeLayer";
    return im_engine_states_go_to(sm,d->hiding ? "DialogShowing" : d->showing_state,0) &&
        im_engine_states_go_to(sm,d->layout.full ? "FullDialogSizing" : "DefaultDialogSizing",0) &&
        im_engine_states_go_to(sm,masks[mask],0) &&
        im_engine_states_go_to(sm,defaults[visual_default(d)],0) &&
        im_engine_states_go_to(sm,d->options.accent_border ? "AccentColorBorder" : "NoBorder",0);
}

static im_fixed device(im_fixed v, im_fixed scale) {
    return clamp((int64_t)v*scale/IM_ONE,INT32_MIN,INT32_MAX);
}

static im_rect pixels(im_rect r, im_fixed scale) {
    return (im_rect){device(r.left,scale),device(r.top,scale),device(r.right,scale),device(r.bottom,scale)};
}

static bool label(im_surface *s, const im_dialog_paint *paint, im_rect r, const char *text, bool rtl,
                  bool title, bool button, im_fixed offset, enum im_brush_id ink) {
    if (!text || !*text || r.bottom<=r.top) return true;
    size_t n=0;
    while (text[n]) ++n;
    const im_type_ramp_style *type=im_type_ramp(title ? IM_TYPE_SUBTITLE : IM_TYPE_BODY);
    const im_font *font=title ? paint->semibold : paint->body;
    im_fixed size=device(type->font_size,s->scale);
    im_fixed line=im_font_scale_units(font,font->metrics.ascent-font->metrics.descent,size);
    if (line<=0) line=device(type->line_height,s->scale);
    im_para_run run={.byte_end=(uint32_t)n,.font=font,
        .font_size=(im_fixed)((int64_t)size*paint->text_scale/100),.kerning=true,
        .color=im_brush_over(&s->palette,ink,0,IM_ONE,s->scale)};
    im_para_style style={.max_width=r.right-r.left,.line_height=(im_fixed)((int64_t)line*paint->text_scale/100),
        .max_lines=button ? 1 : title ? 2 : 0,.wrap=button ? IM_PARA_NO_WRAP : IM_PARA_WRAP,
        .align=button ? IM_PARA_ALIGN_CENTER : rtl ? IM_PARA_ALIGN_RIGHT : IM_PARA_ALIGN_LEFT,
        .base_dir=IM_BIDI_BASE_AUTO};
    im_paragraph para;
    if (!im_paragraph_build(&para,paint->alloc,text,n,&run,1,&style)) return false;
    bool ok=im_layer_push_clip_rect(s->layers,r);
    if (ok) {
        im_fixed y=r.top+(button ? (r.bottom-r.top-para.height)/2 : -device(offset,s->scale));
        ok=im_paragraph_draw(s,paint->alloc,&para,r.left,y);
        im_layer_pop_clip(s->layers);
    }
    im_paragraph_destroy(&para);
    return ok;
}

static bool draw_panel(im_content_dialog *d, im_surface *s, const im_dialog_paint *paint,
                       const im_engine_state *sm, uint32_t elapsed) {
    const im_dialog_layout *l=&d->layout;
    im_fixed scale=s->scale;
    im_rect box=pixels(l->bounds,scale);
    im_fixed radius=device(im_value(&s->palette,IM_VALUE_OverlayCornerRadius)[0],scale);
    im_fixed border=device(im_value(&s->palette,IM_VALUE_ContentDialogBorderWidth)[0],scale);
    im_radii corners={radius,radius,radius,radius};
    im_fill(s,box,corners,IM_BRUSH_ContentDialogBackground);
    im_rect top=box;
    if (l->commands.bottom) top.bottom=device(l->commands.top,scale);
    im_fill(s,top,l->commands.bottom ? (im_radii){radius,radius,0,0} : corners,IM_BRUSH_ContentDialogTopOverlay);
    if (l->commands.bottom) {
        im_rect divider=top;
        divider.top=divider.bottom-device(im_value(&s->palette,IM_VALUE_ContentDialogSeparatorThickness)[3],scale);
        im_fill(s,divider,(im_radii){0},IM_BRUSH_ContentDialogSeparatorBorderBrush);
    }
    uint32_t edge=im_brush_over(&s->palette,IM_BRUSH_ContentDialogBorderBrush,0,IM_ONE,scale);
    edge=im_engine_states_sample_color(sm,"BackgroundElement","BorderBrush",elapsed,edge);
    im_stroke_argb(s,box,corners,border,edge);
    bool rtl=d->options.rtl;
    if (!label(s,paint,pixels(l->title,scale),d->options.title,rtl,true,false,0,IM_BRUSH_ContentDialogForeground) ||
        !label(s,paint,pixels(l->content,scale),d->options.content,rtl,false,false,d->offset,IM_BRUSH_ContentDialogForeground))
        return false;
    static const enum im_brush_id colors[2][4]={
        {IM_BRUSH_ButtonForeground,IM_BRUSH_ButtonForegroundPointerOver,IM_BRUSH_ButtonForegroundPressed,IM_BRUSH_ButtonForegroundDisabled},
        {IM_BRUSH_AccentButtonForeground,IM_BRUSH_AccentButtonForegroundPointerOver,IM_BRUSH_AccentButtonForegroundPressed,IM_BRUSH_AccentButtonForegroundDisabled}
    };
    uint64_t generation=d->generation;
    for (unsigned i=0;i<3;++i) {
        if (!l->buttons[i].right) continue;
        bool enabled=im_content_dialog_enabled(d,(im_dialog_button)i);
        if (d->generation!=generation) return false;
        bool down=(d->space_pressed && d->focus==i) || (d->captured && d->pressed==i && d->hover==i);
        im_button_state state=!enabled ? IM_DISABLED : down ? IM_PRESSED : d->hover==i ? IM_HOVER : IM_REST;
        bool accent=visual_default(d)==i+1;
        im_rect action=pixels(l->buttons[i],scale);
        im_draw_button(s,action,accent ? IM_BUTTON_ACCENT : IM_BUTTON,state);
        if (!label(s,paint,action,d->options.buttons[i].label,rtl,false,true,0,colors[accent][state])) return false;
        if (paint->keyboard_focus && d->focus==i && !im_engine_input_draw_button_focus(s,l->buttons[i])) return false;
    }
    return true;
}

bool im_content_dialog_draw(im_content_dialog *d, im_surface *s, const im_dialog_paint *paint, uint32_t elapsed) {
    if (!d || !s || !paint || !s->pixels || s->width<=0 || s->height<=0 || s->width>32767 || s->height>32767 ||
        s->stride<s->width || (unsigned)s->palette.theme>IM_THEME_HIGH_CONTRAST) return false;
    im_engine_state sm;
    if (!im_state_content_dialog(d,&sm,&s->palette)) return false;
    if (!d->owner) return true;
    const im_dialog_layout *l=&d->layout;
    if (l->scale!=s->scale || s->scale<=0 || s->scale>8*IM_ONE || !s->layers ||
        !paint->body || !paint->semibold || paint->text_scale<100 || paint->text_scale>300 ||
        !paint->alloc.alloc || !paint->alloc.free || !paint->alloc.realloc) return false;
    if (d->text_scale!=paint->text_scale && !arrange(d,&d->measured,paint->text_scale)) return false;
    /* ContentDialog_Partial.cpp removes smoke from the in-place template.
       A popup animates its panel and smoke together outside that template. */
    im_engine_state popup;
    im_engine_state *motion=&sm;
    if (!d->options.in_place && !d->options.reduced_motion) {
        im_engine_states_init(&popup,IM_ENGINE_TEMPLATE_CONTENT_DIALOG,&s->palette);
        if (!im_engine_states_go_to(&popup,"DialogShowing",0)) return false;
        motion=&popup;
    }
    if (d->hiding) {
        elapsed-=d->last_frame;
        if (!im_engine_states_go_to(motion,"DialogHidden",0)) return false;
        if (!im_engine_states_is_animating(motion,elapsed)) {
            im_content_dialog_finish_exit(d);
            return true;
        }
    } else d->last_frame=elapsed;
    im_fixed opacity=im_engine_states_sample_fixed(motion,"LayoutRoot","Opacity",elapsed,IM_ONE);
    if (opacity<=0) return true;
    im_fixed zoom=im_engine_states_sample_fixed(motion,"ScaleTransform","ScaleX",elapsed,IM_ONE);
    im_rect box=pixels(l->bounds,s->scale);
    im_rect canvas={0,0,s->width*IM_ONE,s->height*IM_ONE};
    const im_transform *saved=s->transform;
    im_transform local=im_transform_scale_at(zoom,zoom,box.left+(box.right-box.left)/2,box.top+(box.bottom-box.top)/2);
    im_transform combined=local;
    if (saved && !im_transform_multiply(&local,saved,&combined)) return false;
    if (opacity<IM_ONE && im_layer_push(s->layers,canvas,(uint8_t)((opacity*255+IM_ONE/2)/IM_ONE),
                                         false,(im_radii){0})==IM_LAYER_ERR) return false;
    if (!d->options.in_place && !d->options.external_smoke) im_fill(s,canvas,(im_radii){0},IM_BRUSH_ContentDialogSmokeFill);
    if (zoom!=IM_ONE) s->transform=&combined;
    uint64_t generation=d->generation;
    bool ok=draw_panel(d,s,paint,&sm,elapsed);
    if (ok && generation==d->generation) d->painted=true;
    s->transform=saved;
    if (opacity<IM_ONE) im_layer_pop(s->layers);
    return ok;
}
