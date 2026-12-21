/* Impossible UI: versioned, sized host callback table for all system-owned services. Portable. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "draw.h"
#include "engine.h"
#include "input.h"
#include "material.h"
#include "popup.h"
#include "tree.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Current host callback table ABI version (v1..v5 + v6: regional number format). */
#define IM_HOST_VERSION 6u

/* Digit substitution mode matching Windows LOCALE_IDIGITSUBSTITUTION. */
typedef enum im_digit_substitution {
    IM_DIGIT_SUB_CONTEXT = 0,
    IM_DIGIT_SUB_NONE = 1,
    IM_DIGIT_SUB_NATIONAL = 2
} im_digit_substitution;

/* Portable snapshot of the user's system regional number formatting settings (UTF-8). */
typedef struct im_number_format {
    char decimal_sep[16];
    char grouping_sep[16];
    char negative_sign[16];
    char digits[10][8];
    uint8_t primary_group;
    uint8_t secondary_group;
    im_digit_substitution digit_sub;
} im_number_format;

/* Standard pointer cursor shapes requested by portable controls. */
typedef enum im_cursor {
    IM_CURSOR_ARROW = 0,
    IM_CURSOR_IBEAM,
    IM_CURSOR_HAND,
    IM_CURSOR_SIZE_WE,
    IM_CURSOR_SIZE_NS,
    IM_CURSOR_WAIT
} im_cursor;

/* System UI sound cues requested by portable controls. */
typedef enum im_sound_id {
    IM_SOUND_NONE = 0,
    IM_SOUND_INVOKE,
    IM_SOUND_FOCUS,
    IM_SOUND_SHOW,
    IM_SOUND_HIDE,
    IM_SOUND_GO_BACK
} im_sound_id;

/* File picker mode requested by portable controls or dialogs. */
typedef enum im_file_pick_kind {
    IM_FILE_PICK_OPEN = 0,
    IM_FILE_PICK_SAVE,
    IM_FILE_PICK_FOLDER
} im_file_pick_kind;

/* Opaque generational handle for an owned host pop-up window (0 means invalid or closed). */
typedef uint64_t im_host_popup_handle;

/* Description of an owned non-activating pop-up requested by portable UI controls. */
typedef struct im_host_popup_desc {
    im_rect anchor_dip; /* anchor rectangle in owner client DIPs (16.16 fixed point) */
    int32_t width_dip;  /* requested logical width in 96-DPI DIPs (> 0) */
    int32_t height_dip; /* requested logical height in 96-DPI DIPs (> 0) */
    im_popup_placement placement;
    IM_CONTEXT void *user;
    void (*paint)(im_host_popup_handle handle, IM_CONTEXT void *user, im_surface *surface); /* may be NULL */
    bool (*event)(im_host_popup_handle handle, IM_CONTEXT void *user, const im_input_event *event); /* may be NULL */
    void (*on_dismiss)(IM_CONTEXT void *user, im_host_popup_handle handle); /* may be NULL */
} im_host_popup_desc;

/* Versioned and sized host callback table filled by Windows (src/host.c) or Impossible OS.
   Caller owns output buffers passed to clipboard_get_utf8 and file_pick; host borrows input
   UTF-8 strings (clipboard_set_utf8, open_url, announce) only for the duration of the call. */
struct im_host {
    uint32_t version;
    uint32_t size;
    IM_CONTEXT void *ctx;

    /* v1 prefix: memory (all three must be present as a unit) and monotonic millisecond clock. */
    IM_MEMORY void *(*alloc)(IM_CONTEXT void *ctx, size_t size);
    IM_MEMORY void *(*realloc)(IM_CONTEXT void *ctx, IM_MEMORY void *ptr, size_t old_size, size_t new_size);
    void (*free)(IM_CONTEXT void *ctx, IM_MEMORY void *ptr, size_t size);
    uint32_t (*now_ms)(IM_CONTEXT void *ctx);

    /* v2 additions: clipboard, cursor, caret timing, IME, links, sound, files, screen reader. */
    im_host_result (*clipboard_get_utf8)(IM_CONTEXT void *ctx, char *buf, size_t cap, size_t *out_len);
    im_host_result (*clipboard_set_utf8)(IM_CONTEXT void *ctx, const char *utf8, size_t len);
    im_host_result (*set_cursor)(IM_CONTEXT void *ctx, im_cursor cursor);
    im_host_result (*caret_blink_ms)(IM_CONTEXT void *ctx, uint32_t *out_ms);
    im_host_result (*ime_set_rect)(IM_CONTEXT void *ctx, im_rect rect);
    im_host_result (*open_url)(IM_CONTEXT void *ctx, const char *utf8_url);
    im_host_result (*play_sound)(IM_CONTEXT void *ctx, im_sound_id sound);
    im_host_result (*file_pick)(IM_CONTEXT void *ctx, im_file_pick_kind kind, char *utf8_path, size_t cap, size_t *out_len);
    im_host_result (*announce)(IM_CONTEXT void *ctx, const char *utf8_text);

