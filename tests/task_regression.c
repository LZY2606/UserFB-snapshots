/* Regression tests for ogg_rewrite_packets() (PacketEdit group).
 *
 * The sample is a complete physical Ogg image with two multiplexed logical
 * streams.  One stream contains a packet that spans several pages, packets
 * whose lacing ends with a zero (a 255 multiple), a zero-length packet, and
 * several packets sharing a page so that multiple edits land on one page.
 * The other stream is interleaved and mostly untouched.
 */
#include "task_support/check.h"

#include <ogg/ogg.h>
#include <ogg/page_edit.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BIG_LEN ((size_t)(255 * 260 + 1)) /* spans two pages, not a multiple */
#define IMAGE_CAP 90000
#define MAX_PAGES 64

static unsigned char src_big[BIG_LEN];
static unsigned char src_a0[1];
static unsigned char src_a2[2];
static unsigned char src_a3[510]; /* exactly 2 * 255 */
static unsigned char src_a5[1];
static unsigned char src_b0[3];
static unsigned char src_b1[200];
static unsigned char src_b2[1];

static int sample_ready;

static void init_sample(void) {
  size_t i;
  if (sample_ready) return;
  for (i = 0; i < BIG_LEN; i++)
    src_big[i] = (unsigned char)((i * 37 + 11) & 0xff);
  src_a0[0] = 0x41;
  src_a2[0] = 0x21;
  src_a2[1] = 0x22;
  for (i = 0; i < sizeof(src_a3); i++)
    src_a3[i] = (unsigned char)((i * 7 + 3) & 0xff);
  src_a5[0] = 0x5a;
  src_b0[0] = 0xb0;
  src_b0[1] = 0xb1;
  src_b0[2] = 0xb2;
  for (i = 0; i < sizeof(src_b1); i++)
    src_b1[i] = (unsigned char)((i * 13 + 5) & 0xff);
  src_b2[0] = 0xee;
  sample_ready = 1;
}

static void push(ogg_stream_state *s, const unsigned char *data, long bytes,
                 long bos, long eos) {
  ogg_packet p;
  p.packet = (unsigned char *)data;
  p.bytes = bytes;
  p.b_o_s = bos;
  p.e_o_s = eos;
  p.granulepos = 0;
  p.packetno = 0;
  if (ogg_stream_packetin(s, &p) != 0) abort();
}

static void drain(ogg_stream_state *s, unsigned char *image, size_t *n) {
  ogg_page pg;
  while (ogg_stream_flush(s, &pg)) {
    if (*n + (size_t)pg.header_len + (size_t)pg.body_len > IMAGE_CAP) abort();
    memcpy(image + *n, pg.header, (size_t)pg.header_len);
    memcpy(image + *n + pg.header_len, pg.body, (size_t)pg.body_len);
    *n += (size_t)pg.header_len + (size_t)pg.body_len;
  }
}

/* Build the sample image.  Page order: A0, B0, big part 1, big part 2,
   A tail (packets 2,3,4,5), B tail. */
static size_t build_image(unsigned char *image) {
  ogg_stream_state a, b;
  size_t n = 0;

  init_sample();
  if (ogg_stream_init(&a, 19) || ogg_stream_init(&b, 31)) abort();

  push(&a, src_a0, 1, 1, 0);
  drain(&a, image, &n);

  push(&b, src_b0, 3, 1, 0);
  drain(&b, image, &n);

  push(&a, src_big, (long)BIG_LEN, 0, 0);
  drain(&a, image, &n);

  push(&a, src_a2, 2, 0, 0);
  push(&a, src_a3, 510, 0, 0);
  push(&a, NULL, 0, 0, 0); /* zero-length packet */
  push(&a, src_a5, 1, 0, 1);
  drain(&a, image, &n);

  push(&b, src_b1, 200, 0, 0);
  push(&b, src_b2, 1, 0, 1);
  drain(&b, image, &n);

  ogg_stream_clear(&a);
  ogg_stream_clear(&b);
  return n;
}

