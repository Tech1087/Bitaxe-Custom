#include "autotune_plan.h"

#include <math.h>
#include <stddef.h>

#define CLOCK_RESOLUTION 5      /* MHz, when narrowing down the highest clock */
#define MAP_STEP_MV 20          /* the complete map uses coarser steps, ... */
#define MAP_CELLS 100           /* ... so that it covers the whole range with this many tests */
#define NO_GAIN_STEPS 4         /* voltage steps in a row that did not lower the errors */
#define NO_GAIN_FACTOR 0.92f
#define PREDICT_MARGIN 1.02f    /* a test this close to the limit is still worth measuring */
#define MAX_REJECT_PERCENT 1

const at_point_t *at_find(const at_point_t *points, int count, uint16_t mhz, uint16_t mv)
{
    for (int i = 0; i < count; i++) {
        if (points[i].mhz == mhz && points[i].mv == mv) return &points[i];
    }
    return NULL;
}

/* Judged from the measured values, not from a stored yes or no, so results stay
 * useful after a limit is changed. */
at_verdict_t at_judge(const at_point_t *p, const at_limits_t *lim, at_stop_t *why)
{
    at_stop_t dummy;
    if (!why) why = &dummy;
    *why = AT_STOP_NONE;
    if (!p) return AT_UNKNOWN;

    if (p->outcome == AT_OUT_POWER_FAULT || p->outcome == AT_OUT_INPUT || p->outcome == AT_OUT_RESTART) {
        *why = AT_STOP_SUPPLY;
        return AT_OVER;
    }
    if (p->power_cw > lim->power_dw * 10) {
        *why = AT_STOP_POWER;
        return AT_OVER;
    }
    if (p->temp_dc > lim->temp_c * 10) {
        *why = AT_STOP_HEAT;
        return AT_OVER;
    }
    if (p->vr_dc > lim->vr_c * 10) {
        *why = AT_STOP_VR_HEAT;
        return AT_OVER;
    }
    if (p->outcome == AT_OUT_LOW_RATE || p->outcome == AT_OUT_NO_RESULTS || p->error_cpct > lim->error_cpct) {
        return AT_UNSTABLE;
    }
    if (p->rejected >= 3 && p->accepted >= p->rejected &&
        p->rejected * 100 > (p->accepted + p->rejected) * MAX_REJECT_PERCENT) {
        return AT_UNSTABLE;
    }
    /* A test that ended early at an older, stricter limit says nothing about this one. */
    return p->outcome == AT_OUT_COMPLETE ? AT_OK : AT_UNKNOWN;
}

float at_predict_power(const at_point_t *points, int count, const at_limits_t *lim, uint16_t mhz, uint16_t mv)
{
    const at_point_t *near = NULL;
    float best = 1e9f, offset = lim->offset_dw / 10.0f;
    for (int i = 0; i < count; i++) {
        const at_point_t *p = &points[i];
        if (p->seconds < 20 || p->power_cw / 100.0f <= offset || !p->mhz || !p->mv) continue;
        /* A chip that is not hashing draws far less than it should. */
        if (p->outcome == AT_OUT_LOW_RATE || p->outcome == AT_OUT_NO_RESULTS) continue;
        float d = fabsf((float)p->mhz - mhz) / 25.0f + fabsf((float)p->mv - mv) / 10.0f;
        if (d < best) {
            best = d;
            near = p;
        }
    }
    if (!near) return 0.0f;
    float v = (float)mv / near->mv;
    return offset + (near->power_cw / 100.0f - offset) * mhz / near->mhz * v * v;
}

static bool predicted_over(const at_point_t *points, int count, const at_limits_t *lim, uint16_t mhz, uint16_t mv)
{
    return at_predict_power(points, count, lim, mhz, mv) > lim->power_dw / 10.0f * PREDICT_MARGIN;
}

static bool failed_hard(const at_point_t *p)
{
    return p && (p->outcome == AT_OUT_NO_RESULTS || p->outcome == AT_OUT_LOW_RATE);
}

/* Finds the lowest voltage that works at one clock, going up from `start_mv`.
 * AT_UNKNOWN means *mv has to be measured first. */
