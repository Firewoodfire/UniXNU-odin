/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host tests for OdinUfsSmmu.c. No hardware: the context bank and stream match arrays are modelled
 * as a flat register file, and every write is logged so the order can be asserted.
 *
 * The scenario that matters is the one the SM7475 port recorded from a real unit (docs
 * device-records marble-milacy.toml, storage findings): the firmware had left
 * slot=2 smr=0x800000e0 s2cr=2 on a bank of its own choosing. The upstream planner refused that,
 * and here it must be planned and configured.
 *   cc -std=c11 -Wall -Wextra -Werror -I . -o /tmp/ufs-smmu-tests OdinUfsSmmu.c OdinUfsSmmuTests.c
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "OdinUfsSmmu.h"

#define WINDOW 0xd0000u                 /* what the reference driver maps at 0x15000000 [V] NU:392 */
#define NWORDS (WINDOW / 4u)

static uint32_t g_regs[NWORDS];
static unsigned g_writes;
static struct { uint32_t off, value; } g_log[64];
static int failures;

static void fail(const char *what)
{
    printf("FAIL: %s\n", what);
    failures++;
}

static void check(int condition, const char *what) { if (!condition) fail(what); }

static void reset(void)
{
    memset(g_regs, 0, sizeof g_regs);
    g_writes = 0;
    memset(g_log, 0, sizeof g_log);
}

static uint32_t rd(void *ctx, uint32_t off) { (void)ctx; return g_regs[off / 4u]; }

static void wr(void *ctx, uint32_t off, uint32_t value)
{
    (void)ctx;
    g_regs[off / 4u] = value;
    if (g_writes < sizeof g_log / sizeof g_log[0]) { g_log[g_writes].off = off; g_log[g_writes].value = value; }
    g_writes++;
}

static void barrier(void *ctx) { (void)ctx; }

static struct us_io io_of(void)
{
    struct us_io io = { NULL, rd, wr, barrier };
    return io;
}

/* banks=75, 64 context-bank pages, 128 stream groups, AArch64 stage 1 - the shape the device
 * reported (id2=0x5111 gives four 36/36/36/48-bit width codes). */
static void shape_real_device(void)
{
    g_regs[US_IDR0 / 4] = 128u | (1u << 30);
    g_regs[US_IDR1 / 4] = 75u | (5u << 28);
    g_regs[US_IDR2 / 4] = 0x5111u;
}

static void set_smr(unsigned i, uint32_t v) { g_regs[US_SMR(i) / 4] = v; }
static void set_s2cr(unsigned i, uint32_t v) { g_regs[US_S2CR(i) / 4] = v; }

static int write_is(unsigned index, uint32_t off, uint32_t value)
{
    return index < g_writes && g_log[index].off == off && g_log[index].value == value;
}

