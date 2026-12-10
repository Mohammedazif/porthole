/* The iPhone app's link, end to end over loopback: the code, clipboard sync, and
 * two files queued through the local Send to port arriving in order, with progress
 * and one result each. Requires the local companion ports to be available. */
#include <SDL.h>

#include "core/host.h"
#include "core/metrics.h"
#include "core/sock.h"
#include "core/secure_link.h"
#include "broadcast/screen.h"
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/ssl.h>
#include <signal.h>
#include "core/upath.h"
#include "core/config.h"
#include "files/origin.h"
#include "files/paired_phones.h"
#include "files/inbox.h"
#include "files/places.h"
#include "session/devices.h"
#include "temp_path.h"

#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef _WIN32
#include <windows.h>
static void nap(int ms) { Sleep((DWORD)ms); }
#else
#include <time.h>
static void nap(int ms)
{
    struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&t, NULL);
}
#endif

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

static struct {
    int fd;
    SSL *ssl;
} links[4];
static char ticket[65];

void ph_host_name(char *out, size_t len)
{
    snprintf(out, len, "Porthole Test PC");
}

static SSL *peer_ssl(int fd)
{
    for (size_t i = 0; i < 4; i++)
        if (links[i].fd == fd && links[i].ssl)
            return links[i].ssl;
    return NULL;
}
static int read_peer(int fd, void *buf, int len, int flags)
{
    (void)flags;
    return SSL_read(peer_ssl(fd), buf, len);
}
static void close_peer(int fd)
{
    for (size_t i = 0; i < 4; i++)
        if (links[i].fd == fd && links[i].ssl) {
            SSL_free(links[i].ssl);
            links[i].ssl = NULL;
            break;
        }
    ph_sock_close(fd);
}
static int dial(unsigned short port)
{
    struct sockaddr_in addr;
    int fd = ph_sock_open();

    CHECK(fd >= 0);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    CHECK(connect(fd, (struct sockaddr *)&addr, sizeof addr) == 0);
    ph_sock_timeout(fd, 5);
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    CHECK(ctx && SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION));
    SSL *ssl = SSL_new(ctx);
    SSL_CTX_free(ctx);
    CHECK(ssl && SSL_set_fd(ssl, fd) && SSL_connect(ssl) == 1);
    unsigned char digest[32];
    unsigned count = 0;
    char pin[65];
    X509 *cert = SSL_get_peer_certificate(ssl);
    CHECK(cert && X509_digest(cert, EVP_sha256(), digest, &count) && count == 32);
    X509_free(cert);
    for (size_t i = 0; i < 32; i++)
        snprintf(pin + 2 * i, 3, "%02x", digest[i]);
    CHECK(!strcmp(pin, ph_tls_fingerprint()));
    for (size_t i = 0; i < 4; i++)
        if (!links[i].ssl) {
            links[i].fd = fd;
            links[i].ssl = ssl;
            return fd;
        }
    CHECK(false);
    return -1;
}

/* Reads one line; a failure names the caller's line. */
static void read_line_at(int fd, char *buf, size_t cap, int caller)
{
    size_t n = 0;
    while (n + 1 < cap) {
        char c;
        if (read_peer(fd, &c, 1, 0) != 1) {
            fprintf(stderr, "%s:%d: no line from the PC\n", __FILE__, caller);
            exit(1);
        }
        if (c == '\n')
            break;
        buf[n++] = c;
    }
    buf[n] = 0;
}
#define line(fd, buf, cap) read_line_at(fd, buf, cap, __LINE__)

static void say(int fd, const char *text)
{
    CHECK(SSL_write(peer_ssl(fd), text, (int)strlen(text)) == (int)strlen(text));
}

static void write_file(const char *path, size_t size)
{
    FILE *f = ph_fopen(path, "wb");
    CHECK(f);
    for (size_t i = 0; i < size; i++)
        fputc((int)(i * 7 % 251), f);
    CHECK(fclose(f) == 0);
}

/* Reads one PUSH and its bytes, checks them, and answers SAVED. */
static void take_push(int fd, const char *name, size_t size, bool update_controls)
{
    char head[256], want[256];
    size_t left = size, at = 0;

    line(fd, head, sizeof head);
    snprintf(want, sizeof want, "PUSH %zu %s", size, name);
    CHECK(!strcmp(head, want));
    while (left) {
        char chunk[4096];
        int got = (int)read_peer(fd, chunk, (int)(left < sizeof chunk ? left : sizeof chunk), 0);
        CHECK(got > 0);
        for (int i = 0; i < got; i++, at++)
            CHECK((unsigned char)chunk[i] == (unsigned char)(at * 7 % 251));
        left -= (size_t)got;
    }
    if (update_controls)
        say(fd, "INPUT 00000000-0000-0000-0000-000000000001 1 1\n");
    say(fd, "SAVED\n");
    if (update_controls) {
        line(fd, head, sizeof head);
        CHECK(!strcmp(head, "INPUT OK 00000000-0000-0000-0000-000000000001 1 1"));
    }
}

static void welcome(int fd, bool paired)
{
    char response[256];
    line(fd, response, sizeof response);
    CHECK(sscanf(response, "OK %64[0-9a-f]", ticket) == 1 && strlen(ticket) == 64);
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "SYNC READY"));
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "INPUT READY"));
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "SOUND READY"));
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "VOLUME READY"));
    say(fd, paired ? "FILES 2\nRESUME?\n" : "RESUME?\n");
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "RESUME 2"));
}

static int reconnect_phone(const char *token)
{
    int fd = dial(PH_PULL_PORT);
    char hello[64];
    snprintf(hello, sizeof hello, "HELLO %s\n", token);
    say(fd, hello);
    welcome(fd, strlen(token) != 8);
    return fd;
}

/* A saved iPhone that isn't selected, opened by the person: it asks to become
 * the active iPhone. */
static int ask_to_switch(const char *key)
{
    int fd = dial(PH_PULL_PORT);
    char hello[64], reply[32];
    snprintf(hello, sizeof hello, "HELLO %s\n", key);
    say(fd, hello);
    line(fd, reply, sizeof reply);
    CHECK(!strcmp(reply, "PAIR OTHER"));
    say(fd, "USE\n");
    return fd;
}

/* The person is asked by the iPhone's saved name. */
static unsigned wait_for_switch_request_named(ph_origin *origin, const char *expected)
{
    unsigned serial = 0;
    char name[64] = "";
    for (int attempt = 0; attempt < 500 && !ph_origin_switch_request(origin, &serial, name, sizeof name);
         attempt++)
        nap(10);
    CHECK(ph_origin_switch_request(origin, &serial, name, sizeof name) && !strcmp(name, expected));
    return serial;
}

static unsigned wait_for_switch_request(ph_origin *origin)
{
    return wait_for_switch_request_named(origin, "Work iPhone");
}

static void expect_selected(ph_origin *origin, const char *id)
{
    char selected[65];
    CHECK(ph_origin_selected_id(origin, selected) && !strcmp(selected, id));
}

static void expect_switched(int fd)
{
    char reply[32];
    line(fd, reply, sizeof reply);
    CHECK(!strcmp(reply, "SWITCHED"));
    CHECK(read_peer(fd, reply, 1, 0) <= 0);
    close_peer(fd);
}

static void expect_rejected_credential(const char *credential, const char *reason);

/* Saved iPhones keep their pairing while another one is active. One the person
 * opens takes over at once when nothing would stop; while a screen is shared,
 * the PC asks first. */
static void test_switch_request(ph_origin *origin, const char *first_key, const char *second_key,
                                const char *first_id, const char *second_id)
{
    char reply[32];
    unsigned selection = ph_origin_selection_serial(origin);
    int first = reconnect_phone(first_key);
    ph_origin_screen_live(origin, ph_origin_generation(origin, NULL), true);

    /* Known only as "iPhone", it is looked up on the network first; loopback
     * has no answer, so the prompt keeps that name. */
    int second = ask_to_switch(second_key);
    line(second, reply, sizeof reply);
    CHECK(!strcmp(reply, "WAIT"));
    ph_origin_answer_switch(origin, wait_for_switch_request_named(origin, "iPhone"), false);
    line(second, reply, sizeof reply);
    CHECK(!strcmp(reply, "PAIR BUSY"));
    close_peer(second);
    CHECK(ph_origin_rename_phone(origin, second_id, "Work iPhone"));

    second = ask_to_switch(second_key);
    line(second, reply, sizeof reply);
    CHECK(!strcmp(reply, "WAIT"));
    ph_origin_answer_switch(origin, wait_for_switch_request(origin), false);
    line(second, reply, sizeof reply);
    CHECK(!strcmp(reply, "PAIR BUSY"));
    close_peer(second);
    CHECK(!ph_origin_switch_request(origin, NULL, NULL, 0));
    expect_selected(origin, first_id);
    CHECK(ph_origin_selection_serial(origin) == selection);

    /* An iPhone that stops waiting takes its request back. */
    second = ask_to_switch(second_key);
    line(second, reply, sizeof reply);
    CHECK(!strcmp(reply, "WAIT"));
    wait_for_switch_request(origin);
    close_peer(second);
    for (int attempt = 0; attempt < 200 && ph_origin_switch_request(origin, NULL, NULL, 0); attempt++)
        nap(10);
    CHECK(!ph_origin_switch_request(origin, NULL, NULL, 0));
    expect_selected(origin, first_id);

    second = ask_to_switch(second_key);
    line(second, reply, sizeof reply);
    CHECK(!strcmp(reply, "WAIT"));
    ph_origin_answer_switch(origin, wait_for_switch_request(origin), true);
    expect_switched(first);
    welcome(second, true);
    expect_selected(origin, second_id);
    CHECK(ph_origin_selection_serial(origin) != selection);

    /* Nothing shared now: the first iPhone takes over without asking. */
    first = ask_to_switch(first_key);
    welcome(first, true);
    expect_switched(second);
    expect_selected(origin, first_id);
    close_peer(first);

    /* Reconnecting on its own, a saved iPhone leaves the active one alone. */
    expect_rejected_credential(second_key, "OTHER");
    expect_selected(origin, first_id);

    /* As before: the second iPhone connected last, the first is selected. */
    second = ask_to_switch(second_key);
    welcome(second, true);
    CHECK(ph_origin_choose_phone(origin, first_id));
    expect_switched(second);
}

