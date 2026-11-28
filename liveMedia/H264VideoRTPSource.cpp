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
// H.264 Video RTP Sources
// Implementation

#include "H264VideoRTPSource.hh"
#include "Base64.hh"
#include "GroupsockHelper.hh"
#include "RTCP.hh"
#include <string.h>
#include <stdlib.h>

////////// H264BufferedPacket and H264BufferedPacketFactory //////////
// (used only by the default, single-SSRC reception path)

class H264BufferedPacket: public BufferedPacket {
public:
  H264BufferedPacket(H264VideoRTPSource& ourSource);
  virtual ~H264BufferedPacket();

private: // redefined virtual functions
  virtual unsigned nextEnclosedFrameSize(unsigned char*& framePtr,
					 unsigned dataSize);
private:
  H264VideoRTPSource& fOurSource;
};

class H264BufferedPacketFactory: public BufferedPacketFactory {
private: // redefined virtual functions
  virtual BufferedPacket* createNewPacket(MultiFramedRTPSource* ourSource);
};


////////// Multi-SSRC reception support //////////
//
// When several senders interleave RTP packets (different SSRCs, same payload
// type) onto one RTP channel, every SSRC needs its own sequence-number
// reordering, FU-A reassembly, loss detection and media timing.  The classes
// below implement that entirely on top of the single shared RTP interface:
// no extra sockets and no port rebinding are involved.
//
// Delivery order: each SSRC's NAL units leave that SSRC in sequence order;
// across SSRCs, complete NAL units are appended to one global FIFO in the
// order in which they become ready, so a source that is waiting for (or has
// lost) fragments can never hold up another source.

// A complete NAL unit, ready to be delivered through "getNextFrame()".
class H264ReadyNAL {
public:
  H264ReadyNAL(u_int32_t ssrc, unsigned char* data, unsigned size,
	       u_int16_t rtpSeqNo, u_int32_t rtpTimestamp,
	       struct timeval presentationTime,
	       Boolean hasBeenSyncedUsingRTCP, Boolean rtpMarkerBit);
  ~H264ReadyNAL();

  H264ReadyNAL* fNext;
  u_int32_t fSSRC;
  unsigned char* fData; // we own this
  unsigned fSize;
  u_int16_t fRTPSeqNo;
  u_int32_t fRTPTimestamp;
  struct timeval fPresentationTime;
  Boolean fHasBeenSyncedUsingRTCP;
  Boolean fRTPMarkerBit;
};

// One received RTP packet (payload only), held in a per-SSRC reorder queue.
class H264Packet {
public:
  H264Packet(u_int32_t ssrc, u_int16_t seqNo, u_int32_t rtpTimestamp,
	     struct timeval presentationTime, Boolean hasBeenSyncedUsingRTCP,
	     Boolean rtpMarkerBit, struct timeval timeReceived,
	     unsigned char const* payload, unsigned payloadSize);
  ~H264Packet();

  H264Packet* fNext;
  u_int32_t fSSRC;
  u_int16_t fSeqNo;
  u_int32_t fRTPTimestamp;
  struct timeval fPresentationTime;
  Boolean fHasBeenSyncedUsingRTCP;
  Boolean fRTPMarkerBit;
  struct timeval fTimeReceived;
  unsigned char* fPayload;
  unsigned fPayloadSize;
};

// A NAL unit being reassembled from FU-A fragments.
class H264AssembledNAL {
public:
  H264AssembledNAL();
  ~H264AssembledNAL();

  void begin(u_int32_t ssrc, u_int16_t startSeqNo, u_int32_t rtpTimestamp,
	     struct timeval presentationTime, Boolean hasBeenSyncedUsingRTCP,
	     unsigned char nalHeaderByte, unsigned char const* firstFragment,
	     unsigned firstFragmentSize);
  Boolean append(unsigned char const* fragment, unsigned fragmentSize);
  void markCorrupt() { fCorrupt = True; }
  // Hand the assembled buffer to a ready NAL; resets this object to empty.
  unsigned char* takeBuffer(unsigned& size);
  void reset();

  u_int32_t fSSRC;
  u_int16_t fStartSeqNo;
  u_int16_t fEndSeqNo;
  u_int32_t fRTPTimestamp; // from the start fragment
  struct timeval fPresentationTime; // from the start fragment
  Boolean fHasBeenSyncedUsingRTCP; // from the start fragment
  Boolean fRTPMarkerBit; // from the end fragment
  Boolean fCorrupt;

private:
  unsigned char* fBuf;
  unsigned fSize;
  unsigned fCapacity;
};

// Per-SSRC reception state.
class H264SSRCStream {
public:
  H264SSRCStream(u_int32_t ssrc);
  ~H264SSRCStream();

  void reset();

  // Reorder-queue handling (mirrors the semantics of
  // "ReorderingPacketBuffer" in MultiFramedRTPSource.cpp):
  Boolean storePacket(H264Packet* packet); // False => duplicate; caller frees it
  H264Packet* takeDuePacket(unsigned thresholdTimeUSeconds,
			    Boolean& packetLossPreceded);

