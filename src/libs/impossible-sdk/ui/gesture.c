/* Impossible UI: portable touch/pen gesture recognizer and scroll inertia with bounce. Portable. */
#include "gesture.h"
#include <stddef.h>

static int64_t iabs64(int64_t v) {
    return v < 0 ? -v : v;
}

static uint64_t isqrt64(uint64_t n) {
    if (n == 0u) return 0u;
    uint64_t x = n;
    uint64_t y = (x + 1u) >> 1;
    while (y < x) {
        x = y;
        y = (x + n / x) >> 1;
    }
    return x;
}

static im_fixed sat_sub(im_fixed a, im_fixed b) {
    int64_t d = (int64_t)a - (int64_t)b;
    if (d > INT32_MAX) return INT32_MAX;
    if (d < INT32_MIN) return INT32_MIN;
    return (im_fixed)d;
}

static bool ms_elapsed(uint32_t earlier, uint32_t later, uint32_t *out_dt) {
    uint32_t diff = (uint32_t)(later - earlier);
    if (diff >= 0x80000000u) {
        if (out_dt) *out_dt = 0u;
        return false;
    }
    if (out_dt) *out_dt = diff;
    return true;
}

static im_fixed fixed_dist(im_fixed x0, im_fixed y0, im_fixed x1, im_fixed y1) {
    int64_t dx = (int64_t)x1 - (int64_t)x0;
    int64_t dy = (int64_t)y1 - (int64_t)y0;
    uint64_t adx = (dx < 0) ? (uint64_t)(-dx) : (uint64_t)dx;
    uint64_t ady = (dy < 0) ? (uint64_t)(-dy) : (uint64_t)dy;
    unsigned shift = 0u;
    if (adx > 0xB504F333ULL || ady > 0xB504F333ULL) {
        adx >>= 1;
        ady >>= 1;
        shift = 1u;
    }
    uint64_t d2 = adx * adx + ady * ady;
    uint64_t r = isqrt64(d2) << shift;
    return (r > (uint64_t)INT32_MAX) ? INT32_MAX : (im_fixed)r;
}

static im_fixed to_dip(im_fixed dev_px, im_fixed dpi_scale) {
    if (dpi_scale <= 0 || dpi_scale == IM_ONE) return dev_px;
    int64_t num = (int64_t)dev_px * (int64_t)IM_ONE;
    int64_t q = (num >= 0) ? ((num + dpi_scale / 2) / dpi_scale)
                           : ((num - dpi_scale / 2) / dpi_scale);
    if (q > INT32_MAX) return INT32_MAX;
    if (q < INT32_MIN) return INT32_MIN;
    return (im_fixed)q;
}

static void emit_gesture(im_gesture_recognizer *rec, const im_gesture_event *ev, im_gesture_event *out_last) {
    if (!ev) return;
    if (out_last) *out_last = *ev;
    if (rec && rec->callback) {
        rec->callback(ev, rec->callback_ctx);
    }
}

static im_gesture_contact *find_gcontact(im_gesture_recognizer *rec, uint32_t pointer_id) {
    if (!rec) return NULL;
    for (uint32_t i = 0u; i < IM_GESTURE_MAX_CONTACTS; i++) {
        if (rec->contacts[i].active && rec->contacts[i].pointer_id == pointer_id) {
            return &rec->contacts[i];
        }
    }
    return NULL;
}

static im_gesture_contact *alloc_gcontact(im_gesture_recognizer *rec, uint32_t pointer_id) {
    im_gesture_contact *ex = find_gcontact(rec, pointer_id);
    if (ex) return ex;
    for (uint32_t i = 0u; i < IM_GESTURE_MAX_CONTACTS; i++) {
        if (!rec->contacts[i].active) {
            rec->contacts[i] = (im_gesture_contact){ 0 };
            rec->contacts[i].active = true;
            rec->contacts[i].pointer_id = pointer_id;
            rec->active_count++;
            return &rec->contacts[i];
        }
    }
    return NULL;
}

static void free_gcontact(im_gesture_recognizer *rec, im_gesture_contact *c) {
    if (!rec || !c || !c->active) return;
    c->active = false;
    c->consumed = false;
    c->holding = false;
    c->dragging = false;
    if (rec->active_count > 0u) rec->active_count--;
}

