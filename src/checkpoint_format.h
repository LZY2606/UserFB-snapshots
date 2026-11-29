/*
** Copyright (c) 2026
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

/*
** Persistent checkpoint wire format and platform independent byte IO.
**
** The format is self describing and independent of host endianness, word
** size and struct layout: every integer is stored as a fixed width little
** endian value, every floating point value is stored as its IEEE-754 bit
** pattern. No pointer, struct padding byte or host long is ever stored.
**
** A checkpoint blob is a single contiguous byte region with this layout
** (all offsets and sizes in bytes):
**
**   offset  size  type    field
**   0       4     u32     magic, SRC_CHECKPOINT_MAGIC ('S','R','C','K')
**   4       4     u32     format version, currently SRC_CHECKPOINT_VERSION
**   8       8     u64     total blob size in bytes (header + all payload)
**   16      4     i32     converter type (SRC_SINC_* enum value)
**   20      4     i32     channel count
**   24      4     i32     mode (0 = SRC_MODE_PROCESS, 1 = SRC_MODE_CALLBACK)
**   28      4     i32     end of input flag (0 or 1)
**   32      8     f64     SRC_STATE.last_ratio
**   40      8     f64     SRC_STATE.last_position (fractional position)
**   48      4     i32     SINC_FILTER.coeff_half_len
**   52      4     i32     SINC_FILTER.index_inc
**   56      4     i32     SINC_FILTER.b_current
**   60      4     i32     SINC_FILTER.b_end
**   64      4     i32     SINC_FILTER.b_real_end (-1 while EOF not announced)
**   68      4     i32     SINC_FILTER.b_len (ring buffer capacity in samples)
**   72      8     f64     SINC_FILTER.src_ratio
**   80      8     f64     SINC_FILTER.input_index
**   88      8     u64     history_start: absolute index of the first
**                         saved FIR window sample (b_current - margin, >= 0)
**   96      8     u64     window_count: saved FIR window float samples,
**                         always equal to b_end - history_start
**   104     8     u64     saved_frame_count: callback leftover frames
**   112     ...   f32[]   window_count FIR window samples at their absolute
**                         buffer indices [history_start, b_end)
**   ...     ...   f32[]   saved_frame_count * channels leftover samples
**
** The FIR window contains every sample the filter can still read: the data
** not yet consumed (from b_current up to b_end) plus the band limited
** history the filter keeps before b_current. Already consumed audio older
** than the window is not stored. The window is a plain contiguous range, so
** no modular ring arithmetic is needed and the original indices are
** preserved. saved_frame_count is zero for process mode blobs. Readers
** reject truncated blobs and any contradictory field rather than repairing
** them.
*/

#ifndef CHECKPOINT_FORMAT_H
#define CHECKPOINT_FORMAT_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "samplerate.h"

#define	SRC_CHECKPOINT_MAGIC		0x4B435253u	/* 'S','R','C','K' */
#define	SRC_CHECKPOINT_VERSION		1u

#define	SRC_CHECKPOINT_HEADER_SIZE	112u

/* Bounded sequential reader over an untrusted byte blob. */
typedef struct
{
	const uint8_t	*current ;
	const uint8_t	*end ;
} ckpt_reader ;

static inline void
ckpt_reader_init (ckpt_reader *r, const void *buffer, size_t bytes)
{
	r->current = (const uint8_t *) buffer ;
	r->end = r->current + bytes ;
} /* ckpt_reader_init */

static inline int
ckpt_reader_take (ckpt_reader *r, void *dst, size_t bytes)
{
	if ((size_t) (r->end - r->current) < bytes)
		return 0 ;
	memcpy (dst, r->current, bytes) ;
	r->current += bytes ;
	return 1 ;
} /* ckpt_reader_take */

