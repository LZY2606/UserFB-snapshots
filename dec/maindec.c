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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "push_decoder.h"

void rferror(char error_text[])
{
    fprintf(stderr,"Run-time error...\n");
    fprintf(stderr,"%s\n",error_text);
    fprintf(stderr,"...now exiting to system...\n");
    exit(1);
}

static void parse_arg(int argc, char** argv, FILE **infile, FILE **outfile)
{
    if (argc < 2)
    {
        fprintf(stdout, "usage: %s infile [outfile]\n", argv[0]);
        rferror("Wrong number of arguments.");
    }

    if (!(*infile = fopen(argv[1], "rb")))
    {
        rferror("Could not open in-file for reading.");
    }

    if (argc > 2)
    {
        if (!(*outfile = fopen(argv[2], "wb")))
        {
            rferror("Could not open out-file for writing.");
        }
    }
    else
    {
        *outfile = NULL;
    }
}

/* Write all currently displayable frames in display order */
static void write_pending_frames(thor_decoder *dec, FILE *outfile, int y4m_output, int *y4m_header_written)
{
    thor_frame frame;
    int s;
    while ((s = thor_decoder_next(dec, &frame)) == 1)
    {
      unsigned p;
      if (outfile)
      {
        if (y4m_output && !*y4m_header_written)
        {
          fprintf(outfile, "YUV4MPEG2 W%d H%d F%d:1 Ip A%d:%d C%d\x0a",
                  frame.width, frame.height, 30, 1, 1, 420);
          *y4m_header_written = 1;
        }
        if (y4m_output)
          fprintf(outfile, "FRAME\x0a");
        for (p = 0; p < 3; p++)
        {
          unsigned w = p ? frame.width / 2 : frame.width;
          unsigned h = p ? frame.height / 2 : frame.height;
          unsigned y;
          for (y = 0; y < h; y++)
            if (fwrite(frame.planes[p] + (size_t)y * frame.strides[p], 1, w, outfile) != w)
              rferror("Error writing to out-file.");
        }
      }
    }
    if (s < 0)
      rferror("Error while decoding.");
}

int main(int argc, char** argv)
{
    FILE *infile,*outfile;
    thor_decoder *dec;
    int y4m_output = 0;
    int y4m_header_written = 0;
    int eof = 0;
    unsigned char buf[65536];

    parse_arg(argc, argv, &infile, &outfile);
    if (argc > 2)
    {
      char *p = strrchr(argv[2], '.');
      y4m_output = p != NULL && !strcmp(p,".y4m");
    }

    dec = thor_decoder_create();
    if (!dec)
      rferror("Could not create decoder instance.");

    while (!eof)
    {
      size_t n = fread(buf, 1, sizeof(buf), infile);
      size_t pos = 0;
      if (n < sizeof(buf))
      {
        if (ferror(infile))
          rferror("Error reading in-file.");
        eof = 1;
      }
      while (pos < n)
      {
        size_t used = 0;
        int s = thor_decoder_feed(dec, buf + pos, n - pos, &used);
        if (s < 0)
          rferror("Error while decoding.");
        pos += used;
        write_pending_frames(dec, outfile, y4m_output, &y4m_header_written);
        while (s == 1)
        {
          /* Display backpressure: frames were taken above, resume the pending packet */
          s = thor_decoder_feed(dec, NULL, 0, &used);
          if (s < 0)
            rferror("Error while decoding.");
          write_pending_frames(dec, outfile, y4m_output, &y4m_header_written);
        }
      }
    }

    for (;;)
    {
      int s = thor_decoder_finish(dec);
      if (s < 0)
        rferror("Truncated or invalid input stream.");
      write_pending_frames(dec, outfile, y4m_output, &y4m_header_written);
      if (s == 0)
        break;
      /* Pending packet blocked by display backpressure; frames were taken
         above, so resume it and finish again */
      {
        size_t used = 0;
        if (thor_decoder_feed(dec, NULL, 0, &used) < 0)
          rferror("Error while decoding.");
      }
    }

    thor_decoder_destroy(dec);
    if (infile)
      fclose(infile);
    if (outfile)
      fclose(outfile);

    return 0;
}
