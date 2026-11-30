/********************************************************************
 *                                                                  *
 * THIS FILE IS PART OF THE Ogg CONTAINER SOURCE CODE.              *
 * USE, DISTRIBUTION AND REPRODUCTION OF THIS LIBRARY SOURCE IS     *
 * GOVERNED BY A BSD-STYLE SOURCE LICENSE INCLUDED WITH THIS SOURCE *
 * IN 'COPYING'. PLEASE READ THESE TERMS BEFORE DISTRIBUTING.       *
 *                                                                  *
 ********************************************************************

 function: rewrite packet body bytes in an existing, complete Ogg
           physical stream image without moving or re-framing pages

 ********************************************************************/

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <stdint.h>

#include <ogg/ogg.h>
#include <ogg/page_edit.h>

/* A page in the caller's image.  Offsets are absolute byte offsets. */
typedef struct {
  size_t offset;
  size_t header_len;
  size_t body_len;
  uint32_t serial;
  uint32_t pageno;
  unsigned char flags;
  unsigned char nsegs;
} page_rec;

/* A run of packet body bytes that is contiguous in the image.  A packet
   spanning several pages has one span per page (or per contiguous run of
   segments within a page). */
typedef struct {
  size_t offset;
  size_t length;
  size_t page;
} body_span;

/* Per-logical-stream decoder state used while walking the image. */
typedef struct {
  uint32_t serial;
  int seen_bos;
  int seen_eos;
  uint32_t next_pageno;
  int packet_open;          /* a packet is being assembled across segments */
  uint64_t next_packet;     /* index of the packet being assembled */
  size_t target_slot;       /* SIZE_MAX when not a target */
  size_t current_len;
  body_span *spans;
  size_t nspans;
  size_t span_cap;
} stream_rec;

/* Per-request edit resolution state. */
typedef struct {
  const ogg_packet_edit *edit;
  int resolved;
  int verified;
  size_t total_len;
  body_span *spans;
  size_t nspans;
} target_rec;

typedef struct {
  const unsigned char *bytes;
  size_t length;
  page_rec *pages;
  size_t npages;
  size_t pages_cap;
  stream_rec *streams;
  size_t nstreams;
  size_t streams_cap;
} parse_ctx;

static void *grow(void *ptr, size_t *cap, size_t need, size_t elem) {
  size_t next;
  void *p;

  if (need <= *cap) return ptr;
  next = *cap ? *cap : 8;
  while (next < need) {
    if (next > SIZE_MAX / 2) return NULL;
    next *= 2;
  }
  if (elem && next > SIZE_MAX / elem) return NULL;
  p = realloc(ptr, next * elem);
  if (!p) return NULL;
  *cap = next;
  return p;
}

static size_t find_stream(const parse_ctx *c, uint32_t serial) {
  size_t i;
  for (i = 0; i < c->nstreams; i++)
    if (c->streams[i].serial == serial) return i;
  return SIZE_MAX;
}

static int push_span(stream_rec *st, size_t offset, size_t length,
                     size_t page) {
  body_span *sp;

  if (!length) return 0;
  if (st->nspans &&
      st->spans[st->nspans - 1].page == page &&
      st->spans[st->nspans - 1].offset + st->spans[st->nspans - 1].length
          == offset) {
    st->spans[st->nspans - 1].length += length;
    return 0;
  }
  sp = grow(st->spans, &st->span_cap, st->nspans + 1, sizeof(*sp));
  if (!sp) return -1;
  st->spans = sp;
  st->spans[st->nspans].offset = offset;
  st->spans[st->nspans].length = length;
  st->spans[st->nspans].page = page;
  st->nspans++;
  return 0;
}

/* Verify a page's CRC with libogg's own page checksum implementation,
   without touching the caller's bytes.  header_len is at most 282. */
static int page_crc_ok(const unsigned char *bytes, size_t offset,
                       size_t header_len, size_t body_len) {
  unsigned char header[27 + 255];
  ogg_page page;
  uint32_t stored;

  if (header_len > sizeof(header)) return 0;
  memcpy(header, bytes + offset, header_len);
  page.header = header;
  page.header_len = (long)header_len;
  page.body = (unsigned char *)(bytes + offset + header_len);
  page.body_len = (long)body_len;
  ogg_page_checksum_set(&page);

  stored = (uint32_t)bytes[offset + 22] |
           ((uint32_t)bytes[offset + 23] << 8) |
           ((uint32_t)bytes[offset + 24] << 16) |
           ((uint32_t)bytes[offset + 25] << 24);

  return header[22] == (unsigned char)(stored & 0xff) &&
         header[23] == (unsigned char)((stored >> 8) & 0xff) &&
         header[24] == (unsigned char)((stored >> 16) & 0xff) &&
         header[25] == (unsigned char)((stored >> 24) & 0xff);
}

