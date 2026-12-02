// DVD-Video MPEG-2 Program Stream private_stream_1 AC-3 framing
//
// DVD hides AC-3 audio inside private_stream_1(0xbd) PES packets:
//   substream_id(1) number_of_frame_headers(1) first_access_unit_pointer(2) ac-3 bytes...
// first_access_unit_pointer counts from the byte right after itself(one-based)
// to the first AC-3 syncframe starting inside this PES; a pure continuation
// PES carries 0/0. This module splits the shared private stream back into
// per-substream AC-3 syncframes(bsid 8 only, no E-AC-3) and recovers their
// presentation timestamps.

#include "mpeg-dvd-ac3.h"
#include "mpeg-types.h"
#include <stdlib.h>
#include <string.h>

#define DVD_AC3_SUBSTREAM_BASE	0x80
#define DVD_AC3_TRACKS			8
#define DVD_AC3_PRIVATE_HEADER	4	// substream_id + frame_headers + first_access_unit_pointer
#define DVD_AC3_STREAM_BASE		0xbd00

#define AC3_HEADER_SIZE			6	// syncword + crc1 + fscod/frmsizecod + bsid
#define AC3_FRAME_MAX			3840	// 640kbps @ 32kHz, in bytes
#define AC3_SAMPLES_PER_FRAME	1536
#define AC3_CLOCK				90000

#define PTS33_MASK				0x1FFFFFFFFULL

// AC-3 frame size in 16-bit words, [frmsizecod][fscod] (ATSC A/52 table 5.18)
static const uint16_t s_ac3_frame_size[38][3] = {
	{ 64, 69, 96 }, { 64, 70, 96 }, { 80, 87, 120 }, { 80, 88, 120 },
	{ 96, 104, 144 }, { 96, 105, 144 }, { 112, 121, 168 }, { 112, 122, 168 },
	{ 128, 139, 192 }, { 128, 140, 192 }, { 160, 174, 240 }, { 160, 175, 240 },
	{ 192, 208, 288 }, { 192, 209, 288 }, { 224, 243, 336 }, { 224, 244, 336 },
	{ 256, 278, 384 }, { 256, 279, 384 }, { 320, 348, 480 }, { 320, 349, 480 },
	{ 384, 417, 576 }, { 384, 418, 576 }, { 448, 487, 672 }, { 448, 488, 672 },
	{ 512, 557, 768 }, { 512, 558, 768 }, { 640, 696, 960 }, { 640, 697, 960 },
	{ 768, 835, 1152 }, { 768, 836, 1152 }, { 896, 975, 1344 }, { 896, 976, 1344 },
	{ 1024, 1114, 1536 }, { 1024, 1115, 1536 }, { 1152, 1253, 1728 }, { 1152, 1254, 1728 },
	{ 1280, 1393, 1920 }, { 1280, 1394, 1920 },
};

static const uint32_t s_ac3_sample_rate[3] = { 48000, 44100, 32000 };

struct dvd_ac3_track_t
{
	uint8_t* data;		// frame assembly buffer
	size_t capacity;
	size_t have;		// bytes held of the incomplete frame(0-none)
	size_t need;		// expected frame bytes(0-frame header incomplete)

	int anchored;		// time anchor valid
	uint64_t anchor;	// 33-bit pts anchor
	uint64_t index;		// frames since anchor(anchor frame is 0)
	uint32_t rate;		// anchor sample rate

	int64_t frame_pts;	// pts of the frame under assembly
	int64_t pending_pts;// pts carried by the PES that started the frame
};

struct dvd_ac3_t
{
	ps_demuxer_onpacket onpacket;
	void* param;
	struct dvd_ac3_track_t tracks[DVD_AC3_TRACKS];
};

