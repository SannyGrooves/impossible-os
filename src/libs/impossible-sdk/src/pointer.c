/* Impossible SDK: Windows touch, pen, and high-resolution wheel pointer receiver. Tier 1. */
#include <impossible/pointer.h>
#ifdef _WIN32
#include <windows.h>
#endif

#ifndef WM_MOUSEWHEEL
#define WM_MOUSEWHEEL            0x020Au
#define WM_MOUSEHWHEEL           0x020Eu
#endif

#ifndef WM_POINTERUPDATE
#define WM_POINTERUPDATE         0x0245u
#define WM_POINTERDOWN           0x0246u
#define WM_POINTERUP             0x0247u
#define WM_POINTERLEAVE          0x024Au
#define WM_POINTERCAPTURECHANGED 0x024Cu
#define WM_POINTERWHEEL          0x024Eu
#define WM_POINTERHWHEEL         0x024Fu
#endif

#ifndef POINTER_MESSAGE_FLAG_CANCELED
#define POINTER_MESSAGE_FLAG_CANCELED 0x8000u
#endif

#ifndef POINTER_MESSAGE_FLAG_INCONTACT
#define POINTER_MESSAGE_FLAG_INCONTACT 0x0004u
#endif

#ifndef POINTER_FLAG_CANCELED
#define POINTER_FLAG_CANCELED   0x00008000u
#define POINTER_FLAG_INCONTACT  0x00000004u
#endif

#ifndef PT_TOUCH
#define PT_POINTER  1
#define PT_TOUCH    2
#define PT_PEN      3
#define PT_MOUSE    4
#define PT_TOUCHPAD 5
#endif

#ifndef PEN_FLAG_BARREL
#define PEN_FLAG_BARREL   0x00000001u
#define PEN_FLAG_INVERTED 0x00000002u
#define PEN_FLAG_ERASER   0x00000004u
#endif

#ifndef PEN_MASK_PRESSURE
#define PEN_MASK_PRESSURE 0x00000001u
#define PEN_MASK_TILT_X   0x00000004u
#define PEN_MASK_TILT_Y   0x00000008u
#endif

#ifndef TOUCH_MASK_PRESSURE
#define TOUCH_MASK_PRESSURE 0x00000004u
#endif

static const im_win_pointer_ops *g_pointer_ops = NULL;

void im_win_set_pointer_ops(const im_win_pointer_ops *ops) {
    g_pointer_ops = ops;
}

static uint32_t pointer_now_ms(void) {
    if (g_pointer_ops && g_pointer_ops->now_ms) {
        return g_pointer_ops->now_ms(g_pointer_ops->user);
    }
#ifdef _WIN32
    LARGE_INTEGER freq, count;
    if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0) return 1u;
    if (!QueryPerformanceCounter(&count) || count.QuadPart < 0) return 1u;
    uint64_t c = (uint64_t)count.QuadPart;
    uint64_t f = (uint64_t)freq.QuadPart;
    uint32_t ms = (uint32_t)((c / f) * 1000ULL + ((c % f) * 1000ULL) / f);
    return ms ? ms : 1u;
#else
    return 1u;
#endif
}

static void pointer_screen_to_client(void *hwnd, int32_t *x, int32_t *y) {
    if (!x || !y) return;
    if (g_pointer_ops && g_pointer_ops->screen_to_client) {
        (void)g_pointer_ops->screen_to_client(g_pointer_ops->user, hwnd, x, y);
        return;
    }
#ifdef _WIN32
    if (hwnd) {
        POINT pt = { (LONG)*x, (LONG)*y };
        ScreenToClient((HWND)hwnd, &pt);
        *x = (int32_t)pt.x;
        *y = (int32_t)pt.y;
    }
#else
    (void)hwnd;
#endif
}

