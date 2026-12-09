/*
 * uzlib  -  tiny deflate/inflate library (deflate, gzip, zlib)
 *
 * Copyright (c) 2003 by Joergen Ibsen / Jibz
 * All Rights Reserved
 *
 * http://www.ibsensoftware.com/
 *
 * Copyright (c) 2014-2018 by Paul Sokolovsky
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

#include "tinf.h"

#define FTEXT    1
#define FHCRC    2
#define FEXTRA   4
#define FNAME    8
#define FCOMMENT 16

void tinf_skip_bytes(TINF_DATA *d, int num);
uint16_t tinf_get_uint16(TINF_DATA *d);
/* byte fetch that returns -1 at EOF (defined in tinflate.c) */
int tinf_get_byte_check(TINF_DATA *d);

void tinf_skip_bytes(TINF_DATA *d, int num)
{
    while (num--) {
        uzlib_get_byte(d);
        if (d->eof) return;
    }
}

uint16_t tinf_get_uint16(TINF_DATA *d)
{
    unsigned int v = uzlib_get_byte(d);
    if (d->eof) return 0;
    v = (uzlib_get_byte(d) << 8) | v;
    return v;
}

/* Read one header byte, updating the running header CRC.
   Returns -1 on EOF. */
static int tinf_gz_getc(TINF_DATA *d, unsigned int *hcrc)
{
    unsigned char c;

    if (d->source < d->source_limit) {
        c = *d->source++;
    } else if (d->readSource && !d->eof) {
        int val = d->readSource(d);
        if (val < 0) {
            d->eof = true;
            return -1;
        }
        c = (unsigned char)val;
    } else {
        d->eof = true;
        return -1;
    }

    *hcrc = uzlib_crc32(&c, 1, *hcrc);
    return c;
}

int uzlib_gzip_parse_header(TINF_DATA *d)
{
    unsigned char flg;
    unsigned int hcrc = ~0;
    int b, i;

    /* -- check format -- */

    /* check id bytes */
    b = tinf_gz_getc(d, &hcrc);
    if (b < 0 || b != 0x1f) return TINF_DATA_ERROR;
    b = tinf_gz_getc(d, &hcrc);
    if (b < 0 || b != 0x8b) return TINF_DATA_ERROR;

    /* check method is deflate */
    b = tinf_gz_getc(d, &hcrc);
    if (b < 0 || b != 8) return TINF_DATA_ERROR;

    /* get flag byte */
    b = tinf_gz_getc(d, &hcrc);
    if (b < 0) return TINF_DATA_ERROR;
    flg = (unsigned char)b;

    /* check that reserved bits are zero */
    if (flg & 0xe0) return TINF_DATA_ERROR;

    /* -- find start of compressed data -- */

    /* skip rest of base header of 10 bytes (mtime[4], xfl, os) */
    for (i = 0; i < 6; ++i) {
        b = tinf_gz_getc(d, &hcrc);
        if (b < 0) return TINF_DATA_ERROR;
    }

    /* skip extra data if present */
    if (flg & FEXTRA)
    {
       int lo, hi;
       unsigned int xlen;
       lo = tinf_gz_getc(d, &hcrc);
       hi = tinf_gz_getc(d, &hcrc);
       if (lo < 0 || hi < 0) return TINF_DATA_ERROR;
       xlen = (unsigned int)lo | ((unsigned int)hi << 8);
       while (xlen--) {
           b = tinf_gz_getc(d, &hcrc);
           if (b < 0) return TINF_DATA_ERROR;
       }
    }

    /* skip file name if present (NUL terminated) */
    if (flg & FNAME) {
        do {
            b = tinf_gz_getc(d, &hcrc);
            if (b < 0) return TINF_DATA_ERROR;
        } while (b);
    }

    /* skip file comment if present (NUL terminated) */
    if (flg & FCOMMENT) {
        do {
            b = tinf_gz_getc(d, &hcrc);
            if (b < 0) return TINF_DATA_ERROR;
        } while (b);
    }

    /* check header crc if present. RFC1952: the low 16 bits of the
       CRC-32 (un-inverted register value) over the header bytes that
       precede the CRC16 field, so the CRC16 bytes themselves must not
       be folded in. */
    if (flg & FHCRC)
    {
       int lo, hi;
       unsigned int stored;

       lo = tinf_get_byte_check(d);
       hi = tinf_get_byte_check(d);
       if (lo < 0 || hi < 0) return TINF_DATA_ERROR;
       stored = (unsigned int)lo | ((unsigned int)hi << 8);

       /* RFC1952: CRC16 is the low 16 bits of the final CRC32 value
          (the inverted running register). This matches what zlib's
          inflate checks: (~crc_register) & 0xffff. */
       if (((~hcrc) & 0x0000ffff) != stored) {
           return TINF_DATA_ERROR;
       }
    }

    /* initialize for crc32 checksum */
    d->checksum_type = TINF_CHKSUM_CRC;
    d->checksum = ~0;

    return TINF_OK;
}
