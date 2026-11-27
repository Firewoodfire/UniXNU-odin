/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "OdinGpuPowerBoard.h"

#include <stddef.h>

int ogp_branch_on(uint32_t cbcr)
{
    /* [V] clk-branch.c: the enable bit is the software request and BIT(31) says the hardware
     * stopped the clock. A branch can legitimately read both - hardware gating wakes it on access
     * - so this reports "on" only for a branch that is enabled and not halted, and the stage that
     * depends on it says so rather than guessing. */
    return (cbcr & OGP_CBCR_ENABLE) && !(cbcr & OGP_CBCR_CLK_OFF);
}

int ogp_gdsc_on(uint32_t gdscr)
{
    return (gdscr & OGP_GDSC_PWR_ON) != 0;      /* [V] gdsc.c PWR_ON_MASK */
}

int ogp_vote_on(uint32_t vote_word, uint32_t bit)
{
    return (vote_word & bit) != 0;
}

static const struct {
    const char *name;
    uint64_t base;
    uint32_t size;
} windows[OGP_WINDOW_COUNT] = {
    { "gcc-gpu-page", OGP_GCC_BASE + OGP_GCC_GPU_PAGE, OGP_GCC_PAGE_SIZE },
    { "gcc-vote-page", OGP_GCC_BASE + OGP_GCC_VOTE_PAGE, OGP_GCC_PAGE_SIZE },
    { "gpucc", OGP_GPUCC_BASE, OGP_GPUCC_SIZE },
    { "kgsl-smmu", OGP_SMMU_BASE, OGP_SMMU_GR0_SIZE },
    { "gfx", OGP_GPU_BASE, OGP_GPU_WINDOW },
};

const char *ogp_window_name(enum ogp_window w)
{
    return (unsigned)w < OGP_WINDOW_COUNT ? windows[w].name : "?";
}

uint64_t ogp_window_base(enum ogp_window w)
{
    return (unsigned)w < OGP_WINDOW_COUNT ? windows[w].base : 0;
}

uint32_t ogp_window_size(enum ogp_window w)
{
    return (unsigned)w < OGP_WINDOW_COUNT ? windows[w].size : 0;
}

static int rd(struct ogp_io io, struct ogp_report *r, enum ogp_window w, uint32_t off, uint32_t *out)
{
    if (w == OGP_W_GPUCC && off >= OGP_GPUCC_SIZE) return 1;
    if (w == OGP_W_SMMU && off >= OGP_SMMU_GR0_SIZE) return 1;
    if (w == OGP_W_GPU && off >= OGP_GPU_WINDOW) return 1;
    if (io.read32 == NULL) return 1;
    r->reads[w]++;
    return io.read32(io.cookie, w, off, out) != 0;
}

static void skipped(struct ogp_report *r, unsigned stage)
{
    r->stage[stage].state = OGP_SKIPPED_PREREQ;
}

