/* Process-exit handler registry (atexit, __cxa_atexit, __cxa_finalize, exit, _Exit) for ImpossibleCxx (D09 T01 §7).
   Zero <windows.h>, dynamic LIFO list with tagged callback union, synchronized drain ownership,
   and non-zero OOM return leaving prior registrations intact. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <impossible/base.h>
#include "threading_abi.h"

extern void __im_set_atexit_runner(void (*fn)(void));
extern void __im_run_normal_exit(void);
extern void __im_mark_immediate_exit(void);
extern __attribute__((noreturn)) void __im_exit_process(int code);

typedef struct im_atexit_node {
    bool has_arg;
    union {
        void (*plain)(void);
        void (*cxa)(void *);
    } fn;
    void *arg;
    void *dso;
    struct im_atexit_node *next;
} im_atexit_node;

static __libcpp_mutex_t g_atexit_mu;
static __libcpp_condvar_t g_atexit_cv;
static im_atexit_node *g_atexit_head = NULL;
static uint64_t g_atexit_gen = 0ULL;
static __libcpp_thread_id g_drain_owner = 0ULL;
static size_t g_drain_depth = 0u;
static size_t g_drain_wait_entries = 0u;

/* Monotonic count of threads that blocked waiting for another thread's __cxa_finalize drain. */
size_t __im_atexit_drain_wait_count(void) {
    return __atomic_load_n(&g_drain_wait_entries, __ATOMIC_ACQUIRE);
}

void __cxa_finalize(void *dso) {
    __libcpp_thread_id self = __libcpp_thread_get_current_id();
    (void)__libcpp_mutex_lock(&g_atexit_mu);
    while (g_drain_owner != 0ULL && g_drain_owner != self) {
        __atomic_fetch_add(&g_drain_wait_entries, 1u, __ATOMIC_RELEASE);
        (void)__libcpp_condvar_wait(&g_atexit_cv, &g_atexit_mu);
    }
    g_drain_owner = self;
    g_drain_depth++;

    im_atexit_node **pp = &g_atexit_head;
    for (;;) {
        im_atexit_node *target = NULL;
        while (*pp) {
            if (dso == NULL || (*pp)->dso == dso) {
                target = *pp;
                *pp = target->next;
                g_atexit_gen++;
                break;
            }
            pp = &(*pp)->next;
        }
        if (!target) break;

        bool has_arg = target->has_arg;
        void (*plain_fn)(void) = has_arg ? NULL : target->fn.plain;
        void (*cxa_fn)(void *) = has_arg ? target->fn.cxa : NULL;
        void *arg = target->arg;
        im_free(target);
        uint64_t gen_before = g_atexit_gen;

        /* Unlock around the callback so nested atexit/__cxa_atexit registrations succeed,
           while g_drain_owner prevents another thread from interleaving into the drain. */
        (void)__libcpp_mutex_unlock(&g_atexit_mu);
        if (has_arg) {
            if (cxa_fn) cxa_fn(arg);
        } else {
            if (plain_fn) plain_fn();
        }
        (void)__libcpp_mutex_lock(&g_atexit_mu);
        /* Restart from the head if any registration or removal happened during the callback. */
        if (g_atexit_gen != gen_before) {
            pp = &g_atexit_head;
        }
    }

    g_drain_depth--;
    if (g_drain_depth == 0u) {
        g_drain_owner = 0ULL;
        (void)__libcpp_condvar_broadcast(&g_atexit_cv);
    }
    (void)__libcpp_mutex_unlock(&g_atexit_mu);
}

static void im_run_atexit_handlers(void) {
    __cxa_finalize(NULL);
}

int atexit(void (*func)(void)) {
    if (!func) return -1;
    im_atexit_node *node = (im_atexit_node *)im_alloc(sizeof(*node));
    if (!node) return -1;
    node->has_arg = false;
    node->fn.plain = func;
    node->arg = NULL;
    node->dso = NULL;

    (void)__libcpp_mutex_lock(&g_atexit_mu);
    node->next = g_atexit_head;
    g_atexit_head = node;
    g_atexit_gen++;
    __im_set_atexit_runner(im_run_atexit_handlers);
    (void)__libcpp_mutex_unlock(&g_atexit_mu);
    return 0;
}

int __cxa_atexit(void (*func)(void *), void *arg, void *dso_handle) {
    if (!func) return -1;
    im_atexit_node *node = (im_atexit_node *)im_alloc(sizeof(*node));
    if (!node) return -1;
    node->has_arg = true;
    node->fn.cxa = func;
    node->arg = arg;
    node->dso = dso_handle;

    (void)__libcpp_mutex_lock(&g_atexit_mu);
    node->next = g_atexit_head;
    g_atexit_head = node;
    g_atexit_gen++;
    __im_set_atexit_runner(im_run_atexit_handlers);
    (void)__libcpp_mutex_unlock(&g_atexit_mu);
    return 0;
}

__attribute__((noreturn)) void exit(int status) {
    __im_run_normal_exit();
    __im_exit_process(status);
}

__attribute__((noreturn)) void _Exit(int status) {
    __im_mark_immediate_exit();
    __im_exit_process(status);
}
