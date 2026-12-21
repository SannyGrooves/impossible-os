/* MenuFlyoutPresenter and MenuFlyoutItem geometry from the pinned WinUI styles (MIT). */
#include "controls/menu.h"
#include "unicode.h"
#include "access_key_utf8.h"
#include "layer.h"
#include "paragraph.h"

#define DIP(x) ((x) * IM_ONE)

static im_fixed larger(im_fixed a, im_fixed b) { return a > b ? a : b; }
static im_fixed smaller(im_fixed a, im_fixed b) { return a < b ? a : b; }

static size_t length(const char *s) {
    size_t n = 0;
    if (s) while (s[n]) ++n;
    return n;
}

static bool valid_text(const char *s) {
    size_t n = length(s);
    if (n > UINT32_MAX) return false;
    for (size_t i = 0; i < n;) {
        uint32_t cp;
        size_t used = im_utf8_decode(s + i, n - i, &cp);
        if (!used || (cp == 0xfffdu && used != 3)) return false;
        i += used;
    }
    return true;
}

/* The popup manager can host at most 16 simultaneous levels. Check the
   complete branch before publishing a root, including currently hidden nodes. */
static bool valid_tree(const im_menu_item *items, size_t count, const im_menu_item **path, unsigned depth, size_t *remaining) {
    if (count > *remaining) return false;
    *remaining -= count;
    if (depth >= 16 || !items || !count || count > SIZE_MAX / sizeof(*items) || count > INT32_MAX) return false;
    for (unsigned i = 0; i < depth; ++i) if (path[i] == items) return false;
    path[depth] = items;
    for (size_t i = 0; i < count; ++i) {
        const im_menu_item *item = &items[i];
        char key[4];
        if ((item->access_key && !access_key_utf8(item->access_key,key)) || !valid_text(item->access_sequence) ||
            (unsigned)item->kind > IM_MENU_SEPARATOR || (unsigned)item->icon >= IM_ICON_COUNT ||
            !valid_text(item->label) || !valid_text(item->hint) ||
            (item->kind != IM_MENU_SEPARATOR && (!item->label || !*item->label))) return false;
        if (item->kind == IM_MENU_SPLIT || item->kind == IM_MENU_SUBMENU) {
            if (!valid_tree(item->children, item->count, path, depth + 1, remaining)) return false;
        } else if (item->children || item->count) return false;
    }
    return true;
}

static im_text_style menu_style(const im_menu_options *o, bool hint) {
    const im_type_ramp_style *r = im_type_ramp(hint ? IM_TYPE_CAPTION : IM_TYPE_BODY);
    im_fixed size = (im_fixed)((int64_t)r->font_size * o->text_scale / 100);
    im_fixed height = o->font->hhea_height ? im_font_scale_units(o->font, o->font->hhea_height, size)
                                          : (im_fixed)((int64_t)r->line_height * o->text_scale / 100);
    return (im_text_style){.font=o->font, .font_size=size, .line_height=height, .kerning=true, .wrap=IM_TEXT_NO_WRAP};
}

static bool measure_text(const im_menu_options *o, const char *text, bool hint, im_fixed *width) {
    if (!text || !*text) return true;
    im_text_style style = menu_style(o, hint);
    im_fixed w, h;
    if (!im_text_layout_measure(o->alloc, text, length(text), &style, &w, &h) || w < 0 || h < 0) return false;
    *width = larger(*width, w);
    return true;
}

static im_rect mirror(im_rect r, im_fixed w) {
    if (r.right <= r.left) return (im_rect){0};
    return (im_rect){w-r.right,r.top,w-r.left,r.bottom};
}

static im_fixed whole_dip(im_fixed v) {
    if (v > INT32_MAX-IM_ONE+1) return INT32_MAX;
    return (v+IM_ONE-1) & ~(IM_ONE-1);
}

static im_fixed centered_offset(im_fixed available, im_fixed desired) {
    return ((available-whole_dip(desired)+IM_ONE)/(2*IM_ONE))*IM_ONE;
}

static bool default_padding(const im_menu_options *o) {
    return o->density == IM_MENU_STANDARD || (o->density == IM_MENU_AUTO && o->touch);
}

