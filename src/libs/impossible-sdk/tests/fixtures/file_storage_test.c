/* Native Windows test fixture for D07 T01 §23 (per-user storage, exclusive file transaction guard,
   read OOM status, and test-only fault boundaries via ImpossibleFileTest). */
#include <impossible/base.h>
#include <impossible/file.h>
#include <impossible/file_test.h>
#include <impossible/text.h>
#include <windows.h>

_Static_assert(IM_OK == 0, "IM_OK");
_Static_assert(IM_EXISTS == 1, "IM_EXISTS");
_Static_assert(IM_MISSING == 2, "IM_MISSING");
_Static_assert(IM_TOO_LARGE == 3, "IM_TOO_LARGE");
_Static_assert(IM_FAILED == 4, "IM_FAILED");
_Static_assert(IM_SHARING_VIOLATION == 5, "IM_SHARING_VIOLATION");
_Static_assert(IM_ACCESS_DENIED == 6, "IM_ACCESS_DENIED");
_Static_assert(IM_NO_MEMORY == 7, "IM_NO_MEMORY");
_Static_assert(IM_BUSY == 8, "IM_BUSY");
_Static_assert(IM_INVALID == 9, "IM_INVALID");

static int g_fails = 0;

static void say(const char *s) {
    im_print(s);
}

static void fail_msg(const char *msg) {
    say("FAIL: ");
    say(msg);
    say("\n");
    g_fails++;
}

static void check(bool cond, const char *msg) {
    if (!cond) fail_msg(msg);
}

static uint32_t parse_u32(const char *s) {
    uint32_t v = 0;
    for (; s && *s >= '0' && *s <= '9'; s++) v = v * 10u + (uint32_t)(*s - '0');
    return v;
}

static char *join2(const char *a, const char *b) {
    im_text t = {0};
    im_add(&t, a);
    im_add(&t, "\\");
    im_add(&t, b);
    if (t.failed) {
        im_text_free(&t);
        return NULL;
    }
    return t.data;
}

static bool bytes_eq(const char *path, const void *want, size_t want_len) {
    char *got = NULL;
    size_t glen = 0;
    im_result r = im_read(path, want_len + 1024u, &got, &glen);
    bool ok = (r == IM_OK && glen == want_len && (want_len == 0u || memcmp(got, want, want_len) == 0));
    im_free(got);
    return ok;
}

static void test_read_oom_boundaries(const char *work) {
    char *small_p = join2(work, "oom_small.bin");
    char *large_p = join2(work, "oom_large.bin");
    char *empty_p = join2(work, "oom_empty.bin");
    check(small_p && large_p && empty_p, "oom paths");

    const char *small_data = "hello-oom-small";
    size_t small_len = im_length(small_data);
    check(im_write(small_p, small_data, small_len, true, "init1") == IM_OK, "write small");

    /* 12 KiB file forces initial buffer alloc (256+) AND subsequent growth realloc in im_add_bytes. */
    size_t large_len = 12288u;
    char *large_buf = im_alloc(large_len);
    check(large_buf != NULL, "alloc large_buf");
    for (size_t i = 0; i < large_len; i++) large_buf[i] = (char)('A' + (i % 26u));
    check(im_write(large_p, large_buf, large_len, true, "init2") == IM_OK, "write large");
    check(im_write(empty_p, "", 0u, true, "init3") == IM_OK, "write empty");

    char *out = (char *)1;
    size_t olen = 999u;

    /* Invalid args -> IM_INVALID and cleared outputs. */
    check(im_read(NULL, 1024u, &out, &olen) == IM_INVALID, "im_read NULL path -> IM_INVALID");
    check(out == NULL && olen == 0u, "im_read clears outputs on invalid");
    check(im_read(small_p, 4u, &out, &olen) == IM_TOO_LARGE && out == NULL && olen == 0u, "im_read IM_TOO_LARGE");

    char *missing_p = join2(work, "does_not_exist.bin");
    check(im_read(missing_p, 1024u, &out, &olen) == IM_MISSING && out == NULL && olen == 0u, "im_read IM_MISSING");
    im_free(missing_p);

    /* Boundary 1: path allocation (im_wide, call 0). */
    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_READ_ALLOC, 0u);
    out = (char *)1; olen = 77u;
    check(im_read(small_p, 1024u, &out, &olen) == IM_NO_MEMORY, "im_read OOM boundary 1 (path)");
    check(out == NULL && olen == 0u, "OOM 1 cleared outputs");

    /* Boundary 2: initial buffer allocation (im_wide = call 0, first im_add_bytes = call 1). */
    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_READ_ALLOC, 1u);
    out = (char *)1; olen = 77u;
    check(im_read(small_p, 1024u, &out, &olen) == IM_NO_MEMORY, "im_read OOM boundary 2 (initial buffer)");
    check(out == NULL && olen == 0u, "OOM 2 cleared outputs");

    /* Boundary 3: buffer growth after successful initial read on 12 KiB file (call 0=im_wide, 1=first 4K, 2=growth). */
    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_READ_ALLOC, 2u);
    out = (char *)1; olen = 77u;
    check(im_read(large_p, 65536u, &out, &olen) == IM_NO_MEMORY, "im_read OOM boundary 3 (growth)");
    check(out == NULL && olen == 0u, "OOM 3 cleared outputs");
    /* Verify handle was closed by opening exclusively right away. */
    wchar_t *w_large = im_wide(large_p);
    HANDLE excl = CreateFileW(w_large, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    im_free(w_large);
    check(excl != INVALID_HANDLE_VALUE, "OOM 3 closed file handle");
    if (excl != INVALID_HANDLE_VALUE) CloseHandle(excl);

    /* Boundary 4: empty-file NUL allocation (call 0=im_wide, call 1=empty im_add_bytes). */
    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_READ_ALLOC, 1u);
    out = (char *)1; olen = 77u;
    check(im_read(empty_p, 1024u, &out, &olen) == IM_NO_MEMORY, "im_read OOM boundary 4 (empty file)");
    check(out == NULL && olen == 0u, "OOM 4 cleared outputs");

    /* Clean subsequent reads succeed. */
    im_file_test_reset();
    check(bytes_eq(small_p, small_data, small_len), "subsequent small read ok");
    check(bytes_eq(large_p, large_buf, large_len), "subsequent large read ok");
    check(bytes_eq(empty_p, "", 0u), "subsequent empty read ok");

    im_free(large_buf);
    im_free(small_p);
    im_free(large_p);
    im_free(empty_p);
}

static void test_app_data_dir_cases(const char *work) {
    char *env_primary = join2(work, "env_localappdata");
    char *env_user = join2(work, "env_userprofile");
    im_make_folder(env_primary);
    im_make_folder(env_user);

    wchar_t *w_prim = im_wide(env_primary);
    wchar_t *w_user = im_wide(env_user);

    /* 1. LOCALAPPDATA precedence + distinct apps + positive 128-byte name. */
    SetEnvironmentVariableW(L"LOCALAPPDATA", w_prim);
    SetEnvironmentVariableW(L"USERPROFILE", w_user);
    char *p1 = NULL, *p2 = NULL, *p128 = NULL;
    char *want_p1 = join2(env_primary, "AlphaApp");
    char *want_p2 = join2(env_primary, "BetaApp");
    check(im_app_data_dir("AlphaApp", &p1) == IM_OK && p1 != NULL && im_equal(p1, want_p1) && im_exists(p1), "app_data AlphaApp exact root");
    check(im_app_data_dir("BetaApp", &p2) == IM_OK && p2 != NULL && im_equal(p2, want_p2) && im_exists(p2), "app_data BetaApp exact root");
    check(p1 && p2 && !im_equal(p1, p2), "two apps resolve distinct folders");
    im_free(want_p1);
    im_free(want_p2);
    /* Re-calling existing folder succeeds. */
    char *p1_again = NULL;
    check(im_app_data_dir("AlphaApp", &p1_again) == IM_OK && p1 && p1_again && im_equal(p1, p1_again), "existing app folder ok");
    im_free(p1_again);

    char name128[129];
    for (int i = 0; i < 128; i++) name128[i] = 'a';
    name128[128] = '\0';
    check(im_app_data_dir(name128, &p128) == IM_OK && p128 != NULL && im_exists(p128), "128-byte app_name ok");
    im_free(p1);
    im_free(p2);
    im_free(p128);

    /* 2. Invalid app_name matrix. */
    char name129[130];
    for (int i = 0; i < 129; i++) name129[i] = 'b';
    name129[129] = '\0';
    const char *bad_names[] = {
        "", ".", "..", "a/b", "a\\b", "a:b", " lead", "trail ", "dot.",
        "ctrl\x01x", "CON", "con.txt", "PRN", "AUX", "NUL", "nul.log",
        "COM0", "COM1", "COM9.txt", "LPT1", "LPT9.dat",
        "CON .dat", "NUL .txt", "COM1 .log", "LPT2 .log", "COM\xC2\xB9 .log",
        "COM\xC2\xB9", "LPT\xC2\xB2.log", "COM\xC2\xB3",
        "LONGAP~1", "short~12.txt", "a<b", "a>b", "a\"b", "a|b", "a?b", "a*b",
        "\xFF", "\xC0\xAF", "\xED\xA0\x80", name129
    };
    for (size_t i = 0; i < sizeof(bad_names) / sizeof(bad_names[0]); i++) {
        char *bad_out = (char *)1;
        im_result r = im_app_data_dir(bad_names[i], &bad_out);
        check(r == IM_INVALID && bad_out == NULL, "invalid app_name rejected");
    }
    char *null_out = (char *)1;
    check(im_app_data_dir(NULL, &null_out) == IM_INVALID && null_out == NULL, "NULL app_name rejected");
    check(im_app_data_dir("Valid", NULL) == IM_INVALID, "NULL out_path rejected");

    /* 3. USERPROFILE fallback when LOCALAPPDATA is unset or empty (exact path check). */
    SetEnvironmentVariableW(L"LOCALAPPDATA", NULL);
    char *fb1 = NULL;
    char *want_fb1 = join2(env_user, "AppData\\Local\\FallbackApp");
    check(im_app_data_dir("FallbackApp", &fb1) == IM_OK && fb1 != NULL && im_equal(fb1, want_fb1) && im_exists(fb1),
          "USERPROFILE fallback (unset) exact path");
    im_free(want_fb1);
    im_free(fb1);
    SetEnvironmentVariableW(L"LOCALAPPDATA", L"");
    char *fb2 = NULL;
    char *want_fb2 = join2(env_user, "AppData\\Local\\FallbackEmpty");
    check(im_app_data_dir("FallbackEmpty", &fb2) == IM_OK && fb2 != NULL && im_equal(fb2, want_fb2) && im_exists(fb2),
          "USERPROFILE fallback (empty) exact path");
    im_free(want_fb2);
    im_free(fb2);

    /* 4. Both missing -> IM_MISSING (no CWD fallback). */
    SetEnvironmentVariableW(L"LOCALAPPDATA", NULL);
    SetEnvironmentVariableW(L"USERPROFILE", NULL);
    char *miss_out = (char *)1;
    check(im_app_data_dir("NoRootApp", &miss_out) == IM_MISSING && miss_out == NULL, "both env vars missing -> IM_MISSING");

    /* 5. Relative root -> IM_INVALID. */
    SetEnvironmentVariableW(L"LOCALAPPDATA", L"relative\\appdata");
    char *rel_out = (char *)1;
    check(im_app_data_dir("RelRootApp", &rel_out) == IM_INVALID && rel_out == NULL, "relative root -> IM_INVALID");

    /* 6. Non-directory file at target or intermediate -> IM_FAILED. */
    SetEnvironmentVariableW(L"LOCALAPPDATA", w_prim);
    char *blocker = join2(env_primary, "FileBlocker");
    check(im_write(blocker, "x", 1u, true, "blk") == IM_OK, "create file blocker");
    char *blk_out = (char *)1;
    check(im_app_data_dir("FileBlocker", &blk_out) == IM_FAILED && blk_out == NULL, "file at app target -> IM_FAILED");
    im_free(blocker);

    char *env_file_mid = join2(work, "env_file_mid");
    im_make_folder(env_file_mid);
    char *mid_appdata = join2(env_file_mid, "AppData");
    check(im_write(mid_appdata, "x", 1u, true, "mid") == IM_OK, "create intermediate AppData file");
    wchar_t *w_mid = im_wide(env_file_mid);
    SetEnvironmentVariableW(L"LOCALAPPDATA", NULL);
    SetEnvironmentVariableW(L"USERPROFILE", w_mid);
    char *mid_out = (char *)1;
    check(im_app_data_dir("MidFail", &mid_out) == IM_FAILED && mid_out == NULL, "file at intermediate AppData -> IM_FAILED");
    im_free(w_mid);
    im_free(mid_appdata);
    im_free(env_file_mid);

    /* 7. Long env path (>= 190 chars, < 235 chars) independent of TEMP length via dynamic sizing. */
    im_text long_root = {0};
    im_add(&long_root, env_primary);
    while (!long_root.failed && long_root.length < 190u) {
        im_add(&long_root, "\\seg_0123456789_0123456789");
    }
    check(long_root.length >= 190u && long_root.length < 235u, "long_root length in [190, 235)");
    wchar_t *w_lroot = im_wide(long_root.data);
    SetEnvironmentVariableW(L"LOCALAPPDATA", w_lroot);
    char *lout = NULL;
    char *want_lout = join2(long_root.data, "LongEnvApp");
    check(im_app_data_dir("LongEnvApp", &lout) == IM_OK && lout != NULL && im_equal(lout, want_lout) && im_exists(lout), "long env root ok");
    im_free(want_lout);
    im_free(lout);
    im_free(w_lroot);
    im_text_free(&long_root);

    im_free(w_prim);
    im_free(w_user);
    im_free(env_primary);
    im_free(env_user);
}

