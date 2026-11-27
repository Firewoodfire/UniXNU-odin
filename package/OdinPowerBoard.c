/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * The rail table is a transcription, not a model: each row's numbers are the ones the board's
 * device tree states, and a value the tree does not state is left as 0 with the consumer gates
 * treating 0 as "undeclared" rather than as a default.
 */
#include "OdinPowerBoard.h"

#include <stddef.h>

#define OPB_BIT(i) (1UL << (i))

enum {
    R_VCC = 0,      /* pm8350_l7   */
    R_VCCQ,         /* pm8350_l9   */
    R_VCCQ_PARENT,  /* pm8350_s12  */
    R_PANEL_VDDIO,  /* display_prim_vddi */
    R_PANEL_VDDD,   /* display_prim_vddd */
    R_PANEL_AVDD,   /* L13C        */
    R_TOUCH_VDD,    /* L2C         */
    R_TOUCH_AVDD    /* touch_avddsource_vreg */
};

static const struct opb_rail rails[OPB_RAIL_COUNT] = {
    /* storage: xiaomi-sm8350-common.dtsi:124-126 vcc-supply, vcc-voltage-level 2504000/2950000,
     * vcc-max-microamp 800000. */
    { "pm8350_l7", "storage", "vcc", OPB_PMIC_LDO, 2504000u, 2950000u, 800000u, -1, 0, 0, NULL },
    /* :131-132 vccq-supply and vccq-max-microamp 900000; the board declares no level for vccq, so
     * none is invented. */
    { "pm8350_l9", "storage", "vccq", OPB_PMIC_LDO, 0u, 0u, 900000u, -1, 0, 0, "pm8350_s12" },
    /* :137-138 qcom,vccq-parent-supply = <&pm8350_s12>, parent max 210000. */
    { "pm8350_s12", "storage", "vccq-parent", OPB_PMIC_LDO, 0u, 0u, 210000u, -1, 0, 0, NULL },
    /* display: the ordered list is dsi_panel_pwr_supply_k8 in
     * display/lahaina-sde-display-common.dtsi; its vddio entry is 1800000/1800000 with enable
     * load 60700 and disable load 80, and the rail itself is a regulator-fixed node on tlmm 42
     * with regulator-boot-on (odin-sm8350.dtsi:37-41), reached through vddio-supply (:412). */
    { "display_prim_vddi", "display", "vddio", OPB_FIXED_GPIO, 1800000u, 1800000u, 60700u, 42,
      1, 0, NULL },
    /* same list, entry 1 (vddd), rail on tlmm 83, boot-on (odin-sm8350.dtsi:45-49, :413). */
    { "display_prim_vddd", "display", "vddd", OPB_FIXED_GPIO, 1800000u, 1800000u, 60700u, 83,
      1, 0, NULL },
    /* same list, entry 2: avdd 3000000/3000000, enable load 10000, disable load 0, and the rail
     * is L13C (odin-sm8350.dtsi:414). */
    { "L13C", "display", "avdd", OPB_PMIC_LDO, 3000000u, 3000000u, 10000u, -1, 0, 0, NULL },
    /* input: vdd-supply = <&L2C> for the FocalTech controller (odin-sm8350.dtsi:93). The board
     * states no level or load for it in this file, so both stay undeclared here. */
    { "L2C", "input", "vdd", OPB_PMIC_LDO, 0u, 0u, 0u, -1, 0, 0, NULL },
    /* avdd-supply = <&touch_avddsource_vreg> (:92), a regulator-fixed node on tlmm 132 at
     * 3008000 uV, regulator-boot-on and regulator-always-on (:81-85, :55-58). */
    { "touch_avddsource_vreg", "input", "avdd", OPB_FIXED_GPIO, 3008000u, 3008000u, 0u, 132,
      1, 1, NULL },
};

static const struct opb_seq panel_sequence[3] = {
    /* [V] the three entries of dsi_panel_pwr_supply_k8, in the order the file lists them, each
     * with qcom,supply-pre-off-sleep = <2> and qcom,supply-post-on-sleep = <2>. */
    { "display_prim_vddi", 1800000u, 1800000u, 60700u, 80u, 2u, 2u },
    { "display_prim_vddd", 1800000u, 1800000u, 60700u, 80u, 2u, 2u },
    { "L13C",              3000000u, 3000000u, 10000u, 0u, 2u, 2u },
};