    /* v3 additions: the frame's material regions, transparency-effects preference, and active system palette.
       present_materials borrows regions only for the duration of the call. */
    im_host_result (*present_materials)(IM_CONTEXT void *ctx, const im_material_region *regions, uint32_t count);
    im_host_result (*transparency_enabled)(IM_CONTEXT void *ctx, bool *out_enabled);
    im_host_result (*system_palette)(IM_CONTEXT void *ctx, im_palette *out_palette);

    /* v4 additions: owned non-activating pop-up lifecycle (anchor in owner client DIPs). */
    im_host_result (*popup_open)(IM_CONTEXT void *ctx, const im_host_popup_desc *desc, im_host_popup_handle *out_handle);
    im_host_result (*popup_move)(IM_CONTEXT void *ctx, im_host_popup_handle handle, im_rect anchor_dip,
                                 int32_t width_dip, int32_t height_dip, im_popup_placement placement);
    im_host_result (*popup_close)(IM_CONTEXT void *ctx, im_host_popup_handle handle);

    /* v5 additions: complete system appearance and user settings snapshot. */
    im_host_result (*appearance)(IM_CONTEXT void *ctx, im_appearance *out);

    /* v6 additions: live user regional number formatting settings. */
    im_host_result (*number_format)(IM_CONTEXT void *ctx, im_number_format *out);
};

/* Minimum readable table prefix (header: version, size, ctx). */
#define IM_HOST_MIN_SIZE ((uint32_t)(offsetof(im_host, ctx) + sizeof(((im_host *)0)->ctx)))

/* Byte size of the v1 host prefix (header + alloc, realloc, free, now_ms). */
#define IM_HOST_V1_SIZE ((uint32_t)(offsetof(im_host, now_ms) + sizeof(((im_host *)0)->now_ms)))

/* Byte size of the v2 host prefix (through announce). */
#define IM_HOST_V2_SIZE ((uint32_t)(offsetof(im_host, announce) + sizeof(((im_host *)0)->announce)))

/* Byte size of the v3 host prefix (through system_palette). */
#define IM_HOST_V3_SIZE ((uint32_t)(offsetof(im_host, system_palette) + sizeof(((im_host *)0)->system_palette)))

/* Byte size of the v4 host prefix (through popup_close). */
#define IM_HOST_V4_SIZE ((uint32_t)(offsetof(im_host, popup_close) + sizeof(((im_host *)0)->popup_close)))

/* Byte size of the v5 host prefix (through appearance). */
#define IM_HOST_V5_SIZE ((uint32_t)(offsetof(im_host, appearance) + sizeof(((im_host *)0)->appearance)))

/* Byte size of the v6 host prefix (through number_format). */
#define IM_HOST_V6_SIZE ((uint32_t)(offsetof(im_host, number_format) + sizeof(((im_host *)0)->number_format)))

/* Validate that host has a supported version (1..IM_HOST_VERSION) and readable header size. */
im_host_result im_host_accept(const im_host *host, const char **out_reason);

/* Check whether a named callback (or "memory" unit) is present within host->size and non-NULL.
   On refusal, sets *out_missing_name to the missing callback name and returns IM_HOST_UNSUPPORTED or IM_HOST_INVALID. */
im_host_result im_host_require(const im_host *host, const char *callback_name, const char **out_missing_name);

/* Return an im_allocator backed by host's memory callbacks; fails safely if any of alloc/realloc/free is absent. */
im_allocator im_host_allocator(const im_host *host);

/* Allocate zeroed bytes through host; returns NULL if host or any of its three memory callbacks is absent. */
IM_MEMORY void *im_host_alloc(const im_host *host, size_t size);

/* Resize memory through host (ptr==NULL allocates, new_size==0 frees); returns NULL if memory unit is absent. */
IM_MEMORY void *im_host_realloc(const im_host *host, IM_MEMORY void *ptr, size_t old_size, size_t new_size);

/* Release memory through host; safe no-op if host, ptr, or memory unit is absent. */
void im_host_free(const im_host *host, IM_MEMORY void *ptr, size_t size);

/* Return monotonic milliseconds from host, or 0 if now_ms is absent. */
uint32_t im_host_now_ms(const im_host *host);

