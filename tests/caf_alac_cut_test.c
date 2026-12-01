/*
** tests/caf_alac_cut_test.c -- task test suite for sf_caf_alac_cut().
**
** Registered with task_support/driver.c through task_cases[] in the three
** groups "packets", "window" and "invalid". This file has no main(); the
** driver supplies it and links this file against the production
** libsndfile.a built by task_support/run.sh.
**
** The real ALAC content is produced with the in-repository encoder through
** the public sf_open() write path (CAF/ALAC_16 and CAF/ALAC_24, mono and
** stereo, with distinct left/right patterns). The original PCM and the
** independent packet bytes extracted from the generated CAF are kept as
** oracles; cut outputs are checked against them for sound, compressed
** packet bodies and pakt counts.
*/

#include "task_support/check.h"

#include <sndfile.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define CUT_WORK	".task-build/cut-test"

/*------------------------------------------------------------------------------
** Small helpers.
*/

static uint16_t t_be16 (const unsigned char *p)
{	return (uint16_t) ((p [0] << 8) | p [1]) ;
}

static uint32_t t_be32 (const unsigned char *p)
{	return ((uint32_t) p [0] << 24) | ((uint32_t) p [1] << 16)
		| ((uint32_t) p [2] << 8) | (uint32_t) p [3] ;
}

static uint64_t t_be64 (const unsigned char *p)
{	uint64_t v = 0 ;
	int i ;
	for (i = 0 ; i < 8 ; i++)
		v = (v << 8) | p [i] ;
	return v ;
}

static void t_put_be16 (unsigned char *p, uint16_t v)
{	p [0] = (unsigned char) (v >> 8) ; p [1] = (unsigned char) v ;
}

static void t_put_be32 (unsigned char *p, uint32_t v)
{	p [0] = (unsigned char) (v >> 24) ; p [1] = (unsigned char) (v >> 16) ;
	p [2] = (unsigned char) (v >> 8) ; p [3] = (unsigned char) v ;
}

static void t_put_be64 (unsigned char *p, uint64_t v)
{	int i ;
	for (i = 7 ; i >= 0 ; i--)
	{	p [i] = (unsigned char) v ;
		v >>= 8 ;
	}
}

static void work_path (char *buf, size_t n, const char *name)
{	snprintf (buf, n, "%s/%s", CUT_WORK, name) ;
}

static void ensure_workdir (void)
{	mkdir (".task-build", 0755) ;
	mkdir (CUT_WORK, 0755) ;
}

static int path_exists (const char *path)
{	return access (path, F_OK) == 0 ;
}

static int read_whole (const char *path, uint8_t **out, size_t *out_len)
{	FILE *f = fopen (path, "rb");
	long sz ;
	uint8_t *buf ;

	*out = NULL ; *out_len = 0 ;
	if (f == NULL)
		return 1 ;
	if (fseek (f, 0, SEEK_END) != 0 || (sz = ftell (f)) < 0)
	{	fclose (f) ; return 1 ; }
	if (fseek (f, 0, SEEK_SET) != 0)
	{	fclose (f) ; return 1 ; }

	buf = malloc ((size_t) sz + 1) ;
	if (buf == NULL)
	{	fclose (f) ; return 1 ; }

	if (sz > 0 && fread (buf, 1, (size_t) sz, f) != (size_t) sz)
	{	free (buf) ; fclose (f) ; return 1 ; }
	fclose (f) ;
	buf [sz] = 0 ;
	*out = buf ; *out_len = (size_t) sz ;
	return 0 ;
}

static int write_whole (const char *path, const void *data, size_t len)
{	FILE *f = fopen (path, "wb") ;
	if (f == NULL)
		return 1 ;
	if (len > 0 && fwrite (data, 1, len, f) != len)
	{	fclose (f) ; return 1 ; }
	return fclose (f) == 0 ? 0 : 1 ;
}

static int files_identical (const char *a, const char *b)
{	uint8_t *ba = NULL, *bb = NULL ;
	size_t la, lb ;
	int same ;

	if (read_whole (a, &ba, &la) != 0 || read_whole (b, &bb, &lb) != 0)
	{	free (ba) ; free (bb) ; return 0 ; }
	same = (la == lb && memcmp (ba, bb, la) == 0) ;
	free (ba) ; free (bb) ;
	return same ;
}

/*------------------------------------------------------------------------------
** Minimal independent CAF reader used as the test oracle. It understands the
** standard UInt64 pakt array and the libsndfile varint dialect, plus the
** writer's possible trailing zero pad.
*/

/* Find the first chunk with the given fourcc. Returns 0 and the chunk
** header/data offsets and data size on success. */
static int tcaf_find (const uint8_t *buf, size_t len, uint32_t id,
		uint64_t *hdr_off, uint64_t *data_off, uint64_t *size)
{	uint64_t off = 8 ;

	if (len < 8 || t_be32 (buf) != 0x63616666u /* 'caff' */)
		return 1 ;

	while (off + 12 <= len)
	{	uint32_t cid = t_be32 (buf + off) ;
		uint64_t csize = t_be64 (buf + off + 4) ;
		uint64_t dOff = off + 12 ;

		if (csize > (uint64_t) len - dOff)
			return 1 ;

		if (cid == id)
		{	if (hdr_off) *hdr_off = off ;
			if (data_off) *data_off = dOff ;
			if (size) *size = csize ;
			return 0 ;
		}

		off = dOff + csize ;
	}

	return 1 ;
}

static int tcaf_chunk_present (const uint8_t *buf, size_t len, uint32_t id)
{	return tcaf_find (buf, len, id, NULL, NULL, NULL) == 0 ;
}

/* Pointer/range of the raw chunk (12 byte header plus data) for comparison. */
static int tcaf_chunk_range (const uint8_t *buf, size_t len, uint32_t id,
		const uint8_t **raw, size_t *raw_len)
{	uint64_t h, d, s ;

	if (tcaf_find (buf, len, id, &h, &d, &s) != 0)
		return 1 ;
	*raw = buf + h ;
	*raw_len = (size_t) (12 + s) ;
	return 0 ;
}

static int tcaf_varint (const uint8_t *d, size_t len, size_t *pos, uint64_t *value)
{	uint64_t v = 0 ;
	size_t p = *pos ;
	int count = 0 ;

	for (;;)
	{	uint8_t b ;
		if (p >= len || count >= 5)
			return 1 ;
		b = d [p++] ;
		v = (v << 7) | (b & 0x7f) ;
		count++ ;
		if (!(b & 0x80))
			break ;
	}
	*pos = p ; *value = v ;
	return 0 ;
}

/* Parse a pakt chunk payload. Caller frees *sizes. */
static int tcaf_parse_pakt (const uint8_t *buf, size_t len,
		uint64_t *P, int64_t *V, uint32_t *Pr, uint32_t *R,
		uint32_t **sizes, int *standard)
{	uint64_t h, d, psize ;
	const uint8_t *pd ;
	size_t pdlen ;
	uint64_t npk, i ;
	uint32_t *sz ;
	size_t pos ;

	*sizes = NULL ;
	if (tcaf_find (buf, len, 0x70616b74u /* 'pakt' */, &h, &d, &psize) != 0)
		return 1 ;
	if (psize < 24 || d + psize > len)
		return 1 ;

	pd = buf + d ;
	pdlen = (size_t) psize ;

	npk = t_be64 (pd + 0) ;
	*V = (int64_t) t_be64 (pd + 8) ;	*Pr = t_be32 (pd + 16) ;
	*R = t_be32 (pd + 20) ;
	*P = npk ;
	if (npk == 0)
		return 1 ;

	sz = calloc ((size_t) npk, sizeof (uint32_t)) ;
	if (sz == NULL)
		return 1 ;

	*standard = 0 ;
	if (npk <= (UINT64_MAX - 24) / 8 && (uint64_t) pdlen == 24 + 8 * npk)
	{	*standard = 1 ;
		for (i = 0 ; i < npk ; i++)
		{	uint64_t s = t_be64 (pd + 24 + (size_t) i * 8) ;
			if (s == 0 || s > UINT32_MAX)
			{	free (sz) ; return 1 ; }
			sz [i] = (uint32_t) s ;
		}
	}
	else
	{	pos = 24 ;
		for (i = 0 ; i < npk ; i++)
		{	uint64_t s = 0 ;
			if (tcaf_varint (pd, pdlen, &pos, &s) != 0 || s == 0 || s > UINT32_MAX)
			{	free (sz) ; return 1 ; }
			sz [i] = (uint32_t) s ;
		}
		while (pos < pdlen)
			if (pd [pos++] != 0)
			{	free (sz) ; return 1 ; }
	}

	*sizes = sz ;
	return 0 ;
}

/*------------------------------------------------------------------------------
** Fixture: real encoder output plus independent PCM/packet oracles.
*/

typedef struct
{	char	name [48] ;
	char	src [200] ;
	int		frames ;
	int		ch ;
	int		bits ;			/* 16 or 24 */
	int		fpp ;			/* desc frames_per_packet */
	uint64_t	npk ;
	uint32_t	*sizes ;		/* independently parsed packet sizes */
	uint8_t		*pktblob ;		/* independently extracted packet bytes */
	size_t		pktlen ;
	uint8_t		kuki [512] ;
	size_t		kuki_len ;
	uint8_t		desc [32] ;
	int32_t		*ref ;			/* canonical decoder-int reference */
} Fixture ;

static void fixture_free (Fixture *fx)
{	free (fx->sizes) ;
	free (fx->pktblob) ;
	free (fx->ref) ;
	memset (fx, 0, sizeof (*fx)) ;
}

