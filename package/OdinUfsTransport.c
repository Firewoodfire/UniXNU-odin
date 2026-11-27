/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Each numbered comment below cites the reviewed reference: ShengUfs at
 * e2b32cc429e8cf1501161c1d8c517f8994ceb9b2. `RC` = RootCommands.h, `TP` = TransferPoll.h,
 * `TL` = RootTransportLayout.h, `NU` = NativeUfs.cpp.
 */
#include "OdinUfsTransport.h"

#include <stddef.h>
#include <string.h>

/* [V] TP:19 completion is polled with 2 microsecond pacing. */
#define UT_POLL_US 2u
/* [V] NU:366-368 the stop poll is 10000 iterations of 10 microseconds. */
#define UT_STOP_TRIES 10000u
#define UT_STOP_US 10u
/* [V] NU:375 the request-list-ready wait is bounded at 100000 microseconds. */
#define UT_READY_US 100000u
#define UT_READY_POLL_US 100u

int ut_gate_clocks(uint32_t gdsc_status, uint32_t axi_cfg, uint32_t ahb_cfg)
{
    /* [V] NU:196-197 powered = GDSCR bit31; busClocks = AXI not halted, and both enables set.
     * AHB may legitimately report CLK_OFF under hardware gating, so only its enable is tested. */
    int powered = (gdsc_status & 0x80000000u) != 0;
    int bus = !(axi_cfg & 0x80000000u) && (ahb_cfg & 1u) && (axi_cfg & 1u);
    return powered && bus;
}

int ut_range_ok(uint64_t lba, uint32_t blocks)
{
    /* [V] RC:243 READ(10)/WRITE(10) carry a 32-bit LBA, so the range must not reach past it. */
    return blocks && lba <= 0xffffffffULL - (blocks - 1ULL);
}

void ut_put_le32(uint8_t *at, uint32_t v)
{
    at[0] = (uint8_t)v; at[1] = (uint8_t)(v >> 8); at[2] = (uint8_t)(v >> 16); at[3] = (uint8_t)(v >> 24);
}

uint32_t ut_get_le32(const uint8_t *at)
{
    return (uint32_t)at[0] | ((uint32_t)at[1] << 8) | ((uint32_t)at[2] << 16) | ((uint32_t)at[3] << 24);
}

void ut_put_be32(uint8_t *at, uint32_t v)
{
    /* [V] RC:16-22 the UPIU payload is big-endian on the wire. */
    at[0] = (uint8_t)(v >> 24); at[1] = (uint8_t)(v >> 16); at[2] = (uint8_t)(v >> 8); at[3] = (uint8_t)v;
}

uint32_t ut_get_be32(const uint8_t *at)
{
    return ((uint32_t)at[0] << 24) | ((uint32_t)at[1] << 16) | ((uint32_t)at[2] << 8) | (uint32_t)at[3];
}

static uint32_t ut_rd(struct ut_host *h, uint32_t off) { return h->io.rd(h->io.mmio_ctx, off); }

static void ut_wr(struct ut_host *h, uint32_t off, uint32_t value)
{
    h->io.wr(h->io.mmio_ctx, off, value);
    if (h->io.barrier) h->io.barrier(h->io.mmio_ctx);
}

static void ut_zero(struct ut_host *h, uint8_t *at, uint64_t bytes)
{
    memset(at, 0, (size_t)bytes);
    if (h->io.clean) h->io.clean(h->io.mem_ctx, at, bytes);   /* [V] NU:349-350 zero then clean */
}

