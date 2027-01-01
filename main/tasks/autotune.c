#include "autotune.h"

#include <inttypes.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "asic_stats.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "global_state.h"
#include "nvs.h"
#include "nvs_config.h"
#include "update_guard.h"
#include "vcore.h"

#define TICK_MS 1000

/* Before a test counts */
#define READY_SECONDS 20
#define SETTLE_MIN_SECONDS 30
#define SETTLE_MAX_SECONDS 150
#define SETTLE_TEMP_CHANGE 0.6f
#define SETTLE_FAN_CHANGE 4.0f
#define APPLY_SECONDS 15

/* What ends a test early */
#define NO_RESULT_SECONDS 30
#define WORK_AGE_SECONDS 120        /* without new work, silence is not the chip's fault */
#define POWER_SPIKE 1.15f
#define HEAT_GRACE_C 3.0f           /* allowed over the limit while the fan is still speeding up */
#define INPUT_LOW_FACTOR 0.95f
#define INPUT_LOW_SECONDS 3
#define RATE_MIN 0.95f
#define RATE_MIN_EARLY 0.85f
#define EARLY_SECONDS 20

/* After tuning */
#define HOLD_OVER_SECONDS 30
#define HOLD_WINDOW_SECONDS (30 * 60)
#define HOLD_SILENCE_SECONDS 60
#define EASE_FIRST_SECONDS (30 * 60)
#define EASE_LONGEST_SECONDS (4 * 60 * 60)
#define EASE_MARGIN_C 2.0f

#define CHIP_LOST_SECONDS 60
#define CHIP_RESTARTS_MAX 3
#define RESTARTS_MAX 4
#define FAN_MARGIN_C 5

#define GH_PER_DIFF1 4.294967296

#define AT_STORE_VERSION 1
#define NVS_NAMESPACE "autotune"
#define CHUNK 16                    /* results are saved in blocks, so one test rewrites little */
#define CHUNKS (AT_MAX_POINTS / CHUNK)

static const char *TAG = "autotune";

/* A finished map must not start again by itself after an update or a drift. */
typedef enum { AT_MAP_UNKNOWN = 0, AT_MAP_OPEN, AT_MAP_DONE } at_map_t;

typedef struct {
    uint8_t version;
    uint8_t enabled;
    uint8_t ended;                  /* at_end_t */
    uint8_t ended_stop;             /* at_stop_t */
    at_limits_t limits;
    uint16_t before_mhz_x4, before_mv;  /* settings before the tuner first changed them */
    uint16_t best_mhz, best_mv;     /* last result that passed the long test */
    uint16_t test_mhz, test_mv;     /* running now: found again after a crash */
    uint8_t test_level, test_tries;
    uint8_t restarts;
    uint8_t map;                    /* at_map_t */
    uint16_t count;
    uint16_t tests;
} at_saved_t;

typedef struct {
    double counted, error, verified, seconds;
    uint32_t accepted, rejected;
    int64_t started_us, last_nonce_us, last_work_us;
} totals_t;

static struct {
    GlobalState *gs;
    at_bounds_t bounds;
    at_saved_t cfg;
    at_phase_t phase;
    float known_mhz;                /* saved clock and voltage as the tuner left them */
    uint16_t known_mv;

    at_next_t test;
    bool test_pending;              /* apply only after the marker is in flash */
    int phase_s;                    /* seconds in this phase */
    int apply_s;
    int ready_s;
    bool chip_seen;                 /* it has worked since this start */
    int lost_s, chip_restarts;
    int input_low_s, over_s;
    float power, temp, vr;          /* smoothed */
    float temp_hist[20], fan_hist[20];
    int hist_n;
    totals_t base;
    double sum_power, sum_fan;
    int samples;
    float max_temp, max_vr, min_vin;
    float live_error, live_rate;

    at_point_t eased;
    int64_t eased_until_us, eased_back_us;
    int ease_seconds;
    int hold_s, silence_events;

    bool save_cfg, clear_store, reboot;
    uint32_t dirty_chunks;
    bool save_failed;
} at;

static EXT_RAM_BSS_ATTR at_point_t s_points[AT_MAX_POINTS];
static SemaphoreHandle_t s_lock;
static atomic_uint_fast32_t s_target;   /* clock << 16 | voltage, 0 = use the saved settings */
static atomic_bool s_chip_restart;
static atomic_uint_fast16_t s_fan_ceiling;

static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

/* ---------- flash ---------- */

/* Only called from the tuner's own task and at start, both on an internal stack. */
static esp_err_t write_blob(const char *key, const void *data, size_t len)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, key, data, len);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

static void save_changes(void)
{
    static at_point_t copy[CHUNK];
    static at_saved_t cfg;
    esp_err_t err = ESP_OK;
    bool wrote = false;

    lock();
    bool clear = at.clear_store;
    at.clear_store = false;
    unlock();
    if (clear) {
        nvs_handle_t h;
        if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
            nvs_erase_all(h);
            nvs_commit(h);
            nvs_close(h);
        }
    }

    /* Results first: the settings block says how many of them are valid. */
    for (int c = 0; c < CHUNKS; c++) {
        lock();
        bool dirty = at.dirty_chunks & (1u << c);
        at.dirty_chunks &= ~(1u << c);
        if (dirty) memcpy(copy, &s_points[c * CHUNK], sizeof(copy));
        unlock();
        if (!dirty) continue;
        char key[8];
        snprintf(key, sizeof(key), "p%d", c);
        esp_err_t e = write_blob(key, copy, sizeof(copy));
        if (e != ESP_OK) err = e;
        wrote = true;
    }

    lock();
    bool dirty = at.save_cfg;
    at.save_cfg = false;
    cfg = at.cfg;
    unlock();
    if (dirty) {
        esp_err_t e = write_blob("cfg", &cfg, sizeof(cfg));
        if (e != ESP_OK) err = e;
        wrote = true;
    }
    if (wrote) {
        if (err != ESP_OK) ESP_LOGE(TAG, "Could not save the results: %s", esp_err_to_name(err));
        lock();
        at.save_failed = err != ESP_OK;
        unlock();
    }
}

static bool load_saved(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) return false;
    at_saved_t cfg;
    size_t len = sizeof(cfg);
    bool ok = nvs_get_blob(h, "cfg", &cfg, &len) == ESP_OK && len == sizeof(cfg) && cfg.version == AT_STORE_VERSION &&
              cfg.count <= AT_MAX_POINTS;
    for (int c = 0; ok && c * CHUNK < cfg.count; c++) {
        char key[8];
        snprintf(key, sizeof(key), "p%d", c);
        len = sizeof(at_point_t) * CHUNK;
        if (nvs_get_blob(h, key, &s_points[c * CHUNK], &len) != ESP_OK || len != sizeof(at_point_t) * CHUNK) {
            cfg.count = c * CHUNK;
            break;
        }
    }
    nvs_close(h);
    if (ok) at.cfg = cfg;
    return ok;
}

/* ---------- limits ---------- */

