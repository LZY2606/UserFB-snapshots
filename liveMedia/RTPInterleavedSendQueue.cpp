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
// Implementation

#include "RTPInterleavedSendQueue.hh"
#include "RTPFanoutDecision.hh" // RTP_TCP_FRAMING_HEADER_BYTES (one definition)
#include "StreamFaultCodes.hh"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

////////// Default clock / write entry //////////

int64_t rtpInterleavedMonotonicMicros() {
#if defined(CLOCK_MONOTONIC)
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
  }
#endif
  // Wall clock is the only fallback; it is worse (it can step) but it is
  // deliberate and narrow rather than an unnoticed default.
  struct timespec ts2;
  clock_gettime(CLOCK_REALTIME, &ts2);
  return (int64_t)ts2.tv_sec * 1000000 + ts2.tv_nsec / 1000;
}

static int64_t defaultNowMicros(void* /*clientData*/) {
  return rtpInterleavedMonotonicMicros();
}

static int defaultNonBlockingWrite(void* /*clientData*/, int socketNum,
                                   const unsigned char* data, unsigned dataSize) {
  int n = send(socketNum, (const char*)data, dataSize, MSG_NOSIGNAL);
  return n < 0 ? -errno : n;
}

////////// Construction / destruction //////////

RTPInterleavedSendQueue*
RTPInterleavedSendQueue::createNew(UsageEnvironment& env, int socketNum,
                                   unsigned maxQueuedBytes,
                                   RTPInterleavedQueueHooks const& hooks,
                                   RTPInterleavedSendQueueHost* host) {
  if (maxQueuedBytes == 0) {
    env << TX_CODE_UNEXPECTED << " RTPInterleavedSendQueue: a non-zero connection byte cap is"
           " REQUIRED to enable the queue; refusing to enable for socket " << socketNum << ".\n";
    return NULL;
  }
  return new RTPInterleavedSendQueue(env, socketNum, maxQueuedBytes, hooks, host);
}

RTPInterleavedSendQueue
::RTPInterleavedSendQueue(UsageEnvironment& env, int socketNum,
                          unsigned maxQueuedBytes,
                          RTPInterleavedQueueHooks const& hooks,
                          RTPInterleavedSendQueueHost* host)
  : fEnv(env), fSocketNum(socketNum), fMaxQueuedBytes(maxQueuedBytes), fHooks(hooks),
    fHost(host), fEnabled(True), fTerminated(False), fWaitForWritable(False), fQueuedBytes(0),
    fFrames(NULL), fFrameCount(0), fFrameCapacity(0),
    fDeadlineTask(NULL), fHasScheduledDeadline(False), fScheduledDeadlineMicros(0) {
  if (fHooks.nowMicros == NULL) fHooks.nowMicros = &defaultNowMicros;
  if (fHooks.write == NULL) fHooks.write = &defaultNonBlockingWrite;
}

RTPInterleavedSendQueue::~RTPInterleavedSendQueue() {
  // Cancelling the task here is what guarantees a stale callback cannot later
  // act on a reused fd: the task is owned by this object, and unscheduling a
  // task that has not fired is safe.
  if (fHasScheduledDeadline) {
    fEnv.taskScheduler().unscheduleDelayedTask(fDeadlineTask);
    fDeadlineTask = NULL;
    fHasScheduledDeadline = False;
  }
  // Detach writable interest while fSocketNum is still meaningful.
  setWaitForWritable(False);
  clearFrames();
}

////////// Clock / write helpers //////////

int64_t RTPInterleavedSendQueue::nowMicros() const {
  return (*fHooks.nowMicros)(fHooks.nowMicrosClientData);
}

int RTPInterleavedSendQueue::writeSome(unsigned char const* data, unsigned size) {
  return (*fHooks.write)(fHooks.writeClientData, fSocketNum, data, size);
}

void RTPInterleavedSendQueue::setWaitForWritable(Boolean want) {
  if (want == fWaitForWritable) return;
  fWaitForWritable = want;
  if (fHost != NULL) fHost->interleavedQueueWritableInterestChanged(this, want);
}

////////// Queueing //////////