/* Generate <name>_src.caf with the in-repo ALAC encoder and build the
** independent oracles. Returns 0 on success. */
static int fixture_create (Fixture *fx, const char *name, int frames, int ch, int bits)
{	SF_INFO info ;
	SNDFILE *f ;
	int16_t *pcm16 = NULL ;
	int32_t *pcm32 = NULL ;
	uint8_t *filebuf = NULL ;
	size_t filelen = 0 ;
	uint64_t dh, dd, ds ;
	const uint8_t *kraw ;
	size_t klen ;
	uint64_t P ;
	int64_t V ;
	uint32_t Pr, R, *sizes = NULL ;
	int standard ;
	size_t i, k ;

	memset (fx, 0, sizeof (*fx)) ;
	snprintf (fx->name, sizeof (fx->name), "%s", name) ;
	fx->frames = frames ; fx->ch = ch ; fx->bits = bits ; fx->fpp = 4096 ;

	ensure_workdir () ;
	work_path (fx->src, sizeof (fx->src), name) ;
	snprintf (fx->src + strlen (fx->src), sizeof (fx->src) - strlen (fx->src), "_src.caf") ;

	memset (&info, 0, sizeof (info)) ;
	info.samplerate = 48000 ;
	info.channels = ch ;
	info.format = SF_FORMAT_CAF | (bits == 24 ? SF_FORMAT_ALAC_24 : SF_FORMAT_ALAC_16) ;

	f = sf_open (fx->src, SFM_WRITE, &info) ;
	if (f == NULL)
	{	fprintf (stderr, "fixture: sf_open write %s failed: %s\n", fx->src, sf_strerror (NULL)) ;
		return 1 ;
	}

	fx->ref = malloc ((size_t) frames * ch * sizeof (int32_t)) ;
	if (fx->ref == NULL)
	{	sf_close (f) ; return 1 ; }

	if (bits == 16)
	{	pcm16 = malloc ((size_t) frames * ch * sizeof (int16_t)) ;
		if (pcm16 == NULL) { sf_close (f) ; return 1 ; }
		for (i = 0 ; i < (size_t) frames ; i++)
			for (k = 0 ; k < (size_t) ch ; k++)
			{	int32_t s ;
				if (k == 0)
					s = (int32_t) ((int) ((i * 2654435761u) >> 17) % 24001) - 12000 ;
				else
					s = 9000 - (int) ((i * 23 + (size_t) k * 1009) % 18001) ;
				pcm16 [i * ch + k] = (int16_t) s ;
				fx->ref [i * ch + k] = (int32_t) ((uint32_t) s << 16) ;
			}
		/* Write in small blocks to exercise the writer incrementally. */
		for (i = 0 ; i < (size_t) frames ; )
		{	int w = frames - (int) i ;
			if (w > 37) w = 37 ;
			if (sf_writef_short (f, pcm16 + i * ch, w) != w)
			{	fprintf (stderr, "fixture: short write failed\n") ;
				free (pcm16) ; sf_close (f) ; return 1 ;
			}
			i += (size_t) w ;
		}
		free (pcm16) ;
	}
	else
	{	pcm32 = malloc ((size_t) frames * ch * sizeof (int32_t)) ;
		if (pcm32 == NULL) { sf_close (f) ; return 1 ; }
		for (i = 0 ; i < (size_t) frames ; i++)
			for (k = 0 ; k < (size_t) ch ; k++)
			{	int32_t s24 = (int32_t) (((uint64_t) i * 40503u + (uint64_t) k * 1234567u)
						% 16777215u) - 8388608 ;
				pcm32 [i * ch + k] = (int32_t) ((uint32_t) s24 << 8) ;
				fx->ref [i * ch + k] = (int32_t) ((uint32_t) s24 << 8) ;
			}
		for (i = 0 ; i < (size_t) frames ; )
		{	int w = frames - (int) i ;
			if (w > 53) w = 53 ;
			if (sf_writef_int (f, pcm32 + i * ch, w) != w)
			{	fprintf (stderr, "fixture: int write failed\n") ;
				free (pcm32) ; sf_close (f) ; return 1 ;
			}
			i += (size_t) w ;
		}
		free (pcm32) ;
	}

	if (sf_close (f) != 0)
	{	fprintf (stderr, "fixture: close failed\n") ;
		return 1 ;
	}

	/* Independent extraction of desc/kuki/pakt/packet bytes. */
	if (read_whole (fx->src, &filebuf, &filelen) != 0)
		return 1 ;

	if (tcaf_find (filebuf, filelen, 0x64657363u /* 'desc' */, &dh, &dd, &ds) != 0
			|| ds < 32)
	{	fprintf (stderr, "fixture: no desc\n") ; free (filebuf) ; return 1 ; }
	memcpy (fx->desc, filebuf + dd, 32) ;

	if (tcaf_chunk_range (filebuf, filelen, 0x6b756b69u /* 'kuki' */, &kraw, &klen) != 0
			|| klen - 12 > sizeof (fx->kuki))
	{	fprintf (stderr, "fixture: no kuki\n") ; free (filebuf) ; return 1 ; }
	fx->kuki_len = klen - 12 ;
	memcpy (fx->kuki, kraw + 12, fx->kuki_len) ;

	if (tcaf_parse_pakt (filebuf, filelen, &P, &V, &Pr, &R, &sizes, &standard) != 0)
	{	fprintf (stderr, "fixture: bad pakt\n") ; free (filebuf) ; return 1 ; }
	fx->npk = P ;
	fx->sizes = sizes ;

	if (tcaf_find (filebuf, filelen, 0x64617461u /* 'data' */, &dh, &dd, &ds) != 0
			|| ds < 4)
	{	fprintf (stderr, "fixture: no data\n") ; free (filebuf) ; return 1 ; }

	{	size_t payload = (size_t) (ds - 4) ;
		size_t sum = 0 ;
		for (i = 0 ; i < P ; i++) sum += sizes [i] ;
		if (sum != payload)
		{	fprintf (stderr, "fixture: packet sum %zu != data payload %zu\n", sum, payload) ;
			free (filebuf) ; return 1 ;
		}
		fx->pktlen = payload ;
		fx->pktblob = malloc (payload ? payload : 1) ;
		if (fx->pktblob == NULL) { free (filebuf) ; return 1 ; }
		memcpy (fx->pktblob, filebuf + dd + 4, payload) ;
	}

	/* Keep the independent PCM and packet bytes as artifacts too. */
	{	char art [240] ;
		snprintf (art, sizeof (art), "%s_orig.pcm", fx->src) ;
		write_whole (art, fx->ref, (size_t) frames * ch * sizeof (int32_t)) ;
		snprintf (art, sizeof (art), "%s_packets.bin", fx->src) ;
		write_whole (art, fx->pktblob, fx->pktlen) ;
	}

	free (filebuf) ;
	return 0 ;
}

/* Expected decoded frame yield of packet index i under the fixed-fpp rule
** (all but the last packet are full fpp blocks). */
static uint32_t fixture_yield (const Fixture *fx, uint64_t i)
{	if (i < fx->npk - 1)
		return (uint32_t) fx->fpp ;
	return (uint32_t) (fx->frames - (int) ((fx->npk - 1) * (uint64_t) fx->fpp)) ;
}

/*------------------------------------------------------------------------------
** CAF builder for crafted tables/chunks.
*/

typedef struct
{	uint32_t id ;
	const uint8_t *data ;
	size_t len ;
} ChunkSpec ;

static int build_caf (const char *path, const ChunkSpec *chunks, int nchunks)
{	FILE *f = fopen (path, "wb") ;
	unsigned char hdr [8] ;
	int i ;

	if (f == NULL)
		return 1 ;

	t_put_be32 (hdr, 0x63616666u /* 'caff' */) ;
	t_put_be16 (hdr + 4, 1) ;
	t_put_be16 (hdr + 6, 0) ;
	if (fwrite (hdr, 1, 8, f) != 8) { fclose (f) ; return 1 ; }

	for (i = 0 ; i < nchunks ; i++)
	{	unsigned char ch [12] ;
		t_put_be32 (ch, chunks [i].id) ;
		t_put_be64 (ch + 4, (uint64_t) chunks [i].len) ;
		if (fwrite (ch, 1, 12, f) != 12) { fclose (f) ; return 1 ; }
		if (chunks [i].len && fwrite (chunks [i].data, 1, chunks [i].len, f)
				!= chunks [i].len)
		{	fclose (f) ; return 1 ; }
	}

	return fclose (f) == 0 ? 0 : 1 ;
}

static void make_desc (uint8_t d [32], double srate, uint32_t flags, uint32_t pkt_bytes,
		uint32_t fpp, uint32_t ch, uint32_t bits)
{	unsigned char sb [8] ;
	double be ;
	int i ;

	memset (d, 0, 32) ;
	be = srate ;
	/* host double -> big endian */
	for (i = 0 ; i < 8 ; i++)
		sb [i] = ((const unsigned char *) &be) [7 - i] ;
	memcpy (d + 0, sb, 8) ;
	t_put_be32 (d + 8, 0x616c6163u /* 'alac' */) ;
	t_put_be32 (d + 12, flags) ;
	t_put_be32 (d + 16, pkt_bytes) ;
	t_put_be32 (d + 20, fpp) ;
	t_put_be32 (d + 24, ch) ;
	t_put_be32 (d + 28, bits) ;
}

/* Build a pakt chunk payload (24 byte header + entries). Returns length. */
static size_t build_pakt (uint8_t *out, size_t cap, int standard, uint64_t P,
		int64_t V, uint32_t Pr, uint32_t R, const uint32_t *sizes)
{	size_t pos = 24 ;
	uint64_t i ;

	if (cap < 24)
		return 0 ;
	t_put_be64 (out + 0, P) ;
	t_put_be64 (out + 8, (uint64_t) V) ;
	t_put_be32 (out + 16, Pr) ;
	t_put_be32 (out + 20, R) ;

	for (i = 0 ; i < P ; i++)
	{	if (standard)
		{	if (pos + 8 > cap) return 0 ;
			t_put_be64 (out + pos, sizes [i]) ;
			pos += 8 ;
		}
		else
		{	uint32_t v = sizes [i] ;
			if (v < 0x80)
			{	if (pos + 1 > cap) return 0 ;
				out [pos++] = (uint8_t) v ;
			}
			else if (v < 0x4000)
			{	if (pos + 2 > cap) return 0 ;
				out [pos++] = (uint8_t) ((v >> 7) | 0x80) ;
				out [pos++] = (uint8_t) (v & 0x7f) ;
			}
			else
			{	if (pos + 3 > cap) return 0 ;
				out [pos++] = (uint8_t) ((v >> 14) | 0x80) ;
				out [pos++] = (uint8_t) (((v >> 7) & 0x7f) | 0x80) ;
				out [pos++] = (uint8_t) (v & 0x7f) ;
			}
		}
	}
	return pos ;
}

/* Build a data chunk payload: 4 byte edit count (0) followed by packets. */
static uint8_t *make_data_payload (const uint8_t *blob, size_t bloblen, size_t *out_len)
{	uint8_t *p = malloc (4 + bloblen) ;
	if (p == NULL)
		return NULL ;
	memset (p, 0, 4) ;
	if (bloblen)
		memcpy (p + 4, blob, bloblen) ;
	*out_len = 4 + bloblen ;
	return p ;
}

/* Assemble a spec-compliant standard-pakt CAF from a fixture with chosen
** window fields and an optional extra chunk list appended before data. */
static int build_standard_caf (const char *path, const Fixture *fx,
		int64_t V, uint32_t Pr, uint32_t R, int varint_entries,
		const ChunkSpec *extra, int nextra)
{	uint8_t pakt [64 + 8 * 4096] ;
	size_t pakt_len ;
	uint8_t *data_payload ;
	size_t data_len ;
	ChunkSpec cs [8] ;
	int n = 0, i ;

	pakt_len = build_pakt (pakt, sizeof (pakt), !varint_entries, fx->npk,
			V, Pr, R, fx->sizes) ;
	if (pakt_len == 0)
		return 1 ;

	data_payload = make_data_payload (fx->pktblob, fx->pktlen, &data_len) ;
	if (data_payload == NULL)
		return 1 ;

	cs [n].id = 0x64657363u ; cs [n].data = fx->desc ; cs [n].len = 32 ; n++ ;
	cs [n].id = 0x6b756b69u ; cs [n].data = fx->kuki ; cs [n].len = fx->kuki_len ; n++ ;
	for (i = 0 ; i < nextra && n < 8 ; i++)
		cs [n++] = extra [i] ;
	cs [n].id = 0x70616b74u ; cs [n].data = pakt ; cs [n].len = pakt_len ; n++ ;
	cs [n].id = 0x64617461u ; cs [n].data = data_payload ; cs [n].len = data_len ; n++ ;

	if (build_caf (path, cs, n) != 0)
	{	free (data_payload) ;
		return 1 ;
	}
	free (data_payload) ;
	return 0 ;
}