int ut_build_utrd(uint8_t *slot, uint64_t dma_phys, uint32_t direction, uint32_t data_bytes)
{
    /* [V] RC:36 direction must agree with the length: no data means direction 0, data means 1 or 2,
     * and the length must be a whole number of words because the PRDT is word-sized. */
    if (data_bytes > UB_DATA_MAX || (data_bytes & 3u)) return UT_ERR_PARAM;
    if (data_bytes ? (direction != 1u && direction != 2u) : direction != 0u) return UT_ERR_PARAM;

    uint8_t *ucd = slot + UB_UCD_OFFSET;
    memset(slot, 0, 32);                       /* [V] RC:61-63 the descriptor is eight words */
    ut_put_le32(slot + 0, UT_UTRD_VALID | (direction << UT_UTRD_DIR_SHIFT)); /* [V] RC:64 */
    ut_put_le32(slot + 8, 0x0fu);                                            /* [V] RC:65 */
    uint64_t ucd_phys = dma_phys + UB_UCD_OFFSET;
    ut_put_le32(slot + 16, (uint32_t)ucd_phys);                              /* [V] RC:66-67 */
    ut_put_le32(slot + 20, (uint32_t)(ucd_phys >> 32));
    ut_put_le32(slot + 24, (512u >> 2) | ((UB_RSP_OFFSET >> 2) << 16));       /* [V] RC:68 */
    ut_put_le32(slot + 28, (data_bytes ? 1u : 0u) | ((UB_PRDT_OFFSET >> 2) << 16)); /* [V] RC:69 */

    if (data_bytes) {
        /* [V] RC:70-77 one entry, and its size field is the byte count minus one. */
        uint64_t data_phys = dma_phys + UB_DATA_OFFSET;
        uint8_t *prd = ucd + UB_PRDT_OFFSET;
        ut_put_le32(prd + 0, (uint32_t)data_phys);
        ut_put_le32(prd + 4, (uint32_t)(data_phys >> 32));
        ut_put_le32(prd + 8, 0u);
        ut_put_le32(prd + 12, data_bytes - 1u);
    }
    return UT_OK;
}

int ut_build_command(uint8_t *ucd, uint8_t lun, const uint8_t *cdb, unsigned cdb_len,
                     uint32_t direction, uint32_t data_bytes)
{
    /* [V] RC:167-168 */
    if (!cdb || !cdb_len || cdb_len > 16 || data_bytes > UB_DATA_MAX || direction > 2u ||
        (data_bytes & 3u) || (data_bytes ? !direction : direction))
        return UT_ERR_PARAM;

    ucd[0] = UT_UPIU_COMMAND;                                   /* [V] RC:171 */
    ucd[1] = direction == 2u ? UT_CMD_FLAGS_IN : direction == 1u ? UT_CMD_FLAGS_OUT : 0u; /* [V] RC:172 */
    ucd[2] = lun;                                               /* [V] RC:173 */
    ucd[3] = 0u;                                                /* [V] NU:397 task tag 0 for SCSI */
    ut_put_be32(ucd + 12, data_bytes);                          /* [V] RC:174 expected transfer length */
    for (unsigned i = 0; i < cdb_len; ++i) ucd[16 + i] = cdb[i]; /* [V] RC:175-177 */
    return UT_OK;
}

int ut_build_query(uint8_t *ucd, uint8_t opcode, uint8_t idn)
{
    /* [V] RC:212-222 only these two query opcodes are used by the porting path. */
    if (opcode != 3u && opcode != 5u) return UT_ERR_PARAM;
    ucd[0] = UT_UPIU_QUERY_REQ;
    ucd[3] = UT_TASK_TAG_NOP;
    ucd[5] = 0x01u;                     /* [V] RC:219 standard read request */
    ucd[12] = opcode;
    ucd[13] = idn;
    return UT_OK;
}

static void ut_refuse(unsigned *reason, unsigned why)
{
    if (reason) *reason = why;
}

int ut_response_header(const uint8_t *rsp, uint8_t type, uint8_t lun, uint8_t tag, unsigned *reason)
{
    /* [V] RC:135-144 all four checks, in the reference's order, before any status byte is read. */
    if (reason) *reason = 0u;   /* a caller that only wants pass/fail may pass NULL */
    if (rsp[0] != type) { ut_refuse(reason, UT_PROTO_TYPE); return UT_ERR_PROTO; }
    if (rsp[3] != tag) { ut_refuse(reason, UT_PROTO_TAG); return UT_ERR_PROTO; }
    if (rsp[2] != lun) { ut_refuse(reason, UT_PROTO_LUN); return UT_ERR_PROTO; }
    unsigned length = ((unsigned)rsp[10] << 8) | rsp[11];
    if (rsp[8] || length > 512u - 32u) { ut_refuse(reason, UT_PROTO_LENGTH); return UT_ERR_PROTO; }
    return UT_OK;
}

