/* RTPPlayoutDeadline.hh — pure arithmetic for the opt-in RTP-over-TCP send queue, extracted as a
   header-only, dependency-free model so it can be unit-tested (task_tests/deadline_tcp.cpp) without
   linking the library, and so the production path and the tests use ONE definition rather than two
   copies that can silently drift.

   WHAT IT MODELS.

   A low-latency player multiplexes several media channels onto a single plaintext TCP connection
   using the RFC 2326 sec 10.12 '$' framing:

       '$' + channelId(1 byte) + size(2 bytes, big endian) + payload(size bytes)

   Under back-pressure the socket write path cannot keep up with the offered stream, so frames pile
   up. A frame whose PLAYOUT time has already passed is worthless to the player: sending it late only
   adds latency to everything behind it. The send queue therefore drops such frames — but only whole
   frames that have not started going out. Once a single byte of a frame's header or body has reached
   the socket, the frame MUST be finished, or the next frame's bytes would be appended to a truncated
   payload and the peer's framing would desynchronise.

   DEADLINES. Each interface may carry a media clock (clock rate in Hz, an RTP reference timestamp,
   the local monotonic time in MICROSECONDS at which that RTP timestamp is "now", and a playout
   buffer). A packet with RTP timestamp "ts" is due at

       localBaseUs + playoutBufferUs + floor(signed32(ts - rtpBase) * 1000000 / rate)

   The signed 32-bit difference handles RTP timestamp wraparound; callers guarantee the input stays
   within one continuous span (|difference| < half a wrap). Fragments sharing a timestamp therefore
   share a deadline. Interfaces with no media clock (RTCP) get NO deadline and are never expired —
   they simply queue in the same FIFO.

   All arithmetic is in signed 64-bit microseconds, so it cannot overflow for any plausible RTP
   timestamp/rate combination and needs no 32-bit wrap tricks of its own. */

#ifndef _RTP_PLAYOUT_DEADLINE_HH
#define _RTP_PLAYOUT_DEADLINE_HH

#include <stdint.h>
#include <errno.h> // EAGAIN/EWOULDBLOCK/EINTR for classifyWriteResult()