bool im_menu_measure(const im_menu_options *o, const im_menu_item *items, size_t count,
                     im_menu_layout *layout, im_menu_row *rows) {
    const im_menu_item *path[16];
    size_t remaining = IM_MENU_MAX_TREE_ITEMS;
    if (!o || !layout || !rows || !o->font || !o->alloc.alloc || !o->alloc.realloc || !o->alloc.free ||
        (unsigned)o->density > IM_MENU_COMPACT || (unsigned)o->palette.theme > IM_CONTRAST || o->text_scale < 100 || o->text_scale > 300 ||
        o->max_height <= 0 || count > SIZE_MAX / sizeof(*rows) || !valid_tree(items,count,path,0,&remaining)) return false;
    const im_palette *pal = &o->palette;
    const im_fixed *border = im_value(pal, IM_VALUE_MenuFlyoutPresenterBorderThemeThickness);
    const im_fixed *padding = im_value(pal, IM_VALUE_MenuFlyoutPresenterThemePadding);
    const im_fixed *margin = im_value(pal, IM_VALUE_MenuFlyoutItemMargin);
    const im_fixed *pad = im_value(pal, default_padding(o) ? IM_VALUE_MenuFlyoutItemThemePadding :
                                                               IM_VALUE_MenuFlyoutItemThemePaddingNarrow);
    const im_fixed *sep = im_value(pal, IM_VALUE_MenuFlyoutSeparatorThemePadding);
    im_fixed line = menu_style(o,false).line_height;
    if (line <= 0 || line > DIP(1024)) return false;
    im_fixed hint_line = menu_style(o,true).line_height;
    if (hint_line <= 0 || hint_line > DIP(1024)) return false;
    im_fixed vertical = pad[1]+pad[3]+margin[1]+margin[3];
    im_fixed separator = sep[1] + im_value(pal, IM_VALUE_MenuFlyoutSeparatorHeight)[0] + sep[3];
    im_fixed top = border[1]+padding[1], bottom = border[3]+padding[3];
    int64_t extent = top + bottom;
    bool check = false, icon = false, sub = false, split = false;
    im_fixed label = 0, hint = 0;
    for (size_t i = 0; i < count; ++i) {
        const im_menu_item *item = &items[i];
        im_fixed content = larger(whole_dip(line),DIP(16));
        if (item->hint && *item->hint)
            content = larger(content,whole_dip(hint_line)+(item->kind==IM_MENU_COMMAND ? DIP(4) : 0));
        im_fixed height = content + vertical;
        /* A single target can also use the presenter padding for touch. */
        if (o->touch) height = larger(height,DIP(IM_TOUCH_MIN_DIP)-(count==1 ? top+bottom : 0));
        rows[i]=(im_menu_row){.bounds.bottom=item->kind==IM_MENU_SEPARATOR ? separator : height};
        extent += rows[i].bounds.bottom;
        if (extent > INT32_MAX) return false;
        if (item->kind == IM_MENU_SEPARATOR) continue;
        check |= item->kind == IM_MENU_TOGGLE || item->kind == IM_MENU_RADIO;
        icon |= item->icon != IM_ICON_NONE;
        sub |= item->kind == IM_MENU_SUBMENU || item->kind == IM_MENU_SPLIT;
        split |= item->kind == IM_MENU_SPLIT;
        if (!measure_text(o,item->label,false,&rows[i].label.right) || !measure_text(o,item->hint,true,&hint)) return false;
        label = larger(label,rows[i].label.right);
    }
    hint = whole_dip(hint);
    label = whole_dip(label);
    im_fixed col = im_value(pal, IM_VALUE_MenuFlyoutItemPlaceholderThemeThickness)[0];
    im_fixed x = border[0] + padding[0] + margin[0] + pad[0];
    im_fixed text = x + (check && icon ? im_value(pal, IM_VALUE_MenuFlyoutItemDoublePlaceholderThemeThickness)[0] :
                                      check || icon ? col : 0);
    im_fixed trailing = border[2] + padding[2] + margin[2] + pad[2];
    im_fixed arrow = sub ? im_value(pal, IM_VALUE_MenuFlyoutItemChevronMargin)[0]+DIP(12) : 0;
    im_fixed secondary = im_value(pal, IM_VALUE_SplitMenuFlyoutItemChevronButtonWidth)[0];
    if (o->touch && count>1) secondary = larger(secondary,DIP(IM_TOUCH_MIN_DIP));
    /* The split buttons share the space behind the label and chevron.
       Only the minimum width of the background grid depends on the button widths. */
    int64_t fixed = (int64_t)text + trailing + arrow + (hint ? (int64_t)hint + DIP(24) : 0);
    if (fixed >= o->max_width || o->max_height <= top+bottom) return false;
    im_fixed minimum = im_value(pal,o->touch ? IM_VALUE_FlyoutThemeTouchMinWidth : IM_VALUE_FlyoutThemeMinWidth)[0];
    /* The presenter binds the inner ScrollViewer minimum to FlyoutContentMinWidth. */
    minimum += border[0]+padding[0]+padding[2]+border[2];
    if (split) {
        im_fixed primary = o->touch ? DIP(IM_TOUCH_MIN_DIP) : IM_ONE;
        im_fixed controls = border[0]+padding[0]+margin[0]+primary+secondary+margin[2]+padding[2]+border[2];
        if (controls > o->max_width) return false;
        minimum = larger(minimum,controls);
    }
    im_fixed w = fixed + label > o->max_width ? o->max_width :
                 smaller(o->max_width,larger(minimum,(im_fixed)(fixed+label)));
    im_fixed h = smaller(o->max_height,larger(im_value(pal, IM_VALUE_MenuFlyoutThemeMinHeight)[0],(im_fixed)extent));
    /* A constrained split needs both actions visible before the first tap.
       Keep the native ScrollViewer minimum for non-split or fixed layouts. */
    im_fixed inner = o->touch && (!split || o->keep_touch_minimum) ? larger(w,minimum) : w;
    im_fixed end = inner-trailing, y = top;
    *layout = (im_menu_layout){w,h,(im_fixed)extent,check,icon,{border[0]+padding[0],top,w-border[2]-padding[2],h-bottom}};
    for (size_t i = 0; i < count; ++i) {
        const im_menu_item *item = &items[i];
        im_menu_row r = {0};
        im_fixed hint_margin = item->kind==IM_MENU_COMMAND ? DIP(4) : 0;
        im_fixed height = rows[i].bounds.bottom;
        im_fixed next = y + height;
        r.bounds = (im_rect){layout->viewport.left,y,inner-border[2]-padding[2],next};
        if (item->kind != IM_MENU_SEPARATOR) {
            im_fixed ink_top = y+margin[1]+pad[1];
            im_fixed ink_height = height-vertical;
            im_fixed middle = ink_top + ink_height/2;
            r.primary = r.bounds;
            if (item->kind == IM_MENU_SPLIT) {
                r.primary = (im_rect){r.bounds.left+margin[0],y+margin[1],
                                      r.bounds.right-margin[2]-secondary,next-margin[3]};
                r.secondary = (im_rect){r.primary.right,r.primary.top,r.bounds.right-margin[2],r.primary.bottom};
            }
            if (item->kind == IM_MENU_TOGGLE || item->kind == IM_MENU_RADIO)
                r.check = (im_rect){x,ink_top,x+DIP(12),ink_top+ink_height};
            if (item->icon) {
                im_fixed ix = x + (check ? col : 0);
                r.icon = (im_rect){ix,middle-DIP(8),ix+DIP(16),middle+DIP(8)};
            }
            im_fixed natural = rows[i].label.right;
            im_fixed room = end-arrow-(hint ? hint+DIP(24) : 0)-text;
            im_fixed label_top = ink_top + centered_offset(ink_height,line);
            r.label = (im_rect){text,label_top,text+smaller(room,natural),label_top+line};
            if (item->hint && *item->hint) {
                im_fixed hint_top = ink_top+hint_margin+centered_offset(ink_height-hint_margin,hint_line);
                r.hint = (im_rect){end-arrow-hint,hint_top,end-arrow,hint_top+hint_line};
            }
            if (item->kind == IM_MENU_SPLIT || item->kind == IM_MENU_SUBMENU)
                r.chevron = (im_rect){end-DIP(12),ink_top,end,ink_top+ink_height-im_value(pal,IM_VALUE_MenuFlyoutItemChevronMargin)[3]};
            if (o->rtl) {
                r.bounds = mirror(r.bounds,w);
                r.primary = mirror(r.primary,w);
                r.secondary = mirror(r.secondary,w);
                r.check = mirror(r.check,w);
                r.icon = mirror(r.icon,w);
                r.label = mirror(r.label,w);
                r.hint = mirror(r.hint,w);
                r.chevron = mirror(r.chevron,w);
            }
        }
        rows[i] = r;
        y = next;
    }
    return true;
}

static bool enabled(const im_menu *m, size_t index) {
    return index < m->count && !m->items[index].disabled && m->items[index].kind != IM_MENU_SEPARATOR;
}

