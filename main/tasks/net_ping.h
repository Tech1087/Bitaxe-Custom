#ifndef NET_PING_H_
#define NET_PING_H_

#include <stdbool.h>
#include <stdint.h>

typedef struct GlobalState GlobalState;

typedef struct {
    char address[48];
    float last_ms;      /* -1 = last one got no answer */
    float avg_ms;
    float min_ms;
    float max_ms;
    float jitter_ms;    /* average change from one answer to the next */
    float loss_percent; /* over the last 60 */
    uint32_t sent;
    uint32_t answered;
} net_ping_stats_t;

typedef struct {
    float last_ms;
    float avg_ms;       /* over the last 64 answers */
    float p95_ms;
    float min_ms;
    float max_ms;
    uint32_t count;
} net_ping_stratum_t;

/* Pings the router every 5 s and the active pool's server every 10 s. */
void net_ping_task(void *pvParameters);

/* Records the time from sending a share to the pool's answer. */
void net_ping_stratum_sample(float ms);

void net_ping_get(net_ping_stats_t *router, net_ping_stats_t *server, net_ping_stratum_t *stratum);
void net_ping_reset(void);

#endif /* NET_PING_H_ */
