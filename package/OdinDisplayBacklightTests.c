/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host tests for OdinDisplayBacklight.c: a recorded transport, and the byte order, the two
 * bounds and the two vendor holds asserted without a panel.
 *   cc -std=c11 -Wall -Wextra -Werror -I . -o /tmp/bl-tests \
 *      OdinDisplayBacklight.c OdinDisplayBoard.h OdinDisplayBacklightTests.c
 */
#include <stdio.h>
#include <string.h>

#include "OdinDisplayBacklight.h"

#define MAXW 8
static uint8_t g_packets[MAXW][8];
static unsigned g_packet_len[MAXW];
static int g_modes[MAXW];
static unsigned g_writes;
static int g_fail_next;
static int failures;

static void check(int c, const char *what) { if (!c) { printf("FAIL: %s\n", what); failures++; } }

static void bus_reset(void)
{
    g_writes = 0;
    g_fail_next = 0;
    memset(g_packets, 0, sizeof g_packets);
    memset(g_modes, 0, sizeof g_modes);
}

static int bus_write(void *ctx, const uint8_t *packet, unsigned len, int mode)
{
    (void)ctx;
    if (g_fail_next) return -1;
    if (g_writes < MAXW) {
        if (len > 8) len = 8;
        memcpy(g_packets[g_writes], packet, len);
        g_packet_len[g_writes] = len;
        g_modes[g_writes] = mode;
    }
    g_writes++;
    return 0;
}

static struct odb_transport bus_of(void)
{
    struct odb_transport bus = { NULL, bus_write };
    return bus;
}