static void test_control_verification(ph_origin *origin, int fd)
{
    const char id[] = "c9dea7da-5298-4b1f-a099-f23a47d3689a";
    const char code[] = "2021109678345219";
    char message[96], reply[96];
    say(fd, "IV?\n");
    line(fd, reply, sizeof reply);
    CHECK(!strcmp(reply, "IV READY"));
    CHECK(!ph_origin_controls_verified(origin));

    snprintf(message, sizeof message, "IV BEGIN %s\n", id);
    say(fd, message);
    for (int i = 0; i < 100 && !ph_origin_verifying_controls(origin); i++)
        nap(10);
    CHECK(ph_origin_issue_control_proof(origin, code));
    CHECK(ph_origin_control_proof_current(origin, code));
    CHECK(!ph_origin_issue_control_proof(origin, code));
    snprintf(message, sizeof message, "IV PROOF %s %s\n", id, code);
    say(fd, message);
    line(fd, reply, sizeof reply);
    snprintf(message, sizeof message, "IV OK %s", id);
    CHECK(!strcmp(reply, message));
    CHECK(ph_origin_controls_verified(origin));
    CHECK(!ph_origin_control_proof_current(origin, code));

    snprintf(message, sizeof message, "IV CANCEL %s\n", id);
    say(fd, message);
    line(fd, reply, sizeof reply);
    CHECK(!strcmp(reply, "IV RESET") && !ph_origin_controls_verified(origin));
    snprintf(message, sizeof message, "IV PROOF %s %s\n", id, code);
    say(fd, message);
    line(fd, reply, sizeof reply);
    snprintf(message, sizeof message, "IV FAILED %s", id);
    CHECK(!strcmp(reply, message) && !ph_origin_controls_verified(origin));
}

static void expect_result(ph_origin *o, int expected)
{
    for (int i = 0; i < 100; i++) {
        int result = ph_origin_take_push(o, NULL, 0);
        if (result) {
            CHECK(result == expected);
            return;
        }
        nap(20);
    }
    CHECK(false);
}
static void test_resume_send(ph_origin *o, const char *path, const char *token)
{
    char first[300], second[300], chunk[256];
    CHECK(!ph_origin_companion_connected(o));
    CHECK(ph_origin_put_file(o, path));
    CHECK(ph_origin_push_waiting(o));
    const char *duplicate = ph_origin_queue_file(o, path);
    CHECK(duplicate && !strcmp(duplicate, "This file is already in the send queue."));
    int fd = reconnect_phone(token);
    line(fd, first, sizeof first);
    CHECK(!strncmp(first, "PUSH2 ", 6));
    char id[33], response[100];
    CHECK(sscanf(first, "PUSH2 %32s", id) == 1);
    ph_origin_send retry;
    CHECK(ph_origin_take_send(o, &retry) == PH_SEND_QUEUED);
    CHECK(ph_origin_take_send(o, &retry) == PH_SEND_ACTIVE);
    CHECK(!strcmp(retry.id, id) && strlen(retry.digest) == 64);
    snprintf(response, sizeof response, "PENDING %s\nOFFSET %s 0\n", id, id);
    say(fd, response);
    CHECK(read_peer(fd, chunk, 251, 0) > 0);
    close_peer(fd);
    expect_result(o, 2);
    char moved[1024];
    CHECK(snprintf(moved, sizeof moved, "%s.moved", path) < (int)sizeof moved);
    CHECK(ph_rename(path, moved) == 0);
    memcpy(retry.path, moved, strlen(moved) + 1);
    fd = reconnect_phone(token);
    CHECK(ph_origin_retry_file(o, &retry, false));
    line(fd, second, sizeof second);
    CHECK(!strcmp(first, second));
    snprintf(response, sizeof response, "OFFSET %s 251\n", id);
    say(fd, response);
    for (size_t i = 251; i < 1234;) {
        int n = (int)read_peer(fd, chunk, (int)SDL_min(sizeof chunk, 1234 - i), 0);
        CHECK(n > 0);
        for (int j = 0; j < n; j++, i++)
            CHECK((unsigned char)chunk[j] == i * 7 % 251);
    }
    close_peer(fd);
    expect_result(o, 2);
    fd = reconnect_phone(token);
    CHECK(ph_origin_retry_file(o, &retry, false));
    line(fd, second, sizeof second);
    CHECK(!strcmp(first, second));
    snprintf(response, sizeof response, "SAVED %s\n", id);
    say(fd, response);
    expect_result(o, 1);
    CHECK(ph_rename(moved, path) == 0);
    CHECK(ph_origin_put_file(o, path));
    line(fd, second, sizeof second);
    CHECK(strcmp(first, second));
    close_peer(fd);
    expect_result(o, 2);
    write_file(path, 1200);
    fd = reconnect_phone(token);
    CHECK(ph_origin_put_file(o, path));
    expect_result(o, 4);
    CHECK(ph_origin_restart_file(o, path));
    line(fd, first, sizeof first);
    CHECK(strcmp(first, second));
    close_peer(fd);
    expect_result(o, 2);
}
static int open_channel(int port, const char *credential)
{
    int fd = dial((unsigned short)port);
    char linebuf[96];
    snprintf(linebuf, sizeof linebuf, "AUTH %s\n", credential);
    say(fd, linebuf);
    return fd;
}
static int authenticated_channel(int port, const char *credential)
{
    char answer[6];
    int fd = open_channel(port, credential);
    line(fd, answer, sizeof answer);
    CHECK(!strcmp(answer, "OK"));
    return fd;
}
static int channel(int port) { return authenticated_channel(port, ticket); }
static bool verify_ticket(void *origin, const char *key)
{
    return ph_origin_authorize(origin, key);
}

static bool verify_broadcast_key(void *origin, const char *key)
{
    return ph_origin_generation(origin, key) != 0;
}

static atomic_int screen_audio_frames;
static atomic_int screen_end_notices;
static atomic_int screen_orientation;
static _Atomic uint64_t screen_audio_time, screen_video_time;

static void accept_screen_video(void *user, const uint8_t *video, size_t len, bool keyframe, uint64_t pts_ns)
{
    (void)user;
    if (keyframe && len == 2 && video[0] == 0x65)
        atomic_store(&screen_video_time, pts_ns);
}

static void accept_screen_audio(void *user, const uint8_t *pcm, size_t len, uint64_t pts_ns)
{
    (void)user;
    if (len == 4 && memcmp(pcm, "TEST", 4) == 0) {
        atomic_store(&screen_audio_time, pts_ns);
        atomic_fetch_add(&screen_audio_frames, 1);
    }
}

static void accept_screen_end(void *user)
{
    (void)user;
    atomic_fetch_add(&screen_end_notices, 1);
}

static void accept_screen_orientation(void *user, const uint8_t *data, size_t len)
{
    (void)user;
    if (len == 1)
        atomic_store(&screen_orientation, data[0]);
}

