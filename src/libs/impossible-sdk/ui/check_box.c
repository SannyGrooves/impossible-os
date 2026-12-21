/* CheckBox indicator from controls/dev/CommonStyles/CheckBox_themeresources.xaml
   in pinned microsoft-ui-xaml (MIT, licenses/WinUI.txt). */
#include "button.h"
#include "icon.h"

static im_fixed scaled_value(const im_surface *s, enum im_value_id id) {
    return (im_fixed)(((int64_t)im_value(&s->palette, id)[0] * s->scale + IM_ONE / 2) / IM_ONE);
}

bool im_draw_check_box(im_surface *s, im_rect bounds, im_button_state state,
    bool checked, bool rtl, im_allocator alloc) {
    static const enum im_brush_id fill_checked[4] = {
        IM_BRUSH_CheckBoxCheckBackgroundFillChecked,
        IM_BRUSH_CheckBoxCheckBackgroundFillCheckedPointerOver,
        IM_BRUSH_CheckBoxCheckBackgroundFillCheckedPressed,
        IM_BRUSH_CheckBoxCheckBackgroundFillCheckedDisabled,
    };
    static const enum im_brush_id fill_unchecked[4] = {
        IM_BRUSH_CheckBoxCheckBackgroundFillUnchecked,
        IM_BRUSH_CheckBoxCheckBackgroundFillUncheckedPointerOver,
        IM_BRUSH_CheckBoxCheckBackgroundFillUncheckedPressed,
        IM_BRUSH_CheckBoxCheckBackgroundFillUncheckedDisabled,
    };
    static const enum im_brush_id stroke_checked[4] = {
        IM_BRUSH_CheckBoxCheckBackgroundStrokeChecked,
        IM_BRUSH_CheckBoxCheckBackgroundStrokeCheckedPointerOver,
        IM_BRUSH_CheckBoxCheckBackgroundStrokeCheckedPressed,
        IM_BRUSH_CheckBoxCheckBackgroundStrokeCheckedDisabled,
    };
    static const enum im_brush_id stroke_unchecked[4] = {
        IM_BRUSH_CheckBoxCheckBackgroundStrokeUnchecked,
        IM_BRUSH_CheckBoxCheckBackgroundStrokeUncheckedPointerOver,
        IM_BRUSH_CheckBoxCheckBackgroundStrokeUncheckedPressed,
        IM_BRUSH_CheckBoxCheckBackgroundStrokeUncheckedDisabled,
    };
    static const enum im_brush_id glyph[4] = {
        IM_BRUSH_CheckBoxCheckGlyphForegroundChecked,
        IM_BRUSH_CheckBoxCheckGlyphForegroundCheckedPointerOver,
        IM_BRUSH_CheckBoxCheckGlyphForegroundCheckedPressed,
        IM_BRUSH_CheckBoxCheckGlyphForegroundCheckedDisabled,
    };
    if (!s || (unsigned)state > IM_DISABLED || s->scale <= 0 || s->scale > INT32_MAX / 20) return false;
    im_fixed size = scaled_value(s, IM_VALUE_CheckBoxSize);
    im_fixed radius = scaled_value(s, IM_VALUE_ControlCornerRadius);
    im_fixed thickness = scaled_value(s, IM_VALUE_CheckBoxBorderThickness);
    int64_t x = rtl ? (int64_t)bounds.right - size : bounds.left;
    int64_t y = ((int64_t)bounds.top + bounds.bottom - size) / 2;
    if (x < INT32_MIN || x + size > INT32_MAX || y < INT32_MIN || y + size > INT32_MAX) return false;
    im_rect box = {(im_fixed)x, (im_fixed)y, (im_fixed)(x + size), (im_fixed)(y + size)};
    im_radii corners = {radius, radius, radius, radius};
    im_fill(s, box, corners, checked ? fill_checked[state] : fill_unchecked[state]);
    im_stroke(s, box, corners, thickness, checked ? stroke_checked[state] : stroke_unchecked[state]);
    if (!checked) return true;

    /* The template offsets the centred glyph down one DIP. */
    im_rect mark = im_inset(box, (size - scaled_value(s, IM_VALUE_CheckBoxGlyphSize)) / 2);
    mark.top += s->scale;
    mark.bottom += s->scale;
    uint32_t color = im_brush_over(&s->palette, glyph[state], 0, IM_ONE, s->scale);
    return im_icon_draw(s, alloc, IM_ICON_CHECKMARK, IM_ICON_REGULAR, mark, color, color, false);
}
