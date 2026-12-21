/* Impossible SDK: Windows clipboard text, file lists, format enumeration, and private formats. Tier 2. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <impossible/window.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Forward declaration of the portable host table defined in ui/host.h. */
struct im_host;

/* Named error codes reported by clipboard operations. */
typedef enum im_clipboard_error {
    IM_CLIPBOARD_OK = 0,
    IM_CLIPBOARD_ERR_INVALID = 1,
    IM_CLIPBOARD_ERR_BUSY = 2,
    IM_CLIPBOARD_ERR_NO_DATA = 3,
    IM_CLIPBOARD_ERR_MALFORMED = 4,
    IM_CLIPBOARD_ERR_TOO_LARGE = 5,
    IM_CLIPBOARD_ERR_OUT_OF_MEMORY = 6,
    IM_CLIPBOARD_ERR_PARTIAL = 7,
    IM_CLIPBOARD_ERR_SYSTEM = 8,
} im_clipboard_error;

/* One format currently offered on the system clipboard.
   im_clipboard_list_formats populates id and name without calling GetClipboardData so delayed-render
   owners are never materialized during enumeration (size_available is false, size_bytes is 0).
   Use im_clipboard_get_format_size to query a specific format's memory allocation size. */
typedef struct im_clipboard_format_info {
    uint32_t id;
    char name[768];
    size_t size_bytes;
    bool size_available;
} im_clipboard_format_info;

/* Owned list of UTF-8 file paths read from CF_HDROP. Release with im_clipboard_files_free. */
typedef struct im_clipboard_files {
    char **paths;
    size_t count;
} im_clipboard_files;

/* Return a stable ASCII name for a clipboard error code. */
const char *im_clipboard_error_name(im_clipboard_error err);

/* Return the error code from the most recent clipboard call on the current thread. */
im_clipboard_error im_clipboard_last_error(void);

/* Free a buffer returned by im_clipboard_get_text, im_clipboard_get_private, or im_clipboard_list_formats. */
void im_clipboard_free(IM_MEMORY void *ptr);

/* Free every path and the array inside files, resetting files to empty. */
void im_clipboard_files_free(im_clipboard_files *files);

/* Write UTF-8 text (0 to 10 million+ characters, no embedded NUL) to the clipboard as CF_UNICODETEXT.
   owner may be NULL (uses a lazy hidden message-only owner window). Retries a busy clipboard for under 1 second. */
bool im_clipboard_set_text(im_window *owner, const char *utf8, size_t len);

/* Read CF_UNICODETEXT from the clipboard into a newly allocated NUL-terminated UTF-8 buffer.
   Empty clipboard text returns true with *out_len == 0; absent text returns false with IM_CLIPBOARD_ERR_NO_DATA.
   Free *out_utf8 with im_clipboard_free. */
bool im_clipboard_get_text(im_window *owner, char **out_utf8, size_t *out_len);

/* Enumerate every format currently offered on the clipboard, preserving each Windows format ID
   and its complete standard or registered name (or "Format #<id>" when unnamed) without triggering
   delayed rendering. Free *out_formats with im_clipboard_free. */
bool im_clipboard_list_formats(im_window *owner, im_clipboard_format_info **out_formats, size_t *out_count);

/* Query the Win32 GlobalSize allocation size of one offered clipboard format.
   Sets *out_available to false and *out_size to 0 for non-memory formats (such as CF_BITMAP or
   CF_OWNERDISPLAY) or when no handle is available. May trigger delayed rendering for the queried format. */
bool im_clipboard_get_format_size(im_window *owner, uint32_t format_id, size_t *out_size, bool *out_available);

/* Write a list of UTF-8 file paths to the clipboard as a Unicode CF_HDROP (DROPFILES) block. */
bool im_clipboard_set_files(im_window *owner, const char *const *utf8_paths, size_t count);

/* Read and strictly validate a CF_HDROP (DROPFILES, fWide=1 or fWide=0) block from the clipboard.
   Refuses truncated headers, out-of-range offsets, and missing terminators with IM_CLIPBOARD_ERR_MALFORMED. */
bool im_clipboard_get_files(im_window *owner, im_clipboard_files *out_files);

/* Publish a registered private format alongside a plain-text CF_UNICODETEXT fallback.
   Both blocks are validated, allocated, and filled before EmptyClipboard so preparation failure leaves
   the prior clipboard intact. If the private format publishes and the text fallback fails, returns false
   with IM_CLIPBOARD_ERR_PARTIAL (Windows keeps ownership of the published private format). */
bool im_clipboard_set_private_with_text(im_window *owner, const char *format_name,
                                        const uint8_t *data, size_t data_len,
                                        const char *fallback_utf8, size_t fallback_len);

/* Read a registered private format's raw bytes from the clipboard into a newly allocated buffer.
   All published allocations are zero-initialized; *out_len reports the Win32 GlobalSize allocation
   size (which Windows may round up with trailing zero bytes). Free *out_data with im_clipboard_free. */
bool im_clipboard_get_private(im_window *owner, const char *format_name,
                              uint8_t **out_data, size_t *out_len);

/* Attach Windows Tier 2 clipboard_get_utf8 and clipboard_set_utf8 callbacks to an initialized im_host table.
   Derives the clipboard owner window from host->ctx (falling back to a lazy hidden message-only window when
   unbound or closed), preserves all other callbacks, and requires host->version >= 2 and host->size >= IM_HOST_V2_SIZE. */
bool im_win_host_add_clipboard(struct im_host *host);

#ifdef __cplusplus
}
#endif
