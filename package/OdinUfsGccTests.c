// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for the UFS clock-branch substitution table: the arithmetic that answers "is odin's
// GCC the same map with a different base, or a different map?".
//   cc -std=c11 -Wall -Wextra -Werror -include stdio.h -include string.h -I package -o /tmp/ufs-gcc-tests package/OdinUfsGccTests.c
#include <stdio.h>
#include <string.h>
#include "OdinUfsGcc.h"

static int failures = 0;
static void check(int condition, const char *what) {
    if (!condition) { printf("FAIL: %s\n", what); failures++; }
}

int main(void) {
    /* The two windows the driver maps, checked as identities rather than as numbers copied twice:
     * the host controller is the same IP block on both generations, the PHY is not. */
    check(UG_HOST_BASE == 0x01d84000ULL && UG_HOST_SIZE == 0x3000ULL,
          "the UFS host window is identical on SM8350 and SM8550");
    check(UB_PHY_BASE == 0x01d87000ULL && UB_PHY_SIZE == 0x00000e10ULL,
          "odin's PHY window is its own, not sheng's 0x01d80000/0x2000");
    check(UG_GCC_BASE_SM8350 == UG_GCC_BASE_SM8550, "the GCC base carries over");
    check(UG_PHY_GDSC == UG_PHY_GDSC_SM8550 && UG_PHY_GDSC == 0x77004u,
          "the PHY power domain is the same register on both");

    /* The collisions are the point of the table. Each of these offsets means one branch on SM8550
     * and a different one on SM8350, so a port that shifts the base and keeps the offsets programs
     * the wrong clock - and a readback of the wrong clock still looks enabled. */
    check(ub_gcc_collisions() == 2u, "two SM8550 branch enables are other branches' SM8350 enables");
    check(OG_UFS_PHY_AXI_RCG == 0x77024u,
          "sheng's AHB enable offset is odin's AXI RCG register, a different kind of block");
    check(ub_gcc_enable("axi") == 0x77010u && ub_gcc_enable("ahb") == 0x77018u,
          "0x77018 is AHB on odin and AXI on sheng");
    check(ub_gcc_enable("rx_symbol1") == 0x770b8u && ub_gcc_enable("aggre_axi") == 0x770ccu,
          "0x770cc is aggre AXI on odin and RX symbol 1 on sheng");
    check(ub_gcc_enable("unipro_core") == 0x7705cu && ub_gcc_enable("ice_core") == 0x77064u,
          "unipro and ICE land where sheng has nothing");

    /* The rest of the family, one assert per branch so a wrong citation names itself. */
    check(ub_gcc_enable("tx_symbol0") == 0x7701cu, "tx_symbol0 enable");
    check(ub_gcc_enable("rx_symbol0") == 0x77020u, "rx_symbol0 enable");
    check(ub_gcc_enable("phy_aux") == 0u, "phy_aux has no SM8350 value obtained");
    check(ub_gcc_enable("no_such_branch") == 0u, "an unknown branch name yields no register");

    /* Nothing on the bring-up path is unobtained, but the gaps are counted rather than hidden:
     * phy_aux among the branches, and the SM8550 ufs_mem_phy GDSC that SM8350 does not have. */
    check(ub_gcc_ready() == 1, "every branch bring-up programs has an odin value");
    check(ub_gcc_unobtained() == 1u, "exactly one branch is unobtained");
    check(UG_MEM_PHY_GDSC_SM8550 == 0x9e000u && UG_MEM_PHY_GDSC_SM8350 == 0u,
          "the memory-PHY domain is refused rather than written blind");

    /* The stream id is the other half of the divergence list, asserted here because the fork reads
     * both from one header: 0x60 is sheng's, odin's is 0xE0, and 0xE0 sits in a different TCU. */
    check(UB_STREAM == 0xE0u && UB_STREAM_MASK == 0u, "odin's UFS stream id and its exact-match mask");
    check(ub_tbu_index(UB_STREAM) == 0u && ub_tbu_index(0x400u) == 1u,
          "odin's stream resolves in the first TBU range, and the ranges step by 0x400");
    check(UB_HOST_IRQ == 265u, "the host interrupt is GIC SPI 265 as the device tree states");

    printf("odin ufs gcc: %s\n", failures ? "FAILED" : "all checks passed");
    return failures != 0;
}