  u_int32_t fSSRC;
  H264SSRCStream* fNext;

  H264Packet* fHeadPacket;
  H264Packet* fTailPacket;
  Boolean fHaveSeenFirstPacket;
  Boolean fFirstDelivery;
  u_int16_t fNextExpectedSeqNo;

  H264AssembledNAL* fFUA; // non-NULL while a FU-A is being reassembled
};

class H264VideoRTPSource;

class H264MultiSSRCState {
public:
  H264MultiSSRCState(H264VideoRTPSource& source);
  ~H264MultiSSRCState();

  void reset();
  void setThresholdTime(unsigned uSeconds) { fThresholdTime = uSeconds; }

  void handleIncomingDatagram(unsigned char* datagram, unsigned datagramSize,
			      struct sockaddr_storage const& fromAddress);
  void attemptDelivery();

private:
  H264SSRCStream* lookupOrCreateStream(u_int32_t ssrc);
  void ingestPacket(H264Packet* packet);
  void drainStream(H264SSRCStream& stream);
  void processPacket(H264SSRCStream& stream, H264Packet* packet,
		     Boolean packetLossPreceded);
  void processSingleNAL(H264SSRCStream& stream, H264Packet* packet,
			unsigned char const* nal, unsigned nalSize);
  void processSTAP_A(H264SSRCStream& stream, H264Packet* packet);
  void processFUA(H264SSRCStream& stream, H264Packet* packet,
		  Boolean packetLossPreceded);
  void appendReadyNAL(u_int32_t ssrc, unsigned char* data, unsigned size,
		      u_int16_t rtpSeqNo, u_int32_t rtpTimestamp,
		      struct timeval presentationTime,
		      Boolean hasBeenSyncedUsingRTCP, Boolean rtpMarkerBit);
  void discardIncompleteFUA(H264SSRCStream& stream);

  static void networkReadHandler(H264MultiSSRCState* state, int /*mask*/);
  void networkReadHandler1();
  static void deliveryTask(H264MultiSSRCState* state);

  H264VideoRTPSource& fSource;
  H264SSRCStream* fStreams; // linked list, keyed by SSRC
  H264ReadyNAL* fReadyHead;
  H264ReadyNAL* fReadyTail;
  unsigned fThresholdTime; // uSeconds
  Boolean fAreDoingNetworkReads;
  Boolean fDeliveryPending; // a task-0 delivery is already scheduled
  unsigned char* fReadBuffer;
};


///////// H264VideoRTPSource implementation ////////

H264VideoRTPSource*
H264VideoRTPSource::createNew(UsageEnvironment& env, Groupsock* RTPgs,
			      unsigned char rtpPayloadFormat,
			      unsigned rtpTimestampFrequency) {
  return new H264VideoRTPSource(env, RTPgs, rtpPayloadFormat,
				rtpTimestampFrequency);
}

H264VideoRTPSource
::H264VideoRTPSource(UsageEnvironment& env, Groupsock* RTPgs,
		     unsigned char rtpPayloadFormat,
		     unsigned rtpTimestampFrequency)
  : MultiFramedRTPSource(env, RTPgs, rtpPayloadFormat, rtpTimestampFrequency,
			 new H264BufferedPacketFactory),
    fMultiSSRCState(NULL), fMultiSSRCReceptionEnabled(False),
    fCurPacketSSRC(0) {
}

H264VideoRTPSource::~H264VideoRTPSource() {
  delete fMultiSSRCState;
}

void H264VideoRTPSource::enableMultiSSRCReception(Boolean enable) {
  if (enable == fMultiSSRCReceptionEnabled) return;

  if (isCurrentlyAwaitingData()) {
    envir() << "H264VideoRTPSource::enableMultiSSRCReception(): must be called before reading begins; ignored\n";
    return;
  }

  fMultiSSRCReceptionEnabled = enable;
  if (enable) {
    if (fMultiSSRCState == NULL) fMultiSSRCState = new H264MultiSSRCState(*this);
  } else {
    delete fMultiSSRCState;
    fMultiSSRCState = NULL;
  }
}

Boolean H264VideoRTPSource
::processSpecialHeader(BufferedPacket* packet,
                       unsigned& resultSpecialHeaderSize) {
  unsigned char* headerStart = packet->data();
  unsigned packetSize = packet->dataSize();
  unsigned numBytesToSkip;

  // Check the 'nal_unit_type' for special 'aggregation' or 'fragmentation' packets:
  if (packetSize < 1) return False;
  fCurPacketNALUnitType = (headerStart[0]&0x1F);
  switch (fCurPacketNALUnitType) {
  case 24: { // STAP-A
    numBytesToSkip = 1; // discard the type byte
    break;
  }
  case 25: case 26: case 27: { // STAP-B, MTAP16, or MTAP24
    numBytesToSkip = 3; // discard the type byte, and the initial DON
    break;
  }
  case 28: case 29: { // // FU-A or FU-B
    // For these NALUs, the first two bytes are the FU indicator and the FU header.
    // If the start bit is set, we reconstruct the original NAL header into byte 1:
    if (packetSize < 2) return False;
    unsigned char startBit = headerStart[1]&0x80;
    unsigned char endBit = headerStart[1]&0x40;
    if (startBit) {
      fCurrentPacketBeginsFrame = True;

      headerStart[1] = (headerStart[0]&0xE0)|(headerStart[1]&0x1F);
      numBytesToSkip = 1;
    } else {
      // The start bit is not set, so we skip both the FU indicator and header:
      fCurrentPacketBeginsFrame = False;
      numBytesToSkip = 2;
    }
    fCurrentPacketCompletesFrame = (endBit != 0);
    break;
  }
  default: {
    // This packet contains one complete NAL unit:
    fCurrentPacketBeginsFrame = fCurrentPacketCompletesFrame = True;
    numBytesToSkip = 0;
    break;
  }
  }

  resultSpecialHeaderSize = numBytesToSkip;
  return True;
}

