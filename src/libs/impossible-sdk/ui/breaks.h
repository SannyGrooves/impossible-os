/* Impossible UI: line, word, and grapheme breaking over parts/unicode with named WinUI adjustments
   and bounded-memory UTF-8 streaming. Portable: no OS calls, no floating point, no libc, no heap allocation. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "unicode.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Named WinUI/DirectWrite line-break adjustments layered on top of parts/unicode UAX #14 breaks. */
enum im_break_winui_diff {
    /* No adjustments beyond raw UAX #14 from parts/unicode. */
    IM_BREAK_WINUI_NONE = 0u,
    /* DirectWrite/LineServices breaks before '\\' (e.g. "Users\\Demo" -> "Users" / "\\Demo")
       rather than after '\\' as raw UAX #14 does. */
    IM_BREAK_WINUI_DIFF_BACKSLASH_BEFORE = 1u << 0,
    /* DirectWrite/LineServices inhibits breaking after '/' when followed by a decimal digit
       (e.g. "example/2026" stays unbroken, whereas raw UAX #14 allows AL SY ÷ NU). */
    IM_BREAK_WINUI_DIFF_SLASH_BEFORE_DIGIT = 1u << 1,
    /* WinUI RichEditBox/TextBox word navigation splits around '.', ',' and '_'
       (e.g. "report.pdf", "1,234.56", "snake_case") while keeping apostrophes joined ("don't"). */
    IM_BREAK_WINUI_DIFF_WORD_MID_PUNCT = 1u << 2,
    /* All named WinUI/DirectWrite adjustments enabled. */
    IM_BREAK_WINUI_ALL = IM_BREAK_WINUI_DIFF_BACKSLASH_BEFORE |
                         IM_BREAK_WINUI_DIFF_SLASH_BEFORE_DIGIT |
                         IM_BREAK_WINUI_DIFF_WORD_MID_PUNCT
};

/* Bounded-memory streaming UTF-8 breaker (zero heap allocation, safe across arbitrary chunk cuts). */
typedef struct im_breaks_stream {
    im_unicode_breaker unicode;
    im_unicode_break_kind kind;
    uint32_t winui_flags;
    uint8_t utf8_buf[4];
    uint8_t utf8_len;
    uint32_t prev_cp;
    bool has_prev_cp;
    uint32_t pend_prev_cp;
    uint32_t pend_cur_cp;
    bool has_pend_pair;
} im_breaks_stream;

/* Compute UAX #29 extended grapheme cluster breaks for cps[0..len-1] via parts/unicode. */
bool im_breaks_grapheme(const uint32_t *cps, size_t len, uint8_t *breaks, size_t breaks_cap);

/* Compute UAX #29 word breaks for cps[0..len-1] via parts/unicode. */
bool im_breaks_word(const uint32_t *cps, size_t len, uint8_t *breaks, size_t breaks_cap);

/* Compute UAX #14 line breaks for cps[0..len-1] via parts/unicode with explicit named WinUI adjustments. */
bool im_breaks_line_with_flags(const uint32_t *cps, size_t len, uint32_t winui_flags,
                               uint8_t *breaks, size_t breaks_cap);

/* Compute UAX #14 line breaks for cps[0..len-1] via parts/unicode with all named WinUI adjustments enabled. */
bool im_breaks_line(const uint32_t *cps, size_t len, uint8_t *breaks, size_t breaks_cap);

/* Return the UTF-8 byte offset of the next grapheme cluster boundary strictly after byte_pos.
   Edge contracts: empty text returns 0; byte_pos >= len returns len; an offset inside a multibyte
   scalar or grapheme cluster snaps forward to the end of the enclosing grapheme cluster. */
size_t im_breaks_next_grapheme(const char *utf8, size_t len, size_t byte_pos);

/* Return the UTF-8 byte offset of the previous grapheme cluster boundary strictly before byte_pos.
   Edge contracts: empty text or byte_pos == 0 returns 0; byte_pos > len clamps to len first;
   an offset inside a multibyte scalar or grapheme cluster snaps backward to the start of the enclosing cluster. */
size_t im_breaks_prev_grapheme(const char *utf8, size_t len, size_t byte_pos);

/* Return the UTF-8 byte offset for Windows/WinUI Ctrl+Right word navigation strictly after byte_pos.
   Advances past the current word/punctuation run and any following horizontal whitespace to the start
   of the next word (or stops at a line break / end of text). Empty returns 0; byte_pos >= len returns len. */
size_t im_breaks_next_word(const char *utf8, size_t len, size_t byte_pos);

/* Return the UTF-8 byte offset for Windows/WinUI Ctrl+Left word navigation strictly before byte_pos.
   Skips preceding horizontal whitespace and moves to the start of the enclosing/preceding word
   (or stops at a line break / byte 0). Empty or byte_pos == 0 returns 0; byte_pos > len clamps to len. */
size_t im_breaks_prev_word(const char *utf8, size_t len, size_t byte_pos);

/* Initialize a bounded-memory streaming UTF-8 breaker for grapheme, word, or line segmentation.
   winui_flags applies named WinUI line-break adjustments when kind == IM_BREAK_KIND_LINE. */
bool im_breaks_stream_init(im_breaks_stream *st, im_unicode_break_kind kind, uint32_t winui_flags);

/* Feed UTF-8 bytes[0..len-1] into st in bounded scratch memory.
   Writes bytes consumed from input to *out_bytes_consumed, break bytes emitted (IM_BREAK_NONE/ALLOW/MUST)
   to *out_breaks_written (at most breaks_cap), and sets *out_has_more when caller must call again
   with remaining bytes (or len=0, is_end=true) to drain deferred output or finalize EOF.
   Incomplete UTF-8 bytes at chunk boundaries are carried over; truncated bytes at is_end=true
   are flushed using the Unicode maximal-subpart U+FFFD replacement rule before the final boundary. */
bool im_breaks_stream_feed(im_breaks_stream *st, const char *utf8, size_t len, bool is_end,
                           uint8_t *breaks, size_t breaks_cap,
                           size_t *out_bytes_consumed, size_t *out_breaks_written, bool *out_has_more);

#ifdef __cplusplus
}
#endif
