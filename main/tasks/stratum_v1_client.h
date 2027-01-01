#ifndef STRATUM_V1_CLIENT_H_
#define STRATUM_V1_CLIENT_H_

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>
#include "asic_job.h"
#include "stratum_socket.h"

typedef struct GlobalState GlobalState;

// Run the Stratum V1 client loop for pool_idx until disconnect, ASIC pause, or reconnect requested.
esp_err_t stratum_v1_run(GlobalState *GLOBAL_STATE, uint16_t pool_idx, const stratum_connection_info_t *addr);

void stratum_v1_close_connection(GlobalState *GLOBAL_STATE, uint16_t pool_idx);

// Abort active Stratum V1 socket connection immediately
void stratum_v1_abort_connection(uint16_t pool_idx);

// Drop the remembered session and any unsent shares for a pool, after its settings changed.
void stratum_v1_forget_session(uint16_t pool_idx);

// Totals over all pools, for the status API.
typedef struct {
    uint32_t held;          // shares kept because the connection was down
    uint32_t replayed;      // of those, sent again after the reconnect
    uint32_t discarded;     // no longer valid when the connection came back
    uint32_t resumed;       // reconnects where the pool resumed the session
} stratum_v1_recovery_stats_t;
void stratum_v1_get_recovery_stats(stratum_v1_recovery_stats_t *out);

// Submit a solved ASIC share to the active Stratum V1 pool connection
int stratum_v1_submit_share(GlobalState *GLOBAL_STATE, const asic_job_t *active_job, uint32_t nonce, uint32_t rolled_version, uint64_t *sent_time_us);

struct stratum_driver;
extern const struct stratum_driver g_stratum_v1_driver;

#endif // STRATUM_V1_CLIENT_H_
