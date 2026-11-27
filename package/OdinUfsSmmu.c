/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Implementation notes: every branch below corresponds to a check in ShengUfs SmmuTakeover.h at
 * the pinned revision (e2b32cc429e8cf1501161c1d8c517f8994ceb9b2). The line references in comments
 * point at that file so a reviewer can compare the two without re-deriving anything.
 */
#include "OdinUfsSmmu.h"

#include <stddef.h>
#include <string.h>

unsigned us_address_bits(uint32_t code)
{
    /* [V] SmmuTakeover.h:12-19 */
    switch (code) {
        case 0: return 32u;
        case 1: return 36u;
        case 2: return 40u;
        case 3: return 42u;
        case 4: return 44u;
        case 5: return 48u;
        default: return 0u;
    }
}

int us_smr_matches(uint32_t smr, uint32_t stream)
{
    /* [V] :49-55: the valid bit, then the low 16 bits compared under the group's own mask. */
    if (!(smr & US_SMR_VALID)) return 0;
    uint32_t mask = (smr >> US_SMR_MASK_SHIFT) & 0x7fffu;
    return ((smr ^ stream) & 0xffffu & ~mask) == 0;
}

int us_s2cr_uses_bank(uint32_t s2cr, unsigned bank)
{
    /* [V] :56 the context bank pointer occupies the low byte on this layout. */
    return (s2cr & US_S2CR_BANK_MASK) == bank;
}

int us_s2cr_is_bypass(uint32_t s2cr)
{
    /* [V] :56 bits[23:16] carry the stream configuration and zero is what the driver writes. */
    return ((s2cr >> US_S2CR_CFG_SHIFT) & 3u) == 0;
}

static uint32_t us_read(struct us_io io, uint32_t off) { return io.rd(io.ctx, off); }

static void us_write(struct us_io io, uint32_t off, uint32_t value)
{
    io.wr(io.ctx, off, value);
    if (io.barrier) io.barrier(io.ctx);
}

/* Is any valid stream-match group other than the ones that belong to `stream` mapped to `bank`? */
static int us_bank_claimed_elsewhere(struct us_io io, unsigned count, uint32_t stream, unsigned bank)
{
    for (unsigned i = 0; i < count; ++i) {
        uint32_t smr = us_read(io, US_SMR(i));
        if (!(smr & US_SMR_VALID) || us_smr_matches(smr, stream)) continue;
        if (us_s2cr_uses_bank(us_read(io, US_S2CR(i)), bank)) return 1;
    }
    return 0;
}

/* Reasons that argue about one particular candidate bank, so a lower bank may still work. */
static int us_retryable(const char *error)
{
    return error && (!strcmp(error, US_E_BANKBUSY) || !strcmp(error, US_E_NOTBYPASS) ||
                     !strcmp(error, US_E_CONFLICT));
}

