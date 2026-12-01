/*
 * crc.c
 *
 * ATSC A/52 end-of-frame cyclic redundancy check.  The reference decoder
 * historically skipped CRC validation, but gap bridging must refuse a
 * damaged "future" frame before it can touch the instance, so we implement
 * the standard A/52 CRC-16: MSB-first, polynomial 0x8005, initial value 0.
 *
 * A frame carries two CRC words.  The first (bytes 2..3) only covers the
 * first five eighths of the frame and is sometimes left as a placeholder;
 * the end-of-frame CRC covers the last three eighths and is the one that
 * is reliably present, so the bridge gates on that one.
 */

#include "config.h"

#include <stdint.h>

#include "a52.h"
#include "a52_internal.h"

static uint16_t a52_crc_table[256];
static int a52_crc_table_ready;

static void a52_crc_init (void)
{
    int i, j;
    uint16_t crc;

    for (i = 0; i < 256; i++) {
	crc = (uint16_t) (i << 8);
	for (j = 0; j < 8; j++)
	    crc = (crc & 0x8000) ? (uint16_t) ((crc << 1) ^ 0x8005)
				 : (uint16_t) (crc << 1);
	a52_crc_table[i] = crc;
    }
    a52_crc_table_ready = 1;
}

static uint16_t a52_crc_continue (const uint8_t * data, int length,
				  uint16_t crc)
{
    while (length--)
	crc = (uint16_t) ((crc << 8) ^
			  a52_crc_table[((crc >> 8) ^ *data++) & 0xff]);
    return crc;
}

int a52_crc_check (const uint8_t * buf, int length)
{
    int region_start;
    uint16_t crc;
    uint16_t stored;

    if (!a52_crc_table_ready)
	a52_crc_init ();

    if (length < 8)
	return 0;

    /* last three eighths of the frame, excluding the 16-bit CRC word that
     * terminates it */
    region_start = length * 5 / 8;
    crc = a52_crc_continue (buf + region_start,
			    length - region_start - 2, 0);
    stored = (uint16_t) ((buf[length - 2] << 8) | buf[length - 1]);

    return crc == stored;
}
