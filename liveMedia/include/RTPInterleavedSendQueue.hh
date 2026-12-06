/**********
This library is free software; you can redistribute it and/or modify it under
the terms of the GNU Lesser General Public License as published by the
Free Software Foundation; either version 3 of the License, or (at your
option) any later version. (See <http://www.gnu.org/copyleft/lesser.html>.)

This library is distributed in the hope that it will be useful, but WITHOUT
ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public License for
more details.

You should have received a copy of the GNU Lesser General Public License
along with this library; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA 02110-1301  USA
**********/
// "liveMedia"
// Copyright (c) 1996-2026 Live Networks, Inc.  All rights reserved.
// An explicitly enabled, per-connection send queue for RTP/RTCP-over-TCP.
//
// This is the low-latency path: several media channels are multiplexed onto one
// plaintext TCP connection, and the application supplies a bounded byte budget.
// While the lower-layer socket applies back-pressure, complete RFC 2326 sec
// 10.12 frames ("$" + channel + uint16 length + payload) are buffered in
// submission order.  A packet whose play-out deadline has passed is dropped
// whole, but only while no byte of it has reached the lower layer: a frame that
// has started is always completed, so a partial header/body can never be
// followed by the next frame's bytes.
//
// The queue is shared by every RTPInterface registered on the same socket.  It
// is deliberately restricted to application-managed, plaintext RTP/RTCP
// connections: TLS, SRTP and RTSP control/alternative-byte handling are not
// extended by this mode.
//
// All time is signed 64-bit MICROSECONDS from a monotonic clock.  The clock and
// the lower-level write entry are replaceable so an in-memory writer can replay
// short writes / EAGAIN / EINTR / hard errors deterministically; the default is
// the real monotonic clock and a non-blocking "send()".  "step()" is a
// single-step advance entry for such replays.  In production the writable
// interest and the nearest deadline are registered with the existing
// TaskScheduler (no polling sleeps, no blocking send).

#ifndef _RTP_INTERLEAVED_SEND_QUEUE_HH
#define _RTP_INTERLEAVED_SEND_QUEUE_HH

#include <stdint.h>
#include "Boolean.hh"

#ifndef _USAGE_ENVIRONMENT_HH
#include "UsageEnvironment.hh" // TaskToken
#endif

class UsageEnvironment;
class RTPInterleavedSendQueue;

// Monotonic microseconds (the default clock).
int64_t rtpInterleavedMonotonicMicros();

// Replaceable monotonic clock: returns microseconds.  Only differences matter.
typedef int64_t (*RTPInterleavedNowMicrosFunc)(void* clientData);

// Replaceable lower-level non-blocking write entry.
// Returns the number of bytes accepted (>= 0), or the NEGATIVE errno of a
// failed write (e.g. -EAGAIN, -EINTR, -EPIPE).  It must never block.
typedef int (*RTPInterleavedWriteFunc)(void* clientData, int socketNum,
                                      const unsigned char* data, unsigned dataSize);

struct RTPInterleavedQueueHooks {
  RTPInterleavedNowMicrosFunc nowMicros = nullptr;
  void* nowMicrosClientData = nullptr;
  RTPInterleavedWriteFunc write = nullptr;
  void* writeClientData = nullptr;
};

// A snapshot of what the queue is waiting on.  Used by tests and diagnostics;
// "waitForWritable" is True exactly when the lower layer returned EAGAIN and a
// writable event (or step()) is needed, and "nextDeadlineMicros" is the nearest
// deadline among frames that have not started yet.
struct RTPInterleavedSendQueueState {
  Boolean enabled = False;
  Boolean terminated = False;
  Boolean waitForWritable = False;
  Boolean hasNextDeadline = False;
  int64_t nextDeadlineMicros = 0;
  unsigned queuedBytes = 0;   // not yet handed to the lower layer (header + body)
  unsigned frameCount = 0;    // frames in the FIFO
  unsigned headBytesWritten = 0;
  Boolean headStarted = False;
};

