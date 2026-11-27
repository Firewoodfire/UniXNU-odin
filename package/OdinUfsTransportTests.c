/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host tests for OdinUfsTransport.c: a scripted UFS host controller, a fake DMA region and a
 * monotonic clock, so the adoption order, the descriptor bytes, the completion policy and the
 * write-window policy can all be asserted without a device.
 *   cc -std=c11 -Wall -Wextra -Werror -I . -o /tmp/ufs-tests OdinUfsTransport.c OdinUfsTransportTests.c
 */
#include <stdio.h>
#include <string.h>

#include "OdinUfsTransport.h"

#define DMA_BASE 0x8f000000ULL      /* any 4 KiB aligned physical base for the mock */
#define HC_WORDS 0x100u

static uint8_t g_dma[UB_DMA_BYTES];
static uint32_t g_hc[HC_WORDS];
static uint64_t g_now;
static unsigned g_nwr;
static struct { uint32_t off, value; } g_wlog[64];
static unsigned g_clean_calls, g_inval_calls;
static uint64_t g_clean_span, g_inval_span;
static unsigned g_hook_calls, g_hook_at;
static int g_hook_fails;
static int failures;

/* Controller behaviour for the transfer currently in flight. */
static struct {
    int ring, db_reads, never_complete, fatal_after_ring;
    uint8_t ocs;                    /* the status byte written on completion */
    const uint8_t *rsp;             /* 512-byte response block, or NULL for all zero */
    int sticky_stop;                /* the request list refuses to stop */
} dev;

static void fail(const char *what) { printf("FAIL: %s\n", what); failures++; }
static void check(int c, const char *what) { if (!c) fail(what); }

static void reset_mocks(void)
{
    memset(g_dma, 0, sizeof g_dma);
    memset(g_hc, 0, sizeof g_hc);
    memset(&dev, 0, sizeof dev);
    dev.ocs = 0u;
    g_now = 1000u;
    g_nwr = 0;
    g_clean_calls = g_inval_calls = 0;
    g_clean_span = g_inval_span = 0;
    g_hook_calls = 0;
    g_hook_at = 0;
    g_hook_fails = 0;
}

static uint32_t rd(void *ctx, uint32_t off)
{
    (void)ctx;
    if (off == UB_R_DB && dev.ring) {
        dev.db_reads++;
        if (dev.never_complete) return 1u;
        if (dev.db_reads == 1) return 1u;          /* the controller really did take the slot */
        /* completion: publish the status byte and the response block */
        g_dma[8] = dev.ocs;
        if (dev.rsp) memcpy(g_dma + UB_UCD_OFFSET + UB_RSP_OFFSET, dev.rsp, 512u);
        return 0u;
    }
    if (off == UB_R_IS && dev.ring && dev.fatal_after_ring) return g_hc[off / 4u] | UB_FATAL_STATUS;
    if (off == UB_R_RSR && dev.sticky_stop) return 1u;
    if (off / 4u < HC_WORDS) return g_hc[off / 4u];
    return 0u;
}

static void wr(void *ctx, uint32_t off, uint32_t value)
{
    (void)ctx;
    if (g_nwr < sizeof g_wlog / sizeof g_wlog[0]) { g_wlog[g_nwr].off = off; g_wlog[g_nwr].value = value; }
    g_nwr++;
    if (off == UB_R_IS) { g_hc[off / 4u] &= ~value; return; }   /* write-1-to-clear */
    if (off / 4u < HC_WORDS) g_hc[off / 4u] = value;
    if (off == UB_R_DB && value == 1u) dev.ring = 1;
    if (off == UB_R_RSR && value == 1u) g_hc[UB_R_HCS / 4] |= UB_HCS_LIST_READY;
}

static void barrier(void *ctx) { (void)ctx; }

static uint8_t *map(void *ctx, uint64_t phys, uint64_t bytes)
{
    (void)ctx;
    return (phys == DMA_BASE && bytes <= UB_DMA_BYTES) ? g_dma : NULL;
}

static void clean(void *ctx, uint8_t *v, uint64_t bytes)
{
    (void)ctx; (void)v;
    g_clean_calls++;
    g_clean_span = bytes;
}

static void invalidate(void *ctx, uint8_t *v, uint64_t bytes)
{
    (void)ctx; (void)v;
    g_inval_calls++;
    g_inval_span = bytes;
}

