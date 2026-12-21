/* Impossible UI: WinUI 13-mode flyout/pop-up placement with flipping, sliding, RTL and multi-monitor support. Portable. */
#include "placement.h"

static im_placement_mode mirror_rtl(im_placement_mode m) {
    switch (m) {
    case IM_PLACE_LEFT: return IM_PLACE_RIGHT;
    case IM_PLACE_RIGHT: return IM_PLACE_LEFT;
    case IM_PLACE_TOP_EDGE_ALIGNED_LEFT: return IM_PLACE_TOP_EDGE_ALIGNED_RIGHT;
    case IM_PLACE_TOP_EDGE_ALIGNED_RIGHT: return IM_PLACE_TOP_EDGE_ALIGNED_LEFT;
    case IM_PLACE_BOTTOM_EDGE_ALIGNED_LEFT: return IM_PLACE_BOTTOM_EDGE_ALIGNED_RIGHT;
    case IM_PLACE_BOTTOM_EDGE_ALIGNED_RIGHT: return IM_PLACE_BOTTOM_EDGE_ALIGNED_LEFT;
    case IM_PLACE_LEFT_EDGE_ALIGNED_TOP: return IM_PLACE_RIGHT_EDGE_ALIGNED_TOP;
    case IM_PLACE_LEFT_EDGE_ALIGNED_BOTTOM: return IM_PLACE_RIGHT_EDGE_ALIGNED_BOTTOM;
    case IM_PLACE_RIGHT_EDGE_ALIGNED_TOP: return IM_PLACE_LEFT_EDGE_ALIGNED_TOP;
    case IM_PLACE_RIGHT_EDGE_ALIGNED_BOTTOM: return IM_PLACE_LEFT_EDGE_ALIGNED_BOTTOM;
    default: return m;
    }
}

static im_placement_mode flip_mode(im_placement_mode m) {
    switch (m) {
    case IM_PLACE_TOP: return IM_PLACE_BOTTOM;
    case IM_PLACE_BOTTOM: return IM_PLACE_TOP;
    case IM_PLACE_LEFT: return IM_PLACE_RIGHT;
    case IM_PLACE_RIGHT: return IM_PLACE_LEFT;
    case IM_PLACE_TOP_EDGE_ALIGNED_LEFT: return IM_PLACE_BOTTOM_EDGE_ALIGNED_LEFT;
    case IM_PLACE_TOP_EDGE_ALIGNED_RIGHT: return IM_PLACE_BOTTOM_EDGE_ALIGNED_RIGHT;
    case IM_PLACE_BOTTOM_EDGE_ALIGNED_LEFT: return IM_PLACE_TOP_EDGE_ALIGNED_LEFT;
    case IM_PLACE_BOTTOM_EDGE_ALIGNED_RIGHT: return IM_PLACE_TOP_EDGE_ALIGNED_RIGHT;
    case IM_PLACE_LEFT_EDGE_ALIGNED_TOP: return IM_PLACE_RIGHT_EDGE_ALIGNED_TOP;
    case IM_PLACE_LEFT_EDGE_ALIGNED_BOTTOM: return IM_PLACE_RIGHT_EDGE_ALIGNED_BOTTOM;
    case IM_PLACE_RIGHT_EDGE_ALIGNED_TOP: return IM_PLACE_LEFT_EDGE_ALIGNED_TOP;
    case IM_PLACE_RIGHT_EDGE_ALIGNED_BOTTOM: return IM_PLACE_LEFT_EDGE_ALIGNED_BOTTOM;
    default: return m;
    }
}

