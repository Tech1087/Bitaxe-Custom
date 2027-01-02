#pragma once
// A small HTTP/1.1 client for the JSON-RPC of Bitcoin Core: one connection that stays open
// between calls, answers of several MB read in pieces, and a stop that is noticed at once.

#include <stddef.h>
#include <stdint.h>

#include <functional>
#include <string>

namespace node {

enum class Fail : uint8_t { None, Stopped, Connect, Lost, Http, Answer, Memory };

using Put = std::function<bool(const char *, size_t)>;
using BodyWriter = std::function<bool(const Put &)>;
using Sink = std::function<bool(const uint8_t *, size_t)>;     // false: answer refused
using Begin = std::function<bool(size_t)>;                     // content length, false: too big

class Http {
  public:
    Http(const std::string &ip, uint16_t port, const std::string &login, std::function<bool()> stop);
    ~Http();
    Http(const Http &) = delete;
    Http &operator=(const Http &) = delete;

    // idleMs: longest wait for the next byte. The node answers a refused call with 500 and
    // a JSON body, so 500 is passed on like 200.
    Fail post(size_t len, const BodyWriter &body, const Begin &begin, const Sink &sink, uint32_t idleMs, int &status);
    void close();

  private:
    std::string m_ip, m_head;
    uint16_t m_port;
    std::function<bool()> m_stop;
    int m_fd = -1;
    uint8_t *m_buf = nullptr;

    Fail wait(bool write, uint32_t ms);
    Fail connect();
    Fail send(const char *p, size_t n);
    int receive(uint8_t *p, size_t n, uint32_t idleMs, Fail &f);   // 0: closed by the node
    Fail exchange(size_t len, const BodyWriter &body, const Begin &begin, const Sink &sink, uint32_t idleMs, int &status,
                  bool &answered);
};

} // namespace node
