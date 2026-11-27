/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host tests for OdinPowerBoard.c. The table is asserted against the device tree it was read
 * from, and the ordering rules against the dependency the board actually declares.
 *   cc -std=c11 -Wall -Wextra -Werror -I . -o /tmp/power-tests OdinPowerBoard.c OdinPowerBoardTests.c
 */
#include <stdio.h>

#include "OdinPowerBoard.h"

static int failures;
static void check(int c, const char *what) { if (!c) { printf("FAIL: %s\n", what); failures++; } }

static const struct opb_rail *rail(const char *name)
{
    unsigned index;
    return opb_find(name, &index) == OPB_OK ? opb_rails(NULL) + index : NULL;
}

int main(void)
{
    struct opb_state st;
    const struct opb_rail *table;
    const struct opb_seq *seq;
    const char *missing = NULL;
    unsigned count = 0, index;

    /* ---- 1. the table ------------------------------------------------------- */
    table = opb_rails(&count);
    check(count == OPB_RAIL_COUNT && count == 8u, "eight rails, one per declared supply");
    check(rail("pm8350_l7") == &table[0] && rail("pm8350_s12") == &table[2], "storage rows in place");
    check(table[0].signal && table[0].signal[0] == 'v' && table[0].consumer[0] == 's',
          "vcc belongs to storage");
    check(rail("pm8350_l7")->min_uv == 2504000u && rail("pm8350_l7")->max_uv == 2950000u &&
          rail("pm8350_l7")->max_ua == 800000u,
          "vcc level range and load are the board's numbers");
    check(rail("pm8350_l9")->max_ua == 900000u && rail("pm8350_l9")->min_uv == 0u &&
          rail("pm8350_l9")->max_uv == 0u,
          "vccq declares a load but no level, and nothing is invented for the level");
    check(rail("pm8350_l9")->parent != NULL &&
          opb_find(rail("pm8350_l9")->parent, &index) == OPB_OK &&
          index == 2u,
          "vccq names pm8350_s12 as its parent supply");
    check(rail("pm8350_s12")->max_ua == 210000u && rail("pm8350_s12")->parent == NULL,
          "the parent rail is a leaf with its own load");
    check(rail("display_prim_vddi")->kind == OPB_FIXED_GPIO && rail("display_prim_vddi")->gpio == 42 &&
          rail("display_prim_vddi")->boot_on,
          "vddio is a boot-on fixed regulator on tlmm 42");
    check(rail("display_prim_vddd")->gpio == 83 && rail("display_prim_vddd")->boot_on,
          "vddd on tlmm 83");
    check(rail("L13C")->kind == OPB_PMIC_LDO && rail("L13C")->min_uv == 3000000u &&
          rail("L13C")->max_ua == 10000u, "the panel avdd is L13C at 3.0 V, 10 mA");
    check(rail("L2C")->consumer[0] == 'i' && rail("L2C")->max_uv == 0u,
          "touch vdd is L2C with no level declared on this board");
    check(rail("touch_avddsource_vreg")->gpio == 132 &&
          rail("touch_avddsource_vreg")->always_on &&
          rail("touch_avddsource_vreg")->min_uv == 3008000u,
          "touch avdd is a fixed always-on 3.008 V rail on tlmm 132");

    /* ---- 2. name lookup is exact ------------------------------------------- */
    check(opb_find("pm8350_l70", &index) == OPB_UNKNOWN, "a longer name is not a prefix match");
    check(opb_find("pm8350_l", &index) == OPB_UNKNOWN, "nor is a shorter one");
    check(opb_find("L13c", &index) == OPB_UNKNOWN, "the lookup is case sensitive");
    check(opb_find(NULL, &index) == OPB_ERR_PARAM && opb_find("L2C", NULL) == OPB_ERR_PARAM,
          "null arguments refuse");
    check(opb_find("L2C", &index) == OPB_OK, "the exact name resolves");

    /* ---- 3. a warm start honours regulator-boot-on -------------------------- */
    opb_init(&st);
    check(opb_is_up(&st, "display_prim_vddi") && opb_is_up(&st, "display_prim_vddd") &&
          opb_is_up(&st, "touch_avddsource_vreg"),
          "the boot-on fixed rails are already enabled at handoff");
    check(!opb_is_up(&st, "pm8350_l7") && !opb_is_up(&st, "L13C") && !opb_is_up(&st, "L2C"),
          "and no LDO is");

    /* ---- 4. the parent rail must come first --------------------------------- */
    check(opb_enable(&st, "pm8350_l9") == OPB_PARENT_DOWN, "vccq refuses before its parent");
    check(st.last_rail && opb_find(st.last_rail, &index) == OPB_OK && index == 2u,
          "and names the parent as the reason");
    check(st.parent_refusals == 1u && !opb_is_up(&st, "pm8350_l9"), "nothing was enabled");
    check(opb_enable(&st, "pm8350_s12") == OPB_OK && opb_enable(&st, "pm8350_l9") == OPB_OK,
          "parent then child works");
    check(opb_enable(&st, "pm8350_l9") == OPB_OK, "and re-enabling is not an error");

    /* ---- 5. an unlisted rail is refused and changes nothing ----------------- */
    {
        unsigned long before = st.up;
        check(opb_enable(&st, "pm8350_l8") == OPB_UNKNOWN, "an undeclared rail refuses");
        check(st.up == before && st.refusals == 1u, "with the state untouched");
        check(opb_enable(NULL, "L2C") == OPB_ERR_PARAM, "and a null state refuses");
    }

    /* ---- 6. the three gates ------------------------------------------------ */
    opb_init(&st);
    check(opb_can_init_storage(&st, &missing) == 0 && missing &&
          opb_find(missing, &index) == OPB_OK && index == 0u,
          "storage is gated on vcc first");
    check(opb_can_enable_panel(&st, &missing) == 0 && missing && missing[0] == 'L' &&
          missing[1] == '1',
          "the panel is gated on avdd, since its GPIO rails are boot-on");
    check(opb_can_probe_touch(&st, &missing) == 0 && opb_find(missing, &index) == OPB_OK &&
          index == 6u, "touch is gated on L2C only");
    check(opb_can_init_storage(NULL, &missing) == OPB_ERR_PARAM &&
          opb_can_enable_panel(NULL, &missing) == OPB_ERR_PARAM &&
          opb_can_probe_touch(NULL, &missing) == OPB_ERR_PARAM, "every gate refuses a null state");

    /* bring the panel and touch paths up and re-ask */
    check(opb_enable(&st, "L13C") == OPB_OK && opb_can_enable_panel(&st, &missing) == 1,
          "the panel opens once avdd is up");
    check(opb_enable(&st, "L2C") == OPB_OK && opb_can_probe_touch(&st, &missing) == 1,
          "and touch once L2C is up");
    check(opb_enable(&st, "pm8350_s12") == OPB_OK && opb_enable(&st, "pm8350_l9") == OPB_OK &&
          opb_enable(&st, "pm8350_l7") == OPB_OK && opb_can_init_storage(&st, &missing) == 1,
          "storage opens with all three rails");

    /* vccq must not sneak past the gate on a cold state */
    opb_init(&st);
    (void)opb_enable(&st, "pm8350_l7");
    st.up |= 1UL << 1;   /* a caller that marked vccq up by force is still refused */
    check(opb_can_init_storage(&st, &missing) == 0 && missing && missing[0] == 'p',
          "the gate re-checks the parent rather than trusting the bit");

    /* ---- 7. the panel's ordered supply list ---------------------------------- */
    check(opb_panel_sequence(&seq) == 3u, "three supply entries for this panel");
    check(seq[0].rail[0] == 'd' && opb_find(seq[0].rail, &index) == OPB_OK &&
          index == 3u && seq[0].enable_ua == 60700u && seq[0].disable_ua == 80u,
          "vddio first, with its loads");
    check(opb_find(seq[1].rail, &index) == OPB_OK && index == 4u, "vddd second");
    check(opb_find(seq[2].rail, &index) == OPB_OK && index == 5u && seq[2].enable_ua == 10000u &&
          seq[2].disable_ua == 0u && seq[2].min_uv == 3000000u, "avdd third, at 3.0 V");
    for (unsigned i = 0; i < 3u; i++)
        check(seq[i].pre_off_sleep_ms == 2u && seq[i].post_on_sleep_ms == 2u,
              "every entry waits two milliseconds on both sides");

    if (failures) { printf("power-board: %d checks failed\n", failures); return 1; }
    printf("power-board: all checks passed\n");
    return 0;
}
