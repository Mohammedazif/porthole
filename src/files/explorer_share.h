#ifndef PORTHOLE_FILES_EXPLORER_SHARE_H
#define PORTHOLE_FILES_EXPLORER_SHARE_H

#include <stdbool.h>
#include <windows.h>

struct ph_session_state;

typedef enum ph_explorer_send_result {
    PH_EXPLORER_SEND_REJECTED = 1,
    PH_EXPLORER_SEND_ACCEPTED,
    PH_EXPLORER_SEND_PARTIAL,
    PH_EXPLORER_SEND_UNKNOWN_PHONE,
    PH_EXPLORER_SEND_BUSY
} ph_explorer_send_result;

bool ph_explorer_watch(HWND window,
                       ph_explorer_send_result (*send)(void *, const wchar_t *, const wchar_t *, size_t),
                       void *user);
bool ph_explorer_publish(const struct ph_session_state *sessions);
bool ph_explorer_command_line(int *exit_code);

#endif
