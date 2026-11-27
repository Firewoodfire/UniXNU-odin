/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "OdinTouchPipeline.h"

#include <stddef.h>
#include <string.h>

uint32_t otp_point_id(uint8_t raw)
{
    /* [V] ftsSoftware.h:275-277 with fts.c:4849: the id's high nibble is the kind and the low
     * nibble is the constant marker, so 0x14 is still an enter-point event. The report layer is
     * called with the canonical id so its switch stays the one it was written against. */
    switch (raw & 0xF0u) {
        case 0x10u: return FTS_EVT_ENTER_POINT;
        case 0x20u: return FTS_EVT_MOTION_POINT;
        case 0x30u: return FTS_EVT_LEAVE_POINT;
        default: return 0u;
    }
}

int otp_is_no_event(uint8_t raw)
{
    return raw == FTS_EVT_NOEVENT;          /* [V] ftsSoftware.h:273, fts.c:4846 breaks the batch */
}

static int otp_map(int fts_rc)
{
    if (fts_rc >= 0) return OTP_OK;
    switch (fts_rc) {
        case FTS_ERR_TIMEOUT: return OTP_ERR_TIMEOUT;
        case FTS_ERR_NODEV:   return OTP_ERR_NODEV;
        case FTS_ERR_FORMAT:  return OTP_ERR_PARAM;
        default:              return OTP_ERR_BUS;
    }
}

int otp_bringup(struct otp_state *state)
{
    struct fts_bus *bus;
    int rc;

    if (state == NULL || state->io.bus == NULL) {
        return OTP_ERR_PARAM;
    }
    bus = state->io.bus;
    state->failure = NULL;
    state->needs_reinit = 0;
    state->no_firmware = 0;
    state->sensing = 0;
    state->brought_up = 0;

    /* [V] ftsCore.c:93-110: interrupts down, then the reset itself. */
    if (state->io.irq_disable != NULL) state->io.irq_disable(state->io.reset_ctx);
    if (state->io.reset_pulse != NULL) state->io.reset_pulse(state->io.reset_ctx);
    state->reset_attempts++;

    rc = otp_map(fts_wait_controller_ready(bus));      /* [V] ftsCore.c:119-121 */
    if (rc == OTP_OK) {
        /* [V] fts.c:5451-5462 the healthy path reads the system information block. */
        rc = otp_map(fts_read_sys_info(bus, state->sys_info, FTS_SYS_INFO_SIZE));
        if (rc == OTP_OK) {
            state->brought_up = 1;
            state->sys_info_read = FTS_SYS_INFO_SIZE;
        } else {
            state->failure = "system information read";
        }
        return rc;
    }
    if (rc != OTP_ERR_TIMEOUT) {
        state->failure = "reset: bus error";
        return rc;
    }

    /* [V] fts.c:5425-5450 the reset did not complete, so this is the "is anything attached" branch:
     * put the bus into SPI4 mode, settle, then ask the chip who it is, three times. */
    rc = otp_map(fts_spi4_mode_set(bus));
    if (rc != OTP_OK) {
        state->failure = "SPI4 mode switch";
        return rc;
    }
    if (bus->delay_ms != NULL) bus->delay_ms(bus->ctx, 1u);       /* [V] :5432 msleep(1) */

    for (unsigned retry = 0; retry < 3u; retry++) {
        if (bus->delay_ms != NULL) bus->delay_ms(bus->ctx, 10u);  /* [V] :5435 wait for GPIO settle */
        rc = fts_read_chip_id(bus, &state->chip_id[0], &state->chip_id[1]);
        state->chip_id_reads++;
        if (rc != FTS_OK) continue;
        if (state->chip_id[0] == FTS_DCHIP_ID_0 && state->chip_id[1] == FTS_DCHIP_ID_1) {
            /* [V] :5438-5447 identity matched, so the panel is there and the firmware is not. The
             * vendor returns OK here and continues into its forced firmware update; this port has
             * no .ftb image yet, so it stops with its own code instead of pretending otherwise. */
            state->no_firmware = 1;
            state->failure = "panel present, firmware absent";
            return OTP_ERR_NOFW;
        }
    }
    state->failure = "no chip identity on the bus";
    return OTP_ERR_NODEV;                                        /* [V] :5444 ERROR_OP_NOT_ALLOW */
}

