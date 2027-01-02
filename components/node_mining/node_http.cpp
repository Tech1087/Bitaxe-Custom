#include "node_http.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#ifdef ESP_PLATFORM
#include <lwip/netdb.h>
#include <lwip/sockets.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#include "gbt_core.h"
#include "node_mining.h"

namespace node {

static constexpr uint32_t CONNECT_MS = 5000, SEND_MS = 30000, SLICE_MS = 200;
static constexpr size_t BUF = 4096;

Http::Http(const std::string &ip, uint16_t port, const std::string &login, std::function<bool()> stop)
    : m_ip(ip), m_port(port), m_stop(std::move(stop))
{
    m_head = "POST / HTTP/1.1\r\nHost: " + (ip.find(':') == std::string::npos ? ip : "[" + ip + "]") + ":" +
             std::to_string(port) + "\r\nAuthorization: " + gbt::basicAuth(login) +
             "\r\nContent-Type: application/json\r\nContent-Length: ";
    m_buf = (uint8_t *) gbt::alloc(BUF);
}

Http::~Http()
{
    close();
    gbt::free_(m_buf);
}

void Http::close()
{
    if (m_fd >= 0) ::close(m_fd);
    m_fd = -1;
}

Fail Http::wait(bool write, uint32_t ms)
{
    int64_t end = node_now_ms() + ms;
    while (true) {
        if (m_stop && m_stop()) return Fail::Stopped;
        int64_t left = end - node_now_ms();
        if (left <= 0) return Fail::Lost;
        if (left > SLICE_MS) left = SLICE_MS;
        struct timeval tv = {};
        tv.tv_usec = (long) left * 1000;
        fd_set set;
        FD_ZERO(&set);
        FD_SET(m_fd, &set);
        int r = select(m_fd + 1, write ? nullptr : &set, write ? &set : nullptr, nullptr, &tv);
        if (r > 0) return Fail::None;
        if (r < 0 && errno != EINTR) return Fail::Lost;
    }
}

Fail Http::connect()
{
    struct addrinfo hints = {}, *res = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    char port[8];
    snprintf(port, sizeof(port), "%u", (unsigned) m_port);
    if (getaddrinfo(m_ip.c_str(), port, &hints, &res) != 0 || !res) return Fail::Connect;
    m_fd = socket(res->ai_family, SOCK_STREAM, 0);
    Fail f = Fail::Connect;
    if (m_fd >= 0) {
        fcntl(m_fd, F_SETFL, fcntl(m_fd, F_GETFL, 0) | O_NONBLOCK);
        int r = ::connect(m_fd, res->ai_addr, res->ai_addrlen);
        if (r == 0) {
            f = Fail::None;
        } else if (errno == EINPROGRESS) {
            f = wait(true, CONNECT_MS);
            int err = 0;
            socklen_t n = sizeof(err);
            if (f == Fail::None && (getsockopt(m_fd, SOL_SOCKET, SO_ERROR, &err, &n) != 0 || err != 0)) f = Fail::Connect;
            if (f == Fail::Lost) f = Fail::Connect;
        }
    }
    freeaddrinfo(res);
    if (f != Fail::None) {
        close();
        return f;
    }
    int on = 1;
    setsockopt(m_fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    return Fail::None;
}

Fail Http::send(const char *p, size_t n)
{
    while (n) {
        ssize_t w = ::send(m_fd, p, n, MSG_NOSIGNAL);
        if (w > 0) {
            p += w;
            n -= (size_t) w;
            continue;
        }
        if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR && errno != ENOMEM) return Fail::Lost;
        Fail f = wait(true, SEND_MS);
        if (f != Fail::None) return f;
    }
    return Fail::None;
}

int Http::receive(uint8_t *p, size_t n, uint32_t idleMs, Fail &f)
{
    f = Fail::None;
    while (true) {
        ssize_t r = recv(m_fd, p, n, 0);
        if (r >= 0) return (int) r;
        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            f = Fail::Lost;
            return -1;
        }
        f = wait(false, idleMs);
        if (f != Fail::None) return -1;
    }
}

Fail Http::exchange(size_t len, const BodyWriter &body, const Begin &begin, const Sink &sink, uint32_t idleMs, int &status,
                    bool &answered)
{
    std::string head = m_head + std::to_string(len) + "\r\n\r\n";
    Fail f = send(head.data(), head.size());
    if (f != Fail::None) return f;
    if (!body([&](const char *p, size_t n) { f = send(p, n); return f == Fail::None; })) return f == Fail::None ? Fail::Lost : f;

    // the headers, at most one buffer
    size_t have = 0;
    char *end = nullptr;
    while (!end) {
        if (have == BUF - 1) return Fail::Answer;
        int r = receive(m_buf + have, BUF - 1 - have, idleMs, f);
        if (r < 0) return f;
        if (r == 0) return Fail::Lost;
        answered = true;
        have += (size_t) r;
        m_buf[have] = 0;
        end = strstr((char *) m_buf, "\r\n\r\n");
    }
    if (strncmp((char *) m_buf, "HTTP/1.", 7) != 0 || strlen((char *) m_buf) < 12) return Fail::Answer;
    status = atoi((char *) m_buf + 9);
    bool keep = m_buf[7] == '1', sized = false;
    size_t left = 0;
    *end = 0;
    for (char *l = strstr((char *) m_buf, "\r\n"); l; l = strstr(l, "\r\n")) {
        l += 2;
        if (!strncasecmp(l, "Content-Length:", 15)) {
            left = strtoul(l + 15, nullptr, 10);
            sized = true;
        } else if (!strncasecmp(l, "Transfer-Encoding:", 18)) {
            return Fail::Answer;                // Bitcoin Core never does this
        } else if (!strncasecmp(l, "Connection:", 11) && strstr(l, "close") && (!strstr(l, "\r\n") || strstr(l, "close") < strstr(l, "\r\n"))) {
            keep = false;
        }
    }
    if (!sized) return Fail::Answer;
    if (status != 200 && status != 500) return Fail::Http;
    if (begin && !begin(left)) return Fail::Memory;

    uint8_t *p = (uint8_t *) end + 4;
    size_t n = have - (size_t) (p - m_buf);
    while (true) {
        if (n > left) return Fail::Answer;
        if (n && !sink(p, n)) return Fail::Answer;
        left -= n;
        if (!left) break;
        int r = receive(m_buf, left < BUF ? left : BUF, idleMs, f);
        if (r < 0) return f;
        if (r == 0) return Fail::Lost;
        p = m_buf;
        n = (size_t) r;
    }
    if (!keep) close();
    return Fail::None;
}

Fail Http::post(size_t len, const BodyWriter &body, const Begin &begin, const Sink &sink, uint32_t idleMs, int &status)
{
    status = 0;
    if (!m_buf) return Fail::Memory;
    for (int attempt = 0;; attempt++) {
        bool reused = m_fd >= 0, answered = false;
        if (!reused) {
            Fail f = connect();
            if (f != Fail::None) return f;
        }
        Fail f = exchange(len, body, begin, sink, idleMs, status, answered);
        if (f == Fail::None) return f;
        close();
        // The node closes a connection that was quiet for a while. That shows only on the next use.
        if (f == Fail::Lost && reused && !answered && attempt == 0) continue;
        return f;
    }
}

} // namespace node
