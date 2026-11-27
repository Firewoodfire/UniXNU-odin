/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * odin (SM8350) power rails: what each subsystem is fed from, in what order, and what may not
 * be started before the rails it depends on are up.
 *
 * Every row is quoted from the board's own device tree at commit
 * a8182d2e0fe29a8fbd78fae66a6b1818a5df205f, with the file and line in the comment. Nothing here
 * is inferred from another board or from a PMIC datasheet: a wrong rail name or voltage is not a
 * crash but a component that ages and then fails, so an unlisted rail is refused rather than
 * approximated.
 *
 * The one dependency nobody would guess: the eUFS I/O rail `vccq` (pm8350_l9) declares a
 * **parent supply**, pm8350_s12 (xiaomi-sm8350-common.dtsi:137-138). Bringing up storage without
 * it leaves l9 powered from a rail that is not enabled.
 *
 * Consumers, in the words the device tree uses:
 *   storage  vcc / vccq / vccq-parent                     (same file, 124-138)
 *   panel    vddio, vddd, avdd as an ordered supply list  (display/lahaina-sde-display-common.dtsi,
 *            dsi_panel_pwr_supply_k8; the phandle is attached at odin-sm8350.dtsi:405, 412-414)
 *   touch    vdd = L2C, avdd = touch_avddsource_vreg      (odin-sm8350.dtsi:92-93, 81-85)
 */
#ifndef ODIN_POWER_BOARD_H
#define ODIN_POWER_BOARD_H

#include <stdint.h>

#define OPB_OK             0
#define OPB_ERR_PARAM    (-22)
#define OPB_UNKNOWN      (-2)     /* a rail this board does not declare */
#define OPB_PARENT_DOWN  (-111)   /* the bus is down (ECONNREFUSED): the parent rail is not up */

enum opb_kind {
    OPB_PMIC_LDO = 0,     /* a pm8350 output, set by voltage and load through the PMIC driver */
    OPB_FIXED_GPIO        /* a regulator-fixed node: an enable GPIO, no voltage to set */
};

struct opb_rail {
    const char *name;          /* the DT node name, which is what a caller has to ask for */
    const char *consumer;      /* "storage", "display", "input", or "display-gpio" */
    const char *signal;        /* the supply property it fills, e.g. "vccq" */
    enum opb_kind kind;
    uint32_t min_uv, max_uv;   /* both zero for a fixed regulator: there is no level to set */
    uint32_t max_ua;           /* the load the board declares, in microamperes */
    int gpio;                  /* -1 unless kind is OPB_FIXED_GPIO */
    int boot_on, always_on;    /* as declared; a fixed rail may already be up at handoff */
    const char *parent;        /* another rail name, or NULL */
};

/* One entry of a subsystem's ordered supply list. */
struct opb_seq {
    const char *rail;
    uint32_t min_uv, max_uv;
    uint32_t enable_ua, disable_ua;
    unsigned pre_off_sleep_ms, post_on_sleep_ms;
};

struct opb_state {
    unsigned long up;          /* bit i = rail i of opb_rails() is enabled */
    unsigned requests, refusals, parent_refusals;
    int last_error;
    const char *last_rail;
};

#define OPB_RAIL_COUNT 8u

const struct opb_rail *opb_rails(unsigned *count);
int opb_find(const char *name, unsigned *index);

void opb_init(struct opb_state *state);
/* Enable a rail. Refuses an unlisted name and a rail whose parent is not up yet, and records
 * which. A rail already marked up is not an error: the fixed GPIO rails are boot-on. */
int opb_enable(struct opb_state *state, const char *name);
int opb_is_up(const struct opb_state *state, const char *name);

/* Subsystem gates: ODB-style answers, not guesses. Each names the first rail that is missing. */
int opb_can_init_storage(const struct opb_state *state, const char **missing);
int opb_can_enable_panel(const struct opb_state *state, const char **missing);
int opb_can_probe_touch(const struct opb_state *state, const char **missing);

/* The panel's ordered supply list, entry by entry, with the sleeps the board declares. */
unsigned opb_panel_sequence(const struct opb_seq **entries);

#endif /* ODIN_POWER_BOARD_H */