namespace RTPPlayoutDeadline {

// Number of bytes in the RFC 2326 sec 10.12 framing header that precedes every payload.
static unsigned const FRAMING_HEADER_BYTES = 4;

// Largest payload a single interleaved frame can carry: the size field is 16 bits. A larger payload
// cannot be framed at all (the length would not fit), and must be REFUSED at enqueue time rather
// than written with a truncated (or wrapped) length — which would desynchronise the peer.
static unsigned const MAX_PAYLOAD_BYTES = 65535;

// The signed 32-bit distance between two RTP timestamps, wrapping correctly across zero.
inline int32_t signedTimestampDelta(uint32_t timestamp, uint32_t baseTimestamp) {
  // Unsigned subtraction is well-defined modulo 2^32; casting the result to int32_t yields the
  // shortest signed distance, which is exactly the "less than half a wrap" interpretation the
  // queued stream is entitled to rely on.
  return (int32_t)(timestamp - baseTimestamp);
}

// Wall-to-playout offset contributed by the RTP timestamp, in microseconds. floor() of a possibly
// negative quotient, matching C++ integer division's truncation toward zero for the negative case
// would be WRONG for exact "playout time already passed" comparisons, so we implement floor()
// explicitly: timestamp deltas before the reference are negative and must round DOWN (further into
// the past), never toward zero.
inline int64_t playoutOffsetUs(uint32_t timestamp, uint32_t baseTimestamp,
                               unsigned clockRate, int64_t playoutBufferUs) {
  if (clockRate == 0) return 0; // no valid clock => no offset (callers must refuse rate 0)
  int32_t const dt = signedTimestampDelta(timestamp, baseTimestamp);
  // Compute dt*1000000/rate with floor semantics. dt and rate fit comfortably in int64_t.
  int64_t const num = (int64_t)dt * 1000000;
  int64_t const rate = (int64_t)clockRate; // positive by contract; sign kept for the floor step
  int64_t q = num / rate;
  int64_t r = num % rate;
  if (r != 0 && ((r < 0) != (rate < 0))) --q; // floor, not truncate toward zero
  return playoutBufferUs + q;
}

// Absolute playout deadline in monotonic MICROSECONDS.
inline int64_t deadlineUs(uint32_t timestamp, uint32_t baseTimestamp, unsigned clockRate,
                          int64_t localBaseUs, int64_t playoutBufferUs) {
  return localBaseUs + playoutOffsetUs(timestamp, baseTimestamp, clockRate, playoutBufferUs);
}

// Has the deadline passed at "nowUs"? A frame is expired exactly when now >= deadline; it is still
// sendable while now < deadline. Using >= (not >) means a frame due at time T and looked at at
// exactly T is already too late — "playout time has passed" includes the instant itself.
inline bool isExpired(int64_t nowUs, int64_t deadline) {
  return nowUs >= deadline;
}

// Extract the RTP timestamp from a freshly built RTP packet, or return 0 if the buffer is not
// plausible RTP. The timestamp is bytes 4..7 (network order) of every RTP header (RFC 3550 sec 5.1),
// present regardless of payload type or extension headers.
inline uint32_t rtpTimestampOf(unsigned char const* packet, unsigned packetSize) {
  if (packet == NULL || packetSize < 8) return 0;
  if ((packet[0] >> 6) != 2) return 0; // RTP version 2
  return ((uint32_t)packet[4] << 24) | ((uint32_t)packet[5] << 16)
       | ((uint32_t)packet[6] << 8)  |  (uint32_t)packet[7];
}

// Compute the deadline for a packet about to be queued on an interface with a media clock, or signal
// "no deadline" (hasDeadline == false) for RTCP / unclocked interfaces.
struct QueueDeadline {
  bool hasDeadline;
  int64_t deadline;
};

inline QueueDeadline queueDeadlineFor(bool isRTP, bool hasMediaClock, uint32_t rtpTimestamp,
                                      uint32_t baseTimestamp, unsigned clockRate,
                                      int64_t localBaseUs, int64_t playoutBufferUs) {
  QueueDeadline d;
  d.hasDeadline = isRTP && hasMediaClock && clockRate != 0;
  d.deadline = d.hasDeadline
    ? deadlineUs(rtpTimestamp, baseTimestamp, clockRate, localBaseUs, playoutBufferUs)
    : 0;
  return d;
}

// Can a NEW (not-yet-started) frame of 'payloadBytes' be accepted into a queue that currently holds
// 'owedBytes' of not-yet-handed-to-the-kernel data, under a connection-wide cap of 'limitBytes'?
// The cap counts only bytes NOT yet written to the socket (the framing header counts against it,
// since it will be written too). We refuse the new frame when accepting it would exceed the cap;
// we never evict a fresh frame already ahead in the queue to make room. A limit of 0 means "no
// queue mode"; callers must not enable with 0.
struct Admission {
  bool accept;
  unsigned frameBytes; // header + payload
};

inline Admission admitFrame(unsigned owedBytes, unsigned limitBytes, unsigned payloadBytes) {
  Admission a;
  a.frameBytes = FRAMING_HEADER_BYTES + payloadBytes;
  a.accept = (payloadBytes <= MAX_PAYLOAD_BYTES) && (owedBytes <= limitBytes - a.frameBytes);
  return a;
}

// Build the framing header for a payload of 'payloadBytes' (clamped/refused already by admitFrame).
inline void framingHeader(unsigned char channelId, unsigned payloadBytes, unsigned char out[FRAMING_HEADER_BYTES]) {
  out[0] = '$';
  out[1] = channelId;
  out[2] = (unsigned char)((payloadBytes & 0xFF00u) >> 8);
  out[3] = (unsigned char)(payloadBytes & 0x00FFu);
}

// Classify the result of a low-level write attempt. The underlying writer may:
//   * accept fewer bytes than offered (a SHORT WRITE) -> resume from the accepted offset,
//   * report EAGAIN/EWOULDBLOCK                      -> wait for writability, consume nothing,
//   * report EINTR                                   -> retry at once, consume nothing,
//   * report any other error                         -> terminate the connection's queue.
enum WriteOutcome { WRITE_PROGRESS, WRITE_AGAIN, WRITE_INTR, WRITE_FATAL };

inline WriteOutcome classifyWriteResult(int result, int err) {
  if (result >= 0) return WRITE_PROGRESS; // >= 0 covers both full and partial acceptance
  if (err == EAGAIN || err == EWOULDBLOCK) return WRITE_AGAIN;
  if (err == EINTR) return WRITE_INTR;
  return WRITE_FATAL;
}

// State machine for one queue: the entry at the head is either not started (nothing written) or
// in progress (at least one byte written). Expiry applies ONLY to the not-started case; an
// in-progress frame is always finished. This struct is pure so the test can drive it.
enum EntryState { ENTRY_NOT_STARTED, ENTRY_IN_PROGRESS };

inline bool mayExpire(EntryState state, int64_t nowUs, bool hasDeadline, int64_t deadline) {
  return state == ENTRY_NOT_STARTED && hasDeadline && isExpired(nowUs, deadline);
}

} // namespace RTPPlayoutDeadline

#endif
