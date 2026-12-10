#include "touch/wda.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct ph_wda {
    char *host;
    int port;
    char session_id[256];
    int (*send)(void *user, const uint8_t *data, size_t len);
    void *user;
};

static bool ascii_alnum(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

static bool valid_host(const char *host)
{
    if (!host || !host[0] || strlen(host) > 253)
        return false;
    for (const char *p = host; *p; p++) {
        if (!ascii_alnum(*p) && *p != '.' && *p != '-' && *p != ':' && *p != '%')
            return false;
    }
    return true;
}

int ph_wda_parse_endpoint(const char *text, char *host, size_t cap, int *port)
{
    if (!text || !text[0] || !host || !port)
        return -1;
    const char *start = text;
    const char *end = text + strlen(text);
    const char *service = NULL;
    if (*text == '[') {
        start++;
        end = strchr(start, ']');
        if (!end || (end[1] && end[1] != ':'))
            return -1;
        service = end[1] == ':' ? end + 2 : NULL;
    } else {
        const char *colon = strchr(text, ':');
        if (colon && !strchr(colon + 1, ':')) {
            end = colon;
            service = colon + 1;
        }
    }
    size_t len = (size_t)(end - start);
    if (len == 0 || len >= cap)
        return -1;
    memcpy(host, start, len);
    host[len] = '\0';
    if (!valid_host(host))
        return -1;
    int parsed = 8100;
    if (service) {
        parsed = 0;
        for (const char *p = service; *p; p++) {
            if (*p < '0' || *p > '9' || parsed > 6553)
                return -1;
            parsed = parsed * 10 + (*p - '0');
        }
        if (parsed == 0 || parsed > 65535)
            return -1;
    }
    *port = parsed;
    return 0;
}

static bool format_number(char *dst, size_t cap, double value)
{
    int n;

    if (!(value < 1e300) || !(value > -1e300))
        return false;
    if (value < 1e9 && value > -1e9 && value == (double)(long long)value)
        n = snprintf(dst, cap, "%.0f", value);
    else
        n = snprintf(dst, cap, "%.6g", value);
    return n >= 0 && (size_t)n < cap;
}

static int ph_wda_post(ph_wda *wda, const char *path, const char *body)
{
    char header[768];
    size_t body_len, header_len, total;
    uint8_t *message;
    int n, rc;
    if (!wda || !wda->send || !wda->host || !path || !body)
        return -1;
    const char *open = strchr(wda->host, ':') ? "[" : "";
    body_len = strlen(body);
    n = snprintf(header, sizeof header,
                 "POST %s HTTP/1.1\r\n"
                 "Host: %s%s%s:%d\r\n"
                 "Content-Type: application/json\r\n"
                 "Content-Length: %zu\r\n"
                 "\r\n",
                 path, open, wda->host, *open ? "]" : "", wda->port, body_len);
    if (n < 0 || (size_t)n >= sizeof header)
        return -1;
    header_len = (size_t)n;
    total = header_len + body_len;
    message = malloc(total);
    if (!message)
        return -1;
    memcpy(message, header, header_len);
    memcpy(message + header_len, body, body_len);
    rc = wda->send(wda->user, message, total);
    free(message);
    return rc == 0 ? 0 : -1;
}

static int session_path(const ph_wda *wda, char *path, size_t cap, const char *suffix)
{
    int n;

    if (!wda || wda->session_id[0] == '\0')
        return -1;
    n = snprintf(path, cap, "/session/%s%s", wda->session_id, suffix);
    if (n < 0 || (size_t)n >= cap)
        return -1;
    return 0;
}

ph_wda *ph_wda_create(const char *host, int port)
{
    ph_wda *wda;
    size_t n;

    if (!valid_host(host) || port <= 0 || port > 65535)
        return NULL;
    wda = calloc(1, sizeof *wda);
    if (!wda)
        return NULL;
    n = strlen(host);
    wda->host = malloc(n + 1);
    if (!wda->host) {
        free(wda);
        return NULL;
    }
    memcpy(wda->host, host, n + 1);
    wda->port = port;
    return wda;
}

void ph_wda_destroy(ph_wda *wda)
{
    if (!wda)
        return;
    free(wda->host);
    free(wda);
}

void ph_wda_set_send(ph_wda *wda, int (*send)(void *user, const uint8_t *data, size_t len),
                     void *user)
{
    if (!wda)
        return;
    wda->send = send;
    wda->user = user;
}

int ph_wda_create_session(ph_wda *wda)
{
    if (!wda)
        return -1;
    wda->session_id[0] = '\0';
    if (ph_wda_post(wda, "/session",
                    "{\"capabilities\":{\"alwaysMatch\":{\"platformName\":\"iOS\"}}}") != 0) {
        wda->session_id[0] = '\0';
        return -1;
    }
    return wda->session_id[0] ? 0 : -1;
}

static const char *json_space(const char *p)
{
    return p + strspn(p, " \t\r\n");
}

/* Returns just past the closing quote. The caller compares the raw contents
 * only for protocol member names and the ASCII session identifier. */
static const char *json_string(const char *p)
{
    if (*p++ != '"')
        return NULL;
    while (*p && *p != '"') {
        if ((unsigned char)*p < 32)
            return NULL;
        if (*p++ != '\\')
            continue;
        if (*p == 'u') {
            p++;
            for (int i = 0; i < 4; i++) {
                if (!*p || !strchr("0123456789abcdefABCDEF", *p++))
                    return NULL;
            }
        } else if (!*p || !strchr("\"\\/bfnrt", *p++)) {
            return NULL;
        }
    }
    return *p ? p + 1 : NULL;
}

static const char *json_number(const char *p)
{
    if (*p == '-')
        p++;
    if (*p == '0') {
        p++;
    } else {
        if (*p < '1' || *p > '9')
            return NULL;
        p += strspn(p, "0123456789");
    }
    if (*p == '.') {
        size_t digits = strspn(++p, "0123456789");
        if (!digits)
            return NULL;
        p += digits;
    }
    if (*p == 'e' || *p == 'E') {
        p++;
        if (*p == '+' || *p == '-')
            p++;
        size_t digits = strspn(p, "0123456789");
        if (!digits)
            return NULL;
        p += digits;
    }
    return p;
}

enum json_member { JSON_IGNORE, JSON_ROOT, JSON_VALUE, JSON_SESSION };

typedef struct json_response {
    char session[sizeof ((ph_wda *)0)->session_id];
} json_response;

static bool json_key(const char *start, const char *end, const char *key)
{
    return (size_t)(end - start) == strlen(key) && memcmp(start, key, strlen(key)) == 0;
}

static const char *json_value(const char *p, int depth, enum json_member member,
                              json_response *response)
{
    p = json_space(p);
    if (depth > 24)
        return NULL;
    if (member == JSON_SESSION) {
        if (strncmp(p, "null", 4) == 0)
            return p + 4;
        const char *end = json_string(p);
        if (!end)
            return NULL;
        size_t n = (size_t)(end - p - 2);
        if (!n || n >= sizeof response->session)
            return NULL;
        for (size_t i = 1; i <= n; i++) {
            if (!ascii_alnum(p[i]) && p[i] != '-' && p[i] != '_')
                return NULL;
        }
        if (response->session[0] &&
            (strlen(response->session) != n || memcmp(response->session, p + 1, n) != 0))
            return NULL;
        memcpy(response->session, p + 1, n);
        response->session[n] = '\0';
        return end;
    }
    if (*p == '{' || *p == '[') {
        bool object = *p == '{';
        char closing = object ? '}' : ']';
        p = json_space(p + 1);
        if (*p == closing)
            return p + 1;
        for (;;) {
            enum json_member child = JSON_IGNORE;
            if (object) {
                const char *after_key = json_string(p);
                if (!after_key)
                    return NULL;
                if ((member == JSON_ROOT || member == JSON_VALUE) &&
                    json_key(p, after_key, "\"sessionId\""))
                    child = JSON_SESSION;
                if (member == JSON_ROOT && json_key(p, after_key, "\"value\""))
                    child = JSON_VALUE;
                p = json_space(after_key);
                if (*p++ != ':')
                    return NULL;
            }
            p = json_value(p, depth + 1, child, response);
            if (!p)
                return NULL;
            p = json_space(p);
            if (*p == closing)
                return p + 1;
            if (*p++ != ',')
                return NULL;
            p = json_space(p);
        }
    }
    if (*p == '"')
        return json_string(p);
    if (strncmp(p, "true", 4) == 0 || strncmp(p, "null", 4) == 0)
        return p + 4;
    if (strncmp(p, "false", 5) == 0)
        return p + 5;
    return json_number(p);
}

static bool parse_response(const char *body, json_response *response)
{
    if (!body || *json_space(body) != '{')
        return false;
    const char *end = json_value(body, 0, JSON_ROOT, response);
    return end && !*json_space(end);
}

int ph_wda_note_response(ph_wda *wda, const char *http_body)
{
    json_response response = {0};
    if (!wda || !parse_response(http_body, &response) || !response.session[0])
        return -1;
    memcpy(wda->session_id, response.session, sizeof response.session);
    return 0;
}

int ph_wda_tap(ph_wda *wda, double x, double y)
{
    char path[320];
    char body[160];
    char xs[64], ys[64];
    int n;

    if (session_path(wda, path, sizeof path, "/wda/tap") != 0)
        return -1;
    if (!format_number(xs, sizeof xs, x) || !format_number(ys, sizeof ys, y))
        return -1;
    n = snprintf(body, sizeof body, "{\"x\":%s,\"y\":%s}", xs, ys);
    if (n < 0 || (size_t)n >= sizeof body)
        return -1;
    return ph_wda_post(wda, path, body);
}

int ph_wda_drag(ph_wda *wda, double x1, double y1, double x2, double y2, double seconds)
{
    char path[360];
    char body[256];
    char a[64], b[64], c[64], d[64], t[64];
    int n;

    if (session_path(wda, path, sizeof path, "/wda/dragfromtoforduration") != 0)
        return -1;
    if (!format_number(a, sizeof a, x1) || !format_number(b, sizeof b, y1)
        || !format_number(c, sizeof c, x2) || !format_number(d, sizeof d, y2)
        || !format_number(t, sizeof t, seconds))
        return -1;
    n = snprintf(body, sizeof body,
                 "{\"fromX\":%s,\"fromY\":%s,\"toX\":%s,\"toY\":%s,\"duration\":%s}", a, b, c, d,
                 t);
    if (n < 0 || (size_t)n >= sizeof body)
        return -1;
    return ph_wda_post(wda, path, body);
}

int ph_wda_pinch(ph_wda *wda, double cx, double cy, double scale)
{
    char path[320];
    char body[2048];
    char sx1[64], sy1[64], sx2[64], sy2[64], ex1[64], ex2[64];
    const double half = 100.0;
    int n;

    if (scale == 1.0)
        return 0;
    if (!(scale > 0.0))
        return -1;
    if (session_path(wda, path, sizeof path, "/actions") != 0)
        return -1;
    if (!format_number(sx1, sizeof sx1, cx - half) || !format_number(sy1, sizeof sy1, cy)
        || !format_number(sx2, sizeof sx2, cx + half) || !format_number(sy2, sizeof sy2, cy)
        || !format_number(ex1, sizeof ex1, cx - half * scale)
        || !format_number(ex2, sizeof ex2, cx + half * scale))
        return -1;
    n = snprintf(body, sizeof body,
                 "{\"actions\":["
                 "{\"type\":\"pointer\",\"id\":\"finger1\",\"parameters\":{\"pointerType\":\"touch\"},"
                 "\"actions\":["
                 "{\"type\":\"pointerMove\",\"duration\":0,\"x\":%s,\"y\":%s,\"origin\":\"viewport\"},"
                 "{\"type\":\"pointerDown\",\"button\":0},"
                 "{\"type\":\"pointerMove\",\"duration\":250,\"x\":%s,\"y\":%s,\"origin\":\"viewport\"},"
                 "{\"type\":\"pointerUp\",\"button\":0}]},"
                 "{\"type\":\"pointer\",\"id\":\"finger2\",\"parameters\":{\"pointerType\":\"touch\"},"
                 "\"actions\":["
                 "{\"type\":\"pointerMove\",\"duration\":0,\"x\":%s,\"y\":%s,\"origin\":\"viewport\"},"
                 "{\"type\":\"pointerDown\",\"button\":0},"
                 "{\"type\":\"pointerMove\",\"duration\":250,\"x\":%s,\"y\":%s,\"origin\":\"viewport\"},"
                 "{\"type\":\"pointerUp\",\"button\":0}]}"
                 "]}",
                 sx1, sy1, ex1, sy1, sx2, sy2, ex2, sy2);
    if (n < 0 || (size_t)n >= sizeof body)
        return -1;
    return ph_wda_post(wda, path, body);
}
