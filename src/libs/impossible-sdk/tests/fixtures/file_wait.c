/* file_wait <case> <path>: src/file.c built with a controlled clock, Sleep, CreateFileW, ReadFile and GetLastError, so
   every try of a wait is seen. Each Sleep moves the clock on by a set step (no real time passes). A hold this program
   keeps on its own file (an open with no sharing, which refuses every other open, its own too) can be released at a set
   clock time, and a lock on a range is simulated: a read that reaches its offset is refused with ERROR_LOCK_VIOLATION
   until a set clock time. Prints "<im_result> <opens of the file> <sleeps> <reads refused> <sleeps not of 4 ms>" and
   exits 0, or exits 104 for an unknown case. A read whose bytes are not the file's gives im_result 99. */
#include <impossible/file.h>
#include <impossible/text.h>
#include <windows.h>

static uint64_t clock_ms, step_ms = 4, release_at, lock_at, unlock_at, delivered;
static unsigned sleeps, opens, refused_reads, odd_sleeps;
static DWORD fake_error; /* the error of a simulated refusal, for the GetLastError after it */
static HANDLE held = INVALID_HANDLE_VALUE;
static const wchar_t *watched;

static void release_if_due(void) {
    if (held != INVALID_HANDLE_VALUE && release_at && clock_ms >= release_at) CloseHandle(held), held = INVALID_HANDLE_VALUE;
}
static void fake_sleep(DWORD ms) { odd_sleeps += ms != 4, sleeps++, clock_ms += step_ms, release_if_due(); }
static DWORD fake_last_error(void) {
    DWORD error = fake_error ? fake_error : GetLastError();
    fake_error = 0;
    return error;
}
/* A read that would take in the byte at lock_at is refused until unlock_at; what was read before it stays read. */
static BOOL locked_read(HANDLE file, void *into, DWORD most, DWORD *got, OVERLAPPED *overlapped) {
    if (lock_at && clock_ms < unlock_at && delivered <= lock_at && lock_at < delivered + most) {
        refused_reads++, *got = 0, fake_error = ERROR_LOCK_VIOLATION;
        return FALSE;
    }
    BOOL good = ReadFile(file, into, most, got, overlapped);
    if (good) delivered += *got;
    return good;
}
static BOOL fake_counter(LARGE_INTEGER *count) { return count->QuadPart = (LONGLONG)(clock_ms * 1000u), TRUE; }
static BOOL fake_frequency(LARGE_INTEGER *frequency) { return frequency->QuadPart = 1000000, TRUE; }
static bool same_wide(const wchar_t *a, const wchar_t *b) {
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}
static HANDLE counted_open(const wchar_t *name, DWORD access, DWORD share, SECURITY_ATTRIBUTES *security, DWORD how, DWORD flags,
                           HANDLE from) {
    if (watched && same_wide(name, watched)) opens++;
    return CreateFileW(name, access, share, security, how, flags, from);
}
#define Sleep fake_sleep
#define QueryPerformanceCounter fake_counter
#define QueryPerformanceFrequency fake_frequency
#define CreateFileW counted_open
#define ReadFile locked_read
#define GetLastError fake_last_error
#include "../../src/file.c"
#undef CreateFileW
#undef ReadFile
#undef GetLastError

static void hold(const char *path) {
    wchar_t *wide = im_wide(path);
    held = wide ? CreateFileW(wide, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
    im_free(wide);
}

static void put_bytes(const char *path, const void *bytes, size_t length) {
    wchar_t *wide = im_wide(path);
    HANDLE file = wide ? CreateFileW(wide, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL) : INVALID_HANDLE_VALUE;
    DWORD wrote = 0;
    if (file != INVALID_HANDLE_VALUE) WriteFile(file, bytes, (DWORD)length, &wrote, NULL), CloseHandle(file);
    im_free(wide);
}
static void put(const char *path, const char *text) { put_bytes(path, text, im_length(text)); }

enum { BIG = 1 << 20 };
static uint32_t *big; /* 1 MiB, every 4 bytes distinct */
static void put_big(const char *path) {
    big = im_alloc(BIG);
    if (big) {
        for (uint32_t i = 0; i < BIG / 4; i++) big[i] = i;
        put_bytes(path, big, BIG);
    }
}

int im_main(void) {
    int count;
    char **args = im_args(&count);
    if (!args || count < 3) return 104;
    const char *which = args[1], *path = args[2]; /* path: a file in a fresh folder of the test's */
    wchar_t *wide = im_wide(path);
    watched = wide;
    put(path, "old bytes");
    char *data = NULL;
    size_t length = 0;
    im_result result;
    if (im_equal(which, "read-held")) hold(path), result = im_read(path, 100, &data, &length);
    else if (im_equal(which, "read-released")) hold(path), release_at = 1000, result = im_read(path, 100, &data, &length);
    else if (im_equal(which, "read-released-past-the-wait")) {
        /* Steps of 7 ms wake at 1995 and then 2002: the hold ends during the sleep that crosses the 2 s wait, so a try
           after waking would succeed, and none may be made. */
        step_ms = 7, release_at = 2001, hold(path), result = im_read(path, 100, &data, &length);
    } else if (im_equal(which, "read-missing")) {
        im_text other = {0};
        im_add(&other, path), im_add(&other, ".missing");
        wchar_t *missing = im_wide(other.data);
        watched = missing; /* its opens are the ones counted */
        result = im_read(other.data, 100, &data, &length);
        watched = wide, im_free(missing), im_text_free(&other);
    } else if (im_equal(which, "read-locked") || im_equal(which, "read-locked-past-the-wait")) {
        /* a lock past the first part a read takes: the prefix is read, then the locked part is refused */
        put_big(path), lock_at = 600000, unlock_at = im_equal(which, "read-locked") ? 1000 : 1000000;
        result = big ? im_read(path, BIG, &data, &length) : IM_FAILED;
        if (result == IM_OK && !(length == BIG && !memcmp(data, big, BIG))) result = (im_result)99;
        im_free(data), data = NULL;
    } else if (im_equal(which, "read-held-then-locked")) {
        /* one wait from the first refusal of the open to the end of the read: held until 1 s, then a range locked until
           2.5 s, so the read fails at 2 s from the first refusal, not 2 s after the open */
        put_big(path), hold(path), release_at = 1000, lock_at = 600000, unlock_at = 2500;
        result = big ? im_read(path, BIG, &data, &length) : IM_FAILED;
        im_free(data), data = NULL;
    } else if (im_equal(which, "replace-released")) hold(path), release_at = 1000, result = im_write(path, "new bytes", 9, true, "w");
    else if (im_equal(which, "create-taken")) hold(path), result = im_write(path, "new bytes", 9, false, "w");
    else return 104;
    if (result == IM_OK && data && !(length == 9 && !memcmp(data, "old bytes", 9))) result = (im_result)99; /* read wrong bytes */
    im_free(data), im_free(big);
    if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
    im_text out = {0};
    im_add_number(&out, (uint64_t)result, 0), im_add(&out, " "), im_add_number(&out, opens, 0), im_add(&out, " ");
    im_add_number(&out, sleeps, 0), im_add(&out, " "), im_add_number(&out, refused_reads, 0), im_add(&out, " ");
    im_add_number(&out, odd_sleeps, 0), im_add(&out, "\n");
    bool good = !out.failed && im_print(out.data);
    im_text_free(&out), im_free(wide), im_args_free(args);
    return good ? 0 : 3;
}