/* Locate the edit a packet belongs to, or SIZE_MAX. */
static size_t target_slot_for(const target_rec *targets, size_t count,
                              uint32_t serial, uint64_t index) {
  size_t i;
  for (i = 0; i < count; i++)
    if (targets[i].edit->serial == serial &&
        targets[i].edit->packet_index == index)
      return i;
  return SIZE_MAX;
}

/* Parse and fully validate the image, resolving every requested packet to
   its body spans.  Read-only with respect to the caller's bytes. */
static int parse_image(parse_ctx *c, unsigned char *bytes, size_t length,
                       size_t count, target_rec *targets) {
  size_t pos = 0;

  memset(c, 0, sizeof(*c));
  c->bytes = bytes;
  c->length = length;

  while (pos < length) {
    const unsigned char *p = bytes + pos;
    size_t header_len, body_len, i, run;
    uint32_t serial, pageno;
    unsigned char flags, nsegs;
    page_rec *pr;
    size_t si;
    stream_rec *st;

    if (length - pos < 27) return -1;
    if (memcmp(p, "OggS", 4) != 0) return -1;
    if (p[4] != 0) return -1;             /* unsupported stream version */

    flags = p[5];
    nsegs = p[26];
    header_len = 27 + (size_t)nsegs;
    if (length - pos < header_len) return -1;

    body_len = 0;
    for (i = 0; i < nsegs; i++) body_len += p[27 + i];
    if (length - pos - header_len < body_len) return -1;

    if (!page_crc_ok(bytes, pos, header_len, body_len)) return -1;

    serial = (uint32_t)p[14] | ((uint32_t)p[15] << 8) |
             ((uint32_t)p[16] << 16) | ((uint32_t)p[17] << 24);
    pageno = (uint32_t)p[18] | ((uint32_t)p[19] << 8) |
             ((uint32_t)p[20] << 16) | ((uint32_t)p[21] << 24);

    /* Record the page. */
    pr = grow(c->pages, &c->pages_cap, c->npages + 1, sizeof(*pr));
    if (!pr) return -1;
    c->pages = pr;
    pr = &c->pages[c->npages];
    pr->offset = pos;
    pr->header_len = header_len;
    pr->body_len = body_len;
    pr->serial = serial;
    pr->pageno = pageno;
    pr->flags = flags;
    pr->nsegs = nsegs;

    /* Find or create the logical stream and check page sequencing. */
    si = find_stream(c, serial);
    if (si == SIZE_MAX) {
      stream_rec *ns;
      ns = grow(c->streams, &c->streams_cap, c->nstreams + 1, sizeof(*ns));
      if (!ns) return -1;
      c->streams = ns;
      si = c->nstreams++;
      st = &c->streams[si];
      memset(st, 0, sizeof(*st));
      st->serial = serial;
      st->target_slot = SIZE_MAX;

      /* A stream must start with its BOS page, numbered zero. */
      if (!(flags & 0x02) || pageno != 0) return -1;
      st->seen_bos = 1;
      st->next_pageno = 1;
      /* A first page may not continue a packet. */
      if (flags & 0x01) return -1;
    } else {
      st = &c->streams[si];
      if (st->seen_eos) return -1;       /* page after EOS */
      if (flags & 0x02) return -1;       /* duplicate BOS */
      if (pageno != st->next_pageno) return -1;
      st->next_pageno = pageno + 1;
      if ((flags & 0x01) != (st->packet_open ? 0x01 : 0x00)) return -1;
    }
    if (flags & 0x04) st->seen_eos = 1;

    /* Walk the lacing table and number packets.  A lacing value below 255
       ends a packet; zero values terminate zero-length packets and the
       final zero of a 255-multiple packet. */
    run = 0;
    for (i = 0; i < nsegs; i++) {
      size_t val = p[27 + i];

      if (!st->packet_open) {
        st->target_slot = target_slot_for(targets, count, serial,
                                          st->next_packet);
        st->current_len = 0;
        st->nspans = 0;
        st->packet_open = 1;
      }

      if (st->target_slot != SIZE_MAX && val) {
        if (push_span(st, pos + header_len + run, val, c->npages) != 0)
          return -1;
        st->current_len += val;
      }
      run += val;

      if (val < 255) {
        if (st->target_slot != SIZE_MAX) {
          target_rec *t = &targets[st->target_slot];
          if (t->resolved) return -1;
          t->total_len = st->current_len;
          t->nspans = st->nspans;
          if (st->nspans) {
            t->spans = malloc(st->nspans * sizeof(*t->spans));
            if (!t->spans) return -1;
            memcpy(t->spans, st->spans, st->nspans * sizeof(*t->spans));
          }
          t->resolved = 1;
        }
        st->packet_open = 0;
        st->next_packet++;
        st->target_slot = SIZE_MAX;
        st->current_len = 0;
        st->nspans = 0;
      }
    }

    c->npages++;
    pos += header_len + body_len;
  }

  if (c->npages == 0 || c->nstreams == 0) return -1;

  /* Every logical stream must be complete: EOS seen and no packet left
     half-finished at the end. */
  for (size_t i = 0; i < c->nstreams; i++) {
    stream_rec *st = &c->streams[i];
    if (!st->seen_bos || !st->seen_eos || st->packet_open) return -1;
  }

  return 0;
}

