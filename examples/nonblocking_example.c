/* Non-blocking Ogg Opus encoding example.
   Generates 100 ms of deterministic 44.1 kHz stereo PCM, encodes it through a
   bounded output queue that can temporarily refuse pages, and resumes until
   the stream is finalized. Output path is given by argv[1].
   Buffer ownership: while ope_encoder_write_some() reports a page as blocked,
   the encoder retains the page internally; the caller only advances its PCM
   cursor by the reported per-channel "consumed" count and keeps re-offering
   the remainder after resuming. */

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "opusenc.h"

#define RATE 44100
#define CHANNELS 2
#define FRAMES 4410
/* The simulated queue only holds this many bytes at a time. It is large enough
   for any single page of this stream, but smaller than two pages combined, so
   a page can be refused while earlier pages are still queued. */
#define QUEUE_CAPACITY 2400

struct bounded_queue {
  unsigned char data[QUEUE_CAPACITY];
  size_t fill;
  FILE *out;
  int write_calls;
  int blocked_calls;
};

/* Accepts a whole page when the queue has room, refuses it entirely otherwise.
   A refusal never takes ownership of any byte, so the identical page is simply
   presented again after the queue is drained. */
static int queue_write(void *user_data, const unsigned char *ptr, opus_int32 len) {
  struct bounded_queue *q = (struct bounded_queue *)user_data;
  q->write_calls++;
  if ((size_t)len > QUEUE_CAPACITY) return -1;
  if (q->fill + (size_t)len > QUEUE_CAPACITY) {
    q->blocked_calls++;
    return 1;
  }
  memcpy(q->data + q->fill, ptr, (size_t)len);
  q->fill += (size_t)len;
  return 0;
}

static int queue_close(void *user_data) {
  (void)user_data;
  return 0;
}

/* Flush everything currently held in the queue to the file. */
static int queue_flush(struct bounded_queue *q) {
  if (q->fill > 0) {
    if (fwrite(q->data, 1, q->fill, q->out) != q->fill) return -1;
    q->fill = 0;
  }
  return 0;
}

int main(int argc, char **argv) {
  OpusEncCallbacks callbacks = { queue_write, queue_close };
  OggOpusComments *comments;
  OggOpusEnc *enc;
  struct bounded_queue queue;
  opus_int16 *pcm;
  int err = 0;
  int offset = 0;
  int guard = 0;

  if (argc != 2) {
    fprintf(stderr, "usage: %s <output.ogg>\n", argv[0]);
    return 1;
  }
  memset(&queue, 0, sizeof(queue));
  queue.out = fopen(argv[1], "wb");
  if (queue.out == NULL) {
    fprintf(stderr, "cannot open %s: %s\n", argv[1], strerror(errno));
    return 1;
  }

  pcm = malloc((size_t)FRAMES*CHANNELS*sizeof(*pcm));
  comments = ope_comments_create();
  if (pcm == NULL || comments == NULL) {
    fprintf(stderr, "allocation failure\n");
    return 1;
  }
  for (int i = 0; i < FRAMES; i++) {
    pcm[2*i] = (opus_int16)(8000.0*sin(2.0*M_PI*440.0*i/RATE));
    pcm[2*i+1] = (opus_int16)(6000.0*sin(2.0*M_PI*660.0*i/RATE));
  }

  enc = ope_encoder_create_callbacks(&callbacks, &queue, comments,
      RATE, CHANNELS, 0, &err);
  if (enc == NULL || err != OPE_OK) {
    fprintf(stderr, "encoder creation failed: %s\n", ope_strerror(err));
    return 1;
  }
  err = ope_encoder_enable_nonblocking(enc);
  if (err != OPE_OK) {
    fprintf(stderr, "non-blocking mode rejected: %s\n", ope_strerror(err));
    return 1;
  }

  /* Feed the PCM in small chunks; only the accepted prefix is advanced. */
  while (offset < FRAMES) {
    int consumed = 0;
    int r = ope_encoder_write_some(enc, pcm + (size_t)offset*CHANNELS,
        FRAMES - offset, &consumed);
    if (r < 0) {
      fprintf(stderr, "encoding failed: %s\n", ope_strerror(r));
      return 1;
    }
    offset += consumed;
    if (r == OPE_WOULD_BLOCK) {
      /* The queue is full: drain it, then let the encoder retry the same
         page on the next API call. */
      if (queue_flush(&queue) != 0) return 1;
      r = ope_encoder_resume(enc);
      if (r < 0) {
        fprintf(stderr, "resume failed: %s\n", ope_strerror(r));
        return 1;
      }
    }
    if (guard++ > 1000000) {
      fprintf(stderr, "stuck without progress\n");
      return 1;
    }
  }

  /* Finalize, continuing through any blocked header/audio/EOS page. */
  while (1) {
    int r = ope_encoder_drain_nonblocking(enc);
    if (r == OPE_OK) break;
    if (r != OPE_WOULD_BLOCK) {
      fprintf(stderr, "drain failed: %s\n", ope_strerror(r));
      return 1;
    }
    if (queue_flush(&queue) != 0) return 1;
    r = ope_encoder_resume(enc);
    if (r < 0) {
      fprintf(stderr, "final resume failed: %s\n", ope_strerror(r));
      return 1;
    }
  }
  if (queue_flush(&queue) != 0) return 1;

  ope_encoder_destroy(enc);
  ope_comments_destroy(comments);
  free(pcm);
  if (fclose(queue.out) != 0) return 1;
  printf("nonblocking example: %d frames encoded, %d page writes, %d blocks\n",
      FRAMES, queue.write_calls, queue.blocked_calls);
  return 0;
}