int otp_start(struct otp_state *state)
{
    if (state == NULL || state->io.bus == NULL) return OTP_ERR_PARAM;
    if (state->needs_reinit) return OTP_ERR_REINIT;
    if (!state->brought_up) {
        /* Sensing is not started on a controller that never announced itself: either the panel is
         * absent, or it is present without firmware and needs the burn path first. */
        state->failure = "controller never came up";
        return state->no_firmware ? OTP_ERR_NOFW : OTP_ERR_NODEV;
    }

    /* [V] fts.c:1277, 1732-1734: sensing is switched on with the active mode and enable mask 0x01. */
    int rc = otp_map(fts_scan_mode_set(state->io.bus, FTS_SCAN_MODE_ACTIVE, FTS_SCAN_ENABLE_SENSING));
    if (rc == OTP_OK) {
        state->sensing = 1;
        state->failure = NULL;
    } else {
        state->failure = "scan mode enable";
    }
    return rc;
}

int otp_stop(struct otp_state *state)
{
    if (state == NULL || state->io.bus == NULL) return OTP_ERR_PARAM;
    int rc = otp_map(fts_scan_mode_set(state->io.bus, FTS_SCAN_MODE_ACTIVE, FTS_SCAN_DISABLE_SENSING));
    /* [V] fts.c:5517-5541 release_all_touches() accompanies the power path, so an off sensing state
     * must not leave contacts marked down. */
    otr_init(&state->report);
    state->sensing = 0;
    if (rc != OTP_OK) state->failure = "scan mode disable";
    return rc;
}

int otp_poll(struct otp_state *state)
{
    uint8_t raw[FTS_EVENT_SIZE * FTS_MAX_TOUCHES];
    unsigned accepted = 0, points_this_call = 0;

    if (state == NULL || state->io.bus == NULL) return OTP_ERR_PARAM;
    if (state->needs_reinit) return OTP_ERR_REINIT;
    if (!state->sensing) return OTP_ERR_PARAM;
    state->last_status = OTP_OK;

    for (unsigned batch = 0; batch < OTP_MAX_BATCHES; batch++) {
        unsigned remaining = 0;
        int count = fts_fifo_read_events(state->io.bus, raw, FTS_MAX_TOUCHES, &remaining);
        if (count < 0) {
            state->failure = "FIFO read";
            state->last_status = otp_map(count);
            return state->last_status;
        }
        state->batches++;
        int stop_after_batch = 0;

        for (int i = 0; i < count; i++) {
            uint8_t id = raw[(unsigned)i * FTS_EVENT_SIZE];
            struct fts_touch point;
            uint32_t kind;

            state->events++;
            if (otp_is_no_event(id)) {           /* [V] fts.c:4846 */
                state->terminators++;
                stop_after_batch = 1;
                break;
            }
            if (id == FTS_EVT_CONTROLLER_READY) {
                /* [V] ftsCore.c:237-243 an unsolicited ready event means the IC reset itself, so
                 * every feature the driver had applied is gone. Re-bring-up, do not re-poll. */
                state->needs_reinit = 1;
                state->sensing = 0;
                state->failure = "unsolicited controller-ready event";
                return OTP_ERR_REINIT;
            }
            if (id == FTS_EVT_ERROR) {           /* [V] ftsSoftware.h:281 */
                state->error_events++;
                continue;
            }
            kind = otp_point_id(id);
            if (kind == 0u) {
                state->other_events++;           /* status update, user report, debug */
                continue;
            }
            if (fts_decode_point(&raw[(unsigned)i * FTS_EVENT_SIZE], &point) != FTS_OK) continue;
            state->point_events++;
            points_this_call++;
            int rc = otr_submit(&state->report, kind, &point, state->type_mask, &state->placement);
            if (rc == OTR_OK) {
                accepted++;
            } else {
                state->full_rejects++;           /* [V] OTR_ERR_FULL, the eleventh contact */
            }
        }
        /* [V] fts.c:4837 the count reported by the first read is the whole batch, so the loop only
         * continues when the FIFO still holds more than this buffer could take. */
        if (stop_after_batch || remaining <= (unsigned)count) break;
    }

    /* The decision is about this call only, and about what actually reached the report: an
     * eleventh contact that was refused, or a frame of only status events, is no more progress
     * than an empty FIFO. */
    (void)points_this_call;
    if (accepted == 0u) {
        state->last_status = OTP_ERR_TIMEOUT;    /* nothing reported; the controller is idle */
        return OTP_ERR_TIMEOUT;
    }
    return OTP_OK;
}
