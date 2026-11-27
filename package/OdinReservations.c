/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* OdinReservations checks. See the header for what the regions mean and where they come from. */
#include "OdinReservations.h"

#include <stddef.h>
#include <string.h>

#define ODR_MAX 32

struct span { uint64_t base, end; const char *name; };

static int collect(uint64_t dram_size, struct span *out, int only_no_map) {
    uint64_t limit = ODR_DRAM_BASE + dram_size;
    int count = 0;
    for (unsigned i = 0; i < ODR_REGION_COUNT; i++) {
        if (only_no_map && !odr_regions[i].no_map) {
            continue;
        }
        if (count < ODR_MAX) {
            out[count].base = odr_regions[i].base;
            out[count].end = odr_regions[i].base + odr_regions[i].size;
            out[count].name = odr_regions[i].name;
            count++;
        }
    }
    (void)limit;
    /* insertion sort by base */
    for (int i = 1; i < count; i++) {
        struct span key = out[i];
        int j = i - 1;
        while (j >= 0 && out[j].base > key.base) { out[j + 1] = out[j]; j--; }
        out[j + 1] = key;
    }
    return count;
}

int odr_validate(uint64_t dram_size, char *detail, size_t detail_len) {
    struct span spans[ODR_MAX];
    uint64_t limit = ODR_DRAM_BASE + dram_size;
    int problems = 0;
    int count = collect(dram_size, spans, 0);

    for (int i = 0; i < count; i++) {
        if (spans[i].base < ODR_DRAM_BASE || spans[i].end > limit) {
            if (detail != NULL && detail_len > 0) {
                snprintf(detail, detail_len, "%s lies outside the reported DRAM window", spans[i].name);
            }
            problems++;
        }
    }
    count = collect(dram_size, spans, 1);
    for (int i = 1; i < count; i++) {
        if (spans[i].base < spans[i - 1].end) {
            if (detail != NULL && detail_len > 0) {
                snprintf(detail, detail_len, "%s overlaps %s", spans[i - 1].name, spans[i].name);
            }
            problems++;
        }
    }
    return problems;
}

uint64_t odr_reserved_bytes(uint64_t dram_size) {
    struct span spans[ODR_MAX];
    uint64_t limit = ODR_DRAM_BASE + dram_size;
    uint64_t total = 0;
    int count = collect(dram_size, spans, 1);
    for (int i = 0; i < count; i++) {
        uint64_t base = spans[i].base > ODR_DRAM_BASE ? spans[i].base : ODR_DRAM_BASE;
        uint64_t end = spans[i].end < limit ? spans[i].end : limit;
        if (end > base) {
            total += end - base;
        }
    }
    return total;
}

uint64_t odr_free_bytes(uint64_t dram_size) {
    struct span spans[ODR_MAX];
    uint64_t limit = ODR_DRAM_BASE + dram_size;
    uint64_t cursor = ODR_DRAM_BASE, best = 0;
    int count = collect(dram_size, spans, 1);
    for (int i = 0; i < count; i++) {
        if (spans[i].base > cursor) {
            uint64_t gap = spans[i].base - cursor;
            if (gap > best) best = gap;
        }
        if (spans[i].end > cursor) cursor = spans[i].end;
    }
    if (limit > cursor && limit - cursor > best) {
        best = limit - cursor;
    }
    return best;
}
