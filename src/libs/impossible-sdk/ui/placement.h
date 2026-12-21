/* Impossible UI: WinUI 13-mode flyout/pop-up placement with flipping, sliding, RTL and multi-monitor support. Portable. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "popup.h"

#ifdef __cplusplus
extern "C" {
#endif

/* WinUI FlyoutPlacementMode (all 13 directional/edge-aligned placements plus Auto). */
typedef enum im_placement_mode {
    IM_PLACE_TOP = 0,
    IM_PLACE_BOTTOM,
    IM_PLACE_LEFT,
    IM_PLACE_RIGHT,
    IM_PLACE_FULL,
    IM_PLACE_TOP_EDGE_ALIGNED_LEFT,
    IM_PLACE_TOP_EDGE_ALIGNED_RIGHT,
    IM_PLACE_BOTTOM_EDGE_ALIGNED_LEFT,
    IM_PLACE_BOTTOM_EDGE_ALIGNED_RIGHT,
    IM_PLACE_LEFT_EDGE_ALIGNED_TOP,
    IM_PLACE_LEFT_EDGE_ALIGNED_BOTTOM,
    IM_PLACE_RIGHT_EDGE_ALIGNED_TOP,
    IM_PLACE_RIGHT_EDGE_ALIGNED_BOTTOM,
    IM_PLACE_AUTO
} im_placement_mode;

/* Options controlling 13-mode WinUI flyout placement. */
typedef struct im_placement_options {
    im_placement_mode mode;
    int32_t offset_px;     /* gap between anchor and flyout on primary axis (e.g. 4 DIP scaled) */
    int32_t margin_px;     /* minimum edge margin inside work area */
    bool flow_rtl;         /* mirror left/right placements and alignments for RTL */
    bool allow_flip;       /* flip to opposite side when overflowing primary axis */
    bool allow_slide;      /* slide along perpendicular axis to stay inside work area */
} im_placement_options;

/* Result of a 13-mode placement calculation, including the actual resolved mode after any flip/RTL mirror. */
typedef struct im_placement_result {
    im_popup_rect rect;
    im_placement_mode actual_mode;
    int32_t monitor_index;
    int32_t dpi;
    bool flipped;
    bool slid;
} im_placement_result;

/* Compute WinUI 13-mode placement for a pop-up of size (width_dip, height_dip) relative to screen-pixel anchor
   across one or more monitors. Guarantees the returned rectangle lies wholly within the destination monitor's
   work area (respecting margin_px when the work area permits). */
bool im_placement_compute(im_popup_rect anchor, int32_t width_dip, int32_t height_dip,
                          const im_placement_options *opts,
                          const im_popup_monitor *monitors, int32_t monitor_count,
                          im_placement_result *out);

#ifdef __cplusplus
}
#endif
