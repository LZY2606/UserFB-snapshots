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
// RTP source for a common kind of payload format: Those which pack multiple,
// complete codec frames (as many as possible) into each RTP packet.
// C++ header

#ifndef _MULTI_FRAMED_RTP_SOURCE_HH
#define _MULTI_FRAMED_RTP_SOURCE_HH

#ifndef _RTP_SOURCE_HH
#include "RTPSource.hh"
#endif

class BufferedPacket; // forward
class BufferedPacketFactory; // forward

class MultiFramedRTPSource: public RTPSource {
protected:
  MultiFramedRTPSource(UsageEnvironment& env, Groupsock* RTPgs,
		       unsigned char rtpPayloadFormat,
		       unsigned rtpTimestampFrequency,
		       BufferedPacketFactory* packetFactory = NULL);
      // virtual base class
  virtual ~MultiFramedRTPSource();

  virtual Boolean processSpecialHeader(BufferedPacket* packet,
				       unsigned& resultSpecialHeaderSize);
      // Subclasses redefine this to handle any special, payload format
      // specific header that follows the RTP header.

  virtual Boolean packetIsUsableInJitterCalculation(unsigned char* packet,
						    unsigned packetSize);
      // The default implementation returns True, but this can be redefined

  // RTP retransmission (RFC 4588) reception.  See RTPSource.hh for the contract.  This class
  // implements it for every payload format that uses the standard RTP header + reordering buffer:
  // a packet whose payload type AND SSRC match the configured RTX pair is accepted, its two-byte
  // OSN replaces the primary sequence number, and it enters the same reordering/framing path.
  //
  // The OSN substitution is what makes recovery work at all: the primary packet that was lost left
  // a gap in the primary sequence space, and the reordering buffer's "next expected" cursor is a
  // function of THAT space.  Feeding the RTX packet with its own outer sequence number (a separate
  // space entirely) would either be discarded as "too old" or advance the wrong cursor.
  virtual Boolean enableRTPRTX(unsigned char rtxPayloadFormat,
			       u_int32_t primarySSRC, u_int32_t rtxSSRC);
  virtual Boolean rtxRecoveryEnabled() const { return fRTXPayloadFormat != 0xFF; }
  virtual u_int32_t rtxSSRC() const { return fRTXSSRC; }
  virtual Boolean rtxPrimaryPacketSeen() const { return fRTXPrimaryPacketSeen; }
  virtual RTPReceptionStatsDB* rtxReceptionStatsDB() const { return fRTXReceptionStatsDB; }

protected:
  Boolean fCurrentPacketBeginsFrame;
  Boolean fCurrentPacketCompletesFrame;

protected:
  // redefined virtual functions:
  virtual void doGetNextFrame();
  virtual void doStopGettingFrames();

private:
  // redefined virtual functions:
  virtual void setPacketReorderingThresholdTime(unsigned uSeconds);

private:
  void reset();
  void doGetNextFrame1();

  static void networkReadHandler(MultiFramedRTPSource* source, int /*mask*/);
  void networkReadHandler1();

  // Result of classifying one incoming datagram in "networkReadHandler1()":
  enum IncomingPacketClass {
    PACKET_REJECT,           // not a usable RTP packet (bad header, wrong PT/SSRC, truncated, ...)
    PACKET_PRIMARY,          // a normal packet for this subsession's primary stream
    PACKET_RTX_RECOVERY      // a retransmission we should feed through as a primary packet
  };
  IncomingPacketClass classifyIncomingPacket(BufferedPacket* bPacket,
					     unsigned rtpHdr, unsigned rtpSSRC,
					     unsigned& rtpSeqNo);
      // Inspects the post-header payload (CSRCs, extension and padding already removed) and, for an
      // accepted retransmission, replaces the outer sequence number with the embedded OSN and skips
      // the two OSN bytes so that the payload starts at the original codec data.

  Boolean fAreDoingNetworkReads;
  BufferedPacket* fPacketReadInProgress;
  Boolean fNeedDelivery;
  Boolean fPacketLossInFragmentedFrame;
  unsigned char* fSavedTo;
  unsigned fSavedMaxSize;

