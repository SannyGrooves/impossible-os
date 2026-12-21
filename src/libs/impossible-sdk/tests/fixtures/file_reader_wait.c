/* file_reader_wait <case> <path>: src/file.c built with Sleep, CreateFileW, ReadFile and GetLastError hooks so
   every open, sleep and ReadFile chunk of im_file_reader_* is counted. Prints:
   "<status> <opens> <sleeps> <reads> <reads_on_open> <max_req> <got_or_bytes>". */
#include <impossible/file.h>
#include <impossible/text.h>
#include <windows.h>

static unsigned sleeps, opens, reads, reads_on_open;
static DWORD max_req, fake_error;
static HANDLE held = INVALID_HANDLE_VALUE;
static const wchar_t *watched;
static bool lock_second_read;

static void fake_sleep(DWORD ms) { (void)ms; sleeps++; }
static DWORD fake_last_error(void) {
    DWORD error = fake_error ? fake_error : GetLastError();
    fake_error = 0;
    return error;
}
static BOOL counted_read(HANDLE file, void *into, DWORD most, DWORD *got, OVERLAPPED *overlapped) {
    reads++;
    if (most > max_req) max_req = most;
    if (lock_second_read && reads == 2) {
        *got = 0, fake_error = ERROR_LOCK_VIOLATION;
        return FALSE;
    }
    return ReadFile(file, into, most, got, overlapped);
}
static bool same_wide(const wchar_t *a, const wchar_t *b) {
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}
static HANDLE counted_open(const wchar_t *name, DWORD access, DWORD share, SECURITY_ATTRIBUTES *security, DWORD how,
                           DWORD flags, HANDLE from) {
    if (watched && same_wide(name, watched)) opens++;
    return CreateFileW(name, access, share, security, how, flags, from);
}
#define Sleep fake_sleep
#define CreateFileW counted_open
#define ReadFile counted_read
#define GetLastError fake_last_error
#include "../../src/file.c"
#undef Sleep
#undef CreateFileW
#undef ReadFile
#undef GetLastError

static void put_bytes(const char *path, const void *bytes, size_t length) {
    wchar_t *w = im_wide(path);
    HANDLE h = w ? CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL) : INVALID_HANDLE_VALUE;
    DWORD wrote = 0;
    if (h != INVALID_HANDLE_VALUE) WriteFile(h, bytes, (DWORD)length, &wrote, NULL), CloseHandle(h);
    im_free(w);
}

int im_main(void) {
    int count;
    char **args = im_args(&count);
    if (!args || count != 3) {
        if (args) im_args_free(args);
        return 104;
    }
    const char *which = args[1], *path = args[2];
    wchar_t *wide = im_wide(path);
    watched = wide;
    im_file_reader *reader = (im_file_reader *)0x1;
    im_result result = IM_FAILED;
    uint64_t metric = 0;

    if (im_equal(which, "stream-held")) {
        put_bytes(path, "hello", 5);
        held = wide ? CreateFileW(wide, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
        result = im_file_reader_open(path, &reader);
        reads_on_open = reads;
        metric = reader == NULL ? 1 : 0;
        if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
    } else if (im_equal(which, "stream-denied")) {
        result = im_file_reader_open(path, &reader);
        reads_on_open = reads;
        metric = reader == NULL ? 1 : 0;
    } else if (im_equal(which, "stream-missing")) {
        result = im_file_reader_open(path, &reader);
        reads_on_open = reads;
        metric = reader == NULL ? 1 : 0;
    } else if (im_equal(which, "stream-chunks")) {
        enum { TOTAL = 10000 };
        uint8_t *src = im_alloc(TOTAL);
        if (!src) return im_free(wide), im_args_free(args), 3;
        for (size_t i = 0; i < TOTAL; i++) src[i] = (uint8_t)((i * 17u + 3u) & 0xFFu);
        put_bytes(path, src, TOTAL);
        result = im_file_reader_open(path, &reader);
        reads_on_open = reads;
        if (result == IM_OK && reader) {
            uint8_t buf[4096];
            size_t got = 0, off = 0;
            while ((result = im_file_reader_read(reader, buf, sizeof buf, &got)) == IM_OK && got > 0) {
                for (size_t i = 0; i < got; i++) {
                    if (off + i >= TOTAL || buf[i] != src[off + i]) result = (im_result)99;
                }
                off += got;
                if (result != IM_OK) break;
            }
            metric = off;
            im_file_reader_close(reader);
        }
        im_free(src);
    } else if (im_equal(which, "stream-clamp")) {
        enum { TOTAL = 10000, BIG_CAP = (1u << 20) + 4096u };
        uint8_t *src = im_alloc(TOTAL);
        uint8_t *big_buf = im_alloc(BIG_CAP);
        if (!src || !big_buf) return im_free(src), im_free(big_buf), im_free(wide), im_args_free(args), 3;
        for (size_t i = 0; i < TOTAL; i++) src[i] = (uint8_t)(i & 0xFFu);
        put_bytes(path, src, TOTAL);
        result = im_file_reader_open(path, &reader);
        reads_on_open = reads;
        if (result == IM_OK && reader) {
            size_t got = 0;
            result = im_file_reader_read(reader, big_buf, BIG_CAP, &got);
            metric = got;
            im_file_reader_close(reader);
        }
        im_free(src), im_free(big_buf);
    } else if (im_equal(which, "stream-locked")) {
        uint8_t src[8192];
        for (size_t i = 0; i < sizeof src; i++) src[i] = (uint8_t)(i & 0xFFu);
        put_bytes(path, src, sizeof src);
        lock_second_read = true;
        result = im_file_reader_open(path, &reader);
        reads_on_open = reads;
        if (result == IM_OK && reader) {
            uint8_t buf[4096];
            size_t got = 0;
            im_result r1 = im_file_reader_read(reader, buf, sizeof buf, &got);
            got = 555;
            result = r1 == IM_OK ? im_file_reader_read(reader, buf, sizeof buf, &got) : r1;
            metric = got;
            im_file_reader_close(reader);
        }
    } else {
        im_free(wide), im_args_free(args);
        return 104;
    }

    im_text out = {0};
    im_add_number(&out, (uint64_t)result, 0), im_add(&out, " ");
    im_add_number(&out, opens, 0), im_add(&out, " ");
    im_add_number(&out, sleeps, 0), im_add(&out, " ");
    im_add_number(&out, reads, 0), im_add(&out, " ");
    im_add_number(&out, reads_on_open, 0), im_add(&out, " ");
    im_add_number(&out, max_req, 0), im_add(&out, " ");
    im_add_number(&out, metric, 0), im_add(&out, "\n");
    bool good = !out.failed && im_print(out.data);
    im_text_free(&out), im_free(wide), im_args_free(args);
    return good ? 0 : 3;
}
