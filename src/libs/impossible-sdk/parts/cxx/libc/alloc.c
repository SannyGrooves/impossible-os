/* C allocation routines mapped strictly onto im_alloc and im_free.
   No <windows.h>, no HeapAlloc, no C runtime. */
#include "im_libc.h"
#include <impossible/base.h>

#define IM_ALLOC_MAGIC 0x494D414C4C4F4331ULL /* "IMALLOC1" */
#define IM_MIN_ALIGN   16u

typedef struct {
    void *raw;
    size_t size;
    size_t align;
    uint64_t magic;
} im_alloc_hdr;

static bool im_is_pow2(size_t x) {
    return x != 0 && (x & (x - 1u)) == 0;
}

static void *im_alloc_aligned_impl(size_t alignment, size_t size) {
    if (!im_is_pow2(alignment)) {
        *IM_LIBC_SYM(_errno)() = IM_EINVAL;
        return NULL;
    }
    size_t eff_align = alignment < IM_MIN_ALIGN ? IM_MIN_ALIGN : alignment;
    size_t alloc_size = size == 0 ? 1u : size;
    size_t overhead = sizeof(im_alloc_hdr) + (eff_align - 1u);
    if (overhead < sizeof(im_alloc_hdr) || alloc_size > (SIZE_MAX - overhead)) {
        *IM_LIBC_SYM(_errno)() = IM_ENOMEM;
        return NULL;
    }
    size_t total = alloc_size + overhead;
    void *raw = im_alloc(total);
    if (!raw) {
        *IM_LIBC_SYM(_errno)() = IM_ENOMEM;
        return NULL;
    }
    uintptr_t base = (uintptr_t)raw + sizeof(im_alloc_hdr);
    uintptr_t aligned = (base + (eff_align - 1u)) & ~(uintptr_t)(eff_align - 1u);
    im_alloc_hdr *hdr = ((im_alloc_hdr *)aligned) - 1;
    hdr->raw = raw;
    hdr->size = size;
    hdr->align = eff_align;
    hdr->magic = IM_ALLOC_MAGIC;
    return (void *)aligned;
}

void *IM_LIBC_SYM(malloc)(size_t size) {
    return im_alloc_aligned_impl(IM_MIN_ALIGN, size);
}

void IM_LIBC_SYM(free)(void *ptr) {
    if (!ptr) return;
    im_alloc_hdr *hdr = ((im_alloc_hdr *)ptr) - 1;
    if (hdr->magic != IM_ALLOC_MAGIC) {
        __builtin_trap();
    }
    void *raw = hdr->raw;
    hdr->magic = 0;
    hdr->raw = NULL;
    hdr->size = 0;
    hdr->align = 0;
    im_free(raw);
}

void *IM_LIBC_SYM(calloc)(size_t nmemb, size_t size) {
    if (nmemb != 0 && size > SIZE_MAX / nmemb) {
        *IM_LIBC_SYM(_errno)() = IM_ENOMEM;
        return NULL;
    }
    /* im_alloc returns zero-initialized storage per <impossible/base.h>. */
    return im_alloc_aligned_impl(IM_MIN_ALIGN, nmemb * size);
}

void *IM_LIBC_SYM(realloc)(void *ptr, size_t size) {
    if (!ptr) {
        return IM_LIBC_SYM(malloc)(size);
    }
    if (size == 0) {
        IM_LIBC_SYM(free)(ptr);
        return NULL;
    }
    im_alloc_hdr *hdr = ((im_alloc_hdr *)ptr) - 1;
    if (hdr->magic != IM_ALLOC_MAGIC) {
        __builtin_trap();
    }
    void *next = im_alloc_aligned_impl(hdr->align, size);
    if (!next) {
        /* Preserve the existing allocation and its contents on failure. */
        return NULL;
    }
    size_t keep = hdr->size < size ? hdr->size : size;
    if (keep > 0) {
        memcpy(next, ptr, keep);
    }
    IM_LIBC_SYM(free)(ptr);
    return next;
}

void *IM_LIBC_SYM(aligned_alloc)(size_t alignment, size_t size) {
    if (!im_is_pow2(alignment)) {
        *IM_LIBC_SYM(_errno)() = IM_EINVAL;
        return NULL;
    }
    return im_alloc_aligned_impl(alignment, size);
}

void *IM_LIBC_SYM(_aligned_malloc)(size_t size, size_t alignment) {
    return IM_LIBC_SYM(aligned_alloc)(alignment, size);
}

void IM_LIBC_SYM(_aligned_free)(void *ptr) {
    IM_LIBC_SYM(free)(ptr);
}

int IM_LIBC_SYM(posix_memalign)(void **memptr, size_t alignment, size_t size) {
    if (!memptr || alignment < sizeof(void *) || !im_is_pow2(alignment)) {
        return IM_EINVAL;
    }
    void *p = im_alloc_aligned_impl(alignment, size);
    if (!p) {
        return IM_ENOMEM;
    }
    *memptr = p;
    return 0;
}
