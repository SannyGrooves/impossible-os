/* Impossible UI: demand-driven frame scheduling with generation-based damage acknowledgement. Portable. */
#include "frame.h"
#include "caret.h"

void im_frame_init(im_frame_scheduler *sched, uint32_t min_interval_ms) {
    if (!sched) return;
    sched->generation = 0u;
    sched->painted_generation = 0u;
    sched->was_animating = false;
    sched->needs_final_frame = false;
    sched->pending_request = false;
    sched->last_request_ms = 0u;
    sched->pending_delay_ms = 0u;
    sched->min_interval_ms = min_interval_ms;
}

void im_frame_mark_dirty(im_frame_scheduler *sched) {
    if (!sched) return;
    sched->generation++;
}

bool im_frame_needs_tick(const im_frame_scheduler *sched, const im_dirty_list *dirty, bool animating) {
    if (!sched) return false;
    if (sched->generation > sched->painted_generation) return true;
    if (dirty && dirty->count > 0u) return true;
    if (animating) return true;
    if (sched->was_animating && !animating) return true;
    if (sched->needs_final_frame) return true;
    return false;
}

uint64_t im_frame_begin_paint(const im_frame_scheduler *sched) {
    if (!sched) return 0u;
    return sched->generation;
}

void im_frame_on_painted(im_frame_scheduler *sched, uint64_t painted_generation, uint32_t now_ms) {
    if (!sched) return;
    if (painted_generation > sched->painted_generation) {
        sched->painted_generation = painted_generation;
    }
    if (sched->painted_generation >= sched->generation) {
        sched->needs_final_frame = false;
    }
    sched->pending_request = false;
    sched->last_request_ms = now_ms;
    sched->pending_delay_ms = 0u;
}

bool im_frame_step(im_frame_scheduler *sched, const im_dirty_list *dirty, bool animating, uint32_t now_ms,
    im_frame_request_fn request_fn, im_frame_cancel_fn cancel_fn, void *ctx) {
    if (!sched) return false;

    /* When an animation transitions from running to settled (natural end or reduced_motion snap),
       advance the generation and guarantee one final paint so the settled visual state always reaches the screen. */
    if (sched->was_animating && !animating) {
        sched->generation++;
        sched->needs_final_frame = true;
    }
    sched->was_animating = animating;

    bool has_damage = (sched->generation > sched->painted_generation) || (dirty && dirty->count > 0u) || sched->needs_final_frame;
    if (!has_damage && !animating) {
        if (sched->pending_request && cancel_fn) {
            cancel_fn(ctx);
        }
        sched->pending_request = false;
        return false;
    }

    uint32_t elapsed = im_anim_elapsed_ms(sched->last_request_ms, now_ms);
    if (!sched->pending_request || elapsed >= sched->min_interval_ms) {
        uint32_t delay_ms = has_damage ? 0u : sched->min_interval_ms;
        bool accepted = request_fn ? request_fn(ctx, delay_ms) : true;
        if (!accepted) {
            sched->pending_request = false;
            sched->pending_delay_ms = 0u;
            return false;
        }
        sched->pending_request = true;
        sched->last_request_ms = now_ms;
        sched->pending_delay_ms = delay_ms;
        return true;
    }
    return false;
}

typedef struct caret_frame_mux {
    im_frame_request_fn inner_request;
    im_frame_cancel_fn inner_cancel;
    void *inner_ctx;
    bool called;
    uint32_t requested_delay;
    bool has_caret;
    uint32_t caret_delay;
} caret_frame_mux;

static bool caret_frame_mux_request(IM_CONTEXT void *vctx, uint32_t delay_ms) {
    caret_frame_mux *m = (caret_frame_mux *)vctx;
    m->called = true;
    uint32_t chosen = delay_ms;
    if (m->has_caret && m->caret_delay < chosen) chosen = m->caret_delay;
    m->requested_delay = chosen;
    return m->inner_request ? m->inner_request(m->inner_ctx, chosen) : true;
}

static void caret_frame_mux_cancel(IM_CONTEXT void *vctx) {
    caret_frame_mux *m = (caret_frame_mux *)vctx;
    if (m->inner_cancel) m->inner_cancel(m->inner_ctx);
}

bool im_caret_blink_step_with_frame(im_caret_blink *blink, im_frame_scheduler *sched,
                                    const im_dirty_list *dirty, bool animating,
                                    uint32_t now_ms, bool *out_caret_dirty,
                                    im_frame_request_fn request_fn, im_frame_cancel_fn cancel_fn,
                                    IM_CONTEXT void *ctx) {
    if (!blink || !sched) return false;
    bool caret_dirty = false;
    uint32_t caret_delay = 0u;
    bool caret_wants_wake = false;

    if (blink->focused && !blink->steady) {
        if (im_caret_blink_next_delay_ms(blink, now_ms, &caret_delay)) {
            if (caret_delay == 0u) {
                blink->visible = !blink->visible;
                blink->last_toggle_ms = now_ms;
                caret_dirty = true;
                im_frame_mark_dirty(sched);
                caret_delay = blink->period_ms;
            }
            caret_wants_wake = true;
        }
    }
    if (out_caret_dirty) *out_caret_dirty = caret_dirty;

    if (blink->wake_armed && (uint32_t)(now_ms - blink->wake_deadline_ms) < 0x80000000u) {
        blink->wake_armed = false;
    }

    /* Always advance im_frame_step so was_animating, needs_final_frame, and exact delay_ms
       stay owned by ui/frame.c. Mux both request_fn and cancel_fn so inner_ctx is always passed. */
    caret_frame_mux mux = { request_fn, cancel_fn, ctx, false, 0u, caret_wants_wake, caret_delay };
    im_frame_cancel_fn frame_cancel = (!caret_wants_wake && cancel_fn) ? caret_frame_mux_cancel : NULL;
    bool frame_req = im_frame_step(sched, dirty, animating, now_ms,
        request_fn ? caret_frame_mux_request : NULL, frame_cancel, &mux);

    if (mux.called) {
        if (!frame_req) {
            blink->wake_armed = false;
            return false;
        }
        sched->pending_delay_ms = mux.requested_delay;
        if (caret_wants_wake && mux.requested_delay == caret_delay) {
            blink->wake_armed = true;
            blink->wake_deadline_ms = now_ms + caret_delay;
        } else {
            blink->wake_armed = false;
        }
        return true;
    }

    if (caret_wants_wake) {
        if (sched->pending_request) {
            uint32_t elapsed = im_anim_elapsed_ms(sched->last_request_ms, now_ms);
            uint32_t rem = (elapsed < sched->pending_delay_ms) ? (sched->pending_delay_ms - elapsed) : 0u;
            if (caret_delay < rem && request_fn) {
                if (!request_fn(ctx, caret_delay)) {
                    blink->wake_armed = false;
                    return false;
                }
                sched->last_request_ms = now_ms;
                sched->pending_delay_ms = caret_delay;
                blink->wake_armed = true;
                blink->wake_deadline_ms = now_ms + caret_delay;
            }
            return true;
        }
        if (request_fn && !blink->wake_armed) {
            if (!request_fn(ctx, caret_delay)) {
                blink->wake_armed = false;
                return false;
            }
            blink->wake_armed = true;
            blink->wake_deadline_ms = now_ms + caret_delay;
        }
        return true;
    }

    blink->wake_armed = false;
    return frame_req;
}
