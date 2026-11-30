#ifndef _mov_live_reader_h_
#define _mov_live_reader_h_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * mov_live_reader_t - fragment out-of-order reassembly and watermark release
 *
 * A live reader is created once from a complete ftyp/moov initialization
 * segment (empty media sample tables + mvex/trex).  Media fragments are then
 * fed with mov_live_reader_push(); each push carries exactly one complete moof
 * followed by exactly one mdat, with the first byte of the moof being offset 0
 * for that input.
 *
 * Samples are queued per track ordered by DTS.  A new fragment may replace an
 * already queued, not yet delivered, DTS range, but only if the replacement
 * range completely covers the old samples it overlaps (samples are never
 * split).  Input buffers are borrowed for the duration of the call only; after
 * a successful push the library owns all not-yet-delivered payload and
 * metadata.
 *
 * mov_live_reader_advance() publishes a per-track watermark in that track's
 * native timescale.  Once advanced, no new sample or replacement with a DTS
 * smaller than the watermark is accepted (an exact retransmission of already
 * queued content is still accepted).  mov_live_reader_pull() delivers only
 * samples whose DTS is strictly earlier than every track's watermark, in
 * global DTS order across tracks (earlier DTS first, then ascending track ID,
 * compared with exact rational arithmetic in the per-track timescales).
 */

typedef struct mov_live_reader_t mov_live_reader_t;

typedef struct mov_live_sample_t
{
	uint32_t track;		/* track ID (from tkhd/tfhd) */
	uint32_t timescale;	/* media timescale of the track */
	uint64_t dts;		/* decode timestamp, native track ticks */
	int64_t pts;		/* presentation timestamp, native track ticks (signed) */
	uint32_t duration;	/* sample duration, native track ticks */
	int flags;		/* MOV_AV_FLAG_xxx, e.g. MOV_AV_FLAG_KEYFREAME */
	const void* data;	/* borrowed payload, valid only during the callback */
	size_t bytes;		/* payload size in bytes */
} mov_live_sample_t;

typedef struct mov_live_watermark_t
{
	uint32_t track;		/* track ID */
	uint64_t dts;		/* position in the track's native timescale */
} mov_live_watermark_t;

/*
 * Callback invoked by mov_live_reader_pull().
 * Return 0 to consume the sample, or a negative value to reject it.  A
 * negative return is propagated unchanged from pull(); the sample is not
 * consumed and a retry observes the same data.
 */
typedef int (*mov_live_reader_onread)(void* opaque, const mov_live_sample_t* sample);

/*
 * Create a live reader.
 * @param[in] init complete initialization segment (ftyp/moov)
 * @param[in] init_bytes size of init
 * @param[in] max_bytes non-zero upper bound on queued payload bytes
 * @param[in] max_samples non-zero upper bound on queued sample count
 * @return reader on success, NULL on error (invalid init, zero limits, ...)
 */
mov_live_reader_t* mov_live_reader_create(const void* init, size_t init_bytes, size_t max_bytes, uint32_t max_samples);

/*
 * Queue one complete moof+mdat fragment.  The payload is copied and owned by
 * the reader after a successful call.
 * @return 0 on success, negative on a rejected fragment (nothing is changed)
 */
int mov_live_reader_push(mov_live_reader_t* reader, const void* fragment, size_t bytes);

/*
 * Advance per-track release watermarks.  Watermarks are monotonic per track.
 * The whole call is atomic: if any entry is invalid (unknown track, duplicate
 * track, decreasing watermark) nothing changes.
 * @return 0 on success, negative otherwise
 */
int mov_live_reader_advance(mov_live_reader_t* reader, const mov_live_watermark_t* marks, size_t count);

/*
 * Deliver all currently releasable samples in global DTS order.
 * @return 0 if nothing was delivered, 1 if at least one sample was delivered,
 *         or the negative value returned by the callback
 */
int mov_live_reader_pull(mov_live_reader_t* reader, mov_live_reader_onread onread, void* opaque);

/*
 * Finish the stream: forbid further push/advance, remove all watermark
 * barriers so pull() drains every queued sample, and release buffered state.
 * Repeated calls succeed.  Does not synthesize silence, extend the previous
 * sample or reset track clocks.
 * @return 0 on success, negative on error
 */
int mov_live_reader_finish(mov_live_reader_t* reader);

void mov_live_reader_destroy(mov_live_reader_t* reader);

#ifdef __cplusplus
}
#endif
#endif /* !_mov_live_reader_h_ */
