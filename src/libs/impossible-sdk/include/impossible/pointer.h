/* Impossible SDK: Windows touch, pen, and high-resolution wheel pointer service. Tier 1. */
#pragma once
#include <impossible/window.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Portable snapshot of a Windows pointer contact populated by GetPointer* or a test fake. */
typedef struct im_win_pointer_sample {
    im_pointer_kind kind;
    uint32_t pointer_id;
    int32_t screen_x;
    int32_t screen_y;
    uint32_t timestamp_ms;
    uint32_t valid_mask;   /* IM_POINTER_HAS_* */
    uint32_t pressure;     /* 0..1024 */
    int32_t tilt_x;        /* -90..90 */
    int32_t tilt_y;        /* -90..90 */
    uint32_t pen_flags;    /* IM_PEN_FLAG_* */
    bool canceled;         /* true when POINTER_FLAG_CANCELED is set */
    bool in_contact;       /* true when contact is touching the surface */
} im_win_pointer_sample;

/* Injectable pointer-query operations seam (NULL installs the real Windows Tier 1 implementation). */
typedef struct im_win_pointer_ops {
    bool (*query_pointer)(IM_CONTEXT void *user, uint32_t pointer_id, im_win_pointer_sample *out_sample);
    bool (*screen_to_client)(IM_CONTEXT void *user, IM_CONTEXT void *hwnd, int32_t *x, int32_t *y);
    uint32_t (*now_ms)(IM_CONTEXT void *user);
    IM_CONTEXT void *user;
} im_win_pointer_ops;

/* Install or clear (NULL) the thread-wide pointer query test seam. */
void im_win_set_pointer_ops(const im_win_pointer_ops *ops);

/* Decode one Windows pointer or wheel message (WM_POINTERDOWN/UPDATE/UP/LEAVE/CAPTURECHANGED/WHEEL/HWHEEL,
   WM_MOUSEWHEEL, WM_MOUSEHWHEEL) into an im_event. Returns true when out_event is populated and should
   be dispatched (caller returns 0 from WndProc to suppress duplicate mouse synthesis for WM_POINTER*).
   For WM_POINTERLEAVE (0x024A): canceled emits IM_TOUCH_CANCEL; in-contact suppresses leave; hovering pen
   emits IM_POINTER_LEAVE (IM_POINTER_KIND_PEN, falling back to lParam client coordinates and zero
   pointer_valid_mask if GetPointerType identifies a pen whose detail queries fail); touch termination,
   mouse-originated leave, and failed device identification return false so mouse leave remains owned
   exclusively by TrackMouseEvent / WM_MOUSELEAVE. */
bool im_win_pointer_decode_message(IM_CONTEXT void *hwnd, uint32_t message, uintptr_t wparam, intptr_t lparam,
                                   uint32_t mods, im_event *out_event);

#ifdef __cplusplus
}
#endif
