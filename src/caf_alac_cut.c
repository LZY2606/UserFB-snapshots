/*
** Copyright (C) 2026 libsndfile contributors
**
** This program is free software; you can redistribute it and/or modify
** it under the terms of the GNU Lesser General Public License as published
** by the Free Software Foundation; either version 2.1 of the License, or
** (at your option) any later version.
**
** This program is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
** Lesser General Public License for more details.
**
** You should have received a copy of the GNU Lesser General Public License
** along with this program; if not, write to the Free Software
** Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA 02111-1307, USA.
*/

/*
** sf_caf_alac_cut() -- packet-level, lossless cut of a seekable CAF/ALAC
** file.
**
** The compressed ALAC packets intersecting [start, start + frames) on the
** input's audible (valid) timeline are copied verbatim into the output.
** PCM is never expanded or re-encoded; the new 'pakt' table describes the
** head/tail trimming inside the first and last retained packet through its
** priming/remainder fields.  Only a fixed-size copy buffer is used for the
** audio body; packet tables and metadata may grow with the file.
*/

#include "sfconfig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <sys/stat.h>

#include "sndfile.h"
#include "ALAC/alac_codec.h"
#include "ALAC/ALACBitUtilities.h"

/*------------------------------------------------------------------------------
*/

#define CAF_CUT_FOURCC(a,b,c,d) \
	(((uint32_t) (a) << 24) | ((uint32_t) (b) << 16) | ((uint32_t) (c) << 8) | (uint32_t) (d))

#define CAF_CUT_MAGIC_CAFF	CAF_CUT_FOURCC ('c', 'a', 'f', 'f')
#define CAF_CUT_CHUNK_DESC	CAF_CUT_FOURCC ('d', 'e', 's', 'c')
#define CAF_CUT_CHUNK_KUKI	CAF_CUT_FOURCC ('k', 'u', 'k', 'i')
#define CAF_CUT_CHUNK_PAKT	CAF_CUT_FOURCC ('p', 'a', 'k', 't')
#define CAF_CUT_CHUNK_DATA	CAF_CUT_FOURCC ('d', 'a', 't', 'a')
#define CAF_CUT_CHUNK_CHAN	CAF_CUT_FOURCC ('c', 'h', 'a', 'n')
#define CAF_CUT_CHUNK_INFO	CAF_CUT_FOURCC ('i', 'n', 'f', 'o')
#define CAF_CUT_CHUNK_FREE	CAF_CUT_FOURCC ('f', 'r', 'e', 'e')
#define CAF_CUT_FMT_ALAC	CAF_CUT_FOURCC ('a', 'l', 'a', 'c')

#define CAF_CUT_MAX_FPP			4096
#define CAF_CUT_MAX_PACKET_BYTES	(1u << 20)	/* matches alac.c byte_buffer cap */
#define CAF_CUT_COPY_BUF_BYTES		(64u * 1024)

enum
{	CAF_CUT_OK = 0 ,
	CAF_CUT_E_ARGS = 1 ,
	CAF_CUT_E_OPEN_INPUT = 2 ,
	CAF_CUT_E_READ = 3 ,
	CAF_CUT_E_NOT_CAF = 4 ,
	CAF_CUT_E_CHUNK = 5 ,
	CAF_CUT_E_FORMAT = 6 ,
	CAF_CUT_E_PAKT = 7 ,
	CAF_CUT_E_RANGE = 8 ,
	CAF_CUT_E_OUTPUT_EXISTS = 9 ,
	CAF_CUT_E_DIR = 10 ,
	CAF_CUT_E_CREATE_OUTPUT = 11 ,
	CAF_CUT_E_WRITE = 12 ,
	CAF_CUT_E_MEMORY = 13 ,
	CAF_CUT_E_ALAC = 14
} ;

typedef struct
{	uint32_t	id ;
	uint64_t	header_off ;	/* file offset of the 12 byte chunk header */
	uint64_t	data_off ;		/* file offset of the chunk data */
	uint64_t	size ;			/* chunk data size in bytes */
} CafChunk ;

