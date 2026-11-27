/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host tests for OdinGpuPowerBoard.c. The property that matters most is the negative one: a
 * window whose prerequisite is off must never be read, because on this hardware a read of a
 * powered-down block can reset the machine instead of failing.
 *   cc -std=c11 -Wall -Wextra -Werror -I . -o /tmp/gpub-tests OdinGpuPowerBoard.c OdinGpuPowerBoardTests.c
 */
#include <stdio.h>
#include <string.h>

#include "OdinGpuPowerBoard.h"

#define CAVES 0x80000000u            /* a powered-on GDSC reads PWR_ON */
#define BR_ON 0x00000001u
#define BR_GATED 0x80000001u         /* enabled request, hardware-stopped: the measured nuance */

static struct {
    uint32_t gcc[OGP_GCC_GPU_SNOC_DVM / 4 + 1], vote[1];
    uint32_t gpucc[0x5004 / 4 + 1], smmu[0xc00 / 4 + 8 * 129];
    uint32_t gpu[OGP_RBBM_STATUS3 / 4 + 1];
    int fail_window[OGP_WINDOW_COUNT];
    unsigned reads[OGP_WINDOW_COUNT];
} m;

static int failures;
static void check(int c, const char *what) { if (!c) { printf("FAIL: %s\n", what); failures++; } }

static void reset(void)
{
    memset(&m, 0, sizeof m);
}

static uint32_t *slot(enum ogp_window w, uint32_t off)
{
    switch (w) {
        case OGP_W_GCC:  return &m.gcc[off / 4];
        case OGP_W_GCC_VOTE: return &m.vote[off / 4];
        case OGP_W_GPUCC: return &m.gpucc[off / 4];
        case OGP_W_SMMU: return &m.smmu[off / 4];
        default: return &m.gpu[off / 4];
    }
}

static int read32(void *cookie, enum ogp_window w, uint32_t off, uint32_t *out)
{
    (void)cookie;
    m.reads[w]++;
    if (m.fail_window[w]) return 1;
    *out = *slot(w, off);
    return 0;
}

static struct ogp_io io_of(void)
{
    struct ogp_io io = { NULL, read32 };
    return io;
}

static void power_all(void)
{
    m.gcc[OGP_GCC_GPU_CFG_AHB / 4] = BR_ON;
    m.gcc[OGP_GCC_GPU_MEMNOC / 4] = BR_ON;
    m.gcc[OGP_GCC_GPU_SNOC_DVM / 4] = BR_ON;
    m.vote[0] = OGP_VOTE_GPU_GPLL0 | OGP_VOTE_GPU_GPLL0_DIV;
    m.gpucc[OGP_CC_CX_GDSCR / 4] = CAVES;
    m.gpucc[OGP_CC_GX_GDSCR / 4] = CAVES;
    m.gpucc[OGP_CC_CX_GMU / 4] = BR_ON;
    m.gpucc[OGP_CC_GX_GMU / 4] = BR_ON;
    m.gpucc[OGP_CC_SMMU_VOTE / 4] = BR_ON;
    m.gpu[OGP_RBBM_STATUS / 4] = 0x1234u;
    m.gpu[OGP_RBBM_STATUS3 / 4] = 0x5678u;
    m.smmu[OGP_SMMU_ID0 / 4] = (1u << 26) | 96u;
    m.smmu[OGP_SMMU_ID1 / 4] = 32u | (2u << 28);
    m.smmu[OGP_SMMU_ID2 / 4] = 0x5111u;
    m.smmu[OGP_SMMU_GFSR / 4] = 0u;
}

static void run(struct ogp_report *r)
{
    struct ogp_io io = io_of();
    memset(r, 0, sizeof *r);
    ogp_run(io, r);
}

