// The loop that mines on a Bitcoin Core node: wait for a new block, hand out an empty job
// at once, read the full template, and send found blocks back.

#include "node_mining.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <algorithm>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#ifdef ESP_PLATFORM
#include "esp_timer.h"
#else
#include <time.h>
#endif

#include "gbt_core.h"
#include "node_http.h"
#include "yyjson.h"

using gbt::Hash;
using node::Fail;
using node::Http;
using node::Put;

static constexpr uint32_t WAIT_MS = 10000;      // one waitfornewblock call
static constexpr uint32_t ANSWER_MS = 10000;    // longest silence of the node otherwise
static constexpr uint32_t TEMPLATE_MS = 30000;
static constexpr uint32_t POLL_MS = 2000;       // without waitfornewblock
static constexpr int64_t STUCK_MS = 3 * 3600 * 1000LL;      // no new block for this long
static constexpr int64_t GIVE_UP_MS = 3600 * 1000LL;        // a found block the node never answered to
static constexpr size_t EXTRANONCE2 = 4, WORKS_KEPT = 2, BLOCKS_WAITING = 4, ANSWER_MAX = 64 * 1024;

int64_t node_now_ms(void)
{
#ifdef ESP_PLATFORM
    return esp_timer_get_time() / 1000;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
#endif
}

namespace {

struct Config {
    std::string ip, login, payout, tag;
    uint16_t port = 0;
    std::vector<uint8_t> extranonce1;
};

struct Found {
    std::shared_ptr<gbt::Work> work;    // keeps the transactions until the node has the block
    std::vector<uint8_t> head;
    Hash hash;
    Config config;
    int64_t since = 0;
    uint32_t attempts = 0;
};

std::string display(Hash h)
{
    std::reverse(h.begin(), h.end());
    return gbt::toHex(h.data(), 32);
}

} // namespace

struct node_session {
    node_hooks_t hooks = {};
    std::mutex mutex;                   // everything below
    Config config;
    std::deque<std::pair<uint32_t, std::shared_ptr<gbt::Work>>> works;      // the newest last
    uint32_t next_id = 1;
    std::deque<std::shared_ptr<Found>> found;
    bool has_accepted = false;
    Hash accepted_on{};                 // the block that our accepted block builds on
    uint32_t version = 0, time = 0;     // of the last template, for an empty job
    int64_t time_ms = 0;
    node_status_t status = {};

    void log(char level, const char *fmt, ...) __attribute__((format(printf, 3, 4)))
    {
        if (!hooks.log) return;
        char text[200];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(text, sizeof(text), fmt, ap);
        va_end(ap);
        hooks.log(hooks.ctx, level, text);
    }
};

namespace {

// ---------------------------------------------------------------- calls to the node

struct Call {
    Fail fail = Fail::None;
    int http = 0;
    std::string message;                // what the node said, or what was wrong with its answer
    bool ok() const { return fail == Fail::None; }
};

using Doc = std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)>;

Call finish(const std::string &answer, Call c, Doc &doc)
{
    doc.reset(yyjson_read(answer.data(), answer.size(), 0));
    yyjson_val *root = yyjson_doc_get_root(doc.get()), *error = yyjson_obj_get(root, "error");
    if (!yyjson_is_obj(root)) {
        c.fail = Fail::Answer;
        c.message = "not a Bitcoin Core node";
    } else if (error && !yyjson_is_null(error)) {
        const char *m = yyjson_get_str(yyjson_obj_get(error, "message"));
        c.fail = Fail::Answer;
        c.message = m ? m : "error";
    }
    return c;
}

Call ask(Http &http, const char *method, const std::string &params, uint32_t idle_ms, Doc &doc)
{
    std::string request = std::string("{\"jsonrpc\":\"1.0\",\"id\":1,\"method\":\"") + method + "\",\"params\":" + params + "}";
    std::string answer;
    Call c;
    c.fail = http.post(request.size(), [&](const Put &put) { return put(request.data(), request.size()); },
                       [](size_t n) { return n <= ANSWER_MAX; },
                       [&](const uint8_t *p, size_t n) { answer.append((const char *) p, n); return true; }, idle_ms, c.http);
    return c.ok() ? finish(answer, c, doc) : c;
}

Call read_hash(Call c, yyjson_val *v, Hash &out)
{
    if (c.ok() && !(yyjson_is_str(v) && gbt::hashInternal(yyjson_get_str(v), yyjson_get_len(v), out))) {
        c.fail = Fail::Answer;
        c.message = "no block hash in the answer";
    }
    return c;
}

