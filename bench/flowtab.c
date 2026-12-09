/*
 * flowtab: replay a per-RX-queue flow table.
 *
 * Flows come from a capture summary file (one record per 5-tuple, with the
 * RSS hash the NIC delivered in the receive descriptor).  Packets are
 * synthesised from a fixed PRNG so every run is identical.  The flow table
 * is a uthash keyed by the 5-tuple and indexed with the NIC hash; idle flows
 * are expired periodically and a report, ordered by service port, is built
 * at a fixed packet interval.
 *
 * usage: flowtab FLOWFILE [packets] [prng-seed] [report-interval] [idle]
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "uthash.h"

struct flow_key {
  uint32_t saddr;
  uint32_t daddr;
  uint16_t sport;
  uint16_t dport;
  uint8_t proto;
  uint8_t pad[3];
};

struct flow_rec {
  struct flow_key key;
  uint32_t rss;
};

struct flow {
  struct flow_key key;
  uint32_t rss;
  uint32_t seq;
  uint32_t first_seen;
  uint32_t last_seen;
  uint64_t pkts;
  uint64_t bytes;
  UT_hash_handle hh;
};

static unsigned long long cmp_calls;

static int by_service(struct flow *a, struct flow *b)
{
  cmp_calls++;
  if (a->key.dport != b->key.dport) {
    return (a->key.dport < b->key.dport) ? -1 : 1;
  }
  if (a->key.proto != b->key.proto) {
    return (a->key.proto < b->key.proto) ? -1 : 1;
  }
  return 0;
}

static uint64_t rng_state;

static uint64_t rng(void)
{
  uint64_t x = rng_state;
  x ^= x << 13;
  x ^= x >> 7;
  x ^= x << 17;
  rng_state = x;
  return x * 0x2545F4914F6CDD1DULL;
}

static uint64_t fnv64(uint64_t h, const void *p, size_t n)
{
  const unsigned char *c = (const unsigned char *)p;
  size_t i;
  for (i = 0; i < n; i++) {
    h ^= c[i];
    h *= 0x100000001b3ULL;
  }
  return h;
}

static struct flow_rec *load_flows(const char *path, uint32_t *count)
{
  FILE *f = fopen(path, "rb");
  char magic[4];
  uint32_t hdr[3];
  struct flow_rec *recs;
  uint32_t i;
  if (f == NULL) {
    perror(path);
    exit(2);
  }
  if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "RXQF", 4) != 0 ||
      fread(hdr, sizeof(uint32_t), 3, f) != 3 || hdr[0] != 1) {
    fprintf(stderr, "%s: not a flow summary file\n", path);
    exit(2);
  }
  recs = (struct flow_rec *)calloc(hdr[1], sizeof(*recs));
  if (recs == NULL) {
    exit(2);
  }
  for (i = 0; i < hdr[1]; i++) {
    unsigned char b[20];
    if (fread(b, 1, sizeof b, f) != sizeof b) {
      fprintf(stderr, "%s: truncated at record %u\n", path, i);
      exit(2);
    }
    memcpy(&recs[i].key.saddr, b, 4);
    memcpy(&recs[i].key.daddr, b + 4, 4);
    memcpy(&recs[i].key.sport, b + 8, 2);
    memcpy(&recs[i].key.dport, b + 10, 2);
    recs[i].key.proto = b[12];
    memcpy(&recs[i].rss, b + 16, 4);
  }
  fclose(f);
  *count = hdr[1];
  return recs;
}

int main(int argc, char **argv)
{
  struct flow_rec *recs;
  struct flow *table = NULL, *fl, *tmp;
  uint32_t nflows, t, packets = 400000, interval = 8192, idle = 60000;
  uint32_t next_seq = 0, reports = 0, expired = 0, peak = 0;
  uint64_t digest = 0xcbf29ce484222325ULL, total_bytes = 0;
  clock_t c0, c1;

  if (argc < 2) {
    fprintf(stderr, "usage: %s FLOWFILE [packets] [seed] [interval] [idle]\n", argv[0]);
    return 2;
  }
  recs = load_flows(argv[1], &nflows);
  if (argc > 2) packets = (uint32_t)strtoul(argv[2], NULL, 10);
  rng_state = (argc > 3) ? strtoull(argv[3], NULL, 10) : 88172645463325252ULL;
  if (rng_state == 0) rng_state = 1;
  if (argc > 4) interval = (uint32_t)strtoul(argv[4], NULL, 10);
  if (argc > 5) idle = (uint32_t)strtoul(argv[5], NULL, 10);
  if (nflows == 0 || packets == 0 || interval == 0) {
    fprintf(stderr, "nothing to replay\n");
    return 2;
  }

  c0 = clock();
  for (t = 0; t < packets; t++) {
    uint64_t r = rng();
    uint32_t hi = (uint32_t)(((uint64_t)t * nflows) / packets) + 1;
    uint32_t pick, idx, len;
    if (hi > nflows) hi = nflows;
    pick = (uint32_t)(r % 100);
    if (pick < 55) {
      uint32_t span = hi < 256 ? hi : 256;
      idx = hi - 1 - (uint32_t)((r >> 8) % span);
    } else if (pick < 85) {
      uint32_t span = hi < 8192 ? hi : 8192;
      idx = hi - 1 - (uint32_t)((r >> 8) % span);
    } else {
      idx = (uint32_t)((r >> 8) % hi);
    }
    len = 64 + (uint32_t)((r >> 40) % 1400);

    HASH_FIND_BYHASHVALUE(hh, table, &recs[idx].key, sizeof(struct flow_key),
                          recs[idx].rss, fl);
    if (fl == NULL) {
      fl = (struct flow *)calloc(1, sizeof(*fl));
      if (fl == NULL) return 3;
      fl->key = recs[idx].key;
      fl->rss = recs[idx].rss;
      fl->seq = next_seq++;
      fl->first_seen = t;
      HASH_ADD_BYHASHVALUE(hh, table, key, sizeof(struct flow_key), fl->rss, fl);
      if (HASH_COUNT(table) > peak) peak = HASH_COUNT(table);
    }
    fl->last_seen = t;
    fl->pkts++;
    fl->bytes += len;
    total_bytes += len;

    if ((t & 4095u) == 4095u) {
      HASH_ITER(hh, table, fl, tmp) {
        if (t - fl->last_seen > idle) {
          HASH_DEL(table, fl);
          free(fl);
          expired++;
        }
      }
    }

    if ((t + 1) % interval == 0 || t + 1 == packets) {
      uint32_t pos = 0;
      HASH_SORT(table, by_service);
      for (fl = table; fl != NULL; fl = (struct flow *)fl->hh.next) {
        uint32_t row[3];
        row[0] = pos++;
        row[1] = fl->seq;
        row[2] = fl->key.dport;
        digest = fnv64(digest, row, sizeof row);
      }
      reports++;
    }
  }
  c1 = clock();

  printf("replay: %u flows in file, %u packets, %llu bytes\n", nflows, packets,
         (unsigned long long)total_bytes);
  printf("table: %u live, peak %u, %u flows seen, %u expired\n", HASH_COUNT(table), peak,
         next_seq, expired);
  printf("reports: %u, digest=%016llx\n", reports, (unsigned long long)digest);
  printf("sort comparisons: %llu\n", cmp_calls);
  printf("cpu: %.3f s\n", (double)(c1 - c0) / CLOCKS_PER_SEC);

  HASH_ITER(hh, table, fl, tmp) {
    HASH_DEL(table, fl);
    free(fl);
  }
  free(recs);
  return 0;
}