static void test_screen_channel(ph_origin *origin)
{
    ph_screen_callbacks cb = {.user = origin, .authorize = verify_ticket,
                              .video = accept_screen_video, .audio = accept_screen_audio,
                              .orientation = accept_screen_orientation,
                              .ended = accept_screen_end};
    ph_screen *server = ph_screen_start(&cb);
    CHECK(server);
    int fd = open_channel(PH_SCREEN_PORT,
                          "0000000000000000000000000000000000000000000000000000000000000000");
    char ack;
    CHECK(read_peer(fd, &ack, 1, 0) <= 0);
    close_peer(fd);
    fd = channel(PH_SCREEN_PORT);
    say(fd, "PSCR 1\n");
    unsigned char frame[] = {0, 0, 0, 2, 2, 0x65, 0x07};
    CHECK(SSL_write(peer_ssl(fd), frame, sizeof frame) == sizeof frame);
    CHECK(read_peer(fd, &ack, 1, 0) == 1 && ack == 'A');
    /* Leave the authenticated connection open after a frame. The receiver
     * must close it before our own 16-second receive timeout. */
    ph_sock_timeout(fd, 16);
    ERR_clear_error();
    uint64_t started = ph_metrics_now_ms();
    int result = read_peer(fd, &ack, 1, 0);
    CHECK(result <= 0 && SSL_get_error(peer_ssl(fd), result) != SSL_ERROR_WANT_READ);
    CHECK(ph_metrics_now_ms() - started < 15500);
    close_peer(fd);
    fd = channel(PH_SCREEN_PORT);
    say(fd, "PSCR 2\n");
    const uint8_t audio[] = {0, 0, 0, 4, 3, 'T', 'E', 'S', 'T'};
    CHECK(SSL_write(peer_ssl(fd), audio, sizeof audio) == sizeof audio);
    CHECK(read_peer(fd, &ack, 1, 0) == 1 && ack == 'A');
    CHECK(atomic_load(&screen_audio_frames) == 0);
    CHECK(SSL_write(peer_ssl(fd), frame, sizeof frame) == sizeof frame);
    CHECK(read_peer(fd, &ack, 1, 0) == 1 && ack == 'A');
    CHECK(SSL_write(peer_ssl(fd), audio, sizeof audio) == sizeof audio);
    CHECK(read_peer(fd, &ack, 1, 0) == 1 && ack == 'A');
    CHECK(atomic_load(&screen_audio_frames) == 1 && !atomic_load(&screen_audio_time));
    close_peer(fd);
    fd = channel(PH_SCREEN_PORT);
    say(fd, "PSCR 3\n");
    const uint8_t timed_frame[] = {0, 0, 0, 2, 2, 0, 0, 0, 1, 0x87, 0x65, 0x43, 0x21, 0x65, 0x07};
    const uint8_t timed_audio[] = {0, 0, 0, 4, 3, 0, 0, 0, 1, 0x88, 0x65, 0x43, 0x21, 'T', 'E', 'S', 'T'};
    CHECK(SSL_write(peer_ssl(fd), timed_frame, sizeof timed_frame) == sizeof timed_frame);
    CHECK(read_peer(fd, &ack, 1, 0) == 1 && ack == 'A');
    CHECK(atomic_load(&screen_video_time) == 0x187654321ULL);
    CHECK(SSL_write(peer_ssl(fd), timed_audio, sizeof timed_audio) == sizeof timed_audio);
    CHECK(read_peer(fd, &ack, 1, 0) == 1 && ack == 'A');
    CHECK(atomic_load(&screen_audio_frames) == 2 && atomic_load(&screen_audio_time) == 0x188654321ULL);
    CHECK(atomic_load(&screen_end_notices) == 0);
    const uint8_t end[] = {0, 0, 0, 0, 4};
    CHECK(SSL_write(peer_ssl(fd), end, sizeof end) == sizeof end);
    CHECK(read_peer(fd, &ack, 1, 0) == 1 && ack == 'E');
    CHECK(atomic_load(&screen_end_notices) == 1);
    close_peer(fd);
    fd = channel(PH_SCREEN_PORT);
    say(fd, "PSCR 4\n");
    const uint8_t heartbeat[] = {0, 0, 0, 0, 5};
    const uint8_t orientation[] = {0, 0, 0, 1, 5, 0, 0, 0, 1, 0x87, 0x65, 0x43, 0x21, 6};
    CHECK(SSL_write(peer_ssl(fd), heartbeat, sizeof heartbeat) == sizeof heartbeat);
    CHECK(read_peer(fd, &ack, 1, 0) == 1 && ack == 'A' && !atomic_load(&screen_orientation));
    CHECK(SSL_write(peer_ssl(fd), orientation, sizeof orientation) == sizeof orientation);
    CHECK(read_peer(fd, &ack, 1, 0) == 1 && ack == 'A' && atomic_load(&screen_orientation) == 6);
    CHECK(SSL_write(peer_ssl(fd), timed_frame, sizeof timed_frame) == sizeof timed_frame);
    CHECK(read_peer(fd, &ack, 1, 0) == 1 && ack == 'A');
    CHECK(SSL_write(peer_ssl(fd), end, sizeof end) == sizeof end);
    CHECK(read_peer(fd, &ack, 1, 0) == 1 && ack == 'E');
    close_peer(fd);
    ph_screen_stop(server);
}
static void test_chunked_send(ph_origin *origin, int fd, const char *path)
{
    char reply[256], transfer[33], command[128];
    say(fd, "FILES 3\nINBOX?\n");
    line(fd, reply, sizeof reply);
    CHECK(!strcmp(reply, "INBOX 3"));
    CHECK(ph_origin_put_file(origin, path));
    line(fd, reply, sizeof reply);
    CHECK(sscanf(reply, "PUSH3 %32s", transfer) == 1);
    snprintf(command, sizeof command,
             "OFFSET %s 0\nINPUT 00000000-0000-0000-0000-000000000009 0 1\n", transfer);
    say(fd, command);
    unsigned long long count = 0;
    bool acknowledged = false;
    while (count < 300000) {
        line(fd, reply, sizeof reply);
        if (!strcmp(reply, "INPUT OK 00000000-0000-0000-0000-000000000009 0 1")) {
            acknowledged = true;
            continue;
        }
        int length;
        CHECK(sscanf(reply, "CHUNK %d", &length) == 1 && length > 0 && length <= 65536);
        char chunk[4096];
        while (length > 0) {
            int got = (int)read_peer(fd, chunk, length < (int)sizeof chunk ? length : (int)sizeof chunk, 0);
            CHECK(got > 0);
            for (int i = 0; i < got; i++, count++)
                CHECK((unsigned char)chunk[i] == count * 7 % 251);
            length -= got;
        }
    }
    CHECK(count == 300000 && acknowledged);
    snprintf(command, sizeof command, "SAVED %s\n", transfer);
    say(fd, command);
    expect_result(origin, 1);
}

/* Cancelled on the iPhone partway: the PC says ENDPUSH between segments,
 * keeps the link, and records it as cancelled (not continued later). */
static void test_chunked_stop(ph_origin *origin, int fd, const char *path, bool stop_at_end)
{
    char reply[256], transfer[33], command[128];
    CHECK(ph_origin_put_file(origin, path));
    line(fd, reply, sizeof reply);
    CHECK(sscanf(reply, "PUSH3 %32s", transfer) == 1);
    snprintf(command, sizeof command, "OFFSET %s 0\n", transfer);
    say(fd, command);
    bool stopped = false, ended = false;
    unsigned received = 0;
    while (!ended) {
        line(fd, reply, sizeof reply);
        if (!strncmp(reply, "ENDPUSH ", 8)) {
            CHECK(stopped && !strcmp(reply + 8, transfer));
            ended = true;
            continue;
        }
        int length;
        CHECK(sscanf(reply, "CHUNK %d", &length) == 1 && length > 0 && length <= 65536);
        received += (unsigned)length;
        char chunk[4096];
        while (length > 0) {
            int got = (int)read_peer(fd, chunk, length < (int)sizeof chunk ? length : (int)sizeof chunk, 0);
            CHECK(got > 0);
            length -= got;
        }
        if (!stopped && (!stop_at_end || received == 300000)) {
            snprintf(command, sizeof command, "STOP %s\n", transfer);
            say(fd, command);
            stopped = true;
        }
    }
    expect_result(origin, PH_SEND_CANCELED);
}

/* A drag while a file goes to the iPhone: the file pauses (PAUSEPUSH), the
 * drag goes through, and the file continues from where it stopped. */
static void test_chunked_yield(ph_origin *origin, int fd, const char *path, const char *dir)
{
    char reply[256], transfer[33], again[33], command[128];
    CHECK(ph_origin_put_file(origin, path));
    line(fd, reply, sizeof reply);
    CHECK(sscanf(reply, "PUSH3 %32s", transfer) == 1);
    snprintf(command, sizeof command, "OFFSET %s 0\n", transfer);
    say(fd, command);
    unsigned long long got = 0;
    bool asked = false, paused = false;
    while (!paused) {
        line(fd, reply, sizeof reply);
        if (!strncmp(reply, "PAUSEPUSH ", 10)) {
            CHECK(asked && !strcmp(reply + 10, transfer));
            paused = true;
            break;
        }
        int length;
        CHECK(sscanf(reply, "CHUNK %d", &length) == 1 && length > 0);
        char chunk[4096];
        while (length > 0) {
            int n = (int)read_peer(fd, chunk, length < (int)sizeof chunk ? length : (int)sizeof chunk, 0);
            CHECK(n > 0);
            length -= n;
            got += (unsigned long long)n;
        }
        if (!asked) {
            CHECK(ph_origin_ask(origin, 0x4321, 1.0, NULL, NULL, NULL, dir));
            asked = true;
        }
    }
    line(fd, reply, sizeof reply);
    CHECK(!strncmp(reply, "PULL ", 5));
    say(fd, "MISS photo-access-required\n");
    line(fd, reply, sizeof reply);
    CHECK(sscanf(reply, "PUSH3 %32s", again) == 1 && !strcmp(again, transfer));
    snprintf(command, sizeof command, "OFFSET %s %llu\n", transfer, got);
    say(fd, command);
    while (got < 8000000) {
        line(fd, reply, sizeof reply);
        int length;
        CHECK(sscanf(reply, "CHUNK %d", &length) == 1 && length > 0);
        char chunk[4096];
        while (length > 0) {
            int n = (int)read_peer(fd, chunk, length < (int)sizeof chunk ? length : (int)sizeof chunk, 0);
            CHECK(n > 0);
            length -= n;
            got += (unsigned long long)n;
        }
    }
    CHECK(got == 8000000);
    snprintf(command, sizeof command, "SAVED %s\n", transfer);
    say(fd, command);
    expect_result(origin, 1);
    char path_out[256];
    CHECK(ph_origin_take(origin, path_out, sizeof path_out) == PH_ORIGIN_PHOTO_ACCESS_REQUIRED);
}

static bool receive_profile(void *user, const char *credential, char out[65])
{
    return ph_origin_receive_profile(user, credential, out);
}

static bool verify_inbox_key(void *origin, const char *key)
{
    return ph_origin_inbox_generation(origin, key) != 0;
}

