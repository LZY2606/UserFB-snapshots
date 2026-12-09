/*
 * tgunzip  -  gzip decompressor example
 *
 * Copyright (c) 2003 by Joergen Ibsen / Jibz
 * All Rights Reserved
 *
 * http://www.ibsensoftware.com/
 *
 * Copyright (c) 2014-2016 by Paul Sokolovsky
 *
 * This software is provided 'as-is', without any express
 * or implied warranty.  In no event will the authors be
 * held liable for any damages arising from the use of
 * this software.
 *
 * Permission is granted to anyone to use this software
 * for any purpose, including commercial applications,
 * and to alter it and redistribute it freely, subject to
 * the following restrictions:
 *
 * 1. The origin of this software must not be
 *    misrepresented; you must not claim that you
 *    wrote the original software. If you use this
 *    software in a product, an acknowledgment in
 *    the product documentation would be appreciated
 *    but is not required.
 *
 * 2. Altered source versions must be plainly marked
 *    as such, and must not be misrepresented as
 *    being the original software.
 *
 * 3. This notice may not be removed or altered from
 *    any source distribution.
 */

#include <stdlib.h>
#include <stdio.h>

#include "uzlib.h"

/* Fixed-size buffers: peak memory is independent of the file size.
   32 KiB input, 32 KiB output and the 32 KiB sliding dictionary. */
#define IN_BUF_SIZE   (32 * 1024)
#define OUT_BUF_SIZE  (32 * 1024)
#define DICT_SIZE     32768

/* Context for the streaming source callback. The uzlib_uncomp structure
   has no user-data field, so a single-threaded tool keeps it here. */
static FILE *g_fin;
static unsigned char *g_inbuf;

/* Refill callback invoked by the library when the input buffer is drained.
   Returns the next byte, or -1 on EOF / read error. The byte returned here
   is consumed directly by uzlib_get_byte(), so advance ->source too. */
static int fill_source(TINF_DATA *d)
{
    size_t n;

    (void)d;
    n = fread(g_inbuf, 1, IN_BUF_SIZE, g_fin);
    if (n == 0) {
        return -1;
    }
    d->source = g_inbuf;
    d->source_limit = g_inbuf + n;
    return *d->source++;
}

static int fail(const char *what)
{
    fprintf(stderr, "tgunzip: %s\n", what);
    return 1;
}

int main(int argc, char *argv[])
{
    FILE *fin, *fout;
    unsigned char *inbuf, *outbuf, *dict;
    struct uzlib_uncomp d;
    size_t primed;
    int res;
    unsigned long total = 0;

    if (argc < 3)
    {
       fprintf(stderr,
          "Syntax: tgunzip <source> <destination>\n");
       return 1;
    }

    uzlib_init();

    /* -- open files -- */

    if ((fin = fopen(argv[1], "rb")) == NULL) return fail("cannot open source file");
    if ((fout = fopen(argv[2], "wb")) == NULL) { fclose(fin); return fail("cannot open destination file"); }

    inbuf = (unsigned char *)malloc(IN_BUF_SIZE);
    outbuf = (unsigned char *)malloc(OUT_BUF_SIZE);
    dict  = (unsigned char *)malloc(DICT_SIZE);
    if (inbuf == NULL || outbuf == NULL || dict == NULL) {
        free(inbuf); free(outbuf); free(dict);
        fclose(fin); fclose(fout);
        return fail("memory");
    }

    /* -- prime the streaming input -- */

    primed = fread(inbuf, 1, IN_BUF_SIZE, fin);
    if (ferror(fin)) {
        free(inbuf); free(outbuf); free(dict);
        fclose(fin); fclose(fout);
        return fail("read");
    }

    uzlib_uncompress_init(&d, dict, DICT_SIZE);

    g_fin = fin;
    g_inbuf = inbuf;

    /* all 3 fields below must be initialized by user */
    d.source = inbuf;
    d.source_limit = inbuf + primed;
    d.source_read_cb = fill_source;

    res = uzlib_gzip_parse_header(&d);
    if (res != TINF_OK) {
        free(inbuf); free(outbuf); free(dict);
        fclose(fin); fclose(fout);
        return fail("invalid gzip header");
    }

    d.dest_start = d.dest = outbuf;
    d.dest_limit = outbuf + OUT_BUF_SIZE;

    /* -- streaming decompression -- */

    for (;;) {
        size_t produced;

        res = uzlib_uncompress_chksum(&d);

        produced = (size_t)(d.dest - outbuf);
        if (produced != 0) {
            if (fwrite(outbuf, 1, produced, fout) != produced) {
                free(inbuf); free(outbuf); free(dict);
                fclose(fin); fclose(fout);
                return fail("write");
            }
            total += (unsigned long)produced;
            /* recycle the output buffer; the dictionary keeps the
               32 KiB history needed for back references */
            d.dest_start = d.dest = outbuf;
            d.dest_limit = outbuf + OUT_BUF_SIZE;
        }

        if (res == TINF_DONE) {
            break;
        }
        if (res != TINF_OK || produced == 0) {
            /* negative TINF_* error, or no progress (defensive guard
               against spinning on a malformed stream) */
            free(inbuf); free(outbuf); free(dict);
            fclose(fin); fclose(fout);
            return fail("decompression error");
        }
    }

    /* The input contract is a single gzip member with nothing trailing.
       Reject any unconsumed bytes, including ones already pre-fetched
       into the bit reservoir, additional members, or garbage. */
    if (d.bitcount != 0 || d.source < d.source_limit) {
        free(inbuf); free(outbuf); free(dict);
        fclose(fin); fclose(fout);
        return fail("trailing data after gzip member");
    }
    {
        int extra = fgetc(fin);
        if (extra != EOF) {
            free(inbuf); free(outbuf); free(dict);
            fclose(fin); fclose(fout);
            return fail("trailing data after gzip member");
        }
        if (ferror(fin)) {
            free(inbuf); free(outbuf); free(dict);
            fclose(fin); fclose(fout);
            return fail("read");
        }
    }

    free(inbuf); free(outbuf); free(dict);

    if (fclose(fin) != 0) return fail("source close");
    if (fclose(fout) != 0) return fail("destination close");

    fprintf(stderr, "decompressed %lu bytes\n", total);

    return 0;
}