static im_gesture_contact *find_other_active(im_gesture_recognizer *rec, uint32_t exclude_id) {
    for (uint32_t i = 0u; i < IM_GESTURE_MAX_CONTACTS; i++) {
        if (rec->contacts[i].active && rec->contacts[i].pointer_id != exclude_id) {
            return &rec->contacts[i];
        }
    }
    return NULL;
}

void im_gesture_init(im_gesture_recognizer *rec, uint32_t double_tap_ms) {
    if (!rec) return;
    *rec = (im_gesture_recognizer){ 0 };
    rec->tap_max_distance = 8 * IM_ONE;
    rec->drag_threshold = 8 * IM_ONE;
    rec->hold_ms = 500u;
    rec->double_tap_ms = (double_tap_ms > 0u) ? double_tap_ms : 500u;
    rec->pinch_scale = IM_ONE;
}

void im_gesture_set_callback(im_gesture_recognizer *rec, im_gesture_fn cb, IM_CONTEXT void *ctx) {
    if (!rec) return;
    rec->callback = cb;
    rec->callback_ctx = ctx;
}

void im_gesture_set_frame_requester(im_gesture_recognizer *rec, im_gesture_request_frame_fn fn, IM_CONTEXT void *ctx) {
    if (!rec) return;
    rec->request_frame = fn;
    rec->request_frame_ctx = ctx;
}

void im_gesture_bind_inertia(im_gesture_recognizer *rec, im_scroll_inertia *inertia_x, im_scroll_inertia *inertia_y) {
    if (!rec) return;
    rec->inertia_x = inertia_x;
    rec->inertia_y = inertia_y;
}

static void gesture_stop_bound_inertia(im_gesture_recognizer *rec) {
    if (!rec) return;
    if (rec->inertia_x && rec->inertia_x->active) {
        im_scroll_inertia_stop(rec->inertia_x);
    }
    if (rec->inertia_y && rec->inertia_y->active) {
        im_scroll_inertia_stop(rec->inertia_y);
    }
}

static void gesture_schedule_next_frame(const im_gesture_recognizer *rec, uint32_t now_ms) {
    if (!rec || !rec->request_frame) return;
    bool inertia_active = (rec->inertia_x && rec->inertia_x->active) ||
                          (rec->inertia_y && rec->inertia_y->active);
    uint32_t hold_delay = 0u;
    bool has_hold = im_gesture_next_deadline_ms(rec, now_ms, &hold_delay);
    if (inertia_active) {
        uint32_t delay = 16u;
        if (has_hold && hold_delay < delay) delay = hold_delay;
        (void)rec->request_frame(rec->request_frame_ctx, delay);
    } else if (has_hold) {
        (void)rec->request_frame(rec->request_frame_ctx, hold_delay);
    }
}

void im_gesture_set_double_tap_ms(im_gesture_recognizer *rec, uint32_t double_tap_ms) {
    if (!rec) return;
    rec->double_tap_ms = (double_tap_ms > 0u) ? double_tap_ms : 500u;
}

bool im_gesture_contact_consumed(const im_gesture_recognizer *rec, uint32_t pointer_id) {
    if (!rec) return false;
    for (uint32_t i = 0u; i < IM_GESTURE_MAX_CONTACTS; i++) {
        if (rec->contacts[i].active && rec->contacts[i].pointer_id == pointer_id) {
            return rec->contacts[i].consumed;
        }
    }
    return false;
}

static void end_pinch(im_gesture_recognizer *rec, uint32_t now_ms, im_gesture_event *out_last) {
    if (!rec || !rec->pinch_active) return;
    im_gesture_event ev = {
        .kind = IM_GESTURE_PINCH_END,
        .pointer_id = rec->pinch_id_a,
        .secondary_id = rec->pinch_id_b,
        .x = rec->pinch_last_cx,
        .y = rec->pinch_last_cy,
        .total_dx = sat_sub(rec->pinch_last_cx, rec->pinch_start_cx),
        .total_dy = sat_sub(rec->pinch_last_cy, rec->pinch_start_cy),
        .scale = rec->pinch_scale,
        .delta_scale = IM_ONE,
        .timestamp_ms = now_ms,
    };
    rec->pinch_active = false;
    rec->pinch_id_a = 0u;
    rec->pinch_id_b = 0u;
    rec->pinch_scale = IM_ONE;
    emit_gesture(rec, &ev, out_last);
}

