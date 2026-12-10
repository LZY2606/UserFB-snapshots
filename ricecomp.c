/*
  The following code was written by Richard White at STScI and made
  available for use in CFITSIO in July 1999.  These routines were
  originally contained in 2 source files: rcomp.c and rdecomp.c,
  and the 'include' file now called ricecomp.h was originally called buffer.h.
  
  Note that beginning with CFITSIO v3.08, EOB checking was removed from the
  decompression routines to improve speed, under the assumption that the
  input compressed bytes buffers had been allocated big enough so that they
  would never be overflowed.  The decompression routines now validate every
  fetch against the actual buffer length instead, so truncated or corrupted
  compressed tiles are reported via a non-zero return value rather than
  reading past the end of the allocated buffer.

*/

/*----------------------------------------------------------*/
/*                                                          */
/*    START OF SOURCE FILE ORIGINALLY CALLED rcomp.c        */
/*                                                          */
/*----------------------------------------------------------*/
/* @(#) rcomp.c 1.5 99/03/01 12:40:27 */
/* rcomp.c	Compress image line using
 *		(1) Difference of adjacent pixels
 *		(2) Rice algorithm coding
 *
 * Returns number of bytes written to code buffer or
 * -1 on failure
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * nonzero_count is lookup table giving number of bits in 8-bit values not including
 * leading zeros used in fits_rdecomp, fits_rdecomp_short and fits_rdecomp_byte
 */
static const int nonzero_count[256] = {
0, 
1, 
2, 2, 
3, 3, 3, 3, 
4, 4, 4, 4, 4, 4, 4, 4, 
5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 
6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 
6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 
7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 
7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 
7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 
7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 
8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 
8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 
8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 
8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 
8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 
8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 
8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 
8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8};

typedef unsigned char Buffer_t;

typedef struct {
	int bitbuffer;		/* bit buffer			*/
	int bits_to_go;		/* bits to go in buffer		*/
	Buffer_t *start;	/* start of buffer		*/
	Buffer_t *current;	/* current position in buffer	*/
	Buffer_t *end;		/* end of buffer		*/
} Buffer;

#define putcbuf(c,mf) 	((*(mf->current)++ = c), 0)

#include "fitsio2.h"

static void start_outputing_bits(Buffer *buffer);
static int done_outputing_bits(Buffer *buffer);
static int output_nbits(Buffer *buffer, int bits, int n);

/*  only used for diagnoistics
static int case1, case2, case3;
int fits_get_case(int *c1, int*c2, int*c3) {

  *c1 = case1;
  *c2 = case2;
  *c3 = case3;
  return(0);
}
*/

/* this routine used to be called 'rcomp'  (WDP)  */
/*---------------------------------------------------------------------------*/

