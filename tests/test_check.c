#include "session/check.h"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

static ph_check_snapshot base(void)
{
    /* Paired, connected, sharing its screen with verified controls. */
    ph_check_snapshot s = {.now_ms = 100000, .paired = true, .connected = true, .saved_phones = 1,
                           .source = PH_CHECK_SOURCE_BROADCAST, .source_since_ms = 90000,
                           .last_received_ms = 99900, .last_presented_ms = 99920,
                           .fps_known = true, .fps = 29.7,
                           .bluetooth = PH_CHECK_BT_ON, .policy_managed = true,
                           .policy_connected = true, .policy_allowed = true, .screen_only = true,
                           .verified = true, .controls_wanted = true, .controls_ready = true,
                           .broadcast = true,
                           .to_phone = {PH_CHECK_DIR_READY, PH_CHECK_REASON_NONE},
                           .to_pc = {PH_CHECK_DIR_READY, PH_CHECK_REASON_NONE}};
    return s;
}

static void rows_of(const ph_check_snapshot *s, ph_check_row rows[PH_CHECK_ROWS])
{
    ph_check_rows(s, rows);
    for (int i = 0; i < PH_CHECK_ROWS; i++) {
        assert(rows[i].title && rows[i].title[0] && rows[i].status[0]);
        /* Every failure names one next step. */
        if (rows[i].level == PH_CHECK_FAIL)
            assert(rows[i].next != PH_CHECK_NEXT_NONE && ph_check_next_label(rows[i].next)[0]);
    }
}