bool im_gesture_cancel_contact(im_gesture_recognizer *rec, uint32_t pointer_id,
                               uint32_t now_ms, im_gesture_event *out_last) {
    if (out_last) *out_last = (im_gesture_event){ 0 };
    if (!rec) return false;
    im_gesture_contact *c = find_gcontact(rec, pointer_id);
    if (!c) return false;

    if (rec->pinch_active && (rec->pinch_id_a == pointer_id || rec->pinch_id_b == pointer_id)) {
        end_pinch(rec, now_ms, out_last);
    }
    if (c->holding) {
        im_gesture_event hev = {
            .kind = IM_GESTURE_HOLD_CANCEL,
            .pointer_id = pointer_id,
            .x = c->last_x,
            .y = c->last_y,
            .scale = IM_ONE,
            .delta_scale = IM_ONE,
            .timestamp_ms = now_ms,
        };
        emit_gesture(rec, &hev, out_last);
    }
    im_gesture_event cev = {
        .kind = IM_GESTURE_CANCEL,
        .pointer_id = pointer_id,
        .x = c->last_x,
        .y = c->last_y,
        .scale = IM_ONE,
        .delta_scale = IM_ONE,
        .timestamp_ms = now_ms,
    };
    free_gcontact(rec, c);
    emit_gesture(rec, &cev, out_last);
    return true;
}

bool im_gesture_next_deadline_ms(const im_gesture_recognizer *rec, uint32_t now_ms, uint32_t *out_delay_ms) {
    if (out_delay_ms) *out_delay_ms = 0u;
    if (!rec || rec->pinch_active || rec->hold_ms == 0u) return false;
    bool found = false;
    uint32_t best = 0xFFFFFFFFu;
    for (uint32_t i = 0u; i < IM_GESTURE_MAX_CONTACTS; i++) {
        const im_gesture_contact *c = &rec->contacts[i];
        if (!c->active || c->consumed || c->holding || c->dragging || c->down_ms == 0u) continue;
        uint32_t elapsed = 0u;
        (void)ms_elapsed(c->down_ms, now_ms, &elapsed);
        uint32_t rem = (elapsed >= rec->hold_ms) ? 0u : (rec->hold_ms - elapsed);
        if (!found || rem < best) {
            best = rem;
            found = true;
        }
    }
    if (found && out_delay_ms) *out_delay_ms = best;
    return found;
}

bool im_gesture_tick(im_gesture_recognizer *rec, uint32_t now_ms, im_gesture_event *out_last) {
    if (out_last) *out_last = (im_gesture_event){ 0 };
    if (!rec || rec->pinch_active || rec->hold_ms == 0u) return false;
    bool fired = false;
    for (uint32_t i = 0u; i < IM_GESTURE_MAX_CONTACTS; i++) {
        im_gesture_contact *c = &rec->contacts[i];
        if (!c->active || c->consumed || c->holding || c->dragging || c->down_ms == 0u) continue;
        uint32_t elapsed = 0u;
        if (ms_elapsed(c->down_ms, now_ms, &elapsed) && elapsed >= rec->hold_ms) {
            c->holding = true;
            c->consumed = true;
            if (rec->attached_router && rec->suppress_contact_fn) {
                rec->suppress_contact_fn(rec->attached_router, c->pointer_id);
            }
            im_gesture_event ev = {
                .kind = IM_GESTURE_HOLD_START,
                .pointer_id = c->pointer_id,
                .x = c->last_x,
                .y = c->last_y,
                .scale = IM_ONE,
                .delta_scale = IM_ONE,
                .timestamp_ms = now_ms,
            };
            emit_gesture(rec, &ev, out_last);
            fired = true;
        }
    }
    return fired;
}

bool im_gesture_on_frame(im_gesture_recognizer *rec, uint32_t now_ms, im_gesture_event *out_last) {
    if (!rec) return false;
    bool progressed = im_gesture_tick(rec, now_ms, out_last);
    if (rec->inertia_x && rec->inertia_x->active) {
        (void)im_scroll_inertia_step(rec->inertia_x, now_ms, NULL);
        progressed = true;
    }
    if (rec->inertia_y && rec->inertia_y->active) {
        (void)im_scroll_inertia_step(rec->inertia_y, now_ms, NULL);
        progressed = true;
    }
    gesture_schedule_next_frame(rec, now_ms);
    return progressed;
}

