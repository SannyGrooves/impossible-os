import json
import os
import pathlib
import shutil
import sys
import tempfile
import unittest

_ROOT = pathlib.Path(__file__).resolve().parent.parent
if str(_ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(_ROOT / "tools"))
import private_desktop


def _ui_sources(root: pathlib.Path) -> list[str]:
    manifest = json.loads((root / "ui" / "sources.json").read_text(encoding="utf-8"))
    srcs = [str(root / "ui" / s) for s in manifest["portable"]]
    for u in ("unicode.c", "unicode_data.c"):
        up = root / "parts" / "unicode" / u
        if up.is_file():
            srcs.append(str(up))
    return srcs


def _compile_args(cc: str, root: pathlib.Path, srcs: list[str], drv: pathlib.Path, exe: pathlib.Path) -> list[str]:
    return [
        cc,
        "-I", str(root),
        "-I", str(root / "ui"),
        "-I", str(root / "parts" / "unicode"),
        *srcs,
        str(drv),
        "-o", str(exe),
    ]


class TestControlTitleBar(unittest.TestCase):
    def run_control(self, driver):
        root = pathlib.Path(__file__).resolve().parents[1]
        cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        self.assertIsNotNone(cc)
        with tempfile.TemporaryDirectory() as td:
            src = pathlib.Path(td) / "driver.c"
            exe = pathlib.Path(td) / ("driver.exe" if os.name == "nt" else "driver")
            src.write_text(driver, encoding="utf-8")
            rc = private_desktop.run(_compile_args(cc, root, _ui_sources(root), src, exe),
                                capture_output=True, text=True, timeout=90)
            self.assertEqual(rc.returncode, 0, rc.stdout + rc.stderr)
            result = private_desktop.run([str(exe), str(root / "fonts" / "selawk.ttf")], timeout=30, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_all_visual_groups_are_reachable(self):
        self.run_control(r"""
#include "states.h"
#include <string.h>
static int groups(void) {
    im_palette palette = {0};
    im_state_machine sm;
    im_states_init(&sm, IM_TEMPLATE_TITLE_BAR, &palette);
    if (sm.tmpl->group_count != 11) return 1;
    unsigned visited = 0;
    for (unsigned i = 0; i < sm.tmpl->group_count; ++i) {
        const im_template_group *g = &im_template_groups[sm.tmpl->group_start + i];
        for (unsigned j = 0; j < g->state_count; ++j) {
            const char *name = im_template_states[g->state_start + j].name;
            im_states_go_to(&sm, name, ++visited);
            const char *current = im_states_current(&sm, i);
            if (!current || strcmp(name, current)) return 10 + i;
        }
    }
    return visited == 30 ? 0 : 2;
}
#include "controls/title_bar.h"
#include "picture.h"
#include "controls/textbox.h"
#include <stdlib.h>
#include <stdio.h>
#define D(n) ((n)*IM_ONE)
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"check %d: %s\n",__LINE__,#x); return 1; } } while (0)
static void request(im_title_part part, void *ctx) { ((int *)ctx)[part]++; }
static void *allocate(void *ctx, size_t size) { (void)ctx; return malloc(size); }
static void *resize(void *ctx, void *p, size_t old, size_t size) { (void)ctx; (void)old; return realloc(p,size); }
static void release(void *ctx, void *p, size_t size) { (void)ctx; (void)size; free(p); }
static void destroy_focused(im_peer_tree *tree,const im_peer_event *event,void *ctx) {
    (void)tree;
    if (event->kind==IM_PEER_EVENT_FOCUS_CHANGED && event->peer!=IM_PEER_NONE)
        im_title_bar_destroy(ctx);
}
static void cancel_focus(im_peer_tree *tree,const im_peer_event *event,void *ctx) {
    (void)tree;
    if (event->kind==IM_PEER_EVENT_FOCUS_CHANGED && event->peer!=IM_PEER_NONE) {
        im_input_event lost={.kind=IM_INPUT_FOCUS_LOST};
        (void)im_title_bar_input(ctx,&lost,IM_ONE);
    }
}
static void close_bar(im_title_part part, void *ctx) { (void)part; im_title_bar_destroy(ctx); }
int main(int argc, char **argv) {
    CHECK(!strcmp(im_template_title_bar(), IM_TITLE_BAR_TEMPLATE_KEY));
    CHECK(!strcmp(im_template_title_bar(), im_templates[IM_TEMPLATE_TITLE_BAR].key));
    CHECK(!groups());
    im_title_bar b;
    im_title_bar_init(&b);
    int counts[2] = {0};
    b.request = request;
    b.ctx = counts;
    im_allocator a={allocate,resize,release,NULL};
    im_title_bar_options o = {.alloc=a,.width=D(800), .right_inset=D(140), .back=true, .pane=true,
                              .text_scale=100, .icon=IM_ICON_BACK, .name="Workspace"};
    CHECK(im_title_bar_update(&b,&o,0));
    CHECK(b.layout.height == D(32));
    o.width=D(210);
    CHECK(im_title_bar_update(&b,&o,0));
    CHECK(!b.buttons[0].is_enabled && !b.buttons[1].is_enabled);
    o.width=D(800);
    CHECK(im_title_bar_update(&b,&o,0));
    CHECK(b.layout.parts[IM_TITLE_BACK].left == D(2));
    o.left_inset = D(7);
    CHECK(im_title_bar_update(&b,&o,0) && b.layout.parts[IM_TITLE_BACK].left == D(9));
    o.left_inset = 0;
    CHECK(im_title_bar_update(&b,&o,0));
    CHECK(im_title_bar_hit(&b,D(660),0,IM_DEVICE_MOUSE)==IM_TITLE_NATIVE);
    CHECK(im_title_bar_hit(&b,D(659),0,IM_DEVICE_MOUSE)==IM_TITLE_DRAG);
    CHECK(im_title_bar_hit(&b,D(2),D(39),IM_DEVICE_TOUCH)==IM_TITLE_BACK);
    CHECK(im_title_bar_hit(&b,D(2),D(40),IM_DEVICE_TOUCH)==IM_TITLE_OUTSIDE);
    CHECK(im_title_bar_hit(&b,D(42),D(12),IM_DEVICE_MOUSE)==IM_TITLE_DRAG);
    CHECK(im_title_bar_hit(&b,D(104),D(16),IM_DEVICE_MOUSE)==IM_TITLE_ICON);
    im_input_event e = {.kind=IM_INPUT_KEY_DOWN,.key=IM_VK_TAB};
    CHECK(im_title_bar_input(&b,&e,IM_ONE) && b.focus==IM_TITLE_BACK && b.keyboard_focus);
    CHECK(im_title_bar_activate(&b) && counts[0]==1);
    e.mods=IM_INPUT_MOD_CTRL;
    CHECK(!im_title_bar_input(&b,&e,IM_ONE) && b.focus==IM_TITLE_BACK);
    e.mods=0;
    CHECK(im_title_bar_input(&b,&e,IM_ONE) && b.focus==IM_TITLE_PANE);
    e.mods = IM_INPUT_MOD_SHIFT;
    CHECK(im_title_bar_input(&b,&e,IM_ONE) && b.focus==IM_TITLE_BACK);
    e.key=IM_VK_SPACE; e.mods=IM_INPUT_MOD_ALT;
    CHECK(!im_title_bar_input(&b,&e,IM_ONE));
    e.key=IM_VK_LEFT;
    CHECK(im_title_bar_input(&b,&e,IM_ONE) && counts[0]==2);
    e.key=IM_VK_SPACE; e.mods=0;
    CHECK(im_title_bar_input(&b,&e,IM_ONE) && b.buttons[0].space_pressed);
    e=(im_input_event){.kind=IM_INPUT_POINTER_DOWN,.device=IM_DEVICE_MOUSE,.dev_x=D(56),.dev_y=D(10)};
    CHECK(im_title_bar_input(&b,&e,IM_ONE) && b.focus==IM_TITLE_PANE);
    CHECK(!b.keyboard_focus && !b.buttons[0].space_pressed && counts[0]==2);
    e.kind=IM_INPUT_POINTER_CANCEL;
    CHECK(im_title_bar_input(&b,&e,IM_ONE));
    e=(im_input_event){.kind=IM_INPUT_POINTER_DOWN,.device=IM_DEVICE_TOUCH,.dev_x=D(12),.dev_y=D(76)};
    e.pointer_id=1;
    CHECK(im_title_bar_input(&b,&e,D(2)));
    im_input_event stray={.kind=IM_INPUT_POINTER_MOVE,.device=IM_DEVICE_PEN,.pointer_id=2,
        .pointer_valid_mask=IM_POINTER_HAS_PEN_FLAGS,.pen_flags=IM_PEN_FLAG_BARREL};
    CHECK(!im_title_bar_input(&b,&stray,D(2)) && b.buttons[0].pointer_pressed);
    e.kind=IM_INPUT_POINTER_UP;
    CHECK(im_title_bar_input(&b,&e,D(2)) && counts[0]==3 && !b.keyboard_focus);
    e=(im_input_event){.kind=IM_INPUT_POINTER_DOWN,.device=IM_DEVICE_PEN,.dev_x=D(56),.dev_y=D(10),
        .pointer_valid_mask=IM_POINTER_HAS_PEN_FLAGS,.pen_flags=IM_PEN_FLAG_BARREL};
    CHECK(!im_title_bar_input(&b,&e,IM_ONE));
    e.pen_flags=0;
    CHECK(im_title_bar_input(&b,&e,IM_ONE));
    e.kind=IM_INPUT_FOCUS_LOST;
    im_title_bar_input(&b,&e,IM_ONE);
    e.kind=IM_INPUT_POINTER_UP;
    CHECK(!im_title_bar_input(&b,&e,IM_ONE) && !counts[1]);
    e.kind=IM_INPUT_POINTER_DOWN;
    CHECK(im_title_bar_input(&b,&e,IM_ONE));
    e.kind=IM_INPUT_POINTER_UP;
    CHECK(im_title_bar_input(&b,&e,IM_ONE) && counts[1]==1);
    im_title_bar second;
    im_title_bar_init(&second);
    int other[2]={0};
    second.request=request; second.ctx=other;
    CHECK(im_title_bar_update(&second,&o,1));
    for(int k=0;k<4;++k) {
        e.kind=IM_INPUT_POINTER_DOWN;
        CHECK(im_title_bar_input(&b,&e,IM_ONE));
        CHECK(im_title_bar_input(&second,&e,IM_ONE));
        if (k==3) {
            o.inactive=true;
            CHECK(im_title_bar_update(&b,&o,1));
            o.inactive=false;
            CHECK(im_title_bar_update(&b,&o,1));
        } else {
            e.kind=k==0 ? IM_INPUT_POINTER_CANCEL : k==1 ? IM_INPUT_DPI_CHANGED : IM_INPUT_FOCUS_LOST;
            (void)im_title_bar_input(&b,&e,IM_ONE);
        }
        e.kind=IM_INPUT_POINTER_UP;
        (void)im_title_bar_input(&b,&e,IM_ONE);
        CHECK(im_title_bar_input(&second,&e,IM_ONE));
        CHECK(other[1]==k+1 && counts[1]==1);
    }
    im_title_bar_destroy(&second);
    e.kind=IM_INPUT_POINTER_DOWN;
    CHECK(im_title_bar_input(&b,&e,IM_ONE));
    e.kind=IM_INPUT_POINTER_CANCEL;
    CHECK(im_title_bar_input(&b,&e,IM_ONE));
    o.content=(im_title_slot){true,D(200),D(32)};
    o.back_disabled=true;
    o.reduced_motion=true;
    o.palette.theme=IM_CONTRAST;
    CHECK(im_title_bar_update(&b,&o,1) && b.layout.height==D(48) && !b.layout.compact);
    CHECK(im_title_bar_hit(&b,D(10),D(10),IM_DEVICE_MOUSE)==IM_TITLE_DRAG);
    e.kind=IM_INPUT_POINTER_MOVE; e.timestamp_ms=10;
    CHECK(!im_title_bar_input(&b,&e,IM_ONE) && im_button_visual_state(&b.buttons[1])==IM_HOVER);
    CHECK(!im_engine_states_is_animating(&b.states,10) && !im_engine_states_is_animating(&b.buttons[1].sm,10));
    im_fixed standard_icon=b.layout.parts[IM_TITLE_ICON].left;
    o.density=1;
    CHECK(im_title_bar_update(&b,&o,11) && b.layout.height==D(48));
    CHECK(b.layout.parts[IM_TITLE_PANE].right-b.layout.parts[IM_TITLE_PANE].left==D(40));
    CHECK(b.layout.parts[IM_TITLE_ICON].left<standard_icon);
    o.density=2;
    CHECK(!im_title_bar_update(&b,&o,12));
    o.density=0;
    im_title_region nodes[] = {
        {{0,0,D(200),D(32)},-1,IM_TITLE_DRAGGABLE},
        {{0,0,D(100),D(32)},0,IM_TITLE_INHERIT,true}
    };
    im_fixed x=b.layout.parts[IM_TITLE_CONTENT].left+D(10);
    CHECK(im_title_bar_recompute(&b,nodes,2));
    CHECK(im_title_bar_hit(&b,x,D(16),IM_DEVICE_MOUSE)==IM_TITLE_DRAG);
    nodes[1].drag=IM_TITLE_INTERACTIVE;
    CHECK(im_title_bar_recompute(&b,nodes,2));
    CHECK(im_title_bar_hit(&b,x,D(16),IM_DEVICE_MOUSE)==IM_TITLE_CLIENT);
    nodes[1].hidden=true;
    CHECK(im_title_bar_hit(&b,x,D(16),IM_DEVICE_MOUSE)==IM_TITLE_CLIENT);
    o.auto_refresh=true; o.regions=nodes; o.region_count=2;
    CHECK(im_title_bar_update(&b,&o,1));
    CHECK(im_title_bar_hit(&b,x,D(16),IM_DEVICE_MOUSE)==IM_TITLE_DRAG);
    nodes[1].hidden=false;
    CHECK(im_title_bar_hit(&b,x,D(16),IM_DEVICE_MOUSE)==IM_TITLE_CLIENT);
    nodes[1].bounds.left=D(15);
    CHECK(im_title_bar_hit(&b,x,D(16),IM_DEVICE_MOUSE)==IM_TITLE_DRAG);
    nodes[1].bounds.left=0;
    o.regions=NULL; o.region_count=0;
    CHECK(im_title_bar_recompute(&b,NULL,0));
    CHECK(im_title_bar_hit(&b,x,D(16),IM_DEVICE_MOUSE)==IM_TITLE_DRAG);
    o.width=D(420);
    CHECK(im_title_bar_update(&b,&o,2) && b.layout.compact);
    o.width=D(800); o.flow_rtl=true; o.right_inset=0; o.left_inset=D(140);
    CHECK(im_title_bar_update(&b,&o,3) && !b.layout.compact);
    CHECK(b.layout.parts[IM_TITLE_BACK].right==D(798));
    o.width=-1;
    CHECK(!im_title_bar_update(&b,&o,4) && b.options.width==D(800));
    im_peer_tree tree;
    CHECK(im_peer_tree_init(&tree,a)==IM_PEER_OK);
    im_title_bar late;
    im_title_bar_init(&late);
    im_title_bar_options early={.width=D(500),.text_scale=100,.back=true};
    CHECK(im_title_bar_update(&late,&early,0) && im_title_bar_focus(&late,IM_TITLE_BACK,1));
    uint64_t destroy_token;
    CHECK(im_peer_add_listener(&tree,destroy_focused,&late,&destroy_token)==IM_PEER_OK);
    im_peer_id published=IM_PEER_NONE;
    CHECK(im_title_bar_create_peer(&late,&tree,IM_PEER_NONE,&published)==IM_PEER_OK);
    CHECK(published!=IM_PEER_NONE && !im_peer_is_alive(&tree,published));
    CHECK(im_peer_remove_listener(&tree,destroy_token)==IM_PEER_OK);
    im_peer_id id;
    CHECK(im_title_bar_create_peer(&b,&tree,IM_PEER_NONE,&id)==IM_PEER_OK);
    im_peer_info info;
    CHECK(im_peer_get_info(&tree,id,&info)==IM_PEER_OK && info.role==IM_ROLE_TITLEBAR);
    CHECK(!strcmp(info.inventory_id,IM_TITLE_BAR_INVENTORY_ID) && info.child_count==3);
    CHECK(!strcmp(im_title_bar_tooltip(&b, IM_TITLE_BACK),"Go back"));
    CHECK(!strcmp(im_title_bar_tooltip(&b, IM_TITLE_PANE),"Toggle navigation"));
    CHECK(im_title_bar_tooltip(&b, IM_TITLE_ICON)==NULL);
    CHECK(tree.focused_peer==b.buttons[1].peer_id);
    im_peer_id original_pane=b.buttons[1].peer_id;
    o.width=D(800); o.back=false;
    CHECK(im_title_bar_update(&b,&o,3) && tree.focused_peer==b.buttons[1].peer_id);
    o.back=true;
    CHECK(im_title_bar_update(&b,&o,4));
    im_peer_id children[5];
    uint32_t child_count=0;
    CHECK(im_peer_get_children(&tree,id,children,5,&child_count)==IM_PEER_OK && child_count==3);
    CHECK(children[0]==b.buttons[0].peer_id && children[1]==original_pane && original_pane==b.buttons[1].peer_id);
    CHECK(tree.focused_peer==b.buttons[1].peer_id);
    e=(im_input_event){.kind=IM_INPUT_FOCUS_LOST};
    CHECK(!im_title_bar_input(&b,&e,IM_ONE) && tree.focused_peer==IM_PEER_NONE);
    e=(im_input_event){.kind=IM_INPUT_KEY_DOWN,.key=IM_VK_TAB};
    CHECK(im_title_bar_input(&b,&e,IM_ONE) && tree.focused_peer==b.buttons[1].peer_id);
    CHECK(!im_title_bar_input(&b,&e,IM_ONE) && tree.focused_peer==IM_PEER_NONE);
    uint64_t listener;
    CHECK(im_peer_add_listener(&tree,cancel_focus,&b,&listener)==IM_PEER_OK);
    e=(im_input_event){.kind=IM_INPUT_POINTER_DOWN,.device=IM_DEVICE_MOUSE,.dev_x=D(740),.dev_y=D(10)};
    CHECK(im_title_bar_input(&b,&e,IM_ONE));
    CHECK(!b.buttons[1].pointer_pressed && b.focus==IM_TITLE_OUTSIDE);
    e.kind=IM_INPUT_POINTER_UP;
    CHECK(!im_title_bar_input(&b,&e,IM_ONE) && counts[1]==1);
    CHECK(im_peer_remove_listener(&tree,listener)==IM_PEER_OK);
    CHECK(im_peer_invoke(&tree,b.buttons[0].peer_id)==IM_PEER_ERR_DISABLED);
    CHECK(im_peer_invoke(&tree,b.buttons[1].peer_id)==IM_PEER_OK && counts[1]==2);
    o.pane=false; o.width=D(800); o.name="New caption";
    CHECK(im_title_bar_update(&b,&o,4));
    char name[40]; size_t len;
    CHECK(im_peer_compute_name(&tree,id,name,sizeof(name),&len)==IM_PEER_OK && !strcmp(name,o.name));
    CHECK(im_peer_get_info(&tree,id,&info)==IM_PEER_OK && info.child_count==2);
    o.pane=true; o.name=NULL;
    CHECK(argc == 2);
    FILE *file = fopen(argv[1],"rb");
    CHECK(file && !fseek(file,0,SEEK_END));
    long bytes = ftell(file);
    CHECK(bytes > 0 && !fseek(file,0,SEEK_SET));
    unsigned char *data = malloc((size_t)bytes);
    CHECK(data && fread(data,1,(size_t)bytes,file)==(size_t)bytes);
    fclose(file);
    im_font font;
    CHECK(im_font_init(&font,data,(size_t)bytes));
    o.width=D(800); o.title="Calculator"; o.subtitle="Standard"; o.flow_rtl=false;
    o.left_inset=0; o.right_inset=D(140); o.alloc=a; o.palette.theme=IM_LIGHT;
    o.caption.font=&font; o.caption.font_size=im_type_ramp(IM_TYPE_CAPTION)->font_size;
    o.caption.line_height=im_type_ramp(IM_TYPE_CAPTION)->line_height;
    CHECK(im_title_bar_update(&b,&o,5));
    CHECK(im_peer_compute_name(&tree,id,name,sizeof(name),&len)==IM_PEER_OK && !strcmp(name,o.title));
    CHECK(im_peer_get_children(&tree,id,children,5,&child_count)==IM_PEER_OK && child_count==5);
    CHECK(children[0]==b.buttons[0].peer_id && children[1]==b.buttons[1].peer_id);
    CHECK(im_peer_get_info(&tree,children[2],&info)==IM_PEER_OK && info.role==IM_ROLE_IMAGE);
    for (int i=3; i<=4; ++i) {
        CHECK(im_peer_get_info(&tree,children[i],&info)==IM_PEER_OK && info.role==IM_ROLE_TEXT);
        CHECK(!strcmp(info.automation_id,i==3 ? "PART_TitleText" : "PART_SubtitleText"));
        CHECK(im_peer_text_get_document(&tree,children[i],name,sizeof(name),&len)==IM_PEER_OK);
        CHECK(!strcmp(name,i==3 ? o.title : o.subtitle));
        CHECK(info.bounds.left==b.layout.parts[i==3 ? IM_TITLE_TEXT : IM_TITLE_SUBTITLE].left);
    }
    CHECK(im_peer_move_after(&tree,id,IM_PEER_NONE)==IM_PEER_ERR_INVALID);
    CHECK(im_peer_move_after(&tree,children[2],id)==IM_PEER_ERR_INVALID);
    CHECK(im_peer_move_after(&tree,children[2],children[2])==IM_PEER_ERR_INVALID);
    CHECK(im_peer_move_after(&tree,children[2],children[4])==IM_PEER_OK);
    CHECK(im_peer_get_info(&tree,children[4],&info)==IM_PEER_OK && info.next_sibling==children[2]);
    CHECK(im_peer_move_after(&tree,children[2],children[1])==IM_PEER_OK);
    CHECK(im_peer_get_info(&tree,children[2],&info)==IM_PEER_OK && info.next_sibling==children[3]);
    im_peer_id original_title=children[3];
    o.title="Renamed";
    CHECK(im_title_bar_update(&b,&o,5));
    CHECK(im_peer_text_get_document(&tree,original_title,name,sizeof(name),&len)==IM_PEER_OK && !strcmp(name,o.title));
    o.title="Calculator";
    CHECK(im_title_bar_update(&b,&o,5));
    im_rect label=b.layout.parts[IM_TITLE_TEXT];
    CHECK(label.bottom-label.top==o.caption.line_height && label.top+label.bottom==b.layout.height);
    o.caption.line_height=0;
    CHECK(im_title_bar_update(&b,&o,5));
    label=b.layout.parts[IM_TITLE_TEXT];
    /* The WinUI Selawik 12 DIP caption line measures 14.4 DIPs. */
    CHECK(abs(label.bottom-label.top-D(144)/10)<IM_ONE/100);
    CHECK(b.layout.parts[IM_TITLE_SUBTITLE].left==((label.right+IM_ONE-1)/IM_ONE+8)*IM_ONE);
    o.caption.line_height=im_type_ramp(IM_TYPE_CAPTION)->line_height;
    CHECK(im_title_bar_update(&b,&o,5));
    im_fixed normal=b.layout.parts[IM_TITLE_TEXT].right;
    CHECK(normal>b.layout.parts[IM_TITLE_TEXT].left);
    im_fixed previous=normal;
    for(unsigned scale=150;scale<=300;scale+=50) {
        o.text_scale=scale;
        o.width=D(1400);
        CHECK(im_title_bar_update(&b,&o,6));
        CHECK(b.layout.parts[IM_TITLE_TEXT].right>previous);
        CHECK(b.layout.height >= (int64_t)o.caption.line_height*scale/100);
        previous=b.layout.parts[IM_TITLE_TEXT].right;
    }
    o.width=D(800);
    o.text_scale=150;
    CHECK(im_title_bar_update(&b,&o,6) && b.layout.parts[IM_TITLE_TEXT].right>normal);
    o.width=D(420);
    CHECK(im_title_bar_update(&b,&o,7) && b.layout.compact && !b.layout.parts[IM_TITLE_TEXT].right);
    CHECK(!im_peer_is_alive(&tree,original_title));
    o.width=D(800);
    CHECK(im_title_bar_update(&b,&o,8) && !b.layout.compact && b.layout.parts[IM_TITLE_SUBTITLE].right);
    im_fixed scales[]={D(1),D(1)+IM_ONE/2,D(2),D(3)};
    o.back_disabled=false;
    CHECK(im_title_bar_update(&b,&o,8));
    o.fullscreen=true;
    CHECK(im_title_bar_update(&b,&o,8) && !b.layout.height && !b.layout.parts[IM_TITLE_CONTENT].right);
    CHECK(im_peer_get_info(&tree,id,&info)==IM_PEER_OK && !info.child_count && (info.state_flags&IM_PEER_STATE_OFFSCREEN));
    o.fullscreen=false;
    o.content.present=false; o.tablet=true;
    CHECK(im_title_bar_update(&b,&o,8) && b.layout.height==D(48));
    o.tablet=false;
    CHECK(im_title_bar_update(&b,&o,8) && b.layout.height==D(32));
    /* HeightGroup depends on slots and tablet mode even when larger text
       makes a plain caption exactly as tall as the expanded template. */
    im_state_machine height_state;
    o.text_scale=300;
    o.caption.line_height=D(16);
    CHECK(im_title_bar_update(&b,&o,8) && b.layout.height==D(48));
    memcpy(&height_state,b.states.opaque,sizeof(height_state));
    CHECK(!strcmp(im_states_current(&height_state,8),"CompactHeight"));
    o.tablet=true;
    o.caption.line_height=D(20);
    CHECK(im_title_bar_update(&b,&o,8) && b.layout.height==D(60));
    memcpy(&height_state,b.states.opaque,sizeof(height_state));
    CHECK(!strcmp(im_states_current(&height_state,8),"ExpandedHeight"));
    o.tablet=false;
    o.text_scale=150;
    o.caption.line_height=im_type_ramp(IM_TYPE_CAPTION)->line_height;
    o.left=(im_title_slot){true,D(64),D(32)};
    CHECK(im_title_bar_update(&b,&o,8) && b.layout.height==D(48));
    o.left.present=false; o.right=o.left; o.right.present=true;
    CHECK(im_title_bar_update(&b,&o,8) && b.layout.height==D(48));
    o.right.present=false; o.content.present=true;
    CHECK(im_title_bar_update(&b,&o,8));
    for(int i=0;i<4;++i) {
        int w=800*scales[i]/IM_ONE, h=48*scales[i]/IM_ONE;
        im_surface surface={.width=w,.stride=w,.height=h,.pixels=calloc((size_t)w*h,4),.scale=scales[i]};
        CHECK(surface.pixels);
        for (int k=0;k<w*h;++k) surface.pixels[k]=0xf3f3f3u;
        CHECK(im_title_bar_draw(&b,&surface));
        int marked=0;
        for (int y=0;y<h;++y) for (int j=0;j<w;++j) {
            if (surface.pixels[y*w+j]!=0xf3f3f3u) {
                CHECK(j<660*scales[i]/IM_ONE);
                if (j>=140*scales[i]/IM_ONE) marked++;
            }
        }
        CHECK(marked>0 && surface.pixels[0]==0xf3f3f3u);
        for(int part=0;part<=IM_TITLE_ICON;++part) {
            if (part==IM_TITLE_LEFT) continue;
            im_rect r=b.layout.parts[part];
            int ink=0;
            for(int y=r.top/IM_ONE*scales[i]/IM_ONE;y<r.bottom/IM_ONE*scales[i]/IM_ONE;++y)
                for(int j=r.left/IM_ONE*scales[i]/IM_ONE;j<r.right/IM_ONE*scales[i]/IM_ONE;++j)
                    if (surface.pixels[y*w+j]!=0xf3f3f3u) ++ink;
            CHECK(ink>8);
        }
        if (!i) {
            uint32_t *plain=malloc((size_t)w*h*4);
            CHECK(plain);
            memcpy(plain,surface.pixels,(size_t)w*h*4);
            im_input_event tab={.kind=IM_INPUT_KEY_DOWN,.key=IM_VK_TAB};
            CHECK(im_title_bar_input(&b,&tab,IM_ONE) && b.focus==IM_TITLE_BACK);
            im_surface expected=surface;
            expected.palette=o.palette;
            expected.pixels=plain;
            CHECK(im_engine_input_draw_button_focus(&expected,b.layout.parts[IM_TITLE_BACK]));
            CHECK(memcmp(plain,surface.pixels,(size_t)w*h*4));
            for (int k=0;k<w*h;++k) surface.pixels[k]=0xf3f3f3u;
            CHECK(im_title_bar_draw(&b,&surface) && !memcmp(plain,surface.pixels,(size_t)w*h*4));
            im_input_event leave={.kind=IM_INPUT_FOCUS_LOST};
            im_title_bar_input(&b,&leave,IM_ONE);
            im_title_bar_options icon_only={.width=D(800),.text_scale=100,.alloc=a,.icon=IM_ICON_BACK,.inactive=true};
            for (int theme=IM_DARK;theme<=IM_CONTRAST;++theme) {
                icon_only.palette.theme=(im_theme)theme;
                icon_only.palette.slot[IM_SLOT_COLOR_WINDOW_TEXT]=0xffffffffu;
                icon_only.palette.slot[IM_SLOT_COLOR_BUTTON_TEXT]=0xffffffffu;
                expected.palette=icon_only.palette;
                CHECK(im_title_bar_update(&b,&icon_only,9));
                for (int k=0;k<w*h;++k) plain[k]=surface.pixels[k]=0xff777777u;
                im_rect icon=b.layout.parts[IM_TITLE_ICON];
                uint32_t ink=im_brush_over(&expected.palette,IM_BRUSH_TitleBarForegroundBrush,0,icon.bottom,IM_ONE);
                im_fixed alpha=im_value(&expected.palette,IM_VALUE_TitleBarDeactivatedOpacity)[0];
                CHECK((ink>>24)>0 && alpha==IM_ONE/2);
                CHECK(im_icon_draw_ex(&expected,a,IM_ICON_BACK,IM_ICON_REGULAR,icon,ink,ink,NULL,NULL,alpha,IM_ONE,false,false));
                CHECK(im_title_bar_draw(&b,&surface) && !memcmp(plain,surface.pixels,(size_t)w*h*4));
            }
            free(plain);
            CHECK(im_title_bar_update(&b,&o,10));
            for (int k=0;k<w*h;++k) surface.pixels[k]=0xf3f3f3u;
            CHECK(im_title_bar_draw(&b,&surface));
        }
        im_title_bar compact;
        im_title_bar_init(&compact);
        uint32_t image[64*64];
        for(int j=0;j<64*64;++j) image[j]=j%64<32 ? 0xffff0000u : 0xff0000ffu;
        im_picture brand={image,64,64,64};
        im_title_bar_options app={.width=D(800),.text_scale=100,.alloc=a,.caption=o.caption,
                                  .left_inset=D(2),.title="Puzzle",.icon_picture=&brand};
        for (int inactive=0;inactive<2;++inactive) {
            app.inactive=inactive;
            CHECK(im_title_bar_update(&compact,&app,0) && compact.layout.height==D(32));
            im_rect slot=compact.layout.parts[IM_TITLE_ICON];
            CHECK(slot.left==D(16) && slot.right==D(32) && slot.top==D(8) && slot.bottom==D(24));
            CHECK(compact.layout.parts[IM_TITLE_TEXT].left==D(48));
            CHECK(im_title_bar_hit(&compact,D(24),D(16),IM_DEVICE_MOUSE)==IM_TITLE_ICON);
            memset(surface.pixels,0,(size_t)w*h*4);
            CHECK(im_title_bar_draw(&compact,&surface));
            int line=16*scales[i]/IM_ONE*w;
            CHECK((surface.pixels[line+20*scales[i]/IM_ONE]&0xffffff)==(inactive ? 0x800000 : 0xff0000));
            CHECK((surface.pixels[line+28*scales[i]/IM_ONE]&0xffffff)==(inactive ? 0x80 : 0xff));
            CHECK(surface.pixels[line+32*scales[i]/IM_ONE]==0);
        }
        app.icon=IM_ICON_BACK;
        CHECK(!im_title_bar_update(&compact,&app,0));
        app.icon=IM_ICON_NONE;
        brand.stride_pixels=63;
        CHECK(!im_title_bar_update(&compact,&app,0));
        im_title_bar_destroy(&compact);
        for (int k=0;k<w*h;++k) surface.pixels[k]=0xf3f3f3u;
        im_button header;
        im_button_init(&header,IM_BUTTON,&o.palette);
        im_button_set_label(&header,&font,"Left",4);
        im_rect box={0,0,64*scales[i],32*scales[i]};
        im_button_draw(&header,&surface,box,a,0);
        int first=w,last=0;
        for(int y=5*scales[i]/IM_ONE;y<27*scales[i]/IM_ONE;++y)
            for(int j=3*scales[i]/IM_ONE;j<61*scales[i]/IM_ONE;++j)
                if ((surface.pixels[y*w+j]&255)<120) {
                    if (j<first) first=j;
                    if (j>last) last=j;
                }
        CHECK(first<last && abs(first+last-64*scales[i]/IM_ONE)<=5*scales[i]/IM_ONE);
        im_button_destroy(&header);
        im_textbox search;
        CHECK(im_textbox_init(&search,a,NULL,&o.palette));
        im_textbox_set_font(&search,&font,D(14));
        im_textbox_set_labels(&search,"Search",6,NULL,0);
        box.right=160*scales[i];
        for (int k=0;k<w*h;++k) surface.pixels[k]=0xf3f3f3u;
        im_textbox_draw(&search,&surface,box,0);
        int top=h, bottom=0;
        for (int y=4*scales[i]/IM_ONE;y<28*scales[i]/IM_ONE;++y)
            for(int j=10*scales[i]/IM_ONE;j<60*scales[i]/IM_ONE;++j)
                if ((surface.pixels[y*w+j]&255)<170) {
                    if(y<top) top=y;
                    if(y>bottom) bottom=y;
                }
        CHECK(top<bottom && abs(top+bottom+1-32*scales[i]/IM_ONE)<=2*scales[i]/IM_ONE);
        CHECK(im_textbox_set_text(&search,"X",1,0));
        im_textbox_set_focus(&search,true,1);
        im_textbox_draw(&search,&surface,box,500);
        int glyph=0;
        for (int y=9*scales[i]/IM_ONE;y<23*scales[i]/IM_ONE;++y)
            for(int j=136*scales[i]/IM_ONE;j<150*scales[i]/IM_ONE;++j)
                if ((surface.pixels[y*w+j]&255)<180) ++glyph;
        CHECK(glyph>5);
        im_textbox_destroy(&search);
        surface.pixels[0]=0xf3f3f3u;
        o.accent_title_bars=true;
        for(int slot=IM_SLOT_ACCENT;slot<=IM_SLOT_ACCENT_COLOR_DARK_3;++slot)
            o.palette.slot[slot]=0xff336699u;
        CHECK(im_title_bar_update(&b,&o,9) && im_title_bar_draw(&b,&surface));
        CHECK(surface.pixels[0]!=0xf3f3f3u);
        o.inactive=true;
        surface.pixels[0]=0xf3f3f3u;
        CHECK(im_title_bar_update(&b,&o,10) && im_title_bar_draw(&b,&surface));
        CHECK(surface.pixels[0]==0xf3f3f3u);
        o.inactive=false; o.accent_title_bars=false;
        CHECK(im_title_bar_update(&b,&o,11));
        free(surface.pixels);
    }
    o.width=D(200); o.right_inset=D(140);
    CHECK(im_title_bar_update(&b,&o,12));
    CHECK(!b.buttons[1].is_enabled && im_title_bar_tooltip(&b,IM_TITLE_PANE)==NULL);
    o.width=D(800);
    CHECK(im_title_bar_update(&b,&o,13));
    b.request=close_bar; b.ctx=&b; b.focus=IM_TITLE_PANE;
    CHECK(im_title_bar_activate(&b) && !im_peer_is_alive(&tree,id));
    im_peer_tree_destroy(&tree);
    free(data);
    return 0;
}
""")