int fits_rcomp(int a[],		/* input array			*/
	  int nx,		/* number of input pixels	*/
	  unsigned char *c,	/* output buffer		*/
	  int clen,		/* max length of output		*/
	  int nblock)		/* coding block size		*/
{
Buffer bufmem, *buffer = &bufmem;
/* int bsize;  */
int i, j, thisblock;
int lastpix, nextpix, pdiff;
int v, fs, fsmask, top, fsmax, fsbits, bbits;
int lbitbuffer, lbits_to_go;
unsigned int psum;
double pixelsum, dpsum;
unsigned int *diff;

    /*
     * Original size of each pixel (bsize, bytes) and coding block
     * size (nblock, pixels)
     * Could make bsize a parameter to allow more efficient
     * compression of short & byte images.
     */
/*    bsize = 4;   */

/*    nblock = 32; now an input parameter*/
    /*
     * From bsize derive:
     * FSBITS = # bits required to store FS
     * FSMAX = maximum value for FS
     * BBITS = bits/pixel for direct coding
     */

/*
    switch (bsize) {
    case 1:
	fsbits = 3;
	fsmax = 6;
	break;
    case 2:
	fsbits = 4;
	fsmax = 14;
	break;
    case 4:
	fsbits = 5;
	fsmax = 25;
	break;
    default:
        ffpmsg("rdecomp: bsize must be 1, 2, or 4 bytes");
	return(-1);
    }
*/

    /* move out of switch block, to tweak performance */
    fsbits = 5;
    fsmax = 25;

    bbits = 1<<fsbits;

    /*
     * Set up buffer pointers
     */
    buffer->start = c;
    buffer->current = c;
    buffer->end = c+clen;
    buffer->bits_to_go = 8;
    /*
     * array for differences mapped to non-negative values
     */
    diff = (unsigned int *) malloc(nblock*sizeof(unsigned int));
    if (diff == (unsigned int *) NULL) {
        ffpmsg("fits_rcomp: insufficient memory");
	return(-1);
    }
    /*
     * Code in blocks of nblock pixels
     */
    start_outputing_bits(buffer);

    /* write out first int value to the first 4 bytes of the buffer */
    if (output_nbits(buffer, a[0], 32) == EOF) {
        ffpmsg("rice_encode: end of buffer");
        free(diff);
        return(-1);
    }

    lastpix = a[0];  /* the first difference will always be zero */

    thisblock = nblock;
    for (i=0; i<nx; i += nblock) {
	/* last block may be shorter */
	if (nx-i < nblock) thisblock = nx-i;
	/*
	 * Compute differences of adjacent pixels and map them to unsigned values.
	 * Note that this may overflow the integer variables -- that's
	 * OK, because we can recover when decompressing.  If we were
	 * compressing shorts or bytes, would want to do this arithmetic
	 * with short/byte working variables (though diff will still be
	 * passed as an int.)
	 *
	 * compute sum of mapped pixel values at same time
	 * use double precision for sum to allow 32-bit integer inputs
	 */
	pixelsum = 0.0;
	for (j=0; j<thisblock; j++) {
	    nextpix = a[i+j];
	    pdiff = nextpix - lastpix;
	    diff[j] = ((pdiff<0) ? ~((unsigned int)pdiff << 1) : ((unsigned int)pdiff << 1));
	    pixelsum += diff[j];
	    lastpix = nextpix;
	}

	/*
	 * compute number of bits to split from sum
	 */
	dpsum = (pixelsum - (thisblock/2) - 1)/thisblock;
	if (dpsum < 0) dpsum = 0.0;
	psum = ((unsigned int) dpsum ) >> 1;
	for (fs = 0; psum>0; fs++) psum >>= 1;

	/*
	 * write the codes
	 * fsbits ID bits used to indicate split level
	 */
	if (fs >= fsmax) {
	    /* Special high entropy case when FS >= fsmax
	     * Just write pixel difference values directly, no Rice coding at all.
	     */
	    if (output_nbits(buffer, fsmax+1, fsbits) == EOF) {
                ffpmsg("rice_encode: end of buffer");
                free(diff);
		return(-1);
	    }
	    for (j=0; j<thisblock; j++) {
		if (output_nbits(buffer, diff[j], bbits) == EOF) {
                    ffpmsg("rice_encode: end of buffer");
                    free(diff);
		    return(-1);
		}
	    }
	} else if (fs == 0 && pixelsum == 0) {
	    /*
	     * special low entropy case when FS = 0 and pixelsum=0 (all
	     * pixels in block are zero.)
	     * Output a 0 and return
	     */
	    if (output_nbits(buffer, 0, fsbits) == EOF) {
                ffpmsg("rice_encode: end of buffer");
                free(diff);
		return(-1);
	    }
	} else {
	    /* normal case: not either very high or very low entropy */
	    if (output_nbits(buffer, fs+1, fsbits) == EOF) {
                ffpmsg("rice_encode: end of buffer");
                free(diff);
		return(-1);
	    }
	    fsmask = (1<<fs) - 1;
	    /*
	     * local copies of bit buffer to improve optimization
	     */
	    lbitbuffer = buffer->bitbuffer;
	    lbits_to_go = buffer->bits_to_go;
	    for (j=0; j<thisblock; j++) {
		v = diff[j];
		top = v >> fs;
		/*
		 * top is coded by top zeros + 1
		 */
		if (lbits_to_go >= top+1) {
		    lbitbuffer = (int)((unsigned int)lbitbuffer << (top+1));
		    lbitbuffer |= 1;
		    lbits_to_go -= top+1;
		} else {
		    lbitbuffer = (int)((unsigned int)lbitbuffer << (lbits_to_go));
		    putcbuf(lbitbuffer & 0xff,buffer);

		    for (top -= lbits_to_go; top>=8; top -= 8) {
			putcbuf(0, buffer);
		    }
		    lbitbuffer = 1;
		    lbits_to_go = 7-top;
		}
		/*
		 * bottom FS bits are written without coding
		 * code is output_nbits, moved into this routine to reduce overheads
		 * This code potentially breaks if FS>24, so I am limiting
		 * FS to 24 by choice of FSMAX above.
		 */
		if (fs > 0) {
		    lbitbuffer = (int)((unsigned int)lbitbuffer << (fs));
		    lbitbuffer |= v & fsmask;
		    lbits_to_go -= fs;
		    while (lbits_to_go <= 0) {
			putcbuf((lbitbuffer>>(-lbits_to_go)) & 0xff,buffer);
			lbits_to_go += 8;
		    }
		}
	    }

	    /* check if overflowed output buffer */
	    if (buffer->current > buffer->end) {
                 ffpmsg("rice_encode: end of buffer");
                 free(diff);
		 return(-1);
	    }
	    buffer->bitbuffer = lbitbuffer;
	    buffer->bits_to_go = lbits_to_go;
	}
    }
    done_outputing_bits(buffer);
    free(diff);
    /*
     * return number of bytes used
     */
    return(buffer->current - buffer->start);
}
/*---------------------------------------------------------------------------*/

