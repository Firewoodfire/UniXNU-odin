/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * odin (SM8350) apps-SMMU takeover for the UFS stream.
 *
 * Why this file exists. The upstream reference (UniXNU/ShengUfs @
 * e2b32cc429e8cf1501161c1d8c517f8994ceb9b2, SmmuTakeover.h) plans a bypass context for the UFS
 * stream and refuses anything it cannot prove safe. That behaviour was correct for sheng, whose
 * firmware leaves the UFS stream unmapped. It is not sufficient on this generation: the sibling
 * SM7475 port (UniXNU docs/.vitepress/device-records/marble-milacy.toml, storage area, status
 * device-verified) probed a unit whose stream id is also 0xE0 and found
 *
 *     slot=2 bank=74 smr=800000e0 s2cr=2 id2=5111
 *
 * i.e. the firmware had already written an exclusive stream-match entry for 0xE0 pointing at a
 * context bank of its own choosing. The reference refused with "conflicting UFS stream mapping"
 * because its candidate bank is the topmost one, and its retry loop only ever looked at the eight
 * highest banks, so it never reached the bank the firmware had used.
 *
 * This port keeps every refusal the reference makes, and changes exactly two things:
 *   1. the candidate scan covers all context banks, not the top eight;
 *   2. in takeover mode an exclusive firmware mapping is accepted, and the bank it names is
 *      reset to a clean bypass state before use (SCTLR and CBAR cleared, then VA64 + AArch64
 *      format + bypass re-written and read back).
 * Both are gated: without takeover set, this file reproduces the reference's refusals so the
 * behaviour difference is something the porting record states, not something that drifts.
 *
 * Register offsets and field interpretations are transcribed from the reference, which was run on
 * hardware; nothing here re-derives them. The apps SMMU physical window is identical on both
 * generations (0x15000000; the driver maps 0xd0000 of it, and SM8350's device tree declares
 * 0x100000, which covers that), so only the stream id and the residue differ.
 */
#ifndef ODIN_UFS_SMMU_H
#define ODIN_UFS_SMMU_H

#include <stdint.h>

#include "OdinUfsBoard.h"

/* Global register offsets within the mapped TCU window, as used by the reference driver. */
#define US_IDR0 0x20u          /* [V] ShengUfs NativeUfs.cpp:392-400 region, planUfsSmmuBank reads 0x20 */
#define US_IDR1 0x24u          /* [V] :1164 reads the context-bank count and page exponent */
#define US_IDR2 0x28u          /* [V] :1169 */
#define US_GFSR 0x48u          /* [V] :945 fault status, read for evidence only */
#define US_GSYN 0x54u          /* [V] :946 synchronous fault record */
#define US_SMR(n) (0x800u + 4u * (n))    /* [V] SmmuTakeover.h:48 */
#define US_S2CR(n) (0xc00u + 4u * (n))   /* [V] :53 */
#define US_CBAR(n) (0x1000u + 4u * (n))  /* [V] :70,115 */
#define US_CBA2R(n) (0x1800u + 4u * (n)) /* [V] :70,114 */
#define US_CB_BASE(pages, bank) (((pages) + (bank)) * 4096u) /* [V] :69 */
#define US_CB_SCTLR US_CB_BASE(0, 0)     /* first word of a context bank page, read at offset 0 [V] :69-70 */

#define US_SMR_VALID 0x80000000u  /* [V] :49 */
#define US_SMR_MASK_SHIFT 16u     /* [V] :54 mask field, 15 bits */
#define US_S2CR_BANK_MASK 0xffu   /* [V] :56 (s2cr & 255) is the context bank pointer */
#define US_S2CR_CFG_SHIFT 16u     /* [V] :56 bits[23:16] carry the stream configuration */
#define US_CBAR_AARCH64 0x10000u  /* [V] :70,115 the value that selects the AArch64 format */
#define US_CBA2R_VA64 1u          /* [V] :114 VA64 must be set before the stream is exposed */

/* Plan modes. */
#define US_MODE_FRESH 0   /* nothing mapped: allocate a free group and an untouched bank */
#define US_MODE_REUSE 1   /* firmware already bypasses our stream onto this bank */
#define US_MODE_TAKEOVER 2 /* firmware maps our stream onto a translating bank we now reset */

struct us_io {
    void *ctx;
    uint32_t (*rd)(void *ctx, uint32_t off);
    void (*wr)(void *ctx, uint32_t off, uint32_t value);
    void (*barrier)(void *ctx);  /* the reference issues dsb sy after every write */
};

struct us_plan {
    unsigned slot;         /* stream-match group index */
    unsigned bank;         /* context bank, counted from zero */
    unsigned pages;        /* context-bank page count, from IDR1 */
    unsigned banks;        /* context-bank count, from IDR1 */
    unsigned groups;       /* stream-match groups actually scanned */
    uint32_t smr;          /* what the firmware left in that group, for the record */
    uint32_t s2cr;
    int mode;
    uint64_t dma, dma_bytes;
    const char *error;     /* NULL when the plan is usable */
};

/* Error categories, so a caller can tell "not this bank" from "not this SMMU". */
#define US_OK 0
#define US_ERR_PARAM (-22)
#define US_ERR_UNSUPPORTED (-115) /* the SMMU itself cannot do what the bypass path needs */
#define US_ERR_UNMAPPED (-2)      /* no usable group/bank at all */

/* Refusal strings, kept byte-identical to the reference where the reason is the same, so logs
 * from a device that ran the original driver still compare. */
#define US_E_STAGE1 "SMMU AArch64 stage 1 unsupported"
#define US_E_WIDTH "DMA exceeds SMMU address width"
#define US_E_GEOMETRY "unsupported SMMU geometry"
#define US_E_CONFLICT "conflicting UFS stream mapping"
#define US_E_BANKBUSY "reserved context bank already used"
#define US_E_NOTBYPASS "reserved context bank not bypass"
#define US_E_NOGROUP "no free stream-match group"
#define US_E_SHARED "takeover refused: another stream shares the bank"
#define US_E_READBACK "SMMU readback"

/* Widths encoded in an IDR2 size field (ARM IHI 0062D.c table, quoted by the reference). */
unsigned us_address_bits(uint32_t code);

/* Plan one bank. `window` is how much of the TCU the caller actually mapped; the reference fixed
 * this at the 0xd0000 it maps, and this port takes it as a parameter so the caller cannot plan
 * past the end of its own mapping. */
int us_plan_bank(struct us_io io, uint32_t stream, uint64_t dma, uint64_t bytes,
                 unsigned window, int takeover, unsigned bank_from_top, struct us_plan *out);

/* Plan with the full fallback scan. Returns US_OK and fills *out when a bank works. */
int us_plan(struct us_io io, uint32_t stream, uint64_t dma, uint64_t bytes, unsigned window,
            int takeover, struct us_plan *out);

/* Apply a plan and read every write back. Returns US_OK, or US_ERR_* with *failure set to the
 * reason. The caller must quiesce the UFS queue first; this never disables a live context that
 * another stream points at. */
int us_configure(struct us_io io, const struct us_plan *plan, uint32_t stream, const char **failure);

/* Pure: does this SMR/S2CR pair refer to `bank` for a stream other than `stream`? */
int us_smr_matches(uint32_t smr, uint32_t stream);
int us_s2cr_uses_bank(uint32_t s2cr, unsigned bank);
int us_s2cr_is_bypass(uint32_t s2cr);

#endif /* ODIN_UFS_SMMU_H */
