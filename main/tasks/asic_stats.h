#ifndef ASIC_STATS_H_
#define ASIC_STATS_H_

#include <stdbool.h>
#include <stdint.h>
#include "vr_frequency.h"

typedef struct GlobalState GlobalState;

#define ASIC_STATS_CORES 128
#define ASIC_STATS_SMALL_CORES 16

/* Totals collected while one version-rolling mode was active. */
typedef struct {
    double seconds;
    double counted_gh;      /* from the chip's hash counters */
    double error_gh;        /* from the chip's error counter */
    double verified_gh;     /* proven by nonces whose hash was checked here */
    uint32_t nonces;
    uint32_t duplicates;
} vr_mode_stats_t;

typedef struct {
    uint32_t cores[ASIC_STATS_CORES];
    uint32_t small_cores[ASIC_STATS_SMALL_CORES];
    vr_mode_stats_t vr[VR_MODE_COUNT];
    double expected_shares;     /* accepted shares the hashrate should have produced */
    uint64_t nonces;            /* results from the chip */
    uint32_t bad_nonces;        /* results whose hash missed the chip's own target */
    uint32_t duplicate_nonces;
    uint32_t duplicate_shares_blocked;
    uint32_t shares_accepted;   /* since start, across reconnects */
    uint32_t shares_rejected;
    uint32_t shares_stale;      /* rejected only because a new block came first */
    uint32_t pool_connects;
    int64_t last_nonce_us;
    int64_t last_work_us;
    int64_t started_us;
} asic_stats_t;

void asic_stats_init(void);
void asic_stats_reset(void);

/* Records one checked result. Returns true if the same hash was seen recently. */
bool asic_stats_on_nonce(GlobalState *gs, uint16_t core, uint8_t small_core, const uint8_t hash[32],
                         double difficulty);
/* Called about once a second with the present counter readings, in GH/s. */
void asic_stats_on_sample(GlobalState *gs, float hashrate, float error_hashrate, float seconds);
void asic_stats_on_duplicate_share_blocked(void);
void asic_stats_on_share_result(bool accepted, bool stale);
void asic_stats_on_pool_connect(void);
void asic_stats_on_work(void);

/* Consistent copy for the API. */
void asic_stats_get(asic_stats_t *out);
int64_t asic_stats_last_nonce_us(void);

#endif /* ASIC_STATS_H_ */
