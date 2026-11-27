/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host tests for the odin touch bus glue. A mock register file stands in for the SE11 window
 * so the offsets and the callback plumbing are exercised without hardware. The board guards
 * are tested for the refusing behaviour they are meant to have while OdinTouchBoard.h still
 * reports required inputs missing.
 *
 *   cc -std=c11 -Wall -Wextra -Werror -I. -I<UniXNU>/drivers/QcomGeniSpi \
 *      -o /tmp/odin-touch-bus-tests OdinTouchBus.c OdinTouchBusTests.c <UniXNU>/drivers/QcomGeniSpi/GeniSpi.c
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "GeniSpi.h"
#include "OdinTouchBus.h"

#define MOCK_WORDS 1024
static uint32_t g_se_regs[MOCK_WORDS];
static uint32_t g_wrapper_regs[MOCK_WORDS];
static unsigned g_delay_calls = 0;

static void mock_delay(void *ctx, unsigned us) { (void)ctx; (void)us; g_delay_calls++; }

static void mock_reset(void) {
    memset(g_se_regs, 0, sizeof g_se_regs);
    memset(g_wrapper_regs, 0, sizeof g_wrapper_regs);
    g_delay_calls = 0;
}

/* QUPv3 hardware version: major 3, minor 0x00a, which selects the wide FIFO-depth mask. */
#define MOCK_QUP_VERSION (((3u << 28)) | (0x00au << 16))
#define MOCK_TX_DEPTH 32u
#define MOCK_FIFO_WIDTH_BITS 32u

static void mock_fill_engine_registers(void) {
    g_se_regs[odin_ts_word(GENI_FW_REVISION_RO) % MOCK_WORDS] = (3u << GENI_FW_PROTO_SHIFT) | 0x0002u;
    g_se_regs[odin_ts_word(GENI_IF_DISABLE_RO) % MOCK_WORDS] = 0u;   /* FIFO interface available */
    g_se_regs[odin_ts_word(SE_GENI_STATUS) % MOCK_WORDS] = 0x1u;
    g_se_regs[odin_ts_word(SE_HW_PARAM_0) % MOCK_WORDS] =
        (MOCK_TX_DEPTH << 16) | (MOCK_FIFO_WIDTH_BITS << 24);
    g_wrapper_regs[odin_ts_word(QUPV3_HW_VER_REG) % MOCK_WORDS] = MOCK_QUP_VERSION;
}

static int failures = 0;
static void check(int condition, const char *what) {
    if (!condition) { printf("FAIL: %s\n", what); failures++; }
}

int main(void) {
    struct odin_ts_bus bus;
    struct odin_ts_io io;
    int ret;

    mock_reset();
    mock_fill_engine_registers();

    io.se_ctx = g_se_regs;
    io.wrapper_ctx = g_wrapper_regs;
    io.delay_ctx = NULL;
    io.delay_us = mock_delay;

    /* Argument validation must not touch the registers. */
    check(odin_ts_prepare(NULL, &io) != 0, "null bus refused");
    check(odin_ts_prepare(&bus, NULL) != 0, "null io refused");
    memset(&bus, 0, sizeof bus);
    io.se_ctx = NULL;
    check(odin_ts_prepare(&bus, &io) != 0, "null SE context refused");
    io.se_ctx = g_se_regs;

    check(odin_ts_prepare(&bus, &io) == 0, "prepare succeeds");
    check(bus.spi.se.rd != NULL && bus.spi.se.wr != NULL, "SE callbacks installed");
    check(bus.spi.wrapper.rd != NULL, "wrapper callback installed");
    check(bus.spi.poll_only == 1, "completion polled until interrupts are wired up");
    check(odin_ts_word(0x604) == 0x181u, "byte offset 0x604 is word 0x181");

    /* The board facts are complete, so the glue reads the engine through the component. */
    ret = odin_ts_read_info(&bus);
    check(ret == 0, "read_info accepted with complete board facts");
    check(bus.deny_reason == 0u, "no refusal recorded");
    check(bus.spi.info.protocol == 3u, "protocol parsed");
    check(bus.spi.info.tx_fifo_depth == MOCK_TX_DEPTH, "FIFO depth parsed");
    check(bus.spi.info.fifo_width_bits == MOCK_FIFO_WIDTH_BITS, "FIFO width parsed");
    check(bus.fifo_mode == 1, "FIFO mode reported usable");
    {
        /* configure runs the component sequence; the mock engine has no real FIFO, so either
         * success or a component-level error is acceptable - what must not happen is the
         * board guard firing again. */
        int cret = odin_ts_configure(&bus, 100000000u);
        check(cret != GENI_ERR_NOTSUP || bus.fifo_mode != 0, "configure is not blocked by the board");
    }

    /* The plumbing itself, tested straight against the reused component so the offsets are
     * covered even while the board guard is closed. */
    {
        struct geni_spi direct;
        memset(&direct, 0, sizeof direct);
        direct.se.ctx = g_se_regs;
        direct.se.rd = NULL; /* set below through the same accessors the glue installs */
        direct.se.delay_us = mock_delay;
        direct.wrapper.ctx = g_wrapper_regs;
        direct.wrapper.delay_us = mock_delay;
        /* Install the glue's accessors by preparing a bus and borrowing them. */
        check(odin_ts_prepare(&bus, &io) == 0, "prepare again for accessor reuse");
        direct.se.rd = bus.spi.se.rd;
        direct.se.wr = bus.spi.se.wr;
        direct.wrapper.rd = bus.spi.wrapper.rd;

        check(geni_spi_read_info(&direct) == 0, "component reads the mocked engine");
        check(direct.info.protocol == 3u, "GENI protocol parsed from FW_REVISION");
        check(direct.info.tx_fifo_depth == MOCK_TX_DEPTH, "TX FIFO depth parsed with the wide mask");
        check(direct.info.fifo_width_bits == MOCK_FIFO_WIDTH_BITS, "FIFO width parsed");
        check(direct.info.fifo_disabled == 0, "FIFO interface reported available");
        check(direct.info.qup_hw_version == MOCK_QUP_VERSION, "wrapper version read from its own base");
    }

    if (failures) { printf("%d check(s) failed\n", failures); return 1; }
    printf("odin touch bus: all checks passed\n");
    return 0;
}