bool im_gesture_process(im_gesture_recognizer *rec, const im_input_event *ev,
                        im_fixed dpi_scale, im_gesture_event *out_last) {
    if (out_last) *out_last = (im_gesture_event){ 0 };
    if (!rec || !ev) return false;

    im_fixed x = to_dip(ev->dev_x, dpi_scale);
    im_fixed y = to_dip(ev->dev_y, dpi_scale);
    uint32_t t = ev->timestamp_ms;

    if (ev->kind == IM_INPUT_POINTER_WHEEL) {
        gesture_stop_bound_inertia(rec);
        return false;
    }

    if (ev->kind == IM_INPUT_POINTER_CANCEL) {
        gesture_stop_bound_inertia(rec);
        (void)im_gesture_cancel_contact(rec, ev->pointer_id, t, out_last);
        return false;
    }

    if (ev->kind == IM_INPUT_POINTER_DOWN) {
        gesture_stop_bound_inertia(rec);
        if (ev->device == IM_DEVICE_MOUSE) {
            return false;
        }
        im_gesture_contact *c = alloc_gcontact(rec, ev->pointer_id);
        if (!c) return false;
        c->device = ev->device;
        c->start_x = c->last_x = x;
        c->start_y = c->last_y = y;
        c->vel_x = c->vel_y = 0;
        c->down_ms = t;
        c->last_ms = t;

        /* Two simultaneous contacts initiate a pinch gesture and consume both contacts. */
        if (rec->active_count == 2u && !rec->pinch_active) {
            im_gesture_contact *other = find_other_active(rec, ev->pointer_id);
            if (other) {
                if (other->holding) {
                    other->holding = false;
                    im_gesture_event hev = {
                        .kind = IM_GESTURE_HOLD_CANCEL,
                        .pointer_id = other->pointer_id,
                        .x = other->last_x,
                        .y = other->last_y,
                        .scale = IM_ONE,
                        .delta_scale = IM_ONE,
                        .timestamp_ms = t,
                    };
                    emit_gesture(rec, &hev, out_last);
                }
                if (other->dragging) {
                    other->dragging = false;
                    im_gesture_event dev = {
                        .kind = IM_GESTURE_DRAG_END,
                        .pointer_id = other->pointer_id,
                        .x = other->last_x,
                        .y = other->last_y,
                        .total_dx = sat_sub(other->last_x, other->start_x),
                        .total_dy = sat_sub(other->last_y, other->start_y),
                        .scale = IM_ONE,
                        .delta_scale = IM_ONE,
                        .velocity_x = other->vel_x,
                        .velocity_y = other->vel_y,
                        .timestamp_ms = t,
                    };
                    emit_gesture(rec, &dev, out_last);
                }
                other->consumed = true;
                c->consumed = true;
                im_fixed dist = fixed_dist(other->last_x, other->last_y, c->last_x, c->last_y);
                if (dist < IM_ONE) dist = IM_ONE;
                im_fixed cx = (im_fixed)(((int64_t)other->last_x + (int64_t)c->last_x) / 2);
                im_fixed cy = (im_fixed)(((int64_t)other->last_y + (int64_t)c->last_y) / 2);
                rec->pinch_active = true;
                rec->pinch_id_a = other->pointer_id;
                rec->pinch_id_b = c->pointer_id;
                rec->pinch_init_dist = dist;
                rec->pinch_last_dist = dist;
                rec->pinch_start_cx = rec->pinch_last_cx = cx;
                rec->pinch_start_cy = rec->pinch_last_cy = cy;
                rec->pinch_scale = IM_ONE;
                im_gesture_event pev = {
                    .kind = IM_GESTURE_PINCH_START,
                    .pointer_id = rec->pinch_id_a,
                    .secondary_id = rec->pinch_id_b,
                    .x = cx,
                    .y = cy,
                    .scale = IM_ONE,
                    .delta_scale = IM_ONE,
                    .timestamp_ms = t,
                };
                emit_gesture(rec, &pev, out_last);
                return true;
            }
        }
        gesture_schedule_next_frame(rec, t);
        return c->consumed;
    }

    if (ev->kind == IM_INPUT_POINTER_MOVE) {
        im_gesture_contact *c = find_gcontact(rec, ev->pointer_id);
        if (!c) return false;
        im_fixed dx = sat_sub(x, c->last_x);
        im_fixed dy = sat_sub(y, c->last_y);
        uint32_t dt = 0u;
        (void)ms_elapsed(c->last_ms, t, &dt);
        if (dt > 0u) {
            int64_t vx = ((int64_t)dx * 1000) / (int64_t)dt;
            int64_t vy = ((int64_t)dy * 1000) / (int64_t)dt;
            if (vx > INT32_MAX) vx = INT32_MAX;
            if (vx < INT32_MIN) vx = INT32_MIN;
            if (vy > INT32_MAX) vy = INT32_MAX;
            if (vy < INT32_MIN) vy = INT32_MIN;
            /* Exponential smoothing (3/4 new + 1/4 old) in integer arithmetic. */
            c->vel_x = (im_fixed)(((int64_t)c->vel_x + 3 * vx) / 4);
            c->vel_y = (im_fixed)(((int64_t)c->vel_y + 3 * vy) / 4);
        }
        c->last_x = x;
        c->last_y = y;
        c->last_ms = t;

        if (rec->pinch_active && (ev->pointer_id == rec->pinch_id_a || ev->pointer_id == rec->pinch_id_b)) {
            im_gesture_contact *ca = find_gcontact(rec, rec->pinch_id_a);
            im_gesture_contact *cb = find_gcontact(rec, rec->pinch_id_b);
            if (ca && cb) {
                im_fixed dist = fixed_dist(ca->last_x, ca->last_y, cb->last_x, cb->last_y);
                if (dist < IM_ONE) dist = IM_ONE;
                im_fixed cx = (im_fixed)(((int64_t)ca->last_x + (int64_t)cb->last_x) / 2);
                im_fixed cy = (im_fixed)(((int64_t)ca->last_y + (int64_t)cb->last_y) / 2);
                int64_t sc64 = ((int64_t)dist * (int64_t)IM_ONE) / (int64_t)rec->pinch_init_dist;
                int64_t dsc64 = ((int64_t)dist * (int64_t)IM_ONE) / (int64_t)rec->pinch_last_dist;
                im_fixed sc = (sc64 > INT32_MAX) ? INT32_MAX : (im_fixed)sc64;
                im_fixed dsc = (dsc64 > INT32_MAX) ? INT32_MAX : (im_fixed)dsc64;
                im_gesture_event pev = {
                    .kind = IM_GESTURE_PINCH_DELTA,
                    .pointer_id = rec->pinch_id_a,
                    .secondary_id = rec->pinch_id_b,
                    .x = cx,
                    .y = cy,
                    .dx = sat_sub(cx, rec->pinch_last_cx),
                    .dy = sat_sub(cy, rec->pinch_last_cy),
                    .total_dx = sat_sub(cx, rec->pinch_start_cx),
                    .total_dy = sat_sub(cy, rec->pinch_start_cy),
                    .scale = sc,
                    .delta_scale = dsc,
                    .timestamp_ms = t,
                };
                rec->pinch_last_dist = dist;
                rec->pinch_last_cx = cx;
                rec->pinch_last_cy = cy;
                rec->pinch_scale = sc;
                emit_gesture(rec, &pev, out_last);
                return true;
            }
        }

        if (!c->dragging) {
            im_fixed moved = fixed_dist(c->start_x, c->start_y, x, y);
            if (moved >= rec->drag_threshold) {
                if (c->holding) {
                    c->holding = false;
                    im_gesture_event hev = {
                        .kind = IM_GESTURE_HOLD_CANCEL,
                        .pointer_id = c->pointer_id,
                        .x = x,
                        .y = y,
                        .scale = IM_ONE,
                        .delta_scale = IM_ONE,
                        .timestamp_ms = t,
                    };
                    emit_gesture(rec, &hev, out_last);
                }
                c->dragging = true;
                c->consumed = true;
                im_gesture_event dev = {
                    .kind = IM_GESTURE_DRAG_START,
                    .pointer_id = c->pointer_id,
                    .x = x,
                    .y = y,
                    .dx = sat_sub(x, c->start_x),
                    .dy = sat_sub(y, c->start_y),
                    .total_dx = sat_sub(x, c->start_x),
                    .total_dy = sat_sub(y, c->start_y),
                    .scale = IM_ONE,
                    .delta_scale = IM_ONE,
                    .velocity_x = c->vel_x,
                    .velocity_y = c->vel_y,
                    .timestamp_ms = t,
                };
                emit_gesture(rec, &dev, out_last);
                return true;
            }
        }
        if (c->dragging && (dx != 0 || dy != 0)) {
            im_gesture_event dev = {
                .kind = IM_GESTURE_DRAG_DELTA,
                .pointer_id = c->pointer_id,
                .x = x,
                .y = y,
                .dx = dx,
                .dy = dy,
                .total_dx = sat_sub(x, c->start_x),
                .total_dy = sat_sub(y, c->start_y),
                .scale = IM_ONE,
                .delta_scale = IM_ONE,
                .velocity_x = c->vel_x,
                .velocity_y = c->vel_y,
                .timestamp_ms = t,
            };
            emit_gesture(rec, &dev, out_last);
            return true;
        }
        /* Check stationary hold on move too when caller didn't tick separately. */
        uint32_t hold_elapsed = 0u;
        if (!c->consumed && !c->holding && !c->dragging && c->down_ms != 0u &&
            ms_elapsed(c->down_ms, t, &hold_elapsed) && hold_elapsed >= rec->hold_ms) {
            c->holding = true;
            c->consumed = true;
            if (rec->attached_router && rec->suppress_contact_fn) {
                rec->suppress_contact_fn(rec->attached_router, c->pointer_id);
            }
            im_gesture_event hev = {
                .kind = IM_GESTURE_HOLD_START,
                .pointer_id = c->pointer_id,
                .x = x,
                .y = y,
                .scale = IM_ONE,
                .delta_scale = IM_ONE,
                .timestamp_ms = t,
            };
            emit_gesture(rec, &hev, out_last);
            return true;
        }
        return c->consumed;
    }

    if (ev->kind == IM_INPUT_POINTER_UP) {
        im_gesture_contact *c = find_gcontact(rec, ev->pointer_id);
        if (!c) return false;
        bool was_consumed = c->consumed;
        bool was_holding = c->holding;
        bool was_dragging = c->dragging;
        im_fixed sx = c->start_x, sy = c->start_y;
        im_fixed vx = c->vel_x, vy = c->vel_y;
        uint32_t down_ms = c->down_ms;
        uint32_t last_ms = c->last_ms;

        if (rec->pinch_active && (ev->pointer_id == rec->pinch_id_a || ev->pointer_id == rec->pinch_id_b)) {
            end_pinch(rec, t, out_last);
            free_gcontact(rec, c);
            return true;
        }

        free_gcontact(rec, c);

        if (was_holding) {
            im_gesture_event hev = {
                .kind = IM_GESTURE_HOLD_END,
                .pointer_id = ev->pointer_id,
                .x = x,
                .y = y,
                .scale = IM_ONE,
                .delta_scale = IM_ONE,
                .timestamp_ms = t,
            };
            emit_gesture(rec, &hev, out_last);
            return true;
        }
        if (was_dragging) {
            /* Zero release velocity if the contact paused stationary before lifting so it does not fling. */
            uint32_t pause_dt = 0u;
            if (last_ms != 0u && ms_elapsed(last_ms, t, &pause_dt) && pause_dt >= 100u) {
                vx = 0;
                vy = 0;
            }
            im_gesture_event dev = {
                .kind = IM_GESTURE_DRAG_END,
                .pointer_id = ev->pointer_id,
                .x = x,
                .y = y,
                .total_dx = sat_sub(x, sx),
                .total_dy = sat_sub(y, sy),
                .scale = IM_ONE,
                .delta_scale = IM_ONE,
                .velocity_x = vx,
                .velocity_y = vy,
                .timestamp_ms = t,
            };
            emit_gesture(rec, &dev, out_last);
            gesture_schedule_next_frame(rec, t);
            return true;
        }
        if (was_consumed) {
            return true;
        }

        im_fixed dist = fixed_dist(sx, sy, x, y);
        uint32_t held_dt = 0u;
        bool held_too_long = (down_ms != 0u && ms_elapsed(down_ms, t, &held_dt) && held_dt >= rec->hold_ms);
        if (dist <= rec->tap_max_distance && !held_too_long) {
            uint32_t tap_dt = 0u;
            bool is_double = rec->has_last_tap &&
                             ms_elapsed(rec->last_tap_ms, t, &tap_dt) &&
                             tap_dt <= rec->double_tap_ms &&
                             fixed_dist(rec->last_tap_x, rec->last_tap_y, x, y) <= rec->tap_max_distance;
            im_gesture_event tev = {
                .kind = is_double ? IM_GESTURE_DOUBLE_TAP : IM_GESTURE_TAP,
                .pointer_id = ev->pointer_id,
                .x = x,
                .y = y,
                .scale = IM_ONE,
                .delta_scale = IM_ONE,
                .timestamp_ms = t,
            };
            if (is_double) {
                rec->has_last_tap = false;
            } else {
                rec->has_last_tap = true;
                rec->last_tap_x = x;
                rec->last_tap_y = y;
                rec->last_tap_ms = t;
            }
            emit_gesture(rec, &tev, out_last);
        }
        return false;
    }

    return false;
}

