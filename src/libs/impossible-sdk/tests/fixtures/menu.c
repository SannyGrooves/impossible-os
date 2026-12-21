#include "menu_flyout.h"
#include "material.h"
#include "template_data.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define D(n) ((n)*IM_ONE)
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"check %d: %s\n",__LINE__,#x); return 1; } } while (0)
static void *allocate(void *ctx, size_t size) { (void)ctx; return malloc(size); }
static void *resize(void *ctx, void *p, size_t old, size_t size) { (void)ctx; (void)old; return realloc(p,size); }
static void release(void *ctx, void *p, size_t size) { (void)ctx; (void)size; free(p); }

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

static size_t invoked, expanded;
static bool handle(im_menu *menu, im_menu_action action, size_t index, void *ctx) {
    (void)ctx;
    if (action == IM_MENU_EXPAND) expanded = index+1;
    if (action == IM_MENU_EXECUTE) invoked = index+1;
    if (action == IM_MENU_DISMISS) im_menu_close(menu);
    return true;
}

static void close_parent(im_peer_tree *tree, const im_peer_event *ev, void *ctx) {
    im_menu_flyout *f=ctx;
    if (ev->kind==IM_PEER_EVENT_FOCUS_CHANGED && f->depth==2 && f->levels[0]->rows &&
        tree->focused_peer==f->levels[0]->rows[0].peer) im_menu_flyout_close(f);
}

static void changed_property(im_peer_tree *tree, const im_peer_event *ev, void *ctx) {
    (void)tree;
    if (ev->kind==IM_PEER_EVENT_PROPERTY_CHANGED) ++*(unsigned *)ctx;
}

static bool disable_earlier(const im_command *command, void *param, void *ctx) {
    (void)command;
    (void)param;
    im_command_set_enabled(ctx,false);
    return true;
}

static bool permitted(const im_command *command, void *param, void *ctx) {
    (void)command;
    return param!=NULL && *(bool *)ctx;
}

typedef struct request_log {
    unsigned count;
    im_rect anchors[4];
    im_menu_trigger origins[4];
} request_log;

static bool requested(im_menu_trigger origin, im_rect anchor, void *ctx) {
    request_log *log=ctx;
    unsigned i=log->count++;
    if (i>=4) return true;
    log->anchors[i]=anchor;
    log->origins[i]=origin;
    return false;
}

static int runs;
static void reopen(im_command *cmd, void *parameter, void *ctx) {
    (void)cmd;
    (void)parameter;
    im_menu_flyout *f=ctx;
    im_rect anchor=f->levels[0]->bounds;
    im_menu_flyout_close(f);
    if (im_menu_flyout_open(f,anchor,250)) ++runs;
}

static void reopen_and_destroy(im_command *cmd, void *parameter, void *ctx) {
    reopen(cmd,parameter,ctx);
    im_command_destroy(cmd);
}

static bool replace_on_query(const im_command *cmd, void *parameter, void *ctx) {
    (void)cmd;
    (void)parameter;
    im_menu_flyout *f=ctx;
    if (f->depth==1) {
        im_rect anchor=f->levels[0]->bounds;
        im_menu_flyout_close(f);
        return im_menu_flyout_open(f,anchor,2700);
    }
    return true;
}