typedef struct {
  size_t offset;
  long header_len;
  long body_len;
  int serial;
  long pageno;
  int flags;
} page_desc;

static int parse_pages(const unsigned char *b, size_t len, page_desc *out,
                       int max) {
  size_t pos = 0;
  int n = 0;
  while (pos < len) {
    size_t i;
    long hl, bl;
    int ns;
    if (len - pos < 27) return -1;
    if (memcmp(b + pos, "OggS", 4)) return -1;
    ns = b[pos + 26];
    hl = 27 + ns;
    bl = 0;
    for (i = 0; i < (size_t)ns; i++) bl += b[pos + 27 + i];
    if (len - pos < (size_t)(hl + bl)) return -1;
    if (n >= max) return -1;
    out[n].offset = pos;
    out[n].header_len = hl;
    out[n].body_len = bl;
    out[n].serial = (int)((unsigned)b[pos + 14] | ((unsigned)b[pos + 15] << 8) |
                          ((unsigned)b[pos + 16] << 16) |
                          ((unsigned)b[pos + 17] << 24));
    out[n].pageno = (long)((unsigned)b[pos + 18] |
                           ((unsigned)b[pos + 19] << 8) |
                           ((unsigned)b[pos + 20] << 16) |
                           ((unsigned)b[pos + 21] << 24));
    out[n].flags = b[pos + 5];
    n++;
    pos += (size_t)(hl + bl);
  }
  return n;
}

/* Mark every page that carries bytes of the given packet. */
static void mark_packet_pages(const unsigned char *b, size_t len, int serial,
                              unsigned long long target, unsigned char *mark,
                              int npages) {
  page_desc pages[MAX_PAGES];
  int n = parse_pages(b, len, pages, MAX_PAGES);
  int pi;
  unsigned long long packet = 0;
  int seen_serial = 0;

  if (n < 0) abort();
  for (pi = 0; pi < n && pi < npages; pi++) {
    int i;
    int ns;
    if (pages[pi].serial != serial) continue;
    if (!seen_serial) {
      packet = 0;
      seen_serial = 1;
    }
    ns = b[pages[pi].offset + 26];
    for (i = 0; i < ns; i++) {
      unsigned val = b[pages[pi].offset + 27 + i];
      if (packet == target) mark[pi] = 1;
      if (val < 255) packet++;
    }
  }
}

/* Decode the whole image with libogg and confirm page structure survives and
   the packet bytes are the expected ones.  Returns 0 on success. */
