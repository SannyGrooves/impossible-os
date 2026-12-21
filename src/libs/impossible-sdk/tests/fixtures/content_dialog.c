#include "command.h"
#include "popup.h"
#include "layer.h"
#include "template_data.h"
#include <stdlib.h>
#include "controls/content_dialog.h"
#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

typedef struct events {
    char log[64];
    size_t n;
    im_dialog_response click, closing;
    im_dialog_result answer;
    uint64_t token;
    bool abort_click;
} events;

static im_dialog_response observe(im_content_dialog *d, im_dialog_event event, im_dialog_result result,
                                  uint64_t token, void *ctx) {
    events *e=ctx;
    e->log[e->n++]="OBCA"[event];
    e->token=token;
    if (event==IM_DIALOG_CLICK) {
        if (e->abort_click) im_content_dialog_destroy(d);
        return e->click;
    }
    if (event==IM_DIALOG_CLOSING) return e->closing;
    if (event==IM_DIALOG_CLOSED) e->answer=result;
    return IM_DIALOG_ALLOW;
}

static void execute(im_command *cmd, void *parameter, void *ctx) {
    (void)cmd;
    events *e=ctx;
    e->log[e->n++]=*(char *)parameter;
}

static bool query(const im_command *cmd, void *parameter, void *ctx) {
    (void)cmd;
    (void)parameter;
    im_content_dialog *d=ctx;
    return !im_content_dialog_hide(d);
}

typedef struct replacement {
    im_dialog_window *owner;
    im_dialog_options next;
    unsigned closed;
    im_dialog_status opened;
} replacement;

static im_dialog_response replace_on_close(im_content_dialog *d, im_dialog_event event, im_dialog_result result,
                                           uint64_t token, void *ctx) {
    replacement *r=ctx;
    (void)result;
    (void)token;
    if (event==IM_DIALOG_CLOSING) {
        im_content_dialog_destroy(d);
        return IM_DIALOG_DEFER;
    }
    if (event==IM_DIALOG_CLOSED) {
        ++r->closed;
        r->opened=im_content_dialog_show(d,r->owner,&r->next);
    }
    return IM_DIALOG_ALLOW;
}

static int reopen(void) {
    im_dialog_window owner={0};
    im_content_dialog d={0};
    replacement r={.owner=&owner,.next={.title="Replacement",.buttons={{.label="Keep"}}}};
    im_dialog_options o={.notify=replace_on_close,.ctx=&r,.buttons={{.label="Open"}}};
    CHECK(im_content_dialog_show(&d,&owner,&o)==IM_DIALOG_OK);
    uint64_t generation=d.generation;
    CHECK(im_content_dialog_activate(&d,IM_DIALOG_PRIMARY));
    CHECK(owner.current==&d && d.generation!=generation && r.closed==1 && r.opened==IM_DIALOG_OK);
    CHECK(!d.deferred && !d.busy && !strcmp(d.options.title,"Replacement"));
    CHECK(im_content_dialog_hide(&d) && !owner.current && r.closed==1);
    return 0;
}

static int access_keys(void) {
    im_dialog_window owner={0};
    im_content_dialog d={0};
    events e={0};
    im_dialog_options options={.notify=observe,.ctx=&e,
        .buttons={{.label="First",.access_key='F',.disabled=true},{.label="Next",.access_key='n'}}};
    im_input_event key={.kind=IM_INPUT_KEY_DOWN,.key='N',.mods=IM_INPUT_MOD_ALT};
    CHECK(im_content_dialog_show(&d,&owner,&options)==IM_DIALOG_OK);
    CHECK(im_content_dialog_input(&d,&key,true) && d.owner);
    key.key_repeat=true;
    CHECK(im_content_dialog_input(&d,&key,false) && d.owner);
    key.key_repeat=false;
    key.key='F';
    CHECK(im_content_dialog_input(&d,&key,false) && d.owner);
    key.key='N';
    CHECK(im_content_dialog_input(&d,&key,false) && !d.owner && e.answer==IM_DIALOG_RESULT_SECONDARY);
    options.buttons[1].access_key=0x110000;
    CHECK(im_content_dialog_show(&d,&owner,&options)==IM_DIALOG_INVALID);
    options.buttons[1].access_key=0x03a3;
    options.content="\xc0\x80";
    CHECK(im_content_dialog_show(&d,&owner,&options)==IM_DIALOG_INVALID && !owner.current);
    options.content="Details";
    CHECK(im_content_dialog_show(&d,&owner,&options)==IM_DIALOG_OK);
    key.kind=IM_INPUT_TEXT;
    key.codepoint=0x03c3;
    CHECK(im_content_dialog_input(&d,&key,false) && !d.owner && e.answer==IM_DIALOG_RESULT_SECONDARY);
    return 0;
}