static uint16_t last_option(const uint16_t *options, uint16_t fallback)
{
    if (!options || !options[0]) return fallback;
    while (options[1]) options++;
    return *options;
}

static uint16_t first_option(const uint16_t *options, uint16_t fallback)
{
    return options && options[0] ? options[0] : fallback;
}

static void set_bounds(GlobalState *gs)
{
    const FamilyConfig *fam = &gs->DEVICE_CONFIG.family;
    const AsicConfig *asic = &fam->asic;
    uint16_t f0 = first_option(asic->frequency_options, asic->default_frequency_mhz);
    uint16_t f1 = last_option(asic->frequency_options, asic->default_frequency_mhz);
    uint16_t v0 = first_option(asic->voltage_options, asic->default_voltage_mv);
    uint16_t v1 = last_option(asic->voltage_options, asic->default_voltage_mv);
    int16_t regulator = VCORE_get_voltage_min_mv(gs);
    uint16_t vmin = regulator > 0 && regulator > v0 - 50 ? (uint16_t)regulator : v0 - 50;
    if (v0 < vmin) v0 = vmin;
    uint16_t watts = fam->max_power ? fam->max_power : 40;
    /* 24 W is 80 % of the 5 V, 6 A supply that single-chip boards come with. */
    uint16_t normal_dw = fam->nominal_voltage == 5 ? 240 : watts * 8;
    if (normal_dw > watts * 10) normal_dw = watts * 10;
    /* Boards with an INA260 measure everything. Elsewhere a fixed part is added. */
    uint16_t offset = gs->DEVICE_CONFIG.INA260 ? 30 : fam->power_offset * 10;

    at.bounds.low = (at_limits_t){.power_dw = offset + 30, .temp_c = 45, .vr_c = 60, .error_cpct = 2,
                                  .min_mhz = f0 / 2, .max_mhz = f0 / 2, .step_mhz = 10,
                                  .min_mv = vmin, .max_mv = vmin, .step_mv = 10, .test_s = 60, .long_min = 10};
    at.bounds.high = (at_limits_t){.power_dw = watts * 10, .temp_c = 72, .vr_c = 100, .error_cpct = 10,
                                   .min_mhz = f1, .max_mhz = f1 * 13 / 100 * 10, .step_mhz = 50,
                                   .min_mv = v1, .max_mv = v1 + 50, .step_mv = 25, .test_s = 600, .long_min = 240,
                                   .mode = AT_MODE_COUNT - 1};
    at.bounds.normal = (at_limits_t){.power_dw = normal_dw, .temp_c = 65, .vr_c = 90, .error_cpct = 10,
                                     .min_mhz = f0, .max_mhz = f1, .step_mhz = 25,
                                     .min_mv = v0, .max_mv = v1, .step_mv = 10, .test_s = 120, .long_min = 30,
                                     .mode = AT_MODE_SMART, .offset_dw = offset};
    at.bounds.low.offset_dw = at.bounds.high.offset_dw = offset;
}

static const char *check_limits(const at_limits_t *l)
{
    const at_limits_t *a = &at.bounds.low, *b = &at.bounds.high;
#define OUTSIDE(x) (l->x < a->x || l->x > b->x)
    if (OUTSIDE(power_dw)) return "The power limit is outside what this board allows.";
    if (OUTSIDE(temp_c)) return "The chip temperature limit is out of range.";
    if (OUTSIDE(vr_c)) return "The regulator temperature limit is out of range.";
    if (OUTSIDE(error_cpct)) return "The hardware error limit is out of range.";
    if (OUTSIDE(min_mhz) || OUTSIDE(max_mhz)) return "The clock range is outside what this board allows.";
    if (OUTSIDE(min_mv) || OUTSIDE(max_mv)) return "The voltage range is outside what this board allows.";
    if (l->min_mhz > l->max_mhz) return "The lowest clock is above the highest clock.";
    if (l->min_mv > l->max_mv) return "The lowest voltage is above the highest voltage.";
    if (OUTSIDE(step_mhz) || OUTSIDE(step_mv)) return "The step size is out of range.";
    if (OUTSIDE(test_s) || OUTSIDE(long_min)) return "The test time is out of range.";
    if (OUTSIDE(mode)) return "Unknown tuning mode.";
#undef OUTSIDE
    return NULL;
}

/* ---------- helpers, called with the lock held ---------- */

static void set_target(uint16_t mhz, uint16_t mv) { atomic_store(&s_target, (uint32_t)mhz << 16 | mv); }
static void use_saved(void) { atomic_store(&s_target, 0); }

static void read_known(void)
{
    at.known_mhz = nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY);
    at.known_mv = nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE);
}

static void save_settings(float mhz, uint16_t mv)
{
    nvs_config_set_float(NVS_CONFIG_ASIC_FREQUENCY, mhz);
    nvs_config_set_u16(NVS_CONFIG_ASIC_VOLTAGE, mv);
    read_known();
}

static void clear_marker(void)
{
    if (!at.cfg.test_mhz) return;
    at.cfg.test_mhz = at.cfg.test_mv = 0;
    at.cfg.test_level = at.cfg.test_tries = 0;
    at.save_cfg = true;
}

static void to_phase(at_phase_t phase)
{
    at.phase = phase;
    at.phase_s = 0;
    at.over_s = at.input_low_s = 0;
}

static void turn_off(at_end_t why, at_stop_t stop)
{
    use_saved();
    clear_marker();
    at.cfg.enabled = false;
    at.cfg.ended = why;
    at.cfg.ended_stop = stop;
    at.save_cfg = true;
    at.test_pending = false;
    atomic_store(&s_fan_ceiling, 0);
    to_phase(AT_PHASE_OFF);
}

static void to_waiting(void)
{
    use_saved();
    clear_marker();
    at.test_pending = false;
    at.ready_s = 0;
    to_phase(AT_PHASE_WAITING);
}

static void store_point(const at_point_t *p)
{
    int count = at.cfg.count;
    int i = at_store(s_points, &count, &at.cfg.limits, p);
    if (i < 0) return;
    at.cfg.count = (uint16_t)count;
    at.dirty_chunks |= 1u << (i / CHUNK);
    at.save_cfg = true;
}

static float hottest(void)
{
    const PowerManagementModule *pm = &at.gs->POWER_MANAGEMENT_MODULE;
    return pm->chip_temp2_avg > pm->chip_temp_avg ? pm->chip_temp2_avg : pm->chip_temp_avg;
}

/* Lock held, so the shared copy is safe. */
static void read_totals(totals_t *t)
{
    static EXT_RAM_BSS_ATTR asic_stats_t stats;
    asic_stats_get(&stats);
    memset(t, 0, sizeof(*t));
    for (int i = 0; i < VR_MODE_COUNT; i++) {
        t->counted += stats.vr[i].counted_gh;
        t->error += stats.vr[i].error_gh;
        t->verified += stats.vr[i].verified_gh;
        t->seconds += stats.vr[i].seconds;
    }
    t->accepted = stats.shares_accepted;
    t->rejected = stats.shares_rejected - stats.shares_stale;
    t->started_us = stats.started_us;
    t->last_nonce_us = stats.last_nonce_us;
    t->last_work_us = stats.last_work_us;
}