char const* H264VideoRTPSource::MIMEtype() const {
  return "video/H264";
}

void H264VideoRTPSource::doGetNextFrame() {
  if (!fMultiSSRCReceptionEnabled) {
    MultiFramedRTPSource::doGetNextFrame();
    return;
  }

  fMultiSSRCState->attemptDelivery();
}

void H264VideoRTPSource::doStopGettingFrames() {
  if (!fMultiSSRCReceptionEnabled) {
    MultiFramedRTPSource::doStopGettingFrames();
    return;
  }

  envir().taskScheduler().unscheduleDelayedTask(nextTask());
  fMultiSSRCState->reset(); // drop fragments, reorder queues and ready NALs
}

void H264VideoRTPSource::setPacketReorderingThresholdTime(unsigned uSeconds) {
  if (fMultiSSRCReceptionEnabled && fMultiSSRCState != NULL) {
    fMultiSSRCState->setThresholdTime(uSeconds);
  }
  MultiFramedRTPSource::setPacketReorderingThresholdTime(uSeconds);
}


////////// H264ReadyNAL implementation //////////

H264ReadyNAL::H264ReadyNAL(u_int32_t ssrc, unsigned char* data, unsigned size,
			   u_int16_t rtpSeqNo, u_int32_t rtpTimestamp,
			   struct timeval presentationTime,
			   Boolean hasBeenSyncedUsingRTCP,
			   Boolean rtpMarkerBit)
  : fNext(NULL), fSSRC(ssrc), fData(data), fSize(size),
    fRTPSeqNo(rtpSeqNo), fRTPTimestamp(rtpTimestamp),
    fPresentationTime(presentationTime),
    fHasBeenSyncedUsingRTCP(hasBeenSyncedUsingRTCP),
    fRTPMarkerBit(rtpMarkerBit) {
}

H264ReadyNAL::~H264ReadyNAL() {
  delete[] fData;
  delete fNext;
}


////////// H264Packet implementation //////////

H264Packet::H264Packet(u_int32_t ssrc, u_int16_t seqNo, u_int32_t rtpTimestamp,
		       struct timeval presentationTime,
		       Boolean hasBeenSyncedUsingRTCP, Boolean rtpMarkerBit,
		       struct timeval timeReceived,
		       unsigned char const* payload, unsigned payloadSize)
  : fNext(NULL), fSSRC(ssrc), fSeqNo(seqNo), fRTPTimestamp(rtpTimestamp),
    fPresentationTime(presentationTime),
    fHasBeenSyncedUsingRTCP(hasBeenSyncedUsingRTCP),
    fRTPMarkerBit(rtpMarkerBit), fTimeReceived(timeReceived),
    fPayload(NULL), fPayloadSize(payloadSize) {
  fPayload = new unsigned char[payloadSize];
  memmove(fPayload, payload, payloadSize);
}

H264Packet::~H264Packet() {
  delete[] fPayload;
}


////////// H264AssembledNAL implementation //////////

H264AssembledNAL::H264AssembledNAL()
  : fSSRC(0), fStartSeqNo(0), fEndSeqNo(0), fRTPTimestamp(0),
    fHasBeenSyncedUsingRTCP(False), fRTPMarkerBit(False), fCorrupt(False),
    fBuf(NULL), fSize(0), fCapacity(0) {
  fPresentationTime.tv_sec = fPresentationTime.tv_usec = 0;
}

H264AssembledNAL::~H264AssembledNAL() {
  delete[] fBuf;
}

void H264AssembledNAL::reset() {
  delete[] fBuf;
  fBuf = NULL;
  fSize = fCapacity = 0;
  fCorrupt = False;
}

