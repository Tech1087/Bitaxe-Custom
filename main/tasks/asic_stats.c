#include "asic_stats.h"

#include <string.h>

#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "global_state.h"
#include "pool.h"

#define RECENT_HASHES 64
#define GH_PER_DIFF1 4.294967296

static EXT_RAM_BSS_ATTR asic_stats_t s_stats;
static uint64_t s_recent[RECENT_HASHES];
static uint8_t s_recent_next;
static SemaphoreHandle_t s_lock;

static bool lock(void)
{
    return s_lock && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE;
}

static void unlock(void)
{
    xSemaphoreGive(s_lock);
}

void asic_stats_init(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    asic_stats_reset();
}

void asic_stats_reset(void)
{
    if (!lock()) return;
    int64_t last_work = s_stats.last_work_us;
    memset(&s_stats, 0, sizeof(s_stats));
    s_stats.last_work_us = last_work;
    s_stats.started_us = esp_timer_get_time();
    unlock();
}

static vr_mode_stats_t *mode_stats(GlobalState *gs)
{
    uint16_t mode = gs->VR.mode;
    return &s_stats.vr[mode < VR_MODE_COUNT ? mode : VR_MODE_AUTO];
}

bool asic_stats_on_nonce(GlobalState *gs, uint16_t core, uint8_t small_core, const uint8_t hash[32],
                         double difficulty)
{
    if (!lock()) return false;

    /* The hash is little-endian: difficulty shows as zeros at the end, so the
     * first 8 bytes stay random and identify the result. */
    uint64_t id;
    memcpy(&id, hash, sizeof(id));
    bool duplicate = false;
    for (int i = 0; i < RECENT_HASHES; i++) {
        if (s_recent[i] == id) {
            duplicate = true;
            break;
        }
    }

    vr_mode_stats_t *vr = mode_stats(gs);
    double ticket = (double)(1UL << gs->SYSTEM_MODULE.current_difficulty_power);
    s_stats.nonces++;
    s_stats.last_nonce_us = esp_timer_get_time();
    vr->nonces++;

    if (duplicate) {
        s_stats.duplicate_nonces++;
        vr->duplicates++;
    } else {
        s_recent[s_recent_next] = id;
        s_recent_next = (uint8_t)((s_recent_next + 1) % RECENT_HASHES);
        /* 0.1% margin for rounding in the difficulty value */
        if (difficulty * 1.001 < ticket) {
            s_stats.bad_nonces++;
        } else {
            /* Each result stands for `ticket` difficulty-1 units of work. */
            vr->verified_gh += ticket * GH_PER_DIFF1;
            if (core < ASIC_STATS_CORES) s_stats.cores[core]++;
            if (small_core < ASIC_STATS_SMALL_CORES) s_stats.small_cores[small_core]++;
        }
    }

    unlock();
    return duplicate;
}

void asic_stats_on_sample(GlobalState *gs, float hashrate, float error_hashrate, float seconds)
{
    if (!(hashrate > 0.0f) || !(seconds > 0.0f) || seconds > 10.0f) return;

    PoolSession *session = POOL_get_active_session(gs);
    double pool_diff = session ? session->pool_difficulty : 0.0;

    if (!lock()) return;
    vr_mode_stats_t *vr = mode_stats(gs);
    double gh = (double)hashrate * seconds;
    vr->seconds += seconds;
    vr->counted_gh += gh;
    vr->error_gh += (double)error_hashrate * seconds;
    if (pool_diff > 0.0) s_stats.expected_shares += gh / (pool_diff * GH_PER_DIFF1);
    unlock();
}

void asic_stats_on_duplicate_share_blocked(void)
{
    if (!lock()) return;
    s_stats.duplicate_shares_blocked++;
    unlock();
}

void asic_stats_on_share_result(bool accepted, bool stale)
{
    if (!lock()) return;
    if (accepted) s_stats.shares_accepted++;
    else s_stats.shares_rejected++;
    if (!accepted && stale) s_stats.shares_stale++;
    unlock();
}

void asic_stats_on_pool_connect(void)
{
    if (!lock()) return;
    s_stats.pool_connects++;
    unlock();
}

void asic_stats_on_work(void)
{
    if (!lock()) return;
    s_stats.last_work_us = esp_timer_get_time();
    unlock();
}

void asic_stats_get(asic_stats_t *out)
{
    if (!lock()) {
        memset(out, 0, sizeof(*out));
        return;
    }
    memcpy(out, &s_stats, sizeof(*out));
    unlock();
}

int64_t asic_stats_last_nonce_us(void)
{
    if (!lock()) return 0;
    int64_t t = s_stats.last_nonce_us;
    unlock();
    return t;
}