uint32_t ut_decode_sense(const uint8_t *sense, unsigned sense_len)
{
    /* [V] RC:192-195 fixed and descriptor formats, nothing else is decoded. */
    if (sense_len >= 14u && (((sense[0] & 0x7fu) == 0x70u) || ((sense[0] & 0x7fu) == 0x71u)))
        return ((uint32_t)(sense[2] & 15u) << 16) | ((uint32_t)sense[12] << 8) | sense[13];
    if (sense_len >= 4u && (((sense[0] & 0x7fu) == 0x72u) || ((sense[0] & 0x7fu) == 0x73u)))
        return ((uint32_t)(sense[1] & 15u) << 16) | ((uint32_t)sense[2] << 8) | sense[3];
    return 0u;
}

static uint32_t ut_completed_ocs(struct ut_host *h)
{
    /* [V] RC:8-11 invalidate only the descriptor, then read its status word. */
    if (h->io.invalidate) h->io.invalidate(h->io.mem_ctx, h->dma_virt, 64u);
    return ut_get_le32(h->dma_virt + 8) & 0xffu;
}

/* [V] TP:10-28 single-slot completion policy: observe the doorbell and the interrupt status,
 * refuse on any fatal bit, and treat a doorbell that went and came back as needing proof from OCS. */
static int ut_poll(struct ut_host *h, uint32_t timeout_us, uint64_t *deadline_out)
{
    uint64_t deadline = h->io.now_us(h->io.time_ctx) + timeout_us;
    *deadline_out = deadline;
    for (;;) {
        h->polls++;
        uint32_t doorbell = ut_rd(h, UB_R_DB);
        h->doorbell_seen |= doorbell;
        h->interrupt_seen |= ut_rd(h, UB_R_IS);
        if (h->interrupt_seen & UB_FATAL_STATUS) return UT_ERR_IO;
        if (!(doorbell & 1u)) {
            h->ocs = ut_completed_ocs(h);
            /* [V] TP:21-23 a zero doorbell alone proves nothing; OCS different from 0xf does. */
            if (h->ocs != UT_OCS_NEVER) return UT_OK;
        }
        if (h->io.now_us(h->io.time_ctx) >= deadline) return UT_ERR_TIMEOUT;
        if (h->io.delay_us) h->io.delay_us(h->io.delay_ctx, UT_POLL_US);
    }
}

static void ut_poison(struct ut_host *h, const char *why)
{
    /* [V] RC:39-48,89-94 no cancel, no reset, no retry: the controller may still own the buffer. */
    h->poisoned = 1;
    h->ready = 0;
    h->failure = why;
}

int ut_submit(struct ut_host *h, uint32_t direction, uint32_t data_bytes, uint32_t timeout_us)
{
    if (!timeout_us || data_bytes > UB_DATA_MAX || (data_bytes & 3u) ||
        (data_bytes ? (direction != 1u && direction != 2u) : direction != 0u))
        return UT_ERR_PARAM;                                   /* [V] RC:36-37 */
    if (h->poisoned || !h->ready) return UT_ERR_NOTCONN;        /* [V] RC:38 */
    if (ut_rd(h, UB_R_DB) != 0) { ut_poison(h, "doorbell busy at submit"); return UT_ERR_BUSY; }
    if (ut_rd(h, UB_R_IS) & UB_FATAL_STATUS) { ut_poison(h, "fatal status at submit"); return UT_ERR_IO; }

    h->protocol_reason = 0u;
    h->response = 0u;
    h->scsi_status = 0xffffu;
    h->sense = 0u;
    h->polls = 0u;
    h->doorbell_seen = 0u;
    h->interrupt_seen = 0u;
    h->ocs = UT_OCS_NEVER;

    uint8_t *ucd = h->dma_virt + UB_UCD_OFFSET;
    h->request_type = ucd[0];    /* [V] RC:50 the type byte is the only thing worth keeping */

    if (ut_build_utrd(h->dma_virt, h->dma_phys, direction, data_bytes) != UT_OK)
        return UT_ERR_PARAM;

    /* [V] RC:78 clean from the top of the buffer through the end of the data actually staged. */
    if (h->io.clean) h->io.clean(h->io.mem_ctx, h->dma_virt, UB_DATA_OFFSET + data_bytes);

    ut_wr(h, UB_R_IS, 1u);   /* [V] RC:79 acknowledge a previous completion, keep the error evidence */

    uint64_t deadline;
    ut_wr(h, UB_R_DB, 1u);   /* [V] RC:82 */
    int rc = ut_poll(h, timeout_us, &deadline);
    (void)deadline;
    if (rc != UT_OK) {
        ut_poison(h, rc == UT_ERR_TIMEOUT ? "completion timeout" : "fatal status during transfer");
        return rc;
    }

    /* [V] RC:96-97 the result is only valid after invalidating over it. */
    if (h->io.invalidate) h->io.invalidate(h->io.mem_ctx, h->dma_virt, UB_DATA_OFFSET + data_bytes);
    h->response = ut_get_be32(ucd + UB_RSP_OFFSET);
    return h->ocs == 0u ? UT_OK : UT_ERR_IO;                   /* [V] RC:98 */
}