static void delay(void *ctx, unsigned us) { (void)ctx; g_now += us; }
static uint64_t now(void *ctx) { (void)ctx; return g_now++; }   /* advances, so loops terminate */

static int hook(void *ctx, uint64_t dma, uint64_t bytes)
{
    (void)ctx;
    g_hook_calls++;
    g_hook_at = g_nwr;
    return (dma != DMA_BASE || bytes != UB_DMA_BYTES || g_hook_fails) ? -1 : 0;
}

static struct ut_host host_of(void)
{
    struct ut_host h;
    memset(&h, 0, sizeof h);
    h.io = (struct ut_io){ NULL, rd, wr, barrier, NULL, map, clean, invalidate, NULL, delay, NULL, now,
                           NULL, hook };
    return h;
}

static int write_at(unsigned index, uint32_t off, uint32_t value)
{
    return index < g_nwr && g_wlog[index].off == off && g_wlog[index].value == value;
}

static void arm_firmware_list(void)
{
    g_hc[UB_R_UTRLBA / 4] = (uint32_t)DMA_BASE;
    g_hc[UB_R_UTRLBAU / 4] = (uint32_t)(DMA_BASE >> 32);
}

/* The GCC state the guard expects: domain powered, AXI running, AHB enabled but hardware-gated. */
#define GDSC_ON 0x80000000u
#define AXI_ON 0x00000011u
#define AHB_GATED 0x80000003u

static int adopt_ready(struct ut_host *h)
{
    arm_firmware_list();
    return ut_adopt(h, GDSC_ON, AXI_ON, AHB_GATED);
}

static void fill_response(uint8_t *rsp, uint8_t type, uint8_t lun, uint8_t tag)
{
    memset(rsp, 0, 512);
    rsp[0] = type;
    rsp[2] = lun;
    rsp[3] = tag;
}