static size_t selectable(const im_menu *m, size_t from, int direction) {
    for (size_t i = 0; i < m->count; ++i) {
        if (direction > 0) from = from >= m->count-1 ? 0 : from+1;
        else from = !from || from >= m->count ? m->count-1 : from-1;
        if (enabled(m,from)) return from;
    }
    return SIZE_MAX;
}

static im_fixed limit(const im_menu *m) {
    return larger(0,m->layout.extent-m->layout.height);
}

static void scroll(im_menu *m, int64_t offset) {
    m->offset = offset <= 0 ? 0 : offset >= limit(m) ? limit(m) : (im_fixed)offset;
}

static im_rect visible_viewport(const im_menu *m) {
    im_rect v = m->layout.viewport;
    if (limit(m) && v.bottom-v.top > DIP(32)) {
        if (m->offset > 0) v.top += DIP(16);
        if (m->offset < limit(m)) v.bottom -= DIP(16);
    }
    return v;
}

static void reveal(im_menu *m, size_t index) {
    im_rect r = m->rows[index].bounds;
    im_rect v = visible_viewport(m);
    im_fixed edge = m->layout.viewport.bottom-m->layout.viewport.top > DIP(32) ? DIP(16) : 0;
    if (r.top-m->offset < v.top) scroll(m,r.top-m->layout.viewport.top-edge);
    else if (r.bottom-m->offset > v.bottom) scroll(m,(int64_t)r.bottom-m->layout.viewport.bottom+edge);
}

static bool focus(im_menu *m, size_t index, bool keyboard) {
    if (!enabled(m,index)) return false;
    m->keyboard = keyboard;
    im_fixed previous = m->offset;
    if (keyboard) reveal(m,index);
    if (previous != m->offset && m->tree && im_menu_sync_peers(m,m->peer_left,m->peer_top) != IM_PEER_OK) return false;
    if (m->focus == index) return true;
    m->focus = index;
    return m->handler(m,IM_MENU_FOCUS,index,m->ctx);
}

bool im_menu_restore_selection(im_menu *m) {
    if (!m || !m->open) return false;
    if (!enabled(m,m->pending)) m->pending = SIZE_MAX;
    if (enabled(m,m->focus)) return true;
    size_t next = selectable(m,m->focus,1);
    if (next != SIZE_MAX) return focus(m,next,true);
    m->focus = SIZE_MAX;
    return !m->tree || im_peer_set_focus(m->tree,m->peer)==IM_PEER_OK;
}

void im_menu_init(im_menu *ctl) {
    if (ctl) *ctl = (im_menu){0};
}

bool im_menu_show(im_menu *m, const im_menu_options *o, const im_menu_item *items,
                  size_t count, im_menu_row *rows, im_menu_handler handler, IM_CONTEXT void *ctx) {
    im_menu_layout layout;
    if (!m || m->open || !handler || !im_menu_measure(o,items,count,&layout,rows)) return false;
    *m = (im_menu){.options=*o,.items=items,.count=count,.rows=rows,.layout=layout,.handler=handler,.ctx=ctx,
                   .generation=m->generation+1,.open=true,.focus=SIZE_MAX,.hover=SIZE_MAX,.pressed=SIZE_MAX,
                   .expanded=SIZE_MAX,.pending=SIZE_MAX,.delay_ms=400};
    m->focus = selectable(m,SIZE_MAX,1);
    if (o->touch && m->focus<count && items[m->focus].kind==IM_MENU_SPLIT) m->focus=SIZE_MAX;
    if (m->focus != SIZE_MAX) reveal(m,m->focus);
    return true;
}

void im_menu_close(im_menu *m) {
    if (!m) return;
    im_peer_tree *tree = m->tree;
    im_peer_id peer = m->peer;
    *m = (im_menu){.generation=m->generation+1};
    if (tree) (void)im_peer_remove(tree,peer);
}

static bool publish(im_menu *m) {
    return !m->tree || im_menu_sync_peers(m,m->peer_left,m->peer_top) == IM_PEER_OK;
}

bool im_menu_activate(im_menu *ctl, size_t index, bool secondary) {
    if (!ctl || !ctl->open || !enabled(ctl,index)) return false;
    im_menu_kind kind = ctl->items[index].kind;
    bool expand = kind == IM_MENU_SUBMENU || (secondary && kind == IM_MENU_SPLIT);
    if (secondary && !expand) return false;
    ctl->pending = SIZE_MAX;
    if (expand) {
        uint64_t generation = ctl->generation;
        /* Automation can expand a row outside the visible viewport. Reveal
           it before the popup owner translates the anchor to screen space. */
        im_rect row = ctl->rows[index].bounds, v = visible_viewport(ctl);
        if (row.top-ctl->offset < v.top || row.bottom-ctl->offset > v.bottom) {
            if (!focus(ctl,index,true) || generation != ctl->generation || !enabled(ctl,index)) return false;
        }
        if (!ctl->handler(ctl,IM_MENU_EXPAND,index,ctl->ctx)) return false;
        if (ctl->generation == generation) {
            /* The popup restores its owner on return. While the submenu
               is pending, keyboard focus stays on the previous item. */
            ctl->focus = index;
            ctl->expanded = index;
            return publish(ctl);
        }
        return true;
    }
    return ctl->handler(ctl,IM_MENU_EXECUTE,index,ctl->ctx);
}

static uint32_t fold(uint32_t c) {
    size_t n = 0;
    uint32_t out;
    if (im_unicode_casefold(IM_CASEFOLD_SIMPLE,&c,1,&out,1,&n) != IM_UNICODE_OK || n != 1) return c;
    return out;
}

bool im_menu_context_key(const im_input_event *event) {
    if (!event || event->kind != IM_INPUT_KEY_DOWN || event->key_repeat) return false;
    unsigned mods = event->mods & (IM_INPUT_MOD_SHIFT | IM_INPUT_MOD_ALT | IM_INPUT_MOD_CTRL);
    return (event->key == 0x5d && !mods) || (event->key == 0x79 && mods == IM_INPUT_MOD_SHIFT);
}

