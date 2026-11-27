/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host tests for OdinTouchPipeline.c: the scripted bus replays FIFO records by length, so a
 * multi-step sequence (ready poll, 208-byte system information block, chip id, event batch) can be
 * described once and asserted end to end - raw bytes in, contacts out.
 *   cc -std=c11 -Wall -Wextra -Werror -I . -o /tmp/otp-tests \
 *      OdinTouchPipeline.c FtsProtocol.c OdinTouchReport.c OdinTouchPipelineTests.c
 */
#include <stdio.h>
#include <string.h>

#include "OdinTouchPipeline.h"

#define REPLIES 24
#define MAXRX (FTS_SYS_INFO_SIZE + 2)

static struct {
    size_t len;              /* the exact rx length the caller asks for, dummy byte included */
    uint8_t bytes[MAXRX];
    int sticky;              /* keep answering after being consumed */
    int used;
} g_replies[REPLIES];
static unsigned g_reply_count;

static uint8_t g_txlog[REPLIES][64];
static size_t g_txlen[REPLIES];
static unsigned g_tx_count;
static unsigned g_irq_off, g_resets, g_ms, g_us;
static int g_fail_reads;
static int failures;

static void fail(const char *what) { printf("FAIL: %s\n", what); failures++; }
static void check(int c, const char *what) { if (!c) fail(what); }

static void script_reset(void)
{
    g_reply_count = 0;
    g_tx_count = 0;
    g_irq_off = g_resets = g_ms = g_us = 0;
    g_fail_reads = 0;
    memset(g_replies, 0, sizeof g_replies);
}

/* Register one answer for reads of exactly `payload` bytes (+1 when the bus carries the dummy). */
static void script_reply(const uint8_t *payload, size_t payload_len, int with_dummy, int sticky)
{
    unsigned slot = g_reply_count++;
    size_t at = with_dummy ? 1 : 0;
    g_replies[slot].len = payload_len + at;
    g_replies[slot].sticky = sticky;
    g_replies[slot].used = 0;
    memset(g_replies[slot].bytes, 0, sizeof g_replies[slot].bytes);
    memcpy(g_replies[slot].bytes + at, payload, payload_len);
}

static int mock_xfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len, int keep_cs)
{
    (void)ctx; (void)keep_cs;
    if (tx != NULL) {
        if (g_tx_count < REPLIES && len <= 64) {
            memcpy(g_txlog[g_tx_count], tx, len);
            g_txlen[g_tx_count] = len;
        }
        g_tx_count++;
        return 0;
    }
    if (g_fail_reads) return -1;
    for (unsigned i = 0; i < g_reply_count; i++) {
        if (g_replies[i].len == len && (!g_replies[i].used || g_replies[i].sticky)) {
            g_replies[i].used = 1;
            memcpy(rx, g_replies[i].bytes, len);
            return 0;
        }
    }
    return -1;
}

static void mock_delay_us(void *ctx, unsigned us) { (void)ctx; (void)us; g_us++; }
static void mock_delay_ms(void *ctx, unsigned ms) { (void)ctx; (void)ms; g_ms++; }
static void mock_irq_disable(void *ctx) { (void)ctx; g_irq_off++; }
static void mock_reset(void *ctx) { (void)ctx; g_resets++; }

static struct fts_bus g_bus = { NULL, mock_xfer, mock_delay_us, mock_delay_ms };

static struct otp_state state_of(void)
{
    struct otp_state st;
    memset(&st, 0, sizeof st);
    st.io.bus = &g_bus;
    st.io.reset_ctx = NULL;
    st.io.reset_pulse = mock_reset;
    st.io.irq_disable = mock_irq_disable;
    st.type_mask = OTR_TYPE_DEFAULT;
    return st;
}

/* A controller that comes up needs two answers: the ready event for every FIFO read, and the
 * 208-byte system information block. Both are sticky so a block can bring up more than once. */
static uint8_t g_ready[8] = { FTS_EVT_CONTROLLER_READY, 0, 0, 0, 0, 0, 0, 0 };
static uint8_t g_sysinfo[FTS_SYS_INFO_SIZE];

static void script_healthy_reset(void)
{
    script_reset();
    script_reply(g_ready, sizeof g_ready, 1, 1);
    script_reply(g_sysinfo, sizeof g_sysinfo, 1, 1);
}