static void test_resume_receive(const char *dir, ph_origin *origin, const char *key)
{
    const char *header =
        "PSHR 3 1\nITEM 0123456789abcdef0123456789abcdef "
        "72399361da6a7754fec986dca5b7cbaf1c810a28ded4abaf56b2106d06cb78b0 10 inbox.txt\n";
    CHECK(ph_place_set_save_dir(dir));
    ph_inbox_callbacks callbacks = {
        .user = origin, .authorize = verify_inbox_key, .profile = receive_profile};
    ph_inbox *inbox = ph_inbox_start(dir, &callbacks);
    CHECK(inbox);
    char response[100], path[1200];
    int fd = authenticated_channel(PH_INBOX_PORT, key);
    say(fd, header);
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "OFFSET 0"));
    say(fd, "abc");
    close_peer(fd);
    fd = authenticated_channel(PH_INBOX_PORT, key);
    say(fd, header);
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "OFFSET 3"));
    say(fd, "defghij");
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "OK"));
    close_peer(fd);
    fd = authenticated_channel(PH_INBOX_PORT, key);
    say(fd, header);
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "SAVED"));
    say(fd, "DONE\n");
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "BYE"));
    snprintf(path, sizeof path, "%s/inbox.txt", dir);
    FILE *f = ph_fopen(path, "rb");
    CHECK(f && fread(response, 1, 10, f) == 10 && !memcmp(response, "abcdefghij", 10));
    fclose(f);
    snprintf(path, sizeof path, "%s/2-inbox.txt", dir);
    CHECK(!ph_path_exists(path));
    close_peer(fd);
    ph_inbox_stop(inbox);
}

/* Version 4: the checksum comes after the bytes, also after a resume. */
static void test_resume_receive_sum_after(const char *dir, ph_origin *origin, const char *key)
{
    const char *header = "PSHR 4 1\nITEM 00112233445566778899aabbccddeeff FILE 10 after.txt\n";
    const char *sum = "SUM 72399361da6a7754fec986dca5b7cbaf1c810a28ded4abaf56b2106d06cb78b0\n";
    CHECK(ph_place_set_save_dir(dir));
    ph_inbox_callbacks callbacks = {
        .user = origin, .authorize = verify_inbox_key, .profile = receive_profile};
    ph_inbox *inbox = ph_inbox_start(dir, &callbacks);
    CHECK(inbox);
    char response[100], path[1200];
    int fd = authenticated_channel(PH_INBOX_PORT, key);
    say(fd, header);
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "OFFSET 0"));
    say(fd, "abcd");
    close_peer(fd);
    fd = authenticated_channel(PH_INBOX_PORT, key);
    say(fd, header);
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "OFFSET 4"));
    say(fd, "efghij");
    say(fd, sum);
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "OK"));
    say(fd, "DONE\n");
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "BYE"));
    close_peer(fd);
    snprintf(path, sizeof path, "%s/after.txt", dir);
    FILE *f = ph_fopen(path, "rb");
    CHECK(f && fread(response, 1, 10, f) == 10 && !memcmp(response, "abcdefghij", 10));
    fclose(f);
    /* A wrong checksum is refused, and nothing is saved. */
    fd = authenticated_channel(PH_INBOX_PORT, key);
    say(fd, "PSHR 4 1\nITEM 00112233445566778899aabbccddeef0 FILE 10 wrong.txt\n");
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "OFFSET 0"));
    say(fd, "abcdefghiX");
    say(fd, sum);
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "ERROR"));
    close_peer(fd);
    snprintf(path, sizeof path, "%s/wrong.txt", dir);
    CHECK(!ph_path_exists(path));
    /* Cancelled on the iPhone: DROP deletes what arrived, so it starts over. */
    const char *dropped = "PSHR 4 1\nITEM 00112233445566778899aabbccddeef1 FILE 10 dropped.txt\n";
    fd = authenticated_channel(PH_INBOX_PORT, key);
    say(fd, dropped);
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "OFFSET 0"));
    say(fd, "abcd");
    close_peer(fd);
    fd = authenticated_channel(PH_INBOX_PORT, key);
    say(fd, "PSHR 4 1\nDROP 00112233445566778899aabbccddeef1\n");
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "DROPPED"));
    say(fd, "DONE\n");
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "BYE"));
    close_peer(fd);
    fd = authenticated_channel(PH_INBOX_PORT, key);
    say(fd, dropped);
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "OFFSET 0"));
    close_peer(fd);
    /* Cancelled on the PC mid-file: the iPhone hears CANCELLED, and a retry
     * of the same file is refused rather than started again. */
    const char *stopped = "PSHR 4 1\nITEM 00112233445566778899aabbccddeef2 FILE 10 stopped.txt\n";
    uint64_t earlier_batch = ph_inbox_active_batch(inbox);
    fd = authenticated_channel(PH_INBOX_PORT, key);
    say(fd, stopped);
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "OFFSET 0"));
    say(fd, "abc");
    uint64_t batch = ph_inbox_active_batch(inbox);
    CHECK(batch && batch != earlier_batch);
    CHECK(!ph_inbox_cancel_batch(inbox, earlier_batch, NULL));
    CHECK(!ph_inbox_cancel_batch(inbox, batch, "00112233445566778899aabbccddeef1"));
    CHECK(ph_inbox_cancel_batch(inbox, batch, "00112233445566778899aabbccddeef2"));
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "CANCELLED"));
    close_peer(fd);
    fd = authenticated_channel(PH_INBOX_PORT, key);
    say(fd, stopped);
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "CANCELLED"));
    close_peer(fd);
    snprintf(path, sizeof path, "%s/stopped.txt", dir);
    CHECK(!ph_path_exists(path));
    ph_inbox_stop(inbox);
}

static void expect_rejected_credential(const char *credential, const char *reason)
{
    char hello[64], reply[32];
    int fd = dial(PH_PULL_PORT);
    snprintf(hello, sizeof hello, "HELLO %s\n", credential);
    say(fd, hello);
    line(fd, reply, sizeof reply);
    CHECK(!strncmp(reply, "PAIR ", 5));
    CHECK(!reason || !strcmp(reply + 5, reason));
    close_peer(fd);
}

static void reject_credential(const char *credential)
{
    expect_rejected_credential(credential, NULL);
}

static atomic_int probes_seen;
static void note_probe(void *user, const char *id, ph_inbox_folder folder)
{
    (void)user;
    (void)folder;
    if (strlen(id) == 16)
        atomic_fetch_add(&probes_seen, 1);
}

static int entries(const char *dir)
{
    int n = 0;
#ifndef _WIN32
    DIR *d = opendir(dir);
    CHECK(d);
    for (struct dirent *e; (e = readdir(d));)
        n += strcmp(e->d_name, ".") && strcmp(e->d_name, "..");
    closedir(d);
#else
    (void)dir;
#endif
    return n;
}

/* Connection check through the inbox: answered, nothing stored, and only for an
 * authorized phone. */
static void test_inbox_probe(const char *dir, ph_origin *origin, const char *key)
{
    char folder[1200], response[100];
    snprintf(folder, sizeof folder, "%s/probe-folder", dir);
    CHECK(ph_mkdir(folder) == 0);
    CHECK(ph_place_set_save_dir(folder));
    atomic_store(&probes_seen, 0);
    ph_inbox_callbacks callbacks = {.user = origin, .authorize = verify_inbox_key,
                                    .profile = receive_profile, .probe = note_probe};
    ph_inbox *inbox = ph_inbox_start(dir, &callbacks);
    CHECK(inbox);
    int before = entries(dir);
    CHECK(ph_inbox_folder_ready(inbox) == PH_INBOX_FOLDER_OK);
    int fd = authenticated_channel(PH_INBOX_PORT, key);
    say(fd, "PROBE 1 00000000000000aa\n");
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "READY 00000000000000aa"));
    close_peer(fd);
    CHECK(entries(dir) == before && entries(folder) == 0);
    CHECK(atomic_load(&probes_seen) == 1);
    /* The folder went away: the iPhone hears why. */
    CHECK(ph_rmdir(folder) == 0);
    CHECK(ph_inbox_folder_ready(inbox) == PH_INBOX_FOLDER_UNAVAILABLE);
    fd = authenticated_channel(PH_INBOX_PORT, key);
    say(fd, "PROBE 1 00000000000000ab\n");
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "NOTREADY 00000000000000ab folder"));
    close_peer(fd);
    CHECK(!ph_path_exists(folder));
    /* A malformed probe is not a hello either. */
    fd = authenticated_channel(PH_INBOX_PORT, key);
    say(fd, "PROBE 2 00000000000000ac\n");
    CHECK(read_peer(fd, response, 1, 0) <= 0);
    close_peer(fd);
    /* Without the file ticket there is no answer. */
    char wrong[65];
    memset(wrong, 'a', 64);
    wrong[64] = 0;
    fd = open_channel(PH_INBOX_PORT, wrong);
    say(fd, "PROBE 1 00000000000000ad\n");
    CHECK(read_peer(fd, response, 1, 0) <= 0);
    close_peer(fd);
    CHECK(atomic_load(&probes_seen) == 2);
    CHECK(ph_place_set_save_dir(dir));
    ph_inbox_stop(inbox);
    CHECK(!ph_inbox_parse_probe("PROBE 1 00000000000000AA", response));
    CHECK(!ph_inbox_parse_probe("PROBE 1 00000000000000aa x", response));
    CHECK(ph_inbox_parse_probe("PROBE 1 0123456789abcdef", response) &&
          !strcmp(response, "0123456789abcdef"));
}