void H264AssembledNAL::begin(u_int32_t ssrc, u_int16_t startSeqNo,
			     u_int32_t rtpTimestamp,
			     struct timeval presentationTime,
			     Boolean hasBeenSyncedUsingRTCP,
			     unsigned char nalHeaderByte,
			     unsigned char const* firstFragment,
			     unsigned firstFragmentSize) {
  reset();
  fSSRC = ssrc;
  fStartSeqNo = fEndSeqNo = startSeqNo;
  fRTPTimestamp = rtpTimestamp;
  fPresentationTime = presentationTime;
  fHasBeenSyncedUsingRTCP = hasBeenSyncedUsingRTCP;
  fRTPMarkerBit = False;

  unsigned const needed = 1 + firstFragmentSize;
  fCapacity = needed < 65536 ? 65536 : needed;
  fBuf = new unsigned char[fCapacity];
  fBuf[0] = nalHeaderByte;
  fSize = 1;
  if (firstFragmentSize > 0) append(firstFragment, firstFragmentSize);
}

Boolean H264AssembledNAL::append(unsigned char const* fragment,
				 unsigned fragmentSize) {
  if (fBuf == NULL) return False;
  if (fSize + fragmentSize > fCapacity) {
    unsigned newCapacity = fCapacity;
    while (newCapacity < fSize + fragmentSize) newCapacity *= 2;
    unsigned char* newBuf = new unsigned char[newCapacity];
    memmove(newBuf, fBuf, fSize);
    delete[] fBuf;
    fBuf = newBuf;
    fCapacity = newCapacity;
  }
  memmove(&fBuf[fSize], fragment, fragmentSize);
  fSize += fragmentSize;
  return True;
}

unsigned char* H264AssembledNAL::takeBuffer(unsigned& size) {
  unsigned char* result = fBuf;
  size = fSize;
  fBuf = NULL;
  reset();
  return result;
}


////////// H264SSRCStream implementation //////////

H264SSRCStream::H264SSRCStream(u_int32_t ssrc)
  : fSSRC(ssrc), fNext(NULL),
    fHeadPacket(NULL), fTailPacket(NULL),
    fHaveSeenFirstPacket(False), fFirstDelivery(True),
    fNextExpectedSeqNo(0), fFUA(NULL) {
}

H264SSRCStream::~H264SSRCStream() {
  reset();
}

void H264SSRCStream::reset() {
  delete fHeadPacket; // deletes the whole linked list
  fHeadPacket = fTailPacket = NULL;
  delete fFUA;
  fFUA = NULL;
  fHaveSeenFirstPacket = False;
  fFirstDelivery = True;
  fNextExpectedSeqNo = 0;
}

Boolean H264SSRCStream::storePacket(H264Packet* packet) {
  if (!fHaveSeenFirstPacket) {
    fNextExpectedSeqNo = packet->fSeqNo; // initialization
    fHaveSeenFirstPacket = True;
  }

  // Ignore packets older than the sequence number we're looking for:
  if (seqNumLT(packet->fSeqNo, fNextExpectedSeqNo)) return False;

  if (fTailPacket == NULL) {
    // Common case: empty queue; this packet becomes the only one:
    packet->fNext = NULL;
    fHeadPacket = fTailPacket = packet;
    return True;
  }

  if (seqNumLT(fTailPacket->fSeqNo, packet->fSeqNo)) {
    // Common case: in order; append at the tail:
    packet->fNext = NULL;
    fTailPacket->fNext = packet;
    fTailPacket = packet;
    return True;
  }

  if (packet->fSeqNo == fTailPacket->fSeqNo) {
    // Duplicate packet:
    return False;
  }

  // Rare case: out-of-order packet; find its place:
  H264Packet* beforePtr = NULL;
  H264Packet* afterPtr = fHeadPacket;
  while (afterPtr != NULL) {
    if (seqNumLT(packet->fSeqNo, afterPtr->fSeqNo)) break;
    if (packet->fSeqNo == afterPtr->fSeqNo) {
      // Duplicate packet:
      return False;
    }
    beforePtr = afterPtr;
    afterPtr = afterPtr->fNext;
  }

  packet->fNext = afterPtr;
  if (beforePtr == NULL) {
    fHeadPacket = packet;
  } else {
    beforePtr->fNext = packet;
  }
  return True;
}

H264Packet* H264SSRCStream
::takeDuePacket(unsigned thresholdTimeUSeconds, Boolean& packetLossPreceded) {
  if (fHeadPacket == NULL) return NULL;

  packetLossPreceded = False;
  if (fHeadPacket->fSeqNo == fNextExpectedSeqNo) {
    if (fFirstDelivery) packetLossPreceded = True; // parity with the single-SSRC receiver
  } else {
    // We're still missing earlier packets.  Wait until the reordering
    // threshold for the head packet has elapsed before giving up on them:
    Boolean thresholdExceeded;
    if (thresholdTimeUSeconds == 0) {
      thresholdExceeded = True;
    } else {
      struct timeval timeNow;
      gettimeofday(&timeNow, NULL);
      unsigned uSecondsSinceReceived
	= (timeNow.tv_sec - fHeadPacket->fTimeReceived.tv_sec)*1000000
	+ (timeNow.tv_usec - fHeadPacket->fTimeReceived.tv_usec);
      thresholdExceeded = uSecondsSinceReceived > thresholdTimeUSeconds;
    }
    if (!thresholdExceeded) return NULL;

    // Give up on the missing packets; they count as lost:
    fNextExpectedSeqNo = fHeadPacket->fSeqNo;
    packetLossPreceded = True;
  }

  fFirstDelivery = False;
  H264Packet* packet = fHeadPacket;
  fHeadPacket = packet->fNext;
  if (fHeadPacket == NULL) fTailPacket = NULL;
  packet->fNext = NULL;
  fNextExpectedSeqNo = (u_int16_t)(packet->fSeqNo + 1);
  return packet;
}


