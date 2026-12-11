/* Replays a few SRV / NAPTR / CAA responses through ares_dns_parse() and
 * reports what the parser returns plus how much CPU it spends.  The messages
 * are generated here so the program needs no network and no input files. */
#include <ares.h>
#include <ares_dns_record.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

typedef struct {
  unsigned char b[65535];
  size_t        len;
  unsigned short an;
} msg_t;

static void put16(msg_t *m, unsigned v)
{
  m->b[m->len++] = (unsigned char)(v >> 8);
  m->b[m->len++] = (unsigned char)v;
}

static void put(msg_t *m, const void *p, size_t n)
{
  memcpy(m->b + m->len, p, n);
  m->len += n;
}

static void begin(msg_t *m, unsigned qtype)
{
  static const unsigned char hdr[] = { 0x12, 0x34, 0x81, 0x80, 0, 1, 0, 0,
                                       0,    0,    0,    0 };
  static const unsigned char q[] = "\x04_sip\x04_tcp\x07" "example\x03" "com";
  m->len = 0;
  m->an  = 0;
  put(m, hdr, sizeof(hdr));
  put(m, q, sizeof(q)); /* includes terminating root label */
  put16(m, qtype);
  put16(m, 1);
}

static void finish(msg_t *m)
{
  m->b[6] = (unsigned char)(m->an >> 8);
  m->b[7] = (unsigned char)m->an;
}

/* owner = pointer to the question name, class IN, ttl 300 */
static void rr_head(msg_t *m, unsigned type, unsigned rdlen)
{
  put16(m, 0xC00C);
  put16(m, type);
  put16(m, 1);
  put16(m, 0);
  put16(m, 300);
  put16(m, rdlen);
  m->an++;
}

static void add_srv(msg_t *m, unsigned prio, const unsigned char *rdextra,
                    size_t extralen)
{
  /* target "host.example.com" -> "\x04host" + pointer to "example.com" */
  static const unsigned char tgt[] = { 4, 'h', 'o', 's', 't', 0xC0, 0x16 };
  rr_head(m, 33, (unsigned)(6 + sizeof(tgt) + extralen));
  put16(m, prio);
  put16(m, 10);
  put16(m, 5060);
  put(m, tgt, sizeof(tgt));
  if (extralen) {
    put(m, rdextra, extralen);
  }
}

static void add_caa(msg_t *m, const char *tag, const char *val)
{
  size_t tl = strlen(tag), vl = strlen(val);
  rr_head(m, 257, (unsigned)(2 + tl + vl));
  m->b[m->len++] = 0;
  m->b[m->len++] = (unsigned char)tl;
  put(m, tag, tl);
  put(m, val, vl);
}

static double cpu_now(void)
{
  struct rusage ru;
  getrusage(RUSAGE_SELF, &ru);
  return (double)ru.ru_utime.tv_sec + (double)ru.ru_utime.tv_usec / 1e6 +
         (double)ru.ru_stime.tv_sec + (double)ru.ru_stime.tv_usec / 1e6;
}

static void show(const char *label, const msg_t *m)
{
  ares_dns_record_t *rec = NULL;
  ares_status_t      st  = ares_dns_parse(m->b, m->len, 0, &rec);
  printf("%-34s %-14s answers=%u\n", label, ares_strerror((int)st),
         st == ARES_SUCCESS ?
           (unsigned)ares_dns_record_rr_cnt(rec, ARES_SECTION_ANSWER) : 0);
  ares_dns_record_destroy(rec);
}

static void timing(unsigned qtype, size_t target)
{
  static msg_t m;
  unsigned     i, n = 0;
  int          it, iters = 200;
  double       t0, t;

  begin(&m, qtype);
  while (m.len < target) {
    if (qtype == 33) {
      add_srv(&m, n % 10, NULL, 0);
    } else {
      add_caa(&m, "issue", "ca.example");
    }
    n++;
  }
  finish(&m);

  t0 = cpu_now();
  for (it = 0; it < iters; it++) {
    ares_dns_record_t *rec = NULL;
    if (ares_dns_parse(m.b, m.len, 0, &rec) != ARES_SUCCESS) {
      printf("unexpected parse failure\n");
      exit(1);
    }
    ares_dns_record_destroy(rec);
  }
  t = (cpu_now() - t0) / iters;
  printf("%-5s %6zu bytes %5u records  %9.1f us/parse  %6.3f us/record\n",
         qtype == 33 ? "SRV" : "CAA", m.len, n, t * 1e6, t * 1e6 / n);
}

int main(void)
{
  static msg_t m;
  static const unsigned char pad[] = { 0, 0, 0 };
  size_t       sizes[] = { 2048, 8192, 32768, 65000 };
  size_t       i;

  ares_library_init(ARES_LIB_INIT_ALL);

  printf("== status of a few responses\n");
  begin(&m, 33);
  add_srv(&m, 1, NULL, 0);
  add_srv(&m, 2, NULL, 0);
  finish(&m);
  show("srv, two records", &m);

  begin(&m, 33);
  add_srv(&m, 1, pad, sizeof(pad));
  add_srv(&m, 2, NULL, 0);
  finish(&m);
  show("srv, 3 stray bytes inside rdata", &m);

  begin(&m, 257);
  add_caa(&m, "issue", "letsencrypt.org");
  add_caa(&m, "iodef", "");
  finish(&m);
  show("caa, issue + empty iodef", &m);

  printf("== parse cost as responses grow\n");
  for (i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) {
    timing(33, sizes[i]);
  }
  for (i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) {
    timing(257, sizes[i]);
  }

  ares_library_cleanup();
  return 0;
}
