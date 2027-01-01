#include "net_ping.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "global_state.h"
#include "lwip/icmp.h"
#include "lwip/icmp6.h"
#include "lwip/inet_chksum.h"
#include "lwip/ip.h"
#include "lwip/ip6.h"
#include "lwip/sockets.h"

/* ESP-IDF's own ping reports whole milliseconds and starts a task per target.
 * This one uses a single task and the microsecond timer. */

static const char *TAG = "net_ping";

#define PING_PAYLOAD 32
#define PING_TIMEOUT_MS 1000
#define ROUTER_PERIOD_MS 5000
#define SERVER_PERIOD_MS 10000
#define LOSS_WINDOW 60
#define STRATUM_WINDOW 64

typedef struct {
    net_ping_stats_t stats;
    uint64_t history;   /* 1 bit per ping, newest in bit 0, 1 = answered */
    uint8_t history_len;
    int64_t due_us;
} target_t;

static target_t s_router;
static target_t s_server;
static net_ping_stratum_t s_stratum;
static float s_stratum_ring[STRATUM_WINDOW];
static uint8_t s_stratum_next;
static SemaphoreHandle_t s_lock;
static uint16_t s_seq;

static bool lock(void)
{
    return s_lock && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE;
}

static void unlock(void)
{
    xSemaphoreGive(s_lock);
}

static void clear_target(target_t *t, const char *address)
{
    memset(&t->stats, 0, sizeof(t->stats));
    t->stats.last_ms = -1.0f;
    strlcpy(t->stats.address, address, sizeof(t->stats.address));
    t->history = 0;
    t->history_len = 0;
}

static void record(target_t *t, float ms)
{
    if (!lock()) return;
    net_ping_stats_t *s = &t->stats;
    bool ok = ms >= 0.0f;

    t->history = (t->history << 1) | (ok ? 1u : 0u);
    if (t->history_len < LOSS_WINDOW) t->history_len++;
    uint64_t mask = (1ULL << t->history_len) - 1;
    int answered = __builtin_popcountll(t->history & mask);
    s->loss_percent = 100.0f * (float)(t->history_len - answered) / (float)t->history_len;

    s->sent++;
    if (ok) {
        if (s->answered == 0) {
            s->avg_ms = s->min_ms = s->max_ms = ms;
        } else {
            if (s->last_ms >= 0.0f) s->jitter_ms += (fabsf(ms - s->last_ms) - s->jitter_ms) / 16.0f;
            s->avg_ms += (ms - s->avg_ms) / 16.0f;
            if (ms < s->min_ms) s->min_ms = ms;
            if (ms > s->max_ms) s->max_ms = ms;
        }
        s->answered++;
    }
    s->last_ms = ms;
    unlock();
}

/* One echo request. Returns the round trip in ms, or -1 without an answer. */
static float ping_once(const char *address)
{
    struct sockaddr_storage to = {0};
    bool v6 = strchr(address, ':') != NULL;
    if (v6) {
        struct sockaddr_in6 *a = (struct sockaddr_in6 *)&to;
        a->sin6_family = AF_INET6;
        if (inet_pton(AF_INET6, address, &a->sin6_addr) != 1) return -1.0f;
    } else {
        struct sockaddr_in *a = (struct sockaddr_in *)&to;
        a->sin_family = AF_INET;
        if (inet_pton(AF_INET, address, &a->sin_addr) != 1) return -1.0f;
    }

    int sock = socket(v6 ? AF_INET6 : AF_INET, SOCK_RAW, v6 ? IPPROTO_ICMPV6 : IPPROTO_ICMP);
    if (sock < 0) return -1.0f;

    /* Same Wi-Fi priority as the mining traffic, so the figures are comparable. */
    int tos = 0xB8;
    setsockopt(sock, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));

    uint8_t packet[sizeof(struct icmp_echo_hdr) + PING_PAYLOAD];
    memset(packet, 0xA5, sizeof(packet));
    struct icmp_echo_hdr *echo = (struct icmp_echo_hdr *)packet;
    uint16_t id = htons(0xB17A);
    uint16_t seq = htons(++s_seq);
    echo->type = v6 ? ICMP6_TYPE_EREQ : ICMP_ECHO;
    echo->code = 0;
    echo->chksum = 0;
    echo->id = id;
    echo->seqno = seq;
    if (!v6) echo->chksum = inet_chksum(packet, sizeof(packet)); /* lwIP fills it in for ICMPv6 */

    float result = -1.0f;
    int64_t start = esp_timer_get_time();
    if (sendto(sock, packet, sizeof(packet), 0, (struct sockaddr *)&to,
               v6 ? sizeof(struct sockaddr_in6) : sizeof(struct sockaddr_in)) == (ssize_t)sizeof(packet)) {
        int64_t left_us;
        while ((left_us = start + PING_TIMEOUT_MS * 1000LL - esp_timer_get_time()) > 0) {
            struct timeval tv = {.tv_sec = left_us / 1000000, .tv_usec = left_us % 1000000};
            if (tv.tv_sec == 0 && tv.tv_usec < 1000) tv.tv_usec = 1000; /* 0 would wait forever */
            setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

            uint8_t reply[128];
            int len = recv(sock, reply, sizeof(reply), 0);
            int64_t now = esp_timer_get_time();
            if (len <= 0) break;

            int header = v6 ? (int)sizeof(struct ip6_hdr) : IPH_HL_BYTES((struct ip_hdr *)reply);
            if (len < header + (int)sizeof(struct icmp_echo_hdr)) continue;
            const struct icmp_echo_hdr *r = (const struct icmp_echo_hdr *)(reply + header);
            if (r->type == (v6 ? ICMP6_TYPE_EREP : ICMP_ER) && r->id == id && r->seqno == seq) {
                result = (float)(now - start) / 1000.0f;
                break;
            }
        }
    }
    close(sock);
    return result;
}