static uint16_t u16(double v) { return v <= 0 ? 0 : v >= 65535 ? 65535 : (uint16_t)lround(v); }

static const char *const OUTCOME[AT_OUT_COUNT] = {
    "measured", "too many hardware errors", "hashrate too low", "the chip stopped answering", "over the power limit",
    "chip too hot", "voltage regulator too hot", "input voltage too low", "the voltage regulator switched off",
    "the miner restarted"};

/* Writes down what was measured so far. */
static void finish_test(at_outcome_t outcome, const totals_t *now)
{
    const PowerManagementModule *pm = &at.gs->POWER_MANAGEMENT_MODULE;
    bool averaged = at.samples > 0 && outcome != AT_OUT_POWER;
    double counted = now ? now->counted - at.base.counted : 0, seconds = now ? now->seconds - at.base.seconds : 0;
    at_point_t p = {
        .mhz = at.test.mhz, .mv = at.test.mv, .outcome = (uint8_t)outcome,
        .level = at.test.action == AT_NEXT_LONG ? AT_LEVEL_LONG : AT_LEVEL_SHORT,
        .seconds = u16(at.phase == AT_PHASE_MEASURING ? at.phase_s : 0),
        .ghs = u16(seconds > 0 ? counted / seconds : 0),
        .error_cpct = u16(counted > 0 ? (now->error - at.base.error) / counted * 1e4 : 0),
        .power_cw = u16((averaged ? at.sum_power / at.samples : at.power) * 100),
        .temp_dc = (int16_t)lroundf((outcome == AT_OUT_HEAT || !at.samples ? at.temp : at.max_temp) * 10),
        .vr_dc = (int16_t)lroundf((outcome == AT_OUT_VR_HEAT || !at.samples ? at.vr : at.max_vr) * 10),
        .vin_mv = u16(at.min_vin),
        .fan = (uint8_t)lround(averaged ? at.sum_fan / at.samples : pm->fan_perc),
        .accepted = u16(now ? now->accepted - at.base.accepted : 0),
        .rejected = u16(now && now->rejected >= at.base.rejected ? now->rejected - at.base.rejected : 0),
    };
    /* The limit that ended the test must also be seen as broken when judged later. */
    if (outcome == AT_OUT_POWER && p.power_cw <= at.cfg.limits.power_dw * 10) p.power_cw = at.cfg.limits.power_dw * 10 + 1;
    if (outcome == AT_OUT_HEAT && p.temp_dc <= at.cfg.limits.temp_c * 10) p.temp_dc = at.cfg.limits.temp_c * 10 + 1;
    if (outcome == AT_OUT_VR_HEAT && p.vr_dc <= at.cfg.limits.vr_c * 10) p.vr_dc = at.cfg.limits.vr_c * 10 + 1;
    store_point(&p);
    at.cfg.tests++;

    at_stop_t why;
    at_verdict_t verdict = at_judge(&p, &at.cfg.limits, &why);
    ESP_LOGI(TAG, "%s test %u MHz, %u mV: %s. %.2f TH/s, errors %.2f%%, %.1f W, chip %.1f C, regulator %.1f C, fan %u%%, %s",
             p.level == AT_LEVEL_LONG ? "Long" : "Short", p.mhz, p.mv, verdict == AT_OK ? "good" : "not good",
             p.ghs / 1000.0, p.error_cpct / 100.0, p.power_cw / 100.0, p.temp_dc / 10.0, p.vr_dc / 10.0, p.fan,
             outcome == AT_OUT_COMPLETE && verdict == AT_UNSTABLE ? "errors or rejected shares above the limit" : OUTCOME[outcome]);

    if (outcome == AT_OUT_NO_RESULTS || outcome == AT_OUT_LOW_RATE) {
        /* A starved chip does not always recover from a higher voltage alone. */
        to_waiting();
        atomic_store(&s_chip_restart, true);
        return;
    }
    clear_marker();
    at.ready_s = READY_SECONDS;     /* go straight on to the next test */
    to_phase(AT_PHASE_WAITING);
}

static void begin_test(at_next_t next)
{
    if (at.cfg.test_mhz != next.mhz || at.cfg.test_mv != next.mv) at.cfg.test_tries = 0;
    at.cfg.test_mhz = next.mhz;
    at.cfg.test_mv = next.mv;
    at.cfg.test_level = next.action == AT_NEXT_LONG ? AT_LEVEL_LONG : AT_LEVEL_SHORT;
    at.save_cfg = true;
    at.test = next;
    at.test_pending = true;
    at.gs->VR.compare = false;
    at.apply_s = 0;
    at.hist_n = 0;
    at.samples = 0;
    at.sum_power = at.sum_fan = 0;
    at.max_temp = at.max_vr = 0;
    at.min_vin = at.gs->POWER_MANAGEMENT_MODULE.voltage;
    at.live_error = -1;
    at.live_rate = 0;
    read_totals(&at.base);
    to_phase(AT_PHASE_SETTLING);
}

/* Makes the best result the saved setting. */
static void keep_best(at_next_t best)
{
    bool changed = at.known_mhz != best.mhz || at.known_mv != best.mv;
    if (changed) save_settings(best.mhz, best.mv);
    if (changed || at.cfg.best_mhz != best.mhz || at.cfg.best_mv != best.mv) {
        at.cfg.best_mhz = best.mhz;
        at.cfg.best_mv = best.mv;
        ESP_LOGI(TAG, "Best stable setting: %u MHz at %u mV. Saved.", best.mhz, best.mv);
    }
    at.cfg.ended_stop = best.stop;
    at.save_cfg = true;
}

static void hold_best(at_next_t best)
{
    keep_best(best);
    use_saved();
    at.cfg.restarts = 0;
    at.cfg.map = AT_MAP_DONE;
    at.hold_s = 0;
    read_totals(&at.base);
    to_phase(AT_PHASE_HOLDING);
}

static void next_step(void)
{
    at_limits_t limits = at.cfg.limits;
    if (at.cfg.map == AT_MAP_DONE) limits.mode = AT_MODE_SMART;
    at_next_t next = at_plan(s_points, at.cfg.count, &limits);
    if (limits.mode == AT_MODE_FULL && next.action == AT_NEXT_TEST) {
        /* While the map is filled, a restart should already find the best setting. */
        limits.mode = AT_MODE_SMART;
        at_next_t best = at_plan(s_points, at.cfg.count, &limits);
        if (best.action == AT_NEXT_DONE && (at.known_mhz != best.mhz || at.known_mv != best.mv)) keep_best(best);
    }
    switch (next.action) {
        case AT_NEXT_TEST:
        case AT_NEXT_LONG:
            begin_test(next);
            break;
        case AT_NEXT_DONE:
            hold_best(next);
            break;
        case AT_NEXT_NOTHING:
            ESP_LOGW(TAG, "No setting stayed within the limits. Back to %g MHz at %u mV.", at.known_mhz, at.known_mv);
            turn_off(AT_END_NOTHING, next.stop);
            break;
    }
}