int ut_nop(struct ut_host *h)
{
    /* [V] RC:146-159 the cheapest proof that the adopted list works, and it writes nothing. */
    if (h->poisoned) return UT_ERR_NOTCONN;
    if (ut_rd(h, UB_R_DB) != 0) { ut_poison(h, "doorbell busy before NOP"); return UT_ERR_BUSY; }
    if (ut_rd(h, UB_R_IS) & UB_FATAL_STATUS) { ut_poison(h, "fatal before NOP"); return UT_ERR_IO; }

    uint8_t *ucd = h->dma_virt + UB_UCD_OFFSET;
    memset(ucd, 0, 32);                       /* [V] RC:117-121 clear the request area, not the response */
    ucd[3] = UT_TASK_TAG_NOP;
    int rc = ut_submit(h, 0u, 0u, 200000u);
    if (rc != UT_OK) return rc;   /* the timeout and fatal reasons must reach the caller unchanged */

    unsigned reason = 0u;
    rc = ut_response_header(ucd + UB_RSP_OFFSET, UT_UPIU_NOP_RSP, 0u, UT_TASK_TAG_NOP, &reason);
    if (rc != UT_OK) { h->protocol_reason = reason; ut_poison(h, "NOP response header"); return rc; }
    const uint8_t *rsp = ucd + UB_RSP_OFFSET;
    if (rsp[10] || rsp[11]) { h->protocol_reason = UT_PROTO_LENGTH; ut_poison(h, "NOP length"); return UT_ERR_PROTO; }
    if (rsp[6] || rsp[7]) { h->protocol_reason = UT_PROTO_NOP_RESULT; ut_poison(h, "NOP result"); return UT_ERR_PROTO; }
    return UT_OK;
}

/* [V] RC:101-122 check-before-touch, then clear the request and PRDT area. */
static int ut_clear_ucd(struct ut_host *h)
{
    if (h->poisoned) return UT_ERR_NOTCONN;
    if (ut_rd(h, UB_R_DB) != 0) { ut_poison(h, "doorbell busy before clear"); return UT_ERR_BUSY; }
    if (ut_rd(h, UB_R_IS) & UB_FATAL_STATUS) { ut_poison(h, "fatal before clear"); return UT_ERR_IO; }
    memset(h->dma_virt + UB_UCD_OFFSET, 0, UB_PRDT_OFFSET + 16u);
    return UT_OK;
}

int ut_scsi(struct ut_host *h, uint8_t lun, const uint8_t *cdb, unsigned cdb_len,
            uint32_t direction, uint32_t data_bytes, uint32_t timeout_us)
{
    int rc = ut_clear_ucd(h);
    if (rc != UT_OK) return rc;

    uint8_t *ucd = h->dma_virt + UB_UCD_OFFSET;
    rc = ut_build_command(ucd, lun, cdb, cdb_len, direction, data_bytes);
    if (rc != UT_OK) return rc;

    rc = ut_submit(h, direction ? direction : 0u, data_bytes, timeout_us);
    if (rc != UT_OK) return rc;

    unsigned reason = 0u;
    rc = ut_response_header(ucd + UB_RSP_OFFSET, UT_UPIU_SCSI_RSP, lun, 0u, &reason);
    if (rc != UT_OK) { h->protocol_reason = reason; ut_poison(h, "SCSI response header"); return rc; }

    const uint8_t *rsp = ucd + UB_RSP_OFFSET;
    h->scsi_status = ((uint32_t)rsp[6] << 8) | rsp[7];
    uint32_t residual = ut_get_be32(rsp + 12);
    unsigned length = ((unsigned)rsp[10] << 8) | rsp[11];
    if (length) {
        unsigned sense_len = ((unsigned)rsp[32] << 8) | rsp[33];
        if (length < 2u || sense_len > length - 2u) {
            h->protocol_reason = UT_PROTO_LENGTH;
            ut_poison(h, "sense length beyond response");
            return UT_ERR_PROTO;
        }
        h->sense = ut_decode_sense(rsp + 34, sense_len);
    }
    /* [V] RC:197 a clean status with residual data or an unfinished transfer flag is a protocol
     * failure, not a success: the two bits mean the device did not do what was asked. */
    if (!h->scsi_status && ((rsp[1] & 0x60u) || residual)) {
        h->protocol_reason = UT_PROTO_TRANSFER;
        ut_poison(h, "short or overrun transfer");
        return UT_ERR_PROTO;
    }
    return h->scsi_status == 0u ? UT_OK : UT_ERR_IO;
}