Call best_block(Http &http, Hash &tip)
{
    Doc doc(nullptr, yyjson_doc_free);
    Call c = ask(http, "getbestblockhash", "[]", ANSWER_MS, doc);
    return read_hash(c, yyjson_obj_get(yyjson_doc_get_root(doc.get()), "result"), tip);
}

// Returns when the best block is another one than `known`, or after WAIT_MS.
Call wait_for_block(Http &http, const Hash &known, Hash &tip)
{
    Doc doc(nullptr, yyjson_doc_free);
    Call c = ask(http, "waitfornewblock", "[" + std::to_string(WAIT_MS) + ",\"" + display(known) + "\"]", WAIT_MS + ANSWER_MS, doc);
    return read_hash(c, yyjson_obj_get(yyjson_obj_get(yyjson_doc_get_root(doc.get()), "result"), "hash"), tip);
}

struct Next {
    uint32_t height = 0, bits = 0, halving = 210000;
};

Call next_block(Http &http, Next &n)
{
    Doc doc(nullptr, yyjson_doc_free);
    Call c = ask(http, "getmininginfo", "[]", ANSWER_MS, doc);
    if (!c.ok()) return c;
    yyjson_val *result = yyjson_obj_get(yyjson_doc_get_root(doc.get()), "result"), *next = yyjson_obj_get(result, "next");
    yyjson_val *height = yyjson_obj_get(next, "height");
    const char *bits = yyjson_get_str(yyjson_obj_get(next, "bits")), *chain = yyjson_get_str(yyjson_obj_get(result, "chain"));
    if (!yyjson_is_uint(height) || !bits) {
        c.fail = Fail::Answer;
        c.message = "needs Bitcoin Core 29 or newer";
        return c;
    }
    n.height = (uint32_t) yyjson_get_uint(height);
    n.bits = (uint32_t) strtoul(bits, nullptr, 16);
    if (chain && !strcmp(chain, "regtest")) n.halving = 150;
    return c;
}

// The whole template, decoded while it arrives. `make_room` frees old templates when memory is short.
Call read_template(Http &http, gbt::Template &t, const std::function<void()> &make_room)
{
    static const char request[] = "{\"jsonrpc\":\"1.0\",\"id\":1,\"method\":\"getblocktemplate\",\"params\":[{\"rules\":[\"segwit\"]}]}";
    gbt::Parser parser(t);
    Call c;
    c.fail = http.post(sizeof(request) - 1, [&](const Put &put) { return put(request, sizeof(request) - 1); },
                       [&](size_t n) {
                           // the transactions take at most half of the text
                           if (gbt::room(n / 2)) return true;
                           make_room();
                           return gbt::room(n / 2);
                       },
                       [&](const uint8_t *p, size_t n) { return parser.feed(p, n); }, TEMPLATE_MS, c.http);
    if (c.ok() || parser.error() != gbt::Parser::Err::None) {
        if (c.ok() && parser.finish()) return c;
        c.fail = parser.error() == gbt::Parser::Err::Memory ? Fail::Memory : Fail::Answer;
        c.message = parser.message();
    }
    return c;
}

std::string explain(const Call &c)
{
    switch (c.fail) {
    case Fail::None: case Fail::Stopped: return "";
    case Fail::Connect: return "No answer from the node";
    case Fail::Lost: return "Connection to the node lost";
    case Fail::Memory: return "Not enough memory for this block";
    case Fail::Http:
        if (c.http == 401) return "The node refuses the login";
        if (c.http == 403) return "The node refuses this miner (see rpcallowip)";
        if (c.http == 503) return "The node is busy";
        return "The node answers with HTTP " + std::to_string(c.http);
    case Fail::Answer: return c.message.empty() ? "This is not a Bitcoin Core node" : "Node: " + c.message;
    }
    return "";
}

// ---------------------------------------------------------------- jobs

