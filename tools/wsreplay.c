/*
 * wsreplay - feed a captured WebSocket byte stream (what the peer sent on
 * the wire, after the opening handshake) into the wslay event API and print
 * every message the application receives.
 *
 *   wsreplay [-s|-c] [-n MAXSEG] [-b MAXBURST] [-r SEED] [-q] FILE
 *
 *   -s / -c     act as server (peer frames are masked) / client (default -s)
 *   -n MAXSEG   the transport hands over data in pieces of 1..MAXSEG bytes,
 *               one piece per read (0 = everything at once, default 0)
 *   -b MAXBURST pieces arrive in bursts of 1..MAXBURST; the event loop is
 *               woken once per burst (edge triggered), default 1
 *   -r SEED     random seed for piece sizes and bursts
 *   -q          only print the summary line
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wslay/wslay.h>

struct feed {
  const uint8_t *data;
  size_t len, pos, ready, maxseg, piece_end;
  uint64_t rs, digest, nmsg, reads;
  int quiet;
};

static uint64_t rnd(struct feed *f) {
  uint64_t z = (f->rs += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

static ssize_t recv_cb(wslay_event_context_ptr ctx, uint8_t *buf, size_t len,
                       int flags, void *ud) {
  struct feed *f = ud;
  size_t n;
  (void)flags;
  f->reads++;
  if (f->pos >= f->ready) {
    wslay_event_set_error(ctx, WSLAY_ERR_WOULDBLOCK);
    return -1;
  }
  if (f->pos >= f->piece_end) {
    f->piece_end = f->maxseg ? f->pos + 1 + rnd(f) % f->maxseg : f->ready;
    if (f->piece_end > f->ready) f->piece_end = f->ready;
  }
  n = f->piece_end - f->pos;
  if (n > len) n = len;
  memcpy(buf, f->data + f->pos, n);
  f->pos += n;
  return (ssize_t)n;
}

static ssize_t send_cb(wslay_event_context_ptr ctx, const uint8_t *data,
                       size_t len, int flags, void *ud) {
  (void)data; (void)len; (void)flags; (void)ud;
  wslay_event_set_error(ctx, WSLAY_ERR_WOULDBLOCK);
  return -1;
}

static int genmask_cb(wslay_event_context_ptr ctx, uint8_t *buf, size_t len,
                      void *ud) {
  (void)ctx; (void)ud;
  memset(buf, 0, len);
  return 0;
}

static void on_msg(wslay_event_context_ptr ctx,
                   const struct wslay_event_on_msg_recv_arg *a, void *ud) {
  struct feed *f = ud;
  uint64_t h = 0xcbf29ce484222325ULL;
  size_t i;
  (void)ctx;
  for (i = 0; a->msg && i < a->msg_length; ++i) {
    h = (h ^ a->msg[i]) * 0x100000001b3ULL;
  }
  f->digest = (f->digest ^ h) * 0x100000001b3ULL + a->opcode;
  f->nmsg++;
  if (!f->quiet) {
    printf("#%llu opcode=%u len=%zu hash=%016llx%s\n",
           (unsigned long long)f->nmsg, a->opcode, a->msg_length,
           (unsigned long long)h, a->opcode == 8 ? " (close)" : "");
  }
}

int main(int argc, char **argv) {
  struct feed f;
  struct wslay_event_callbacks cb;
  wslay_event_context_ptr ctx;
  int server = 1, opt, rv = 0;
  size_t maxburst = 1, wakeups = 0;
  FILE *fp;
  long sz;
  uint8_t *data;

  memset(&f, 0, sizeof(f));
  f.rs = 1;
  while ((opt = getopt(argc, argv, "scn:b:r:q")) != -1) {
    switch (opt) {
    case 's': server = 1; break;
    case 'c': server = 0; break;
    case 'n': f.maxseg = strtoul(optarg, NULL, 10); break;
    case 'b': maxburst = strtoul(optarg, NULL, 10); break;
    case 'r': f.rs = strtoull(optarg, NULL, 10); break;
    case 'q': f.quiet = 1; break;
    default:
      fprintf(stderr, "usage: %s [-s|-c] [-n MAXSEG] [-b MAXBURST] [-r SEED] [-q] FILE\n", argv[0]);
      return 2;
    }
  }
  if (optind >= argc || !(fp = fopen(argv[optind], "rb"))) {
    fprintf(stderr, "cannot open capture\n");
    return 2;
  }
  fseek(fp, 0, SEEK_END);
  sz = ftell(fp);
  fseek(fp, 0, SEEK_SET);
  data = malloc((size_t)sz + 1);
  if (fread(data, 1, (size_t)sz, fp) != (size_t)sz) {
    fprintf(stderr, "short read\n");
    return 2;
  }
  fclose(fp);
  f.data = data;
  f.len = (size_t)sz;
  if (maxburst == 0) maxburst = 1;

  memset(&cb, 0, sizeof(cb));
  cb.recv_callback = recv_cb;
  cb.send_callback = send_cb;
  cb.genmask_callback = genmask_cb;
  cb.on_msg_recv_callback = on_msg;
  if (server) {
    wslay_event_context_server_init(&ctx, &cb, &f);
  } else {
    wslay_event_context_client_init(&ctx, &cb, &f);
  }
  while (f.ready < f.len) {
    size_t k, pieces = 1 + rnd(&f) % maxburst;
    /* a burst of pieces becomes readable */
    for (k = 0; k < pieces && f.ready < f.len; ++k) {
      f.ready += f.maxseg ? 1 + rnd(&f) % f.maxseg : f.len;
      if (f.ready > f.len) f.ready = f.len;
    }
    ++wakeups;
    if ((rv = wslay_event_recv(ctx)) != 0) {
      break;
    }
  }
  printf("messages=%llu digest=%016llx unread=%zu reads=%llu wakeups=%zu "
         "close_received=%d rv=%d\n",
         (unsigned long long)f.nmsg, (unsigned long long)f.digest,
         f.len - f.pos, (unsigned long long)f.reads, wakeups,
         wslay_event_get_close_received(ctx), rv);
  wslay_event_context_free(ctx);
  free(data);
  return 0;
}