int fits_rcomp_short(
	  short a[],		/* input array			*/
	  int nx,		/* number of input pixels	*/
	  unsigned char *c,	/* output buffer		*/
	  int clen,		/* max length of output		*/
	  int nblock)		/* coding block size		*/
{
Buffer bufmem, *buffer = &bufmem;
/* int bsize;  */
int i, j, thisblock;

/* 
NOTE: in principle, the following 2 variable could be declared as 'short'
but in fact the code runs faster (on 32-bit Linux at least) as 'int'
*/
int lastpix, nextpix;
/* int pdiff; */
short pdiff; 
int v, fs, fsmask, top, fsmax, fsbits, bbits;
int lbitbuffer, lbits_to_go;
/* unsigned int psum; */
unsigned short psum;
double pixelsum, dpsum;
unsigned int *diff;

    /*
     * Original size of each pixel (bsize, bytes) and coding block
     * size (nblock, pixels)
     * Could make bsize a parameter to allow more efficient
     * compression of short & byte images.
     */
/*    bsize = 2; */

/*    nblock = 32; now an input parameter */
    /*
     * From bsize derive:
     * FSBITS = # bits required to store FS
     * FSMAX = maximum value for FS
     * BBITS = bits/pixel for direct coding
     */

/*
    switch (bsize) {
    case 1:
	fsbits = 3;
	fsmax = 6;
	break;
    case 2:
	fsbits = 4;
	fsmax = 14;
	break;
    case 4:
	fsbits = 5;
	fsmax = 25;
	break;
    default:
        ffpmsg("rdecomp: bsize must be 1, 2, or 4 bytes");
	return(-1);
    }
*/

    /* move these out of switch block to further tweak performance */
    fsbits = 4;
    fsmax = 14;
    
    bbits = 1<<fsbits;

    /*
     * Set up buffer pointers
     */
    buffer->start = c;
    buffer->current = c;
    buffer->end = c+clen;
    buffer->bits_to_go = 8;
    /*
     * array for differences mapped to non-negative values
     */
    diff = (unsigned int *) malloc(nblock*sizeof(unsigned int));
    if (diff == (unsigned int *) NULL) {
        ffpmsg("fits_rcomp: insufficient memory");
	return(-1);
    }
    /*
     * Code in blocks of nblock pixels
     */
    start_outputing_bits(buffer);

    /* write out first short value to the first 2 bytes of the buffer */
    if (output_nbits(buffer, a[0], 16) == EOF) {
        ffpmsg("rice_encode: end of buffer");
        free(diff);
        return(-1);
    }

    lastpix = a[0];  /* the first difference will always be zero */

    thisblock = nblock;
    for (i=0; i<nx; i += nblock) {
	/* last block may be shorter */
	if (nx-i < nblock) thisblock = nx-i;
	/*
	 * Compute differences of adjacent pixels and map them to unsigned values.
	 * Note that this may overflow the integer variables -- that's
	 * OK, because we can recover when decompressing.  If we were
	 * compressing shorts or bytes, would want to do this arithmetic
	 * with short/byte working variables (though diff will still be
	 * passed as an int.)
	 *
	 * compute sum of mapped pixel values at same time
	 * use double precision for sum to allow 32-bit integer inputs
	 */
	pixelsum = 0.0;
	for (j=0; j<thisblock; j++) {
	    nextpix = a[i+j];
	    pdiff = nextpix - lastpix;
	    diff[j] = ((pdiff<0) ? ~((unsigned int)pdiff << 1) : ((unsigned int)pdiff << 1));
	    pixelsum += diff[j];
	    lastpix = nextpix;
	}
	/*
	 * compute number of bits to split from sum
	 */
	dpsum = (pixelsum - (thisblock/2) - 1)/thisblock;
	if (dpsum < 0) dpsum = 0.0;
/*	psum = ((unsigned int) dpsum ) >> 1; */
	psum = ((unsigned short) dpsum ) >> 1;
	for (fs = 0; psum>0; fs++) psum >>= 1;

	/*
	 * write the codes
	 * fsbits ID bits used to indicate split level
	 */
	if (fs >= fsmax) {
/* case3++; */
	    /* Special high entropy case when FS >= fsmax
	     * Just write pixel difference values directly, no Rice coding at all.
	     */
	    if (output_nbits(buffer, fsmax+1, fsbits) == EOF) {
                ffpmsg("rice_encode: end of buffer");
                free(diff);
		return(-1);
	    }
	    for (j=0; j<thisblock; j++) {
		if (output_nbits(buffer, diff[j], bbits) == EOF) {
                    ffpmsg("rice_encode: end of buffer");
                    free(diff);
		    return(-1);
		}
	    }
	} else if (fs == 0 && pixelsum == 0) {
/* case1++; */
	    /*
	     * special low entropy case when FS = 0 and pixelsum=0 (all
	     * pixels in block are zero.)
	     * Output a 0 and return
	     */
	    if (output_nbits(buffer, 0, fsbits) == EOF) {
                ffpmsg("rice_encode: end of buffer");
                free(diff);
		return(-1);
	    }
	} else {
/* case2++; */
	    /* normal case: not either very high or very low entropy */
	    if (output_nbits(buffer, fs+1, fsbits) == EOF) {
                ffpmsg("rice_encode: end of buffer");
                free(diff);
		return(-1);
	    }
	    fsmask = (1<<fs) - 1;
	    /*
	     * local copies of bit buffer to improve optimization
	     */
	    lbitbuffer = buffer->bitbuffer;
	    lbits_to_go = buffer->bits_to_go;
	    for (j=0; j<thisblock; j++) {
		v = diff[j];
		top = v >> fs;
		/*
		 * top is coded by top zeros + 1
		 */
		if (lbits_to_go >= top+1) {
		    lbitbuffer = (int)((unsigned int)lbitbuffer << (top+1));
		    lbitbuffer |= 1;
		    lbits_to_go -= top+1;
		} else {
		    lbitbuffer = (int)((unsigned int)lbitbuffer << (lbits_to_go));
		    putcbuf(lbitbuffer & 0xff,buffer);
		    for (top -= lbits_to_go; top>=8; top -= 8) {
			putcbuf(0, buffer);
		    }
		    lbitbuffer = 1;
		    lbits_to_go = 7-top;
		}
		/*
		 * bottom FS bits are written without coding
		 * code is output_nbits, moved into this routine to reduce overheads
		 * This code potentially breaks if FS>24, so I am limiting
		 * FS to 24 by choice of FSMAX above.
		 */
		if (fs > 0) {
		    lbitbuffer = (int)((unsigned int)lbitbuffer << (fs));
		    lbitbuffer |= v & fsmask;
		    lbits_to_go -= fs;
		    while (lbits_to_go <= 0) {
			putcbuf((lbitbuffer>>(-lbits_to_go)) & 0xff,buffer);
			lbits_to_go += 8;
		    }
		}
	    }
	    /* check if overflowed output buffer */
	    if (buffer->current > buffer->end) {
                 ffpmsg("rice_encode: end of buffer");
                 free(diff);
		 return(-1);
	    }
	    buffer->bitbuffer = lbitbuffer;
	    buffer->bits_to_go = lbits_to_go;
	}
    }
    done_outputing_bits(buffer);
    free(diff);
    /*
     * return number of bytes used
     */
    return(buffer->current - buffer->start);
}
/*---------------------------------------------------------------------------*/