bool publish(node_session *s, std::unique_ptr<gbt::Template> t, const std::vector<uint8_t> &payout, bool empty, uint32_t read_ms)
{
    auto w = std::make_shared<gbt::Work>();
    if (!w->init(std::move(t), payout, (const uint8_t *) s->config.tag.data(), s->config.tag.size(), s->config.extranonce1, EXTRANONCE2)) return false;
    const gbt::Template &tpl = *w->tpl;
    node_job_t job = {};
    {
        std::lock_guard<std::mutex> lock(s->mutex);
        job.clean = s->works.empty() || s->works.back().second->tpl->prevHash != tpl.prevHash || s->status.error[0];
        job.id = s->next_id++;
        s->works.emplace_back(job.id, w);
        while (s->works.size() > WORKS_KEPT) s->works.pop_front();
        node_status_t &st = s->status;
        st.running = true;
        st.error[0] = 0;
        st.empty_job = empty;
        st.height = tpl.height;
        st.transactions = (uint32_t) tpl.txCount();
        st.size_kb = (uint32_t) (tpl.dataLen() / 1024);
        st.fees = tpl.fees();
        st.reward = tpl.coinbaseValue;
        st.template_ms = node_now_ms();
        if (!empty) {
            st.read_ms = read_ms;
            s->version = tpl.version;
            s->time = tpl.curtime;
            s->time_ms = st.template_ms;
        }
    }
    job.empty = empty;
    job.version = tpl.version;
    job.ntime = tpl.curtime;
    job.nbits = tpl.bits;
    memcpy(job.prev_hash, tpl.prevHash.data(), 32);
    job.prefix = w->coinbase.prefix.data();
    job.prefix_len = w->coinbase.prefix.size();
    job.suffix = w->coinbase.suffix.data();
    job.suffix_len = w->coinbase.suffix.size();
    memcpy(job.extranonce1, w->extranonce1.data(), sizeof(job.extranonce1));
    job.extranonce2_len = EXTRANONCE2;
    job.branches = (const uint8_t(*)[32]) w->branches.data();
    job.branch_count = w->branches.size();
    job.difficulty = gbt::networkDifficulty(tpl.bits);
    s->hooks.job(s->hooks.ctx, &job);
    return true;
}

Call loop(node_session *s, Http &http, const std::vector<uint8_t> &payout)
{
    bool long_poll = true, due = true;
    Hash tip{}, previous{};
    bool has_tip = false;
    int64_t tip_since = 0, retry_at = 0;
    int retries = 0;

    while (true) {
        Call c;
        if (s->hooks.stop(s->hooks.ctx)) {
            c.fail = Fail::Stopped;
            return c;
        }
        if (has_tip && !long_poll) {
            for (uint32_t slept = 0; slept < POLL_MS; slept += 100) {
                if (s->hooks.stop(s->hooks.ctx)) {
                    c.fail = Fail::Stopped;
                    return c;
                }
                usleep(100 * 1000);
            }
        }
        if (has_tip && long_poll) {
            c = wait_for_block(http, tip, tip);
            if ((c.fail == Fail::Http && c.http != 401) || c.fail == Fail::Answer) {
                s->log('W', "The node does not offer waitfornewblock (%s), asking every %u s instead",
                       c.fail == Fail::Http ? explain(c).c_str() : c.message.c_str(), (unsigned) (POLL_MS / 1000));
                long_poll = false;
                continue;
            }
        } else {
            c = best_block(http, tip);
        }
        if (!c.ok()) return c;
        int64_t now = node_now_ms();
        if (!has_tip || tip != previous) {
            has_tip = true;
            previous = tip;
            tip_since = now;
            due = true;
            retry_at = retries = 0;
        } else if (now - tip_since > STUCK_MS) {
            c.fail = Fail::Answer;
            c.message = "no new block for 3 hours";
            return c;
        }
        if (retry_at && now >= retry_at) {
            due = true;
            retry_at = 0;
        }
        if (!due) continue;

        // A new block: first an empty job, so that no work goes into the old one while the
        // template is read.
        bool on_tip;
        uint32_t version, time;
        {
            std::lock_guard<std::mutex> lock(s->mutex);
            s->status.long_poll = long_poll;
            on_tip = !s->works.empty() && s->works.back().second->tpl->prevHash == tip;
            version = s->version;
            time = s->time + (uint32_t) ((now - s->time_ms) / 1000);
        }
        if (!on_tip && version) {
            Next n;
            Call info = next_block(http, n);
            {
                std::lock_guard<std::mutex> lock(s->mutex);
                s->works.clear();       // megabytes, and out of date
            }
            if (info.ok()) {
                publish(s, gbt::emptyTemplate(version, time, tip, n.height, n.bits, n.halving), payout, true, 0);
                s->log('I', "Empty job for height %" PRIu32 " until the template is here", n.height);
            } else if (info.fail != Fail::Answer && info.fail != Fail::Http) {
                return info;
            } else {
                s->log('W', "No empty job for the new block: %s", explain(info).c_str());
            }
        }

        std::unique_ptr<gbt::Template> t(new gbt::Template());
        int64_t started = node_now_ms();
        c = read_template(http, *t, [s] {
            std::lock_guard<std::mutex> lock(s->mutex);
            while (!s->works.empty() && s->works.front().second->tpl->txCount()) s->works.pop_front();
        });
        if (c.fail == Fail::Memory) {
            bool working;
            {
                std::lock_guard<std::mutex> lock(s->mutex);
                working = !s->works.empty() && s->works.back().second->tpl->prevHash == tip;
            }
            if (working) {
                s->log('W', "Not enough memory for this block's transactions, mining it without them");
                due = false;
                if (retries++ < 2) retry_at = node_now_ms() + 30000;     // another node's data may be gone by then
                continue;
            }
        }
        if (!c.ok()) return c;
        uint32_t read_ms = (uint32_t) (node_now_ms() - started), height = t->height;
        unsigned transactions = (unsigned) t->txCount(), kb = (unsigned) (t->dataLen() / 1024);
        uint64_t fees = t->fees();
        if (!publish(s, std::move(t), payout, false, read_ms)) {
            c.fail = Fail::Memory;
            return c;
        }
        s->log('I', "Height %" PRIu32 ": %u transactions, %u kB, fees %" PRIu64 " sat, read in %" PRIu32 " ms", height, transactions, kb, fees, read_ms);
        due = false;
    }
}

} // namespace