void ogp_run(struct ogp_io io, struct ogp_report *r)
{
    uint32_t ahb = 0, cx = 0, gx = 0, v;
    int ahb_on, cx_on, gx_on;

    for (unsigned i = 0; i < OGP_STAGE_COUNT; i++) {
        r->stage[i].state = OGP_NOT_RUN;
        r->stage[i].smr_index = 0xffffffffu;
    }

    /* 1. the GCC branch that makes the graphics register space reachable at all. */
    if (rd(io, r, OGP_W_GCC, OGP_GCC_GPU_CFG_AHB, &ahb)) {
        r->stage[OGP_S_AHB].state = OGP_NOMAP;
        for (unsigned i = OGP_S_CX; i < OGP_STAGE_COUNT; i++) skipped(r, i);
        return;
    }
    r->stage[OGP_S_AHB].state = OGP_DONE;
    r->stage[OGP_S_AHB].value = ahb;
    ahb_on = ogp_branch_on(ahb);
    r->stage[OGP_S_AHB].present = ahb_on;
    /* The source-clock votes and the two noc branches share this page's meaning: they are read
     * whatever the branch says, because a missing vote is the finding, not a reason to stop. */
    if (!rd(io, r, OGP_W_GCC, OGP_GCC_GPU_MEMNOC, &v)) r->stage[OGP_S_AHB].s2cr = v;
    if (!rd(io, r, OGP_W_GCC, OGP_GCC_GPU_SNOC_DVM, &v)) r->stage[OGP_S_AHB].extra = v;
    if (!rd(io, r, OGP_W_GCC_VOTE, 0u, &r->vote_word)) {
        r->source_voted = ogp_vote_on(r->vote_word, OGP_VOTE_GPU_GPLL0) &&
                          ogp_vote_on(r->vote_word, OGP_VOTE_GPU_GPLL0_DIV);
    }
    if (!ahb_on) {
        for (unsigned i = OGP_S_CX; i < OGP_STAGE_COUNT; i++) skipped(r, i);
        return;
    }

    /* 2. the CX domain, then the two GPUCC branches that keep it and the SMMU path alive. */
    if (rd(io, r, OGP_W_GPUCC, OGP_CC_CX_GDSCR, &cx)) {
        r->stage[OGP_S_CX].state = OGP_NOMAP;
        for (unsigned i = OGP_S_GX; i < OGP_STAGE_COUNT; i++) skipped(r, i);
        return;
    }
    r->stage[OGP_S_CX].state = OGP_DONE;
    r->stage[OGP_S_CX].value = cx;
    cx_on = ogp_gdsc_on(cx);
    r->stage[OGP_S_CX].present = cx_on;
    /* Per-stage fields carry what that stage learns: value is the register that decided it, extra
     * the GMU branch, s2cr the SMMU-vote branch. */
    if (cx_on && !rd(io, r, OGP_W_GPUCC, OGP_CC_CX_GMU, &v)) r->stage[OGP_S_CX].extra = v;
    if (cx_on && !rd(io, r, OGP_W_GPUCC, OGP_CC_SMMU_VOTE, &v)) r->stage[OGP_S_CX].s2cr = v;

    /* 3. GX: without it the GPU block is unclocked, and reading it is what resets the machine. */
    if (!cx_on) {
        for (unsigned i = OGP_S_GX; i < OGP_STAGE_COUNT; i++) skipped(r, i);
        return;
    }
    if (rd(io, r, OGP_W_GPUCC, OGP_CC_GX_GDSCR, &gx)) {
        r->stage[OGP_S_GX].state = OGP_NOMAP;
        skipped(r, OGP_S_GPU);
        skipped(r, OGP_S_SMMU);
        return;
    }
    r->stage[OGP_S_GX].state = OGP_DONE;
    r->stage[OGP_S_GX].value = gx;
    gx_on = ogp_gdsc_on(gx);
    r->stage[OGP_S_GX].present = gx_on;
    if (gx_on && !rd(io, r, OGP_W_GPUCC, OGP_CC_GX_GMU, &v)) r->stage[OGP_S_GX].extra = v;

    /* 4. the GPU block itself, one page. */
    if (!gx_on) {
        skipped(r, OGP_S_GPU);
    } else if (rd(io, r, OGP_W_GPU, OGP_RBBM_STATUS, &v)) {
        r->stage[OGP_S_GPU].state = OGP_NOMAP;
    } else {
        r->stage[OGP_S_GPU].state = OGP_DONE;
        r->stage[OGP_S_GPU].value = v;
        r->gpu_is_up = 1;
        if (!rd(io, r, OGP_W_GPU, OGP_RBBM_STATUS3, &v)) r->stage[OGP_S_GPU].extra = v;
    }

    /* 5. the Adreno SMMU: identity, last fault, and where the gfx stream is mapped. Read-only by
     * design - the takeover itself belongs with the planner in OdinUfsSmmu.c, which refuses
     * anything it cannot prove. */
    if (!cx_on) {
        skipped(r, OGP_S_SMMU);
        return;
    }
    if (rd(io, r, OGP_W_SMMU, OGP_SMMU_ID0, &v)) {
        r->stage[OGP_S_SMMU].state = OGP_NOMAP;
        return;
    }
    r->stage[OGP_S_SMMU].state = OGP_DONE;
    r->stage[OGP_S_SMMU].value = v;
    r->smmu_id0 = v;
    if (!rd(io, r, OGP_W_SMMU, OGP_SMMU_ID1, &r->smmu_id1)) { /* counted below */ }
    if (!rd(io, r, OGP_W_SMMU, OGP_SMMU_ID2, &r->smmu_id2)) { /* counted below */ }
    if (!rd(io, r, OGP_W_SMMU, OGP_SMMU_GFSR, &r->gfsr)) { /* counted below */ }
    r->stage[OGP_S_SMMU].present = (v & (1u << 26)) != 0;      /* [V] SMMU_IDR0.TSU: stage 1 present */
    for (unsigned i = 0; i < OGP_SMMU_SMR_SCAN; i++) {
        uint32_t smr;
        if (rd(io, r, OGP_W_SMMU, OGP_SMMU_SMR(i), &smr)) break;
        if (!(smr & 0x80000000u)) continue;
        uint32_t mask = (smr >> 16) & 0x7fffu;
        if (((smr ^ OGP_GFX_STREAM) & 0xffffu & ~mask) != 0) continue;
        r->stage[OGP_S_SMMU].smr_index = i;
        r->stage[OGP_S_SMMU].smr = smr;
        (void)rd(io, r, OGP_W_SMMU, OGP_SMMU_S2CR(i), &r->stage[OGP_S_SMMU].s2cr);
        r->stage[OGP_S_SMMU].extra = 1u;
        r->smmu_is_up = 1;
        break;
    }
}
