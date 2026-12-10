#ifndef _WIN32
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "touch/wda_net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET ph_sock;
#define PH_SOCK_BAD INVALID_SOCKET
#define ph_sock_close closesocket
#else
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <unistd.h>
typedef int ph_sock;
#define PH_SOCK_BAD (-1)
#define ph_sock_close close
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#endif

#include "core/log.h"
#include "core/metrics.h"

enum { WDA_CONNECT_MS = 1500, WDA_REQUEST_MS = 1500, WDA_RESPONSE_CAP = 8192 };

struct ph_wda_tcp {
    ph_wda *wda;
    struct addrinfo *addresses;
    ph_sock fd;
    bool (*begin_write)(void *);
    void (*end_write)(void *);
    void *write_user;
};

static void tcp_disconnect(ph_wda_tcp *tcp)
{
    if (tcp->fd != PH_SOCK_BAD) {
        ph_sock_close(tcp->fd);
        tcp->fd = PH_SOCK_BAD;
    }
}

static bool socket_ready(ph_sock fd, bool writing, uint64_t deadline)
{
    uint64_t now = ph_metrics_now_ms();
    if (!now || now >= deadline)
        return false;
    int remaining = (int)(deadline - now);
#ifdef _WIN32
    struct timeval timeout = {.tv_sec = remaining / 1000, .tv_usec = remaining % 1000 * 1000};
    fd_set ready, errors;
    FD_ZERO(&ready);
    FD_ZERO(&errors);
    FD_SET(fd, &ready);
    FD_SET(fd, &errors);
    return select(0, writing ? NULL : &ready, writing ? &ready : NULL, &errors, &timeout) > 0 &&
           FD_ISSET(fd, &ready);
#else
    struct pollfd ready = {.fd = fd, .events = writing ? POLLOUT : POLLIN};
    return poll(&ready, 1, remaining) > 0 && (ready.revents & (ready.events | POLLHUP));
#endif
}

static bool tcp_connect(ph_wda_tcp *tcp, uint64_t deadline)
{
    for (const struct addrinfo *it = tcp->addresses; it; it = it->ai_next) {
        if (ph_metrics_now_ms() >= deadline)
            break;
        ph_sock fd = socket(it->ai_family, it->ai_socktype, it->ai_protocol);
        if (fd == PH_SOCK_BAD)
            continue;
        tcp->fd = fd;
#ifdef _WIN32
        u_long enabled = 1;
        int err_len = sizeof(int);
        if (ioctlsocket(fd, FIONBIO, &enabled) != 0) {
            tcp_disconnect(tcp);
            continue;
        }
        int rc = connect(fd, it->ai_addr, (int)it->ai_addrlen);
        bool connecting = rc == 0 || WSAGetLastError() == WSAEWOULDBLOCK;
#else
        int flags = fcntl(fd, F_GETFL, 0);
        socklen_t err_len = sizeof(int);
        if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
            tcp_disconnect(tcp);
            continue;
        }
#ifdef SO_NOSIGPIPE
        int enabled = 1;
        if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof enabled) != 0) {
            tcp_disconnect(tcp);
            continue;
        }
#endif
        int rc = connect(fd, it->ai_addr, it->ai_addrlen);
        bool connecting = rc == 0 || errno == EINPROGRESS;
#endif
        int err = 0;
        if (rc == 0 ||
            (connecting && socket_ready(fd, true, deadline) &&
             getsockopt(fd, SOL_SOCKET, SO_ERROR, (char *)&err, &err_len) == 0 && err == 0))
            return true;
        tcp_disconnect(tcp);
    }
    return false;
}

static char ascii_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static bool header_equal(const char *text, size_t len, const char *lower)
{
    if (len != strlen(lower))
        return false;
    for (size_t i = 0; i < len; i++) {
        if (ascii_lower(text[i]) != lower[i])
            return false;
    }
    return true;
}

typedef struct wda_response {
    int status;
    int body_size;
    bool close;
} wda_response;

static bool read_headers(const char *headers, const char *end, wda_response *response)
{
    const char *line = strstr(headers, "\r\n");
    if (!line || line - headers < 12 ||
        (memcmp(headers, "HTTP/1.1 ", 9) != 0 && memcmp(headers, "HTTP/1.0 ", 9) != 0) ||
        (line - headers > 12 && headers[12] != ' '))
        return false;
    for (int i = 9; i < 12; i++) {
        if (headers[i] < '0' || headers[i] > '9')
            return false;
        response->status = response->status * 10 + headers[i] - '0';
    }
    response->close = headers[7] == '0';
    while (line < end) {
        const char *name = line + 2;
        line = strstr(name, "\r\n");
        if (!line || line > end)
            return false;
        const char *colon = memchr(name, ':', (size_t)(line - name));
        if (!colon || colon == name)
            return false;
        const char *value = colon + 1;
        const char *value_end = line;
        while (value < value_end && (*value == ' ' || *value == '\t'))
            value++;
        while (value_end > value && (value_end[-1] == ' ' || value_end[-1] == '\t'))
            value_end--;

        size_t name_len = (size_t)(colon - name);
        if (header_equal(name, name_len, "content-length")) {
            if (response->body_size >= 0 || value == value_end)
                return false;
            int size = 0;
            for (const char *p = value; p < value_end; p++) {
                if (*p < '0' || *p > '9' || size > WDA_RESPONSE_CAP / 10)
                    return false;
                size = size * 10 + *p - '0';
            }
            if (size > WDA_RESPONSE_CAP)
                return false;
            response->body_size = size;
        } else if (header_equal(name, name_len, "transfer-encoding")) {
            return false;
        } else if (header_equal(name, name_len, "connection") &&
                   header_equal(value, (size_t)(value_end - value), "close")) {
            response->close = true;
        }
    }
    if (response->status == 204 || response->status == 304)
        response->body_size = 0;
    return true;
}