/*------------------------------------------------------------------------------
** Output inspection and playback oracles.
*/

typedef struct
{	uint8_t *buf ;
	size_t len ;
	uint64_t P, V, Pr, R ;
	uint32_t *sizes ;
	uint8_t *body ;
	size_t bodylen ;
} OutInfo ;

static void out_free (OutInfo *oi)
{	free (oi->buf) ;
	free (oi->sizes) ;
	free (oi->body) ;
	memset (oi, 0, sizeof (*oi)) ;
}

/* Load and validate an sf_caf_alac_cut() output (standard pakt). */
static int out_load (const char *path, OutInfo *oi)
{	uint64_t h, d, ds ;
	uint64_t P, V ;
	uint32_t Pr, R, *sz = NULL ;
	int standard ;

	memset (oi, 0, sizeof (*oi)) ;
	if (read_whole (path, &oi->buf, &oi->len) != 0)
		return 1 ;

	if (tcaf_parse_pakt (oi->buf, oi->len, &P, (int64_t *) &V, &Pr, &R, &sz, &standard) != 0)
		return 1 ;
	if (!standard)
		return 1 ;

	oi->P = P ; oi->V = V ; oi->Pr = Pr ; oi->R = R ; oi->sizes = sz ;

	if (tcaf_find (oi->buf, oi->len, 0x64617461u, &h, &d, &ds) != 0 || ds < 4)
		return 1 ;

	oi->bodylen = (size_t) (ds - 4) ;
	oi->body = malloc (oi->bodylen ? oi->bodylen : 1) ;
	if (oi->body == NULL)
		return 1 ;
	memcpy (oi->body, oi->buf + d + 4, oi->bodylen) ;

	{	size_t sum = 0, i ;
		for (i = 0 ; i < P ; i++) sum += sz [i] ;
		if (sum != oi->bodylen)
			return 1 ;
	}
	return 0 ;
}

/* Compare every decoded int sample against the canonical reference slice. */
static int verify_int_slice (const char *path, sf_count_t V, const int32_t *ref,
		int ch, sf_count_t ref0)
{	SF_INFO info ;
	SNDFILE *f ;
	int32_t *got ;
	sf_count_t n, i ;

	memset (&info, 0, sizeof (info)) ;
	f = sf_open (path, SFM_READ, &info) ;
	TASK_CHECK (f != NULL) ;
	TASK_CHECK (info.frames == V) ;
	TASK_CHECK (info.channels == ch) ;

	got = malloc ((size_t) V * ch * sizeof (int32_t)) ;
	TASK_CHECK (got != NULL) ;
	n = sf_readf_int (f, got, V) ;
	TASK_CHECK (n == V) ;

	for (i = 0 ; i < V * ch ; i++)
		TASK_CHECK (got [i] == ref [(ref0) * ch + i]) ;

	sf_close (f) ;
	free (got) ;
	return 0 ;
}

/* Check all four read type conversions against the canonical reference. */
static int verify_all_read_types (const char *path, sf_count_t V, const int32_t *ref,
		int ch, sf_count_t ref0)
{	SF_INFO info ;
	SNDFILE *f ;
	int32_t *ig ;
	short *sg ;
	float *fg ;
	double *dg ;
	sf_count_t i ;

	memset (&info, 0, sizeof (info)) ;
	f = sf_open (path, SFM_READ, &info) ;
	TASK_CHECK (f != NULL) ;
	TASK_CHECK (info.frames == V) ;
	TASK_CHECK (info.channels == ch) ;

	/* Extra margin: the end-of-file over-read below asks for V + 32
	** frames and the public wrapper zero-fills the tail. */
	ig = malloc ((size_t) (V + 64) * ch * sizeof (int32_t)) ;
	sg = malloc ((size_t) (V + 64) * ch * sizeof (short)) ;
	fg = malloc ((size_t) (V + 64) * ch * sizeof (float)) ;
	dg = malloc ((size_t) (V + 64) * ch * sizeof (double)) ;
	TASK_CHECK (ig && sg && fg && dg) ;

	TASK_CHECK (sf_readf_int (f, ig, V) == V) ;
	for (i = 0 ; i < V * ch ; i++)
		TASK_CHECK (ig [i] == ref [ref0 * ch + i]) ;

	TASK_CHECK (sf_seek (f, 0, SEEK_SET) == 0) ;
	TASK_CHECK (sf_readf_short (f, sg, V) == V) ;
	for (i = 0 ; i < V * ch ; i++)
	{	short expected = (short) (ref [ref0 * ch + i] >> 16) ;
		TASK_CHECK (sg [i] == expected) ;
	}

	TASK_CHECK (sf_seek (f, 0, SEEK_SET) == 0) ;
	TASK_CHECK (sf_readf_float (f, fg, V) == V) ;
	for (i = 0 ; i < V * ch ; i++)
	{	float expected = (float) ref [ref0 * ch + i] / 2147483648.0f ;
		TASK_CHECK (fabsf (fg [i] - expected) <= 2e-7f) ;
	}

	TASK_CHECK (sf_seek (f, 0, SEEK_SET) == 0) ;
	TASK_CHECK (sf_readf_double (f, dg, V) == V) ;
	for (i = 0 ; i < V * ch ; i++)
	{	double expected = (double) ref [ref0 * ch + i] / 2147483648.0 ;
		TASK_CHECK (fabs (dg [i] - expected) <= 1e-9) ;
	}

	/* Reading past the valid end returns exactly V frames. */
	TASK_CHECK (sf_seek (f, 0, SEEK_SET) == 0) ;
	TASK_CHECK (sf_readf_int (f, ig, V + 32) == V) ;

	sf_close (f) ;
	free (ig) ; free (sg) ; free (fg) ; free (dg) ;
	return 0 ;
}

/* Seek along the valid axis and read samples at each position. Repeated
** twice to exercise repeated positioning. */
static int verify_seek_matrix (const char *path, int V, const int32_t *ref,
		int ch, int ref0)
{	SF_INFO info ;
	SNDFILE *f ;
	int32_t tmp [64] ;
	int round, k ;

	memset (&info, 0, sizeof (info)) ;
	f = sf_open (path, SFM_READ, &info) ;
	TASK_CHECK (f != NULL) ;
	TASK_CHECK (info.frames == V) ;

	for (round = 0 ; round < 2 ; round++)
	{	int poses [10] ;
		int npos = 0 ;
		poses [npos++] = 0 ;
		poses [npos++] = 1 ;
		poses [npos++] = V > 200 ? 123 : V / 3 ;
		poses [npos++] = V / 2 ;
		poses [npos++] = V - 1 ;
		if (V > 4096)
		{	poses [npos++] = 4095 ;	/* just before a raw fpp boundary */
			poses [npos++] = 4096 ;	/* packet boundary on a Pr=0 output */
			poses [npos++] = 4097 ;
		}
		poses [npos++] = V - 7 > 0 ? V - 7 : 0 ;
		poses [npos++] = 0 ;

		for (k = 0 ; k < npos ; k++)
		{	int pos = poses [k] ;
			int rn = 4 ;
			int want = pos + rn > V ? V - pos : rn ;
			sf_count_t r ;
			sf_count_t got ;
			int j ;

			TASK_CHECK (pos >= 0 && pos <= V) ;
			r = sf_seek (f, pos, SEEK_SET) ;
			TASK_CHECK (r == pos) ;

			got = want > 0 ? sf_readf_int (f, tmp, rn) : 0 ;
			TASK_CHECK (got == want) ;
			for (j = 0 ; j < want * ch ; j++)
				TASK_CHECK (tmp [j] == ref [(ref0 + pos) * ch + j]) ;
		}

		/* SEEK_END relatives. */
		TASK_CHECK (sf_seek (f, 0, SEEK_END) == V) ;
		TASK_CHECK (sf_readf_int (f, tmp, 4) == 0) ;

		TASK_CHECK (sf_seek (f, -1, SEEK_END) == V - 1) ;
		TASK_CHECK (sf_readf_int (f, tmp, 2) == 1) ;
		TASK_CHECK (tmp [0] == ref [(ref0 + V - 1) * ch]) ;
		if (ch == 2)
			TASK_CHECK (tmp [1] == ref [(ref0 + V - 1) * ch + 1]) ;

		if (V >= 8)
		{	TASK_CHECK (sf_seek (f, -7, SEEK_END) == V - 7) ;
			TASK_CHECK (sf_readf_int (f, tmp, 8) == 7) ;
			for (k = 0 ; k < 7 * ch ; k++)
				TASK_CHECK (tmp [k] == ref [(ref0 + V - 7) * ch + k]) ;
		}

		/* SEEK_CUR. */
		TASK_CHECK (sf_seek (f, 10, SEEK_SET) == 10) ;
		TASK_CHECK (sf_seek (f, 5, SEEK_CUR) == 15) ;
		TASK_CHECK (sf_readf_int (f, tmp, 2) == 2) ;
		for (k = 0 ; k < 2 * ch ; k++)
			TASK_CHECK (tmp [k] == ref [(ref0 + 15) * ch + k]) ;
	}

	sf_close (f) ;
	return 0 ;
}

/* Virtual IO playback over an in-memory copy of the output file. */
typedef struct
{	sf_count_t length ;
	sf_count_t offset ;
	unsigned char *data ;
} MemVio ;

static sf_count_t vio_len (void *ud) { return ((MemVio *) ud)->length ; }
static sf_count_t vio_seek (sf_count_t off, int whence, void *ud)
{	MemVio *v = (MemVio *) ud ;
	switch (whence)
	{	case SEEK_SET : v->offset = off ; break ;
		case SEEK_CUR : v->offset += off ; break ;
		case SEEK_END : v->offset = v->length + off ; break ;
		default : break ;
	}
	return v->offset ;
}
static sf_count_t vio_read (void *ptr, sf_count_t count, void *ud)
{	MemVio *v = (MemVio *) ud ;
	if (v->offset + count > v->length)
		count = v->length - v->offset ;
	if (count > 0)
		memcpy (ptr, v->data + v->offset, (size_t) count) ;
	v->offset += count ;
	return count ;
}
static sf_count_t vio_tell (void *ud) { return ((MemVio *) ud)->offset ; }

static int verify_virtual_io (const char *path, int V, const int32_t *ref, int ch, int ref0)
{	uint8_t *buf ;
	size_t len ;
	MemVio vio ;
	SF_VIRTUAL_IO vio_cb = { vio_len, vio_seek, vio_read, NULL, vio_tell } ;
	SF_INFO info ;
	SNDFILE *f ;
	int32_t *got ;
	sf_count_t i ;

	TASK_CHECK (read_whole (path, &buf, &len) == 0) ;
	vio.length = (sf_count_t) len ;
	vio.offset = 0 ;
	vio.data = buf ;

	memset (&info, 0, sizeof (info)) ;
	f = sf_open_virtual (&vio_cb, SFM_READ, &info, &vio) ;
	TASK_CHECK (f != NULL) ;
	TASK_CHECK (info.frames == V) ;
	TASK_CHECK (info.channels == ch) ;

	got = malloc ((size_t) V * ch * sizeof (int32_t)) ;
	TASK_CHECK (got != NULL) ;
	TASK_CHECK (sf_readf_int (f, got, V) == V) ;
	for (i = 0 ; i < V * ch ; i++)
		TASK_CHECK (got [i] == ref [ref0 * ch + i]) ;

	TASK_CHECK (sf_seek (f, 77, SEEK_SET) == 77) ;
	{	int32_t t [8] ;
		TASK_CHECK (sf_readf_int (f, t, 4) == 4) ;
		for (i = 0 ; i < 4 * ch ; i++)
			TASK_CHECK (t [i] == ref [(ref0 + 77) * ch + i]) ;
	}

	sf_close (f) ;
	free (got) ;
	free (buf) ;
	return 0 ;
}