static bool query_windows_pointer(uint32_t pointer_id, im_win_pointer_sample *out) {
#ifdef _WIN32
    if (!out) return false;
    POINTER_INPUT_TYPE ptype = PT_POINTER;
    if (!GetPointerType((UINT32)pointer_id, &ptype)) {
        return false;
    }
    *out = (im_win_pointer_sample){ 0 };
    out->pointer_id = pointer_id;

    if (ptype == PT_PEN) {
        out->kind = IM_POINTER_KIND_PEN;
        POINTER_PEN_INFO ppi = { 0 };
        if (GetPointerPenInfo((UINT32)pointer_id, &ppi)) {
            out->screen_x = (int32_t)ppi.pointerInfo.ptPixelLocation.x;
            out->screen_y = (int32_t)ppi.pointerInfo.ptPixelLocation.y;
            out->timestamp_ms = (uint32_t)ppi.pointerInfo.dwTime;
            out->canceled = (ppi.pointerInfo.pointerFlags & POINTER_FLAG_CANCELED) != 0u;
            out->in_contact = (ppi.pointerInfo.pointerFlags & POINTER_FLAG_INCONTACT) != 0u;
            out->valid_mask |= IM_POINTER_HAS_PEN_FLAGS;
            if ((ppi.penFlags & PEN_FLAG_BARREL) != 0u) out->pen_flags |= IM_PEN_FLAG_BARREL;
            if ((ppi.penFlags & PEN_FLAG_INVERTED) != 0u) out->pen_flags |= IM_PEN_FLAG_INVERTED;
            if ((ppi.penFlags & PEN_FLAG_ERASER) != 0u) out->pen_flags |= IM_PEN_FLAG_ERASER;
            if (out->in_contact) out->pen_flags |= IM_PEN_FLAG_IN_CONTACT;
            if ((ppi.penMask & PEN_MASK_PRESSURE) != 0u) {
                uint32_t pr = (uint32_t)ppi.pressure;
                out->pressure = (pr > 1024u) ? 1024u : pr;
                out->valid_mask |= IM_POINTER_HAS_PRESSURE;
            }
            if ((ppi.penMask & PEN_MASK_TILT_X) != 0u) {
                int32_t tx = (int32_t)ppi.tiltX;
                if (tx < -90) tx = -90;
                if (tx > 90) tx = 90;
                out->tilt_x = tx;
                out->valid_mask |= IM_POINTER_HAS_TILT_X;
            }
            if ((ppi.penMask & PEN_MASK_TILT_Y) != 0u) {
                int32_t ty = (int32_t)ppi.tiltY;
                if (ty < -90) ty = -90;
                if (ty > 90) ty = 90;
                out->tilt_y = ty;
                out->valid_mask |= IM_POINTER_HAS_TILT_Y;
            }
            return true;
        }
        /* Pen info unavailable: degrade gracefully to base POINTER_INFO while preserving pen device kind. */
        POINTER_INFO pi = { 0 };
        if (GetPointerInfo((UINT32)pointer_id, &pi)) {
            out->screen_x = (int32_t)pi.ptPixelLocation.x;
            out->screen_y = (int32_t)pi.ptPixelLocation.y;
            out->timestamp_ms = (uint32_t)pi.dwTime;
            out->canceled = (pi.pointerFlags & POINTER_FLAG_CANCELED) != 0u;
            out->in_contact = (pi.pointerFlags & POINTER_FLAG_INCONTACT) != 0u;
            return true;
        }
        /* Neither pen info nor base pointer info succeeded: return false so caller falls back to lParam
           coordinates while keeping out->kind == IM_POINTER_KIND_PEN. */
        return false;
    }

    if (ptype == PT_TOUCH) {
        out->kind = IM_POINTER_KIND_TOUCH;
        POINTER_TOUCH_INFO pti = { 0 };
        if (GetPointerTouchInfo((UINT32)pointer_id, &pti)) {
            out->screen_x = (int32_t)pti.pointerInfo.ptPixelLocation.x;
            out->screen_y = (int32_t)pti.pointerInfo.ptPixelLocation.y;
            out->timestamp_ms = (uint32_t)pti.pointerInfo.dwTime;
            out->canceled = (pti.pointerInfo.pointerFlags & POINTER_FLAG_CANCELED) != 0u;
            out->in_contact = (pti.pointerInfo.pointerFlags & POINTER_FLAG_INCONTACT) != 0u;
            if ((pti.touchMask & TOUCH_MASK_PRESSURE) != 0u) {
                uint32_t pr = (uint32_t)pti.pressure;
                out->pressure = (pr > 1024u) ? 1024u : pr;
                out->valid_mask |= IM_POINTER_HAS_PRESSURE;
            }
            return true;
        }
    }

    POINTER_INFO pi = { 0 };
    if (GetPointerInfo((UINT32)pointer_id, &pi)) {
        out->kind = (ptype == PT_MOUSE || ptype == PT_TOUCHPAD) ? IM_POINTER_KIND_MOUSE : IM_POINTER_KIND_TOUCH;
        out->screen_x = (int32_t)pi.ptPixelLocation.x;
        out->screen_y = (int32_t)pi.ptPixelLocation.y;
        out->timestamp_ms = (uint32_t)pi.dwTime;
        out->canceled = (pi.pointerFlags & POINTER_FLAG_CANCELED) != 0u;
        out->in_contact = (pi.pointerFlags & POINTER_FLAG_INCONTACT) != 0u;
        return true;
    }
    return false;
#else
    (void)pointer_id;
    (void)out;
    return false;
#endif
}

