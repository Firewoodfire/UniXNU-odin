/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * odin (SM8350) touch bring-up and polling pipeline: the firmware-side sequence that turns raw
 * FocalTech FIFO bytes into the contact report a HID consumer reads.
 *
 * It composes three layers that already exist and are individually tested - the GENI bus glue
 * (OdinTouchBus), the controller protocol (FtsProtocol) and the report front-end (OdinTouchReport) -
 * and adds the part none of them owns: the order. The order is not invented here. It follows
 * Inkypen79/kernel_xiaomi_odin @ a8182d2e0fe29a8fbd78fae66a6b1818a5df205f,
 * drivers/input/touchscreen/fts_spi/, which this port read directly:
 *
 *   fts.c:5417-5465   fts_init(): system reset first. Only if the reset *fails* does the driver
 *                     switch the bus to SPI4 mode, wait, and read the chip id three times - that is
 *                     the "is a panel even attached" branch, not a start-of-day identity check.
 *                     When the reset succeeds it reads the 208-byte system information block.
 *   ftsCore.c:85-146  fts_system_reset(): interrupts disabled, reset line low 10 ms then high (or
 *                     the SYSTEM_RESET register write when there is no reset GPIO), then poll the
 *                     FIFO for the controller-ready event, up to RETRY_SYSTEM_RESET attempts.
 *   ftsCore.c:237     the ready event is matched as a whole byte, EVT_ID_CONTROLLER_READY 0x03.
 *                     Seeing it while waiting for something else means the IC reset itself, and the
 *                     driver marks the system as reset so the features get re-applied.
 *   ftsCore.c:338-355 setScanMode(): the frame {0xA0, mode, settings}, two bytes for low power.
 *                     Sensing is switched with the active mode and 0x01, off with 0x00
 *                     (fts.c:1277-1307, 1732-1734).
 *   fts.c:4836-4855   the event batch: walk events_remaining + 1 records, stop at EVT_ID_NOEVENT,
 *                     dispatch on (byte >> 4), and remember the last id to drop repeated user
 *                     reports.
 *
 * Why the ordering was worth chasing. An earlier draft of the protocol layer matched the ready
 * event with (byte >> 4) == 0x03, which accepts 0x30 - a leave-point event - and rejects the real
 * 0x03, so a successful reset would have looked like a timeout. The vendor comparison is a whole
 * byte, and package/FtsProtocolTests.c now pins both directions.
 *
 * The chip id is still read, but where the vendor reads it: on the failed-reset path. The result
 * decides between "no panel" and "panel without firmware", which is a different action for the
 * caller: the second one is the flash-burn path in FtsProtocol.h, and its .ftb image is still
 * missing from this port (see FACTS.md).
 */
#ifndef ODIN_TOUCH_PIPELINE_H
#define ODIN_TOUCH_PIPELINE_H

#include <stdint.h>

#include "FtsProtocol.h"
#include "OdinTouchReport.h"

#define OTP_OK           0
#define OTP_ERR_PARAM (-22)
#define OTP_ERR_BUS    (-5)      /* the serial engine failed */
#define OTP_ERR_TIMEOUT (-110)   /* the controller never announced itself ready */
#define OTP_ERR_NODEV  (-19)     /* no chip identity on the bus: no panel, or no power */
#define OTP_ERR_NOFW   (-2)      /* panel present, firmware missing: the burn path is required */
#define OTP_ERR_REINIT (-111)    /* the IC reset under us; the caller must bring up again */

/* The batch loop bound. The FIFO is 32 events deep and 10 contacts are reported at once, so one
 * call drains what a single frame can produce; the bound stops a controller that keeps answering
 * with a full batch from spinning here forever. */
#define OTP_MAX_BATCHES 8u

struct otp_board_io {
    struct fts_bus *bus;
    void *reset_ctx;
    void (*reset_pulse)(void *ctx);   /* assert low 10 ms, release high (ftsCore.c:105-110) */
    void (*irq_disable)(void *ctx);   /* fts_disableInterruptNoSync() before the reset */
};

struct otp_state {
    struct otp_board_io io;
    struct otr_report report;
    struct otr_placement placement;
    uint32_t type_mask;

    uint8_t chip_id[2];
    uint8_t sys_info[FTS_SYS_INFO_SIZE];
    unsigned sys_info_read;

    int sensing;        /* the scan mode command for active sensing was accepted */
    int brought_up;     /* a reset completed and the system information block was read */
    int no_firmware;    /* reset failed but the chip identified itself */
    int needs_reinit;   /* a controller-ready event arrived mid-stream */

    /* Evidence for the device log. */
    unsigned reset_attempts;
    unsigned chip_id_reads;
    unsigned batches, events, point_events, other_events, error_events, terminators;
    unsigned full_rejects;
    int last_status;
    const char *failure;
};

/* Steps, each one the vendor's step. The caller owns the reset line and the interrupt, so bring-up
 * is the only function that touches them. */
int otp_bringup(struct otp_state *state);
int otp_start(struct otp_state *state);
int otp_stop(struct otp_state *state);

/* Drain the FIFO into the report. Returns OTP_OK when at least one event reached the report,
 * OTP_ERR_TIMEOUT when the controller reported nothing, or OTP_ERR_REINIT / OTP_ERR_BUS. The
 * report stays readable in every case: contacts seen before an empty batch remain down until they
 * are released, exactly as the driver's frame handling does. */
int otp_poll(struct otp_state *state);

/* Pure: map a raw FIFO byte onto the point event id the report layer expects.
 * Returns 0 for bytes that are not point events. */
uint32_t otp_point_id(uint8_t raw);

/* Pure: is this byte the terminator the batch loop stops at? */
int otp_is_no_event(uint8_t raw);

#endif /* ODIN_TOUCH_PIPELINE_H */