int ut_query_read(struct ut_host *h, uint8_t opcode, uint8_t idn, uint32_t *value)
{
    if (!value) return UT_ERR_PARAM;
    int rc = ut_clear_ucd(h);
    if (rc != UT_OK) return rc;

    uint8_t *ucd = h->dma_virt + UB_UCD_OFFSET;
    rc = ut_build_query(ucd, opcode, idn);
    if (rc != UT_OK) return rc;

    rc = ut_submit(h, 0u, 0u, 200000u);
    if (rc != UT_OK) return rc;

    unsigned reason = 0u;
    rc = ut_response_header(ucd + UB_RSP_OFFSET, UT_UPIU_QUERY_RSP, 0u, UT_TASK_TAG_NOP, &reason);
    if (rc != UT_OK) { h->protocol_reason = reason; ut_poison(h, "query response header"); return rc; }

    const uint8_t *rsp = ucd + UB_RSP_OFFSET;
    if (rsp[10] || rsp[11]) { h->protocol_reason = UT_PROTO_LENGTH; ut_poison(h, "query length"); return UT_ERR_PROTO; }
    /* [V] RC:231 the response must echo the selector pair, or the answer is about something else. */
    if (rsp[12] != opcode || rsp[13] != idn || rsp[14] || rsp[15]) {
        h->protocol_reason = UT_PROTO_QUERY_ECHO;
        ut_poison(h, "query echo mismatch");
        return UT_ERR_PROTO;
    }
    if (rsp[6] != 0) return UT_ERR_IO;         /* [V] RC:232-234 the device refused the selector */
    *value = ut_get_be32(rsp + 20);
    return UT_OK;
}

int ut_read4k(struct ut_host *h, uint8_t lun, uint64_t lba, uint32_t blocks, void *dst)
{
    /* [V] RC:241-257 */
    if (!h->ready || !dst || blocks > UB_MAX_BLOCKS || !ut_range_ok(lba, blocks))
        return UT_ERR_PARAM;
    h->last_lba = lba;
    uint8_t cdb[10] = { 0x28u, 0u, (uint8_t)(lba >> 24), (uint8_t)(lba >> 16), (uint8_t)(lba >> 8),
                        (uint8_t)lba, 0u, (uint8_t)(blocks >> 8), (uint8_t)blocks, 0u };
    int rc = ut_scsi(h, lun, cdb, 10u, 2u, blocks * UB_LBA_BYTES, 1000000u);
    if (rc == UT_OK)
        memcpy(dst, h->dma_virt + UB_DATA_OFFSET, (size_t)blocks * UB_LBA_BYTES);
    return rc;
}

int ut_write4k(struct ut_host *h, uint8_t lun, uint64_t lba, uint32_t blocks, const void *src, int fua)
{
    /* [V] RC:293-307 the only write path: LUN 0 only, inside an opened window only. */
    if (!h->ready || !src || blocks > UB_MAX_BLOCKS || lun != 0u || !ut_range_ok(lba, blocks) ||
        !ut_in_window(h, lba, blocks))
        return UT_ERR_PARAM;
    h->last_lba = lba;
    memcpy(h->dma_virt + UB_DATA_OFFSET, src, (size_t)blocks * UB_LBA_BYTES);
    uint8_t cdb[10] = { 0x2au, (uint8_t)(fua ? 0x08u : 0u), (uint8_t)(lba >> 24), (uint8_t)(lba >> 16),
                        (uint8_t)(lba >> 8), (uint8_t)lba, 0u, (uint8_t)(blocks >> 8),
                        (uint8_t)blocks, 0u };
    return ut_scsi(h, 0u, cdb, 10u, 1u, blocks * UB_LBA_BYTES, 2000000u);
}