/* Limits that apply during a test. Returns AT_OUT_COMPLETE if all is well. */
static at_outcome_t check_live(void)
{
    const PowerManagementModule *pm = &at.gs->POWER_MANAGEMENT_MODULE;
    const at_limits_t *l = &at.cfg.limits;
    float limit = l->power_dw / 10.0f, nominal = at.gs->DEVICE_CONFIG.family.nominal_voltage * 1000.0f;

    if (pm->power > limit * POWER_SPIKE) {
        at.power = pm->power;
        return AT_OUT_POWER;
    }
    if (at.power > limit && at.phase_s > 5) return AT_OUT_POWER;

    bool fan_busy = nvs_config_get_bool(NVS_CONFIG_AUTO_FAN_SPEED) && pm->fan_perc < 99.0f && at.phase == AT_PHASE_SETTLING;
    if (at.temp > l->temp_c + (fan_busy ? HEAT_GRACE_C : 0)) return AT_OUT_HEAT;
    if (at.vr > l->vr_c) return AT_OUT_VR_HEAT;

    if (nominal > 0 && pm->voltage > 1000 && pm->voltage < nominal * INPUT_LOW_FACTOR) {
        if (++at.input_low_s >= INPUT_LOW_SECONDS) return AT_OUT_INPUT;
    } else {
        at.input_low_s = 0;
    }
    return AT_OUT_COMPLETE;
}

/* True if errors are above the limit by more than chance explains. */
static bool errors_clearly_over(double error_gh, double counted_gh)
{
    double events = error_gh / GH_PER_DIFF1, all = counted_gh / GH_PER_DIFF1;
    if (events < 12 || all <= 0) return false;
    return (events - 3 * sqrt(events)) / all * 1e4 > at.cfg.limits.error_cpct;
}

static bool silent_for(const totals_t *now, int seconds)
{
    int64_t t = esp_timer_get_time();
    /* A result from before this phase says nothing about it, so count from its start at the earliest. */
    int64_t since = t - at.phase_s * 1000000LL;
    if (now->last_nonce_us > since) since = now->last_nonce_us;
    return at.phase_s >= seconds && t - since > seconds * 1000000LL;
}

static void tick_test(void)
{
    const PowerManagementModule *pm = &at.gs->POWER_MANAGEMENT_MODULE;
    totals_t now;
    read_totals(&now);
    if (now.started_us != at.base.started_us) {
        /* The counters were cleared. Measure again from here. */
        read_totals(&at.base);
        at.samples = 0;
        at.sum_power = at.sum_fan = 0;
        at.phase_s = 0;
        return;
    }

    /* The power management task needs a moment to ramp the clock. */
    if (at.phase == AT_PHASE_SETTLING && at.apply_s < APPLY_SECONDS &&
        (fabsf(pm->actual_frequency - at.test.mhz) > 5 || fabsf(pm->core_voltage - at.test.mv) > 30)) {
        at.apply_s++;
        at.phase_s = 0;
        return;
    }

    if (at.phase == AT_PHASE_SETTLING && at.phase_s <= 1) at.base = now;    /* leave out the previous setting */

    at_outcome_t bad = check_live();
    if (bad != AT_OUT_COMPLETE) {
        finish_test(bad, &now);
        return;
    }
    if (silent_for(&now, NO_RESULT_SECONDS)) {
        if (esp_timer_get_time() - now.last_work_us > WORK_AGE_SECONDS * 1000000LL) to_waiting();
        else finish_test(AT_OUT_NO_RESULTS, &now);
        return;
    }

    double counted = now.counted - at.base.counted, seconds = now.seconds - at.base.seconds;
    double error = now.error - at.base.error;
    double expected = (double)pm->actual_frequency * at.gs->DEVICE_CONFIG.family.asic.small_core_count *
                      at.gs->DEVICE_CONFIG.family.asic_count / 1000.0;

    if (at.phase == AT_PHASE_SETTLING) {
        int i = at.hist_n % 20;
        bool steady = at.hist_n >= 20 && fabsf(at.temp - at.temp_hist[i]) < SETTLE_TEMP_CHANGE &&
                      fabsf(pm->fan_perc - at.fan_hist[i]) < SETTLE_FAN_CHANGE;
        at.temp_hist[i] = at.temp;
        at.fan_hist[i] = pm->fan_perc;
        at.hist_n++;
        /* No need to wait for the heat when the errors are already twice too high. */
        if (at.phase_s >= EARLY_SECONDS && errors_clearly_over(error, counted * 2)) {
            finish_test(AT_OUT_ERRORS, &now);
            return;
        }
        if ((at.phase_s >= SETTLE_MIN_SECONDS && steady) || at.phase_s >= SETTLE_MAX_SECONDS) {
            at.base = now;
            to_phase(AT_PHASE_MEASURING);
        }
        return;
    }

    at.samples++;
    at.sum_power += pm->power;
    at.sum_fan += pm->fan_perc;
    at.max_temp = fmaxf(at.max_temp, at.temp);
    at.max_vr = fmaxf(at.max_vr, at.vr);
    if (pm->voltage > 1000) at.min_vin = fminf(at.min_vin, pm->voltage);
    at.live_rate = seconds > 0 ? (float)(counted / seconds) : 0;
    at.live_error = counted > 0 ? (float)(100 * error / counted) : -1;

    if (at.phase_s >= EARLY_SECONDS) {
        if (errors_clearly_over(error, counted)) {
            finish_test(AT_OUT_ERRORS, &now);
            return;
        }
        if (counted < at.phase_s * expected * RATE_MIN_EARLY) {
            finish_test(AT_OUT_LOW_RATE, &now);
            return;
        }
    }

    int length = at.test.action == AT_NEXT_LONG ? at.cfg.limits.long_min * 60 : at.cfg.limits.test_s;
    if (at.phase_s < length) return;

    /* The chip's own counter must agree with the results it really delivered. */
    double ticket = (double)(1UL << at.gs->SYSTEM_MODULE.current_difficulty_power) * GH_PER_DIFF1;
    double due = counted / ticket, got = (now.verified - at.base.verified) / ticket;
    bool missing = due >= 30 && got < due - 4.5 * sqrt(due);
    if (missing) ESP_LOGW(TAG, "Only %.0f of about %.0f results arrived", got, due);
    bool slow = at.live_rate < expected * RATE_MIN;
    finish_test(missing || slow ? AT_OUT_LOW_RATE : AT_OUT_COMPLETE, &now);
}

/* ---------- after tuning ---------- */