static int16_t decode_s16_lo(intptr_t v) {
    return (int16_t)((uint32_t)v & 0xFFFFu);
}

static int16_t decode_s16_hi(intptr_t v) {
    return (int16_t)(((uint32_t)v >> 16) & 0xFFFFu);
}

bool im_win_pointer_decode_message(void *hwnd, uint32_t message, uintptr_t wparam, intptr_t lparam,
                                   uint32_t mods, im_event *out_event) {
    if (!out_event) return false;
    *out_event = (im_event){ 0 };

    if (message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL ||
        message == WM_POINTERWHEEL || message == WM_POINTERHWHEEL) {
        int32_t x = (int32_t)decode_s16_lo(lparam);
        int32_t y = (int32_t)decode_s16_hi(lparam);
        pointer_screen_to_client(hwnd, &x, &y);
        int32_t delta = (int32_t)(int16_t)(((uint32_t)wparam >> 16) & 0xFFFFu);
        bool horiz = (message == WM_MOUSEHWHEEL || message == WM_POINTERHWHEEL);
        int32_t abs_d = (delta < 0) ? -delta : delta;
        bool is_ptr_wheel = (message == WM_POINTERWHEEL || message == WM_POINTERHWHEEL);
        out_event->kind = IM_POINTER_WHEEL;
        out_event->x = (int)x;
        out_event->y = (int)y;
        out_event->dx = horiz ? (int)delta : 0;
        out_event->dy = horiz ? 0 : (int)delta;
        out_event->pointer_id = is_ptr_wheel ? (uint32_t)(wparam & 0xFFFFu) : 0u;
        out_event->pointer_kind = IM_POINTER_KIND_MOUSE;
        out_event->mods = mods;
        out_event->timestamp_ms = pointer_now_ms();
        out_event->wheel_is_precise = is_ptr_wheel || (abs_d > 0 && (abs_d % 120) != 0);
        return true;
    }

    if (message == WM_POINTERCAPTURECHANGED) {
        uint32_t pid = (uint32_t)(wparam & 0xFFFFu);
        im_win_pointer_sample sample = { .kind = IM_POINTER_KIND_TOUCH };
        bool have = (g_pointer_ops && g_pointer_ops->query_pointer)
                    ? g_pointer_ops->query_pointer(g_pointer_ops->user, pid, &sample)
                    : query_windows_pointer(pid, &sample);
        out_event->kind = IM_TOUCH_CANCEL;
        out_event->pointer_id = pid;
        out_event->pointer_kind = sample.kind;
        out_event->mods = mods;
        out_event->timestamp_ms = (have && sample.timestamp_ms != 0u) ? sample.timestamp_ms : pointer_now_ms();
        return true;
    }

    if (message == WM_POINTERLEAVE) {
        uint32_t pid = (uint32_t)(wparam & 0xFFFFu);
        uint32_t wflags = (uint32_t)((wparam >> 16) & 0xFFFFu);
        im_win_pointer_sample sample = { .kind = IM_POINTER_KIND_TOUCH };
        bool have = (g_pointer_ops && g_pointer_ops->query_pointer)
                    ? g_pointer_ops->query_pointer(g_pointer_ops->user, pid, &sample)
                    : query_windows_pointer(pid, &sample);
        bool canceled = ((wflags & POINTER_MESSAGE_FLAG_CANCELED) != 0u) || (have && sample.canceled);
        bool in_contact = ((wflags & POINTER_MESSAGE_FLAG_INCONTACT) != 0u) || (have && sample.in_contact);
        im_event_kind ek = IM_POINTER_LEAVE;
        im_pointer_kind pk = IM_POINTER_KIND_PEN;
        if (canceled) {
            ek = IM_TOUCH_CANCEL;
            pk = sample.kind;
        } else if (in_contact || sample.kind != IM_POINTER_KIND_PEN) {
            return false;
        }
        int32_t x = have ? sample.screen_x : (int32_t)decode_s16_lo(lparam);
        int32_t y = have ? sample.screen_y : (int32_t)decode_s16_hi(lparam);
        pointer_screen_to_client(hwnd, &x, &y);
        out_event->kind = ek;
        out_event->x = (int)x;
        out_event->y = (int)y;
        out_event->pointer_id = pid;
        out_event->pointer_kind = pk;
        out_event->mods = mods;
        out_event->timestamp_ms = (have && sample.timestamp_ms != 0u) ? sample.timestamp_ms : pointer_now_ms();
        if (have) {
            out_event->pointer_valid_mask = sample.valid_mask;
            out_event->pressure = (sample.valid_mask & IM_POINTER_HAS_PRESSURE) ? sample.pressure : 0u;
            out_event->tilt_x = (sample.valid_mask & IM_POINTER_HAS_TILT_X) ? sample.tilt_x : 0;
            out_event->tilt_y = (sample.valid_mask & IM_POINTER_HAS_TILT_Y) ? sample.tilt_y : 0;
            out_event->pen_flags = (sample.valid_mask & IM_POINTER_HAS_PEN_FLAGS) ? sample.pen_flags : 0u;
        }
        return true;
    }

    if (message == WM_POINTERDOWN || message == WM_POINTERUPDATE || message == WM_POINTERUP) {
        uint32_t pid = (uint32_t)(wparam & 0xFFFFu);
        uint32_t wflags = (uint32_t)((wparam >> 16) & 0xFFFFu);
        im_win_pointer_sample sample = { .kind = IM_POINTER_KIND_TOUCH };
        bool have = (g_pointer_ops && g_pointer_ops->query_pointer)
                    ? g_pointer_ops->query_pointer(g_pointer_ops->user, pid, &sample)
                    : query_windows_pointer(pid, &sample);

        int32_t x = have ? sample.screen_x : (int32_t)decode_s16_lo(lparam);
        int32_t y = have ? sample.screen_y : (int32_t)decode_s16_hi(lparam);
        /* For made-up synthetic test IDs where query_pointer fails, or when sample.screen_x/y came from query. */
        pointer_screen_to_client(hwnd, &x, &y);

        bool canceled = ((wflags & POINTER_MESSAGE_FLAG_CANCELED) != 0u) || (have && sample.canceled);
        im_event_kind ek = IM_TOUCH_MOVE;
        if (canceled) {
            ek = IM_TOUCH_CANCEL;
        } else if (message == WM_POINTERDOWN) {
            ek = IM_TOUCH_DOWN;
        } else if (message == WM_POINTERUP) {
            ek = IM_TOUCH_UP;
        } else {
            ek = IM_TOUCH_MOVE;
        }

        out_event->kind = ek;
        out_event->x = (int)x;
        out_event->y = (int)y;
        out_event->pointer_id = pid;
        out_event->pointer_kind = sample.kind;
        out_event->mods = mods;
        out_event->timestamp_ms = (have && sample.timestamp_ms != 0u) ? sample.timestamp_ms : pointer_now_ms();
        if (have) {
            out_event->pointer_valid_mask = sample.valid_mask;
            out_event->pressure = (sample.valid_mask & IM_POINTER_HAS_PRESSURE) ? sample.pressure : 0u;
            out_event->tilt_x = (sample.valid_mask & IM_POINTER_HAS_TILT_X) ? sample.tilt_x : 0;
            out_event->tilt_y = (sample.valid_mask & IM_POINTER_HAS_TILT_Y) ? sample.tilt_y : 0;
            out_event->pen_flags = (sample.valid_mask & IM_POINTER_HAS_PEN_FLAGS) ? sample.pen_flags : 0u;
        }
        return true;
    }

    return false;
}
