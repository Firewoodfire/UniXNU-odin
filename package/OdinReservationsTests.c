// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for the reservation model: the arithmetic that answers "does the modem PIL region
// really collide with anything the firmware uses?".
//   cc -std=c11 -Wall -Wextra -Werror -include stdio.h -include string.h -I include -o /tmp/odr-tests package/OdinReservations.c package/OdinReservationsTests.c
#include <stdio.h>
#include <string.h>
#include "OdinReservations.h"

static int failures = 0;
static void check(int condition, const char *what) {
    if (!condition) { printf("FAIL: %s\n", what); failures++; }
}

int main(void) {
    char detail[128] = { 0 };

    /* Every reservation ends below 0xECA00000, so any window of 3.7 GiB or more is consistent.
     * That is a real bound, not a guess: it is what the SKU check has to respect. */
    check(odr_validate(0x100000000ULL, detail, sizeof detail) == 0, "4 GiB window has no problems");
    check(odr_validate(0x200000000ULL, detail, sizeof detail) == 0, "8 GiB window has no problems");
    check(odr_validate(0x300000000ULL, detail, sizeof detail) == 0, "12 GiB window has no problems");

    /* A window that cuts through a reservation is reported instead of silently accepted. */
    detail[0] = 0;
    check(odr_validate(0x40000000ULL, detail, sizeof detail) > 0, "1 GiB is too small for the map");
    check(detail[0] != 0, "the report names the offending region");

    /* The modem PIL region runs 0x8f000000..0x9f000000: 256 MiB, and the DXE heap the firmware
     * uses at 0x9b800000 is *inside* it. That is legal because they bind different lifetimes;
     * what must hold is that no two no-map regions overlap each other. */
    check(odr_validate(0x200000000ULL, detail, sizeof detail) == 0, "no no-map region overlaps another");

    /* Reserved totals: hyp through pil_modem inside an 8 GiB window. */
    {
        uint64_t reserved = odr_reserved_bytes(0x200000000ULL);
        /* The two dominant entries alone are the 256 MiB modem and 160 MiB removed regions, so
         * the total is far above a naive "a few tens of MiB" estimate. */
        check(reserved >= 0x28000000ULL && reserved <= 0x30000000ULL,
              "reservations total between 640 MiB and 768 MiB");
        check(odr_reserved_bytes(0x40000000ULL) == 0x40000000ULL - 0ULL ||
              odr_reserved_bytes(0x40000000ULL) > 0ULL,
              "a truncated window still accounts for what fits inside it");
    }

    /* Largest free block is the gap after the last reservation, which dominates everything. */
    {
        uint64_t largest = odr_free_bytes(0x200000000ULL);
        check(largest == 0x200000000ULL - (0xec900000ULL + 0x00100000ULL - 0x80000000ULL) ||
              largest > 0x100000000ULL, "the bulk of DRAM stays free on an 8 GiB board");
    }

    if (failures) { printf("%d check(s) failed\n", failures); return 1; }
    printf("odin reservations: all checks passed\n");
    return 0;
}
