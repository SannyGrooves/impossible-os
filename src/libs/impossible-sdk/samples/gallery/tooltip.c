/* Gallery page for the ToolTip control (D05 T01 s14): Closed, Opened, Compact, and RTL states. */
#include "ui/controls/tooltip.h"

int gallery_page_tooltip(const im_palette *palette, im_surface *surface, const im_font *font, im_allocator alloc) {
    im_tooltip_service svc;
    im_tooltip_service_init(&svc);

    im_tooltip closed_tip;
    im_tooltip_init(&closed_tip, palette, &svc);
    im_tooltip_set_allocator(&closed_tip, alloc);
    closed_tip.owner_rect = (im_rect){20 * IM_ONE, 80 * IM_ONE, 140 * IM_ONE, 112 * IM_ONE};
    closed_tip.work_area = (im_rect){0, 0, 640 * IM_ONE, 480 * IM_ONE};
    im_tooltip_set_text(&closed_tip, font, "Closed tooltip", 14u);

    im_tooltip open_tip;
    im_tooltip_init(&open_tip, palette, &svc);
    im_tooltip_set_allocator(&open_tip, alloc);
    open_tip.owner_rect = (im_rect){20 * IM_ONE, 160 * IM_ONE, 140 * IM_ONE, 192 * IM_ONE};
    open_tip.work_area = (im_rect){0, 0, 640 * IM_ONE, 480 * IM_ONE};
    im_tooltip_set_text(&open_tip, font, "Opened tooltip preview", 22u);
    im_tooltip_on_owner_focus(&open_tip, true, 0u);
    if (surface) im_tooltip_paint(&open_tip, surface, 100u);

    im_tooltip compact_rtl_tip;
    im_tooltip_init(&compact_rtl_tip, palette, &svc);
    im_tooltip_set_allocator(&compact_rtl_tip, alloc);
    compact_rtl_tip.owner_rect = (im_rect){220 * IM_ONE, 160 * IM_ONE, 340 * IM_ONE, 192 * IM_ONE};
    compact_rtl_tip.work_area = (im_rect){0, 0, 640 * IM_ONE, 480 * IM_ONE};
    im_tooltip_set_density(&compact_rtl_tip, IM_DENSITY_COMPACT);
    im_tooltip_set_rtl(&compact_rtl_tip, true);
    im_tooltip_set_text(&compact_rtl_tip, font, "Compact RTL tooltip", 19u);
    im_tooltip_on_owner_focus(&compact_rtl_tip, true, 0u);
    if (surface) im_tooltip_paint(&compact_rtl_tip, surface, 100u);

    int open_count = (open_tip.is_open ? 1 : 0) + (compact_rtl_tip.is_open ? 1 : 0) + (closed_tip.is_open ? 0 : 1);
    im_tooltip_destroy(&compact_rtl_tip);
    im_tooltip_destroy(&open_tip);
    im_tooltip_destroy(&closed_tip);
    return (open_count == 3) ? 1 : 0;
}