/// Parse AC-3 syncframe header(bsid 8 only)
/// @return 0-ok, <0-invalid syncword/bsid, reserved sample rate or illegal frame size
static int ac3_syncframe_header(const uint8_t* p, size_t* bytes, uint32_t* rate)
{
	unsigned int fscod, frmsizecod;

	if (0x0b != p[0] || 0x77 != p[1])
		return -1; // syncword
	if (8 != (p[5] >> 3))
		return -1; // bsid: AC-3 only, E-AC-3(bsid 16) is out of scope

	fscod = p[4] >> 6;
	if (fscod > 2)
		return -1; // reserved sample rate

	frmsizecod = p[4] & 0x3f;
	if (frmsizecod >= sizeof(s_ac3_frame_size) / sizeof(s_ac3_frame_size[0]))
		return -1; // illegal frame size

	*bytes = 2 * (size_t)s_ac3_frame_size[frmsizecod][fscod];
	*rate = s_ac3_sample_rate[fscod];
	return 0;
}

/// The frame header is complete: lock the frame size and resolve the frame clock
static int dvd_ac3_track_header(struct dvd_ac3_track_t* track, const uint8_t* p)
{
	uint32_t rate;

	if (0 != ac3_syncframe_header(p, &track->need, &rate))
		return -1;

	if (PTS_NO_VALUE != track->pending_pts)
	{
		// new anchor on the frame pointed by first_access_unit_pointer
		track->anchor = (uint64_t)track->pending_pts & PTS33_MASK;
		track->index = 0;
		track->rate = rate;
		track->anchored = 1;
	}
	else if (track->anchored && track->rate != rate)
	{
		return -1; // sample rate changed without a new anchor
	}

	if (track->anchored)
	{
		// advance from the anchor: floor(n*1536*90000/rate), wrap at 2^33
		track->frame_pts = (int64_t)((track->anchor
			+ (uint64_t)track->index * (AC3_SAMPLES_PER_FRAME * AC3_CLOCK) / track->rate) & PTS33_MASK);
		track->index += 1;
	}
	else
	{
		track->frame_pts = PTS_NO_VALUE;
	}

	return 0;
}

static int dvd_ac3_track_append(struct dvd_ac3_track_t* track, const uint8_t* p, size_t n)
{
	uint8_t* ptr;

	if (track->need > 0 && track->have + n > track->need)
		return -1; // continuation runs past the frame end
	if (track->have + n > AC3_FRAME_MAX)
		return -1;

	if (track->have + n > track->capacity)
	{
		ptr = (uint8_t*)realloc(track->data, track->have + n + 256);
		if (!ptr)
			return -1;
		track->data = ptr;
		track->capacity = track->have + n + 256;
	}

	memcpy(track->data + track->have, p, n);
	track->have += n;

	if (0 == track->need && track->have >= AC3_HEADER_SIZE)
	{
		if (0 != dvd_ac3_track_header(track, track->data))
			return -1;
		if (track->have > track->need)
			return -1; // frame should have ended inside the continuation
	}

	return 0;
}

static int dvd_ac3_track_deliver(struct dvd_ac3_t* dvd, unsigned int substream, struct dvd_ac3_track_t* track)
{
	int r;
	r = dvd->onpacket(dvd->param, DVD_AC3_STREAM_BASE | (int)substream, PSI_STREAM_AUDIO_AC3,
		0, track->frame_pts, track->frame_pts, track->data, track->need);
	track->have = 0;
	track->need = 0;
	return r;
}

struct dvd_ac3_t* dvd_ac3_create(ps_demuxer_onpacket onpacket, void* param)
{
	struct dvd_ac3_t* dvd;
	dvd = (struct dvd_ac3_t*)calloc(1, sizeof(struct dvd_ac3_t));
	if (!dvd)
		return NULL;

	dvd->onpacket = onpacket;
	dvd->param = param;
	return dvd;
}

void dvd_ac3_destroy(struct dvd_ac3_t* dvd)
{
	size_t i;
	if (!dvd)
		return;

	for (i = 0; i < DVD_AC3_TRACKS; i++)
	{
		if (dvd->tracks[i].data)
			free(dvd->tracks[i].data);
	}
	free(dvd);
}

