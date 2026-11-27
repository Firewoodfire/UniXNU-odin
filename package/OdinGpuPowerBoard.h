/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * odin (SM8350 / Adreno 660) GPU power and clock observation: the board's register facts plus a
 * staged, gated, read-only sequence.
 *
 * Why staged, and why read-only. The GPU register window, the GPU SMMU and GPUCC sit behind
 * clocks and power domains this kernel has no driver for. Reading a block whose clock or rail is
 * off does not fail - it can hang the bus and reset the machine. So each stage runs only when the
 * previous one showed its prerequisite on, and the whole module can be run once on the first
 * hardware boot to photograph the chain without writing anything.
 *
 * The pattern is not invented here: it follows the SM8550 port's `package/GpuPowerBoard.h`
 * (UniXNU-sheng, same repository family), including its stage states and its "skip with a reason"
 * rule. What differs is every offset, because the generations differ - and the differences are the
 * point of writing this file at all:
 *
 *   gpu_cc_ahb          SM8550 0x911c  vs SM8350 0x1078   (relative to GPUCC 0x3d90000)
 *   gpu_cc_cx_gmu       SM8550 0x913c  vs SM8350 0x1098
 *   hlos1_vote_gpu_smmu SM8550 0x7000  vs SM8350 0x5000
 *   cx / gx GDSC        SM8550 0x9108, 0x905c in its clock driver
 *                       vs SM8350 0x106c, 0x100c - and on SM8350 the domains are not in the clock
 *                       driver at all: gpucc-lahaina.c declares no struct gdsc, the power domains
 *                       are `qcom,gdsc` nodes in the device tree (dts/sm8350.dtsi), which is why
 *                       the absolute addresses 0x3d9106c and 0x3d9100c appear there instead.
 *   GCC gpu_ahb         0x71004 on both generations, so that one branch does carry over.
 *
 * Sources, all at a8182d2e0fe29a8fbd78fae66a6b1818a5df205f: drivers/clk/qcom/gpucc-lahaina.c
 * (682 lines; the enable_reg values above), drivers/gpu/msm/a6xx_reg.h:139-140 (RBBM_STATUS dword
 * 0x210, RBBM_STATUS3 0x213), arch/arm64/boot/dts/vendor/qcom/lahaina.dtsi (GPUCC, kgsl_smmu and
 * the GDSC nodes) and the Adreno SMMU stream id from its `iommus = <&kgsl_smmu 0x5 0x400>`.
 *
 * The vote page is mapped, because it was verified rather than assumed: gcc-lahaina.c:2248-2270
 * votes gcc_gpu_gpll0_clk_src at enable_reg 0x52000 mask BIT(15) and gcc_gpu_gpll0_div_clk_src at
 * BIT(16) - the same word and the same bits the SM8550 port uses. An unverified bit would have
 * stayed unread, since a bit decoded through the wrong mask looks identical to one decoded through
 * the right one.
 */
#ifndef ODIN_GPU_POWER_BOARD_H
#define ODIN_GPU_POWER_BOARD_H

#include <stdint.h>

/* ---- windows ------------------------------------------------------------------ */
#define OGP_GCC_BASE 0x00100000ULL       /* [V] lahaina.dtsi qcom,gcc@100000 */
#define OGP_GPUCC_BASE 0x03d90000ULL     /* [V] gpucc-lahaina.c / lahaina.dtsi, size 0xa000 */
#define OGP_GPUCC_SIZE 0x0000a000u
#define OGP_SMMU_BASE 0x03da0000ULL      /* [V] kgsl-smmu@3da0000 */
#define OGP_SMMU_GR0_SIZE 0x00001000u    /* global space 0 only: the SMR and S2CR arrays live there */
#define OGP_GPU_BASE 0x03d00000ULL       /* [V] gfx node first tuple, 0x3d00000/0x40000 */
#define OGP_GPU_WINDOW 0x00001000u       /* one page covers RBBM_STATUS and STATUS3 */
#define OGP_GCC_GPU_PAGE 0x00071000ULL   /* [V] the GPU branch page inside GCC, mapped separately */
#define OGP_GCC_VOTE_PAGE 0x00052000ULL  /* [V] the shared vote page, GCC + 0x52000 = 0x152000, where the GPU
                                          * source clocks are voted: gcc_gpu_gpll0_clk_src is
                                          * enable_reg 0x52000 mask BIT(15) and
                                          * gcc_gpu_gpll0_div_clk_src BIT(16) (gcc-lahaina.c:2248-2270).
                                          * Same word and same bits as the SM8550 port uses, which is
                                          * why this page is mapped here rather than left unread. */
#define OGP_GCC_PAGE_SIZE 0x00001000u

enum ogp_window { OGP_W_GCC = 0, OGP_W_GCC_VOTE, OGP_W_GPUCC, OGP_W_SMMU, OGP_W_GPU, OGP_WINDOW_COUNT };