static bool on_key(im_menu *m, const im_input_event *e) {
    int key = e->kind == IM_INPUT_TEXT ? 0 : e->key;
    /* MenuFlyoutKeyPressProcess.h invokes on release. Tab stays inside the presenter. */
    if (e->kind == IM_INPUT_KEY_UP) {
        if (!m->pressed_key || key != m->pressed_key) return false;
        size_t index = m->pressed;
        m->pressed_key = 0;
        m->pressed = SIZE_MAX;
        return index==m->focus && !m->captured && im_menu_activate(m,index,false);
    }
    if (m->pressed_key) {
        if (e->kind==IM_INPUT_TEXT || key==m->pressed_key) return true;
        m->pressed_key = 0;
        m->pressed = SIZE_MAX;
    }
    m->pending = SIZE_MAX;
    m->edge = 0;
    if (key == IM_VK_TAB) return true;
    if (key == IM_VK_ESCAPE || key == IM_VK_MENU)
        return m->handler(m,IM_MENU_DISMISS,m->focus,m->ctx);
    if (key == IM_VK_UP || key == IM_VK_DOWN || (!m->options.winui_navigation && (key == 0x23 || key == 0x24))) {
        int direction = key == IM_VK_UP || key == 0x23 ? -1 : 1;
        return focus(m,selectable(m,key == 0x23 || key == 0x24 ? SIZE_MAX : m->focus,direction),true);
    }
    if (key == IM_VK_RETURN || key == IM_VK_SPACE) {
        if (!enabled(m,m->focus) || e->key_repeat || m->captured) return false;
        m->pressed_key = key;
        m->pressed = m->focus;
        m->secondary = false;
        return true;
    }
    if (key == IM_VK_LEFT || key == IM_VK_RIGHT) {
        if ((key == IM_VK_RIGHT) != (m->options.rtl && !m->options.winui_navigation)) return im_menu_activate(m,m->focus,true);
        return m->handler(m,IM_MENU_COLLAPSE,m->focus,m->ctx);
    }
    uint32_t cp = e->kind == IM_INPUT_TEXT ? e->codepoint : (uint32_t)key;
    if (cp < 32 || (e->mods & IM_INPUT_MOD_CTRL)) return false;
    bool access = (e->mods & IM_INPUT_MOD_ALT) != 0;
    if (!access && (m->options.winui_navigation || e->kind != IM_INPUT_TEXT)) return false;
    size_t index = m->focus;
    for (size_t i = 0; i < m->count; ++i) {
        index = index >= m->count-1 ? 0 : index+1;
        if (!enabled(m,index)) continue;
        const im_menu_item *item = &m->items[index];
        if (access) {
            if (fold(item->access_key) == fold(cp)) return im_menu_activate(m,index,false);
        } else {
            uint32_t first;
            im_utf8_decode(item->label,length(item->label),&first);
            if (fold(first) == fold(cp)) return focus(m,index,true);
        }
    }
    return false;
}

static void cancel_pointer(im_menu *m) {
    m->pressed_key = 0;
    m->captured = m->panning = false;
    m->pressed = m->hover = m->pending = SIZE_MAX;
    m->edge = 0;
}

