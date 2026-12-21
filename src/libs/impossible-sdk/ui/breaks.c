/* Impossible UI: line, word, and grapheme breaking over parts/unicode with named WinUI adjustments
   and bounded-memory UTF-8 streaming. Portable: no OS calls, no floating point, no libc, no heap. */
#include "breaks.h"
#include "text.h"

/* ---- Named WinUI/DirectWrite line-break adjustment helper ---- */

/* Apply named WinUI/DirectWrite line-break deviations at boundary (prev_cp -> cur_cp).
   Never removes a mandatory IM_BREAK_MUST from parts/unicode. */
static uint8_t apply_winui_line_diff(uint32_t prev_cp, uint32_t cur_cp, uint8_t uax_brk, uint32_t winui_flags) {
    if (uax_brk == IM_BREAK_MUST || winui_flags == IM_BREAK_WINUI_NONE) {
        return uax_brk;
    }
    /* IM_BREAK_WINUI_DIFF_BACKSLASH_BEFORE: Windows DirectWrite/LineServices allows breaking
       BEFORE ASCII '\\' in Windows paths (e.g. "Users\\Demo\\file" -> "Users\\Demo" / "\\file")
       instead of after '\\'. */
    if ((winui_flags & IM_BREAK_WINUI_DIFF_BACKSLASH_BEFORE) != 0u) {
        if (cur_cp == '\\' && prev_cp != '\\' && prev_cp != ' ' && prev_cp != '\t' &&
            prev_cp != '\r' && prev_cp != '\n') {
            return IM_BREAK_ALLOW;
        }
        if (prev_cp == '\\' && cur_cp != '\\' && cur_cp != ' ' && cur_cp != '\t' &&
            cur_cp != '\r' && cur_cp != '\n' && uax_brk == IM_BREAK_ALLOW) {
            return IM_BREAK_NONE;
        }
    }
    /* IM_BREAK_WINUI_DIFF_SLASH_BEFORE_DIGIT: Windows DirectWrite/LineServices inhibits breaking
       after '/' when followed by a digit (e.g. "example/2026/01/doc" breaks only at "/doc", not "/2026"). */
    if ((winui_flags & IM_BREAK_WINUI_DIFF_SLASH_BEFORE_DIGIT) != 0u) {
        if (prev_cp == '/' && im_unicode_general_category(cur_cp) == IM_GC_ND && uax_brk == IM_BREAK_ALLOW) {
            return IM_BREAK_NONE;
        }
    }
    return uax_brk;
}

bool im_breaks_grapheme(const uint32_t *cps, size_t len, uint8_t *breaks, size_t breaks_cap) {
    return im_unicode_grapheme_breaks(cps, len, breaks, breaks_cap) == IM_UNICODE_OK;
}

bool im_breaks_word(const uint32_t *cps, size_t len, uint8_t *breaks, size_t breaks_cap) {
    return im_unicode_word_breaks(cps, len, breaks, breaks_cap) == IM_UNICODE_OK;
}

bool im_breaks_line_with_flags(const uint32_t *cps, size_t len, uint32_t winui_flags,
                               uint8_t *breaks, size_t breaks_cap) {
    if (im_unicode_line_breaks(cps, len, breaks, breaks_cap) != IM_UNICODE_OK) {
        return false;
    }
    if (winui_flags != IM_BREAK_WINUI_NONE && len >= 2u) {
        for (size_t i = 1u; i < len; i++) {
            breaks[i] = apply_winui_line_diff(cps[i - 1u], cps[i], breaks[i], winui_flags);
        }
    }
    return true;
}

bool im_breaks_line(const uint32_t *cps, size_t len, uint8_t *breaks, size_t breaks_cap) {
    return im_breaks_line_with_flags(cps, len, IM_BREAK_WINUI_ALL, breaks, breaks_cap);
}

/* ---- UTF-8 incomplete-sequence prefix helper ---- */

