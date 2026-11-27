// SPDX-License-Identifier: BSD-2-Clause-Patent
// odin (SM8350) GCC registers used by UFS, substituted from the SM8550 transcription this file
// replaces.
//
// The values are literals here on purpose: this header is compiled into a kernel translation unit,
// where the host model in package/OdinClocks.h would drag in tables the driver never uses. The
// equality between the two is not left to memory - package/OdinUfsGccTests.c includes both headers
// and asserts every pair, and package/OdinUfsGcc.h states the SM8550 side beside it, so a citation
// that turns out wrong fails a host suite rather than a boot.
//
// Why these are not sheng's numbers with a new base: 0x77018 is the AXI branch enable on SM8550 and
// the AHB branch enable on SM8350, 0x770cc is RX symbol 1 there and the aggregate AXI here, and
// SM8550's AHB enable offset 0x77024 is SM8350's gcc_ufs_phy_axi_rcg_clk register - a clock
// divider, not a branch. Each of those still reads back as a plausible value.
#ifndef NATIVE_UFS_GCC_UFS_H
#define NATIVE_UFS_GCC_UFS_H

// Physical windows from odin's own device tree (clock-controller@100000, ufshc@1d84000,
// phy@1d87000, apps_smmu@15000000; citations in package/OdinUfsBoard.h).
#define GCC_BASE                      0x00100000ULL
#define UFS_HC_BASE                   0x01d84000ULL
#define UFS_HC_SIZE                   0x3000ULL
#define UFS_PHY_BASE                  0x01d87000ULL
#define UFS_PHY_SIZE                  0x00000e10ULL
#define UFS_APPS_SMMU_BASE            0x15000000ULL
#define UFS_APPS_SMMU_SIZE            0x00100000ULL

// The UFS stream this board's controller talks as, with the mask its iommus cell gives. sheng's
// driver hardcodes 0x60; odin's is 0xE0 with mask 0, so the stream match is exact.
#define NATIVE_UFS_STREAM             0xE0u
#define NATIVE_UFS_STREAM_MASK        0x00u

// The PHY branch family lives in one 4 KiB GCC window; the driver maps GCC_BASE + 0x77000 and
// addresses these as (offset - 0x77000).
#define GCC_UFS_PHY_GDSCR             0x77004u
#define GCC_UFS_PHY_AXI_ENABLE        0x77010u
#define GCC_UFS_PHY_AHB_ENABLE        0x77018u
#define GCC_UFS_PHY_TX_SYMBOL0_ENABLE 0x7701cu
#define GCC_UFS_PHY_RX_SYMBOL0_ENABLE 0x77020u
#define GCC_UFS_PHY_UNIPRO_CORE_ENABLE 0x7705cu
#define GCC_UFS_PHY_ICE_CORE_ENABLE   0x77064u
#define GCC_UFS_PHY_RX_SYMBOL1_ENABLE 0x770b8u
// bus_aggr_clk in odin's tree: gcc_aggre_ufs_phy_axi_clk.
#define GCC_AGGRE_UFS_PHY_AXI_ENABLE  0x770ccu
#define GCC_UFS_BRANCH_ENABLE_BIT     0x1u

// Two registers the SM8550 driver reads that this board has no qualified value for. They are 0 so
// the driver says "not read" instead of reading a neighbour and calling it this one: phy_aux's
// SM8350 enable is not in odin's clock tree as transcribed here, and SM8350 has no ufs_mem_phy
// power domain at all (SM8550's is 0x9e000). Obtaining either is a device-tree read to be cited,
// not a guess to be compiled.
#define GCC_UFS_PHY_PHY_AUX_ENABLE    0u
#define GCC_UFS_MEM_PHY_GDSCR         0u

// gcc_ufs_phy_ahb_clk and gcc_aggre_ufs_phy_axi_clk set hwcg_bit=1 on SM8550, so CLK_OFF=1 on an
// idle branch is normal there; odin's PHY family documents the same in package/OdinClocks.h. The
// reset and RPMh/TCSR/QMP-PHY programming is still not represented here: its semantics are not
// qualified on this board and NativeUfs must not write them speculatively.
#endif