static void test_lock_and_fault_boundaries(const char *work) {
    char *dir_a = join2(work, "tx_dir_a");
    char *dir_b = join2(work, "tx_dir_b");
    im_make_folder(dir_a);
    im_make_folder(dir_b);

    /* 1. Invalid lock targets & aliases & reserved namespaces. */
    im_file_lock *bad = (im_file_lock *)1;
    check(im_file_lock_acquire(NULL, 0u, &bad) == IM_INVALID && bad == NULL, "lock NULL path");
    check(im_file_lock_acquire("", 0u, &bad) == IM_INVALID && bad == NULL, "lock empty path");
    char *p_dot = join2(dir_a, "save.");
    char *p_spc = join2(dir_a, "save ");
    char *p_83 = join2(dir_a, "SETTIN~1.BIN");
    char *p_83_dot = join2(dir_a, "SETTIN~1.BIN\\.");
    char *p_lck = join2(dir_a, "save.lock");
    char *p_tx = join2(dir_a, "save.imtx-01234567-0123456789abcdef-01234567.part");
    char *p_par = join2(dir_a, "..\\escape.bin");
    check(im_file_lock_acquire(p_dot, 0u, &bad) == IM_INVALID && bad == NULL, "lock trailing dot");
    check(im_file_lock_acquire(p_spc, 0u, &bad) == IM_INVALID && bad == NULL, "lock trailing space");
    check(im_file_lock_acquire(p_83, 0u, &bad) == IM_INVALID && bad == NULL, "lock 8.3 short name");
    check(im_file_lock_acquire(p_83_dot, 0u, &bad) == IM_INVALID && bad == NULL, "lock 8.3 short name with trailing dot component");
    im_free(p_83_dot);
    check(im_file_lock_acquire(p_lck, 0u, &bad) == IM_INVALID && bad == NULL, "lock .lock target");
    check(im_file_lock_acquire(p_tx, 0u, &bad) == IM_INVALID && bad == NULL, "lock .imtx target");
    check(im_file_lock_acquire(p_par, 0u, &bad) == IM_INVALID && bad == NULL, "lock .. path");

    /* Ancestor directory with Windows 8.3 short name (such as C:\Users\RUNNER~1\AppData\Local\Temp) is allowed. */
    char *short_anc = join2(work, "RUNNER~1");
    check(im_make_folder(short_anc) == IM_OK, "create RUNNER~1 ancestor");
    char *short_anc_target = join2(short_anc, "save.bin");
    im_file_lock *short_anc_lk = NULL;
    check(im_file_lock_acquire(short_anc_target, 0u, &short_anc_lk) == IM_OK && short_anc_lk != NULL,
          "lock under RUNNER~1 ancestor succeeds");
    im_file_lock_release(short_anc_lk);
    im_free(short_anc_target);
    im_free(short_anc);

    /* Ordinary im_write also rejects reserved destination (including Windows-normalized trailing dot/space) and reserved constructed temp name. */
    check(im_write(p_tx, "x", 1u, true, "u1") == IM_INVALID, "im_write rejects reserved target");
    check(im_write(p_lck, "x", 1u, true, "u1") == IM_INVALID, "im_write rejects .lock target");
    char *p_tx_dot = join2(dir_a, "save.imtx-01234567-0123456789abcdef-01234567.part.");
    char *p_tx_spc = join2(dir_a, "save.imtx-01234567-0123456789abcdef-01234567.part ");
    char *p_lck_dot = join2(dir_a, "save.lock.");
    check(im_write(p_tx_dot, "x", 1u, true, "u1") == IM_INVALID, "im_write rejects normalized trailing-dot staging target");
    check(im_write(p_tx_spc, "x", 1u, true, "u1") == IM_INVALID, "im_write rejects normalized trailing-space staging target");
    check(im_write(p_lck_dot, "x", 1u, true, "u1") == IM_INVALID, "im_write rejects normalized trailing-dot .lock target");
    im_free(p_tx_dot); im_free(p_tx_spc); im_free(p_lck_dot);
    char *p_plain = join2(dir_a, "settings");
    check(im_write(p_plain, "x", 1u, true, "backup.imtx-01234567-0123456789abcdef-01234567") == IM_INVALID,
          "im_write rejects reserved constructed temp name");
    check(im_write(p_plain, "x", 1u, true, "imtx-manual") == IM_INVALID, "im_write rejects imtx- prefix");
    check(im_write(p_plain, "x", 1u, true, "IMTX-manual") == IM_INVALID, "im_write rejects IMTX- prefix");
    im_free(p_plain);
    im_free(p_dot); im_free(p_spc); im_free(p_83); im_free(p_lck); im_free(p_tx); im_free(p_par);

    /* Missing parent folder returns IM_MISSING immediately (no busy wait). */
    char *p_missing_dir = join2(work, "no_such_parent_dir\\save.bin");
    LARGE_INTEGER t0, t1, freq;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    check(im_file_lock_acquire(p_missing_dir, 500u, &bad) == IM_MISSING && bad == NULL, "missing parent -> IM_MISSING");
    QueryPerformanceCounter(&t1);
    uint64_t elapsed_ms = (uint64_t)(t1.QuadPart - t0.QuadPart) * 1000u / (uint64_t)freq.QuadPart;
    check(elapsed_ms < 250u, "missing parent does not spin for timeout_ms");
    im_free(p_missing_dir);

    /* 2. Same-process SetCurrentDirectoryW survival via im_file_lock_path. */
    wchar_t saved_cwd[MAX_PATH * 2];
    DWORD saved_len = GetCurrentDirectoryW(MAX_PATH * 2, saved_cwd);
    check(saved_len > 0u, "save cwd");
    wchar_t *w_dir_a = im_wide(dir_a);
    wchar_t *w_dir_b = im_wide(dir_b);
    check(SetCurrentDirectoryW(w_dir_a) != 0, "chdir dir_a");
    im_file_lock *rel_lock = NULL;
    check(im_file_lock_acquire("rel_save.bin", 0u, &rel_lock) == IM_OK && rel_lock != NULL, "acquire relative lock");
    check(SetCurrentDirectoryW(w_dir_b) != 0, "chdir dir_b while holding lock");
    const char *v1 = "dir-a-version-1";
    check(im_file_lock_write(rel_lock, v1, im_length(v1), true) == IM_OK, "write relative lock after chdir");
    char *in_a = join2(dir_a, "rel_save.bin");
    char *in_b = join2(dir_b, "rel_save.bin");
    check(bytes_eq(im_file_lock_path(rel_lock), v1, im_length(v1)), "read via im_file_lock_path after chdir");
    check(bytes_eq(in_a, v1, im_length(v1)) && !im_exists(in_b), "dir_a updated and dir_b untouched");
    /* Quarantine via im_file_lock_path after chdir. */
    char *quar = join2(dir_a, "rel_save.bin.corrupt");
    check(im_move(im_file_lock_path(rel_lock), quar) == IM_OK && bytes_eq(quar, v1, im_length(v1)) && !im_exists(in_a),
          "quarantine via im_file_lock_path after chdir");
    im_file_lock_release(rel_lock);
    SetCurrentDirectoryW(saved_cwd);
    im_free(quar); im_free(in_a); im_free(in_b); im_free(w_dir_a); im_free(w_dir_b);

    /* 3. Lock contention in-process (timeout=0 and bounded timeout) + replace=false + empty + multi-chunk. */
    char *target = join2(dir_a, "settings");
    im_file_lock *lk = NULL;
    check(im_file_lock_acquire(target, 0u, &lk) == IM_OK && lk != NULL, "acquire settings lock");
    im_file_lock *lk2 = (im_file_lock *)1;
    check(im_file_lock_acquire(target, 0u, &lk2) == IM_BUSY && lk2 == NULL, "timeout 0 -> IM_BUSY");
    QueryPerformanceCounter(&t0);
    check(im_file_lock_acquire(target, 60u, &lk2) == IM_BUSY && lk2 == NULL, "bounded timeout -> IM_BUSY");
    QueryPerformanceCounter(&t1);
    elapsed_ms = (uint64_t)(t1.QuadPart - t0.QuadPart) * 1000u / (uint64_t)freq.QuadPart;
    check(elapsed_ms >= 45u && elapsed_ms < 500u, "bounded wait elapsed within bounds");

    /* Mixed-separator contention (forward slash vs backslash) resolves to the same sidecar -> IM_BUSY. */
    im_text slash_target = {0};
    for (size_t i = 0; target[i]; i++) {
        char c = target[i] == '\\' ? '/' : target[i];
        im_add_bytes(&slash_target, &c, 1u);
    }
    check(im_file_lock_acquire(slash_target.data, 0u, &lk2) == IM_BUSY && lk2 == NULL, "mixed-separator contention -> IM_BUSY");
    im_text_free(&slash_target);

    /* Missing target + write/write-zero/flush/replace/abandon faults -> stays absent on every boundary. */
    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_WRITE, 0u);
    check(im_file_lock_write(lk, "abc", 3u, false) == IM_FAILED && !im_exists(target), "failed write keeps missing target absent");
    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_WRITE_ZERO, 0u);
    check(im_file_lock_write(lk, "abc", 3u, false) == IM_FAILED && !im_exists(target), "failed write-zero keeps missing target absent");
    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_FLUSH, 0u);
    check(im_file_lock_write(lk, "abc", 3u, false) == IM_FAILED && !im_exists(target), "failed flush keeps missing target absent");
    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_REPLACE, 0u);
    check(im_file_lock_write(lk, "abc", 3u, false) == IM_FAILED && !im_exists(target), "failed replace keeps missing target absent");
    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_ABANDON_BEFORE_REPLACE, 0u);
    check(im_file_lock_write(lk, "abc", 3u, false) == IM_FAILED && !im_exists(target), "abandoned write keeps missing target absent");
    size_t missing_cleaned = 0;
    check(im_file_lock_clean_abandoned(lk, &missing_cleaned) == IM_OK && missing_cleaned == 1u && !im_exists(target),
          "cleanup removes abandoned stage of missing target without creating target");

    /* replace=false succeeds once, then refuses second write with IM_EXISTS. */
    im_file_test_reset();
    const char *orig = "committed-v1-bytes";
    size_t orig_len = im_length(orig);
    check(im_file_lock_write(lk, orig, orig_len, false) == IM_OK, "replace=false initial create");
    check(bytes_eq(target, orig, orig_len), "initial create bytes match");
    check(im_file_lock_write(lk, "should-not-overwrite", 20u, false) == IM_EXISTS, "replace=false refuses overwrite");
    check(bytes_eq(target, orig, orig_len), "replace=false preserves original bytes");

    /* 4. Independent fault boundaries: WRITE, WRITE_ZERO, WRITE_SHORT, FLUSH, REPLACE, STAGE_EXISTS, ABANDON. */
    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_WRITE, 0u);
    check(im_file_lock_write(lk, "new-data", 8u, true) == IM_FAILED, "IM_FILE_FAULT_WRITE fails");
    im_file_test_stats st = im_file_test_get_stats();
    check(st.write_calls == 1u && st.flush_calls == 0u && st.replace_calls == 0u, "WRITE fault suppresses flush & replace");
    check(bytes_eq(target, orig, orig_len), "WRITE fault preserves target byte-for-byte");

    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_WRITE_ZERO, 0u);
    check(im_file_lock_write(lk, "new-data", 8u, true) == IM_FAILED, "IM_FILE_FAULT_WRITE_ZERO fails");
    st = im_file_test_get_stats();
    check(st.write_calls == 1u && st.flush_calls == 0u && st.replace_calls == 0u, "WRITE_ZERO suppresses flush & replace");
    check(bytes_eq(target, orig, orig_len), "WRITE_ZERO preserves target byte-for-byte");

    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_FLUSH, 0u);
    check(im_file_lock_write(lk, "new-data", 8u, true) == IM_FAILED, "IM_FILE_FAULT_FLUSH fails");
    st = im_file_test_get_stats();
    check(st.write_calls >= 1u && st.flush_calls == 1u && st.replace_calls == 0u, "FLUSH fault suppresses replace");
    check(bytes_eq(target, orig, orig_len), "FLUSH fault preserves target byte-for-byte");

    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_REPLACE, 0u);
    check(im_file_lock_write(lk, "new-data", 8u, true) == IM_FAILED, "IM_FILE_FAULT_REPLACE fails");
    st = im_file_test_get_stats();
    check(st.write_calls >= 1u && st.flush_calls == 1u && st.replace_calls == 1u, "REPLACE fault reached replace");
    check(bytes_eq(target, orig, orig_len), "REPLACE fault preserves target byte-for-byte");

    /* Ordinary failures left ZERO staging files behind. */
    size_t cleaned = 99u;
    check(im_file_lock_clean_abandoned(lk, &cleaned) == IM_OK && cleaned == 0u, "ordinary faults left no staging files");

    /* Short write loops to completion. */
    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_WRITE_SHORT, 0u);
    const char *short_v = "short-write-loop-payload";
    check(im_file_lock_write(lk, short_v, im_length(short_v), true) == IM_OK, "WRITE_SHORT loops to success");
    st = im_file_test_get_stats();
    check(st.write_calls >= 2u && st.flush_calls == 1u && st.replace_calls == 1u, "WRITE_SHORT performed >=2 writes");
    check(bytes_eq(target, short_v, im_length(short_v)), "WRITE_SHORT bytes intact");

    /* CREATE_NEW collision retry succeeds. */
    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_STAGE_EXISTS, 0u);
    check(im_file_lock_write(lk, orig, orig_len, true) == IM_OK, "STAGE_EXISTS retries and succeeds");
    st = im_file_test_get_stats();
    check(st.collision_retries == 1u, "collision_retries == 1");
    check(bytes_eq(target, orig, orig_len), "collision retry bytes intact");

    /* Empty (0-byte) and multi-chunk (> 1.1 MiB) writes succeed. */
    check(im_file_lock_write(lk, "", 0u, true) == IM_OK && bytes_eq(target, "", 0u), "0-byte locked write");
    size_t big_len = 1150000u;
    char *big = im_alloc(big_len);
    check(big != NULL, "alloc big");
    for (size_t i = 0; i < big_len; i++) big[i] = (char)(i & 0xFFu);
    check(im_file_lock_write(lk, big, big_len, true) == IM_OK && bytes_eq(target, big, big_len), "multi-chunk locked write");
    im_free(big);
    check(im_file_lock_write(lk, orig, orig_len, true) == IM_OK, "restore orig");

    /* 5. Abandoned write + exact cleanup precision + partial cleanup failure recovery. */
    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_ABANDON_BEFORE_REPLACE, 0u);
    check(im_file_lock_write(lk, "abandoned-bytes", 15u, true) == IM_FAILED, "ABANDON_BEFORE_REPLACE fails");
    check(bytes_eq(target, orig, orig_len), "abandoned write preserves committed target");

    /* Plant overlapping-basename sibling stage, unrelated .part, and a directory matching exact pattern. */
    char *sib_stage = join2(dir_a, "settings.backup.imtx-01234567-0123456789abcdef-01234567.part");
    char *manual_part = join2(dir_a, "settings.manual.part");
    char *dir_stage = join2(dir_a, "settings.imtx-00000001-0000000000000001-00000001.part");
    wchar_t *w_sib = im_wide(sib_stage);
    HANDLE hsib = CreateFileW(w_sib, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD wr = 0;
    if (hsib != INVALID_HANDLE_VALUE) { WriteFile(hsib, "sib", 3, &wr, NULL); CloseHandle(hsib); }
    im_free(w_sib);
    check(im_write(manual_part, "man", 3u, true, "m1") == IM_OK, "create manual .part");
    check(im_make_folder(dir_stage) == IM_OK, "create dir matching stage pattern");

    /* Create a 2nd matching abandoned file and hold it open exclusively to force partial cleanup failure. */
    char *held_stage = join2(dir_a, "settings.imtx-abcdef01-0123456789abcdef-00000099.part");
    wchar_t *w_held = im_wide(held_stage);
    HANDLE hheld = CreateFileW(w_held, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    check(hheld != INVALID_HANDLE_VALUE, "open held abandoned stage");
    cleaned = 99u;
    im_result cr = im_file_lock_clean_abandoned(lk, &cleaned);
    check(cr == IM_SHARING_VIOLATION && cleaned == 1u, "partial cleanup removes 1 and returns IM_SHARING_VIOLATION");
    CloseHandle(hheld);
    im_free(w_held);

    cleaned = 99u;
    check(im_file_lock_clean_abandoned(lk, &cleaned) == IM_OK && cleaned == 1u, "second cleanup removes remaining 1");
    cleaned = 99u;
    check(im_file_lock_clean_abandoned(lk, &cleaned) == IM_OK && cleaned == 0u, "third cleanup removes 0");
    check(bytes_eq(sib_stage, "sib", 3u), "sibling overlapping-basename stage preserved");
    check(bytes_eq(manual_part, "man", 3u), "unrelated manual .part preserved");
    check(im_exists(dir_stage), "directory matching stage pattern preserved");
    check(bytes_eq(target, orig, orig_len), "committed target still intact after cleanup");

    /* Next write succeeds cleanly. */
    const char *final_v = "final-recovered-v2";
    check(im_file_lock_write(lk, final_v, im_length(final_v), true) == IM_OK && bytes_eq(target, final_v, im_length(final_v)),
          "post-recovery transaction succeeds");

    im_file_lock_release(lk);
    im_file_lock_release(NULL);

    im_free(held_stage); im_free(dir_stage); im_free(manual_part); im_free(sib_stage);
    im_free(target); im_free(dir_a); im_free(dir_b);
}

static int cmd_hold_lock(const char *target, const char *ready_file, uint32_t hold_ms) {
    im_file_lock *lk = NULL;
    im_result r = im_file_lock_acquire(target, 5000u, &lk);
    if (r != IM_OK) {
        say("HOLD_ACQUIRE_FAIL\n");
        return 2;
    }
    if (im_write(ready_file, "ready", 5u, true, "rdy") != IM_OK) {
        im_file_lock_release(lk);
        return 3;
    }
    if (hold_ms == 0u) {
        for (;;) Sleep(1000);
    }
    Sleep(hold_ms);
    im_file_lock_release(lk);
    say("HOLD_DONE\n");
    return 0;
}

static int cmd_acquire_once(const char *target, uint32_t timeout_ms) {
    im_file_lock *lk = NULL;
    im_result r = im_file_lock_acquire(target, timeout_ms, &lk);
    if (r == IM_OK) {
        im_file_lock_release(lk);
        say("OK\n");
        return 0;
    }
    if (r == IM_BUSY) { say("BUSY\n"); return 10; }
    if (r == IM_ACCESS_DENIED) { say("ACCESS_DENIED\n"); return 11; }
    if (r == IM_MISSING) { say("MISSING\n"); return 12; }
    if (r == IM_INVALID) { say("INVALID\n"); return 13; }
    say("FAILED\n");
    return 14;
}

static int cmd_rmw_worker(const char *target, uint32_t iters, uint32_t timeout_ms) {
    for (uint32_t i = 0; i < iters; i++) {
        im_file_lock *lk = NULL;
        im_result r = im_file_lock_acquire(target, timeout_ms, &lk);
        if (r != IM_OK) {
            say("RMW_LOCK_FAIL\n");
            return 2;
        }
        uint32_t ver = 0;
        char *buf = NULL;
        size_t len = 0;
        im_result rr = im_read(im_file_lock_path(lk), 64u, &buf, &len);
        if (rr == IM_OK) {
            ver = parse_u32(buf);
            im_free(buf);
        } else if (rr != IM_MISSING) {
            im_file_lock_release(lk);
            say("RMW_READ_FAIL\n");
            return 3;
        }
        ver++;
        im_text next = {0};
        im_add_number(&next, ver, 1);
        im_result wr = next.failed ? IM_NO_MEMORY : im_file_lock_write(lk, next.data, next.length, true);
        im_text_free(&next);
        im_file_lock_release(lk);
        if (wr != IM_OK) {
            say("RMW_WRITE_FAIL\n");
            return 4;
        }
    }
    say("RMW_OK\n");
    return 0;
}

static int cmd_app_data(const char *app_name) {
    char *p = NULL;
    im_result r = im_app_data_dir(app_name, &p);
    if (r == IM_OK) {
        say("OK ");
        say(p);
        say("\n");
        im_free(p);
        return 0;
    }
    im_text out = {0};
    im_add(&out, "ERR ");
    im_add_number(&out, (uint64_t)r, 1);
    im_add(&out, "\n");
    if (!out.failed) say(out.data);
    im_text_free(&out);
    return 1;
}

static int cmd_clean_abandoned(const char *target) {
    im_file_lock *lk = NULL;
    im_result r = im_file_lock_acquire(target, 0u, &lk);
    if (r != IM_OK) {
        say("CLEAN_LOCK_FAIL\n");
        return 2;
    }
    size_t rem = 0;
    im_result cr = im_file_lock_clean_abandoned(lk, &rem);
    im_file_lock_release(lk);
    im_text out = {0};
    im_add(&out, cr == IM_OK ? "CLEAN_OK " : "CLEAN_ERR ");
    im_add_number(&out, (uint64_t)rem, 1);
    im_add(&out, "\n");
    if (!out.failed) say(out.data);
    im_text_free(&out);
    return cr == IM_OK ? 0 : 1;
}

typedef struct obs_rec {
    int count;
    im_file_tx_stage stages[8];
    uint64_t writes[8];
    uint64_t flushes[8];
    uint64_t replaces[8];
    bool stage_exists_at_1;
    bool stage_bytes_ok_at_3;
    bool target_bytes_ok_at_4;
    bool stage_gone_at_4;
    bool user_ok;
    const char *want_payload;
    size_t want_len;
    const char *nested_write_path;
} obs_rec;

static void test_tx_observer(im_file_tx_stage stage, const char *target_path,
                             const char *stage_path, void *user) {
    obs_rec *r = (obs_rec *)user;
    if (!r) return;
    r->user_ok = (target_path != NULL && stage_path != NULL);
    if (r->count < 8) {
        im_file_test_stats st = im_file_test_get_stats();
        r->stages[r->count] = stage;
        r->writes[r->count] = st.write_calls;
        r->flushes[r->count] = st.flush_calls;
        r->replaces[r->count] = st.replace_calls;
        r->count++;
    }
    if (r->nested_write_path && stage == IM_FILE_TX_AFTER_STAGE_CREATE) {
        (void)im_write(r->nested_write_path, "sig", 3u, true, "nested");
    }
    if (stage == IM_FILE_TX_AFTER_STAGE_CREATE) {
        r->stage_exists_at_1 = im_exists(stage_path);
    } else if (stage == IM_FILE_TX_AFTER_FLUSH_BEFORE_REPLACE && r->want_payload) {
        r->stage_bytes_ok_at_3 = bytes_eq(stage_path, r->want_payload, r->want_len);
    } else if (stage == IM_FILE_TX_AFTER_PUBLISH_BEFORE_RETURN && r->want_payload) {
        r->target_bytes_ok_at_4 = bytes_eq(target_path, r->want_payload, r->want_len);
        r->stage_gone_at_4 = !im_exists(stage_path);
    }
}

static void test_move_oom_disk_full_and_observers(const char *root) {
    char *dir = join2(root, "s27");
    check(im_make_folder(dir) == IM_OK, "mkdir s27");
    char *src = join2(dir, "src.bin");
    char *dst = join2(dir, "dst.bin");
    char *occ = join2(dir, "occupied.bin");
    check(im_write(src, "move-body", 9u, true, "m1") == IM_OK, "seed move src");
    check(im_write(occ, "keep-occ", 8u, true, "m2") == IM_OK, "seed occupied dst");

    /* NULL validation happens before wide-path allocation even when IM_FILE_FAULT_READ_ALLOC is armed. */
    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_READ_ALLOC, 0u);
    check(im_move(NULL, dst) == IM_INVALID && im_move(src, NULL) == IM_INVALID,
          "im_move NULL paths return IM_INVALID before allocation");
    check(im_file_test_get_stats().read_alloc_calls == 0u, "im_move NULL did not consume alloc fault");

    /* im_move OOM on first path (from) leaves source intact and destination absent, then retry succeeds. */
    check(im_move(src, dst) == IM_NO_MEMORY && im_exists(src) && !im_exists(dst) && bytes_eq(src, "move-body", 9u),
          "im_move OOM on from returns IM_NO_MEMORY without moving");
    check(im_move(src, dst) == IM_OK && !im_exists(src) && bytes_eq(dst, "move-body", 9u),
          "im_move retry succeeds after from OOM");
    check(im_move(dst, src) == IM_OK && im_exists(src) && !im_exists(dst), "restore src after from-OOM retry");

    /* im_move OOM on second path (to) leaves source intact and destination absent, then retry succeeds. */
    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_READ_ALLOC, 1u);
    check(im_move(src, dst) == IM_NO_MEMORY && im_exists(src) && !im_exists(dst) && bytes_eq(src, "move-body", 9u),
          "im_move OOM on to returns IM_NO_MEMORY without moving");

    /* im_move to occupied destination returns IM_EXISTS without replacing. */
    check(im_move(src, occ) == IM_EXISTS && bytes_eq(src, "move-body", 9u) && bytes_eq(occ, "keep-occ", 8u),
          "im_move occupied dst returns IM_EXISTS without replacing");

    /* Retry after second one-shot OOM succeeds cleanly. */
    check(im_move(src, dst) == IM_OK && !im_exists(src) && bytes_eq(dst, "move-body", 9u),
          "im_move retry succeeds after to OOM");

    /* IM_FILE_FAULT_DISK_FULL after partial staging write (normal, 1-byte, and delayed multi-chunk). */
    char *target = join2(dir, "save.dat");
    im_file_lock *lk = NULL;
    check(im_file_lock_acquire(target, 1000u, &lk) == IM_OK, "acquire s27 lock");
    const char *orig = "committed-v0";
    check(im_file_lock_write(lk, orig, im_length(orig), true) == IM_OK, "seed committed-v0");

    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_DISK_FULL, 0u);
    const char *df_payload = "disk-full-partial-payload"; /* 25 bytes -> 12 byte prefix */
    check(im_file_lock_write(lk, df_payload, im_length(df_payload), true) == IM_FAILED,
          "IM_FILE_FAULT_DISK_FULL returns IM_FAILED");
    im_file_test_stats st = im_file_test_get_stats();
    size_t cleaned = 99u;
    check(st.write_calls == 1u && st.flush_calls == 0u && st.replace_calls == 0u &&
          st.disk_full_partial_bytes == 12u && bytes_eq(target, orig, im_length(orig)) &&
          im_file_lock_clean_abandoned(lk, &cleaned) == IM_OK && cleaned == 0u,
          "IM_FILE_FAULT_DISK_FULL wrote 12B partial prefix, skipped flush/replace, preserved target, cleaned stage");

    /* 1-byte disk-full fails cleanly with 0 partial bytes. */
    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_DISK_FULL, 0u);
    check(im_file_lock_write(lk, "x", 1u, true) == IM_FAILED &&
          im_file_test_get_stats().disk_full_partial_bytes == 0u &&
          bytes_eq(target, orig, im_length(orig)),
          "1-byte IM_FILE_FAULT_DISK_FULL failed cleanly");

    /* Delayed multi-chunk disk-full (after_calls=1 on 1150000 bytes -> chunk 1 writes 50712B prefix then fails). */
    size_t big_len = 1150000u;
    char *big = im_alloc(big_len);
    check(big != NULL, "alloc big for disk-full");
    for (size_t i = 0; i < big_len; i++) big[i] = (char)((i * 7u) & 0xFFu);
    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_DISK_FULL, 1u);
    check(im_file_lock_write(lk, big, big_len, true) == IM_FAILED, "delayed multi-chunk DISK_FULL fails");
    st = im_file_test_get_stats();
    cleaned = 99u;
    check(st.write_calls == 2u && st.flush_calls == 0u && st.replace_calls == 0u &&
          st.disk_full_partial_bytes == (uint64_t)((big_len - 0x100000u) / 2u) &&
          bytes_eq(target, orig, im_length(orig)) &&
          im_file_lock_clean_abandoned(lk, &cleaned) == IM_OK && cleaned == 0u,
          "delayed multi-chunk DISK_FULL wrote chunk-1 partial prefix and cleaned stage");
    im_free(big);

    /* Observer ordered firing [1,2,3,4], exact per-stage counters, stage/target bytes, and context identity. */
    im_file_test_reset();
    obs_rec obs = {0};
    const char *obs_v1 = "observer-committed-v1";
    char *nested_sig = join2(dir, "nested_sig.flag");
    obs.want_payload = obs_v1;
    obs.want_len = im_length(obs_v1);
    obs.nested_write_path = nested_sig;
    im_file_test_set_observer(test_tx_observer, &obs);
    check(im_file_lock_write(lk, obs_v1, obs.want_len, true) == IM_OK && im_exists(nested_sig), "observed write with nested im_write succeeds");
    im_free(nested_sig);
    check(obs.user_ok && obs.count == 4 &&
          obs.stages[0] == IM_FILE_TX_AFTER_STAGE_CREATE && obs.writes[0] == 0u && obs.flushes[0] == 0u && obs.replaces[0] == 0u && obs.stage_exists_at_1 &&
          obs.stages[1] == IM_FILE_TX_AFTER_WRITE_BEFORE_FLUSH && obs.writes[1] >= 1u && obs.flushes[1] == 0u && obs.replaces[1] == 0u &&
          obs.stages[2] == IM_FILE_TX_AFTER_FLUSH_BEFORE_REPLACE && obs.flushes[2] == 1u && obs.replaces[2] == 0u && obs.stage_bytes_ok_at_3 &&
          obs.stages[3] == IM_FILE_TX_AFTER_PUBLISH_BEFORE_RETURN && obs.replaces[3] >= 1u && obs.target_bytes_ok_at_4 && obs.stage_gone_at_4,
          "observer fired [1,2,3,4] in order with exact per-stage counters and file contents");

    /* Failure at flush fires [1,2] only; replace=false (IM_EXISTS) and REPLACE fault fire [1,2,3] only. */
    obs = (obs_rec){0};
    im_file_test_fail_next(IM_FILE_FAULT_FLUSH, 0u);
    check(im_file_lock_write(lk, "no-flush", 8u, true) == IM_FAILED && obs.count == 2 &&
          obs.stages[0] == IM_FILE_TX_AFTER_STAGE_CREATE && obs.stages[1] == IM_FILE_TX_AFTER_WRITE_BEFORE_FLUSH,
          "flush failure fired only stages 1 and 2");

    obs = (obs_rec){0};
    check(im_file_lock_write(lk, "no-repl", 7u, false) == IM_EXISTS && obs.count == 3 &&
          obs.stages[2] == IM_FILE_TX_AFTER_FLUSH_BEFORE_REPLACE,
          "IM_EXISTS fired stages 1..3 with no publish stage 4");

    obs = (obs_rec){0};
    im_file_test_fail_next(IM_FILE_FAULT_REPLACE, 0u);
    check(im_file_lock_write(lk, "fail-repl", 9u, true) == IM_FAILED && obs.count == 3 &&
          obs.stages[2] == IM_FILE_TX_AFTER_FLUSH_BEFORE_REPLACE,
          "REPLACE fault fired stages 1..3 with no publish stage 4");

    /* ABANDON_BEFORE_REPLACE fires stages [1,2,3] after flush completes, with no publish stage 4, and leaves stage for cleanup. */
    obs = (obs_rec){0};
    im_file_test_fail_next(IM_FILE_FAULT_ABANDON_BEFORE_REPLACE, 0u);
    check(im_file_lock_write(lk, "aband-obs", 9u, true) == IM_FAILED && obs.count == 3 &&
          obs.stages[0] == IM_FILE_TX_AFTER_STAGE_CREATE &&
          obs.stages[1] == IM_FILE_TX_AFTER_WRITE_BEFORE_FLUSH &&
          obs.stages[2] == IM_FILE_TX_AFTER_FLUSH_BEFORE_REPLACE,
          "ABANDON_BEFORE_REPLACE fired stages [1,2,3] with no publish stage 4");
    cleaned = 0u;
    check(im_file_lock_clean_abandoned(lk, &cleaned) == IM_OK && cleaned == 1u,
          "cleaned abandoned stage from observer test");

    /* Unregistering with NULL and im_file_test_reset prevent stale callbacks. */
    obs = (obs_rec){0};
    im_file_test_set_observer(NULL, NULL);
    check(im_file_lock_write(lk, "silent-1", 8u, true) == IM_OK && obs.count == 0,
          "NULL observer unregisters cleanly");
    im_file_test_set_observer(test_tx_observer, &obs);
    im_file_test_reset();
    check(im_file_lock_write(lk, "silent-2", 8u, true) == IM_OK && obs.count == 0,
          "im_file_test_reset clears installed observer");

    im_file_lock_release(lk);
    im_free(target);
    im_free(occ);
    im_free(dst);
    im_free(src);
    im_free(dir);
}