/* Return true if buf[0..n-1] (1 <= n <= 3) is a valid prefix of an incomplete multi-byte UTF-8 sequence. */
static bool is_incomplete_utf8_prefix(const uint8_t *buf, size_t n) {
    if (n == 0u || n >= 4u) return false;
    uint8_t b0 = buf[0];
    if (b0 >= 0xC2u && b0 <= 0xDFu) {
        return n < 2u;
    }
    if (b0 >= 0xE0u && b0 <= 0xEFu) {
        if (n == 1u) return true;
        uint8_t b1 = buf[1];
        if (b0 == 0xE0u && (b1 < 0xA0u || b1 > 0xBFu)) return false;
        if (b0 == 0xEDu && (b1 < 0x80u || b1 > 0x9Fu)) return false;
        if (b0 != 0xE0u && b0 != 0xEDu && (b1 < 0x80u || b1 > 0xBFu)) return false;
        return n < 3u;
    }
    if (b0 >= 0xF0u && b0 <= 0xF4u) {
        if (n == 1u) return true;
        uint8_t b1 = buf[1];
        if (b0 == 0xF0u && (b1 < 0x90u || b1 > 0xBFu)) return false;
        if (b0 == 0xF4u && (b1 < 0x80u || b1 > 0x8Fu)) return false;
        if (b0 != 0xF0u && b0 != 0xF4u && (b1 < 0x80u || b1 > 0xBFu)) return false;
        if (n == 2u) return true;
        uint8_t b2 = buf[2];
        if (b2 < 0x80u || b2 > 0xBFu) return false;
        return n < 4u;
    }
    return false;
}

/* ---- Bounded-memory streaming UTF-8 breaker ---- */

bool im_breaks_stream_init(im_breaks_stream *st, im_unicode_break_kind kind, uint32_t winui_flags) {
    if (!st) return false;
    uint8_t *p = (uint8_t *)st;
    for (size_t i = 0u; i < sizeof(*st); i++) p[i] = 0u;
    if (im_unicode_breaker_init(&st->unicode, kind) != IM_UNICODE_OK) {
        return false;
    }
    st->kind = kind;
    st->winui_flags = winui_flags;
    return true;
}