static bool gesture_router_hook(IM_CONTEXT void *gesture_ctx, const im_input_event *ev, im_fixed dpi_scale) {
    im_gesture_recognizer *rec = (im_gesture_recognizer *)gesture_ctx;
    if (!rec || !ev) return false;
    return im_gesture_process(rec, ev, dpi_scale, NULL);
}

static void gesture_router_cancel_hook(IM_CONTEXT void *gesture_ctx, uint32_t pointer_id, uint32_t now_ms) {
    im_gesture_recognizer *rec = (im_gesture_recognizer *)gesture_ctx;
    if (!rec) return;
    (void)im_gesture_cancel_contact(rec, pointer_id, now_ms, NULL);
}

static void gesture_suppress_router_contact(im_input_router *router, uint32_t pointer_id) {
    if (!router) return;
    for (uint32_t i = 0u; i < IM_INPUT_MAX_CONTACTS; i++) {
        if (router->contacts[i].active && router->contacts[i].pointer_id == pointer_id) {
            router->contacts[i].custom_consumed = true;
            router->contacts[i].pointer_over = false;
            return;
        }
    }
}

void im_gesture_attach_router(im_gesture_recognizer *rec, im_input_router *router) {
    if (!router) return;
    if (!rec) {
        router->gesture_hook = NULL;
        router->gesture_cancel_hook = NULL;
        router->gesture_ctx = NULL;
        return;
    }
    rec->attached_router = router;
    rec->suppress_contact_fn = gesture_suppress_router_contact;
    router->gesture_hook = gesture_router_hook;
    router->gesture_cancel_hook = gesture_router_cancel_hook;
    router->gesture_ctx = rec;
}