  // A buffer to (optionally) hold incoming pkts that have been reorderered
  class ReorderingPacketBuffer* fReorderingBuffer;

  // RTP retransmission (RFC 4588) state.  "fRTXPayloadFormat == 0xFF" means RTX is not enabled.
  unsigned char fRTXPayloadFormat;
  u_int32_t fRTXPrimarySSRC;
  u_int32_t fRTXSSRC;
  // We accept a retransmission only once the primary SSRC has delivered a valid original packet
  // for this FID.  Before that, there is no primary stream to repair and an RTX packet cannot be
  // mapped to a presentation time (its OSN alone does not establish the synchronization base).
  Boolean fRTXPrimaryPacketSeen;
  // Network reception statistics for the RTX SSRC, on the RTX SSRC's own outer sequence numbers.
  // Kept apart from the primary source's stats DB on purpose: see RTPSource.hh.
  RTPReceptionStatsDB* fRTXReceptionStatsDB;
};


// A 'packet data' class that's used to implement the above.
// Note that this can be subclassed - if desired - to redefine
// "nextEnclosedFrameParameters()".

class BufferedPacket {
public:
  BufferedPacket();
  virtual ~BufferedPacket();

  Boolean hasUsableData() const { return fTail > fHead; }
  unsigned useCount() const { return fUseCount; }

  Boolean fillInData(RTPInterface& rtpInterface, struct sockaddr_storage& fromAddress, Boolean& packetReadWasIncomplete);
  void assignMiscParams(unsigned short rtpSeqNo, unsigned rtpTimestamp,
			struct timeval presentationTime,
			Boolean hasBeenSyncedUsingRTCP,
			Boolean rtpMarkerBit, struct timeval timeReceived);
  void skip(unsigned numBytes); // used to skip over an initial header
  void removePadding(unsigned numBytes); // used to remove trailing bytes
  void appendData(unsigned char* newData, unsigned numBytes);
  void use(unsigned char* to, unsigned toSize,
	   unsigned& bytesUsed, unsigned& bytesTruncated,
	   unsigned short& rtpSeqNo, unsigned& rtpTimestamp,
	   struct timeval& presentationTime,
	   Boolean& hasBeenSyncedUsingRTCP, Boolean& rtpMarkerBit);

  BufferedPacket*& nextPacket() { return fNextPacket; }

  unsigned short rtpSeqNo() const { return fRTPSeqNo; }
  struct timeval const& timeReceived() const { return fTimeReceived; }

  unsigned char* data() const { return &fBuf[fHead]; }
  unsigned dataSize() const { return fTail-fHead; }
  Boolean rtpMarkerBit() const { return fRTPMarkerBit; }
  Boolean& isFirstPacket() { return fIsFirstPacket; }
  unsigned bytesAvailable() const { return fPacketSize - fTail; }

protected:
  virtual void reset();
  virtual unsigned nextEnclosedFrameSize(unsigned char*& framePtr,
					 unsigned dataSize);
      // The above function has been deprecated.  Instead, new subclasses should use:
  virtual void getNextEnclosedFrameParameters(unsigned char*& framePtr,
					      unsigned dataSize,
					      unsigned& frameSize,
					      unsigned& frameDurationInMicroseconds);

  unsigned fPacketSize;
  unsigned char* fBuf;
  unsigned fHead;
  unsigned fTail;

private:
  BufferedPacket* fNextPacket; // used to link together packets

  unsigned fUseCount;
  unsigned short fRTPSeqNo;
  unsigned fRTPTimestamp;
  struct timeval fPresentationTime; // corresponding to "fRTPTimestamp"
  Boolean fHasBeenSyncedUsingRTCP;
  Boolean fRTPMarkerBit;
  Boolean fIsFirstPacket;
  struct timeval fTimeReceived;
};

// A 'factory' class for creating "BufferedPacket" objects.
// If you want to subclass "BufferedPacket", then you'll also
// want to subclass this, to redefine createNewPacket()

class BufferedPacketFactory {
public:
  BufferedPacketFactory();
  virtual ~BufferedPacketFactory();

  virtual BufferedPacket* createNewPacket(MultiFramedRTPSource* ourSource);
};

#endif