/* Read the whole output in tiny irregular chunks and compare everything. */
static int verify_small_reads (const char *path, int V, const int32_t *ref, int ch, int ref0)
{	SF_INFO info ;
	SNDFILE *f ;
	short *acc_s ;
	int32_t *acc_i ;
	short sbuf [64 * 2] ;
	int32_t ibuf [64 * 2] ;
	static const int sizes [] = { 1, 2, 3, 5, 7, 13, 31, 1, 4, 9 } ;
	int total, si ;
	sf_count_t got ;
	int i ;

	acc_s = malloc ((size_t) V * ch * sizeof (short)) ;
	acc_i = malloc ((size_t) V * ch * sizeof (int32_t)) ;
	TASK_CHECK (acc_s != NULL && acc_i != NULL) ;

	memset (&info, 0, sizeof (info)) ;
	f = sf_open (path, SFM_READ, &info) ;
	TASK_CHECK (f != NULL) ;
	TASK_CHECK (info.frames == V) ;

	total = 0 ; si = 0 ;
	while (total < V)
	{	int want = sizes [si % (int) (sizeof (sizes) / sizeof (sizes [0]))] ;
		if (want > V - total) want = V - total ;
		got = sf_readf_short (f, sbuf, want) ;
		TASK_CHECK (got == want) ;
		memcpy (acc_s + (size_t) total * ch, sbuf, (size_t) got * ch * sizeof (short)) ;
		total += (int) got ;
		si++ ;
		if (got == 0) break ;
	}
	TASK_CHECK (total == V) ;
	for (i = 0 ; i < V * ch ; i++)
		TASK_CHECK (acc_s [i] == (short) (ref [ref0 * ch + i] >> 16)) ;
	sf_close (f) ;

	/* Same idea with sf_readf_int. */
	memset (&info, 0, sizeof (info)) ;
	f = sf_open (path, SFM_READ, &info) ;
	TASK_CHECK (f != NULL) ;
	total = 0 ; si = 0 ;
	while (total < V)
	{	int want = sizes [(si + 3) % (int) (sizeof (sizes) / sizeof (sizes [0]))] ;
		if (want > V - total) want = V - total ;
		got = sf_readf_int (f, ibuf, want) ;
		TASK_CHECK (got == want) ;
		memcpy (acc_i + (size_t) total * ch, ibuf, (size_t) got * ch * sizeof (int32_t)) ;
		total += (int) got ;
		si++ ;
		if (got == 0) break ;
	}
	TASK_CHECK (total == V) ;
	for (i = 0 ; i < V * ch ; i++)
		TASK_CHECK (acc_i [i] == ref [ref0 * ch + i]) ;
	sf_close (f) ;

	free (acc_s) ; free (acc_i) ;
	return 0 ;
}

/* Run one cut and check the output table + retained packet body identity. */
static int check_cut_packets (const Fixture *fx, const char *outname,
		sf_count_t start, sf_count_t frames,
		uint64_t expect_m, uint64_t expect_V, uint32_t expect_Pr, uint32_t expect_R,
		uint64_t sel0, uint64_t sel1, const char *tag)
{	char out [200] ;
	OutInfo oi ;
	uint8_t *expected_body ;
	size_t expected_len = 0 ;
	uint64_t k ;
	int rc ;

	work_path (out, sizeof (out), outname) ;
	remove (out) ;

	rc = sf_caf_alac_cut (fx->src, out, start, frames) ;
	if (rc != 0)
	{	fprintf (stderr, "[%s] sf_caf_alac_cut failed rc=%d\n", tag, rc) ;
		TASK_CHECK (rc == 0) ;
		return 1 ;
	}

	TASK_CHECK (out_load (out, &oi) == 0) ;
	TASK_CHECK (oi.P == expect_m) ;
	TASK_CHECK ((uint64_t) oi.V == expect_V) ;
	TASK_CHECK (oi.Pr == expect_Pr) ;
	TASK_CHECK (oi.R == expect_R) ;

	/* Closure against the real yields of the retained source packets. */
	{	uint64_t sum_yield = 0 ;
		for (k = sel0 ; k <= sel1 ; k++)
			sum_yield += fixture_yield (fx, k) ;
		TASK_CHECK ((uint64_t) oi.Pr + oi.V + oi.R == sum_yield) ;
		TASK_CHECK (oi.Pr < fixture_yield (fx, sel0)) ;
		TASK_CHECK (oi.R < fixture_yield (fx, sel1)) ;
	}

	/* Compressed body must be the exact concatenation of the retained
	** source packets, bytes untouched. */
	for (k = sel0 ; k <= sel1 ; k++)
		expected_len += fx->sizes [k] ;
	expected_body = malloc (expected_len ? expected_len : 1) ;
	TASK_CHECK (expected_body != NULL) ;
	{	size_t off = 0, src_off = 0 ;
		for (k = 0 ; k < fx->npk ; k++)
		{	if (k >= sel0 && k <= sel1)
			{	memcpy (expected_body + off, fx->pktblob + src_off, fx->sizes [k]) ;
				off += fx->sizes [k] ;
			}
			src_off += fx->sizes [k] ;
		}
		TASK_CHECK (off == expected_len) ;
	}
	TASK_CHECK (oi.bodylen == expected_len) ;
	TASK_CHECK (memcmp (oi.body, expected_body, expected_len) == 0) ;
	free (expected_body) ;

	out_free (&oi) ;
	return 0 ;
}

/*------------------------------------------------------------------------------
** packets group
*/

static int case_packet_internal_edges (void)
{	Fixture fx ;
	char stdsrc [200] ;
	ChunkSpec extra [1] ;
	uint8_t info_payload [32] ;

	ensure_workdir () ;
	TASK_CHECK (fixture_create (&fx, "pk_edges", 12000, 2, 16) == 0) ;

	/* Rebuild a fully compliant standard-pakt source (V=T, Pr=R=0) from
	** the encoder's real packets. */
	work_path (stdsrc, sizeof (stdsrc), "pk_edges_std.caf") ;
	remove (stdsrc) ;

	memset (info_payload, 0, sizeof (info_payload)) ;
	/* info chunk payload: count u32 = 1, then "title\0cut-edge\0" */
	t_put_be32 (info_payload, 1) ;
	memcpy (info_payload + 4, "title\0", 6) ;
	memcpy (info_payload + 10, "cut-edge", 9) ;
	extra [0].id = 0x696e666fu ; extra [0].data = info_payload ; extra [0].len = 19 ;

	TASK_CHECK (build_standard_caf (stdsrc, &fx, 12000, 0, 0, 0, extra, 1) == 0) ;

	/* Redirect the fixture path at the rebuilt standard source for the
	** packet-edge matrix. */
	snprintf (fx.src, sizeof (fx.src), "%s", stdsrc) ;

	/* [10,110): entirely inside packet 0. */
	TASK_CHECK (check_cut_packets (&fx, "pk_edge_a.caf", 10, 100,
			1, 100, 10, 4096 - 110, 0, 0, "in-pkt0") == 0) ;
	TASK_CHECK (verify_int_slice (CUT_WORK "/pk_edge_a.caf", 100, fx.ref, 2, 10) == 0) ;

	/* [4090,4110): crosses the packet0/packet1 boundary. */
	TASK_CHECK (check_cut_packets (&fx, "pk_edge_b.caf", 4090, 20,
			2, 20, 4090, 8192 - 4110, 0, 1, "pkt-boundary") == 0) ;
	TASK_CHECK (verify_all_read_types (CUT_WORK "/pk_edge_b.caf", 20, fx.ref, 2, 4090) == 0) ;

	/* [8192,12000): exactly the real short last packet (3808 frames). */
	TASK_CHECK (check_cut_packets (&fx, "pk_edge_c.caf", 8192, 3808,
			1, 3808, 0, 0, 2, 2, "short-last") == 0) ;
	TASK_CHECK (verify_all_read_types (CUT_WORK "/pk_edge_c.caf", 3808, fx.ref, 2, 8192) == 0) ;

	/* [8190,8290): crosses full packet1 into the short tail packet2. */
	TASK_CHECK (check_cut_packets (&fx, "pk_edge_d.caf", 8190, 100,
			2, 100, 4094, 12000 - 8290, 1, 2, "into-tail") == 0) ;
	TASK_CHECK (verify_int_slice (CUT_WORK "/pk_edge_d.caf", 100, fx.ref, 2, 8190) == 0) ;

	fixture_free (&fx) ;
	return 0 ;
}

static int case_packets_four_outputs (void)
{	static const struct { int bits, ch ; const char *tag ; } variants [] =
	{	{ 16, 2, "alac16_st" },
		{ 16, 1, "alac16_mo" },
		{ 24, 2, "alac24_st" },
		{ 24, 1, "alac24_mo" } } ;
	int v ;

	for (v = 0 ; v < 4 ; v++)
	{	Fixture fx ;
		char out [200] ;
		char outname [128] ;
		OutInfo oi ;
		uint8_t *filebuf ; size_t filelen ;
		uint32_t expected_fmt ;

		ensure_workdir () ;
		TASK_CHECK (fixture_create (&fx, variants [v].tag, 10000,
				variants [v].ch, variants [v].bits) == 0) ;

		snprintf (outname, sizeof (outname), "%s_cut.caf", variants [v].tag) ;
		work_path (out, sizeof (out), outname) ;
		remove (out) ;
		TASK_CHECK (sf_caf_alac_cut (fx.src, out, 1234, 5000) == 0) ;

		TASK_CHECK (out_load (out, &oi) == 0) ;
		/* [1234,6234) intersects packets 0 and 1 (both full 4096). */
		TASK_CHECK (oi.P == 2) ;
		TASK_CHECK (oi.V == 5000) ;
		TASK_CHECK (oi.Pr == 1234) ;
		TASK_CHECK (oi.R == 8192 - 6234) ;
		TASK_CHECK (oi.Pr + oi.V + oi.R == 8192) ;

		/* Compressed body equals source packets 0 and 1 bytes. */
		TASK_CHECK (oi.bodylen == fx.sizes [0] + fx.sizes [1]) ;
		TASK_CHECK (memcmp (oi.body, fx.pktblob, fx.sizes [0] + fx.sizes [1]) == 0) ;
		out_free (&oi) ;

		/* Container/codec/channel counts through the public reader. */
		{	SF_INFO info ;
			SNDFILE *f ;
			memset (&info, 0, sizeof (info)) ;
			f = sf_open (out, SFM_READ, &info) ;
			TASK_CHECK (f != NULL) ;
			expected_fmt = SF_FORMAT_CAF | (variants [v].bits == 24
					? SF_FORMAT_ALAC_24 : SF_FORMAT_ALAC_16) ;
			TASK_CHECK (info.format == (int) expected_fmt) ;
			TASK_CHECK (info.channels == variants [v].ch) ;
			TASK_CHECK (info.samplerate == 48000) ;
			TASK_CHECK (info.frames == 5000) ;
			sf_close (f) ;
		}

		/* Sound through all four read types against the independent PCM. */
		TASK_CHECK (verify_all_read_types (out, 5000, fx.ref, variants [v].ch, 1234) == 0) ;

		/* The output file must itself be a CAF with the expected chunks. */
		TASK_CHECK (read_whole (out, &filebuf, &filelen) == 0) ;
		TASK_CHECK (tcaf_chunk_present (filebuf, filelen, 0x64657363u)) ;
		TASK_CHECK (tcaf_chunk_present (filebuf, filelen, 0x6b756b69u)) ;
		TASK_CHECK (tcaf_chunk_present (filebuf, filelen, 0x70616b74u)) ;
		TASK_CHECK (tcaf_chunk_present (filebuf, filelen, 0x64617461u)) ;
		free (filebuf) ;

		fixture_free (&fx) ;
	}
	return 0 ;
}

