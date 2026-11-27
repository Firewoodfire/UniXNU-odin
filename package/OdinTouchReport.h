/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * OdinTouchReport - turn decoded FocalTech point events into a stable multi-touch report for
 * the HID front end.
 *
 * Why this exists in the device package: the controller reports contact ids, not surfaces, and
 * it emits separate enter, motion and leave events for the same finger (fts.c:4878-4990, event
 * ids 0x13/0x23/0x33). A consumer needs stable surface ids, one coherent snapshot per interrupt,
 * and panel units. The controller's axis space is ten times the panel on this board
 * (fts,x-max = 10800, fts,y-max = 24000 against a 1080x2400 panel, and the vendor applies no
 * scaling of its own - fts.c:3914-3921), so the division by ten happens here.
 *
 * Contact count: the vendor keeps ten slots (TOUCH_ID_MAX 10, fts.h:131).
 */
#ifndef ODIN_TOUCH_REPORT_H
#define ODIN_TOUCH_REPORT_H

#include "FtsProtocol.h"

#define OTR_MAX_CONTACTS  FTS_MAX_TOUCHES     /* 10 */
#define OTR_ID_NONE       0xFFFFFFFFu
#define OTR_PANEL_X       1080u               /* [V] dsi-panel-k8-42-02-0a-dsc-cmd.dtsi:52 */
#define OTR_PANEL_Y       2400u               /* [V] same line 53 */
#define OTR_AXIS_DIVISOR  10u                 /* [V] axis space is ten times the panel */

/* Which controller touch types may reach the consumer. [V] types 1..5, ftsSoftware.h:364-369.
 * Palm is excluded by default: the vendor delivers it as a distinct type rather than filtering
 * it in hardware, and a desktop pointer must not move because a wrist covered the panel. */
#define OTR_TYPE_FINGER  (1u << FTS_TOUCH_FINGER)
#define OTR_TYPE_GLOVE   (1u << FTS_TOUCH_GLOVE)
#define OTR_TYPE_STYLUS  (1u << FTS_TOUCH_STYLUS)
#define OTR_TYPE_PALM    (1u << FTS_TOUCH_PALM)
#define OTR_TYPE_HOVER   (1u << FTS_TOUCH_HOVER)
#define OTR_TYPE_DEFAULT (OTR_TYPE_FINGER | OTR_TYPE_GLOVE | OTR_TYPE_STYLUS)

struct otr_slot {
    uint32_t surface_id;      /* monotonic, never reused while another contact holds an id */
    uint32_t controller_id;   /* the id byte from the controller, or NONE when free */
    uint32_t x, y;            /* panel units, clamped */
    uint32_t major, minor;
    int32_t angle;
    uint32_t type;
    int down;
};

struct otr_report {
    struct otr_slot slots[OTR_MAX_CONTACTS];
    unsigned count;           /* slots in use */
    uint64_t frame;           /* increments once per accepted event batch */
    uint32_t next_surface_id;
};

/* Orientation the caller wants, because the vendor sets no rotation property on this board and
 * the port has not measured one yet: the report layer takes it as an argument instead of
 * baking in a guess. */
struct otr_placement {
    unsigned swap_x;          /* mirror horizontally (fts,swap-x) */
    unsigned swap_y;          /* mirror vertically (fts,swap-y) */
    unsigned rotate_90;       /* exchange the axes, for a landscape consumer */
};

#define OTR_OK             0
#define OTR_ERR_PARAM   (-22)
#define OTR_ERR_FULL    (-28)

void otr_init(struct otr_report *report);

/* Feed one decoded point with its event kind (FTS_EVT_ENTER_POINT, FTS_EVT_MOTION_POINT or
 * FTS_EVT_LEAVE_POINT). Returns OTR_OK, or OTR_ERR_FULL when the tenth slot is taken and this
 * is a new contact. */
int otr_submit(struct otr_report *report, uint32_t event_kind, const struct fts_touch *point,
               uint32_t type_mask, const struct otr_placement *placement);

/* Refresh an existing contact's coordinates in place, used for the second and later events of
 * one frame. */
void otr_apply(struct otr_report *report, const struct fts_touch *point,
               const struct otr_placement *placement, uint32_t x_max, uint32_t y_max);

/* Map controller axis units into panel units with the board's divisor, clamp and placement. */
void otr_transform(uint32_t axis_x, uint32_t axis_y, const struct otr_placement *placement,
                   uint32_t *x, uint32_t *y);

#endif /* ODIN_TOUCH_REPORT_H */
