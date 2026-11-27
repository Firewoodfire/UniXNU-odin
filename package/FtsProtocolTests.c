// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for FtsProtocol: a scripted mock bus records every transaction and replays the
// controller's answers, so the framing the vendor driver uses is asserted byte by byte without
// hardware.
//   cc -std=c11 -Wall -Wextra -Werror -o /tmp/fts-protocol-tests package/FtsProtocol.c package/FtsProtocolTests.c
#include <stdio.h>
#include <string.h>
#include "FtsProtocol.h"

#define LOG_TRANSACTIONS 32
#define LOG_BYTES 1024
#define SCRIPT_RESPONSES 16

static uint8_t g_log[LOG_TRANSACTIONS][LOG_BYTES];
static size_t g_log_len[LOG_TRANSACTIONS];
static int g_log_count;

static uint8_t g_script[SCRIPT_RESPONSES][LOG_BYTES];
static size_t g_script_len[SCRIPT_RESPONSES];
static unsigned g_script_heads[SCRIPT_RESPONSES];   /* 1 = the response carries a dummy byte */
static unsigned g_script_count, g_script_next;
static int g_sticky_response;   /* replay the last scripted response when the script runs out */

static unsigned g_ms_delays, g_us_delays;

static void script_reset(void) {
    g_log_count = 0;
    memset(g_log_len, 0, sizeof g_log_len);
    g_script_count = 0;
    g_script_next = 0;
    g_ms_delays = g_us_delays = 0;
}

static void script_reply(const uint8_t *bytes, size_t len, int with_dummy) {
    unsigned slot = g_script_count++;
    g_script[slot][0] = 0;                 // dummy byte position
    memcpy(&g_script[slot][with_dummy ? 1 : 0], bytes, len);
    g_script_len[slot] = len + (with_dummy ? 1 : 0);
    g_script_heads[slot] = with_dummy ? 1u : 0u;
}

static int mock_xfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len, int keep_cs) {
    unsigned slot;
    (void)ctx; (void)keep_cs;
    if (tx != NULL) {
        /* A full log stops recording but must not fail the transfer, or a long poll loop would
         * report a bus error instead of the timeout under test. */
        if (g_log_count >= LOG_TRANSACTIONS || len > LOG_BYTES) return 0;
        memcpy(g_log[g_log_count], tx, len);
        g_log_len[g_log_count] = len;
        g_log_count++;
        return 0;
    }
    if (g_script_next >= g_script_count) {
        if (!g_sticky_response || g_script_count == 0u) return -1;
        slot = g_script_count - 1u;
    } else {
        slot = g_script_next++;
    }
    if (len != g_script_len[slot]) return -1;
    memcpy(rx, g_script[slot], len);
    return 0;
}

static void mock_delay_us(void *ctx, unsigned us) { (void)ctx; (void)us; g_us_delays++; }
static void mock_delay_ms(void *ctx, unsigned ms) { (void)ctx; (void)ms; g_ms_delays++; }

static struct fts_bus g_bus = { NULL, mock_xfer, mock_delay_us, mock_delay_ms };

static int failures = 0;
static void check(int condition, const char *what) {
    if (!condition) { printf("FAIL: %s\n", what); failures++; }
}
static int last_transaction_equals(const uint8_t *expected, size_t len) {
    if (g_log_count == 0 || g_log_len[g_log_count - 1] != len) return 0;
    return memcmp(g_log[g_log_count - 1], expected, len) == 0;
}

/* Independent reference for the CRC-8 spec the vendor implements. */
static uint8_t reference_crc8_9b(const uint8_t *data, size_t size) {
    uint8_t r = 0;
    for (size_t i = 0; i < size; i++) {
        r = (uint8_t)(r ^ data[i]);
        for (int b = 0; b < 8; b++) {
            r = (uint8_t)((r & 0x80u) ? (uint8_t)((r << 1) ^ 0x9Bu) : (uint8_t)(r << 1));
        }
    }
    return r;
}

static uint8_t ftb[FTS_FW_OFF_PAGE_COUNTS + 64];

