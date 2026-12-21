/* Emulated thread-local storage (__emutls_get_address) over §4 TLS keys (D09 T01 §5/§6).
   Each thread's TLS variable storage is allocated on first access and automatically freed on
   thread exit by the FLS destructor registered via __libcpp_tls_create. Zero Windows headers. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <impossible/base.h>
#include <impossible/thread.h>

extern void __im_set_emutls_exit_hook(void (*fn)(void));

typedef struct im_emutls_control {
    size_t size;
    size_t align;
    union {
        uintptr_t offset;
        void *ptr;
    } object;
    void *templ;
} im_emutls_control;

typedef struct im_thread_dtor_node {
    void (*dtor)(void *);
    void *obj;
    struct im_thread_dtor_node *next;
} im_thread_dtor_node;

typedef struct im_emutls_array {
    size_t cap;
    void **slots;
    im_thread_dtor_node *atexit_head;
} im_emutls_array;

void *__dso_handle = (void *)&__dso_handle;

static im_mutex g_emutls_mu = IM_MUTEX_INIT;
static im_once g_emutls_once = IM_ONCE_INIT;
static im_tls_key g_emutls_key = 0;
static uintptr_t g_emutls_next_idx = 0;
static bool g_emutls_key_ready = false;

static void im_emutls_free_aligned(void *ptr) {
    if (!ptr) return;
    void *raw = ((void **)ptr)[-1];
    im_free(raw);
}

static void *im_emutls_alloc_aligned(size_t size, size_t align) {
    if (align < sizeof(void *)) align = sizeof(void *);
    if (size == 0u) size = 1u;
    size_t extra = align - 1u + sizeof(void *);
    if (size > SIZE_MAX - extra) return NULL;
    unsigned char *raw = (unsigned char *)im_alloc(size + extra);
    if (!raw) return NULL;
    uintptr_t base = (uintptr_t)(raw + sizeof(void *));
    uintptr_t aligned = (base + (align - 1u)) & ~(uintptr_t)(align - 1u);
    ((void **)aligned)[-1] = raw;
    return (void *)aligned;
}

static void im_emutls_free_array(im_emutls_array *arr) {
    if (!arr) return;
    /* Run non-trivial thread_local destructors in LIFO order before freeing TLS backing storage. */
    while (arr->atexit_head) {
        im_thread_dtor_node *node = arr->atexit_head;
        arr->atexit_head = node->next;
        void (*fn)(void *) = node->dtor;
        void *arg = node->obj;
        im_free(node);
        if (fn) fn(arg);
    }
    for (size_t i = 0; i < arr->cap; i++) {
        if (arr->slots[i]) {
            im_emutls_free_aligned(arr->slots[i]);
        }
    }
    im_free(arr->slots);
    im_free(arr);
}

static void im_emutls_drain_current_thread(void) {
    if (!g_emutls_key_ready) return;
    im_emutls_array *arr = (im_emutls_array *)im_tls_get(g_emutls_key);
    if (!arr) return;
    /* Drain LIFO destructors while g_emutls_key still holds arr, then clear FLS before freeing. */
    while (arr->atexit_head) {
        im_thread_dtor_node *node = arr->atexit_head;
        arr->atexit_head = node->next;
        void (*fn)(void *) = node->dtor;
        void *arg = node->obj;
        im_free(node);
        if (fn) fn(arg);
    }
    (void)im_tls_set(g_emutls_key, NULL);
    for (size_t i = 0; i < arr->cap; i++) {
        if (arr->slots[i]) {
            im_emutls_free_aligned(arr->slots[i]);
        }
    }
    im_free(arr->slots);
    im_free(arr);
}

extern bool __im_is_immediate_exit(void);

static void im_emutls_thread_dtor(void *raw) {
    /* Suppress user thread_local destructors when Windows runs FLS callbacks during _Exit. */
    if (__im_is_immediate_exit()) return;
    im_emutls_free_array((im_emutls_array *)raw);
}

static _Noreturn void im_emutls_fatal(void) {
    __builtin_trap();
}

extern void __im_set_tls_exit_runner(void (*fn)(void));

static void im_emutls_init_key(void *ctx) {
    (void)ctx;
    if (im_tls_create(&g_emutls_key, im_emutls_thread_dtor) == IM_STATUS_OK) {
        g_emutls_key_ready = true;
        __im_set_emutls_exit_hook(im_emutls_drain_current_thread);
        __im_set_tls_exit_runner(im_emutls_drain_current_thread);
    }
}

static im_emutls_array *im_emutls_thread_array(void) {
    (void)im_once_run(&g_emutls_once, im_emutls_init_key, NULL);
    if (!g_emutls_key_ready) return NULL;
    im_emutls_array *arr = (im_emutls_array *)im_tls_get(g_emutls_key);
    if (!arr) {
        arr = (im_emutls_array *)im_alloc(sizeof(*arr));
        if (!arr) return NULL;
        if (im_tls_set(g_emutls_key, arr) != IM_STATUS_OK) {
            im_free(arr);
            return NULL;
        }
    }
    return arr;
}

int __cxa_thread_atexit(void (*dtor)(void *), void *obj, void *dso_symbol) {
    (void)dso_symbol;
    if (!dtor) return 0;
    im_emutls_array *arr = im_emutls_thread_array();
    if (!arr) im_emutls_fatal();
    im_thread_dtor_node *node = (im_thread_dtor_node *)im_alloc(sizeof(*node));
    if (!node) im_emutls_fatal();
    node->dtor = dtor;
    node->obj = obj;
    node->next = arr->atexit_head;
    arr->atexit_head = node;
    return 0;
}

void *__emutls_get_address(im_emutls_control *ctrl) {
    if (!ctrl) im_emutls_fatal();
    im_emutls_array *arr = im_emutls_thread_array();
    if (!arr) im_emutls_fatal();

    uintptr_t idx = __atomic_load_n(&ctrl->object.offset, __ATOMIC_ACQUIRE);
    if (idx == 0u) {
        (void)im_mutex_lock(&g_emutls_mu);
        idx = __atomic_load_n(&ctrl->object.offset, __ATOMIC_RELAXED);
        if (idx == 0u) {
            idx = ++g_emutls_next_idx;
            __atomic_store_n(&ctrl->object.offset, idx, __ATOMIC_RELEASE);
        }
        (void)im_mutex_unlock(&g_emutls_mu);
    }

    size_t slot = (size_t)(idx - 1u);
    if (slot >= arr->cap) {
        size_t new_cap = arr->cap ? arr->cap * 2u : 16u;
        while (new_cap <= slot) {
            if (new_cap > (SIZE_MAX / 2u) / sizeof(void *)) im_emutls_fatal();
            new_cap *= 2u;
        }
        void **new_slots = (void **)im_alloc(new_cap * sizeof(void *));
        if (!new_slots) im_emutls_fatal();
        if (arr->slots) {
            memcpy(new_slots, arr->slots, arr->cap * sizeof(void *));
            im_free(arr->slots);
        }
        arr->slots = new_slots;
        arr->cap = new_cap;
    }
    if (!arr->slots[slot]) {
        void *mem = im_emutls_alloc_aligned(ctrl->size, ctrl->align);
        if (!mem) im_emutls_fatal();
        if (ctrl->templ && ctrl->size > 0u) {
            memcpy(mem, ctrl->templ, ctrl->size);
        }
        arr->slots[slot] = mem;
    }
    return arr->slots[slot];
}
