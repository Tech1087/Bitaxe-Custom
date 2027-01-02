#include "system_api_extra.h"

#include <stdio.h>
#include <string.h>

#include "asic.h"
#include "asic_stats.h"
#include "autotune.h"
#include "connect.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "global_state.h"
#include "log_buffer.h"
#include "net_ping.h"
#include "stratum_v1_client.h"
#include "node_client.h"
#include "yyjson_utils.h"

/* Everything the interface shows beyond the standard AxeOS fields. */

static void add_version_rolling(yyjson_mut_doc *doc, yyjson_mut_val *root, GlobalState *g, const asic_stats_t *stats)
{
    const vr_state_t *vr = &g->VR;
    const AsicConfig *asic = &g->DEVICE_CONFIG.family.asic;
    yyjson_mut_val *obj = yyjson_mut_obj_add_obj(doc, root, "versionRolling");

    yyjson_mut_obj_add_uint(doc, obj, "mode", vr->mode);
    yyjson_mut_obj_add_uint(doc, obj, "baseHz", vr->base_hz);
    yyjson_mut_obj_add_float(doc, obj, "referenceMHz", vr->reference_mhz);
    yyjson_mut_obj_add_uint(doc, obj, "register", vr->active_reg);
    yyjson_mut_obj_add_float(doc, obj, "activeHz", (float)vr_reg_to_hz(vr->active_reg));
    yyjson_mut_obj_add_float(doc, obj, "slowestHz", (float)vr_reg_to_hz(vr->full_sweep_reg));
    yyjson_mut_obj_add_float(doc, obj, "msPerVersion", (float)vr->active_reg / VR_TICKS_PER_MS);
    yyjson_mut_obj_add_float(doc, obj, "jobSeconds", ASIC_get_asic_job_frequency_ms(g, asic->hw_version_mask) / 1000.0f);
    yyjson_mut_obj_add_bool(doc, obj, "limited", vr->limited);
    yyjson_mut_obj_add_bool(doc, obj, "comparing", vr->compare);

    yyjson_mut_val *results = yyjson_mut_obj_add_arr(doc, obj, "results");
    for (int i = 0; i < VR_MODE_COUNT; i++) {
        const vr_mode_stats_t *m = &stats->vr[i];
        yyjson_mut_val *r = yyjson_mut_arr_add_obj(doc, results);
        yyjson_mut_obj_add_uint(doc, r, "seconds", (uint64_t)m->seconds);
        yyjson_mut_obj_add_float(doc, r, "counted", m->seconds > 0 ? (float)(m->counted_gh / m->seconds) : 0.0f);
        yyjson_mut_obj_add_float(doc, r, "verified", m->seconds > 0 ? (float)(m->verified_gh / m->seconds) : 0.0f);
        yyjson_mut_obj_add_float(doc, r, "errorPercent", m->counted_gh > 0 ? (float)(100.0 * m->error_gh / m->counted_gh) : 0.0f);
        yyjson_mut_obj_add_uint(doc, r, "nonces", m->nonces);
        yyjson_mut_obj_add_uint(doc, r, "duplicates", m->duplicates);
    }
}

static void add_ping(yyjson_mut_doc *doc, yyjson_mut_val *parent, const char *name, const net_ping_stats_t *p)
{
    yyjson_mut_val *obj = yyjson_mut_obj_add_obj(doc, parent, name);
    yyjson_mut_obj_add_strcpy(doc, obj, "address", p->address);
    yyjson_mut_obj_add_float(doc, obj, "last", p->last_ms);
    yyjson_mut_obj_add_float(doc, obj, "avg", p->avg_ms);
    yyjson_mut_obj_add_float(doc, obj, "min", p->min_ms);
    yyjson_mut_obj_add_float(doc, obj, "max", p->max_ms);
    yyjson_mut_obj_add_float(doc, obj, "jitter", p->jitter_ms);
    yyjson_mut_obj_add_float(doc, obj, "loss", p->loss_percent);
    yyjson_mut_obj_add_uint(doc, obj, "sent", p->sent);
    yyjson_mut_obj_add_uint(doc, obj, "answered", p->answered);
}