////////// H264MultiSSRCState implementation //////////

#define H264_MAX_RTP_PACKET_SIZE 65536

H264MultiSSRCState
::H264MultiSSRCState(H264VideoRTPSource& source)
  : fSource(source), fStreams(NULL),
    fReadyHead(NULL), fReadyTail(NULL),
    fThresholdTime(100000), fAreDoingNetworkReads(False),
    fDeliveryPending(False),
    fReadBuffer(new unsigned char[H264_MAX_RTP_PACKET_SIZE]) {
}

H264MultiSSRCState::~H264MultiSSRCState() {
  reset();
  delete[] fReadBuffer;
}

void H264MultiSSRCState::reset() {
  while (fStreams != NULL) {
    H264SSRCStream* stream = fStreams;
    fStreams = stream->fNext;
    stream->fNext = NULL;
    delete stream;
  }
  delete fReadyHead;
  fReadyHead = fReadyTail = NULL;
  fDeliveryPending = False;

  if (fAreDoingNetworkReads) {
    fSource.fRTPInterface.stopNetworkReading();
    fAreDoingNetworkReads = False;
  }
}

H264SSRCStream* H264MultiSSRCState::lookupOrCreateStream(u_int32_t ssrc) {
  H264SSRCStream* stream = fStreams;
  while (stream != NULL) {
    if (stream->fSSRC == ssrc) return stream;
    stream = stream->fNext;
  }

  stream = new H264SSRCStream(ssrc);
  stream->fNext = fStreams;
  fStreams = stream;
  return stream;
}

void H264MultiSSRCState
::appendReadyNAL(u_int32_t ssrc, unsigned char* data, unsigned size,
		 u_int16_t rtpSeqNo, u_int32_t rtpTimestamp,
		 struct timeval presentationTime,
		 Boolean hasBeenSyncedUsingRTCP, Boolean rtpMarkerBit) {
  H264ReadyNAL* nal
    = new H264ReadyNAL(ssrc, data, size, rtpSeqNo, rtpTimestamp,
		       presentationTime, hasBeenSyncedUsingRTCP, rtpMarkerBit);
  if (fReadyTail == NULL) {
    fReadyHead = fReadyTail = nal;
  } else {
    fReadyTail->fNext = nal;
    fReadyTail = nal;
  }
}

void H264MultiSSRCState::discardIncompleteFUA(H264SSRCStream& stream) {
  if (stream.fFUA != NULL) {
    stream.fFUA->reset(); // an incomplete FU-A must never become a NAL unit
    delete stream.fFUA;
    stream.fFUA = NULL;
  }
}

void H264MultiSSRCState
::processSingleNAL(H264SSRCStream& stream, H264Packet* packet,
		   unsigned char const* nal, unsigned nalSize) {
  // A complete NAL unit starts a new frame; any FU-A that was still being
  // reassembled can never complete, so drop it:
  discardIncompleteFUA(stream);

  unsigned char* data = new unsigned char[nalSize];
  memmove(data, nal, nalSize);
  appendReadyNAL(stream.fSSRC, data, nalSize, packet->fSeqNo,
		 packet->fRTPTimestamp, packet->fPresentationTime,
		 packet->fHasBeenSyncedUsingRTCP, packet->fRTPMarkerBit);
}

void H264MultiSSRCState
::processSTAP_A(H264SSRCStream& stream, H264Packet* packet) {
  // A STAP-A is a complete frame too, so an unfinished FU-A is abandoned:
  discardIncompleteFUA(stream);

  unsigned char const* ptr = packet->fPayload + 1; // skip the STAP-A NAL header
  unsigned remaining = packet->fPayloadSize - 1;

  // NAL units stay in their in-packet order; every NAL inherits the
  // metadata of the RTP packet that carried it:
  while (remaining >= 2) {
    unsigned nalSize = (ptr[0]<<8)|ptr[1];
    ptr += 2; remaining -= 2;
    if (nalSize > remaining) break; // malformed; keep what we parsed so far

    unsigned char* data = new unsigned char[nalSize];
    memmove(data, ptr, nalSize);
    appendReadyNAL(stream.fSSRC, data, nalSize, packet->fSeqNo,
		   packet->fRTPTimestamp, packet->fPresentationTime,
		   packet->fHasBeenSyncedUsingRTCP, packet->fRTPMarkerBit);
    ptr += nalSize; remaining -= nalSize;
  }
}

