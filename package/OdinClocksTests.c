// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for OdinClocks. The mock register file reproduces the behaviour the real hardware
// is documented to have (CMD_UPDATE self-clears, branch CLK_OFF clears once enabled, GDSC PWR_ON
// rises after the collapse bit drops), so the sequences are asserted rather than trusted.
//   cc -std=c11 -Wall -Wextra -Werror -o /tmp/odin-clock-tests package/OdinClocks.c package/OdinClocksTests.c
#include <stdio.h>
#include <string.h>
#include "OdinClocks.h"

#define MAP_ENTRIES 64
#define WRITE_LOG 96

struct entry { uint32_t offset; uint32_t value; int stuck_update; int branch_off; };
static struct entry g_map[MAP_ENTRIES];
static unsigned g_map_count;
static struct { uint32_t offset, value; } g_writes[WRITE_LOG];
static unsigned g_write_count;
static unsigned g_us_delays;
static int g_stuck_update, g_branch_stays_off, g_gdsc_stays_off;

static uint32_t *slot(uint32_t offset) {
    for (unsigned i = 0; i < g_map_count; i++) {
        if (g_map[i].offset == offset) return &g_map[i].value;
    }
    if (g_map_count == MAP_ENTRIES) return NULL;
    g_map[g_map_count].offset = offset;
    g_map[g_map_count].value = 0;
    g_map[g_map_count].stuck_update = 0;
    g_map[g_map_count].branch_off = 1;      /* halted until enabled */
    return &g_map[g_map_count++].value;
}

static int has_offset(uint32_t offset) {
    for (unsigned i = 0; i < g_map_count; i++) if (g_map[i].offset == offset) return 1;
    return 0;
}

static void mock_reset(void) {
    memset(g_map, 0, sizeof g_map);
    g_map_count = 0;
    g_write_count = 0;
    g_us_delays = 0;
    g_stuck_update = 0;
    g_branch_stays_off = 0;
    g_gdsc_stays_off = 0;
}

static void mock_preload(uint32_t offset, uint32_t value) {
    uint32_t *v = slot(offset);
    if (v != NULL) *v = value;
}

static int is_branch_cfg(uint32_t offset) {
    static const uint32_t known[] = { OG_SE11_CFG, OG_QUP1_M_AHB_CFG, OG_QUP1_S_AHB_CFG,
        OG_QUP1_CORE_CFG, OG_QUP1_CORE_2X_CFG, OG_UFS_AXI_CFG, OG_UFS_PHY_AHB_CFG,
        OG_UFS_PHY_AXI_CFG, OG_UFS_PHY_AGGRE_CFG, OG_UFS_PHY_UNIPRO_CFG, OG_UFS_PHY_ICE_CFG,
        OG_UFS_PHY_TX_SYM_CFG, OG_UFS_PHY_RX_SYM0_CFG, OG_UFS_PHY_RX_SYM1_CFG };
    for (unsigned i = 0; i < sizeof known / sizeof known[0]; i++) {
        if (known[i] == offset) return 1;
    }
    return 0;
}

static int is_rcg_cmd(uint32_t offset) {
    static const uint32_t bases[] = { OG_SE11_RCG, OG_UFS_PHY_AXI_RCG, OG_UFS_PHY_ICE_RCG,
                                      OG_UFS_PHY_UNIPRO_RCG };
    for (unsigned i = 0; i < sizeof bases / sizeof bases[0]; i++) {
        if (offset == bases[i] + OG_RCG_CMD_OFF) return 1;
    }
    return 0;
}

static int is_gdsc(uint32_t offset) {
    return offset == OG_UFS_CARD_GDSC || offset == OG_UFS_PHY_GDSC;
}

static uint32_t mock_rd(void *ctx, uint32_t offset) {
    uint32_t *v = NULL;
    (void)ctx;
    if (has_offset(offset)) {
        for (unsigned i = 0; i < g_map_count; i++) {
            if (g_map[i].offset == offset) {
                v = &g_map[i].value;
                /* The update bit clears itself the next time it is read. */
                if (is_rcg_cmd(offset) && !g_stuck_update) {
                    *v &= ~OG_RCG_CMD_UPDATE;
                }
                /* A branch reports "not halted" after it has been enabled. */
                if (!g_branch_stays_off && is_branch_cfg(offset)) {
                    if ((*v & 1u) != 0u) *v &= ~OG_BRANCH_CLK_OFF;
                }
                break;
            }
        }
    }
    return v != NULL ? *v : 0u;
}