static int keys(void) {
    im_dialog_window owner={0};
    im_content_dialog dialog={0};
    events e={0};
    im_dialog_options options={.notify=observe,.ctx=&e,.default_button=IM_DIALOG_DEFAULT_SECONDARY,
        .buttons={{.label="First"},{.label="Next"},{.label="Cancel",.disabled=true}}};
    im_input_event key={.kind=IM_INPUT_KEY_DOWN,.key=9};
    CHECK(im_content_dialog_show(&dialog,&owner,&options)==IM_DIALOG_OK && dialog.focus==IM_DIALOG_SECONDARY);
    CHECK(im_content_dialog_input(&dialog,&key,false) && dialog.focus==IM_DIALOG_PRIMARY);
    key.mods=IM_INPUT_MOD_SHIFT;
    CHECK(im_content_dialog_input(&dialog,&key,false) && dialog.focus==IM_DIALOG_SECONDARY);
    key.mods=0;
    key.key=0x25;
    CHECK(im_content_dialog_input(&dialog,&key,false) && dialog.focus==IM_DIALOG_PRIMARY);
    key.key=13;
    CHECK(im_content_dialog_input(&dialog,&key,true) && owner.current);
    CHECK(im_content_dialog_input(&dialog,&key,false) && !owner.current && e.answer==IM_DIALOG_RESULT_PRIMARY);
    options.content_focusable=true;
    options.buttons[1].disabled=true;
    CHECK(im_content_dialog_show(&dialog,&owner,&options)==IM_DIALOG_OK && dialog.focus==IM_DIALOG_CONTENT);
    CHECK(im_content_dialog_input(&dialog,&key,false) && owner.current);
    key.key=27;
    CHECK(im_content_dialog_input(&dialog,&key,true) && owner.current);
    CHECK(im_content_dialog_input(&dialog,&key,false) && !owner.current && !strcmp(e.log,"OBCAOCA"));
    options.buttons[2].disabled=false;
    options.default_button=IM_DIALOG_DEFAULT_NONE;
    CHECK(im_content_dialog_show(&dialog,&owner,&options)==IM_DIALOG_OK);
    CHECK(im_content_dialog_input(&dialog,&key,false) && !owner.current && !strcmp(e.log,"OBCAOCAOBCA"));
    options.buttons[2].label=NULL;
    CHECK(im_content_dialog_show(&dialog,&owner,&options)==IM_DIALOG_OK);
    CHECK(im_content_dialog_input(&dialog,&key,false) && !owner.current && !strcmp(e.log,"OBCAOCAOBCAOCA"));
    im_command command;
    im_command_init(&command,(im_allocator){0});
    im_command_set_handlers(&command,execute,&e,query,&dialog);
    options.content_focusable=false;
    options.buttons[0].command=&command;
    CHECK(im_content_dialog_show(&dialog,&owner,&options)==IM_DIALOG_OK);
    CHECK(owner.current==&dialog && dialog.focus==IM_DIALOG_PRIMARY);
    CHECK(im_content_dialog_enabled(&dialog,IM_DIALOG_PRIMARY));
    im_content_dialog_destroy(&dialog);
    im_command_destroy(&command);
    options.buttons[0].command=NULL;
    CHECK(im_content_dialog_show(&dialog,&owner,&options)==IM_DIALOG_OK);
    key.key=32;
    CHECK(im_content_dialog_input(&dialog,&key,false) && owner.current);
    key.key=27;
    CHECK(im_content_dialog_input(&dialog,&key,false) && owner.current);
    key.key=32;
    key.kind=IM_INPUT_KEY_UP;
    CHECK(im_content_dialog_input(&dialog,&key,false) && owner.current);
    key.kind=IM_INPUT_KEY_DOWN;
    CHECK(im_content_dialog_input(&dialog,&key,false) && owner.current);
    key.kind=IM_INPUT_KEY_UP;
    CHECK(im_content_dialog_input(&dialog,&key,false) && !owner.current && e.answer==IM_DIALOG_RESULT_PRIMARY);
    return 0;
}

#define D(x) ((x)*IM_ONE)

