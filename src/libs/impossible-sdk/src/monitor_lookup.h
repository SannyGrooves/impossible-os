/* Shared by the Windows enumeration callback and the in-memory display host. */
#pragma once
#include <impossible/window.h>

typedef struct monitor_lookup {
    unsigned index, secondary;
    im_monitor result;
} monitor_lookup;

/* Enumeration order is arbitrary. Give zero to the primary display regardless of its position. */
static inline bool im_monitor_select(monitor_lookup *query, bool primary) {
    unsigned index = primary ? 0u : ++query->secondary;
    return query->index == index;
}

static inline void im_monitor_bounds(monitor_lookup *query, int left, int top, int right, int bottom, unsigned hz) {
    int64_t width = (int64_t)right - left, height = (int64_t)bottom - top;
    if (width <= 0 || height <= 0 || width > INT32_MAX || height > INT32_MAX) return;
    query->result = (im_monitor){left, top, (int)width, (int)height, hz > 1 ? hz : 0, query->index == 0};
}
