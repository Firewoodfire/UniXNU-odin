/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "OdinGpuBinding.h"

#include <string.h>

static const struct { const char *name; uint64_t base; uint32_t bytes; } gpu_windows[] = {
    {"kgsl_3d0_reg_memory", 0x03d00000ULL, 0x40000u},
    {"cx_dbgc",             0x03d61000ULL, 0x800u},
    {"rscc",                0x03de0000ULL, 0x10000u},
    {"isense_cntl",         0x03d8b000ULL, 0x2000u},
    {"qdss_gfx",            0x06900000ULL, 0x80000u},
    {"rdpm_cx",             0x00634000ULL, 0x1000u},
    {"rdpm_mx",             0x00636000ULL, 0x1000u},
};

static const struct { const char *name; uint64_t base; uint32_t bytes; } gmu_windows[] = {
    {"kgsl_gmu_reg",    0x03d6a000ULL, 0x34000u},
    {"kgsl_gmu_pdc_cfg", 0x0b290000ULL, 0x10000u},
};

/* The same node one generation later, for comparison: three windows, RSCC among them, and a PDC
 * one page-block lower. */
static const struct { const char *name; uint64_t base; uint32_t bytes; } a7xx_gmu[] = {
    {"gmu",     0x03d6a000ULL, 0x35000u},
    {"rscc",    0x03d50000ULL, 0x10000u},
    {"gmu_pdc", 0x0b280000ULL, 0x10000u},
};

/* The authored tree's GPU SMMU compatible block: two NUL-terminated elements, exactly as a
 * platform expert hands the property to a driver. */
static const char smmu_compat[] = "qcom,qsmmu-v500\0qcom,adreno-smmu";

int ogb_compat_has(const char *blob, size_t length, const char *name)
{
    const size_t want = strlen(name);
    size_t at = 0;
    while (at < length) {
        /* An element runs to its own terminator; a truncated tail still gets compared. */
        size_t end = at;
        while (end < length && blob[end] != '\0') ++end;
        if (end - at == want && memcmp(blob + at, name, want) == 0) return 1;
        at = end + 1;
    }
    return 0;
}

int ogb_substring(const char *blob, size_t length, const char *needle)
{
    const size_t want = strlen(needle);
    if (!want || length < want) return 0;
    for (size_t at = 0; at + want <= length; ++at)
        if (memcmp(blob + at, needle, want) == 0) return 1;
    return 0;
}

unsigned ogb_gpu_window_count(void) { return sizeof gpu_windows / sizeof gpu_windows[0]; }

const char *ogb_gpu_window_name(unsigned index)
{
    return index < ogb_gpu_window_count() ? gpu_windows[index].name : "";
}

uint64_t ogb_gpu_window_base(unsigned index)
{
    return index < ogb_gpu_window_count() ? gpu_windows[index].base : 0;
}

uint32_t ogb_gpu_window_bytes(unsigned index)
{
    return index < ogb_gpu_window_count() ? gpu_windows[index].bytes : 0;
}

unsigned ogb_gmu_window_count(void) { return sizeof gmu_windows / sizeof gmu_windows[0]; }

const char *ogb_gmu_window_name(unsigned index)
{
    return index < ogb_gmu_window_count() ? gmu_windows[index].name : "";
}

uint64_t ogb_gmu_window_base(unsigned index)
{
    return index < ogb_gmu_window_count() ? gmu_windows[index].base : 0;
}

uint32_t ogb_gmu_window_bytes(unsigned index)
{
    return index < ogb_gmu_window_count() ? gmu_windows[index].bytes : 0;
}

uint64_t ogb_a7xx_gmu_window_base(unsigned index)
{
    return index < OGB_A7XX_GMU_COUNT ? a7xx_gmu[index].base : 0;
}

uint32_t ogb_a7xx_gmu_window_bytes(unsigned index)
{
    return index < OGB_A7XX_GMU_COUNT ? a7xx_gmu[index].bytes : 0;
}

int ogb_a740_accepts_this_gpu(void)
{
    return ogb_substring(OGB_GPU_COMPAT, sizeof OGB_GPU_COMPAT - 1, OGB_A740_GPU_NEEDLE) &&
           ogb_gpu_window_count() >= OGB_A740_GPU_MIN_WINDOWS;
}

int ogb_a740_accepts_this_gmu(void)
{
    return ogb_substring(OGB_GMU_COMPAT, sizeof OGB_GMU_COMPAT - 1, OGB_A740_GMU_NEEDLE) &&
           ogb_gmu_window_count() >= OGB_A740_GMU_MIN_WINDOWS;
}

int ogb_a740_needle_matches_smmu(void)
{
    return ogb_substring(smmu_compat, sizeof smmu_compat - 1, OGB_A740_GPU_NEEDLE);
}
