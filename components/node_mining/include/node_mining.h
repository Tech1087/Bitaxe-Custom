#ifndef NODE_MINING_H_
#define NODE_MINING_H_

/* Solo mining on your own Bitcoin Core node, without a pool (getblocktemplate).
 *
 * The node tells what belongs in the next block, this code builds the block and its
 * coinbase, and a found block goes back with submitblock. No part of it needs ESP-IDF
 * except for memory and time, so it is tested on a PC against a real bitcoind. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct node_session node_session_t;

typedef struct {
    const char *ip;         // resolved address of the node
    uint16_t port;
    const char *login;      // "user:password" of the node
    const char *payout;     // address, a ".worker" behind it is ignored
    const char *tag;        // text in the coinbase, such as "/Bitaxe/"
    uint8_t extranonce1[4]; // different for every miner that pays the same address
} node_config_t;

/* Everything a miner needs to make headers. The pointers are valid during the call only. */
typedef struct {
    uint32_t id;
    bool clean;             // another block than the last job
    bool empty;             // no transactions: fills the time until the template is read
    uint32_t version, ntime, nbits;
    uint8_t prev_hash[32];  // header order
    const uint8_t *prefix, *suffix;
    size_t prefix_len, suffix_len;
    uint8_t extranonce1[4];
    uint8_t extranonce2_len;
    const uint8_t (*branches)[32];
    size_t branch_count;
    double difficulty;
} node_job_t;

typedef struct {
    void *ctx;
    bool (*stop)(void *ctx);
    void (*job)(void *ctx, const node_job_t *job);
    void (*log)(void *ctx, char level, const char *text);      // 'E', 'W' or 'I'
    void (*block_result)(void *ctx, bool accepted, const char *reason);
} node_hooks_t;

typedef struct {
    bool running;           // the node answers and there is work
    bool long_poll;         // the node reports a new block at once, otherwise it is asked every 2 s
    bool empty_job;
    uint32_t height, transactions, size_kb, read_ms;
    uint64_t fees, reward;  // sat
    int64_t template_ms;    // node_now_ms() of the last template
    uint32_t blocks_found, blocks_accepted, blocks_waiting;
    char last_block[65];
    char last_result[64];
    char error[64];         // why the connection ended, empty while it works
} node_status_t;

typedef enum { NODE_SHARE_NO_BLOCK, NODE_SHARE_BLOCK, NODE_SHARE_UNKNOWN_JOB } node_share_t;

node_session_t *node_session_create(const node_hooks_t *hooks);

/* True if a block reward can be paid to this address ("address" or "address.worker"). */
bool node_payout_valid(const char *payout);

/* Mines until hooks.stop or an error. Returns true if it was stopped. */
bool node_run(node_session_t *s, const node_config_t *config);

/* A result that reaches the network target becomes a block and is queued for the node. */
node_share_t node_check_share(node_session_t *s, const char *job_id, const char *extranonce2_hex, uint32_t ntime,
                              uint32_t nonce, uint32_t version);

/* Sends queued blocks, and tries again until the node has answered. Call it from a task of
 * its own. Returns the milliseconds to wait before the next call. */
uint32_t node_submit_blocks(node_session_t *s);

/* Frees the templates, several MB. Blocks that still wait for the node are kept. */
void node_session_release(node_session_t *s);

void node_get_status(node_session_t *s, node_status_t *out);
int64_t node_now_ms(void);

#ifdef __cplusplus
}
#endif
#endif /* NODE_MINING_H_ */
