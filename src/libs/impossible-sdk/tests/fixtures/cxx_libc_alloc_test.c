/* Stress and contract test for parts/cxx/libc/alloc.c (compiled with -DIM_LIBC_PREFIX=im_test_). */
#include "im_libc.h"
#include <impossible/base.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* Counting im_alloc/im_free shim so we prove zero leaks and test OOM recovery. */
static size_t g_live_blocks = 0;
static size_t g_live_bytes = 0;
static int g_force_oom = 0;

typedef struct {
    size_t bytes;
    uint64_t guard;
} shim_hdr;

#define SHIM_GUARD 0x5348494D47554152ULL

void *im_alloc(size_t bytes) {
    if (g_force_oom) return NULL;
    shim_hdr *h = (shim_hdr *)calloc(1, sizeof(shim_hdr) + bytes);
    if (!h) return NULL;
    h->bytes = bytes;
    h->guard = SHIM_GUARD;
    g_live_blocks++;
    g_live_bytes += bytes;
    return (void *)(h + 1);
}

void im_free(void *memory) {
    if (!memory) return;
    shim_hdr *h = ((shim_hdr *)memory) - 1;
    if (h->guard != SHIM_GUARD) {
        fprintf(stderr, "FAIL: corrupted im_free guard\n");
        exit(1);
    }
    h->guard = 0;
    g_live_blocks--;
    g_live_bytes -= h->bytes;
    free(h);
}

static uint64_t g_rng = 0x9E3779B97F4A7C15ULL;
static uint64_t next_u64(void) {
    uint64_t x = g_rng;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    g_rng = x;
    return x * 0x2545F4914F6CDD1DULL;
}

#define SLOTS 64

typedef struct {
    unsigned char *ptr;
    size_t size;
    size_t align;
    unsigned char tag;
    int aligned_api;
} slot_t;

static slot_t g_slots[SLOTS];

static void check_no_overlap(const unsigned char *ptr, size_t size, int skip_idx) {
    if (size == 0) return;
    uintptr_t a0 = (uintptr_t)ptr;
    uintptr_t a1 = a0 + size;
    for (int i = 0; i < SLOTS; i++) {
        if (i == skip_idx || !g_slots[i].ptr || g_slots[i].size == 0) continue;
        uintptr_t b0 = (uintptr_t)g_slots[i].ptr;
        uintptr_t b1 = b0 + g_slots[i].size;
        if (a0 < b1 && b0 < a1) {
            fprintf(stderr, "FAIL: overlapping allocations [%p..%p) and [%p..%p)\n",
                    (void *)a0, (void *)a1, (void *)b0, (void *)b1);
            exit(1);
        }
    }
}

