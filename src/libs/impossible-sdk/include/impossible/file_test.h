/* Impossible SDK: test-only file fault injection and instrumentation hooks. Tier 0 test builds only.
   Link ImpossibleFileTest before ImpossibleSDK; shipping builds refuse binaries carrying its .imtest section. */
#pragma once
#include <impossible/base.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Which file operation boundary a test fault targets. */
typedef enum im_file_fault_kind {
    IM_FILE_FAULT_NONE = 0,
    IM_FILE_FAULT_WRITE = 1,
    IM_FILE_FAULT_WRITE_SHORT = 2,
    IM_FILE_FAULT_WRITE_ZERO = 3,
    IM_FILE_FAULT_FLUSH = 4,
    IM_FILE_FAULT_REPLACE = 5,
    IM_FILE_FAULT_ABANDON_BEFORE_REPLACE = 6,
    IM_FILE_FAULT_STAGE_EXISTS = 7,
    IM_FILE_FAULT_READ_ALLOC = 8,
    IM_FILE_FAULT_DISK_FULL = 9
} im_file_fault_kind;

/* Transaction lifecycle boundaries delivered synchronously to im_file_test_observer. */
typedef enum im_file_tx_stage {
    IM_FILE_TX_AFTER_STAGE_CREATE = 1,
    IM_FILE_TX_AFTER_WRITE_BEFORE_FLUSH = 2,
    IM_FILE_TX_AFTER_FLUSH_BEFORE_REPLACE = 3,
    IM_FILE_TX_AFTER_PUBLISH_BEFORE_RETURN = 4
} im_file_tx_stage;

/* Synchronous test observer invoked at transaction boundaries inside staged writes. */
typedef void (*im_file_test_observer)(im_file_tx_stage stage, const char *target_path,
                                      const char *stage_path, IM_CONTEXT void *user);

/* Observed file-operation counters recorded by ImpossibleFileTest. */
typedef struct im_file_test_stats {
    uint64_t write_calls;
    uint64_t flush_calls;
    uint64_t replace_calls;
    uint64_t read_alloc_calls;
    uint64_t collision_retries;
    uint64_t abandoned_cleaned;
    uint64_t disk_full_partial_bytes;
} im_file_test_stats;

/* Clears all active fault injections, removes any installed observer, and zeroes all test counters. */
void im_file_test_reset(void);

/* Arms a one-shot fault on kind after after_calls successful invocations of that boundary (0 fails the very next). */
void im_file_test_fail_next(im_file_fault_kind kind, uint32_t after_calls);

/* Arms a one-shot fault on kind specifically for output_index (0-based) in im_publish_dir, independent of
   multi-chunk writes, short writes, or zero-byte predecessors. Cleared by im_file_test_reset. */
void im_file_test_fail_next_output(im_file_fault_kind kind, size_t output_index, uint32_t after_calls);

/* Installs or clears (NULL) the synchronous transaction-boundary observer; cleared by im_file_test_reset. */
void im_file_test_set_observer(im_file_test_observer observer, IM_CONTEXT void *user);

/* Returns a snapshot of the observed file-operation counters since the last im_file_test_reset. */
im_file_test_stats im_file_test_get_stats(void);

#ifdef __cplusplus
}
#endif