static int geometry(void) {
    im_dialog_window owner={0};
    im_content_dialog d={0};
    im_dialog_options options={.title="Title",.content="Details",
        .buttons={{.label="First"},{.label="Second"},{.label="Close"}}};
    im_dialog_measure m={.width=D(320),.height=D(300),.desired_width=D(800),
        .title_width=D(92),.title_height=D(28),.content_height=D(720),.button_height=D(32)};
    CHECK(im_content_dialog_show(&d,&owner,&options)==IM_DIALOG_OK);
    CHECK(im_content_dialog_arrange(&d,&m));
    CHECK(d.layout.bounds.left==0 && d.layout.bounds.bottom==D(300));
    CHECK(d.layout.title.left==D(25) && d.layout.content.top==D(65));
    CHECK(d.layout.title.right==D(117));
    m.title_width=-1;
    CHECK(!im_content_dialog_arrange(&d,&m) && d.layout.title.right==D(117));
    m.title_width=D(92);
    CHECK(d.layout.buttons[0].left==D(25) && d.layout.buttons[2].right==D(295));
    CHECK(d.layout.buttons[1].left-d.layout.buttons[0].right==D(8));
    CHECK(d.layout.buttons[0].bottom==D(275) && d.layout.content.bottom==D(194));
    m.button_height=D(30);
    CHECK(im_content_dialog_arrange(&d,&m) && d.layout.buttons[0].top==D(245));
    m.button_height=D(32);
    CHECK(im_content_dialog_arrange(&d,&m));
    im_input_event wheel={.kind=IM_INPUT_POINTER_WHEEL,.wheel_dy=INT32_MIN,.dev_x=D(70),.dev_y=D(100)};
    CHECK(im_content_dialog_input(&d,&wheel,false));
    CHECK(d.offset==D(720-129) && d.layout.buttons[0].bottom==D(275));
    im_input_event page={.kind=IM_INPUT_KEY_DOWN,.key=0x21};
    CHECK(im_content_dialog_input(&d,&page,false) && d.offset==D(462));
    page.key=0x22;
    CHECK(im_content_dialog_input(&d,&page,false) && d.offset==D(591));
    m.width=D(600);
    m.height=D(850);
    CHECK(im_content_dialog_arrange(&d,&m));
    CHECK(d.layout.bounds.left==D(26) && d.layout.bounds.top==D(47) && d.offset==D(135));
    m.width=D(320);
    m.height=D(300);
    CHECK(im_content_dialog_arrange(&d,&m) && d.offset==D(135));
    im_input_event drag={.kind=IM_INPUT_POINTER_DOWN,.device=IM_DEVICE_TOUCH,
        .pointer_id=8,.dev_x=D(90),.dev_y=D(185)};
    CHECK(im_content_dialog_input(&d,&drag,false) && d.captured);
    drag.kind=IM_INPUT_POINTER_MOVE;
    drag.dev_y=-D(300);
    CHECK(im_content_dialog_input(&d,&drag,false) && d.offset==D(591));
    drag.kind=IM_INPUT_POINTER_UP;
    CHECK(im_content_dialog_input(&d,&drag,false) && !d.captured);
    CHECK(d.layout.buttons[0].bottom==D(275));
    m.width=D(600);
    m.height=D(850);
    CHECK(im_content_dialog_arrange(&d,&m) && d.offset==D(135));
    m.scale=D(9);
    CHECK(!im_content_dialog_arrange(&d,&m) && d.layout.scale==IM_ONE);
    m.scale=IM_ONE;
    m.button_height=INT32_MAX;
    CHECK(!im_content_dialog_arrange(&d,&m) && d.layout.bounds.left==D(26));
    m.button_height=D(32);
    m.height=D(30);
    CHECK(!im_content_dialog_arrange(&d,&m) && d.layout.bounds.top==D(47));
    im_content_dialog_destroy(&d);
    options.buttons[1].label=NULL;
    options.buttons[2].label=NULL;
    options.rtl=true;
    m.height=D(300);
    CHECK(im_content_dialog_show(&d,&owner,&options)==IM_DIALOG_OK);
    CHECK(im_content_dialog_arrange(&d,&m));
    CHECK(d.layout.buttons[0].left==D(51) && d.layout.buttons[0].right==D(296));
    CHECK(d.layout.title.left==D(457) && d.layout.title.right==D(549));
    im_input_event pointer={.kind=IM_INPUT_POINTER_MOVE,.device=IM_DEVICE_PEN,.pointer_id=4,
        .dev_x=D(120),.dev_y=D(500)};
    m.scale=D(2);
    CHECK(im_content_dialog_arrange(&d,&m));
    CHECK(im_content_dialog_input(&d,&pointer,false) && d.hover==IM_DIALOG_PRIMARY);
    pointer.kind=IM_INPUT_POINTER_LEAVE;
    CHECK(im_content_dialog_input(&d,&pointer,false) && d.hover==IM_DIALOG_ROOT);
    pointer.device=IM_DEVICE_TOUCH;
    pointer.kind=IM_INPUT_POINTER_DOWN;
    pointer.dev_y=D(478);
    CHECK(im_content_dialog_input(&d,&pointer,false) && d.captured);
    im_input_event lost={.kind=IM_INPUT_FOCUS_LOST};
    CHECK(im_content_dialog_input(&d,&lost,true) && !d.captured);
    CHECK(im_content_dialog_input(&d,&pointer,false) && d.captured);
    pointer.kind=IM_INPUT_POINTER_CANCEL;
    CHECK(im_content_dialog_input(&d,&pointer,true) && !d.captured);
    pointer.kind=IM_INPUT_POINTER_DOWN;
    CHECK(im_content_dialog_input(&d,&pointer,false) && d.captured);
    pointer.kind=IM_INPUT_POINTER_CANCEL;
    CHECK(im_content_dialog_input(&d,&pointer,false) && !d.captured);
    pointer.kind=IM_INPUT_POINTER_UP;
    CHECK(im_content_dialog_input(&d,&pointer,false) && owner.current);
    pointer.kind=IM_INPUT_POINTER_DOWN;
    CHECK(im_content_dialog_input(&d,&pointer,false) && d.captured);
    pointer.kind=IM_INPUT_POINTER_UP;
    pointer.pointer_id=5;
    CHECK(im_content_dialog_input(&d,&pointer,false) && d.captured);
    pointer.pointer_id=4;
    CHECK(im_content_dialog_input(&d,&pointer,false) && !owner.current && d.result==IM_DIALOG_RESULT_PRIMARY);
    im_content_dialog_destroy(&d);
    return 0;
}

