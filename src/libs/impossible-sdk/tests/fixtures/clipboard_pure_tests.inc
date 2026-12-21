/* Shared portable pure clipboard codec, 10M non-BMP round trip, 40 planted bad blocks,
   and CP1252 / wide DROPFILES tests. Included by tests/fixtures/test_clipboard.c (Windows)
   and the Ubuntu native test driver in tests/test_ui.py (Linux).
   Caller provides: CLIP_ALLOC(sz), CLIP_FREE(p), CHECK(cond, msg), str_eq(a, b), cstr_len(s). */

static int run_shared_pure_clipboard_tests(void) {
    /* 1. Empty string */
    size_t units = 99;
    CHECK(im_clip_utf8_to_utf16_len("", 0, &units) == IM_CLIP_PARSE_OK && units == 0, "empty utf8 len");
    uint8_t empty_u16[2] = { 0xFF, 0xFF };
    size_t out_b = 0;
    CHECK(im_clip_utf8_to_utf16_bytes("", 0, empty_u16, sizeof(empty_u16), &out_b) == IM_CLIP_PARSE_OK &&
          out_b == 2 && empty_u16[0] == 0 && empty_u16[1] == 0, "empty utf16 encode");
    char empty_dec[4] = { 'x', 'y', 'z', 0 };
    size_t dec_len = 99;
    CHECK(im_clip_decode_unicodetext(empty_u16, 2, empty_dec, sizeof(empty_dec), &dec_len) == IM_CLIP_PARSE_OK &&
          dec_len == 0 && empty_dec[0] == '\0', "empty utf16 decode");

    /* 2. Mixed BMP + non-BMP (ASCII, Latin, CJK, Cyrillic, emoji U+1F600, CJK Ext-B U+20000) */
    const char *sample = "Hello, \xC3\xA9 \xE4\xB8\xAD \xD0\xAF \xF0\x9F\x98\x80 \xF0\xA0\x80\x80!";
    size_t slen = cstr_len(sample);
    uint8_t u16buf[128];
    CHECK(im_clip_utf8_to_utf16_bytes(sample, slen, u16buf, sizeof(u16buf), &out_b) == IM_CLIP_PARSE_OK,
          "sample encode");
    char u8buf[128];
    CHECK(im_clip_decode_unicodetext(u16buf, out_b, u8buf, sizeof(u8buf), &dec_len) == IM_CLIP_PARSE_OK &&
          dec_len == slen && str_eq(u8buf, sample), "sample roundtrip exact");

    /* 3. Invalid UTF-8 & embedded NUL rejected */
    const char emb_nul[5] = { 'a', 'b', '\0', 'c', 'd' };
    CHECK(im_clip_utf8_to_utf16_len(emb_nul, 5, &units) == IM_CLIP_PARSE_INVALID, "embedded NUL rejected");
    const char overlong[2] = { (char)0xC0, (char)0xAF };
    CHECK(im_clip_utf8_to_utf16_len(overlong, 2, &units) == IM_CLIP_PARSE_INVALID, "overlong rejected");
    const char lone_surr[3] = { (char)0xED, (char)0xA0, (char)0x80 };
    CHECK(im_clip_utf8_to_utf16_len(lone_surr, 3, &units) == IM_CLIP_PARSE_INVALID, "utf8 surrogate rejected");
    const char too_high[4] = { (char)0xF4, (char)0x90, (char)0x80, (char)0x80 };
    CHECK(im_clip_utf8_to_utf16_len(too_high, 4, &units) == IM_CLIP_PARSE_INVALID, ">U+10FFFF rejected");
    const char trunc3[2] = { (char)0xE4, (char)0xB8 };
    CHECK(im_clip_utf8_to_utf16_len(trunc3, 2, &units) == IM_CLIP_PARSE_INVALID, "truncated utf8 rejected");

    /* 4. 10,000,000-character round trip with non-BMP emoji at the boundary */
    const size_t total_chars = 10000000u;
    const size_t ascii_count = total_chars - 2u;
    const size_t big_u8_len = ascii_count + 8u;
    char *big_u8 = (char *)CLIP_ALLOC(big_u8_len + 1u);
    CHECK(big_u8 != NULL, "alloc 10M utf8");
    for (size_t i = 0; i < ascii_count; i++) big_u8[i] = (char)('A' + (i % 26u));
    big_u8[ascii_count + 0] = (char)0xF0; big_u8[ascii_count + 1] = (char)0x9F;
    big_u8[ascii_count + 2] = (char)0x98; big_u8[ascii_count + 3] = (char)0x80;
    big_u8[ascii_count + 4] = (char)0xF0; big_u8[ascii_count + 5] = (char)0x9F;
    big_u8[ascii_count + 6] = (char)0x98; big_u8[ascii_count + 7] = (char)0x80;
    big_u8[big_u8_len] = '\0';

    CHECK(im_clip_utf8_to_utf16_len(big_u8, big_u8_len, &units) == IM_CLIP_PARSE_OK, "10M measure");
    CHECK(units == ascii_count + 4u, "10M utf16 units includes 2 surrogate pairs");
    size_t u16_bytes = (units + 1u) * 2u;
    uint8_t *big_u16 = (uint8_t *)CLIP_ALLOC(u16_bytes);
    CHECK(big_u16 != NULL, "alloc 10M utf16");
    CHECK(im_clip_utf8_to_utf16_bytes(big_u8, big_u8_len, big_u16, u16_bytes, &out_b) == IM_CLIP_PARSE_OK &&
          out_b == u16_bytes, "10M encode");
    char *big_dec = (char *)CLIP_ALLOC(big_u8_len + 1u);
    CHECK(big_dec != NULL, "alloc 10M decode");
    CHECK(im_clip_decode_unicodetext(big_u16, u16_bytes, big_dec, big_u8_len + 1u, &dec_len) == IM_CLIP_PARSE_OK &&
          dec_len == big_u8_len, "10M decode");
    bool match = true;
    for (size_t i = 0; i < big_u8_len; i++) {
        if (big_dec[i] != big_u8[i]) { match = false; break; }
    }
    CHECK(match && big_dec[big_u8_len] == '\0', "10M byte-for-byte match");
    CLIP_FREE(big_dec);
    CLIP_FREE(big_u16);
    CLIP_FREE(big_u8);

    /* 5. 40 distinct planted bad blocks (30 DROPFILES + 10 CF_UNICODETEXT) must ALL be refused */
    uint8_t b[40][64];
    size_t sz[40];
    bool is_drop[40];
    for (int i = 0; i < 40; i++) {
        for (int j = 0; j < 64; j++) b[i][j] = 0;
        sz[i] = 0;
        is_drop[i] = (i < 30);
    }
    sz[0] = 0; sz[1] = 1; sz[2] = 4; sz[3] = 16; sz[4] = 19;
    uint32_t bad_low[5] = { 0, 1, 10, 18, 19 };
    for (int i = 0; i < 5; i++) { im_clip_wr32(b[5 + i], bad_low[i]); im_clip_wr32(b[5 + i] + 16, 1); sz[5 + i] = 40; }
    uint32_t bad_hi[5] = { 20, 21, 41, 1000, 0xFFFFFFFFu };
    size_t hi_sz[5] = { 20, 20, 40, 40, 40 };
    for (int i = 0; i < 5; i++) { im_clip_wr32(b[10 + i], bad_hi[i]); im_clip_wr32(b[10 + i] + 16, 1); sz[10 + i] = hi_sz[i]; }
    im_clip_wr32(b[15], 21); im_clip_wr32(b[15] + 16, 1); b[15][21] = 'A'; sz[15] = 32;
    im_clip_wr32(b[16], 23); im_clip_wr32(b[16] + 16, 1); b[16][23] = 'A'; sz[16] = 32;
    im_clip_wr32(b[17], 20); im_clip_wr32(b[17] + 16, 1); sz[17] = 24;
    im_clip_wr32(b[18], 20); im_clip_wr32(b[18] + 16, 0); sz[18] = 24;
    im_clip_wr32(b[19], 20); im_clip_wr32(b[19] + 16, 1); b[19][20] = 'A'; sz[19] = 21;
    im_clip_wr32(b[20], 20); im_clip_wr32(b[20] + 16, 1); im_clip_wr16(b[20] + 20, 'C'); im_clip_wr16(b[20] + 22, ':'); sz[20] = 24;
    im_clip_wr32(b[21], 20); im_clip_wr32(b[21] + 16, 1); im_clip_wr16(b[21] + 20, 'C'); im_clip_wr16(b[21] + 22, 0); sz[21] = 24;
    im_clip_wr32(b[22], 20); im_clip_wr32(b[22] + 16, 1); im_clip_wr16(b[22] + 20, 'C'); im_clip_wr16(b[22] + 22, 0); b[22][24] = 0; sz[22] = 25;
    im_clip_wr32(b[23], 20); im_clip_wr32(b[23] + 16, 1); im_clip_wr16(b[23] + 20, 0xD800u); sz[23] = 26;
    im_clip_wr32(b[24], 20); im_clip_wr32(b[24] + 16, 1); im_clip_wr16(b[24] + 20, 0xDC00u); sz[24] = 26;
    im_clip_wr32(b[25], 20); im_clip_wr32(b[25] + 16, 1); im_clip_wr16(b[25] + 20, 0xD800u); im_clip_wr16(b[25] + 22, 'a'); sz[25] = 28;
    im_clip_wr32(b[26], 20); im_clip_wr32(b[26] + 16, 1); im_clip_wr16(b[26] + 20, 'a'); im_clip_wr16(b[26] + 24, 'b'); sz[26] = 26;
    im_clip_wr32(b[27], 20); im_clip_wr32(b[27] + 16, 0); b[27][20] = 'C'; b[27][21] = ':'; sz[27] = 22;
    im_clip_wr32(b[28], 20); im_clip_wr32(b[28] + 16, 0); b[28][20] = 'C'; b[28][21] = 0; sz[28] = 22;
    im_clip_wr32(b[29], 20); im_clip_wr32(b[29] + 16, 0); b[29][20] = 'a'; b[29][22] = 'b'; sz[29] = 23;
    sz[30] = 0; b[31][0] = 'A'; sz[31] = 1;
    im_clip_wr16(b[32], 'A'); sz[32] = 2;
    im_clip_wr16(b[33], 'A'); im_clip_wr16(b[33] + 2, 'B'); sz[33] = 5;
    im_clip_wr16(b[34], 0xD800u); sz[34] = 4;
    im_clip_wr16(b[35], 0xDBFFu); im_clip_wr16(b[35] + 2, 'x'); sz[35] = 6;
    im_clip_wr16(b[36], 0xDC00u); sz[36] = 4;
    im_clip_wr16(b[37], 0xDFFFu); sz[37] = 4;
    im_clip_wr16(b[38], 'A'); im_clip_wr16(b[38] + 2, 0xD83Du); sz[38] = 4;
    im_clip_wr16(b[39], 0xD83Du); im_clip_wr16(b[39] + 2, 0xD83Du); sz[39] = 6;

    for (int i = 0; i < 40; i++) {
        size_t a = 0, c = 0;
        im_clip_parse_status st = is_drop[i]
            ? im_clip_validate_dropfiles(sz[i] == 0 ? NULL : b[i], sz[i], &a, &c)
            : im_clip_validate_unicodetext(sz[i] == 0 ? NULL : b[i], sz[i], &a, &c);
        CHECK(st == IM_CLIP_PARSE_MALFORMED, "planted bad block refused as MALFORMED");
    }

    /* 6. Valid wide DROPFILES + ANSI (CP1252: 0x80 -> U+20AC Euro sign!) */
    const char *paths[3] = {
        "C:\\Users\\test\\caf\xC3\xA9.txt",
        "D:\\\xE6\x96\x87\xE6\xA1\xA3\\report.pdf",
        "E:\\dir\\\xF0\x9F\x98\x80.bin",
    };
    uint8_t built[512];
    size_t built_sz = 0;
    CHECK(im_clip_build_dropfiles_wide(paths, 3, built, sizeof(built), &built_sz) == IM_CLIP_PARSE_OK,
          "build valid wide DROPFILES");
    char *out_p[3];
    char arena[512];
    size_t out_n = 0;
    CHECK(im_clip_decode_dropfiles(built, built_sz + 8u, out_p, 3, arena, sizeof(arena), &out_n) == IM_CLIP_PARSE_OK,
          "decode valid wide DROPFILES");
    CHECK(out_n == 3 && str_eq(out_p[0], paths[0]) && str_eq(out_p[1], paths[1]) && str_eq(out_p[2], paths[2]),
          "decoded wide paths match in order");

    uint8_t ansi[64];
    for (int i = 0; i < 64; i++) ansi[i] = 0;
    im_clip_wr32(ansi, 24u);
    im_clip_wr32(ansi + 16, 0u);
    /* CP1252: 0x80 -> U+20AC (E2 82 AC), 0xE9 -> U+00E9 (C3 A9) */
    const uint8_t ap1[] = { 'C', ':', '\\', 0x80u, '.', 't', 'x', 't', 0 };
    const uint8_t ap2[] = { 'D', ':', '\\', 'c', 'a', 'f', 0xE9u, '.', 't', 'x', 't', 0 };
    size_t off = 24;
    for (size_t i = 0; i < sizeof(ap1); i++) ansi[off++] = ap1[i];
    for (size_t i = 0; i < sizeof(ap2); i++) ansi[off++] = ap2[i];
    ansi[off++] = 0;
    CHECK(im_clip_decode_dropfiles(ansi, off, out_p, 3, arena, sizeof(arena), &out_n) == IM_CLIP_PARSE_OK,
          "decode valid ANSI CP1252 DROPFILES");
    CHECK(out_n == 2 && str_eq(out_p[0], "C:\\\xE2\x82\xAC.txt") && str_eq(out_p[1], "D:\\caf\xC3\xA9.txt"),
          "decoded ANSI CP1252 paths map 0x80 to U+20AC Euro sign");

    /* 7. Standard format table & non-memory classification */
    CHECK(str_eq(im_clip_standard_format_name(13u), "CF_UNICODETEXT"), "CF_UNICODETEXT name");
    CHECK(str_eq(im_clip_standard_format_name(15u), "CF_HDROP"), "CF_HDROP name");
    CHECK(str_eq(im_clip_standard_format_name(2u), "CF_BITMAP"), "CF_BITMAP name");
    CHECK(str_eq(im_clip_standard_format_name(0x80u), "CF_OWNERDISPLAY"), "CF_OWNERDISPLAY name");
    CHECK(im_clip_standard_format_name(0xC123u) == NULL, "registered format not standard");
    CHECK(im_clip_format_is_non_memory(2u) && im_clip_format_is_non_memory(9u) &&
          im_clip_format_is_non_memory(14u) && im_clip_format_is_non_memory(0x80u),
          "non-memory formats classified");
    CHECK(!im_clip_format_is_non_memory(13u) && !im_clip_format_is_non_memory(15u),
          "memory formats classified");
    char fb[32];
    im_clip_format_fallback_name(49152u, fb, sizeof(fb));
    CHECK(str_eq(fb, "Format #49152"), "fallback format label");
    return 0;
}
