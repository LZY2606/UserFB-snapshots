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
//
// In-place RTSP transport re-negotiation for an already-SETUP track of a
// plaintext, unicast "OnDemandServerMediaSubsession".
//
// Unlike the legacy repeat-SETUP path (pause -> deleteStream -> getStreamParameters
// -> brand-new source/RTPSink/RTCPInstance), this machinery swaps only the
// *destination* of the existing StreamState: the media source, RTPSink and
// RTCPInstance (and therefore SSRC, RTP sequence numbers, RTP timestamps and
// RTCP statistics) are preserved.
//
// C++ header

#ifndef _TRANSPORT_RECONFIGURATION_HH
#define _TRANSPORT_RECONFIGURATION_HH

#include <sys/socket.h>

#ifndef _ON_DEMAND_SERVER_MEDIA_SUBSESSION_HH
#include "OnDemandServerMediaSubsession.hh"
#endif

// The strictly-validated transport description of a repeat SETUP that is
// eligible for in-place reconfiguration.
struct TransportReconfigParameters {
  Boolean isTCP; // True  <=> "RTP/AVP/TCP" with an explicit interleaved pair
                 // False <=> "RTP/AVP"     with a complete unicast UDP port pair

  // UDP (isTCP == False), host byte order:
  portNumBits clientRTPPortNum;   // nonzero
  portNumBits clientRTCPPortNum;  // nonzero, and != clientRTPPortNum

  // TCP (isTCP == True):
  unsigned char rtpChannelId;  // 0..255
  unsigned char rtcpChannelId; // 0..255, and != rtpChannelId
  int tcpSocketNum;            // the original plaintext RTSP control socket
  TLSState* tlsState;          // the connection's TLS state (its "isNeeded" is False)

  // The RTSP control-connection peer address (used as the UDP media destination
  // address, matching the ordinary SETUP path's use of ClientConnection::fClientAddr).
  struct sockaddr_storage clientAddress;
};

// Parse and strictly validate the "Transport:" header of a repeat SETUP.
//
// The reconfiguration path accepts exactly two shapes:
//   * "RTP/AVP" (optionally with a standalone "unicast" field) plus a complete
//     "client_port=<rtp>-<rtcp>" pair of distinct, nonzero 16-bit ports;
//   * "RTP/AVP/TCP" (optionally with "unicast") plus an explicit
//     "interleaved=<rtpChannel>-<rtcpChannel>" pair of distinct integers in
//     0..255.
//
// Anything else (unknown protocol token such as RTP/SAVP or RAW/RAW/UDP,
// missing/incomplete parameters, zero or equal ports/channels, a "multicast"
// request) is rejected: the caller answers 461 and leaves the existing
// transport running.
//
// Returns True iff "params" was filled with a valid request.  "params" is
// reset before parsing, and its "tcpSocketNum"/"tlsState" fields are left
// untouched (the caller fills those from the live connection).
Boolean parseTransportReconfiguration(char const* fullRequestStr,
                                      TransportReconfigParameters& params);

#endif
