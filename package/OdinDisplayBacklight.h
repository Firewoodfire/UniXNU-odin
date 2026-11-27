/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * odin (SM8350) panel brightness transport: turns a requested level into the DCS write the
 * panel expects, and models the two conditions the vendor driver puts around that write.
 *
 * Stage: transport-agnostic. The DSI controller itself belongs to the firmware's display
 * driver (or, later, to the kernel's), so this layer hands the caller the exact packet and the
 * mode it must be sent in - it never touches a register. That split is what lets the whole
 * brightness path be asserted on the host while the controller is still a vendor binary.
 *
 * Evidence, all read first-hand at commit a8182d2e0fe29a8fbd78fae66a6b1818a5df205f:
 *   techpack/display/msm/dsi/dsi_panel.c:556-598   dsi_panel_update_backlight: refuse above
 *       0xffff; force LPM for the write when the panel is in lp_mode; byte-exchange the level
 *       when bl_inverted_dbv; then mipi_dsi_dcs_set_display_brightness.
 *   drivers/gpu/drm/drm_mipi_dsi.c:1054-1066       that call is DCS 0x51 with a two-byte
 *       payload ordered low byte then high byte.
 *   dsi_panel.c:651-695                            dsi_panel_set_backlight: the skip-if-equal
 *       and LP1 holds happen before any transport is touched, and the level is recorded even
 *       when nothing was sent.
 *   dsi_panel.c:2560-2568                          the bl-update-flag strings, including
 *       "delay_until_first_frame" used by this panel.
 *   xiaomi-sm8350-common.dtsi:281-290 and the panel dtsi:39-40, 684-701  the board values in
 *       OdinDisplayBoard.h.
 *
 * Not modelled, deliberately: the demura and dc-vi follow-up writes the vendor performs after
 * a successful brightness update (dsi_panel.c:588-592 call mi_dsi_panel_demura_comp and
 * mi_dsi_panel_dc_vi_setting, Xiaomi extras), the AOD 0x51 hold (aod_bl_51ctl, whose state on
 * this unit is not recorded), and the HBM bands. Each is refused-or-ignored here with the
 * reason in the comment rather than approximated.
 */
#ifndef ODIN_DISPLAY_BACKLIGHT_H
#define ODIN_DISPLAY_BACKLIGHT_H

#include <stdint.h>

#include "OdinDisplayBoard.h"

#define ODB_OK              0
#define ODB_ERR_PARAM     (-22)   /* the level cannot be represented, or an argument is missing */
#define ODB_ERR_RANGE     (-34)   /* the level is outside this panel's declared range */
#define ODB_ERR_BUS       (-5)    /* the transport reported a failure */

/* How the panel wants the write clocked. The vendor parks the DSI link in LP mode only when
 * bl-dsc-cmd-state says so; odin's panel does not set that property, so the driver leaves
 * lp_mode false and the write goes out in high-speed mode. */
#define ODB_MODE_HS  0
#define ODB_MODE_LP  1

struct odb_transport {
    void *ctx;
    /* Send one DCS write. `packet` is opcode then parameters; `mode` says whether the link has
     * to be in low-power mode for it. */
    int (*dcs_write)(void *ctx, const uint8_t *packet, unsigned len, int mode);
};

struct odb_state {
    uint32_t last_level;      /* the level the panel is believed to carry, recorded even when
                               * nothing was sent, exactly as the vendor does */
    int have_last;
    int first_frame_seen;     /* cleared until the caller reports a queued frame */
    int held;                 /* a change is waiting for that frame */
    int link_mode;        /* ODB_MODE_HS or ODB_MODE_LP, as the panel's bl-dsc-cmd-state says */
    uint32_t writes, skips, holds, refusals;
    int last_error;
};

/* Pure steps, so each rule can be asserted on its own. */
uint32_t odb_wire_level(uint32_t level);
int odb_check_level(uint32_t level, uint32_t *out);
/* packet[0] is the opcode, [1] and [2] the parameters: three bytes for a 16-bit level. */
int odb_build_packet(uint32_t level, uint8_t *packet, unsigned capacity);

void odb_init(struct odb_state *state, uint32_t initial_level);
/* The vendor's entry point: validate, decide, and write if the panel may be written now.
 * Returns ODB_OK with *sent set to 0 when the change was skipped or held. */
int odb_set(struct odb_state *state, const struct odb_transport *bus, uint32_t level, int *sent);
/* Called when the first frame has been queued: releases a held change, if any. */
int odb_first_frame(struct odb_state *state, const struct odb_transport *bus, int *sent);

#endif /* ODIN_DISPLAY_BACKLIGHT_H */