static void place_raw(im_popup_rect a, int64_t w, int64_t h, int64_t off, im_placement_mode m,
                      im_popup_rect work, int64_t *ox, int64_t *oy) {
    int64_t acx = ((int64_t)a.left + (int64_t)a.right) / 2;
    int64_t acy = ((int64_t)a.top + (int64_t)a.bottom) / 2;
    switch (m) {
    case IM_PLACE_TOP:
        *ox = acx - w / 2;
        *oy = (int64_t)a.top - off - h;
        break;
    case IM_PLACE_BOTTOM:
        *ox = acx - w / 2;
        *oy = (int64_t)a.bottom + off;
        break;
    case IM_PLACE_LEFT:
        *ox = (int64_t)a.left - off - w;
        *oy = acy - h / 2;
        break;
    case IM_PLACE_RIGHT:
        *ox = (int64_t)a.right + off;
        *oy = acy - h / 2;
        break;
    case IM_PLACE_FULL:
        *ox = ((int64_t)work.left + (int64_t)work.right - w) / 2;
        *oy = ((int64_t)work.top + (int64_t)work.bottom - h) / 2;
        break;
    case IM_PLACE_TOP_EDGE_ALIGNED_LEFT:
        *ox = a.left;
        *oy = (int64_t)a.top - off - h;
        break;
    case IM_PLACE_TOP_EDGE_ALIGNED_RIGHT:
        *ox = (int64_t)a.right - w;
        *oy = (int64_t)a.top - off - h;
        break;
    case IM_PLACE_BOTTOM_EDGE_ALIGNED_LEFT:
        *ox = a.left;
        *oy = (int64_t)a.bottom + off;
        break;
    case IM_PLACE_BOTTOM_EDGE_ALIGNED_RIGHT:
        *ox = (int64_t)a.right - w;
        *oy = (int64_t)a.bottom + off;
        break;
    case IM_PLACE_LEFT_EDGE_ALIGNED_TOP:
        *ox = (int64_t)a.left - off - w;
        *oy = a.top;
        break;
    case IM_PLACE_LEFT_EDGE_ALIGNED_BOTTOM:
        *ox = (int64_t)a.left - off - w;
        *oy = (int64_t)a.bottom - h;
        break;
    case IM_PLACE_RIGHT_EDGE_ALIGNED_TOP:
        *ox = (int64_t)a.right + off;
        *oy = a.top;
        break;
    case IM_PLACE_RIGHT_EDGE_ALIGNED_BOTTOM:
        *ox = (int64_t)a.right + off;
        *oy = (int64_t)a.bottom - h;
        break;
    case IM_PLACE_AUTO:
    default:
        *ox = acx - w / 2;
        *oy = (int64_t)a.top - off - h;
        break;
    }
}

static bool fits_primary(im_placement_mode m, int64_t x, int64_t y, int64_t w, int64_t h,
                         int64_t wl, int64_t wt, int64_t wr, int64_t wb) {
    switch (m) {
    case IM_PLACE_TOP:
    case IM_PLACE_TOP_EDGE_ALIGNED_LEFT:
    case IM_PLACE_TOP_EDGE_ALIGNED_RIGHT:
        return y >= wt;
    case IM_PLACE_BOTTOM:
    case IM_PLACE_BOTTOM_EDGE_ALIGNED_LEFT:
    case IM_PLACE_BOTTOM_EDGE_ALIGNED_RIGHT:
        return y + h <= wb;
    case IM_PLACE_LEFT:
    case IM_PLACE_LEFT_EDGE_ALIGNED_TOP:
    case IM_PLACE_LEFT_EDGE_ALIGNED_BOTTOM:
        return x >= wl;
    case IM_PLACE_RIGHT:
    case IM_PLACE_RIGHT_EDGE_ALIGNED_TOP:
    case IM_PLACE_RIGHT_EDGE_ALIGNED_BOTTOM:
        return x + w <= wr;
    default:
        return true;
    }
}