static int verify_image(const unsigned char *orig, const unsigned char *now,
                        size_t len, const unsigned char *touched,
                        int npages) {
  page_desc po[MAX_PAGES], pn[MAX_PAGES];
  int no, nn, pi;
  ogg_sync_state oy;
  ogg_stream_state da, db;
  int got_a = 0, got_b = 0;
  int pages_out = 0;

  no = parse_pages(orig, len, po, MAX_PAGES);
  nn = parse_pages(now, len, pn, MAX_PAGES);
  TASK_CHECK(no > 0);
  TASK_CHECK(no == npages);
  TASK_CHECK(nn == no);

  /* Page layout and headers are unchanged; the CRC field may differ and is
     checked separately by having libogg re-validate every page. */
  for (pi = 0; pi < no; pi++) {
    TASK_CHECK(pn[pi].offset == po[pi].offset);
    TASK_CHECK(pn[pi].header_len == po[pi].header_len);
    TASK_CHECK(pn[pi].body_len == po[pi].body_len);
    TASK_CHECK(pn[pi].serial == po[pi].serial);
    TASK_CHECK(pn[pi].pageno == po[pi].pageno);
    TASK_CHECK(pn[pi].flags == po[pi].flags);

    TASK_CHECK(!memcmp(now + pn[pi].offset, orig + po[pi].offset, 22));
    TASK_CHECK(!memcmp(now + pn[pi].offset + 26,
                       orig + po[pi].offset + 26,
                       (size_t)(pn[pi].header_len - 26)));
    if (!touched[pi])
      TASK_CHECK(!memcmp(now + pn[pi].offset, orig + po[pi].offset,
                         (size_t)(pn[pi].header_len + pn[pi].body_len)));
  }

  TASK_CHECK(!ogg_sync_init(&oy));
  TASK_CHECK(!ogg_stream_init(&da, 19));
  TASK_CHECK(!ogg_stream_init(&db, 31));
  TASK_CHECK(ogg_sync_buffer(&oy, (long)len) != NULL);
  memcpy(ogg_sync_buffer(&oy, (long)len), now, len);
  TASK_CHECK(!ogg_sync_wrote(&oy, (long)len));

  for (;;) {
    ogg_page page;
    int r = ogg_sync_pageout(&oy, &page);
    ogg_packet op;
    ogg_stream_state *dec;
    int pr;
    if (r == 0) break;
    TASK_CHECK(r == 1); /* -1 would mean a page failed its CRC */
    pages_out++;
    dec = ogg_page_serialno(&page) == 19 ? &da : &db;
    TASK_CHECK(!ogg_stream_pagein(dec, &page));
    while ((pr = ogg_stream_packetout(dec, &op)) == 1) {
      if (dec == &da) {
        if (got_a == 0) TASK_CHECK(op.bytes == 1 && !memcmp(op.packet, src_a0, 1));
        else if (got_a == 1)
          TASK_CHECK(op.bytes == (long)BIG_LEN);
        else if (got_a == 2) TASK_CHECK(op.bytes == 2);
        else if (got_a == 3) TASK_CHECK(op.bytes == 510);
        else if (got_a == 4) TASK_CHECK(op.bytes == 0);
        else if (got_a == 5) TASK_CHECK(op.bytes == 1);
        else TASK_CHECK(0);
        got_a++;
      } else {
        if (got_b == 0) TASK_CHECK(op.bytes == 3);
        else if (got_b == 1) TASK_CHECK(op.bytes == 200 && !memcmp(op.packet, src_b1, 200));
        else if (got_b == 2) TASK_CHECK(op.bytes == 1 && !memcmp(op.packet, src_b2, 1));
        else TASK_CHECK(0);
        got_b++;
      }
    }
    TASK_CHECK(pr == 0);
  }
  TASK_CHECK(pages_out == no);
  TASK_CHECK(got_a == 6);
  TASK_CHECK(got_b == 3);

  ogg_stream_clear(&da);
  ogg_stream_clear(&db);
  ogg_sync_clear(&oy);
  return 0;
}

