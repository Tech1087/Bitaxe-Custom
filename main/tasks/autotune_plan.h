#ifndef AUTOTUNE_PLAN_H_
#define AUTOTUNE_PLAN_H_

#include <stdbool.h>
#include <stdint.h>

/* Decides what the auto tuner measures next. Plain C without any ESP-IDF calls:
 * the answer depends only on the limits and the results so far. That is what
 * lets a run continue after a restart, and what lets it be tested on a PC. */

#define AT_MAX_POINTS 160

typedef enum {
    AT_OUT_COMPLETE = 0,    /* measured for the whole time */
    AT_OUT_ERRORS,          /* ended early: too many hardware errors */
    AT_OUT_LOW_RATE,        /* hashes too slowly for its clock */
    AT_OUT_NO_RESULTS,      /* the chip stopped answering */
    AT_OUT_POWER,           /* ended early: above the power limit */
    AT_OUT_HEAT,            /* ended early: chip too hot */
    AT_OUT_VR_HEAT,         /* ended early: voltage regulator too hot */
    AT_OUT_INPUT,           /* the power supply's voltage sagged */
    AT_OUT_POWER_FAULT,     /* the voltage regulator switched itself off */
    AT_OUT_RESTART,         /* the miner lost power or restarted during the test */
    AT_OUT_COUNT
} at_outcome_t;

/* Saved to flash as it is. A change here needs a new AT_STORE_VERSION. */
typedef struct {
    uint16_t mhz;
    uint16_t mv;
    uint16_t ghs;           /* average hashrate */
    uint16_t error_cpct;    /* hardware errors, 0.01 % */
    uint16_t power_cw;      /* average board power, 0.01 W */
    int16_t temp_dc;        /* highest steady chip temperature, 0.1 C */
    int16_t vr_dc;          /* highest regulator temperature, 0.1 C */
    uint16_t vin_mv;        /* lowest input voltage */
    uint16_t seconds;       /* time measured */
    uint16_t accepted;
    uint16_t rejected;      /* without stale shares, which are not the chip's fault */
    uint8_t fan;            /* average fan speed, % */
    uint8_t outcome;        /* at_outcome_t */
    uint8_t level;          /* AT_LEVEL_SHORT or AT_LEVEL_LONG */
    uint8_t reserved;
} at_point_t;

#define AT_LEVEL_SHORT 1
#define AT_LEVEL_LONG 2

typedef enum { AT_MODE_SMART = 0, AT_MODE_FULL = 1, AT_MODE_COUNT } at_mode_t;

typedef struct {
    uint16_t power_dw;      /* 0.1 W */
    uint16_t temp_c;
    uint16_t vr_c;
    uint16_t error_cpct;    /* 0.01 % */
    uint16_t min_mhz, max_mhz, step_mhz;
    uint16_t min_mv, max_mv, step_mv;
    uint16_t test_s;
    uint16_t long_min;
    uint16_t mode;          /* at_mode_t */
    uint16_t offset_dw;     /* fixed part of the board power, 0.1 W */
} at_limits_t;

typedef enum {
    AT_UNKNOWN = 0,         /* has to be measured */
    AT_OK,
    AT_UNSTABLE,            /* more voltage may help */
    AT_OVER                 /* over a limit: more voltage makes it worse */
} at_verdict_t;

typedef enum { AT_NEXT_TEST, AT_NEXT_LONG, AT_NEXT_DONE, AT_NEXT_NOTHING } at_action_t;

/* Why the search could not go higher. */
typedef enum {
    AT_STOP_NONE = 0,
    AT_STOP_CLOCK,          /* reached the highest clock allowed */
    AT_STOP_VOLTAGE,        /* needs more voltage than allowed */
    AT_STOP_NO_GAIN,        /* more voltage no longer lowers the errors */
    AT_STOP_POWER,
    AT_STOP_HEAT,
    AT_STOP_VR_HEAT,
    AT_STOP_SUPPLY
} at_stop_t;

typedef struct {
    at_action_t action;
    uint16_t mhz;
    uint16_t mv;
    at_stop_t stop;
} at_next_t;

const at_point_t *at_find(const at_point_t *points, int count, uint16_t mhz, uint16_t mv);
at_verdict_t at_judge(const at_point_t *p, const at_limits_t *lim, at_stop_t *why);
/* Expected board power in W from the nearest measured point, or 0 if nothing is known. */
float at_predict_power(const at_point_t *points, int count, const at_limits_t *lim, uint16_t mhz, uint16_t mv);
at_next_t at_plan(const at_point_t *points, int count, const at_limits_t *lim);
/* Best point below `below_mhz` that is within the limits. Used to step down when it gets hot. */
const at_point_t *at_best_below(const at_point_t *points, int count, const at_limits_t *lim, uint16_t below_mhz);
/* Adds or replaces a point. A full table gives up a stable point that is not the lowest
 * voltage of its clock. Returns the index, or -1 if there is none to give up. */
int at_store(at_point_t *points, int *count, const at_limits_t *lim, const at_point_t *p);
/* Clock step of the complete map, coarse enough to cover the whole range. */
uint16_t at_map_clock_step(const at_limits_t *lim);

#endif /* AUTOTUNE_PLAN_H_ */
