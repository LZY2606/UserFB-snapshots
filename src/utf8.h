#ifndef CMARK_UTF8_H
#define CMARK_UTF8_H

#include <stdbool.h>
#include <stdint.h>
#include "buffer.h"

#ifdef __cplusplus
extern "C" {
#endif

void cmark_utf8proc_case_fold(cmark_strbuf *dest, const uint8_t *str,
                              bufsize_t len);
void cmark_utf8proc_encode_char(int32_t uc, cmark_strbuf *buf);
int cmark_utf8proc_iterate(const uint8_t *str, bufsize_t str_len, int32_t *dst);
void cmark_utf8proc_check(cmark_strbuf *dest, const uint8_t *line,
                          ptrdiff_t size);
/* Streaming variant of cmark_utf8proc_check for input that arrives in
 * pieces.  Bytes that might belong to an incomplete UTF-8 sequence at
 * the end of a piece are held back in pending (capacity 4, length in
 * *pending_len) instead of being validated, so that a sequence split
 * across pieces is not mistaken for invalid input.  Pass final=true
 * for the last piece of a line (or of the input) to flush the holdback;
 * a still-incomplete sequence is then invalid, exactly as if
 * cmark_utf8proc_check had seen the whole buffer at once. */
void cmark_utf8proc_check_stream(cmark_strbuf *dest, const uint8_t *line,
                                 ptrdiff_t size, uint8_t *pending,
                                 bufsize_t *pending_len, bool final);
int cmark_utf8proc_is_space(int32_t uc);
int cmark_utf8proc_is_punctuation_or_symbol(int32_t uc);

#ifdef __cplusplus
}
#endif

#endif
