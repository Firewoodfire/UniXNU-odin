/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * odin (SM8350 / Adreno 660) GPU binding inventory: what this board's device tree publishes for
 * graphics, what the catalog's Adreno740 driver demands from one, and the two places they do not
 * meet. Written because the difference decides the port's GPU route, and reading it out of the
 * driver's source is easier than discovering it by booting a driver onto the wrong register block.
 *
 * The driver's side is UniXNU/drivers/Adreno740 at a9a2cbb43b89d672e2921e19721a6438b738b17f:
 * NativeAdrenoService.cpp advertisesAdreno() accepts a provider whose `compatible` block contains
 * the bytes "qcom,adreno" (line 105) and requires at least two reg windows; advertisesGmu() in
 * NativeAdrenoGmuService.cpp wants "qcom,adreno-gmu" (line 25), and start() binds the GMU adapter
 * only when that node publishes three or more windows.
 *
 * This board publishes, from its own applied device tree (the vendor node names and values, which
 * the port transcribed into UniXNU-sm8350-common/dts/sm8350.dtsi):
 *
 *   gpu@3d00000    compatible "qcom,kgsl-3d0"    seven windows   <- no "qcom,adreno" anywhere
 *   gmu@3d6a000    compatible "qcom,gpu-gmu"     two windows     <- no "qcom,adreno-gmu" either
 *   iommu@3da0000  "qcom,qsmmu-v500","qcom,adreno-smmu"  two windows
 *
 * So the a6xx names fail both needles, and that is the safe direction of failure. The unsafe
 * direction is the third row: "qcom,adreno" is a substring of "qcom,adreno-smmu", and the GPU SMMU
 * node has exactly the two windows the driver's count check asks for - so a substring match, on
 * this board, would bind the SMMU's global register block and then read 0x840 in it believing that
 * is RBBM_STATUS. Nothing faults: the window is 128 KiB. The element-wise matcher below is the
 * primitive an odin driver has to use instead.
 *
 * The window shapes differ as well, which matters because the a7xx layout is what the driver's
 * adapter was written against. Adreno 740's gmu node (from an applied SM8550-generation tree) is
 * "gmu" 0x3d6a000/0x35000, "rscc" 0x3d50000/0x10000, "gmu_pdc" 0xb280000/0x10000 - three windows.
 * Adreno 660 keeps RSCC on the GPU node (window index 2, 0x3de0000/0x10000) and gives the gmu node
 * only "kgsl_gmu_reg" and "kgsl_gmu_pdc_cfg" (0xb290000, not 0xb280000, and 0x34000 not 0x35000).
 * Copying the a7xx window list would hand the CM3 loader an unmapped RSCC and the wrong PDC.
 *
 * Marks: [V] verified against a complete read of the file named above, or of the pinned Adreno740
 * revision. [D] read from this unit's applied device tree, quoted in FACTS.md.
 */
#ifndef ODIN_GPU_BINDING_H
#define ODIN_GPU_BINDING_H

#include <stddef.h>
#include <stdint.h>

/* ---- the gpu node, in the order its reg property publishes it ------------------ */
enum ogb_gpu_window {
    OGB_GPU_REGS = 0,     /* [V] kgsl_3d0_reg_memory 0x3d00000/0x40000 - OGP_GPU_BASE */
    OGB_GPU_CX_DBGC,      /* [V] cx_dbgc 0x3d61000/0x800 */
    OGB_GPU_RSCC,         /* [V] rscc 0x3de0000/0x10000: RSCC is the GPU node's on a6xx */
    OGB_GPU_ISENSE,       /* [V] isense_cntl 0x3d8b000/0x2000 */
    OGB_GPU_QDSS,         /* [V] qdss_gfx 0x6900000/0x80000 - trace, not in the authored tree */
    OGB_GPU_RDPM_CX,      /* [V] rdpm_cx 0x634000/0x1000 - below 1 MiB, see the dtsi note */
    OGB_GPU_RDPM_MX,      /* [V] rdpm_mx 0x636000/0x1000 */
    OGB_GPU_WINDOW_COUNT
};