static void add_network(yyjson_mut_doc *doc, yyjson_mut_val *root, GlobalState *g)
{
    net_ping_stats_t router, server;
    net_ping_stratum_t stratum;
    net_ping_get(&router, &server, &stratum);

    yyjson_mut_val *ping = yyjson_mut_obj_add_obj(doc, root, "ping");
    add_ping(doc, ping, "router", &router);
    add_ping(doc, ping, "server", &server);
    yyjson_mut_val *s = yyjson_mut_obj_add_obj(doc, ping, "stratum");
    yyjson_mut_obj_add_float(doc, s, "last", stratum.last_ms);
    yyjson_mut_obj_add_float(doc, s, "avg", stratum.avg_ms);
    yyjson_mut_obj_add_float(doc, s, "p95", stratum.p95_ms);
    yyjson_mut_obj_add_float(doc, s, "min", stratum.min_ms);
    yyjson_mut_obj_add_float(doc, s, "max", stratum.max_ms);
    yyjson_mut_obj_add_uint(doc, s, "count", stratum.count);

    const WifiStats *w = &g->SYSTEM_MODULE.wifi_stats;
    yyjson_mut_val *wifi = yyjson_mut_obj_add_obj(doc, root, "wifi");
    wifi_link_info_t link;
    if (wifi_get_link_info(&link)) {
        char bssid[18];
        snprintf(bssid, sizeof(bssid), "%02X:%02X:%02X:%02X:%02X:%02X", link.bssid[0], link.bssid[1], link.bssid[2],
                 link.bssid[3], link.bssid[4], link.bssid[5]);
        yyjson_mut_obj_add_strcpy(doc, wifi, "bssid", bssid);
        yyjson_mut_obj_add_uint(doc, wifi, "channel", link.channel);
        yyjson_mut_obj_add_str(doc, wifi, "phy", link.phy);
        yyjson_mut_obj_add_int(doc, wifi, "authmode", link.authmode);
    }
    yyjson_mut_obj_add_uint(doc, wifi, "drops", w->drops);
    yyjson_mut_obj_add_int(doc, wifi, "lastDropReason", w->last_drop_reason);
    yyjson_mut_obj_add_uint(doc, wifi, "lastOutageMs", w->last_outage_ms);
    yyjson_mut_obj_add_uint(doc, wifi, "longestOutageMs", w->longest_outage_ms);
}

static void add_asic_stats(yyjson_mut_doc *doc, yyjson_mut_val *root, const asic_stats_t *stats)
{
    int64_t now = esp_timer_get_time();
    stratum_v1_recovery_stats_t recovery;
    stratum_v1_get_recovery_stats(&recovery);

    yyjson_mut_val *obj = yyjson_mut_obj_add_obj(doc, root, "asicStats");
    yyjson_mut_obj_add_uint(doc, obj, "seconds", (uint64_t)((now - stats->started_us) / 1000000));
    yyjson_mut_obj_add_uint(doc, obj, "nonces", stats->nonces);
    yyjson_mut_obj_add_uint(doc, obj, "badNonces", stats->bad_nonces);
    yyjson_mut_obj_add_uint(doc, obj, "duplicateNonces", stats->duplicate_nonces);
    yyjson_mut_obj_add_uint(doc, obj, "duplicateSharesBlocked", stats->duplicate_shares_blocked);
    yyjson_mut_obj_add_float(doc, obj, "expectedShares", (float)stats->expected_shares);
    yyjson_mut_obj_add_uint(doc, obj, "sharesAccepted", stats->shares_accepted);
    yyjson_mut_obj_add_uint(doc, obj, "sharesRejected", stats->shares_rejected);
    yyjson_mut_obj_add_uint(doc, obj, "poolConnects", stats->pool_connects);
    yyjson_mut_obj_add_uint(doc, obj, "sharesHeld", recovery.held);
    yyjson_mut_obj_add_uint(doc, obj, "sharesReplayed", recovery.replayed);
    yyjson_mut_obj_add_uint(doc, obj, "sharesDiscarded", recovery.discarded);
    yyjson_mut_obj_add_uint(doc, obj, "sessionsResumed", recovery.resumed);
    yyjson_mut_obj_add_float(doc, obj, "lastNonceAge", stats->last_nonce_us ? (now - stats->last_nonce_us) / 1e6f : -1.0f);
    yyjson_mut_obj_add_float(doc, obj, "lastWorkAge", stats->last_work_us ? (now - stats->last_work_us) / 1e6f : -1.0f);

    int active = 0;
    for (int i = 0; i < ASIC_STATS_CORES; i++) {
        if (stats->cores[i] > 0) active++;
    }
    yyjson_mut_obj_add_uint(doc, obj, "coresSeen", active);
}