static void run_target(target_t *t, const char *address, int period_ms)
{
    int64_t now = esp_timer_get_time();
    if (strcmp(address, t->stats.address) != 0) {
        if (lock()) {
            clear_target(t, address);
            unlock();
        }
        t->due_us = now;
    }
    if (address[0] == '\0' || now < t->due_us) return;
    t->due_us = now + period_ms * 1000LL;
    record(t, ping_once(address));
}

static void get_router_address(char *out, size_t size)
{
    out[0] = '\0';
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info;
    if (netif && esp_netif_get_ip_info(netif, &info) == ESP_OK && info.gw.addr != 0) {
        snprintf(out, size, IPSTR, IP2STR(&info.gw));
    }
}

void net_ping_task(void *pvParameters)
{
    GlobalState *gs = (GlobalState *)pvParameters;
    ESP_LOGI(TAG, "Starting");
    s_router.stats.last_ms = -1.0f;
    s_server.stats.last_ms = -1.0f;

    while (1) {
        SystemModule *sys = &gs->SYSTEM_MODULE;
        if (sys->is_connected && !sys->is_firmware_update) {
            char address[48];
            get_router_address(address, sizeof(address));
            run_target(&s_router, address, ROUTER_PERIOD_MS);

            strlcpy(address, sys->active_pool_ip, sizeof(address));
            run_target(&s_server, address, SERVER_PERIOD_MS);
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

void net_ping_stratum_sample(float ms)
{
    if (!(ms > 0.0f) || !lock()) return;
    s_stratum_ring[s_stratum_next] = ms;
    s_stratum_next = (uint8_t)((s_stratum_next + 1) % STRATUM_WINDOW);
    s_stratum.last_ms = ms;
    if (s_stratum.count == 0 || ms < s_stratum.min_ms) s_stratum.min_ms = ms;
    if (s_stratum.count == 0 || ms > s_stratum.max_ms) s_stratum.max_ms = ms;
    s_stratum.count++;
    unlock();
}

static int compare_float(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

void net_ping_get(net_ping_stats_t *router, net_ping_stats_t *server, net_ping_stratum_t *stratum)
{
    float ring[STRATUM_WINDOW];
    int n = 0;
    memset(router, 0, sizeof(*router));
    memset(server, 0, sizeof(*server));
    memset(stratum, 0, sizeof(*stratum));
    if (!lock()) return;
    *router = s_router.stats;
    *server = s_server.stats;
    *stratum = s_stratum;
    n = s_stratum.count < STRATUM_WINDOW ? (int)s_stratum.count : STRATUM_WINDOW;
    memcpy(ring, s_stratum_ring, sizeof(float) * n);
    unlock();

    if (n > 0) {
        float sum = 0.0f;
        for (int i = 0; i < n; i++) sum += ring[i];
        qsort(ring, n, sizeof(float), compare_float);
        stratum->avg_ms = sum / n;
        stratum->p95_ms = ring[(n * 95 + 99) / 100 - 1];
    }
}

void net_ping_reset(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (!lock()) return;
    char address[48];
    strlcpy(address, s_router.stats.address, sizeof(address));
    clear_target(&s_router, address);
    strlcpy(address, s_server.stats.address, sizeof(address));
    clear_target(&s_server, address);
    memset(&s_stratum, 0, sizeof(s_stratum));
    s_stratum_next = 0;
    unlock();
}