const struct opb_rail *opb_rails(unsigned *count)
{
    if (count != NULL) *count = OPB_RAIL_COUNT;
    return rails;
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

int opb_find(const char *name, unsigned *index)
{
    if (name == NULL || index == NULL) return OPB_ERR_PARAM;
    for (unsigned i = 0; i < OPB_RAIL_COUNT; i++) {
        if (same(rails[i].name, name)) { *index = i; return OPB_OK; }
    }
    return OPB_UNKNOWN;
}

static int rail_up(const struct opb_state *state, unsigned index)
{
    return (state->up & OPB_BIT(index)) != 0;
}

void opb_init(struct opb_state *state)
{
    if (state == NULL) return;
    state->up = 0;
    state->requests = state->refusals = state->parent_refusals = 0;
    state->last_error = OPB_OK;
    state->last_rail = NULL;
    /* A boot-on fixed rail is already enabled when the vendor firmware hands over. Recording that
     * here is what makes opb_can_enable_panel() honest on a warm start instead of demanding a
     * GPIO write that has already happened. */
    for (unsigned i = 0; i < OPB_RAIL_COUNT; i++) {
        if (rails[i].kind == OPB_FIXED_GPIO && rails[i].boot_on) state->up |= OPB_BIT(i);
    }
}

int opb_enable(struct opb_state *state, const char *name)
{
    unsigned index;
    int rc = opb_find(name, &index);

    if (state == NULL) return OPB_ERR_PARAM;
    state->requests++;
    if (rc != OPB_OK) {
        state->refusals++;
        state->last_error = rc;
        state->last_rail = name;
        return rc;                                    /* never enable something unlisted */
    }
    if (rails[index].parent != NULL) {
        unsigned parent;
        if (opb_find(rails[index].parent, &parent) != OPB_OK || !rail_up(state, parent)) {
            state->parent_refusals++;
            state->last_error = OPB_PARENT_DOWN;
            state->last_rail = rails[index].parent;
            return OPB_PARENT_DOWN;
        }
    }
    state->up |= OPB_BIT(index);
    state->last_error = OPB_OK;
    state->last_rail = rails[index].name;
    return OPB_OK;
}

int opb_is_up(const struct opb_state *state, const char *name)
{
    unsigned index;
    if (state == NULL || opb_find(name, &index) != OPB_OK) return 0;
    return rail_up(state, index);
}

static int require_up(const struct opb_state *state, const char *rail, const char **missing)
{
    unsigned index;
    if (missing != NULL) *missing = NULL;
    if (opb_find(rail, &index) != OPB_OK) {
        if (missing != NULL) *missing = rail;
        return 0;
    }
    if (!rail_up(state, index)) {
        if (missing != NULL) *missing = rail;
        return 0;
    }
    /* The parent must be up as well, or the gate would pass a rail that is not really powered. */
    if (rails[index].parent != NULL && !opb_is_up(state, rails[index].parent)) {
        if (missing != NULL) *missing = rails[index].parent;
        return 0;
    }
    return 1;
}

int opb_can_init_storage(const struct opb_state *state, const char **missing)
{
    if (state == NULL) return OPB_ERR_PARAM;
    return require_up(state, "pm8350_l7", missing) &&
           require_up(state, "pm8350_l9", missing);
}

int opb_can_enable_panel(const struct opb_state *state, const char **missing)
{
    if (state == NULL) return OPB_ERR_PARAM;
    return require_up(state, "display_prim_vddi", missing) &&
           require_up(state, "display_prim_vddd", missing) &&
           require_up(state, "L13C", missing);
}

int opb_can_probe_touch(const struct opb_state *state, const char **missing)
{
    if (state == NULL) return OPB_ERR_PARAM;
    return require_up(state, "L2C", missing) && require_up(state, "touch_avddsource_vreg", missing);
}

unsigned opb_panel_sequence(const struct opb_seq **entries)
{
    if (entries != NULL) *entries = panel_sequence;
    return sizeof panel_sequence / sizeof panel_sequence[0];
}