typedef struct failures {
    size_t call, fail_at, live;
} failures;

static void *fault_alloc(void *ctx, size_t size) {
    failures *f=ctx;
    if (++f->call==f->fail_at) return NULL;
    void *p=malloc(size);
    if (p) ++f->live;
    return p;
}

static void *fault_resize(void *ctx, void *p, size_t old, size_t size) {
    failures *f=ctx;
    (void)old;
    if (!p) return fault_alloc(ctx,size);
    return ++f->call==f->fail_at ? NULL : realloc(p,size);
}

static void fault_release(void *ctx, void *p, size_t size) {
    failures *f=ctx;
    (void)size;
    if (p) --f->live;
    free(p);
}

typedef struct dialog_listener {
    im_content_dialog *dialog;
    im_peer_id opener, remove;
    bool restored, completed;
} dialog_listener;

static void reenter(im_peer_tree *tree, const im_peer_event *ev, void *ctx) {
    dialog_listener *probe=ctx;
    if (ev->kind==IM_PEER_EVENT_FOCUS_CHANGED && tree->focused_peer==probe->opener) {
        probe->restored=true;
        probe->completed=im_content_dialog_complete(probe->dialog,probe->dialog->token,true);
    }
    if (ev->property==IM_PEER_PROP_BOUNDING_RECT && probe->remove) {
        im_peer_id child=probe->remove;
        probe->remove=0;
        (void)im_peer_remove(tree,child);
    }
}