// ---------------------------------------------------------------- interface

node_session_t *node_session_create(const node_hooks_t *hooks)
{
    node_session *s = new node_session();
    s->hooks = *hooks;
    return s;
}

bool node_payout_valid(const char *payout)
{
    return payout && !gbt::payoutScript(gbt::payoutAddress(payout)).empty();
}

bool node_run(node_session_t *s, const node_config_t *cfg)
{
    Config c;
    c.ip = cfg->ip ? cfg->ip : "";
    c.port = cfg->port;
    c.login = cfg->login ? cfg->login : "";
    c.payout = gbt::payoutAddress(cfg->payout ? cfg->payout : "");
    c.tag = std::string(cfg->tag ? cfg->tag : "").substr(0, 32);
    c.extranonce1.assign(cfg->extranonce1, cfg->extranonce1 + sizeof(cfg->extranonce1));

    std::vector<uint8_t> payout = gbt::payoutScript(c.payout);
    std::string error;
    if (payout.empty()) error = "The payout address is not valid";
    else if (c.login.find(':') == std::string::npos) error = "The node login has to be user:password";
    {
        std::lock_guard<std::mutex> lock(s->mutex);
        if (c.payout != s->config.payout || c.tag != s->config.tag || c.extranonce1 != s->config.extranonce1) s->works.clear();
        s->config = c;
    }
    bool stopped = false;
    if (error.empty()) {
        Http http(c.ip, c.port, c.login, [s] { return s->hooks.stop(s->hooks.ctx); });
        Call end = loop(s, http, payout);
        stopped = end.fail == Fail::Stopped;
        error = explain(end);
    }
    std::lock_guard<std::mutex> lock(s->mutex);
    s->status.running = false;
    snprintf(s->status.error, sizeof(s->status.error), "%s", error.c_str());
    return stopped;
}