bool im_placement_compute(im_popup_rect anchor, int32_t width_dip, int32_t height_dip,
                          const im_placement_options *opts,
                          const im_popup_monitor *monitors, int32_t monitor_count,
                          im_placement_result *out) {
    if (width_dip <= 0 || height_dip <= 0 || !monitors || monitor_count <= 0 || !out) {
        return false;
    }
    int32_t mi = im_popup_select_monitor(anchor, monitors, monitor_count);
    if (mi < 0) return false;

    im_popup_rect work = monitors[mi].work_area;
    int32_t dpi = monitors[mi].dpi > 0 ? monitors[mi].dpi : 96;
    int64_t work_w = (int64_t)work.right - (int64_t)work.left;
    int64_t work_h = (int64_t)work.bottom - (int64_t)work.top;
    if (work_w <= 0 || work_h <= 0) return false;

    im_placement_options eff;
    if (opts) {
        eff = *opts;
    } else {
        eff.mode = IM_PLACE_BOTTOM_EDGE_ALIGNED_LEFT;
        eff.offset_px = 0;
        eff.margin_px = 0;
        eff.flow_rtl = false;
        eff.allow_flip = true;
        eff.allow_slide = true;
    }
    if (eff.margin_px < 0) eff.margin_px = 0;
    if (eff.offset_px < 0) eff.offset_px = 0;

    int64_t margin = eff.margin_px;
    if (margin * 2 >= work_w) margin = 0;
    if (margin * 2 >= work_h) margin = 0;
    int64_t wl = (int64_t)work.left + margin;
    int64_t wt = (int64_t)work.top + margin;
    int64_t wr = (int64_t)work.right - margin;
    int64_t wb = (int64_t)work.bottom - margin;

    int64_t w = im_popup_scale_dip(width_dip, dpi);
    int64_t h = im_popup_scale_dip(height_dip, dpi);
    if (w > wr - wl) w = wr - wl;
    if (h > wb - wt) h = wb - wt;

    im_placement_mode mode = eff.mode;
    bool flipped = false;
    int64_t x = 0, y = 0;

    if (mode == IM_PLACE_AUTO) {
        /* WinUI Auto order: Top -> Bottom -> Left -> Right -> Full. */
        const im_placement_mode order[5] = {
            IM_PLACE_TOP, IM_PLACE_BOTTOM,
            eff.flow_rtl ? IM_PLACE_RIGHT : IM_PLACE_LEFT,
            eff.flow_rtl ? IM_PLACE_LEFT : IM_PLACE_RIGHT,
            IM_PLACE_FULL
        };
        mode = IM_PLACE_FULL;
        for (int i = 0; i < 5; i++) {
            int64_t cx = 0, cy = 0;
            place_raw(anchor, w, h, eff.offset_px, order[i], work, &cx, &cy);
            if (fits_primary(order[i], cx, cy, w, h, wl, wt, wr, wb)) {
                mode = order[i];
                x = cx;
                y = cy;
                flipped = (i > 0);
                break;
            }
        }
    } else {
        if (eff.flow_rtl) mode = mirror_rtl(mode);
        place_raw(anchor, w, h, eff.offset_px, mode, work, &x, &y);
        if (eff.allow_flip && mode != IM_PLACE_FULL && !fits_primary(mode, x, y, w, h, wl, wt, wr, wb)) {
            im_placement_mode alt = flip_mode(mode);
            int64_t ax = 0, ay = 0;
            place_raw(anchor, w, h, eff.offset_px, alt, work, &ax, &ay);
            if (fits_primary(alt, ax, ay, w, h, wl, wt, wr, wb)) {
                mode = alt;
                x = ax;
                y = ay;
                flipped = true;
            }
        }
    }

    int64_t pre_x = x, pre_y = y;
    /* Slide inside the destination work area when allow_slide is enabled (or Full mode). */
    if (eff.allow_slide || mode == IM_PLACE_FULL) {
        if (x + w > wr) x = wr - w;
        if (x < wl) x = wl;
        if (y + h > wb) y = wb - h;
        if (y < wt) y = wt;
    }

    out->rect.left = (int32_t)x;
    out->rect.top = (int32_t)y;
    out->rect.right = (int32_t)(x + w);
    out->rect.bottom = (int32_t)(y + h);
    out->actual_mode = mode;
    out->monitor_index = mi;
    out->dpi = dpi;
    out->flipped = flipped;
    out->slid = (x != pre_x || y != pre_y);
    return true;
}
