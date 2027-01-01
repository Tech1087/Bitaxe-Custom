#ifndef AUTOTUNE_H_
#define AUTOTUNE_H_

#include <stdbool.h>
#include <stdint.h>

#include "autotune_plan.h"
#include "esp_err.h"
#include "yyjson.h"

typedef struct GlobalState GlobalState;

/* Finds the highest clock at the lowest voltage that stays within a power, heat
 * and error limit, then keeps the miner there. Off until the user starts it.
 *
 * Settings under test are only handed to the power management task and never
 * saved, so any restart brings back the last settings known to be stable. */

typedef enum {
    AT_PHASE_OFF = 0,
    AT_PHASE_WAITING,       /* mining is not steady yet, or paused */
    AT_PHASE_SETTLING,      /* new values set, heat still changing */
    AT_PHASE_MEASURING,
    AT_PHASE_HOLDING,       /* done, running at the best result */
    AT_PHASE_EASED          /* done, but at a lower step until it is cooler */
} at_phase_t;

/* Why the tuner is off. */
typedef enum {
    AT_END_NONE = 0,
    AT_END_USER,
    AT_END_MANUAL,          /* clock or voltage was changed by hand */
    AT_END_NOTHING,         /* no setting stayed within the limits */
    AT_END_RESTARTS,        /* too many restarts during tests */
    AT_END_CHIP             /* the chip did not come back after a failed test */
} at_end_t;

/* Lowest and highest value each limit may have on this board. */
typedef struct {
    at_limits_t low, high, normal;
} at_bounds_t;

void autotune_init(GlobalState *gs);
void autotune_task(void *pvParameters);

/* For the power management and fan tasks. */
bool autotune_get_target(float *mhz, uint16_t *mv);
bool autotune_take_chip_restart(void);
/* Returns true if the tuner deals with it, so the saved settings stay as they are. */
bool autotune_on_overheat(float chip_temp, float vr_temp);
uint16_t autotune_fan_target(uint16_t target);

/* For the web interface. On failure *error is a sentence for the user. */
void autotune_get_config(at_limits_t *limits, at_bounds_t *bounds);
bool autotune_set_limits(const at_limits_t *limits, const char **error);
bool autotune_start(const char **error);
void autotune_stop(void);
bool autotune_use(uint16_t mhz, uint16_t mv, const char **error);
bool autotune_restore(const char **error);
bool autotune_clear(const char **error);
bool autotune_is_enabled(void);
/* Off, and back to the board's normal clock and voltage, before another firmware takes over. */
void autotune_leave(void);
void autotune_add_summary(yyjson_mut_doc *doc, yyjson_mut_val *root);
void autotune_add_details(yyjson_mut_doc *doc, yyjson_mut_val *root);

#endif /* AUTOTUNE_H_ */
