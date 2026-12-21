/* PE64 .pdata / .xdata unwind table validation and lookup for ImpossibleCxx (D09 T01 §6). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Validate the current PE64 image's Exception Directory (.pdata / .xdata) and return its
   RUNTIME_FUNCTION entry count, RVA, and byte size. Returns false if absent or malformed. */
bool im_cxx_unwind_table_info(size_t *entry_count, uint32_t *pdata_rva, uint32_t *pdata_size);

/* Look up the .pdata RUNTIME_FUNCTION entry covering instruction address pc in the current
   PE64 image. Returns true and fills begin_rva, end_rva, and unwind_rva when found. */
bool im_cxx_unwind_lookup(uintptr_t pc, uint32_t *begin_rva, uint32_t *end_rva, uint32_t *unwind_rva);

#ifdef __cplusplus
}
#endif