int ut_sync_cache(struct ut_host *h)
{
    /* [V] RC:310-318 SYNCHRONIZE CACHE(10) over the whole LUN, and only once a window is open. */
    if (!h->ready || (!h->store_blocks && !h->log_blocks)) return UT_ERR_NOTCONN;
    uint8_t cdb[10] = { 0x35u };
    return ut_scsi(h, 0u, cdb, 10u, 0u, 0u, 10000000u);
}

/* [V] RC:263-290 the two windows, each opened once, never overlapping. */
static int ut_window_bounds(uint64_t first, uint64_t blocks)
{
    return blocks && first <= 0xffffffffULL && blocks <= 0xffffffffULL - first;
}

static int ut_windows_disjoint(uint64_t first, uint64_t blocks, uint64_t other_first, uint64_t other_blocks)
{
    if (!other_blocks) return 1;
    return !(first < other_first + other_blocks && other_first < first + blocks);
}

int ut_open_store(struct ut_host *h, uint64_t first, uint64_t blocks)
{
    if (h->store_blocks || !ut_window_bounds(first, blocks) ||
        !ut_windows_disjoint(first, blocks, h->log_first, h->log_blocks))
        return UT_ERR_PARAM;
    h->store_first = first;
    h->store_blocks = blocks;
    return UT_OK;
}

int ut_open_log(struct ut_host *h, uint64_t first, uint64_t blocks)
{
    if (h->log_blocks || !ut_window_bounds(first, blocks) ||
        !ut_windows_disjoint(first, blocks, h->store_first, h->store_blocks))
        return UT_ERR_PARAM;
    h->log_first = first;
    h->log_blocks = blocks;
    return UT_OK;
}

int ut_in_window(struct ut_host *h, uint64_t lba, uint32_t blocks)
{
    /* [V] RC:276-280 both windows are re-checked at write time, so a mistaken caller cannot
     * reach outside them even after the geometry was opened correctly. */
    if (h->store_blocks && lba >= h->store_first && lba - h->store_first < h->store_blocks &&
        blocks <= h->store_blocks - (lba - h->store_first))
        return 1;
    return h->log_blocks && lba >= h->log_first && lba - h->log_first < h->log_blocks &&
           blocks <= h->log_blocks - (lba - h->log_first);
}

int ut_place(struct ut_placement *out, uint64_t partition_first, uint64_t partition_last,
             uint32_t reserve_mib, int log_on, uint64_t store_blocks, uint64_t image_bytes,
             const char **why)
{
    if (!out || !why) return UT_ERR_PARAM;
    *why = "";

    /* [V] :1257-1265 - the default is taken for anything the driver cannot use, including a value
     * that parses but exceeds the clamp. The block count is MiB times 256 because the blocks here
     * are the 4096-byte logical blocks every READ(10)/WRITE(10) path uses. */
    uint32_t mib = reserve_mib > UT_MAX_RESERVE_MIB ? UT_DEFAULT_RESERVE_MIB : reserve_mib;
    uint64_t reserve = (uint64_t)mib * 256u;
    if (!reserve && log_on)
    {
        *why = "reserve too small for the log";
        return UT_ERR_PARAM;
    }
    if (partition_last < partition_first)
    {
        *why = "size";
        return UT_ERR_PARAM;
    }
    uint64_t partition = partition_last - partition_first + 1;
    uint64_t image = (image_bytes + 4095) / 4096;

    /* [V] :1294 the two refusals, in the driver's order and with its words. */
    if (!store_blocks || reserve >= partition || store_blocks > partition - reserve)
    {
        *why = "size";
        return UT_ERR_PARAM;
    }
    if (partition - store_blocks - reserve < image + UT_ROOT_SLACK)
    {
        *why = "overlaps the root image";
        return UT_ERR_PARAM;
    }
    if (log_on && reserve < UT_LOG_BLOCKS + UT_EXPORT_BLOCKS)
    {
        *why = "reserve too small for the log";
        return UT_ERR_PARAM;
    }

    memset(out, 0, sizeof *out);
    out->reserve_blocks = reserve;
    out->store_first = partition_last + 1 - reserve - store_blocks;   /* [V] :1299 */
    out->store_blocks = store_blocks;
    if (log_on)
    {
        out->log_first = partition_last + 1 - UT_LOG_BLOCKS;           /* [V] :1480 */
        out->log_blocks = UT_LOG_BLOCKS;
        /* [V] :1481-1483 - one window for both, starting at the export region. */
        out->window_first = out->log_first - UT_EXPORT_BLOCKS;
        out->window_blocks = UT_EXPORT_BLOCKS + UT_LOG_BLOCKS;
    }
    return UT_OK;
}

