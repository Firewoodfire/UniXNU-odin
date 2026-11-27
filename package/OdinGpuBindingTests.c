/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* gpu-binding: the a6xx device tree this board publishes, measured against the rules the catalog's
 * Adreno740 driver applies to a device tree, and against the a7xx layout it was written for. */
#include <stdio.h>
#include <string.h>

#include "OdinGpuBinding.h"
#include "OdinGpuPowerBoard.h"

static int failures;

static void check(long got, long want, const char *what)
{
    if (got == want) return;
    ++failures;
    printf("  FAIL %s: got %ld, want %ld\n", what, got, want);
}

int main(void)
{
    /* 1. The GPU node, window by window, in reg order. The register block has to be the same one
     * the power board already addresses, or the two files disagree about the board. */
    check(ogb_gpu_window_count(), OGB_GPU_WINDOW_COUNT, "gpu window count");
    check(ogb_gpu_window_base(OGB_GPU_REGS), OGP_GPU_BASE, "gpu register window base");
    check(ogb_gpu_window_bytes(OGB_GPU_REGS), 0x40000, "gpu register window bytes");
    check(strcmp(ogb_gpu_window_name(OGB_GPU_REGS), "kgsl_3d0_reg_memory"), 0, "gpu window 0 name");
    check(ogb_gpu_window_base(OGB_GPU_CX_DBGC), 0x03d61000, "cx_dbgc base");
    check(ogb_gpu_window_bytes(OGB_GPU_CX_DBGC), 0x800, "cx_dbgc bytes");
    check(ogb_gpu_window_base(OGB_GPU_QDSS), 0x06900000, "qdss_gfx base");
    check(ogb_gpu_window_bytes(OGB_GPU_RDPM_CX), 0x1000, "rdpm_cx bytes");
    /* The authored tree exports the first four; a driver that assumed all seven would work on the
     * vendor node and fail here, so the split is pinned rather than left to the reader. */
    check(OGB_GPU_EXPORTED, 4, "authored tree exports four windows");
    check(ogb_gpu_window_count() >= OGB_GPU_EXPORTED, 1, "exported subset exists");

    /* 2. RSCC lives on the GPU node on a6xx, and it is window index 2. */
    check(strcmp(ogb_gpu_window_name(OGB_GPU_RSCC), "rscc"), 0, "rscc is a gpu-node window");
    check(ogb_gpu_window_base(OGB_GPU_RSCC), 0x03de0000, "rscc base");

    /* 3. The GMU node: two windows, and the PDC is 0xb290000 - not the a7xx 0xb280000. */
    check(ogb_gmu_window_count(), OGB_GMU_WINDOW_COUNT, "gmu window count");
    check(ogb_gmu_window_base(OGB_GMU_REGS), 0x03d6a000, "gmu reg base");
    check(ogb_gmu_window_bytes(OGB_GMU_REGS), 0x34000, "gmu reg bytes");
    check(ogb_gmu_window_base(OGB_GMU_PDC_CFG), 0x0b290000, "gmu pdc base");

    /* 4. The a7xx comparison, so "just use the 740 layout" is visibly refused: a different window
     * count, RSCC on the other node, a different PDC base and a different GMU size. */
    check(OGB_A7XX_GMU_COUNT, 3, "a7xx gmu publishes three windows");
    check(ogb_a7xx_gmu_window_base(OGB_A7XX_GMU), ogb_gmu_window_base(OGB_GMU_REGS),
          "both generations map the gmu block");
    check(ogb_a7xx_gmu_window_bytes(OGB_A7XX_GMU), 0x35000, "a7xx gmu block is one page larger");
    check(ogb_a7xx_gmu_window_base(OGB_A7XX_RSCC), 0x03d50000, "a7xx rscc base");
    check(ogb_a7xx_gmu_window_base(OGB_A7XX_PDC), 0x0b280000, "a7xx pdc base");
    check(ogb_a7xx_gmu_window_base(OGB_A7XX_PDC) == ogb_gmu_window_base(OGB_GMU_PDC_CFG), 0,
          "the two generations' pdc bases differ");

    /* 5. The matchers. An element of a compatible block matches only when it is that element: the
     * a6xx names fail the a7xx needles, which is the safe direction. */
    check(ogb_compat_has(OGB_GPU_COMPAT, sizeof OGB_GPU_COMPAT - 1, OGB_GPU_COMPAT), 1,
          "exact match of the gpu compatible");
    check(ogb_compat_has(OGB_GPU_COMPAT, sizeof OGB_GPU_COMPAT - 1, "qcom,kgsl-3d"), 0,
          "a prefix is not an element");
    check(ogb_compat_has(OGB_GPU_COMPAT, sizeof OGB_GPU_COMPAT - 1, "qcom,adreno"), 0,
          "the a7xx gpu needle is not this board's element");
    check(ogb_substring(OGB_GMU_COMPAT, sizeof OGB_GMU_COMPAT - 1, OGB_A740_GMU_NEEDLE), 0,
          "the a7xx gmu needle is absent from qcom,gpu-gmu");
    check(ogb_a740_accepts_this_gpu(), 0, "the a740 driver refuses this gpu node");
    check(ogb_a740_accepts_this_gmu(), 0, "the a740 driver refuses this gmu node");

    /* 6. The unsafe direction, and the reason an odin driver must match elements. "qcom,adreno" is
     * inside "qcom,adreno-smmu", so the substring rule accepts the GPU SMMU's compatible block -
     * and that node does carry the two windows the driver's count check requires, with its own
     * 128 KiB window large enough that reading RBBM_STATUS at 0x840 would not fault. */
    check(ogb_a740_needle_matches_smmu(), 1, "the substring rule accepts the smmu node");
    static const char smmu[] = "qcom,qsmmu-v500\0qcom,adreno-smmu";
    const size_t smmu_length = sizeof smmu - 1;   /* both elements plus the tail terminator */
    check(smmu_length, 32, "compatible block length");
    check(ogb_compat_has(smmu, smmu_length, "qcom,adreno"), 0, "an exact matcher refuses it");
    check(ogb_compat_has(smmu, smmu_length, "qcom,adreno-smmu"), 1, "and finds the real element");
    check(ogb_compat_has(smmu, smmu_length, "qcom,qsmmu-v500"), 1, "first element too");
    check(OGP_GPUCC_BASE >= ogb_gpu_window_base(OGB_GPU_REGS) +
                            ogb_gpu_window_bytes(OGB_GPU_REGS), 1,
          "gpucc lies outside the gpu register window");

    /* 7. A truncated block, the way a platform expert can hand one over: no tail terminator. */
    check(ogb_compat_has("qcom,gpu-gmu", 12, "qcom,gpu-gmu"), 1, "unterminated last element");
    check(ogb_compat_has("", 0, "qcom,kgsl-3d0"), 0, "empty block matches nothing");
    check(ogb_substring("qcom,kgsl-3d0", 13, ""), 0, "an empty needle matches nothing");

    if (failures) {
        printf("gpu-binding: %d assertion(s) failed\n", failures);
        return 1;
    }
    printf("gpu-binding: a6xx binding, a7xx driver rules and the substring hazard pinned\n");
    return 0;
}