static void check_deterministic_contracts(void) {
    /* 1. NULL and zero-size cases. */
    im_test_free(NULL);
    im_test__aligned_free(NULL);
    void *z = im_test_malloc(0);
    if (!z || ((uintptr_t)z & 15u) != 0) { fprintf(stderr, "FAIL: malloc(0)\n"); exit(1); }
    im_test_free(z);

    void *cz1 = im_test_calloc(0, 100);
    void *cz2 = im_test_calloc(100, 0);
    if (!cz1 || !cz2) { fprintf(stderr, "FAIL: calloc zero\n"); exit(1); }
    im_test_free(cz1);
    im_test_free(cz2);

    void *rn = im_test_realloc(NULL, 64);
    if (!rn || ((uintptr_t)rn & 15u) != 0) { fprintf(stderr, "FAIL: realloc(NULL, 64)\n"); exit(1); }
    void *rz = im_test_realloc(rn, 0);
    if (rz != NULL) { fprintf(stderr, "FAIL: realloc(p, 0) != NULL\n"); exit(1); }

    /* 2. calloc multiplication overflow. */
    *im_test__errno() = 0;
    if (im_test_calloc(SIZE_MAX / 2u + 2u, 2u) != NULL || *im_test__errno() != IM_ENOMEM) {
        fprintf(stderr, "FAIL: calloc overflow\n");
        exit(1);
    }

    /* 3. Alignment-overhead overflow. */
    *im_test__errno() = 0;
    if (im_test_aligned_alloc(4096u, SIZE_MAX - 16u) != NULL || *im_test__errno() != IM_ENOMEM) {
        fprintf(stderr, "FAIL: aligned_alloc overflow\n");
        exit(1);
    }

    /* 4. Non-power-of-2 and sub-pointer alignment rules. */
    *im_test__errno() = 0;
    if (im_test_aligned_alloc(3u, 32u) != NULL || *im_test__errno() != IM_EINVAL) {
        fprintf(stderr, "FAIL: aligned_alloc(3, 32)\n");
        exit(1);
    }
    void *sentinel = (void *)(uintptr_t)0xDEADBEEFULL;
    void *out = sentinel;
    if (im_test_posix_memalign(&out, 3u, 32u) != IM_EINVAL || out != sentinel) {
        fprintf(stderr, "FAIL: posix_memalign bad align\n");
        exit(1);
    }
    if (im_test_posix_memalign(&out, sizeof(void *) / 2u, 32u) != IM_EINVAL || out != sentinel) {
        fprintf(stderr, "FAIL: posix_memalign small align\n");
        exit(1);
    }

    /* 5. realloc OOM failure preserves existing block and bytes, and frees once cleanly. */
    unsigned char *orig = (unsigned char *)im_test_malloc(128);
    if (!orig) { fprintf(stderr, "FAIL: alloc orig\n"); exit(1); }
    for (size_t i = 0; i < 128; i++) orig[i] = (unsigned char)(i ^ 0x5Au);
    g_force_oom = 1;
    void *failed = im_test_realloc(orig, 4096);
    if (failed != NULL) { fprintf(stderr, "FAIL: realloc OOM returned non-NULL\n"); exit(1); }
    /* posix_memalign OOM leaves *memptr unchanged. */
    out = sentinel;
    if (im_test_posix_memalign(&out, 64u, 256u) != IM_ENOMEM || out != sentinel) {
        fprintf(stderr, "FAIL: posix_memalign OOM\n");
        exit(1);
    }
    g_force_oom = 0;
    for (size_t i = 0; i < 128; i++) {
        if (orig[i] != (unsigned char)(i ^ 0x5Au)) {
            fprintf(stderr, "FAIL: orig bytes corrupted after failed realloc\n");
            exit(1);
        }
    }
    im_test_free(orig);

    if (g_live_blocks != 0 || g_live_bytes != 0) {
        fprintf(stderr, "FAIL: leak after deterministic contracts (%zu blocks, %zu bytes)\n",
                g_live_blocks, g_live_bytes);
        exit(1);
    }
}

