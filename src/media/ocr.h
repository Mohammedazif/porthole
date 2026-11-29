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

/* Whether Tesseract can be found. Looks at files only; starts no process. */
bool ph_ocr_available(void);

/* Starts recognizing a PNG (copied). NULL when OCR is unavailable or the input is too big. */
ph_ocr *ph_ocr_start(const uint8_t *png, size_t len);
/* Non-blocking. When DONE, *text (if given) receives the recognized text once: the
 * caller frees it. Trailing blank lines are removed. */
ph_ocr_state ph_ocr_poll(ph_ocr *ocr, char **text);
/* Stops recognition if it is still running, discards its result, and frees it. */
void ph_ocr_cancel(ph_ocr *ocr);

/* Tidies Tesseract's output in place: trims trailing spaces and page breaks and
 * keeps at most one blank line between paragraphs. Returns the new length. */
size_t ph_ocr_tidy(char *text);

#endif