int fits_rcomp_byte(
	  signed char a[],		/* input array			*/
	  int nx,		/* number of input pixels	*/
	  unsigned char *c,	/* output buffer		*/
	  int clen,		/* max length of output		*/
	  int nblock)		/* coding block size		*/
{
Buffer bufmem, *buffer = &bufmem;
/* int bsize; */
int i, j, thisblock;

/* 
NOTE: in principle, the following 2 variable could be declared as 'short'
but in fact the code runs faster (on 32-bit Linux at least) as 'int'
*/
int lastpix, nextpix;
/* int pdiff; */
signed char pdiff; 
int v, fs, fsmask, top, fsmax, fsbits, bbits;
int lbitbuffer, lbits_to_go;
/* unsigned int psum; */
unsigned char psum;
double pixelsum, dpsum;
unsigned int *diff;

    /*
     * Original size of each pixel (bsize, bytes) and coding block
     * size (nblock, pixels)
     * Could make bsize a parameter to allow more efficient
     * compression of short & byte images.
     */
/*    bsize = 1;  */

/*    nblock = 32; now an input parameter */
    /*
     * From bsize derive:
     * FSBITS = # bits required to store FS
     * FSMAX = maximum value for FS
     * BBITS = bits/pixel for direct coding
     */

/*
    switch (bsize) {
    case 1:
	fsbits = 3;
	fsmax = 6;
	break;
    case 2:
	fsbits = 4;
	fsmax = 14;
	break;
    case 4:
	fsbits = 5;
	fsmax = 25;
	break;
    default:
        ffpmsg("rdecomp: bsize must be 1, 2, or 4 bytes");
	return(-1);
    }
*/

    /* move these out of switch block to further tweak performance */
    fsbits = 3;
    fsmax = 6;
    bbits = 1<<fsbits;

    /*
     * Set up buffer pointers
     */
    buffer->start = c;
    buffer->current = c;
    buffer->end = c+clen;
    buffer->bits_to_go = 8;
    /*
     * array for differences mapped to non-negative values
     */
    diff = (unsigned int *) malloc(nblock*sizeof(unsigned int));
    if (diff == (unsigned int *) NULL) {
        ffpmsg("fits_rcomp: insufficient memory");
	return(-1);
    }
    /*
     * Code in blocks of nblock pixels
     */
    start_outputing_bits(buffer);

    /* write out first byte value to the first  byte of the buffer */
    if (output_nbits(buffer, a[0], 8) == EOF) {
        ffpmsg("rice_encode: end of buffer");
        free(diff);
        return(-1);
    }

    lastpix = a[0];  /* the first difference will always be zero */

    thisblock = nblock;
    for (i=0; i<nx; i += nblock) {
	/* last block may be shorter */
	if (nx-i < nblock) thisblock = nx-i;
	/*
	 * Compute differences of adjacent pixels and map them to unsigned values.
	 * Note that this may overflow the integer variables -- that's
	 * OK, because we can recover when decompressing.  If we were
	 * compressing shorts or bytes, would want to do this arithmetic
	 * with short/byte working variables (though diff will still be
	 * passed as an int.)
	 *
	 * compute sum of mapped pixel values at same time
	 * use double precision for sum to allow 32-bit integer inputs
	 */
	pixelsum = 0.0;
	for (j=0; j<thisblock; j++) {
	    nextpix = a[i+j];
	    pdiff = nextpix - lastpix;
	    diff[j] = ((pdiff<0) ? ~((unsigned int)pdiff << 1) : ((unsigned int)pdiff << 1));
	    pixelsum += diff[j];
	    lastpix = nextpix;
	}
	/*
	 * compute number of bits to split from sum
	 */
	dpsum = (pixelsum - (thisblock/2) - 1)/thisblock;
	if (dpsum < 0) dpsum = 0.0;
/*	psum = ((unsigned int) dpsum ) >> 1; */
	psum = ((unsigned char) dpsum ) >> 1;
	for (fs = 0; psum>0; fs++) psum >>= 1;

	/*
	 * write the codes
	 * fsbits ID bits used to indicate split level
	 */
	if (fs >= fsmax) {
	    /* Special high entropy case when FS >= fsmax
	     * Just write pixel difference values directly, no Rice coding at all.
	     */
	    if (output_nbits(buffer, fsmax+1, fsbits) == EOF) {
                ffpmsg("rice_encode: end of buffer");
                free(diff);
		return(-1);
	    }
	    for (j=0; j<thisblock; j++) {
		if (output_nbits(buffer, diff[j], bbits) == EOF) {
                    ffpmsg("rice_encode: end of buffer");
                    free(diff);
		    return(-1);
		}
	    }
	} else if (fs == 0 && pixelsum == 0) {
	    /*
	     * special low entropy case when FS = 0 and pixelsum=0 (all
	     * pixels in block are zero.)
	     * Output a 0 and return
	     */
	    if (output_nbits(buffer, 0, fsbits) == EOF) {
                ffpmsg("rice_encode: end of buffer");
                free(diff);
		return(-1);
	    }
	} else {
	    /* normal case: not either very high or very low entropy */
	    if (output_nbits(buffer, fs+1, fsbits) == EOF) {
                ffpmsg("rice_encode: end of buffer");
                free(diff);
		return(-1);
	    }
	    fsmask = (1<<fs) - 1;
	    /*
	     * local copies of bit buffer to improve optimization
	     */
	    lbitbuffer = buffer->bitbuffer;
	    lbits_to_go = buffer->bits_to_go;
	    for (j=0; j<thisblock; j++) {
		v = diff[j];
		top = v >> fs;
		/*
		 * top is coded by top zeros + 1
		 */
		if (lbits_to_go >= top+1) {
		    lbitbuffer = (int)((unsigned int)lbitbuffer << (top+1));
		    lbitbuffer |= 1;
		    lbits_to_go -= top+1;
		} else {
		    lbitbuffer = (int)((unsigned int)lbitbuffer << (lbits_to_go));
		    putcbuf(lbitbuffer & 0xff,buffer);
		    for (top -= lbits_to_go; top>=8; top -= 8) {
			putcbuf(0, buffer);
		    }
		    lbitbuffer = 1;
		    lbits_to_go = 7-top;
		}
		/*
		 * bottom FS bits are written without coding
		 * code is output_nbits, moved into this routine to reduce overheads
		 * This code potentially breaks if FS>24, so I am limiting
		 * FS to 24 by choice of FSMAX above.
		 */
		if (fs > 0) {
		    lbitbuffer = (int)((unsigned int)lbitbuffer << (fs));
		    lbitbuffer |= v & fsmask;
		    lbits_to_go -= fs;
		    while (lbits_to_go <= 0) {
			putcbuf((lbitbuffer>>(-lbits_to_go)) & 0xff,buffer);
			lbits_to_go += 8;
		    }
		}
	    }
	    /* check if overflowed output buffer */
	    if (buffer->current > buffer->end) {
                 ffpmsg("rice_encode: end of buffer");
                 free(diff);
		 return(-1);
	    }
	    buffer->bitbuffer = lbitbuffer;
	    buffer->bits_to_go = lbits_to_go;
	}
    }
    done_outputing_bits(buffer);
    free(diff);
    /*
     * return number of bytes used
     */
    return(buffer->current - buffer->start);
}
/*---------------------------------------------------------------------------*/
/* bit_output.c
 *
 * Bit output routines
 * Procedures return zero on success, EOF on end-of-buffer
 *
 * Programmer: R. White     Date: 20 July 1998
 */