typedef struct pause_ctx {
    uint32_t pause_stage;
    const char *ready_flag;
} pause_ctx;

static void pause_observer(im_file_tx_stage stage, const char *target_path,
                           const char *stage_path, void *user) {
    (void)target_path;
    (void)stage_path;
    pause_ctx *ctx = (pause_ctx *)user;
    if (!ctx || (uint32_t)stage != ctx->pause_stage) return;
    wchar_t *wr = im_wide(ctx->ready_flag);
    if (wr) {
        HANDLE f = CreateFileW(wr, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD w = 0;
            WriteFile(f, "READY", 5u, &w, NULL);
            CloseHandle(f);
        }
        im_free(wr);
    }
    for (;;) Sleep(500);
}

static int cmd_write_pause(const char *target, const char *ready_flag, uint32_t pause_stage, const char *payload) {
    im_file_lock *lk = NULL;
    if (im_file_lock_acquire(target, 5000u, &lk) != IM_OK) {
        say("PAUSE_LOCK_FAIL\n");
        return 2;
    }
    pause_ctx ctx = {.pause_stage = pause_stage, .ready_flag = ready_flag};
    im_file_test_reset();
    im_file_test_set_observer(pause_observer, &ctx);
    im_result r = im_file_lock_write(lk, payload, im_length(payload), true);
    im_file_lock_release(lk);
    return r == IM_OK ? 0 : 1;
}