static bool inside(im_rect r, im_fixed x, im_fixed y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

static bool on_touch(im_menu *m, im_fixed y) {
    int64_t delta = (int64_t)m->pointer_y-y;
    if (!m->panning && delta < DIP(4) && delta > -DIP(4)) return false;
    scroll(m,m->offset+delta);
    m->pointer_y = y;
    m->panning = true;
    m->pressed = m->pending = SIZE_MAX;
    m->edge = 0;
    return true;
}

static bool on_pen(const im_input_event *e) {
    return !(e->pointer_valid_mask & IM_POINTER_HAS_PEN_FLAGS) ||
           !(e->pen_flags & (IM_PEN_FLAG_BARREL | IM_PEN_FLAG_ERASER));
}

/* A touch opening retains WinUI's inner minimum. On hover, arrange both
   split buttons inside the viewport before choosing which one to highlight.
   A press without hover still targets the button that was drawn. */
static bool fit_split_buttons(im_menu *m) {
    im_rect v = m->layout.viewport;
    bool changed = false;
    for (size_t i=0; i<m->count; ++i) {
        if (m->items[i].kind!=IM_MENU_SPLIT) continue;
        im_menu_row *r = &m->rows[i];
        im_fixed shift = m->options.rtl ? v.left-r->bounds.left : v.right-r->bounds.right;
        if (!shift) continue;
        changed = true;
        r->bounds.left = v.left;
        r->bounds.right = v.right;
        r->secondary.left += shift;
        r->secondary.right += shift;
        r->chevron.left += shift;
        r->chevron.right += shift;
        bool hint = r->hint.right>r->hint.left;
        if (hint) {
            r->hint.left += shift;
            r->hint.right += shift;
        }
        if (m->options.rtl) {
            r->primary.left = r->secondary.right;
            r->label.left = larger(r->label.left,hint ? r->hint.right+DIP(24) : r->primary.left);
        } else {
            r->primary.right = r->secondary.left;
            r->label.right = smaller(r->label.right,hint ? r->hint.left-DIP(24) : r->primary.right);
        }
    }
    return changed;
}

static bool on_pointer(im_menu *m, const im_input_event *e, im_fixed x, im_fixed y) {
    if (m->captured && m->pointer != e->pointer_id) return false;
    if (e->kind == IM_INPUT_POINTER_CANCEL || (e->device == IM_DEVICE_PEN && !on_pen(e))) {
        cancel_pointer(m);
        return true;
    }
    if (e->kind == IM_INPUT_POINTER_WHEEL) {
        cancel_pointer(m);
        scroll(m,m->offset-(int64_t)e->wheel_dy*DIP(48)/120);
        return true;
    }
    if (e->kind == IM_INPUT_POINTER_MOVE && m->captured && e->device == IM_DEVICE_TOUCH)
        return on_touch(m,y);
    im_rect v = m->layout.viewport;
    bool touch = e->device==IM_DEVICE_TOUCH;
    if (touch && m->count==1 && !limit(m) && y>=0 && y<m->layout.height)
        y=larger(v.top,smaller(y,v.bottom-1));
    if (!inside(v,x,y)) {
        m->hover = m->pending = SIZE_MAX;
        m->edge = 0;
        if (e->kind == IM_INPUT_POINTER_UP) cancel_pointer(m);
        return false;
    }
    if (m->options.touch && !touch && !m->captured && e->kind==IM_INPUT_POINTER_MOVE &&
        fit_split_buttons(m)) {
        uint64_t generation = m->generation;
        if (!publish(m) || m->generation!=generation || !m->open) return false;
    }
    im_rect visible = visible_viewport(m);
    int edge = y < visible.top ? -1 : y >= visible.bottom ? 1 : 0;
    if (edge != m->edge) {
        m->edge = edge;
        m->due = e->timestamp_ms + 80;
        m->pending = SIZE_MAX;
    }
    if (edge) {
        if (e->kind == IM_INPUT_POINTER_DOWN) scroll(m,(int64_t)m->offset+edge*DIP(16));
        if (e->kind == IM_INPUT_POINTER_UP) cancel_pointer(m);
        return true;
    }
    size_t i = 0;
    while (i < m->count && !inside(m->rows[i].bounds,x,y+m->offset)) ++i;
    bool secondary = i < m->count && inside(m->rows[i].secondary,x,y+m->offset);
    if (touch && i<m->count && m->items[i].kind==IM_MENU_SPLIT) {
        /* Both buttons extend through their padding, but never across the divider. */
        im_rect button = m->rows[i].secondary;
        secondary = m->options.rtl ? x<button.right : x>=button.left;
    } else if (i < m->count && m->items[i].kind == IM_MENU_SPLIT && !secondary &&
        !inside(m->rows[i].primary,x,y+m->offset)) i = m->count;
    if (e->kind == IM_INPUT_POINTER_UP) {
        bool invoke = m->captured && !m->panning && m->pressed == i && m->secondary == secondary;
        cancel_pointer(m);
        return invoke && im_menu_activate(m,i,secondary);
    }
    if (e->kind == IM_INPUT_POINTER_DOWN) {
        if (!enabled(m,i)) return false;
        m->pressed_key = 0;
        m->captured = true;
        m->pointer = e->pointer_id;
        m->pressed = i;
        m->secondary = secondary;
        m->pointer_y = y;
        m->pending = SIZE_MAX;
        return m->items[i].kind==IM_MENU_SUBMENU || focus(m,i,false);
    }
    if (e->kind != IM_INPUT_POINTER_MOVE) return false;
    if (m->hover != i || m->secondary != secondary) {
        m->hover = i;
        m->pending = SIZE_MAX;
        if (!m->captured) m->secondary = secondary;
        if (enabled(m,i) && !m->captured && e->device != IM_DEVICE_TOUCH) {
            if (m->items[i].kind == IM_MENU_SUBMENU || secondary) {
                m->pending = i;
                m->due = e->timestamp_ms + m->delay_ms;
            }
            return m->items[i].kind==IM_MENU_SUBMENU || focus(m,i,false);
        }
    }
    return i < m->count;
}

static bool dispatch(im_menu *m, const im_input_event *event, im_fixed scale) {
    if (!m || !m->open || !event || scale <= 0) return false;
    if (event->kind == IM_INPUT_KEY_DOWN || event->kind == IM_INPUT_KEY_UP || event->kind == IM_INPUT_TEXT) return on_key(m,event);
    if (event->kind == IM_INPUT_FOCUS_LOST) return m->handler(m,IM_MENU_DISMISS,m->focus,m->ctx);
    if (event->kind == IM_INPUT_POINTER_LEAVE) {
        m->edge = 0;
        m->hover = m->pending = SIZE_MAX;
        return true;
    }
    if (event->kind > IM_INPUT_POINTER_WHEEL) return false;
    int64_t x = (int64_t)event->dev_x*IM_ONE/scale, y = (int64_t)event->dev_y*IM_ONE/scale;
    if (x < INT32_MIN || x > INT32_MAX || y < INT32_MIN || y > INT32_MAX) return false;
    return on_pointer(m,event,(im_fixed)x,(im_fixed)y);
}

bool im_menu_input(im_menu *m, const im_input_event *event, im_fixed scale) {
    if (!m) return false;
    im_fixed before = m->offset;
    uint64_t generation = m->generation;
    bool handled = dispatch(m,event,scale);
    /* Keyboard focus publishes before notifying its handler. */
    if (event && event->kind <= IM_INPUT_POINTER_WHEEL && m->generation==generation && m->offset!=before && !publish(m)) return false;
    return handled;
}

bool im_menu_tick(im_menu *m, uint64_t generation, uint32_t now_ms) {
    if (!m || !m->open || generation != m->generation || now_ms-m->due > INT32_MAX) return false;
    if (m->edge) {
        im_fixed old = m->offset;
        scroll(m,(int64_t)m->offset+m->edge*DIP(12));
        m->due = now_ms + 60;
        if (old == m->offset) m->edge = 0;
        return old != m->offset && publish(m);
    }
    return m->pending != SIZE_MAX && im_menu_activate(m,m->pending,true);
}

static size_t peer_index(const im_menu *m, im_peer_tree *tree, im_peer_id id) {
    if (m->tree == tree && m->open)
        for (size_t i=0; i<m->count; ++i) if (m->rows[i].peer == id) return i;
    return SIZE_MAX;
}

static im_peer_result invoke(im_peer_tree *tree, im_peer_id id, IM_CONTEXT void *ctx) {
    im_menu *m = ctx;
    size_t index = peer_index(m,tree,id);
    if (index == SIZE_MAX) return IM_PEER_ERR_REMOVED;
    return im_menu_activate(m,index,false) ? IM_PEER_OK : IM_PEER_ERR_DISABLED;
}

static im_peer_result toggle_state(im_peer_tree *tree, im_peer_id id, IM_CONTEXT void *ctx, im_peer_toggle_state *out) {
    im_menu *m = ctx;
    size_t index = peer_index(m,tree,id);
    if (index == SIZE_MAX) return IM_PEER_ERR_REMOVED;
    *out = m->items[index].checked ? IM_TOGGLE_STATE_ON : IM_TOGGLE_STATE_OFF;
    return IM_PEER_OK;
}

static im_peer_result expand(im_peer_tree *tree, im_peer_id id, IM_CONTEXT void *ctx) {
    im_menu *m = ctx;
    size_t index = peer_index(m,tree,id);
    if (index == SIZE_MAX) return IM_PEER_ERR_REMOVED;
    return m->expanded == index || im_menu_activate(m,index,true) ? IM_PEER_OK : IM_PEER_ERR_DISABLED;
}

static im_peer_result collapse(im_peer_tree *tree, im_peer_id id, IM_CONTEXT void *ctx) {
    im_menu *m = ctx;
    size_t index = peer_index(m,tree,id);
    if (index == SIZE_MAX) return IM_PEER_ERR_REMOVED;
    if (m->expanded != index) return IM_PEER_OK;
    uint64_t generation = m->generation;
    if (!m->handler(m,IM_MENU_COLLAPSE,index,m->ctx)) return IM_PEER_ERR_INVALID;
    if (generation == m->generation) {
        m->expanded = SIZE_MAX;
        if (!publish(m)) return IM_PEER_ERR_REMOVED;
    }
    return IM_PEER_OK;
}

static im_peer_result expand_state(im_peer_tree *tree, im_peer_id id, IM_CONTEXT void *ctx, im_peer_expand_state *out) {
    im_menu *m = ctx;
    size_t index = peer_index(m,tree,id);
    if (index == SIZE_MAX) return IM_PEER_ERR_REMOVED;
    *out = m->expanded == index ? IM_EXPAND_EXPANDED : IM_EXPAND_COLLAPSED;
    return IM_PEER_OK;
}

static void removed(im_peer_tree *tree, im_peer_id id, IM_CONTEXT void *ctx) {
    im_menu *m = ctx;
    if (m->tree == tree && m->peer == id) {
        m->tree = NULL;
        m->peer = IM_PEER_NONE;
    }
}

static uint32_t row_flags(const im_menu *m, size_t i) {
    uint32_t flags = IM_PEER_STATE_CONTROL_ELEMENT | IM_PEER_STATE_CONTENT_ELEMENT;
    if (enabled(m,i)) flags |= IM_PEER_STATE_ENABLED | IM_PEER_STATE_KEYBOARD_FOCUSABLE;
    if (m->expanded == i) flags |= IM_PEER_STATE_EXPANDED;
    if (m->items[i].checked) flags |= IM_PEER_STATE_SELECTED;
    if (m->tree && m->tree->focused_peer == m->rows[i].peer && m->rows[i].peer) flags |= IM_PEER_STATE_FOCUSED;
    return flags;
}

im_peer_result im_menu_sync_peers(im_menu *m, im_fixed left, im_fixed top) {
    if (!m || !m->tree || !m->open) return IM_PEER_ERR_INVALID;
    if (left > INT32_MAX-m->layout.width || top > INT32_MAX-m->layout.height) return IM_PEER_ERR_OUT_OF_RANGE;
    im_peer_tree *tree = m->tree;
    uint64_t generation = m->generation;
    m->peer_left = left;
    m->peer_top = top;
    im_rect bounds = {left,top,left+m->layout.width,top+m->layout.height};
    im_rect visible = visible_viewport(m);
    im_peer_result result = im_peer_set_bounds(tree,m->peer,bounds);
    for (size_t i=0; result==IM_PEER_OK && i<m->count; ++i) {
        if (m->generation != generation || m->tree != tree) return IM_PEER_ERR_REMOVED;
        im_peer_id id = m->rows[i].peer;
        if (m->items[i].kind==IM_MENU_SEPARATOR) continue;
        im_rect r = m->rows[i].primary;
        if (m->items[i].kind != IM_MENU_SPLIT) {
            const im_fixed *margin = im_value(&m->options.palette,IM_VALUE_MenuFlyoutItemMargin);
            r.left += margin[0];
            r.top += margin[1];
            r.right -= margin[2];
            r.bottom -= margin[3];
        }
        r.left = larger(visible.left,r.left);
        r.right = smaller(visible.right,r.right);
        r.top = larger(visible.top,r.top-m->offset);
        r.bottom = smaller(visible.bottom,r.bottom-m->offset);
        uint32_t flags = row_flags(m,i);
        if (r.bottom <= r.top || r.right <= r.left) {
            flags |= IM_PEER_STATE_OFFSCREEN;
            r = (im_rect){0};
        } else {
            r.left += left;
            r.right += left;
            r.top += top;
            r.bottom += top;
        }
        result = im_peer_set_bounds(tree,id,r);
        if (result == IM_PEER_OK) result = im_peer_set_state_flags(tree,id,flags);
        if (m->generation != generation || m->tree != tree) return IM_PEER_ERR_REMOVED;
        const char *label = m->items[i].label;
        if (result == IM_PEER_OK) result = im_peer_set_name(tree,id,label,length(label));
        if (m->generation != generation || m->tree != tree) return IM_PEER_ERR_REMOVED;
        const char *hint = m->items[i].hint;
        if (result == IM_PEER_OK) result = im_peer_set_accelerator_key(tree,id,hint,length(hint));
        char key[4] = {0};
        const char *sequence = m->items[i].access_sequence;
        size_t n = sequence ? length(sequence) : access_key_utf8(m->items[i].access_key,key);
        if (result == IM_PEER_OK) result = im_peer_set_access_key(tree,id,sequence ? sequence : key,n);
    }
    if (m->generation != generation || m->tree != tree) return IM_PEER_ERR_REMOVED;
    return result;
}

im_peer_result im_menu_create_peer(im_menu *m, im_peer_tree *tree, im_peer_id parent, im_peer_id *out) {
    if (!m || !m->open || !tree || !out || m->tree) return IM_PEER_ERR_INVALID;
    *out = IM_PEER_NONE;
    static const im_peer_pattern_ops ops = {
        .invoke=invoke,.toggle=invoke,.get_toggle_state=toggle_state,
        .expand=expand,.collapse=collapse,.get_expand_state=expand_state
    };
    static const char *const classes[] = {"MenuFlyoutItem","ToggleMenuFlyoutItem","RadioMenuFlyoutItem",
                                          "MenuFlyoutSubItem","SplitMenuFlyoutItem","MenuFlyoutSeparator"};
    im_peer_desc desc = {.role=IM_ROLE_MENU,.state_flags=IM_PEER_STATE_ENABLED|IM_PEER_STATE_CONTROL_ELEMENT,
                         .inventory_id=IM_MENU_INVENTORY_ID,.class_name="MenuFlyoutPresenter",
                         .pattern_ctx=m,.on_removed=removed};
    uint64_t generation = m->generation;
    im_peer_id root;
    im_peer_result result = im_peer_create(tree,parent,&desc,&root);
    if (result != IM_PEER_OK) return result;
    if (generation != m->generation || !im_peer_is_alive(tree,root)) {
        (void)im_peer_remove(tree,root);
        return IM_PEER_ERR_REMOVED;
    }
    m->tree = tree;
    m->peer = root;
    for (size_t i=0; i<m->count; ++i) {
        im_menu_kind kind = m->items[i].kind;
        if (kind == IM_MENU_SEPARATOR) continue;
        uint32_t patterns = kind == IM_MENU_SUBMENU ? IM_PAT_EXPAND_COLLAPSE :
            kind == IM_MENU_SPLIT ? IM_PAT_EXPAND_COLLAPSE|IM_PAT_INVOKE :
            kind == IM_MENU_TOGGLE || kind == IM_MENU_RADIO ? IM_PAT_TOGGLE : IM_PAT_INVOKE;
        im_peer_desc child = {.role=IM_ROLE_MENUITEM,
            .state_flags=row_flags(m,i),.inventory_id=IM_MENU_INVENTORY_ID,.class_name=classes[kind],
            .explicit_name=m->items[i].label,.pattern_mask=patterns,.pattern_ctx=m,.pattern_ops=&ops};
        im_peer_id id;
        result = im_peer_create(tree,root,&child,&id);
        if (generation != m->generation || m->tree != tree) return IM_PEER_ERR_REMOVED;
        if (result != IM_PEER_OK) break;
        m->rows[i].peer = id;
    }
    if (result == IM_PEER_OK) result = im_menu_sync_peers(m,0,0);
    if (result != IM_PEER_OK) (void)im_peer_remove(tree,root);
    else *out = root;
    return result;
}

const char *im_template_menu(void) {
    return IM_MENU_TEMPLATE_KEY;
}

static im_fixed scale_dip(im_fixed value, im_fixed scale) {
    int64_t v = (int64_t)value * scale / IM_ONE;
    return v < INT32_MIN ? INT32_MIN : v > INT32_MAX ? INT32_MAX : (im_fixed)v;
}

static im_rect device_rect(im_rect r, im_fixed scale) {
    return (im_rect){scale_dip(r.left,scale),scale_dip(r.top,scale),
                     scale_dip(r.right,scale),scale_dip(r.bottom,scale)};
}

static im_rect translate(im_rect r, im_fixed x, im_fixed y) {
    return (im_rect){r.left+x,r.top+y,r.right+x,r.bottom+y};
}

static im_radii corners(const im_surface *s, bool outer) {
    im_fixed radius = scale_dip(im_value(&s->palette,outer ? IM_VALUE_OverlayCornerRadius :
                                                           IM_VALUE_ControlCornerRadius)[0],s->scale);
    return (im_radii){radius,radius,radius,radius};
}

static void im_state_menu(const im_menu *m, size_t i, im_engine_state *state, uint32_t now) {
    static const im_engine_template_id ids[] = {
        IM_ENGINE_TEMPLATE_MENU_ITEM, IM_ENGINE_TEMPLATE_MENU_TOGGLE, IM_ENGINE_TEMPLATE_MENU_RADIO,
        IM_ENGINE_TEMPLATE_MENU_SUB_ITEM, IM_ENGINE_TEMPLATE_MENU_SPLIT, IM_ENGINE_TEMPLATE_MENU_SEPARATOR
    };
    const im_menu_item *item = &m->items[i];
    im_engine_states_init(state,ids[item->kind],&m->options.palette);
    im_engine_states_set_reduced_motion(state,m->options.reduced_motion,now);
    const char *common = "Normal";
    if (item->disabled) common = "Disabled";
    else if (m->expanded == i) common = "SubMenuOpened";
    else if ((m->captured || m->pressed_key) && m->pressed == i) {
        common = item->kind != IM_MENU_SPLIT ? "Pressed" : m->secondary ? "SecondaryPressed" : "PrimaryPressed";
    } else if (m->hover == i) {
        common = item->kind != IM_MENU_SPLIT ? "PointerOver" : m->secondary ? "SecondaryPointerOver" : "PrimaryPointerOver";
    }
    im_engine_states_go_to(state,common,now);
    if (item->kind == IM_MENU_TOGGLE || item->kind == IM_MENU_RADIO) {
        im_engine_states_go_to(state,item->icon ? (item->checked ? "CheckedWithIcon" : "UncheckedWithIcon") :
                                                   (item->checked ? "Checked" : "Unchecked"),now);
    } else {
        bool checks = m->layout.checks, icons = m->layout.icons;
        im_engine_states_go_to(state,checks ? (icons ? "CheckAndIconPlaceholder" : "CheckPlaceholder") :
                                              (icons ? "IconPlaceholder" : "NoPlaceholder"),now);
    }
    im_engine_states_go_to(state,default_padding(&m->options) ? "DefaultPadding" : "NarrowPadding",now);
    if (item->kind != IM_MENU_SPLIT && item->kind != IM_MENU_SUBMENU)
        im_engine_states_go_to(state,item->hint && *item->hint ? "KeyboardAcceleratorTextVisible" :
                                                                 "KeyboardAcceleratorTextCollapsed",now);
}

static bool menu_text(const im_menu_options *o, im_surface *s, im_rect r, const char *text, bool hint, uint32_t ink) {
    if (!text || !*text || r.right <= r.left) return true;
    im_text_style t = menu_style(o,hint);
    size_t n = length(text);
    im_para_run run = {.byte_end=(uint32_t)n,.font=t.font,.font_size=scale_dip(t.font_size,s->scale),
                       .color=ink,.kerning=true};
    im_para_style style = {.max_width=r.right-r.left,.line_height=scale_dip(t.line_height,s->scale),
        .max_lines=1,.trim=IM_PARA_TRIM_NONE,.wrap=IM_PARA_NO_WRAP,
        .align=o->rtl != hint ? IM_PARA_ALIGN_RIGHT : IM_PARA_ALIGN_LEFT,
        .base_dir=o->rtl ? IM_BIDI_BASE_RTL : IM_BIDI_BASE_LTR};
    im_paragraph para;
    if (!im_paragraph_build(&para,o->alloc,text,n,&run,1,&style)) return false;
    bool ok = im_layer_push_clip_rect(s->layers,r);
    if (ok) {
        ok = im_paragraph_draw(s,o->alloc,&para,r.left,r.top+(r.bottom-r.top-para.height)/2);
        im_layer_pop_clip(s->layers);
    }
    im_paragraph_destroy(&para);
    return ok;
}

static uint32_t state_color(const im_surface *s, const im_engine_state *state, const char *target,
                            const char *property, enum im_brush_id fallback, uint32_t now) {
    uint32_t base = im_brush_over(&s->palette,fallback,0,IM_ONE,s->scale);
    return im_engine_states_sample_color(state,target,property,now,base);
}

static bool draw_row(const im_menu *m, size_t i, im_surface *s, im_fixed x, im_fixed y, uint32_t now) {
    const im_menu_row *row = &m->rows[i];
    const im_menu_item *item = &m->items[i];
    const im_menu_options *o = &m->options;
    im_rect bounds = translate(row->bounds,x,y);
    if (item->kind == IM_MENU_SEPARATOR) {
        const im_fixed *pad = im_value(&s->palette,IM_VALUE_MenuFlyoutSeparatorThemePadding);
        bounds.left += pad[0];
        bounds.top += pad[1];
        bounds.right -= pad[2];
        bounds.bottom -= pad[3];
        im_fill(s,device_rect(bounds,s->scale),(im_radii){0},IM_BRUSH_MenuFlyoutSeparatorBackground);
        return true;
    }
    im_engine_state state;
    im_state_menu(m,i,&state,now);
    bool split = item->kind == IM_MENU_SPLIT;
    bool toggle = item->kind == IM_MENU_TOGGLE || item->kind == IM_MENU_RADIO;
    im_radii radii = corners(s,false);
    const im_fixed *margin = im_value(&s->palette,IM_VALUE_MenuFlyoutItemMargin);
    for (unsigned part=0; part<(split ? 2u : 1u); ++part) {
        im_rect area = translate(part ? row->secondary : row->primary,x,y);
        if (!split) {
            area.left += margin[0];
            area.right -= margin[2];
            area.top += margin[1];
            area.bottom -= margin[3];
        }
        const char *target = !split ? "LayoutRoot" : part ? "SecondaryButton" : "PrimaryButton";
        uint32_t fill = state_color(s,&state,target,"Background",IM_BRUSH_MenuFlyoutItemBackground,now);
        im_fill_argb(s,device_rect(area,s->scale),radii,fill);
        if (s->palette.theme == IM_THEME_HIGH_CONTRAST && (m->hover == i || m->pressed == i))
            im_stroke(s,device_rect(area,s->scale),radii,s->scale,IM_BRUSH_SystemControlForegroundBaseHighBrush);
    }
    if (split) {
        im_fixed edge = x + (o->rtl ? row->secondary.right : row->secondary.left-IM_ONE);
        im_fixed h = im_value(&s->palette,IM_VALUE_SplitMenuFlyoutItemSeparatorHeight)[0];
        im_fixed top = bounds.top + (bounds.bottom-bounds.top-h)/2;
        im_rect divider = {edge,top,edge+IM_ONE,top+h};
        im_fill(s,device_rect(divider,s->scale),(im_radii){0},IM_BRUSH_SplitMenuFlyoutItemButtonDividerBrush);
    }
    uint32_t text = state_color(s,&state,"TextBlock","Foreground",IM_BRUSH_MenuFlyoutItemForeground,now);
    uint32_t hint = state_color(s,&state,"KeyboardAcceleratorTextBlock","Foreground",
        toggle ? IM_BRUSH_ToggleMenuFlyoutItemKeyboardAcceleratorTextForeground :
                 IM_BRUSH_MenuFlyoutItemKeyboardAcceleratorTextForeground,now);
    if (!menu_text(o,s,device_rect(translate(row->label,x,y),s->scale),item->label,false,text) ||
        !menu_text(o,s,device_rect(translate(row->hint,x,y),s->scale),item->hint,true,hint)) return false;
    if (item->icon && !im_icon_draw(s,o->alloc,item->icon,IM_ICON_REGULAR,translate(row->icon,x,y),text,text,o->rtl))
        return false;
    if (toggle && item->checked) {
        uint32_t ink = state_color(s,&state,"CheckGlyph","Foreground",IM_BRUSH_ToggleMenuFlyoutItemCheckGlyphForeground,now);
        im_icon_id mark = item->kind == IM_MENU_TOGGLE ? IM_ICON_CHECKMARK : IM_ICON_CIRCLE_FILL;
        if (!im_icon_draw(s,o->alloc,mark,IM_ICON_REGULAR,translate(row->check,x,y),ink,ink,false)) return false;
    }
    if (split || item->kind == IM_MENU_SUBMENU) {
        uint32_t ink = state_color(s,&state,split ? "FlyoutButtonChevron" : "SubItemChevron","Foreground",
                                   IM_BRUSH_MenuFlyoutSubItemChevron,now);
        if (!im_icon_draw(s,o->alloc,o->rtl ? IM_ICON_CHEVRON_LEFT_SMALL : IM_ICON_CHEVRON_RIGHT_SMALL,
                          IM_ICON_REGULAR,translate(row->chevron,x,y),ink,ink,false)) return false;
    }
    if (m->keyboard && m->focus == i) (void)im_engine_input_draw_button_focus(s,bounds);
    return true;
}

static bool draw_edge(const im_menu *m, im_surface *s, im_rect v, bool down) {
    if (down) v.top = v.bottom-DIP(16);
    else v.bottom = v.top+DIP(16);
    im_fill(s,device_rect(v,s->scale),(im_radii){0},IM_BRUSH_MenuFlyoutPresenterBackground);
    v.left += (v.right-v.left-DIP(12))/2;
    v.right = v.left+DIP(12);
    v.top += DIP(2);
    v.bottom -= DIP(2);
    uint32_t ink = im_brush_over(&s->palette,IM_BRUSH_MenuFlyoutItemForeground,0,IM_ONE,s->scale);
    return im_icon_draw(s,m->options.alloc,down ? IM_ICON_CHEVRON_DOWN_SMALL : IM_ICON_CHEVRON_UP_SMALL,
                        IM_ICON_REGULAR,v,ink,ink,false);
}

bool im_menu_draw(const im_menu *m, im_surface *surface, im_fixed x, im_fixed y, uint32_t now) {
    if (!m || !m->open || !surface || !surface->pixels || surface->scale <= 0 ||
        x > INT32_MAX-m->layout.width || y > INT32_MAX-m->layout.height ||
        y < INT32_MIN+m->offset) return false;
    im_surface s = *surface;
    s.palette = m->options.palette;
    im_layer_ctx local;
    bool own = !s.layers;
    if (own && !im_layer_init(&local,&s,m->options.alloc,16u*1024u*1024u)) return false;
    im_rect frame = {x,y,x+m->layout.width,y+m->layout.height};
    im_rect v = translate(m->layout.viewport,x,y);
    im_rect outer = device_rect(frame,s.scale);
    im_radii radius = corners(&s,true);
    im_fill(&s,outer,radius,IM_BRUSH_MenuFlyoutPresenterBackground);
    im_stroke(&s,outer,radius,s.scale,IM_BRUSH_MenuFlyoutPresenterBorderBrush);
    bool ok = im_layer_push_clip_rect(s.layers,device_rect(v,s.scale));
    if (ok) {
        for (size_t i=0; i<m->count && ok; ++i) {
            im_rect b = m->rows[i].bounds;
            if (b.bottom-m->offset <= m->layout.viewport.top) continue;
            if (b.top-m->offset >= m->layout.viewport.bottom) break;
            if ((int64_t)y-m->offset+b.bottom > INT32_MAX) { ok = false; break; }
            ok = draw_row(m,i,&s,x,y-m->offset,now);
        }
        if (ok && limit(m) && v.bottom-v.top > DIP(32)) {
            if (m->offset > 0) ok = draw_edge(m,&s,v,false);
            if (ok && m->offset < limit(m)) ok = draw_edge(m,&s,v,true);
        }
        im_layer_pop_clip(s.layers);
    }
    if (own) im_layer_destroy(&local);
    return ok;
}