static int case_packets_preserve_chunks (void)
{	Fixture fx ;
	char src [200], out [200] ;
	uint8_t chan_payload [20] ;
	uint8_t info_payload [40] ;
	uint8_t free_payload [64] ;
	ChunkSpec cs [8] ;
	uint8_t *srcbuf, *outbuf ; size_t srclen, outlen ;
	const uint8_t *raw ; size_t rawlen ;
	int n = 0 ;

	ensure_workdir () ;
	TASK_CHECK (fixture_create (&fx, "pk_meta", 8192, 2, 16) == 0) ;

	work_path (src, sizeof (src), "pk_meta_src.caf") ;
	remove (src) ;

	/* chan chunk: 12 byte layout header + 8 bytes of descriptor padding. */
	memset (chan_payload, 0, sizeof (chan_payload)) ;
	t_put_be32 (chan_payload + 0, 0x63686e00u) ;	/* arbitrary layout tag */
	t_put_be32 (chan_payload + 4, 0) ;				/* channel bitmap */
	t_put_be32 (chan_payload + 8, 0) ;				/* descriptor count */
	memset (chan_payload + 12, 0x5a, 8) ;

	/* info chunk: count=1, key/value strings. */
	memset (info_payload, 0, sizeof (info_payload)) ;
	t_put_be32 (info_payload, 1) ;
	memcpy (info_payload + 4, "artist\0", 7) ;
	memcpy (info_payload + 11, "cut-test\0", 9) ;

	memset (free_payload, 0xAB, sizeof (free_payload)) ;

	/* Build order: info, free, desc, kuki, chan, pakt, data. */
	cs [n].id = 0x696e666fu ; cs [n].data = info_payload ; cs [n].len = 20 ; n++ ;
	cs [n].id = 0x66726565u ; cs [n].data = free_payload ; cs [n].len = sizeof (free_payload) ; n++ ;
	cs [n].id = 0x64657363u ; cs [n].data = fx.desc ; cs [n].len = 32 ; n++ ;
	cs [n].id = 0x6b756b69u ; cs [n].data = fx.kuki ; cs [n].len = fx.kuki_len ; n++ ;
	cs [n].id = 0x6368616eu ; cs [n].data = chan_payload ; cs [n].len = sizeof (chan_payload) ; n++ ;
	{	uint8_t pakt [256] ;
		uint8_t *dpayload ; size_t dlen ;
		size_t pl = build_pakt (pakt, sizeof (pakt), 1, fx.npk, 8192, 0, 0, fx.sizes) ;
		TASK_CHECK (pl > 0) ;
		dpayload = make_data_payload (fx.pktblob, fx.pktlen, &dlen) ;
		TASK_CHECK (dpayload != NULL) ;
		cs [n].id = 0x70616b74u ; cs [n].data = pakt ; cs [n].len = pl ; n++ ;
		cs [n].id = 0x64617461u ; cs [n].data = dpayload ; cs [n].len = dlen ; n++ ;
		TASK_CHECK (build_caf (src, cs, n) == 0) ;
		free (dpayload) ;
	}

	work_path (out, sizeof (out), "pk_meta_out.caf") ;
	remove (out) ;
	TASK_CHECK (sf_caf_alac_cut (src, out, 100, 2000) == 0) ;

	/* Load both files and compare preserved raw chunks. */
	TASK_CHECK (read_whole (src, &srcbuf, &srclen) == 0) ;
	TASK_CHECK (read_whole (out, &outbuf, &outlen) == 0) ;

	TASK_CHECK (tcaf_chunk_range (outbuf, outlen, 0x64657363u, &raw, &rawlen) == 0) ;
	{	const uint8_t *sraw ; size_t srawlen ;
		TASK_CHECK (tcaf_chunk_range (srcbuf, srclen, 0x64657363u, &sraw, &srawlen) == 0) ;
		TASK_CHECK (rawlen == srawlen && memcmp (raw, sraw, rawlen) == 0) ;
	}
	TASK_CHECK (tcaf_chunk_range (outbuf, outlen, 0x6b756b69u, &raw, &rawlen) == 0) ;
	{	const uint8_t *sraw ; size_t srawlen ;
		TASK_CHECK (tcaf_chunk_range (srcbuf, srclen, 0x6b756b69u, &sraw, &srawlen) == 0) ;
		TASK_CHECK (rawlen == srawlen && memcmp (raw, sraw, rawlen) == 0) ;
	}
	TASK_CHECK (tcaf_chunk_range (outbuf, outlen, 0x6368616eu, &raw, &rawlen) == 0) ;
	{	const uint8_t *sraw ; size_t srawlen ;
		TASK_CHECK (tcaf_chunk_range (srcbuf, srclen, 0x6368616eu, &sraw, &srawlen) == 0) ;
		TASK_CHECK (rawlen == srawlen && memcmp (raw, sraw, rawlen) == 0) ;
	}
	TASK_CHECK (tcaf_chunk_range (outbuf, outlen, 0x696e666fu, &raw, &rawlen) == 0) ;
	{	const uint8_t *sraw ; size_t srawlen ;
		TASK_CHECK (tcaf_chunk_range (srcbuf, srclen, 0x696e666fu, &sraw, &srawlen) == 0) ;
		TASK_CHECK (rawlen == srawlen && memcmp (raw, sraw, rawlen) == 0) ;
	}
	/* free must be dropped. */
	TASK_CHECK (!tcaf_chunk_present (outbuf, outlen, 0x66726565u)) ;
	TASK_CHECK (tcaf_chunk_present (srcbuf, srclen, 0x66726565u)) ;

	free (srcbuf) ; free (outbuf) ;

	/* The cut still sounds right (source window [100,2100)). */
	TASK_CHECK (verify_all_read_types (out, 2000, fx.ref, 2, 100) == 0) ;

	fixture_free (&fx) ;
	return 0 ;
}

/*------------------------------------------------------------------------------
** window group
*/

static int case_window_cross_priming_standard (void)
{	Fixture fx ;
	char src [200] ;

	ensure_workdir () ;
	TASK_CHECK (fixture_create (&fx, "wn_primed", 12000, 2, 16) == 0) ;

	/* Source declares priming spanning the first packet boundary:
	** Pr=5000 (> 4096), V=5000, R=2000; sum = 12000 = real production. */
	work_path (src, sizeof (src), "wn_primed_std.caf") ;
	remove (src) ;
	TASK_CHECK (build_standard_caf (src, &fx, 5000, 5000, 2000, 0, NULL, 0) == 0) ;

	/* check_cut_packets() cuts from fx.src, so point it at the crafted
	** primed source rather than the native encoder file. */
	snprintf (fx.src, sizeof (fx.src), "%s", src) ;

	/* Audible [0,2000) -> raw [5000,7000), inside source packet 1. */
	TASK_CHECK (check_cut_packets (&fx, "wn_primed_a.caf", 0, 2000,
			1, 2000, 904, 1192, 1, 1, "cross-priming-a") == 0) ;
	TASK_CHECK (verify_all_read_types (CUT_WORK "/wn_primed_a.caf",
			2000, fx.ref, 2, 5000) == 0) ;
	TASK_CHECK (verify_seek_matrix (CUT_WORK "/wn_primed_a.caf",
			2000, fx.ref, 2, 5000) == 0) ;

	/* Audible [100,4100) -> raw [5100,9100), packets 1 and 2. */
	TASK_CHECK (check_cut_packets (&fx, "wn_primed_b.caf", 100, 4000,
			2, 4000, 1004, 2900, 1, 2, "cross-priming-b") == 0) ;
	TASK_CHECK (verify_int_slice (CUT_WORK "/wn_primed_b.caf",
			4000, fx.ref, 2, 5100) == 0) ;

	fixture_free (&fx) ;
	return 0 ;
}

static int case_window_cross_priming_varint_patch (void)
{	Fixture fx ;
	char patched [200] ;
	FILE *f ;
	uint8_t *buf ; size_t len ;
	uint64_t pakt_h, pakt_d, pakt_s ;

	ensure_workdir () ;
	TASK_CHECK (fixture_create (&fx, "wn_patch", 12000, 2, 16) == 0) ;

	/* Copy the encoder's native (varint pakt + zero pad) file and patch
	** only the 24 byte pakt header to a closed cross-packet priming table,
	** exactly like task_support/caf_baseline.c does. */
	work_path (patched, sizeof (patched), "wn_patch_patched.caf") ;
	remove (patched) ;
	{	uint8_t *srcbuf ; size_t srclen ;
		TASK_CHECK (read_whole (fx.src, &srcbuf, &srclen) == 0) ;
		TASK_CHECK (write_whole (patched, srcbuf, srclen) == 0) ;
		free (srcbuf) ;
	}

	TASK_CHECK (read_whole (patched, &buf, &len) == 0) ;
	TASK_CHECK (tcaf_find (buf, len, 0x70616b74u, &pakt_h, &pakt_d, &pakt_s) == 0) ;
	free (buf) ;

	f = fopen (patched, "r+b") ;
	TASK_CHECK (f != NULL) ;
	/* pakt data offsets: V@8, Pr@16, R@20. */
	{	unsigned char b [8] ;
		t_put_be64 (b, 5000) ;
		TASK_CHECK (fseek (f, (long) (pakt_d + 8), SEEK_SET) == 0) ;
		TASK_CHECK (fwrite (b, 1, 8, f) == 8) ;
		t_put_be32 (b, 5000) ;
		TASK_CHECK (fseek (f, (long) (pakt_d + 16), SEEK_SET) == 0) ;
		TASK_CHECK (fwrite (b, 1, 4, f) == 4) ;
		t_put_be32 (b, 2000) ;
		TASK_CHECK (fseek (f, (long) (pakt_d + 20), SEEK_SET) == 0) ;
		TASK_CHECK (fwrite (b, 1, 4, f) == 4) ;
	}
	TASK_CHECK (fclose (f) == 0) ;

	/* The patched file's pakt entries are still the repo varint dialect;
	** the cutter must parse the closed header and map the window. */
	{	char out [200] ;
		work_path (out, sizeof (out), "wn_patch_out.caf") ;
		remove (out) ;
		TASK_CHECK (sf_caf_alac_cut (patched, out, 0, 2000) == 0) ;
		TASK_CHECK (verify_all_read_types (out, 2000, fx.ref, 2, 5000) == 0) ;
	}

	fixture_free (&fx) ;
	return 0 ;
}

