#include <impossible/file.h>
#include <impossible/text.h>
#ifdef IM_FILE_TEST_HOOKS
#include <impossible/file_test.h>
#endif
#include <windows.h>

#ifdef IM_FILE_TEST_HOOKS
/* Embedded directly in the instrumented translation unit and rooted via -Wl,-u,im_file_test_marker
   so shipping checks refuse any binary linking ImpossibleFileTest, even with --gc-sections. */
__attribute__((section(".imtest"), used))
const char im_file_test_marker[16] = "IMPOSSIBLE_TEST";

static im_file_test_stats g_ft_stats = {0};
static bool g_ft_armed[10] = {0};
static uint32_t g_ft_after[10] = {0};
static bool g_ft_out_armed[10] = {0};
static size_t g_ft_out_index[10] = {0};
static uint32_t g_ft_out_after[10] = {0};
static im_file_test_observer g_ft_observer = NULL;
static void *g_ft_observer_user = NULL;
static bool g_ft_in_observer = false;

void im_file_test_reset(void) {
    memset(&g_ft_stats, 0, sizeof g_ft_stats);
    memset(g_ft_armed, 0, sizeof g_ft_armed);
    memset(g_ft_after, 0, sizeof g_ft_after);
    memset(g_ft_out_armed, 0, sizeof g_ft_out_armed);
    memset(g_ft_out_index, 0, sizeof g_ft_out_index);
    memset(g_ft_out_after, 0, sizeof g_ft_out_after);
    g_ft_observer = NULL;
    g_ft_observer_user = NULL;
}

void im_file_test_fail_next(im_file_fault_kind kind, uint32_t after_calls) {
    if ((unsigned)kind >= 1u && (unsigned)kind <= 9u) {
        g_ft_armed[kind] = true;
        g_ft_after[kind] = after_calls;
    }
}

void im_file_test_fail_next_output(im_file_fault_kind kind, size_t output_index, uint32_t after_calls) {
    if ((unsigned)kind >= 1u && (unsigned)kind <= 9u) {
        g_ft_out_armed[kind] = true;
        g_ft_out_index[kind] = output_index;
        g_ft_out_after[kind] = after_calls;
    }
}

void im_file_test_set_observer(im_file_test_observer observer, IM_CONTEXT void *user) {
    g_ft_observer = observer;
    g_ft_observer_user = user;
}

static void ft_notify(im_file_tx_stage stage, const char *target_path, const char *stage_path) {
    if (g_ft_in_observer) return;
    im_file_test_observer obs = g_ft_observer;
    void *user = g_ft_observer_user;
    if (!obs) return;
    g_ft_in_observer = true;
    obs(stage, target_path, stage_path, user);
    g_ft_in_observer = false;
}

im_file_test_stats im_file_test_get_stats(void) {
    return g_ft_stats;
}

static bool ft_take_fault(im_file_fault_kind kind) {
    if (g_ft_in_observer) return false;
    if ((unsigned)kind < 1u || (unsigned)kind > 9u || !g_ft_armed[kind]) return false;
    if (g_ft_after[kind] > 0u) {
        g_ft_after[kind]--;
        return false;
    }
    g_ft_armed[kind] = false;
    return true;
}

static bool ft_take_fault_output(im_file_fault_kind kind, size_t output_index) {
    if (g_ft_in_observer) return false;
    if ((unsigned)kind >= 1u && (unsigned)kind <= 9u && g_ft_out_armed[kind]) {
        if (g_ft_out_index[kind] == output_index) {
            if (g_ft_out_after[kind] > 0u) {
                g_ft_out_after[kind]--;
                return false;
            }
            g_ft_out_armed[kind] = false;
            return true;
        }
        return false;
    }
    return ft_take_fault(kind);
}

IM_MEMORY void *im_file_test_alloc(size_t bytes) {
    if (!g_ft_in_observer) g_ft_stats.read_alloc_calls++;
    if (ft_take_fault(IM_FILE_FAULT_READ_ALLOC)) return NULL;
    return im_alloc(bytes);
}
#endif

static im_result why(DWORD error) {
    switch (error) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND: return IM_MISSING;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS: return IM_EXISTS;
    default: return IM_FAILED;
    }
}

static im_result why_stream(DWORD error) {
    switch (error) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND: return IM_MISSING;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS: return IM_EXISTS;
    case ERROR_SHARING_VIOLATION: return IM_SHARING_VIOLATION;
    case ERROR_ACCESS_DENIED: return IM_ACCESS_DENIED;
    default: return IM_FAILED;
    }
}

/* Milliseconds of a monotonic clock, split so the product cannot overflow. */
static uint64_t ms_now(void) {
    LARGE_INTEGER count, frequency;
    QueryPerformanceCounter(&count), QueryPerformanceFrequency(&frequency);
    uint64_t c = (uint64_t)count.QuadPart, f = (uint64_t)frequency.QuadPart;
    return c / f * 1000u + c % f * 1000u / f;
}

/* A file another program is just renaming, scanning or locking is refused for a moment: each operation waits that out,
   4 ms apart, for up to 2 s from its first refusal, so how long it waits does not depend on how long a Sleep takes on
   a busy host. A wait that ran out while asleep gets no further try. Each operation zeroes its own wait. */
enum { WAIT_MS = 2000 };
typedef struct {
    bool started;
    uint64_t first; /* ms_now() of the first refusal */
} wait_for;

/* Starts the wait at a refusal, before anything else the caller asks about it, so a slow lookup counts against it. */
static void refused(wait_for *wait) {
    if (!wait->started) wait->started = true, wait->first = ms_now();
}

static bool passing(wait_for *wait, DWORD error) {
    if (error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED && error != ERROR_LOCK_VIOLATION) return false;
    refused(wait);
    if (ms_now() - wait->first >= WAIT_MS) return false;
    Sleep(4);
    return ms_now() - wait->first < WAIT_MS;
}

static char ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static wchar_t w_ascii_lower(wchar_t c) {
    return (c >= L'A' && c <= L'Z') ? (wchar_t)(c + (L'a' - L'A')) : c;
}

static bool is_hex_lower(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

static bool is_hex_any(char c) {
    return is_hex_lower(ascii_lower(c));
}

static bool is_w_hex_lower(wchar_t c) {
    return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f');
}

/* Strict UTF-8 validation: rejects lone continuation bytes, overlong encodings, UTF-16 surrogates, and > U+10FFFF. */
static bool is_valid_utf8(const char *s, size_t len) {
    const unsigned char *p = (const unsigned char *)s;
    size_t i = 0;
    while (i < len) {
        unsigned char c = p[i];
        if (c < 0x80u) {
            i++;
        } else if (c >= 0xC2u && c <= 0xDFu) {
            if (i + 1u >= len || (p[i + 1u] & 0xC0u) != 0x80u) return false;
            i += 2u;
        } else if (c >= 0xE0u && c <= 0xEFu) {
            if (i + 2u >= len) return false;
            unsigned char c1 = p[i + 1u], c2 = p[i + 2u];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) return false;
            uint32_t cp = ((uint32_t)(c & 0x0Fu) << 12) | ((uint32_t)(c1 & 0x3Fu) << 6) | (uint32_t)(c2 & 0x3Fu);
            if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
            i += 3u;
        } else if (c >= 0xF0u && c <= 0xF4u) {
            if (i + 3u >= len) return false;
            unsigned char c1 = p[i + 1u], c2 = p[i + 2u], c3 = p[i + 3u];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u || (c3 & 0xC0u) != 0x80u) return false;
            uint32_t cp = ((uint32_t)(c & 0x07u) << 18) | ((uint32_t)(c1 & 0x3Fu) << 12) |
                          ((uint32_t)(c2 & 0x3Fu) << 6) | (uint32_t)(c3 & 0x3Fu);
            if (cp < 0x10000u || cp > 0x10FFFFu) return false;
            i += 4u;
        } else {
            return false;
        }
    }
    return true;
}

/* True if component stem (before first '.') ends with '~' followed by 1+ ASCII digits (Windows 8.3 short-name form). */
static bool has_short_name_tilde(const char *comp, size_t len) {
    size_t stem = 0;
    while (stem < len && comp[stem] != '.') stem++;
    for (size_t i = 0; i < stem; i++) {
        if (comp[i] == '~' && i + 1u < stem) {
            bool all_digits = true;
            for (size_t j = i + 1u; j < stem; j++) {
                if (comp[j] < '0' || comp[j] > '9') {
                    all_digits = false;
                    break;
                }
            }
            if (all_digits) return true;
        }
    }
    return false;
}

/* True if stem (before first '.', with trailing ASCII spaces stripped) is a Windows reserved device name
   (CON, PRN, AUX, NUL, COM0..9, LPT0..9, or COM/LPT + UTF-8 superscript 1/2/3: C2 B9, C2 B2, C2 B3). */
static bool is_reserved_device_name(const char *comp, size_t len) {
    size_t stem = 0;
    while (stem < len && comp[stem] != '.') stem++;
    while (stem > 0u && comp[stem - 1u] == ' ') stem--;
    if (stem == 3u) {
        char a = ascii_lower(comp[0]), b = ascii_lower(comp[1]), c = ascii_lower(comp[2]);
        if ((a == 'c' && b == 'o' && c == 'n') ||
            (a == 'p' && b == 'r' && c == 'n') ||
            (a == 'a' && b == 'u' && c == 'x') ||
            (a == 'n' && b == 'u' && c == 'l')) {
            return true;
        }
    } else if (stem == 4u) {
        char a = ascii_lower(comp[0]), b = ascii_lower(comp[1]), c = ascii_lower(comp[2]);
        char d = comp[3];
        if (((a == 'c' && b == 'o' && c == 'm') || (a == 'l' && b == 'p' && c == 't')) &&
            d >= '0' && d <= '9') {
            return true;
        }
    } else if (stem == 5u) {
        char a = ascii_lower(comp[0]), b = ascii_lower(comp[1]), c = ascii_lower(comp[2]);
        unsigned char u0 = (unsigned char)comp[3], u1 = (unsigned char)comp[4];
        if (((a == 'c' && b == 'o' && c == 'm') || (a == 'l' && b == 'p' && c == 't')) &&
            u0 == 0xC2u && (u1 == 0xB9u || u1 == 0xB2u || u1 == 0xB3u)) {
            return true;
        }
    }
    return false;
}