static void execute(im_command *cmd, void *parameter, void *ctx) {
    if (parameter==ctx && cmd->enabled) ++runs;
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    CHECK(!strcmp(im_template_menu(),IM_MENU_TEMPLATE_KEY));
    CHECK(!strcmp(im_template_menu(),im_templates[IM_TEMPLATE_MENU_PRESENTER].key));
    FILE *file = fopen(argv[1],"rb");
    CHECK(file && !fseek(file,0,SEEK_END));
    long bytes = ftell(file);
    CHECK(bytes > 0 && !fseek(file,0,SEEK_SET));
    unsigned char *data = malloc((size_t)bytes);
    CHECK(data && fread(data,1,(size_t)bytes,file)==(size_t)bytes);
    fclose(file);
    im_font font;
    CHECK(im_font_init(&font,data,(size_t)bytes));
    im_menu_item child = {.label="Child"};
    im_menu_item items[] = {
        {.label="Open",.access_key='O',.hint="Ctrl+O",.icon=IM_ICON_CALCULATOR},
        {.label="Checked",.kind=IM_MENU_TOGGLE,.checked=true},
        {.label="More",.kind=IM_MENU_SPLIT,.children=&child,.count=1},
        {.kind=IM_MENU_SEPARATOR},
        {.label="Quit",.hint="Alt+F4"}
    };
    im_menu_options o = {.alloc={allocate,resize,release,NULL},.font=&font,
        .max_width=D(600),.max_height=D(120),.text_scale=100,.palette={.theme=IM_LIGHT}};
    im_menu_layout l;
    im_menu_row rows[5];
    im_menu_item single={.label="Open"};
    CHECK(im_menu_measure(&o,&single,1,&l,rows));
    CHECK(l.width==D(98) && l.viewport.right-l.viewport.left==D(96));
    CHECK(l.height==D(36) && rows[0].label.left==D(16) && rows[0].label.top==D(9));
    CHECK(rows[0].label.right>D(50) && rows[0].label.right<D(51));
    /* The shortcut uses the same Selawik face at caption size. The two
       separately rounded columns determine the mirrored label origin. */
    single.hint="Ctrl+O";
    o.rtl=true;
    CHECK(im_menu_measure(&o,&single,1,&l,rows));
    CHECK(l.width==D(127) && l.height==D(38));
    CHECK(rows[0].label.left>D(76) && rows[0].label.left<D(77) && rows[0].label.top==D(10));
    CHECK(rows[0].hint.top==D(13) && rows[0].hint.bottom-rows[0].hint.top==
          im_font_scale_units(&font,font.hhea_height,D(12)));
    single.hint=NULL;
    o.rtl=false;
    o.palette.theme=IM_CONTRAST;
    CHECK(im_menu_measure(&o,&single,1,&l,rows) && l.width==D(100));
    o.palette.theme=IM_LIGHT;
    single=(im_menu_item){.label="Open",.kind=IM_MENU_SUBMENU,.children=&child,.count=1};
    CHECK(im_menu_measure(&o,&single,1,&l,rows));
    im_fixed submenu_width=l.width;
    single.kind=IM_MENU_SPLIT;
    CHECK(im_menu_measure(&o,&single,1,&l,rows));
    CHECK(l.width==submenu_width && (rows[0].label.right+IM_ONE-1)/IM_ONE+24==rows[0].chevron.left/IM_ONE);
    im_menu_options hold=o;
    hold.touch=true;
    hold.max_width=D(208);
    CHECK(im_menu_measure(&hold,&single,1,&l,rows));
    CHECK(l.width==D(208) && l.height==D(44));
    CHECK(rows[0].bounds.right==l.viewport.right);
    im_menu_options fixed_minimum=hold;
    fixed_minimum.keep_touch_minimum=true;
    CHECK(im_menu_measure(&fixed_minimum,&single,1,&l,rows));
    CHECK(rows[0].bounds.right==D(241) && rows[0].secondary.left==D(199) && rows[0].secondary.right==D(237));
    im_menu held;
    im_menu_init(&held);
    for (int rtl=0;rtl<=1;++rtl) for (int width=190;width<=208;width+=18) {
        im_menu_options narrow=hold;
        narrow.rtl=rtl;
        narrow.max_width=D(width);
        CHECK(im_menu_show(&held,&narrow,&single,1,rows,handle,NULL));
        CHECK(rows[0].secondary.left>=held.layout.viewport.left && rows[0].secondary.right<=held.layout.viewport.right);
        CHECK(rows[0].chevron.left>=rows[0].secondary.left && rows[0].chevron.right<=rows[0].secondary.right);
        uint32_t pixels[208*44];
        for (size_t n=0;n<208*44;++n) pixels[n]=0xffffff;
        im_surface shot={.pixels=pixels,.width=width,.height=44,.stride=208,.scale=IM_ONE,.palette=hold.palette};
        CHECK(im_menu_draw(&held,&shot,0,0,0));
        int divider=rtl ? rows[0].secondary.right/IM_ONE : rows[0].secondary.left/IM_ONE-1;
        CHECK(pixels[22*208+divider]!=pixels[22*208+width/2]);
        for (int secondary=0;secondary<2;++secondary) {
            im_input_event tap={.device=IM_DEVICE_TOUCH,.kind=IM_INPUT_POINTER_DOWN,.pointer_id=4,
                .dev_x=secondary ? (rtl ? D(20) : D(width-20)) : D(width/2),.dev_y=D(20)};
            im_rect button=secondary ? rows[0].secondary : rows[0].primary;
            CHECK(tap.dev_x>=button.left && tap.dev_x<button.right);
            CHECK(im_menu_input(&held,&tap,IM_ONE) && held.captured && held.secondary==secondary);
            invoked=expanded=0;
            tap.kind=IM_INPUT_POINTER_UP;
            CHECK(im_menu_input(&held,&tap,IM_ONE));
            CHECK(expanded==(size_t)secondary && invoked==(size_t)!secondary);
        }
        invoked=expanded=0;
        im_menu_close(&held);
    }
    CHECK(im_menu_show(&held,&hold,&single,1,rows,handle,NULL));
    CHECK(held.focus==SIZE_MAX);
    for (int rtl=0; rtl<=1; ++rtl) {
        hold.rtl=rtl;
        if (rtl) CHECK(im_menu_show(&held,&hold,&single,1,rows,handle,NULL));
        for (int k=0;k<2;++k) {
            im_input_event tap={.device=IM_DEVICE_TOUCH,.kind=IM_INPUT_POINTER_DOWN,.pointer_id=4,
                .dev_x=rtl ? D(41)-1 : D(167),.dev_y=k ? D(42)-1 : D(2)};
            CHECK(im_menu_input(&held,&tap,IM_ONE) && held.captured && held.secondary);
            tap.kind=IM_INPUT_POINTER_CANCEL;
            CHECK(im_menu_input(&held,&tap,IM_ONE));
        }
        im_menu_close(&held);
    }
    hold.keep_touch_minimum=true;
    /* Switch from touch to a precise pointer with a fully or partly clipped split button. */
    for (int rtl=0;rtl<=1;++rtl) for (int width=190;width<=208;width+=18) {
        hold.rtl=rtl;
        hold.max_width=D(width);
        for (int pen=0;pen<2;++pen) {
            CHECK(im_menu_show(&held,&hold,&single,1,rows,handle,NULL));
            im_input_event point={.device=pen ? IM_DEVICE_PEN : IM_DEVICE_MOUSE,.pointer_id=5,
                .dev_x=rtl ? D(20) : D(width-20),.dev_y=D(20),.kind=IM_INPUT_POINTER_MOVE};
            im_input_event tap=point;
            tap.kind=IM_INPUT_POINTER_DOWN;
            tap.device=IM_DEVICE_TOUCH;
            CHECK(im_menu_input(&held,&tap,IM_ONE) && held.captured && !held.secondary);
            tap.kind=IM_INPUT_POINTER_CANCEL;
            CHECK(im_menu_input(&held,&tap,IM_ONE));
            /* Without a hover, a press still belongs to the painted primary button. */
            point.kind=IM_INPUT_POINTER_DOWN;
            CHECK(im_menu_input(&held,&point,IM_ONE) && held.captured && !held.secondary);
            point.kind=IM_INPUT_POINTER_CANCEL;
            CHECK(im_menu_input(&held,&point,IM_ONE));
            point.kind=IM_INPUT_POINTER_MOVE;
            CHECK(im_menu_input(&held,&point,IM_ONE) && held.hover==0 && held.secondary);
            CHECK(point.dev_x>=rows[0].secondary.left && point.dev_x<rows[0].secondary.right);
            CHECK(rows[0].chevron.left>=rows[0].secondary.left && rows[0].chevron.right<=rows[0].secondary.right);
            CHECK(rows[0].secondary.left>=held.layout.viewport.left && rows[0].secondary.right<=held.layout.viewport.right);
            uint32_t pixels[208*44];
            for (size_t n=0;n<208*44;++n) pixels[n]=0xffffff;
            im_surface shot={.pixels=pixels,.width=width,.height=44,.stride=208,.scale=IM_ONE,.palette=hold.palette};
            CHECK(im_menu_draw(&held,&shot,0,0,0));
            int divider=rtl ? rows[0].secondary.right/IM_ONE : rows[0].secondary.left/IM_ONE-1;
            int sample=rtl ? 10 : width-10;
            CHECK(pixels[22*208+divider]!=pixels[22*208+width/2]);
            CHECK(pixels[22*208+sample]!=pixels[22*208+width/2]);
            point.kind=IM_INPUT_POINTER_DOWN;
            CHECK(im_menu_input(&held,&point,IM_ONE) && held.captured && held.secondary);
            expanded=0;
            point.kind=IM_INPUT_POINTER_UP;
            CHECK(im_menu_input(&held,&point,IM_ONE) && expanded==1);
            point.dev_x=D(width/2);
            point.kind=IM_INPUT_POINTER_DOWN;
            CHECK(im_menu_input(&held,&point,IM_ONE) && held.captured && !held.secondary);
            point.kind=IM_INPUT_POINTER_CANCEL;
            CHECK(im_menu_input(&held,&point,IM_ONE));
            im_menu_close(&held);
        }
    }
    expanded=0;
    /* MenuFlyoutKeyPressProcess does not bind bare Home/End or typeahead. */
    im_menu_options native=o;
    native.winui_navigation=true;
    CHECK(im_menu_show(&held,&native,items,5,rows,handle,NULL));
    im_input_event bare={.kind=IM_INPUT_KEY_DOWN,.key=0x23};
    (void)im_menu_input(&held,&bare,IM_ONE);
    CHECK(held.focus==0);
    bare=(im_input_event){.kind=IM_INPUT_TEXT,.codepoint='q'};
    (void)im_menu_input(&held,&bare,IM_ONE);
    CHECK(held.focus==0);
    im_menu_close(&held);
    /* Zero-initialized callers keep their complete keyboard navigation. */
    CHECK(im_menu_show(&held,&o,items,5,rows,handle,NULL));
    bare=(im_input_event){.kind=IM_INPUT_KEY_DOWN,.key=0x23};
    CHECK(im_menu_input(&held,&bare,IM_ONE) && held.focus==4);
    bare.key=0x24;
    CHECK(im_menu_input(&held,&bare,IM_ONE) && held.focus==0);
    bare=(im_input_event){.kind=IM_INPUT_TEXT,.codepoint='q'};
    CHECK(im_menu_input(&held,&bare,IM_ONE) && held.focus==4);
    im_menu_close(&held);
    items[0].access_key=0xd800;
    CHECK(!im_menu_measure(&o,items,5,&l,rows));
    items[0].access_key=0x110000;
    CHECK(!im_menu_measure(&o,items,5,&l,rows));
    items[0].access_key='O';
    /* Eight arrays, four references per branch. Small shared models remain valid. */
    im_menu_item levels[8][4];
    for (size_t k=0; k<8; ++k)
        for (size_t j=0; j<4; ++j)
            levels[k][j]=(im_menu_item){.label="More",.kind=IM_MENU_SUBMENU,
                                        .children=k ? levels[k-1] : &child,.count=k ? 4 : 1};
    CHECK(im_menu_measure(&o,levels[2],4,&l,rows));
    CHECK(!im_menu_measure(&o,levels[7],4,&l,rows));
    CHECK(im_menu_measure(&o,items,5,&l,rows));
    CHECK(l.height==D(120) && l.extent>l.height && l.width<=D(600));
    CHECK(rows[0].label.left==rows[1].label.left && rows[1].label.left==rows[2].label.left);
    CHECK(rows[0].hint.left==rows[4].hint.left && rows[0].icon.left>rows[1].check.left);
    CHECK(rows[2].secondary.left==rows[2].primary.right && rows[2].secondary.right==rows[2].bounds.right-D(4));
    CHECK(rows[2].primary.left==rows[2].bounds.left+D(4) && rows[2].primary.top==rows[2].bounds.top+D(2));
    CHECK(rows[2].secondary.bottom==rows[2].bounds.bottom-D(2) && rows[2].secondary.right-rows[2].secondary.left==D(38));
    CHECK(rows[0].label.left>=rows[0].icon.right && rows[0].label.right<rows[0].hint.left);
    im_fixed left=rows[0].label.left, width=l.width, height=rows[0].bounds.bottom-rows[0].bounds.top;
    o.density=IM_MENU_STANDARD;
    CHECK(im_menu_measure(&o,items,5,&l,rows));
    im_fixed normal_height=rows[0].bounds.bottom-rows[0].bounds.top;
    o.density=IM_MENU_COMPACT;
    CHECK(im_menu_measure(&o,items,5,&l,rows));
    CHECK(normal_height==rows[0].bounds.bottom-rows[0].bounds.top+D(8));
    items[1].hint="Ctrl+O";
    CHECK(im_menu_measure(&o,items,5,&l,rows));
    /* The caption is centered inside the space remaining below its top margin. */
    CHECK(rows[0].hint.top-rows[0].label.top==D(3) && rows[1].hint.top-rows[1].label.top==D(1));
    items[1].hint=NULL;
    o.density=IM_MENU_STANDARD;
    o.rtl=true;
    CHECK(im_menu_measure(&o,items,5,&l,rows));
    CHECK(rows[0].label.right==width-left && rows[2].primary.left==rows[2].secondary.right);
    o.touch=true;
    CHECK(im_menu_measure(&o,items,5,&l,rows));
    CHECK(rows[2].secondary.right-rows[2].secondary.left>=D(40));
    CHECK(rows[2].bounds.bottom-rows[2].bounds.top>=D(40) && rows[0].bounds.bottom-rows[0].bounds.top>height);
    im_fixed unscaled=rows[0].label.bottom-rows[0].label.top;
    /* Above the 40 DIP touch floor, the two pinned paddings differ by 8 DIPs. */
    o.text_scale=200;
    CHECK(im_menu_measure(&o,items,5,&l,rows));
    im_fixed standard=rows[0].bounds.bottom-rows[0].bounds.top;
    o.density=IM_MENU_COMPACT;
    CHECK(im_menu_measure(&o,items,5,&l,rows) && rows[0].bounds.bottom-rows[0].bounds.top>=D(40));
    CHECK(rows[0].bounds.bottom-rows[0].bounds.top==standard-D(8));
    o.density=IM_MENU_STANDARD;
    o.text_scale=300;
    CHECK(im_menu_measure(&o,items,5,&l,rows) && l.width>width);
    CHECK(rows[0].label.bottom-rows[0].label.top>2*unscaled);
    im_menu menu;
    im_menu_init(&menu);
    items[1].disabled=true;
    o.rtl=false; o.touch=false; o.text_scale=100; o.density=IM_MENU_AUTO;
    CHECK(im_menu_show(&menu,&o,items,5,rows,handle,NULL));
    CHECK(menu.focus==0);
    uint32_t *canvas=calloc(800*500,sizeof(uint32_t));
    CHECK(canvas);
    im_surface surface={.pixels=canvas,.width=800,.height=500,.stride=800,.scale=IM_ONE,.palette=o.palette};
    /* A clipped label retains the wide rendering up to the right edge. */
    im_menu_item long_label={.label="WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW"};
    im_menu clipped={0};
    im_menu_row clip_row;
    im_menu_options constrained=o;
    uint32_t *wide=calloc(800*500,sizeof(uint32_t));
    CHECK(wide && im_menu_show(&clipped,&constrained,&long_label,1,&clip_row,handle,NULL));
    im_surface full=surface;
    full.pixels=wide;
    for (size_t k=0; k<800*500; ++k) wide[k]=canvas[k]=0xffffff;
    CHECK(im_menu_draw(&clipped,&full,0,0,0));
    im_menu_close(&clipped);
    constrained.max_width=D(120);
    CHECK(im_menu_show(&clipped,&constrained,&long_label,1,&clip_row,handle,NULL));
    CHECK(im_menu_draw(&clipped,&surface,0,0,0));
    size_t ink_pixels=0;
    for (int y=clip_row.label.top/IM_ONE; y<clip_row.label.bottom/IM_ONE; ++y) {
        size_t start=y*800+clip_row.label.left/IM_ONE;
        for (int x=0; x<(clip_row.label.right-clip_row.label.left)/IM_ONE; ++x)
            ink_pixels+=canvas[start+x]!=canvas[y*800+8];
        CHECK(!memcmp(canvas+start,wide+start,(clip_row.label.right-clip_row.label.left)/IM_ONE*sizeof(uint32_t)));
    }
    CHECK(ink_pixels>30);
    free(wide);
    im_menu_close(&clipped);
    memset(canvas,0,800*500*sizeof(uint32_t));
    im_rect backdrop={0,0,menu.layout.width,menu.layout.height};
    CHECK(im_material_draw(&surface,NULL,backdrop,(im_radii){0},IM_MATERIAL_ACRYLIC_BACKDROP,NULL,&o.palette,false,false));
    CHECK(im_menu_draw(&menu,&surface,0,0,0));
    CHECK(canvas[40*800+20]!=0 && !canvas[200*800+10]);
    im_fixed sample_y=rows[0].bounds.top+D(8);
    size_t sample=(sample_y/IM_ONE)*800+12;
    uint32_t idle=canvas[sample];
    im_input_event over={.kind=IM_INPUT_POINTER_MOVE,.dev_x=D(12),.dev_y=sample_y};
    CHECK(im_menu_input(&menu,&over,IM_ONE));
    CHECK(im_material_draw(&surface,NULL,backdrop,(im_radii){0},IM_MATERIAL_ACRYLIC_BACKDROP,NULL,&o.palette,false,false));
    CHECK(im_menu_draw(&menu,&surface,0,0,200) && canvas[sample]!=idle);
    over.kind=IM_INPUT_POINTER_LEAVE;
    CHECK(im_menu_input(&menu,&over,IM_ONE) && menu.hover==SIZE_MAX);
    CHECK(im_material_draw(&surface,NULL,backdrop,(im_radii){0},IM_MATERIAL_ACRYLIC_BACKDROP,NULL,&o.palette,false,false));
    CHECK(im_menu_draw(&menu,&surface,0,0,400) && canvas[sample]==idle);

    im_input_event key={.kind=IM_INPUT_KEY_DOWN,.key=IM_VK_DOWN};
    CHECK(im_menu_input(&menu,&key,IM_ONE) && menu.focus==2);
    key.key=IM_VK_RIGHT;
    CHECK(im_menu_input(&menu,&key,IM_ONE) && expanded==3 && !invoked);
    key.key=IM_VK_RETURN;
    CHECK(im_menu_input(&menu,&key,IM_ONE) && !invoked && menu.pressed==2);
    key.key_repeat=true;
    CHECK(im_menu_input(&menu,&key,IM_ONE) && !invoked);
    key.key_repeat=false;
    key.kind=IM_INPUT_KEY_UP;
    CHECK(im_menu_input(&menu,&key,IM_ONE) && invoked==3 && menu.pressed==SIZE_MAX);
    invoked=0;
    CHECK(!im_menu_input(&menu,&key,IM_ONE) && !invoked);
    key.kind=IM_INPUT_KEY_DOWN;
    key.key=IM_VK_SPACE;
    CHECK(im_menu_input(&menu,&key,IM_ONE) && !invoked);
    key.key=0x23;
    CHECK(im_menu_input(&menu,&key,IM_ONE) && menu.focus==4 && menu.offset>0);
    key.key=IM_VK_SPACE;
    key.kind=IM_INPUT_KEY_UP;
    CHECK(!im_menu_input(&menu,&key,IM_ONE) && !invoked && menu.pressed==SIZE_MAX);
    key.kind=IM_INPUT_KEY_DOWN;
    key.key=IM_VK_DOWN;
    CHECK(im_menu_input(&menu,&key,IM_ONE) && menu.focus==0 && menu.offset==0);
    CHECK(!im_menu_activate(&menu,1,false));
    im_input_event letter={.kind=IM_INPUT_TEXT,.codepoint='q'};
    CHECK(im_menu_input(&menu,&letter,IM_ONE) && menu.focus==4);
    items[0].label="Édition";
    letter.codepoint=0xe9;
    CHECK(im_menu_input(&menu,&letter,IM_ONE) && menu.focus==0);
    items[0].label="Open";
    key.key='O'; key.mods=IM_INPUT_MOD_ALT;
    CHECK(im_menu_input(&menu,&key,IM_ONE) && invoked==1);
    key.mods=0;
    /* Use five full rows to leave room for several edge ticks and a 20 DIP drag. */
    im_menu_close(&menu);
    items[3]=(im_menu_item){.label="Save"};
    CHECK(im_menu_show(&menu,&o,items,5,rows,handle,NULL));
    CHECK(menu.layout.extent-menu.layout.height>D(20));
    expanded=0;
    im_input_event move={.kind=IM_INPUT_POINTER_MOVE,.device=IM_DEVICE_MOUSE,
        .dev_x=rows[2].secondary.left+D(3),.dev_y=rows[2].bounds.top+D(2),.timestamp_ms=100};
    CHECK(im_menu_input(&menu,&move,IM_ONE));
    uint64_t generation=menu.generation;
    CHECK(!im_menu_tick(&menu,generation,499) && !expanded);
    CHECK(im_menu_tick(&menu,generation,500) && expanded==3);
    move.dev_y=menu.layout.viewport.bottom-IM_ONE;
    move.timestamp_ms=600;
    CHECK(im_menu_input(&menu,&move,IM_ONE) && menu.edge==1);
    CHECK(!im_menu_tick(&menu,generation,679) && menu.offset==0);
    CHECK(im_menu_tick(&menu,generation,680) && menu.offset>0);
    im_fixed saved=menu.offset;
    move.kind=IM_INPUT_POINTER_LEAVE;
    CHECK(im_menu_input(&menu,&move,IM_ONE) && !im_menu_tick(&menu,generation,800) && menu.offset==saved);
    move.kind=IM_INPUT_POINTER_MOVE;
    move.timestamp_ms=810;
    CHECK(im_menu_input(&menu,&move,IM_ONE) && menu.edge==1);
    for (int j=0; j<30 && menu.edge; ++j) (void)im_menu_tick(&menu,generation,890+j*60);
    CHECK(!menu.edge && menu.offset==menu.layout.extent-menu.layout.height);
    move.dev_y=menu.layout.viewport.top+IM_ONE;
    move.timestamp_ms=3000;
    CHECK(im_menu_input(&menu,&move,IM_ONE) && menu.edge==-1);
    for (int j=0; j<30 && menu.edge; ++j) (void)im_menu_tick(&menu,generation,3080+j*60);
    CHECK(!menu.edge && !menu.offset);
    move.dev_y=menu.layout.viewport.bottom-IM_ONE;
    CHECK(im_menu_input(&menu,&move,IM_ONE) && menu.edge==1);
    im_menu_close(&menu);
    CHECK(im_menu_show(&menu,&o,items,5,rows,handle,NULL));
    CHECK(!im_menu_tick(&menu,generation,900));
    im_input_event drag={.kind=IM_INPUT_POINTER_DOWN,.device=IM_DEVICE_TOUCH,.pointer_id=17,
                         .dev_x=2*rows[2].primary.right-D(12),.dev_y=2*rows[2].bounds.top+D(8)};
    CHECK(im_menu_input(&menu,&drag,D(2)) && menu.pressed==2 && !menu.secondary);
    drag.kind=IM_INPUT_POINTER_MOVE;
    drag.dev_y-=D(40);
    CHECK(im_menu_input(&menu,&drag,D(2)) && menu.offset==D(20) && menu.panning);
    drag.kind=IM_INPUT_POINTER_UP;
    invoked=0;
    CHECK(!im_menu_input(&menu,&drag,D(2)) && !invoked && !menu.captured);
    drag.kind=IM_INPUT_POINTER_WHEEL;
    drag.wheel_dy=120;
    CHECK(im_menu_input(&menu,&drag,D(2)) && !menu.offset);
    /* Scroll to the last command and activate it through each input route. */
    for (int touch=0; touch<2; ++touch) {
        im_input_event scroll_event={.device=touch ? IM_DEVICE_TOUCH : IM_DEVICE_MOUSE,.pointer_id=3,
                                     .dev_x=D(24),.dev_y=D(85),.wheel_dy=-120};
        if (touch) {
            scroll_event.kind=IM_INPUT_POINTER_DOWN;
            CHECK(im_menu_input(&menu,&scroll_event,IM_ONE));
        }
        for (int n=0; n<3; ++n) {
            scroll_event.kind=touch ? IM_INPUT_POINTER_MOVE : IM_INPUT_POINTER_WHEEL;
            scroll_event.dev_y-=D(30);
            CHECK(im_menu_input(&menu,&scroll_event,IM_ONE));
        }
        if (touch) {
            scroll_event.kind=IM_INPUT_POINTER_UP;
            (void)im_menu_input(&menu,&scroll_event,IM_ONE);
        }
        CHECK(menu.offset==menu.layout.extent-menu.layout.height && !menu.captured && !invoked);
        scroll_event.dev_y=rows[4].bounds.bottom-menu.offset-D(10);
        scroll_event.kind=IM_INPUT_POINTER_DOWN;
        CHECK(im_menu_input(&menu,&scroll_event,IM_ONE) && menu.pressed==4);
        scroll_event.kind=IM_INPUT_POINTER_UP;
        CHECK(im_menu_input(&menu,&scroll_event,IM_ONE) && invoked==5);
        invoked=0;
        key.key=0x24;
        CHECK(im_menu_input(&menu,&key,IM_ONE) && !menu.offset);
    }
    im_peer_tree tree;
    im_peer_id root;
    CHECK(im_peer_tree_init(&tree,o.alloc)==IM_PEER_OK);
    CHECK(im_menu_create_peer(&menu,&tree,IM_PEER_NONE,&root)==IM_PEER_OK);
    im_peer_info info;
    CHECK(im_peer_get_info(&tree,root,&info)==IM_PEER_OK && info.role==IM_ROLE_MENU && info.child_count==5);
    CHECK(im_peer_get_info(&tree,rows[0].peer,&info)==IM_PEER_OK && !strcmp(info.access_key,"O"));
    im_peer_id old=rows[2].peer;
    CHECK(im_peer_toggle(&tree,rows[1].peer)==IM_PEER_ERR_DISABLED);
    invoked=expanded=0;
    CHECK(im_peer_invoke(&tree,rows[0].peer)==IM_PEER_OK && invoked==1);
    CHECK(im_peer_expand(&tree,old)==IM_PEER_OK && expanded==3);
    CHECK(im_peer_collapse(&tree,old)==IM_PEER_OK && menu.expanded==SIZE_MAX);
    key.key=IM_VK_ESCAPE;
    CHECK(im_menu_input(&menu,&key,IM_ONE) && !menu.open);
    CHECK(!im_peer_is_alive(&tree,old) && im_peer_invoke(&tree,old)!=IM_PEER_OK);
    im_peer_tree_destroy(&tree);
    items[3]=(im_menu_item){.kind=IM_MENU_SEPARATOR};
    child=(im_menu_item){.label="Cycle",.kind=IM_MENU_SUBMENU,.children=items,.count=5};
    CHECK(!im_menu_measure(&o,items,5,&l,rows));
    child=(im_menu_item){.label="Bad\xff"};
    CHECK(!im_menu_measure(&o,items,5,&l,rows));
    child=(im_menu_item){.label="Nested"};
    im_command command;
    CHECK(im_command_init_standard(&command,o.alloc,IM_STD_CMD_OPEN));
    im_command_set_handlers(&command,execute,&runs,NULL,NULL);
    im_menu_binding binding={.item=&items[0],.command=&command,.parameter=&runs};
    CHECK(im_peer_tree_init(&tree,o.alloc)==IM_PEER_OK);
    im_peer_desc owner={.role=IM_ROLE_WINDOW,.state_flags=IM_PEER_STATE_ENABLED|IM_PEER_STATE_KEYBOARD_FOCUSABLE};
    CHECK(im_peer_create(&tree,IM_PEER_NONE,&owner,&root)==IM_PEER_OK);
    CHECK(im_peer_set_focus(&tree,root)==IM_PEER_OK);
    im_popup_manager manager;
    im_popup_manager_init(&manager,o.alloc,1024*1024,&tree,root);
    im_menu_flyout f={.manager=&manager,.options=o,.work={0,0,D(700),D(500)},.source=items,.count=5,
        .bindings=&binding,.binding_count=1,.fallback=handle};
    im_rect anchor={D(640),D(450),D(675),D(488)};
    CHECK(im_menu_flyout_open(&f,anchor,100));
    CHECK(f.depth==1 && manager.count==1 && command.observer_count==1);
    CHECK(im_popup_open_progress(&manager,f.levels[0]->popup,100)==0);
    im_menu_level *first=f.levels[0];
    CHECK(first->rows[3].peer==IM_PEER_NONE);
    CHECK(im_peer_get_info(&tree,first->menu.peer,&info)==IM_PEER_OK && info.child_count==4);
    CHECK(im_peer_get_info(&tree,first->rows[0].peer,&info)==IM_PEER_OK);
    CHECK(info.bounds.left==first->bounds.left+first->rows[0].bounds.left+D(4));
    CHECK(info.bounds.top==first->bounds.top+first->rows[0].bounds.top+D(2));
    CHECK(im_popup_manager_paint(&manager,&surface,f.work,300) && f.levels[0]->painted);
    free(canvas);
    im_menu *view=&f.levels[0]->menu;
    CHECK(tree.focused_peer==view->rows[0].peer && f.levels[0]->bounds.right<=f.work.right);
    CHECK(im_command_set_label(&command,"Open document"));
    CHECK(!strcmp(view->items[0].label,"Open document"));
    CHECK(im_command_set_label(&command,"Open the previous document using the default application"));
    CHECK(im_peer_get_info(&tree,manager.stack[0].peer_id,&info)==IM_PEER_OK);
    CHECK(info.bounds.left==f.levels[0]->bounds.left && info.bounds.right-info.bounds.left==view->layout.width);
    CHECK(!im_popup_mgr_set_overlay_bounds(&manager,f.levels[0]->popup,(im_rect){0}));
    CHECK(im_command_set_label(&command,"Open"));
    im_command_set_enabled(&command,false);
    CHECK(!im_menu_activate(view,0,false) && !runs && f.depth==1);
    CHECK(view->focus==2 && tree.focused_peer==view->rows[2].peer);
    im_command_set_enabled(&command,true);
    key.key=0x24;
    CHECK(im_menu_flyout_input(&f,&key,IM_ONE));
    key.key=IM_VK_DOWN;
    CHECK(im_menu_flyout_input(&f,&key,IM_ONE) && view->focus==2);
    key.key=IM_VK_RIGHT;
    CHECK(im_menu_flyout_input(&f,&key,IM_ONE) && f.depth==2);
    CHECK(tree.focused_peer==f.levels[1]->menu.rows[0].peer);
    key.key=IM_VK_ESCAPE;
    CHECK(im_menu_flyout_input(&f,&key,IM_ONE) && f.depth==1);
    CHECK(tree.focused_peer==view->rows[2].peer);
    key.key=IM_VK_RIGHT;
    CHECK(im_menu_flyout_input(&f,&key,IM_ONE) && f.depth==2);
    im_input_event click={.kind=IM_INPUT_POINTER_DOWN,.device=IM_DEVICE_MOUSE,
        .dev_x=f.levels[0]->bounds.left+D(24),.dev_y=f.levels[0]->bounds.top+view->rows[0].bounds.top+D(8)};
    CHECK(im_menu_flyout_input(&f,&click,IM_ONE) && f.depth==1 && view->captured);
    click.kind=IM_INPUT_POINTER_UP;
    CHECK(im_menu_flyout_input(&f,&click,IM_ONE) && runs==1);
    CHECK(!f.depth && !manager.count && !command.observer_count && tree.focused_peer==root);
    f.options.reduced_motion=true;
    CHECK(im_menu_flyout_open(&f,anchor,200));
    CHECK(im_popup_open_progress(&manager,f.levels[0]->popup,200)==IM_ONE);
    im_popup_id stale=f.levels[0]->popup;
    old=view->rows[0].peer;
    im_command_set_handlers(&command,reopen,&f,NULL,NULL);
    CHECK(im_menu_activate(view,0,false) && runs==2);
    CHECK(f.depth==1 && command.observer_count==1 && !im_peer_is_alive(&tree,old));
    CHECK(tree.focused_peer==view->rows[0].peer && !im_menu_flyout_tick(&f,stale,500));
    im_command_destroy(&command);
    CHECK(view->items[0].disabled && !im_menu_activate(view,0,false));
    im_input_event outside={.kind=IM_INPUT_POINTER_DOWN,.dev_x=D(5),.dev_y=D(5)};
    CHECK(im_menu_flyout_input(&f,&outside,IM_ONE) && !manager.count);
    CHECK(!binding.command);
    CHECK(im_command_init_standard(&command,o.alloc,IM_STD_CMD_OPEN));
    binding.command=&command;
    im_command_set_handlers(&command,reopen_and_destroy,&f,NULL,NULL);
    CHECK(im_menu_flyout_open(&f,anchor,260));
    CHECK(im_menu_activate(view,0,false) && runs==3 && f.depth==1);
    CHECK(!binding.command && !command.observer_count && view->items[0].disabled);
    CHECK(!im_menu_activate(view,0,false));
    im_menu_flyout_close(&f);
    runs=2;
    im_menu_context context;
    im_menu_context_init(&context,&f,anchor);
    request_log log={0};
    context.on_requested=requested;
    context.ctx=&log;
    im_input_event trigger={.kind=IM_INPUT_SECONDARY_UP,.dev_x=D(80),.dev_y=D(100)};
    CHECK(!im_menu_context_input(&context,&trigger,D(2)) && !f.depth);
    trigger.kind=IM_INPUT_SECONDARY_DOWN;
    CHECK(im_menu_context_input(&context,&trigger,D(2)) && !f.depth);
    trigger.kind=IM_INPUT_POINTER_CANCEL;
    im_menu_context_input(&context,&trigger,D(2));
    trigger.kind=IM_INPUT_SECONDARY_UP;
    CHECK(!im_menu_context_input(&context,&trigger,D(2)) && !f.depth);
    trigger.kind=IM_INPUT_SECONDARY_DOWN;
    CHECK(im_menu_context_input(&context,&trigger,D(2)));
    trigger.kind=IM_INPUT_SECONDARY_UP;
    CHECK(im_menu_context_input(&context,&trigger,D(2)) && f.depth==1);
    CHECK(f.levels[0]->bounds.left==D(40) && f.levels[0]->bounds.top==D(50));
    CHECK(!im_menu_context_input(&context,&trigger,D(2)));
    im_menu_flyout_close(&f);
    trigger=(im_input_event){.kind=IM_INPUT_POINTER_DOWN,.device=IM_DEVICE_TOUCH,.timestamp_ms=100,
                              .pointer_id=7,.dev_x=D(20),.dev_y=D(30)};
    im_menu_context_input(&context,&trigger,IM_ONE);
    CHECK(!im_menu_context_frame(&context,599) && !f.depth);
    CHECK(im_menu_context_frame(&context,600) && f.depth==1 && view->options.touch);
    CHECK(f.levels[0]->bounds.left==D(20) && f.levels[0]->bounds.top==D(30));
    trigger.kind=IM_INPUT_POINTER_UP;
    trigger.timestamp_ms=650;
    CHECK(im_menu_context_input(&context,&trigger,IM_ONE));
    im_menu_flyout_close(&f);
    CHECK(!im_menu_context_frame(&context,900) && !f.depth);
    trigger=(im_input_event){.kind=IM_INPUT_KEY_DOWN,.key=0x5d};
    for (int k=0; k<2; ++k) {
        CHECK(im_menu_context_input(&context,&trigger,IM_ONE) && f.depth==1 && !view->options.touch);
        CHECK(f.levels[0]->bounds.bottom==anchor.top);
        im_menu_flyout_close(&f);
        trigger.key_repeat=true;
        CHECK(!im_menu_context_input(&context,&trigger,IM_ONE) && !f.depth);
        trigger.key_repeat=false;
        trigger.key=0x79; trigger.mods=0;
        CHECK(!im_menu_context_input(&context,&trigger,IM_ONE));
        trigger.mods=IM_INPUT_MOD_SHIFT;
    }
    CHECK(context.requests==4 && log.count==4 && tree.focused_peer==root);
    CHECK(log.origins[0]==IM_MENU_RIGHT_CLICK && log.anchors[0].left==D(40) && log.anchors[0].top==D(50));
    CHECK(log.origins[1]==IM_MENU_HOLD && log.anchors[1].left==D(20) && log.anchors[1].top==D(30));
    CHECK(log.origins[2]==IM_MENU_KEY && log.origins[3]==IM_MENU_SHIFT_F10);
    CHECK(!memcmp(&log.anchors[2],&anchor,sizeof(anchor)) && !memcmp(&log.anchors[3],&anchor,sizeof(anchor)));
    CHECK(im_menu_context_input(&context,&trigger,IM_ONE) && log.count==5 && !f.depth);
    im_menu_item leaf={.label="Open"};
    im_menu_item middle={.label="Type",.kind=IM_MENU_SUBMENU,.children=&leaf,.count=1};
    im_menu_item top[]={{.label="New",.kind=IM_MENU_SUBMENU,.children=&middle,.count=1},
                        {.label="Close",.access_key='C'}, {.label="Copy"}};
    f.bindings=NULL; f.binding_count=0; f.source=top; f.count=3;
    anchor=(im_rect){D(300),D(90),D(300),D(90)};
    /* WinUI mirrors the popup but CascadingMenuHelper still opens on Right. */
    f.options.rtl=true;
    f.options.winui_navigation=true;
    CHECK(im_menu_flyout_open(&f,anchor,100));
    key=(im_input_event){.kind=IM_INPUT_KEY_DOWN,.key=IM_VK_LEFT};
    (void)im_menu_flyout_input(&f,&key,IM_ONE);
    CHECK(f.depth==1);
    key.key=IM_VK_RIGHT;
    CHECK(im_menu_flyout_input(&f,&key,IM_ONE) && f.depth==2);
    CHECK(f.levels[1]->bounds.left<f.levels[0]->bounds.left);
    key.key=IM_VK_LEFT;
    CHECK(im_menu_flyout_input(&f,&key,IM_ONE) && f.depth==1);
    im_menu_flyout_close(&f);
    f.options.winui_navigation=false;
    for (int rtl=0; rtl<=1; ++rtl) {
        f.options.rtl=rtl!=0;
        CHECK(im_menu_flyout_open(&f,anchor,100));
        key=(im_input_event){.kind=IM_INPUT_KEY_DOWN,.key=rtl ? IM_VK_LEFT : IM_VK_RIGHT};
        CHECK(im_menu_flyout_input(&f,&key,IM_ONE) && f.depth==2);
        CHECK(im_peer_get_info(&tree,view->rows[0].peer,&info)==IM_PEER_OK && (info.state_flags&IM_PEER_STATE_EXPANDED));
        CHECK(im_menu_flyout_input(&f,&key,IM_ONE) && f.depth==3);
        key.key=rtl ? IM_VK_RIGHT : IM_VK_LEFT;
        CHECK(im_menu_flyout_input(&f,&key,IM_ONE) && f.depth==2);
        CHECK(im_menu_flyout_input(&f,&key,IM_ONE) && f.depth==1 && tree.focused_peer==view->rows[0].peer);
        CHECK(im_peer_get_info(&tree,view->rows[0].peer,&info)==IM_PEER_OK && !(info.state_flags&IM_PEER_STATE_EXPANDED));
        im_rect parent=f.levels[0]->bounds;
        im_popup_id pid=f.levels[0]->popup;
        key.key=IM_VK_DOWN;
        CHECK(im_menu_flyout_input(&f,&key,IM_ONE) && tree.focused_peer==view->rows[1].peer);
        move=(im_input_event){.kind=IM_INPUT_POINTER_MOVE,.device=IM_DEVICE_MOUSE,
            .dev_x=parent.left+D(44),.dev_y=parent.top+D(16),.timestamp_ms=100};
        CHECK(im_menu_flyout_input(&f,&move,IM_ONE));
        CHECK(!im_menu_flyout_tick(&f,pid,499) && f.depth==1);
        CHECK(tree.focused_peer==view->rows[1].peer && view->focus==1);
        CHECK(im_menu_flyout_tick(&f,pid,500) && f.depth==2);
        im_rect popup=f.levels[1]->bounds;
        move.dev_y=parent.top+D(39);
        move.dev_x=rtl ? parent.left+D(4) : parent.right-D(4);
        move.timestamp_ms=520;
        CHECK(im_menu_flyout_input(&f,&move,IM_ONE) && f.depth==2);
        CHECK(tree.focused_peer==f.levels[1]->rows[0].peer);
        move.dev_x=popup.left+D(20); move.dev_y=popup.top+D(16); move.timestamp_ms=565;
        CHECK(im_menu_flyout_input(&f,&move,IM_ONE));
        CHECK(!im_menu_flyout_tick(&f,pid,960) && f.depth==2);
        move.dev_x=parent.left+D(44); move.dev_y=parent.top+D(50); move.timestamp_ms=1000;
        CHECK(im_menu_flyout_input(&f,&move,IM_ONE));
        CHECK(!im_menu_flyout_tick(&f,pid,1399) && f.depth==2);
        im_input_event leave={.kind=IM_INPUT_POINTER_LEAVE,.device=move.device};
        CHECK(im_menu_flyout_input(&f,&leave,IM_ONE));
        CHECK(!im_menu_flyout_tick(&f,pid,1400) && f.depth==2);
        move.timestamp_ms=1500;
        CHECK(im_menu_flyout_input(&f,&move,IM_ONE));
        CHECK(im_menu_flyout_tick(&f,pid,1900) && f.depth==1 && view->focus==1);
        CHECK(tree.focused_peer==view->rows[1].peer);
        letter=(im_input_event){.kind=IM_INPUT_TEXT,.codepoint='c'};
        CHECK(im_menu_flyout_input(&f,&letter,IM_ONE) && view->focus==2);
        CHECK(im_menu_flyout_input(&f,&letter,IM_ONE) && view->focus==1);
        key.key=rtl ? IM_VK_RIGHT : IM_VK_LEFT;
        (void)im_menu_flyout_input(&f,&key,IM_ONE);
        CHECK(f.depth==1 && tree.focused_peer==view->rows[1].peer);
        key.key=IM_VK_TAB;
        CHECK(im_menu_flyout_input(&f,&key,IM_ONE) && f.depth==1 && tree.focused_peer==view->rows[1].peer);
        key.key=IM_VK_ESCAPE;
        CHECK(im_menu_flyout_input(&f,&key,IM_ONE) && !f.depth && tree.focused_peer==root);
    }
    im_command toggle;
    CHECK(im_command_init_standard(&toggle,o.alloc,IM_STD_CMD_OPEN));
    im_command_set_handlers(&toggle,execute,&runs,NULL,NULL);
    CHECK(im_command_set_access_key(&toggle,"OP"));
    im_menu_item check={.kind=IM_MENU_TOGGLE,.label="Open"};
    binding=(im_menu_binding){.item=&check,.command=&toggle,.parameter=&runs};
    f.source=&check; f.count=1; f.bindings=&binding; f.binding_count=1;
    failures traffic={0};
    f.options.alloc=(im_allocator){fault_alloc,fault_resize,fault_release,&traffic};
    CHECK(im_menu_flyout_open(&f,anchor,90));
    CHECK(im_peer_get_info(&tree,view->rows[0].peer,&info)==IM_PEER_OK && !strcmp(info.access_key,"OP"));
    CHECK(im_command_set_access_key(&toggle,"GO"));
    CHECK(im_peer_get_info(&tree,view->rows[0].peer,&info)==IM_PEER_OK && !strcmp(info.access_key,"GO"));
    CHECK(im_command_set_access_key(&toggle,"OP"));
    size_t before_check=traffic.call;
    im_command_set_checked(&toggle,true);
    CHECK(view->items[0].checked && traffic.call==before_check);
    CHECK(im_peer_get_info(&tree,view->rows[0].peer,&info)==IM_PEER_OK && (info.state_flags&IM_PEER_STATE_SELECTED));
    im_command_set_checked(&toggle,false);
    im_menu_flyout_close(&f);
    CHECK(!traffic.live);
    f.options.alloc=o.alloc;
    CHECK(im_menu_flyout_open(&f,anchor,100));
    key=(im_input_event){.kind=IM_INPUT_KEY_DOWN,.key='O',.mods=IM_INPUT_MOD_CTRL};
    CHECK(im_menu_flyout_input(&f,&key,IM_ONE) && toggle.checked && runs==3 && f.depth==1);
    key.key_repeat=true;
    CHECK(!im_menu_flyout_input(&f,&key,IM_ONE) && runs==3);
    key.key_repeat=false;
    im_key_chord replacement={'J',IM_INPUT_MOD_CTRL};
    CHECK(im_command_set_keys(&toggle,&replacement,1));
    CHECK(!im_menu_flyout_input(&f,&key,IM_ONE) && runs==3);
    key.key='J';
    CHECK(im_menu_flyout_input(&f,&key,IM_ONE) && !toggle.checked && runs==4);
    key.mods=IM_INPUT_MOD_ALT; key.key=IM_VK_MENU;
    CHECK(im_menu_flyout_input(&f,&key,IM_ONE) && f.depth==1 && runs==4);
    key.key='O';
    CHECK(im_menu_flyout_input(&f,&key,IM_ONE) && runs==4);
    im_input_event syschar={.kind=IM_INPUT_TEXT,.mods=IM_INPUT_MOD_ALT,.codepoint='o'};
    CHECK(im_menu_flyout_input(&f,&syschar,IM_ONE) && runs==4 && im_access_key_is_active(&f.levels[0]->access));
    key.key='P';
    CHECK(im_menu_flyout_input(&f,&key,IM_ONE) && toggle.checked && runs==5);
    syschar.codepoint='p';
    CHECK(im_menu_flyout_input(&f,&syschar,IM_ONE) && runs==5 && toggle.checked);
    im_command_set_enabled(&toggle,false);
    CHECK(view->focus==SIZE_MAX && tree.focused_peer==view->peer);
    key.mods=IM_INPUT_MOD_CTRL; key.key='J';
    CHECK(!im_menu_flyout_input(&f,&key,IM_ONE) && runs==5);
    im_menu_flyout_close(&f);
    im_command_set_enabled(&toggle,true);
    binding.item=&leaf;
    CHECK(!im_menu_flyout_open(&f,anchor,300) && !toggle.observer_count && !f.links);
    binding.item=&check;
    im_command_destroy(&toggle);
    size_t failed=0;
    for (size_t k=1; k<=64; ++k) {
        failures fault={.fail_at=k};
        f.options.alloc=(im_allocator){fault_alloc,fault_resize,fault_release,&fault};
        CHECK(im_command_init_standard(&toggle,f.options.alloc,IM_STD_CMD_OPEN));
        im_command_set_handlers(&toggle,execute,&runs,NULL,NULL);
        CHECK(im_command_set_access_key(&toggle,"OP"));
        binding.command=&toggle;
        bool opened=im_menu_flyout_open(&f,anchor,300);
        if (opened) im_menu_flyout_close(&f);
        else ++failed;
        CHECK(!toggle.observer_count && !f.links && !manager.count && !f.depth && tree.focused_peer==root);
        im_command_destroy(&toggle);
        CHECK(!fault.live);
        if (fault.call<k) break;
    }
    CHECK(failed>=6);
    f.options.alloc=o.alloc;
    f.bindings=NULL; f.binding_count=0; f.source=top; f.count=3;
    CHECK(im_menu_flyout_open(&f,anchor,500));
    CHECK(im_menu_activate(view,0,true) && f.depth==2);
    uint64_t listener;
    CHECK(im_peer_add_listener(&tree,close_parent,&f,&listener)==IM_PEER_OK);
    key=(im_input_event){.kind=IM_INPUT_KEY_DOWN,.key=IM_VK_ESCAPE};
    CHECK(im_menu_flyout_input(&f,&key,IM_ONE));
    CHECK(!manager.count && !f.depth && !view->open && tree.focused_peer==root);
    CHECK(im_peer_remove_listener(&tree,listener)==IM_PEER_OK);
    for (int i=0; i<2; ++i) {
        CHECK(im_menu_flyout_open(&f,anchor,600) && im_menu_activate(view,0,true));
        CHECK(im_menu_activate(&f.levels[1]->menu,0,true) && f.depth==3);
        im_input_event dismiss={.kind=i ? IM_INPUT_FOCUS_LOST : IM_INPUT_POINTER_DOWN};
        CHECK(im_menu_flyout_input(&f,&dismiss,IM_ONE) && !manager.count && !f.depth && tree.focused_peer==root);
    }
    im_menu_item actions[]={
        {.kind=IM_MENU_RADIO,.group=1,.label="First"},
        {.kind=IM_MENU_RADIO,.group=1,.label="Second"},
        {.kind=IM_MENU_RADIO,.group=2,.label="Third"},
        {.kind=IM_MENU_SPLIT,.label="Split",.children=&leaf,.count=1}
    };
    bool allow=true;
    im_command commands[4];
    im_menu_binding binds[4];
    for (size_t i=0; i<4; ++i) {
        im_command_init(&commands[i],o.alloc);
        im_command_set_handlers(&commands[i],execute,&runs,permitted,&allow);
        im_command_set_checked(&commands[i],i==0 || i==2);
        binds[i]=(im_menu_binding){.item=actions+i,.command=commands+i,.parameter=&runs};
    }
    f.options.max_height=D(300);
    f.bindings=binds; f.binding_count=4; f.source=actions; f.count=4;
    im_command_set_handlers(&commands[3],execute,&runs,disable_earlier,&commands[0]);
    CHECK(im_menu_flyout_open(&f,anchor,690));
    CHECK(view->items[0].disabled && view->focus==1 && tree.focused_peer==view->rows[1].peer);
    im_menu_flyout_close(&f);
    im_command_set_handlers(&commands[3],execute,&runs,permitted,&allow);
    im_command_set_enabled(&commands[0],true);
    CHECK(im_menu_flyout_open(&f,anchor,700));
    unsigned changes=0;
    CHECK(im_peer_add_listener(&tree,changed_property,&changes,&listener)==IM_PEER_OK);
    im_peer_id second=view->rows[1].peer, split=view->rows[3].peer;
    im_peer_toggle_state state;
    allow=false;
    CHECK(im_peer_toggle(&tree,second)==IM_PEER_ERR_DISABLED && runs==5);
    CHECK(commands[0].checked && !commands[1].checked && commands[2].checked);
    CHECK(im_peer_invoke(&tree,split)==IM_PEER_ERR_DISABLED && f.depth==1);
    allow=true;
    CHECK(im_peer_toggle(&tree,second)==IM_PEER_OK && runs==6 && changes);
    CHECK(!commands[0].checked && commands[1].checked && commands[2].checked);
    CHECK(im_peer_get_toggle_state(&tree,second,&state)==IM_PEER_OK && state==IM_TOGGLE_STATE_ON);
    CHECK(im_peer_toggle(&tree,second)==IM_PEER_OK && commands[1].checked && runs==7);
    CHECK(im_peer_expand(&tree,split)==IM_PEER_OK && f.depth==2 && runs==7);
    im_command_set_enabled(&commands[3],false);
    CHECK(f.depth==1 && im_peer_invoke(&tree,split)==IM_PEER_ERR_DISABLED);
    im_command_set_enabled(&commands[3],true);
    CHECK(im_peer_expand(&tree,split)==IM_PEER_OK && f.depth==2 && runs==7);
    CHECK(im_peer_collapse(&tree,split)==IM_PEER_OK && f.depth==1);
    /* Invoke reports mid-callback removal when the action dismisses its popup. */
    CHECK(im_peer_invoke(&tree,split)==IM_PEER_ERR_REMOVED && runs==8 && !f.depth && !manager.count);
    CHECK(im_peer_toggle(&tree,second)!=IM_PEER_OK && im_peer_invoke(&tree,split)!=IM_PEER_OK && runs==8);
    CHECK(im_peer_remove_listener(&tree,listener)==IM_PEER_OK);
    for (size_t i=0; i<4; ++i) {
        CHECK(!commands[i].observer_count);
        im_command_destroy(&commands[i]);
    }
    f.source=top; f.count=3; f.bindings=NULL; f.binding_count=0;
    CHECK(im_menu_flyout_open(&f,anchor,2000));
    im_popup_id root_popup=f.levels[0]->popup;
    im_input_event pen={.device=IM_DEVICE_PEN,.kind=IM_INPUT_POINTER_MOVE,.pointer_id=55,.timestamp_ms=2010,
                        .dev_x=f.levels[0]->bounds.left+D(30),.dev_y=f.levels[0]->bounds.top+D(16)};
    CHECK(im_menu_flyout_input(&f,&pen,IM_ONE) && view->pending==0);
    pen.kind=IM_INPUT_POINTER_LEAVE;
    CHECK(im_menu_flyout_input(&f,&pen,IM_ONE) && !im_menu_flyout_tick(&f,root_popup,2500));
    pen.kind=IM_INPUT_POINTER_DOWN;
    CHECK(im_menu_flyout_input(&f,&pen,IM_ONE) && view->captured);
    pen.kind=IM_INPUT_POINTER_CANCEL;
    CHECK(im_menu_flyout_input(&f,&pen,IM_ONE) && !view->captured && view->pressed==SIZE_MAX);
    pen.kind=IM_INPUT_POINTER_UP;
    CHECK(!im_menu_flyout_input(&f,&pen,IM_ONE) && f.depth==1);
    im_menu_flyout_close(&f);
    CHECK(im_command_init_standard(&toggle,o.alloc,IM_STD_CMD_OPEN));
    im_command_set_handlers(&toggle,execute,&runs,replace_on_query,&f);
    binding=(im_menu_binding){.item=&middle,.command=&toggle,.parameter=&runs};
    f.bindings=&binding; f.binding_count=1;
    CHECK(im_menu_flyout_open(&f,anchor,2000));
    root_popup=f.levels[0]->popup;
    old=view->rows[0].peer;
    pen.kind=IM_INPUT_POINTER_MOVE;
    pen.timestamp_ms=2100;
    CHECK(im_menu_flyout_input(&f,&pen,IM_ONE) && view->pending==0);
    (void)im_menu_flyout_tick(&f,root_popup,2600);
    CHECK(f.depth==1 && manager.count==1 && f.levels[0]->popup!=root_popup);
    CHECK(tree.focused_peer==view->rows[0].peer && !im_peer_is_alive(&tree,old));
    CHECK(!view->captured && !f.levels[1]->items && toggle.observer_count==1);
    CHECK(!im_menu_flyout_tick(&f,root_popup,3000) && f.depth==1);
    im_menu_flyout_close(&f);
    CHECK(!toggle.observer_count);
    im_command_destroy(&toggle);
    f.bindings=NULL; f.binding_count=0;
    f.source=&items[2]; f.count=1;
    f.options.pointer_open=true;
    CHECK(im_menu_flyout_open(&f,anchor,3000));
    CHECK(tree.focused_peer!=view->rows[0].peer);
    im_menu_flyout_close(&f);
    f.options.pointer_open=false;
    CHECK(im_menu_flyout_open(&f,anchor,3000));
    CHECK(tree.focused_peer==view->rows[0].peer);
    im_menu_flyout_close(&f);
    f.options.touch=true;
    for (int part=0; part<=1; ++part) {
        CHECK(im_menu_flyout_open(&f,anchor,3000));
        im_rect b=f.levels[0]->bounds;
        im_rect region=part ? view->rows[0].secondary : view->rows[0].primary;
        im_input_event tap={.kind=IM_INPUT_POINTER_DOWN,.device=IM_DEVICE_TOUCH,.pointer_id=78,
            .dev_x=b.left+(region.left+region.right)/2,.dev_y=b.top+(region.top+region.bottom)/2};
        invoked=0;
        CHECK(im_menu_flyout_input(&f,&tap,IM_ONE) && view->captured);
        tap.kind=IM_INPUT_POINTER_UP;
        CHECK(im_menu_flyout_input(&f,&tap,IM_ONE) && !view->captured);
        CHECK(part ? (!invoked && f.depth==2) : (invoked==1 && !f.depth));
        im_menu_flyout_close(&f);
    }
    f.options.touch=false;
    im_menu_item malformed[]={{.label="Invalid\xff"},{.label="Loop",.kind=IM_MENU_SUBMENU,.count=1}};
    malformed[1].children=&malformed[1];
    for (size_t k=0; k<3; ++k) {
        f.source=k<2 ? &malformed[k] : NULL; f.count=k<2 ? 1 : 0;
        CHECK(!im_menu_flyout_open(&f,anchor,3100) && !f.depth && !manager.count);
        CHECK(!f.levels[0]->items && !f.levels[0]->rows && tree.focused_peer==root);
        f.source=top; f.count=3;
        CHECK(im_menu_flyout_open(&f,anchor,3200));
        old=view->rows[0].peer;
        CHECK(!im_menu_flyout_open(&f,anchor,3201) && f.depth==1 && tree.focused_peer==old);
        im_menu_flyout_close(&f);
    }
    im_menu_item long_list[12];
    for (size_t k=0; k<11; ++k) long_list[k]=leaf;
    long_list[11]=middle;
    f.source=long_list; f.count=12;
    im_rect work=f.work;
    f.work=(im_rect){0,D(32000),D(700),D(32767)};
    im_rect bottom={D(200),D(32760),D(200),D(32760)};
    for (size_t k=0; k<10; ++k) long_list[k].disabled=true;
    CHECK(im_menu_flyout_open(&f,bottom,3290));
    CHECK(view->focus==10 && view->offset>0 && tree.focused_peer==view->rows[10].peer);
    CHECK(im_peer_get_info(&tree,view->rows[10].peer,&info)==IM_PEER_OK &&
          !(info.state_flags&IM_PEER_STATE_OFFSCREEN));
    im_menu_flyout_close(&f);
    for (size_t k=0; k<10; ++k) long_list[k].disabled=false;
    CHECK(im_menu_flyout_open(&f,bottom,3300));
    view->offset=view->rows[0].bounds.bottom-view->layout.viewport.top-D(12);
    CHECK(im_menu_sync_peers(view,0,0)==IM_PEER_OK);
    CHECK(im_peer_get_info(&tree,view->rows[0].peer,&info)==IM_PEER_OK && (info.state_flags&IM_PEER_STATE_OFFSCREEN));
    CHECK(im_peer_get_info(&tree,view->rows[1].peer,&info)==IM_PEER_OK && info.bounds.top==view->layout.viewport.top+D(16));
    view->offset=0;
    CHECK(im_menu_sync_peers(view,f.levels[0]->bounds.left,f.levels[0]->bounds.top)==IM_PEER_OK);
    CHECK(im_peer_get_info(&tree,view->rows[11].peer,&info)==IM_PEER_OK && (info.state_flags&IM_PEER_STATE_OFFSCREEN));
    CHECK(im_peer_expand(&tree,view->rows[11].peer)==IM_PEER_OK && f.depth==2);
    CHECK(view->offset>0 && view->focus==11 && f.levels[1]->bounds.top>=f.levels[0]->bounds.top);
    CHECK(im_peer_get_info(&tree,view->rows[11].peer,&info)==IM_PEER_OK && !(info.state_flags&IM_PEER_STATE_OFFSCREEN));
    im_menu_flyout_close(&f);
    f.work=work;
    f.source=top; f.count=3;
    im_popup_manager_destroy(&manager);
    im_peer_tree_destroy(&tree);
    /* Fail each allocation during presenter, row and popup peer publication. */
    failed=0;
    for (size_t k=1; k<=128; ++k) {
        failures fault={0};
        im_allocator peers={fault_alloc,fault_resize,fault_release,&fault};
        CHECK(im_peer_tree_init(&tree,peers)==IM_PEER_OK);
        CHECK(im_peer_create(&tree,IM_PEER_NONE,&owner,&root)==IM_PEER_OK);
        CHECK(im_peer_set_focus(&tree,root)==IM_PEER_OK);
        im_popup_manager_init(&manager,o.alloc,1024*1024,&tree,root);
        fault.fail_at=fault.call+k;
        bool opened=im_menu_flyout_open(&f,anchor,3000);
        bool hit=fault.call>=fault.fail_at;
        fault.fail_at=0;
        if (opened) im_menu_flyout_close(&f);
        else ++failed;
        CHECK(!manager.count && !f.depth && !view->open && tree.focused_peer==root);
        CHECK(im_peer_get_info(&tree,root,&info)==IM_PEER_OK && !info.child_count);
        CHECK(im_menu_flyout_open(&f,anchor,3100) && tree.focused_peer==view->rows[0].peer);
        im_menu_flyout_close(&f);
        im_popup_manager_destroy(&manager);
        im_peer_tree_destroy(&tree);
        CHECK(!fault.live);
        if (!hit) break;
    }
    CHECK(failed>=3);
    /* Replacement must preserve the first branch through every failed allocation. */
    im_menu_item shared={.kind=IM_MENU_TOGGLE,.label="Shared"};
    im_menu_item siblings[]={middle,middle};
    siblings[0].children=siblings[1].children=&shared;
    CHECK(im_command_init_standard(&toggle,o.alloc,IM_STD_CMD_OPEN));
    im_command_set_handlers(&toggle,execute,&runs,NULL,NULL);
    binding=(im_menu_binding){.item=&shared,.command=&toggle,.parameter=&runs};
    f.bindings=&binding; f.binding_count=1;
    f.source=siblings; f.count=2;
    failed=0;
    for (size_t k=1; k<=128; ++k) {
        failures fault={0};
        im_allocator alloc={fault_alloc,fault_resize,fault_release,&fault};
        f.options.alloc=alloc;
        CHECK(im_peer_tree_init(&tree,alloc)==IM_PEER_OK);
        CHECK(im_peer_create(&tree,IM_PEER_NONE,&owner,&root)==IM_PEER_OK);
        CHECK(im_peer_set_focus(&tree,root)==IM_PEER_OK);
        im_popup_manager_init(&manager,alloc,1024*1024,&tree,root);
        CHECK(im_menu_flyout_open(&f,anchor,3500));
        CHECK(im_peer_expand(&tree,view->rows[0].peer)==IM_PEER_OK);
        im_popup_id original=f.levels[1]->popup;
        old=tree.focused_peer;
        fault.fail_at=fault.call+k;
        bool replaced=im_peer_expand(&tree,view->rows[1].peer)==IM_PEER_OK;
        bool hit=fault.call>=fault.fail_at;
        fault.fail_at=0;
        if (!replaced) {
            ++failed;
            CHECK(f.depth==2 && manager.count==2 && view->expanded==0 && f.levels[1]->popup==original);
            CHECK(tree.focused_peer==old && im_peer_is_alive(&tree,old));
            key=(im_input_event){.kind=IM_INPUT_KEY_DOWN,.key='O',.mods=IM_INPUT_MOD_CTRL};
            bool before=toggle.checked;
            CHECK(im_menu_flyout_input(&f,&key,IM_ONE) && toggle.checked!=before);
            CHECK(im_peer_expand(&tree,view->rows[1].peer)==IM_PEER_OK);
        }
        CHECK(f.depth==2 && view->expanded==1 && !im_peer_is_alive(&tree,old));
        CHECK(tree.focused_peer==f.levels[1]->menu.rows[0].peer);
        CHECK(im_peer_collapse(&tree,view->rows[1].peer)==IM_PEER_OK && tree.focused_peer==view->rows[1].peer);
        im_menu_flyout_close(&f);
        im_popup_manager_destroy(&manager);
        im_peer_tree_destroy(&tree);
        CHECK(!fault.live);
        if (!hit) break;
    }
    CHECK(failed>=3);
    im_command_destroy(&toggle);
    free(data);
    return 0;
}