static void test_rows(void)
{
    ph_check_row rows[PH_CHECK_ROWS];
    ph_check_snapshot s = base();
    rows_of(&s, rows);
    for (int i = 0; i < PH_CHECK_ROWS; i++)
        assert(rows[i].level == PH_CHECK_OK && rows[i].next == PH_CHECK_NEXT_NONE);
    assert(strstr(rows[PH_CHECK_SCREEN].status, "Live") && strstr(rows[PH_CHECK_SCREEN].status, "30 fps"));

    /* Unpaired: show the code. */
    s = base();
    s.paired = s.connected = false;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_PHONE].level == PH_CHECK_FAIL && rows[PH_CHECK_PHONE].next == PH_CHECK_NEXT_SHOW_CODE);
    assert(ph_check_next_is_button(PH_CHECK_NEXT_SHOW_CODE));

    /* Paired but offline: the step is on the iPhone. */
    s = base();
    s.connected = false;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_PHONE].next == PH_CHECK_NEXT_OPEN_PHONE_APP);
    assert(!ph_check_next_is_button(PH_CHECK_NEXT_OPEN_PHONE_APP));
    s.reconnecting = true;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_PHONE].level == PH_CHECK_WAIT);
    s = base();
    s.pairing_failed = true;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_PHONE].next == PH_CHECK_NEXT_RETRY_PAIRING);

    /* Not sharing yet is idle, with the way to start. */
    s = base();
    s.source = PH_CHECK_SOURCE_NONE;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_SCREEN].level == PH_CHECK_IDLE &&
           rows[PH_CHECK_SCREEN].next == PH_CHECK_NEXT_START_SHARING);
    s.source_reconnecting = true;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_SCREEN].level == PH_CHECK_WAIT);

    /* A new stream gets a few seconds for its first frame, then needs a restart. */
    s = base();
    s.source_since_ms = 98000;
    s.last_received_ms = s.last_presented_ms = 0;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_SCREEN].level == PH_CHECK_WAIT);
    s.now_ms = 98000 + PH_CHECK_FIRST_FRAME_MS;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_SCREEN].level == PH_CHECK_FAIL &&
           rows[PH_CHECK_SCREEN].next == PH_CHECK_NEXT_RESTART_SHARING);
    /* A frame from the previous source doesn't count for this one. */
    s.last_received_ms = 97000;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_SCREEN].level == PH_CHECK_FAIL);

    /* Stalled: frames arrive, the window stopped showing them. */
    s = base();
    s.last_received_ms = 99950;
    s.last_presented_ms = 95000;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_SCREEN].level == PH_CHECK_FAIL &&
           rows[PH_CHECK_SCREEN].next == PH_CHECK_NEXT_RESTART_SHARING);

    /* Idle Screen Mirroring legitimately sends no frames. */
    s = base();
    s.source = PH_CHECK_SOURCE_AIRPLAY;
    s.last_received_ms = s.last_presented_ms = 91000;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_SCREEN].level == PH_CHECK_OK &&
           strstr(rows[PH_CHECK_SCREEN].status, "No screen changes"));
    s.last_presented_ms = 0; /* nothing reached the window */
    s.last_received_ms = 99990;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_SCREEN].next == PH_CHECK_NEXT_RESTART_MIRRORING);
    /* USB has no idle: a gap is a stall. */
    s = base();
    s.source = PH_CHECK_SOURCE_USB;
    s.last_received_ms = s.last_presented_ms = 100000 - PH_CHECK_USB_STALL_MS;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_SCREEN].next == PH_CHECK_NEXT_RECONNECT_USB);

    /* Bluetooth: the first blocking condition decides the step. */
    s = base();
    s.verified = false;
    s.controls_ready = false;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_BLUETOOTH].level == PH_CHECK_FAIL &&
           rows[PH_CHECK_BLUETOOTH].next == PH_CHECK_NEXT_VERIFY_ON_IPHONE);
    s.controls_paused = true;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_BLUETOOTH].next == PH_CHECK_NEXT_ENABLE_CONTROLS &&
           ph_check_next_is_button(PH_CHECK_NEXT_ENABLE_CONTROLS));
    s = base();
    s.policy_allowed = false;
    s.controls_wanted = s.controls_ready = false;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_BLUETOOTH].next == PH_CHECK_NEXT_ALLOW_ON_IPHONE);
    s = base();
    s.bluetooth = PH_CHECK_BT_UNAVAILABLE;
    s.controls_ready = false;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_BLUETOOTH].next == PH_CHECK_NEXT_SET_UP_BLUETOOTH);
    s = base();
    s.bluetooth = PH_CHECK_BT_OFF;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_BLUETOOTH].next == PH_CHECK_NEXT_SET_UP_BLUETOOTH);
    /* Verified, waiting for screen sharing: complete, not a failure. */
    s = base();
    s.broadcast = false;
    s.source = PH_CHECK_SOURCE_NONE;
    s.controls_wanted = s.controls_ready = false;
    s.bluetooth = PH_CHECK_BT_INACTIVE;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_BLUETOOTH].level == PH_CHECK_OK &&
           strstr(rows[PH_CHECK_BLUETOOTH].status, "Waiting for screen sharing"));
    s.verified = false;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_BLUETOOTH].level == PH_CHECK_IDLE);
    s = base();
    s.bluetooth = PH_CHECK_BT_ADVERTISING;
    s.controls_ready = false;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_BLUETOOTH].level == PH_CHECK_WAIT);

    /* Files: each direction on its own; a blocked inbox names the folder. */
    s = base();
    s.to_pc = (ph_check_files){PH_CHECK_DIR_UNAVAILABLE, PH_CHECK_REASON_PC_FOLDER};
    rows_of(&s, rows);
    assert(rows[PH_CHECK_FILES].level == PH_CHECK_FAIL &&
           rows[PH_CHECK_FILES].next == PH_CHECK_NEXT_CHOOSE_FOLDER);
    assert(strstr(rows[PH_CHECK_FILES].status, "To iPhone: Ready") &&
           strstr(rows[PH_CHECK_FILES].status, "To PC: Unavailable"));
    s.to_pc = (ph_check_files){PH_CHECK_DIR_UNAVAILABLE, PH_CHECK_REASON_UNREACHABLE};
    rows_of(&s, rows);
    assert(rows[PH_CHECK_FILES].next == PH_CHECK_NEXT_CHECK_FIREWALL);
    s.to_pc = (ph_check_files){PH_CHECK_DIR_UNCHECKED, PH_CHECK_REASON_OLD_COMPANION};
    s.to_phone = s.to_pc;
    rows_of(&s, rows);
    assert(rows[PH_CHECK_FILES].level == PH_CHECK_IDLE &&
           rows[PH_CHECK_FILES].next == PH_CHECK_NEXT_UPDATE_COMPANION);
    s.to_phone = (ph_check_files){PH_CHECK_DIR_UNAVAILABLE, PH_CHECK_REASON_PHONE_STORAGE};
    rows_of(&s, rows);
    assert(rows[PH_CHECK_FILES].next == PH_CHECK_NEXT_PHONE_STORAGE);
    s.to_phone = (ph_check_files){PH_CHECK_DIR_BUSY, PH_CHECK_REASON_NONE};
    s.to_pc = (ph_check_files){PH_CHECK_DIR_CHECKING, PH_CHECK_REASON_NONE};
    rows_of(&s, rows);
    assert(rows[PH_CHECK_FILES].level == PH_CHECK_WAIT && strstr(rows[PH_CHECK_FILES].status, "Busy"));
    puts("check rows: unpaired, offline, live, stalled, idle Screen Mirroring, USB, Bluetooth and files passed");
}