/* Connection check on the companion link: asked only after CHECK 1, once. */
static void test_connection_check(ph_origin *o, int phone)
{
    char reply[128];
    CHECK(!ph_origin_check_capable(o));
    CHECK(!ph_origin_ask_check(o, "0123456789abcdef", "RS"));
    uint64_t context = ph_origin_check_context(o);
    say(phone, "CHECK 1\n");
    for (int i = 0; i < 200 && !ph_origin_check_capable(o); i++)
        nap(10);
    CHECK(ph_origin_check_capable(o) && ph_origin_check_context(o) == context);
    CHECK(!ph_origin_ask_check(o, "0123456789ABCDEF", "RS"));
    CHECK(!ph_origin_ask_check(o, "0123456789abcdef", "X"));
    CHECK(!ph_origin_ask_check(o, "0123456789abcde", "R"));
    CHECK(ph_origin_ask_check(o, "0123456789abcdef", "RS"));
    line(phone, reply, sizeof reply);
    CHECK(!strcmp(reply, "CHECK? 0123456789abcdef RS"));
    say(phone, "CHECK 0123456789abcdef RECEIVE ok SEND unreachable\n");
    bool got = false;
    for (int i = 0; i < 200 && !(got = ph_origin_take_check(o, reply, sizeof reply)); i++)
        nap(10);
    CHECK(got && !strcmp(reply, "CHECK 0123456789abcdef RECEIVE ok SEND unreachable"));
    CHECK(!ph_origin_take_check(o, reply, sizeof reply));
}

static void test_extension_keys(const char *dir, ph_origin *origin, const char *key)
{
    char reply[96], screen[65], share[65], profile[65];
    int phone = reconnect_phone(key);
    say(phone, "SCREEN? 2\nSHARE?\n");
    line(phone, reply, sizeof reply);
    CHECK(!strcmp(reply, "SCREEN 2"));
    line(phone, reply, sizeof reply);
    CHECK(sscanf(reply, "SCREENKEY %64[0-9a-f]", screen) == 1 && strlen(screen) == 64);
    line(phone, reply, sizeof reply);
    CHECK(sscanf(reply, "SHAREKEY %64[0-9a-f]", share) == 1 && strlen(share) == 64);
    CHECK(strcmp(screen, share) && strcmp(screen, ticket) && strcmp(share, ticket));
    close_peer(phone);
    for (int attempt = 0; attempt < 100 && ph_origin_authorize(origin, ticket); attempt++)
        nap(10);
    CHECK(!ph_origin_authorize(origin, ticket));
    CHECK(ph_origin_generation(origin, screen));
    CHECK(ph_origin_receive_profile(origin, share, profile));
    CHECK(!ph_origin_generation(origin, share) && !ph_origin_receive_profile(origin, screen, profile));
    test_resume_receive(dir, origin, share);
    test_resume_receive_sum_after(dir, origin, share);
    test_inbox_probe(dir, origin, share);
    ph_screen_callbacks callbacks = {.user = origin, .authorize = verify_broadcast_key};
    ph_screen *server = ph_screen_start(&callbacks);
    CHECK(server);
    int fd = open_channel(PH_SCREEN_PORT, screen);
    line(fd, reply, sizeof reply);
    CHECK(!strcmp(reply, "OK"));
    say(fd, "PSCR 2\n");
    const unsigned char frame[] = {0, 0, 0, 2, 2, 0x65, 0x07};
    CHECK(SSL_write(peer_ssl(fd), frame, sizeof frame) == sizeof frame);
    CHECK(read_peer(fd, reply, 1, 0) == 1 && reply[0] == 'A');
    ph_origin_forget(origin);
    CHECK(!ph_origin_generation(origin, screen) && !ph_origin_receive_profile(origin, share, profile));
    CHECK(read_peer(fd, reply, 1, 0) <= 0);
    close_peer(fd);
    ph_screen_stop(server);
}

/* What the PC derives as a saved phone's upload grant. */
static void inbox_grant(const char *key, char out[65])
{
    unsigned char digest[32];
    unsigned size = 0;
    const char *purpose = "Porthole file inbox v1";
    CHECK(HMAC(EVP_sha256(), key, 32, (const unsigned char *)purpose, strlen(purpose), digest, &size) &&
          size == 32);
    for (int i = 0; i < 32; i++)
        snprintf(out + 2 * i, 3, "%02x", digest[i]);
}

static bool verify_any_grant(void *origin, const char *grant)
{
    char id[65];
    return ph_origin_inbox_phone(origin, grant, id) != 0;
}

static bool revoke_grant(void *origin, const char *grant)
{
    char name[64], hint[96];
    return ph_origin_revoke_inbox(origin, grant, name, hint);
}


/* Sends the iPhone's device tag and waits until the PC has read it. */
static void send_device_tag(int fd, const char *tag)
{
    char text[64];
    snprintf(text, sizeof text, "PHONE %s\nRESUME?\n", tag);
    say(fd, text);
    line(fd, text, sizeof text);
    CHECK(!strcmp(text, "RESUME 2"));
}

static int saved_phone_count(ph_origin *origin)
{
    ph_session_state state = {0};
    ph_origin_sessions(origin, &state);
    return state.count;
}

static void history_path(const char *id, char *path, size_t cap)
{
    char name[64];
    snprintf(name, sizeof name, "history-%.32s.bin", id);
    CHECK(ph_config_path(name, path, cap));
}

/* The same iPhone pairing again replaces its earlier pairing: in the list, its
 * name and its file history. Returns the key that pairing now uses. */
static ph_origin *test_pair_again(ph_origin *origin, const char *key, const char **current)
{
    const char *tag = "0f1e2d3c4b5a69788796a5b4c3d2e1f0";
    const char *third_key = "5e1f0c2a9b8d7e6f5a4b3c2d1e0f9a8b", *fourth_key = "7a6b5c4d3e2f1a0b9c8d7e6f5a4b3c2d";
    char hint[96], code[16], response[128], first_id[65], third_id[65], fourth_id[65], name[64];
    char old_history[1100], new_history[1100];

    CHECK(saved_phone_count(origin) == 1 && ph_origin_selected_id(origin, first_id));
    int fd = reconnect_phone(key);
    send_device_tag(fd, "not-a-tag");
    send_device_tag(fd, tag);
    /* Its Wi-Fi address, where it answers for its name even over a VPN. */
    char wifi[16];
    CHECK(!ph_origin_phone_wifi_address(origin, wifi, sizeof wifi));
    say(fd, "WIFI 999.1.1.1\nWIFI 192.168.1.44\nRESUME?\n");
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "RESUME 2"));
    CHECK(ph_origin_phone_wifi_address(origin, wifi, sizeof wifi) && !strcmp(wifi, "192.168.1.44"));
    /* This PC's addresses, so one QR scan also finds it over a VPN later. */
    say(fd, "ADDRESSES?\n");
    line(fd, response, sizeof response);
    CHECK(!strncmp(response, "ADDRESSES", 9) && (!response[9] || response[9] == ' '));
    CHECK(!strstr(response, " 127.") && !strstr(response, " 169.254."));
    close_peer(fd);
    history_path(first_id, old_history, sizeof old_history);
    write_file(old_history, 16);
    /* The tag is saved with the pairing. */
    ph_origin_stop(origin);
    origin = ph_origin_start(hint, sizeof hint, NULL);
    CHECK(origin);

    /* Paired again with its tag: one entry, the new pairing, the same name and history. */
    CHECK(ph_origin_add_phone(origin, hint, sizeof hint));
    CHECK(sscanf(hint, "%*s %15s", code) == 1 && strlen(code) == 8);
    fd = reconnect_phone(code);
    snprintf(response, sizeof response, "PHONE %s\nPAIR %s\n", tag, third_key);
    say(fd, response);
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "PAIRED"));
    close_peer(fd);
    CHECK(ph_paired_phone_identity(third_key, third_id) && ph_origin_selected_id(origin, response) &&
          !strcmp(response, third_id));
    CHECK(saved_phone_count(origin) == 1);
    CHECK(ph_origin_saved_phone_name(origin, third_id, name, sizeof name) && !strcmp(name, "Saved test phone"));
    history_path(third_id, new_history, sizeof new_history);
    CHECK(!ph_path_exists(old_history) && ph_path_exists(new_history));
    CHECK(ph_remove(new_history) == 0);
    expect_rejected_credential(key, "REVOKED");

    /* Paired without its tag, then the tag arrives: the earlier pairing goes. */
    CHECK(ph_origin_add_phone(origin, hint, sizeof hint));
    CHECK(sscanf(hint, "%*s %15s", code) == 1 && strlen(code) == 8);
    fd = reconnect_phone(code);
    snprintf(response, sizeof response, "PAIR %s\n", fourth_key);
    say(fd, response);
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "PAIRED"));
    close_peer(fd);
    CHECK(saved_phone_count(origin) == 2 && ph_paired_phone_identity(fourth_key, fourth_id));
    fd = reconnect_phone(fourth_key);
    send_device_tag(fd, tag);
    close_peer(fd);
    CHECK(saved_phone_count(origin) == 1 && ph_origin_selected_id(origin, response) && !strcmp(response, fourth_id));
    CHECK(ph_origin_saved_phone_name(origin, fourth_id, name, sizeof name) && !strcmp(name, "Saved test phone"));
    expect_rejected_credential(third_key, "REVOKED");

    /* Forgotten on this PC, then paired again: its name and file history come back,
     * even after the PC restarts in between. */
    const char *fifth_key = "1b2c3d4e5f60718293a4b5c6d7e8f901";
    char fifth_id[65];
    history_path(fourth_id, old_history, sizeof old_history);
    write_file(old_history, 16);
    CHECK(ph_origin_renew(origin, hint, sizeof hint) && saved_phone_count(origin) == 0);
    ph_origin_stop(origin);
    origin = ph_origin_start(hint, sizeof hint, NULL);
    CHECK(origin && ph_origin_add_phone(origin, hint, sizeof hint));
    CHECK(sscanf(hint, "%*s %15s", code) == 1 && strlen(code) == 8);
    fd = reconnect_phone(code);
    snprintf(response, sizeof response, "PHONE %s\nPAIR %s\n", tag, fifth_key);
    say(fd, response);
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "PAIRED"));
    close_peer(fd);
    CHECK(saved_phone_count(origin) == 1 && ph_paired_phone_identity(fifth_key, fifth_id));
    CHECK(ph_origin_saved_phone_name(origin, fifth_id, name, sizeof name) && !strcmp(name, "Saved test phone"));
    history_path(fifth_id, new_history, sizeof new_history);
    CHECK(!ph_path_exists(old_history) && ph_path_exists(new_history));
    CHECK(ph_remove(new_history) == 0);
    *current = fifth_key;
    return origin;
}

