#ifndef CMARK_AST_H
#define CMARK_AST_H

#include <stdio.h>
#include "references.h"
#include "node.h"
#include "buffer.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MAX_LINK_LABEL_LENGTH 1000

struct cmark_parser {
  struct cmark_mem *mem;
  struct cmark_reference_map *refmap;
  struct cmark_node *root;
  struct cmark_node *current;
  int line_number;
  bufsize_t offset;
  bufsize_t column;
  bufsize_t first_nonspace;
  bufsize_t first_nonspace_column;
  bufsize_t thematic_break_kill_pos;
  int indent;
  bool blank;
  bool partially_consumed_tab;
  cmark_strbuf curline;
  bufsize_t last_line_length;
  cmark_strbuf content;
  int options;
  bool last_buffer_ended_with_cr;
  bool bom_checked;
  // tail of an incomplete UTF-8 sequence held back for the next chunk
  // (only used with CMARK_OPT_VALIDATE_UTF8)
  uint8_t utf8_pending[4];
  bufsize_t utf8_pending_len;
  unsigned int total_size;
};

#ifdef __cplusplus
}
#endif

#endif