/* Scroll inertia & over-scroll bounce in pure 64-bit integer fixed-point (zero floating point).
   Free-scroll deceleration matches WinUI 3 InertiaTranslationBehavior.DesiredDeceleration
   (0.002 DIP/ms^2 = 2000 DIP/s^2 = 2 DIP/s per ms).
   Over-scroll bounce applies a slightly underdamped spring calibrated to WinUI 3 InteractionTracker
   (k = 230 / s^2, c = 30 / s, zeta ~ 0.989) after the initial boundary-crossing frame step, with clean
   settle on return crossing back to [min_offset, max_offset]. */
void im_scroll_inertia_start(im_scroll_inertia *in, im_fixed start_pos, im_fixed velocity_px_per_sec,
                             im_fixed min_offset, im_fixed max_offset, uint32_t start_ms) {
    if (!in) return;
    if (max_offset < min_offset) {
        im_fixed tmp = min_offset;
        min_offset = max_offset;
        max_offset = tmp;
    }
    *in = (im_scroll_inertia){
        .active = true,
        .pos = start_pos,
        .velocity = velocity_px_per_sec,
        .min_offset = min_offset,
        .max_offset = max_offset,
        .start_ms = start_ms,
        .last_ms = start_ms,
        .bounced = (start_pos < min_offset || start_pos > max_offset),
    };
}