static inline uint8_t *
ckpt_put_u32 (uint8_t *p, uint32_t v)
{
	p [0] = (uint8_t) (v) ;
	p [1] = (uint8_t) (v >> 8) ;
	p [2] = (uint8_t) (v >> 16) ;
	p [3] = (uint8_t) (v >> 24) ;
	return p + 4 ;
} /* ckpt_put_u32 */

static inline uint8_t *
ckpt_put_u64 (uint8_t *p, uint64_t v)
{
	for (int k = 0 ; k < 8 ; k++)
		p [k] = (uint8_t) (v >> (8 * k)) ;
	return p + 8 ;
} /* ckpt_put_u64 */

static inline int
ckpt_get_u32 (ckpt_reader *r, uint32_t *v)
{
	uint8_t b [4] ;
	if (! ckpt_reader_take (r, b, sizeof (b)))
		return 0 ;
	*v = (uint32_t) b [0] | ((uint32_t) b [1] << 8) |
			((uint32_t) b [2] << 16) | ((uint32_t) b [3] << 24) ;
	return 1 ;
} /* ckpt_get_u32 */

static inline int
ckpt_get_i32 (ckpt_reader *r, int32_t *v)
{
	uint32_t u ;
	if (! ckpt_get_u32 (r, &u))
		return 0 ;
	*v = (int32_t) u ;
	return 1 ;
} /* ckpt_get_i32 */

static inline int
ckpt_get_u64 (ckpt_reader *r, uint64_t *v)
{
	uint8_t b [8] ;
	if (! ckpt_reader_take (r, b, sizeof (b)))
		return 0 ;
	*v = 0 ;
	for (int k = 7 ; k >= 0 ; k--)
		*v = (*v << 8) | b [k] ;
	return 1 ;
} /* ckpt_get_u64 */

static inline int
ckpt_get_i64 (ckpt_reader *r, int64_t *v)
{
	uint64_t u ;
	if (! ckpt_get_u64 (r, &u))
		return 0 ;
	*v = (int64_t) u ;
	return 1 ;
} /* ckpt_get_i64 */

/* IEEE-754 bit pattern casts (memcpy avoids type punning undefined behaviour). */

static inline uint32_t
ckpt_f32_to_bits (float v)
{
	uint32_t u ;
	memcpy (&u, &v, sizeof (u)) ;
	return u ;
} /* ckpt_f32_to_bits */

static inline float
ckpt_f32_from_bits (uint32_t u)
{
	float v ;
	memcpy (&v, &u, sizeof (v)) ;
	return v ;
} /* ckpt_f32_from_bits */

static inline uint64_t
ckpt_f64_to_bits (double v)
{
	uint64_t u ;
	memcpy (&u, &v, sizeof (u)) ;
	return u ;
} /* ckpt_f64_to_bits */

static inline double
ckpt_f64_from_bits (uint64_t u)
{
	double v ;
	memcpy (&v, &u, sizeof (v)) ;
	return v ;
} /* ckpt_f64_from_bits */

static inline uint8_t *
ckpt_put_f32 (uint8_t *p, float v)
{
	return ckpt_put_u32 (p, ckpt_f32_to_bits (v)) ;
} /* ckpt_put_f32 */

static inline uint8_t *
ckpt_put_f64 (uint8_t *p, double v)
{
	return ckpt_put_u64 (p, ckpt_f64_to_bits (v)) ;
} /* ckpt_put_f64 */

static inline int
ckpt_get_f32 (ckpt_reader *r, float *v)
{
	uint32_t u ;
	if (! ckpt_get_u32 (r, &u))
		return 0 ;
	*v = ckpt_f32_from_bits (u) ;
	return 1 ;
} /* ckpt_get_f32 */

static inline int
ckpt_get_f64 (ckpt_reader *r, double *v)
{
	uint64_t u ;
	if (! ckpt_get_u64 (r, &u))
		return 0 ;
	*v = ckpt_f64_from_bits (u) ;
	return 1 ;
} /* ckpt_get_f64 */

#endif /* CHECKPOINT_FORMAT_H */