static void mark_current(at_outcome_t outcome, const totals_t *now)
{
    uint16_t mhz = at.phase == AT_PHASE_EASED ? at.eased.mhz : at.cfg.best_mhz;
    uint16_t mv = at.phase == AT_PHASE_EASED ? at.eased.mv : at.cfg.best_mv;
    const at_point_t *old = at_find(s_points, at.cfg.count, mhz, mv);
    if (!old) return;
    at_point_t p = *old;
    p.outcome = (uint8_t)outcome;
    if (outcome == AT_OUT_HEAT) p.temp_dc = (int16_t)fmaxf(at.temp * 10, at.cfg.limits.temp_c * 10 + 1);
    if (outcome == AT_OUT_VR_HEAT) p.vr_dc = (int16_t)fmaxf(at.vr * 10, at.cfg.limits.vr_c * 10 + 1);
    if (outcome == AT_OUT_COMPLETE && now) {
        double counted = now->counted - at.base.counted;
        if (counted > 0) p.error_cpct = u16((now->error - at.base.error) / counted * 1e4);
    }
    store_point(&p);
}

/* Heat and power change with the room, so this step down is not saved. */
static void ease_off(const char *why)
{
    uint16_t now_mhz = at.phase == AT_PHASE_EASED ? at.eased.mhz : at.cfg.best_mhz;
    const at_point_t *p = at_best_below(s_points, at.cfg.count, &at.cfg.limits, now_mhz);
    at.over_s = 0;
    if (!p) return;
    int64_t now = esp_timer_get_time();
    bool soon = at.eased_back_us && now - at.eased_back_us < 3600 * 1000000LL;
    at.ease_seconds = at.phase == AT_PHASE_EASED ? at.ease_seconds : soon ? at.ease_seconds * 2 : EASE_FIRST_SECONDS;
    if (at.ease_seconds > EASE_LONGEST_SECONDS) at.ease_seconds = EASE_LONGEST_SECONDS;
    at.eased = *p;
    at.eased_until_us = now + at.ease_seconds * 1000000LL;
    set_target(p->mhz, p->mv);
    ESP_LOGW(TAG, "%s. Easing off to %u MHz at %u mV for at least %d minutes.", why, p->mhz, p->mv, at.ease_seconds / 60);
    to_phase(AT_PHASE_EASED);
}

static void tick_hold(void)
{
    const at_limits_t *l = &at.cfg.limits;
    const char *over = at.power > l->power_dw / 10.0f * 1.02f ? "Over the power limit"
                       : at.temp > l->temp_c + 0.5f           ? "Chip over the temperature limit"
                       : at.vr > l->vr_c + 0.5f               ? "Voltage regulator over the temperature limit"
                                                              : NULL;
    if (at.phase_s < 60) over = NULL;   /* let the new values settle */
    if (!over) at.over_s = 0;
    else if (++at.over_s >= HOLD_OVER_SECONDS) {
        ease_off(over);
        return;
    }

    totals_t now;
    read_totals(&now);
    if (now.started_us != at.base.started_us) {
        at.base = now;
        at.hold_s = 0;
    }
    if (silent_for(&now, HOLD_SILENCE_SECONDS) &&
        esp_timer_get_time() - now.last_work_us < WORK_AGE_SECONDS * 1000000LL) {
        ESP_LOGW(TAG, "No results from the chip for %d seconds, restarting it", HOLD_SILENCE_SECONDS);
        if (++at.silence_events >= 2) {
            mark_current(AT_OUT_NO_RESULTS, NULL);
            at.silence_events = 0;
        }
        to_waiting();
        atomic_store(&s_chip_restart, true);
        return;
    }

    if (at.phase == AT_PHASE_EASED) {
        if (esp_timer_get_time() >= at.eased_until_us && at.temp <= l->temp_c - EASE_MARGIN_C &&
            at.vr <= l->vr_c - EASE_MARGIN_C) {
            ESP_LOGI(TAG, "Cooler again. Back to %u MHz at %u mV.", at.cfg.best_mhz, at.cfg.best_mv);
            use_saved();
            at.eased_back_us = esp_timer_get_time();
            at.hold_s = 0;
            read_totals(&at.base);
            to_phase(AT_PHASE_HOLDING);
        }
        return;
    }

    /* Chips drift with age and season. Look again when errors rise for good. */
    if (++at.hold_s < HOLD_WINDOW_SECONDS) return;
    double counted = now.counted - at.base.counted, error = now.error - at.base.error;
    at.live_error = counted > 0 ? (float)(100 * error / counted) : -1;
    if (at.live_error * 100 > l->error_cpct * 1.1f && errors_clearly_over(error, counted)) {
        ESP_LOGW(TAG, "Hardware errors rose to %.2f%%. Looking for the lowest stable voltage again.", at.live_error);
        mark_current(AT_OUT_COMPLETE, &now);
        to_waiting();
        at.ready_s = READY_SECONDS;
        return;
    }
    at.silence_events = 0;
    at.base = now;
    at.hold_s = 0;
}

/* ---------- the loop ---------- */

static bool can_mine(void)
{
    const SystemModule *s = &at.gs->SYSTEM_MODULE;
    return !s->mining_paused && !s->pools_unavailable && !s->hardware_fault && !s->overheat_mode &&
           !s->is_firmware_update;
}