/* The four windows this port's own device tree exports; the last three are the vendor node's but
 * were left out on purpose, so a driver must not assume it will be handed seven. */
#define OGB_GPU_EXPORTED 4u

#define OGB_GPU_COMPAT "qcom,kgsl-3d0"          /* [V][D] */
#define OGB_GMU_COMPAT "qcom,gpu-gmu"           /* [V][D] */
#define OGB_SMMU_COMPAT "qcom,adreno-smmu"      /* [V] the authored tree's second element */

/* ---- the gmu node -------------------------------------------------------------- */
enum ogb_gmu_window {
    OGB_GMU_REGS = 0,     /* [V] kgsl_gmu_reg 0x3d6a000/0x34000 */
    OGB_GMU_PDC_CFG,      /* [V] kgsl_gmu_pdc_cfg 0xb290000/0x10000 */
    OGB_GMU_WINDOW_COUNT
};

#define OGB_GMU_IRQ_HFI 304u                    /* [V] interrupts = <0 304 4>, kgsl_hfi_irq */
#define OGB_GMU_IRQ_GMU 305u                    /* [V] interrupts = <0 305 4>, kgsl_gmu_irq */
#define OGB_GPU_IRQ 300u                        /* [V] interrupts = <0 300 4>, kgsl_3d0_irq */

/* ---- what the Adreno740 driver looks for --------------------------------------- */
#define OGB_A740_GPU_NEEDLE "qcom,adreno"             /* [V] advertisesAdreno, substring */
#define OGB_A740_GMU_NEEDLE "qcom,adreno-gmu"         /* [V] advertisesGmu, substring */
#define OGB_A740_GPU_MIN_WINDOWS 2u                  /* [V] start() refuses one or none */
#define OGB_A740_GMU_MIN_WINDOWS 3u                  /* [V] the five-window bind needs three */

/* The a7xx gmu node this port is being compared against, same accessor shape, so the difference is
 * a table rather than prose. From an applied SM8550-generation tree. */
enum ogb_a7xx_gmu_window { OGB_A7XX_GMU = 0, OGB_A7XX_RSCC, OGB_A7XX_PDC, OGB_A7XX_GMU_COUNT };

/* ---- matchers ------------------------------------------------------------------ */
/* A compatible property is a block of NUL-terminated strings. Test one element exactly. */
int ogb_compat_has(const char *blob, size_t length, const char *name);
/* What the catalog driver does: accept whenever the needle appears anywhere in the block. */
int ogb_substring(const char *blob, size_t length, const char *needle);

unsigned ogb_gpu_window_count(void);
const char *ogb_gpu_window_name(unsigned index);
uint64_t ogb_gpu_window_base(unsigned index);
uint32_t ogb_gpu_window_bytes(unsigned index);

unsigned ogb_gmu_window_count(void);
const char *ogb_gmu_window_name(unsigned index);
uint64_t ogb_gmu_window_base(unsigned index);
uint32_t ogb_gmu_window_bytes(unsigned index);

uint64_t ogb_a7xx_gmu_window_base(unsigned index);
uint32_t ogb_a7xx_gmu_window_bytes(unsigned index);

/* Whether this board's nodes satisfy the a7xx driver's own rules. Both are 0 today: the names do
 * not match, and neither window count reaches what the adapter binds. */
int ogb_a740_accepts_this_gpu(void);
int ogb_a740_accepts_this_gmu(void);
/* And the reason the matcher must be exact rather than a substring: 1 means the a7xx GPU needle
 * does match this board's SMMU compatible block, element-wise refused only by an exact matcher. */
int ogb_a740_needle_matches_smmu(void);

#endif /* ODIN_GPU_BINDING_H */
