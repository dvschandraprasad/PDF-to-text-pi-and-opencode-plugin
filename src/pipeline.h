#ifndef PDFTEXT_PIPELINE_H
#define PDFTEXT_PIPELINE_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t *p;
    size_t len;
    size_t cap;
} Buf;

void buf_free(Buf *b);
void buf_reserve(Buf *b, size_t extra);
void buf_put(Buf *b, uint8_t c);
void buf_putn(Buf *b, const void *p, size_t n);
void buf_puts(Buf *b, const char *s);

/* In-place trims on a slice: returns trimmed slice bounds. */
size_t slice_trim_left(const uint8_t *s, size_t len);
size_t slice_trim_right(const uint8_t *s, size_t len);

/* Normalize one extracted page: CRLF -> LF, strip trailing spaces per line,
   collapse runs of 3+ newlines to 2, trim both ends. */
void normalize_page(const char *in, size_t len, Buf *out);

/* Post-processing pipeline stages (exact ports of the Rust functions). */
void dedup_math(const uint8_t *in, size_t len, Buf *out);
void math_to_latex(const uint8_t *in, size_t len, Buf *out);
void dedup_latex_fused(const uint8_t *in, size_t len, Buf *out);
void table_rows(const uint8_t *in, size_t len, Buf *out);
void wrap_equations(const uint8_t *in, size_t len, Buf *out);
void merge_paragraphs(const uint8_t *in, size_t len, Buf *out);
void add_headings(const uint8_t *in, size_t len, Buf *out);
void extract_equation_lines(const uint8_t *in, size_t len, Buf *out);

/* The fused optimized pipeline: dedup_math + math_to_latex, then the line passes. */
void pipeline_run(const uint8_t *in, size_t len, Buf *out, int add_garbled_note);

/* Shared helpers exposed for tests. */
uint32_t utf8_decode(const uint8_t *s, size_t len, int *adv);
int utf8_encode(uint32_t cp, uint8_t out[4]);
int is_math_cp(uint32_t cp);
int is_list_marker(const uint8_t *t, size_t len);

#endif
