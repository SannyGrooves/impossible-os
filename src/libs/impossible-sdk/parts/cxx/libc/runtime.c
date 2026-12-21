/* Per-thread errno, abort and diagnostic output for the C++ runtime.
   Zero <windows.h>, zero C runtime imports, zero PE TLS directory. */
#include "im_libc.h"
#include <impossible/base.h>
#include <stdatomic.h>

/* Per-thread errno storage keyed by (TEB pointer gs:[0x30], Thread ID gs:[0x48])
   on Windows x86_64. When a thread exits and Windows reuses its TEB for a new
   worker, the new Thread ID reclaims the same slot in-place with errno reset to 0. */
#if defined(_WIN32) && defined(__x86_64__)

#define IM_ERRNO_STATIC_SLOTS 4096u

typedef struct {
    _Atomic uintptr_t teb;
    _Atomic uint64_t tid;
    int value;
} im_errno_slot;

typedef struct im_errno_node {
    uintptr_t teb;
    uint64_t tid;
    int value;
    struct im_errno_node *next;
} im_errno_node;

static im_errno_slot im_errno_slots[IM_ERRNO_STATIC_SLOTS];
static _Atomic int im_errno_lock = 0;
static im_errno_node *im_errno_overflow = NULL;

static uintptr_t im_current_teb(void) {
    uintptr_t teb = 0;
    __asm__ volatile("movq %%gs:0x30, %0" : "=r"(teb));
    return teb ? teb : 1u;
}

static uint64_t im_current_tid(void) {
    uint64_t tid = 0;
    __asm__ volatile("movq %%gs:0x48, %0" : "=r"(tid));
    return tid ? tid : 1u;
}

static void im_spin_lock(void) {
    while (atomic_exchange_explicit(&im_errno_lock, 1, memory_order_acquire) != 0) {
        __asm__ volatile("pause");
    }
}

static void im_spin_unlock(void) {
    atomic_store_explicit(&im_errno_lock, 0, memory_order_release);
}

int *IM_LIBC_SYM(_errno)(void) {
    uintptr_t teb = im_current_teb();
    uint64_t tid = im_current_tid();
    size_t start = (size_t)((teb >> 6) ^ (teb >> 16)) & (IM_ERRNO_STATIC_SLOTS - 1u);

    for (size_t i = 0; i < IM_ERRNO_STATIC_SLOTS; i++) {
        size_t idx = (start + i) & (IM_ERRNO_STATIC_SLOTS - 1u);
        uintptr_t cur_teb = atomic_load_explicit(&im_errno_slots[idx].teb, memory_order_acquire);
        if (cur_teb == teb) {
            uint64_t cur_tid = atomic_load_explicit(&im_errno_slots[idx].tid, memory_order_relaxed);
            if (cur_tid != tid) {
                /* TEB reused by a replacement thread: reset errno to 0 in place. */
                im_errno_slots[idx].value = 0;
                atomic_store_explicit(&im_errno_slots[idx].tid, tid, memory_order_release);
            }
            return &im_errno_slots[idx].value;
        }
        if (cur_teb == 0) {
            uintptr_t expected = 0;
            if (atomic_compare_exchange_strong_explicit(
                    &im_errno_slots[idx].teb, &expected, teb,
                    memory_order_acq_rel, memory_order_acquire)) {
                im_errno_slots[idx].value = 0;
                atomic_store_explicit(&im_errno_slots[idx].tid, tid, memory_order_release);
                return &im_errno_slots[idx].value;
            }
            if (expected == teb) {
                uint64_t cur_tid = atomic_load_explicit(&im_errno_slots[idx].tid, memory_order_relaxed);
                if (cur_tid != tid) {
                    im_errno_slots[idx].value = 0;
                    atomic_store_explicit(&im_errno_slots[idx].tid, tid, memory_order_release);
                }
                return &im_errno_slots[idx].value;
            }
        }
    }

    /* Overflow list for >1024 simultaneously live threads; reclaims by TEB match. */
    im_spin_lock();
    for (im_errno_node *n = im_errno_overflow; n; n = n->next) {
        if (n->teb == teb) {
            if (n->tid != tid) {
                n->value = 0;
                n->tid = tid;
            }
            int *p = &n->value;
            im_spin_unlock();
            return p;
        }
    }
    im_errno_node *node = (im_errno_node *)im_alloc(sizeof(im_errno_node));
    if (!node) {
        im_spin_unlock();
        /* Never alias another thread's errno on OOM: fail fast instead. */
        __builtin_trap();
    }
    node->teb = teb;
    node->tid = tid;
    node->value = 0;
    node->next = im_errno_overflow;
    im_errno_overflow = node;
    int *p = &node->value;
    im_spin_unlock();
    return p;
}