static int automation(size_t fault, size_t *calls) {
    failures fail={0};
    im_allocator alloc={fault_alloc,fault_resize,fault_release,&fail};
    im_peer_tree tree;
    CHECK(im_peer_tree_init(&tree,alloc)==IM_PEER_OK);
    im_peer_desc anchor={.role=IM_ROLE_BUTTON,.state_flags=IM_PEER_STATE_ENABLED|IM_PEER_STATE_KEYBOARD_FOCUSABLE};
    im_peer_id root, opener;
    CHECK(im_peer_create(&tree,IM_PEER_NONE,&anchor,&root)==IM_PEER_OK);
    CHECK(im_peer_create(&tree,root,&anchor,&opener)==IM_PEER_OK);
    CHECK(im_peer_set_focus(&tree,opener)==IM_PEER_OK);
    im_popup_manager manager;
    im_popup_manager_init(&manager,alloc,1024*1024,&tree,root);
    im_dialog_window owner={.manager=&manager};
    im_dialog_measure measure={.width=D(450),.height=D(400),.content_height=D(40)};
    events e={0};
    im_dialog_options spec={.measure=&measure,.content="First line\nSecond line",.notify=observe,.ctx=&e,
        .buttons={{.label="First",.access_key='F'},{.label="Second",.disabled=true}}};
    im_content_dialog d={0};
    size_t start=fail.call;
    if (fault) fail.fail_at=start+fault;
    im_dialog_status status=im_content_dialog_show(&d,&owner,&spec);
    if (!fault) *calls=fail.call-start;
    else {
        CHECK(status==IM_DIALOG_FAILED);
        CHECK(!owner.current && !manager.count && !e.n && tree.live_count==2);
        CHECK(tree.focused_peer==opener && !d.owner && !d.tree && !d.popup);
        status=im_content_dialog_show(&d,&owner,&spec);
    }
    CHECK(status==IM_DIALOG_OK);
    im_peer_window_info window;
    im_peer_info info;
    CHECK(im_peer_get_info(&tree,d.peer,&info)==IM_PEER_OK && info.role==IM_ROLE_WINDOW);
    CHECK(!strcmp(info.inventory_id,IM_CONTENT_DIALOG_INVENTORY_ID));
    CHECK(im_peer_window_get(&tree,d.peer,&window)==IM_PEER_OK && window.is_modal);
    char text[128];
    size_t size;
    CHECK(im_peer_compute_name(&tree,d.peer,text,sizeof(text),&size)==IM_PEER_OK && !strcmp(text,"First line..."));
    CHECK(tree.focused_peer==d.actions[0] && im_peer_invoke(&tree,d.actions[1])==IM_PEER_ERR_DISABLED);
    CHECK(im_peer_get_info(&tree,d.actions[0],&info)==IM_PEER_OK && info.access_key && !strcmp(info.access_key,"F"));
    e.closing=IM_DIALOG_CANCEL;
    CHECK(im_peer_window_close(&tree,d.peer)!=IM_PEER_OK && manager.count==1 && owner.current==&d);
    e.closing=IM_DIALOG_ALLOW;
    /* The Invoke implementation returns REMOVED when the action destroys its own provider. */
    CHECK(im_peer_invoke(&tree,d.actions[0])==IM_PEER_ERR_REMOVED && !owner.current && !manager.count);
    CHECK(e.answer==IM_DIALOG_RESULT_PRIMARY && !strcmp(e.log,"OCBCA"));
    CHECK(tree.focused_peer==opener && tree.live_count==2);
    if (!fault) {
        im_command command;
        im_command_init(&command,alloc);
        char marker='X';
        events sequence={.click=IM_DIALOG_DEFER};
        im_command_set_handlers(&command,execute,&sequence,NULL,NULL);
        im_dialog_options bound=spec;
        bound.ctx=&sequence;
        bound.buttons[0].command=&command;
        bound.buttons[0].parameter=&marker;
        dialog_listener probe={.dialog=&d,.opener=opener};
        uint64_t subscription;
        CHECK(im_peer_add_listener(&tree,reenter,&probe,&subscription)==IM_PEER_OK);
        CHECK(im_content_dialog_show(&d,&owner,&bound)==IM_DIALOG_OK);
        CHECK(im_content_dialog_activate(&d,IM_DIALOG_PRIMARY) && d.deferred);
        im_content_dialog_destroy(&d);
        CHECK(probe.restored && !probe.completed && !strcmp(sequence.log,"OBA"));
        CHECK(!command.observer_count && !owner.current);
        im_command_set_enabled(&command,false);
        CHECK(im_content_dialog_show(&d,&owner,&bound)==IM_DIALOG_OK);
        CHECK(im_peer_invoke(&tree,d.actions[0])==IM_PEER_ERR_DISABLED);
        im_command_set_enabled(&command,true);
        CHECK(im_peer_get_info(&tree,d.actions[0],&info)==IM_PEER_OK);
        CHECK(info.effective_state_flags & IM_PEER_STATE_ENABLED);
        CHECK(im_peer_invoke(&tree,d.actions[0])==IM_PEER_OK && d.deferred);
        CHECK(im_content_dialog_complete(&d,d.token,false));
        im_command_set_enabled(&command,false);
        CHECK(im_peer_invoke(&tree,d.actions[0])==IM_PEER_ERR_DISABLED);
        im_command_destroy(&command);
        CHECK(!im_content_dialog_enabled(&d,IM_DIALOG_PRIMARY));
        im_dialog_layout previous=d.layout;
        im_dialog_measure resized=measure;
        resized.width=D(600);
        probe.remove=d.actions[1];
        d.captured=true;
        CHECK(!im_content_dialog_arrange(&d,&resized) && !probe.remove);
        CHECK(d.captured && d.layout.bounds.left==previous.bounds.left);
        CHECK(im_peer_get_info(&tree,d.peer,&info)==IM_PEER_OK && info.bounds.left==previous.bounds.left);
        CHECK(im_peer_get_info(&tree,d.actions[0],&info)==IM_PEER_OK && info.bounds.left==previous.buttons[0].left);
        CHECK(im_peer_remove_listener(&tree,subscription)==IM_PEER_OK);
        im_content_dialog_destroy(&d);
    }
    spec.content="1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20   last";
    CHECK(im_content_dialog_show(&d,&owner,&spec)==IM_DIALOG_OK);
    CHECK(im_peer_compute_name(&tree,d.peer,text,sizeof(text),&size)==IM_PEER_OK);
    CHECK(!strcmp(text,"1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20..."));
    CHECK(im_content_dialog_hide(&d));
    spec.title="Confirm";
    spec.buttons[1].disabled=false;
    spec.accessible_name="Explicit";
    CHECK(im_content_dialog_show(&d,&owner,&spec)==IM_DIALOG_OK);
    CHECK(im_peer_compute_name(&tree,d.peer,text,sizeof(text),&size)==IM_PEER_OK && !strcmp(text,"Explicit"));
    im_input_event tab={.kind=IM_INPUT_KEY_DOWN,.key=9};
    CHECK(im_content_dialog_input(&d,&tab,false) && tree.focused_peer==d.actions[1]);
    measure.width=D(320);
    CHECK(im_content_dialog_arrange(&d,&measure));
    CHECK(im_peer_get_info(&tree,d.actions[1],&info)==IM_PEER_OK && info.bounds.right==D(295));
    CHECK(im_peer_remove(&tree,opener)==IM_PEER_OK);
    CHECK(im_content_dialog_hide(&d) && tree.focused_peer==root);
    im_popup_manager_destroy(&manager);
    im_peer_tree_destroy(&tree);
    CHECK(!fail.live);
    return 0;
}