bool im_breaks_stream_feed(im_breaks_stream *st, const char *utf8, size_t len, bool is_end,
                           uint8_t *breaks, size_t breaks_cap,
                           size_t *out_bytes_consumed, size_t *out_breaks_written, bool *out_has_more) {
    if (!st || !out_bytes_consumed || !out_breaks_written || !out_has_more ||
        (len > 0u && !utf8) || !breaks || breaks_cap == 0u) {
        return false;
    }
    *out_bytes_consumed = 0u;
    *out_breaks_written = 0u;
    *out_has_more = false;

    size_t pos = 0u;
    size_t w = 0u;

    /* 1. Drain any pending deferred output from parts/unicode first. */
    if (st->unicode.drain_phase != 0u) {
        size_t dc = 0u, dw = 0u;
        bool more = false;
        if (im_unicode_breaker_feed_partial(&st->unicode, NULL, 0u, false,
                                            breaks + w, breaks_cap - w, &dc, &dw, &more) != IM_UNICODE_OK) {
            return false;
        }
        w += dw;
        if (st->unicode.drain_phase != 0u || w >= breaks_cap) {
            *out_bytes_consumed = 0u;
            *out_breaks_written = w;
            *out_has_more = (st->unicode.drain_phase != 0u) || (pos < len) || (st->utf8_len > 0u && is_end) ||
                            (is_end && !st->unicode.finished);
            return true;
        }
    }

    /* 2. Decode UTF-8 scalars one by one (carrying partial bytes across chunks) and feed boundedly. */
    while (w < breaks_cap && st->unicode.drain_phase == 0u) {
        uint32_t cp = 0u;
        bool have_cp = false;

        if (st->utf8_len > 0u) {
            /* Top up carry buffer from utf8[pos..len-1] up to 4 bytes. */
            while (st->utf8_len < 4u && pos < len) {
                st->utf8_buf[st->utf8_len++] = (uint8_t)utf8[pos++];
            }
            if (!is_end && is_incomplete_utf8_prefix(st->utf8_buf, st->utf8_len)) {
                break; /* Wait for more input bytes in the next chunk. */
            }
            size_t used = im_utf8_decode((const char *)st->utf8_buf, st->utf8_len, &cp);
            if (used > st->utf8_len) used = st->utf8_len;
            uint8_t rem = (uint8_t)(st->utf8_len - used);
            for (uint8_t k = 0u; k < rem; k++) {
                st->utf8_buf[k] = st->utf8_buf[used + k];
            }
            st->utf8_len = rem;
            have_cp = true;
        } else if (pos < len) {
            size_t avail = len - pos;
            if (!is_end && avail < 4u && is_incomplete_utf8_prefix((const uint8_t *)(utf8 + pos), avail)) {
                for (size_t k = 0u; k < avail; k++) {
                    st->utf8_buf[k] = (uint8_t)utf8[pos + k];
                }
                st->utf8_len = (uint8_t)avail;
                pos = len;
                break;
            }
            size_t used = im_utf8_decode(utf8 + pos, avail, &cp);
            if (used == 0u || used > avail) used = 1u;
            pos += used;
            have_cp = true;
        } else {
            break;
        }

        if (have_cp) {
            bool was_pending = (st->unicode.pending_kind != 0u);
            size_t dc = 0u, dw = 0u;
            bool more = false;
            if (im_unicode_breaker_feed_partial(&st->unicode, &cp, 1u, false,
                                                breaks + w, breaks_cap - w, &dc, &dw, &more) != IM_UNICODE_OK) {
                return false;
            }
            if (st->kind == IM_BREAK_KIND_LINE) {
                bool now_pending = (st->unicode.pending_kind != 0u);
                if (!was_pending && now_pending) {
                    /* cp entered deferred lookahead: remember its (prev_cp -> cp) pair for when it resolves. */
                    st->pend_prev_cp = st->prev_cp;
                    st->pend_cur_cp = cp;
                    st->has_pend_pair = st->has_prev_cp;
                } else if (was_pending && dw > 0u) {
                    /* Deferred lookahead resolved: breaks[w] is the pending boundary (pend_prev_cp -> pend_cur_cp). */
                    if (st->has_pend_pair) {
                        breaks[w] = apply_winui_line_diff(st->pend_prev_cp, st->pend_cur_cp, breaks[w], st->winui_flags);
                    }
                    if (now_pending) {
                        /* cp itself started a new deferred lookahead. */
                        st->pend_prev_cp = st->prev_cp;
                        st->pend_cur_cp = cp;
                        st->has_pend_pair = st->has_prev_cp;
                    } else {
                        st->has_pend_pair = false;
                        if (st->has_prev_cp) {
                            if (st->unicode.drain_phase != 0u && st->unicode.drain_has_tail) {
                                /* Tail decision for (prev_cp -> cp) is still buffered in drain_tail. */
                                st->unicode.drain_tail = apply_winui_line_diff(
                                    st->prev_cp, cp, st->unicode.drain_tail, st->winui_flags);
                            } else if (st->unicode.drain_phase == 0u && dw >= 2u) {
                                /* All bytes drained in this call: last byte is (prev_cp -> cp). */
                                breaks[w + dw - 1u] = apply_winui_line_diff(
                                    st->prev_cp, cp, breaks[w + dw - 1u], st->winui_flags);
                            }
                        }
                    }
                } else if (!was_pending && dw == 1u && st->has_prev_cp) {
                    breaks[w] = apply_winui_line_diff(st->prev_cp, cp, breaks[w], st->winui_flags);
                }
            }
            st->prev_cp = cp;
            st->has_prev_cp = true;
            w += dw;
        }
    }

    /* 3. Finalize at EOF once all input bytes and carry bytes have been consumed and drain is empty. */
    if (is_end && pos == len && st->utf8_len == 0u && st->unicode.drain_phase == 0u &&
        !st->unicode.finished && w < breaks_cap) {
        bool was_pending = (st->unicode.pending_kind != 0u);
        size_t dc = 0u, dw = 0u;
        bool more = false;
        if (im_unicode_breaker_feed_partial(&st->unicode, NULL, 0u, true,
                                            breaks + w, breaks_cap - w, &dc, &dw, &more) != IM_UNICODE_OK) {
            return false;
        }
        if (st->kind == IM_BREAK_KIND_LINE && was_pending && dw > 0u && st->has_pend_pair) {
            breaks[w] = apply_winui_line_diff(st->pend_prev_cp, st->pend_cur_cp, breaks[w], st->winui_flags);
            st->has_pend_pair = false;
        }
        w += dw;
    }

    *out_bytes_consumed = pos;
    *out_breaks_written = w;
    *out_has_more = (st->unicode.drain_phase != 0u) || (pos < len) ||
                    (is_end && (st->utf8_len > 0u || !st->unicode.finished));
    return true;
}

/* ---- Grapheme and WinUI word cursor navigation (zero heap allocation) ---- */

static bool is_horiz_space_cp(uint32_t cp) {
    if (cp == '\t' || cp == ' ') return true;
    return im_unicode_general_category(cp) == IM_GC_ZS;
}

