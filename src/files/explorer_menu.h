#ifndef PORTHOLE_FILES_EXPLORER_MENU_H
#define PORTHOLE_FILES_EXPLORER_MENU_H

#include <windows.h>

/* The app publishes only device names and opaque pairing IDs for the shell. */
#define PH_EXPLORER_VERB L"*\\shell\\Porthole"
#define PH_EXPLORER_KEY L"Software\\Classes\\" PH_EXPLORER_VERB
#define PH_EXPLORER_SUBMENU L"ExtendedSubCommandsKey"
#define PH_EXPLORER_RECIPIENTS PH_EXPLORER_SUBMENU L"\\shell"
#define PH_EXPLORER_RECIPIENT_ID L"PortholeRecipient"
#define PH_EXPLORER_APP_PATH L"PortholeAppPath"
#define PH_EXPLORER_SWITCH L"--explorer-send"
#define PH_EXPLORER_PICK L"choose"
#define PH_EXPLORER_PICK_LABEL L"Send to iPhone…"
#define PH_EXPLORER_MAX_RECIPIENTS 16
#define PH_EXPLORER_MAX_REQUEST 32767

typedef struct ph_explorer_recipient {
    wchar_t id[65], name[260];
} ph_explorer_recipient;

#ifdef __cplusplus
extern "C" {
#endif
BOOL ph_explorer_valid_id(const wchar_t *id);
BOOL ph_explorer_app_path(wchar_t *path, DWORD capacity);
unsigned ph_explorer_recipients(ph_explorer_recipient rows[PH_EXPLORER_MAX_RECIPIENTS]);
#ifdef __cplusplus
}
#endif

#endif