static void test_report(void)
{
    ph_check_snapshot s = base();
    /* Sensitive strings in app state never reach the report. */
    snprintf(s.phone_name, sizeof s.phone_name, "Alice’s iPhone 192.168.1.23 code 4821");
    char out[2048];
    size_t n = ph_check_report(&s, "0.1.5", out, sizeof out);
    assert(n > 0 && n == strlen(out));
    assert(!strncmp(out, "Porthole connection report 1\n", 29));
    assert(strstr(out, "version: 0.1.5\n"));
    assert(!strstr(out, "Alice") && !strstr(out, "192.168") && !strstr(out, "4821"));
    assert(strstr(out, "source=broadcast") && strstr(out, "to_iphone=ready"));
    assert(strstr(out, "checks: phone=ok screen=ok bluetooth=ok files=ok"));
    /* A version that isn't a plain version string isn't copied either. */
    n = ph_check_report(&s, "0.1.5 /home/alice", out, sizeof out);
    assert(n && strstr(out, "version: unknown\n") && !strstr(out, "alice"));
    /* Only plain ASCII lines. */
    for (size_t i = 0; i < n; i++)
        assert(out[i] == '\n' || (out[i] >= 0x20 && out[i] < 0x7f));
    /* Too small a buffer reports nothing rather than a cut report. */
    assert(ph_check_report(&s, "0.1.5", out, 40) == 0 && out[0] == 0);
    puts("check report: versioned, allowlisted, no names, addresses or codes passed");
}