int ut_adopt(struct ut_host *h, uint32_t gdsc_status, uint32_t axi_cfg, uint32_t ahb_cfg)
{
    if (!ub_transport_ready()) return UT_ERR_PARAM;
    if (!ut_gate_clocks(gdsc_status, axi_cfg, ahb_cfg)) return UT_ERR_CLOCKS;

    /* [V] NU:337-341 the request-list base the firmware programmed is the one region its DMA is
     * known to reach; a missing or unaligned base means there is nothing to take over. */
    uint64_t fw_list = ((uint64_t)ut_rd(h, UB_R_UTRLBAU) << 32) | ut_rd(h, UB_R_UTRLBA);
    h->list_base_seen = (uint32_t)fw_list;
    if (!fw_list || (fw_list & 0xfffULL)) return UT_ERR_NOHANDOFF;
    if (fw_list + UB_DMA_BYTES < fw_list) return UT_ERR_NOHANDOFF;   /* the buffer must not wrap */

    h->dma_bytes = UB_DMA_BYTES;
    h->dma_virt = h->io.map ? h->io.map(h->io.mem_ctx, fw_list, UB_DMA_BYTES) : NULL;
    if (!h->dma_virt) return UT_ERR_NOHANDOFF;
    h->dma_phys = fw_list;

    h->ready = 0;
    h->poisoned = 0;
    h->failure = NULL;
    ut_zero(h, h->dma_virt, UB_DMA_BYTES);

    /* [V] NU:357-361 refuse while the firmware still owns a request. */
    h->hcs_before = ut_rd(h, UB_R_HCS);
    if (ut_rd(h, UB_R_DB) != 0 || ut_rd(h, UB_R_HCS3) != 0) return UT_ERR_BUSY;

    ut_wr(h, UB_R_IE, 0u);                    /* [V] NU:364 completion stays polled */
    ut_wr(h, UB_R_RSR, 0u);                   /* [V] NU:365 stop the firmware's list */
    unsigned tries = UT_STOP_TRIES;
    while ((ut_rd(h, UB_R_RSR) & 1u) && tries--) {
        if (h->io.delay_us) h->io.delay_us(h->io.delay_ctx, UT_STOP_US);
    }
    if (ut_rd(h, UB_R_RSR) & 1u) return UT_ERR_TIMEOUT;   /* [V] NU:369 */

    /* [V] NU:370 translation must be settled before the new base is published. */
    if (h->io.smmu_ready && h->io.smmu_ready(h->io.hook_ctx, fw_list, UB_DMA_BYTES) != 0)
        return UT_ERR_IO;

    ut_wr(h, UB_R_UTRLBA, (uint32_t)fw_list);              /* [V] NU:371-372 */
    ut_wr(h, UB_R_UTRLBAU, (uint32_t)(fw_list >> 32));
    ut_wr(h, UB_R_IS, 0xffffffffu);                        /* [V] NU:373 clear stale status */
    ut_wr(h, UB_R_RSR, 1u);                                /* [V] NU:374 run ours */

    /* [V] NU:375-377 the list only counts as ours when HCS reports it ready. */
    unsigned waited = 0u;
    while (!(ut_rd(h, UB_R_HCS) & UB_HCS_LIST_READY)) {
        if (waited >= UT_READY_US) return UT_ERR_TIMEOUT;
        if (h->io.delay_us) h->io.delay_us(h->io.delay_ctx, UT_READY_POLL_US);
        waited += UT_READY_POLL_US;
    }
    h->hcs_after = ut_rd(h, UB_R_HCS);
    h->ready = 1;
    return UT_OK;
}
