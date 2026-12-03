#ifndef PORTHOLE_MEDIA_OCR_H
#define PORTHOLE_MEDIA_OCR_H

/* Text recognition for Screen snip, on this PC only. Tesseract runs as its own
 * process on a worker thread, with the English model. The picture goes in
 * through a pipe and the text comes back through one, so neither is written to
 * disk, and a crash in recognition can't take Porthole with it.
 *
 * Where Tesseract is looked for: PORTHOLE_TESSERACT (and PORTHOLE_TESSDATA),
 * then "ocr/tesseract(.exe)" and "ocr/tessdata" beside porthole, then
 * "tesseract" on PATH with the system's language data. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "video/crop.h"

/* Bounds: the picture handed over, the text taken back, and the time allowed. */
#define PH_OCR_MAX_INPUT (24u * 1024u * 1024u)
#define PH_OCR_MAX_TEXT (64u * 1024u)
#define PH_OCR_TIMEOUT_MS 20000

typedef enum ph_ocr_state {
    PH_OCR_RUNNING,
    PH_OCR_DONE,       /* text is ready; empty when none was found */
    PH_OCR_NO_MODEL,   /* Tesseract ran but has no English model */
    PH_OCR_FAILED      /* couldn't start, crashed, or took too long */
} ph_ocr_state;

typedef struct ph_ocr ph_ocr;

typedef struct ph_ocr_word {
    ph_rect box; /* In pixels relative to the PNG sent to Tesseract. */
    const char *text;
    unsigned line, paragraph;
} ph_ocr_word;

typedef struct ph_ocr_result {
    ph_ocr_word *words; /* Reading order. */
    size_t count;
    char *storage;
} ph_ocr_result;

/* Whether Tesseract can be found. Looks at files only; starts no process. */
bool ph_ocr_available(void);

/* Starts recognizing a PNG (copied). NULL when OCR is unavailable or the input is too big. */
ph_ocr *ph_ocr_start(const uint8_t *png, size_t len);
/* Non-blocking. When DONE, *result (if given) receives the result once. */
ph_ocr_state ph_ocr_poll(ph_ocr *ocr, ph_ocr_result **result);
/* Stops recognition if it is still running, discards its result, and frees it. */
void ph_ocr_cancel(ph_ocr *ocr);

void ph_ocr_result_free(ph_ocr_result *result);
/* Allocates the text of the half-open word range [first, end). */
char *ph_ocr_result_text(const ph_ocr_result *result, size_t first, size_t end);

#endif