/* Validates a single Windows path component (strict UTF-8, forbidden chars, controls, trailing space/dot, device names).
   When app_mode is true, also forbids leading space and enforces <= 128 bytes.
   When reject_short_name is true (app_name and lock target basename), also rejects 8.3 '~<digits>' aliases
   (ancestor directories such as Windows's own C:\Users\RUNNER~1\AppData\Local\Temp are allowed). */
static bool is_valid_component(const char *comp, size_t len, bool app_mode, bool reject_short_name) {
    if (!comp || len == 0u) return false;
    if (app_mode && len > 128u) return false;
    if (!is_valid_utf8(comp, len)) return false;
    if ((len == 1u && comp[0] == '.') || (len == 2u && comp[0] == '.' && comp[1] == '.')) return false;
    if (app_mode && comp[0] == ' ') return false;
    if (comp[len - 1u] == ' ' || comp[len - 1u] == '.') return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)comp[i];
        if (c < 0x20u || c == 0x7Fu) return false;
        if (c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' || c == '|' || c == '?' || c == '*')
            return false;
    }
    if (is_reserved_device_name(comp, len)) return false;
    if (reject_short_name && has_short_name_tilde(comp, len)) return false;
    return true;
}

/* Matches reserved guarded staging suffix: ".imtx-<8hex>-<16hex>-<8hex>.part" (45 bytes)
   or ".imtx-<8hex>-<16hex>-<8hex>.dir" (44 bytes), case-insensitive after stripping trailing dots/spaces. */
static bool is_reserved_tx_basename(const char *base, size_t len) {
    while (len > 0u && (base[len - 1u] == '.' || base[len - 1u] == ' ')) len--;
    for (int kind = 0; kind < 2; kind++) {
        size_t suffix_len = kind == 0 ? 45u : 44u;
        if (len <= suffix_len) continue;
        const char *s = base + (len - suffix_len);
        if (s[0] != '.' || ascii_lower(s[1]) != 'i' || ascii_lower(s[2]) != 'm' ||
            ascii_lower(s[3]) != 't' || ascii_lower(s[4]) != 'x' || s[5] != '-') continue;
        bool ok = true;
        for (int i = 0; i < 8; i++) if (!is_hex_any(s[6 + i])) { ok = false; break; }
        if (!ok || s[14] != '-') continue;
        for (int i = 0; i < 16; i++) if (!is_hex_any(s[15 + i])) { ok = false; break; }
        if (!ok || s[31] != '-') continue;
        for (int i = 0; i < 8; i++) if (!is_hex_any(s[32 + i])) { ok = false; break; }
        if (!ok || s[40] != '.') continue;
        if (kind == 0) {
            if (ascii_lower(s[41]) == 'p' && ascii_lower(s[42]) == 'a' &&
                ascii_lower(s[43]) == 'r' && ascii_lower(s[44]) == 't') return true;
        } else {
            if (ascii_lower(s[41]) == 'd' && ascii_lower(s[42]) == 'i' && ascii_lower(s[43]) == 'r') return true;
        }
    }
    return false;
}

static bool is_lock_basename(const char *base, size_t len) {
    while (len > 0u && (base[len - 1u] == '.' || base[len - 1u] == ' ')) len--;
    if (len <= 5u) return false;
    const char *s = base + (len - 5u);
    return s[0] == '.' && ascii_lower(s[1]) == 'l' && ascii_lower(s[2]) == 'o' &&
           ascii_lower(s[3]) == 'c' && ascii_lower(s[4]) == 'k';
}

/* Exact match for cleanup: <base>.imtx-<8lowerhex>-<16lowerhex>-<8lowerhex>.part (case-insensitive on <base>). */
static bool matches_exact_tx_stage(const wchar_t *name, const wchar_t *base, size_t base_len) {
    enum { SUFFIX_LEN = 45 };
    size_t nlen = 0;
    while (name[nlen]) nlen++;
    if (nlen != base_len + SUFFIX_LEN) return false;
    for (size_t i = 0; i < base_len; i++) {
        if (w_ascii_lower(name[i]) != w_ascii_lower(base[i])) return false;
    }
    const wchar_t *s = name + base_len;
    if (s[0] != L'.' || s[1] != L'i' || s[2] != L'm' || s[3] != L't' || s[4] != L'x' || s[5] != L'-') return false;
    for (int i = 0; i < 8; i++) if (!is_w_hex_lower(s[6 + i])) return false;
    if (s[14] != L'-') return false;
    for (int i = 0; i < 16; i++) if (!is_w_hex_lower(s[15 + i])) return false;
    if (s[31] != L'-') return false;
    for (int i = 0; i < 8; i++) if (!is_w_hex_lower(s[32 + i])) return false;
    if (s[40] != L'.' || s[41] != L'p' || s[42] != L'a' || s[43] != L'r' || s[44] != L't') return false;
    return true;
}

static const char *path_basename(const char *path, size_t *out_len) {
    const char *last = path;
    for (const char *p = path; *p; p++) {
        if (*p == '\\' || *p == '/') last = p + 1;
    }
    if (out_len) *out_len = im_length(last);
    return last;
}

/* Fail-closed reparse-point check on a single wide path.
   If must_exist is false, ERROR_FILE_NOT_FOUND/ERROR_PATH_NOT_FOUND returns IM_OK. */
static im_result check_not_reparse_w(const wchar_t *wide, bool must_exist, bool must_be_dir) {
    DWORD attr = GetFileAttributesW(wide);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        DWORD err = GetLastError();
        if (!must_exist && (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)) return IM_OK;
        return why_stream(err);
    }
    if ((attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0u) return IM_ACCESS_DENIED;
    if (must_be_dir && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0u) return IM_FAILED;
    return IM_OK;
}

/* Checks every ancestor directory component of an absolute drive path (X:\a\b\c) for reparse points (fail closed).
   Does not check the final component itself. */
static im_result check_ancestors_not_reparse(const char *abs_path) {
    size_t len = im_length(abs_path);
    if (len < 3u || abs_path[1] != ':' || abs_path[2] != '\\') return IM_INVALID;
    /* Find last backslash (end of parent dir). */
    size_t last_sep = 2u;
    for (size_t i = 3u; i < len; i++) {
        if (abs_path[i] == '\\') last_sep = i;
    }
    /* Check each directory prefix X:\c1, X:\c1\c2, ... up to last_sep. */
    size_t pos = 3u;
    while (pos <= last_sep) {
        while (pos < last_sep && abs_path[pos] != '\\') pos++;
        if (pos > 3u) {
            im_text prefix = {0};
            im_add_bytes(&prefix, abs_path, pos);
            if (prefix.failed) {
                im_text_free(&prefix);
                return IM_NO_MEMORY;
            }
            wchar_t *w = im_wide(prefix.data);
            im_text_free(&prefix);
            if (!w) return IM_NO_MEMORY;
            im_result r = check_not_reparse_w(w, true, true);
            im_free(w);
            if (r != IM_OK) return r;
        }
        if (pos == last_sep) break;
        pos++;
    }
    return IM_OK;
}

/* Reads to the end. A read refused by another program's lock on a range is tried again at the same place (a refused
   ReadFile moves nothing), within the operation's wait. */
static im_result take_all(HANDLE file, size_t most, char **data, size_t *length, wait_for *wait, bool oom_is_no_memory) {
    im_text text = {0};
    char part[4096];
    DWORD got = 0;
    for (;;) {
        if (!ReadFile(file, part, sizeof part, &got, NULL)) {
            DWORD error = GetLastError();
            if (error == ERROR_BROKEN_PIPE) break;
            if (error == ERROR_LOCK_VIOLATION && passing(wait, error)) continue;
            im_text_free(&text);
            return IM_FAILED;
        }
        if (!got) break;
        if (got > most - text.length) {
            im_text_free(&text);
            return IM_TOO_LARGE;
        }
        im_add_bytes(&text, part, got);
        if (text.failed) break;
    }
    if (!text.data) im_add_bytes(&text, "", 0);
    if (text.failed) {
        im_text_free(&text);
        return oom_is_no_memory ? IM_NO_MEMORY : IM_FAILED;
    }
    *data = text.data;
    *length = text.length;
    return IM_OK;
}

im_result im_read(const char *path, size_t most, char **data, size_t *length) {
    if (data) *data = NULL;
    if (length) *length = 0;
    if (!path || !data || !length) return IM_INVALID;
    wchar_t *wide = im_wide(path);
    if (!wide) return IM_NO_MEMORY;
    HANDLE file;
    DWORD error = 0;
    wait_for wait = {0};
    for (;;) {
        file = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
        if (file != INVALID_HANDLE_VALUE) break;
        error = GetLastError();
        if (!passing(&wait, error)) break;
    }
    im_result result = file == INVALID_HANDLE_VALUE ? why(error) : take_all(file, most, data, length, &wait, true);
    im_free(wide);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    return result;
}

struct im_file_reader {
    HANDLE handle;
};

