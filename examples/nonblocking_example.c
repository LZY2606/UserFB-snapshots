/* Nonblocking Ogg Opus encoding example.
   Generates 4410 frames of stereo 44.1 kHz PCM itself, feeds them through the
   nonblocking API against a capacity-limited output queue, and writes the
   resulting Ogg Opus stream to the path given as the first argument.

   Buffer ownership: while the write page callback returns 1
   (#OPE_WOULD_BLOCK) the page stays owned by the encoder. The application
   must neither free nor retain it; the exact same bytes are presented again
   on the next call. Only a return of 0 transfers ownership of those bytes to
   the application.

   Partial consumption: ope_encoder_write_some() reports in *consumed the
   number of samples per channel actually taken, always a prefix of the
   offer. The remainder, starting at pcm + consumed*channels, is re-offered
   later; accepted samples are never sent twice. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

#include "opusenc.h"

#define RATE 44100
#define CHANNELS 2
#define FRAMES 4410
#define CHUNK 137
/* Simulated capacity of the network send queue, in bytes. A real page that
   does not fit is refused (return 1) until the application drains the queue. */
#define QUEUE_CAPACITY 900

struct send_queue {
  FILE *file;
  size_t in_flight;   /* bytes currently notionally queued for sending */
  int pages_seen;
  int refusals;
};

/* Write page callback. Returns:
   0  -> the whole page was accepted (and written to the file here),
   1  -> the queue is full: nothing is taken and the page is retried later,
   <0 -> permanent failure. */
static int queue_write(void *user_data, const unsigned char *page,
    opus_int32 len) {
  struct send_queue *q = (struct send_queue *)user_data;
  q->pages_seen++;
  if ((size_t)len > QUEUE_CAPACITY - q->in_flight
      && q->in_flight != 0) {
    /* The queue cannot take this page right now. Do not touch the bytes:
       they still belong to the encoder and come back unchanged. */
    q->refusals++;
    return 1;
  }
  if (fwrite(page, 1, (size_t)len, q->file) != (size_t)len)
    return -1;
  q->in_flight += (size_t)len;
  return 0;
}

static int queue_close(void *user_data) {
  struct send_queue *q = (struct send_queue *)user_data;
  return fclose(q->file) != 0;
}

int main(int argc, char **argv) {
  FILE *file;
  OggOpusComments *comments;
  OggOpusEnc *enc;
  OpusEncCallbacks callbacks = { queue_write, queue_close };
  struct send_queue queue;
  opus_int16 *pcm;
  int error;
  int offered = 0;
  int guard = 0;

  if (argc != 2) {
    fprintf(stderr, "usage: %s <output.ogg>\n", argv[0]);
    return 1;
  }
  file = fopen(argv[1], "wb");
  if (file == NULL) {
    fprintf(stderr, "cannot open %s for writing\n", argv[1]);
    return 1;
  }

  comments = ope_comments_create();
  if (comments == NULL) return 2;
  if (ope_comments_add(comments, "ENCODER", "libopusenc nonblocking example")
      != OPE_OK) return 2;

  queue.file = file;
  queue.in_flight = 0;
  queue.pages_seen = 0;
  queue.refusals = 0;

  enc = ope_encoder_create_callbacks(&callbacks, &queue, comments,
      RATE, CHANNELS, 0, &error);
  if (enc == NULL || error != OPE_OK) {
    fprintf(stderr, "encoder creation failed: %s\n", ope_strerror(error));
    return 2;
  }
  if (ope_encoder_enable_nonblocking(enc) != OPE_OK) {
    fprintf(stderr, "could not enable nonblocking mode\n");
    return 2;
  }

  /* Deterministic, non-zero stereo PCM generated in place. */
  pcm = malloc(sizeof(*pcm)*FRAMES*CHANNELS);
  if (pcm == NULL) return 2;
  {
    int i;
    for (i = 0; i < FRAMES; i++) {
      pcm[2*i]   = (opus_int16)(6000.0*sin(i*0.071));
      pcm[2*i+1] = (opus_int16)(4000.0*cos(i*0.019));
    }
  }

  /* Feed the PCM in small chunks, surviving every full-queue pause. */
  while (offered < FRAMES) {
    int chunk = CHUNK < FRAMES-offered ? CHUNK : FRAMES-offered;
    int consumed = 0;
    int rc = ope_encoder_write_some(enc, pcm + offered*CHANNELS, chunk,
        &consumed);
    if (rc < 0) {
      fprintf(stderr, "encoding failed: %s\n", ope_strerror(rc));
      return 3;
    }
    if (consumed < chunk) {
      /* Partial acceptance: only the prefix was taken. The send queue must
         be drained before the remainder can make progress. */
      if (queue.in_flight > 0) queue.in_flight = 0;
      if (ope_encoder_resume(enc) < 0) return 3;
    }
    offered += consumed;
    if (++guard > 1000000) {
      fprintf(stderr, "stuck while feeding PCM\n");
      return 3;
    }
  }

  /* Close the input and finish, retrying through any remaining pause. The
     LPC extrapolation, resampler tail and encoder padding run exactly once. */
  guard = 0;
  while (1) {
    int rc = ope_encoder_drain_nonblocking(enc);
    if (rc == OPE_OK) break;
    if (rc != OPE_WOULD_BLOCK) {
      fprintf(stderr, "drain failed: %s\n", ope_strerror(rc));
      return 4;
    }
    if (queue.in_flight > 0) queue.in_flight = 0;
    if (ope_encoder_resume(enc) == OPE_WRITE_FAIL) return 4;
    if (++guard > 1000000) {
      fprintf(stderr, "stuck while draining\n");
      return 4;
    }
  }
  /* Completion is idempotent and close() ran at most once. */
  if (ope_encoder_drain_nonblocking(enc) != OPE_OK) return 4;

  ope_encoder_destroy(enc);
  ope_comments_destroy(comments);
  free(pcm);
  printf("NONBLOCKING_EXAMPLE frames=%d pages=%d queue_pauses=%d\n",
      FRAMES, queue.pages_seen, queue.refusals);
  return 0;
}
