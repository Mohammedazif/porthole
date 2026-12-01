#include "files/explorer_menu.h"

#include <wchar.h>

BOOL ph_explorer_valid_id(const wchar_t *id)
{
    return wcsspn(id, L"0123456789abcdef") == 64 && id[64] == L'\0';
}

static BOOL read_text(HKEY key, const wchar_t *subkey, const wchar_t *name, wchar_t *text, DWORD capacity)
{
    DWORD bytes = capacity * sizeof *text;
    return RegGetValueW(key, subkey, name, RRF_RT_REG_SZ, NULL, text, &bytes) == ERROR_SUCCESS &&
           text[0] != L'\0';
}

BOOL ph_explorer_app_path(wchar_t *path, DWORD capacity)
{
    return read_text(HKEY_CURRENT_USER, PH_EXPLORER_KEY, PH_EXPLORER_APP_PATH, path, capacity);
}

unsigned ph_explorer_recipients(ph_explorer_recipient rows[PH_EXPLORER_MAX_RECIPIENTS])
{
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, PH_EXPLORER_KEY L"\\" PH_EXPLORER_RECIPIENTS,
                      0, KEY_READ, &key) != ERROR_SUCCESS)
        return 0;
    unsigned count = 0;
    for (unsigned i = 0; i < PH_EXPLORER_MAX_RECIPIENTS; i++) {
        wchar_t subkey[16];
        swprintf(subkey, ARRAYSIZE(subkey), L"%02u", i);
        ph_explorer_recipient *row = &rows[count];
        if (read_text(key, subkey, PH_EXPLORER_RECIPIENT_ID, row->id, ARRAYSIZE(row->id)) &&
            ph_explorer_valid_id(row->id) &&
            read_text(key, subkey, L"PortholeDeviceName", row->name, ARRAYSIZE(row->name)))
            count++;
    }
    RegCloseKey(key);
    return count;
}
