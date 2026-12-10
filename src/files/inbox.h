#ifndef PORTHOLE_FILES_INBOX_H
#define PORTHOLE_FILES_INBOX_H

/* Photos and videos the iPhone sends from the Share sheet (select several in Photos,
 * Share, Porthole). The phone sends the files themselves, so nothing is matched.
 *
 * Wire format: the phone says "PSHR 1 <count>\n", then for each file
 * "FILE <bytes> <name>\n" and the bytes; the PC answers "OK\n" once each file is
 * saved. "DONE\n" ends the batch and the PC answers "BYE\n". */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PH_INBOX_PORT 47733
#define PH_INBOX_MAX_FILES 500

typedef struct ph_inbox ph_inbox;

typedef struct ph_inbox_item {
    char id[33], name[96], path[1024], message[128];
    char digest[65];
    uint64_t bytes, total, batch;
    /* CANCELED: the person cancelled it on the iPhone; what arrived is gone. */
    enum { PH_INBOX_RECEIVING, PH_INBOX_INTERRUPTED, PH_INBOX_STORED, PH_INBOX_CANCELED } state;
} ph_inbox_item;

typedef enum ph_inbox_folder {
    PH_INBOX_FOLDER_OK,
    PH_INBOX_FOLDER_UNAVAILABLE, /* the receive folder is missing or can't be used */
    PH_INBOX_FOLDER_FULL         /* less free space than a transfer keeps in reserve */
} ph_inbox_folder;

typedef struct ph_inbox_callbacks {
    void *user;
    /* Whether the phone at this IPv4 address may send files. */
    bool (*allow)(void *user, const char *address);
    bool (*authorize)(void *user, const char *ticket);
    bool (*profile)(void *user, const char *ticket, char out[65]);
    void (*progress)(void *user, uint64_t batch, int done, int total);
    void (*item)(void *user, const ph_inbox_item *item);
    void (*saved)(void *user, const char *path); /* already in the receive folder */
    /* A finished legacy batch: each saved file's final path, one per line. */
    void (*received)(void *user, const char *paths, int count);
    /* Connection check: an authorized "PROBE 1 <id>", called just before the answer
     * is sent (session/check.h). */
    void (*probe)(void *user, const char *id, ph_inbox_folder folder);
    /* "REVOKE 1": the iPhone that owns this ticket forgot this PC and asks it to
     * forget the pairing too. True when the request was taken. */
    bool (*revoke)(void *user, const char *ticket);
} ph_inbox_callbacks;

/* Saves batches under dir, each in its own folder. */
ph_inbox *ph_inbox_start(const char *dir, const ph_inbox_callbacks *callbacks);
/* While the screen is shared, files from the iPhone are read no faster than
 * 12 MB/s, so the picture keeps its share of the Wi-Fi. */
void ph_inbox_screen_shared(ph_inbox *inbox, bool shared);
uint64_t ph_inbox_active_batch(ph_inbox *inbox);
/* Stops the named batch and deletes its incomplete file. A file ID limits a
 * history action to the displayed file. NULL stops from a confirmed batch card. */
bool ph_inbox_cancel_batch(ph_inbox *inbox, uint64_t batch, const char *file_id);
void ph_inbox_disconnect(ph_inbox *inbox);
void ph_inbox_stop(ph_inbox *inbox);

/* The share sheet reads this name from the PC on the network. */

/* The file count of a "PSHR 1 <count>" hello, or -1. */
int ph_inbox_parse_hello(const char *line);

/* Connection check: "PROBE 1 <16 hex>" in place of the hello. The PC answers
 * "READY <id>" or "NOTREADY <id> <folder|space>" and saves nothing. */
bool ph_inbox_parse_probe(const char *line, char id[17]);
/* Whether a file could be saved now. May touch the disk: not for the UI thread. */
ph_inbox_folder ph_inbox_folder_ready(const ph_inbox *inbox);
/* True while an authorized batch is being served. */
bool ph_inbox_receiving(ph_inbox *inbox);

#endif