/* Initialize for bit output */

static void start_outputing_bits(Buffer *buffer)
{
    /*
     * Buffer is empty to start with
     */
    buffer->bitbuffer = 0;
    buffer->bits_to_go = 8;
}

/*---------------------------------------------------------------------------*/
/* Output N bits (N must be <= 32) */

static int output_nbits(Buffer *buffer, int bits, int n)
{
/* local copies */
int lbitbuffer;
int lbits_to_go;
    /* AND mask for the right-most n bits */
    static unsigned int mask[33] = 
         {0,
	  0x1,       0x3,       0x7,       0xf,       0x1f,       0x3f,       0x7f,       0xff,
	  0x1ff,     0x3ff,     0x7ff,     0xfff,     0x1fff,     0x3fff,     0x7fff,     0xffff,
	  0x1ffff,   0x3ffff,   0x7ffff,   0xfffff,   0x1fffff,   0x3fffff,   0x7fffff,   0xffffff,
	  0x1ffffff, 0x3ffffff, 0x7ffffff, 0xfffffff, 0x1fffffff, 0x3fffffff, 0x7fffffff, 0xffffffff};

    /*
     * insert bits at end of bitbuffer
     */
    lbitbuffer = buffer->bitbuffer;
    lbits_to_go = buffer->bits_to_go;
    if (lbits_to_go+n > 32) {
	/*
	 * special case for large n: put out the top lbits_to_go bits first
	 * note that 0 < lbits_to_go <= 8
	 */
	lbitbuffer = (int)((unsigned int)lbitbuffer << (lbits_to_go));
/*	lbitbuffer |= (bits>>(n-lbits_to_go)) & ((1<<lbits_to_go)-1); */
	lbitbuffer |= (bits>>(n-lbits_to_go)) & *(mask+lbits_to_go);
	putcbuf(lbitbuffer & 0xff,buffer);
	n -= lbits_to_go;
	lbits_to_go = 8;
    }
    lbitbuffer = (int)((unsigned int)lbitbuffer << (n));
/*    lbitbuffer |= ( bits & ((1<<n)-1) ); */
    lbitbuffer |= ( bits & *(mask+n) );
    lbits_to_go -= n;
    while (lbits_to_go <= 0) {
	/*
	 * bitbuffer full, put out top 8 bits
	 */
	putcbuf((lbitbuffer>>(-lbits_to_go)) & 0xff,buffer);
	lbits_to_go += 8;
    }
    buffer->bitbuffer = lbitbuffer;
    buffer->bits_to_go = lbits_to_go;
    return(0);
}
/*---------------------------------------------------------------------------*/
/* Flush out the last bits */