typedef struct
{	FILE		*in ;
	long		file_size ;

	CafChunk	*chunks ;
	size_t		chunk_count ;
	size_t		chunk_cap ;

	int			have_desc ;
	int			have_kuki ;
	int			have_pakt ;
	int			have_data ;
	CafChunk	desc_chunk ;
	CafChunk	kuki_chunk ;
	CafChunk	pakt_chunk ;
	CafChunk	data_chunk ;

	/* Parsed desc chunk. */
	double		sample_rate ;
	uint32_t	fmt_flags ;	/* 1 == ALAC16, 3 == ALAC24 */
	uint32_t	pkt_bytes ;	/* desc.mBytesPerPacket, must be 0 */
	uint32_t	fpp ;			/* desc.mFramesPerPacket */
	uint32_t	channels ;

	/* Parsed pakt chunk. */
	int			pakt_standard ;	/* 1: UInt64 packet array, 0: varint dialect */
	uint64_t	npk ;
	int64_t		valid_hdr ;
	uint32_t	priming_hdr ;
	uint32_t	remainder_hdr ;

	uint32_t	*pkt_size ;		/* npk packet byte sizes */
	uint64_t	*byte_off ;		/* npk cumulative byte offsets in data payload */
	uint64_t	*frame_cum ;		/* npk + 1 cumulative decoded frame counts */
	uint32_t	last_frames ;	/* real decoded yield of the last packet */
	uint64_t	total_frames ;	/* frame_cum [npk] */
	int			legacy_writer ;	/* libsndfile writer pakt quirk accepted */

	/* Source audible window expressed on the raw packet-frame timeline. */
	uint64_t	aud_start ;
	uint64_t	aud_len ;

	/* Selected packet range and new output pakt fields. */
	uint64_t	sel0 ;
	uint64_t	sel1 ;
	uint64_t	out_priming ;
	uint64_t	out_valid ;
	uint64_t	out_remainder ;
} CafCut ;

/*------------------------------------------------------------------------------
** Small big-endian helpers.
*/

static uint16_t
cut_be16 (const unsigned char *p)
{	return (uint16_t) (((uint16_t) p [0] << 8) | p [1]) ;
} /* cut_be16 */

static uint32_t
cut_be32 (const unsigned char *p)
{	return ((uint32_t) p [0] << 24) | ((uint32_t) p [1] << 16)
		| ((uint32_t) p [2] << 8) | (uint32_t) p [3] ;
} /* cut_be32 */

static uint64_t
cut_be64 (const unsigned char *p)
{	uint64_t v = 0 ;
	int i ;

	for (i = 0 ; i < 8 ; i++)
		v = (v << 8) | p [i] ;
	return v ;
} /* cut_be64 */

static void
cut_put_be16 (unsigned char *p, uint16_t v)
{	p [0] = (unsigned char) (v >> 8) ;
	p [1] = (unsigned char) v ;
} /* cut_put_be16 */

static void
cut_put_be32 (unsigned char *p, uint32_t v)
{	p [0] = (unsigned char) (v >> 24) ;
	p [1] = (unsigned char) (v >> 16) ;
	p [2] = (unsigned char) (v >> 8) ;
	p [3] = (unsigned char) v ;
} /* cut_put_be32 */

static void
cut_put_be64 (unsigned char *p, uint64_t v)
{	int i ;

	for (i = 7 ; i >= 0 ; i--)
	{	p [i] = (unsigned char) v ;
		v >>= 8 ;
	} ;
} /* cut_put_be64 */

static double
cut_be_double (const unsigned char *p)
{	unsigned char tmp [8] ;
	double d ;
	int i ;

	/* Big-endian IEEE-754 double to host byte order. */
	for (i = 0 ; i < 8 ; i++)
		tmp [i] = p [7 - i] ;
	memcpy (&d, tmp, sizeof (d)) ;
	return d ;
} /* cut_be_double */

static int
cut_read_at (FILE *f, uint64_t off, void *ptr, size_t n)
{	if (fseek (f, (long) off, SEEK_SET) != 0)
		return -1 ;
	if (n == 0)
		return 0 ;
	if (fread (ptr, 1, n, f) != n)
		return -1 ;
	return 0 ;
} /* cut_read_at */

static uint8_t *
cut_read_chunk_alloc (CafCut *cc, const CafChunk *ch)
{	uint8_t *buf ;

	if (ch->size > (uint64_t) (size_t) -1)
		return NULL ;

	buf = malloc ((size_t) ch->size + 1) ;
	if (buf == NULL)
		return NULL ;

	if (cut_read_at (cc->in, ch->data_off, buf, (size_t) ch->size) != 0)
	{	free (buf) ;
		return NULL ;
	} ;

	buf [ch->size] = 0 ;
	return buf ;
} /* cut_read_chunk_alloc */

static int
cut_write_u32 (FILE *out, uint32_t v)
{	unsigned char b [4] ;
	cut_put_be32 (b, v) ;
	return fwrite (b, 1, sizeof (b), out) == sizeof (b) ? 0 : -1 ;
} /* cut_write_u32 */