static int case_window_short_tail (void)
{	Fixture fx ;
	char src [200] ;

	ensure_workdir () ;

	/* Very short single-packet file: 137 frames, one real packet. */
	TASK_CHECK (fixture_create (&fx, "wn_short137", 137, 2, 16) == 0) ;
	TASK_CHECK (fx.npk == 1 && fixture_yield (&fx, 0) == 137) ;
	work_path (src, sizeof (src), "wn_short137_std.caf") ;
	remove (src) ;
	TASK_CHECK (build_standard_caf (src, &fx, 137, 0, 0, 0, NULL, 0) == 0) ;
	snprintf (fx.src, sizeof (fx.src), "%s", src) ;
	TASK_CHECK (check_cut_packets (&fx, "wn_short137_cut.caf", 10, 100,
			1, 100, 10, 27, 0, 0, "short137") == 0) ;
	TASK_CHECK (verify_all_read_types (CUT_WORK "/wn_short137_cut.caf",
			100, fx.ref, 2, 10) == 0) ;
	TASK_CHECK (verify_seek_matrix (CUT_WORK "/wn_short137_cut.caf",
			100, fx.ref, 2, 10) == 0) ;
	fixture_free (&fx) ;

	/* 4097 frames: a full 4096 packet plus a one-frame real tail. */
	TASK_CHECK (fixture_create (&fx, "wn_tail1", 4097, 2, 16) == 0) ;
	TASK_CHECK (fx.npk == 2 && fixture_yield (&fx, 1) == 1) ;
	work_path (src, sizeof (src), "wn_tail1_std.caf") ;
	remove (src) ;
	TASK_CHECK (build_standard_caf (src, &fx, 4097, 0, 0, 0, NULL, 0) == 0) ;
	snprintf (fx.src, sizeof (fx.src), "%s", src) ;
	/* [4090,4097) spans the last 6 frames of packet0 and the single
	** tail frame of packet1. */
	TASK_CHECK (check_cut_packets (&fx, "wn_tail1_cut.caf", 4090, 7,
			2, 7, 4090, 0, 0, 1, "tail-one") == 0) ;
	TASK_CHECK (verify_all_read_types (CUT_WORK "/wn_tail1_cut.caf",
			7, fx.ref, 2, 4090) == 0) ;
	fixture_free (&fx) ;

	/* Cut the last 10 frames of the N=10000 encoder file (short tail
	** packet yields 1808). Use the native varint-pakt file directly. */
	TASK_CHECK (fixture_create (&fx, "wn_tail10k", 10000, 2, 16) == 0) ;
	{	char out [200] ;
		work_path (out, sizeof (out), "wn_tail10k_cut.caf") ;
		remove (out) ;
		TASK_CHECK (sf_caf_alac_cut (fx.src, out, 9990, 10) == 0) ;
		TASK_CHECK (verify_all_read_types (out, 10, fx.ref, 2, 9990) == 0) ;
		{	OutInfo oi ;
			TASK_CHECK (out_load (out, &oi) == 0) ;
			TASK_CHECK (oi.P == 1 && oi.Pr == 1798 && oi.V == 10 && oi.R == 0) ;
			TASK_CHECK (oi.bodylen == fx.sizes [2]) ;
			TASK_CHECK (memcmp (oi.body, fx.pktblob + fx.sizes [0] + fx.sizes [1],
					fx.sizes [2]) == 0) ;
			out_free (&oi) ;
		}
	}
	fixture_free (&fx) ;

	return 0 ;
}

static int case_window_small_reads (void)
{	Fixture fx ;
	char out [200] ;

	ensure_workdir () ;
	TASK_CHECK (fixture_create (&fx, "wn_small", 12000, 2, 16) == 0) ;
	work_path (out, sizeof (out), "wn_small_cut.caf") ;
	remove (out) ;
	TASK_CHECK (sf_caf_alac_cut (fx.src, out, 1000, 5000) == 0) ;
	TASK_CHECK (verify_small_reads (out, 5000, fx.ref, 2, 1000) == 0) ;
	TASK_CHECK (verify_virtual_io (out, 5000, fx.ref, 2, 1000) == 0) ;
	fixture_free (&fx) ;
	return 0 ;
}

static int case_window_virtual_io (void)
{	Fixture fx ;
	char out16 [200], out24 [200] ;

	ensure_workdir () ;

	TASK_CHECK (fixture_create (&fx, "wn_vio16", 9000, 2, 16) == 0) ;
	work_path (out16, sizeof (out16), "wn_vio16_cut.caf") ;
	remove (out16) ;
	TASK_CHECK (sf_caf_alac_cut (fx.src, out16, 333, 4096) == 0) ;
	TASK_CHECK (verify_virtual_io (out16, 4096, fx.ref, 2, 333) == 0) ;
	TASK_CHECK (verify_seek_matrix (out16, 4096, fx.ref, 2, 333) == 0) ;
	fixture_free (&fx) ;

	TASK_CHECK (fixture_create (&fx, "wn_vio24", 7000, 1, 24) == 0) ;
	work_path (out24, sizeof (out24), "wn_vio24_cut.caf") ;
	remove (out24) ;
	TASK_CHECK (sf_caf_alac_cut (fx.src, out24, 77, 2048) == 0) ;
	TASK_CHECK (verify_virtual_io (out24, 2048, fx.ref, 1, 77) == 0) ;
	TASK_CHECK (verify_all_read_types (out24, 2048, fx.ref, 1, 77) == 0) ;
	fixture_free (&fx) ;

	return 0 ;
}

static int case_window_repeated_seek (void)
{	Fixture fx ;
	char src [200], out [200] ;

	ensure_workdir () ;
	TASK_CHECK (fixture_create (&fx, "wn_seek", 12000, 2, 16) == 0) ;

	/* Cut exactly the first two full packets: Pr=0, R=0, V=8192, so the
	** valid axis aligns with packet boundaries at 4096. */
	work_path (src, sizeof (src), "wn_seek_std.caf") ;
	remove (src) ;
	TASK_CHECK (build_standard_caf (src, &fx, 12000, 0, 0, 0, NULL, 0) == 0) ;
	work_path (out, sizeof (out), "wn_seek_cut.caf") ;
	remove (out) ;
	TASK_CHECK (sf_caf_alac_cut (src, out, 0, 8192) == 0) ;

	TASK_CHECK (verify_seek_matrix (out, 8192, fx.ref, 2, 0) == 0) ;

	/* Explicit packet-boundary checks with channel-interleaved samples. */
	{	SF_INFO info ;
		SNDFILE *f ;
		int32_t t [8] ;
		memset (&info, 0, sizeof (info)) ;
		f = sf_open (out, SFM_READ, &info) ;
		TASK_CHECK (f != NULL) ;
		TASK_CHECK (sf_seek (f, 4096, SEEK_SET) == 4096) ;
		TASK_CHECK (sf_readf_int (f, t, 1) == 1) ;
		TASK_CHECK (t [0] == fx.ref [4096 * 2]) ;
		TASK_CHECK (t [1] == fx.ref [4096 * 2 + 1]) ;
		TASK_CHECK (sf_seek (f, 4095, SEEK_SET) == 4095) ;
		TASK_CHECK (sf_readf_int (f, t, 1) == 1) ;
		TASK_CHECK (t [0] == fx.ref [4095 * 2]) ;
		TASK_CHECK (t [1] == fx.ref [4095 * 2 + 1]) ;
		/* Back to zero and re-read the first frame. */
		TASK_CHECK (sf_seek (f, 0, SEEK_SET) == 0) ;
		TASK_CHECK (sf_readf_int (f, t, 1) == 1) ;
		TASK_CHECK (t [0] == fx.ref [0]) ;
		TASK_CHECK (t [1] == fx.ref [1]) ;
		sf_close (f) ;
	}

	fixture_free (&fx) ;
	return 0 ;
}

static int case_window_second_cut (void)
{	Fixture fx ;
	char a [200], b [200], direct [200], d [200] ;

	ensure_workdir () ;
	TASK_CHECK (fixture_create (&fx, "wn_recut", 12000, 2, 16) == 0) ;

	work_path (a, sizeof (a), "wn_recut_a.caf") ;
	remove (a) ;
	TASK_CHECK (sf_caf_alac_cut (fx.src, a, 500, 6000) == 0) ;	/* covers source [500,6500) */

	/* Cut A on its own valid axis [250,1250) -> source [750,1750). */
	work_path (b, sizeof (b), "wn_recut_b.caf") ;
	remove (b) ;
	TASK_CHECK (sf_caf_alac_cut (a, b, 250, 1000) == 0) ;

	/* Direct cut of the original at the same source interval. */
	work_path (direct, sizeof (direct), "wn_recut_direct.caf") ;
	remove (direct) ;
	TASK_CHECK (sf_caf_alac_cut (fx.src, direct, 750, 1000) == 0) ;

	TASK_CHECK (verify_all_read_types (b, 1000, fx.ref, 2, 750) == 0) ;
	TASK_CHECK (verify_all_read_types (direct, 1000, fx.ref, 2, 750) == 0) ;

	/* Same packet surgery -> byte-identical output files. */
	TASK_CHECK (files_identical (b, direct) == 1) ;

	/* Cutting A's whole valid range is idempotent and matches A. */
	work_path (d, sizeof (d), "wn_recut_whole.caf") ;
	remove (d) ;
	TASK_CHECK (sf_caf_alac_cut (a, d, 0, 6000) == 0) ;
	TASK_CHECK (verify_int_slice (d, 6000, fx.ref, 2, 500) == 0) ;
	TASK_CHECK (files_identical (d, a) == 1) ;

	fixture_free (&fx) ;
	return 0 ;
}

/*------------------------------------------------------------------------------
** invalid group
*/

/* Call the cutter and require failure plus no output file left behind. */
static int expect_reject (const char *in, const char *outname)
{	char out [220] ;
	work_path (out, sizeof (out), outname) ;
	remove (out) ;
	TASK_CHECK (sf_caf_alac_cut (in, out, 0, 10) != 0) ;
	TASK_CHECK (!path_exists (out)) ;
	return 0 ;
}

static int case_invalid_arguments (void)
{	char out [200] ;
	ensure_workdir () ;
	work_path (out, sizeof (out), "inv_args_out.caf") ;
	remove (out) ;

	TASK_CHECK (sf_caf_alac_cut (NULL, out, 0, 10) != 0) ;
	TASK_CHECK (sf_caf_alac_cut ("x.caf", NULL, 0, 10) != 0) ;
	TASK_CHECK (sf_caf_alac_cut ("x.caf", out, -1, 10) != 0) ;
	TASK_CHECK (sf_caf_alac_cut ("x.caf", out, 0, 0) != 0) ;
	TASK_CHECK (sf_caf_alac_cut ("x.caf", out, 0, -3) != 0) ;
	TASK_CHECK (!path_exists (out)) ;
	return 0 ;
}