void H264MultiSSRCState
::processFUA(H264SSRCStream& stream, H264Packet* packet,
	     Boolean packetLossPreceded) {
  if (packet->fPayloadSize < 2) return;
  unsigned char fuIndicator = packet->fPayload[0];
  unsigned char fuHeader = packet->fPayload[1];
  Boolean startBit = (fuHeader&0x80) != 0;
  Boolean endBit = (fuHeader&0x40) != 0;
  unsigned char const* fragment = packet->fPayload + 2;
  unsigned fragmentSize = packet->fPayloadSize - 2;

  if (startBit) {
    // (Re)start reassembly.  Reconstruct the original NAL header byte from
    // the FU indicator and the FU header's type field:
    if (stream.fFUA == NULL) stream.fFUA = new H264AssembledNAL;
    unsigned char nalHeaderByte = (fuIndicator&0xE0)|(fuHeader&0x1F);
    stream.fFUA->begin(stream.fSSRC, packet->fSeqNo, packet->fRTPTimestamp,
		       packet->fPresentationTime,
		       packet->fHasBeenSyncedUsingRTCP, nalHeaderByte,
		       fragment, fragmentSize);
    if (endBit) {
      // Legal edge case: the whole NAL unit is one start+end FU-A packet:
      unsigned size;
      unsigned char* data = stream.fFUA->takeBuffer(size);
      appendReadyNAL(stream.fSSRC, data, size, packet->fSeqNo,
		     packet->fRTPTimestamp, packet->fPresentationTime,
		     packet->fHasBeenSyncedUsingRTCP, packet->fRTPMarkerBit);
      delete stream.fFUA;
      stream.fFUA = NULL;
    }
    return;
  }

  // Continuation (middle or end) fragment:
  if (stream.fFUA == NULL) {
    // The start fragment is missing; this fragment cannot be part of a
    // valid NAL unit.  Drop it and wait for the next start or a complete NAL.
    return;
  }
  if (packetLossPreceded) {
    // A gap in the sequence means a middle fragment is gone; the NAL unit
    // being assembled is unusable:
    stream.fFUA->markCorrupt();
  }

  if (endBit) {
    if (!stream.fFUA->fCorrupt) {
      stream.fFUA->append(fragment, fragmentSize);
      stream.fFUA->fEndSeqNo = packet->fSeqNo;
      // Timestamp/presentation time come from the start fragment;
      // sequence number and marker bit come from the end fragment:
      u_int32_t nalRTPTimestamp = stream.fFUA->fRTPTimestamp;
      struct timeval nalPresentationTime = stream.fFUA->fPresentationTime;
      Boolean nalSyncedUsingRTCP = stream.fFUA->fHasBeenSyncedUsingRTCP;
      unsigned size;
      unsigned char* data = stream.fFUA->takeBuffer(size);
      appendReadyNAL(stream.fSSRC, data, size, packet->fSeqNo,
		     nalRTPTimestamp, nalPresentationTime,
		     nalSyncedUsingRTCP, packet->fRTPMarkerBit);
    }
    delete stream.fFUA;
    stream.fFUA = NULL;
  } else if (!stream.fFUA->fCorrupt) {
    stream.fFUA->append(fragment, fragmentSize);
    stream.fFUA->fEndSeqNo = packet->fSeqNo;
  }
}

void H264MultiSSRCState
::processPacket(H264SSRCStream& stream, H264Packet* packet,
		Boolean packetLossPreceded) {
  if (packet->fPayloadSize < 1) return;
  unsigned char nalUnitType = packet->fPayload[0]&0x1F;

  switch (nalUnitType) {
  case 24: { // STAP-A
    processSTAP_A(stream, packet);
    break;
  }
  case 28: { // FU-A
    processFUA(stream, packet, packetLossPreceded);
    break;
  }
  case 25: case 26: case 27: case 29: {
    // STAP-B, MTAP16/24 and FU-B are not supported in multi-SSRC mode:
    discardIncompleteFUA(stream);
    break;
  }
  default: { // single NAL unit (types 1-23)
    processSingleNAL(stream, packet, packet->fPayload, packet->fPayloadSize);
    break;
  }
  }
}

void H264MultiSSRCState::drainStream(H264SSRCStream& stream) {
  Boolean packetLossPreceded;
  H264Packet* packet;
  while ((packet = stream.takeDuePacket(fThresholdTime, packetLossPreceded))
	 != NULL) {
    processPacket(stream, packet, packetLossPreceded);
    delete packet;
  }
}

void H264MultiSSRCState::ingestPacket(H264Packet* packet) {
  H264SSRCStream& stream = *lookupOrCreateStream(packet->fSSRC);
  if (!stream.storePacket(packet)) {
    delete packet; // duplicate or excessively delayed
    return;
  }
  drainStream(stream);

  // Other quiet sources may have packets whose reordering threshold has now
  // elapsed; give those a chance to make progress too:
  H264SSRCStream* other = fStreams;
  while (other != NULL) {
    if (other != &stream) drainStream(*other);
    other = other->fNext;
  }
}