static int
cut_write_u64 (FILE *out, uint64_t v)
{	unsigned char b [8] ;
	cut_put_be64 (b, v) ;
	return fwrite (b, 1, sizeof (b), out) == sizeof (b) ? 0 : -1 ;
} /* cut_write_u64 */

static int
cut_write_chunk_header (FILE *out, uint32_t id, uint64_t size)
{	unsigned char hdr [12] ;

	cut_put_be32 (hdr, id) ;
	cut_put_be64 (hdr + 4, size) ;
	return fwrite (hdr, 1, sizeof (hdr), out) == sizeof (hdr) ? 0 : -1 ;
} /* cut_write_chunk_header */

/* Copy [off, off + n) from the input to the output using a fixed buffer. */
static int
cut_copy_range (CafCut *cc, uint64_t off, uint64_t n, FILE *out, uint8_t *buf, size_t bufsz)
{	if (fseek (cc->in, (long) off, SEEK_SET) != 0)
		return -1 ;

	while (n > 0)
	{	size_t want = n > (uint64_t) bufsz ? bufsz : (size_t) n ;
		size_t got = fread (buf, 1, want, cc->in) ;

		if (got != want)
			return -1 ;
		if (fwrite (buf, 1, got, out) != got)
			return -1 ;

		n -= got ;
	} ;

	if (ferror (out))
		return -1 ;
	return 0 ;
} /* cut_copy_range */

/* Decode one big-endian 7-bit-group varint (the dialect used by this
** library's CAF/ALAC writer for pakt packet sizes). */
static int
cut_read_varint (const uint8_t *d, size_t len, size_t *pos, uint64_t *value)
{	uint64_t v = 0 ;
	size_t p = *pos ;
	int count = 0 ;

	for (;;)
	{	uint8_t b ;

		if (p >= len || count >= 5)
			return -1 ;
		b = d [p++] ;
		v = (v << 7) | (b & 0x7f) ;
		count++ ;
		if (!(b & 0x80))
			break ;
	} ;

	*pos = p ;
	*value = v ;
	return 0 ;
} /* cut_read_varint */

/*------------------------------------------------------------------------------
** Chunk walk and validation.
*/

static int
cut_chunk_append (CafCut *cc, uint32_t id, uint64_t header_off, uint64_t data_off, uint64_t size)
{	CafChunk *tmp ;

	if (cc->chunk_count >= cc->chunk_cap)
	{	size_t newcap = cc->chunk_cap == 0 ? 16 : cc->chunk_cap * 2 ;

		if (newcap < cc->chunk_cap || newcap > (size_t) -1 / sizeof (CafChunk))
			return CAF_CUT_E_CHUNK ;

		tmp = realloc (cc->chunks, newcap * sizeof (CafChunk)) ;
		if (tmp == NULL)
			return CAF_CUT_E_MEMORY ;
		cc->chunks = tmp ;
		cc->chunk_cap = newcap ;
	} ;

	cc->chunks [cc->chunk_count].id = id ;
	cc->chunks [cc->chunk_count].header_off = header_off ;
	cc->chunks [cc->chunk_count].data_off = data_off ;
	cc->chunks [cc->chunk_count].size = size ;
	cc->chunk_count++ ;

	switch (id)
	{	case CAF_CUT_CHUNK_DESC :
			if (cc->have_desc)
				return CAF_CUT_E_CHUNK ;
			cc->have_desc = 1 ;
			cc->desc_chunk = cc->chunks [cc->chunk_count - 1] ;
			break ;

		case CAF_CUT_CHUNK_KUKI :
			if (cc->have_kuki)
				return CAF_CUT_E_CHUNK ;
			cc->have_kuki = 1 ;
			cc->kuki_chunk = cc->chunks [cc->chunk_count - 1] ;
			break ;

		case CAF_CUT_CHUNK_PAKT :
			if (cc->have_pakt)
				return CAF_CUT_E_CHUNK ;
			cc->have_pakt = 1 ;
			cc->pakt_chunk = cc->chunks [cc->chunk_count - 1] ;
			break ;

		case CAF_CUT_CHUNK_DATA :
			if (cc->have_data)
				return CAF_CUT_E_CHUNK ;
			cc->have_data = 1 ;
			cc->data_chunk = cc->chunks [cc->chunk_count - 1] ;
			break ;

		case CAF_CUT_CHUNK_CHAN :
		case CAF_CUT_CHUNK_INFO :
		case CAF_CUT_CHUNK_FREE :
			break ;

		default :
			/* Any other chunk type is outside the supported set. */
			return CAF_CUT_E_CHUNK ;
	} ;

	return CAF_CUT_OK ;
} /* cut_chunk_append */

