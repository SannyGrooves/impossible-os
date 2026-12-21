/* Impossible UI: the button, as WinUI's DefaultButtonStyle and AccentButtonStyle draw it. */
#pragma once
#include "draw.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Forward declaration of the portable UI node defined in ui/tree.h. */
struct im_node;

/* The button's style and the state it is drawn in. */
typedef enum im_button_style { IM_BUTTON, IM_BUTTON_ACCENT, IM_BUTTON_SUBTLE } im_button_style;
typedef enum im_button_state { IM_REST, IM_HOVER, IM_PRESSED, IM_DISABLED } im_button_state;

/* Paint the two-state CheckBox indicator in device coordinates at the leading edge of bounds.
   Returns false for invalid input or if the checkmark cannot be drawn. */
bool im_draw_check_box(im_surface *surface, im_rect bounds, im_button_state state,
    bool checked, bool rtl, im_allocator alloc);

/* Compute the scaled fill rectangle, fill radii, border radii, and rounded border thickness for a button. */
void im_button_geometry(const im_surface *surface, im_rect bounds, bool under_border,
    im_rect *fill_rect, im_radii *fill_radii, im_radii *stroke_radii, im_fixed *thickness);

/* Compute button geometry honouring node's subtree theme and ControlCornerRadius / ButtonBorderThemeThickness overrides. */
void im_button_geometry_for_node(const im_surface *surface, const struct im_node *node, const im_palette *window_palette,
    im_rect bounds, bool under_border, im_rect *fill_rect, im_radii *fill_radii, im_radii *stroke_radii, im_fixed *thickness);

/* Compute the four rounded per-edge border thicknesses [left, top, right, bottom] for a button node. */
void im_button_border_edges_for_node(const im_surface *surface, const struct im_node *node, const im_palette *window_palette,
    im_fixed out_edges[4]);

/* Draws the button's ground and border, without text. */
void im_draw_button(im_surface *surface, im_rect bounds, im_button_style style, im_button_state state);

/* Draws the button honouring node's effective subtree theme, palette slots, and named resource overrides. */
void im_draw_button_for_node(im_surface *surface, const struct im_node *node, const im_palette *window_palette,
    im_rect bounds, im_button_style style, im_button_state state);

#ifdef __cplusplus
}
#endif
