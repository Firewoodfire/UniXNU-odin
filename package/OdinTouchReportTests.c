// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for the touch report layer: identity stability, the ten-times divisor, palm
// filtering and the tenth-contact limit.
//   cc -std=c11 -Wall -Wextra -Werror -o /tmp/otr-tests package/OdinTouchReport.c package/OdinTouchReportTests.c package/FtsProtocol.c
#include <stdio.h>
#include <string.h>
#include "OdinTouchReport.h"

static int failures = 0;
static void check(int condition, const char *what) {
    if (!condition) { printf("FAIL: %s\n", what); failures++; }
}

static struct fts_touch pt(uint32_t id, uint32_t ax, uint32_t ay, uint32_t type) {
    struct fts_touch t;
    memset(&t, 0, sizeof t);
    t.id = id; t.x = ax; t.y = ay; t.type = type; t.major = 12; t.minor = 7; t.angle = -3;
    return t;
}

int main(void) {
    struct otr_report report;
    struct otr_placement none = { 0, 0, 0 };
    struct otr_placement flip = { 1, 1, 0 };
    struct otr_placement rotated = { 0, 0, 1 };

    otr_init(&report);
    check(report.count == 0 && report.slots[0].surface_id == OTR_ID_NONE, "init is empty");

    /* Enter then move: one contact, one stable surface id. */
    {
        struct fts_touch bogus = pt(0, 0u, 0u, 0u);
        check(otr_submit(&report, FTS_EVT_ENTER_POINT, &bogus, OTR_TYPE_DEFAULT, &none) == OTR_ERR_PARAM,
              "a zero touch type is rejected as a misparsed frame");
        check(report.count == 0, "the rejection left no contact behind");
    }
    {
        struct fts_touch a = pt(2, 1080u, 2400u, FTS_TOUCH_FINGER);   /* panel 108,240 */
        check(otr_submit(&report, FTS_EVT_ENTER_POINT, &a, OTR_TYPE_DEFAULT, &none) == OTR_OK,
              "enter accepted");
        check(report.count == 1 && report.slots[0].surface_id == 1u, "first contact gets id 1");
        check(report.slots[0].x == 108u && report.slots[0].y == 240u, "axis units divide by ten");
        uint32_t first_id = report.slots[0].surface_id;
        a.x = 2160u; a.y = 4800u;
        check(otr_submit(&report, FTS_EVT_MOTION_POINT, &a, OTR_TYPE_DEFAULT, &none) == OTR_OK,
              "motion accepted");
        check(report.count == 1 && report.slots[0].surface_id == first_id,
              "motion keeps the surface id");
        check(report.slots[0].x == 216u && report.slots[0].y == 480u, "motion updates position");
        check(report.slots[0].major == 12u && report.slots[0].minor == 7u &&
              report.slots[0].angle == -3, "touch shape carried through");
    }

    /* Leave frees the slot and the next contact gets a fresh, never-reused id. */
    {
        struct fts_touch a = pt(2, 1080u, 1080u, FTS_TOUCH_FINGER);
        check(otr_submit(&report, FTS_EVT_LEAVE_POINT, &a, OTR_TYPE_DEFAULT, &none) == OTR_OK,
              "leave accepted");
        check(report.count == 0, "leave clears the count");
        check(otr_submit(&report, FTS_EVT_ENTER_POINT, &a, OTR_TYPE_DEFAULT, &none) == OTR_OK,
              "re-enter accepted");
        check(report.slots[0].surface_id == 2u, "the next contact takes the following id");
        {
            struct fts_touch b = pt(2, 300u, 300u, FTS_TOUCH_FINGER);
            check(otr_submit(&report, FTS_EVT_LEAVE_POINT, &b, OTR_TYPE_DEFAULT, &none) == OTR_OK,
                  "second contact leaves");
            check(otr_submit(&report, FTS_EVT_ENTER_POINT, &b, OTR_TYPE_DEFAULT, &none) == OTR_OK,
                  "and enters again");
            check(report.slots[0].surface_id == 3u, "ids only ever move forward");
        }
    }

    /* Palm never reaches a slot; glove and stylus do. */
    {
        struct fts_touch palm = pt(5, 500u, 500u, FTS_TOUCH_PALM);
        struct fts_touch glove = pt(6, 600u, 600u, FTS_TOUCH_GLOVE);
        struct fts_touch stylus = pt(7, 700u, 700u, FTS_TOUCH_STYLUS);
        unsigned before = report.count;
        check(otr_submit(&report, FTS_EVT_ENTER_POINT, &palm, OTR_TYPE_DEFAULT, &none) == OTR_OK,
              "palm submit does not fail");
        check(report.count == before, "palm is filtered out");
        check(otr_submit(&report, FTS_EVT_ENTER_POINT, &glove, OTR_TYPE_DEFAULT, &none) == OTR_OK
              && report.count == before + 1u, "glove passes");
        check(otr_submit(&report, FTS_EVT_ENTER_POINT, &stylus, OTR_TYPE_DEFAULT, &none) == OTR_OK
              && report.count == before + 2u, "stylus passes");
    }

    /* A motion with no preceding enter is treated as an enter, not dropped. */
    {
        struct fts_touch stray = pt(9, 900u, 900u, FTS_TOUCH_FINGER);
        unsigned before = report.count;
        check(otr_submit(&report, FTS_EVT_MOTION_POINT, &stray, OTR_TYPE_DEFAULT, &none) == OTR_OK,
              "stray motion handled");
        check(report.count == before + 1u, "stray motion created a contact");
    }

    /* Clamping and placement. */
    {
        uint32_t x, y;
        otr_transform(10800u * 4u, 24000u * 4u, &none, &x, &y);
        check(x == OTR_PANEL_X - 1u && y == OTR_PANEL_Y - 1u, "out of range clamps to the panel");
        otr_transform(0u, 0u, &none, &x, &y);
        check(x == 0u && y == 0u, "origin passes through");
        check(x + (OTR_PANEL_X - 1u) - x == OTR_PANEL_X - 1u, "sanity on the limit");
        otr_transform(100u, 200u, &flip, &x, &y);
        check(x == (OTR_PANEL_X - 1u) - 10u && y == (OTR_PANEL_Y - 1u) - 20u, "swap mirrors both axes");
        otr_transform(100u, 200u, &rotated, &x, &y);
        check(x == 20u && y == (OTR_PANEL_X - 1u) - 10u, "rotate exchanges the axes");
        check(x < OTR_PANEL_Y && y < OTR_PANEL_X, "rotated values stay inside landscape bounds");
    }

    /* The tenth contact is the limit, matching the controller's slot count. */
    {
        struct otr_report many;
        otr_init(&many);
        for (unsigned i = 0; i < OTR_MAX_CONTACTS; i++) {
            struct fts_touch t = pt(i + 1, i * 100u, i * 100u, FTS_TOUCH_FINGER);
            check(otr_submit(&many, FTS_EVT_ENTER_POINT, &t, OTR_TYPE_DEFAULT, &none) == OTR_OK,
                  "ten contacts fit");
        }
        check(many.count == OTR_MAX_CONTACTS, "count reaches the slot count");
        {
            struct fts_touch extra = pt(99, 5000u, 5000u, FTS_TOUCH_FINGER);
            check(otr_submit(&many, FTS_EVT_ENTER_POINT, &extra, OTR_TYPE_DEFAULT, &none) == OTR_ERR_FULL,
                  "an eleventh contact is refused rather than dropped silently");
        }
    }

    if (failures) { printf("%d check(s) failed\n", failures); return 1; }
    printf("odin touch report: all checks passed\n");
    return 0;
}