im_result im_file_reader_open(const char *path, im_file_reader **out) {
    if (out) *out = NULL;
    if (!path || !out) return IM_FAILED;
    wchar_t *wide = im_wide(path);
    if (!wide) return IM_FAILED;
    HANDLE file = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                              OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    DWORD error = file == INVALID_HANDLE_VALUE ? GetLastError() : 0;
    im_free(wide);
    if (file == INVALID_HANDLE_VALUE) return why_stream(error);
    im_file_reader *reader = im_alloc(sizeof *reader);
    if (!reader) {
        CloseHandle(file);
        return IM_FAILED;
    }
    reader->handle = file;
    *out = reader;
    return IM_OK;
}

im_result im_file_reader_read(im_file_reader *reader, void *buffer, size_t capacity, size_t *bytes_read) {
    if (bytes_read) *bytes_read = 0;
    if (!reader || !bytes_read || (capacity && !buffer)) return IM_FAILED;
    if (!capacity) return IM_OK;
    DWORD want = capacity > 0x100000u ? 0x100000u : (DWORD)capacity;
    DWORD got = 0;
    if (!ReadFile(reader->handle, buffer, want, &got, NULL)) {
        DWORD error = GetLastError();
        if (error == ERROR_BROKEN_PIPE) return IM_OK;
        return why_stream(error);
    }
    *bytes_read = (size_t)got;
    return IM_OK;
}

void im_file_reader_close(im_file_reader *reader) {
    if (!reader) return;
    CloseHandle(reader->handle);
    im_free(reader);
}

im_result im_read_input(size_t most, char **data, size_t *length) {
    if (data) *data = NULL;
    if (length) *length = 0;
    if (!data || !length) return IM_FAILED;
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    if (!in || in == INVALID_HANDLE_VALUE) return IM_FAILED;
    wait_for wait = {0};
    return take_all(in, most, data, length, &wait, false);
}

/* Deletes a file through a handle opened with DELETE access, so no other file can be deleted in its place. POSIX
   semantics take the name away at once, so the next writer can reuse it even while a reader still holds the file;
   a file system without them (FAT) gets the classic disposition, which frees the name at the last close. */
enum { DISPOSITION_INFO_EX = 21, DISPOSITION_DELETE = 0x1, DISPOSITION_POSIX = 0x2 }; /* Windows 10 1607 values */
static void delete_through(HANDLE file) {
    /* By value, not by the header's FileDispositionInfoEx, which it declares only when told to target Windows 10
       1607 or later; an older Windows refuses the class and the classic disposition below is used. */
    struct { DWORD Flags; } posix = {DISPOSITION_DELETE | DISPOSITION_POSIX};
    if (SetFileInformationByHandle(file, (FILE_INFO_BY_HANDLE_CLASS)DISPOSITION_INFO_EX, &posix, sizeof posix)) return;
    FILE_DISPOSITION_INFO classic = {.DeleteFile = TRUE};
    SetFileInformationByHandle(file, FileDispositionInfo, &classic, sizeof classic);
}

/* Shared atomic staged-write core used by both im_write and im_file_lock_write.
   Returns IM_EXISTS (with *stage_existed=true when non-NULL) if CREATE_NEW collided with an existing staging path.
   The staging file stays open from its creation to its publication, and is renamed, or deleted on failure, through
   that handle: shared for reading only, so no other program can replace, delete or write it by name in between.
   With reclaim, a staging file found at the name is deleted once and the name taken again: a live writer's file
   refuses deletion, so one that can be deleted was left by a writer that stopped. */
static im_result write_staged_file(const char *path, const char *stage_path, const void *data, size_t length,
                                   bool replace, bool reclaim, bool *stage_existed) {
    if (stage_existed) *stage_existed = false;
    wchar_t *from = im_wide(stage_path);
    wchar_t *to = im_wide(path);
    FILE_RENAME_INFO *rename_info = NULL;
    im_result result = IM_NO_MEMORY;
    if (!from || !to) goto done;
    size_t to_units = 0;
    while (to[to_units]) to_units++;
    size_t rename_size = offsetof(FILE_RENAME_INFO, FileName) + (to_units + 1u) * sizeof(WCHAR);
    if (to_units > 0x7FFFu || !(rename_info = im_alloc(rename_size))) goto done;
    memset(rename_info, 0, rename_size);
    rename_info->ReplaceIfExists = replace ? TRUE : FALSE;
    rename_info->RootDirectory = NULL;
    rename_info->FileNameLength = (DWORD)(to_units * sizeof(WCHAR));
    memcpy(rename_info->FileName, to, (to_units + 1u) * sizeof(WCHAR));

#ifdef IM_FILE_TEST_HOOKS
    if (ft_take_fault(IM_FILE_FAULT_STAGE_EXISTS)) {
        g_ft_stats.collision_retries++;
        if (stage_existed) *stage_existed = true;
        result = IM_EXISTS;
        goto done;
    }
#endif

    HANDLE file = CreateFileW(from, GENERIC_WRITE | DELETE, FILE_SHARE_READ, NULL, CREATE_NEW, 0, NULL);
    DWORD open_error = file == INVALID_HANDLE_VALUE ? GetLastError() : 0;
    if (file == INVALID_HANDLE_VALUE && reclaim && (open_error == ERROR_FILE_EXISTS || open_error == ERROR_ALREADY_EXISTS) &&
        DeleteFileW(from)) {
        file = CreateFileW(from, GENERIC_WRITE | DELETE, FILE_SHARE_READ, NULL, CREATE_NEW, 0, NULL);
        open_error = file == INVALID_HANDLE_VALUE ? GetLastError() : 0;
    }
    if (file == INVALID_HANDLE_VALUE) {
        DWORD err = open_error;
        if (err == ERROR_FILE_EXISTS || err == ERROR_ALREADY_EXISTS) {
            if (stage_existed) *stage_existed = true;
            result = IM_EXISTS;
        } else {
            result = err == ERROR_PATH_NOT_FOUND ? IM_MISSING : IM_FAILED;
        }
        goto done;
    }
#ifdef IM_FILE_TEST_HOOKS
    ft_notify(IM_FILE_TX_AFTER_STAGE_CREATE, path, stage_path);
#endif

    const char *at = (const char *)data;
    bool good = true;
    bool abandoned = false;
    for (size_t left = length; good && left;) {
        DWORD part = left > 0x100000u ? 0x100000u : (DWORD)left;
        DWORD wrote = 0;
        bool wr_ok = false;
#ifdef IM_FILE_TEST_HOOKS
        if (!g_ft_in_observer) g_ft_stats.write_calls++;
        if (ft_take_fault(IM_FILE_FAULT_WRITE)) {
            wr_ok = false;
            wrote = 0u;
        } else if (ft_take_fault(IM_FILE_FAULT_WRITE_ZERO)) {
            wr_ok = true;
            wrote = 0u;
        } else if (ft_take_fault(IM_FILE_FAULT_DISK_FULL)) {
            if (part > 1u) {
                DWORD prefix = part / 2u;
                DWORD partial = 0u;
                if (WriteFile(file, at, prefix, &partial, NULL)) {
                    g_ft_stats.disk_full_partial_bytes += (uint64_t)partial;
                }
            }
            wr_ok = false;
            wrote = 0u;
        } else {
            DWORD req = (part > 1u && ft_take_fault(IM_FILE_FAULT_WRITE_SHORT)) ? (part / 2u) : part;
            wr_ok = WriteFile(file, at, req, &wrote, NULL) != 0;
        }
#else
        wr_ok = WriteFile(file, at, part, &wrote, NULL) != 0;
#endif
        good = wr_ok && wrote > 0u;
        at += wrote;
        left -= wrote;
    }

    if (good) {
#ifdef IM_FILE_TEST_HOOKS
        ft_notify(IM_FILE_TX_AFTER_WRITE_BEFORE_FLUSH, path, stage_path);
        if (!g_ft_in_observer) g_ft_stats.flush_calls++;
        if (ft_take_fault(IM_FILE_FAULT_FLUSH)) {
            good = false;
        } else
#endif
        {
            good = FlushFileBuffers(file) != 0;
        }
    }

#ifdef IM_FILE_TEST_HOOKS
    if (good) {
        ft_notify(IM_FILE_TX_AFTER_FLUSH_BEFORE_REPLACE, path, stage_path);
    }
    if (good && ft_take_fault(IM_FILE_FAULT_ABANDON_BEFORE_REPLACE)) {
        abandoned = true;
        good = false;
        result = IM_FAILED;
    }
#endif

    if (good) {
        result = IM_FAILED;
        for (wait_for wait = {0};;) {
#ifdef IM_FILE_TEST_HOOKS
            if (!g_ft_in_observer) g_ft_stats.replace_calls++;
            if (ft_take_fault(IM_FILE_FAULT_REPLACE)) {
                result = IM_FAILED;
                break;
            }
#endif
            if (SetFileInformationByHandle(file, FileRenameInfo, rename_info, (DWORD)rename_size)) {
                FlushFileBuffers(file); /* the rename's metadata, as MOVEFILE_WRITE_THROUGH did; the bytes are already flushed */
                result = IM_OK;
#ifdef IM_FILE_TEST_HOOKS
                ft_notify(IM_FILE_TX_AFTER_PUBLISH_BEFORE_RETURN, path, stage_path);
#endif
                break;
            }
            DWORD error = GetLastError();
            refused(&wait);
            result = !replace && GetFileAttributesW(to) != INVALID_FILE_ATTRIBUTES ? IM_EXISTS : why(error);
            if (result == IM_EXISTS || !passing(&wait, error)) break; /* a taken name is no hold: no wait */
        }
    } else if (!abandoned) {
        result = IM_FAILED;
    }

    if (result != IM_OK && !abandoned) delete_through(file);
    CloseHandle(file); /* an abandoned stage is left as a crash would leave it */
done:
    im_free(rename_info);
    im_free(from);
    im_free(to);
    return result;
}