static void build_ftb(uint8_t chip_low, uint8_t chip_high, uint32_t sec0, uint32_t sec1,
                      uint32_t sec2, uint32_t sec3, uint32_t pages_code, uint32_t pages_panel,
                      uint32_t pages_cx) {
    memset(ftb, 0, sizeof ftb);
    ftb[FTS_FW_OFF_SIGNATURE] = 0x55; ftb[FTS_FW_OFF_SIGNATURE + 1] = 0xAA;
    ftb[FTS_FW_OFF_SIGNATURE + 2] = 0x55; ftb[FTS_FW_OFF_SIGNATURE + 3] = 0xAA;
    ftb[FTS_FW_OFF_VERSION] = 1;
    ftb[FTS_FW_OFF_TARGET] = chip_low;
    ftb[FTS_FW_OFF_TARGET + 1] = chip_high;
    ftb[FTS_FW_OFF_SEC0_SIZE] = (uint8_t)sec0; ftb[FTS_FW_OFF_SEC0_SIZE + 1] = (uint8_t)(sec0 >> 8);
    ftb[FTS_FW_OFF_SEC1_SIZE] = (uint8_t)sec1; ftb[FTS_FW_OFF_SEC1_SIZE + 1] = (uint8_t)(sec1 >> 8);
    ftb[FTS_FW_OFF_SEC2_SIZE] = (uint8_t)sec2; ftb[FTS_FW_OFF_SEC2_SIZE + 1] = (uint8_t)(sec2 >> 8);
    ftb[FTS_FW_OFF_SEC3_SIZE] = (uint8_t)sec3; ftb[FTS_FW_OFF_SEC3_SIZE + 1] = (uint8_t)(sec3 >> 8);
    /* single bytes at consecutive offsets, as ftsFlash.c:512-516 indexes them; the fourth count
     * is the image config pages, which the vendor leaves non-zero here and only tests for zero. */
    ftb[FTS_FW_OFF_PAGE_COUNTS] = (uint8_t)pages_code;
    ftb[FTS_FW_OFF_PAGE_COUNTS + 1] = (uint8_t)pages_panel;
    ftb[FTS_FW_OFF_PAGE_COUNTS + 2] = (uint8_t)pages_cx;
    ftb[FTS_FW_OFF_PAGE_COUNTS + 3] = 1;
}