void H264MultiSSRCState
::handleIncomingDatagram(unsigned char* datagram, unsigned datagramSize,
			 struct sockaddr_storage const& fromAddress) {
  // RTP header validation mirrors MultiFramedRTPSource::networkReadHandler1().
  if (datagramSize < 12) return;
  unsigned char* ptr = datagram;
  unsigned rtpHdr = ntohl(*(u_int32_t*)ptr); ptr += 4;
  if ((rtpHdr&0xC0000000) != 0x80000000) return; // bad RTP version
  Boolean rtpMarkerBit = (rtpHdr&0x00800000) != 0;
  unsigned char rtpPayloadType = (unsigned char)((rtpHdr&0x007F0000)>>16);
  if (rtpPayloadType != fSource.rtpPayloadFormat()) {
    RTCPInstance* multiplexedRTCP = fSource.multiplexedRTCPInstance();
    if (multiplexedRTCP != NULL
	&& rtpPayloadType >= 64 && rtpPayloadType <= 95) {
      multiplexedRTCP->injectReport(datagram, datagramSize, fromAddress);
    }
    return;
  }

  u_int32_t rtpTimestamp = ntohl(*(u_int32_t*)ptr); ptr += 4;
  u_int32_t rtpSSRC = ntohl(*(u_int32_t*)ptr); ptr += 4;

  // Skip CSRC identifiers:
  unsigned cc = (rtpHdr>>24)&0x0F;
  if ((unsigned)(ptr - datagram) + cc*4 > datagramSize) return;
  ptr += cc*4;

  // Skip an optional header extension:
  if (rtpHdr&0x10000000) {
    if ((unsigned)(ptr - datagram) + 4 > datagramSize) return;
    unsigned extHdr = ntohl(*(u_int32_t*)ptr); ptr += 4;
    unsigned remExtSize = 4*(extHdr&0xFFFF);
    if ((unsigned)(ptr - datagram) + remExtSize > datagramSize) return;
    ptr += remExtSize;
  }

  unsigned char* payload = ptr;
  unsigned payloadSize = (unsigned)(datagram + datagramSize - ptr);

  // Discard padding:
  if (rtpHdr&0x20000000) {
    if (payloadSize == 0) return;
    unsigned numPaddingBytes = payload[payloadSize-1];
    if (numPaddingBytes > payloadSize) return;
    payloadSize -= numPaddingBytes;
  }
  if (payloadSize == 0) return;

  u_int16_t rtpSeqNo = (u_int16_t)(rtpHdr&0xFFFF);
  Boolean usableInJitterCalculation
    = fSource.packetIsUsableInJitterCalculation(payload, payloadSize);
  struct timeval presentationTime;
  Boolean hasBeenSyncedUsingRTCP;
  // Reception statistics (including RTCP clock synchronization) remain
  // accumulated per SSRC:
  fSource.receptionStatsDB()
    .noteIncomingPacket(rtpSSRC, rtpSeqNo, rtpTimestamp,
			fSource.timestampFrequency(),
			usableInJitterCalculation, presentationTime,
			hasBeenSyncedUsingRTCP, payloadSize);

  struct timeval timeNow;
  gettimeofday(&timeNow, NULL);
  H264Packet* packet
    = new H264Packet(rtpSSRC, rtpSeqNo, rtpTimestamp, presentationTime,
		     hasBeenSyncedUsingRTCP, rtpMarkerBit, timeNow,
		     payload, payloadSize);
  ingestPacket(packet);
}

void H264MultiSSRCState
::networkReadHandler(H264MultiSSRCState* state, int /*mask*/) {
  state->networkReadHandler1();
}

void H264MultiSSRCState
::deliveryTask(H264MultiSSRCState* state) {
  state->fSource.nextTask() = NULL;
  state->fDeliveryPending = False;
  // Deliver the NAL unit that was already loaded into the client's buffer;
  // the client's callback will re-arm, which drains any further ready NALs:
  FramedSource::afterGetting(&state->fSource);
}

void H264MultiSSRCState::networkReadHandler1() {
  struct sockaddr_storage fromAddress;
  int tcpSocketNum; // unused
  unsigned char tcpStreamChannelId; // unused
  Boolean packetReadWasIncomplete = False;
  unsigned numBytesRead;
  if (!fSource.fRTPInterface
      .handleRead(fReadBuffer, H264_MAX_RTP_PACKET_SIZE, numBytesRead,
		  fromAddress, tcpSocketNum, tcpStreamChannelId,
		  packetReadWasIncomplete)) {
    return;
  }
  if (packetReadWasIncomplete) return; // UDP datagrams always fit

  handleIncomingDatagram(fReadBuffer, numBytesRead, fromAddress);
  attemptDelivery();
}