static int done_outputing_bits(Buffer *buffer)
{
    if(buffer->bits_to_go < 8) {
	/* use unsigned arithmetic: the signed left shift can overflow,
	   but only the low 8 bits are stored, so the emitted byte is
	   identical */
	putcbuf((unsigned int)buffer->bitbuffer << buffer->bits_to_go,buffer);
	
/*	if (putcbuf(buffer->bitbuffer<<buffer->bits_to_go,buffer) == EOF)
	    return(EOF);
*/
    }
    return(0);
}
/*---------------------------------------------------------------------------*/
/*----------------------------------------------------------*/
/*                                                          */
/*    START OF SOURCE FILE ORIGINALLY CALLED rdecomp.c      */
/*                                                          */
/*----------------------------------------------------------*/

/* @(#) rdecomp.c 1.4 99/03/01 12:38:41 */
/* rdecomp.c	Decompress image line using
 *		(1) Difference of adjacent pixels
 *		(2) Rice algorithm coding
 *
 * Returns 0 on success or 1 on failure
 */

/*    moved these 'includes' to the beginning of the file (WDP)
#include <stdio.h>
#include <stdlib.h>
*/

/*---------------------------------------------------------------------------*/
/* Bounds-checked fetch of the next byte from the compressed stream.
   The decompression routines used to rely on the input byte buffer being
   allocated with enough padding that it could never be over-read; that
   assumption does not hold for truncated or corrupted tiles, so every byte
   fetch is validated against the buffer end.  This is deliberately a macro
   rather than a function: the in-bounds fast path has to be a single
   compare-and-load with no call overhead, while the out-of-bounds path is
   cold and jumps to the 'rice_eos' label that every decoding routine below
   provides. */

#define RICE_GETC(p, end, bytevalue) \
    do { if ((p) >= (end)) goto rice_eos; (bytevalue) = *(p); } while (0)


/*---------------------------------------------------------------------------*/
/* Walk a Rice-coded byte stream without storing any pixels, to make sure
   that nx pixels can be decoded from the clen bytes that are available.
   bsize is the number of bytes per pixel (1, 2 or 4).
   Returns 0 if the stream is usable, 1 otherwise. */

