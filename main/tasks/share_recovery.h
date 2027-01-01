#ifndef SHARE_RECOVERY_H_
#define SHARE_RECOVERY_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Keeps shares that a dropped pool connection would lose, and works out whether
 * they are still worth sending after the reconnect.
 *
 * A share is only valid for the extranonce1 it was mined with, and only until
 * the next block. So shares are replayed when the pool resumed the old session
 * (same extranonce1) and the previous-block hash has not changed. Otherwise
 * they are discarded, because the pool would only reject them.
 *
 * Plain C without locking: the Stratum V1 client calls it with its own mutex held.
 */
#define SR_JOB_ID_LEN 64
#define SR_EN2_LEN 65
#define SR_SENT_SLOTS 32
#define SR_HELD_SLOTS 16
#define SR_SESSION_ID_LEN 64
#define SR_SESSION_MAX_AGE_US (10LL * 60 * 1000000)
#define SR_SHARE_MAX_AGE_US SR_SESSION_MAX_AGE_US

typedef struct {
    int uid;                /* request id on the wire, 0 = free slot */
    char job_id[SR_JOB_ID_LEN];
    char extranonce2[SR_EN2_LEN];
    uint32_t ntime;
    uint32_t nonce;
    uint32_t version_bits;
    int64_t found_us;
    double difficulty;      /* the best shares are kept when space runs out */
    bool replayed;
} sr_share_t;

typedef struct {
    char session_id[SR_SESSION_ID_LEN];
    uint8_t extranonce1[32];
    uint8_t extranonce1_len;
    uint8_t extranonce2_len;
    uint8_t prev_hash[32];
    bool have_session;
    bool have_prev_hash;
    bool resumed;
    int64_t closed_us;      /* 0 while connected */

    sr_share_t sent[SR_SENT_SLOTS];
    uint8_t sent_next;
    sr_share_t held[SR_HELD_SLOTS];
    uint8_t held_count;

    uint32_t total_held;
    uint32_t total_replayed;
    uint32_t total_discarded;
    uint32_t sessions_resumed;
} share_recovery_t;

/* A share was written to the socket and waits for the pool's answer. */
void sr_on_sent(share_recovery_t *sr, const sr_share_t *share);
/* The pool answered request uid. Returns true if that was a replayed share. */
bool sr_on_answer(share_recovery_t *sr, int uid);
/* The share could not be sent. Returns true if it is kept for a later replay. */
bool sr_hold(share_recovery_t *sr, const sr_share_t *share);
/* The connection closed: shares without an answer move to the held list. */
void sr_on_close(share_recovery_t *sr, int64_t now_us);
/* Session id to offer in mining.subscribe, or NULL. */
const char *sr_resume_id(const share_recovery_t *sr, int64_t now_us);
/* The pool answered mining.subscribe. Returns true if the old session resumed. */
bool sr_on_subscribed(share_recovery_t *sr, const char *session_id, const uint8_t *extranonce1,
                      uint8_t extranonce1_len, uint8_t extranonce2_len);
/* The pool changed the extranonce during a session. */
void sr_on_extranonce(share_recovery_t *sr, const uint8_t *extranonce1, uint8_t extranonce1_len,
                      uint8_t extranonce2_len);
/* New work arrived. Held shares for an older block are dropped. */
void sr_on_work(share_recovery_t *sr, const uint8_t prev_hash[32]);
/* Takes the oldest share worth replaying. Returns false when there is none. */
bool sr_take(share_recovery_t *sr, sr_share_t *out, int64_t now_us);
/* Forget the session, for example after the pool settings changed. */
void sr_forget(share_recovery_t *sr);

#endif /* SHARE_RECOVERY_H_ */