im_result im_write(const char *path, const void *data, size_t length, bool replace, const char *unique) {
    if (!path || !*path || !unique || !*unique || (length && !data)) return IM_INVALID;
    if (im_length(unique) >= 5u && ascii_lower(unique[0]) == 'i' && ascii_lower(unique[1]) == 'm' &&
        ascii_lower(unique[2]) == 't' && ascii_lower(unique[3]) == 'x' && unique[4] == '-') {
        return IM_INVALID;
    }
    size_t target_blen = 0;
    const char *target_base = path_basename(path, &target_blen);
    if (is_reserved_tx_basename(target_base, target_blen) || is_lock_basename(target_base, target_blen)) {
        return IM_INVALID;
    }
    im_text temp = {0};
    im_add(&temp, path), im_add(&temp, "."), im_add(&temp, unique), im_add(&temp, ".part");
    if (temp.failed) {
        im_text_free(&temp);
        return IM_NO_MEMORY;
    }
    size_t temp_blen = 0;
    const char *temp_base = path_basename(temp.data, &temp_blen);
    if (is_reserved_tx_basename(temp_base, temp_blen)) {
        im_text_free(&temp);
        return IM_INVALID;
    }
    bool stage_existed = false;
    im_result result = write_staged_file(path, temp.data, data, length, replace, true, &stage_existed);
    im_text_free(&temp);
    if (stage_existed && result == IM_EXISTS) return IM_FAILED; /* preserve legacy im_write CREATE_NEW collision -> IM_FAILED */
    return result;
}

/* Dynamically reads a Windows environment variable into newly allocated UTF-8 memory.
   Returns IM_OK with non-empty *out_utf8, IM_MISSING if unset or empty, or IM_NO_MEMORY. */
static im_result read_env_utf8(const wchar_t *name, char **out_utf8) {
    *out_utf8 = NULL;
    DWORD need = GetEnvironmentVariableW(name, NULL, 0);
    if (need == 0u) return IM_MISSING;
    wchar_t *wbuf = im_alloc((size_t)need * sizeof *wbuf);
    if (!wbuf) return IM_NO_MEMORY;
    DWORD got = GetEnvironmentVariableW(name, wbuf, need);
    if (got == 0u) {
        im_free(wbuf);
        return IM_MISSING;
    }
    if (got >= need) {
        /* Variable grew concurrently; retry once with new size. */
        im_free(wbuf);
        need = got + 1u;
        wbuf = im_alloc((size_t)need * sizeof *wbuf);
        if (!wbuf) return IM_NO_MEMORY;
        got = GetEnvironmentVariableW(name, wbuf, need);
        if (got == 0u || got >= need) {
            im_free(wbuf);
            return IM_FAILED;
        }
    }
    char *utf8 = im_utf8(wbuf);
    im_free(wbuf);
    if (!utf8) return IM_NO_MEMORY;
    if (!*utf8) {
        im_free(utf8);
        return IM_MISSING;
    }
    *out_utf8 = utf8;
    return IM_OK;
}

static bool is_abs_drive_path(const char *p) {
    if (!p || !p[0] || !p[1] || !p[2]) return false;
    char d = ascii_lower(p[0]);
    return (d >= 'a' && d <= 'z') && p[1] == ':' && (p[2] == '\\' || p[2] == '/');
}