static void tick(void)
{
    if (!at.cfg.enabled) return;

    if (nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY) != at.known_mhz ||
        nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE) != at.known_mv) {
        ESP_LOGW(TAG, "Clock or voltage was changed by hand, so the tuner is off");
        turn_off(AT_END_MANUAL, AT_STOP_NONE);
        return;
    }

    bool testing = at.phase == AT_PHASE_SETTLING || at.phase == AT_PHASE_MEASURING;
    const PowerManagementModule *pm = &at.gs->POWER_MANAGEMENT_MODULE;

    if (at.gs->SYSTEM_MODULE.power_fault && at.phase >= AT_PHASE_SETTLING) {
        /* The regulator shut down. Only a clean start clears that for certain. */
        ESP_LOGE(TAG, "The voltage regulator reported a fault. Restarting with the saved settings.");
        if (testing) finish_test(AT_OUT_POWER_FAULT, NULL);
        else mark_current(AT_OUT_POWER_FAULT, NULL);
        const at_point_t *p = at_best_below(s_points, at.cfg.count, &at.cfg.limits, at.cfg.best_mhz);
        if (!testing && p) save_settings(p->mhz, p->mv);
        if (++at.cfg.restarts >= RESTARTS_MAX) turn_off(AT_END_RESTARTS, AT_STOP_SUPPLY);
        at.save_cfg = true;
        at.reboot = true;
        return;
    }

    if (!can_mine() || !at.gs->ASIC_initalized) {
        if (testing || at.phase == AT_PHASE_HOLDING) to_waiting();
        at.ready_s = 0;
        /* Bring a chip back that a test left behind. Not before it ever worked. */
        if (at.chip_seen && can_mine() && ++at.lost_s >= CHIP_LOST_SECONDS) {
            at.lost_s = 0;
            if (++at.chip_restarts > CHIP_RESTARTS_MAX) {
                ESP_LOGE(TAG, "The chip does not answer. Restarting the miner with the saved settings.");
                turn_off(AT_END_CHIP, AT_STOP_NONE);
                at.reboot = true;
            } else {
                use_saved();
                atomic_store(&s_chip_restart, true);
            }
        }
        return;
    }
    at.lost_s = 0;
    at.chip_seen = true;

    /* Smooth over about 5 seconds. */
    float t = hottest();
    if (at.power <= 0) at.power = pm->power;
    if (at.temp <= 0) at.temp = t;
    if (at.vr <= 0) at.vr = pm->vr_temp;
    at.power += (pm->power - at.power) * 0.3f;
    if (t > 0) at.temp += (t - at.temp) * 0.3f;
    at.vr += (pm->vr_temp - at.vr) * 0.3f;
    at.phase_s++;

    switch (at.phase) {
        case AT_PHASE_OFF:
        case AT_PHASE_WAITING: {
            totals_t now;
            read_totals(&now);
            bool alive = at.gs->SYSTEM_MODULE.current_hashrate > 0 && now.last_nonce_us &&
                         esp_timer_get_time() - now.last_nonce_us < 15 * 1000000LL;
            if (at.phase == AT_PHASE_OFF) to_phase(AT_PHASE_WAITING);
            if (at.ready_s < READY_SECONDS) {
                at.ready_s = alive ? at.ready_s + 1 : 0;
                /* Hashing registers may answer while no result ever comes. */
                if (!alive && at.phase_s >= 3 * CHIP_LOST_SECONDS &&
                    esp_timer_get_time() - now.last_work_us < WORK_AGE_SECONDS * 1000000LL) {
                    to_phase(AT_PHASE_WAITING);
                    if (++at.chip_restarts > CHIP_RESTARTS_MAX) {
                        turn_off(AT_END_CHIP, AT_STOP_NONE);
                        at.reboot = true;
                    } else {
                        atomic_store(&s_chip_restart, true);
                    }
                }
                return;
            }
            at.chip_restarts = 0;
            next_step();
            break;
        }
        case AT_PHASE_SETTLING:
        case AT_PHASE_MEASURING:
            tick_test();
            break;
        case AT_PHASE_HOLDING:
        case AT_PHASE_EASED:
            tick_hold();
            break;
    }
}

void autotune_task(void *pvParameters)
{
    (void)pvParameters;
    TickType_t wake = xTaskGetTickCount();
    while (true) {
        lock();
        tick();
        bool reboot = at.reboot;
        unlock();
        save_changes();
        update_guard_tick(at.gs);
        if (reboot) {
            vTaskDelay(pdMS_TO_TICKS(1000));    /* let the settings task write as well */
            esp_restart();
        }
        /* The marker is in flash now, so a crash in this test is found again. */
        lock();
        if (at.test_pending && at.phase == AT_PHASE_SETTLING) {
            set_target(at.test.mhz, at.test.mv);
            ESP_LOGI(TAG, "%s test: %u MHz at %u mV", at.test.action == AT_NEXT_LONG ? "Long" : "Short", at.test.mhz, at.test.mv);
        }
        at.test_pending = false;
        unlock();
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(TICK_MS));
    }
}

/* A restart in the middle of a test is a result too. */
static void look_back(void)
{
    if (!at.cfg.enabled || !at.cfg.test_mhz) return;
    esp_reset_reason_t reason = esp_reset_reason();
    bool blamed = false;
    switch (reason) {
        case ESP_RST_BROWNOUT:
            blamed = true;
            break;
        case ESP_RST_POWERON:   /* the supply gave up, or someone pulled the plug: a second time decides */
        case ESP_RST_PANIC:
        case ESP_RST_INT_WDT:
        case ESP_RST_TASK_WDT:
        case ESP_RST_WDT:
        case ESP_RST_PWR_GLITCH:
            blamed = ++at.cfg.test_tries >= 2;
            break;
        default:                /* update or restart from the web page */
            break;
    }
    if (reason != ESP_RST_SW && reason != ESP_RST_POWERON) at.cfg.restarts++;
    at.save_cfg = true;
    ESP_LOGW(TAG, "Restarted while testing %u MHz at %u mV. Running the saved settings.", at.cfg.test_mhz, at.cfg.test_mv);
    if (blamed) {
        at_point_t p = {.mhz = at.cfg.test_mhz, .mv = at.cfg.test_mv, .outcome = AT_OUT_RESTART, .level = at.cfg.test_level};
        store_point(&p);
        clear_marker();
    }
    if (at.cfg.restarts >= RESTARTS_MAX) turn_off(AT_END_RESTARTS, AT_STOP_SUPPLY);
}

void autotune_init(GlobalState *gs)
{
    s_lock = xSemaphoreCreateMutex();
    at.gs = gs;
    set_bounds(gs);
    bool loaded = load_saved();
    /* Results above 0.10 % errors are never kept. Older versions allowed more. */
    if (loaded && at.cfg.limits.error_cpct > at.bounds.high.error_cpct) at.cfg.limits.error_cpct = at.bounds.high.error_cpct;
    if (!loaded || check_limits(&at.cfg.limits)) {
        uint16_t count = at.cfg.version == AT_STORE_VERSION ? at.cfg.count : 0;
        memset(&at.cfg, 0, sizeof(at.cfg));
        at.cfg.version = AT_STORE_VERSION;
        at.cfg.limits = at.bounds.normal;
        at.cfg.count = count;
    }
    at.cfg.limits.offset_dw = at.bounds.normal.offset_dw;
    /* bb4 did not note this. A best setting with no test running means it was finished. */
    if (at.cfg.map == AT_MAP_UNKNOWN) at.cfg.map = at.cfg.best_mhz && !at.cfg.test_mhz ? AT_MAP_DONE : AT_MAP_OPEN;
    at.live_error = -1;
    read_known();
    look_back();
    if (at.cfg.enabled) {
        atomic_store(&s_fan_ceiling, at.cfg.limits.temp_c - FAN_MARGIN_C);
        to_phase(AT_PHASE_WAITING);
        ESP_LOGI(TAG, "On, with %u tests remembered. Starting at %g MHz, %u mV.", at.cfg.count, at.known_mhz, at.known_mv);
    }
}

/* ---------- for the other tasks ---------- */

bool autotune_get_target(float *mhz, uint16_t *mv)
{
    uint32_t t = atomic_load(&s_target);
    if (!t) return false;
    *mhz = t >> 16;
    *mv = t & 0xFFFF;
    return true;
}

bool autotune_take_chip_restart(void) { return atomic_exchange(&s_chip_restart, false); }

uint16_t autotune_fan_target(uint16_t target)
{
    uint16_t ceiling = atomic_load(&s_fan_ceiling);
    return ceiling && target > ceiling ? ceiling : target;
}