static void mock_wr(void *ctx, uint32_t offset, uint32_t value) {
    uint32_t *v = slot(offset);
    (void)ctx;
    if (g_write_count < WRITE_LOG) {
        g_writes[g_write_count].offset = offset;
        g_writes[g_write_count].value = value;
        g_write_count++;
    }
    if (v != NULL && g_branch_stays_off && is_branch_cfg(offset)) {
        value |= OG_BRANCH_CLK_OFF;   /* the branch never comes out of halt */
    }
    if (v != NULL) {
        /* A GDSC reports power on as soon as the collapse bit is clear. */
        if (is_gdsc(offset) && (value & OG_GDSCR_SW_COLLAPSE) == 0u &&
            (value & OG_GDSCR_HW_CONTROL) == 0u && !g_gdsc_stays_off) {
            value |= OG_GDSCR_PWR_ON;
        }
        *v = value;
    }
}

static void mock_delay(void *ctx, unsigned us) { (void)ctx; (void)us; g_us_delays++; }

static struct og_io g_io = { NULL, mock_rd, mock_wr, mock_delay };

static int failures = 0;
static void check(int condition, const char *what) {
    if (!condition) { printf("FAIL: %s\n", what); failures++; }
}
static int write_seen(uint32_t offset, uint32_t value) {
    for (unsigned i = 0; i < g_write_count; i++) {
        if (g_writes[i].offset == offset && g_writes[i].value == value) return 1;
    }
    return 0;
}
static int write_order(unsigned *positions, const uint32_t *offsets, unsigned count) {
    unsigned last = 0;
    for (unsigned i = 0; i < count; i++) {
        unsigned found = 0;
        for (unsigned j = last; j < g_write_count; j++) {
            if (g_writes[j].offset == offsets[i]) { last = j + 1; found = 1; break; }
        }
        if (!found) return 0;
        positions[i] = last;
    }
    return 1;
}