int main(void)
{
    struct us_io io = io_of();
    struct us_plan plan;
    const char *why = NULL;
    const uint64_t dma = 0x80000000ULL, bytes = UB_DMA_BYTES;

    /* ---- the pure field helpers --------------------------------------------------- */
    check(us_address_bits(0) == 32 && us_address_bits(1) == 36 && us_address_bits(2) == 40 &&
          us_address_bits(3) == 42 && us_address_bits(4) == 44 && us_address_bits(5) == 48 &&
          us_address_bits(6) == 0, "IDR2 width codes match the reference table");
    check(us_smr_matches(0x800000e0u, 0xe0u), "valid exact match");
    check(!us_smr_matches(0x000000e0u, 0xe0u), "an invalid group never matches");
    check(us_smr_matches(0x800100e0u, 0xe0u), "a masked group matches its own low bits");
    check(!us_smr_matches(0x80000000u, 0xe0u), "zero-match group with mask 0 matches nothing else");
    check(us_s2cr_uses_bank(2u, 2u) && !us_s2cr_uses_bank(2u, 74u), "bank pointer is the low byte");
    check(us_s2cr_is_bypass(0x00000002u) && !us_s2cr_is_bypass(0x00020002u), "bits 23:16 carry the config");

    /* ---- A. the device's residue, refused exactly as upstream refuses it ----------- */
    reset();
    shape_real_device();
    set_smr(2, 0x800000e0u);
    set_s2cr(2, 2u);
    int rc = us_plan(io, UB_STREAM, dma, bytes, WINDOW, 0, &plan);
    check(rc == US_ERR_UNMAPPED, "without takeover the residue is refused");
    check(plan.error && !strcmp(plan.error, US_E_CONFLICT), "and the reason is the upstream conflict string");
    check(plan.bank == 74u && plan.slot == 2u, "the candidate was the topmost bank, as on the device");
    check(plan.smr == 0x800000e0u && plan.s2cr == 2u, "the refusal records what was found");

    /* ---- B. the same residue, taken over ------------------------------------------ */
    reset();
    shape_real_device();
    set_smr(2, 0x800000e0u);
    set_s2cr(2, 2u);
    rc = us_plan(io, UB_STREAM, dma, bytes, WINDOW, 1, &plan);
    check(rc == US_OK, "takeover accepts the exclusive mapping");
    check(plan.mode == US_MODE_TAKEOVER, "and marks the plan as a takeover");
    check(plan.bank == 2u, "the bank is the one the firmware chose, not the topmost");
    check(plan.slot == 2u && plan.pages == 64u && plan.banks == 75u, "geometry recorded");
    check(us_configure(io, &plan, UB_STREAM, &why) == US_OK, "takeover configures");
    check(why == NULL, "with no failure reason");
    /* The order is fixed: quiet the bank, then publish the format, then the stream. */
    check(g_writes == 6, "six writes, no more");
    check(write_is(0, (64u + 2u) * 4096u, 0u), "the bank's SCTLR is cleared first");
    check(write_is(1, US_CBAR(2), 0u), "then its CBAR");
    check(write_is(2, US_CBA2R(2), 1u), "VA64 before the stream is exposed");
    check(write_is(3, US_CBAR(2), 0x10000u), "AArch64 context format");
    check(write_is(4, US_S2CR(2), 2u), "stream config points at the bank");
    check(write_is(5, US_SMR(2), 0x800000e0u), "and the match is published last");

    /* ---- C. a second stream on that bank is final, not a retry -------------------- */
    reset();
    shape_real_device();
    set_smr(2, 0x800000e0u);
    set_s2cr(2, 2u);
    set_smr(6, 0x80000044u);
    set_s2cr(6, 2u);
    rc = us_plan(io, UB_STREAM, dma, bytes, WINDOW, 1, &plan);
    check(rc == US_ERR_UNMAPPED, "a shared takeover bank refuses");
    check(plan.error && !strcmp(plan.error, US_E_SHARED), "with its own reason string");

    /* ---- D. a masked match on our own stream is still a conflict ------------------ */
    reset();
    shape_real_device();
    set_smr(2, 0x800100e0u);   /* mask field set: other sids can hit this group too */
    set_s2cr(2, 2u);
    rc = us_plan(io, UB_STREAM, dma, bytes, WINDOW, 1, &plan);
    check(rc == US_ERR_UNMAPPED && plan.error && !strcmp(plan.error, US_E_CONFLICT),
          "takeover does not accept a masked mapping");

    /* ---- E. all eight highest banks taken: the full scan is what saves it --------- */
    reset();
    shape_real_device();
    for (unsigned bank = 74u; bank >= 66u; --bank) {
        unsigned i = 74u - bank + 10u;
        set_smr(i, 0x80000000u | (0x300u + i));    /* some other stream */
        set_s2cr(i, bank);
        if (bank == 66u) break;
    }
    rc = us_plan(io, UB_STREAM, dma, bytes, WINDOW, 0, &plan);
    /* Nine banks (74..66) are occupied, so the first free candidate is 65. The upstream loop
     * stops after eight attempts and would never reach it. */
    check(rc == US_OK, "the scan reaches past the upstream eight-bank cap");
    check(plan.bank == 65u && plan.mode == US_MODE_FRESH, "and takes the next free bank");
    check(plan.slot == 0u, "with the first unused stream group");

    /* ---- F. an untouched SMMU plans a fresh context ------------------------------- */
    reset();
    shape_real_device();
    rc = us_plan(io, UB_STREAM, dma, bytes, WINDOW, 1, &plan);
    check(rc == US_OK && plan.mode == US_MODE_FRESH && plan.bank == 74u && plan.slot == 0u,
          "a clean SMMU uses the topmost bank");
    check(us_configure(io, &plan, UB_STREAM, &why) == US_OK, "fresh configures");
    check(write_is(0, (64u + 74u) * 4096u, 0u) && write_is(1, US_CBA2R(74), 1u) &&
          write_is(2, US_CBAR(74), 0x10000u) && write_is(3, US_S2CR(0), 74u) &&
          write_is(4, US_SMR(0), 0x80000000u | UB_STREAM), "fresh writes the same order");

    /* ---- G. an existing bypass mapping is reused without touching the bank -------- */
    reset();
    shape_real_device();
    set_smr(3, 0x800000e0u);
    set_s2cr(3, 74u);
    g_regs[US_CBAR(74) / 4] = 0x10000u;
    g_regs[US_CBA2R(74) / 4] = 1u;
    rc = us_plan(io, UB_STREAM, dma, bytes, WINDOW, 1, &plan);
    check(rc == US_OK && plan.mode == US_MODE_REUSE && plan.bank == 74u && plan.slot == 3u,
          "an already-bypassed exclusive mapping is reused");
    check(us_configure(io, &plan, UB_STREAM, &why) == US_OK, "reuse configures");
    check(g_writes == 0, "and writes nothing at all");

    /* ---- H. refusals that no bank can fix ----------------------------------------- */
    reset();
    shape_real_device();
    g_regs[US_IDR0 / 4] &= ~(1u << 30);
    rc = us_plan(io, UB_STREAM, dma, bytes, WINDOW, 1, &plan);
    check(rc == US_ERR_UNSUPPORTED && !strcmp(plan.error, US_E_STAGE1), "no AArch64 stage 1 is final");

    reset();
    shape_real_device();
    rc = us_plan(io, UB_STREAM, (1ULL << 36) - 1000ULL, bytes, WINDOW, 1, &plan);
    check(rc == US_ERR_UNSUPPORTED && !strcmp(plan.error, US_E_WIDTH),
          "a buffer above the narrowest encoded width is refused");

    reset();
    shape_real_device();
    rc = us_plan(io, UB_STREAM, dma, bytes, 0x10000u, 1, &plan);
    check(rc == US_ERR_UNSUPPORTED && !strcmp(plan.error, US_E_GEOMETRY),
          "a mapping shorter than pages+banks is refused");

    reset();
    g_regs[US_IDR0 / 4] = 128u | (1u << 30);
    g_regs[US_IDR1 / 4] = 1u | (5u << 28);        /* a single context bank cannot host a takeover */
    g_regs[US_IDR2 / 4] = 0x5111u;
    rc = us_plan(io, UB_STREAM, dma, bytes, WINDOW, 1, &plan);
    check(rc == US_ERR_UNSUPPORTED && !strcmp(plan.error, US_E_GEOMETRY), "banks below two are refused");

    /* ---- I. every group valid but none ours --------------------------------------- */
    reset();
    shape_real_device();
    for (unsigned i = 0; i < 128u; ++i) {
        set_smr(i, 0x80000000u | (0x300u + i));
        set_s2cr(i, 5u);                          /* all of them parked on one unrelated bank */
    }
    rc = us_plan(io, UB_STREAM, dma, bytes, WINDOW, 0, &plan);
    check(rc == US_ERR_UNSUPPORTED || rc == US_ERR_UNMAPPED, "no free group cannot be planned");
    check(!strcmp(plan.error, US_E_BANKBUSY) || !strcmp(plan.error, US_E_NOGROUP),
          "and the reason is about groups or banks, not the geometry");

    if (failures) { printf("ufs-smmu: %d checks failed\n", failures); return 1; }
    printf("ufs-smmu: all checks passed\n");
    return 0;
}
