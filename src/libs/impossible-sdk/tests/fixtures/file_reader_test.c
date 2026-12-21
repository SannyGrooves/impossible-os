/* file_reader_test <dir>: exercises im_file_reader_open, im_file_reader_read, and im_file_reader_close on Windows. */
#include <impossible/file.h>
#include <impossible/text.h>
#include <windows.h>

_Static_assert(IM_OK == 0, "IM_OK must stay 0");
_Static_assert(IM_EXISTS == 1, "IM_EXISTS must stay 1");
_Static_assert(IM_MISSING == 2, "IM_MISSING must stay 2");
_Static_assert(IM_TOO_LARGE == 3, "IM_TOO_LARGE must stay 3");
_Static_assert(IM_FAILED == 4, "IM_FAILED must stay 4");
_Static_assert(IM_SHARING_VIOLATION >= 5, "IM_SHARING_VIOLATION must be appended");
_Static_assert(IM_ACCESS_DENIED >= 5, "IM_ACCESS_DENIED must be appended");
_Static_assert(IM_SHARING_VIOLATION != IM_ACCESS_DENIED, "new statuses must be distinct");

static char *join_path(const char *dir, const char *name) {
    im_text t = {0};
    im_add(&t, dir), im_add(&t, "\\"), im_add(&t, name);
    if (t.failed) {
        im_text_free(&t);
        return NULL;
    }
    return t.data;
}

static bool write_bytes(const char *path, const void *data, size_t len) {
    wchar_t *w = im_wide(path);
    if (!w) return false;
    HANDLE h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    im_free(w);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    BOOL ok = len == 0 || (WriteFile(h, data, (DWORD)len, &wrote, NULL) && wrote == (DWORD)len);
    CloseHandle(h);
    return ok;
}

