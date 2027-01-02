/* Mining on your own Bitcoin Core node, as a third protocol next to Stratum V1 and V2.
 * The node is set up like a pool: address, RPC port, payout address as the user and
 * "user:password" of the node as the password. See components/node_mining. */

#include "node_client.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "asic_stats.h"
#include "global_state.h"
#include "mining.h"
#include "stratum_driver.h"
#include "stratum_task.h"
#include "system.h"
#include "utils.h"

#define VERSION_MASK 0x1fffe000     // BIP 320
#define WORK_PRIORITY 6             // reading and hashing a block must not hold up the chip's results
#define RETRY_MS 3000

static const char *TAG = "node";

typedef struct {
    uint16_t pool_idx;
    node_session_t *session;
    bool got_work;
    uint8_t last_slot;
} node_client_t;

static node_client_t *s_clients[MAX_POOLS];
static GlobalState *s_global_state;
static TaskHandle_t s_submit_task;

static bool should_stop(void *ctx)
{
    (void)ctx;
    return stratum_reconnect_requested() || s_global_state->SYSTEM_MODULE.mining_paused ||
           s_global_state->SYSTEM_MODULE.hardware_fault;
}

static void write_log(void *ctx, char level, const char *text)
{
    (void)ctx;
    if (level == 'E') ESP_LOGE(TAG, "%s", text);
    else if (level == 'W') ESP_LOGW(TAG, "%s", text);
    else ESP_LOGI(TAG, "%s", text);
}

static void on_block_result(void *ctx, bool accepted, const char *reason)
{
    node_client_t *client = ctx;
    if (accepted) POOL_notify_accepted_share(s_global_state, client->pool_idx);
    else POOL_notify_rejected_share(s_global_state, client->pool_idx, reason);
}

/* A new job for the chips, in the same form as a Stratum V1 job. */
static void on_job(void *ctx, const node_job_t *job)
{
    node_client_t *client = ctx;
    GlobalState *gs = s_global_state;
    uint16_t pool_idx = client->pool_idx;
    PoolSession *session = &gs->SYSTEM_MODULE.pool_sessions[pool_idx];

    /* Not the slot the chips work from, and not the one they were just told about. */
    uint8_t slot = (uint8_t)((client->last_slot + 1U) % 3U);
    while (slot == session->active_job_slot_idx || slot == client->last_slot) slot = (uint8_t)((slot + 1U) % 3U);
    miner_job_t *m = POOL_get_job_slot(gs, pool_idx, slot);
    if (!m || job->prefix_len > MAX_COINBASE_PREFIX_LEN || job->branch_count > MAX_MERKLE_BRANCHES ||
        !miner_job_resize_coinbase_suffix(m, job->suffix_len)) {
        ESP_LOGE(TAG, "No room for the job");
        return;
    }

    m->type = JOB_TYPE_NODE;
    snprintf(m->job_id, sizeof(m->job_id), "%" PRIu32, job->id);
    m->version = job->version;
    memcpy(m->prev_hash, job->prev_hash, sizeof(m->prev_hash));
    m->ntime = job->ntime;
    m->nbits = job->nbits;
    m->clean_jobs = job->clean;
    nbits_to_target(job->nbits, m->pool_target);    // only a block counts
    m->version_mask = VERSION_MASK;
    memcpy(m->extranonce1, job->extranonce1, sizeof(job->extranonce1));
    m->extranonce1_len = sizeof(job->extranonce1);
    m->extranonce2_len = job->extranonce2_len;
    m->pool_id = (uint8_t)pool_idx;
    memcpy(m->merkle_path, job->branches, job->branch_count * 32);
    m->merkle_path_count = (uint8_t)job->branch_count;
    memcpy(m->coinbase_prefix, job->prefix, job->prefix_len);
    m->coinbase_prefix_len = (uint16_t)job->prefix_len;
    memcpy(m->coinbase_suffix, job->suffix, job->suffix_len);
    m->coinbase_suffix_len = (uint32_t)job->suffix_len;
    m->rx_time_us = 0;
    m->parse_time_us = 0;
    client->last_slot = slot;

    if (!client->got_work) {
        client->got_work = true;
        asic_stats_on_pool_connect();
    }
    POOL_set_connection_info(gs, pool_idx, "Your node");
    POOL_set_difficulty(gs, pool_idx, job->difficulty);
    POOL_notify_work_received(gs, pool_idx);
    if (stratum_check_primary_handover(gs, pool_idx)) {
        SYSTEM_notify_new_ntime(gs, job->ntime);
        if (gs->create_jobs_task_handle) {
            xTaskNotify(gs->create_jobs_task_handle, POOL_encode_job_notification(pool_idx, slot), eSetValueWithOverwrite);
        }
    }
}

/* Sends found blocks. They can take seconds, and a node that is away is asked again. */
static void submit_task(void *arg)
{
    (void)arg;
    TickType_t wait = portMAX_DELAY;
    while (1) {
        ulTaskNotifyTake(pdTRUE, wait);
        wait = portMAX_DELAY;
        for (int i = 0; i < MAX_POOLS; i++) {
            if (!s_clients[i]) continue;
            uint32_t ms = node_submit_blocks(s_clients[i]->session);
            if (ms != UINT32_MAX && (wait == portMAX_DELAY || pdMS_TO_TICKS(ms) < wait)) wait = pdMS_TO_TICKS(ms);
        }
    }
}

