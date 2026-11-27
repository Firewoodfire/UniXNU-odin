/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * The UFS clock-branch substitution table for odin (SM8350), stated register by register against
 * the SM8550 table the reference driver carries.
 *
 * ShengUfs@99d8bcd3's GccUfs.h is an SM8550 transcription and is the left column here. Its own
 * comment already warns that "an offset that is valid on one generation is not transferable", and
 * OdinUfsBoard.h records the reason: 0x77018 names the AXI branch on SM8550 and the AHB branch on
 * SM8350. Two branch-enable offsets collide that way, and a third SM8550 branch enable (0x77024,
 * AHB) is an SM8350 *RCG* register - gcc_ufs_phy_axi_rcg_clk - so the mistake is not only the wrong
 * branch but the wrong kind of register. That is why the port is a table and not a sed.
 *
 * The odin column comes from OdinClocks.h (OG_UFS_PHY_*), whose entries cite
 * Inkypen79/kernel_xiaomi_odin @ a8182d2e0fe29a8fbd78fae66a6b1818a5df205f - lahaina.dtsi and
 * gcc-lahaina.c - so each value has a source on both sides.
 *
 * Marks: [V] verified against a complete file read of the tree quoted above. [!] REQUIRED: not
 * obtained for SM8350, so the fork must not program it - the value is 0 and ub_gcc_ready() says no.
 */
#ifndef ODIN_UFS_GCC_H
#define ODIN_UFS_GCC_H

#include <stdint.h>
#include <string.h>

#include "OdinClocks.h"
#include "OdinUfsBoard.h"

/* Shared by both generations, so the driver's reads of these carry over unchanged. */
#define UG_GCC_BASE_SM8550 0x00100000ULL   /* [V] sheng GccUfs.h: clock-controller@100000 */
#define UG_GCC_BASE_SM8350 0x00100000ULL   /* [V] same node name in lahaina.dtsi */
#define UG_HOST_BASE       UB_HOST_BASE    /* [V] 0x01d84000 on both, 0x3000 on both */
#define UG_HOST_SIZE       UB_HOST_SIZE
#define UG_PHY_GDSC        OG_UFS_PHY_GDSC /* [V] 0x77004 on both, and both are BCR + 4 */

typedef struct {
    const char *branch;      /* the name the clock driver uses */
    uint32_t sm8550_enable;  /* sheng GccUfs.h, quoted */
    uint32_t sm8350_enable;  /* OdinClocks.h, 0 when not obtained */
    int required;            /* 1 = the bring-up path programs it, so a missing value blocks */
} UbGccBranch;

static const UbGccBranch kUbGccBranches[] = {
    /* name                 SM8550        SM8350                       needed at bring-up */
    { "axi",       0x77018u, OG_UFS_PHY_AXI_CFG,  1 },  /* collides with AHB below */
    { "ahb",       0x77024u, OG_UFS_PHY_AHB_CFG,  1 },  /* collides with AXI above */
    { "tx_symbol0",0x77028u, OG_UFS_PHY_TX_SYM_CFG, 1 },
    { "rx_symbol0",0x7702cu, OG_UFS_PHY_RX_SYM0_CFG, 1 },
    { "unipro_core", 0x77068u, OG_UFS_PHY_UNIPRO_CFG, 1 },
    { "ice_core",    0x77074u, OG_UFS_PHY_ICE_CFG, 1 },
    { "rx_symbol1",  0x770ccu, OG_UFS_PHY_RX_SYM1_CFG, 1 }, /* collides with aggre below */
    { "phy_aux",     0x770b0u, 0u, 0 },                     /* [!] no SM8350 value obtained */
    { "aggre_axi",   0x770e4u, OG_UFS_PHY_AGGRE_CFG, 1 },   /* collides with rx_symbol1 above */
};

#define UB_GCC_BRANCH_COUNT (sizeof kUbGccBranches / sizeof kUbGccBranches[0])

/* The two clocks the reference driver names that are not branches at all: the GDSCs. SM8550 has a
 * separate ufs_mem_phy power domain at 0x9e000; SM8350's clock driver has no such domain, so the
 * fork keeps the PHY domain and refuses the memory-PHY one rather than writing 0x9e000 blind. */
#define UG_PHY_GDSC_SM8550     0x77004u
#define UG_MEM_PHY_GDSC_SM8550 0x9e000u
#define UG_MEM_PHY_GDSC_SM8350 0u          /* [!] not present in gcc-lahaina.c's UFS family */

static inline uint32_t ub_gcc_enable(const char *branch)
{
    for (unsigned i = 0; i < UB_GCC_BRANCH_COUNT; ++i)
        if (strcmp(kUbGccBranches[i].branch, branch) == 0)
            return kUbGccBranches[i].sm8350_enable;
    return 0u;
}

/* Branches whose SM8550 enable offset is some *other* branch's SM8350 enable offset (0x77018 and
 * 0x770cc). A port that keeps an offset and changes only the base would program the wrong clock and
 * still read back a plausible value, because both registers are branch-enable words. */
static inline unsigned ub_gcc_collisions(void)
{
    unsigned hits = 0;
    for (unsigned i = 0; i < UB_GCC_BRANCH_COUNT; ++i)
        for (unsigned j = 0; j < UB_GCC_BRANCH_COUNT; ++j)
            if (kUbGccBranches[i].sm8550_enable && kUbGccBranches[j].sm8350_enable &&
                i != j && kUbGccBranches[i].sm8550_enable == kUbGccBranches[j].sm8350_enable)
                ++hits;
    return hits;
}

/* Every branch the bring-up path must program has an odin value, and the two windows the driver
 * maps are odin's own rather than sheng's. */
static inline int ub_gcc_ready(void)
{
    for (unsigned i = 0; i < UB_GCC_BRANCH_COUNT; ++i)
        if (kUbGccBranches[i].required && !kUbGccBranches[i].sm8350_enable)
            return 0;
    return UG_GCC_BASE_SM8350 == UG_GCC_BASE_SM8550 && UB_PHY_BASE != 0x01d80000ULL &&
           UB_STREAM != 0x60u;
}

/* Branches with no SM8350 value at all. Not a failure - phy_aux is not on the bring-up path - but
 * the fork must not assume it, so the count belongs in the record next to the memory-PHY domain. */
static inline unsigned ub_gcc_unobtained(void)
{
    unsigned missing = 0;
    for (unsigned i = 0; i < UB_GCC_BRANCH_COUNT; ++i)
        if (!kUbGccBranches[i].sm8350_enable)
            ++missing;
    return missing;
}

#endif /* ODIN_UFS_GCC_H */