static ph_origin *test_pairing(const char *dir, ph_origin *origin, const char *token, const char *key)
{
    char response[128], hint[96];
    int fd = reconnect_phone(key);
    snprintf(response, sizeof response, "PAIR %s\n", key);
    say(fd, response);
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "PAIRED") && !ph_origin_code_open(origin));
    close_peer(fd);
    test_extension_keys(dir, origin, key);
    reject_credential(token);

    char first_id[65], next_id[65], second_code[16];
    CHECK(ph_origin_selected_id(origin, first_id));
    CHECK(ph_origin_add_phone(origin, hint, sizeof hint));
    CHECK(sscanf(hint, "%*s %15s", second_code) == 1 && strlen(second_code) == 8);
    const char *second_key = "3d3a8b4897277353ff91bfda11fc4d5d";
    fd = reconnect_phone(second_code);
    snprintf(response, sizeof response, "PAIR %s\n", second_key);
    say(fd, response);
    /* A durable pairing also survives losing its acknowledgement. */
    for (int attempt = 0; attempt < 100 && !ph_origin_selected_id(origin, next_id); attempt++)
        nap(10);
    CHECK(ph_origin_selected_id(origin, next_id));
    close_peer(fd);
    reject_credential(second_code);
    fd = reconnect_phone(second_key);
    CHECK(strcmp(first_id, next_id));
    CHECK(ph_origin_rename_phone(origin, first_id, "Saved test phone"));
    CHECK(ph_origin_choose_phone(origin, first_id));
    expect_switched(fd);
    expect_rejected_credential(second_key, "OTHER");
    test_switch_request(origin, key, second_key, first_id, next_id);

    /* Starting and abandoning a new pairing preserves the last phone that connected. */
    CHECK(ph_origin_add_phone(origin, hint, sizeof hint) && ph_origin_code_open(origin));
    ph_origin_stop(origin);
    origin = ph_origin_start(hint, sizeof hint, NULL);
    CHECK(origin && !ph_origin_code_open(origin));
    ph_session_state state = {0};
    ph_origin_sessions(origin, &state);
    CHECK(state.count == 2 && !state.devices[0].active && state.devices[1].active);
    CHECK(!strcmp(state.devices[0].name, "Saved test phone"));
    CHECK(ph_origin_choose_phone(origin, first_id));
    /* Saved PCs: every phone saved here keeps its own upload grant, even while
     * another phone is selected, and its records stay its own. */
    char grant_first[65], grant_second[65], owner[65], profile_first[65], profile_second[65];
    inbox_grant(key, grant_first);
    inbox_grant(second_key, grant_second);
    CHECK(ph_origin_inbox_phone(origin, grant_first, owner) == ph_origin_generation(origin, NULL) &&
          !strcmp(owner, first_id));
    CHECK(ph_origin_inbox_phone(origin, grant_second, owner) == PH_ORIGIN_INBOX_OTHER &&
          !strcmp(owner, next_id));
    CHECK(ph_origin_receive_profile(origin, grant_first, profile_first) &&
          ph_origin_receive_profile(origin, grant_second, profile_second) &&
          strcmp(profile_first, profile_second));
    CHECK(ph_origin_saved_phone_name(origin, first_id, owner, sizeof owner) &&
          !strcmp(owner, "Saved test phone"));
    /* A grant is for files only: never the screen, never the companion. */
    CHECK(!ph_origin_generation(origin, grant_second) && !ph_origin_authorize(origin, grant_second));
    char wrong_grant[65];
    snprintf(wrong_grant, sizeof wrong_grant, "%s", grant_second);
    wrong_grant[0] = wrong_grant[0] == 'a' ? 'b' : 'a';
    CHECK(!ph_origin_inbox_phone(origin, wrong_grant, owner) && !owner[0]);
    char explorer_file[1100];
    snprintf(explorer_file, sizeof explorer_file, "%s/explorer.txt", dir);
    write_file(explorer_file, 32);
    CHECK(ph_origin_queue_file_for_phone(origin, explorer_file, next_id));
    CHECK(!ph_origin_push_waiting(origin));
    CHECK(!ph_origin_queue_file_for_phone(origin, explorer_file, first_id));
    CHECK(ph_origin_choose_phone_for_send(origin, next_id, true) == PH_ORIGIN_PHONE_BUSY);
    CHECK(ph_origin_selected_id(origin, owner) && !strcmp(owner, first_id));
    CHECK(ph_origin_push_waiting(origin));
    ph_origin_send queued;
    CHECK(ph_origin_take_send(origin, &queued) == PH_SEND_QUEUED && !strcmp(queued.phone, first_id));
    CHECK(ph_origin_choose_phone(origin, next_id) && !ph_origin_push_waiting(origin));
    CHECK(!ph_origin_retry_file_for_phone(origin, &queued, true, first_id));
    CHECK(!ph_origin_cancel_queued(origin, queued.history_id, queued.id));
    CHECK(ph_origin_choose_phone(origin, first_id) && ph_origin_push_waiting(origin));
    CHECK(ph_origin_cancel_queued(origin, queued.history_id, queued.id));
    CHECK(ph_origin_take_send(origin, &queued) == PH_SEND_CANCELED && !strcmp(queued.phone, first_id));
    CHECK(ph_remove(explorer_file) == 0);
    CHECK(ph_origin_choose_phone_for_send(origin, next_id, false) == PH_ORIGIN_PHONE_BUSY);
    CHECK(ph_origin_choose_phone_for_send(origin, next_id, true) == PH_ORIGIN_PHONE_CHANGED);
    fd = reconnect_phone(second_key);
    close_peer(fd);
    CHECK(ph_origin_choose_phone(origin, first_id));
    /* The second iPhone forgot this PC: its grant asks the PC to forget it too. */
    ph_inbox_callbacks callbacks = {.user = origin, .authorize = verify_any_grant,
                                    .profile = receive_profile, .revoke = revoke_grant};
    ph_inbox *inbox = ph_inbox_start(dir, &callbacks);
    CHECK(inbox);
    char registry[1100], registry_backup[1100];
    CHECK(ph_config_path("companion-pairings", registry, sizeof registry));
    CHECK(ph_config_path("companion-pairings.fixture-backup", registry_backup, sizeof registry_backup));
    CHECK(ph_rename(registry, registry_backup) == 0 && ph_mkdir(registry) == 0);
    fd = authenticated_channel(PH_INBOX_PORT, grant_second);
    say(fd, "REVOKE 1\n");
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "NO") && ph_origin_inbox_phone(origin, grant_second, owner));
    close_peer(fd);
    CHECK(ph_rmdir(registry) == 0 && ph_rename(registry_backup, registry) == 0);
    fd = authenticated_channel(PH_INBOX_PORT, grant_second);
    say(fd, "REVOKE 1\n");
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "REVOKED"));
    close_peer(fd);
    CHECK(!ph_origin_inbox_phone(origin, grant_second, owner));
    CHECK(ph_origin_choose_phone_for_send(origin, next_id, true) == PH_ORIGIN_PHONE_UNAVAILABLE);
    fd = open_channel(PH_INBOX_PORT, grant_second);
    CHECK(read_peer(fd, response, 1, 0) <= 0);
    close_peer(fd);
    ph_inbox_stop(inbox);
    CHECK(ph_origin_inbox_phone(origin, grant_first, owner) && !strcmp(owner, first_id));
    reject_credential(second_key);
    origin = test_pair_again(origin, key, &key);

    fd = reconnect_phone(key);
    ph_origin_forget(origin);
    CHECK(read_peer(fd, response, 1, 0) <= 0);
    close_peer(fd);
    fd = dial(PH_PULL_PORT);
    snprintf(response, sizeof response, "HELLO %s\n", key);
    say(fd, response);
    line(fd, response, sizeof response);
    CHECK(!strcmp(response, "DISCONNECTED"));
    close_peer(fd);
    fd = reconnect_phone(key);
    CHECK(ph_origin_renew(origin, hint, sizeof hint) && ph_origin_code_open(origin));
    close_peer(fd);
    for (int attempt = 0; attempt < 6; attempt++)
        expect_rejected_credential(key, "REVOKED");
    CHECK(sscanf(hint, "%*s %15s", second_code) == 1 && strlen(second_code) == 8);
    const char *wrong_code = strcmp(second_code, "00000000") ? "00000000" : "11111111";
    for (int attempt = 0; attempt < 5; attempt++)
        expect_rejected_credential(wrong_code, "CODE");
    expect_rejected_credential(second_code, "LOCKED");
    CHECK(ph_origin_renew(origin, hint, sizeof hint) && ph_origin_code_open(origin));
    CHECK(sscanf(hint, "%*s %15s", second_code) == 1 && strlen(second_code) == 8);
    fd = reconnect_phone(second_code);
    snprintf(response, sizeof response, "PAIR %s\n", key);
    say(fd, response);
    CHECK(read_peer(fd, response, 1, 0) <= 0);
    close_peer(fd);
    reject_credential(key);
    return origin;
}

