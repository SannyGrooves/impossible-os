/* Impossible UI: optional host-selected SSE2 row kernels (never linked into portable ImpossibleUI). */
#pragma once
#include "../draw.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Return the host SSE2 row-fill and constant-color blend dispatch table, bit-exact with scalar ui/draw.c. */
const im_draw_simd_ops *im_simd_sse2_ops(void);

#ifdef __cplusplus
}
#endif