Boolean RTPInterleavedSendQueue::enqueue(unsigned char streamChannelId,
                                         const unsigned char* payload, unsigned payloadSize,
                                         Boolean hasDeadline, int64_t deadlineMicros) {
  if (fTerminated) return False;
  // A uint16 length header cannot represent > 65535 without truncating it into
  // a bogus length; refuse instead of writing a corrupt header.
  if (payloadSize > 65535) return False;
  // A packet whose play-out time has already arrived is never queued.
  if (hasDeadline && nowMicros() >= deadlineMicros) return False;

  unsigned const frameSize = payloadSize + RTP_TCP_FRAMING_HEADER_BYTES;
  // Bound the bytes not yet handed to the lower layer.  Do NOT evict earlier
  // fresh frames to make room: the newcomer is refused instead.
  if (frameSize > fMaxQueuedBytes - fQueuedBytes) return False;

  if (fFrameCount == fFrameCapacity) {
    unsigned newCap = fFrameCapacity == 0 ? 8 : fFrameCapacity * 2;
    Frame* grown = (Frame*)realloc(fFrames, newCap * sizeof(Frame));
    if (grown == NULL) return False;
    fFrames = grown;
    fFrameCapacity = newCap;
  }

  Frame& f = fFrames[fFrameCount];
  f.bytes = (unsigned char*)malloc(frameSize);
  if (f.bytes == NULL) return False;
  f.bytes[0] = '$';
  f.bytes[1] = streamChannelId;
  f.bytes[2] = (unsigned char)((payloadSize & 0xFF00) >> 8);
  f.bytes[3] = (unsigned char)(payloadSize & 0xFF);
  if (payloadSize > 0) memcpy(f.bytes + RTP_TCP_FRAMING_HEADER_BYTES, payload, payloadSize);
  f.channel = streamChannelId;
  f.size = frameSize;
  f.offset = 0;
  f.hasDeadline = hasDeadline;
  f.deadlineMicros = hasDeadline ? deadlineMicros : 0;
  ++fFrameCount;

  // Accounting: the cap counts bytes NOT yet handed to the lower layer.  Adding
  // this frame adds its bytes; drain() below subtracts whatever it hands off.
  // Count the frame here, then drain, so the cap is enforced against the whole
  // FIFO including this newcomer (a frame the writer accepts immediately ends
  // up consuming nothing of the budget, which is correct: it is not buffered).
  fQueuedBytes += frameSize;

  refreshDeadlineSchedule();
  drain();
  // drain() may have written/expired this frame; re-arm against what remains so
  // a completed frame does not leave a spurious deadline task behind.
  if (!fTerminated) refreshDeadlineSchedule();
  return True;
}

void RTPInterleavedSendQueue::removeChannel(unsigned char streamChannelId) {
  // Remove only frames that have NOT started (offset == 0).  A frame that has
  // handed even one byte to the lower layer must be completed, or the next
  // frame would be appended to a truncated body.
  unsigned i = 0;
  while (i < fFrameCount) {
    if (fFrames[i].channel == streamChannelId && fFrames[i].offset == 0) {
      Frame& f = fFrames[i];
      fQueuedBytes -= f.size;
      free(f.bytes);
      for (unsigned j = i + 1; j < fFrameCount; ++j) fFrames[j - 1] = fFrames[j];
      --fFrameCount;
      // do not advance i: the element now at i came from i+1 and needs checking
    } else {
      ++i;
    }
  }
  refreshDeadlineSchedule();
  // If withdrawing this channel emptied the FIFO, no writable event is needed.
  // (If a started frame of the channel remains, or frames of other channels
  // remain, drain() would have already set the correct interest; but a started
  // frame's completion is still pending, so only drop interest when truly empty.)
  if (fFrameCount == 0) setWaitForWritable(False);
}

////////// Deadlines //////////

void RTPInterleavedSendQueue::refreshDeadlineSchedule() {
  // Find the nearest deadline among frames not yet started.
  Boolean have = False;
  int64_t next = 0;
  for (unsigned i = 0; i < fFrameCount; ++i) {
    Frame const& f = fFrames[i];
    if (!f.hasDeadline || f.offset != 0) continue;
    if (!have || f.deadlineMicros < next) { have = True; next = f.deadlineMicros; }
  }
  if (!have) {
    if (fHasScheduledDeadline) {
      fEnv.taskScheduler().unscheduleDelayedTask(fDeadlineTask);
      fDeadlineTask = NULL;
      fHasScheduledDeadline = False;
    }
    return;
  }
  if (fHasScheduledDeadline && next == fScheduledDeadlineMicros) return;

  // Re-arm in one operation: rescheduleDelayedTask unschedules the old token.
  int64_t const delta = next - nowMicros();
  int64_t const delay = delta > 0 ? delta : 0;
  fEnv.taskScheduler().rescheduleDelayedTask(fDeadlineTask, delay, deadlineCallback, this);
  fHasScheduledDeadline = True;
  fScheduledDeadlineMicros = next;
}

void RTPInterleavedSendQueue::deadlineCallback(void* clientData) {
  ((RTPInterleavedSendQueue*)clientData)->handleDeadlineTimer();
}

void RTPInterleavedSendQueue::handleDeadlineTimer() {
  // The scheduler fired us; the token is spent and must not be unscheduled.
  fDeadlineTask = NULL;
  fHasScheduledDeadline = False;
  if (fTerminated) return;
  removeExpired();
  drain();
  if (!fTerminated) refreshDeadlineSchedule();
}