/* Read UTF-8 clipboard text into caller buffer (NUL-terminated); sets *out_len=0 on unsupported/error.
   Passing buf == NULL and cap == 0 queries the required UTF-8 byte length (excluding NUL) without decoding.
   When buf != NULL and cap > 0, writes the longest complete UTF-8 prefix fitting in cap - 1 bytes plus NUL
   and sets *out_len to the full byte length so callers can detect truncation (*out_len >= cap) and retry.
   Returns IM_HOST_OK for empty text (*out_len == 0), IM_HOST_INVALID on invalid arguments, and
   IM_HOST_FAILED when text is absent, busy, or malformed (inspect im_clipboard_last_error on Windows). */
im_host_result im_host_clipboard_get_utf8(const im_host *host, char *buf, size_t cap, size_t *out_len);

/* Write UTF-8 text to host clipboard; returns IM_HOST_UNSUPPORTED if absent. */
im_host_result im_host_clipboard_set_utf8(const im_host *host, const char *utf8, size_t len);

/* Request pointer cursor shape from host; returns IM_HOST_UNSUPPORTED if absent. */
im_host_result im_host_set_cursor(const im_host *host, im_cursor cursor);

/* Query caret blink period in ms; sets *out_ms=IM_HOST_DEFAULT_CARET_BLINK_MS and returns IM_HOST_UNSUPPORTED if absent. */
im_host_result im_host_caret_blink_ms(const im_host *host, uint32_t *out_ms);

/* Inform host input method of active caret/composition rectangle; returns IM_HOST_UNSUPPORTED if absent. */
im_host_result im_host_ime_set_rect(const im_host *host, im_rect rect);

/* Ask host to open a UTF-8 URL; returns IM_HOST_UNSUPPORTED if absent. */
im_host_result im_host_open_url(const im_host *host, const char *utf8_url);

/* Ask host to play a UI sound cue; returns IM_HOST_UNSUPPORTED if absent. */
im_host_result im_host_play_sound(const im_host *host, im_sound_id sound);

/* Ask host to open a file/folder picker into caller buffer; sets *out_len=0 and NUL-terminates on unsupported/cancel. */
im_host_result im_host_file_pick(const im_host *host, im_file_pick_kind kind, char *utf8_path, size_t cap, size_t *out_len);

/* Send a UTF-8 accessibility announcement to host screen reader; returns IM_HOST_UNSUPPORTED if absent. */
im_host_result im_host_announce(const im_host *host, const char *utf8_text);

/* Hand the frame's recorded material regions (count may be 0) to the host compositor; IM_HOST_UNSUPPORTED if absent. */
im_host_result im_host_present_materials(const im_host *host, const im_material_list *list);

/* Read the system transparency-effects preference; sets *out_enabled=true and returns IM_HOST_UNSUPPORTED if absent. */
im_host_result im_host_transparency_enabled(const im_host *host, bool *out_enabled);

/* Read the active system theme palette (Light, Dark, or Contrast with system window colour);
   defaults *out_palette to Dark and returns IM_HOST_UNSUPPORTED if absent. */
im_host_result im_host_system_palette(const im_host *host, im_palette *out_palette);

/* Open an owned non-activating pop-up via host; sets *out_handle=0 on failure and refuses if popup_close is absent. */
im_host_result im_host_popup_open(const im_host *host, const im_host_popup_desc *desc, im_host_popup_handle *out_handle);

/* Reposition or resize an open owned pop-up via host; returns IM_HOST_UNSUPPORTED if absent. */
im_host_result im_host_popup_move(const im_host *host, im_host_popup_handle handle, im_rect anchor_dip,
                                  int32_t width_dip, int32_t height_dip, im_popup_placement placement);

/* Close an open owned pop-up via host; returns IM_HOST_UNSUPPORTED if absent. */
im_host_result im_host_popup_close(const im_host *host, im_host_popup_handle handle);

/* Read the complete system appearance and user settings snapshot via host;
   fills deterministic defaults and returns IM_HOST_UNSUPPORTED when absent or IM_HOST_FAILED on callback error. */
im_host_result im_host_appearance(const im_host *host, im_appearance *out);

/* Fill out with deterministic portable defaults ("." decimal, "," grouping, 3;0 grouping, ASCII 0..9, "-" negative). */
void im_number_format_default(im_number_format *out);

/* Parse a Windows LOCALE_SGROUPING string representable in two-level grouping
   ("0" -> 0,0; "N" -> N,0; "N;0" -> N,N; "N;M;0" -> N,M).
   Returns false on NULL, malformed, finite multi-group, or >2-level patterns without modifying outputs. */
bool im_number_format_parse_grouping(const char *sgrouping, uint8_t *out_primary, uint8_t *out_secondary);

/* Read the user's live regional number formatting settings via host;
   fills deterministic defaults, returns IM_HOST_INVALID on bad arguments, IM_HOST_UNSUPPORTED on v1..v5 hosts,
   and propagates any non-IM_HOST_OK status returned by the host callback. */
im_host_result im_host_number_format(const im_host *host, im_number_format *out);

#ifdef __cplusplus
}
#endif