int fits_rdecomp_scan (unsigned char *c, int clen, int nx, int nblock, int bsize)
{
int i, imax;
int nbits, nzero, fs, k;
unsigned char *cend, bytevalue;
unsigned int b;
int fsmax, fsbits, bbits;
extern const int nonzero_count[];

    switch (bsize) {
    case 1:
	fsbits = 3;
	fsmax = 6;
	break;
    case 2:
	fsbits = 4;
	fsmax = 14;
	break;
    default:
	fsbits = 5;
	fsmax = 25;
	bsize = 4;
    }
    bbits = 1<<fsbits;

    if (clen < bsize + 1 || nblock <= 0) {
        ffpmsg("decompression error: compressed tile is too short");
        return 1;
    }
    cend = c + clen;
    c += bsize;

    RICE_GETC(c, cend, bytevalue);
    b = bytevalue;
    c++;
    nbits = 8;
    for (i = 0; i<nx; ) {
	nbits -= fsbits;
	while (nbits < 0) {
	    RICE_GETC(c, cend, bytevalue);
	    b = (b<<8) | bytevalue;
	    c++;
	    nbits += 8;
	}
	fs = (b >> nbits) - 1;
	b &= (1<<nbits)-1;

	imax = i + nblock;
	if (imax > nx) imax = nx;
	if (fs<0) {
	    i = imax;
	} else if (fs==fsmax) {
	    for ( ; i<imax; i++) {
		k = bbits - nbits;
		for (k -= 8; k >= 0; k -= 8) {
		    RICE_GETC(c, cend, bytevalue);
		    c++;
		}
		if (nbits>0) {
		    RICE_GETC(c, cend, bytevalue);
		    b = bytevalue;
		    c++;
		    b &= (1<<nbits)-1;
		} else {
		    b = 0;
		}
	    }
	} else {
	    for ( ; i<imax; i++) {
		while (b == 0) {
		    nbits += 8;
		    RICE_GETC(c, cend, bytevalue);
		    b = bytevalue;
		    c++;
		}
		nzero = nbits - nonzero_count[b];
		nbits -= nzero+1;
		b ^= 1<<nbits;
		nbits -= fs;
		while (nbits < 0) {
		    RICE_GETC(c, cend, bytevalue);
		    b = (b<<8) | bytevalue;
		    c++;
		    nbits += 8;
		}
		b &= (1<<nbits)-1;
	    }
	}
	if (c > cend) {
            ffpmsg("decompression error: hit end of compressed byte stream");
	    return 1;
	}
    }
    return 0;
rice_eos:
    ffpmsg("decompression error: hit end of compressed byte stream");
    return 1;
}
/*---------------------------------------------------------------------------*/
/*---------------------------------------------------------------------------*/
/* Fast, bounds-checked RICE decompression.
 *
 * The original routines walked the compressed byte stream one byte at a
 * time, reloading a small bit accumulator (and branching) on almost every
 * pixel.  These versions keep the pending bits MSB-aligned in a 64-bit
 * accumulator:
 *
 *   - the next bit to consume is always the most significant bit of 'buf',
 *     so a count-leading-zeros instruction yields each unary run length
 *     directly, without a byte-at-a-time loop;
 *   - a refill is only needed when fewer than the required bits are
 *     buffered, and each refill is validated against the end of the input
 *     buffer first.  A truncated or corrupted tile therefore returns a
 *     non-zero status and never reads past the allocated buffer;
 *   - all shifts are bounded (the long unary count is accumulated in a
 *     counter rather than shifted as one field), so there is no signed or
 *     oversized-shift undefined behaviour.
 *
 * The bit layout, block structure and pixel arithmetic are unchanged, so
 * decoded pixels are bit-for-bit identical to the byte-at-a-time code.
 *
 * 'buf' holds 'avail' valid bits in its most significant positions. */

#include <stdint.h>

#if defined(_MSC_VER)
#include <intrin.h>
static inline int
rice_clz64(uint64_t x)   /* x must be non-zero */
{
    unsigned long idx;
    _BitScanReverse64(&idx, x);
    return 63 - (int)idx;
}
#define RICE_BSWAP64(x) _byteswap_uint64(x)
#else
static inline int
rice_clz64(uint64_t x)   /* x must be non-zero */
{
    return __builtin_clzll((unsigned long long)x);
}
#define RICE_BSWAP64(x) __builtin_bswap64((unsigned long long)(x))
#endif

/* Refill until at least 'need' bits are buffered; jump to the per-routine
   end-of-stream label if the input buffer is exhausted.  No field ever
   needs more than four bytes (the widest raw pixel is BBITS = 32 bits),
   so an unrolled four-level cascade keeps the overwhelmingly common
   one-byte case to a single compare-and-load while the compiler can lay
   the rare extra reloads out as straight-line code instead of a loop. */
#define RICE_REFILL4(buf, avail, p, pend, need)                          \
    do {                                                                 \
        if ((avail) < (need)) {                                          \
            if ((p) >= (pend)) goto rice_eos;                            \
            (buf) |= (uint64_t)(*(p)++) << (56 - (avail));               \
            (avail) += 8;                                                \
            if ((avail) < (need)) {                                      \
                if ((p) >= (pend)) goto rice_eos;                        \
                (buf) |= (uint64_t)(*(p)++) << (56 - (avail));           \
                (avail) += 8;                                            \
                if ((avail) < (need)) {                                  \
                    if ((p) >= (pend)) goto rice_eos;                    \
                    (buf) |= (uint64_t)(*(p)++) << (56 - (avail));       \
                    (avail) += 8;                                        \
                    if ((avail) < (need)) {                              \
                        if ((p) >= (pend)) goto rice_eos;                \
                        (buf) |= (uint64_t)(*(p)++) << (56 - (avail));   \
                        (avail) += 8;                                    \
                    }                                                    \
                }                                                        \
            }                                                            \
        }                                                                \
    } while (0)

#define RICE_REFILL(buf, avail, p, pend, need) \
    RICE_REFILL4(buf, avail, p, pend, need)

/* Same refill without the bounds test; only legal after a whole-block
   range check has already guaranteed the required bytes are present. */
#define RICE_REFILL_FAST(buf, avail, p, need)                            \
    do {                                                                 \
        while ((avail) < (need)) {                                       \
            (buf) |= (uint64_t)(*(p)++) << (56 - (avail));              \
            (avail) += 8;                                                \
        }                                                                \
    } while (0)

#define DEFINE_FITS_RICE_DECOMP(FUNC, CTYPE, FSBITS, FSMAX, BBITS,      \
                                HDRBYTES, STOREMASK)                     \