static bool can_open_exclusive(const char *path) {
    wchar_t *w = im_wide(path);
    if (!w) return false;
    HANDLE h = CreateFileW(w, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    im_free(w);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

static int test_chunked_and_eof(const char *dir) {
    char *p = join_path(dir, "chunked.bin");
    if (!p) return 10;
    enum { TOTAL = 10000 };
    uint8_t *src = im_alloc(TOTAL);
    if (!src) return im_free(p), 11;
    for (size_t i = 0; i < TOTAL; i++) src[i] = (uint8_t)((i * 31u + 7u) & 0xFFu);
    if (!write_bytes(p, src, TOTAL)) return im_free(src), im_free(p), 12;

    im_file_reader *r = NULL;
    if (im_file_reader_open(p, &r) != IM_OK || !r) return im_free(src), im_free(p), 13;

    uint8_t buf[4096];
    size_t offset = 0, got = 999;
    im_result st = IM_OK;
    while ((st = im_file_reader_read(r, buf, sizeof buf, &got)) == IM_OK && got > 0) {
        if (offset + got > TOTAL) return im_file_reader_close(r), im_free(src), im_free(p), 14;
        for (size_t i = 0; i < got; i++) {
            if (buf[i] != src[offset + i]) return im_file_reader_close(r), im_free(src), im_free(p), 15;
        }
        offset += got;
    }
    if (st != IM_OK || got != 0 || offset != TOTAL) return im_file_reader_close(r), im_free(src), im_free(p), 16;

    got = 777;
    if (im_file_reader_read(r, buf, sizeof buf, &got) != IM_OK || got != 0)
        return im_file_reader_close(r), im_free(src), im_free(p), 17;

    im_file_reader_close(r);
    if (!can_open_exclusive(p)) return im_free(src), im_free(p), 18;
    im_free(src), im_free(p);
    return 0;
}

static int test_empty_and_early_close(const char *dir) {
    char *empty = join_path(dir, "empty.bin");
    if (!empty || !write_bytes(empty, "", 0)) return im_free(empty), 20;
    im_file_reader *r = NULL;
    if (im_file_reader_open(empty, &r) != IM_OK || !r) return im_free(empty), 21;
    uint8_t buf[64];
    size_t got = 123;
    if (im_file_reader_read(r, buf, sizeof buf, &got) != IM_OK || got != 0)
        return im_file_reader_close(r), im_free(empty), 22;
    im_file_reader_close(r);
    im_free(empty);

    char *early = join_path(dir, "early.bin");
    if (!early) return 23;
    uint8_t payload[64];
    for (size_t i = 0; i < sizeof payload; i++) payload[i] = (uint8_t)i;
    if (!write_bytes(early, payload, sizeof payload)) return im_free(early), 24;
    if (im_file_reader_open(early, &r) != IM_OK || !r) return im_free(early), 25;
    got = 0;
    if (im_file_reader_read(r, buf, 16, &got) != IM_OK || got != 16)
        return im_file_reader_close(r), im_free(early), 26;
    im_file_reader_close(r);
    if (!can_open_exclusive(early)) return im_free(early), 27;
    im_free(early);
    return 0;
}

static int test_live_log_and_rename(const char *dir) {
    char *p = join_path(dir, "live.log");
    char *p2 = join_path(dir, "live.log.1");
    if (!p || !p2) return im_free(p), im_free(p2), 30;
    wchar_t *wp = im_wide(p), *wp2 = im_wide(p2);
    if (!wp || !wp2) return im_free(wp), im_free(wp2), im_free(p), im_free(p2), 31;

    HANDLE writer = CreateFileW(wp, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                                CREATE_ALWAYS, 0, NULL);
    if (writer == INVALID_HANDLE_VALUE) return im_free(wp), im_free(wp2), im_free(p), im_free(p2), 32;

    DWORD wrote = 0;
    if (!WriteFile(writer, "line1\n", 6, &wrote, NULL) || wrote != 6)
        return CloseHandle(writer), im_free(wp), im_free(wp2), im_free(p), im_free(p2), 33;
    FlushFileBuffers(writer);

    im_file_reader *r = NULL;
    if (im_file_reader_open(p, &r) != IM_OK || !r)
        return CloseHandle(writer), im_free(wp), im_free(wp2), im_free(p), im_free(p2), 34;

    char buf[64];
    size_t got = 0;
    if (im_file_reader_read(r, buf, sizeof buf, &got) != IM_OK || got != 6 || memcmp(buf, "line1\n", 6) != 0)
        return im_file_reader_close(r), CloseHandle(writer), im_free(wp), im_free(wp2), im_free(p), im_free(p2), 35;

    if (!WriteFile(writer, "line2\n", 6, &wrote, NULL) || wrote != 6)
        return im_file_reader_close(r), CloseHandle(writer), im_free(wp), im_free(wp2), im_free(p), im_free(p2), 36;
    FlushFileBuffers(writer);

    if (im_file_reader_read(r, buf, sizeof buf, &got) != IM_OK || got != 6 || memcmp(buf, "line2\n", 6) != 0)
        return im_file_reader_close(r), CloseHandle(writer), im_free(wp), im_free(wp2), im_free(p), im_free(p2), 37;

    if (!MoveFileExW(wp, wp2, 0))
        return im_file_reader_close(r), CloseHandle(writer), im_free(wp), im_free(wp2), im_free(p), im_free(p2), 38;

    im_file_reader_close(r);
    CloseHandle(writer);
    im_free(wp), im_free(wp2), im_free(p), im_free(p2);
    return 0;
}

static int run_locked_second_chunk(const char *path) {
    im_file_reader *r = NULL;
    if (im_file_reader_open(path, &r) != IM_OK || !r) return 46;

    uint8_t buf[4096];
    size_t got = 0;
    if (im_file_reader_read(r, buf, sizeof buf, &got) != IM_OK || got != 4096)
        return im_file_reader_close(r), 47;

    got = 555;
    im_result st = im_file_reader_read(r, buf, sizeof buf, &got);
    if (st != IM_FAILED || got != 0) return im_file_reader_close(r), 48;

    im_file_reader_close(r);
    if (!im_print("CLOSED\n")) return 49;

    char *in_data = NULL;
    size_t in_len = 0;
    if (im_read_input(16, &in_data, &in_len) != IM_OK) return 50;
    im_free(in_data);

    if (!can_open_exclusive(path)) return 51;
    return 0;
}

static int test_refusals_and_invalid_args(const char *dir) {
    char *held_path = join_path(dir, "held.txt");
    char *miss_path = join_path(dir, "missing.txt");
    if (!held_path || !miss_path || !write_bytes(held_path, "hi", 2)) return im_free(held_path), im_free(miss_path), 50;

    wchar_t *wh = im_wide(held_path);
    if (!wh) return im_free(held_path), im_free(miss_path), 51;
    HANDLE hold = CreateFileW(wh, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    im_free(wh);
    if (hold == INVALID_HANDLE_VALUE) return im_free(held_path), im_free(miss_path), 52;

    im_file_reader *r = (im_file_reader *)0x1;
    if (im_file_reader_open(held_path, &r) != IM_SHARING_VIOLATION || r != NULL)
        return CloseHandle(hold), im_free(held_path), im_free(miss_path), 53;
    CloseHandle(hold);

    r = (im_file_reader *)0x1;
    if (im_file_reader_open(dir, &r) != IM_ACCESS_DENIED || r != NULL)
        return im_free(held_path), im_free(miss_path), 54;

    r = (im_file_reader *)0x1;
    if (im_file_reader_open(miss_path, &r) != IM_MISSING || r != NULL)
        return im_free(held_path), im_free(miss_path), 55;

    r = (im_file_reader *)0x1;
    if (im_file_reader_open(NULL, &r) != IM_FAILED || r != NULL)
        return im_free(held_path), im_free(miss_path), 56;
    if (im_file_reader_open(held_path, NULL) != IM_FAILED) return im_free(held_path), im_free(miss_path), 57;

    if (im_file_reader_open(held_path, &r) != IM_OK || !r) return im_free(held_path), im_free(miss_path), 58;
    uint8_t buf[8];
    size_t got = 99;
    if (im_file_reader_read(NULL, buf, sizeof buf, &got) != IM_FAILED || got != 0)
        return im_file_reader_close(r), im_free(held_path), im_free(miss_path), 59;
    got = 99;
    if (im_file_reader_read(r, NULL, sizeof buf, &got) != IM_FAILED || got != 0)
        return im_file_reader_close(r), im_free(held_path), im_free(miss_path), 60;
    if (im_file_reader_read(r, buf, sizeof buf, NULL) != IM_FAILED)
        return im_file_reader_close(r), im_free(held_path), im_free(miss_path), 61;
    got = 99;
    if (im_file_reader_read(r, NULL, 0, &got) != IM_OK || got != 0)
        return im_file_reader_close(r), im_free(held_path), im_free(miss_path), 62;

    im_file_reader_close(r);
    im_file_reader_close(NULL);
    im_free(held_path), im_free(miss_path);
    return 0;
}

int im_main(void) {
    int count;
    char **args = im_args(&count);
    if (!args) return 104;
    int rc = 104;
    if (count == 3 && im_equal(args[1], "locked-second-chunk")) {
        rc = run_locked_second_chunk(args[2]);
    } else if (count == 3 && im_equal(args[1], "is-link")) {
        rc = im_is_link(args[2]) ? 0 : 1;
    } else if (count == 2) {
        rc = test_chunked_and_eof(args[1]);
        if (!rc) rc = test_empty_and_early_close(args[1]);
        if (!rc) rc = test_live_log_and_rename(args[1]);
        if (!rc) rc = test_refusals_and_invalid_args(args[1]);
    }
    im_args_free(args);
    return rc;
}