int main(void) {
    /* 1. CEIL rate selection, exactly as qcom_find_freq behaves. */
    {
        const struct og_rate *rate;
        check(og_rate_lookup(og_ser_rates, sizeof og_ser_rates / sizeof og_ser_rates[0],
                             7000000u, &rate) == OG_OK && rate->hz == 7372800u,
              "7 MHz request rounds up to 7372800");
        check(og_rate_lookup(og_ser_rates, sizeof og_ser_rates / sizeof og_ser_rates[0],
                             14000000u, &rate) == OG_OK && rate->hz == 14745600u,
              "double oversampling rounds to 14745600");
        check(og_rate_lookup(og_ser_rates, sizeof og_ser_rates / sizeof og_ser_rates[0],
                             20000000u, &rate) == OG_OK && rate->hz == 29491200u,
              "20 MHz has no exact entry and takes the next one up");
        check(og_rate_lookup(og_ser_rates, sizeof og_ser_rates / sizeof og_ser_rates[0],
                             500000000u, &rate) == OG_ERR_NOSUCHRATE,
              "a rate above the table is refused rather than clamped");
        check(og_rate_lookup(og_ufs_axi_rates, sizeof og_ufs_axi_rates / sizeof og_ufs_axi_rates[0],
                             149999999u, &rate) == OG_OK && rate->hz == 150000000u,
              "UFS AXI picks 150 MHz for a just-under request");
    }

    /* 2. Register encodings must reproduce the numbers the vendor driver writes.
     * Derived in the extraction pass from clk-rcg2.c:426-473 for these exact table entries. */
    {
        uint32_t cfg, m, n, d;
        const struct og_rate *r7 = &og_ser_rates[0];
        check(og_rcg_cfg(r7, 1, &cfg, &m, &n, &d) == OG_OK, "encode 7372800");
        check(cfg == 0x102601u, "CFG matches the driver value");
        check(m == 0x0180u && n == 0xC476u && d == 0xC2F6u, "M/N/D match the driver values");

        check(og_rcg_cfg(&og_ser_rates[2], 1, &cfg, &m, &n, &d) == OG_OK, "encode 19200000");
        check(cfg == 0x100001u && m == 0u && n == 0u && d == 0u, "XO entry writes only CFG");

        check(og_rcg_cfg(&og_ufs_axi_rates[2], 1, &cfg, &m, &n, &d) == OG_OK, "encode 150 MHz");
        check(cfg == 0x100107u, "UFS AXI 150 MHz CFG matches");
        check(og_rcg_cfg(&og_ufs_axi_rates[3], 1, &cfg, &m, &n, &d) == OG_OK, "encode 300 MHz");
        check(cfg == 0x100103u, "UFS AXI 300 MHz CFG matches");
        check(og_rcg_cfg(&og_ufs_axi_rates[0], 1, &cfg, &m, &n, &d) == OG_OK, "encode 25 MHz");
        check(cfg == 0x100617u, "UFS AXI 25 MHz CFG matches");
        check(og_rcg_cfg(&og_ser_rates[0], 0, &cfg, &m, &n, &d) == OG_OK, "encode without hw ctrl");
        check((cfg & OG_RCG_CFG_HW_CTRL) == 0u, "hardware control bit follows the argument");
    }

    /* 3. The whole SE11 sequence, in the documented order, without clobbering the shared word. */
    {
        unsigned seen[5];
        const uint32_t order[5] = { OG_QUP1_M_AHB_CFG, OG_QUP1_S_AHB_CFG, OG_QUP1_CORE_2X_CFG,
                                    OG_QUP1_CORE_CFG, OG_SE11_CFG };
        mock_reset();
        mock_preload(OG_VOTE_52008, 0x80000000u);      /* another master's vote bit */
        check(og_se11_enable(&g_io, 7000000u, 0) == OG_OK, "SE11 enables");
        check(write_seen(OG_VOTE_52008, 0x80000000u | (1u << OG_M_AHB_VOTE_BIT)),
              "M_AHB vote keeps the neighbouring bit");
        check((mock_rd(NULL, OG_VOTE_52008) & (1u << 31)) != 0u, "foreign vote bit preserved");
        for (unsigned b = 0; b < 5; b++) {
            check((mock_rd(NULL, OG_VOTE_52008) & (1u << (b == 0 ? 20 : b == 1 ? 21 :
                                                          b == 2 ? 18 : b == 3 ? 19 : 25))) != 0u,
                  "all five vote bits end up set");
        }
        check(write_order(seen, order, 5), "AHB, then S_AHB, core 2x, core, then the SER branch");
        check(write_seen(OG_SE11_RCG + OG_RCG_CFG_OFF, 0x102601u), "RCG CFG programmed");
        check(write_seen(OG_SE11_RCG + OG_RCG_M_OFF, 0x180u), "M programmed");
        check(write_seen(OG_SE11_RCG + OG_RCG_N_OFF, 0xC476u), "N programmed");
        check(write_seen(OG_SE11_RCG + OG_RCG_D_OFF, 0xC2F6u), "D programmed");
        {
            unsigned rcg_cfg_pos = 0, cmd_pos = 0;
            for (unsigned i = 0; i < g_write_count; i++) {
                if (g_writes[i].offset == OG_SE11_RCG + OG_RCG_CFG_OFF) rcg_cfg_pos = i;
                if (g_writes[i].offset == OG_SE11_RCG + OG_RCG_CMD_OFF) cmd_pos = i;
            }
            check(cmd_pos > rcg_cfg_pos, "CMD_UPDATE is written after CFG");
        }
    }

    /* 4. Timeouts are reported, not swallowed. */
    {
        mock_reset();
        g_stuck_update = 1;
        /* Pre-seed everything as already enabled except the RCG, which will not confirm. */
        mock_preload(OG_SE11_RCG + OG_RCG_CMD_OFF, OG_RCG_CMD_UPDATE);
        check(og_rcg_set_rate(&g_io, OG_SE11_RCG, &og_ser_rates[0], 1) == OG_ERR_TIMEOUT,
              "a stuck update bit times out");
        check(g_us_delays >= OG_RCG_POLL_LIMIT, "the poll ran to its limit");

        mock_reset();
        g_branch_stays_off = 1;
        check(og_enable_branch(&g_io, OG_SE11_CFG, 1u) == OG_ERR_TIMEOUT,
              "a branch that never confirms times out");
        check(g_us_delays >= OG_BRANCH_POLL_LIMIT, "the branch poll ran to its limit");
    }

    /* 5. Power domains. */
    {
        mock_reset();
        mock_preload(OG_UFS_CARD_GDSC, OG_GDSCR_SW_COLLAPSE);
        check(og_gdsc_enable(&g_io, OG_UFS_CARD_GDSC, OG_GDSC_TIMEOUT_US) == OG_OK,
              "UFS card domain comes up");
        check((mock_rd(NULL, OG_UFS_CARD_GDSC) & OG_GDSCR_PWR_ON) != 0u, "PWR_ON observed");
        check((mock_rd(NULL, OG_UFS_CARD_GDSC) & OG_GDSCR_SW_COLLAPSE) == 0u, "collapse cleared");

        mock_reset();
        mock_preload(OG_UFS_CARD_GDSC, OG_GDSCR_SW_COLLAPSE | OG_GDSCR_HW_CONTROL);
        check(og_gdsc_enable(&g_io, OG_UFS_CARD_GDSC, OG_GDSC_TIMEOUT_US) == OG_ERR_HWCTRL,
              "a hardware-owned domain is refused instead of fought over");

        mock_reset();
        g_gdsc_stays_off = 1;
        mock_preload(OG_UFS_CARD_GDSC, OG_GDSCR_SW_COLLAPSE);
        check(og_gdsc_enable(&g_io, OG_UFS_CARD_GDSC, 1u) == OG_ERR_TIMEOUT,
              "a domain that does not confirm in time is reported");
    }

    /* 6. Reset pulse asserts then deasserts. */
    {
        mock_reset();
        check(og_reset_pulse(&g_io, OG_UFS_CARD_BCR, OG_RESET_ARES_BIT) == OG_OK, "reset pulse");
        check(write_seen(OG_UFS_CARD_BCR, 1u), "assert written");
        check(write_seen(OG_UFS_CARD_BCR, 0u), "deassert written");
        check(g_us_delays == 1, "one microsecond between assert and deassert");
    }

    /* 7. Constant sanity for the values the other layers index by. */
    check(OG_GCC_BASE == 0x100000u && OG_GCC_SIZE == 0x1f0000u, "GCC window");
    check(OG_SE11_SER_INDEX == 3u && OG_SE11_CFG == OG_QUP1_SER_CFG(3) &&
          OG_SE11_RCG == OG_QUP1_SER_RCG(3), "SER block arithmetic reproduces the cited offsets");
    check(OG_UFS_CARD_GDSC == OG_UFS_CARD_BCR + 4u, "GDSC sits four bytes above its BCR");
    check(OG_GPU_GX_GDSC == OG_GPU_CC_BASE + 0x100cu, "GPU GX domain is GPU_CC relative");

    /* 8. The board's eUFS clock tree: the PHY family, not the card family. */
    {
        mock_reset();
        check(og_ufs_phy_enable(&g_io, 300000000u) == OG_OK, "UFS PHY tree enables");
        check(write_seen(OG_UFS_PHY_GDSC, 0u), "PHY power domain collapse bit cleared");
        check(OG_UFS_PHY_GDSC == OG_UFS_PHY_BCR + 4u, "PHY domain sits four bytes above its BCR");
        check(OG_UFS_PHY_AXI_CFG != OG_UFS_CARD_BCR + 0x10u, "PHY family offsets differ from card");
        check(write_seen(OG_UFS_PHY_AXI_RCG + OG_RCG_CFG_OFF, 0x100103u), "AXI RCG at 300 MHz");
        {
            unsigned m_written = 0;
            for (unsigned i = 0; i < g_write_count; i++) {
                if (g_writes[i].offset == OG_UFS_PHY_AXI_RCG + OG_RCG_M_OFF) m_written = 1;
            }
            check(!m_written, "UFS entries carry m = n = 0 so M is never written");
        }
        /* ICE and UNIPRO were built with mnd_width 0, so M/N/D must stay untouched. */
        {
            unsigned ice_m = 0, uni_m = 0;
            for (unsigned i = 0; i < g_write_count; i++) {
                if (g_writes[i].offset == OG_UFS_PHY_ICE_RCG + OG_RCG_M_OFF) ice_m = 1;
                if (g_writes[i].offset == OG_UFS_PHY_UNIPRO_RCG + OG_RCG_M_OFF) uni_m = 1;
            }
            check(!ice_m && !uni_m, "mnd_width 0 RCGs never write M/N/D");
        }
        check(write_seen(OG_UFS_PHY_UNIPRO_RCG + OG_RCG_CFG_OFF, 0x100103u), "UNIPRO at 300 MHz");
        check(write_seen(OG_UFS_PHY_ICE_RCG + OG_RCG_CFG_OFF, 0x100103u), "ICE at 300 MHz");
        {
            const uint32_t cfgs[8] = { OG_UFS_PHY_AHB_CFG, OG_UFS_PHY_AXI_CFG, OG_UFS_PHY_AGGRE_CFG,
                                       OG_UFS_PHY_UNIPRO_CFG, OG_UFS_PHY_ICE_CFG, OG_UFS_PHY_TX_SYM_CFG,
                                       OG_UFS_PHY_RX_SYM0_CFG, OG_UFS_PHY_RX_SYM1_CFG };
            for (unsigned i = 0; i < 8; i++) {
                check(write_seen(cfgs[i], 1u), "branch gate enabled");
            }
            check((mock_rd(NULL, OG_UFS_PHY_ICE_CFG) & OG_BRANCH_FORCE_MEM) != 0u,
                  "ICE forced-memory bit set by the final write");
            check((mock_rd(NULL, OG_UFS_PHY_ICE_CFG) & 1u) != 0u,
                  "that write kept the gate bit set");
        }
        check(og_ufs_phy_enable(&g_io, 500000000u) == OG_ERR_NOSUCHRATE,
              "a rate above the UFS table is refused");
        check(og_ufs_phy_enable(&g_io, 0u) == OG_ERR_PARAM, "zero rate refused");
    }

    if (failures) { printf("%d check(s) failed\n", failures); return 1; }
    printf("odin clocks: all checks passed\n");
    return 0;
}
