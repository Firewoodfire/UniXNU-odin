/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * odin (SM8350) UFS host transport: adopt the request list the firmware left running, submit one
 * command through slot 0, and keep every write inside a window that was opened from measured
 * geometry.
 *
 * Stage: kernel. Unlike the touch protocol, this one is not blocked by the 16 MiB arm-io base
 * rule: the host window is 0x01d84000, which aligns down to 0x01d00000, so the ADT can export it
 * and its driver can live in the kernel like ShengUfs's. OdinUfsBoard.h names the same windows the
 * device tree already declares, and the clock programming the adoption guard checks lives in
 * OdinClocks.h (og_ufs_phy_enable).
 *
 * This is a transcription of the reviewed contract in UniXNU/ShengUfs @
 * e2b32cc429e8cf1501161c1d8c517f8994ceb9b2 (NativeUfs.cpp adoptAndRead, RootCommands.h hostSubmit,
 * TransferPoll.h pollUfsTransfer, RootTransportLayout.h), with odin's stream id and GCC branch
 * offsets substituted and the two refusals the SM7475 port recorded kept as gates. Nothing here
 * invents a register: where the reference used a literal offset, this file names it in
 * OdinUfsBoard.h and cites the same line.
 *
 * Two properties are load-bearing and tested:
 *   - Quarantine. A timeout or fatal status marks the host poisoned and the buffer stays allocated.
 *     The controller may still own that memory even with the doorbell back at zero, so the driver
 *     must never cancel, reset or retry in place. Every later call refuses until the next adopt.
 *   - One write path. hostWrite4k is the only caller allowed to send data to the device, and it
 *     refuses unless the LBA range lies inside a window that was opened by measured geometry.
 */
#ifndef ODIN_UFS_TRANSPORT_H
#define ODIN_UFS_TRANSPORT_H

#include <stddef.h>
#include <stdint.h>

#include "OdinUfsBoard.h"

/* errno-shaped codes, so the same numbers mean the same thing in the firmware and kernel builds. */
#define UT_OK 0
#define UT_ERR_PARAM (-22)         /* EINVAL: the request itself is malformed */
#define UT_ERR_IO (-5)             /* EIO: fatal status, or the device reported a failing OCS */
#define UT_ERR_BUSY (-16)          /* EBUSY: the controller still owns a slot */
#define UT_ERR_DENIED (-1)         /* EPERM: the range is outside every opened window */
#define UT_ERR_TIMEOUT (-110)      /* ETIMEDOUT: completion never observed */
#define UT_ERR_NOHANDOFF (-2)      /* no usable firmware request list to take over */
#define UT_ERR_CLOCKS (-13)        /* the GCC says the host is not powered or clocked */
#define UT_ERR_NOTCONN (-107)      /* quarantined after a failure; see the poison rule above */
#define UT_ERR_PROTO (-71)         /* the response UPIU is not what the request asked for */

/* UPIU protocol numbers and descriptor fields, quoted from the reference rather than re-derived. */
#define UT_UPIU_COMMAND 0x01u      /* [V] RootCommands.h:171 */
#define UT_UPIU_SCSI_RSP 0x21u     /* [V] :181 */
#define UT_UPIU_NOP_RSP 0x20u      /* [V] :153 */
#define UT_UPIU_QUERY_REQ 0x16u    /* [V] :217 */
#define UT_UPIU_QUERY_RSP 0x36u    /* [V] :227 */
#define UT_CMD_FLAGS_IN 0x40u      /* [V] :172 device -> host */
#define UT_CMD_FLAGS_OUT 0x20u     /* [V] :172 host -> device */
#define UT_UTRD_VALID 0x10000000u  /* [V] :64 bit28 marks the request list entry live */
#define UT_UTRD_DIR_SHIFT 25u      /* [V] :64 */
#define UT_OCS_NEVER 15u           /* [V] TransferPoll.h:23 0xf means "no completion recorded" */
#define UT_TASK_TAG_NOP 1u         /* [V] RootCommands.h:149,153 a NOP OUT is tagged 1 */

/* Protocol reasons, kept as the reference's numbering so device logs from either compare.
 * 1 type, 2 task tag, 3 LUN, 4 length/EHS, 5 query echo, 6 short or overrun transfer,
 * 7 nonzero NOP result. [V] RootCommands.h:133-134 */