static bool is_line_sep_cp(uint32_t cp) {
    uint32_t probe[2] = { cp, (uint32_t)'a' };
    uint8_t brk[3] = { 0, 0, 0 };
    return im_unicode_line_breaks(probe, 2u, brk, 3u) == IM_UNICODE_OK && brk[1] == IM_BREAK_MUST;
}

size_t im_breaks_next_grapheme(const char *utf8, size_t len, size_t byte_pos) {
    if (!utf8 || len == 0u) return 0u;
    if (byte_pos >= len) return len;

    im_unicode_breaker brk;
    im_unicode_breaker_init(&brk, IM_BREAK_KIND_GRAPHEME);
    size_t off = 0u;
    size_t idx = 0u;
    while (off < len) {
        uint32_t cp = 0u;
        size_t n = im_utf8_decode(utf8 + off, len - off, &cp);
        uint8_t b = 0u;
        size_t dc = 0u, dw = 0u;
        bool more = false;
        im_unicode_breaker_feed_partial(&brk, &cp, 1u, false, &b, 1u, &dc, &dw, &more);
        if (idx > 0u && dw == 1u && b != IM_BREAK_NONE && off > byte_pos) {
            return off;
        }
        off += n;
        idx++;
    }
    return len;
}

size_t im_breaks_prev_grapheme(const char *utf8, size_t len, size_t byte_pos) {
    if (!utf8 || len == 0u || byte_pos == 0u) return 0u;
    if (byte_pos > len) byte_pos = len;

    im_unicode_breaker brk;
    im_unicode_breaker_init(&brk, IM_BREAK_KIND_GRAPHEME);
    size_t off = 0u;
    size_t last_boundary = 0u;
    while (off < byte_pos) {
        uint32_t cp = 0u;
        size_t n = im_utf8_decode(utf8 + off, len - off, &cp);
        uint8_t b = 0u;
        size_t dc = 0u, dw = 0u;
        bool more = false;
        im_unicode_breaker_feed_partial(&brk, &cp, 1u, false, &b, 1u, &dc, &dw, &more);
        if (dw == 1u && b != IM_BREAK_NONE && off < byte_pos) {
            last_boundary = off;
        }
        off += n;
    }
    return last_boundary;
}

/* Helper: classify a scalar for WinUI TextBox Ctrl+Left / Ctrl+Right word stops.
   0 = horizontal space, 1 = line separator, 2 = word/punctuation content. */
static int nav_class(uint32_t cp) {
    if (is_line_sep_cp(cp)) return 1;
    if (is_horiz_space_cp(cp)) return 0;
    return 2;
}

/* Named WinUI word-navigation difference (IM_BREAK_WINUI_DIFF_WORD_MID_PUNCT):
   WinUI RichEditBox / TextBox treats '.', ',' and '_' as standalone word stops
   (splitting "report.pdf", "1,234.56", "value_789", and "snake_case"), while
   keeping apostrophes joined in contractions like "don't". */
static bool is_winui_word_split_punct(uint32_t cp) {
    return cp == (uint32_t)'.' || cp == (uint32_t)',' || cp == (uint32_t)'_';
}

/* Compute next/prev word stop using parts/unicode UAX #29 word boundaries in bounded memory.
   WinUI / Windows Edit & TextBox Ctrl+Right rule:
   - From byte_pos, move forward across the current UAX #29 word segment (and any immediately following
     horizontal whitespace) to the start of the next word/punctuation segment, stopping at a line break
     boundary (moving past a CRLF/LF if starting directly on it).
   WinUI / Windows Edit & TextBox Ctrl+Left rule:
   - From byte_pos, move backward past any preceding horizontal whitespace to the start of the
     enclosing/preceding UAX #29 word segment (stopping at a line break boundary). */