int main(void) {
    script_reset();

    /* 1. Interrupt clear must match the vendor's raw frame exactly (fts.c:2544-2546). */
    check(fts_clear_interrupt(&g_bus) == FTS_OK, "clear interrupt succeeds");
    {
        const uint8_t expected[] = { 0xFA, 0x20, 0x00, 0x00, 0x29, 0x02 };
        check(last_transaction_equals(expected, sizeof expected), "IER clear frame");
    }

    /* 2. Hardware register read: command frame then a receive carrying a dummy byte. */
    {
        const uint8_t id[2] = { FTS_DCHIP_ID_0, FTS_DCHIP_ID_1 };
        uint8_t lo = 0, hi = 0;
        script_reset();
        script_reply(id, sizeof id, 1);
        check(fts_read_chip_id(&g_bus, &lo, &hi) == FTS_OK, "chip id accepted");
        check(lo == 0x36 && hi == 0x40, "SALIXP identity decoded past the dummy byte");
        {
            const uint8_t expected[] = { 0xFB, 0x20, 0x00, 0x00, 0x00 };
            check(g_log_count == 1 && last_transaction_equals(expected, sizeof expected),
                  "read issued the 5-byte address frame first");
        }
    }

    /* 3. A mismatched chip is refused rather than reported as success. */
    {
        const uint8_t wrong[2] = { 0x36, 0x48 };
        uint8_t lo = 0, hi = 0;
        script_reset();
        script_reply(wrong, sizeof wrong, 1);
        check(fts_read_chip_id(&g_bus, &lo, &hi) == FTS_ERR_NODEV, "other FTM5 parts refused");
    }

    /* 4. System reset writes the boot-from-flash value. */
    script_reset();
    check(fts_system_reset(&g_bus, FTS_SYSTEM_RESET_BOOT_FLASH) == FTS_OK, "reset write");
    {
        const uint8_t expected[] = { 0xFA, 0x20, 0x00, 0x00, 0x24, 0x81 };
        check(last_transaction_equals(expected, sizeof expected), "reset frame 0x81");
    }
    script_reset();
    check(fts_system_reset(&g_bus, FTS_SYSTEM_RESET_HOLD_M3) == FTS_OK, "M3 hold");
    {
        const uint8_t expected[] = { 0xFA, 0x20, 0x00, 0x00, 0x24, 0x01 };
        check(last_transaction_equals(expected, sizeof expected), "M3 hold frame 0x01");
    }

    /* 5. SPI4 bring-up: five writes in the documented order, then a sleep. */
    script_reset();
    check(fts_spi4_mode_set(&g_bus) == FTS_OK, "spi4 mode set");
    check(g_log_count == 5, "spi4 sequence length");
    {
        const uint8_t e0[] = { 0xFA, 0x20, 0x00, 0x00, 0x32, 0x10 };
        const uint8_t e1[] = { 0xFA, 0x20, 0x00, 0x00, 0x34, 0x02 };
        const uint8_t e2[] = { 0xFA, 0x20, 0x00, 0x00, 0x3E, 0x07 };
        const uint8_t e3[] = { 0xFA, 0x20, 0x00, 0x00, 0x3D, 0x30 };
        const uint8_t e4[] = { 0xFA, 0x20, 0x00, 0x00, 0x2D, 0x02 };
        check(memcmp(g_log[0], e0, 6) == 0, "GPIO dir");
        check(memcmp(g_log[1], e1, 6) == 0, "GPIO pullup");
        check(memcmp(g_log[2], e2, 6) == 0, "GPIO cfg3 before cfg0");
        check(memcmp(g_log[3], e3, 6) == 0, "GPIO cfg0");
        check(memcmp(g_log[4], e4, 6) == 0, "ICR SPI4 mask last");
        check(g_ms_delays == 1, "one millisecond settle after the remux");
    }

    /* 6. FIFO read: eight bytes, remaining count from byte 7. */
    {
        uint8_t first[8] = { FTS_EVT_CONTROLLER_READY, 0, 0, 0, 0, 0, 0, 0 };
        uint8_t events[8];
        unsigned remaining = 99;
        script_reset();
        script_reply(first, sizeof first, 1);
        check(fts_fifo_read_events(&g_bus, events, 1, &remaining) == 1, "one event read");
        check(events[0] == first[0], "event byte preserved");
        check(remaining == 0, "no events pending");
        first[7] = 5;
        script_reset();
        script_reply(first, sizeof first, 1);
        check(fts_fifo_read_events(&g_bus, events, 1, &remaining) == 1, "single slot read");
        check(remaining == 5, "pending events reported to the caller");
    }

    /* 7. Controller-ready wait succeeds on the matching event id. */
    {
        uint8_t ready[8] = { FTS_EVT_CONTROLLER_READY, 0, 0, 0, 0, 0, 0, 0 };
        script_reset();
        script_reply(ready, sizeof ready, 1);
        check(fts_wait_controller_ready(&g_bus) == FTS_OK, "ready event accepted");
    }

    /* 7b. The id is a whole byte. A 0x30 byte has the same high nibble but is a leave-point
     * event, and accepting it would let the driver finish a reset before the controller was up. */
    {
        uint8_t shifted[8] = { (uint8_t)(FTS_EVT_CONTROLLER_READY << 4), 0, 0, 0, 0, 0, 0, 0 };
        script_reset();
        script_reply(shifted, sizeof shifted, 1);
        g_sticky_response = 1;            /* every one of the 300 polls sees the same wrong byte */
        check(fts_wait_controller_ready(&g_bus) == FTS_ERR_TIMEOUT,
              "a shifted controller-ready byte is not accepted as ready");
        g_sticky_response = 0;
    }
    {
        /* [V] fts.c:4846-4855: the dispatch index is the high nibble, 0x13 enter -> 1, 0x33 leave
         * -> 3, and the low nibble is the constant point marker 3. */
        check(FTS_EVENT_ID(FTS_EVT_ENTER_POINT) == 0x10u && FTS_EVENT_INDEX(FTS_EVT_ENTER_POINT) == 1u,
              "enter point dispatches to handler 1");
        check(FTS_EVENT_INDEX(FTS_EVT_MOTION_POINT) == 2u && FTS_EVENT_INDEX(FTS_EVT_LEAVE_POINT) == 3u,
              "motion and leave dispatch to 2 and 3");
        check(FTS_EVENT_INDEX(FTS_EVT_NOEVENT) == 0u, "no event is index 0, the batch terminator");
    }
    /* 7c. Scan mode frames, including the short low-power form. */
    {
        script_reset();
        check(fts_scan_mode_set(&g_bus, FTS_SCAN_MODE_ACTIVE, FTS_SCAN_ENABLE_SENSING) == FTS_OK,
              "sensing on");
        const uint8_t want_on[] = { FTS_CMD_SCAN_MODE, 0x00, 0x01 };
        check(g_log_len[0] == 3 && memcmp(g_log[0], want_on, 3) == 0, "active mode is three bytes");
        script_reset();
        check(fts_scan_mode_set(&g_bus, FTS_SCAN_MODE_LOW_POWER, 0) == FTS_OK, "low power accepted");
        check(g_log_len[0] == 2, "low power is sent as two bytes, without the settings byte");
        script_reset();
        check(fts_scan_mode_set(&g_bus, 0x04, 0) == FTS_ERR_PARAM, "an unknown selector refuses");
    }

    /* 8. Sys info read: 208 bytes past a dummy, framebuffer opcode. */
    {
        uint8_t payload[FTS_SYS_INFO_SIZE];
        for (unsigned i = 0; i < sizeof payload; i++) payload[i] = (uint8_t)i;
        script_reset();
        script_reply(payload, sizeof payload, 1);
        uint8_t out[FTS_SYS_INFO_SIZE];
        check(fts_read_sys_info(&g_bus, out, 0) == FTS_OK, "sys info read");
        check(out[0] == 0 && out[207] == 207, "dummy byte dropped, tail preserved");
        {
            const uint8_t expected[] = { 0xA7, 0x00, 0x00 };
            check(last_transaction_equals(expected, sizeof expected) ||
                  memcmp(g_log[0], expected, sizeof expected) == 0, "framebuffer read frame");
        }
    }

    /* 9. .ftb validation and area arithmetic. */
    build_ftb(FTS_DCHIP_ID_0, FTS_DCHIP_ID_1, 16, 8, 4, 0, 20, 10, 5);
    {
        uint32_t payload = 0;
        uint32_t code_words, cx_start, config_start;
        check(fts_ftb_check(ftb, sizeof ftb, &payload) == FTS_OK, "valid header accepted");
        check(payload == 28, "payload size is the sum of the sections");
        fts_ftb_area_words(ftb, &code_words, &cx_start, &config_start);
        check(code_words == FTS_FLASH_ADDR_CODE, "code area starts at zero");
        check(cx_start == (20u + 10u) * (FTS_FLASH_PAGE_SIZE / 4u), "CX start from page counts");
        check(config_start == (20u + 10u + 5u) * (FTS_FLASH_PAGE_SIZE / 4u), "config start");
    }
    build_ftb(0x36, 0x48, 16, 8, 4, 0, 20, 10, 5);
    check(fts_ftb_check(ftb, sizeof ftb, NULL) == FTS_ERR_NODEV, "wrong target chip refused");
    build_ftb(FTS_DCHIP_ID_0, FTS_DCHIP_ID_1, 9999, 0, 0, 0, 0, 0, 0);
    check(fts_ftb_check(ftb, sizeof ftb, NULL) == FTS_ERR_FORMAT, "oversized section refused");
    build_ftb(FTS_DCHIP_ID_0, FTS_DCHIP_ID_1, 16, 8, 4, 0, 0, 0, 0);
    build_ftb(FTS_DCHIP_ID_0, FTS_DCHIP_ID_1, 16, 8, 4, 0, 44, 1, 2);
    {
        /* The page counts this board's own st_fts_k8.ftb carries (facts/, not committed): code 44,
         * panel 1, cx 2, image config 1. Parsed as 32-bit fields the same bytes read 0x0102012C and
         * would aim the burn at a CX area 16 GiB into flash. */
        uint32_t code_words, cx_start, config_start;
        fts_ftb_area_words(ftb, &code_words, &cx_start, &config_start);
        check(cx_start == 45u * (FTS_FLASH_PAGE_SIZE / 4u),
              "the real board's CX area starts after 44 code and 1 panel page");
        check(config_start == 47u * (FTS_FLASH_PAGE_SIZE / 4u),
              "the real board's config area starts after cx page 2 as well");
        {
            uint32_t as_word = 0;
            fts_ftb_field(ftb, FTS_FW_OFF_PAGE_COUNTS, &as_word);
            const uint32_t wrong_base = as_word * (FTS_FLASH_PAGE_SIZE / 4u);
            check(as_word == 0x0102012Cu && wrong_base != cx_start,
                  "those four bytes read as one word land on a base hundreds of thousands of pages out");
        }
    }
    build_ftb(FTS_DCHIP_ID_0, FTS_DCHIP_ID_1, 16, 8, 4, 0, 44, 1, 0);
    {
        uint32_t code_words, cx_start, config_start;
        fts_ftb_area_words(ftb, &code_words, &cx_start, &config_start);
        check(cx_start == FTS_FLASH_ADDR_CX && config_start == FTS_FLASH_ADDR_CONFIG,
              "a zero among the four counts, not only a zero sum, selects the fixed bases");
    }
    build_ftb(FTS_DCHIP_ID_0, FTS_DCHIP_ID_1, 16, 8, 4, 0, 0, 0, 0);
    {
        uint32_t code_words, cx_start, config_start;
        ftb[FTS_FW_OFF_SIGNATURE] = 0x00;
        check(fts_ftb_check(ftb, sizeof ftb, NULL) == FTS_ERR_FORMAT, "bad signature refused");
        ftb[FTS_FW_OFF_SIGNATURE] = 0x55;
        fts_ftb_area_words(ftb, &code_words, &cx_start, &config_start);
        check(cx_start == FTS_FLASH_ADDR_CX && config_start == FTS_FLASH_ADDR_CONFIG,
              "zero page counts fall back to the fixed bases");
    }

    /* 10. CRC-8 with polynomial 0x9B matches an independent implementation. */
    {
        const uint8_t data[] = { 0x01, 0x80, 0x02, 0x00, 0xAA, 0x55, 0x36, 0x40 };
        uint8_t crc = 0;
        check(fts_crc8(data, sizeof data, &crc) == FTS_OK, "crc8 runs");
        check(crc == reference_crc8_9b(data, sizeof data), "crc8 matches the 0x9B spec");
        check(fts_crc8((const uint8_t *)"123456789", 9, &crc) == FTS_OK &&
              crc == reference_crc8_9b((const uint8_t *)"123456789", 9), "crc8 check string");
    }

    /* 11. Super-resolution point decoding, in the 10800x24000 axis space this board reports. */
    {
        struct fts_touch t;
        uint8_t event[8] = { 0x30, 0x21, 0x23, 0x01, 0x56, 0x04, 0xAB, 0xCD };
        check(fts_decode_point(event, &t) == FTS_OK, "decode runs");
        check(t.x == 0x0123u && t.y == 0x0456u, "16-bit x and y from the super-resolution path");
        check(t.id == 2u && t.type == 1u, "contact id and type split out of byte 1");
        check(t.major == (((0x30u & 0x0Cu) << 2) | (0xABu >> 4)), "major axis formula");
        check(t.minor == (((0xCDu & 0xC0u) >> 2) | (0xABu & 0x0Fu)), "minor axis formula");
        event[2] = 0xFF; event[3] = 0xFF;
        check(fts_decode_point(event, &t) == FTS_OK && t.x == FTS_AXIS_X_MAX - 1u,
              "x clamped into the reported axis space");
    }

    /* 11b. Flash burn frames, asserted against the vendor literals. */
    {
        const uint8_t ready[2] = { 0x00, 0x00 };
        const uint8_t busy[2] = { 0x00, 0x80 };
        uint8_t mask[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
        script_reset();
        check(fts_hold_m3(&g_bus) == FTS_OK, "hold M3");
        {
            const uint8_t e[] = { 0xFA, 0x20, 0x00, 0x00, 0x24, 0x01 };
            check(memcmp(g_log[0], e, sizeof e) == 0, "hold M3 frame");
            check(g_log_count == 6, "hold M3 re-applies the five SPI4 writes");
        }
        script_reset();
        check(fts_flash_unlock(&g_bus) == FTS_OK, "flash unlock");
        {
            const uint8_t e0[] = { 0xFA, 0x20, 0x00, 0x00, 0x25, 0x20 };
            const uint8_t e1[] = { 0xFA, 0x20, 0x00, 0x00, 0x6B, 0x00 };
            check(memcmp(g_log[0], e0, 6) == 0 && memcmp(g_log[1], e1, 6) == 0,
                  "unlock pair in order");
        }
        script_reset();
        check(fts_flash_erase_unlock(&g_bus) == FTS_OK, "erase unlock");
        {
            const uint8_t e[] = { 0xFA, 0x20, 0x00, 0x00, 0xDE, 0x03 };
            check(memcmp(g_log[0], e, 6) == 0, "erase unlock frame");
        }
        script_reset();
        check(fts_flash_power_guards(&g_bus) == FTS_OK, "power guards");
        {
            const uint8_t e0[] = { 0xFA, 0x20, 0x00, 0x00, 0x1B, 0x66 };
            const uint8_t e1[] = { 0xFA, 0x20, 0x00, 0x00, 0x68, 0x13 };
            check(memcmp(g_log[0], e0, 6) == 0 && memcmp(g_log[1], e1, 6) == 0,
                  "UVLO then auto power down");
        }
        script_reset();
        check(fts_flash_set_page_mask(&g_bus, mask) == FTS_OK, "page mask");
        {
            const uint8_t e[] = { 0xFA, 0x20, 0x00, 0x01, 0x28, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
            check(g_log_len[0] == 11 && memcmp(g_log[0], e, 11) == 0, "mask frame is 11 bytes");
        }
        script_reset();
        check(fts_flash_erase_page(&g_bus, mask) == FTS_OK, "erase page");
        {
            const uint8_t e0[] = { 0xFA, 0x20, 0x00, 0x00, 0x6A, 0x80 };
            const uint8_t e2[] = { 0xFA, 0x20, 0x00, 0x00, 0x6B, 0x00, 0xFF, 0x1C, 0x90 };
            check(memcmp(g_log[0], e0, 6) == 0, "erase start frame");
            check(g_log_count == 3 && memcmp(g_log[2], e2, 9) == 0, "erase trigger frame");
        }
        script_reset();
        script_reply(busy, sizeof busy, 1);
        script_reply(busy, sizeof busy, 1);
        script_reply(ready, sizeof ready, 1);
        check(fts_flash_wait_ready(&g_bus, FTS_FLASH_DMA_REG) == FTS_OK, "ready after two busy reads");
        check(g_ms_delays == 2, "50 ms waited per busy poll");
        script_reset();
        script_reply(busy, sizeof busy, 1);
        g_sticky_response = 1;
        check(fts_flash_wait_ready(&g_bus, FTS_FLASH_DMA_REG) == FTS_ERR_TIMEOUT,
              "a permanently busy flash times out");
        g_sticky_response = 0;
        script_reset();
        {
            uint8_t data[32];
            for (unsigned i = 0; i < sizeof data; i++) data[i] = (uint8_t)i;
            check(fts_flash_stage(&g_bus, FTS_DMA_STAGING_ADDR / 4u, data, sizeof data) == FTS_OK,
                  "staging write accepted");
            check(g_log[0][0] == 0xFA && g_log[0][1] == 0x00 && g_log[0][2] == 0x04 &&
                  g_log[0][3] == 0x00 && g_log[0][4] == 0x00, "staging address big-endian");
            check(g_log_len[0] == 37 && g_log[0][5] == 0 && g_log[0][36] == 31,
                  "frame is header plus 32 data bytes");
            check(fts_flash_stage(&g_bus, 0x1000u, data, 33) == FTS_ERR_PARAM,
                  "a non word multiple is refused");
        }
        script_reset();
        {
            uint8_t m0 = 0, m1 = 0;
            fts_ftb_field((const uint8_t *)"\x00\x00", 0, (uint32_t *)&m0);
            (void)m0; (void)m1;
            check(fts_flash_program(&g_bus, 0x1234, 32) == FTS_OK, "program frame pair");
            check(g_log[0][4] == 0x72 && g_log[0][7] == 0x34 && g_log[0][8] == 0x12 &&
                  g_log[0][9] == 0x07 && g_log[0][10] == 0x00,
                  "DMA config carries the target word and the count minus one");
            check(g_log_len[1] == 12 && g_log[1][11] == 0xC0, "start frame ends with the DMA code");
            check(fts_flash_program(&g_bus, 0u, 0u) == FTS_ERR_PARAM, "zero byte count refused");
        }
        script_reset();
        {
            uint8_t image[32];
            uint8_t mask[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
            const uint8_t ready2[2] = { 0x00, 0x00 };
            for (unsigned i = 0; i < sizeof image; i++) image[i] = (uint8_t)(i + 1);
            script_reply(ready2, sizeof ready2, 1);   /* erase completion */
            script_reply(ready2, sizeof ready2, 1);   /* program completion */
            check(fts_flash_burn_section(&g_bus, image, sizeof image, 0x2000, mask) == FTS_OK,
                  "one chunk burns end to end");
            check(g_log_count == 3 + 1 + 1 + 2 + 1, "erase frames, waits, staging and program");
        }
    }

    /* 12. Bad arguments are refused without touching the bus. */
    script_reset();
    check(fts_read_hw_reg(&g_bus, FTS_REG_CHIP_ID, NULL, 4) == FTS_ERR_PARAM, "null output refused");
    check(g_log_count == 0, "no transaction for a refused call");

    if (failures) { printf("%d check(s) failed\n", failures); return 1; }
    printf("fts protocol: all checks passed\n");
    return 0;
}
