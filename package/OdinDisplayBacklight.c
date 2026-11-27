/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "OdinDisplayBacklight.h"

#include <stddef.h>

uint32_t odb_wire_level(uint32_t level)
{
    /* [V] dsi_panel.c:583-584 applies the exchange exactly when the panel declares
     * qcom,mdss-dsi-bl-inverted-dbv, which odin's does ([V] panel dtsi:39). Written as a
     * conditional rather than folded in, so the alternative case stays checkable. */
    return DB_BL_INVERTED_DBV ? db_backlight_wire_level(level) : level;
}

int odb_check_level(uint32_t level, uint32_t *out)
{
    /* Two different bounds, because they fail for two different reasons. The driver's own
     * ceiling is the 16-bit field ([V] dsi_panel.c:562); the panel's declared range is a board
     * constraint, and exceeding it is not something the wire format would notice. */
    if (out == NULL) return ODB_ERR_PARAM;
    if (level > DB_BL_FORMAT_MAX) return ODB_ERR_PARAM;
    if (level < DB_BL_MIN || level > DB_BL_MAX) return ODB_ERR_RANGE;
    *out = level;
    return ODB_OK;
}

int odb_build_packet(uint32_t level, uint8_t *packet, unsigned capacity)
{
    uint32_t checked, wire;
    int rc;

    if (packet == NULL || capacity < 3u) return ODB_ERR_PARAM;
    rc = odb_check_level(level, &checked);
    if (rc != ODB_OK) return rc;   /* the two bounds stay distinguishable to the caller */
    wire = odb_wire_level(checked);
    /* [V] drm_mipi_dsi.c:1057-1061: payload[2] = { brightness & 0xff, brightness >> 8 }. */
    packet[0] = (uint8_t)DB_DCS_SET_DISPLAY_BRIGHTNESS;
    packet[1] = (uint8_t)(wire & 0xffu);
    packet[2] = (uint8_t)(wire >> 8);
    return ODB_OK;
}

static int odb_send(struct odb_state *state, const struct odb_transport *bus, uint32_t level,
                    int *sent)
{
    uint8_t packet[3];
    int rc;

    if (sent != NULL) *sent = 0;
    rc = odb_build_packet(level, packet, sizeof packet);
    if (rc != ODB_OK) {
        state->refusals++;
        state->last_error = rc;
        return rc;
    }
    if (bus == NULL || bus->dcs_write == NULL) {
        state->refusals++;
        state->last_error = ODB_ERR_PARAM;
        return ODB_ERR_PARAM;
    }
    /* [V] dsi_panel.c:570-576, 594-596: the link is put into LP mode for this write only when
     * the panel is configured that way, and restored straight afterwards. */
    rc = bus->dcs_write(bus->ctx, packet, 3u, state->link_mode);
    if (rc != 0) {
        state->last_error = ODB_ERR_BUS;
        return ODB_ERR_BUS;
    }
    state->writes++;
    state->last_level = level;
    state->have_last = 1;
    state->held = 0;
    if (sent != NULL) *sent = 1;
    return ODB_OK;
}

void odb_init(struct odb_state *state, uint32_t initial_level)
{
    if (state == NULL) return;
    state->last_level = initial_level;
    state->have_last = 1;
    state->first_frame_seen = 0;
    state->held = 0;
    /* odin's panel sets no qcom,bl-dsc-cmd-state, and the driver's default for an absent
     * property is high-speed ([V] dsi_panel.c:2655-2662). */
    state->link_mode = ODB_MODE_HS;
    state->writes = state->skips = state->holds = state->refusals = 0;
    state->last_error = ODB_OK;
}

int odb_set(struct odb_state *state, const struct odb_transport *bus, uint32_t level, int *sent)
{
    uint32_t checked;
    int rc;

    if (state == NULL) return ODB_ERR_PARAM;
    if (sent != NULL) *sent = 0;
    rc = odb_check_level(level, &checked);
    if (rc != ODB_OK) {
        state->refusals++;
        state->last_error = rc;
        return rc;
    }

    /* [V] dsi_panel.c:659-661: an unchanged level is recorded and returns without a write.
     * Keeping that rule matters here because the panel is in command mode and a redundant 0x51
     * is a real packet on a real link. */
    if (state->have_last && state->last_level == checked) {
        state->skips++;
        return ODB_OK;
    }

    /* [V] dsi_panel.c:2567 with the panel's own bl-update-flag (dtsi:40): the first change is
     * held until a frame has been queued. The held level is the one that will be sent, so a
     * later request replaces it rather than queueing behind it. */
    if (DB_BL_DELAY_UNTIL_FIRST_FRAME && !state->first_frame_seen) {
        state->last_level = checked;
        state->held = 1;
        state->holds++;
        return ODB_OK;
    }

    return odb_send(state, bus, checked, sent);
}

int odb_first_frame(struct odb_state *state, const struct odb_transport *bus, int *sent)
{
    uint32_t pending;

    if (state == NULL) return ODB_ERR_PARAM;
    if (sent != NULL) *sent = 0;
    state->first_frame_seen = 1;
    if (!state->held) return ODB_OK;
    pending = state->last_level;
    state->held = 0;
    return odb_send(state, bus, pending, sent);
}
