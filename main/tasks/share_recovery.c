#include "share_recovery.h"

#include <string.h>

void sr_on_sent(share_recovery_t *sr, const sr_share_t *share)
{
    if (!sr || !share || share->uid <= 0) return;
    /* Overwrites the oldest entry. 32 unanswered shares means the pool has
     * stopped answering, and the newest ones are worth more. */
    sr->sent[sr->sent_next] = *share;
    sr->sent_next = (uint8_t)((sr->sent_next + 1) % SR_SENT_SLOTS);
}

bool sr_on_answer(share_recovery_t *sr, int uid)
{
    if (!sr || uid <= 0) return false;
    for (int i = 0; i < SR_SENT_SLOTS; i++) {
        if (sr->sent[i].uid == uid) {
            bool replayed = sr->sent[i].replayed;
            memset(&sr->sent[i], 0, sizeof(sr->sent[i]));
            return replayed;
        }
    }
    return false;
}

bool sr_hold(share_recovery_t *sr, const sr_share_t *share)
{
    if (!sr || !share || !sr->have_session) return false;
    for (int i = 0; i < sr->held_count; i++) {
        const sr_share_t *h = &sr->held[i];
        if (h->nonce == share->nonce && h->version_bits == share->version_bits &&
            strcmp(h->job_id, share->job_id) == 0 && strcmp(h->extranonce2, share->extranonce2) == 0) {
            return true;
        }
    }
    if (sr->held_count == SR_HELD_SLOTS) {
        /* Give up the share with the lowest difficulty. A block must never be
         * pushed out by ordinary shares. */
        int lowest = 0;
        for (int i = 1; i < SR_HELD_SLOTS; i++) {
            if (sr->held[i].difficulty < sr->held[lowest].difficulty) lowest = i;
        }
        sr->total_discarded++;
        if (share->difficulty <= sr->held[lowest].difficulty) return false;
        memmove(&sr->held[lowest], &sr->held[lowest + 1], sizeof(sr->held[0]) * (SR_HELD_SLOTS - 1 - lowest));
        sr->held_count--;
    }
    sr->held[sr->held_count] = *share;
    sr->held[sr->held_count].uid = 0;
    sr->held_count++;
    sr->total_held++;
    return true;
}

void sr_on_close(share_recovery_t *sr, int64_t now_us)
{
    if (!sr) return;
    for (int n = 0; n < SR_SENT_SLOTS; n++) {
        sr_share_t *s = &sr->sent[(sr->sent_next + n) % SR_SENT_SLOTS]; /* oldest first */
        /* A share that was already replayed once is not tried a third time. */
        if (s->uid > 0 && !s->replayed) sr_hold(sr, s);
    }
    memset(sr->sent, 0, sizeof(sr->sent));
    sr->sent_next = 0;
    sr->resumed = false;
    if (sr->closed_us == 0) sr->closed_us = now_us;
}

const char *sr_resume_id(const share_recovery_t *sr, int64_t now_us)
{
    if (!sr || !sr->have_session || sr->session_id[0] == '\0' || sr->closed_us == 0) return NULL;
    if (now_us - sr->closed_us > SR_SESSION_MAX_AGE_US) return NULL;
    return sr->session_id;
}

static void discard_held(share_recovery_t *sr)
{
    sr->total_discarded += sr->held_count;
    sr->held_count = 0;
}

bool sr_on_subscribed(share_recovery_t *sr, const char *session_id, const uint8_t *extranonce1,
                      uint8_t extranonce1_len, uint8_t extranonce2_len)
{
    if (!sr || (extranonce1_len > 0 && !extranonce1) || extranonce1_len > sizeof(sr->extranonce1)) return false;

    bool same = sr->have_session && sr->closed_us != 0 && extranonce1_len > 0 &&
                extranonce1_len == sr->extranonce1_len && extranonce2_len == sr->extranonce2_len &&
                memcmp(extranonce1, sr->extranonce1, extranonce1_len) == 0;
    if (same) {
        sr->sessions_resumed++;
    } else {
        discard_held(sr);
        sr->have_prev_hash = false;
    }

    memset(sr->session_id, 0, sizeof(sr->session_id));
    if (session_id) strncpy(sr->session_id, session_id, sizeof(sr->session_id) - 1);
    if (extranonce1_len > 0) memcpy(sr->extranonce1, extranonce1, extranonce1_len);
    sr->extranonce1_len = extranonce1_len;
    sr->extranonce2_len = extranonce2_len;
    sr->have_session = extranonce1_len > 0;
    sr->resumed = same;
    sr->closed_us = 0;
    return same;
}

void sr_on_extranonce(share_recovery_t *sr, const uint8_t *extranonce1, uint8_t extranonce1_len,
                      uint8_t extranonce2_len)
{
    if (!sr || (extranonce1_len > 0 && !extranonce1) || extranonce1_len > sizeof(sr->extranonce1)) return;
    if (extranonce1_len != sr->extranonce1_len || extranonce2_len != sr->extranonce2_len ||
        memcmp(sr->extranonce1, extranonce1, extranonce1_len) != 0) {
        discard_held(sr);
    }
    if (extranonce1_len > 0) memcpy(sr->extranonce1, extranonce1, extranonce1_len);
    sr->extranonce1_len = extranonce1_len;
    sr->extranonce2_len = extranonce2_len;
}

void sr_on_work(share_recovery_t *sr, const uint8_t prev_hash[32])
{
    if (!sr || !prev_hash) return;
    if (sr->have_prev_hash && memcmp(sr->prev_hash, prev_hash, 32) != 0) {
        discard_held(sr);
    }
    memcpy(sr->prev_hash, prev_hash, 32);
    sr->have_prev_hash = true;
}

bool sr_take(share_recovery_t *sr, sr_share_t *out, int64_t now_us)
{
    if (!sr || !out || !sr->resumed) return false;
    while (sr->held_count > 0) {
        *out = sr->held[0];
        memmove(&sr->held[0], &sr->held[1], sizeof(sr->held[0]) * (sr->held_count - 1));
        sr->held_count--;
        if (now_us - out->found_us <= SR_SHARE_MAX_AGE_US) {
            out->replayed = true;
            sr->total_replayed++;
            return true;
        }
        sr->total_discarded++;
    }
    return false;
}

void sr_forget(share_recovery_t *sr)
{
    if (!sr) return;
    discard_held(sr);
    memset(sr->sent, 0, sizeof(sr->sent));
    sr->sent_next = 0;
    sr->have_session = false;
    sr->have_prev_hash = false;
    sr->resumed = false;
    sr->closed_us = 0;
    sr->session_id[0] = '\0';
}