typedef struct pub_obs_ctx {
    int count;
    int stages[16];
    bool dest_absent_precommit;
    bool dest_present_postcommit;
    const char *toctou_create_dir;
    const char *toctou_sentinel_file;
    HANDLE hold_handle;
    bool hold_first_write;
    char *captured_stage_dir;
    bool run_clean_during_active;
    size_t active_cleaned;
    im_result active_clean_rc;
    bool run_competing_publisher;
    im_result competing_rc;
    const char *replace_stage_with_junction_target;
    char *replaced_stage_path;
    bool junction_created;
} pub_obs_ctx;

static bool create_dir_junction(const char *junction_path, const char *target_path) {
    im_text cmd = {0};
    im_add(&cmd, "cmd.exe /c mklink /J \"");
    im_add(&cmd, junction_path);
    im_add(&cmd, "\" \"");
    im_add(&cmd, target_path);
    im_add(&cmd, "\" >nul 2>nul");
    if (cmd.failed) {
        im_text_free(&cmd);
        return false;
    }
    wchar_t *wcmd = im_wide(cmd.data);
    im_text_free(&cmd);
    if (!wcmd) return false;
    STARTUPINFOW si = {0};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {0};
    BOOL ok = CreateProcessW(NULL, wcmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    im_free(wcmd);
    if (!ok) return false;
    WaitForSingleObject(pi.hProcess, 10000);
    DWORD code = 1u;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (code != 0u) return false;
    wchar_t *wj = im_wide(junction_path);
    if (!wj) return false;
    DWORD attr = GetFileAttributesW(wj);
    im_free(wj);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0u;
}

typedef struct find_stage_ctx {
    const char *dir;
    const char *prefix;
    char *found;
} find_stage_ctx;

static bool find_stage_cb(void *user, const char *name, bool folder) {
    find_stage_ctx *ctx = (find_stage_ctx *)user;
    if (!folder || ctx->found) return true;
    size_t plen = 0u;
    while (ctx->prefix[plen]) plen++;
    size_t nlen = 0u;
    while (name[nlen]) nlen++;
    if (nlen > plen + 4u && memcmp(name, ctx->prefix, plen) == 0 &&
        memcmp(name + nlen - 4u, ".dir", 4u) == 0) {
        ctx->found = join2(ctx->dir, name);
        return false;
    }
    return true;
}

static void publish_test_observer(im_file_tx_stage stage, const char *target_path,
                                  const char *stage_path, void *user) {
    pub_obs_ctx *ctx = (pub_obs_ctx *)user;
    if (!ctx) return;
    if (ctx->count < 16) ctx->stages[ctx->count] = (int)stage;
    ctx->count++;
    if (stage == IM_FILE_TX_AFTER_STAGE_CREATE ||
        stage == IM_FILE_TX_AFTER_WRITE_BEFORE_FLUSH ||
        stage == IM_FILE_TX_AFTER_FLUSH_BEFORE_REPLACE) {
        if (im_exists(target_path)) ctx->dest_absent_precommit = false;
    } else if (stage == IM_FILE_TX_AFTER_PUBLISH_BEFORE_RETURN) {
        if (im_exists(target_path)) ctx->dest_present_postcommit = true;
    }
    if (stage == IM_FILE_TX_AFTER_STAGE_CREATE && ctx->replace_stage_with_junction_target && stage_path) {
        const char *jtarget = ctx->replace_stage_with_junction_target;
        ctx->replace_stage_with_junction_target = NULL;
        im_text sd = {0};
        im_add(&sd, stage_path);
        ctx->replaced_stage_path = sd.failed ? NULL : sd.data;
        if (sd.failed) im_text_free(&sd);
        wchar_t *ws = im_wide(stage_path);
        if (ws) {
            if (RemoveDirectoryW(ws)) {
                ctx->junction_created = create_dir_junction(stage_path, jtarget);
            }
            im_free(ws);
        }
    }
    if (stage == IM_FILE_TX_AFTER_FLUSH_BEFORE_REPLACE && ctx->run_clean_during_active) {
        ctx->run_clean_during_active = false;
        ctx->active_cleaned = 99u;
        ctx->active_clean_rc = im_publish_dir_clean_abandoned(target_path, &ctx->active_cleaned);
    }
    if (stage == IM_FILE_TX_AFTER_FLUSH_BEFORE_REPLACE && ctx->hold_first_write &&
        ctx->hold_handle == INVALID_HANDLE_VALUE && stage_path) {
        ctx->hold_first_write = false;
        im_text sd = {0};
        im_add(&sd, stage_path);
        ctx->captured_stage_dir = sd.failed ? NULL : sd.data;
        if (sd.failed) im_text_free(&sd);
        char *first_f = join2(stage_path, "capture.png");
        wchar_t *ws = im_wide(first_f);
        im_free(first_f);
        if (ws) {
            ctx->hold_handle = CreateFileW(ws, GENERIC_READ, FILE_SHARE_READ,
                                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            im_free(ws);
        }
    }
    if (stage == IM_FILE_TX_AFTER_FLUSH_BEFORE_REPLACE && ctx->run_competing_publisher) {
        ctx->run_competing_publisher = false;
        im_publish_entry winner[2] = {
            {.name = "capture.png", .data = "WINNER-PNG", .length = 10u},
            {.name = "layout.json", .data = "{\"winner\":1}", .length = 12u},
        };
        ctx->competing_rc = im_publish_dir(target_path, winner, 2u);
    }
    if (stage == IM_FILE_TX_AFTER_FLUSH_BEFORE_REPLACE && ctx->toctou_create_dir && ctx->toctou_sentinel_file) {
        (void)im_make_folder(ctx->toctou_create_dir);
        (void)im_write(ctx->toctou_sentinel_file, "FOREIGN-RACE", 12u, true, "race");
    }
}

static bool count_entries_cb(void *user, const char *name, bool folder) {
    (void)name;
    (void)folder;
    size_t *cnt = (size_t *)user;
    (*cnt)++;
    return true;
}

static size_t count_dir_entries(const char *dir) {
    size_t n = 0u;
    (void)im_list(dir, count_entries_cb, &n);
    return n;
}

static void test_publish_dir_and_faults(const char *root) {
    char *dir = join2(root, "publish_dir");
    check(im_make_folder(dir) == IM_OK, "create publish_dir test root");

    im_publish_entry valid_pair[2] = {
        {.name = "capture.png", .data = "\x89PNG\r\n\x1a\nPAYLOAD", .length = 15u},
        {.name = "layout.json", .data = "{\"ok\":true}", .length = 11u},
    };
    char *bad_dest = join2(dir, "out_bad");

    /* 1. Upfront argument and filename validation with zero filesystem changes. */
    size_t before_n = count_dir_entries(dir);
    check(im_publish_dir(NULL, valid_pair, 2u) == IM_INVALID, "publish NULL dir refused");
    check(im_publish_dir("", valid_pair, 2u) == IM_INVALID, "publish empty dir refused");
    check(im_publish_dir(bad_dest, NULL, 2u) == IM_INVALID, "publish NULL entries refused");
    check(im_publish_dir(bad_dest, valid_pair, 0u) == IM_INVALID, "publish count=0 refused");
    im_publish_entry null_data = {.name = "x.bin", .data = NULL, .length = 5u};
    check(im_publish_dir(bad_dest, &null_data, 1u) == IM_INVALID, "publish NULL data with len>0 refused");
    const char *bad_names[] = {
        "", ".", "..", "a/b", "a\\b", "a:b", "CON", "con.txt", "NUL", "FOO~1.TXT",
        "trail ", "trail.", "x.lock",
        "x.imtx-01234567-0123456789abcdef-01234567.part",
        "x.imtx-01234567-0123456789abcdef-01234567.dir",
    };
    for (size_t i = 0u; i < sizeof(bad_names) / sizeof(bad_names[0]); i++) {
        im_publish_entry e = {.name = bad_names[i], .data = "ok", .length = 2u};
        check(im_publish_dir(bad_dest, &e, 1u) == IM_INVALID, "publish bad entry name refused");
    }
    im_publish_entry dup_pair[2] = {
        {.name = "Layout.json", .data = "a", .length = 1u},
        {.name = "layout.json", .data = "b", .length = 1u},
    };
    pub_obs_ctx dup_obs = {.dest_absent_precommit = true, .hold_handle = INVALID_HANDLE_VALUE};
    im_file_test_reset();
    im_file_test_set_observer(publish_test_observer, &dup_obs);
    check(im_publish_dir(bad_dest, dup_pair, 2u) == IM_INVALID, "publish case-insensitive duplicate refused");
    im_file_test_reset();
    check(dup_obs.count == 0, "duplicate check did not stage");
    char *reserved_dest = join2(dir, "cap.imtx-01234567-0123456789abcdef-01234567.dir");
    check(im_publish_dir(reserved_dest, valid_pair, 2u) == IM_INVALID, "publish reserved .dir dest refused");
    im_free(reserved_dest);
    char *missing_parent = join2(dir, "no_such_parent\\child");
    check(im_publish_dir(missing_parent, valid_pair, 2u) == IM_MISSING, "publish missing parent returns IM_MISSING");
    im_free(missing_parent);
    check(count_dir_entries(dir) == before_n, "all upfront refusals left zero filesystem mutations");

    /* 2. Successful atomic publication (PNG + JSON + 0-byte file) with observer proving pre-commit absence. */
    char *ok_dest = join2(dir, "pub_ok");
    im_publish_entry trio[3] = {
        {.name = "capture.png", .data = valid_pair[0].data, .length = valid_pair[0].length},
        {.name = "layout.json", .data = valid_pair[1].data, .length = valid_pair[1].length},
        {.name = "empty.bin", .data = NULL, .length = 0u},
    };
    pub_obs_ctx obs = {
        .dest_absent_precommit = true,
        .hold_handle = INVALID_HANDLE_VALUE,
        .run_clean_during_active = true,
    };
    im_file_test_reset();
    im_file_test_set_observer(publish_test_observer, &obs);
    check(im_publish_dir(ok_dest, trio, 3u) == IM_OK, "im_publish_dir trio succeeds");
    im_file_test_reset();
    check(obs.active_clean_rc == IM_OK && obs.active_cleaned == 0u,
          "clean_abandoned during active publication skipped live staging dir");
    check(obs.count == 6 &&
          obs.stages[0] == IM_FILE_TX_AFTER_STAGE_CREATE &&
          obs.stages[1] == IM_FILE_TX_AFTER_WRITE_BEFORE_FLUSH &&
          obs.stages[2] == IM_FILE_TX_AFTER_WRITE_BEFORE_FLUSH &&
          obs.stages[3] == IM_FILE_TX_AFTER_WRITE_BEFORE_FLUSH &&
          obs.stages[4] == IM_FILE_TX_AFTER_FLUSH_BEFORE_REPLACE &&
          obs.stages[5] == IM_FILE_TX_AFTER_PUBLISH_BEFORE_RETURN,
          "trio publish fired exact stage sequence [1,2,2,2,3,4]");
    check(obs.dest_absent_precommit && obs.dest_present_postcommit,
          "dest absent at every precommit observer stage and present at stage 4");
    check(count_dir_entries(dir) == before_n + 1u, "only published directory exists in parent");
    char *p_png = join2(ok_dest, "capture.png");
    char *p_json = join2(ok_dest, "layout.json");
    char *p_empty = join2(ok_dest, "empty.bin");
    char *rd = NULL;
    size_t rl = 0u;
    check(im_read(p_png, 4096u, &rd, &rl) == IM_OK && rl == 15u && memcmp(rd, trio[0].data, 15u) == 0, "PNG bytes match");
    im_free(rd); rd = NULL;
    check(im_read(p_json, 4096u, &rd, &rl) == IM_OK && rl == 11u && memcmp(rd, trio[1].data, 11u) == 0, "JSON bytes match");
    im_free(rd); rd = NULL;
    check(im_read(p_empty, 4096u, &rd, &rl) == IM_OK && rl == 0u, "0-byte entry published cleanly");
    im_free(rd); rd = NULL;
    im_free(p_png); im_free(p_json); im_free(p_empty);

    /* 3. Occupied directory & occupied file refusal leaving foreign sentinels untouched without staging. */
    char *occ_dir = join2(dir, "occ_dir");
    char *occ_sent = join2(occ_dir, "keep.txt");
    check(im_make_folder(occ_dir) == IM_OK && im_write(occ_sent, "KEEP-DIR", 8u, true, "k1") == IM_OK, "seed occupied dir");
    pub_obs_ctx occ_obs = {.dest_absent_precommit = true, .hold_handle = INVALID_HANDLE_VALUE};
    im_file_test_reset();
    im_file_test_set_observer(publish_test_observer, &occ_obs);
    check(im_publish_dir(occ_dir, valid_pair, 2u) == IM_EXISTS, "occupied dir returns IM_EXISTS");
    im_file_test_reset();
    check(occ_obs.count == 0, "occupied dir did not stage");
    check(im_read(occ_sent, 4096u, &rd, &rl) == IM_OK && rl == 8u && memcmp(rd, "KEEP-DIR", 8u) == 0, "occupied dir sentinel intact");
    im_free(rd); rd = NULL;
    char *occ_file = join2(dir, "occ_file");
    check(im_write(occ_file, "KEEP-FILE", 9u, true, "k2") == IM_OK, "seed occupied file");
    check(im_publish_dir(occ_file, valid_pair, 2u) == IM_EXISTS, "occupied file returns IM_EXISTS");
    check(im_read(occ_file, 4096u, &rd, &rl) == IM_OK && rl == 9u && memcmp(rd, "KEEP-FILE", 9u) == 0, "occupied file sentinel intact");
    im_free(rd); rd = NULL;

    /* 4. Concurrent TOCTOU foreign replacement created before MoveFileExW -> IM_EXISTS + foreign sentinel intact. */
    char *race_dest = join2(dir, "race_dest");
    char *race_sent = join2(race_dest, "foreign.txt");
    pub_obs_ctx race_obs = {
        .dest_absent_precommit = true,
        .toctou_create_dir = race_dest,
        .toctou_sentinel_file = race_sent,
        .hold_handle = INVALID_HANDLE_VALUE,
    };
    im_file_test_reset();
    im_file_test_set_observer(publish_test_observer, &race_obs);
    size_t before_race = count_dir_entries(dir);
    check(im_publish_dir(race_dest, valid_pair, 2u) == IM_EXISTS, "concurrent TOCTOU replacement returns IM_EXISTS");
    im_file_test_reset();
    check(im_read(race_sent, 4096u, &rd, &rl) == IM_OK && rl == 12u && memcmp(rd, "FOREIGN-RACE", 12u) == 0,
          "TOCTOU foreign replacement sentinel untouched");
    check(count_dir_entries(dir) == before_race + 1u, "TOCTOU failure cleaned staging dir");

    /* 4b. Competing publisher racing to the same destination: inner wins (IM_OK), outer loses (IM_EXISTS), winner intact. */
    char *comp_dest = join2(dir, "comp_dest");
    pub_obs_ctx comp_obs = {
        .dest_absent_precommit = true,
        .hold_handle = INVALID_HANDLE_VALUE,
        .run_competing_publisher = true,
    };
    im_file_test_reset();
    im_file_test_set_observer(publish_test_observer, &comp_obs);
    size_t before_comp = count_dir_entries(dir);
    check(im_publish_dir(comp_dest, valid_pair, 2u) == IM_EXISTS, "losing competing publisher returns IM_EXISTS");
    im_file_test_reset();
    check(comp_obs.competing_rc == IM_OK, "winning competing publisher returned IM_OK");
    char *comp_png = join2(comp_dest, "capture.png");
    char *comp_json = join2(comp_dest, "layout.json");
    check(im_read(comp_png, 4096u, &rd, &rl) == IM_OK && rl == 10u && memcmp(rd, "WINNER-PNG", 10u) == 0, "winner PNG intact");
    im_free(rd); rd = NULL;
    check(im_read(comp_json, 4096u, &rd, &rl) == IM_OK && rl == 12u && memcmp(rd, "{\"winner\":1}", 12u) == 0, "winner JSON intact");
    im_free(rd); rd = NULL;
    check(count_dir_entries(dir) == before_comp + 1u, "losing competing publisher cleaned its staging dir");
    im_free(comp_png); im_free(comp_json); im_free(comp_dest);

    /* 5. Output-index-targeted faults across multi-chunk output 0 (>1 MiB) and output 1, plus WRITE/WRITE_ZERO/FLUSH/DISK_FULL/REPLACE/STAGE_EXISTS. */
    size_t big_len = 1200000u;
    char *big_png = (char *)im_alloc(big_len);
    check(big_png != NULL, "alloc multi-chunk PNG buffer");
    if (big_png) {
        memset(big_png, 0x5A, big_len);
        im_publish_entry big_pair[2] = {
            {.name = "big.png", .data = big_png, .length = big_len},
            {.name = "layout.json", .data = valid_pair[1].data, .length = valid_pair[1].length},
        };
        char *fault_dest = join2(dir, "fault_dest");
        size_t base_cnt = count_dir_entries(dir);

        /* Fault output 1 (JSON) with DISK_FULL after multi-chunk output 0 (PNG) succeeds! */
        im_file_test_reset();
        im_file_test_fail_next_output(IM_FILE_FAULT_WRITE_SHORT, 0u, 0u);
        im_file_test_fail_next_output(IM_FILE_FAULT_DISK_FULL, 1u, 0u);
        check(im_publish_dir(fault_dest, big_pair, 2u) == IM_FAILED, "DISK_FULL on output 1 after multi-chunk output 0 fails");
        check(!im_exists(fault_dest) && count_dir_entries(dir) == base_cnt, "no dest or leftover staging after output 1 DISK_FULL");

        /* Fault output 0 with DISK_FULL, WRITE, WRITE_ZERO, FLUSH; output 1 with WRITE, WRITE_ZERO, FLUSH; commit with REPLACE. */
        im_file_fault_kind kinds0[4] = {IM_FILE_FAULT_DISK_FULL, IM_FILE_FAULT_WRITE, IM_FILE_FAULT_WRITE_ZERO, IM_FILE_FAULT_FLUSH};
        for (int k = 0; k < 4; k++) {
            im_file_test_reset();
            im_file_test_fail_next_output(kinds0[k], 0u, 0u);
            check(im_publish_dir(fault_dest, valid_pair, 2u) == IM_FAILED, "output 0 fault fails");
            check(!im_exists(fault_dest) && count_dir_entries(dir) == base_cnt, "output 0 fault leaves clean parent");
        }
        /* Output 0 WRITE_SHORT alone succeeds and writes exact bytes. */
        char *short0_dest = join2(dir, "short0_ok");
        im_file_test_reset();
        im_file_test_fail_next_output(IM_FILE_FAULT_WRITE_SHORT, 0u, 0u);
        check(im_publish_dir(short0_dest, valid_pair, 2u) == IM_OK, "output 0 WRITE_SHORT recovers to IM_OK");
        check(im_file_test_get_stats().write_calls >= 3u, "output 0 WRITE_SHORT looped extra write call");
        char *s0p = join2(short0_dest, "capture.png");
        char *s0j = join2(short0_dest, "layout.json");
        check(im_read(s0p, 4096u, &rd, &rl) == IM_OK && rl == valid_pair[0].length &&
              memcmp(rd, valid_pair[0].data, valid_pair[0].length) == 0,
              "output 0 WRITE_SHORT PNG bytes intact");
        im_free(rd); rd = NULL;
        check(im_read(s0j, 4096u, &rd, &rl) == IM_OK && rl == valid_pair[1].length &&
              memcmp(rd, valid_pair[1].data, valid_pair[1].length) == 0,
              "output 0 WRITE_SHORT JSON bytes intact");
        im_free(rd); rd = NULL; im_free(s0p); im_free(s0j); im_free(short0_dest);
        base_cnt = count_dir_entries(dir);

        /* Output 1 WRITE_SHORT alone succeeds and writes exact bytes. */
        char *short_dest = join2(dir, "short_ok");
        im_file_test_reset();
        im_file_test_fail_next_output(IM_FILE_FAULT_WRITE_SHORT, 1u, 0u);
        check(im_publish_dir(short_dest, valid_pair, 2u) == IM_OK, "output 1 WRITE_SHORT recovers to IM_OK");
        check(im_file_test_get_stats().write_calls >= 3u, "output 1 WRITE_SHORT looped extra write call");
        char *sj = join2(short_dest, "layout.json");
        check(im_read(sj, 4096u, &rd, &rl) == IM_OK && rl == 11u && memcmp(rd, valid_pair[1].data, 11u) == 0,
              "output 1 WRITE_SHORT bytes intact");
        im_free(rd); rd = NULL; im_free(sj); im_free(short_dest);
        base_cnt = count_dir_entries(dir);
        im_file_fault_kind kinds1[3] = {IM_FILE_FAULT_WRITE, IM_FILE_FAULT_WRITE_ZERO, IM_FILE_FAULT_FLUSH};
        for (int k = 0; k < 3; k++) {
            im_file_test_reset();
            im_file_test_fail_next_output(kinds1[k], 1u, 0u);
            check(im_publish_dir(fault_dest, valid_pair, 2u) == IM_FAILED, "output 1 fault fails");
            check(!im_exists(fault_dest) && count_dir_entries(dir) == base_cnt, "output 1 fault leaves clean parent");
        }
        im_file_test_reset();
        im_file_test_fail_next(IM_FILE_FAULT_REPLACE, 0u);
        check(im_publish_dir(fault_dest, valid_pair, 2u) == IM_FAILED, "REPLACE fault fails");
        check(!im_exists(fault_dest) && count_dir_entries(dir) == base_cnt, "REPLACE fault leaves clean parent");

        /* Genuine CreateDirectoryW STAGE_EXISTS collision retry preserves foreign staging dir + sentinel. */
        char *col_dest = join2(dir, "col_dest");
        im_file_test_reset();
        im_file_test_fail_next(IM_FILE_FAULT_STAGE_EXISTS, 0u);
        check(im_publish_dir(col_dest, valid_pair, 2u) == IM_OK, "STAGE_EXISTS collision retry succeeds");
        im_file_test_stats st_col = im_file_test_get_stats();
        check(st_col.collision_retries >= 1u && im_exists(col_dest), "collision retry recorded and dest published");
        find_stage_ctx fsc = {.dir = dir, .prefix = "col_dest.imtx-", .found = NULL};
        (void)im_list(dir, find_stage_cb, &fsc);
        check(fsc.found != NULL, "foreign colliding staging directory preserved");
        if (fsc.found) {
            char *fsent = join2(fsc.found, "foreign.txt");
            check(im_read(fsent, 4096u, &rd, &rl) == IM_OK && rl == 4u && memcmp(rd, "KEEP", 4u) == 0,
                  "foreign colliding staging sentinel untouched");
            im_free(rd); rd = NULL;
            im_delete(fsent);
            im_free(fsent);
            wchar_t *wfs = im_wide(fsc.found);
            if (wfs) {
                RemoveDirectoryW(wfs);
                im_free(wfs);
            }
            im_free(fsc.found);
        }
        im_free(col_dest);

        /* Observer-driven staging-directory junction substitution: publisher refuses and rollback leaves foreign sentinel untouched. */
        char *junc_target = join2(dir, "junc_foreign_target");
        char *junc_sent = join2(junc_target, "keep.txt");
        char *junc_dest = join2(dir, "junc_dest");
        check(im_make_folder(junc_target) == IM_OK, "create foreign junction target");
        check(im_write(junc_sent, "FOREIGN-JUNCTION", 16u, true, "junc") == IM_OK, "write foreign junction sentinel");
        pub_obs_ctx junc_obs = {
            .dest_absent_precommit = true,
            .hold_handle = INVALID_HANDLE_VALUE,
            .replace_stage_with_junction_target = junc_target,
        };
        im_file_test_reset();
        im_file_test_set_observer(publish_test_observer, &junc_obs);
        im_result jrc = im_publish_dir(junc_dest, valid_pair, 2u);
        im_file_test_reset();
        check(junc_obs.junction_created, "observer replaced staging dir with real NTFS junction");
        check(jrc == IM_ACCESS_DENIED && !im_exists(junc_dest), "junction-substituted staging dir refused with IM_ACCESS_DENIED");
        check(im_read(junc_sent, 4096u, &rd, &rl) == IM_OK && rl == 16u && memcmp(rd, "FOREIGN-JUNCTION", 16u) == 0,
              "rollback did not delete foreign sentinel through substituted junction");
        im_free(rd); rd = NULL;
        if (junc_obs.replaced_stage_path) {
            wchar_t *wj = im_wide(junc_obs.replaced_stage_path);
            if (wj) {
                RemoveDirectoryW(wj);
                im_free(wj);
            }
            im_free(junc_obs.replaced_stage_path);
        }
        im_free(junc_dest); im_free(junc_sent); im_free(junc_target);

        /* ABANDON_BEFORE_REPLACE leaves staging dir; im_publish_dir_clean_abandoned removes it. */
        char *ab_dest = join2(dir, "ab_dest");
        size_t before_ab = count_dir_entries(dir);
        im_file_test_reset();
        im_file_test_fail_next(IM_FILE_FAULT_ABANDON_BEFORE_REPLACE, 0u);
        check(im_publish_dir(ab_dest, valid_pair, 2u) == IM_FAILED && !im_exists(ab_dest), "ABANDON_BEFORE_REPLACE fails without publishing");
        check(count_dir_entries(dir) == before_ab + 1u, "ABANDON_BEFORE_REPLACE intentionally retains staging dir");
        size_t cleaned = 0u;
        check(im_publish_dir_clean_abandoned(ab_dest, &cleaned) == IM_OK && cleaned == 1u, "clean_abandoned removes 1 staging dir");
        check(count_dir_entries(dir) == before_ab, "parent clean after im_publish_dir_clean_abandoned");

        /* Held handle on staged output 0 during rollback -> deletes output 1 cleanly, then recovers after release. */
        char *lock_dest = join2(dir, "lock_dest");
        size_t before_lk = count_dir_entries(dir);
        pub_obs_ctx hold_obs = {.dest_absent_precommit = true, .hold_handle = INVALID_HANDLE_VALUE, .hold_first_write = true};
        im_file_test_reset();
        im_file_test_set_observer(publish_test_observer, &hold_obs);
        im_file_test_fail_next(IM_FILE_FAULT_REPLACE, 0u);
        check(im_publish_dir(lock_dest, valid_pair, 2u) == IM_FAILED && !im_exists(lock_dest),
              "held output 0 + failing commit fails without publishing");
        im_file_test_reset();
        check(hold_obs.hold_handle != INVALID_HANDLE_VALUE, "observer held staged output 0 handle");
        if (hold_obs.captured_stage_dir) {
            char *held_second = join2(hold_obs.captured_stage_dir, "layout.json");
            check(!im_exists(held_second), "rollback deleted unlocked output 1 while output 0 stayed held");
            im_free(held_second);
            im_free(hold_obs.captured_stage_dir);
            hold_obs.captured_stage_dir = NULL;
        }
        if (hold_obs.hold_handle != INVALID_HANDLE_VALUE) {
            CloseHandle(hold_obs.hold_handle);
            hold_obs.hold_handle = INVALID_HANDLE_VALUE;
        }
        cleaned = 0u;
        check(im_publish_dir_clean_abandoned(lock_dest, &cleaned) == IM_OK && cleaned == 1u,
              "clean_abandoned recovers staging dir after held handle released");
        check(count_dir_entries(dir) == before_lk, "parent clean after held-handle recovery");

        im_free(lock_dest);
        im_free(ab_dest);
        im_free(fault_dest);
        im_free(big_png);
    }

    im_free(race_sent); im_free(race_dest);
    im_free(occ_file); im_free(occ_sent); im_free(occ_dir);
    im_free(ok_dest); im_free(bad_dest); im_free(dir);
}

static int cmd_read_input_oom(void) {
    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_READ_ALLOC, 0u);
    char *data = (char *)1;
    size_t len = 99u;
    im_result r = im_read_input(4096u, &data, &len);
    if (r == IM_FAILED && data == NULL && len == 0u) {
        say("READ_INPUT_OOM_IM_FAILED_OK\n");
        return 0;
    }
    say("READ_INPUT_OOM_BAD\n");
    return 1;
}

/* CD-1 of the fork's report (todo/findings.md, im_write): between flushing its staging file and publishing it, a
   writer must not let another program replace, delete or write that file by name; a file already at the staging
   name, a stopped writer's or anyone's, is never deleted, and a live writer's staging file is not taken. */
typedef struct {
    int attack; /* 1 replace by name, 2 delete by name, 3 write by name */
    bool attack_succeeded;
    const char *evil_path;
} hold_attack;

static void attack_observer(im_file_tx_stage stage, const char *target_path, const char *stage_path, void *user) {
    hold_attack *a = (hold_attack *)user;
    (void)target_path;
    if (stage != IM_FILE_TX_AFTER_FLUSH_BEFORE_REPLACE || !a || !a->attack) return;
    wchar_t *ws = im_wide(stage_path);
    if (!ws) return;
    if (a->attack == 1) {
        wchar_t *we = im_wide(a->evil_path);
        a->attack_succeeded = we && MoveFileExW(we, ws, MOVEFILE_REPLACE_EXISTING) != 0;
        im_free(we);
    } else if (a->attack == 2) {
        a->attack_succeeded = DeleteFileW(ws) != 0;
    } else {
        HANDLE h = CreateFileW(ws, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                               OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD wrote = 0;
            a->attack_succeeded = WriteFile(h, "EVIL", 4, &wrote, NULL) && wrote == 4;
            CloseHandle(h);
        }
    }
    im_free(ws);
}

static void test_stage_is_held_until_published(const char *root) {
    char *dir = join2(root, "s_hold");
    check(im_make_folder(dir) == IM_OK, "mkdir s_hold");
    char *target = join2(dir, "doc.txt");
    char *evil = join2(dir, "evil.bin");
    static const char *refused[] = {"", "another program cannot replace the staging file by name",
                                    "another program cannot delete the staging file by name",
                                    "another program cannot write the staging file by name"};
    for (int attack = 1; attack <= 3; attack++) {
        check(im_write(evil, "EVIL", 4u, true, "e") == IM_OK, "seed the other program's file");
        hold_attack a = {.attack = attack, .attack_succeeded = false, .evil_path = evil};
        im_file_test_reset();
        im_file_test_set_observer(attack_observer, &a);
        im_result r = im_write(target, "good-bytes", 10u, true, "h");
        im_file_test_set_observer(NULL, NULL);
        check(!a.attack_succeeded, refused[attack]);
        check(r == IM_OK, "the write is published despite the attempt");
        check(bytes_eq(target, "good-bytes", 10u), "the published bytes are the writer's own");
    }
    im_file_test_reset();

    char *stage = join2(dir, "doc.txt.h.part");
    wchar_t *wstage = im_wide(stage);
    HANDLE left = CreateFileW(wstage, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
    DWORD wrote = 0;
    check(left != INVALID_HANDLE_VALUE && WriteFile(left, "old", 3, &wrote, NULL), "plant a file at the staging name");
    if (left != INVALID_HANDLE_VALUE) CloseHandle(left);
    check(im_write(target, "after", 5u, true, "h") == IM_FAILED, "a file at the staging name refuses the write");
    check(bytes_eq(stage, "old", 3u), "a file at the staging name is never deleted or changed");
    check(bytes_eq(target, "good-bytes", 10u), "the refused write leaves the target as it was");
    check(DeleteFileW(wstage), "remove the planted file");
    check(im_write(target, "after", 5u, true, "h") == IM_OK && bytes_eq(target, "after", 5u), "the name is free again");
    check(!im_exists(stage), "no staging file remains after a write");

    HANDLE live = CreateFileW(wstage, GENERIC_WRITE | DELETE, FILE_SHARE_READ, NULL, CREATE_NEW, 0, NULL);
    check(live != INVALID_HANDLE_VALUE, "hold a live writer's staging file");
    check(im_write(target, "second", 6u, true, "h") == IM_FAILED, "a live writer's staging file is not taken");
    check(bytes_eq(target, "after", 5u), "the refused write leaves the target as it was");
    if (live != INVALID_HANDLE_VALUE) CloseHandle(live);
    check(im_exists(stage) && DeleteFileW(wstage), "the live writer's staging file was left in place");
    im_free(wstage);
    im_free(stage);
    im_free(evil);
    im_free(target);
    im_free(dir);
}

static int cmd_stage_hold(const char *root) {
    test_stage_is_held_until_published(root);
    say(g_fails == 0 ? "stage-hold: ok\n" : "stage-hold: FAILED\n");
    return g_fails == 0 ? 0 : 1;
}

int im_main(void) {
    int argc = 0;
    char **argv = im_args(&argc);
    if (!argv || argc < 2) {
        im_args_free(argv);
        return 2;
    }
    int rc = 2;
    if (im_equal(argv[1], "self-test") && argc == 3) {
        test_read_oom_boundaries(argv[2]);
        test_app_data_dir_cases(argv[2]);
        test_lock_and_fault_boundaries(argv[2]);
        test_move_oom_disk_full_and_observers(argv[2]);
        test_publish_dir_and_faults(argv[2]);
        test_stage_is_held_until_published(argv[2]);
        if (g_fails == 0) {
            say("file-storage-test: ok\n");
            rc = 0;
        } else {
            say("file-storage-test: FAILED\n");
            rc = 1;
        }
    } else if (im_equal(argv[1], "hold-lock") && argc == 5) {
        rc = cmd_hold_lock(argv[2], argv[3], parse_u32(argv[4]));
    } else if (im_equal(argv[1], "acquire-once") && argc == 4) {
        rc = cmd_acquire_once(argv[2], parse_u32(argv[3]));
    } else if (im_equal(argv[1], "rmw-worker") && argc == 5) {
        rc = cmd_rmw_worker(argv[2], parse_u32(argv[3]), parse_u32(argv[4]));
    } else if (im_equal(argv[1], "app-data") && argc == 3) {
        rc = cmd_app_data(argv[2]);
    } else if (im_equal(argv[1], "clean-abandoned") && argc == 3) {
        rc = cmd_clean_abandoned(argv[2]);
    } else if (im_equal(argv[1], "read-input-oom")) {
        rc = cmd_read_input_oom();
    } else if (im_equal(argv[1], "stage-hold") && argc == 3) {
        rc = cmd_stage_hold(argv[2]);
    } else if (im_equal(argv[1], "write-pause") && argc == 6) {
        rc = cmd_write_pause(argv[2], argv[3], parse_u32(argv[4]), argv[5]);
    }
    im_args_free(argv);
    return rc;
}
