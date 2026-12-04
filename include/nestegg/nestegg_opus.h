/*
 * Copyright © 2026 Mozilla Foundation
 *
 * This program is made available under an ISC-style license.  See the
 * accompanying file LICENSE for details.
 */
#if !defined(NESTEGG_OPUS_9d4b2f16_7c1e_4d8a_b3f5_2e6a0c1d8f4b)
#define NESTEGG_OPUS_9d4b2f16_7c1e_4d8a_b3f5_2e6a0c1d8f4b

#include <stddef.h>
#include <stdint.h>

#include "nestegg/nestegg.h"

#if defined(__cplusplus)
extern "C" {
#endif

/** @file
    Streaming Opus repacketizer on top of the <tt>libnestegg</tt> C API.

    A #nestegg_opus_reader splits the Opus packets carried by a single
    WebM Opus track into their individual compressed frames (per the
    regular Opus framing of RFC 6716 section 3) and greedily re-frames
    them into fresh Opus packets whose decoded duration never exceeds a
    caller-supplied limit, without re-encoding.  The compressed frame
    bodies and their decode order are delivered unchanged; only the
    packet framing (and the packet boundaries) differ from the source.

    The reader borrows the #nestegg context: while a reader is alive the
    caller must only consume the stream through the reader and must not
    call nestegg_read_packet or seek on the context directly. */

typedef struct nestegg_opus_reader nestegg_opus_reader; /**< Opaque repacketizer state. */

/** A repacketized Opus packet.

    The packet holds one or more compressed Opus frames framed with the
    shortest regular Opus framing.  The exact time of the first decoded
    sample is <tt>base_ns + offset_samples * 1e9 / 48000</tt>
    nanoseconds; consumers comparing sample clocks should use that
    rational value rather than rounding through floating point or whole
    milliseconds.  The audible window within the packet is the single
    contiguous range
    <tt>[trim_start, decoded_samples - trim_end)</tt> of 48 kHz samples
    per channel; samples outside it are decoded but inaudible. */
typedef struct nestegg_opus_packet {
  unsigned char * data;     /**< Framed Opus packet, owned by this struct. */
  size_t length;            /**< Size of #data in bytes. */
  int64_t base_ns;          /**< Timestamp of the source WebM block containing the
                                 first frame, minus the track CodecDelay, in
                                 nanoseconds. */
  uint64_t offset_samples;  /**< Offset of the first frame within that source
                                 block, in 48 kHz samples per channel. */
  uint32_t decoded_samples; /**< Total decoded samples per channel. */
  uint32_t trim_start;      /**< Inaudible leading samples per channel. */
  uint32_t trim_end;        /**< Inaudible trailing samples per channel. */
} nestegg_opus_packet;

/** Create a streaming Opus repacketizer over @a track of @a context.
    The track must be an unencrypted Opus audio track whose OpusHead uses
    channel mapping family 0 with one or two channels.  No media data is
    consumed by this call; on failure the stream position is unchanged.
    @param reader      Storage for the new reader.  @see nestegg_opus_reader_destroy
    @param context     Stream context initialized by #nestegg_init.  Borrowed,
                       not owned; must outlive the reader.
    @param track       Zero based track number.
    @param max_samples Maximum decoded duration of one output packet, in 48 kHz
                       samples per channel.  Must be a multiple of 120 within
                       120..5760 (2.5..120 ms).
    @retval  0 Success.
    @retval -1 Error. */
int nestegg_opus_reader_create(nestegg_opus_reader ** reader,
                               nestegg * context, unsigned int track,
                               uint32_t max_samples);

/** Destroy @a reader and free associated memory.  Frames already read from
    the stream but not yet delivered are discarded; the #nestegg context is
    left positioned after the source packets consumed so far and is not
    freed.
    @param reader Reader to destroy.  May be NULL. */
void nestegg_opus_reader_destroy(nestegg_opus_reader * reader);

/** Read the next repacketized Opus packet.
    @param reader Reader initialized by #nestegg_opus_reader_create.
    @param packet Storage for the returned packet.  Set to NULL when the
                  return value is not 1.  The result is owned by the caller
                  and stays valid after further reads, reader destruction,
                  and context destruction.  @see nestegg_free_opus_packet
    @retval  1 A packet was returned.
    @retval  0 End of stream.
    @retval -1 Error.  The reader enters a terminal error state; packets
             already delivered remain valid. */
int nestegg_opus_reader_next(nestegg_opus_reader * reader,
                             nestegg_opus_packet ** packet);

/** Destroy a packet returned by #nestegg_opus_reader_next.
    @param packet Packet to free.  May be NULL. */
void nestegg_free_opus_packet(nestegg_opus_packet * packet);

#if defined(__cplusplus)
}
#endif

#endif /* NESTEGG_OPUS_9d4b2f16_7c1e_4d8a_b3f5_2e6a0c1d8f4b */
