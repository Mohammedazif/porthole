#ifndef PORTHOLE_FILES_PAIRED_PHONES_H
#define PORTHOLE_FILES_PAIRED_PHONES_H

#include <stdbool.h>

#define PH_PAIRED_PHONE_LIMIT 8
#define PH_REVOKED_PHONE_LIMIT 32
#define PH_FORGOTTEN_PHONE_LIMIT 8

/* device: the iPhone's own tag for this PC (32 hex, from its install secret),
 * the same across its pairings here; empty for iPhones that don't send one. */
typedef struct ph_paired_phone {
    char key[33], id[65], seed[9], remote[64], alias[64], device[33];
} ph_paired_phone;

/* A forgotten iPhone that sent its device tag: pairing again gets back its
 * name and file history (history-<id>.bin). */
typedef struct ph_forgotten_phone {
    char id[65], device[33], remote[64], alias[64];
} ph_forgotten_phone;

typedef struct ph_paired_phones {
    ph_paired_phone items[PH_PAIRED_PHONE_LIMIT];
    int count, selected;
    char last_connected[65];
    char revoked[PH_REVOKED_PHONE_LIMIT][65];
    int revoked_count;
    ph_forgotten_phone forgotten[PH_FORGOTTEN_PHONE_LIMIT];
    int forgotten_count;
    /* Not saved: notes the last remember_forgotten dropped. Saving deletes
     * their file history, which nothing can bring back any more. */
    char dropped[2][65];
    int dropped_count;
} ph_paired_phones;

void ph_paired_phones_load(ph_paired_phones *phones);
bool ph_paired_phones_save(const ph_paired_phones *phones);
bool ph_paired_phone_identity(const char *key, char out[65]);
int ph_paired_phones_find(const ph_paired_phones *phones, const char *id);
/* The saved iPhone with this device tag, or -1. */
int ph_paired_phones_find_device(const ph_paired_phones *phones, const char *device);
bool ph_paired_phone_device_valid(const char *device);
bool ph_paired_phones_is_revoked(const ph_paired_phones *phones, const char *id);
void ph_paired_phones_revoke(ph_paired_phones *phones, const char *id);
const ph_paired_phone *ph_paired_phones_selected(const ph_paired_phones *phones);
/* Keeps a removed phone's name and history id under its device tag (if any).
 * Past the limit the oldest note goes, and its history with the next save. */
void ph_paired_phones_remember_forgotten(ph_paired_phones *phones, const ph_paired_phone *phone);
int ph_paired_phones_find_forgotten(const ph_paired_phones *phones, const char *device);
void ph_paired_phones_drop_forgotten(ph_paired_phones *phones, int index);

#endif
