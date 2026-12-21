/* held_file <read|replace|create> <path> <hold ms> [payload]: holds <path> with no sharing from this process, then
   reads it with im_read, or writes <payload> with im_write (replacing, or not). A thread releases the hold <hold ms>
   after the call has begun (0 holds nothing); a hold longer than the 2 s wait is kept until the call has returned.
   Prints "<result> <ms> <released> <digest>": the im_result, the milliseconds the call took, 0 when the hold was still
   in place when it returned, and the FNV-1a digest of the bytes read (0 for a write). */
#include <impossible/file.h>
#include <impossible/text.h>
#include <windows.h>

static LONG released; /* atomic: the release thread stores it, the caller loads it */
static HANDLE held, begun, returned;
static DWORD hold_ms;

static DWORD WINAPI release(void *unused) {
    (void)unused;
    WaitForSingleObject(begun, INFINITE); /* the hold is timed from the start of the call */
    Sleep(hold_ms);
    if (hold_ms > 2000) WaitForSingleObject(returned, INFINITE); /* longer than the wait: held until the call returned */
    __atomic_store_n(&released, 1, __ATOMIC_SEQ_CST); /* before the close: a 0 read after the call proves it returned while held */
    CloseHandle(held);
    return 0;
}

static uint64_t ms_now(void) {
    LARGE_INTEGER count, frequency;
    QueryPerformanceCounter(&count), QueryPerformanceFrequency(&frequency);
    uint64_t c = (uint64_t)count.QuadPart, f = (uint64_t)frequency.QuadPart;
    return c / f * 1000u + c % f * 1000u / f;
}

static bool number(const char *p, uint64_t *out) {
    uint64_t n = 0;
    if (!*p) return false;
    for (; *p; p++) {
        if (*p < '0' || *p > '9' || n > 600000) return false; /* ten minutes at most */
        n = n * 10 + (uint64_t)(*p - '0');
    }
    *out = n;
    return n <= 600000;
}

int im_main(void) {
    int count;
    char **args = im_args(&count);
    uint64_t ms = 0;
    if (!args || count < 4 || !number(args[3], &ms)) return 104;
    bool reading = im_equal(args[1], "read"), replacing = im_equal(args[1], "replace");
    if (!reading && !replacing && !im_equal(args[1], "create")) return 104;
    if (!reading && count < 5) return 104;
    HANDLE thread = NULL;
    if (ms) {
        wchar_t *wide = im_wide(args[2]);
        held = wide ? CreateFileW(wide, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
        im_free(wide);
        if (held == INVALID_HANDLE_VALUE) return 105;
        hold_ms = (DWORD)ms;
        begun = CreateEventW(NULL, TRUE, FALSE, NULL), returned = CreateEventW(NULL, TRUE, FALSE, NULL);
        thread = begun && returned ? CreateThread(NULL, 0, release, NULL, 0, NULL) : NULL;
        if (!thread) return 106;
    }
    char *data = NULL;
    size_t length = 0;
    uint64_t start = ms_now();
    if (begun) SetEvent(begun);
    im_result result = reading ? im_read(args[2], 64u << 20, &data, &length)
                               : im_write(args[2], args[4], im_length(args[4]), replacing, "held-file");
    uint64_t took = ms_now() - start;
    LONG done = __atomic_load_n(&released, __ATOMIC_SEQ_CST);
    if (returned) SetEvent(returned);
    uint64_t digest = 0;
    if (result == IM_OK && reading) {
        digest = 14695981039346656037ull;
        for (size_t i = 0; i < length; i++) digest = (digest ^ (unsigned char)data[i]) * 1099511628211ull;
    }
    im_free(data);
    im_text out = {0};
    im_add_number(&out, (uint64_t)result, 0), im_add(&out, " "), im_add_number(&out, took, 0), im_add(&out, done ? " 1 " : " 0 ");
    im_add_number(&out, digest, 0), im_add(&out, "\n");
    bool good = !out.failed && im_print(out.data);
    im_text_free(&out);
    if (thread) WaitForSingleObject(thread, INFINITE), CloseHandle(thread), CloseHandle(begun), CloseHandle(returned);
    im_args_free(args);
    return good ? 0 : 3;
}