bool autotune_on_overheat(float chip_temp, float vr_temp)
{
    lock();
    bool handled = false;
    if (at.cfg.enabled) {
        at_outcome_t why = chip_temp > at.cfg.limits.temp_c ? AT_OUT_HEAT : AT_OUT_VR_HEAT;
        at.temp = fmaxf(at.temp, chip_temp);
        at.vr = fmaxf(at.vr, vr_temp);
        if (at.phase == AT_PHASE_SETTLING || at.phase == AT_PHASE_MEASURING) {
            finish_test(why, NULL);
            to_waiting();
            handled = true;
        } else if (at.phase >= AT_PHASE_HOLDING) {
            mark_current(why, NULL);
            const at_point_t *p = at_best_below(s_points, at.cfg.count, &at.cfg.limits, at.cfg.best_mhz);
            if (p) {
                save_settings(p->mhz, p->mv);
                to_waiting();
                handled = true;
            }
        }
        if (!handled) turn_off(AT_END_NOTHING, AT_STOP_HEAT);
    }
    unlock();
    return handled;
}

/* ---------- for the web interface ---------- */

void autotune_get_config(at_limits_t *limits, at_bounds_t *bounds)
{
    lock();
    *limits = at.cfg.limits;
    if (bounds) *bounds = at.bounds;
    unlock();
}

bool autotune_is_enabled(void)
{
    lock();
    bool on = at.cfg.enabled;
    unlock();
    return on;
}

bool autotune_set_limits(const at_limits_t *limits, const char **error)
{
    lock();
    *error = check_limits(limits);
    if (!*error && memcmp(limits, &at.cfg.limits, sizeof(*limits)) != 0) {
        at.cfg.limits = *limits;
        at.cfg.map = AT_MAP_OPEN;
        at.save_cfg = true;
        ESP_LOGI(TAG, "Limits: %.1f W, chip %u C, regulator %u C, %.2f%% errors, %u-%u MHz, %u-%u mV", limits->power_dw / 10.0,
                 limits->temp_c, limits->vr_c, limits->error_cpct / 100.0, limits->min_mhz, limits->max_mhz, limits->min_mv,
                 limits->max_mv);
        if (at.cfg.enabled) {
            /* Everything measured so far is judged again by the new limits. */
            atomic_store(&s_fan_ceiling, limits->temp_c - FAN_MARGIN_C);
            to_waiting();
        }
    }
    unlock();
    return !*error;
}

/* Heat depends on the room and restarts on the supply, and both may be different
 * now. A new start measures those settings again. */
static void forget_surroundings(void)
{
    int kept = 0;
    for (int i = 0; i < at.cfg.count; i++) {
        at_stop_t why;
        at_verdict_t v = at_judge(&s_points[i], &at.cfg.limits, &why);
        if (v == AT_OVER && why != AT_STOP_POWER) continue;
        s_points[kept++] = s_points[i];
    }
    if (kept == at.cfg.count) return;
    at.cfg.count = (uint16_t)kept;
    at.dirty_chunks = (1u << CHUNKS) - 1;
    at.save_cfg = true;
}

bool autotune_start(const char **error)
{
    lock();
    *error = NULL;
    if (at.gs->SELF_TEST_MODULE.is_active) *error = "The self test is running.";
    else if (at.gs->SYSTEM_MODULE.hardware_fault) *error = "The miner reports a hardware fault. Fix that first.";
    else if (!at.cfg.enabled) {
        read_known();
        /* For "restore", keep the user's own settings and not one of the benchmarks. */
        if (!at.cfg.before_mv || !at_find(s_points, at.cfg.count, (uint16_t)at.known_mhz, at.known_mv)) {
            at.cfg.before_mhz_x4 = u16(at.known_mhz * 4);
            at.cfg.before_mv = at.known_mv;
        }
        forget_surroundings();
        at.cfg.enabled = true;
        at.cfg.ended = AT_END_NONE;
        at.cfg.ended_stop = AT_STOP_NONE;
        at.cfg.restarts = 0;
        at.cfg.map = AT_MAP_OPEN;
        at.cfg.tests = 0;
        at.chip_restarts = 0;
        at.silence_events = 0;
        at.power = at.temp = at.vr = 0;
        atomic_store(&s_fan_ceiling, at.cfg.limits.temp_c - FAN_MARGIN_C);
        to_waiting();
        at.save_cfg = true;
        ESP_LOGI(TAG, "Started: up to %.1f W, chip %u C, regulator %u C, %.2f%% errors, %u-%u MHz, %u-%u mV",
                 at.cfg.limits.power_dw / 10.0, at.cfg.limits.temp_c, at.cfg.limits.vr_c, at.cfg.limits.error_cpct / 100.0,
                 at.cfg.limits.min_mhz, at.cfg.limits.max_mhz, at.cfg.limits.min_mv, at.cfg.limits.max_mv);
    }
    unlock();
    return !*error;
}

void autotune_stop(void)
{
    lock();
    if (at.cfg.enabled) {
        turn_off(AT_END_USER, AT_STOP_NONE);
        ESP_LOGI(TAG, "Stopped. Running %g MHz at %u mV.", at.known_mhz, at.known_mv);
    }
    unlock();
}

bool autotune_use(uint16_t mhz, uint16_t mv, const char **error)
{
    lock();
    *error = NULL;
    const at_point_t *p = at_find(s_points, at.cfg.count, mhz, mv);
    if (!p) *error = "That setting has not been measured.";
    else if (at_judge(p, &at.cfg.limits, NULL) != AT_OK) *error = "That setting was not stable within your limits.";
    else {
        turn_off(AT_END_USER, AT_STOP_NONE);
        save_settings(mhz, mv);
        ESP_LOGI(TAG, "Using %u MHz at %u mV from the results", mhz, mv);
    }
    unlock();
    return !*error;
}

bool autotune_restore(const char **error)
{
    lock();
    *error = NULL;
    if (!at.cfg.before_mv) *error = "There are no earlier settings.";
    else {
        turn_off(AT_END_USER, AT_STOP_NONE);
        save_settings(at.cfg.before_mhz_x4 / 4.0f, at.cfg.before_mv);
        ESP_LOGI(TAG, "Back to the earlier settings: %g MHz at %u mV", at.known_mhz, at.known_mv);
    }
    unlock();
    return !*error;
}

void autotune_leave(void)
{
    const AsicConfig *asic = &at.gs->DEVICE_CONFIG.family.asic;
    lock();
    if (at.cfg.enabled) turn_off(AT_END_USER, AT_STOP_NONE);
    save_settings(asic->default_frequency_mhz, asic->default_voltage_mv);
    ESP_LOGI(TAG, "Back to the normal %u MHz at %u mV for the original firmware", asic->default_frequency_mhz, asic->default_voltage_mv);
    unlock();
}

bool autotune_clear(const char **error)
{
    lock();
    *error = at.cfg.enabled ? "Stop the tuner first." : NULL;
    if (!*error) {
        at.cfg.count = 0;
        at.cfg.tests = 0;
        at.cfg.best_mhz = at.cfg.best_mv = 0;
        at.cfg.ended = AT_END_NONE;
        at.dirty_chunks = 0;
        at.clear_store = at.save_cfg = true;
    }
    unlock();
    return !*error;
}