#else

static _Thread_local int im_tls_errno = 0;

int *IM_LIBC_SYM(_errno)(void) {
    return &im_tls_errno;
}

#endif

#ifndef IM_LIBC_PREFIX

__attribute__((noreturn)) void abort(void) {
    __builtin_trap();
}

void _assert(const char *message, const char *file, unsigned line) {
    char buf[256];
    int n = IM_LIBC_SYM(snprintf)(buf, sizeof(buf), "assertion failed: %s (%s:%u)\n",
                                  message ? message : "", file ? file : "", line);
    if (n > 0) im_print(buf);
    abort();
}

char *getenv(const char *name) {
    (void)name;
    return NULL;
}

/* Diagnostic FILE* streams routed through im_print (Tier 0, zero CRT). */
static unsigned char im_iob_streams[3];

void *__acrt_iob_func(unsigned index) {
    if (index > 2u) index = 2u;
    return &im_iob_streams[index];
}

int fflush(void *stream) {
    (void)stream;
    return 0;
}

int fputc(int c, void *stream) {
    (void)stream;
    char ch[2] = {(char)c, '\0'};
    return im_print(ch) ? (unsigned char)c : -1;
}

int fputs(const char *s, void *stream) {
    (void)stream;
    if (!s) return -1;
    return im_print(s) ? 0 : -1;
}

size_t fwrite(const void *ptr, size_t size, size_t nmemb, void *stream) {
    (void)stream;
    if (!ptr || size == 0 || nmemb == 0) return 0;
    const char *p = (const char *)ptr;
    size_t total = size * nmemb;
    char chunk[256];
    size_t sent = 0;
    while (sent < total) {
        if (p[sent] == '\0') {
            /* im_print writes NUL-terminated UTF-8 text and cannot emit raw NUL bytes. */
            break;
        }
        size_t take = 0;
        while (sent + take < total && take < sizeof(chunk) - 1u && p[sent + take] != '\0') {
            chunk[take] = p[sent + take];
            take++;
        }
        /* Do not split a multi-byte UTF-8 sequence across chunk boundaries. */
        if (sent + take < total && p[sent + take] != '\0' &&
            (((unsigned char)p[sent + take] & 0xC0u) == 0x80u)) {
            size_t back = take;
            while (back > 0u && (((unsigned char)chunk[back - 1u] & 0xC0u) == 0x80u)) {
                back--;
            }
            if (back > 0u && (((unsigned char)chunk[back - 1u] & 0xC0u) == 0xC0u)) {
                back--;
            }
            if (back > 0u) {
                take = back;
            }
        }
        chunk[take] = '\0';
        if (!im_print(chunk)) break;
        sent += take;
    }
    return sent / size;
}

static size_t im_nul_clamped_len(const char *buf, size_t limit) {
    size_t k = 0;
    while (k < limit && buf[k] != '\0') k++;
    return k;
}

int vfprintf(void *stream, const char *fmt, va_list ap) {
    (void)stream;
    va_list ap_copy;
    va_copy(ap_copy, ap);
    char stack_buf[512];
    int n = IM_LIBC_SYM(vsnprintf)(stack_buf, sizeof(stack_buf), fmt, ap);
    if (n < 0) {
        va_end(ap_copy);
        return -1;
    }
    if ((size_t)n < sizeof(stack_buf)) {
        va_end(ap_copy);
        size_t actual = im_nul_clamped_len(stack_buf, (size_t)n);
        return im_print(stack_buf) ? (int)actual : -1;
    }
    char *heap_buf = (char *)im_alloc((size_t)n + 1u);
    if (!heap_buf) {
        va_end(ap_copy);
        size_t actual = im_nul_clamped_len(stack_buf, sizeof(stack_buf) - 1u);
        if (!im_print(stack_buf)) return -1;
        return (int)actual;
    }
    int n2 = IM_LIBC_SYM(vsnprintf)(heap_buf, (size_t)n + 1u, fmt, ap_copy);
    va_end(ap_copy);
    if (n2 < 0) {
        im_free(heap_buf);
        return -1;
    }
    size_t actual = im_nul_clamped_len(heap_buf, (size_t)n2);
    bool ok = im_print(heap_buf);
    im_free(heap_buf);
    return ok ? (int)actual : -1;
}

int fprintf(void *stream, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vfprintf(stream, fmt, ap);
    va_end(ap);
    return n;
}

#endif