static int ranges_overlap(const unsigned char *a, size_t alen,
                          const unsigned char *b, size_t blen) {
  uintptr_t ap, bp;
  if (!alen || !blen || !a || !b) return 0;
  ap = (uintptr_t)a;
  bp = (uintptr_t)b;
  return ap < bp + blen && bp < ap + alen;
}

/* Feed the (already rewritten) image back through libogg's normal sync and
   stream decode path and confirm every target decodes to the requested
   bytes.  The caller's bytes are not modified. */
static int framing_verify(const unsigned char *bytes, size_t length,
                          const parse_ctx *c, target_rec *targets,
                          size_t count) {
  ogg_sync_state oy;
  ogg_stream_state *decs = NULL;
  size_t i, seen = 0;
  int rc = -1;
  char *buffer;

  if (length > (size_t)INT_MAX - 4096) return -1;
  if (ogg_sync_init(&oy) != 0) return -1;

  buffer = ogg_sync_buffer(&oy, (long)length);
  if (!buffer) goto done;
  memcpy(buffer, bytes, length);
  if (ogg_sync_wrote(&oy, (long)length) != 0) goto done;

  if (c->nstreams) {
    decs = calloc(c->nstreams, sizeof(*decs));
    if (!decs) goto done;
    for (i = 0; i < c->nstreams; i++) {
      decs[i].body_data = NULL;
      if (ogg_stream_init(&decs[i], (int)c->streams[i].serial) != 0)
        goto done;
    }
  }

  for (;;) {
    ogg_page page;
    int r = ogg_sync_pageout(&oy, &page);
    size_t si;
    ogg_stream_state *dec;
    ogg_packet op;
    int pr;

    if (r == 0) break;
    if (r != 1) goto done;
    if (seen >= c->npages) goto done;
    if ((size_t)page.header_len != c->pages[seen].header_len ||
        (size_t)page.body_len != c->pages[seen].body_len)
      goto done;

    si = find_stream(c, (uint32_t)ogg_page_serialno(&page));
    if (si == SIZE_MAX) goto done;
    dec = &decs[si];
    if (ogg_stream_pagein(dec, &page) != 0) goto done;

    while ((pr = ogg_stream_packetout(dec, &op)) == 1) {
      size_t k;
      for (k = 0; k < count; k++) {
        const ogg_packet_edit *e = targets[k].edit;
        if (e->serial != c->streams[si].serial) continue;
        if ((uint64_t)op.packetno != e->packet_index) continue;
        if (op.bytes < 0 || (size_t)op.bytes != e->length) goto done;
        if (e->length && memcmp(op.packet, targets[k].edit->after,
                                e->length) != 0)
          goto done;
        targets[k].verified = 1;
      }
    }
    if (pr < 0) goto done;
    seen++;
  }

  if (seen != c->npages) goto done;
  for (i = 0; i < count; i++)
    if (!targets[i].verified) goto done;

  rc = 0;

done:
  if (decs) {
    for (i = 0; i < c->nstreams; i++)
      if (decs[i].body_data) ogg_stream_clear(&decs[i]);
    free(decs);
  }
  ogg_sync_clear(&oy);
  return rc;
}