bool gallery_page_content_dialog(im_surface *, const im_dialog_options *, const im_dialog_paint *,
                                 const im_input_event *, size_t, uint32_t, im_dialog_window *, bool (*)(im_content_dialog *));

static int render(char **paths) {
    static unsigned char data[2][1024*1024];
    im_font fonts[2];
    for (unsigned i=0;i<2;++i) {
        FILE *file=fopen(paths[i],"rb");
        CHECK(file);
        size_t n=fread(data[i],1,sizeof(data[i]),file);
        CHECK(!fclose(file) && im_font_init(&fonts[i],data[i],n));
    }
    static uint32_t pixels[420*360];
    failures fail={0};
    im_allocator alloc={fault_alloc,fault_resize,fault_release,&fail};
    im_surface surface={.width=420,.height=360,.stride=420,.scale=IM_ONE,.pixels=pixels};
    im_layer_ctx layers;
    CHECK(im_layer_init(&layers,&surface,alloc,4*1024*1024));
    im_dialog_measure m={.width=D(420),.height=D(360),.content_height=D(40),.title_height=D(28)};
    im_dialog_options options={.measure=&m,.title="Title",.content="Body",.reduced_motion=true};
    im_dialog_paint paint={.alloc=alloc,.body=&fonts[0],.semibold=&fonts[1],.keyboard_focus=true,.text_scale=100};
    for (unsigned mask=0;mask<8;++mask) {
        for (unsigned i=0;i<3;++i) options.buttons[i].label=mask&(1u<<i) ? "Action" : NULL;
        options.default_button=(im_dialog_default)(mask%4);
        options.rtl=mask%2;
        options.in_place=mask==2;
        options.accent_border=mask==3;
        m.full=mask==4;
        m.density_compact=mask==5;
        paint.text_scale=mask==6 ? 200 : 100;
        for (size_t i=0;i<sizeof(pixels)/sizeof(*pixels);++i) pixels[i]=0xabcdef;
        CHECK(gallery_page_content_dialog(&surface,&options,&paint,NULL,0,1000,NULL,NULL));
        CHECK((pixels[0]==0xabcdef)==options.in_place);
        CHECK(pixels[180*420+210]!=0xabcdef);
        CHECK(!layers.frame_count);
    }
    /* A right-aligned English sentence still reads left to right. Compare the
       ink in the first and last quarters of a wide word followed by a question mark. */
    surface.palette.theme=m.palette.theme=IM_LIGHT;
    options.content="MMMMMMMM          ?";
    options.rtl=true;
    CHECK(gallery_page_content_dialog(&surface,&options,&paint,NULL,0,1000,NULL,NULL));
    int left=345,right=75;
    for (int y=150;y<170;++y) for (int x=75;x<345;++x) {
        if ((pixels[y*420+x]&255)>128) continue;
        if (left>x) left=x;
        if (right<x) right=x;
    }
    CHECK(right-left>80 && right>330);
    int lead=0,trail=0;
    for (int y=150;y<170;++y) for (int x=0;x<(right-left)/4;++x) {
        if ((pixels[y*420+left+x]&255)<=128) ++lead;
        if ((pixels[y*420+right-x]&255)<=128) ++trail;
    }
    CHECK(lead>trail);
    /* ContentDialog_Partial.cpp only accents the default while the
       command area has no focus or the default itself has focus. */
    options.default_button=IM_DIALOG_DEFAULT_PRIMARY;
    im_dialog_window owner={0};
    im_content_dialog dialog={0};
    CHECK(im_content_dialog_show(&dialog,&owner,&options)==IM_DIALOG_OK);
    CHECK(im_content_dialog_arrange(&dialog,&m));
    im_rect first=dialog.layout.buttons[0];
    size_t sample=(size_t)(first.top/IM_ONE+8)*420+first.left/IM_ONE+8;
    paint.keyboard_focus=false;
    im_input_event tab={.kind=IM_INPUT_KEY_DOWN,.key=9};
    memset(pixels,0,sizeof(pixels));
    CHECK(im_content_dialog_draw(&dialog,&surface,&paint,1000));
    uint32_t accent=pixels[sample];
    CHECK(im_content_dialog_input(&dialog,&tab,false) && dialog.focus==IM_DIALOG_SECONDARY);
    memset(pixels,0,sizeof(pixels));
    CHECK(im_content_dialog_draw(&dialog,&surface,&paint,1000));
    CHECK(pixels[sample]!=accent);
    /* Only the focused button gains an outline when keyboard visuals turn on. */
    static uint32_t resting[420*360];
    memcpy(resting,pixels,sizeof(pixels));
    paint.keyboard_focus=true;
    memset(pixels,0,sizeof(pixels));
    CHECK(im_content_dialog_draw(&dialog,&surface,&paint,1000));
    im_rect focused=dialog.layout.buttons[IM_DIALOG_SECONDARY];
    unsigned changes=0,edges=0;
    for (int y=0;y<360;++y) for (int x=0;x<420;++x) {
        if (pixels[y*420+x]==resting[y*420+x]) continue;
        CHECK(D(x+5)>=focused.left && D(x-5)<=focused.right);
        CHECK(D(y+5)>=focused.top && D(y-5)<=focused.bottom);
        CHECK(D(x)<focused.left+D(4) || D(x)>=focused.right-D(4) ||
              D(y)<focused.top+D(4) || D(y)>=focused.bottom-D(4));
        if (D(x)<focused.left) edges|=1;
        if (D(x)>=focused.right) edges|=2;
        if (D(y)<focused.top) edges|=4;
        if (D(y)>=focused.bottom) edges|=8;
        ++changes;
    }
    CHECK(changes>100 && edges==15);
    paint.keyboard_focus=false;
    tab.mods=IM_INPUT_MOD_SHIFT;
    CHECK(im_content_dialog_input(&dialog,&tab,false) && dialog.focus==IM_DIALOG_PRIMARY);
    memset(pixels,0,sizeof(pixels));
    CHECK(im_content_dialog_draw(&dialog,&surface,&paint,1000) && pixels[sample]==accent);
    paint.text_scale=200;
    CHECK(im_content_dialog_draw(&dialog,&surface,&paint,1000));
    first=dialog.layout.buttons[0];
    CHECK(first.bottom-first.top>=D(40));
    paint.text_scale=100;
    CHECK(im_content_dialog_draw(&dialog,&surface,&paint,1000));
    CHECK(dialog.layout.buttons[0].bottom-dialog.layout.buttons[0].top==D(32));
    im_content_dialog_destroy(&dialog);
    im_input_event key={.kind=IM_INPUT_KEY_DOWN,.key=27};
    pixels[0]=0xabcdef;
    options.reduced_motion=false;
    options.in_place=true;
    for (size_t i=0;i<420*360;++i) pixels[i]=0xabcdef;
    CHECK(gallery_page_content_dialog(&surface,&options,&paint,NULL,0,0,NULL,NULL));
    CHECK(pixels[0]==0xabcdef && pixels[180*420+210]==0xabcdef);
    CHECK(gallery_page_content_dialog(&surface,&options,&paint,NULL,0,1000,NULL,NULL));
    CHECK(pixels[0]==0xabcdef && pixels[180*420+210]!=0xabcdef);
    options.in_place=false;
    CHECK(gallery_page_content_dialog(&surface,&options,&paint,NULL,0,0,NULL,NULL));
    CHECK(pixels[0]==0xabcdef);
    CHECK(gallery_page_content_dialog(&surface,&options,&paint,NULL,0,40,NULL,NULL));
    uint32_t intermediate=pixels[0];
    CHECK(intermediate!=0xabcdef && !layers.frame_count && !surface.transform);
    pixels[0]=0xabcdef;
    CHECK(im_content_dialog_show(&dialog,&owner,&options)==IM_DIALOG_OK);
    CHECK(im_content_dialog_arrange(&dialog,&m));
    CHECK(im_content_dialog_draw(&dialog,&surface,&paint,1000));
    CHECK(im_content_dialog_hide(&dialog) && owner.current);
    CHECK(!im_content_dialog_activate(&dialog,IM_DIALOG_PRIMARY));
    memset(pixels,0,sizeof(pixels));
    CHECK(im_content_dialog_draw(&dialog,&surface,&paint,1040));
    CHECK(owner.current && pixels[180*420+210]!=0 && pixels[180*420+210]!=0xffffff);
    memset(pixels,0,sizeof(pixels));
    CHECK(im_content_dialog_draw(&dialog,&surface,&paint,1600));
    CHECK(!owner.current && pixels[180*420+210]==0);
    pixels[0]=0xabcdef;
    options.reduced_motion=true;
    CHECK(gallery_page_content_dialog(&surface,&options,&paint,NULL,0,0,NULL,NULL));
    CHECK(pixels[0]!=0xabcdef && pixels[0]!=intermediate);
    for (size_t i=0;i<420*360;++i) pixels[i]=0xabcdef;
    CHECK(gallery_page_content_dialog(&surface,&options,&paint,&key,1,1000,NULL,NULL));
    for (size_t i=0;i<420*360;++i) CHECK(pixels[i]==0xabcdef);
    im_layer_destroy(&layers);
    CHECK(!fail.live);
    return 0;
}

