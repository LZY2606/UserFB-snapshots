/*
Copyright (c) 2015, Cisco Systems
All rights reserved.

Redistribution and use in source and binary forms, with or without modification,
are permitted provided that the following conditions are met:

* Redistributions of source code must retain the above copyright notice, this
  list of conditions and the following disclaimer.

* Redistributions in binary form must reproduce the above copyright notice, this
  list of conditions and the following disclaimer in the documentation and/or
  other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

/* Example: decode a Thor stream file with the push decoder interface and
   write the frames in display order as 8 bit I420 to a raw yuv file.

   Usage: push_decode infile.bit outfile.yuv */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dec/push_decoder.h"

#define CHUNK_SIZE 4096

static int write_frames(thor_decoder *dec, FILE *outfile)
{
  thor_frame frame;
  int s;
  while ((s = thor_decoder_next(dec, &frame)) == 1) {
    unsigned p;
    for (p = 0; p < 3; p++) {
      unsigned w = p ? frame.width / 2 : frame.width;
      unsigned h = p ? frame.height / 2 : frame.height;
      unsigned y;
      for (y = 0; y < h; y++)
        if (fwrite(frame.planes[p] + (size_t)y * frame.strides[p], 1, w, outfile) != w)
          return -1;
    }
  }
  return s < 0 ? -1 : 0;
}

int main(int argc, char **argv)
{
  FILE *infile, *outfile;
  thor_decoder *dec;
  unsigned char buf[CHUNK_SIZE];
  int status = 1;
  int eof = 0;

  if (argc != 3) {
    fprintf(stderr, "usage: %s infile.bit outfile.yuv\n", argv[0]);
    return 2;
  }
  infile = fopen(argv[1], "rb");
  if (!infile) {
    fprintf(stderr, "could not open %s for reading\n", argv[1]);
    return 3;
  }
  outfile = fopen(argv[2], "wb");
  if (!outfile) {
    fprintf(stderr, "could not open %s for writing\n", argv[2]);
    fclose(infile);
    return 4;
  }
  dec = thor_decoder_create();
  if (!dec) {
    fprintf(stderr, "could not create decoder instance\n");
    goto done;
  }

  while (!eof) {
    size_t n = fread(buf, 1, sizeof(buf), infile);
    size_t pos = 0;
    if (n < sizeof(buf)) {
      if (ferror(infile)) {
        fprintf(stderr, "error reading input\n");
        goto done;
      }
      eof = 1;
    }
    while (pos < n) {
      size_t used = 0;
      int s = thor_decoder_feed(dec, buf + pos, n - pos, &used);
      if (s < 0) {
        fprintf(stderr, "decode error\n");
        goto done;
      }
      pos += used;
      if (write_frames(dec, outfile)) {
        fprintf(stderr, "output error\n");
        goto done;
      }
      while (s == 1) {
        /* Display backpressure: frames were consumed above, so the pending
           packet can be decoded now without resending any input bytes. */
        s = thor_decoder_feed(dec, NULL, 0, &used);
        if (s < 0) {
          fprintf(stderr, "decode error\n");
          goto done;
        }
        if (write_frames(dec, outfile)) {
          fprintf(stderr, "output error\n");
          goto done;
        }
      }
    }
  }

  for (;;) {
    int s = thor_decoder_finish(dec);
    if (s < 0) {
      fprintf(stderr, "truncated or invalid input stream\n");
      goto done;
    }
    if (write_frames(dec, outfile)) {
      fprintf(stderr, "output error\n");
      goto done;
    }
    if (s == 0)
      break;
    /* A pending packet was blocked by display backpressure; frames were
       consumed above, resume it and finish again. */
    {
      size_t used = 0;
      if (thor_decoder_feed(dec, NULL, 0, &used) < 0) {
        fprintf(stderr, "decode error\n");
        goto done;
      }
    }
  }

  if (fflush(outfile) || ferror(outfile)) {
    fprintf(stderr, "error writing output\n");
    goto done;
  }
  status = 0;

done:
  thor_decoder_destroy(dec);
  fclose(infile);
  if (fclose(outfile) && status == 0)
    status = 1;
  return status;
}