/* One 8-byte FIFO record. `remaining` goes in byte 7, which is what the first record's count uses. */
static void event(uint8_t *at, uint8_t id, uint8_t controller_id, uint8_t type,
                  uint16_t x_axis, uint16_t y_axis, uint8_t remaining)
{
    at[0] = id;
    at[1] = (uint8_t)((controller_id << 4) | (type & 0x0Fu));
    at[2] = (uint8_t)x_axis;
    at[3] = (uint8_t)(x_axis >> 8);
    at[4] = (uint8_t)y_axis;
    at[5] = (uint8_t)(y_axis >> 8);
    at[6] = 0x12;
    at[7] = remaining;
}

int main(void)
{
    for (unsigned i = 0; i < sizeof g_sysinfo; i++) g_sysinfo[i] = (uint8_t)(i & 0xff);

    /* ---- the pure dispatch helpers --------------------------------------------- */
    check(otp_point_id(0x13) == FTS_EVT_ENTER_POINT && otp_point_id(0x17) == FTS_EVT_ENTER_POINT,
          "any 0x1N byte dispatches as an enter event");
    check(otp_point_id(0x23) == FTS_EVT_MOTION_POINT && otp_point_id(0x33) == FTS_EVT_LEAVE_POINT,
          "motion and leave map to their own ids");
    check(otp_point_id(0x43) == 0 && otp_point_id(0x53) == 0 && otp_point_id(0xE3) == 0,
          "status, user and debug events are not points");
    check(otp_is_no_event(0x00) && !otp_is_no_event(0x03), "only the zero byte terminates a batch");

    /* ---- A. healthy reset: ready event, then the system information block ------ */
    script_reset();
    {
        uint8_t ready[8] = { FTS_EVT_CONTROLLER_READY, 0, 0, 0, 0, 0, 0, 0 };
        uint8_t sysinfo[FTS_SYS_INFO_SIZE];
        for (unsigned i = 0; i < sizeof sysinfo; i++) sysinfo[i] = (uint8_t)(i + 1u);
        script_reply(ready, sizeof ready, 1, 1);
        script_reply(sysinfo, sizeof sysinfo, 1, 0);
        struct otp_state st = state_of();
        check(otp_bringup(&st) == OTP_OK, "bring-up completes when the controller announces itself");
        check(g_irq_off == 1 && g_resets == 1, "interrupts went down and the line was pulsed once");
        check(st.sys_info_read == FTS_SYS_INFO_SIZE && st.sys_info[0] == 1 && st.sys_info[207] == 208,
              "the 208-byte block was read on the healthy path, not the chip id");
        check(st.chip_id_reads == 0, "the identity probe is the failure branch only");
        check(st.sensing == 0, "bring-up alone does not start sensing");

        /* sensing on uses the vendor's own three-byte frame */
        g_tx_count = 0;
        check(otp_start(&st) == OTP_OK, "sensing starts");
        const uint8_t want[] = { FTS_CMD_SCAN_MODE, FTS_SCAN_MODE_ACTIVE, FTS_SCAN_ENABLE_SENSING };
        check(g_tx_count == 1 && g_txlen[0] == 3 && memcmp(g_txlog[0], want, 3) == 0,
              "scan mode frame is A0 00 01");
        check(st.sensing == 1, "and the state records it");

        /* one frame with two contacts down and one moving */
        uint8_t batch[3][8];
        event(batch[0], 0x13, 5, FTS_TOUCH_FINGER, 5000, 12000, 2);
        event(batch[1], 0x13, 6, FTS_TOUCH_FINGER, 6000, 4000, 0);
        event(batch[2], 0x23, 5, FTS_TOUCH_FINGER, 5100, 12100, 0);
        script_reset();
        script_reply(batch[0], 8, 1, 0);
        script_reply(batch[1], 16, 1, 0);
        check(otp_poll(&st) == OTP_OK, "a poll consumes the batch");
        check(st.report.count == 2, "two contacts are down");
        check(st.report.slots[0].controller_id == 5 && st.report.slots[0].x == 510 &&
              st.report.slots[0].y == 1210,
              "axis units divide by ten, and the motion record in the same batch moved the contact");
        check(st.report.slots[1].x == 600 && st.report.slots[1].y == 400, "the second contact too");
        check(st.point_events == 3 && st.full_rejects == 0, "all three records were point events");

        /* the leave event releases it and the id is not reused */
        uint8_t leave[8];
        event(leave, 0x33, 5, FTS_TOUCH_FINGER, 0, 0, 0);
        script_reset();
        script_reply(leave, 8, 1, 0);
        check(otp_poll(&st) == OTP_OK, "a leave batch is accepted");
        check(st.report.count == 1, "one contact released");
        uint32_t fresh_id = st.report.slots[0].surface_id;
        uint8_t enter[8];
        event(enter, 0x13, 7, FTS_TOUCH_FINGER, 1000, 1000, 0);
        script_reset();
        script_reply(enter, 8, 1, 0);
        check(otp_poll(&st) == OTP_OK, "a new contact arrives");
        check(st.report.slots[1].surface_id != fresh_id, "surface ids are never reused");

        /* stop turns sensing off and drops every contact, as release_all_touches does */
        g_tx_count = 0;
        script_reset();
        check(otp_stop(&st) == OTP_OK, "sensing stops");
        const uint8_t want_off[] = { FTS_CMD_SCAN_MODE, FTS_SCAN_MODE_ACTIVE, FTS_SCAN_DISABLE_SENSING };
        check(g_tx_count == 1 && memcmp(g_txlog[0], want_off, 3) == 0, "disable frame is A0 00 00");
        check(st.report.count == 0 && st.sensing == 0, "and the report is cleared");
    }

    /* ---- B. an empty batch is a no-event, not a crash -------------------------- */
    script_reset();
    {
        uint8_t ready[8] = { FTS_EVT_CONTROLLER_READY, 0, 0, 0, 0, 0, 0, 0 };
        uint8_t sysinfo[FTS_SYS_INFO_SIZE];
        memset(sysinfo, 0x5a, sizeof sysinfo);
        script_reply(ready, sizeof ready, 1, 1);
        script_reply(sysinfo, sizeof sysinfo, 1, 1);
        struct otp_state st = state_of();
        otp_bringup(&st);
        otp_start(&st);
        uint8_t none[8] = { FTS_EVT_NOEVENT, 0, 0, 0, 0, 0, 0, 0 };
        script_reset();
        script_reply(none, sizeof none, 1, 0);          /* consumed by the idle poll only */
        script_reply(sysinfo, sizeof sysinfo, 1, 1);
        script_reply(ready, sizeof ready, 1, 1);        /* sticky, answers the next reset */
        script_reply(sysinfo, sizeof sysinfo, 1, 1);
        check(otp_poll(&st) == OTP_ERR_TIMEOUT, "an idle controller reports nothing");
        check(st.terminators == 1 && st.batches == 1, "one batch, terminated immediately");
        check(otp_bringup(&st) == OTP_OK, "and the state is still reusable");
    }

    /* ---- C. failed reset, panel present without firmware ----------------------- */
    script_reset();
    {
        uint8_t none[8] = { FTS_EVT_NOEVENT, 0, 0, 0, 0, 0, 0, 0 };
        uint8_t id[2] = { FTS_DCHIP_ID_0, FTS_DCHIP_ID_1 };
        script_reply(none, sizeof none, 1, 1);
        script_reply(id, sizeof id, 1, 0);
        struct otp_state st = state_of();
        check(otp_bringup(&st) == OTP_ERR_NOFW, "identity without a ready event means no firmware");
        check(st.no_firmware == 1, "and the state says so");
        check(st.chip_id_reads == 1, "the first identity read answered");
        check(g_ms >= 1u, "the vendor's settle delay ran before the probe");
        check(otp_start(&st) == OTP_ERR_NOFW && st.sensing == 0,
              "sensing cannot start on a controller that never came up");
    }

    /* ---- D. failed reset, nothing attached ------------------------------------- */
    script_reset();
    {
        uint8_t none[8] = { FTS_EVT_NOEVENT, 0, 0, 0, 0, 0, 0, 0 };
        uint8_t wrong[2] = { 0x00, 0x00 };
        script_reply(none, sizeof none, 1, 1);
        script_reply(wrong, sizeof wrong, 1, 1);
        struct otp_state st = state_of();
        unsigned ms_before = g_ms;
        check(otp_bringup(&st) == OTP_ERR_NODEV, "no identity is no panel");
        check(st.chip_id_reads == 3, "the probe runs the vendor's three attempts");
        check(g_ms - ms_before >= 30u + 1u, "with a ten millisecond settle before each");
    }

    /* ---- E. an unsolicited ready event mid-stream means the IC reset ----------- */
    script_reset();
    {
        struct otp_state st = state_of();
        script_healthy_reset();
        check(otp_bringup(&st) == OTP_OK, "the controller is up for this scenario");
        otp_start(&st);
        script_reset();
        script_reply(g_ready, sizeof g_ready, 1, 1);
        check(otp_poll(&st) == OTP_ERR_REINIT, "a ready event inside a poll is the reset signal");
        check(st.needs_reinit == 1 && st.sensing == 0, "sensing is gone with the IC's state");
        uint8_t touch[8];
        event(touch, 0x13, 1, FTS_TOUCH_FINGER, 2000, 2000, 0);
        script_reset();
        script_reply(touch, sizeof touch, 1, 1);
        check(otp_poll(&st) == OTP_ERR_REINIT, "and further polls refuse until bring-up runs");
        g_tx_count = 0;
        check(otp_start(&st) == OTP_ERR_REINIT, "starting is refused too");
        check(g_tx_count == 0, "without writing to the bus");
    }

    /* ---- F. error and non-point events are counted, not decoded ---------------- */
    script_reset();
    {
        struct otp_state st = state_of();
        script_healthy_reset();
        check(otp_bringup(&st) == OTP_OK, "the controller is up for this scenario");
        otp_start(&st);
        uint8_t mixed[2][8];
        event(mixed[0], FTS_EVT_ERROR, 0, 0, 0, 0, 1);
        event(mixed[1], FTS_EVT_STATUS_UPDATE, 0, 0, 0, 0, 0);
        script_reset();
        script_reply(mixed[0], 8, 1, 0);
        script_reply(mixed[1], 8, 1, 0);
        check(otp_poll(&st) == OTP_ERR_TIMEOUT, "a batch of no points reports nothing");
        check(st.error_events == 1 && st.other_events == 1, "but both kinds were counted");
        check(st.point_events == 0, "and neither was decoded as a contact");
    }

    /* ---- G. bus failure -------------------------------------------------------- */
    script_reset();
    {
        struct otp_state st = state_of();
        g_fail_reads = 1;
        check(otp_bringup(&st) == OTP_ERR_BUS, "a bus error during the reset poll is a bus error");
        g_fail_reads = 0;
    }
    script_reset();
    {
        struct otp_state st = state_of();
        script_healthy_reset();
        check(otp_bringup(&st) == OTP_OK, "the controller is up for this scenario");
        otp_start(&st);
        uint8_t touch[8];
        event(touch, 0x13, 1, FTS_TOUCH_FINGER, 2000, 2000, 0);
        script_reset();
        script_reply(touch, sizeof touch, 1, 1);
        g_fail_reads = 1;
        check(otp_poll(&st) == OTP_ERR_BUS, "and one during a poll");
        g_fail_reads = 0;
        check(otp_poll(&st) == OTP_OK, "recovering without a re-bring-up is allowed");
    }

    /* ---- H. a tenth contact is refused, an eleventh never reaches the report ---- */
    script_reset();
    {
        struct otp_state st = state_of();
        script_healthy_reset();
        check(otp_bringup(&st) == OTP_OK, "the controller is up for this scenario");
        otp_start(&st);
        uint8_t burst[FTS_MAX_TOUCHES][8];
        for (unsigned i = 0; i < FTS_MAX_TOUCHES; i++)
            event(burst[i], (uint8_t)(0x13 + (i & 1u)), (uint8_t)i, FTS_TOUCH_FINGER,
                  (uint16_t)(1000u + i), (uint16_t)(1000u + i), i == 0u ? FTS_MAX_TOUCHES - 1u : 0u);
        script_reset();
        script_reply(burst[0], 8, 1, 0);                     /* the first record, with the count */
        script_reply(burst[1], (FTS_MAX_TOUCHES - 1) * 8, 1, 0);   /* the nine it reported */
        check(otp_poll(&st) == OTP_OK, "a full frame is reported");
        check(st.report.count == FTS_MAX_TOUCHES, "ten contacts is the ceiling");
        uint8_t extra[8];
        event(extra, 0x13, 15, FTS_TOUCH_FINGER, 9000, 9000, 0);   /* an unused 4-bit id */
        script_reset();
        script_reply(extra, sizeof extra, 1, 1);
        check(otp_poll(&st) == OTP_ERR_TIMEOUT, "an eleventh contact is refused");
        check(st.full_rejects == 1 && st.report.count == FTS_MAX_TOUCHES,
              "it is counted and changes nothing");
    }

    /* ---- I. palm rejection comes from the type mask, not the pipeline ---------- */
    script_reset();
    {
        struct otp_state st = state_of();
        st.type_mask = OTR_TYPE_FINGER;
        script_healthy_reset();
        check(otp_bringup(&st) == OTP_OK, "the controller is up for this scenario");
        otp_start(&st);
        uint8_t palm[8];
        event(palm, 0x13, 1, FTS_TOUCH_PALM, 3000, 3000, 0);
        script_reset();
        script_reply(palm, sizeof palm, 1, 1);
        check(otp_poll(&st) == OTP_OK, "a palm event still parses");
        check(st.report.count == 0, "but a finger-only mask drops it");
        check(st.point_events == 1, "the pipeline counted the event, not the report");
    }

    if (failures) { printf("touch-pipeline: %d checks failed\n", failures); return 1; }
    printf("touch-pipeline: all checks passed\n");
    return 0;
}
