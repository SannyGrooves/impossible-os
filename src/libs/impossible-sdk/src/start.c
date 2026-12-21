#include <impossible/base.h>
#include <windows.h>

typedef void (*im_init_fn)(void);
extern im_init_fn __CTOR_LIST__[];
__attribute__((used, section(".CRT$XCA"))) static im_init_fn __im_crt_xca[1] = {0};
__attribute__((used, section(".CRT$XCZ"))) static im_init_fn __im_crt_xcz[1] = {0};

static im_init_fn g_im_tls_exit_runner = NULL;
static im_init_fn g_im_atexit_runner = NULL;
static int g_im_immediate_exit = 0;

void __im_set_tls_exit_runner(im_init_fn fn) {
    __atomic_store_n(&g_im_tls_exit_runner, fn, __ATOMIC_RELEASE);
}

void __im_set_atexit_runner(im_init_fn fn) {
    __atomic_store_n(&g_im_atexit_runner, fn, __ATOMIC_RELEASE);
}

void __im_mark_immediate_exit(void) {
    __atomic_store_n(&g_im_immediate_exit, 1, __ATOMIC_RELEASE);
}

bool __im_is_immediate_exit(void) {
    return __atomic_load_n(&g_im_immediate_exit, __ATOMIC_ACQUIRE) != 0;
}

static void im_run_constructors(void) {
    /* MinGW PE64 .ctors ABI: x86_64-w64-mingw32-clang emits priorities 101..65534 in
       .ctors.<65535-P> (before all defaults) and priority 65535 in .ctors after its own
       TU's defaults, with intra-TU entries reversed so walking __CTOR_LIST__ backwards
       (count down to 1) runs ascending priorities and intra-TU declaration order. */
    uintptr_t first = (uintptr_t)__CTOR_LIST__[0];
    size_t count = 0u;
    if (first == (uintptr_t)-1) {
        while (__CTOR_LIST__[count + 1u] != NULL) count++;
    } else {
        count = (size_t)first;
    }
    for (size_t i = count; i >= 1u; i--) {
        if (__CTOR_LIST__[i] != NULL) __CTOR_LIST__[i]();
    }
    /* Run MSVC-style .CRT$XCU initializers in forward order. */
    uintptr_t cur = (uintptr_t)&__im_crt_xca[1];
    uintptr_t end = (uintptr_t)&__im_crt_xcz[0];
    while (cur + sizeof(im_init_fn) <= end) {
        im_init_fn fn = *(const im_init_fn *)cur;
        if (fn) fn();
        cur += sizeof(im_init_fn);
    }
}

void __im_run_normal_exit(void) {
    im_init_fn tls_fn = __atomic_load_n(&g_im_tls_exit_runner, __ATOMIC_ACQUIRE);
    if (tls_fn) tls_fn();
    im_init_fn atexit_fn = __atomic_load_n(&g_im_atexit_runner, __ATOMIC_ACQUIRE);
    if (atexit_fn) atexit_fn();
    /* Normal cleanup has finished; suppress post-ExitProcess FLS user TLS callbacks. */
    __im_mark_immediate_exit();
}

__attribute__((noreturn)) void __im_exit_process(int code) {
    ExitProcess((UINT)code);
}

/* The linker's entry point: there is no C runtime. */
__attribute__((noreturn)) void impossible_start(void) {
    im_run_constructors();
    int code = im_main();
    __im_run_normal_exit();
    ExitProcess((UINT)code);
}

void *im_alloc(size_t bytes) {
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes);
}

void im_free(void *memory) {
    if (memory) HeapFree(GetProcessHeap(), 0, memory);
}

/* Steps over one argument. A backslash before a quote makes it an ordinary
   character, except in the program name, where Windows has no escapes. */
static const wchar_t *skip(const wchar_t *at, bool escapes) {
    size_t slashes = 0;
    for (bool quoted = false; *at && (quoted || (*at != L' ' && *at != L'\t')); at++) {
        if (*at == L'"' && !(escapes && slashes % 2)) quoted = !quoted;
        slashes = *at == L'\\' ? slashes + 1 : 0;
    }
    return at;
}

const char *im_version(void) {
    return IMPOSSIBLE_SDK_VERSION;
}

const wchar_t *im_command_line(void) {
    const wchar_t *at = skip(GetCommandLineW(), false);
    while (*at == L' ' || *at == L'\t') at++;
    return at;
}

im_instance_result im_instance_acquire(const wchar_t *name, im_instance **out) {
    if (!out || !name || !*name) return IM_INSTANCE_ERROR;
    static const wchar_t prefix[] = L"Local\\Impossible.";
    wchar_t path[260];
    size_t n = 0;
    while (prefix[n]) {
        path[n] = prefix[n];
        ++n;
    }
    for (size_t i = 0; name[i]; ++i) {
        if (i >= 239 || name[i] == L'\\') return IM_INSTANCE_ERROR;
        path[n++] = name[i];
    }
    path[n] = 0;
    /* The name exists while the winning handle lives. Never inherit it in child processes. */
    HANDLE handle = CreateEventW(NULL, TRUE, FALSE, path);
    if (!handle) return IM_INSTANCE_ERROR;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(handle);
        return IM_INSTANCE_BUSY;
    }
    *out = (im_instance *)handle;
    return IM_INSTANCE_ACQUIRED;
}

bool im_instance_release(im_instance *claim) {
    return claim && CloseHandle((HANDLE)claim) != 0;
}

bool im_has_argument(const wchar_t *argument) {
    const wchar_t *at = im_command_line();
    while (*at) {
        while (*at == L' ' || *at == L'\t') at++;
        const wchar_t *end = at, *want = argument;
        while (*want && *end == *want) end++, want++;
        if (end != at && !*want && (!*end || *end == L' ' || *end == L'\t')) return true;
        at = skip(at, true);
    }
    return false;
}