static int
cut_parse_desc (CafCut *cc)
{	uint8_t d [32] ;
	uint32_t fmt_id ;

	if (cc->desc_chunk.size < sizeof (d))
		return CAF_CUT_E_FORMAT ;

	if (cut_read_at (cc->in, cc->desc_chunk.data_off, d, sizeof (d)) != 0)
		return CAF_CUT_E_READ ;

	cc->sample_rate = cut_be_double (d + 0) ;
	fmt_id = cut_be32 (d + 8) ;
	cc->fmt_flags = cut_be32 (d + 12) ;
	cc->pkt_bytes = cut_be32 (d + 16) ;
	cc->fpp = cut_be32 (d + 20) ;
	cc->channels = cut_be32 (d + 24) ;

	if (fmt_id != CAF_CUT_FMT_ALAC)
		return CAF_CUT_E_FORMAT ;

	if (cc->fmt_flags != 1 && cc->fmt_flags != 3)
		return CAF_CUT_E_FORMAT ;	/* ALAC16 or ALAC24 only */

	if (cc->pkt_bytes != 0)
		return CAF_CUT_E_FORMAT ;	/* variable packet sizes via pakt */

	if (cc->fpp == 0 || cc->fpp > CAF_CUT_MAX_FPP)
		return CAF_CUT_E_FORMAT ;

	if (cc->channels != 1 && cc->channels != 2)
		return CAF_CUT_E_FORMAT ;

	if (!(cc->sample_rate == cc->sample_rate) || cc->sample_rate <= 0.0
			|| cc->sample_rate > 1.0e12)
		return CAF_CUT_E_FORMAT ;

	return CAF_CUT_OK ;
} /* cut_parse_desc */

/* Parse the pakt header and packet byte-size table. */
static int
cut_parse_pakt_table (CafCut *cc, const uint8_t *pd, size_t pd_len)
{	uint64_t std_bytes ;
	size_t pos ;
	uint64_t i ;

	if (pd_len < 24)
		return CAF_CUT_E_PAKT ;

	cc->npk = cut_be64 (pd + 0) ;
	cc->valid_hdr = (int64_t) cut_be64 (pd + 8) ;
	cc->priming_hdr = cut_be32 (pd + 16) ;
	cc->remainder_hdr = cut_be32 (pd + 20) ;

	if (cc->npk == 0 || cc->valid_hdr < 0)
		return CAF_CUT_E_PAKT ;

	/* The standard CAF layout stores one big-endian UInt64 size per packet. */
	cc->pakt_standard = 0 ;
	if (cc->npk <= (UINT64_MAX - 24) / 8)
	{	std_bytes = 24 + 8 * cc->npk ;
		if ((uint64_t) pd_len == std_bytes)
			cc->pakt_standard = 1 ;
	} ;

	/* Each table encoding needs at least one byte per packet. */
	if ((uint64_t) pd_len < 24 + cc->npk)
		return CAF_CUT_E_PAKT ;

	cc->pkt_size = calloc ((size_t) cc->npk, sizeof (cc->pkt_size [0])) ;
	cc->byte_off = calloc ((size_t) cc->npk, sizeof (cc->byte_off [0])) ;
	if (cc->pkt_size == NULL || cc->byte_off == NULL)
		return CAF_CUT_E_MEMORY ;

	if (cc->pakt_standard)
	{	for (i = 0 ; i < cc->npk ; i++)
		{	uint64_t s = cut_be64 (pd + 24 + (size_t) i * 8) ;

			if (s == 0 || s > CAF_CUT_MAX_PACKET_BYTES || s > UINT32_MAX)
				return CAF_CUT_E_PAKT ;
			cc->pkt_size [i] = (uint32_t) s ;
		} ;
	}
	else
	{	/* Libsndfile writer dialect: big-endian 7-bit varint sizes followed
		** by possible zero padding to a 4 byte chunk length. */
		pos = 24 ;
		for (i = 0 ; i < cc->npk ; i++)
		{	uint64_t s = 0 ;

			if (cut_read_varint (pd, pd_len, &pos, &s) != 0)
				return CAF_CUT_E_PAKT ;
			if (s == 0 || s > CAF_CUT_MAX_PACKET_BYTES || s > UINT32_MAX)
				return CAF_CUT_E_PAKT ;
			cc->pkt_size [i] = (uint32_t) s ;
		} ;

		/* Any trailing bytes are zero padding. */
		while (pos < pd_len)
		{	if (pd [pos++] != 0)
				return CAF_CUT_E_PAKT ;
		} ;
	} ;

	/* Close the byte ranges against the data chunk audio payload
	** (the data chunk starts with a 4 byte edit count). */
	if (cc->data_chunk.size < 4)
		return CAF_CUT_E_CHUNK ;

	cc->byte_off [0] = 0 ;
	for (i = 1 ; i < cc->npk ; i++)
		cc->byte_off [i] = cc->byte_off [i - 1] + cc->pkt_size [i - 1] ;

	{	uint64_t payload = cc->data_chunk.size - 4 ;
		uint64_t sum = cc->byte_off [cc->npk - 1] + cc->pkt_size [cc->npk - 1] ;

		if (sum != payload)
			return CAF_CUT_E_PAKT ;
		if (cc->data_chunk.data_off + cc->data_chunk.size > (uint64_t) cc->file_size)
			return CAF_CUT_E_CHUNK ;
	} ;

	return CAF_CUT_OK ;
} /* cut_parse_pakt_table */