// Implemented by the owner of the socket (SocketDescriptor).  The queue tells
// it when it needs (or no longer needs) SOCKET_WRITABLE, so the owner can keep
// one combined scheduler registration for read + write on the same fd.
class RTPInterleavedSendQueueHost {
public:
  virtual ~RTPInterleavedSendQueueHost() {}
  virtual void interleavedQueueWritableInterestChanged(RTPInterleavedSendQueue* queue,
                                                       Boolean wantWritable) = 0;
};

class RTPInterleavedSendQueue {
public:
  // "maxQueuedBytes" must be non-zero: it bounds the bytes this connection has
  // buffered but not yet handed to the lower layer.  A frame that would exceed
  // the cap is rejected (return failure); already-queued fresh frames are kept.
  static RTPInterleavedSendQueue* createNew(UsageEnvironment& env, int socketNum,
                                            unsigned maxQueuedBytes,
                                            RTPInterleavedQueueHooks const& hooks,
                                            RTPInterleavedSendQueueHost* host);
  virtual ~RTPInterleavedSendQueue();

  Boolean enabled() const { return fEnabled; }
  Boolean terminated() const { return fTerminated; }
  unsigned maxQueuedBytes() const { return fMaxQueuedBytes; }
  int socketNum() const { return fSocketNum; }
  Boolean wantsWritable() const { return fWaitForWritable; }

  // Copy "payload" into the FIFO as one complete interleaved frame.  On True,
  // the caller owns nothing: the bytes were copied.  Returns False if the
  // queue is terminated, the payload is > 65535 (a truncated length header is
  // never written), the connection byte cap would be exceeded, or the packet's
  // deadline has already passed.
  Boolean enqueue(unsigned char streamChannelId,
                  const unsigned char* payload, unsigned payloadSize,
                  Boolean hasDeadline, int64_t deadlineMicros);

  // Cancel only frames of this channel that have NOT started (offset 0).
  // A frame that has already handed bytes to the lower layer is completed.
  void removeChannel(unsigned char streamChannelId);

  // Single-step advance entry (memory replay): process deadlines, then attempt
  // the writes that a writable event would attempt.
  void step();

  // Scheduler entry points.
  void handleDeadlineTimer();
  void handleWritable();

  // Hard-error path: stop this connection's queue, release all frames and
  // detach the writable callback.  Other sockets are untouched.
  void terminate();

  void waitState(RTPInterleavedSendQueueState& out) const;

private:
  RTPInterleavedSendQueue(UsageEnvironment& env, int socketNum,
                          unsigned maxQueuedBytes,
                          RTPInterleavedQueueHooks const& hooks,
                          RTPInterleavedSendQueueHost* host);

  struct Frame {
    unsigned char channel;
    unsigned char* bytes;   // 4-byte interleaved header followed by payload
    unsigned size;          // total bytes, header included
    unsigned offset;        // bytes already accepted by the lower layer
    Boolean hasDeadline;
    int64_t deadlineMicros;
  };

  int64_t nowMicros() const;
  int writeSome(unsigned char const* data, unsigned size); // >=0 bytes or negative errno
  void drain();
  void removeExpired();
  void refreshDeadlineSchedule();
  void setWaitForWritable(Boolean want);
  void clearFrames();
  void deleteHeadFrame();
  unsigned frameRemaining(Frame const& f) const { return f.size - f.offset; }

  static void deadlineCallback(void* clientData);

private:
  UsageEnvironment& fEnv;
  int fSocketNum;
  unsigned fMaxQueuedBytes;
  RTPInterleavedQueueHooks fHooks;
  RTPInterleavedSendQueueHost* fHost;
  Boolean fEnabled;
  Boolean fTerminated;
  Boolean fWaitForWritable;
  unsigned fQueuedBytes;

  // Frames are stored in an array so removal (expiry / channel removal) can
  // preserve FIFO order without reallocating the in-flight bytes.
  Frame* fFrames;
  unsigned fFrameCount;
  unsigned fFrameCapacity;

  // Deadline scheduling (existing TaskScheduler; not a sleep loop).
  TaskToken fDeadlineTask;
  Boolean fHasScheduledDeadline;
  int64_t fScheduledDeadlineMicros;
};

#endif
