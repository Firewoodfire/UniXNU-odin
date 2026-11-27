/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * OdinReservations - the XNU-facing view of odin's fixed memory regions, plus the checks that
 * make the "modem PIL overlaps the DXE heap" question answerable instead of argued.
 *
 * The point that dissolves the apparent conflict: a Linux `reserved-memory; no-map` node binds
 * the *operating system*, not the firmware that ran before it. UEFI may legitimately use
 * 0x9b800000..0x9f000000 as its DXE heap because those pages are handed back at ExitBootServices
 * and the next owner reserves them; the operating system must never touch them. So the inherited
 * venus UEFI map is not wrong, and the device tree list is not wrong - they bind different
 * lifetimes. What matters for UniXNU is that the ADT memory map carries every region XNU must
 * avoid, which is what this file enumerates and validates.
 *
 * All ranges quoted from Inkypen79/kernel_xiaomi_odin @ lineage-23.2,
 * arch/arm64/boot/dts/vendor/qcom/lahaina.dtsi:293-522 (see UniXNU-odin/FACTS.md).
 */
#ifndef ODIN_RESERVATIONS_H
#define ODIN_RESERVATIONS_H

#include <stddef.h>
#include <stdint.h>

struct odr_region {
    const char *name;
    uint64_t base;
    uint64_t size;
    int no_map;            /* 1 = the OS must not map it at all */
    int required_by_os;    /* 1 = XNU keeps drivers or firmware in it, so it must be described */
};

/* DRAM starts here on SM8350; the hypervisor reservation is the first thing in it. */
#define ODR_DRAM_BASE 0x80000000ULL

static const struct odr_region odr_regions[] = {
    { "hyp",              0x80000000ULL, 0x00600000ULL, 1, 1 },
    { "xbl_aop",          0x80600000ULL, 0x00260000ULL, 1, 0 },
    { "cmd_db",           0x80860000ULL, 0x00020000ULL, 1, 1 },
    { "xbl_uefi_log",     0x80880000ULL, 0x00014000ULL, 1, 0 },
    { "smem",             0x80900000ULL, 0x00200000ULL, 1, 1 },
    { "cpucp_fw",         0x80b00000ULL, 0x00100000ULL, 1, 1 },
    { "cdsp_secure",      0x80c00000ULL, 0x04600000ULL, 1, 1 },
    { "pil_camera",       0x85200000ULL, 0x00500000ULL, 1, 1 },
    { "pil_video",        0x85700000ULL, 0x00500000ULL, 1, 1 },
    { "pil_cvp",          0x85c00000ULL, 0x00500000ULL, 1, 1 },
    { "pil_adsp",         0x86100000ULL, 0x03900000ULL, 1, 1 },
    { "pil_slpi",         0x89a00000ULL, 0x02f00000ULL, 1, 1 },
    { "pil_cdsp",         0x8c900000ULL, 0x01e00000ULL, 1, 1 },
    { "pil_ipa_fw",       0x8e700000ULL, 0x00010000ULL, 1, 1 },
    { "pil_ipa_gsi",      0x8e710000ULL, 0x0000a000ULL, 1, 1 },
    { "pil_gpu_zap",      0x8e71a000ULL, 0x00002000ULL, 1, 1 },
    { "pil_spss",         0x8e800000ULL, 0x00100000ULL, 1, 1 },
    { "pil_modem",        0x8f000000ULL, 0x10000000ULL, 1, 1 },
    { "removed",          0xd8800000ULL, 0x0a000000ULL, 1, 0 },
    { "dfps_data",        0xec900000ULL, 0x00100000ULL, 1, 0 },
    /* Continuous splash: bindable by the display driver to adopt the boot image, so it is
     * described but mapped, unlike the entries above. */
    { "cont_splash",      0xea600000ULL, 0x02300000ULL, 0, 1 },
};

#define ODR_REGION_COUNT (sizeof odr_regions / sizeof odr_regions[0])

/* Usable DRAM is what remains after every no-map region is taken out. Returns the number of
 * problems found and fills `detail` with the first offending region name, if any. */
int odr_validate(uint64_t dram_size, char *detail, size_t detail_len);

/* Largest contiguous free block below `dram_size`, used to say how much memory the OS may claim. */
uint64_t odr_free_bytes(uint64_t dram_size);

/* Total bytes the no-map regions consume inside DRAM. */
uint64_t odr_reserved_bytes(uint64_t dram_size);

#endif /* ODIN_RESERVATIONS_H */
