/* Impossible SDK: files and folders, with UTF-8 paths. Tier 0. */
#pragma once
#include <impossible/base.h>

#ifdef __cplusplus
extern "C" {
#endif

/* What became of a file operation. */
typedef enum im_result {
    IM_OK = 0,
    IM_EXISTS = 1,
    IM_MISSING = 2,
    IM_TOO_LARGE = 3,
    IM_FAILED = 4,
    IM_SHARING_VIOLATION = 5,
    IM_ACCESS_DENIED = 6,
    IM_NO_MEMORY = 7,
    IM_BUSY = 8,
    IM_INVALID = 9
} im_result;

/* An open sequential file reader. Closed with im_file_reader_close. */
typedef struct im_file_reader im_file_reader;

/* An exclusive, crash-released cross-process file transaction guard. Released with im_file_lock_release. */
typedef struct im_file_lock im_file_lock;

/* The whole file in new memory, with a zero after it. Zeroes *data and *length on entry when non-NULL and leaves them
   NULL/0 on every failure. Refuses more than most bytes with IM_TOO_LARGE, returns IM_NO_MEMORY when path or buffer
   allocation fails, and IM_INVALID when path, data or length is NULL. A file another program holds or locks for a
   moment is waited out, for up to 2 s from the first refusal. */
im_result im_read(const char *path, size_t most, char **data, size_t *length);

/* Opens a file for sequential streaming reads with read, write and delete sharing. Zeroes *out when out is not NULL
   and leaves *out NULL on every failure. Refusals such as IM_SHARING_VIOLATION, IM_ACCESS_DENIED and IM_MISSING are
   returned immediately without waiting. */
im_result im_file_reader_open(const char *path, im_file_reader **out);

/* Reads up to capacity bytes into buffer and writes the byte count to *bytes_read (zeroed on entry when not NULL).
   Returns IM_OK with *bytes_read > 0 on data, IM_OK with *bytes_read == 0 at end of file or when capacity is zero,
   and a non-IM_OK status with *bytes_read == 0 immediately on read failure or invalid arguments. */
im_result im_file_reader_read(im_file_reader *reader, IM_MEMORY void *buffer, size_t capacity, size_t *bytes_read);

/* Closes the file handle and frees reader. Safe to call with NULL. */
void im_file_reader_close(im_file_reader *reader);

/* Writes a file so that it is there complete or not at all. With replace false
   it makes the file once: whoever is second gets IM_EXISTS, and a taken name found
   is not waited for. The unique part names the temporary file and must differ
   between callers; target or temporary names in the guarded transaction namespace
   (*.imtx-<hex>-<hex>-<hex>.part or *.lock) are refused with IM_INVALID. A name
   another program holds for a moment is waited out, for up to 2 s from the first refusal. */
im_result im_write(const char *path, const IM_MEMORY void *data, size_t length, bool replace, const char *unique);

/* Resolves and creates an isolated per-user local application data folder (<LOCALAPPDATA>\<app_name>, falling back
   to <USERPROFILE>\AppData\Local\<app_name> when LOCALAPPDATA is unset or empty). Zeroes *out_path on entry when
   non-NULL. Returns newly allocated UTF-8 memory in *out_path (freed with im_free) on IM_OK, IM_INVALID on invalid,
   reserved, short-name or traversal app_name or relative root, IM_MISSING when neither root variable is set,
   IM_ACCESS_DENIED on reparse points or permission refusal, or IM_NO_MEMORY on allocation failure. */
im_result im_app_data_dir(const char *app_name, char **out_path);

/* Acquires a cross-process, crash-released exclusive transaction guard keyed by path (using sidecar <resolved>.lock).
   Zeroes *out on entry when non-NULL. Resolves relative paths against the current directory, refuses path aliases
   (8.3 short names, trailing spaces/dots, ..), reserved names (*.lock, *.imtx-*.part), and reparse points along every
   ancestor, target or sidecar. Retries only sharing violations up to timeout_ms (0 attempts once with no sleep) and
   returns IM_BUSY on timeout. */
im_result im_file_lock_acquire(const char *path, uint32_t timeout_ms, im_file_lock **out);

/* Returns the guard's resolved absolute UTF-8 target path, valid until im_file_lock_release(lock), or NULL if lock
   is NULL. Pass this path to im_read or im_move inside a transaction so working-directory changes cannot redirect it. */
const char *im_file_lock_path(const im_file_lock *lock);

/* Atomically stages, flushes and replaces the locked target using a unique per-process reserved staging name
   (<resolved>.imtx-<tid>-<qpc>-<seq>.part) with CREATE_NEW collision retry. With replace false, returns IM_EXISTS
   without modifying an existing target. */
im_result im_file_lock_write(im_file_lock *lock, const IM_MEMORY void *data, size_t length, bool replace);

/* Removes abandoned staging files (<basename>.imtx-<8hex>-<16hex>-<8hex>.part) for the locked target while skipping
   directories, reparse points, overlapping basenames and unrelated files. Sets *removed_count (when non-NULL) to the
   number of files deleted; if any deletion fails, continues removing remaining matches and returns the first error. */
im_result im_file_lock_clean_abandoned(im_file_lock *lock, size_t *removed_count);

/* Releases the exclusive lock handle and frees lock. Safe to call with NULL. */
void im_file_lock_release(im_file_lock *lock);

/* One output file in an atomic directory publication (im_publish_dir). */
typedef struct im_publish_entry {
    const char *name;
    const IM_MEMORY void *data;
    size_t length;
} im_publish_entry;

/* Atomically publishes all count entries together into a fresh nonexistent destination directory dir_path.
   Validates dir_path, all ancestors, and every entry name (single safe component, no duplicates) before touching
   the filesystem, stages all entries into a unique private sibling directory (<resolved>.imtx-<tid>-<qpc>-<seq>.dir),
   writes and flushes each file (supporting per-output ImpossibleFileTest faults), and atomically renames the staging
   directory to dir_path without replacing an existing file, directory, or foreign replacement. On any failure before
   publication, cleans up only the private staging directory (preserving any existing dir_path untouched). Returns
   IM_OK on atomic publication, IM_EXISTS when dir_path already exists, IM_INVALID on invalid/duplicate arguments,
   IM_ACCESS_DENIED on reparse points or permission refusal, IM_MISSING if the parent directory is absent,
   IM_SHARING_VIOLATION on sharing refusal, IM_NO_MEMORY on allocation failure, or IM_FAILED on I/O failure. */
im_result im_publish_dir(const char *dir_path, const im_publish_entry *entries, size_t count);

/* Removes abandoned staging directories (<basename>.imtx-<8hex>-<16hex>-<8hex>.dir) for dir_path left by an
   interrupted or locked im_publish_dir call, skipping reparse points, non-directories, and unrelated entries.
   Sets *removed_count (when non-NULL) to the number of staging directories removed; if any removal fails,
   continues removing remaining matches and returns the first error. */
im_result im_publish_dir_clean_abandoned(const char *dir_path, size_t *removed_count);

/* Makes one folder; IM_OK too when it is there. */
im_result im_make_folder(const char *path);

/* Moves a file or folder within a disk. Never replaces: IM_EXISTS when the new path is taken, IM_INVALID when either
   path is NULL, and IM_NO_MEMORY without moving when wide-path allocation fails. */
im_result im_move(const char *from, const char *to);

/* Deletes a file, not a folder. */
im_result im_delete(const char *path);

/* Whether anything is at the path, file or folder. */
bool im_exists(const char *path);

/* Whether the path names a reparse point (symbolic link, junction or mount point). Returns false when the path is
   NULL, missing or cannot be queried. */
bool im_is_link(const char *path);

/* Calls each for every entry but . and .., until it gives false. */
im_result im_list(const char *path, bool (*each)(IM_CONTEXT void *user, const char *name, bool folder), IM_CONTEXT void *user);

/* All of standard input; IM_TOO_LARGE above most bytes, and IM_FAILED when it
   cannot be read or there is no memory. */
im_result im_read_input(size_t most, char **data, size_t *length);

/* Microseconds since 1970, UTC. */
uint64_t im_now(void);

#ifdef __cplusplus
}
#endif