int ogg_rewrite_packets(unsigned char *bytes, size_t length,
                        const ogg_packet_edit *edits, size_t count) {
  parse_ctx ctx;
  target_rec *targets = NULL;
  unsigned char *touched = NULL;
  size_t *touched_list = NULL;
  unsigned char **page_saves = NULL;
  size_t ntouched = 0;
  size_t i, j;
  int rc = -1;

  if (count && !edits) return -1;
  if (length && !bytes) return -1;

  /* Duplicate targets are always rejected, even before resolving. */
  for (i = 0; i < count; i++)
    for (j = i + 1; j < count; j++)
      if (edits[i].serial == edits[j].serial &&
          edits[i].packet_index == edits[j].packet_index)
        return -1;

  if (count) {
    targets = calloc(count, sizeof(*targets));
    if (!targets) return -1;
    for (i = 0; i < count; i++) targets[i].edit = &edits[i];
  }

  if (parse_image(&ctx, bytes, length, count, targets) != 0)
    goto done;

  if (!count) {
    /* Validation only. */
    rc = framing_verify(bytes, length, &ctx, targets, count) == 0 ? 0 : -1;
    goto done;
  }

  /* Resolve and validate every edit against the current image before any
     byte is written. */
  for (i = 0; i < count; i++) {
    const ogg_packet_edit *e = &edits[i];
    target_rec *t = &targets[i];
    size_t written = 0;

    if (!t->resolved) goto done;
    if (e->length && (!e->before || !e->after)) goto done;
    if (t->total_len != e->length) goto done;
    if (ranges_overlap(bytes, length, e->before, e->length) ||
        ranges_overlap(bytes, length, e->after, e->length))
      goto done;

    for (j = 0; j < t->nspans; j++) {
      const body_span *sp = &t->spans[j];
      if (sp->length > e->length - written) goto done;
      if (e->length && memcmp(bytes + sp->offset,
                              e->before + written, sp->length) != 0)
        goto done;
      written += sp->length;
    }
    if (written != e->length) goto done;
  }

  /* Collect the pages that will change so their CRCs are recomputed once
     each and so an emergency rollback is possible. */
  touched = calloc(ctx.npages ? ctx.npages : 1, 1);
  touched_list = malloc((ctx.npages ? ctx.npages : 1) * sizeof(*touched_list));
  page_saves = calloc(ctx.npages ? ctx.npages : 1, sizeof(*page_saves));
  if (!touched || !touched_list || !page_saves) goto done;

  for (i = 0; i < count; i++)
    for (j = 0; j < targets[i].nspans; j++) {
      size_t pg = targets[i].spans[j].page;
      if (!touched[pg]) {
        touched[pg] = 1;
        touched_list[ntouched++] = pg;
      }
    }

  for (i = 0; i < ntouched; i++) {
    page_rec *pr = &ctx.pages[touched_list[i]];
    size_t total = pr->header_len + pr->body_len;
    page_saves[i] = malloc(total ? total : 1);
    if (!page_saves[i]) goto done;
    memcpy(page_saves[i], bytes + pr->offset, total);
  }

  /* Apply all same-length body writes. */
  for (i = 0; i < count; i++) {
    const ogg_packet_edit *e = &edits[i];
    size_t written = 0;
    for (j = 0; j < targets[i].nspans; j++) {
      const body_span *sp = &targets[i].spans[j];
      memcpy(bytes + sp->offset, e->after + written, sp->length);
      written += sp->length;
    }
  }

  /* Recompute each affected page exactly once, with libogg's own checksum
     routine; all other pages are left byte-for-byte untouched. */
  for (i = 0; i < ntouched; i++) {
    page_rec *pr = &ctx.pages[touched_list[i]];
    ogg_page page;
    page.header = bytes + pr->offset;
    page.header_len = (long)pr->header_len;
    page.body = bytes + pr->offset + pr->header_len;
    page.body_len = (long)pr->body_len;
    ogg_page_checksum_set(&page);
  }

  if (framing_verify(bytes, length, &ctx, targets, count) != 0) {
    for (i = 0; i < ntouched; i++) {
      page_rec *pr = &ctx.pages[touched_list[i]];
      memcpy(bytes + pr->offset, page_saves[i],
             pr->header_len + pr->body_len);
    }
    goto done;
  }

  rc = 0;

done:
  if (page_saves) {
    for (i = 0; i < ntouched; i++) free(page_saves[i]);
    free(page_saves);
  }
  free(touched_list);
  free(touched);
  if (targets) {
    for (i = 0; i < count; i++) free(targets[i].spans);
    free(targets);
  }
  if (ctx.streams) {
    for (i = 0; i < ctx.nstreams; i++) free(ctx.streams[i].spans);
    free(ctx.streams);
  }
  free(ctx.pages);
  return rc;
}
