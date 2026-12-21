/* PE64 .pdata / .xdata unwind table validator and lookup (D09 T01 §6).
   On Windows x86_64, static PE images have their Exception Directory (.pdata / .xdata) mapped
   by the loader for SEH RtlLookupFunctionEntry / RaiseException / RtlUnwindEx; this module
   validates and queries the image's unwind tables directly from __ImageBase without <windows.h>. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "unwind_abi.h"

extern const uint8_t __ImageBase[];

static uint16_t im_rd16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t im_rd32(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static bool im_read_exception_dir(const uint8_t *base, uint32_t *image_size_out,
                                  uint32_t *pdata_rva_out, uint32_t *pdata_size_out) {
    if (base[0] != 'M' || base[1] != 'Z') return false;
    uint32_t pe = im_rd32(base + 0x3Cu);
    if (pe < 0x40u || pe > 0x10000u) return false;
    if (base[pe] != 'P' || base[pe + 1u] != 'E' || base[pe + 2u] != 0u || base[pe + 3u] != 0u) {
        return false;
    }
    uint16_t machine = im_rd16(base + pe + 4u);
    uint16_t opt_size = im_rd16(base + pe + 20u);
    if (machine != 0x8664u || opt_size < 144u) return false;
    const uint8_t *opt = base + pe + 24u;
    if (im_rd16(opt) != 0x020Bu) return false;
    uint32_t image_size = im_rd32(opt + 56u);
    uint32_t dir_count = im_rd32(opt + 108u);
    if (dir_count <= 3u || image_size < 0x1000u) return false;
    /* Data Directory index 3 = IMAGE_DIRECTORY_ENTRY_EXCEPTION (.pdata). */
    uint32_t pdata_rva = im_rd32(opt + 112u + 3u * 8u);
    uint32_t pdata_size = im_rd32(opt + 112u + 3u * 8u + 4u);
    if (pdata_rva == 0u || (pdata_rva & 3u) != 0u || pdata_size < 12u || (pdata_size % 12u) != 0u) {
        return false;
    }
    if (pdata_rva > image_size || pdata_size > image_size - pdata_rva) return false;
    *image_size_out = image_size;
    *pdata_rva_out = pdata_rva;
    *pdata_size_out = pdata_size;
    return true;
}

static bool im_validate_unwind_info(const uint8_t *base, uint32_t image_size, uint32_t u_rva) {
    /* Follow at most one level of indirect RUNTIME_FUNCTION indirection (odd RVA bit 0). */
    if ((u_rva & 1u) != 0u) {
        uint32_t ind = u_rva & ~1u;
        if (ind == 0u || (ind & 3u) != 0u || ind > image_size || image_size - ind < 12u) return false;
        uint32_t ib = im_rd32(base + ind);
        uint32_t ie = im_rd32(base + ind + 4u);
        uint32_t iu = im_rd32(base + ind + 8u);
        if (ib >= ie || ie > image_size || (iu & 1u) != 0u) return false;
        u_rva = iu;
    }
    if (u_rva == 0u || (u_rva & 3u) != 0u || u_rva > image_size || image_size - u_rva < 4u) return false;
    uint8_t ver_flags = base[u_rva];
    uint8_t ver = ver_flags & 0x07u;
    if (ver != 1u && ver != 2u) return false;
    uint8_t flags = ver_flags >> 3;
    uint32_t code_count = (uint32_t)base[u_rva + 2u];
    uint32_t aligned_codes = (code_count + 1u) & ~1u;
    uint32_t need = 4u + aligned_codes * 2u;
    if ((flags & 0x04u) != 0u) {
        need += 12u; /* UNW_FLAG_CHAININFO appends a chained RUNTIME_FUNCTION. */
    } else if ((flags & 0x03u) != 0u) {
        need += 4u;  /* UNW_FLAG_EHANDLER / UNW_FLAG_UHANDLER appends ExceptionHandler RVA. */
    }
    return (image_size - u_rva) >= need;
}

bool im_cxx_unwind_table_info(size_t *entry_count, uint32_t *pdata_rva, uint32_t *pdata_size) {
    const uint8_t *base = __ImageBase;
    uint32_t image_size = 0u, rva = 0u, size = 0u;
    if (!im_read_exception_dir(base, &image_size, &rva, &size)) return false;

    size_t count = size / 12u;
    const uint8_t *table = base + rva;
    uint32_t prev_end = 0u;
    for (size_t i = 0; i < count; i++) {
        const uint8_t *entry = table + i * 12u;
        uint32_t b = im_rd32(entry);
        uint32_t e = im_rd32(entry + 4u);
        uint32_t u = im_rd32(entry + 8u);
        if (b >= e || e > image_size) return false;
        if (i > 0u && b < prev_end) return false;
        prev_end = e;
        if (!im_validate_unwind_info(base, image_size, u)) return false;
    }
    if (entry_count) *entry_count = count;
    if (pdata_rva) *pdata_rva = rva;
    if (pdata_size) *pdata_size = size;
    return true;
}

bool im_cxx_unwind_lookup(uintptr_t pc, uint32_t *begin_rva, uint32_t *end_rva, uint32_t *unwind_rva) {
    const uint8_t *base = __ImageBase;
    uintptr_t base_addr = (uintptr_t)base;
    uint32_t image_size = 0u, rva = 0u, size = 0u;
    if (!im_read_exception_dir(base, &image_size, &rva, &size)) return false;
    if (pc < base_addr || (pc - base_addr) >= (uintptr_t)image_size) return false;

    uint32_t target = (uint32_t)(pc - base_addr);
    size_t lo = 0u;
    size_t hi = size / 12u;
    const uint8_t *table = base + rva;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        const uint8_t *entry = table + mid * 12u;
        uint32_t b = im_rd32(entry);
        uint32_t e = im_rd32(entry + 4u);
        if (target < b) {
            hi = mid;
        } else if (target >= e) {
            lo = mid + 1u;
        } else {
            uint32_t u = im_rd32(entry + 8u);
            if (!im_validate_unwind_info(base, image_size, u)) return false;
            if (begin_rva) *begin_rva = b;
            if (end_rva) *end_rva = e;
            if (unwind_rva) *unwind_rva = u;
            return true;
        }
    }
    return false;
}