static int case_invalid_paths_and_existing (void)
{	Fixture fx ;
	char junk [200], missingdir [220], dirpath [200] ;
	SF_INFO info ;
	SNDFILE *f ;

	ensure_workdir () ;
	TASK_CHECK (fixture_create (&fx, "inv_paths", 2000, 2, 16) == 0) ;

	/* Missing input. */
	TASK_CHECK (expect_reject ("does-not-exist-input.caf", "inv_noinput.caf") == 0) ;

	/* Output parent directory does not exist. */
	snprintf (missingdir, sizeof (missingdir), "%s/no_such_dir/out.caf", CUT_WORK) ;
	remove (missingdir) ;
	TASK_CHECK (sf_caf_alac_cut (fx.src, missingdir, 0, 10) != 0) ;
	TASK_CHECK (!path_exists (missingdir)) ;

	/* Pre-existing output is refused and left untouched. */
	work_path (junk, sizeof (junk), "inv_existing.caf") ;
	TASK_CHECK (write_whole (junk, "JUNKJUNK", 8) == 0) ;
	TASK_CHECK (sf_caf_alac_cut (fx.src, junk, 0, 10) != 0) ;
	{	uint8_t *b ; size_t l ;
		TASK_CHECK (read_whole (junk, &b, &l) == 0) ;
		TASK_CHECK (l == 8 && memcmp (b, "JUNKJUNK", 8) == 0) ;
		free (b) ;
	}

	/* Output equal to input is refused; input stays readable. */
	TASK_CHECK (sf_caf_alac_cut (fx.src, fx.src, 0, 10) != 0) ;
	memset (&info, 0, sizeof (info)) ;
	f = sf_open (fx.src, SFM_READ, &info) ;
	TASK_CHECK (f != NULL) ;
	TASK_CHECK (info.frames == 2000) ;
	sf_close (f) ;

	/* Output path is an existing directory. */
	work_path (dirpath, sizeof (dirpath), "inv_adir") ;
	mkdir (dirpath, 0755) ;
	TASK_CHECK (sf_caf_alac_cut (fx.src, dirpath, 0, 10) != 0) ;

	fixture_free (&fx) ;
	return 0 ;
}

static int case_invalid_range (void)
{	Fixture fx ;
	char out [200] ;

	ensure_workdir () ;
	TASK_CHECK (fixture_create (&fx, "inv_range", 12000, 2, 16) == 0) ;
	work_path (out, sizeof (out), "inv_range_out.caf") ;

	remove (out) ;
	TASK_CHECK (sf_caf_alac_cut (fx.src, out, 12000, 1) != 0) ;
	TASK_CHECK (!path_exists (out)) ;

	remove (out) ;
	TASK_CHECK (sf_caf_alac_cut (fx.src, out, 11999, 2) != 0) ;
	TASK_CHECK (!path_exists (out)) ;

	remove (out) ;
	TASK_CHECK (sf_caf_alac_cut (fx.src, out, 0, 12001) != 0) ;
	TASK_CHECK (!path_exists (out)) ;

	remove (out) ;
	TASK_CHECK (sf_caf_alac_cut (fx.src, out, SF_COUNT_MAX, 1) != 0) ;
	TASK_CHECK (!path_exists (out)) ;

	/* A valid narrow range on the same file succeeds (sanity). */
	remove (out) ;
	TASK_CHECK (sf_caf_alac_cut (fx.src, out, 100, 50) == 0) ;
	TASK_CHECK (path_exists (out)) ;

	fixture_free (&fx) ;
	return 0 ;
}