extern bool dialog_cpp_consumer(void);

int main(int argc, char **argv) {
    CHECK(dialog_cpp_consumer());
    CHECK(argc==3 && !render(argv+1));
    CHECK(!strcmp(im_template_content_dialog(),IM_CONTENT_DIALOG_TEMPLATE_KEY));
    CHECK(!strcmp(im_template_content_dialog(),im_templates[IM_TEMPLATE_CONTENT_DIALOG].key));
    size_t calls=0;
    CHECK(!automation(0,&calls));
    for (size_t i=1;i<=calls;++i) CHECK(!automation(i,&calls));
    CHECK(!geometry());
    CHECK(!keys());
    CHECK(!access_keys());
    CHECK(!reopen());
    im_dialog_window owner={0}, other={0};
    events e={0}, second={0};
    im_content_dialog a,b;
    im_content_dialog_init(&a);
    im_content_dialog_init(&b);
    im_command cmd;
    char marker='X';
    im_command_init(&cmd,(im_allocator){0});
    im_command_set_handlers(&cmd,execute,&e,NULL,NULL);
    im_dialog_options spec={.title="Confirm",.content="Delete this item?",.notify=observe,.ctx=&e,
        .buttons={{.label="Delete",.command=&cmd,.parameter=&marker},{.label="Keep"},{.label="Cancel"}}};
    CHECK(im_content_dialog_show(&a,&owner,&spec)==IM_DIALOG_OK);
    spec.ctx=&second;
    CHECK(im_content_dialog_show(&b,&owner,&spec)==IM_DIALOG_ALREADY_OPEN);
    CHECK(owner.current==&a && !second.n);
    CHECK(im_content_dialog_show(&b,&other,&spec)==IM_DIALOG_OK);
    CHECK(im_content_dialog_activate(&b,IM_DIALOG_SECONDARY));
    CHECK(!other.current && owner.current==&a && second.answer==IM_DIALOG_RESULT_SECONDARY);
    CHECK(strcmp(second.log,"OBCA")==0);
    e.click=IM_DIALOG_DEFER;
    CHECK(im_content_dialog_activate(&a,IM_DIALOG_PRIMARY));
    CHECK(!im_content_dialog_activate(&a,IM_DIALOG_PRIMARY) && !im_content_dialog_hide(&a));
    uint64_t click=e.token;
    CHECK(im_content_dialog_complete(&a,click,false));
    CHECK(!im_content_dialog_complete(&a,click,true) && !strcmp(e.log,"OB"));
    CHECK(im_content_dialog_activate(&a,IM_DIALOG_PRIMARY));
    e.closing=IM_DIALOG_DEFER;
    CHECK(im_content_dialog_complete(&a,e.token,true));
    CHECK(!strcmp(e.log,"OBBXC") && owner.current==&a);
    uint64_t closing=e.token;
    CHECK(im_content_dialog_complete(&a,closing,false));
    CHECK(im_content_dialog_activate(&a,IM_DIALOG_PRIMARY));
    CHECK(im_content_dialog_complete(&a,e.token,true));
    CHECK(!im_content_dialog_complete(&a,closing,true));
    CHECK(im_content_dialog_complete(&a,e.token,true));
    CHECK(!owner.current && e.answer==IM_DIALOG_RESULT_PRIMARY && !strcmp(e.log,"OBBXCBXCA"));
    spec.ctx=&e;
    e.closing=IM_DIALOG_ALLOW;
    CHECK(im_content_dialog_show(&a,&owner,&spec)==IM_DIALOG_OK);
    CHECK(!im_content_dialog_complete(&a,closing,true));
    CHECK(im_content_dialog_hide(&a) && e.answer==IM_DIALOG_RESULT_NONE);
    CHECK(im_content_dialog_show(&a,&owner,&spec)==IM_DIALOG_OK);
    e.abort_click=true;
    CHECK(im_content_dialog_activate(&a,IM_DIALOG_PRIMARY));
    CHECK(!owner.current && e.answer==IM_DIALOG_RESULT_NONE);
    CHECK(!im_content_dialog_complete(&a,e.token,true));
    im_command_destroy(&cmd);
    return 0;
}
