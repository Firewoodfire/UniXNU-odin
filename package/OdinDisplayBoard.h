// SPDX-License-Identifier: BSD-2-Clause-Patent
// odin (SM8350) display board facts: panel model, timings, DSC parameters, GPIOs, rails and
// the scanout region. Pure data and helpers, no hardware access.
//
// Source tree: Inkypen79/kernel_xiaomi_odin @ lineage-23.2 (a8182d2e0fe29a8fbd78fae66a6b1818a5df205f)
//   display/dsi-panel-k8-42-02-0a-dsc-cmd.dtsi   (1901 lines read for this file)
//   display/lahaina-sde-common.dtsi, display/lahaina-sde-display.dtsi
//   odin-sm8350.dtsi, xiaomi-sm8350-common.dtsi, lahaina.dtsi
// Marks: [V] verified by this port from the named file, [R] reported by the extraction pass
// over the same tree but not reproduced line by line yet.
#ifndef ODIN_DISPLAY_BOARD_H
#define ODIN_DISPLAY_BOARD_H
#include <stdint.h>

/* ---- panel identity ------------------------------------------------------------- */
#define DB_PANEL_NODE "dsi_k8_42_02_0a_dsc_cmd"   /* [V] panel dtsi:2 */
#define DB_PANEL_LABEL "xiaomi 42 02 0a cmd mode dsc dsi panel" /* [V] line 3 */
#define DB_PANEL_MODE_CMD 1                       /* [V] dsi_cmd_mode, line 22 region */
#define DB_PANEL_BPP 24                           /* [V] line 7 */
#define DB_PANEL_PHYS_MM_X 70                     /* [V] line 26 */
#define DB_PANEL_PHYS_MM_Y 154                    /* [V] line 27 */

/* ---- timing modes --------------------------------------------------------------- */
/* The panel is 1080x2400, not the 2560x1080 the marketing sheet implies. All three
 * modes share the horizontal blanking and only change vertical porch. */
#define DB_WIDTH 1080                             /* [V] line 52 */
#define DB_HEIGHT 2400                            /* [V] line 53 */
#define DB_H_FRONT 40                             /* [V] line 54 */
#define DB_H_BACK 20                              /* [V] line 55 */
#define DB_H_PULSE 10                             /* [V] line 56 */
#define DB_CLK_HZ 1100000000u                      /* [V] timing@0 clock-rate */

#define DB_MODE_60_FPS 60                          /* [V] line 51 */
#define DB_MODE_60_V_BACK 2000                     /* [V] line 58 */
#define DB_MODE_60_V_FRONT 2704                    /* [V] line 59 */
#define DB_MODE_60_V_PULSE 2                       /* [V] line 60 */
#define DB_MODE_90_FPS 90                          /* [V] applied DT timing@1 */
#define DB_MODE_90_V_BACK 1000                     /* [V] applied DT timing@1 (0x3e8) */
#define DB_MODE_90_V_FRONT 1336                    /* [V] applied DT timing@1 (0x538) */
#define DB_MODE_120_FPS 120                        /* [V] applied DT timing@2 */
#define DB_MODE_120_V_BACK 500                     /* [V] applied DT timing@2 (0x1f4) */
#define DB_MODE_120_V_FRONT 652                    /* [V] applied DT timing@2 (0x28c) */

/* ---- DSC ------------------------------------------------------------------------ */
/* The Lineage copy of the vendor panel file (dsi-panel-k8-42-02-0a-dsc-cmd.dtsi:249) asks for two
 * slices per packet; this unit's applied device tree and the Panel_K8 description inside its own
 * XBL firmware volume both say one. The device's value is used, because a packet carrying two
 * 1080x12 slices is a different wire format from one carrying a single slice. */
#define DB_DSC_VERSION 0x11                        /* [V] line 245 */
#define DB_DSC_SCR_VERSION 0x00                    /* [V] line 246 */
#define DB_DSC_SLICE_WIDTH 1080                    /* [V] line 248 */
#define DB_DSC_SLICE_HEIGHT 12                     /* [V] line 247 */
#define DB_DSC_SLICE_PER_PKT 1                     /* [V] applied DT, all three timings */
#define DB_DSC_BIT_PER_COMPONENT 10                /* [V] line 250 */
#define DB_DSC_BIT_PER_PIXEL 8                      /* [V] line 251 */

/* ---- backlight ------------------------------------------------------------------
 * DCS-controlled (no dedicated backlight IC): brightness is written into the panel over the
 * same DSI link as everything else. Two readings of the vendor tree changed this block:
 *
 *   1. The driver writes the level itself, 16 bits, and bounds it only at 0xffff
 *      ([V] techpack dsi_panel.c:562-565, 588). There is no scaling into 8 bits anywhere on
 *      this path - an earlier version of this header claimed there was, and the claim made
 *      the panel's top 4095-255 levels unreachable.
 *   2. This panel sets `qcom,mdss-dsi-bl-inverted-dbv` ([V] panel dtsi:39), and inverted DBV
 *      means the driver exchanges the two bytes of the level before sending it
 *      ([V] dsi_panel.c:583-584). Combined with the wire order (low parameter byte first,
 *      [V] drm_mipi_dsi.c:1057-1061) the bytes on the link come out big-endian, which is the
 *      opposite of what an unwary port writes.
 */