int main(int argc, char **argv)
{
    char dir[1024], hint[96], token[16] = "", reply[256], name[96], path_a[1200], path_b[1200];
    char *paths[2] = {path_a, path_b};
    ph_origin *o;
    int phone, results[2] = {0}, percent_seen = -1;

    (void)argc;
    (void)argv;

#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif
    CHECK(ph_test_temp_dir(dir, sizeof dir));
    char blocked[1200];
    snprintf(blocked, sizeof blocked, "%s/blocked-app-data", dir);
    FILE *file = ph_fopen(blocked, "wb");
    CHECK(file && fclose(file) == 0);
#ifdef _WIN32
    _putenv_s("APPDATA", blocked);
#else
    setenv("XDG_CONFIG_HOME", blocked, 1);
#endif
    ph_origin_start_status status;
    CHECK(!ph_origin_start(hint, sizeof hint, &status) && !hint[0] &&
          status == PH_ORIGIN_START_IDENTITY);
    CHECK(ph_remove(blocked) == 0);
#ifdef _WIN32
    _putenv_s("APPDATA", dir);
#else
    setenv("XDG_CONFIG_HOME", dir, 1);
#endif
    int occupied = ph_sock_listen(PH_PULL_PORT, false, 1);
    CHECK(occupied >= 0);
    CHECK(!ph_origin_start(hint, sizeof hint, &status) && !hint[0] &&
          status == PH_ORIGIN_START_LISTENER);
    ph_sock_close(occupied);
    o = ph_origin_start(hint, sizeof hint, &status);
    CHECK(o && status == PH_ORIGIN_START_OK);
    CHECK(sscanf(hint, "%*s %15s", token) == 1 && strlen(token) == 8);
#ifdef _WIN32
    const char *missing = ph_origin_queue_file(o, "C:\\does\\not\\exist");
#else
    const char *missing = ph_origin_queue_file(o, "/does/not/exist");
#endif
    CHECK(missing && strstr(missing, "access this file"));

    /* A wrong code is turned away; the right one is welcomed with OK and SYNC. */
    phone = dial(PH_PULL_PORT);
    say(phone, strcmp(token, "00000000") ? "HELLO 00000000\n" : "HELLO 11111111\n");
    line(phone, reply, sizeof reply);
    CHECK(!strcmp(reply, "PAIR CODE"));
    close_peer(phone);

    /* Losing the connection after OK must leave the advertised code usable. */
    phone = dial(PH_PULL_PORT);
    snprintf(reply, sizeof reply, "HELLO %s\n", token);
    say(phone, reply);
    line(phone, reply, sizeof reply);
    CHECK(!strncmp(reply, "OK ", 3));
    CHECK(ph_origin_code_open(o));
    close_peer(phone);

    phone = dial(PH_PULL_PORT);
    snprintf(reply, sizeof reply, "HELLO %s\n", token);
    say(phone, reply);
    line(phone, reply, sizeof reply);
    CHECK(sscanf(reply, "OK %64[0-9a-f]", ticket) == 1 && strlen(ticket) == 64);
    line(phone, reply, sizeof reply);
    CHECK(!strcmp(reply, "SYNC READY"));
    line(phone, reply, sizeof reply);
    CHECK(!strcmp(reply, "INPUT READY"));
    line(phone, reply, sizeof reply);
    CHECK(!strcmp(reply, "SOUND READY"));
    line(phone, reply, sizeof reply);
    CHECK(!strcmp(reply, "VOLUME READY"));
    CHECK(!ph_origin_companion_connected(o));
    CHECK(!ph_origin_control_policy(o).connected);
    CHECK(!ph_origin_ask(o, 42, 1, NULL, NULL, NULL, dir));
    const char *key = "9b60dadcd5a15f46fd9183e0b144db65";
    snprintf(reply, sizeof reply, "PAIR %s\n", key);
    say(phone, reply);
    line(phone, reply, sizeof reply);
    CHECK(!strcmp(reply, "PAIRED") && !ph_origin_code_open(o));
    say(phone, "NAME Zoë’s iPhone\nNAME iPhone\n");
    /* Volume button presses while sharing add up until the app applies them. */
    say(phone, "VOLUME note watching at 6%\nVOLUME up\nVOLUME up\nVOLUME down\nVOLUME up\n");
    int volume_steps = 0;
    for (int i = 0; i < 100 && volume_steps < 2; i++) {
        volume_steps += ph_origin_take_volume_steps(o);
        if (volume_steps < 2)
            nap(10);
    }
    CHECK(volume_steps == 2 && ph_origin_take_volume_steps(o) == 0);
    /* The pairing tag is stable, 16 hex digits, and not the key itself. */
    char tag[17], again[17];
    CHECK(ph_origin_pairing_tag(o, tag) && ph_origin_pairing_tag(o, again));
    CHECK(strlen(tag) == 16 && !strcmp(tag, again) && strspn(tag, "0123456789abcdef") == 16);
    CHECK(!strstr(key, tag));
    CHECK(!ph_origin_pairing_tag(NULL, tag) && !ph_origin_trust_controls(NULL));
    uint64_t clip_generation;
    ph_origin_clip_flags(o, &clip_generation);
    CHECK(!ph_origin_put_clip(o, clip_generation, 'T', "disabled", 8));
    const char *request = "1eecc050-8818-4079-9fb0-2e0143e55d96";
    snprintf(reply, sizeof reply, "SYNC %s 1\nFILES\n", request);
    say(phone, reply);
    line(phone, reply, sizeof reply);
    CHECK(!strcmp(reply, "SYNC OK 1eecc050-8818-4079-9fb0-2e0143e55d96 1"));
    CHECK(ph_origin_clip_flags(o, &clip_generation) & PH_ORIGIN_CLIP_READY);
    CHECK(!ph_origin_put_clip(o, clip_generation, 'T', "disabled", 8));
    CHECK(!ph_origin_ask_clip(o));
    ph_origin_clip_permissions(o, true, true);
    /* The phone's sound choice reaches the PC, which confirms it. */
    CHECK(ph_origin_sound_mode(o) == -1);
    snprintf(reply, sizeof reply, "SOUND %s iphone\n", request);
    say(phone, reply);
    line(phone, reply, sizeof reply);
    CHECK(!strcmp(reply, "SOUND OK 1eecc050-8818-4079-9fb0-2e0143e55d96 iphone"));
    CHECK(ph_origin_sound_mode(o) == PH_SOUND_IPHONE);
    snprintf(reply, sizeof reply, "SOUND %s pc\n", request);
    say(phone, reply);
    line(phone, reply, sizeof reply);
    CHECK(!strcmp(reply, "SOUND OK 1eecc050-8818-4079-9fb0-2e0143e55d96 pc"));
    CHECK(ph_origin_sound_mode(o) == PH_SOUND_PC);
    unsigned serial = ph_origin_sound_serial(o);
    /* A choice made on the PC reaches the phone. */
    ph_origin_set_sound_mode(o, PH_SOUND_BOTH);
    line(phone, reply, sizeof reply);
    CHECK(!strcmp(reply, "SOUND SET both"));
    CHECK(ph_origin_sound_mode(o) == PH_SOUND_BOTH && ph_origin_sound_serial(o) == serial);
    snprintf(reply, sizeof reply, "SOUND %s pc\n", request);
    say(phone, reply);
    line(phone, reply, sizeof reply);
    CHECK(!strcmp(reply, "SOUND OK 1eecc050-8818-4079-9fb0-2e0143e55d96 pc"));
    CHECK(ph_origin_sound_mode(o) == PH_SOUND_PC && ph_origin_sound_serial(o) == serial + 1u);
    CHECK(ph_origin_sound_mode(NULL) == -1);
    CHECK(ph_origin_sound_serial(NULL) == 0);
    ph_origin_set_sound_mode(NULL, PH_SOUND_PC);
    ph_origin_set_sound_mode(o, 7); /* ignored */
    CHECK(ph_origin_sound_mode(o) == PH_SOUND_PC);
    CHECK(ph_sound_mode_parse("both") == PH_SOUND_BOTH && ph_sound_mode_parse("loud") == -1);
    CHECK(!strcmp(ph_sound_mode_name(PH_SOUND_IPHONE), "iphone"));
    char device_name[64];
    ph_origin_phone_name(o, device_name, sizeof device_name);
    CHECK(!strcmp(device_name, "Zoë’s iPhone"));
    nap(400);
    CHECK(ph_origin_clip_flags(o, &clip_generation) & PH_ORIGIN_CLIP_READY);
    CHECK(ph_origin_clip_flags(o, NULL) & PH_ORIGIN_CLIP_READY);

    /* Authenticated input preferences are acknowledged and can change live. */
    say(phone, "NAME  iPhone\nCLIP T 5\nphone");
    say(phone, "INPUT 00000000-0000-0000-0000-000000000001 1 1\n");
    line(phone, reply, sizeof reply);
    CHECK(!strcmp(reply, "INPUT OK 00000000-0000-0000-0000-000000000001 1 1"));
    ph_origin_phone_name(o, device_name, sizeof device_name);
    CHECK(!strcmp(device_name, "iPhone"));
    unsigned clipboard_flags = ph_origin_clip_flags(o, &clip_generation);
    CHECK((clipboard_flags & (PH_ORIGIN_CLIP_READY | PH_ORIGIN_CLIP_GOT)) ==
          (PH_ORIGIN_CLIP_READY | PH_ORIGIN_CLIP_GOT));
    CHECK(ph_origin_clip_flags(o, NULL) == PH_ORIGIN_CLIP_READY);
    char kind;
    void *clipboard;
    size_t clipboard_size;
    CHECK(ph_origin_take_clip(o, clip_generation, &kind, &clipboard, &clipboard_size));
    CHECK(kind == 'T' && clipboard_size == 5 && !memcmp(clipboard, "phone", 5));
    free(clipboard);
    ph_control_policy policy = ph_origin_control_policy(o);
    CHECK(policy.managed && policy.connected && policy.enabled && policy.screen_only);
    CHECK(!ph_control_connection_wanted(policy, false, false, false));
    test_control_verification(o, phone);
    say(phone, "INPUT 00000000-0000-0000-0000-000000000001 1 0\n");
    line(phone, reply, sizeof reply);
    CHECK(!strcmp(reply, "INPUT OK 00000000-0000-0000-0000-000000000001 1 0"));
    CHECK(ph_control_connection_wanted(ph_origin_control_policy(o), false, false, false));
    say(phone, "INPUT 00000000-0000-0000-0000-000000000001 0 0\n");
    line(phone, reply, sizeof reply);
    CHECK(!strcmp(reply, "INPUT OK 00000000-0000-0000-0000-000000000001 0 0"));
    CHECK(!ph_control_connection_wanted(ph_origin_control_policy(o), true, true, false));

    /* Two files through the local port, as Explorer's Send to hands them over. */
    snprintf(path_a, sizeof path_a, "%s/Q3 report.pdf", dir);
    snprintf(path_b, sizeof path_b, "%s/Résumé.txt", dir);
    write_file(path_a, 300000);
    write_file(path_b, 1234);
#ifndef _WIN32
    char local_key[1100];
    struct stat private_key;
    CHECK(ph_config_path("local-send-key", local_key, sizeof local_key));
    CHECK(stat(local_key, &private_key) == 0 && private_key.st_uid == geteuid() &&
          (private_key.st_mode & (S_IRWXG | S_IRWXO)) == 0);
#endif
    CHECK(ph_place_send_to_running(2, paths) == 2);
    CHECK(ph_origin_push_busy(o, name, sizeof name));
    take_push(phone, "Q3 report.pdf", 300000, true);
    CHECK(ph_origin_control_policy(o).enabled);
    take_push(phone, "Résumé.txt", 1234, false);
    for (int i = 0, got = 0; i < 50 && got < 2; i++) {
        int note = ph_origin_take_push(o, name, sizeof name);
        int pct = ph_origin_push_percent(o);
        if (pct > percent_seen)
            percent_seen = pct;
        if (note)
            results[got++] = note;
        else
            nap(50);
        if (got == 2)
            break;
    }
    CHECK(results[0] == 1 && results[1] == 1);
    CHECK(!ph_origin_push_busy(o, NULL, 0));

    /* Clipboard text the PC copies reaches the phone on the same link. */
    ph_origin_clip_permissions(o, false, false);
    CHECK(!ph_origin_clip_current(o, clip_generation));
    CHECK(!ph_origin_put_clip(o, clip_generation, 'T', "disabled", 8));
    ph_origin_clip_permissions(o, true, true);
    CHECK(!ph_origin_put_clip(o, clip_generation, 'T', "old copy", 8));
    CHECK(ph_origin_clip_flags(o, &clip_generation) & PH_ORIGIN_CLIP_READY);
    CHECK(ph_origin_put_clip(o, clip_generation, 'T', "hello", 5));
    line(phone, reply, sizeof reply);
    CHECK(!strcmp(reply, "CLIP T 5"));
    CHECK(read_peer(phone, reply, 5, 0) == 5 && !memcmp(reply, "hello", 5));
    CHECK(ph_origin_clip_flags(o, NULL) & PH_ORIGIN_CLIP_READY);
    say(phone, "SYNC 1eecc050-8818-4079-9fb0-2e0143e55d96 0\n");
    line(phone, reply, sizeof reply);
    CHECK(!strcmp(reply, "SYNC OK 1eecc050-8818-4079-9fb0-2e0143e55d96 0"));
    CHECK(!(ph_origin_clip_flags(o, NULL) & PH_ORIGIN_CLIP_READY));
    CHECK(!ph_origin_put_clip(o, clip_generation, 'T', "disabled", 8));
    say(phone, "NAME  Zoë’s iPhone\nSYNC 1eecc050-8818-4079-9fb0-2e0143e55d96 1\n");
    line(phone, reply, sizeof reply);
    CHECK(!strcmp(reply, "SYNC OK 1eecc050-8818-4079-9fb0-2e0143e55d96 1"));
    CHECK(ph_origin_clip_flags(o, NULL) & PH_ORIGIN_CLIP_READY);
    ph_origin_phone_name(o, device_name, sizeof device_name);
    CHECK(!strcmp(device_name, "Zoë’s iPhone"));

    /* The pairing stays saved when the phone app closes. */
    uint64_t first_context = ph_origin_check_context(o);
    close_peer(phone);
    nap(400);
    CHECK(!(ph_origin_clip_flags(o, NULL) & PH_ORIGIN_CLIP_READY));
    ph_origin_phone_name(o, device_name, sizeof device_name);
    CHECK(!strcmp(device_name, "Zoë’s iPhone"));
    policy = ph_origin_control_policy(o);
    CHECK(policy.managed && !policy.connected);
    CHECK(!ph_control_connection_wanted(policy, true, true, false));
    test_resume_send(o, path_b, key);
    phone = reconnect_phone(key);
    /* A new connection is a new context: old check answers are discarded. */
    CHECK(ph_origin_check_context(o) != first_context);
    test_connection_check(o, phone);
    char capability[96];
    say(phone, "SCREEN?\nSCREEN? 3\nIV?\n");
    line(phone, capability, sizeof capability);
    CHECK(!strcmp(capability, "SCREEN 3"));
    line(phone, capability, sizeof capability);
    CHECK(!strncmp(capability, "SCREENKEY ", 10) && strlen(capability + 10) == 64);
    line(phone, capability, sizeof capability);
    CHECK(!strcmp(capability, "IV READY"));
    test_screen_channel(o);
    test_chunked_send(o, phone, path_a);
    test_chunked_stop(o, phone, path_a, false);
    test_chunked_stop(o, phone, path_a, true);
    char path_big[1200];
    snprintf(path_big, sizeof path_big, "%s/big.mov", dir);
    write_file(path_big, 8000000); /* long enough that a drag arrives mid-file */
    test_chunked_yield(o, phone, path_big, dir);
    CHECK(ph_origin_ask(o, 0x1234, 1.0, NULL, NULL, NULL, dir));
    char original[256];
    line(phone, original, sizeof original);
    CHECK(!strncmp(original, "PULL ", 5));
    say(phone, "FILE2 6c37299b-1234-43b0-acde-000000000001 5 shot.jpg\nimage");
    line(phone, original, sizeof original);
    CHECK(!strcmp(original, "RECEIVED 6c37299b-1234-43b0-acde-000000000001"));
    CHECK(ph_origin_take(o, original, sizeof original) == PH_ORIGIN_FILE &&
          ph_file_size(original) == 5);
    const struct {
        const char *reply;
        ph_origin_result result;
    } misses[] = {
        {"MISS photo-library-preparing\n", PH_ORIGIN_PHOTO_LIBRARY_PREPARING},
        {"MISS video-library-preparing\n", PH_ORIGIN_VIDEO_LIBRARY_PREPARING},
        {"MISS video-unavailable\n", PH_ORIGIN_VIDEO_PREVIEW_UNAVAILABLE},
        {"MISS photo-match-timeout\n", PH_ORIGIN_PHOTO_MATCH_TIMEOUT},
        {"MISS photo-library-updated\n", PH_ORIGIN_PHOTO_LIBRARY_UPDATED},
        {"MISS no-match\n", PH_ORIGIN_MISS},
        {"MISS 65\n", PH_ORIGIN_MISS},
    };
    for (size_t n = 0; n < sizeof misses / sizeof misses[0]; n++) {
        CHECK(ph_origin_ask(o, 0x1234, 1.0, NULL, NULL, NULL, dir));
        line(phone, original, sizeof original);
        CHECK(!strncmp(original, "PULL ", 5));
        say(phone, misses[n].reply);
        ph_origin_result result = PH_ORIGIN_PENDING;
        for (int tries = 0; tries < 100 && result == PH_ORIGIN_PENDING; tries++) {
            nap(20);
            result = ph_origin_take(o, original, sizeof original);
        }
        CHECK(result == misses[n].result);
    }
    CHECK(ph_origin_ask(o, 0x1234, 1.0, NULL, NULL, NULL, dir));
    line(phone, original, sizeof original);
    CHECK(!strncmp(original, "PULL ", 5));
    ph_origin_cancel_pull(o);
    line(phone, original, sizeof original);
    CHECK(!strcmp(original, "CANCEL PULL"));
    say(phone, "MISS cancelled\n");
    close_peer(phone);
    o = test_pairing(dir, o, token, key);
    ph_origin_stop(o);
    ph_remove(path_a);
    ph_remove(path_b);
    ph_rmdir(dir);
    puts("origin link: code, sync, queued Send to files with results, clipboard passed");
    return 0;
}