static int read_response(ph_wda_tcp *tcp, uint64_t deadline, bool creates_session)
{
    char response[WDA_RESPONSE_CAP + 1];
    char *body = NULL;
    size_t used = 0;
    wda_response framing = {.body_size = -1};

    while (used < WDA_RESPONSE_CAP) {
        if (!socket_ready(tcp->fd, false, deadline))
            return -1;
#ifdef _WIN32
        int n = recv(tcp->fd, response + used, (int)(WDA_RESPONSE_CAP - used), 0);
#else
        ssize_t n = recv(tcp->fd, response + used, WDA_RESPONSE_CAP - used, 0);
#endif
        if (n < 0)
            return -1;
        if (n == 0) {
            tcp_disconnect(tcp);
            if (body && framing.body_size < 0)
                break;
            return -1;
        }
        if (memchr(response + used, '\0', (size_t)n))
            return -1;
        used += (size_t)n;
        response[used] = '\0';
        if (!body) {
            char *end = strstr(response, "\r\n\r\n");
            if (!end)
                continue;
            if (!read_headers(response, end, &framing))
                return -1;
            body = end + 4;
        }
        if (framing.body_size >= 0 &&
            used >= (size_t)(body - response) + (size_t)framing.body_size)
            break;
    }
    if (!body)
        return -1;
    if (framing.body_size >= 0) {
        if (used != (size_t)(body - response) + (size_t)framing.body_size)
            return -1;
    } else if (tcp->fd != PH_SOCK_BAD) {
        /* Only EOF terminates a response with no declared length. */
        return -1;
    }
    if (framing.close)
        tcp_disconnect(tcp);
    if (framing.status < 200 || framing.status >= 300)
        return -1;
    return creates_session ? ph_wda_note_response(tcp->wda, body) : 0;
}

static int tcp_send(void *user, const uint8_t *data, size_t len)
{
    static const char session_request[] = "POST /session ";
    ph_wda_tcp *tcp = user;
    size_t sent = 0;

    if (!tcp || !data || len == 0 || len > WDA_RESPONSE_CAP)
        return -1;
    uint64_t deadline = ph_metrics_now_ms() + WDA_REQUEST_MS;
    if (tcp->fd == PH_SOCK_BAD && !tcp_connect(tcp, deadline))
        return -1;
    while (sent < len) {
        if (!socket_ready(tcp->fd, true, deadline))
            goto fail;
        if (tcp->begin_write && !tcp->begin_write(tcp->write_user)) {
            if (sent)
                goto fail; /* Abandon the partial HTTP request. */
            return -1;
        }
#ifdef _WIN32
        int n = send(tcp->fd, (const char *)data + sent, (int)(len - sent), 0);
#else
        ssize_t n = send(tcp->fd, data + sent, len - sent, MSG_NOSIGNAL);
#endif
        if (tcp->end_write)
            tcp->end_write(tcp->write_user);
        if (n <= 0)
            goto fail;
        sent += (size_t)n;
    }
    bool creates_session = len >= sizeof session_request - 1 &&
                           memcmp(data, session_request, sizeof session_request - 1) == 0;
    if (read_response(tcp, deadline, creates_session) == 0)
        return 0;

fail:
    tcp_disconnect(tcp);
    return -1;
}

void ph_wda_tcp_set_write_guard(ph_wda_tcp *tcp, bool (*begin)(void *), void (*end)(void *),
                                void *user)
{
    if (!tcp)
        return;
    tcp->begin_write = end ? begin : NULL;
    tcp->end_write = begin ? end : NULL;
    tcp->write_user = user;
}

ph_wda_tcp *ph_wda_tcp_open(ph_wda *wda, const char *host, int port)
{
    if (!wda || !host || !host[0] || port <= 0 || port > 65535)
        return NULL;
    ph_wda_tcp *tcp = calloc(1, sizeof *tcp);
    if (!tcp)
        return NULL;
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
        free(tcp);
        return NULL;
    }
#endif
    char service[16];
    snprintf(service, sizeof service, "%d", port);
    struct addrinfo hints = {.ai_socktype = SOCK_STREAM, .ai_family = AF_UNSPEC};
    tcp->fd = PH_SOCK_BAD;
    if (getaddrinfo(host, service, &hints, &tcp->addresses) != 0 ||
        !tcp_connect(tcp, ph_metrics_now_ms() + WDA_CONNECT_MS)) {
        PH_LOGW("precise touch: couldn't reach WebDriverAgent at %s:%d", host, port);
        ph_wda_tcp_close(tcp);
        return NULL;
    }
    tcp->wda = wda;
    ph_wda_set_send(wda, tcp_send, tcp);
    return tcp;
}

void ph_wda_tcp_close(ph_wda_tcp *tcp)
{
    if (!tcp)
        return;
    ph_wda_set_send(tcp->wda, NULL, NULL);
    tcp_disconnect(tcp);
    if (tcp->addresses)
        freeaddrinfo(tcp->addresses);
#ifdef _WIN32
    WSACleanup();
#endif
    free(tcp);
}