/* Decode just the last packet through the bundled ALAC decoder to learn its
** real frame yield (the last packet is not necessarily a full fpp block). */
static int
cut_probe_last_packet (CafCut *cc, const uint8_t *kuki, size_t kuki_len)
{	ALAC_DECODER *dec = NULL ;
	BitBuffer bb ;
	uint8_t *pkt = NULL ;
	int32_t *samples = NULL ;
	uint32_t out_frames = 0 ;
	int32_t err ;
	int rc = CAF_CUT_E_ALAC ;

	dec = calloc (1, sizeof (ALAC_DECODER)) ;
	if (dec == NULL)
		return CAF_CUT_E_MEMORY ;

	err = alac_decoder_init (dec, (void *) kuki, (uint32_t) kuki_len) ;
	if (err != ALAC_noErr)
		goto out ;

	if (dec->mNumChannels != cc->channels)
		goto out ;

	if ((cc->fmt_flags == 1 && dec->mConfig.bitDepth != 16)
			|| (cc->fmt_flags == 3 && dec->mConfig.bitDepth != 24))
		goto out ;

	pkt = malloc (cc->pkt_size [cc->npk - 1]) ;
	samples = calloc ((size_t) cc->channels * cc->fpp, sizeof (int32_t)) ;
	if (pkt == NULL || samples == NULL)
	{	rc = CAF_CUT_E_MEMORY ;
		goto out ;
	} ;

	{	uint64_t src_off = cc->data_chunk.data_off + 4
				+ cc->byte_off [cc->npk - 1] ;

		if (cut_read_at (cc->in, src_off, pkt, cc->pkt_size [cc->npk - 1]) != 0)
		{	rc = CAF_CUT_E_READ ;
			goto out ;
		} ;
	} ;

	BitBufferInit (&bb, pkt, cc->pkt_size [cc->npk - 1]) ;

	err = alac_decode (dec, &bb, samples, cc->fpp, &out_frames) ;
	if (err != ALAC_noErr || out_frames == 0 || out_frames > cc->fpp)
		goto out ;

	cc->last_frames = out_frames ;
	rc = CAF_CUT_OK ;

out :
	free (samples) ;
	free (pkt) ;
	free (dec) ;
	return rc ;
} /* cut_probe_last_packet */

/* Build the cumulative frame map and decide the source audible window. */
static int
cut_build_frame_map (CafCut *cc)
{	uint64_t i ;
	uint64_t closure ;

	cc->frame_cum = calloc ((size_t) cc->npk + 1, sizeof (cc->frame_cum [0])) ;
	if (cc->frame_cum == NULL)
		return CAF_CUT_E_MEMORY ;

	cc->frame_cum [0] = 0 ;
	for (i = 0 ; i < cc->npk ; i++)
	{	uint64_t yield = (i == cc->npk - 1) ? cc->last_frames : (uint64_t) cc->fpp ;

		if (yield == 0 || cc->frame_cum [i] > UINT64_MAX - yield)
			return CAF_CUT_E_PAKT ;
		cc->frame_cum [i + 1] = cc->frame_cum [i] + yield ;
	} ;
	cc->total_frames = cc->frame_cum [cc->npk] ;

	/* Standard CAF closure: valid + priming + remainder == real production. */
	if ((uint64_t) cc->valid_hdr <= UINT64_MAX - cc->priming_hdr
			&& (uint64_t) cc->valid_hdr + cc->priming_hdr <= UINT64_MAX - cc->remainder_hdr)
	{	closure = (uint64_t) cc->valid_hdr + cc->priming_hdr + cc->remainder_hdr ;
		if (closure == cc->total_frames)
		{	cc->aud_start = cc->priming_hdr ;
			cc->aud_len = (uint64_t) cc->valid_hdr ;
			return CAF_CUT_OK ;
		} ;
	} ;

	/* Compatibility with the pakt dialect written by this library's own
	** CAF/ALAC writer: variable-length packet entries, valid == total
	** frames, priming == 0, and the remainder field holds
	** fpp - real_last_packet_frames (the unfilled tail of the last block). */
	if (!cc->pakt_standard && cc->priming_hdr == 0
			&& (uint64_t) cc->valid_hdr == cc->total_frames
			&& cc->remainder_hdr == (uint32_t) (cc->fpp - cc->last_frames))
	{	cc->legacy_writer = 1 ;
		cc->aud_start = 0 ;
		cc->aud_len = cc->total_frames ;
		return CAF_CUT_OK ;
	} ;

	return CAF_CUT_E_PAKT ;
} /* cut_build_frame_map */