static void inertia_advance_ms(im_scroll_inertia *in, uint32_t steps_ms) {
    /* Cap single jump to 10 seconds to prevent pathological wrap loops. */
    if (steps_ms > 10000u) steps_ms = 10000u;
    int64_t pos = (int64_t)in->pos;
    int64_t vel = (int64_t)in->velocity;
    int64_t lo = (int64_t)in->min_offset;
    int64_t hi = (int64_t)in->max_offset;
    const int64_t stop_vel = 4 * IM_ONE;   /* 4 DIPs/sec settle threshold */
    const int64_t stop_eps = IM_ONE / 16;  /* 1/16 DIP boundary settle threshold */
    const int64_t decel_per_ms = 2 * IM_ONE; /* 2000 DIP/s^2 = 2 DIP/s per ms */

    uint32_t ms = 0u;
    /* When starting at a boundary heading outward, WinUI 3 InteractionTracker advances across its
       first compositor frame before engaging the boundary spring on subsequent frames. */
    if (!in->bounced && steps_ms > 0u && ((pos == hi && vel > 0) || (pos == lo && vel < 0))) {
        uint32_t cross_ms = (steps_ms < 30u) ? steps_ms : 30u;
        int64_t delta = vel * (int64_t)cross_ms;
        pos += (delta >= 0) ? ((delta + 500) / 1000) : ((delta - 500) / 1000);
        in->bounced = true;
        ms = cross_ms;
    }

    for (; ms < steps_ms; ms++) {
        if (pos < lo || pos > hi) {
            bool was_high = (pos > hi);
            /* Integrate position over 1 ms: pos += vel / 1000. */
            pos += (vel >= 0) ? ((vel + 500) / 1000) : ((vel - 500) / 1000);
            in->bounced = true;
            int64_t bound = was_high ? hi : lo;
            if ((was_high && pos <= hi) || (!was_high && pos >= lo)) {
                /* Clean settle on return crossing (matches WinUI 3 InteractionTracker, no reverse undershoot). */
                pos = bound;
                vel = 0;
                in->active = false;
                break;
            }
            int64_t disp = pos - bound; /* signed excursion outside bound */
            /* Bounce spring calibrated to WinUI 3 InteractionTracker over-scroll:
               k = 230 / s^2, c = 30 / s (zeta ~ 0.989, slightly underdamped).
               Per 1 ms: dv = (-230 * disp - 30 * vel) / 1000. */
            int64_t accel = (-230 * disp - 30 * vel) / 1000;
            vel += accel;
            if (iabs64(disp) <= stop_eps && iabs64(vel) <= stop_vel) {
                pos = bound;
                vel = 0;
                in->active = false;
                break;
            }
        } else {
            /* Free-scroll constant deceleration (2000 DIP/s^2) with trapezoidal 1 ms integration. */
            int64_t next_vel = vel;
            if (next_vel > decel_per_ms) {
                next_vel -= decel_per_ms;
            } else if (next_vel < -decel_per_ms) {
                next_vel += decel_per_ms;
            } else {
                next_vel = 0;
            }
            int64_t avg_vel = (vel + next_vel) / 2;
            pos += (avg_vel >= 0) ? ((avg_vel + 500) / 1000) : ((avg_vel - 500) / 1000);
            vel = next_vel;
            if (pos < lo || pos > hi) {
                in->bounced = true;
            } else if (iabs64(vel) <= stop_vel) {
                vel = 0;
                in->active = false;
                break;
            }
        }
    }

    if (pos > INT32_MAX) pos = INT32_MAX;
    if (pos < INT32_MIN) pos = INT32_MIN;
    if (vel > INT32_MAX) vel = INT32_MAX;
    if (vel < INT32_MIN) vel = INT32_MIN;
    in->pos = (im_fixed)pos;
    in->velocity = (im_fixed)vel;
}

bool im_scroll_inertia_step(im_scroll_inertia *in, uint32_t now_ms, im_fixed *out_pos) {
    if (!in) {
        if (out_pos) *out_pos = 0;
        return false;
    }
    uint32_t dt = 0u;
    if (in->active && ms_elapsed(in->last_ms, now_ms, &dt) && dt > 0u) {
        inertia_advance_ms(in, dt);
        in->last_ms = now_ms;
    }
    if (out_pos) *out_pos = in->pos;
    return in->active;
}

im_fixed im_scroll_inertia_eval_at(const im_scroll_inertia *in, uint32_t at_ms) {
    if (!in) return 0;
    im_scroll_inertia copy = *in;
    im_fixed pos = copy.pos;
    (void)im_scroll_inertia_step(&copy, at_ms, &pos);
    return pos;
}

void im_scroll_inertia_stop(im_scroll_inertia *in) {
    if (!in) return;
    in->active = false;
    in->velocity = 0;
}