int us_plan_bank(struct us_io io, uint32_t stream, uint64_t dma, uint64_t bytes,
                 unsigned window, int takeover, unsigned bank_from_top, struct us_plan *out)
{
    memset(out, 0, sizeof *out);
    out->slot = 0xffffffffu;
    out->dma = dma;
    out->dma_bytes = bytes;

    uint32_t idr0 = us_read(io, US_IDR0), idr2 = us_read(io, US_IDR2);
    unsigned count = idr0 & 255u;

    /* [V] :27-29 both capability bits must be set, or this is not the layout being planned. */
    if (!(idr0 & (1u << 30)) || !(idr2 & (1u << 12))) {
        out->error = US_E_STAGE1;
        return US_ERR_UNSUPPORTED;
    }

    /* [V] :30-35 every encoded address width must cover the whole buffer: bypass is bounded by the
     * hardware widths, not by any translation setting that might hide the upper bits. */
    for (unsigned shift = 0; shift <= 8u; shift += 4u) {
        unsigned bits = us_address_bits((idr2 >> shift) & 15u);
        if (!bits || !bytes || dma >= (1ULL << bits) || bytes > (1ULL << bits) - dma) {
            out->error = US_E_WIDTH;
            return US_ERR_UNSUPPORTED;
        }
    }

    uint32_t idr1 = us_read(io, US_IDR1);
    out->banks = idr1 & 255u;
    out->pages = 1u << (((idr1 >> 28) & 7u) + 1u);

    /* The reference compares against the 0xd0000 it maps ([V] :39-41); this port compares against
     * the caller's own mapping, so a shorter window refuses instead of planning past its end. */
    if ((idr1 >> 31) || !count || out->pages > 128u || out->banks < 2u || out->banks > 128u ||
        (out->pages + out->banks) * 4096u > window) {
        out->error = US_E_GEOMETRY;
        return US_ERR_UNSUPPORTED;
    }

    if (count > 128u) count = 128u;   /* [V] :43 groups above that are not reliably accessible */
    out->groups = count;

    if (bank_from_top >= out->banks - 1u) {
        out->error = US_E_NOGROUP;
        return US_ERR_UNMAPPED;
    }
    unsigned candidate = out->banks - 1u - bank_from_top;   /* [V] :44-45 */
    out->bank = candidate;

    unsigned matches = 0;
    unsigned mapped = 0;
    int reuse = 0, want_takeover = 0;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t smr = us_read(io, US_SMR(i));
        if (!(smr & US_SMR_VALID)) {
            if (out->slot == 0xffffffffu) out->slot = i;
            continue;
        }
        uint32_t s2cr = us_read(io, US_S2CR(i));
        uint32_t mask = (smr >> US_SMR_MASK_SHIFT) & 0x7fffu;
        if (((smr ^ stream) & 0xffffu & ~mask) == 0) {
            /* [V] :57-63 our own stream is already mapped somewhere. */
            ++matches;
            out->slot = i; out->smr = smr; out->s2cr = s2cr;
            if (matches > 1u || mask) {
                out->error = US_E_CONFLICT;
                return US_ERR_UNMAPPED;
            }
            mapped = s2cr & US_S2CR_BANK_MASK;
            if (mapped == candidate && us_s2cr_is_bypass(s2cr)) reuse = 1;
            else if (!takeover) { out->error = US_E_CONFLICT; return US_ERR_UNMAPPED; }
            else want_takeover = 1;
            continue;
        }
        if (us_s2cr_uses_bank(s2cr, candidate)) {
            /* [V] :64-67 another stream owns the candidate bank. */
            out->error = US_E_BANKBUSY;
            return US_ERR_UNMAPPED;
        }
    }

    if (out->slot == 0xffffffffu) {
        /* [V] :74 every group is valid and none of them is ours. */
        out->error = US_E_NOGROUP;
        return US_ERR_UNMAPPED;
    }

    if (want_takeover) {
        /* Deviation 2. The bank is whatever the firmware already attached to our exclusive stream
         * match, so it is not a candidate that another bank could replace: prove it is ours alone
         * and either use it or refuse finally. */
        if (mapped >= out->banks) {
            out->error = US_E_BANKBUSY;
            return US_ERR_UNMAPPED;
        }
        if (us_bank_claimed_elsewhere(io, count, stream, mapped)) {
            out->error = US_E_SHARED;
            return US_ERR_UNMAPPED;
        }
        out->mode = US_MODE_TAKEOVER;
        out->bank = mapped;
    } else if (reuse) {
        out->mode = US_MODE_REUSE;
    }

    uint32_t sctlr = us_read(io, US_CB_BASE(out->pages, out->bank));   /* [V] :69 */
    if (out->mode == US_MODE_REUSE) {
        /* [V] :70-73 a reused mapping must already be the exact bypass state being asked for. */
        if (sctlr || us_read(io, US_CBAR(out->bank)) != US_CBAR_AARCH64 ||
            (us_read(io, US_CBA2R(out->bank)) & ~1u)) {
            out->error = US_E_NOTBYPASS;
            return US_ERR_UNMAPPED;
        }
    } else if (out->mode == US_MODE_FRESH && (sctlr & 1u)) {
        out->error = US_E_NOTBYPASS;
        return US_ERR_UNMAPPED;
    }
    /* US_MODE_TAKEOVER does not require an idle bank: resetting it is the point of the mode. */
    out->error = NULL;
    return US_OK;
}