static int case_invalid_bad_tables (void)
{	Fixture fx ;
	char base [200] ;
	uint8_t pakt_bad_closure [256], pakt_neg [256], pakt_zero_pk [256] ;
	uint8_t pakt_zero_size [256], pakt_bad_size [256], pakt_short [16] ;
	uint8_t desc_bad_flags [32], desc_bad_ch [32], desc_bad_pktbytes [32] ;
	uint8_t desc_fpp0 [32], desc_fppbig [32] ;
	ChunkSpec cs [8] ;
	uint8_t *dpayload ; size_t dlen ;
	uint8_t *filebuf ; size_t filelen ;

	ensure_workdir () ;
	TASK_CHECK (fixture_create (&fx, "inv_tables", 12000, 2, 16) == 0) ;
	work_path (base, sizeof (base), "inv_tables_base.caf") ;
	remove (base) ;
	TASK_CHECK (build_standard_caf (base, &fx, 12000, 0, 0, 0, NULL, 0) == 0) ;
	dpayload = make_data_payload (fx.pktblob, fx.pktlen, &dlen) ;
	TASK_CHECK (dpayload != NULL) ;

	/* 1. Broken frame closure: V=9999 with Pr=R=0. */
	{	char vp [200] ;
		work_path (vp, sizeof (vp), "inv_closure.caf") ; remove (vp) ;
		size_t pl = build_pakt (pakt_bad_closure, sizeof (pakt_bad_closure), 1,
				fx.npk, 9999, 0, 0, fx.sizes) ;
		cs [0].id = 0x64657363u ; cs [0].data = fx.desc ; cs [0].len = 32 ;
		cs [1].id = 0x6b756b69u ; cs [1].data = fx.kuki ; cs [1].len = fx.kuki_len ;
		cs [2].id = 0x70616b74u ; cs [2].data = pakt_bad_closure ; cs [2].len = pl ;
		cs [3].id = 0x64617461u ; cs [3].data = dpayload ; cs [3].len = dlen ;
		TASK_CHECK (build_caf (vp, cs, 4) == 0) ;
		TASK_CHECK (expect_reject (vp, "inv_out_closure.caf") == 0) ;
	}

	/* 2. Negative NumberValidFrames. */
	{	char vp [200] ; work_path (vp, sizeof (vp), "inv_negvalid.caf") ; remove (vp) ;
		size_t pl = build_pakt (pakt_neg, sizeof (pakt_neg), 1,
				fx.npk, (int64_t) 0xFFFFFFFFFFFFFFFFULL, 0, 0, fx.sizes) ;
		cs [0].id = 0x64657363u ; cs [0].data = fx.desc ; cs [0].len = 32 ;
		cs [1].id = 0x6b756b69u ; cs [1].data = fx.kuki ; cs [1].len = fx.kuki_len ;
		cs [2].id = 0x70616b74u ; cs [2].data = pakt_neg ; cs [2].len = pl ;
		cs [3].id = 0x64617461u ; cs [3].data = dpayload ; cs [3].len = dlen ;
		TASK_CHECK (build_caf (vp, cs, 4) == 0) ;
		TASK_CHECK (expect_reject (vp, "inv_out_neg.caf") == 0) ;
	}

	/* 3. Zero packet count. */
	{	char vp [200] ; work_path (vp, sizeof (vp), "inv_zeropk.caf") ; remove (vp) ;
		size_t pl = build_pakt (pakt_zero_pk, sizeof (pakt_zero_pk), 1,
				0, 0, 0, 0, fx.sizes) ;
		t_put_be64 (pakt_zero_pk + 0, 0) ;
		cs [0].id = 0x64657363u ; cs [0].data = fx.desc ; cs [0].len = 32 ;
		cs [1].id = 0x6b756b69u ; cs [1].data = fx.kuki ; cs [1].len = fx.kuki_len ;
		cs [2].id = 0x70616b74u ; cs [2].data = pakt_zero_pk ; cs [2].len = pl ;
		cs [3].id = 0x64617461u ; cs [3].data = dpayload ; cs [3].len = dlen ;
		TASK_CHECK (build_caf (vp, cs, 4) == 0) ;
		TASK_CHECK (expect_reject (vp, "inv_out_zeropk.caf") == 0) ;
	}

	/* 4. Zero-length packet entry. */
	{	char vp [200] ; work_path (vp, sizeof (vp), "inv_zeropkt.caf") ; remove (vp) ;
		uint32_t badsz [4] ;
		memcpy (badsz, fx.sizes, fx.npk * sizeof (uint32_t)) ;
		badsz [0] = 0 ;
		size_t pl = build_pakt (pakt_zero_size, sizeof (pakt_zero_size), 1,
				fx.npk, 12000, 0, 0, badsz) ;
		cs [0].id = 0x64657363u ; cs [0].data = fx.desc ; cs [0].len = 32 ;
		cs [1].id = 0x6b756b69u ; cs [1].data = fx.kuki ; cs [1].len = fx.kuki_len ;
		cs [2].id = 0x70616b74u ; cs [2].data = pakt_zero_size ; cs [2].len = pl ;
		cs [3].id = 0x64617461u ; cs [3].data = dpayload ; cs [3].len = dlen ;
		TASK_CHECK (build_caf (vp, cs, 4) == 0) ;
		TASK_CHECK (expect_reject (vp, "inv_out_zeropkt.caf") == 0) ;
	}

	/* 5. Packet size sum does not close with data. */
	{	char vp [200] ; work_path (vp, sizeof (vp), "inv_badsize.caf") ; remove (vp) ;
		uint32_t badsz [4] ;
		memcpy (badsz, fx.sizes, fx.npk * sizeof (uint32_t)) ;
		badsz [1] += 17 ;
		size_t pl = build_pakt (pakt_bad_size, sizeof (pakt_bad_size), 1,
				fx.npk, 12000, 0, 0, badsz) ;
		cs [0].id = 0x64657363u ; cs [0].data = fx.desc ; cs [0].len = 32 ;
		cs [1].id = 0x6b756b69u ; cs [1].data = fx.kuki ; cs [1].len = fx.kuki_len ;
		cs [2].id = 0x70616b74u ; cs [2].data = pakt_bad_size ; cs [2].len = pl ;
		cs [3].id = 0x64617461u ; cs [3].data = dpayload ; cs [3].len = dlen ;
		TASK_CHECK (build_caf (vp, cs, 4) == 0) ;
		TASK_CHECK (expect_reject (vp, "inv_out_badsize.caf") == 0) ;
	}

	/* 6. Truncated pakt chunk (< 24 bytes payload). */
	{	char vp [200] ; work_path (vp, sizeof (vp), "inv_shortpakt.caf") ; remove (vp) ;
		memset (pakt_short, 0, sizeof (pakt_short)) ;
		t_put_be64 (pakt_short, 3) ;
		cs [0].id = 0x64657363u ; cs [0].data = fx.desc ; cs [0].len = 32 ;
		cs [1].id = 0x6b756b69u ; cs [1].data = fx.kuki ; cs [1].len = fx.kuki_len ;
		cs [2].id = 0x70616b74u ; cs [2].data = pakt_short ; cs [2].len = 8 ;
		cs [3].id = 0x64617461u ; cs [3].data = dpayload ; cs [3].len = dlen ;
		TASK_CHECK (build_caf (vp, cs, 4) == 0) ;
		TASK_CHECK (expect_reject (vp, "inv_out_shortpakt.caf") == 0) ;
	}

	/* 7. Duplicate pakt chunk. */
	{	char vp [200] ; work_path (vp, sizeof (vp), "inv_duppakt.caf") ; remove (vp) ;
		size_t pl = build_pakt (pakt_bad_closure, sizeof (pakt_bad_closure), 1,
				fx.npk, 12000, 0, 0, fx.sizes) ;
		cs [0].id = 0x64657363u ; cs [0].data = fx.desc ; cs [0].len = 32 ;
		cs [1].id = 0x6b756b69u ; cs [1].data = fx.kuki ; cs [1].len = fx.kuki_len ;
		cs [2].id = 0x70616b74u ; cs [2].data = pakt_bad_closure ; cs [2].len = pl ;
		cs [3].id = 0x70616b74u ; cs [3].data = pakt_bad_closure ; cs [3].len = pl ;
		cs [4].id = 0x64617461u ; cs [4].data = dpayload ; cs [4].len = dlen ;
		TASK_CHECK (build_caf (vp, cs, 5) == 0) ;
		TASK_CHECK (expect_reject (vp, "inv_out_duppakt.caf") == 0) ;
	}

	/* 8. Duplicate desc chunk. */
	{	char vp [200] ; work_path (vp, sizeof (vp), "inv_dupdesc.caf") ; remove (vp) ;
		size_t pl = build_pakt (pakt_bad_closure, sizeof (pakt_bad_closure), 1,
				fx.npk, 12000, 0, 0, fx.sizes) ;
		cs [0].id = 0x64657363u ; cs [0].data = fx.desc ; cs [0].len = 32 ;
		cs [1].id = 0x64657363u ; cs [1].data = fx.desc ; cs [1].len = 32 ;
		cs [2].id = 0x6b756b69u ; cs [2].data = fx.kuki ; cs [2].len = fx.kuki_len ;
		cs [3].id = 0x70616b74u ; cs [3].data = pakt_bad_closure ; cs [3].len = pl ;
		cs [4].id = 0x64617461u ; cs [4].data = dpayload ; cs [4].len = dlen ;
		TASK_CHECK (build_caf (vp, cs, 5) == 0) ;
		TASK_CHECK (expect_reject (vp, "inv_out_dupdesc.caf") == 0) ;
	}

	/* 9. Missing pakt / missing data / missing desc. */
	{	char vp [200] ; work_path (vp, sizeof (vp), "inv_nopakt.caf") ; remove (vp) ;
		cs [0].id = 0x64657363u ; cs [0].data = fx.desc ; cs [0].len = 32 ;
		cs [1].id = 0x6b756b69u ; cs [1].data = fx.kuki ; cs [1].len = fx.kuki_len ;
		cs [2].id = 0x64617461u ; cs [2].data = dpayload ; cs [2].len = dlen ;
		TASK_CHECK (build_caf (vp, cs, 3) == 0) ;
		TASK_CHECK (expect_reject (vp, "inv_out_nopakt.caf") == 0) ;
	}
	{	char vp [200] ; work_path (vp, sizeof (vp), "inv_nodata.caf") ; remove (vp) ;
		size_t pl = build_pakt (pakt_bad_closure, sizeof (pakt_bad_closure), 1,
				fx.npk, 12000, 0, 0, fx.sizes) ;
		cs [0].id = 0x64657363u ; cs [0].data = fx.desc ; cs [0].len = 32 ;
		cs [1].id = 0x6b756b69u ; cs [1].data = fx.kuki ; cs [1].len = fx.kuki_len ;
		cs [2].id = 0x70616b74u ; cs [2].data = pakt_bad_closure ; cs [2].len = pl ;
		TASK_CHECK (build_caf (vp, cs, 3) == 0) ;
		TASK_CHECK (expect_reject (vp, "inv_out_nodata.caf") == 0) ;
	}
	{	char vp [200] ; work_path (vp, sizeof (vp), "inv_nodesc.caf") ; remove (vp) ;
		size_t pl = build_pakt (pakt_bad_closure, sizeof (pakt_bad_closure), 1,
				fx.npk, 12000, 0, 0, fx.sizes) ;
		cs [0].id = 0x6b756b69u ; cs [0].data = fx.kuki ; cs [0].len = fx.kuki_len ;
		cs [1].id = 0x70616b74u ; cs [1].data = pakt_bad_closure ; cs [1].len = pl ;
		cs [2].id = 0x64617461u ; cs [2].data = dpayload ; cs [2].len = dlen ;
		TASK_CHECK (build_caf (vp, cs, 3) == 0) ;
		TASK_CHECK (expect_reject (vp, "inv_out_nodesc.caf") == 0) ;
	}

	/* 10. Unknown chunk type. */
	{	char vp [200] ; work_path (vp, sizeof (vp), "inv_unknown.caf") ; remove (vp) ;
		uint8_t junk [16] ; memset (junk, 0x77, sizeof (junk)) ;
		size_t pl = build_pakt (pakt_bad_closure, sizeof (pakt_bad_closure), 1,
				fx.npk, 12000, 0, 0, fx.sizes) ;
		cs [0].id = 0x64657363u ; cs [0].data = fx.desc ; cs [0].len = 32 ;
		cs [1].id = 0x58585858u /* 'XXXX' */ ; cs [1].data = junk ; cs [1].len = 16 ;
		cs [2].id = 0x6b756b69u ; cs [2].data = fx.kuki ; cs [2].len = fx.kuki_len ;
		cs [3].id = 0x70616b74u ; cs [3].data = pakt_bad_closure ; cs [3].len = pl ;
		cs [4].id = 0x64617461u ; cs [4].data = dpayload ; cs [4].len = dlen ;
		TASK_CHECK (build_caf (vp, cs, 5) == 0) ;
		TASK_CHECK (expect_reject (vp, "inv_out_unknown.caf") == 0) ;
	}

	/* 11. Truncated file. */
	{	char vp [200] ; work_path (vp, sizeof (vp), "inv_trunc.caf") ; remove (vp) ;
		TASK_CHECK (read_whole (base, &filebuf, &filelen) == 0) ;
		TASK_CHECK (write_whole (vp, filebuf, filelen / 2) == 0) ;
		free (filebuf) ;
		TASK_CHECK (expect_reject (vp, "inv_out_trunc.caf") == 0) ;
	}

	/* 12. Bad magic. */
	{	char vp [200] ; work_path (vp, sizeof (vp), "inv_magic.caf") ; remove (vp) ;
		TASK_CHECK (read_whole (base, &filebuf, &filelen) == 0) ;
		memcpy (filebuf, "XXXX", 4) ;
		TASK_CHECK (write_whole (vp, filebuf, filelen) == 0) ;
		free (filebuf) ;
		TASK_CHECK (expect_reject (vp, "inv_out_magic.caf") == 0) ;
	}

	/* 13. Unsupported desc values via byte mutation of a valid ALAC file. */
	memcpy (desc_bad_flags, fx.desc, 32) ; t_put_be32 (desc_bad_flags + 12, 2) ; /* ALAC20 */
	memcpy (desc_bad_ch, fx.desc, 32) ; t_put_be32 (desc_bad_ch + 24, 3) ;
	memcpy (desc_bad_pktbytes, fx.desc, 32) ; t_put_be32 (desc_bad_pktbytes + 16, 2) ;
	memcpy (desc_fpp0, fx.desc, 32) ; t_put_be32 (desc_fpp0 + 20, 0) ;
	memcpy (desc_fppbig, fx.desc, 32) ; t_put_be32 (desc_fppbig + 20, 5000) ;
	{	const struct { const char *nm ; uint8_t *d ; } descs [] =
		{	{ "inv_flags2", desc_bad_flags },
			{ "inv_ch3", desc_bad_ch },
			{ "inv_pktbytes", desc_bad_pktbytes },
			{ "inv_fpp0", desc_fpp0 },
			{ "inv_fppbig", desc_fppbig } } ;
		int di ;
		for (di = 0 ; di < 5 ; di++)
		{	char vp [200] ;
			char oname [128] ;
			work_path (vp, sizeof (vp), descs [di].nm) ; remove (vp) ;
			snprintf (oname, sizeof (oname), "%s_out.caf", descs [di].nm) ;
			size_t pl = build_pakt (pakt_bad_closure, sizeof (pakt_bad_closure), 1,
					fx.npk, 12000, 0, 0, fx.sizes) ;
			cs [0].id = 0x64657363u ; cs [0].data = descs [di].d ; cs [0].len = 32 ;
			cs [1].id = 0x6b756b69u ; cs [1].data = fx.kuki ; cs [1].len = fx.kuki_len ;
			cs [2].id = 0x70616b74u ; cs [2].data = pakt_bad_closure ; cs [2].len = pl ;
			cs [3].id = 0x64617461u ; cs [3].data = dpayload ; cs [3].len = dlen ;
			TASK_CHECK (build_caf (vp, cs, 4) == 0) ;
			TASK_CHECK (expect_reject (vp, oname) == 0) ;
		}
	}

	/* 14. A real encoder-produced CAF/PCM16 file is outside the supported
	** ALAC set and must be rejected. */
	{	SF_INFO info ; SNDFILE *sff ; short pcm [2000] ;
		char pcmpath [200] ;
		int i ;
		work_path (pcmpath, sizeof (pcmpath), "inv_pcm16.caf") ;
		remove (pcmpath) ;
		memset (&info, 0, sizeof (info)) ;
		info.samplerate = 48000 ; info.channels = 2 ;
		info.format = SF_FORMAT_CAF | SF_FORMAT_PCM_16 ;
		sff = sf_open (pcmpath, SFM_WRITE, &info) ;
		TASK_CHECK (sff != NULL) ;
		for (i = 0 ; i < 1000 * 2 ; i++) pcm [i] = (short) (i * 7 - 500) ;
		TASK_CHECK (sf_writef_short (sff, pcm, 1000) == 1000) ;
		TASK_CHECK (sf_close (sff) == 0) ;
		TASK_CHECK (expect_reject (pcmpath, "inv_out_pcm16.caf") == 0) ;
	}

	free (dpayload) ;
	fixture_free (&fx) ;
	return 0 ;
}

/*------------------------------------------------------------------------------
** Registered cases (driver.c supplies main()).
*/

const struct task_case task_cases [] =
{	{ "packets", "packet_internal_edges", case_packet_internal_edges },
	{ "packets", "four_output_formats", case_packets_four_outputs },
	{ "packets", "preserve_desc_kuki_chan_info", case_packets_preserve_chunks },

	{ "window", "cross_packet_source_priming_standard", case_window_cross_priming_standard },
	{ "window", "cross_packet_source_priming_varint_patch", case_window_cross_priming_varint_patch },
	{ "window", "real_short_tail", case_window_short_tail },
	{ "window", "consecutive_small_reads", case_window_small_reads },
	{ "window", "virtual_io_playback", case_window_virtual_io },
	{ "window", "repeated_seeking", case_window_repeated_seek },
	{ "window", "second_cut_matches_direct", case_window_second_cut },

	{ "invalid", "bad_arguments", case_invalid_arguments },
	{ "invalid", "paths_and_existing_output", case_invalid_paths_and_existing },
	{ "invalid", "range_overflow_and_bounds", case_invalid_range },
	{ "invalid", "bad_tables_and_formats_no_output", case_invalid_bad_tables }
} ;

const size_t task_case_count = sizeof (task_cases) / sizeof (task_cases [0]) ;