int main(void)
{
    struct ogp_report r;

    /* ---- pure decoders and the window table ---------------------------------- */
    check(ogp_branch_on(BR_ON) && !ogp_branch_on(0u) && !ogp_branch_on(BR_GATED),
          "an enabled but hardware-stopped branch is not considered running");
    check(!ogp_branch_on(0x80000000u), "a halted branch with no request is off");
    check(ogp_gdsc_on(CAVES) && !ogp_gdsc_on(OGP_GDSC_SW_COLLAPSE) && !ogp_gdsc_on(0u),
          "only PWR_ON means powered");
    check(ogp_vote_on(OGP_VOTE_GPU_GPLL0, OGP_VOTE_GPU_GPLL0) &&
          !ogp_vote_on(OGP_VOTE_GPU_GPLL0, OGP_VOTE_GPU_GPLL0_DIV),
          "a vote word is decoded by bit, with no halt bit involved");
    check(OGP_VOTE_GPU_GPLL0 == (1u << 15) && OGP_VOTE_GPU_GPLL0_DIV == (1u << 16) &&
          ogp_window_base(OGP_W_GCC_VOTE) == 0x00152000ULL,
          "the GPU source votes are word 0x52000 bits 15 and 16, the same placement SM8550 uses");
    check(OGP_GCC_GPU_MEMNOC == 0x000cu && OGP_GCC_GPU_SNOC_DVM == 0x0018u,
          "while the memnoc branch moved between generations, 0x7100c against SM8550's 0x71010");
    check(ogp_window_base(OGP_W_GCC) == 0x00171000ULL,
          "the GPU branch page of GCC is at 0x171000, the same placement the SM8550 port uses");
    check(ogp_window_base(OGP_W_GPUCC) == 0x03d90000ULL && ogp_window_size(OGP_W_GPUCC) == 0xa000u,
          "GPUCC window");
    check(ogp_window_base(OGP_W_SMMU) == 0x03da0000ULL && ogp_window_size(OGP_W_SMMU) == 0x1000u,
          "the SMMU stage is limited to global space 0, which is where the SMR arrays are");
    check(ogp_window_base(OGP_W_GPU) == 0x03d00000ULL && ogp_window_size(OGP_W_GPU) == 0x1000u,
          "one page of the graphics block is enough for the status registers");
    check(OGP_RBBM_STATUS == 0x840u && OGP_RBBM_STATUS3 == 0x84cu,
          "the dword offsets from a6xx_reg.h are scaled by four");
    check(OGP_CC_CX_GDSCR == 0x106cu && OGP_CC_GX_GDSCR == 0x100cu && OGP_CC_AHB == 0x1078u &&
          OGP_CC_CX_GMU == 0x1098u && OGP_CC_GX_GMU == 0x1064u && OGP_CC_SMMU_VOTE == 0x5000u,
          "the SM8350 GPUCC offsets, not the SM8550 ones");

    /* ---- 1. nothing powered: only the GCC page is touched ------------------- */
    reset();
    run(&r);
    check(r.stage[OGP_S_AHB].state == OGP_DONE && r.stage[OGP_S_AHB].present == 0,
          "the AHB branch reads off");
    check(r.reads[OGP_W_GCC] == 3u && r.reads[OGP_W_GCC_VOTE] == 1u,
          "the branch page and the vote page are read, and nothing else");
    check(r.reads[OGP_W_GPUCC] == 0u && r.reads[OGP_W_GPU] == 0u && r.reads[OGP_W_SMMU] == 0u,
          "no dependent window was touched while the branch was off");
    check(r.source_voted == 0 && r.vote_word == 0u, "with no vote recorded on a dead source");
    for (unsigned i = OGP_S_CX; i < OGP_STAGE_COUNT; i++)
        check(r.stage[i].state == OGP_SKIPPED_PREREQ, "and every later stage says why");

    /* ---- 2. hardware-gated is still not running ----------------------------- */
    reset();
    m.gcc[OGP_GCC_GPU_CFG_AHB / 4] = BR_GATED;
    run(&r);
    check(r.reads[OGP_W_GPUCC] == 0u && r.stage[OGP_S_CX].state == OGP_SKIPPED_PREREQ,
          "an enabled-but-halted branch does not open the chain");

    /* ---- 3. CX up, GX down: the GPU block stays unread ---------------------- */
    reset();
    power_all();
    m.gpucc[OGP_CC_GX_GDSCR / 4] = OGP_GDSC_SW_COLLAPSE;
    run(&r);
    check(r.stage[OGP_S_AHB].state == OGP_DONE && r.stage[OGP_S_CX].state == OGP_DONE &&
          r.stage[OGP_S_CX].present == 1, "AHB and CX complete");
    check(r.stage[OGP_S_CX].extra == BR_ON && r.stage[OGP_S_CX].s2cr == BR_ON,
          "the GMU and SMMU-vote branches were read");
    check(r.stage[OGP_S_GX].state == OGP_DONE && r.stage[OGP_S_GX].present == 0,
          "GX reports itself collapsed");
    check(r.reads[OGP_W_GPU] == 0u, "and the graphics window is never read");
    check(r.stage[OGP_S_GPU].state == OGP_SKIPPED_PREREQ, "with the reason recorded");
    check(r.stage[OGP_S_SMMU].state == OGP_DONE && r.smmu_id0 != 0u,
          "the SMMU needs CX, not GX, so it is still observed");

    /* ---- 4. everything powered --------------------------------------------- */
    reset();
    power_all();
    m.smmu[OGP_SMMU_SMR(2) / 4] = 0x80000000u | 0x07u;   /* another stream, must not match */
    m.smmu[OGP_SMMU_S2CR(2) / 4] = 0x99u;
    m.smmu[OGP_SMMU_SMR(3) / 4] = 0x80000000u | OGP_GFX_STREAM;
    m.smmu[OGP_SMMU_S2CR(3) / 4] = 0x10002u;
    run(&r);
    check(r.stage[OGP_S_GPU].state == OGP_DONE && r.stage[OGP_S_GPU].value == 0x1234u &&
          r.stage[OGP_S_GPU].extra == 0x5678u, "the status registers are read once GX is up");
    check(r.gpu_is_up == 1, "and the stage records that the block answered");
    check(r.stage[OGP_S_SMMU].state == OGP_DONE && r.stage[OGP_S_SMMU].smr_index == 3u,
          "the gfx stream is found at group 3, not at the earlier match for another stream");
    check(r.stage[OGP_S_SMMU].s2cr == 0x10002u, "and its stream-to-context register is reported");
    check(r.smmu_id2 == 0x5111u && r.gfsr == 0u, "identity and last-fault are captured");
    check(r.reads[OGP_W_GPU] == 2u, "the graphics window is read exactly twice");

    /* ---- 5. no match at all is not an error --------------------------------- */
    reset();
    power_all();
    run(&r);
    check(r.stage[OGP_S_SMMU].state == OGP_DONE && r.stage[OGP_S_SMMU].smr_index == 0xffffffffu &&
          r.smmu_is_up == 0, "an unmapped gfx stream is reported as unmapped, not as success");

    /* ---- 6. a window that cannot be read ends the chain --------------------- */
    reset();
    power_all();
    m.fail_window[OGP_W_GCC] = 1;
    run(&r);
    check(r.stage[OGP_S_AHB].state == OGP_NOMAP, "a failed prerequisite read is NOMAP");
    check(r.reads[OGP_W_GPUCC] == 0u && r.stage[OGP_S_SMMU].state == OGP_SKIPPED_PREREQ,
          "and nothing downstream is attempted");

    reset();
    power_all();
    m.fail_window[OGP_W_GPU] = 1;
    run(&r);
    check(r.stage[OGP_S_GPU].state == OGP_NOMAP && r.gpu_is_up == 0,
          "a GPU window that fails is recorded as unavailable, not as idle");
    check(r.stage[OGP_S_SMMU].state == OGP_DONE, "and the SMMU stage still runs on its own prerequisite");

    /* ---- 7. offsets past a window's end are refused ------------------------- */
    reset();
    power_all();
    check(ogp_window_size(OGP_W_SMMU) == 0x1000u && OGP_SMMU_SMR(OGP_SMMU_SMR_SCAN - 1) < 0x1000u,
          "the last scanned stream group is inside global space 0");
    check(OGP_SMMU_S2CR(OGP_SMMU_SMR_SCAN - 1) + 4u <= 0x1000u, "and its context register too");

    if (failures) { printf("gpu-power-board: %d checks failed\n", failures); return 1; }
    printf("gpu-power-board: all checks passed\n");
    return 0;
}