/* Ensures directory at wide path exists, is a directory, and is not a reparse point. */
static im_result ensure_dir_no_reparse(const char *path) {
    wchar_t *w = im_wide(path);
    if (!w) return IM_NO_MEMORY;
    DWORD attr = GetFileAttributesW(w);
    if (attr != INVALID_FILE_ATTRIBUTES) {
        im_free(w);
        if ((attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0u) return IM_ACCESS_DENIED;
        return (attr & FILE_ATTRIBUTE_DIRECTORY) != 0u ? IM_OK : IM_FAILED;
    }
    DWORD err = GetLastError();
    if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
        im_free(w);
        return why_stream(err);
    }
    if (!CreateDirectoryW(w, NULL)) {
        DWORD cerr = GetLastError();
        if (cerr == ERROR_ALREADY_EXISTS) {
            attr = GetFileAttributesW(w);
            im_free(w);
            if (attr == INVALID_FILE_ATTRIBUTES) return why_stream(GetLastError());
            if ((attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0u) return IM_ACCESS_DENIED;
            return (attr & FILE_ATTRIBUTE_DIRECTORY) != 0u ? IM_OK : IM_FAILED;
        }
        im_free(w);
        return why_stream(cerr);
    }
    /* Re-verify newly created directory is not a reparse point. */
    im_result r = check_not_reparse_w(w, true, true);
    im_free(w);
    return r;
}

im_result im_app_data_dir(const char *app_name, char **out_path) {
    if (out_path) *out_path = NULL;
    if (!app_name || !out_path) return IM_INVALID;
    size_t name_len = im_length(app_name);
    if (!is_valid_component(app_name, name_len, true, true)) return IM_INVALID;

    char *root = NULL;
    bool used_fallback = false;
    im_result r = read_env_utf8(L"LOCALAPPDATA", &root);
    if (r == IM_MISSING) {
        used_fallback = true;
        r = read_env_utf8(L"USERPROFILE", &root);
    }
    if (r != IM_OK) return r;

    if (!is_abs_drive_path(root)) {
        im_free(root);
        return IM_INVALID;
    }

    /* Normalize slashes and strip trailing slashes on root (keeping X:\). */
    im_text base = {0};
    size_t rlen = im_length(root);
    for (size_t i = 0; i < rlen; i++) {
        char c = root[i] == '/' ? '\\' : root[i];
        if (c == '\\' && base.length > 0u && base.data[base.length - 1u] == '\\') continue;
        im_add_bytes(&base, &c, 1u);
    }
    im_free(root);
    if (base.failed) {
        im_text_free(&base);
        return IM_NO_MEMORY;
    }
    while (base.length > 3u && base.data[base.length - 1u] == '\\') {
        base.data[--base.length] = '\0';
    }

    /* Check all existing components of root for reparse points and directory validity. */
    size_t pos = 3u;
    while (pos <= base.length) {
        while (pos < base.length && base.data[pos] != '\\') pos++;
        if (pos > 3u) {
            im_text pref = {0};
            im_add_bytes(&pref, base.data, pos);
            if (pref.failed) {
                im_text_free(&pref);
                im_text_free(&base);
                return IM_NO_MEMORY;
            }
            r = ensure_dir_no_reparse(pref.data);
            im_text_free(&pref);
            if (r != IM_OK) {
                im_text_free(&base);
                return r;
            }
        }
        if (pos == base.length) break;
        pos++;
    }

    if (used_fallback) {
        if (base.data[base.length - 1u] != '\\') im_add(&base, "\\");
        im_add(&base, "AppData");
        if (base.failed) {
            im_text_free(&base);
            return IM_NO_MEMORY;
        }
        r = ensure_dir_no_reparse(base.data);
        if (r != IM_OK) {
            im_text_free(&base);
            return r;
        }
        im_add(&base, "\\Local");
        if (base.failed) {
            im_text_free(&base);
            return IM_NO_MEMORY;
        }
        r = ensure_dir_no_reparse(base.data);
        if (r != IM_OK) {
            im_text_free(&base);
            return r;
        }
    }

    if (base.data[base.length - 1u] != '\\') im_add(&base, "\\");
    im_add_bytes(&base, app_name, name_len);
    if (base.failed) {
        im_text_free(&base);
        return IM_NO_MEMORY;
    }
    r = ensure_dir_no_reparse(base.data);
    if (r != IM_OK) {
        im_text_free(&base);
        return r;
    }

    *out_path = base.data;
    return IM_OK;
}

/* Resolves relative path against GetCurrentDirectoryW, normalizes '/' to '\', removes '.' segments,
   and rejects '..', empty/trailing-separator targets, trailing spaces/dots, and 8.3 '~<digits>' aliases. */
static im_result resolve_and_validate_lock_path(const char *path, char **out_abs) {
    *out_abs = NULL;
    if (!path || !*path) return IM_INVALID;
    size_t plen = im_length(path);
    if (!is_valid_utf8(path, plen)) return IM_INVALID;

    /* Reject UNC or device paths (\\... or //...) and drive-relative paths (C:foo without slash). */
    if ((path[0] == '\\' || path[0] == '/') && (path[1] == '\\' || path[1] == '/')) return IM_INVALID;
    if (plen >= 2u && path[1] == ':' && !(plen >= 3u && (path[2] == '\\' || path[2] == '/'))) return IM_INVALID;
    if (path[0] == '\\' || path[0] == '/') return IM_INVALID; /* root-relative without drive */

    im_text full = {0};
    if (is_abs_drive_path(path)) {
        im_add_bytes(&full, path, plen);
    } else {
        DWORD need = GetCurrentDirectoryW(0, NULL);
        if (need == 0u) return IM_FAILED;
        wchar_t *cwd_w = im_alloc((size_t)need * sizeof *cwd_w);
        if (!cwd_w) return IM_NO_MEMORY;
        DWORD got = GetCurrentDirectoryW(need, cwd_w);
        if (got == 0u || got >= need) {
            im_free(cwd_w);
            return IM_FAILED;
        }
        char *cwd_u8 = im_utf8(cwd_w);
        im_free(cwd_w);
        if (!cwd_u8) return IM_NO_MEMORY;
        im_add(&full, cwd_u8);
        im_free(cwd_u8);
        if (!full.failed && full.length > 0u && full.data[full.length - 1u] != '\\' && full.data[full.length - 1u] != '/') {
            im_add(&full, "\\");
        }
        im_add_bytes(&full, path, plen);
    }
    if (full.failed) {
        im_text_free(&full);
        return IM_NO_MEMORY;
    }
    if (!is_abs_drive_path(full.data)) {
        im_text_free(&full);
        return IM_INVALID;
    }

    /* Rebuild normalized X:\comp1\comp2\...\target validating every component. */
    im_text norm = {0};
    char drive_hdr[3] = { full.data[0], ':', '\\' };
    im_add_bytes(&norm, drive_hdr, 3u);
    size_t i = 3u;
    size_t comp_count = 0u;
    const char *s = full.data;
    size_t slen = full.length;
    /* Trailing separator means a directory, not a file target. */
    if (slen <= 3u || s[slen - 1u] == '\\' || s[slen - 1u] == '/') {
        im_text_free(&full);
        im_text_free(&norm);
        return IM_INVALID;
    }
    while (i < slen) {
        while (i < slen && (s[i] == '\\' || s[i] == '/')) i++;
        if (i >= slen) break;
        size_t start = i;
        while (i < slen && s[i] != '\\' && s[i] != '/') i++;
        size_t clen = i - start;
        if (clen == 1u && s[start] == '.') continue;
        bool is_final = (i >= slen);
        if (!is_valid_component(s + start, clen, false, is_final)) {
            im_text_free(&full);
            im_text_free(&norm);
            return IM_INVALID;
        }
        if (comp_count > 0u) im_add(&norm, "\\");
        im_add_bytes(&norm, s + start, clen);
        comp_count++;
    }
    im_text_free(&full);
    if (norm.failed) {
        im_text_free(&norm);
        return IM_NO_MEMORY;
    }
    if (comp_count == 0u) {
        im_text_free(&norm);
        return IM_INVALID;
    }
    size_t blen = 0;
    const char *base = path_basename(norm.data, &blen);
    if (has_short_name_tilde(base, blen) || is_reserved_tx_basename(base, blen) || is_lock_basename(base, blen)) {
        im_text_free(&norm);
        return IM_INVALID;
    }
    *out_abs = norm.data;
    return IM_OK;
}

struct im_file_lock {
    HANDLE handle;
    char *path;
};

static uint32_t g_stage_seq = 0u;

im_result im_file_lock_acquire(const char *path, uint32_t timeout_ms, im_file_lock **out) {
    if (out) *out = NULL;
    if (!path || !*path || !out) return IM_INVALID;

    char *abs_path = NULL;
    im_result r = resolve_and_validate_lock_path(path, &abs_path);
    if (r != IM_OK) return r;

    /* Component-by-component ancestor reparse-point check (fail closed). */
    r = check_ancestors_not_reparse(abs_path);
    if (r != IM_OK) {
        im_free(abs_path);
        return r;
    }

    /* Check target itself (if it exists) is not a reparse point or directory. */
    wchar_t *w_target = im_wide(abs_path);
    if (!w_target) {
        im_free(abs_path);
        return IM_NO_MEMORY;
    }
    r = check_not_reparse_w(w_target, false, false);
    if (r == IM_OK) {
        DWORD tattr = GetFileAttributesW(w_target);
        if (tattr != INVALID_FILE_ATTRIBUTES && (tattr & FILE_ATTRIBUTE_DIRECTORY) != 0u) r = IM_INVALID;
    }
    im_free(w_target);
    if (r != IM_OK) {
        im_free(abs_path);
        return r;
    }

    im_text lock_name = {0};
    im_add(&lock_name, abs_path);
    im_add(&lock_name, ".lock");
    if (lock_name.failed) {
        im_text_free(&lock_name);
        im_free(abs_path);
        return IM_NO_MEMORY;
    }
    wchar_t *w_lock = im_wide(lock_name.data);
    im_text_free(&lock_name);
    if (!w_lock) {
        im_free(abs_path);
        return IM_NO_MEMORY;
    }

    /* Check sidecar itself (if present) is not a reparse point or directory. */
    r = check_not_reparse_w(w_lock, false, false);
    if (r == IM_OK) {
        DWORD lattr = GetFileAttributesW(w_lock);
        if (lattr != INVALID_FILE_ATTRIBUTES && (lattr & FILE_ATTRIBUTE_DIRECTORY) != 0u) r = IM_ACCESS_DENIED;
    }
    if (r != IM_OK) {
        im_free(w_lock);
        im_free(abs_path);
        return r;
    }

    HANDLE handle = INVALID_HANDLE_VALUE;
    uint64_t start_ms = timeout_ms > 0u ? ms_now() : 0u;
    for (;;) {
        handle = CreateFileW(w_lock, GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (handle != INVALID_HANDLE_VALUE) break;
        DWORD err = GetLastError();
        if (err != ERROR_SHARING_VIOLATION) {
            im_free(w_lock);
            im_free(abs_path);
            return why_stream(err);
        }
        if (timeout_ms == 0u || ms_now() - start_ms >= (uint64_t)timeout_ms) {
            im_free(w_lock);
            im_free(abs_path);
            return IM_BUSY;
        }
        Sleep(4);
        if (ms_now() - start_ms >= (uint64_t)timeout_ms) {
            im_free(w_lock);
            im_free(abs_path);
            return IM_BUSY;
        }
    }
    im_free(w_lock);

    im_file_lock *lock = im_alloc(sizeof *lock);
    if (!lock) {
        CloseHandle(handle);
        im_free(abs_path);
        return IM_NO_MEMORY;
    }
    lock->handle = handle;
    lock->path = abs_path;
    *out = lock;
    return IM_OK;
}

const char *im_file_lock_path(const im_file_lock *lock) {
    return lock ? lock->path : NULL;
}

static void append_hex(im_text *t, uint64_t v, int digits) {
    static const char hex[] = "0123456789abcdef";
    char buf[16];
    for (int i = digits - 1; i >= 0; i--) {
        buf[i] = hex[v & 0xFu];
        v >>= 4;
    }
    im_add_bytes(t, buf, (size_t)digits);
}

im_result im_file_lock_write(im_file_lock *lock, const void *data, size_t length, bool replace) {
    if (!lock || !lock->path || (length && !data)) return IM_INVALID;

    /* Re-verify target is not a reparse point. */
    wchar_t *w_target = im_wide(lock->path);
    if (!w_target) return IM_NO_MEMORY;
    im_result r = check_not_reparse_w(w_target, false, false);
    im_free(w_target);
    if (r != IM_OK) return r;

    uint32_t tid = (uint32_t)GetCurrentThreadId();
    for (int attempt = 0; attempt < 64; attempt++) {
        LARGE_INTEGER qpc = {0};
        QueryPerformanceCounter(&qpc);
        uint32_t seq = __atomic_add_fetch(&g_stage_seq, 1u, __ATOMIC_RELAXED);
        im_text stage = {0};
        im_add(&stage, lock->path);
        im_add(&stage, ".imtx-");
        append_hex(&stage, (uint64_t)tid, 8);
        im_add(&stage, "-");
        append_hex(&stage, (uint64_t)qpc.QuadPart, 16);
        im_add(&stage, "-");
        append_hex(&stage, (uint64_t)seq, 8);
        im_add(&stage, ".part");
        if (stage.failed) {
            im_text_free(&stage);
            return IM_NO_MEMORY;
        }
        bool stage_existed = false;
        r = write_staged_file(lock->path, stage.data, data, length, replace, false, &stage_existed);
        im_text_free(&stage);
        if (stage_existed && r == IM_EXISTS) continue;
        return r;
    }
    return IM_FAILED;
}

im_result im_file_lock_clean_abandoned(im_file_lock *lock, size_t *removed_count) {
    if (removed_count) *removed_count = 0;
    if (!lock || !lock->path) return IM_INVALID;

    size_t blen = 0;
    const char *base_u8 = path_basename(lock->path, &blen);
    size_t dir_len = (size_t)(base_u8 - lock->path);
    if (dir_len == 0u || blen == 0u) return IM_INVALID;

    im_text pattern = {0};
    im_add_bytes(&pattern, lock->path, dir_len);
    im_add(&pattern, "*");
    if (pattern.failed) {
        im_text_free(&pattern);
        return IM_NO_MEMORY;
    }
    wchar_t *w_pat = im_wide(pattern.data);
    im_text_free(&pattern);
    if (!w_pat) return IM_NO_MEMORY;

    wchar_t *w_base = im_wide(base_u8);
    if (!w_base) {
        im_free(w_pat);
        return IM_NO_MEMORY;
    }
    size_t w_base_len = 0;
    while (w_base[w_base_len]) w_base_len++;

    WIN32_FIND_DATAW found;
    HANDLE search = FindFirstFileW(w_pat, &found);
    im_free(w_pat);
    if (search == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        im_free(w_base);
        return err == ERROR_FILE_NOT_FOUND ? IM_OK : why_stream(err);
    }

    im_result first_err = IM_OK;
    size_t removed = 0;
    for (;;) {
        DWORD attr = found.dwFileAttributes;
        if ((attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0u &&
            matches_exact_tx_stage(found.cFileName, w_base, w_base_len)) {
            char *fname_u8 = im_utf8(found.cFileName);
            if (!fname_u8) {
                if (first_err == IM_OK) first_err = IM_NO_MEMORY;
            } else {
                im_text full = {0};
                im_add_bytes(&full, lock->path, dir_len);
                im_add(&full, fname_u8);
                im_free(fname_u8);
                wchar_t *w_full = full.failed ? NULL : im_wide(full.data);
                im_text_free(&full);
                if (!w_full) {
                    if (first_err == IM_OK) first_err = IM_NO_MEMORY;
                } else {
                    if (DeleteFileW(w_full)) {
                        removed++;
#ifdef IM_FILE_TEST_HOOKS
                        g_ft_stats.abandoned_cleaned++;
#endif
                    } else {
                        DWORD derr = GetLastError();
                        if (derr != ERROR_FILE_NOT_FOUND && first_err == IM_OK) {
                            first_err = why_stream(derr);
                        }
                    }
                    im_free(w_full);
                }
            }
        }
        if (!FindNextFileW(search, &found)) {
            DWORD err = GetLastError();
            if (err != ERROR_NO_MORE_FILES && first_err == IM_OK) first_err = why_stream(err);
            break;
        }
    }
    FindClose(search);
    im_free(w_base);
    if (removed_count) *removed_count = removed;
    return first_err;
}

void im_file_lock_release(im_file_lock *lock) {
    if (!lock) return;
    if (lock->handle != INVALID_HANDLE_VALUE) CloseHandle(lock->handle);
    im_free(lock->path);
    im_free(lock);
}

/* Exact match for dir cleanup: <base>.imtx-<8lowerhex>-<16lowerhex>-<8lowerhex>.dir (case-insensitive on <base>). */
static bool matches_exact_tx_dir_stage(const wchar_t *name, const wchar_t *base, size_t base_len) {
    enum { SUFFIX_LEN = 44 };
    size_t nlen = 0;
    while (name[nlen]) nlen++;
    if (nlen != base_len + SUFFIX_LEN) return false;
    for (size_t i = 0; i < base_len; i++) {
        if (w_ascii_lower(name[i]) != w_ascii_lower(base[i])) return false;
    }
    const wchar_t *s = name + base_len;
    if (s[0] != L'.' || s[1] != L'i' || s[2] != L'm' || s[3] != L't' || s[4] != L'x' || s[5] != L'-') return false;
    for (int i = 0; i < 8; i++) if (!is_w_hex_lower(s[6 + i])) return false;
    if (s[14] != L'-') return false;
    for (int i = 0; i < 16; i++) if (!is_w_hex_lower(s[15 + i])) return false;
    if (s[31] != L'-') return false;
    for (int i = 0; i < 8; i++) if (!is_w_hex_lower(s[32 + i])) return false;
    if (s[40] != L'.' || s[41] != L'd' || s[42] != L'i' || s[43] != L'r') return false;
    return true;
}

static bool ascii_ieq(const char *a, const char *b) {
    while (*a && *b) {
        if (ascii_lower(*a) != ascii_lower(*b)) return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static im_result remove_staged_dir_safe(const char *stage_dir_u8, const im_publish_entry *owned_entries, size_t owned_count) {
    /* Revalidate every ancestor before any enumeration or destructive call. */
    im_result a_chk = check_ancestors_not_reparse(stage_dir_u8);
    if (a_chk != IM_OK) return a_chk;

    wchar_t *w_dir = im_wide(stage_dir_u8);
    if (!w_dir) return IM_NO_MEMORY;
    /* Refuse to touch anything that was replaced with a reparse point or non-directory. */
    im_result chk = check_not_reparse_w(w_dir, false, true);
    if (chk != IM_OK) {
        im_free(w_dir);
        return chk;
    }
    DWORD attr = GetFileAttributesW(w_dir);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        DWORD err = GetLastError();
        im_free(w_dir);
        return (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) ? IM_OK : why_stream(err);
    }

    im_result first_err = IM_OK;
    if (owned_entries != NULL) {
        /* Ordinary rollback: delete ONLY the specific files this invocation created. */
        for (size_t i = 0u; i < owned_count; i++) {
            a_chk = check_ancestors_not_reparse(stage_dir_u8);
            if (a_chk != IM_OK) {
                im_free(w_dir);
                return a_chk;
            }
            im_text fp = {0};
            im_add(&fp, stage_dir_u8);
            im_add(&fp, "\\");
            im_add(&fp, owned_entries[i].name);
            wchar_t *w_fp = fp.failed ? NULL : im_wide(fp.data);
            im_text_free(&fp);
            if (!w_fp) {
                if (first_err == IM_OK) first_err = IM_NO_MEMORY;
                continue;
            }
            wait_for dw = {0};
            for (;;) {
                im_result dchk = check_not_reparse_w(w_dir, false, true);
                if (dchk != IM_OK) {
                    if (first_err == IM_OK) first_err = dchk;
                    break;
                }
                im_result fchk = check_not_reparse_w(w_fp, false, false);
                if (fchk != IM_OK) {
                    if (first_err == IM_OK) first_err = fchk;
                    break;
                }
                if (DeleteFileW(w_fp)) break;
                DWORD derr = GetLastError();
                if (derr == ERROR_FILE_NOT_FOUND || derr == ERROR_PATH_NOT_FOUND) break;
                if (!passing(&dw, derr)) {
                    if (first_err == IM_OK) first_err = why_stream(derr);
                    break;
                }
            }
            im_free(w_fp);
        }
    } else {
        /* Abandoned-directory recovery: enumerate and delete regular non-reparse files inside stage_dir. */
        im_text pat = {0};
        im_add(&pat, stage_dir_u8);
        im_add(&pat, "\\*");
        wchar_t *w_pat = pat.failed ? NULL : im_wide(pat.data);
        im_text_free(&pat);
        if (!w_pat) {
            im_free(w_dir);
            return IM_NO_MEMORY;
        }
        WIN32_FIND_DATAW found;
        HANDLE search = FindFirstFileW(w_pat, &found);
        im_free(w_pat);
        if (search != INVALID_HANDLE_VALUE) {
            for (;;) {
                const wchar_t *fn = found.cFileName;
                if (!(fn[0] == L'.' && (!fn[1] || (fn[1] == L'.' && !fn[2])))) {
                    if ((found.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0u) {
                        if (first_err == IM_OK) first_err = IM_ACCESS_DENIED;
                    } else {
                        char *fn_u8 = im_utf8(fn);
                        if (!fn_u8) {
                            if (first_err == IM_OK) first_err = IM_NO_MEMORY;
                        } else {
                            im_text fp = {0};
                            im_add(&fp, stage_dir_u8);
                            im_add(&fp, "\\");
                            im_add(&fp, fn_u8);
                            im_free(fn_u8);
                            wchar_t *w_fp = fp.failed ? NULL : im_wide(fp.data);
                            im_text_free(&fp);
                            if (!w_fp) {
                                if (first_err == IM_OK) first_err = IM_NO_MEMORY;
                            } else {
                                wait_for dw = {0};
                                for (;;) {
                                    im_result ach = check_ancestors_not_reparse(stage_dir_u8);
                                    if (ach != IM_OK) {
                                        if (first_err == IM_OK) first_err = ach;
                                        break;
                                    }
                                    im_result fchk = check_not_reparse_w(w_fp, false, false);
                                    if (fchk != IM_OK) {
                                        if (first_err == IM_OK) first_err = fchk;
                                        break;
                                    }
                                    if (DeleteFileW(w_fp)) break;
                                    DWORD derr = GetLastError();
                                    if (derr == ERROR_FILE_NOT_FOUND || derr == ERROR_PATH_NOT_FOUND) break;
                                    if (!passing(&dw, derr)) {
                                        if (first_err == IM_OK) first_err = why_stream(derr);
                                        break;
                                    }
                                }
                                im_free(w_fp);
                            }
                        }
                    }
                }
                if (!FindNextFileW(search, &found)) {
                    DWORD err = GetLastError();
                    if (err != ERROR_NO_MORE_FILES && first_err == IM_OK) first_err = why_stream(err);
                    break;
                }
            }
            FindClose(search);
        } else {
            DWORD err = GetLastError();
            if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND && first_err == IM_OK) {
                first_err = why_stream(err);
            }
        }
    }

    wait_for rw = {0};
    for (;;) {
        im_result ach = check_ancestors_not_reparse(stage_dir_u8);
        if (ach != IM_OK) {
            if (first_err == IM_OK) first_err = ach;
            break;
        }
        im_result rchk = check_not_reparse_w(w_dir, false, true);
        if (rchk != IM_OK) {
            if (first_err == IM_OK) first_err = rchk;
            break;
        }
        if (RemoveDirectoryW(w_dir)) break;
        DWORD rerr = GetLastError();
        if (rerr == ERROR_FILE_NOT_FOUND || rerr == ERROR_PATH_NOT_FOUND) break;
        if (!passing(&rw, rerr)) {
            if (first_err == IM_OK) first_err = why_stream(rerr);
            break;
        }
    }
    im_free(w_dir);
    return first_err;
}

static HANDLE acquire_stage_dir_lock(const char *stage_dir_u8, DWORD *out_err) {
    if (out_err) *out_err = 0u;
    im_text lk = {0};
    im_add(&lk, stage_dir_u8);
    im_add(&lk, ".lock");
    wchar_t *w_lk = lk.failed ? NULL : im_wide(lk.data);
    im_text_free(&lk);
    if (!w_lk) {
        if (out_err) *out_err = ERROR_NOT_ENOUGH_MEMORY;
        return INVALID_HANDLE_VALUE;
    }
    HANDLE h = CreateFileW(
        w_lk, GENERIC_WRITE, 0, NULL, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, NULL
    );
    if (h == INVALID_HANDLE_VALUE && out_err) *out_err = GetLastError();
    im_free(w_lk);
    return h;
}

static im_result write_publish_entry(const char *abs_dir, const char *stage_dir_u8,
                                     const im_publish_entry *entry, size_t output_index, bool *out_created) {
    if (out_created) *out_created = false;
    im_text ep = {0};
    im_add(&ep, stage_dir_u8);
    im_add(&ep, "\\");
    im_add(&ep, entry->name);
    if (ep.failed) {
        im_text_free(&ep);
        return IM_NO_MEMORY;
    }
    wchar_t *w_ep = im_wide(ep.data);
    if (!w_ep) {
        im_text_free(&ep);
        return IM_NO_MEMORY;
    }

    HANDLE h = CreateFileW(w_ep, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        im_free(w_ep);
        im_text_free(&ep);
        if (err == ERROR_FILE_EXISTS || err == ERROR_ALREADY_EXISTS) return IM_INVALID;
        return why_stream(err);
    }
    if (out_created) *out_created = true;

    im_result r = IM_OK;
    const uint8_t *src = (const uint8_t *)entry->data;
    size_t done = 0u;
    while (done < entry->length) {
        size_t left = entry->length - done;
        DWORD chunk = left > 1048576u ? 1048576u : (DWORD)left;
        DWORD wrote = 0u;
#ifdef IM_FILE_TEST_HOOKS
        g_ft_stats.write_calls++;
        if (ft_take_fault_output(IM_FILE_FAULT_DISK_FULL, output_index)) {
            DWORD partial = chunk > 1u ? (chunk / 2u) : 1u;
            DWORD pw = 0u;
            if (WriteFile(h, src + done, partial, &pw, NULL)) g_ft_stats.disk_full_partial_bytes += pw;
            r = IM_FAILED;
            break;
        }
        if (ft_take_fault_output(IM_FILE_FAULT_WRITE, output_index)) {
            r = IM_FAILED;
            break;
        }
        if (ft_take_fault_output(IM_FILE_FAULT_WRITE_ZERO, output_index)) {
            r = IM_FAILED;
            break;
        }
        if (ft_take_fault_output(IM_FILE_FAULT_WRITE_SHORT, output_index) && chunk > 1u) {
            chunk = chunk / 2u;
        }
#endif
        if (!WriteFile(h, src + done, chunk, &wrote, NULL) || wrote == 0u) {
            r = IM_FAILED;
            break;
        }
        done += wrote;
    }

#ifdef IM_FILE_TEST_HOOKS
    if (r == IM_OK) ft_notify(IM_FILE_TX_AFTER_WRITE_BEFORE_FLUSH, abs_dir, ep.data);
#else
    (void)abs_dir;
    (void)output_index;
#endif

    if (r == IM_OK) {
#ifdef IM_FILE_TEST_HOOKS
        g_ft_stats.flush_calls++;
        if (ft_take_fault_output(IM_FILE_FAULT_FLUSH, output_index)) {
            r = IM_FAILED;
        } else
#endif
        if (!FlushFileBuffers(h)) {
            r = IM_FAILED;
        }
    }

    CloseHandle(h);
    im_free(w_ep);
    im_text_free(&ep);
    return r;
}

im_result im_publish_dir(const char *dir_path, const im_publish_entry *entries, size_t count) {
    if (!dir_path || !*dir_path || !entries || count == 0u) return IM_INVALID;

    /* Validate every entry upfront before touching the filesystem. */
    for (size_t i = 0u; i < count; i++) {
        const char *en = entries[i].name;
        if (!en || !*en) return IM_INVALID;
        if (entries[i].length > 0u && !entries[i].data) return IM_INVALID;
        size_t en_len = im_length(en);
        if (!is_valid_component(en, en_len, false, true)) return IM_INVALID;
        if (is_reserved_tx_basename(en, en_len) || is_lock_basename(en, en_len)) return IM_INVALID;
        for (size_t j = 0u; j < i; j++) {
            if (ascii_ieq(en, entries[j].name)) return IM_INVALID;
        }
    }

    char *abs_dir = NULL;
    im_result r = resolve_and_validate_lock_path(dir_path, &abs_dir);
    if (r != IM_OK) return r;

    r = check_ancestors_not_reparse(abs_dir);
    if (r != IM_OK) {
        im_free(abs_dir);
        return r;
    }

    /* Verify immediate parent directory exists and is a non-reparse directory. */
    size_t blen = 0u;
    const char *base_u8 = path_basename(abs_dir, &blen);
    size_t parent_len = (size_t)(base_u8 - abs_dir);
    if (parent_len == 0u || blen == 0u) {
        im_free(abs_dir);
        return IM_INVALID;
    }
    im_text parent_t = {0};
    im_add_bytes(&parent_t, abs_dir, parent_len > 3u ? parent_len - 1u : parent_len);
    wchar_t *w_parent = parent_t.failed ? NULL : im_wide(parent_t.data);
    im_text_free(&parent_t);
    if (!w_parent) {
        im_free(abs_dir);
        return IM_NO_MEMORY;
    }
    r = check_not_reparse_w(w_parent, true, true);
    im_free(w_parent);
    if (r != IM_OK) {
        im_free(abs_dir);
        return r;
    }

    wchar_t *w_dest = im_wide(abs_dir);
    if (!w_dest) {
        im_free(abs_dir);
        return IM_NO_MEMORY;
    }
    DWORD dest_attr = GetFileAttributesW(w_dest);
    if (dest_attr != INVALID_FILE_ATTRIBUTES) {
        im_free(w_dest);
        im_free(abs_dir);
        return (dest_attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0u ? IM_ACCESS_DENIED : IM_EXISTS;
    } else {
        DWORD derr = GetLastError();
        if (derr != ERROR_FILE_NOT_FOUND && derr != ERROR_PATH_NOT_FOUND) {
            im_free(w_dest);
            im_free(abs_dir);
            return why_stream(derr);
        }
    }

    /* Acquire exclusive auto-deleting ownership lock BEFORE creating the staging directory so
       concurrent im_publish_dir_clean_abandoned can never observe an unowned live staging directory. */
    im_text stage_dir = {0};
    wchar_t *w_stage = NULL;
    HANDLE h_stage_lock = INVALID_HANDLE_VALUE;
    uint32_t tid = (uint32_t)GetCurrentThreadId();
    bool created_stage = false;
    for (int attempt = 0; attempt < 64; attempt++) {
        LARGE_INTEGER qpc = {0};
        QueryPerformanceCounter(&qpc);
        uint32_t seq = __atomic_add_fetch(&g_stage_seq, 1u, __ATOMIC_RELAXED);
        im_text_free(&stage_dir);
        im_add(&stage_dir, abs_dir);
        im_add(&stage_dir, ".imtx-");
        append_hex(&stage_dir, (uint64_t)tid, 8);
        im_add(&stage_dir, "-");
        append_hex(&stage_dir, (uint64_t)qpc.QuadPart, 16);
        im_add(&stage_dir, "-");
        append_hex(&stage_dir, (uint64_t)seq, 8);
        im_add(&stage_dir, ".dir");
        if (stage_dir.failed) {
            im_text_free(&stage_dir);
            im_free(w_dest);
            im_free(abs_dir);
            return IM_NO_MEMORY;
        }
        w_stage = im_wide(stage_dir.data);
        if (!w_stage) {
            im_text_free(&stage_dir);
            im_free(w_dest);
            im_free(abs_dir);
            return IM_NO_MEMORY;
        }
        DWORD lk_err = 0u;
        h_stage_lock = acquire_stage_dir_lock(stage_dir.data, &lk_err);
        if (h_stage_lock == INVALID_HANDLE_VALUE) {
            im_free(w_stage);
            w_stage = NULL;
            if (lk_err == ERROR_SHARING_VIOLATION) {
#ifdef IM_FILE_TEST_HOOKS
                g_ft_stats.collision_retries++;
#endif
                continue;
            }
            im_text_free(&stage_dir);
            im_free(w_dest);
            im_free(abs_dir);
            return why_stream(lk_err);
        }
#ifdef IM_FILE_TEST_HOOKS
        if (ft_take_fault(IM_FILE_FAULT_STAGE_EXISTS)) {
            /* Pre-create a genuine foreign staging directory with a sentinel file so the
               real CreateDirectoryW call hits ERROR_ALREADY_EXISTS, retries, and preserves it. */
            if (CreateDirectoryW(w_stage, NULL)) {
                im_text sf = {0};
                im_add(&sf, stage_dir.data);
                im_add(&sf, "\\foreign.txt");
                if (!sf.failed) {
                    wchar_t *wsf = im_wide(sf.data);
                    if (wsf) {
                        HANDLE hf = CreateFileW(wsf, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
                        if (hf != INVALID_HANDLE_VALUE) {
                            DWORD wr = 0;
                            (void)WriteFile(hf, "KEEP", 4u, &wr, NULL);
                            CloseHandle(hf);
                        }
                        im_free(wsf);
                    }
                }
                im_text_free(&sf);
            }
        }
#endif
        if (CreateDirectoryW(w_stage, NULL)) {
            created_stage = true;
            break;
        }
        DWORD cerr = GetLastError();
        CloseHandle(h_stage_lock);
        h_stage_lock = INVALID_HANDLE_VALUE;
        im_free(w_stage);
        w_stage = NULL;
        if (cerr == ERROR_ALREADY_EXISTS) {
#ifdef IM_FILE_TEST_HOOKS
            g_ft_stats.collision_retries++;
#endif
            continue;
        }
        im_text_free(&stage_dir);
        im_free(w_dest);
        im_free(abs_dir);
        return why_stream(cerr);
    }
    if (!created_stage) {
        im_text_free(&stage_dir);
        im_free(w_dest);
        im_free(abs_dir);
        return IM_FAILED;
    }

#ifdef IM_FILE_TEST_HOOKS
    ft_notify(IM_FILE_TX_AFTER_STAGE_CREATE, abs_dir, stage_dir.data);
#endif

    size_t created_count = 0u;
    for (size_t i = 0u; i < count; i++) {
        r = check_ancestors_not_reparse(abs_dir);
        if (r == IM_OK) r = check_not_reparse_w(w_stage, true, true);
        if (r != IM_OK) break;
        bool created_this = false;
        r = write_publish_entry(abs_dir, stage_dir.data, &entries[i], i, &created_this);
        if (created_this) created_count = i + 1u;
        if (r != IM_OK) break;
    }

    bool abandon_only = false;
    if (r == IM_OK) {
#ifdef IM_FILE_TEST_HOOKS
        ft_notify(IM_FILE_TX_AFTER_FLUSH_BEFORE_REPLACE, abs_dir, stage_dir.data);
        if (ft_take_fault(IM_FILE_FAULT_ABANDON_BEFORE_REPLACE)) {
            abandon_only = true;
            r = IM_FAILED;
        }
#endif
    }

    if (r == IM_OK) {
        r = check_ancestors_not_reparse(abs_dir);
        if (r == IM_OK) r = check_not_reparse_w(w_stage, true, true);
        if (r == IM_OK) r = check_not_reparse_w(w_dest, false, false);
    }

    if (r == IM_OK) {
        wait_for mw = {0};
        for (;;) {
#ifdef IM_FILE_TEST_HOOKS
            g_ft_stats.replace_calls++;
            if (ft_take_fault(IM_FILE_FAULT_REPLACE)) {
                r = IM_FAILED;
                break;
            }
#endif
            if (MoveFileExW(w_stage, w_dest, MOVEFILE_WRITE_THROUGH)) {
                r = IM_OK;
                break;
            }
            DWORD merr = GetLastError();
            if (merr == ERROR_ALREADY_EXISTS || merr == ERROR_FILE_EXISTS) {
                r = IM_EXISTS;
                break;
            }
            /* Re-check destination before retrying: a concurrent publisher or foreign replacement wins. */
            if (GetFileAttributesW(w_dest) != INVALID_FILE_ATTRIBUTES) {
                r = IM_EXISTS;
                break;
            }
            if (!passing(&mw, merr)) {
                r = why_stream(merr);
                break;
            }
        }
    }

    if (r == IM_OK) {
#ifdef IM_FILE_TEST_HOOKS
        ft_notify(IM_FILE_TX_AFTER_PUBLISH_BEFORE_RETURN, abs_dir, stage_dir.data);
#endif
    } else if (!abandon_only) {
        (void)remove_staged_dir_safe(stage_dir.data, entries, created_count);
    }

    CloseHandle(h_stage_lock);
    im_free(w_stage);
    im_text_free(&stage_dir);
    im_free(w_dest);
    im_free(abs_dir);
    return r;
}

im_result im_publish_dir_clean_abandoned(const char *dir_path, size_t *removed_count) {
    if (removed_count) *removed_count = 0u;
    if (!dir_path || !*dir_path) return IM_INVALID;

    char *abs_dir = NULL;
    im_result r = resolve_and_validate_lock_path(dir_path, &abs_dir);
    if (r != IM_OK) return r;
    r = check_ancestors_not_reparse(abs_dir);
    if (r != IM_OK) {
        im_free(abs_dir);
        return r;
    }

    size_t blen = 0u;
    const char *base_u8 = path_basename(abs_dir, &blen);
    size_t dir_len = (size_t)(base_u8 - abs_dir);
    if (dir_len == 0u || blen == 0u) {
        im_free(abs_dir);
        return IM_INVALID;
    }

    im_text pattern = {0};
    im_add_bytes(&pattern, abs_dir, dir_len);
    im_add(&pattern, "*");
    wchar_t *w_pat = pattern.failed ? NULL : im_wide(pattern.data);
    im_text_free(&pattern);
    if (!w_pat) {
        im_free(abs_dir);
        return IM_NO_MEMORY;
    }
    wchar_t *w_base = im_wide(base_u8);
    if (!w_base) {
        im_free(w_pat);
        im_free(abs_dir);
        return IM_NO_MEMORY;
    }
    size_t w_base_len = 0u;
    while (w_base[w_base_len]) w_base_len++;

    WIN32_FIND_DATAW found;
    HANDLE search = FindFirstFileW(w_pat, &found);
    im_free(w_pat);
    if (search == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        im_free(w_base);
        im_free(abs_dir);
        return (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) ? IM_OK : why_stream(err);
    }

    im_result first_err = IM_OK;
    size_t removed = 0u;
    for (;;) {
        DWORD attr = found.dwFileAttributes;
        if ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0u &&
            (attr & FILE_ATTRIBUTE_REPARSE_POINT) == 0u &&
            matches_exact_tx_dir_stage(found.cFileName, w_base, w_base_len)) {
            char *fname_u8 = im_utf8(found.cFileName);
            if (!fname_u8) {
                if (first_err == IM_OK) first_err = IM_NO_MEMORY;
            } else {
                im_text full = {0};
                im_add_bytes(&full, abs_dir, dir_len);
                im_add(&full, fname_u8);
                im_free(fname_u8);
                if (full.failed) {
                    if (first_err == IM_OK) first_err = IM_NO_MEMORY;
                } else {
                    DWORD lk_err = 0u;
                    HANDLE h_lk = acquire_stage_dir_lock(full.data, &lk_err);
                    if (h_lk == INVALID_HANDLE_VALUE) {
                        /* Live publisher holds <stage_dir>.lock: skip without touching active staging dir. */
                        if (lk_err != ERROR_SHARING_VIOLATION && first_err == IM_OK) {
                            first_err = why_stream(lk_err);
                        }
                    } else {
                        im_result rr = remove_staged_dir_safe(full.data, NULL, 0u);
                        CloseHandle(h_lk);
                        if (rr == IM_OK) {
                            removed++;
#ifdef IM_FILE_TEST_HOOKS
                            g_ft_stats.abandoned_cleaned++;
#endif
                        } else if (first_err == IM_OK) {
                            first_err = rr;
                        }
                    }
                }
                im_text_free(&full);
            }
        }
        if (!FindNextFileW(search, &found)) {
            DWORD err = GetLastError();
            if (err != ERROR_NO_MORE_FILES && first_err == IM_OK) first_err = why_stream(err);
            break;
        }
    }
    FindClose(search);
    im_free(w_base);
    im_free(abs_dir);
    if (removed_count) *removed_count = removed;
    return first_err;
}

im_result im_make_folder(const char *path) {
    wchar_t *wide = im_wide(path);
    if (!wide) return IM_FAILED;
    im_result result = CreateDirectoryW(wide, NULL) ? IM_OK : why(GetLastError());
    if (result == IM_EXISTS) {
        DWORD kind = GetFileAttributesW(wide);
        result = kind != INVALID_FILE_ATTRIBUTES && kind & FILE_ATTRIBUTE_DIRECTORY ? IM_OK : IM_FAILED;
    }
    im_free(wide);
    return result;
}

im_result im_move(const char *from, const char *to) {
    if (!from || !to) return IM_INVALID;
    wchar_t *a = im_wide(from);
    if (!a) return IM_NO_MEMORY;
    wchar_t *b = im_wide(to);
    if (!b) {
        im_free(a);
        return IM_NO_MEMORY;
    }
    im_result result = MoveFileExW(a, b, MOVEFILE_WRITE_THROUGH) ? IM_OK : why(GetLastError());
    im_free(a);
    im_free(b);
    return result;
}

im_result im_delete(const char *path) {
    wchar_t *wide = im_wide(path);
    im_result result = !wide ? IM_FAILED : DeleteFileW(wide) ? IM_OK : why(GetLastError());
    im_free(wide);
    return result;
}

bool im_exists(const char *path) {
    wchar_t *wide = im_wide(path);
    bool there = wide && GetFileAttributesW(wide) != INVALID_FILE_ATTRIBUTES;
    im_free(wide);
    return there;
}

bool im_is_link(const char *path) {
    if (!path) return false;
    wchar_t *wide = im_wide(path);
    DWORD attr = wide ? GetFileAttributesW(wide) : INVALID_FILE_ATTRIBUTES;
    im_free(wide);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

im_result im_list(const char *path, bool (*each)(void *user, const char *name, bool folder), void *user) {
    im_text pattern = {0};
    im_add(&pattern, path), im_add(&pattern, "\\*");
    wchar_t *wide = pattern.failed ? NULL : im_wide(pattern.data);
    im_text_free(&pattern);
    if (!wide) return IM_FAILED;
    WIN32_FIND_DATAW found;
    HANDLE search = FindFirstFileW(wide, &found);
    im_free(wide);
    if (search == INVALID_HANDLE_VALUE) return why(GetLastError());
    im_result result = IM_OK;
    bool more = true;
    while (more) {
        const wchar_t *n = found.cFileName;
        if (!(n[0] == L'.' && (!n[1] || (n[1] == L'.' && !n[2])))) {
            char *name = im_utf8(n);
            if (!name) {
                result = IM_FAILED;
                break;
            }
            more = each(user, name, (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
            im_free(name);
            if (!more) break;
        }
        if (!FindNextFileW(search, &found)) {
            if (GetLastError() != ERROR_NO_MORE_FILES) result = IM_FAILED;
            break;
        }
    }
    FindClose(search);
    return result;
}

uint64_t im_now(void) {
    FILETIME time;
    GetSystemTimeAsFileTime(&time);
    return (((uint64_t)time.dwHighDateTime << 32 | time.dwLowDateTime) - 116444736000000000ull) / 10;
}