static int test_success(void) {
  unsigned char *orig = malloc(IMAGE_CAP);
  unsigned char *work = malloc(IMAGE_CAP);
  unsigned char big_after[BIG_LEN];
  unsigned char a2_after[2], a3_after[510], a5_after[1], b0_after[3];
  unsigned char touched[MAX_PAGES];
  page_desc pages[MAX_PAGES];
  size_t len, i;
  int npages;

  TASK_CHECK(orig && work);
  init_sample();
  len = build_image(orig);
  memcpy(work, orig, len);

  for (i = 0; i < BIG_LEN; i++) big_after[i] = src_big[i] ^ 0x5a;
  a2_after[0] = 0x91;
  a2_after[1] = 0x92;
  for (i = 0; i < sizeof(a3_after); i++) a3_after[i] = src_a3[i] ^ 0x33;
  a5_after[0] = 0x6b;
  b0_after[0] = 0x01;
  b0_after[1] = 0x02;
  b0_after[2] = 0x03;

  {
    ogg_packet_edit edits[] = {
        {19, 1, src_big, big_after, BIG_LEN},
        {19, 2, src_a2, a2_after, 2},
        {19, 3, src_a3, a3_after, 510},
        {19, 4, NULL, NULL, 0}, /* zero-length packet, no-op edit */
        {19, 5, src_a5, a5_after, 1},
        {31, 0, src_b0, b0_after, 3},
    };
    TASK_CHECK(ogg_rewrite_packets(work, len, edits, 6) == 0);
  }

  TASK_CHECK(len == build_image(orig));
  npages = parse_pages(orig, len, pages, MAX_PAGES);
  TASK_CHECK(npages > 0 && npages <= MAX_PAGES);
  memset(touched, 0, sizeof(touched));

  /* Packets 1 (two pages), 2, 3 and 5 must have changed; packet 4 is empty. */
  mark_packet_pages(orig, len, 19, 1, touched, npages);
  mark_packet_pages(orig, len, 19, 2, touched, npages);
  mark_packet_pages(orig, len, 19, 3, touched, npages);
  mark_packet_pages(orig, len, 19, 5, touched, npages);
  mark_packet_pages(orig, len, 31, 0, touched, npages);

  /* At least one page carries two changed packets (same-page merge path). */
  {
    unsigned char only_a2[MAX_PAGES], only_a3[MAX_PAGES];
    int shared = 0;
    memset(only_a2, 0, sizeof(only_a2));
    memset(only_a3, 0, sizeof(only_a3));
    mark_packet_pages(orig, len, 19, 2, only_a2, npages);
    mark_packet_pages(orig, len, 19, 3, only_a3, npages);
    for (i = 0; i < (size_t)npages; i++)
      if (only_a2[i] && only_a3[i]) shared = 1;
    TASK_CHECK(shared);
  }

  /* Confirm the big packet really crossed pages (continued flag seen). */
  {
    int continued = 0;
    for (i = 0; i < (size_t)npages; i++)
      if (pages[i].serial == 19 && (pages[i].flags & 0x01)) continued = 1;
    TASK_CHECK(continued);
  }

  /* Spot-check the rewritten body in place on the first continued page,
     which carries packet 1 from body offset 255*255 onward. */
  {
    int found_big = 0;
    for (i = 0; i < (size_t)npages; i++) {
      if (pages[i].serial == 19 && (pages[i].flags & 0x01)) {
        TASK_CHECK(work[pages[i].offset + pages[i].header_len] ==
                   big_after[255 * 255]);
        found_big = 1;
        break;
      }
    }
    TASK_CHECK(found_big);
  }

  /* Across the whole image, exactly the targeted packet body bytes differ;
     no header, lacing, granule, page-number or unrelated body byte moved. */
  {
    size_t diff = 0;
    for (i = 0; i < (size_t)npages; i++) {
      long k;
      const size_t body = pages[i].offset + (size_t)pages[i].header_len;
      for (k = 0; k < pages[i].body_len; k++)
        if (orig[body + (size_t)k] != work[body + (size_t)k]) diff++;
    }
    TASK_CHECK(diff == BIG_LEN + 2 + 510 + 1 + 3);
  }

  TASK_CHECK(verify_image(orig, work, len, touched, npages) == 0);

  free(work);
  free(orig);
  return 0;
}