static node_client_t *get_client(uint16_t pool_idx)
{
    if (!s_submit_task &&
        xTaskCreateWithCaps(submit_task, "node_submit", 12288, NULL, 12, &s_submit_task, MALLOC_CAP_SPIRAM) != pdPASS) {
        s_submit_task = NULL;
        return NULL;
    }
    if (!s_clients[pool_idx]) {
        node_client_t *client = heap_caps_calloc(1, sizeof(*client), MALLOC_CAP_SPIRAM);
        if (!client) return NULL;
        client->pool_idx = pool_idx;
        const node_hooks_t hooks = {
            .ctx = client, .stop = should_stop, .job = on_job, .log = write_log, .block_result = on_block_result,
        };
        client->session = node_session_create(&hooks);
        s_clients[pool_idx] = client;
    }
    return s_clients[pool_idx];
}

static esp_err_t run(GlobalState *gs, uint16_t pool_idx, const stratum_connection_info_t *addr)
{
    if (!gs || pool_idx >= MAX_POOLS) return ESP_ERR_INVALID_ARG;
    s_global_state = gs;
    node_client_t *client = get_client(pool_idx);
    if (!client) return ESP_ERR_NO_MEM;
    client->got_work = false;

    /* Another node that stopped answering needs its megabytes no longer. */
    for (int i = 0; i < MAX_POOLS; i++) {
        node_status_t other;
        if (i != pool_idx && node_client_get_status((uint16_t)i, &other) && !other.running) node_session_release(s_clients[i]->session);
    }

    const PoolConfig *pool = &gs->SYSTEM_MODULE.pools[pool_idx];
    /* The settings can change while this runs, so it works on copies. */
    char *login = strdup(pool->pass ? pool->pass : ""), *payout = strdup(pool->user ? pool->user : "");
    node_config_t config = {.ip = addr->host_ip, .port = pool->port, .login = login, .payout = payout, .tag = "/Bitaxe/"};
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    memcpy(config.extranonce1, mac + 3, 3);
    config.extranonce1[3] = (uint8_t)pool_idx;

    bool stopped = false;
    if (login && payout) {
        ESP_LOGI(TAG, "Mining on your node at %s, port %u", addr->host_ip, pool->port);
        UBaseType_t priority = uxTaskPriorityGet(NULL);
        vTaskPrioritySet(NULL, WORK_PRIORITY);
        stopped = node_run(client->session, &config);
        vTaskPrioritySet(NULL, priority);
    }
    free(login);
    free(payout);
    if (stopped) {
        /* Paused or other settings: the templates are not needed any more. */
        node_session_release(client->session);
        return ESP_OK;
    }
    node_status_t status;
    node_get_status(client->session, &status);
    ESP_LOGE(TAG, "%s", status.error);
    stratum_set_pool_error(gs, pool_idx, status.error);
    if (!client->got_work && !should_stop(NULL)) {
        for (int ms = 0; ms < RETRY_MS && !should_stop(NULL); ms += 100) vTaskDelay(pdMS_TO_TICKS(100));
    }
    return ESP_FAIL;
}

static void close_connection(GlobalState *gs, uint16_t pool_idx)
{
    (void)gs;
    if (pool_idx < MAX_POOLS && s_clients[pool_idx]) node_session_release(s_clients[pool_idx]->session);
}

static void abort_connection(uint16_t pool_idx)
{
    (void)pool_idx;     // should_stop() is asked five times a second
}

static int submit_share(GlobalState *gs, const asic_job_t *job, uint32_t nonce, uint32_t rolled_version, uint64_t *sent_time_us)
{
    if (!gs || job->pool_id >= MAX_POOLS || !s_clients[job->pool_id]) return -1;
    switch (node_check_share(s_clients[job->pool_id]->session, job->job_id, job->extranonce2, job->ntime, nonce, rolled_version)) {
        case NODE_SHARE_BLOCK:
            xTaskNotifyGive(s_submit_task);
            POOL_notify_submitted_share(gs, job->pool_id);
            if (sent_time_us) *sent_time_us = esp_timer_get_time();
            return 1;
        case NODE_SHARE_NO_BLOCK:
            return 0;
        default:
            ESP_LOGW(TAG, "Result for old job %s, the block is already found", job->job_id);
            return -1;
    }
}

bool node_client_get_status(uint16_t pool_idx, node_status_t *out)
{
    if (pool_idx >= MAX_POOLS || !s_clients[pool_idx]) return false;
    node_get_status(s_clients[pool_idx]->session, out);
    return true;
}

const stratum_driver_t g_node_driver = {
    .protocol = STRATUM_PROTOCOL_NODE,
    .name = "node",
    .run = run,
    .close_connection = close_connection,
    .abort_connection = abort_connection,
    .submit_share = submit_share,
};