struct pes_t* dvd_ac3_pes_slot(struct psm_t* psm)
{
	struct pes_t* pes;
	if (psm->stream_count >= sizeof(psm->streams) / sizeof(psm->streams[0]))
		return NULL;

	pes = &psm->streams[psm->stream_count++];
	pes->pid = PES_SID_PRIVATE_1;
	pes->codecid = PSI_STREAM_AUDIO_AC3;
	return pes;
}

int dvd_ac3_pes(struct dvd_ac3_t* dvd, int64_t pts, const uint8_t* data, size_t bytes)
{
	struct dvd_ac3_track_t* track;
	const uint8_t* payload;
	size_t plen, pos, cont, n;
	unsigned int substream, frame_headers, count;
	uint16_t pointer;

	if (bytes < 1)
		return -1; // illegal private header

	substream = data[0];
	if (substream < DVD_AC3_SUBSTREAM_BASE || substream >= DVD_AC3_SUBSTREAM_BASE + DVD_AC3_TRACKS)
		return 0; // not an AC-3 substream: skip the whole PES

	if (bytes < DVD_AC3_PRIVATE_HEADER)
		return -1; // illegal private header

	frame_headers = data[1];
	pointer = (uint16_t)(((uint16_t)data[2] << 8) | data[3]);
	if ((0 == pointer) != (0 == frame_headers))
		return -1; // a pure continuation PES carries 0/0

	payload = data + DVD_AC3_PRIVATE_HEADER;
	plen = bytes - DVD_AC3_PRIVATE_HEADER;
	if (pointer > 0 && (size_t)pointer - 1 >= plen)
		return -1; // pointer outside this PES

	track = &dvd->tracks[substream - DVD_AC3_SUBSTREAM_BASE];

	// 1. continuation of the previous frame(bytes before first_access_unit_pointer)
	cont = pointer > 0 ? (size_t)pointer - 1 : plen;
	if (cont > 0 && track->have > 0)
	{
		if (0 != dvd_ac3_track_append(track, payload, cont))
			return -1;
		if (track->need > 0 && track->have == track->need)
		{
			// the PES pts must not leak into the previous frame
			if (0 != dvd_ac3_track_deliver(dvd, substream, track))
				return -1;
		}
		else if (pointer > 0)
		{
			return -1; // new frame announced but the previous frame is incomplete
		}
	}
	// without a partial frame the orphan bytes are dropped(e.g. file starts
	// with a continuation); never resync by scanning the payload for 0x0b77

	// 2. new frames starting inside this PES
	if (pointer > 0)
	{
		pos = (size_t)pointer - 1;
		count = 0;
		while (pos < plen)
		{
			if (0 != track->have)
				return -1; // previous frame incomplete: pointer/start mismatch

			// the PES pts anchors only the frame at first_access_unit_pointer
			track->pending_pts = 0 == count ? pts : PTS_NO_VALUE;

			if (plen - pos >= AC3_HEADER_SIZE)
			{
				if (0 != dvd_ac3_track_header(track, payload + pos))
					return -1;
				n = track->need < plen - pos ? track->need : plen - pos;
			}
			else
			{
				n = plen - pos; // frame header split by the PES boundary
			}

			if (0 != dvd_ac3_track_append(track, payload + pos, n))
				return -1;
			pos += n;

			if (track->need > 0 && track->have == track->need)
			{
				if (0 != dvd_ac3_track_deliver(dvd, substream, track))
					return -1;
			}

			count++;
		}

		if (count != frame_headers)
			return -1; // pointer/frame count mismatch with the real starts
	}

	return 0;
}

int dvd_ac3_finish(struct dvd_ac3_t* dvd)
{
	size_t i;
	for (i = 0; i < DVD_AC3_TRACKS; i++)
	{
		if (dvd->tracks[i].have > 0)
			return -1; // residual partial frame
	}
	return 0;
}
