#ifndef PORTHOLE_FILES_WINCLIP_H
#define PORTHOLE_FILES_WINCLIP_H

/* Pictures and text on the Windows clipboard. Elsewhere every call returns false. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
typedef struct ph_winclip_image ph_winclip_image;
typedef struct ph_winclip_snapshot {
    uint8_t *bytes;
    size_t size;
    uint32_t sequence;
    bool dib;
} ph_winclip_snapshot;

/* Create and destroy the hidden native clipboard owner on the UI thread. */
void ph_winclip_init(void);
void ph_winclip_shutdown(void);
uint32_t ph_winclip_sequence(void);
/* Skip all formats in the current generation when observation starts. */
void ph_winclip_baseline(void);
bool ph_winclip_read_new_text(char **out, size_t *len, size_t max);
bool ph_winclip_image_supported(const void *png, size_t len);

/* Copy a native image on the UI thread. The caller frees snapshot->bytes.
 * Convert DIB snapshots on a worker. Conversion may consume snapshot->bytes,
 * clearing the pointer. The caller frees the returned PNG. */
bool ph_winclip_snapshot_image(ph_winclip_snapshot *snapshot);
uint8_t *ph_winclip_convert_dib(ph_winclip_snapshot *snapshot, size_t *len);

/* Prepare on a worker, then publish on the UI thread if the clipboard sequence
 * still matches. Returns 1 if written, -1 on error, or 0 if superseded. */
ph_winclip_image *ph_winclip_prepare_image(const void *png, size_t len);
int ph_winclip_publish_image(ph_winclip_image *image, uint32_t expected);
void ph_winclip_discard_image(ph_winclip_image *image);
#endif

/* UTF-8 text, at most max bytes, with Windows newlines as LF. Caller frees *out. */
bool ph_winclip_read_text(char **out, size_t *len, size_t max);

/* Puts UTF-8 on the clipboard as CF_UNICODETEXT. Lone LF is stored as CRLF. */
bool ph_winclip_write_text(const char *utf8, size_t len);

#endif