static void test_probe(void)
{
    ph_check_probe p;
    ph_check_probe_env env = {.connected = true, .capable = true};
    char dirs[3];
    ph_check_probe_reset(&p, 1);
    ph_check_files f = ph_check_probe_direction(&p, true, &env, 1000);
    assert(f.state == PH_CHECK_DIR_UNCHECKED);

    /* An older companion can't be asked; it reads unchecked with an update step. */
    env.capable = false;
    assert(!ph_check_probe_begin(&p, &env, 1000, 0x1234, dirs) && !dirs[0]);
    f = ph_check_probe_direction(&p, false, &env, 1000);
    assert(f.state == PH_CHECK_DIR_UNCHECKED && f.reason == PH_CHECK_REASON_OLD_COMPANION);
    env.capable = true;

    assert(ph_check_probe_begin(&p, &env, 1000, 0xabcdef, dirs) && !strcmp(dirs, "RS"));
    assert(!strcmp(p.id, "0000000000abcdef"));
    assert(ph_check_probe_direction(&p, true, &env, 1100).state == PH_CHECK_DIR_CHECKING);
    /* A foreign or malformed answer is ignored. */
    assert(!ph_check_probe_answer(&p, "CHECK 0000000000000001 RECEIVE ok SEND ok", 1200));
    assert(!ph_check_probe_answer(&p, "CHECK 0000000000abcdef RECEIVE ok", 1200));
    assert(!ph_check_probe_answer(&p, "CHECK 0000000000abcdef RECEIVE ok SEND ok extra", 1200));
    assert(ph_check_probe_answer(&p, "CHECK 0000000000abcdef RECEIVE ok SEND folder", 1300));
    assert(ph_check_probe_direction(&p, true, &env, 1400).state == PH_CHECK_DIR_READY);
    f = ph_check_probe_direction(&p, false, &env, 1400);
    assert(f.state == PH_CHECK_DIR_UNAVAILABLE && f.reason == PH_CHECK_REASON_PC_FOLDER);
    /* Answered once; a replay is ignored. */
    assert(!ph_check_probe_answer(&p, "CHECK 0000000000abcdef RECEIVE storage SEND ok", 1500));
    /* Results expire. */
    assert(ph_check_probe_direction(&p, true, &env, 1300 + PH_CHECK_RESULT_TTL_MS).state ==
           PH_CHECK_DIR_UNCHECKED);

    /* A busy receiver is left alone: only the free direction is asked. */
    env.to_pc_busy = true;
    assert(ph_check_probe_begin(&p, &env, 5000, 7, dirs) && !strcmp(dirs, "R"));
    assert(ph_check_probe_direction(&p, false, &env, 5001).state == PH_CHECK_DIR_BUSY);
    assert(ph_check_probe_answer(&p, "CHECK 0000000000000007 RECEIVE ok SEND skip", 5100));
    env.to_phone_busy = true;
    assert(!ph_check_probe_begin(&p, &env, 6000, 8, dirs));
    env.to_phone_busy = env.to_pc_busy = false;

    /* Switching phones (or connections) with a probe in flight discards it. */
    assert(ph_check_probe_begin(&p, &env, 7000, 9, dirs));
    assert(ph_check_probe_context(&p, 2));
    assert(!ph_check_probe_answer(&p, "CHECK 0000000000000009 RECEIVE ok SEND ok", 7100));
    assert(ph_check_probe_direction(&p, true, &env, 7200).state == PH_CHECK_DIR_UNCHECKED);
    assert(!ph_check_probe_context(&p, 2));

    /* No answer in time. */
    assert(ph_check_probe_begin(&p, &env, 8000, 10, dirs));
    ph_check_probe_tick(&p, 8000 + PH_CHECK_PROBE_TIMEOUT_MS - 1);
    assert(p.running);
    ph_check_probe_tick(&p, 8000 + PH_CHECK_PROBE_TIMEOUT_MS);
    f = ph_check_probe_direction(&p, true, &env, 8000 + PH_CHECK_PROBE_TIMEOUT_MS);
    assert(!p.running && f.state == PH_CHECK_DIR_UNAVAILABLE && f.reason == PH_CHECK_REASON_TIMEOUT);

    /* Parse results against the same deadline before the next timer tick. */
    uint64_t start = 8000 + PH_CHECK_PROBE_TIMEOUT_MS + 100;
    assert(ph_check_probe_begin(&p, &env, start, 11, dirs));
    assert(ph_check_probe_answer(&p, "CHECK 000000000000000b RECEIVE ok SEND ok",
                                 start + PH_CHECK_PROBE_TIMEOUT_MS - 1));
    start += PH_CHECK_PROBE_TIMEOUT_MS;
    assert(ph_check_probe_begin(&p, &env, start, 12, dirs));
    assert(!ph_check_probe_answer(&p, "CHECK 000000000000000c RECEIVE ok SEND ok",
                                  start + PH_CHECK_PROBE_TIMEOUT_MS));
    f = ph_check_probe_direction(&p, true, &env, start + PH_CHECK_PROBE_TIMEOUT_MS);
    assert(!p.running && f.state == PH_CHECK_DIR_UNAVAILABLE && f.reason == PH_CHECK_REASON_TIMEOUT);

    /* Offline: to the iPhone is unavailable; to the PC is unchecked unless the
     * local receive folder is known to be blocked. */
    env.connected = false;
    uint64_t offline = start + PH_CHECK_PROBE_TIMEOUT_MS + 100;
    assert(ph_check_probe_direction(&p, true, &env, offline).reason == PH_CHECK_REASON_OFFLINE);
    assert(ph_check_probe_direction(&p, false, &env, offline).state == PH_CHECK_DIR_UNCHECKED);
    env.pc_folder_known = true;
    env.pc_folder_reason = PH_CHECK_REASON_PC_SPACE;
    f = ph_check_probe_direction(&p, false, &env, offline);
    assert(f.state == PH_CHECK_DIR_UNAVAILABLE && f.reason == PH_CHECK_REASON_PC_SPACE);

    /* Words */
    assert(ph_check_parse_word("unreachable").reason == PH_CHECK_REASON_UNREACHABLE);
    assert(ph_check_parse_word("denied").reason == PH_CHECK_REASON_DENIED);
    assert(ph_check_parse_word("nonsense").state == PH_CHECK_DIR_UNAVAILABLE);
    puts("check probe: versioned answers, busy receiver, phone switch, timeout and expiry passed");
}

int main(void)
{
    test_rows();
    test_report();
    test_probe();
    return 0;
}