#define UT_PROTO_TYPE 1u
#define UT_PROTO_TAG 2u
#define UT_PROTO_LUN 3u
#define UT_PROTO_LENGTH 4u
#define UT_PROTO_QUERY_ECHO 5u
#define UT_PROTO_TRANSFER 6u
#define UT_PROTO_NOP_RESULT 7u

struct ut_io {
    void *mmio_ctx;
    uint32_t (*rd)(void *ctx, uint32_t off);
    void (*wr)(void *ctx, uint32_t off, uint32_t value);
    void (*barrier)(void *ctx);          /* the reference issues dsb sy after every write */

    void *mem_ctx;
    uint8_t *(*map)(void *ctx, uint64_t phys, uint64_t bytes);   /* NULL if not reachable */
    void (*clean)(void *ctx, uint8_t *v, uint64_t bytes);        /* writeback before the DMA reads */
    void (*invalidate)(void *ctx, uint8_t *v, uint64_t bytes);   /* before the CPU reads the result */

    void *delay_ctx;
    void (*delay_us)(void *ctx, unsigned us);
    void *time_ctx;
    uint64_t (*now_us)(void *ctx);

    void *hook_ctx;
    int (*smmu_ready)(void *ctx, uint64_t dma, uint64_t bytes);  /* must run after stop, before ring */
};

struct ut_host {
    struct ut_io io;
    uint64_t dma_phys;
    uint8_t *dma_virt;
    unsigned dma_bytes;
    int ready;
    int poisoned;

    /* The only two regions this transport writes. Opened once each from measured geometry. */
    uint64_t store_first, store_blocks, log_first, log_blocks;

    /* Evidence, filled by every submit so a device log can be read without a debugger. */
    uint32_t polls, doorbell_seen, interrupt_seen, ocs, response, scsi_status, sense;
    uint32_t request_type;   /* the type byte of the last request, for the log */
    uint64_t last_lba;
    uint32_t hcs_before, hcs_after, list_base_seen;
    unsigned protocol_reason;
    const char *failure;
};

/* Pure gates. */

/* [V] NativeUfs.cpp:196-197 the read-only probe is allowed only when the domain is powered and
 * neither of the two bus branches has its own enable cleared; an AHB branch may still report
 * CLK_OFF because hardware gating wakes it on access, so CLK_OFF alone must not refuse. */
int ut_gate_clocks(uint32_t gdsc_status, uint32_t axi_cfg, uint32_t ahb_cfg);

/* [V] :243,295 a 32-bit LBA field in READ(10)/WRITE(10) bounds every range arithmetic. */
int ut_range_ok(uint64_t lba, uint32_t blocks);

/* Descriptor construction, byte-exact and independent of the CPU's endianness. */
void ut_put_le32(uint8_t *at, uint32_t value);
uint32_t ut_get_le32(const uint8_t *at);
void ut_put_be32(uint8_t *at, uint32_t value);
uint32_t ut_get_be32(const uint8_t *at);

/* Build the 32-byte UTRD for slot 0 at `slot`, referencing the command UPIU at dma+UCD_OFFSET.
 * `direction` is 0 none, 1 host -> device, 2 device -> host. Returns UT_ERR_PARAM for a direction
 * that does not match the data length, which is the mistake this guards: a nonzero length with
 * direction 0 leaves the controller reading a PRDT that was never filled. */
int ut_build_utrd(uint8_t *slot, uint64_t dma_phys, uint32_t direction, uint32_t data_bytes);

/* Build the command UPIU. cdb is at most 16 bytes and the response always follows at +512. */
int ut_build_command(uint8_t *ucd, uint8_t lun, const uint8_t *cdb, unsigned cdb_len,
                     uint32_t direction, uint32_t data_bytes);

/* Build a query READ FLAG/ATTRIBUTE request. [V] RootCommands.h:212-222 */
int ut_build_query(uint8_t *ucd, uint8_t opcode, uint8_t idn);

/* Check a response header. Returns UT_OK or UT_ERR_PROTO with *reason set. [V] :135-144 */
int ut_response_header(const uint8_t *rsp, uint8_t type, uint8_t lun, uint8_t tag, unsigned *reason);

/* Decode autosense into key<<16 | ASC<<8 | ASCQ, or 0 when absent. [V] :188-196 */
uint32_t ut_decode_sense(const uint8_t *sense, unsigned sense_len);