void autotune_add_summary(yyjson_mut_doc *doc, yyjson_mut_val *root)
{
    lock();
    yyjson_mut_val *o = yyjson_mut_obj_add_obj(doc, root, "autotune");
    float mhz = at.known_mhz;
    uint16_t mv = at.known_mv;
    if (!at.cfg.enabled) {
        mhz = nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY);
        mv = nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE);
    }
    autotune_get_target(&mhz, &mv);
    yyjson_mut_obj_add_bool(doc, o, "enabled", at.cfg.enabled);
    yyjson_mut_obj_add_uint(doc, o, "phase", at.phase);
    yyjson_mut_obj_add_float(doc, o, "mhz", mhz);
    yyjson_mut_obj_add_uint(doc, o, "mv", mv);
    unlock();
}

static void add_limits(yyjson_mut_doc *doc, yyjson_mut_val *root, const char *name, const at_limits_t *l)
{
    yyjson_mut_val *o = yyjson_mut_obj_add_obj(doc, root, name);
    yyjson_mut_obj_add_real(doc, o, "power", l->power_dw / 10.0);
    yyjson_mut_obj_add_uint(doc, o, "chipTemp", l->temp_c);
    yyjson_mut_obj_add_uint(doc, o, "vrTemp", l->vr_c);
    yyjson_mut_obj_add_real(doc, o, "errors", l->error_cpct / 100.0);
    yyjson_mut_obj_add_uint(doc, o, "minMhz", l->min_mhz);
    yyjson_mut_obj_add_uint(doc, o, "maxMhz", l->max_mhz);
    yyjson_mut_obj_add_uint(doc, o, "stepMhz", l->step_mhz);
    yyjson_mut_obj_add_uint(doc, o, "minMv", l->min_mv);
    yyjson_mut_obj_add_uint(doc, o, "maxMv", l->max_mv);
    yyjson_mut_obj_add_uint(doc, o, "stepMv", l->step_mv);
    yyjson_mut_obj_add_uint(doc, o, "testSeconds", l->test_s);
    yyjson_mut_obj_add_uint(doc, o, "longMinutes", l->long_min);
    yyjson_mut_obj_add_uint(doc, o, "mode", l->mode);
}

static void add_setting(yyjson_mut_doc *doc, yyjson_mut_val *root, const char *name, float mhz, uint16_t mv)
{
    if (!mv) return;
    yyjson_mut_val *o = yyjson_mut_obj_add_obj(doc, root, name);
    yyjson_mut_obj_add_float(doc, o, "mhz", mhz);
    yyjson_mut_obj_add_uint(doc, o, "mv", mv);
}

void autotune_add_details(yyjson_mut_doc *doc, yyjson_mut_val *root)
{
    lock();
    yyjson_mut_obj_add_bool(doc, root, "enabled", at.cfg.enabled);
    yyjson_mut_obj_add_uint(doc, root, "phase", at.phase);
    yyjson_mut_obj_add_uint(doc, root, "ended", at.cfg.ended);
    yyjson_mut_obj_add_uint(doc, root, "stop", at.cfg.ended_stop);
    yyjson_mut_obj_add_uint(doc, root, "tests", at.cfg.tests);
    yyjson_mut_obj_add_bool(doc, root, "saveFailed", at.save_failed);
    add_limits(doc, root, "limits", &at.cfg.limits);
    add_limits(doc, root, "lowest", &at.bounds.low);
    add_limits(doc, root, "highest", &at.bounds.high);
    add_limits(doc, root, "normal", &at.bounds.normal);
    add_setting(doc, root, "best", at.cfg.best_mhz, at.cfg.best_mv);
    add_setting(doc, root, "before", at.cfg.before_mhz_x4 / 4.0f, at.cfg.before_mv);

    if (at.phase == AT_PHASE_SETTLING || at.phase == AT_PHASE_MEASURING) {
        yyjson_mut_val *t = yyjson_mut_obj_add_obj(doc, root, "test");
        yyjson_mut_obj_add_uint(doc, t, "mhz", at.test.mhz);
        yyjson_mut_obj_add_uint(doc, t, "mv", at.test.mv);
        yyjson_mut_obj_add_bool(doc, t, "long", at.test.action == AT_NEXT_LONG);
        yyjson_mut_obj_add_uint(doc, t, "seconds", at.phase_s);
        yyjson_mut_obj_add_uint(doc, t, "of", at.phase == AT_PHASE_SETTLING ? SETTLE_MAX_SECONDS
                                             : at.test.action == AT_NEXT_LONG ? at.cfg.limits.long_min * 60
                                                                              : at.cfg.limits.test_s);
        yyjson_mut_obj_add_float(doc, t, "errors", at.live_error);
        yyjson_mut_obj_add_float(doc, t, "ghs", at.live_rate);
    }
    if (at.phase == AT_PHASE_EASED) {
        add_setting(doc, root, "eased", at.eased.mhz, at.eased.mv);
        int64_t left = (at.eased_until_us - esp_timer_get_time()) / 1000000;
        yyjson_mut_obj_add_uint(doc, root, "easedSeconds", left > 0 ? left : 0);
    }

    /* Rows of numbers instead of named fields keep this small. The order is
     * the one the web page reads. */
    yyjson_mut_val *points = yyjson_mut_obj_add_arr(doc, root, "points");
    int failed = 0;
    for (int i = 0; i < at.cfg.count; i++) {
        const at_point_t *p = &s_points[i];
        at_stop_t why;
        at_verdict_t v = at_judge(p, &at.cfg.limits, &why);
        /* Settings with too many errors are no benchmarks. The tuner only remembers
         * them so that it does not test them again after a restart. */
        if (v == AT_UNSTABLE || v == AT_UNKNOWN) {
            failed++;
            continue;
        }
        yyjson_mut_val *r = yyjson_mut_arr_add_arr(doc, points);
        yyjson_mut_arr_add_uint(doc, r, p->mhz);
        yyjson_mut_arr_add_uint(doc, r, p->mv);
        yyjson_mut_arr_add_uint(doc, r, p->ghs);
        yyjson_mut_arr_add_real(doc, r, p->error_cpct / 100.0);
        yyjson_mut_arr_add_real(doc, r, p->power_cw / 100.0);
        yyjson_mut_arr_add_real(doc, r, p->temp_dc / 10.0);
        yyjson_mut_arr_add_real(doc, r, p->vr_dc / 10.0);
        yyjson_mut_arr_add_uint(doc, r, p->vin_mv);
        yyjson_mut_arr_add_uint(doc, r, p->fan);
        yyjson_mut_arr_add_uint(doc, r, p->seconds);
        yyjson_mut_arr_add_uint(doc, r, p->accepted);
        yyjson_mut_arr_add_uint(doc, r, p->rejected);
        yyjson_mut_arr_add_uint(doc, r, p->outcome);
        yyjson_mut_arr_add_uint(doc, r, p->level);
        yyjson_mut_arr_add_uint(doc, r, v);
        yyjson_mut_arr_add_uint(doc, r, why);
    }
    yyjson_mut_obj_add_uint(doc, root, "failed", failed);
    unlock();
}
