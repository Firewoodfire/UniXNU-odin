/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* OdinTouchReport implementation; the reasoning is in the header. */
#include "OdinTouchReport.h"

#include <stddef.h>

static struct otr_slot *find_slot(struct otr_report *r, uint32_t controller_id) {
    for (unsigned i = 0; i < OTR_MAX_CONTACTS; i++) {
        if (r->slots[i].down && r->slots[i].controller_id == controller_id) {
            return &r->slots[i];
        }
    }
    return NULL;
}

static struct otr_slot *free_slot(struct otr_report *r) {
    for (unsigned i = 0; i < OTR_MAX_CONTACTS; i++) {
        if (!r->slots[i].down) {
            return &r->slots[i];
        }
    }
    return NULL;
}

void otr_init(struct otr_report *report) {
    for (unsigned i = 0; i < OTR_MAX_CONTACTS; i++) {
        report->slots[i].surface_id = OTR_ID_NONE;
        report->slots[i].controller_id = OTR_ID_NONE;
        report->slots[i].down = 0;
        report->slots[i].x = report->slots[i].y = 0;
        report->slots[i].major = report->slots[i].minor = 0;
        report->slots[i].angle = 0;
        report->slots[i].type = 0;
    }
    report->count = 0;
    report->frame = 0;
    report->next_surface_id = 1;   /* 0 is left unused so a zeroed report reads as no contact */
}

void otr_transform(uint32_t axis_x, uint32_t axis_y, const struct otr_placement *placement,
                   uint32_t *x, uint32_t *y) {
    uint32_t px = axis_x / OTR_AXIS_DIVISOR;
    uint32_t py = axis_y / OTR_AXIS_DIVISOR;
    uint32_t limit_x = OTR_PANEL_X - 1u;
    uint32_t limit_y = OTR_PANEL_Y - 1u;

    if (px > limit_x) { px = limit_x; }
    if (py > limit_y) { py = limit_y; }

    if (placement != NULL) {
        if (placement->swap_x) { px = limit_x - px; }
        if (placement->swap_y) { py = limit_y - py; }
        if (placement->rotate_90) {
            /* Landscape consumer: portrait panel coordinates become (y, width - 1 - x). */
            uint32_t sx = px, sy = py;
            px = sy;
            py = limit_x - sx;
            limit_x = OTR_PANEL_Y - 1u;
            limit_y = OTR_PANEL_X - 1u;
            if (px > limit_x) { px = limit_x; }
            if (py > limit_y) { py = limit_y; }
        }
    }
    *x = px;
    *y = py;
}

void otr_apply(struct otr_report *report, const struct fts_touch *point,
               const struct otr_placement *placement, uint32_t x_max, uint32_t y_max) {
    struct otr_slot *slot = find_slot(report, point->id);
    if (slot == NULL) {
        return;
    }
    otr_transform(point->x, point->y, placement, &slot->x, &slot->y);
    slot->major = point->major;
    slot->minor = point->minor;
    slot->angle = point->angle;
    slot->type = point->type;
    (void)x_max;
    (void)y_max;
}

int otr_submit(struct otr_report *report, uint32_t event_kind, const struct fts_touch *point,
               uint32_t type_mask, const struct otr_placement *placement) {
    struct otr_slot *slot;

    if (report == NULL || point == NULL) {
        return OTR_ERR_PARAM;
    }
    if (point->type == 0u || point->type > FTS_TOUCH_HOVER) {
        return OTR_ERR_PARAM;      /* an unknown type means the frame is misparsed */
    }
    if ((type_mask & (1u << point->type)) == 0u) {
        return OTR_OK;             /* filtered types never reach a slot */
    }

    switch (event_kind) {
    case FTS_EVT_LEAVE_POINT:
        slot = find_slot(report, point->id);
        if (slot == NULL) {
            return OTR_OK;
        }
        slot->down = 0;
        slot->controller_id = OTR_ID_NONE;
        slot->surface_id = OTR_ID_NONE;
        if (report->count > 0u) {
            report->count--;
        }
        report->frame++;
        return OTR_OK;

    case FTS_EVT_ENTER_POINT:
        slot = find_slot(report, point->id);
        if (slot == NULL) {
            slot = free_slot(report);
            if (slot == NULL) {
                return OTR_ERR_FULL;
            }
            slot->down = 1;
            slot->controller_id = point->id;
            slot->surface_id = report->next_surface_id++;
            report->count++;
        }
        otr_apply(report, point, placement, 0u, 0u);
        report->frame++;
        return OTR_OK;

    case FTS_EVT_MOTION_POINT:
        if (find_slot(report, point->id) == NULL) {
            /* A motion without an enter happens when the first interrupt of a touch was
             * dropped; treat it as an enter so the contact is never stranded invisible. */
            return otr_submit(report, FTS_EVT_ENTER_POINT, point, type_mask, placement);
        }
        otr_apply(report, point, placement, 0u, 0u);
        report->frame++;
        return OTR_OK;

    default:
        return OTR_ERR_PARAM;
    }
}