/* Sequences. */
int ut_adopt(struct ut_host *h, uint32_t gdsc_status, uint32_t axi_cfg, uint32_t ahb_cfg);
int ut_submit(struct ut_host *h, uint32_t direction, uint32_t data_bytes, uint32_t timeout_us);
int ut_nop(struct ut_host *h);
int ut_scsi(struct ut_host *h, uint8_t lun, const uint8_t *cdb, unsigned cdb_len,
            uint32_t direction, uint32_t data_bytes, uint32_t timeout_us);
int ut_query_read(struct ut_host *h, uint8_t opcode, uint8_t idn, uint32_t *value);
int ut_read4k(struct ut_host *h, uint8_t lun, uint64_t lba, uint32_t blocks, void *dst);
int ut_write4k(struct ut_host *h, uint8_t lun, uint64_t lba, uint32_t blocks, const void *src, int fua);
int ut_sync_cache(struct ut_host *h);

/* Window policy: a window may be opened once, the two must not overlap, and writes are checked
 * against them again at submit time. [V] RootCommands.h:259-307 */
int ut_open_store(struct ut_host *h, uint64_t first, uint64_t blocks);
int ut_open_log(struct ut_host *h, uint64_t first, uint64_t blocks);
int ut_in_window(struct ut_host *h, uint64_t lba, uint32_t blocks);

/* ---- where the two write regions actually go -----------------------------------
 * The driver does not take window addresses from the board: it derives them from the GPT and from
 * the reserve, and the derivation is what an image has to keep stable for its whole life - the
 * comment at NativeUfs.cpp:1254 says a changed reserve "moves the store: the old one is read as
 * blank". So this is the rule transcribed, with the driver's own numbers rather than a shape copied
 * from another device's kernel arguments:
 *
 *   reserveBlocks()  sheng-log-reserve=<MiB>, default 1024, any value above 16384 falls back to the
 *                    default, and the product is in 4096-byte blocks, so 1 MiB is 256 blocks.
 *                    0 gives the whole partition to Data and is only sane with the log off, which
 *                    this function refuses. [V] :1256-1265
 *   store            first = last + 1 - reserve - blocks, refused as "size" if the request does not
 *                    fit above the reserve, and as "overlaps the root image" if what is left below
 *                    the store is smaller than the root image plus 1024 blocks. [V] :1294-1299
 *   log              the last 32 MiB of the partition (8192 blocks), and the log's single write
 *                    window also carries the 256 MiB export region below it, so the opened window is
 *                    73728 blocks starting 65536 below the log's first. The reserve has to hold both
 *                    or the log refuses as "reserve too small for the log". [V] :1468-1487
 *
 * `why` receives the driver's own refusal word so a device log can be read against the source. */
#define UT_LOG_BLOCKS 8192u                  /* [V] kLogReserveBlocks */
#define UT_EXPORT_BLOCKS 65536u              /* [V] kExportBlocks */
#define UT_DEFAULT_RESERVE_MIB 1024u         /* [V] kDefaultReserveMiB */
#define UT_MAX_RESERVE_MIB 16384u            /* [V] the clamp in reserveBlocks() */
#define UT_ROOT_SLACK 1024u                  /* [V] the + 1024 in both checks */

struct ut_placement {
    uint64_t store_first, store_blocks;
    uint64_t log_first, log_blocks;          /* the log region itself */
    uint64_t window_first, window_blocks;    /* the one write window the driver opens for it */
    uint64_t reserve_blocks;
};

int ut_place(struct ut_placement *out, uint64_t partition_first, uint64_t partition_last,
             uint32_t reserve_mib, int log_on, uint64_t store_blocks, uint64_t image_bytes,
             const char **why);

/* Byte offsets inside the shared DMA buffer, as functions so a test can assert them against the
 * layout the descriptors encode. */
static inline uint32_t ut_utrd_offset(void) { return 0u; }
static inline uint32_t ut_ucd_offset(void) { return UB_UCD_OFFSET; }
static inline uint32_t ut_rsp_offset(void) { return UB_RSP_OFFSET; }
static inline uint32_t ut_prdt_offset(void) { return UB_PRDT_OFFSET; }
static inline uint32_t ut_data_offset(void) { return UB_DATA_OFFSET; }

#endif /* ODIN_UFS_TRANSPORT_H */