int main(void)
{
    uint8_t packet[8];
    struct odb_state st;
    struct odb_transport bus = bus_of();
    uint32_t wire;
    int sent = -1;

    /* ---- 1. the byte order, both directions of the reasoning --------------------- */
    check(odb_build_packet(DB_BL_INIT_LEVEL, packet, sizeof packet) == ODB_OK, "init level encodes");
    check(packet[0] == 0x51 && packet[1] == 0x00 && packet[2] == 0x64,
          "level 100 goes out as 51 00 64");
    check(odb_wire_level(0x0F2Cu) == 0x2C0Fu, "inverted dbv exchanges the bytes");
    check(odb_build_packet(0x0F2Cu, packet, sizeof packet) == ODB_OK &&
          packet[1] == 0x0f && packet[2] == 0x2c,
          "and with the driver's low-parameter-first payload the level reads big-endian on the link");
    check(packet[1] != packet[2], "so the two bytes are not interchangeable");
    check(odb_build_packet(1000u, packet, sizeof packet) == ODB_OK &&
          (packet[1] != 0 || packet[2] != 0) && packet[1] == 0x03 && packet[2] == 0xe8,
          "a mid-range level keeps its own identity, which the discarded 8-bit scaling lost");
    check(odb_build_packet(3000u, packet, sizeof packet) == ODB_OK &&
          packet[1] == 0x0b && packet[2] == 0xb8, "and a higher one is a different packet");

    /* ---- 2. the two bounds are different failures --------------------------------- */
    check(odb_check_level(0x10000u, &wire) == ODB_ERR_PARAM, "above the 16-bit field is a format error");
    check(odb_check_level(DB_BL_MAX + 1u, &wire) == ODB_ERR_RANGE, "above the panel's range is a range error");
    check(odb_check_level(DB_BL_MIN - 1u, &wire) == ODB_ERR_RANGE, "and below it too");
    check(odb_check_level(DB_BL_MIN, &wire) == ODB_OK && wire == DB_BL_MIN, "the bottom of the range is legal");
    check(odb_check_level(DB_BL_MAX, &wire) == ODB_OK && wire == DB_BL_MAX, "and the top");
    check(odb_build_packet(DB_BL_MIN, NULL, 3u) == ODB_ERR_PARAM, "no packet refuses");
    check(odb_build_packet(DB_BL_MIN, packet, 2u) == ODB_ERR_PARAM, "and a two-byte buffer refuses");
    {
        int rc = odb_check_level(0u, &wire);
        check(rc == ODB_ERR_RANGE, "zero is outside the panel's range, not a special case");
    }

    /* ---- 3. skip-if-equal, as the vendor does it before any transport -------------- */
    bus_reset();
    odb_init(&st, DB_BL_INIT_LEVEL);
    check(st.last_level == DB_BL_INIT_LEVEL && st.first_frame_seen == 0, "init records the level");
    check(odb_set(&st, &bus, DB_BL_INIT_LEVEL, &sent) == ODB_OK && sent == 0, "an unchanged level sends nothing");
    check(g_writes == 0 && st.skips == 1, "and the bus is not touched");

    /* ---- 4. delay_until_first_frame ------------------------------------------------ */
    check(odb_set(&st, &bus, 200u, &sent) == ODB_OK && sent == 0, "the first change is held");
    check(g_writes == 0 && st.held && st.last_level == 200u, "held without a write, level recorded");
    check(odb_set(&st, &bus, 300u, &sent) == ODB_OK && st.last_level == 300u && st.holds == 2,
          "a later request replaces the held level instead of queueing behind it");
    check(odb_first_frame(&st, &bus, &sent) == ODB_OK && sent == 1, "the first frame releases it");
    check(g_writes == 1 && g_packet_len[0] == 3 && g_packets[0][0] == 0x51 &&
          g_packets[0][1] == 0x01 && g_packets[0][2] == 0x2c,
          "and only the newest level is written (300 -> 51 01 2c)");
    check(st.held == 0, "the hold is consumed");
    check(odb_first_frame(&st, &bus, &sent) == ODB_OK && sent == 0 && g_writes == 1,
          "a second frame notification sends nothing");
    sent = -1;
    check(odb_set(&st, &bus, 1000u, &sent) == ODB_OK && sent == 1 && g_writes == 2,
          "after the first frame changes go straight out");

    /* ---- 5. mode and failure bookkeeping ------------------------------------------- */
    check(g_modes[1] == ODB_MODE_HS, "odin writes brightness in high-speed mode");
    st.link_mode = ODB_MODE_LP;
    sent = 0;
    check(odb_set(&st, &bus, 2000u, &sent) == ODB_OK && g_modes[g_writes - 1] == ODB_MODE_LP,
          "a panel declared dsi_lp_mode would be sent in low-power mode instead");
    st.link_mode = ODB_MODE_HS;

    bus_reset();
    odb_init(&st, DB_BL_INIT_LEVEL);
    st.first_frame_seen = 1;
    g_fail_next = 1;
    check(odb_set(&st, &bus, 500u, &sent) == ODB_ERR_BUS, "a bus failure is reported");
    check(st.last_level == DB_BL_INIT_LEVEL && !st.held, "and the panel is not assumed to have changed");
    check(st.writes == 0 && g_writes == 0, "nothing is counted as written");
    g_fail_next = 0;
    sent = 0;
    check(odb_set(&st, &bus, 500u, &sent) == ODB_OK && sent == 1, "the same request works once the bus recovers");

    bus_reset();
    odb_init(&st, DB_BL_INIT_LEVEL);
    st.first_frame_seen = 1;
    check(odb_set(&st, NULL, 500u, &sent) == ODB_ERR_PARAM, "no transport refuses");
    check(odb_set(NULL, &bus, 500u, &sent) == ODB_ERR_PARAM, "and no state does");
    check(st.refusals == 1, "the refusal is counted");

    /* ---- 6. the range stays wide enough for what the board declares ---------------- */
    check(DB_BL_MAX == 4095u && DB_BL_FORMAT_MAX >= DB_BL_MAX,
          "the panel's top level fits the field the driver bounds at 0xffff");
    check(DB_HBM_MAX < DB_BL_MAX && DB_MAX_BRIGHTNESS_CLONE > DB_BL_MAX,
          "the mi,HBM and clone bands are recorded but unmodelled, and a level in them refuses here");
    check(odb_check_level(6000u, &wire) == ODB_ERR_RANGE,
          "including a clone-band level above the panel's declared maximum");

    if (failures) { printf("display-backlight: %d checks failed\n", failures); return 1; }
    printf("display-backlight: all checks passed\n");
    return 0;
}