static int
cut_check_output_path (const char *output)
{	struct stat st ;
	char *parent ;
	char *slash ;
	int rc = CAF_CUT_OK ;

	if (stat (output, &st) == 0)
		return CAF_CUT_E_OUTPUT_EXISTS ;
	if (errno != ENOENT)
		return CAF_CUT_E_DIR ;

	parent = strdup (output) ;
	if (parent == NULL)
		return CAF_CUT_E_MEMORY ;

	slash = strrchr (parent, '/') ;
	if (slash != NULL)
	{	if (slash == parent)
			parent [1] = 0 ;	/* "/name" -> "/" */
		else
			*slash = 0 ;		/* "dir/name" -> "dir" */
	} ;

	if (stat (parent, &st) != 0 || !S_ISDIR (st.st_mode))
		rc = CAF_CUT_E_DIR ;

	free (parent) ;
	return rc ;
} /* cut_check_output_path */

/*------------------------------------------------------------------------------
** Public API.
*/

int
sf_caf_alac_cut (const char *input, const char *output, sf_count_t start, sf_count_t frames)
{	CafCut cc ;
	FILE *out = NULL ;
	uint8_t *pakt_data = NULL ;
	uint8_t *kuki_data = NULL ;
	uint8_t *copy_buf = NULL ;
	size_t pakt_len = 0 ;
	size_t kuki_len = 0 ;
	int rc = CAF_CUT_E_READ ;
	int write_started = 0 ;
	uint64_t lo, hi, i, sel_bytes ;

	memset (&cc, 0, sizeof (cc)) ;

	if (input == NULL || output == NULL || start < 0 || frames <= 0)
		return CAF_CUT_E_ARGS ;

	cc.in = fopen (input, "rb") ;
	if (cc.in == NULL)
		return CAF_CUT_E_OPEN_INPUT ;

	if (fseek (cc.in, 0, SEEK_END) != 0)
		goto done ;
	cc.file_size = ftell (cc.in) ;
	if (cc.file_size < 12)
	{	rc = CAF_CUT_E_NOT_CAF ;
		goto done ;
	} ;

	/* CAF file header: 'caff', version 1, flags 0. */
	{	unsigned char fh [8] ;

		if (cut_read_at (cc.in, 0, fh, sizeof (fh)) != 0)
			goto done ;
		if (cut_be32 (fh) != CAF_CUT_MAGIC_CAFF || cut_be16 (fh + 4) != 1)
		{	rc = CAF_CUT_E_NOT_CAF ;
			goto done ;
		} ;
	} ;

		/* Walk the chunk list, validating boundaries and chunk policy. */
	{	uint64_t off = 8 ;

		while (off < (uint64_t) cc.file_size)
		{	unsigned char ch [12] ;
			uint32_t id ;
			uint64_t size, header_off, data_off ;
			int crc ;

			if ((uint64_t) cc.file_size - off < 12)
			{	/* A complete chunk list may be followed by a short run
				** of zero alignment padding (this library's CAF writer
				** appends one zero byte after an odd-length data chunk).
				** Anything else in the trailing bytes is malformed. */
				uint64_t rem = (uint64_t) cc.file_size - off ;
				unsigned char tail [16] ;
				uint64_t t ;

				if (rem > sizeof (tail)
						|| cut_read_at (cc.in, off, tail, (size_t) rem) != 0)
				{	rc = CAF_CUT_E_CHUNK ;
					goto done ;
				} ;
				for (t = 0 ; t < rem ; t++)
					if (tail [t] != 0)
					{	rc = CAF_CUT_E_CHUNK ;
						goto done ;
					} ;
				break ;
			} ;

			header_off = off ;
			if (cut_read_at (cc.in, header_off, ch, sizeof (ch)) != 0)
				goto done ;

			id = cut_be32 (ch) ;
			size = cut_be64 (ch + 4) ;
			data_off = header_off + 12 ;

			if (size > (uint64_t) cc.file_size - data_off)
			{	rc = CAF_CUT_E_CHUNK ;	/* chunk runs past EOF */
				goto done ;
			} ;

			crc = cut_chunk_append (&cc, id, header_off, data_off, size) ;
			if (crc != CAF_CUT_OK)
			{	rc = crc ;
				goto done ;
			} ;

			off = data_off + size ;
		} ;
	} ;

	if (!cc.have_desc || !cc.have_kuki || !cc.have_pakt || !cc.have_data)
	{	rc = CAF_CUT_E_CHUNK ;
		goto done ;
	} ;

	rc = cut_parse_desc (&cc) ;
	if (rc != CAF_CUT_OK)
		goto done ;

	/* Load and parse the pakt table. */
	pakt_data = cut_read_chunk_alloc (&cc, &cc.pakt_chunk) ;
	if (pakt_data == NULL)
	{	rc = CAF_CUT_E_PAKT ;
		goto done ;
	} ;
	pakt_len = (size_t) cc.pakt_chunk.size ;

	rc = cut_parse_pakt_table (&cc, pakt_data, pakt_len) ;
	if (rc != CAF_CUT_OK)
		goto done ;

	/* Load kuki and probe the real last-packet frame yield. */
	kuki_data = cut_read_chunk_alloc (&cc, &cc.kuki_chunk) ;
	if (kuki_data == NULL)
	{	rc = CAF_CUT_E_READ ;
		goto done ;
	} ;
	kuki_len = (size_t) cc.kuki_chunk.size ;

	rc = cut_probe_last_packet (&cc, kuki_data, kuki_len) ;
	if (rc != CAF_CUT_OK)
		goto done ;

	rc = cut_build_frame_map (&cc) ;
	if (rc != CAF_CUT_OK)
		goto done ;

	/* Validate the requested interval on the audible timeline. */
	{	uint64_t s = (uint64_t) start ;
		uint64_t f = (uint64_t) frames ;

		if (s > cc.aud_len || f > cc.aud_len - s)
		{	rc = CAF_CUT_E_RANGE ;
			goto done ;
		} ;

		lo = cc.aud_start + s ;
		hi = lo + f ;
		cc.out_valid = f ;
	} ;

	/* Find the packets intersecting the half-open raw interval [lo, hi). */
	cc.sel0 = cc.npk ;
	cc.sel1 = 0 ;
	for (i = 0 ; i < cc.npk ; i++)
	{	if (cc.frame_cum [i + 1] > lo && cc.sel0 == cc.npk)
			cc.sel0 = i ;
		if (cc.frame_cum [i] < hi)
			cc.sel1 = i ;
	} ;

	if (cc.sel0 >= cc.npk || cc.sel1 < cc.sel0)
	{	rc = CAF_CUT_E_RANGE ;
		goto done ;
	} ;

	cc.out_priming = lo - cc.frame_cum [cc.sel0] ;
	cc.out_remainder = cc.frame_cum [cc.sel1 + 1] - hi ;

	/* The new priming/remainder must live inside the edge packets. */
	if (cc.out_priming >= cc.frame_cum [cc.sel0 + 1] - cc.frame_cum [cc.sel0]
			|| cc.out_remainder >= cc.frame_cum [cc.sel1 + 1] - cc.frame_cum [cc.sel1])
	{	rc = CAF_CUT_E_PAKT ;
		goto done ;
	} ;

	/* All source analysis and all range/format checks are complete.
	** Only now inspect and create the output path. */
	rc = cut_check_output_path (output) ;
	if (rc != CAF_CUT_OK)
		goto done ;

	out = fopen (output, "wb") ;
	if (out == NULL)
	{	rc = CAF_CUT_E_CREATE_OUTPUT ;
		goto done ;
	} ;
	write_started = 1 ;

	copy_buf = malloc (CAF_CUT_COPY_BUF_BYTES) ;
	if (copy_buf == NULL)
	{	rc = CAF_CUT_E_MEMORY ;
		goto write_fail ;
	} ;

	/* New CAF file header. */
	{	unsigned char fh [8] ;

		cut_put_be32 (fh, CAF_CUT_MAGIC_CAFF) ;
		cut_put_be16 (fh + 4, 1) ;	/* CAF version 1 */
		cut_put_be16 (fh + 6, 0) ;	/* flags */
		if (fwrite (fh, 1, sizeof (fh), out) != sizeof (fh))
		{	rc = CAF_CUT_E_WRITE ;
			goto write_fail ;
		} ;
	} ;

	/* Emit the output in canonical CAF chunk order so the result is a
	** well-formed CAF for every reader: desc first, then kuki, then the
	** optional chan/info metadata in their original order, then the new
	** pakt and the cut data. Every preserved chunk is copied byte for
	** byte; free chunks are dropped. */

	/* desc (exactly one, already validated). */
	if (cut_copy_range (&cc, cc.desc_chunk.header_off,
			12 + cc.desc_chunk.size, out, copy_buf, CAF_CUT_COPY_BUF_BYTES) != 0)
	{	rc = CAF_CUT_E_WRITE ;
		goto write_fail ;
	} ;

	/* kuki (exactly one). */
	if (cut_copy_range (&cc, cc.kuki_chunk.header_off,
			12 + cc.kuki_chunk.size, out, copy_buf, CAF_CUT_COPY_BUF_BYTES) != 0)
	{	rc = CAF_CUT_E_WRITE ;
		goto write_fail ;
	} ;

	/* Optional chan/info chunks, preserved in source order. */
	for (i = 0 ; i < cc.chunk_count ; i++)
	{	const CafChunk *ch = &cc.chunks [i] ;

		if (ch->id != CAF_CUT_CHUNK_CHAN && ch->id != CAF_CUT_CHUNK_INFO)
			continue ;

		if (cut_copy_range (&cc, ch->header_off, 12 + ch->size, out,
				copy_buf, CAF_CUT_COPY_BUF_BYTES) != 0)
		{	rc = CAF_CUT_E_WRITE ;
			goto write_fail ;
		} ;
	} ;

	/* New pakt describing the retained packets and the new valid /
	** priming / remainder closure. */
	{	uint64_t m = cc.sel1 - cc.sel0 + 1 ;
		uint64_t payload = 24 + 8 * m ;
		uint64_t k ;

		if (cut_write_chunk_header (out, CAF_CUT_CHUNK_PAKT, payload) != 0
				|| cut_write_u64 (out, m) != 0
				|| cut_write_u64 (out, cc.out_valid) != 0
				|| cut_write_u32 (out, (uint32_t) cc.out_priming) != 0
				|| cut_write_u32 (out, (uint32_t) cc.out_remainder) != 0)
		{	rc = CAF_CUT_E_WRITE ;
			goto write_fail ;
		} ;

		for (k = cc.sel0 ; k <= cc.sel1 ; k++)
			if (cut_write_u64 (out, cc.pkt_size [k]) != 0)
			{	rc = CAF_CUT_E_WRITE ;
				goto write_fail ;
			} ;
	} ;

	/* New data chunk: keep the source 4 byte edit count and copy the
	** retained packet bytes verbatim through the fixed buffer. */
	{	unsigned char edit [4] ;
		uint64_t k ;

		sel_bytes = 0 ;
		for (k = cc.sel0 ; k <= cc.sel1 ; k++)
			sel_bytes += cc.pkt_size [k] ;

		if (cut_read_at (cc.in, cc.data_chunk.data_off, edit, sizeof (edit)) != 0)
		{	rc = CAF_CUT_E_READ ;
			goto write_fail ;
		} ;

		if (cut_write_chunk_header (out, CAF_CUT_CHUNK_DATA, 4 + sel_bytes) != 0
				|| fwrite (edit, 1, sizeof (edit), out) != sizeof (edit))
		{	rc = CAF_CUT_E_WRITE ;
			goto write_fail ;
		} ;

		for (k = cc.sel0 ; k <= cc.sel1 ; k++)
		{	uint64_t src_off = cc.data_chunk.data_off + 4 + cc.byte_off [k] ;

			if (cut_copy_range (&cc, src_off, cc.pkt_size [k], out,
					copy_buf, CAF_CUT_COPY_BUF_BYTES) != 0)
			{	rc = CAF_CUT_E_WRITE ;
				goto write_fail ;
			} ;
		} ;
	} ;

	if (ferror (out) || fclose (out) != 0)
	{	out = NULL ;
		rc = CAF_CUT_E_WRITE ;
		remove (output) ;
		write_started = 0 ;
		goto done ;
	} ;
	out = NULL ;
	rc = CAF_CUT_OK ;
	goto done ;

write_fail :
	if (out != NULL)
		fclose (out) ;
	if (write_started)
		remove (output) ;
	goto done ;

done :
	if (cc.in != NULL)
		fclose (cc.in) ;
	free (copy_buf) ;
	free (kuki_data) ;
	free (pakt_data) ;
	free (cc.pkt_size) ;
	free (cc.byte_off) ;
	free (cc.frame_cum) ;
	free (cc.chunks) ;
	return rc == CAF_CUT_OK ? 0 : (rc > 0 ? rc : CAF_CUT_E_READ) ;
} /* sf_caf_alac_cut */