int main(void)
{
    static uint8_t rsp[512];
    static uint8_t dst[8192];
    struct ut_host h;

    /* ---- pure gates --------------------------------------------------------------- */
    check(ub_transport_ready(), "the board header reports the transport inputs complete");
    check(!ut_gate_clocks(0u, AXI_ON, AHB_GATED), "an unpowered domain refuses");
    check(!ut_gate_clocks(GDSC_ON, 0x80000011u, AHB_GATED), "AXI reporting CLK_OFF refuses");
    check(!ut_gate_clocks(GDSC_ON, AXI_ON, 0u), "an AHB branch with its enable clear refuses");
    check(ut_gate_clocks(GDSC_ON, AXI_ON, AHB_GATED),
          "AHB CLK_OFF under hardware gating still allows the probe (measured 0x80000003)");
    check(ut_range_ok(0xffffffffULL - 30u, 31u), "a range ending exactly at the LBA limit is fine");
    check(!ut_range_ok(0xffffffffULL - 30u, 32u), "one block past it is not");
    check(!ut_range_ok(0u, 0u), "an empty range is refused");

    /* ---- descriptor bytes -------------------------------------------------------- */
    static uint8_t slot[UB_UCD_OFFSET + UB_PRDT_OFFSET + 64];
    memset(slot, 0xa5, sizeof slot);
    check(ut_build_utrd(slot, DMA_BASE, 2u, 4096u) == UT_OK, "a read descriptor builds");
    check(ut_get_le32(slot + 0) == (UT_UTRD_VALID | (2u << 25)), "valid bit and direction");
    check(ut_get_le32(slot + 4) == 0u && ut_get_le32(slot + 12) == 0u, "reserved words stay zero");
    check(ut_get_le32(slot + 8) == 0x0fu, "header status word starts as never-completed");
    check(ut_get_le32(slot + 16) == (uint32_t)(DMA_BASE + UB_UCD_OFFSET) &&
          ut_get_le32(slot + 20) == (uint32_t)((DMA_BASE + UB_UCD_OFFSET) >> 32),
          "the command UPIU address is split over two words");
    check(ut_get_le32(slot + 24) == ((512u >> 2) | ((UB_RSP_OFFSET >> 2) << 16)),
          "data segment size and response offset are word-shifted into one word");
    check(ut_get_le32(slot + 28) == (1u | ((UB_PRDT_OFFSET >> 2) << 16)),
          "one PRDT entry and its offset");
    uint64_t data_phys = DMA_BASE + UB_DATA_OFFSET;
    check(ut_get_le32(slot + UB_UCD_OFFSET + UB_PRDT_OFFSET) == (uint32_t)data_phys &&
          ut_get_le32(slot + UB_UCD_OFFSET + UB_PRDT_OFFSET + 4) == (uint32_t)(data_phys >> 32) &&
          ut_get_le32(slot + UB_UCD_OFFSET + UB_PRDT_OFFSET + 12) == 4095u,
          "the PRDT entry covers exactly the requested bytes, minus one");

    memset(slot, 0xa5, sizeof slot);
    check(ut_build_utrd(slot, DMA_BASE, 0u, 0u) == UT_OK, "a no-data descriptor builds");
    check(ut_get_le32(slot + 28) == ((UB_PRDT_OFFSET >> 2) << 16), "and declares zero entries");
    check(slot[UB_UCD_OFFSET + UB_PRDT_OFFSET] == 0xa5, "so it leaves the PRDT untouched");
    check(ut_build_utrd(slot, DMA_BASE, 0u, 4096u) == UT_ERR_PARAM, "data without a direction refuses");
    check(ut_build_utrd(slot, DMA_BASE, 1u, 0u) == UT_ERR_PARAM, "a direction without data refuses");
    check(ut_build_utrd(slot, DMA_BASE, 2u, 5u) == UT_ERR_PARAM, "an unaligned length refuses");
    check(ut_build_utrd(slot, DMA_BASE, 2u, UB_DATA_MAX + 4096u) == UT_ERR_PARAM, "past the buffer refuses");

    /* ---- command and query UPIUs -------------------------------------------------- */
    uint8_t ucd[1024];
    uint8_t cdb[10] = { 0x28, 0, 0, 0, 0x2f, 0x6a, 0x00, 0, 2, 0 };
    memset(ucd, 0, sizeof ucd);
    check(ut_build_command(ucd, 0u, cdb, 10u, 2u, 8192u) == UT_OK, "a read command builds");
    check(ucd[0] == UT_UPIU_COMMAND && ucd[1] == UT_CMD_FLAGS_IN && ucd[2] == 0u && ucd[3] == 0u,
          "type, read flag, LUN and task tag");
    check(ut_get_be32(ucd + 12) == 8192u, "expected transfer length is big-endian");
    check(memcmp(ucd + 16, cdb, 10) == 0, "the CDB lands at byte 16");
    memset(ucd, 0, sizeof ucd);
    check(ut_build_command(ucd, 1u, cdb, 10u, 1u, 4096u) == UT_OK && ucd[1] == UT_CMD_FLAGS_OUT,
          "a write command carries the data-out flag");
    check(ut_build_command(ucd, 1u, cdb, 17u, 1u, 4096u) == UT_ERR_PARAM, "a 17-byte CDB refuses");
    check(ut_build_command(ucd, 1u, cdb, 10u, 0u, 4096u) == UT_ERR_PARAM, "and so does no direction with data");

    memset(ucd, 0, sizeof ucd);
    check(ut_build_query(ucd, 5u, 0x02u) == UT_OK, "a query read flag builds");
    check(ucd[0] == UT_UPIU_QUERY_REQ && ucd[3] == UT_TASK_TAG_NOP && ucd[5] == 0x01u &&
          ucd[12] == 5u && ucd[13] == 0x02u, "query fields");
    check(ut_build_query(ucd, 4u, 0x02u) == UT_ERR_PARAM, "only read-attribute and read-flag are accepted");

    /* ---- response header and sense ------------------------------------------------ */
    unsigned reason = 0;
    fill_response(rsp, 0x21, 0, 0);
    check(ut_response_header(rsp, 0x21, 0, 0, &reason) == UT_OK, "a matching header passes");
    fill_response(rsp, 0x20, 0, 0);
    check(ut_response_header(rsp, 0x21, 0, 0, &reason) == UT_ERR_PROTO && reason == UT_PROTO_TYPE,
          "wrong type is reason 1");
    fill_response(rsp, 0x21, 0, 1);
    check(ut_response_header(rsp, 0x21, 0, 0, &reason) == UT_ERR_PROTO && reason == UT_PROTO_TAG,
          "wrong task tag is reason 2");
    fill_response(rsp, 0x21, 1, 0);
    check(ut_response_header(rsp, 0x21, 0, 0, &reason) == UT_ERR_PROTO && reason == UT_PROTO_LUN,
          "wrong LUN is reason 3");
    fill_response(rsp, 0x21, 0, 0);
    rsp[10] = 0x02; rsp[11] = 0x00;                    /* 512, which is 512 - 32 too many */
    check(ut_response_header(rsp, 0x21, 0, 0, &reason) == UT_ERR_PROTO && reason == UT_PROTO_LENGTH,
          "an over-long segment is reason 4");
    fill_response(rsp, 0x21, 0, 0);
    rsp[8] = 1;                                        /* status byte present but unhandled */
    check(ut_response_header(rsp, 0x21, 0, 0, &reason) == UT_ERR_PROTO && reason == UT_PROTO_LENGTH,
          "a nonzero status-byte count is reason 4");
    check(ut_response_header(rsp, 0x21, 0, 0, NULL) == UT_ERR_PROTO, "NULL reason still refuses");

    uint8_t sense[16];
    memset(sense, 0, sizeof sense);
    sense[0] = 0x70; sense[2] = 0x05; sense[12] = 0x21; sense[13] = 0x02;
    check(ut_decode_sense(sense, 18u) == ((5u << 16) | (0x21u << 8) | 0x02u), "fixed sense decodes");
    memset(sense, 0, sizeof sense);
    sense[0] = 0x72; sense[1] = 0x03; sense[2] = 0x11; sense[3] = 0x00;
    check(ut_decode_sense(sense, 8u) == ((3u << 16) | (0x11u << 8)), "descriptor sense decodes");
    check(ut_decode_sense(sense, 2u) == 0u, "a truncated sense decodes to nothing");

    /* ---- adoption ----------------------------------------------------------------- */
    reset_mocks();
    h = host_of();
    check(ut_adopt(&h, 0u, AXI_ON, AHB_GATED) == UT_ERR_CLOCKS, "adoption refuses an unpowered host");
    check(g_nwr == 0, "and writes nothing when it does");

    reset_mocks();
    h = host_of();
    check(ut_adopt(&h, GDSC_ON, AXI_ON, AHB_GATED) == UT_ERR_NOHANDOFF, "no firmware list, no handoff");
    arm_firmware_list();
    g_hc[UB_R_UTRLBA / 4] |= 0x800u;                   /* unaligned base */
    h = host_of();
    check(ut_adopt(&h, GDSC_ON, AXI_ON, AHB_GATED) == UT_ERR_NOHANDOFF, "an unaligned list base refuses");

    reset_mocks();
    arm_firmware_list();
    g_hc[UB_R_HCS3 / 4] = 1u;                          /* firmware still owns a request */
    h = host_of();
    check(ut_adopt(&h, GDSC_ON, AXI_ON, AHB_GATED) == UT_ERR_BUSY, "an outstanding firmware request refuses");
    check(g_nwr == 0, "before anything was written");

    reset_mocks();
    arm_firmware_list();
    dev.sticky_stop = 1;
    h = host_of();
    check(ut_adopt(&h, GDSC_ON, AXI_ON, AHB_GATED) == UT_ERR_TIMEOUT, "a list that will not stop times out");
    check(g_hook_calls == 0, "and translation is never touched");

    reset_mocks();
    arm_firmware_list();
    g_hook_fails = 1;
    h = host_of();
    check(ut_adopt(&h, GDSC_ON, AXI_ON, AHB_GATED) == UT_ERR_IO, "a failed SMMU step aborts adoption");
    check(g_nwr == 2, "with only the mask and stop writes done");

    reset_mocks();
    arm_firmware_list();
    h = host_of();
    check(adopt_ready(&h) == UT_OK, "adoption succeeds on a clean handoff");
    check(h.ready && !h.poisoned, "the host is ready");
    check(h.dma_phys == DMA_BASE && h.dma_virt == g_dma && h.dma_bytes == UB_DMA_BYTES,
          "the firmware list is reused as the DMA buffer");
    check(write_at(0, UB_R_IE, 0u) && write_at(1, UB_R_RSR, 0u), "interrupts masked, then list stopped");
    check(g_hook_at == 2, "translation is settled after the stop and before the new base");
    check(write_at(2, UB_R_UTRLBA, (uint32_t)DMA_BASE) && write_at(3, UB_R_UTRLBAU, 0u),
          "request list base published");
    check(write_at(4, UB_R_IS, 0xffffffffu) && write_at(5, UB_R_RSR, 1u), "stale status cleared, then run");
    check(g_clean_calls == 1, "the whole buffer was cleaned once after zeroing");
    check(h.hcs_after & UB_HCS_LIST_READY, "and the list reported ready");

    reset_mocks();
    arm_firmware_list();
    h = host_of();
    h.io.map = NULL;
    check(ut_adopt(&h, GDSC_ON, AXI_ON, AHB_GATED) == UT_ERR_NOHANDOFF, "an unmappable list refuses");

    /* ---- NOP over the adopted list ------------------------------------------------ */
    reset_mocks();
    arm_firmware_list();
    h = host_of();
    check(adopt_ready(&h) == UT_OK, "ready for NOP");
    fill_response(rsp, UT_UPIU_NOP_RSP, 0, UT_TASK_TAG_NOP);
    dev.rsp = rsp;
    unsigned writes_before = g_nwr;
    check(ut_nop(&h) == UT_OK, "NOP completes");
    check(write_at(writes_before, UB_R_IS, 1u) && write_at(writes_before + 1, UB_R_DB, 1u),
          "completion acknowledged before the doorbell is rung");
    check(h.ocs == 0u && h.polls >= 2u && (h.doorbell_seen & 1u), "the doorbell was observed, then cleared");
    check(g_inval_calls >= 2u, "descriptor and result were both invalidated");

    reset_mocks();
    arm_firmware_list();
    h = host_of();
    adopt_ready(&h);
    fill_response(rsp, UT_UPIU_NOP_RSP, 0, 0);          /* wrong task tag */
    dev.rsp = rsp;
    check(ut_nop(&h) == UT_ERR_PROTO && h.protocol_reason == UT_PROTO_TAG, "a NOP with the wrong tag fails");
    check(h.poisoned && !h.ready, "and the host is quarantined");
    writes_before = g_nwr;
    check(ut_nop(&h) == UT_ERR_NOTCONN, "every later call refuses");
    check(g_nwr == writes_before, "without touching the controller again");

    reset_mocks();
    arm_firmware_list();
    h = host_of();
    adopt_ready(&h);
    fill_response(rsp, UT_UPIU_NOP_RSP, 0, UT_TASK_TAG_NOP);
    rsp[6] = 1;                                        /* NOP result must be zero */
    dev.rsp = rsp;
    check(ut_nop(&h) == UT_ERR_PROTO && h.protocol_reason == UT_PROTO_NOP_RESULT,
          "a nonzero NOP result is reason 7");

    reset_mocks();
    arm_firmware_list();
    h = host_of();
    adopt_ready(&h);
    dev.never_complete = 1;
    check(ut_nop(&h) == UT_ERR_TIMEOUT, "a request that never completes times out");
    check(h.poisoned, "and is quarantined rather than cancelled");
    check(g_inval_calls == 0u, "a timed-out result is never read back into the driver");

    reset_mocks();
    arm_firmware_list();
    h = host_of();
    adopt_ready(&h);
    dev.fatal_after_ring = 1;
    check(ut_nop(&h) == UT_ERR_IO, "a fatal status bit ends the transfer as an error");
    check(h.poisoned, "and quarantines");

    reset_mocks();
    arm_firmware_list();
    g_hc[UB_R_DB / 4] = 1u;                            /* busy at submit */
    h = host_of();
    adopt_ready(&h);
    check(ut_nop(&h) == UT_ERR_BUSY, "a doorbell already set at submit is busy");
    check(h.poisoned, "and still quarantines, because the state is not ours to interpret");

    reset_mocks();
    arm_firmware_list();
    h = host_of();
    adopt_ready(&h);
    fill_response(rsp, UT_UPIU_NOP_RSP, 0, UT_TASK_TAG_NOP);
    dev.rsp = rsp;
    dev.ocs = 2u;                                      /* SFR: the device reported a failure */
    check(ut_nop(&h) == UT_ERR_IO, "a nonzero OCS is an error even when the response looks right");
    check(h.ocs == 2u, "and is recorded");

    /* ---- SCSI read ---------------------------------------------------------------- */
    reset_mocks();
    arm_firmware_list();
    h = host_of();
    adopt_ready(&h);
    fill_response(rsp, UT_UPIU_SCSI_RSP, 0, 0);
    dev.rsp = rsp;
    for (unsigned i = 0; i < 8192u; ++i) g_dma[UB_DATA_OFFSET + i] = (uint8_t)(i * 7u);
    check(ut_read4k(&h, 0u, 0x2f6a00ULL, 2u, dst) == UT_OK, "READ(10) of two blocks succeeds");
    check(dst[0] == 0u && dst[100] == (uint8_t)(100 * 7u) && dst[8191] == (uint8_t)(8191 * 7u),
          "the data area was copied out");
    check(h.last_lba == 0x2f6a00ULL, "the LBA is recorded for the log");
    check(g_clean_span == UB_DATA_OFFSET + 8192u, "cleaning covered exactly the data used");

    reset_mocks();
    arm_firmware_list();
    h = host_of();
    adopt_ready(&h);
    check(ut_read4k(&h, 0u, 0ULL, UB_MAX_BLOCKS + 1u, dst) == UT_ERR_PARAM,
          "a read longer than the data area refuses");

    reset_mocks();
    arm_firmware_list();
    h = host_of();
    adopt_ready(&h);
    fill_response(rsp, UT_UPIU_SCSI_RSP, 0, 0);
    rsp[6] = 0x02;                                     /* CHECK CONDITION */
    rsp[10] = 0; rsp[11] = 20;                         /* 2 autosense info bytes + 18 sense */
    rsp[32] = 0; rsp[33] = 18;
    rsp[34 + 0] = 0x70; rsp[34 + 2] = 0x02; rsp[34 + 12] = 0x3a; rsp[34 + 13] = 0x01;
    dev.rsp = rsp;
    dev.ocs = 0u;
    check(ut_read4k(&h, 0u, 1ULL, 1u, dst) == UT_ERR_IO, "a check condition is an error");
    check(h.scsi_status == 0x0200u,
          "recorded as the two-byte big-endian status field, so CHECK CONDITION is the high byte");
    check(h.sense == ((2u << 16) | (0x3au << 8) | 1u), "with not-ready/medium-not-present decoded");

    reset_mocks();
    arm_firmware_list();
    h = host_of();
    adopt_ready(&h);
    fill_response(rsp, UT_UPIU_SCSI_RSP, 0, 0);
    rsp[1] = 0x20;                                     /* data-out residual flag with clean status */
    dev.rsp = rsp;
    check(ut_read4k(&h, 0u, 1ULL, 1u, dst) == UT_ERR_PROTO && h.protocol_reason == UT_PROTO_TRANSFER,
          "a clean status with an outstanding transfer flag is reason 6");

    /* ---- query read ---------------------------------------------------------------- */
    reset_mocks();
    arm_firmware_list();
    h = host_of();
    adopt_ready(&h);
    fill_response(rsp, UT_UPIU_QUERY_RSP, 0, UT_TASK_TAG_NOP);
    rsp[12] = 5; rsp[13] = 0x0a;
    rsp[20] = 0; rsp[21] = 0; rsp[22] = 0x10; rsp[23] = 0;   /* 0x00100000 */
    dev.rsp = rsp;
    uint32_t value = 0;
    check(ut_query_read(&h, 5u, 0x0au, &value) == UT_OK && value == 0x00001000u,
          "a query read echoes and returns its value big-endian");

    reset_mocks();
    arm_firmware_list();
    h = host_of();
    adopt_ready(&h);
    fill_response(rsp, UT_UPIU_QUERY_RSP, 0, UT_TASK_TAG_NOP);
    rsp[12] = 5; rsp[13] = 0x0b;                        /* a different descriptor */
    dev.rsp = rsp;
    check(ut_query_read(&h, 5u, 0x0au, &value) == UT_ERR_PROTO && h.protocol_reason == UT_PROTO_QUERY_ECHO,
          "a mismatched echo is reason 5 and is never read as an answer");

    reset_mocks();
    arm_firmware_list();
    h = host_of();
    adopt_ready(&h);
    fill_response(rsp, UT_UPIU_QUERY_RSP, 0, UT_TASK_TAG_NOP);
    rsp[12] = 5; rsp[13] = 0x0a; rsp[6] = 1;            /* the device refused the selector */
    dev.rsp = rsp;
    check(ut_query_read(&h, 5u, 0x0au, &value) == UT_ERR_IO, "a query RT code is an error");
    check(!h.poisoned, "but it is a valid exchange, so the host stays usable");

    /* ---- write window policy ------------------------------------------------------ */
    reset_mocks();
    arm_firmware_list();
    h = host_of();
    adopt_ready(&h);
    static uint8_t src[4096];
    memset(src, 0x5a, sizeof src);
    unsigned after_adopt = g_nwr;
    check(ut_write4k(&h, 0u, 100u, 1u, src, 0) == UT_ERR_PARAM, "no window is open yet, so no write");
    check(g_nwr == after_adopt, "and the controller was never rung");
    check(ut_open_store(&h, 1000u, 100u) == UT_OK, "the store window opens");
    check(ut_open_log(&h, 1050u, 10u) == UT_ERR_PARAM, "overlapping windows refuse");
    check(ut_open_log(&h, 5000u, 10u) == UT_OK, "a disjoint log window opens");
    check(ut_open_store(&h, 9000u, 10u) == UT_ERR_PARAM, "a window cannot be re-opened");
    check(ut_in_window(&h, 1000u, 1u) && ut_in_window(&h, 1099u, 1u) && ut_in_window(&h, 1100u, 1u) == 0,
          "the store window is half-open at its end");
    check(ut_in_window(&h, 5005u, 5u), "the log window covers its own range");
    check(ut_in_window(&h, 5005u, 6u) == 0, "and refuses one block past it");
    check(ut_write4k(&h, 1u, 1000u, 1u, src, 0) == UT_ERR_PARAM, "LUN 1 is never writable");
    fill_response(rsp, UT_UPIU_SCSI_RSP, 0, 0);
    dev.rsp = rsp;
    check(ut_write4k(&h, 0u, 1050u, 1u, src, 1) == UT_OK, "a write inside the store window succeeds");
    check(g_dma[UB_UCD_OFFSET] == UT_UPIU_COMMAND && g_dma[UB_UCD_OFFSET + 1] == UT_CMD_FLAGS_OUT,
          "the command UPIU carries the data-out flag");
    check(ut_get_be32(g_dma + UB_UCD_OFFSET + 12) == 4096u, "expected transfer length of one block");
    check(g_dma[UB_UCD_OFFSET + 17] == 0x08, "FUA sets the medium-write flag in the CDB");
    check(g_dma[UB_DATA_OFFSET] == 0x5a, "the source was staged into the data area");

    reset_mocks();
    arm_firmware_list();
    h = host_of();
    adopt_ready(&h);
    check(ut_sync_cache(&h) == UT_ERR_NOTCONN, "no window open means nothing to flush");
    check(ut_open_store(&h, 0ULL, 0ULL) == UT_ERR_PARAM, "an empty window refuses");
    check(ut_open_store(&h, 0xfffffff0ULL, 100u) == UT_ERR_PARAM, "a window past the 32-bit LBA refuses");
    check(ut_open_store(&h, 2000u, 40u) == UT_OK, "a valid window opens");
    fill_response(rsp, UT_UPIU_SCSI_RSP, 0, 0);
    dev.rsp = rsp;
    check(ut_sync_cache(&h) == UT_OK, "and flushing is now allowed");
    check(g_dma[UB_UCD_OFFSET + 16] == 0x35, "SYNCHRONIZE CACHE(10) is the opcode issued");

    /* ---- submit argument validation without touching hardware --------------------- */
    reset_mocks();
    arm_firmware_list();
    h = host_of();
    adopt_ready(&h);
    after_adopt = g_nwr;
    check(ut_submit(&h, 2u, 4096u, 0u) == UT_ERR_PARAM, "a zero timeout refuses");
    check(ut_submit(&h, 3u, 4096u, 1000u) == UT_ERR_PARAM, "an unknown direction refuses");
    check(g_nwr == after_adopt, "and neither rings the doorbell");

    /* ---- where the store and the log actually land, from the driver's own rule ------
     * Odin's measured geometry (board.toml [userdata]: first 2967552, last 61844474, 4096-byte
     * logical blocks) and the driver's numbers, so the enablement arithmetic is pinned here instead
     * of being worked out on the unit. */
    const uint64_t first = 2967552, last = 61844474;
    const uint64_t partition = last - first + 1;            /* 58876923 blocks, 224.57 GiB */
    const uint64_t data = 1048576;                          /* a 4 GiB store */
    struct ut_placement p;
    const char *why;

    check(partition == 58876923ULL, "the recorded userdata span in 4096-byte blocks");
    check(ut_place(&p, first, last, 1024, 1, data, 8ULL << 30, &why) == UT_OK, "default placement accepts");
    check(*why == 0, "and says no reason");
    check(p.reserve_blocks == 262144, "1024 MiB is 256 times 1024 four-KiB blocks");
    check(p.store_first == 60533755ULL && p.store_blocks == data, "the store ends below the reserve");
    check(p.store_first + p.store_blocks == last + 1 - p.reserve_blocks, "exactly one reserve above it");
    check(p.log_first == 61836283ULL && p.log_blocks == UT_LOG_BLOCKS, "the log owns the last 32 MiB");
    check(p.window_first == 61770747ULL && p.window_blocks == UT_LOG_BLOCKS + UT_EXPORT_BLOCKS,
          "one write window carries the export region and the log");
    check(p.store_first + p.store_blocks <= p.window_first, "store and log window do not touch");
    check(p.window_first - (p.store_first + p.store_blocks) ==
              p.reserve_blocks - UT_LOG_BLOCKS - UT_EXPORT_BLOCKS,
          "the gap is the reserve left over by the log");

    /* The refusals, in the driver's words. */
    check(ut_place(&p, first, last, 1024, 1, 0, 4096, &why) == UT_ERR_PARAM, "an empty store refuses");
    check(strcmp(why, "size") == 0, "as size");
    check(ut_place(&p, first, last, 1024, 1, partition - 262144 + 1, 4096, &why) == UT_ERR_PARAM,
          "a store that reaches into the reserve refuses");
    check(strcmp(why, "size") == 0, "again as size");
    check(ut_place(&p, first, last, 1024, 1, partition - 262144, 4096, &why) == UT_ERR_PARAM,
          "the largest store leaves nothing below for the root image");
    check(strcmp(why, "overlaps the root image") == 0, "and says so");
    check(ut_place(&p, first, last, 128, 1, data, 4096, &why) == UT_ERR_PARAM,
          "128 MiB of reserve cannot hold a 288 MiB log");
    check(strcmp(why, "reserve too small for the log") == 0, "with the log's own reason");
    check(ut_place(&p, first, last, 0, 1, data, 4096, &why) == UT_ERR_PARAM,
          "a zero reserve refuses while the log is on");
    check(ut_place(&p, last, first, 1024, 1, data, 4096, &why) == UT_ERR_PARAM,
          "an inverted span refuses");
    check(ut_place(&p, first, last, 99999, 1, data, 8ULL << 30, &why) == UT_OK,
          "an out-of-range reserve falls back to the default");
    check(p.reserve_blocks == 262144, "the same 1024 MiB, not 99999 MiB");
    check(ut_place(&p, first, last, 0, 0, data, 4096, &why) == UT_OK,
          "with the log off a zero reserve gives the partition to Data");
    check(p.reserve_blocks == 0 && p.log_blocks == 0 && p.window_blocks == 0, "and opens no log window");

    /* The placement must actually satisfy the window policy the transport enforces at write time. */
    reset_mocks();
    arm_firmware_list();
    h = host_of();
    adopt_ready(&h);
    check(ut_place(&p, first, last, 1024, 1, data, 8ULL << 30, &why) == UT_OK, "placement for the host");
    check(ut_open_store(&h, p.store_first, p.store_blocks) == UT_OK, "the store opens");
    check(ut_open_log(&h, p.window_first, p.window_blocks) == UT_OK, "the log window opens");
    check(ut_in_window(&h, p.store_first, 1u), "the store's first block is writable");
    check(ut_in_window(&h, p.store_first + p.store_blocks - 1, 1u), "and its last");
    check(!ut_in_window(&h, p.store_first + p.store_blocks, 1u), "one past it is not");
    check(ut_in_window(&h, p.window_first, 1u), "the export region is writable");
    check(ut_in_window(&h, p.log_first, UT_LOG_BLOCKS), "so is the whole log");
    check(!ut_in_window(&h, p.window_first - 1, 1u), "and the gap between them is not");

    if (failures) { printf("ufs-transport: %d checks failed\n", failures); return 1; }
    printf("ufs-transport: all checks passed\n");
    return 0;
}