void H264MultiSSRCState::attemptDelivery() {
  if (!fAreDoingNetworkReads) {
    fAreDoingNetworkReads = True;
    TaskScheduler::BackgroundHandlerProc* handler
      = (TaskScheduler::BackgroundHandlerProc*)&networkReadHandler;
    fSource.fRTPInterface.startNetworkReading(handler);
  }

  if (!fSource.isCurrentlyAwaitingData()) return;

  // A delivery scheduled via the event loop is already in flight; it will call
  // us back, so don't deliver in line on top of it:
  if (fDeliveryPending) return;

  // Let any stream whose threshold has elapsed make progress first:
  H264SSRCStream* stream = fStreams;
  while (stream != NULL) {
    drainStream(*stream);
    stream = stream->fNext;
  }

  H264ReadyNAL* nal = fReadyHead;
  if (nal == NULL) return; // wait for more packets; the client stays pending

  fReadyHead = nal->fNext;
  if (fReadyHead == NULL) fReadyTail = NULL;
  nal->fNext = NULL;

  // Deliver the NAL unit into the client's buffer:
  unsigned frameSize = nal->fSize;
  if (frameSize > fSource.fMaxSize) {
    fSource.fNumTruncatedBytes = frameSize - fSource.fMaxSize;
    frameSize = fSource.fMaxSize;
  } else {
    fSource.fNumTruncatedBytes = 0;
  }
  memmove(fSource.fTo, nal->fData, frameSize);
  fSource.fFrameSize = nal->fSize;
  fSource.fPresentationTime = nal->fPresentationTime;
  fSource.fDurationInMicroseconds = 0;
  fSource.fCurPacketRTPSeqNum = nal->fRTPSeqNo;
  fSource.fCurPacketRTPTimestamp = nal->fRTPTimestamp;
  fSource.fCurPacketMarkerBit = nal->fRTPMarkerBit;
  fSource.fCurPacketHasBeenSynchronizedUsingRTCP
    = nal->fHasBeenSyncedUsingRTCP;
  fSource.fLastReceivedSSRC = nal->fSSRC;
  fSource.fCurPacketSSRC = nal->fSSRC;

  Boolean moreAreReady = fReadyHead != NULL;
  delete nal;

  if (fSource.fNumTruncatedBytes > 0) {
    fSource.envir()
      << "H264VideoRTPSource (multi-SSRC): The received NAL unit size exceeds the client's buffer size ("
      << fSource.fMaxSize << ").  "
      << fSource.fNumTruncatedBytes << " bytes of trailing data will be dropped!\n";
  }

  if (moreAreReady) {
    // Return to the event loop between deliveries to avoid deep recursion.
    // fDeliveryPending makes sure no other caller delivers the next NAL in
    // line before this scheduled task runs:
    fDeliveryPending = True;
    fSource.nextTask()
      = fSource.envir().taskScheduler().scheduleDelayedTask
      (0, (TaskFunc*)deliveryTask, this);
  } else {
    FramedSource::afterGetting(&fSource);
  }
}


////////// H264BufferedPacket and H264BufferedPacketFactory implementation //////////

H264BufferedPacket::H264BufferedPacket(H264VideoRTPSource& ourSource)
  : fOurSource(ourSource) {
}

H264BufferedPacket::~H264BufferedPacket() {
}

unsigned H264BufferedPacket
::nextEnclosedFrameSize(unsigned char*& framePtr, unsigned dataSize) {
  unsigned resultNALUSize = 0; // if an error occurs

  switch (fOurSource.fCurPacketNALUnitType) {
  case 24: case 25: { // STAP-A or STAP-B
    // The first two bytes are NALU size:
    if (dataSize < 2) break;
    resultNALUSize = (framePtr[0]<<8)|framePtr[1];
    framePtr += 2;
    break;
  }
  case 26: { // MTAP16
    // The first two bytes are NALU size.  The next three are the DOND and TS offset:
    if (dataSize < 5) break;
    resultNALUSize = (framePtr[0]<<8)|framePtr[1];
    framePtr += 5;
    break;
  }
  case 27: { // MTAP24
    // The first two bytes are NALU size.  The next four are the DOND and TS offset:
    if (dataSize < 6) break;
    resultNALUSize = (framePtr[0]<<8)|framePtr[1];
    framePtr += 6;
    break;
  }
  default: {
    // Common case: We use the entire packet data:
    return dataSize;
  }
  }

  return (resultNALUSize <= dataSize) ? resultNALUSize : dataSize;
}

BufferedPacket* H264BufferedPacketFactory
::createNewPacket(MultiFramedRTPSource* ourSource) {
  return new H264BufferedPacket((H264VideoRTPSource&)(*ourSource));
}


SPropRecord* parseSPropParameterSets(char const* sPropParameterSetsStr,
                                     // result parameter:
                                     unsigned& numSPropRecords) {
  // Make a copy of the input string, so we can replace the commas with '\0's:
  char* inStr = strDup(sPropParameterSetsStr);
  if (inStr == NULL) {
    numSPropRecords = 0;
    return NULL;
  }

  // Count the number of commas (and thus the number of parameter sets):
  numSPropRecords = 1;
  char* s;
  for (s = inStr; *s != '\0'; ++s) {
    if (*s == ',') {
      ++numSPropRecords;
      *s = '\0';
    }
  }

  // Allocate and fill in the result array:
  SPropRecord* resultArray = new SPropRecord[numSPropRecords];
  s = inStr;
  for (unsigned i = 0; i < numSPropRecords; ++i) {
    resultArray[i].sPropBytes = base64Decode(s, resultArray[i].sPropLength);
    s += strlen(s) + 1;
  }

  delete[] inStr;
  return resultArray;
}