/* Rewrite of the exact expected bytes, for byte-level packet comparison. */
static int check_packet_bytes(const unsigned char *now, size_t len) {
  ogg_sync_state oy;
  ogg_stream_state da, db;
  int got_a = 0, got_b = 0;
  unsigned char big_after[BIG_LEN];
  unsigned char a2_after[2], a3_after[510], a5_after[1], b0_after[3];
  size_t i;

  for (i = 0; i < BIG_LEN; i++) big_after[i] = src_big[i] ^ 0x5a;
  a2_after[0] = 0x91;
  a2_after[1] = 0x92;
  for (i = 0; i < sizeof(a3_after); i++) a3_after[i] = src_a3[i] ^ 0x33;
  a5_after[0] = 0x6b;
  b0_after[0] = 0x01;
  b0_after[1] = 0x02;
  b0_after[2] = 0x03;

  TASK_CHECK(!ogg_sync_init(&oy));
  TASK_CHECK(!ogg_stream_init(&da, 19));
  TASK_CHECK(!ogg_stream_init(&db, 31));
  TASK_CHECK(ogg_sync_buffer(&oy, (long)len) != NULL);
  memcpy(ogg_sync_buffer(&oy, (long)len), now, len);
  TASK_CHECK(!ogg_sync_wrote(&oy, (long)len));

  for (;;) {
    ogg_page page;
    ogg_packet op;
    ogg_stream_state *dec;
    int r = ogg_sync_pageout(&oy, &page);
    int pr;
    if (r == 0) break;
    TASK_CHECK(r == 1);
    dec = ogg_page_serialno(&page) == 19 ? &da : &db;
    TASK_CHECK(!ogg_stream_pagein(dec, &page));
    while ((pr = ogg_stream_packetout(dec, &op)) == 1) {
      if (dec == &da) {
        const unsigned char *expect = NULL;
        long n = 0;
        if (got_a == 0) { expect = src_a0; n = 1; }
        else if (got_a == 1) { expect = big_after; n = (long)BIG_LEN; }
        else if (got_a == 2) { expect = a2_after; n = 2; }
        else if (got_a == 3) { expect = a3_after; n = 510; }
        else if (got_a == 4) { expect = NULL; n = 0; }
        else if (got_a == 5) { expect = a5_after; n = 1; }
        else TASK_CHECK(0);
        TASK_CHECK(op.bytes == n);
        if (n) TASK_CHECK(!memcmp(op.packet, expect, (size_t)n));
        got_a++;
      } else {
        if (got_b == 0) {
          TASK_CHECK(op.bytes == 3 && !memcmp(op.packet, b0_after, 3));
        } else if (got_b == 1) {
          TASK_CHECK(op.bytes == 200 && !memcmp(op.packet, src_b1, 200));
        } else if (got_b == 2) {
          TASK_CHECK(op.bytes == 1 && !memcmp(op.packet, src_b2, 1));
        } else {
          TASK_CHECK(0);
        }
        got_b++;
      }
    }
    TASK_CHECK(pr == 0);
  }
  TASK_CHECK(got_a == 6);
  TASK_CHECK(got_b == 3);

  ogg_stream_clear(&da);
  ogg_stream_clear(&db);
  ogg_sync_clear(&oy);
  return 0;
}

static int test_success_free(void) {
  unsigned char *orig = malloc(IMAGE_CAP);
  unsigned char *work = malloc(IMAGE_CAP);
  unsigned char big_after[BIG_LEN];
  unsigned char a2_after[2], a3_after[510], a5_after[1], b0_after[3];
  size_t len, i;

  TASK_CHECK(orig && work);
  len = build_image(orig);
  memcpy(work, orig, len);

  for (i = 0; i < BIG_LEN; i++) big_after[i] = src_big[i] ^ 0x5a;
  a2_after[0] = 0x91;
  a2_after[1] = 0x92;
  for (i = 0; i < sizeof(a3_after); i++) a3_after[i] = src_a3[i] ^ 0x33;
  a5_after[0] = 0x6b;
  b0_after[0] = 0x01;
  b0_after[1] = 0x02;
  b0_after[2] = 0x03;

  {
    ogg_packet_edit edits[] = {
        {19, 1, src_big, big_after, BIG_LEN},
        {19, 2, src_a2, a2_after, 2},
        {19, 3, src_a3, a3_after, 510},
        {19, 4, NULL, NULL, 0},
        {19, 5, src_a5, a5_after, 1},
        {31, 0, src_b0, b0_after, 3},
    };
    TASK_CHECK(ogg_rewrite_packets(work, len, edits, 6) == 0);
  }
  TASK_CHECK(check_packet_bytes(work, len) == 0);

  free(work);
  free(orig);
  return 0;
}

