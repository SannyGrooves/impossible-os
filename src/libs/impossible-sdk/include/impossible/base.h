/* Impossible SDK: start-up, memory and console. Tier 0. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Marks an untyped pointer to bytes the program owns or asked for; expands to nothing in C and C++. */
#ifndef IM_MEMORY
#define IM_MEMORY
#endif

/* Marks an untyped context pointer the caller or SDK passes back to itself; expands to nothing in C and C++. */
#ifndef IM_CONTEXT
#define IM_CONTEXT
#endif

/* Every program defines this. Its result is the exit code. */
int im_main(void);

/* The SDK's semantic version: a major release may change the API, a minor one adds to it, a patch fixes behaviour.
   Before 1.0.0 a minor release may still change the API, and CHANGELOG.md says what changed. The one source is
   "version" in project.json; tests/test_seed.py refuses these lines when they disagree with it. */
#define IMPOSSIBLE_SDK_VERSION_MAJOR 0
#define IMPOSSIBLE_SDK_VERSION_MINOR 1
#define IMPOSSIBLE_SDK_VERSION_PATCH 0
#define IMPOSSIBLE_SDK_VERSION "0.1.0"

/* The version of the SDK a program was linked with, as IMPOSSIBLE_SDK_VERSION spells it. */
const char *im_version(void);

/* Zeroed memory, or NULL when there is none. */
IM_MEMORY void *im_alloc(size_t bytes);

/* Gives memory of im_alloc back. im_free(NULL) does nothing. */
void im_free(IM_MEMORY void *memory);

/* Local calendar and time of day, with a one-based month and a 24-hour clock. */
typedef struct im_calendar_time {
    int year, month, day, hour, minute, second, millisecond;
} im_calendar_time;

/* Read one host clock sample in the current zone. On failure return false and leave out untouched. */
bool im_local_time(im_calendar_time *out);

/* Borrow the UTF-16 command tail until process exit. Skip the executable and its separating spaces
   and tabs only. Quotes, backslashes and trailing whitespace are preserved. Empty if absent. */
const wchar_t *im_command_line(void);

/* An owned claim to one name in the current Windows session. */
typedef struct im_instance im_instance;

/* A host error, contention with an existing claim, or successful acquisition. */
typedef enum im_instance_result {
    IM_INSTANCE_ERROR,
    IM_INSTANCE_BUSY,
    IM_INSTANCE_ACQUIRED
} im_instance_result;

/* Claim a case-sensitive name in this session without waiting. Use 1 to 239 UTF-16 units without
   backslashes. Only ACQUIRED publishes an owned handle. Process exit releases outstanding claims. */
im_instance_result im_instance_acquire(const wchar_t *name, im_instance **out);

/* Release a successful claim once. A failed release leaves ownership with the caller. */
bool im_instance_release(im_instance *claim);

/* True when the command line has this exact argument, unquoted. */
bool im_has_argument(const wchar_t *argument);

/* Writes UTF-8 text to standard output; false when it could not all be written. */
bool im_print(const char *text);

/* The four memory routines are as C defines them, and the compiler calls them too. This one copies between places that do not overlap. */
#ifdef __cplusplus
IM_MEMORY void *memcpy(IM_MEMORY void *to, const IM_MEMORY void *from, size_t bytes);
#else
IM_MEMORY void *memcpy(IM_MEMORY void *restrict to, const IM_MEMORY void *restrict from, size_t bytes);
#endif
IM_MEMORY void *memmove(IM_MEMORY void *to, const IM_MEMORY void *from, size_t bytes); /* Copies between places that may overlap. */
IM_MEMORY void *memset(IM_MEMORY void *to, int value, size_t bytes); /* Fills with one byte. */
int memcmp(const IM_MEMORY void *a, const IM_MEMORY void *b, size_t bytes); /* Compares byte by byte: below, at or above 0. */

#ifdef __cplusplus
}
#endif