int us_plan(struct us_io io, uint32_t stream, uint64_t dma, uint64_t bytes, unsigned window,
            int takeover, struct us_plan *out)
{
    struct us_plan first;
    int rc = us_plan_bank(io, stream, dma, bytes, window, takeover, 0u, &first);
    if (rc == US_OK) { *out = first; return US_OK; }
    if (!us_retryable(first.error)) { *out = first; return rc; }

    /* Deviation 1: the reference stops after eight banks down from the top ([V] :85-98). The
     * SM7475 unit needed the bank the firmware chose, so every bank is tried. When nothing works
     * the first attempt is still what gets reported, as in the reference. */
    for (unsigned attempt = 1u; attempt + 1u < first.banks; ++attempt) {
        struct us_plan next;
        rc = us_plan_bank(io, stream, dma, bytes, window, takeover, attempt, &next);
        if (rc == US_OK) { *out = next; return US_OK; }
        if (!us_retryable(next.error)) { *out = next; return rc; }
    }
    *out = first;
    return US_ERR_UNMAPPED;
}

int us_configure(struct us_io io, const struct us_plan *plan, uint32_t stream, const char **failure)
{
    *failure = NULL;
    if (plan->error) { *failure = plan->error; return US_ERR_PARAM; }

    unsigned bank = plan->bank;
    uint32_t cb = US_CB_BASE(plan->pages, bank);

    if (plan->mode == US_MODE_REUSE) {
        /* [V] :110 the mapping already is what would be written here, so leave it alone. */
        if (us_read(io, US_CBA2R(bank)) != US_CBA2R_VA64) us_write(io, US_CBA2R(bank), US_CBA2R_VA64);
    } else if (plan->mode == US_MODE_TAKEOVER) {
        /* Take the firmware's bank back to a clean bypass context before exposing it again; this
         * is the step the SM7475 port records as clearing SCTLR and CBAR. */
        us_write(io, cb, 0u);
        us_write(io, US_CBAR(bank), 0u);
    } else {
        us_write(io, cb, 0u);   /* [V] :110 unconditional for a fresh bank, as the reference does */
    }
    if (us_read(io, cb) != 0) { *failure = "SMMU bypass disable readback"; return US_ERR_PARAM; }

    /* [V] :112-117 VA64 is set before a stream is exposed, then the AArch64 context format. */
    if (us_read(io, US_CBA2R(bank)) != US_CBA2R_VA64) us_write(io, US_CBA2R(bank), US_CBA2R_VA64);
    if (plan->mode != US_MODE_REUSE) us_write(io, US_CBAR(bank), US_CBAR_AARCH64);
    if (us_read(io, US_CBA2R(bank)) != US_CBA2R_VA64 || us_read(io, US_CBAR(bank)) != US_CBAR_AARCH64 ||
        us_read(io, cb) != 0) {
        *failure = "SMMU VA64 bypass readback";
        return US_ERR_PARAM;
    }

    if (plan->mode != US_MODE_REUSE) {
        /* [V] :118-121 the stream is published last, after the context it names is ready. */
        us_write(io, US_S2CR(plan->slot), bank);
        if (us_read(io, US_S2CR(plan->slot)) != bank) {
            *failure = "SMMU stream context readback";
            return US_ERR_PARAM;
        }
        us_write(io, US_SMR(plan->slot), US_SMR_VALID | (stream & 0xffffu));
    }
    if (us_read(io, US_SMR(plan->slot)) != (US_SMR_VALID | (stream & 0xffffu)) ||
        us_read(io, US_S2CR(plan->slot)) != bank) {
        *failure = "SMMU stream mapping readback";
        return US_ERR_PARAM;
    }
    return US_OK;
}