static int test_rollback(void) {
  unsigned char *orig = malloc(IMAGE_CAP);
  unsigned char *work = malloc(IMAGE_CAP);
  unsigned char big_after[BIG_LEN];
  unsigned char a2_after[2], a5_bad[1];
  unsigned char a5_bad_before[1];
  size_t len, i;

  TASK_CHECK(orig && work);
  len = build_image(orig);
  for (i = 0; i < BIG_LEN; i++) big_after[i] = src_big[i] ^ 0x5a;
  a2_after[0] = 0x91;
  a2_after[1] = 0x92;
  a5_bad[0] = 0x6b;
  a5_bad_before[0] = 0x00; /* wrong */

  /* A valid stream with no edits validates without touching bytes. */
  memcpy(work, orig, len);
  TASK_CHECK(ogg_rewrite_packets(work, len, NULL, 0) == 0);
  TASK_CHECK(!memcmp(work, orig, len));

  /* Last edit in the list has a stale "before" value: nothing is written. */
  memcpy(work, orig, len);
  {
    ogg_packet_edit edits[] = {
        {19, 1, src_big, big_after, BIG_LEN},
        {19, 2, src_a2, a2_after, 2},
        {19, 5, a5_bad_before, a5_bad, 1},
    };
    TASK_CHECK(ogg_rewrite_packets(work, len, edits, 3) == -1);
  }
  TASK_CHECK(!memcmp(work, orig, len));

  /* Length must match exactly. */
  memcpy(work, orig, len);
  {
    ogg_packet_edit edits[] = {{19, 2, src_a2, a2_after, 3}};
    TASK_CHECK(ogg_rewrite_packets(work, len, edits, 1) == -1);
  }
  TASK_CHECK(!memcmp(work, orig, len));

  /* Missing target packet. */
  memcpy(work, orig, len);
  {
    ogg_packet_edit edits[] = {{19, 99, src_a0, src_a0, 1}};
    TASK_CHECK(ogg_rewrite_packets(work, len, edits, 1) == -1);
  }
  TASK_CHECK(!memcmp(work, orig, len));

  /* Duplicate target. */
  memcpy(work, orig, len);
  {
    ogg_packet_edit edits[] = {{19, 2, src_a2, a2_after, 2},
                               {19, 2, src_a2, a2_after, 2}};
    TASK_CHECK(ogg_rewrite_packets(work, len, edits, 2) == -1);
  }
  TASK_CHECK(!memcmp(work, orig, len));

  /* Corrupt page CRC: rejected by validation and by any edit. */
  memcpy(work, orig, len);
  {
    page_desc pages[MAX_PAGES];
    int np = parse_pages(orig, len, pages, MAX_PAGES);
    TASK_CHECK(np > 2);
    work[pages[2].offset + pages[2].header_len + 3] ^= 0xff;
  }
  {
    ogg_packet_edit edits[] = {{19, 2, src_a2, a2_after, 2}};
    unsigned char corrupt[IMAGE_CAP];
    memcpy(corrupt, work, len);
    TASK_CHECK(ogg_rewrite_packets(work, len, NULL, 0) == -1);
    TASK_CHECK(!memcmp(work, corrupt, len));
    TASK_CHECK(ogg_rewrite_packets(work, len, edits, 1) == -1);
    TASK_CHECK(!memcmp(work, corrupt, len));
  }

  /* Non-zero page number break in one serial: state incomplete. */
  memcpy(work, orig, len);
  {
    page_desc pages[MAX_PAGES];
    int np = parse_pages(orig, len, pages, MAX_PAGES);
    ogg_page pg;
    TASK_CHECK(np > 2);
    work[pages[2].offset + 18] = 7;
    work[pages[2].offset + 19] = 0;
    work[pages[2].offset + 20] = 0;
    work[pages[2].offset + 21] = 0;
    pg.header = work + pages[2].offset;
    pg.header_len = pages[2].header_len;
    pg.body = work + pages[2].offset + pages[2].header_len;
    pg.body_len = pages[2].body_len;
    ogg_page_checksum_set(&pg); /* CRC is fine, only numbering is wrong */
  }
  TASK_CHECK(ogg_rewrite_packets(work, len, NULL, 0) == -1);

  /* Missing EOS on one logical stream: rejected even though pages are valid. */
  memcpy(work, orig, len);
  {
    page_desc pages[MAX_PAGES];
    int np = parse_pages(orig, len, pages, MAX_PAGES);
    int last_a = -1;
    ogg_page pg;
    for (i = 0; i < (size_t)np; i++)
      if (pages[i].serial == 19) last_a = (int)i;
    TASK_CHECK(last_a >= 0);
    TASK_CHECK(pages[last_a].flags & 0x04);
    work[pages[last_a].offset + 5] &= (unsigned char)~0x04;
    pg.header = work + pages[last_a].offset;
    pg.header_len = pages[last_a].header_len;
    pg.body = work + pages[last_a].offset + pages[last_a].header_len;
    pg.body_len = pages[last_a].body_len;
    ogg_page_checksum_set(&pg);
  }
  TASK_CHECK(ogg_rewrite_packets(work, len, NULL, 0) == -1);

  /* Truncated stream (tail page removed) is rejected. */
  memcpy(work, orig, len);
  {
    page_desc pages[MAX_PAGES];
    int np = parse_pages(orig, len, pages, MAX_PAGES);
    TASK_CHECK(np > 2);
    TASK_CHECK(ogg_rewrite_packets(work, pages[np - 1].offset, NULL, 0) == -1);
  }
  TASK_CHECK(!memcmp(work, orig, len));

  /* before/after versions of the image disagree on a targeted packet: the
     requested "before" no longer matches, so nothing is written. */
  memcpy(work, orig, len);
  {
    ogg_packet_edit first = {19, 2, src_a2, a2_after, 2};
    ogg_packet_edit second;
    TASK_CHECK(ogg_rewrite_packets(work, len, &first, 1) == 0);
    second.serial = 19;
    second.packet_index = 2;
    second.before = src_a2; /* stale: bytes now hold a2_after */
    second.after = a2_after;
    second.length = 2;
    {
      unsigned char after_first[IMAGE_CAP];
      memcpy(after_first, work, len);
      TASK_CHECK(ogg_rewrite_packets(work, len, &second, 1) == -1);
      TASK_CHECK(!memcmp(work, after_first, len));
    }
  }

  /* An edit whose before/after buffers overlap the image is rejected. */
  memcpy(work, orig, len);
  {
    ogg_packet_edit edits[] = {{19, 2, work, a2_after, 2}};
    TASK_CHECK(ogg_rewrite_packets(work, len, edits, 1) == -1);
  }
  TASK_CHECK(!memcmp(work, orig, len));

  /* A second serial is required to be complete too: break its page numbers. */
  memcpy(work, orig, len);
  {
    page_desc pages[MAX_PAGES];
    int np = parse_pages(orig, len, pages, MAX_PAGES);
    int target = -1;
    ogg_page pg;
    for (i = 0; i < (size_t)np; i++)
      if (pages[i].serial == 31 && pages[i].pageno == 1) target = (int)i;
    TASK_CHECK(target >= 0);
    work[pages[target].offset + 18] = 5;
    work[pages[target].offset + 19] = 0;
    work[pages[target].offset + 20] = 0;
    work[pages[target].offset + 21] = 0;
    pg.header = work + pages[target].offset;
    pg.header_len = pages[target].header_len;
    pg.body = work + pages[target].offset + pages[target].header_len;
    pg.body_len = pages[target].body_len;
    ogg_page_checksum_set(&pg);
  }
  TASK_CHECK(ogg_rewrite_packets(work, len, NULL, 0) == -1);

  free(work);
  free(orig);
  return 0;
}

const struct task_case task_cases[] = {
    {"PacketEdit", "interleaved_rewrite", test_success},
    {"PacketEdit", "packet_bytes", test_success_free},
    {"PacketEdit", "rollback_validation", test_rollback},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