node_share_t node_check_share(node_session_t *s, const char *job_id, const char *extranonce2_hex, uint32_t ntime,
                              uint32_t nonce, uint32_t version)
{
    char *end = nullptr;
    unsigned long id = job_id ? strtoul(job_id, &end, 10) : 0;
    if (!id || !end || *end) return NODE_SHARE_UNKNOWN_JOB;
    auto f = std::make_shared<Found>();
    {
        std::lock_guard<std::mutex> lock(s->mutex);
        for (auto &w : s->works) if (w.first == id) f->work = w.second;
        f->config = s->config;
    }
    if (!f->work) return NODE_SHARE_UNKNOWN_JOB;
    bool block = false;
    if (!f->work->solve(extranonce2_hex, ntime, nonce, version, f->hash, block, f->head)) return NODE_SHARE_UNKNOWN_JOB;
    if (!block) return NODE_SHARE_NO_BLOCK;

    std::string hash = display(f->hash);
    f->since = node_now_ms();
    std::unique_lock<std::mutex> lock(s->mutex);
    // On a test network every result can be a block. One per height is enough there.
    if (s->has_accepted && s->accepted_on == f->work->tpl->prevHash) return NODE_SHARE_NO_BLOCK;
    if (s->found.size() >= BLOCKS_WAITING) return NODE_SHARE_NO_BLOCK;
    s->found.push_back(f);
    s->status.blocks_found++;
    s->status.blocks_waiting = (uint32_t) s->found.size();
    snprintf(s->status.last_block, sizeof(s->status.last_block), "%s", hash.c_str());
    snprintf(s->status.last_result, sizeof(s->status.last_result), "sending");
    lock.unlock();
    s->log('W', "BLOCK FOUND at height %" PRIu32 ": %s", f->work->tpl->height, hash.c_str());
    return NODE_SHARE_BLOCK;
}

uint32_t node_submit_blocks(node_session_t *s)
{
    while (true) {
        std::shared_ptr<Found> f;
        {
            std::lock_guard<std::mutex> lock(s->mutex);
            s->status.blocks_waiting = (uint32_t) s->found.size();
            if (s->found.empty()) return UINT32_MAX;
            f = s->found.front();
        }
        static const char head[] = "{\"jsonrpc\":\"1.0\",\"id\":1,\"method\":\"submitblock\",\"params\":[\"", tail[] = "\"]}";
        size_t bytes = f->work->blockLen(f->head);
        int64_t started = node_now_ms();
        std::string answer;
        Doc doc(nullptr, yyjson_doc_free);
        Call c;
        {
            Http http(f->config.ip, f->config.port, f->config.login, nullptr);
            c.fail = http.post(sizeof(head) - 1 + 2 * bytes + sizeof(tail) - 1,
                               [&](const Put &put) {
                                   return put(head, sizeof(head) - 1) && f->work->writeBlockHex(f->head, put) && put(tail, sizeof(tail) - 1);
                               },
                               [](size_t n) { return n <= ANSWER_MAX; },
                               [&](const uint8_t *p, size_t n) { answer.append((const char *) p, n); return true; }, 60000, c.http);
        }
        if (c.ok()) c = finish(answer, c, doc);
        std::string hash = display(f->hash);
        uint32_t ms = (uint32_t) (node_now_ms() - started);

        if (!c.ok() && node_now_ms() - f->since < GIVE_UP_MS) {
            f->attempts++;
            s->log('E', "Block %s is not with the node yet (%s), trying again", hash.c_str(), explain(c).c_str());
            std::lock_guard<std::mutex> lock(s->mutex);
            snprintf(s->status.last_result, sizeof(s->status.last_result), "not sent yet: %s", explain(c).c_str());
            return f->attempts < 10 ? 1000 : 10000;
        }
        // null: taken. "duplicate": the node had it from an earlier try.
        const char *refused = yyjson_get_str(yyjson_obj_get(yyjson_doc_get_root(doc.get()), "result"));
        bool accepted = c.ok() && (!refused || !strcmp(refused, "duplicate"));
        std::string reason = accepted ? "accepted" : c.ok() ? refused : explain(c);
        {
            std::lock_guard<std::mutex> lock(s->mutex);
            s->found.pop_front();
            s->status.blocks_waiting = (uint32_t) s->found.size();
            snprintf(s->status.last_block, sizeof(s->status.last_block), "%s", hash.c_str());
            snprintf(s->status.last_result, sizeof(s->status.last_result), "%s", reason.c_str());
            if (accepted) {
                s->status.blocks_accepted++;
                s->has_accepted = true;
                s->accepted_on = f->work->tpl->prevHash;
            }
        }
        s->log(accepted ? 'W' : 'E', "Block %s: %s (%u bytes in %" PRIu32 " ms)", hash.c_str(), reason.c_str(), (unsigned) bytes, ms);
        if (s->hooks.block_result) s->hooks.block_result(s->hooks.ctx, accepted, reason.c_str());
    }
}

void node_session_release(node_session_t *s)
{
    std::lock_guard<std::mutex> lock(s->mutex);
    s->works.clear();
}

void node_get_status(node_session_t *s, node_status_t *out)
{
    std::lock_guard<std::mutex> lock(s->mutex);
    *out = s->status;
}