#define DB_BL_CONTROL_DCS 1                        /* [V] xiaomi-sm8350-common.dtsi:282 "bl_ctrl_dcs" */
#define DB_BL_MIN 2                                /* [V] same line 283 */
#define DB_BL_MAX 4095                             /* [V] same line 284, and 286 for brightness-max */
#define DB_BL_INIT_LEVEL 100u                      /* [V] same line 285 qcom,mdss-brightness-init-level */
#define DB_BL_INVERTED_DBV 1                       /* [V] dsi-panel-k8-42-02-0a-dsc-cmd.dtsi:39 */
#define DB_DCS_SET_DISPLAY_BRIGHTNESS 0x51u        /* [V] drm_mipi_dsi.c:1060 */
#define DB_BL_FORMAT_MAX 0xffffu                   /* [V] dsi_panel.c:562 above this the driver refuses */
/* [V] panel dtsi:40 qcom,bl-update-flag = "delay_until_first_frame", consumed at
 * dsi_panel.c:2567 into BL_UPDATE_DELAY_UNTIL_FIRST_FRAME: the first brightness change is
 * held until a frame has been queued, because writing 0x51 into an unrefreshed command-mode
 * panel is what makes the first frames show at the wrong level. */
#define DB_BL_DELAY_UNTIL_FIRST_FRAME 1

/* High-brightness and clone ranges are declared by the panel ([V] panel dtsi:684-686, 701:
 * mi,hbm-bl-min-level 1, mi,hbm-bl-max-level 2047, mi,max-brightness-clone 8191,
 * mi,panel-hbm-backlight-threshold 2047). Their consumers live in the Xiaomi display extras,
 * not in dsi_panel.c, so no rule is modelled here and OdinDisplayBacklight refuses a level
 * above DB_BL_MAX rather than guessing which of these bands a value belongs to. */
#define DB_HBM_MIN 1u                              /* [V] panel dtsi:684 */
#define DB_HBM_MAX 2047u                           /* [V] panel dtsi:685 */
#define DB_MAX_BRIGHTNESS_CLONE 8191u              /* [V] panel dtsi:686 */
#define DB_HBM_THRESHOLD 2047u                     /* [V] panel dtsi:701 */

/* The level the DCS parameters must carry: the byte exchange the inverted flag asks for. */
static inline uint32_t db_backlight_wire_level(uint32_t level)
{
    return ((level & 0xffu) << 8) | (level >> 8);
}

/* ---- GPIOs ---------------------------------------------------------------------- */
#define DB_TE_GPIO 82                              /* [V] applied DT platform-te-gpio 0x52 */
#define DB_RESET_GPIO 24                           /* [V] applied DT platform-reset-gpio 0x18;
                                                    * also the pinctrl group with
                                                    * gpio24/42/75/83 (odin-pinctrl.dtsi:4-22) */
#define DB_AVDD_GPIO 12                            /* [R] display_panel_avdd, 5500000 uV fixed,
                                                    * display/lahaina-sde-display.dtsi:22-35.
                                                    * Contradicted by this unit: its k8 supply
                                                    * list has avdd at 3000000 uV as a PMIC
                                                    * entry (dsi_panel_pwr_supply_k8), not a
                                                    * 5.5 V gpio. Settle it on hardware before
                                                    * any code drives it. */

/* ---- controller windows --------------------------------------------------------- */
/* [R] display/lahaina-sde-common.dtsi. Not reproduced by this port yet; confirm before the
 * display driver reads them. The kernel side is the SDE driver, the UniXNU path takes the
 * frame over from firmware GOP, so these matter mainly for firmware and timing probes. */
#define DB_MDP_BASE 0x0ae00000ULL
#define DB_MDP_SIZE 0x84000ULL
#define DB_VBIF_BASE 0x0aeb0000ULL
#define DB_VBIF_SIZE 0x2008ULL
#define DB_DSI0_BASE 0x0ae94000ULL
#define DB_DSI0_SIZE 0x400ULL
#define DB_DSI_PHY0_BASE 0x0ae94400ULL
#define DB_DSI_PHY0_SIZE 0x800ULL
#define DB_RSCC_BASE 0x0af20000ULL
#define DB_RSCC_SIZE 0x4d68ULL
#define DB_DSI1_DISABLED 1                         /* [V] odin-sm8350.dtsi:425-427 */

/* ---- scanout ------------------------------------------------------------------- */
/* [V] lahaina.dtsi:484-487 splash_memory: reg = <0x0 0xea600000 0x0 0x02300000>,
 * label "cont_splash_region". 35 MiB covers 1080x2400 RGBA (about 9.9 MiB) with room for
 * two additional buffers, so firmware can keep a triple-buffered scanout in this region. */
#define DB_SPLASH_BASE 0xea600000ULL
#define DB_SPLASH_SIZE 0x02300000ULL

/* Pixel format is a firmware handoff fact, not a vendor DT fact: set it from the GOP mode
 * the firmware publishes and record the observation in the porting record. */
#define DB_STRIDE_BYTES_PER_PIXEL 4                /* assumption, must be observed */

static inline uint32_t db_frame_bytes(uint32_t pixels_per_frame) {
    return pixels_per_frame * DB_STRIDE_BYTES_PER_PIXEL;
}
static inline uint32_t db_lines_for_buffers(uint32_t buffers) {
    /* How many whole frames fit in the splash region; used to bound the swap chain. */
    return (uint32_t)(DB_SPLASH_SIZE / (DB_WIDTH * DB_HEIGHT * DB_STRIDE_BYTES_PER_PIXEL)) >=
                   buffers ? buffers : 0;
}

/* True when every reported [R] value has been reproduced. The three porch sets, the DSC block, TE
 * and reset now come from this unit's own applied device tree, and the DSC block is cross-checked
 * against the panel description in its XBL firmware volume. What keeps this at 0 is DB_AVDD_GPIO,
 * which that same tree contradicts, and the controller windows quoted from lahaina-sde-common.dtsi
 * but never read back. Callers must not claim those until a run reproduces them. */
static inline int db_reported_inputs_reviewed(void) { return 0; }

#endif /* ODIN_DISPLAY_BOARD_H */