int FUNC(unsigned char *c, int clen, CTYPE array[], int nx,             \
         int nblock)                                                    \
{                                                                       \
    int i, imax, j, fs;                                                 \
    const unsigned char *p, *pend;                                     \
    uint64_t buf = 0, last = 0, diff, rem;                              \
    int avail = 0;                                                     \
                                                                       \
    if (nblock <= 0) {                                                 \
        ffpmsg("decompression error: invalid RICE coding block size");  \
        return 1;                                                      \
    }                                                                  \
    /* HDRBYTES bytes hold the first, unencoded pixel; a valid coded */ \
    /* stream always has at least one further byte for the block code */ \
    if (clen < HDRBYTES + 1) {                                         \
        ffpmsg("decompression error: input buffer not properly allocated"); \
        return 1;                                                      \
    }                                                                  \
    for (j = 0; j < HDRBYTES; j++)                                     \
        last = (last << 8) | (unsigned int)c[j];                       \
    last &= (STOREMASK);                                               \
                                                                       \
    p = c + HDRBYTES;                                                  \
    pend = c + clen;                                                   \
                                                                       \
    for (i = 0; i < nx; ) {                                            \
        RICE_REFILL(buf, avail, p, pend, FSBITS);                      \
        fs = (int)(buf >> (64 - FSBITS)) - 1;                          \
        buf <<= FSBITS;                                                \
        avail -= FSBITS;                                               \
                                                                       \
        imax = i + nblock;                                             \
        if (imax > nx) imax = nx;                                      \
        if (fs < 0) {                                                  \
            /* low-entropy case, all zero differences */               \
            for ( ; i < imax; i++)                                     \
                array[i] = (CTYPE)last;                                \
        } else if (fs == FSMAX) {                                      \
            /* high-entropy case: each pixel is BBITS raw bits.  Work
               out the exact number of still-unbuffered bytes the whole
               block needs, validate that once, and keep the inner loop
               free of bounds tests. */                                \
            {                                                          \
                long rice_bits = (long)(imax - i) * BBITS - avail;     \
                long rice_need = rice_bits > 0 ?                       \
                    (rice_bits + 7) / 8 : 0;                           \
                if ((pend - (p)) < rice_need)                          \
                    goto rice_eos;                                      \
            }                                                          \
            for ( ; i < imax; i++) {                                   \
                RICE_REFILL_FAST(buf, avail, p, BBITS);                \
                diff = buf >> (64 - BBITS);                            \
                buf <<= BBITS;                                         \
                avail -= BBITS;                                        \
                if ((diff & 1) == 0)                                   \
                    diff = diff >> 1;                                  \
                else                                                   \
                    diff = ~(diff >> 1);                               \
                last = (diff + last) & (STOREMASK);                    \
                array[i] = (CTYPE)last;                                \
            }                                                          \
        } else {                                                       \
            /* normal Rice coding */                                   \
            uint64_t fsmask = fs ? ((1ULL << fs) - 1) : 0;             \
            for ( ; i < imax; i++) {                                   \
                int nzero = 0, term;                                   \
                /* count the leading-zero run up to its terminator */  \
                for ( ; ; ) {                                          \
                    if (avail == 0) {                                  \
                        if (p >= pend) goto rice_eos;                   \
                        buf = (uint64_t)(*p++) << 56;                   \
                        avail = 8;                                     \
                    }                                                  \
                    {                                                  \
                        int lz = buf ? rice_clz64(buf) : 64;            \
                        if (lz < avail) {                              \
                            nzero += lz;                               \
                            term = lz + 1;                             \
                            break;                                     \
                        }                                              \
                        nzero += avail;                                \
                        buf = 0;                                       \
                        avail = 0;                                     \
                    }                                                  \
                }                                                      \
                /* discard the terminating 1 bit (term <= avail) */    \
                if (term >= 64) { buf = 0; avail = 0; }               \
                else { buf <<= term; avail -= term; }                  \
                /* consume the FS trailing bits */                     \
                RICE_REFILL(buf, avail, p, pend, fs);                  \
                rem = fs ? (buf >> (64 - fs)) : 0;                     \
                if (fs) { buf <<= fs; avail -= fs; }                   \
                diff = ((uint64_t)nzero << fs) | (rem & fsmask);       \
                if ((diff & 1) == 0)                                   \
                    diff = diff >> 1;                                  \
                else                                                   \
                    diff = ~(diff >> 1);                               \
                last = (diff + last) & (STOREMASK);                    \
                array[i] = (CTYPE)last;                                \
            }                                                          \
        }                                                              \
    }                                                                  \
    return 0;                                                          \
rice_eos:                                                              \
    ffpmsg("decompression error: hit end of compressed byte stream");  \
    return 1;                                                          \
}

DEFINE_FITS_RICE_DECOMP(fits_rdecomp, unsigned int, 5, 25, 32, 4,
                        0xFFFFFFFFULL)
DEFINE_FITS_RICE_DECOMP(fits_rdecomp_short, unsigned short, 4, 14, 16, 2,
                        0xFFFFULL)
DEFINE_FITS_RICE_DECOMP(fits_rdecomp_byte, unsigned char, 3, 6, 8, 1,
                        0xFFULL)
