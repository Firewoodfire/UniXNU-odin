// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for the odin board-fact helpers. No hardware, no IOKit: this checks the register
// arithmetic and the guards that stop a probe from substituting another SoC's values.
//   cc -std=c11 -Wall -Wextra -Werror -o /tmp/odin-board-tests package/OdinBoardTests.c && /tmp/odin-board-tests
#include <assert.h>
#include <stdio.h>
#include "OdinTouchBoard.h"
#include "OdinDisplayBoard.h"
#include "OdinUfsBoard.h"
#include "OdinClocks.h"

static int failures = 0;
static void check(int condition, const char *what) {
    if (!condition) { printf("FAIL: %s\n", what); failures++; }
}

int main(void) {
    /* TLMM geometry quoted from pinctrl-lahaina.c: REG_BASE 0x100000, 0x1000 per pin. */
    check(tb_pin_ctl(0) == 0x100000u, "gpio 0 control offset");
    check(tb_pin_io(0) == 0x100004u, "gpio 0 io offset is ctl + 4");
    check(tb_pin_ctl(48) == 0x130000u, "gpio 48 (first SPI pin) control offset");
    check(tb_pin_ctl(51) == 0x133000u, "gpio 51 (chip select) control offset");
    check(tb_pin_intr_cfg(23) == 0x117008u, "gpio 23 (touch irq) interrupt config offset");
    check(tb_pin_intr_status(23) == 0x11700cu, "interrupt status sits four bytes above its config");
    check(TB_TLMM_BASE == 0x0f000000ULL, "TLMM base is the lahaina node, not the SM8550 value");

    /* Drive strength encoding (mA/2)-1 over even 2..16, rejecting anything outside that set. */
    check(tb_drv_field(2) == 0u, "2 mA encodes as 0");
    check(tb_drv_field(6) == 2u, "6 mA encodes as 2 (SPI pins)");
    check(tb_drv_field(8) == 3u, "8 mA encodes as 3 (touch active state)");
    check(tb_drv_field(16) == 7u, "16 mA is the top of the field");
    check(tb_drv_field(7) == 0xFFFFFFFFu, "odd milliamps refused");
    check(tb_drv_field(0) == 0xFFFFFFFFu, "zero refused instead of wrapping");

    /* CTL composition: mux [5:2], drive [8:6], bias [1:0], output enable bit 9. */
    uint32_t spi = tb_ctl_value(TB_FUNC_QUP11_MUX, TB_SPI_BIAS_ODIN, TB_SPI_DRIVE_MA, 0);
    check(spi == ((1u << 2) | (2u << 6) | 1u), "qup11 on an SPI pin: mux 1, 6 mA, pull-down");
    uint32_t ts_irq = tb_ctl_value(TB_FUNC_GPIO_MUX, TB_TS_BIAS_ACTIVE, TB_TS_DRIVE_ACTIVE_MA, 0);
    check(ts_irq == (3u << 6), "touch irq pin as plain gpio at 8 mA with bias disabled");
    check(tb_ctl_value(1, 0, 5, 0) == 0xFFFFFFFFu, "an invalid drive strength poisons the compose");
    check((tb_ctl_value(0, 0, 2, 1) & (1u << TB_OE_SHIFT)) != 0u, "output enable sets bit 9");

    /* Interrupt routing uses the KPSS value for this generation. */
    uint32_t intr = tb_intr_cfg(2, 1, 1);
    check((intr & (1u << TB_INT_ENABLE_SHIFT)) != 0u, "enable bit set");
    check(((intr >> TB_INT_ROUTING_SHIFT) & 7u) == TB_INT_ROUTING_KPSS, "KPSS routing value");

    /* Bus wiring constants. */
    check(TB_GPIO_SPI_CS == 51 && tb_spi_pins[TB_SPI_PIN_COUNT - 1] == 51u, "CS is the split-out pin");
    check(TB_SE_IRQ == 356 && TB_WRAPPER_SMMU_SID == 0x43, "SE11 interrupt and wrapper stream id");
    check(TB_GPI_DMA_SMMU_SID == 0x56, "GPI DMA stream id");
    check(TB_PANEL_X == 1080 && TB_PANEL_Y == 2400, "panel geometry");

    /* Clock facts landed, so the gate is now open; the remaining unknown is orientation only. */
    check(tb_inputs_complete() == 1, "touch inputs complete");
    check(TB_GCC_BASE == 0x100000ULL && TB_GCC_SIZE == 0x1f0000ULL, "GCC window quoted");
    check(TB_SE_CFG_REG == 0x1839cu && TB_SE_RCG_REG == 0x183a0u && TB_SE_VOTE_BIT == 25u,
          "SER11 branch, RCG and vote bit quoted");
    check(TB_GCC_UFS_CARD_GDSC == 0x75004u && TB_GPU_GX_GDSC == 0x3d9100cu, "power domain addresses quoted");
    check(TB_AXIS_X_MAX == 10800u && TB_AXIS_Y_MAX == 24000u, "odin reports a ten times panel space");
    check(TB_AXIS_SCALE * TB_PANEL_X == TB_AXIS_X_MAX && TB_AXIS_SCALE * TB_PANEL_Y == TB_AXIS_Y_MAX,
          "axis space is exactly ten times the panel geometry");
    check(TB_SUPER_RESOLUTION == 1 && TB_FW_NAME[0] == 's', "super resolution and firmware name present");

    /* Backlight DCS scaling: clamps at both ends and is monotonic. */
    /* The brightness path writes the raw level, not a scaled byte: the vendor driver only
     * bounds it at 0xffff and exchanges the two bytes because this panel declares inverted
     * DBV. An earlier revision of this header claimed DCS 0x51 is 8-bit and scaled into
     * 0..255, which would have made 4095 levels unreachable. */
    check(DB_BL_CONTROL_DCS == 1 && DB_BL_MIN == 2 && DB_BL_MAX == 4095,
          "the board's DCS range is quoted, not assumed");
    check(DB_BL_INIT_LEVEL == 100u && DB_BL_INVERTED_DBV == 1,
          "init level and the inverted-dbv flag come from the board and panel");
    check(DB_BL_DELAY_UNTIL_FIRST_FRAME == 1, "the panel defers its first brightness change");
    check(db_backlight_wire_level(0x1234u) == 0x3412u && db_backlight_wire_level(100u) == 0x6400u,
          "the byte exchange is its own step, applied before the payload order");
    check(DB_HBM_MAX == 2047u && DB_MAX_BRIGHTNESS_CLONE == 8191u,
          "the unmodelled mi,HBM bands are recorded with their numbers");

    /* Scanout capacity derived from the vendor splash region. */
    uint32_t frame = DB_WIDTH * DB_HEIGHT * DB_STRIDE_BYTES_PER_PIXEL;
    check(frame == 10368000u, "one RGBA frame");
    check(DB_SPLASH_SIZE / frame == 3u, "splash holds three frames");
    check(db_lines_for_buffers(3) == 3, "three-buffer chain allowed");
    check(db_lines_for_buffers(4) == 0, "four-buffer chain refused");

    /* Timing and DSC as this unit reports them. The three modes keep the horizontal blanking and
     * only trade vertical porch for refresh; the slice-per-packet value is the one that most
     * changes the wire format, and this board's own firmware volume agrees with its device tree
     * rather than with the Lineage copy of the panel file. */
    check(DB_MODE_60_FPS == 60u && DB_MODE_60_V_BACK == 2000u && DB_MODE_60_V_FRONT == 2704u,
          "60 Hz porch pair read from the applied device tree");
    check(DB_MODE_90_FPS == 90u && DB_MODE_90_V_BACK == 1000u && DB_MODE_90_V_FRONT == 1336u,
          "90 Hz porch pair read from the applied device tree");
    check(DB_MODE_120_FPS == 120u && DB_MODE_120_V_BACK == 500u && DB_MODE_120_V_FRONT == 652u,
          "120 Hz porch pair read from the applied device tree");
    check(DB_DSC_SLICE_WIDTH == 1080u && DB_DSC_SLICE_HEIGHT == 12u,
          "DSC slices span the panel width in 12-line bands");
    check(DB_DSC_SLICE_PER_PKT == 1u, "one slice per packet, as this unit's DT and XBL both say");
    check(DB_DSC_BIT_PER_COMPONENT == 10u && DB_DSC_BIT_PER_PIXEL == 8u,
          "10 bits per component compressed to 8 bits per pixel");
    check((uint64_t)DB_CLK_HZ == 1100000000u, "the bit clock the vendor description carries");
    check(DB_TE_GPIO == 82u && DB_RESET_GPIO == 24u,
          "tear-effect and reset pins confirmed on the device, not from a sibling board");

    check(db_reported_inputs_reviewed() == 0,
          "avdd and the controller windows stay unreproduced, so the gate stays closed");

    /* ---- storage: the windows that carry over and the ones that must not ----------- */
    check(UB_HOST_BASE == 0x01d84000ULL && UB_HOST_SIZE == 0x3000ULL,
          "the UFS host window is the same address the SM8550 driver uses");
    check(UB_PHY_BASE == 0x01d87000ULL && UB_PHY_SIZE == 0xe10ULL,
          "but this generation's QMP PHY window is not the SM8550 one");
    check(UB_PHY_BASE != 0x01d80000ULL, "the SM8550 PHY address must never be imported here");
    check(UB_STREAM == 0xE0u && UB_STREAM != 0x60u,
          "odin's UFS stream is 0xE0, not the 0x60 upstream hardcodes");
    check(OG_UFS_PHY_GDSC != TB_GCC_UFS_CARD_GDSC, "the eUFS domain is not the card family's");
    check(UB_DMA_BYTES == UB_DATA_OFFSET + UB_DATA_MAX && UB_MAX_BLOCKS == 32u,
          "the transport buffer is 8192 + 131072, so 32 blocks per command");
    check(UB_FATAL_STATUS == 0x71880u, "the fatal interrupt-status mask is quoted, not invented");
    check(UB_R_DB != UB_R_RSR && UB_R_IS != UB_R_IE, "the two doorbell-ish registers stay distinct");
    check(ub_transport_ready(), "the transport has every input it needs");
    check(!ub_geometry_ready(0, 0), "geometry from another board never counts as measured");
    check(ub_geometry_ready(0x2f6a00ULL, 0x3b037faULL), "a first and last LBA open the gate");
    check(!ub_windows_open(0, 4), "both windows must be opened");
    check(ub_windows_open(1024, 64), "two sized windows are enough to allow writes");
    check(ub_tbu_index(UB_STREAM) == 0u && ub_tbu_index(0x820u) == 2u,
          "stream-id-range blocks of 0x400 pick the TBU that owns a stream");

    if (failures) { printf("%d check(s) failed\n", failures); return 1; }
    printf("odin board facts: all checks passed\n");
    return 0;
}