void RTPInterleavedSendQueue::removeExpired() {
  int64_t const now = nowMicros();
  // Scan the FIFO and drop, WHOLE, any frame that has not started and whose
  // deadline has arrived.  This releases capacity even when the head is stuck
  // on EAGAIN and later frames are already past their deadline.  Frames with
  // bytes already written (offset != 0) are never dropped.
  unsigned i = 0;
  Boolean removedHead = False;
  while (i < fFrameCount) {
    Frame& f = fFrames[i];
    Boolean const expired = f.hasDeadline && now >= f.deadlineMicros;
    if (expired && f.offset == 0) {
      fQueuedBytes -= f.size;
      free(f.bytes);
      if (i == 0) removedHead = True;
      for (unsigned j = i + 1; j < fFrameCount; ++j) fFrames[j - 1] = fFrames[j];
      --fFrameCount;
    } else {
      ++i;
    }
  }
  if (removedHead && fWaitForWritable && fFrameCount == 0) {
    // Nothing left to write: a writable event would be pointless.
    setWaitForWritable(False);
  }
}

////////// Writing //////////

void RTPInterleavedSendQueue::drain() {
  if (fTerminated) return;
  // Deadlines are urgent: free capacity by dropping not-yet-started expired
  // frames even before touching the socket.
  removeExpired();
  if (fTerminated) return;

  while (fFrameCount > 0) {
    Frame& f = fFrames[0];
    // Guard against a frame that expired between enqueue and this write: it
    // must not start once its deadline has passed.  Once offset != 0 it is
    // committed and this check no longer applies.
    if (f.offset == 0 && f.hasDeadline && nowMicros() >= f.deadlineMicros) {
      fQueuedBytes -= f.size;
      free(f.bytes);
      for (unsigned j = 1; j < fFrameCount; ++j) fFrames[j - 1] = fFrames[j];
      --fFrameCount;
      continue;
    }

    // Bounded EINTR retries: an interrupted write consumes no data, so it must
    // be retried without advancing the offset -- but a persistently interrupted
    // fd must not spin the event loop forever.  After the bound, wait for
    // writability (the next event retries).
    unsigned eintrRetries = 0;
    int r;
    do {
      r = writeSome(f.bytes + f.offset, frameRemaining(f));
      if (r >= 0 || -r != EINTR) break;
    } while (++eintrRetries < 64);
    if (r < 0 && -r == EINTR) { setWaitForWritable(True); return; }

    if (r < 0) {
      int const e = -r;
      if (e == EAGAIN || e == EWOULDBLOCK) {
        setWaitForWritable(True); // wait for a writable event (or step())
        return;
      }
      // Hard error: terminate THIS connection's queue only.
      fEnv << TX_CODE_UNEXPECTED << " RTPInterleavedSendQueue: hard write error (errno " << e
           << ") on socket " << fSocketNum << " -- terminating this connection's queue.\n";
      terminate();
      return;
    }
    if (r >= 0) {
      if (r == 0) {
        // The lower layer accepted nothing but did not signal EAGAIN/EINTR; treat
        // it as back-pressure and wait rather than spin.
        setWaitForWritable(True);
        return;
      }
      f.offset += (unsigned)r;
      fQueuedBytes -= (unsigned)r;
      if (f.offset >= f.size) {
        deleteHeadFrame();
      } else {
        // Short write with no error: the next attempt continues from the offset.
        // Whether or not more is available right now, we keep writing below.
        continue;
      }
    }
  }

  // FIFO empty: no writable interest is needed.
  setWaitForWritable(False);
}

void RTPInterleavedSendQueue::handleWritable() {
  if (fTerminated) return;
  drain();
  if (!fTerminated) refreshDeadlineSchedule();
}

void RTPInterleavedSendQueue::step() {
  if (fTerminated) return;
  removeExpired();
  drain();
  if (!fTerminated) refreshDeadlineSchedule();
}

void RTPInterleavedSendQueue::deleteHeadFrame() {
  Frame& f = fFrames[0];
  free(f.bytes);
  for (unsigned j = 1; j < fFrameCount; ++j) fFrames[j - 1] = fFrames[j];
  --fFrameCount;
}

void RTPInterleavedSendQueue::terminate() {
  if (fTerminated) return;
  fTerminated = True;
  fEnabled = False;
  if (fHasScheduledDeadline) {
    fEnv.taskScheduler().unscheduleDelayedTask(fDeadlineTask);
    fDeadlineTask = NULL;
    fHasScheduledDeadline = False;
  }
  setWaitForWritable(False);
  clearFrames();
}

void RTPInterleavedSendQueue::clearFrames() {
  for (unsigned i = 0; i < fFrameCount; ++i) free(fFrames[i].bytes);
  free(fFrames);
  fFrames = NULL;
  fFrameCount = 0;
  fFrameCapacity = 0;
  fQueuedBytes = 0;
}

void RTPInterleavedSendQueue::waitState(RTPInterleavedSendQueueState& out) const {
  out.enabled = fEnabled;
  out.terminated = fTerminated;
  out.waitForWritable = fWaitForWritable;
  out.hasNextDeadline = fHasScheduledDeadline;
  out.nextDeadlineMicros = fScheduledDeadlineMicros;
  out.queuedBytes = fQueuedBytes;
  out.frameCount = fFrameCount;
  out.headBytesWritten = fFrameCount > 0 ? fFrames[0].offset : 0;
  out.headStarted = fFrameCount > 0 && fFrames[0].offset > 0;
}