size_t im_breaks_next_word(const char *utf8, size_t len, size_t byte_pos) {
    if (!utf8 || len == 0u) return 0u;
    if (byte_pos >= len) return len;

    /* Pass 1: stream UAX #29 word breaks and record scalar boundaries using a small ring for pending WB6/7b/12.
       Note: pending_mid_count only defers ignorable combining marks (Extend/Format), which never start a word
       (their emitted breaks are always IM_BREAK_NONE), so tracking only the first pending scalar's byte_off
       and nav_class is 100% exact even for arbitrarily long combining-mark runs! */
    im_unicode_breaker brk;
    im_unicode_breaker_init(&brk, IM_BREAK_KIND_WORD);

    size_t pending_first_off = 0u;
    uint32_t pending_first_cp = 0u;
    bool has_pending_first = false;
    uint32_t prev_cp = 0u;
    bool has_prev_cp = false;

    size_t off = 0u;
    size_t emitted_idx = 0u;
    size_t first_after_pos = len;
    bool have_first_after = false;
    bool skip_spaces_after_first = false;
    bool started_at_newline = false;
    size_t newline_end_off = len;

    /* Check if starting directly on a line separator (e.g. \r\n or \n). */
    {
        uint32_t c0 = 0u;
        size_t n0 = im_utf8_decode(utf8 + byte_pos, len - byte_pos, &c0);
        if (is_line_sep_cp(c0)) {
            started_at_newline = true;
            newline_end_off = byte_pos + n0;
            if (c0 == '\r' && newline_end_off < len && utf8[newline_end_off] == '\n') {
                newline_end_off++;
            }
            return newline_end_off;
        }
    }

    while (off < len) {
        uint32_t cp = 0u;
        size_t n = im_utf8_decode(utf8 + off, len - off, &cp);
        uint8_t out_b[8];
        size_t dc = 0u, dw = 0u;
        bool more = false;
        bool was_pending = (brk.pending_kind != 0u);

        im_unicode_breaker_feed_partial(&brk, &cp, 1u, false, out_b, sizeof(out_b), &dc, &dw, &more);
        if (!was_pending && brk.pending_kind != 0u) {
            pending_first_off = off;
            pending_first_cp = cp;
            has_pending_first = true;
        }

        /* Drain any emitted break bytes; if was_pending resolved, out_b[0] belongs to pending_first_off,
           intermediate zeros belong to combining marks (never breaks), and the final byte belongs to off. */
        size_t total_dw = dw;
        uint8_t first_b = (dw > 0u) ? out_b[0] : IM_BREAK_NONE;
        uint8_t last_b = (dw > 0u) ? out_b[dw - 1u] : IM_BREAK_NONE;
        while (more) {
            size_t dc2 = 0u, dw2 = 0u;
            im_unicode_breaker_feed_partial(&brk, NULL, 0u, false, out_b, sizeof(out_b), &dc2, &dw2, &more);
            if (dw2 > 0u) {
                last_b = out_b[dw2 - 1u];
                total_dw += dw2;
            }
        }

        /* Inspect resolved pending boundary first (if any). */
        if (was_pending && total_dw > 0u && has_pending_first) {
            if (is_winui_word_split_punct(pending_first_cp)) first_b = IM_BREAK_ALLOW;
            if (first_b != IM_BREAK_NONE && pending_first_off > byte_pos) {
                int cls = nav_class(pending_first_cp);
                if (!have_first_after) {
                    if (cls == 0) {
                        skip_spaces_after_first = true;
                        have_first_after = true;
                    } else {
                        return pending_first_off;
                    }
                } else if (skip_spaces_after_first && cls != 0) {
                    return pending_first_off;
                }
            }
            has_pending_first = false;
            emitted_idx += (total_dw - 1u);
        }

        /* Inspect current scalar boundary (if emitted). */
        if (total_dw > 0u && !( !was_pending && brk.pending_kind != 0u )) {
            if (is_winui_word_split_punct(cp) || (has_prev_cp && is_winui_word_split_punct(prev_cp))) {
                last_b = IM_BREAK_ALLOW;
            }
            if (emitted_idx > 0u && last_b != IM_BREAK_NONE && off > byte_pos) {
                int cls = nav_class(cp);
                if (!have_first_after) {
                    if (cls == 0) {
                        skip_spaces_after_first = true;
                        have_first_after = true;
                    } else {
                        return off;
                    }
                } else if (skip_spaces_after_first && cls != 0) {
                    return off;
                }
            }
            emitted_idx++;
        }

        prev_cp = cp;
        has_prev_cp = true;
        off += n;
    }

    /* Finalize any pending WB6/7b/12 boundary at EOF (e.g. trailing apostrophe in "dogs'"). */
    if (has_pending_first && pending_first_off > byte_pos) {
        int cls = nav_class(pending_first_cp);
        if (!have_first_after && cls != 0) {
            return pending_first_off;
        }
        if (have_first_after && skip_spaces_after_first && cls != 0) {
            return pending_first_off;
        }
    }

    (void)first_after_pos;
    (void)started_at_newline;
    return len;
}