/* Only while the pool in use is your own node. */
static void add_node(yyjson_mut_doc *doc, yyjson_mut_val *root, const GlobalState *g)
{
    const SystemModule *m = &g->SYSTEM_MODULE;
    uint16_t idx = m->is_using_fallback ? m->secondary_pool_index : m->primary_pool_index;
    node_status_t s;
    if (idx >= MAX_POOLS || m->pools[idx].protocol != STRATUM_PROTOCOL_NODE || !node_client_get_status(idx, &s)) return;
    yyjson_mut_val *obj = yyjson_mut_obj_add_obj(doc, root, "node");
    yyjson_mut_obj_add_bool(doc, obj, "running", s.running);
    yyjson_mut_obj_add_bool(doc, obj, "longPoll", s.long_poll);
    yyjson_mut_obj_add_bool(doc, obj, "emptyJob", s.empty_job);
    yyjson_mut_obj_add_uint(doc, obj, "height", s.height);
    yyjson_mut_obj_add_uint(doc, obj, "transactions", s.transactions);
    yyjson_mut_obj_add_uint(doc, obj, "sizeKb", s.size_kb);
    yyjson_mut_obj_add_uint(doc, obj, "fees", s.fees);
    yyjson_mut_obj_add_uint(doc, obj, "reward", s.reward);
    yyjson_mut_obj_add_uint(doc, obj, "readMs", s.read_ms);
    yyjson_mut_obj_add_uint(doc, obj, "age", s.template_ms ? (uint64_t)(node_now_ms() - s.template_ms) / 1000 : 0);
    yyjson_mut_obj_add_uint(doc, obj, "blocksFound", s.blocks_found);
    yyjson_mut_obj_add_uint(doc, obj, "blocksAccepted", s.blocks_accepted);
    yyjson_mut_obj_add_uint(doc, obj, "blocksWaiting", s.blocks_waiting);
    yyjson_mut_obj_add_strcpy(doc, obj, "lastBlock", s.last_block);
    yyjson_mut_obj_add_strcpy(doc, obj, "lastResult", s.last_result);
    yyjson_mut_obj_add_strcpy(doc, obj, "error", s.error);
}

void system_api_add_extra(yyjson_mut_doc *doc, yyjson_mut_val *root, GlobalState *g)
{
    if (!doc || !root || !g) return;
    /* About 1 KB, too much for the small task stacks that build this document. */
    asic_stats_t *stats = heap_caps_malloc(sizeof(asic_stats_t), MALLOC_CAP_SPIRAM);
    if (!stats) return;
    asic_stats_get(stats);
    add_node(doc, root, g);

    const AsicConfig *asic = &g->DEVICE_CONFIG.family.asic;
    yyjson_mut_obj_add_uint(doc, root, "asicCount", g->DEVICE_CONFIG.family.asic_count);
    yyjson_mut_obj_add_uint(doc, root, "coreCount", asic->core_count);
    yyjson_mut_obj_add_uint(doc, root, "defaultFrequency", asic->default_frequency_mhz);
    yyjson_mut_obj_add_uint(doc, root, "defaultCoreVoltage", asic->default_voltage_mv);
    yyjson_mut_obj_add_str(doc, root, "deviceModel", g->DEVICE_CONFIG.family.name);

    add_version_rolling(doc, root, g, stats);
    add_network(doc, root, g);
    add_asic_stats(doc, root, stats);
    autotune_add_summary(doc, root);
    free(stats);
}

void system_api_add_cores(yyjson_mut_doc *doc, yyjson_mut_val *root)
{
    asic_stats_t *stats = heap_caps_malloc(sizeof(asic_stats_t), MALLOC_CAP_SPIRAM);
    if (!stats) return;
    asic_stats_get(stats);
    yyjson_mut_obj_add_uint(doc, root, "seconds", (uint64_t)((esp_timer_get_time() - stats->started_us) / 1000000));
    yyjson_mut_val *cores = yyjson_mut_obj_add_arr(doc, root, "cores");
    for (int i = 0; i < ASIC_STATS_CORES; i++) yyjson_mut_arr_add_uint(doc, cores, stats->cores[i]);
    yyjson_mut_val *small = yyjson_mut_obj_add_arr(doc, root, "smallCores");
    for (int i = 0; i < ASIC_STATS_SMALL_CORES; i++) yyjson_mut_arr_add_uint(doc, small, stats->small_cores[i]);
    free(stats);
}