/* ---- GPUCC registers, relative to OGP_GPUCC_BASE ------------------------------ */
#define OGP_CC_AHB 0x1078u               /* [V] gpucc-lahaina.c:261-268 gpu_cc_ahb_clk */
#define OGP_CC_CX_GMU 0x1098u            /* [V] :323-330 gpu_cc_cx_gmu_clk */
#define OGP_CC_GX_GMU 0x1064u            /* [V] :433-440 gpu_cc_gx_gmu_clk */
#define OGP_CC_SMMU_VOTE 0x5000u         /* [V] :477-484 gpu_cc_hlos1_vote_gpu_smmu_clk */
#define OGP_CC_CX_GDSCR 0x106cu          /* [V] dts qcom,gdsc at 0x3d9106c */
#define OGP_CC_GX_GDSCR 0x100cu          /* [V] dts qcom,gdsc at 0x3d9100c */
#define OGP_CC_CX_GDS_HW_CTRL 0x1540u    /* [V] dts gpu_cc_cx_gdsc hw-ctrl 0x3d91540 */
#define OGP_CC_GX_SW_RESET 0x1008u       /* [V] dts gpu_cc_gx_gdsc sw-reset 0x3d91008 */
#define OGP_CC_GX_DOMAIN_ADDR 0x158cu    /* [V] dts gpu_cc_gx_gdsc domain-addr 0x3d9158c */
#define OGP_GDSC_PWR_ON (1u << 31)       /* [V] gdsc.c PWR_ON_MASK; also OdinClocks' og_gdscr_is_on */
#define OGP_GDSC_SW_COLLAPSE (1u << 0)
#define OGP_CBCR_ENABLE (1u << 0)        /* [V] clk-branch.c BRANCH_ENABLE_MASK */
#define OGP_CBCR_CLK_OFF (1u << 31)      /* [V] BRANCH_CLK_OFF; a running branch reads 0 here */

/* ---- GCC --------------------------------------------------------------------- */
#define OGP_GCC_GPU_CFG_AHB 0x0004u      /* [V] gcc-lahaina.c:2232-2241, 0x71004 */
#define OGP_GCC_GPU_MEMNOC 0x000cu       /* [V] :2295-2304 at GCC+0x7100c; SM8550 puts this branch at 0x71010 */
#define OGP_GCC_GPU_SNOC_DVM 0x0018u     /* [V] :2311-2318 at GCC+0x71018, the same offset SM8550 uses */
#define OGP_VOTE_GPU_GPLL0 (1u << 15)    /* [V] :2251 */
#define OGP_VOTE_GPU_GPLL0_DIV (1u << 16) /* [V] :2268 */

/* ---- Adreno registers, byte offsets in the GPU window ------------------------ */
#define OGP_RBBM_STATUS 0x840u           /* [V] a6xx_reg.h:139, dword 0x210 times four */
#define OGP_RBBM_STATUS3 0x84cu          /* [V] :140, dword 0x213 */

/* ---- the Adreno SMMU's own facts --------------------------------------------- */
#define OGP_SMMU_ID0 0x20u               /* [V] ARM SMMUv2 GR0, same offsets OdinUfsSmmu uses */
#define OGP_SMMU_ID1 0x24u
#define OGP_SMMU_ID2 0x28u
#define OGP_SMMU_GFSR 0x48u
#define OGP_SMMU_SMR(n) (0x800u + 4u * (n))
#define OGP_SMMU_S2CR(n) (0xc00u + 4u * (n))
#define OGP_SMMU_SMR_SCAN 128u           /* the addressable groups inside global space 0 */
#define OGP_GFX_STREAM 0x5u              /* [V] iommus = <&kgsl_smmu 0x5 0x400> */

/* ---- stages ------------------------------------------------------------------ */
enum ogp_stage {
    OGP_S_AHB = 0,        /* the GCC AHB branch that gets the GPU register space reachable */
    OGP_S_CX,             /* CX power domain, then its GMU and SMMU-vote branches */
    OGP_S_GX,             /* GX power domain, then its GMU branch */
    OGP_S_GPU,            /* RBBM_STATUS, only with GX up */
    OGP_S_SMMU,           /* identity, fault status and the gfx stream's mapping */
    OGP_STAGE_COUNT
};

enum ogp_state {
    OGP_NOT_RUN = 0,
    OGP_DONE = 1,
    OGP_SKIPPED_PREREQ = 2,   /* a prerequisite was off, so the window was not touched */
    OGP_NOMAP = 3             /* the caller could not provide the window */
};

struct ogp_io {
    void *cookie;
    /* Read one dword of one window at a window-relative byte offset. Non-zero means the read
     * failed or the window is unavailable; a failed prerequisite read skips the stage. */
    int (*read32)(void *cookie, enum ogp_window window, uint32_t offset, uint32_t *out);
};

struct ogp_stage_result {
    enum ogp_state state;
    uint32_t value;          /* the register that decided the stage */
    int present;             /* for a domain: reads as powered even if the branch check failed */
    uint32_t extra;          /* STATUS3, the GMU branch, or the matched S2CR, per stage */
    unsigned smr_index;      /* SMMU stage: the group that matched the gfx stream */
    uint32_t smr, s2cr;
};

struct ogp_report {
    struct ogp_stage_result stage[OGP_STAGE_COUNT];
    unsigned reads[OGP_WINDOW_COUNT];
    uint32_t smmu_id0, smmu_id1, smmu_id2, gfsr;
    uint32_t vote_word;          /* GCC + 0x52000, read raw for the record */
    int source_voted;            /* both GPU source bits set in that word */
    int gpu_is_up, smmu_is_up;   /* what the first boot should confirm, for the record */
};

/* Pure decoders, so the hardware-gating nuance can be asserted without hardware. */
int ogp_branch_on(uint32_t cbcr);
int ogp_gdsc_on(uint32_t gdscr);
/* A vote word is not a branch register: it holds one bit per requestor and has no halt bit, so
 * the only question is whether the bit is set. */
int ogp_vote_on(uint32_t vote_word, uint32_t bit);

void ogp_run(struct ogp_io io, struct ogp_report *out);

const char *ogp_window_name(enum ogp_window w);
uint64_t ogp_window_base(enum ogp_window w);
uint32_t ogp_window_size(enum ogp_window w);

#endif /* ODIN_GPU_POWER_BOARD_H */