static at_verdict_t lowest_voltage(const at_point_t *points, int count, const at_limits_t *lim, uint16_t mhz,
                                   uint16_t start_mv, uint16_t *mv, at_stop_t *why)
{
    int no_gain = 0;
    float last_error = -1.0f;
    uint32_t skipped = 0;
    uint32_t v = start_mv;

    while (true) {
        const at_point_t *p = at_find(points, count, mhz, (uint16_t)v);
        at_verdict_t r = at_judge(p, lim, why);
        *mv = (uint16_t)v;
        if (r == AT_UNKNOWN) {
            if (predicted_over(points, count, lim, mhz, (uint16_t)v)) {
                *why = AT_STOP_POWER;
                return AT_OVER;
            }
            return AT_UNKNOWN;
        }
        if (r == AT_OVER) return AT_OVER;
        if (r == AT_OK) {
            if (!skipped) return AT_OK;
            /* Go back for the step that was jumped over. */
            const at_point_t *s = at_find(points, count, mhz, (uint16_t)skipped);
            at_stop_t ignored;
            at_verdict_t rs = at_judge(s, lim, &ignored);
            if (rs == AT_OK || rs == AT_UNKNOWN) *mv = (uint16_t)skipped;
            return rs == AT_UNKNOWN ? AT_UNKNOWN : AT_OK;
        }

        if (v >= lim->max_mv) {
            *why = AT_STOP_VOLTAGE;
            return AT_UNSTABLE;
        }
        if (failed_hard(p)) {
            no_gain = 0;
            last_error = -1.0f;
        } else {
            if (last_error >= 0.0f && p->error_cpct > last_error * NO_GAIN_FACTOR) no_gain++;
            else no_gain = 0;
            last_error = p->error_cpct;
            if (no_gain >= NO_GAIN_STEPS) {
                *why = AT_STOP_NO_GAIN;
                return AT_UNSTABLE;
            }
        }
        /* A chip that stopped hashing needs clearly more, so jump one step. */
        skipped = 0;
        uint32_t next = v + lim->step_mv;
        if (failed_hard(p) && next + lim->step_mv <= lim->max_mv) {
            skipped = next;
            next += lim->step_mv;
        }
        v = next < lim->max_mv ? next : lim->max_mv;
    }
}

/* Errors only get worse with a higher clock or a lower voltage. */
static bool hopeless(const at_point_t *points, int count, const at_limits_t *lim, uint16_t mhz, uint16_t mv)
{
    for (int i = 0; i < count; i++) {
        if (points[i].mhz <= mhz && points[i].mv >= mv && at_judge(&points[i], lim, NULL) == AT_UNSTABLE) return true;
    }
    return false;
}

uint16_t at_map_clock_step(const at_limits_t *lim)
{
    uint32_t step_mv = lim->step_mv > MAP_STEP_MV ? lim->step_mv : MAP_STEP_MV;
    uint32_t voltages = (lim->max_mv - lim->min_mv) / step_mv + 1, range = lim->max_mhz - lim->min_mhz;
    uint32_t step = lim->step_mhz;
    while (step < range && ((range + step - 1) / step + 1) * voltages > MAP_CELLS) step += lim->step_mhz;
    return (uint16_t)step;
}

static bool map_next(const at_point_t *points, int count, const at_limits_t *lim, at_next_t *out)
{
    uint16_t step = lim->step_mv > MAP_STEP_MV ? lim->step_mv : MAP_STEP_MV;
    uint32_t step_mhz = at_map_clock_step(lim);
    if (count >= AT_MAX_POINTS) return false;
    for (uint32_t f = lim->min_mhz;; f = f + step_mhz < lim->max_mhz ? f + step_mhz : lim->max_mhz) {
        for (uint32_t v = lim->min_mv; v <= lim->max_mv; v += step) {
            const at_point_t *p = at_find(points, count, (uint16_t)f, (uint16_t)v);
            at_verdict_t r = at_judge(p, lim, NULL);
            if (r == AT_OVER) break;
            if (r != AT_UNKNOWN) continue;
            if (predicted_over(points, count, lim, (uint16_t)f, (uint16_t)v)) break;
            if (hopeless(points, count, lim, (uint16_t)f, (uint16_t)v)) continue;
            *out = (at_next_t){.action = AT_NEXT_TEST, .mhz = (uint16_t)f, .mv = (uint16_t)v};
            return true;
        }
        if (f >= lim->max_mhz) return false;
    }
}