int main(void) {
    check_deterministic_contracts();

    static const size_t aligns[] = {8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096};
    const size_t n_aligns = sizeof(aligns) / sizeof(aligns[0]);
    size_t total_allocs = 0;

    while (total_allocs < 1000000u) {
        int idx = (int)(next_u64() % SLOTS);
        slot_t *s = &g_slots[idx];
        uint64_t op = next_u64() % 10u;

        if (s->ptr && (op < 5u)) {
            /* Verify tag integrity before freeing or reallocating. */
            if (s->size > 0) {
                if (s->ptr[0] != s->tag || (s->size > 1u && s->ptr[s->size - 1u] != (unsigned char)(s->tag ^ 0xFFu))) {
                    fprintf(stderr, "FAIL: corrupted slot at alloc %zu\n", total_allocs);
                    return 1;
                }
            }
            if (op == 0u && !s->aligned_api) {
                /* Realloc path: grow or shrink and verify prefix preserved. */
                size_t new_sz = (size_t)(next_u64() % 2048u) + 1u;
                size_t keep = s->size < new_sz ? s->size : new_sz;
                unsigned char *p = (unsigned char *)im_test_realloc(s->ptr, new_sz);
                if (!p || ((uintptr_t)p & (s->align - 1u)) != 0) {
                    fprintf(stderr, "FAIL: realloc misaligned or NULL at alloc %zu\n", total_allocs);
                    return 1;
                }
                if (keep > 0 && p[0] != s->tag) {
                    fprintf(stderr, "FAIL: realloc lost first byte at alloc %zu\n", total_allocs);
                    return 1;
                }
                if (keep == s->size && keep > 1u && p[keep - 1u] != (unsigned char)(s->tag ^ 0xFFu)) {
                    fprintf(stderr, "FAIL: realloc lost last byte at alloc %zu\n", total_allocs);
                    return 1;
                }
                s->ptr = p;
                s->size = new_sz;
                p[0] = s->tag;
                if (new_sz > 1u) p[new_sz - 1u] = (unsigned char)(s->tag ^ 0xFFu);
                check_no_overlap(p, new_sz, idx);
                total_allocs++;
                continue;
            }
            if (s->aligned_api) im_test__aligned_free(s->ptr);
            else im_test_free(s->ptr);
            s->ptr = NULL;
            s->size = 0;
        } else if (!s->ptr) {
            size_t align = aligns[next_u64() % n_aligns];
            size_t sz = (size_t)(next_u64() % 1024u) + 1u;
            unsigned char *p = NULL;
            int api = (int)(next_u64() % 5u);
            if (api == 0) {
                align = 16u;
                p = (unsigned char *)im_test_malloc(sz);
                s->aligned_api = 0;
            } else if (api == 1) {
                align = 16u;
                p = (unsigned char *)im_test_calloc(1u, sz);
                if (p && (p[0] != 0 || p[sz - 1u] != 0)) {
                    fprintf(stderr, "FAIL: calloc not zeroed at alloc %zu\n", total_allocs);
                    return 1;
                }
                s->aligned_api = 0;
            } else if (api == 2) {
                p = (unsigned char *)im_test_aligned_alloc(align, sz);
                s->aligned_api = 1;
            } else if (api == 3) {
                p = (unsigned char *)im_test__aligned_malloc(sz, align);
                s->aligned_api = 1;
            } else {
                void *out = NULL;
                int rc = im_test_posix_memalign(&out, align, sz);
                if (rc != 0) {
                    fprintf(stderr, "FAIL: posix_memalign failed (%d) at alloc %zu\n", rc, total_allocs);
                    return 1;
                }
                p = (unsigned char *)out;
                s->aligned_api = 0;
            }
            if (!p) {
                fprintf(stderr, "FAIL: allocation returned NULL at alloc %zu\n", total_allocs);
                return 1;
            }
            if (((uintptr_t)p & (align - 1u)) != 0) {
                fprintf(stderr, "FAIL: misaligned pointer %p for align %zu at alloc %zu\n",
                        (void *)p, align, total_allocs);
                return 1;
            }
            unsigned char tag = (unsigned char)((total_allocs ^ (size_t)idx) & 0xFFu);
            p[0] = tag;
            if (sz > 1u) p[sz - 1u] = (unsigned char)(tag ^ 0xFFu);
            s->ptr = p;
            s->size = sz;
            s->align = align;
            s->tag = tag;
            check_no_overlap(p, sz, idx);
            total_allocs++;
        }
    }

    for (int i = 0; i < SLOTS; i++) {
        if (g_slots[i].ptr) {
            if (g_slots[i].aligned_api) im_test__aligned_free(g_slots[i].ptr);
            else im_test_free(g_slots[i].ptr);
            g_slots[i].ptr = NULL;
        }
    }

    if (g_live_blocks != 0 || g_live_bytes != 0) {
        fprintf(stderr, "FAIL: leaked %zu blocks (%zu bytes)\n", g_live_blocks, g_live_bytes);
        return 1;
    }
    printf("alloc_test: %zu allocations + contracts OK (0 leaks)\n", total_allocs);
    return 0;
}