size_t im_breaks_prev_word(const char *utf8, size_t len, size_t byte_pos) {
    if (!utf8 || len == 0u || byte_pos == 0u) return 0u;
    if (byte_pos > len) byte_pos = len;

    im_unicode_breaker brk;
    im_unicode_breaker_init(&brk, IM_BREAK_KIND_WORD);

    size_t pending_first_off = 0u;
    uint32_t pending_first_cp = 0u;
    bool has_pending_first = false;
    uint32_t prev_cp = 0u;
    bool has_prev_cp = false;

    size_t off = 0u;
    size_t last_nonspace_word = 0u;
    bool has_nonspace_word = false;
    size_t last_newline_off = 0u;
    bool has_newline = false;
    int last_cls_before_pos = -1;

    while (off < len) {
        uint32_t cp = 0u;
        size_t n = im_utf8_decode(utf8 + off, len - off, &cp);
        if (off < byte_pos) {
            last_cls_before_pos = nav_class(cp);
        }
        uint8_t out_b[8];
        size_t dc = 0u, dw = 0u;
        bool more = false;
        bool was_pending = (brk.pending_kind != 0u);

        im_unicode_breaker_feed_partial(&brk, &cp, 1u, false, out_b, sizeof(out_b), &dc, &dw, &more);
        if (!was_pending && brk.pending_kind != 0u) {
            pending_first_off = off;
            pending_first_cp = cp;
            has_pending_first = true;
        }

        size_t total_dw = dw;
        uint8_t first_b = (dw > 0u) ? out_b[0] : IM_BREAK_NONE;
        uint8_t last_b = (dw > 0u) ? out_b[dw - 1u] : IM_BREAK_NONE;
        while (more) {
            size_t dc2 = 0u, dw2 = 0u;
            im_unicode_breaker_feed_partial(&brk, NULL, 0u, false, out_b, sizeof(out_b), &dc2, &dw2, &more);
            if (dw2 > 0u) {
                last_b = out_b[dw2 - 1u];
                total_dw += dw2;
            }
        }

        if (was_pending && total_dw > 0u && has_pending_first) {
            if (is_winui_word_split_punct(pending_first_cp)) first_b = IM_BREAK_ALLOW;
            if (first_b != IM_BREAK_NONE && pending_first_off < byte_pos) {
                int cls = nav_class(pending_first_cp);
                if (cls == 2) {
                    last_nonspace_word = pending_first_off;
                    has_nonspace_word = true;
                } else if (cls == 1) {
                    last_newline_off = pending_first_off;
                    has_newline = true;
                }
            }
            has_pending_first = false;
        }

        if (total_dw > 0u && !( !was_pending && brk.pending_kind != 0u )) {
            if (is_winui_word_split_punct(cp) || (has_prev_cp && is_winui_word_split_punct(prev_cp))) {
                last_b = IM_BREAK_ALLOW;
            }
            if (last_b != IM_BREAK_NONE && off < byte_pos) {
                int cls = nav_class(cp);
                if (cls == 2) {
                    last_nonspace_word = off;
                    has_nonspace_word = true;
                } else if (cls == 1) {
                    last_newline_off = off;
                    has_newline = true;
                }
            }
        }

        prev_cp = cp;
        has_prev_cp = true;
        off += n;
        if (off >= byte_pos && !has_pending_first) {
            break;
        }
    }

    if (has_pending_first && pending_first_off < byte_pos) {
        /* Resolve pending at EOF (WB2 -> IM_BREAK_ALLOW). */
        int cls = nav_class(pending_first_cp);
        if (cls == 2) {
            last_nonspace_word = pending_first_off;
            has_nonspace_word = true;
        } else if (cls == 1) {
            last_newline_off = pending_first_off;
            has_newline = true;
        }
    }

    if (last_cls_before_pos == 1 && has_newline) {
        return last_newline_off;
    }
    if (has_newline && (!has_nonspace_word || last_newline_off > last_nonspace_word)) {
        /* Don't jump across a newline boundary when moving left from the start of a line. */
        uint32_t nl_cp = 0u;
        size_t nl_n = im_utf8_decode(utf8 + last_newline_off, len - last_newline_off, &nl_cp);
        size_t after_nl = last_newline_off + nl_n;
        if (nl_cp == '\r' && after_nl < len && utf8[after_nl] == '\n') after_nl++;
        if (after_nl < byte_pos) return after_nl;
        return last_newline_off;
    }
    return has_nonspace_word ? last_nonspace_word : 0u;
}