static at_next_t search(const at_point_t *points, int count, const at_limits_t *lim)
{
    at_next_t out = {.action = AT_NEXT_NOTHING};

    /* Climb the clock. The voltage only ever goes up on the way, because a
     * faster clock never needs less. */
    uint32_t f = lim->min_mhz;
    uint16_t v = lim->min_mv, good_mhz = 0, good_mv = 0;
    uint32_t failed_mhz = 0;
    at_stop_t stop = AT_STOP_NONE;
    while (true) {
        uint16_t mv;
        at_verdict_t r = lowest_voltage(points, count, lim, (uint16_t)f, v, &mv, &stop);
        if (r == AT_UNKNOWN) return (at_next_t){.action = AT_NEXT_TEST, .mhz = (uint16_t)f, .mv = mv};
        if (r != AT_OK) {
            failed_mhz = f;
            break;
        }
        good_mhz = (uint16_t)f;
        good_mv = v = mv;
        if (f >= lim->max_mhz) {
            stop = AT_STOP_CLOCK;
            break;
        }
        f += lim->step_mhz;
        if (f > lim->max_mhz) f = lim->max_mhz;
    }
    if (!good_mhz) {
        out.stop = stop;
        return out;
    }

    /* Narrow it down between the last clock that worked and the first that did not. */
    while (failed_mhz > (uint32_t)good_mhz + CLOCK_RESOLUTION) {
        uint32_t mid = (good_mhz + failed_mhz) / 2;
        mid -= mid % CLOCK_RESOLUTION;
        if (mid <= good_mhz) break;
        uint16_t mv;
        at_stop_t why;
        at_verdict_t r = lowest_voltage(points, count, lim, (uint16_t)mid, good_mv, &mv, &why);
        if (r == AT_UNKNOWN) return (at_next_t){.action = AT_NEXT_TEST, .mhz = (uint16_t)mid, .mv = mv};
        if (r == AT_OK) {
            good_mhz = (uint16_t)mid;
            good_mv = mv;
        } else {
            failed_mhz = mid;
            stop = why;
        }
    }

    const at_point_t *p = at_find(points, count, good_mhz, good_mv);
    out = (at_next_t){.mhz = good_mhz, .mv = good_mv, .stop = stop};
    /* If the long test fails, the point is no longer good and the search above
     * goes on from there: one voltage step more, or a lower clock. */
    out.action = p && p->level >= AT_LEVEL_LONG ? AT_NEXT_DONE : AT_NEXT_LONG;
    return out;
}

/* The search only needs the lowest stable voltage of each clock. Returns the stable
 * point furthest above that, or -1. */
static int spare_point(const at_point_t *points, int count, const at_limits_t *lim)
{
    int spare = -1, most = 0;
    for (int i = 0; i < count; i++) {
        if (points[i].level >= AT_LEVEL_LONG || at_judge(&points[i], lim, NULL) != AT_OK) continue;
        for (int k = 0; k < count; k++) {
            int above = (int)points[i].mv - points[k].mv;
            if (points[k].mhz != points[i].mhz || above <= most || at_judge(&points[k], lim, NULL) != AT_OK) continue;
            most = above;
            spare = i;
        }
    }
    return spare;
}

at_next_t at_plan(const at_point_t *points, int count, const at_limits_t *lim)
{
    at_next_t next = search(points, count, lim), map;
    /* The map only comes after the best setting is known and proven. */
    if (next.action == AT_NEXT_DONE && lim->mode == AT_MODE_FULL && map_next(points, count, lim, &map)) return map;
    if (next.action != AT_NEXT_TEST || at_find(points, count, next.mhz, next.mv) || count < AT_MAX_POINTS ||
        spare_point(points, count, lim) >= 0) return next;
    /* No room for another result, so settle for the best one there is. */
    const at_point_t *p = at_best_below(points, count, lim, UINT16_MAX);
    if (!p) return (at_next_t){.action = AT_NEXT_NOTHING};
    return (at_next_t){.action = p->level >= AT_LEVEL_LONG ? AT_NEXT_DONE : AT_NEXT_LONG, .mhz = p->mhz, .mv = p->mv};
}

const at_point_t *at_best_below(const at_point_t *points, int count, const at_limits_t *lim, uint16_t below_mhz)
{
    const at_point_t *best = NULL;
    for (int i = 0; i < count; i++) {
        const at_point_t *p = &points[i];
        if (p->mhz >= below_mhz || at_judge(p, lim, NULL) != AT_OK) continue;
        if (!best || p->mhz > best->mhz || (p->mhz == best->mhz && p->mv < best->mv)) best = p;
    }
    return best;
}

int at_store(at_point_t *points, int *count, const at_limits_t *lim, const at_point_t *p)
{
    for (int i = 0; i < *count; i++) {
        if (points[i].mhz == p->mhz && points[i].mv == p->mv) {
            points[i] = *p;
            return i;
        }
    }
    if (*count >= AT_MAX_POINTS) {
        int i = spare_point(points, *count, lim);
        if (i >= 0) points[i] = *p;
        return i;
    }
    points[*count] = *p;
    return (*count)++;
}
