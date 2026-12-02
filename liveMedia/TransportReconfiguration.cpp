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
// In-place transport reconfiguration for OnDemandServerMediaSubsession.
// Implementation of the strict repeat-SETUP transport parser and of the
// destination-swap engine that keeps the original source / RTPSink /
// RTCPInstance alive.

#include "TransportReconfiguration.hh"
#include <GroupsockHelper.hh>

#include <strings.h>
#include <cstring>

////////// Strict transport parsing for the re-negotiation path //////////

// Parse a non-negative decimal integer, requiring the whole string to be
// consumed and the value to fit in "maxValue".  Leading '+'/whitespace are
// not accepted (the caller trims field boundaries only).
static Boolean parseDecimalUnsigned(char const* s, unsigned& result,
                                    unsigned maxValue) {
  if (s == NULL || *s == '\0') return False;
  unsigned value = 0;
  for (char const* p = s; *p != '\0'; ++p) {
    if (*p < '0' || *p > '9') return False;
    value = value * 10 + (unsigned)(*p - '0');
    if (value > maxValue) return False;
  }
  result = value;
  return True;
}

// Parse a "key=a-b" pair (e.g. "client_port=5004-5005" or
// "interleaved=0-1"), with both numbers bounded by "maxValue".
static Boolean parseKeyValuePair(char const* field, char const* key,
                                  unsigned& first, unsigned& second,
                                  unsigned maxValue) {
  size_t const keyLen = strlen(key);
  if (strncmp(field, key, keyLen) != 0 || field[keyLen] != '=') return False;
  char const* value = field + keyLen + 1;
  while (*value == ' ' || *value == '\t') ++value;

  char const* dash = strchr(value, '-');
  if (dash == NULL || dash == value) return False;
  if (strchr(dash + 1, '-') != NULL) return False; // exactly one separator

  char firstBuf[16];
  size_t const firstLen = (size_t)(dash - value);
  if (firstLen == 0 || firstLen >= sizeof firstBuf) return False;
  memcpy(firstBuf, value, firstLen);
  firstBuf[firstLen] = '\0';

  char const* secondStr = dash + 1;
  while (*secondStr == ' ' || *secondStr == '\t') ++secondStr;
  if (!parseDecimalUnsigned(firstBuf, first, maxValue)) return False;
  if (!parseDecimalUnsigned(secondStr, second, maxValue)) return False;
  return True;
}

// Locate the value part of a "Transport:" header line in a raw RTSP request.
// Returns a pointer to the first character of the value (not NUL-terminated
// at end of line; the caller copies it).
static char const* findTransportHeaderValue(char const* request) {
  for (char const* p = request; p != NULL && *p != '\0';) {
    if (strncasecmp(p, "Transport:", 10) == 0) {
      char const* v = p + 10;
      while (*v == ' ' || *v == '\t') ++v;
      return v;
    }
    char const* nextLine = strchr(p, '\n');
    if (nextLine == NULL) return NULL;
    p = nextLine + 1;
  }
  return NULL;
}

Boolean parseTransportReconfiguration(char const* fullRequestStr,
                                      TransportReconfigParameters& params) {
  // Reset the out-parameter, preserving the connection-owned fields that the
  // caller fills from the live RTSP connection before calling us.
  int const savedTcpSocketNum = params.tcpSocketNum;
  TLSState* const savedTLS = params.tlsState;
  struct sockaddr_storage const savedAddr = params.clientAddress;
  memset(&params, 0, sizeof params);
  params.tcpSocketNum = savedTcpSocketNum;
  params.tlsState = savedTLS;
  params.clientAddress = savedAddr;

  if (fullRequestStr == NULL) return False;
  char const* valueStart = findTransportHeaderValue(fullRequestStr);
  if (valueStart == NULL) return False;

  // Copy just the header value up to the end of the line.
  char valueBuf[1024];
  size_t valueLen = 0;
  while (valueLen < sizeof valueBuf - 1 && valueStart[valueLen] != '\0'
         && valueStart[valueLen] != '\r' && valueStart[valueLen] != '\n') {
    valueBuf[valueLen] = valueStart[valueLen];
    ++valueLen;
  }
  valueBuf[valueLen] = '\0';

  // Split into ';'-separated fields and trim surrounding whitespace.
  char* fields[32];
  unsigned numFields = 0;
  char* savePtr = NULL;
  for (char* tok = strtok_r(valueBuf, ";", &savePtr);
       tok != NULL && numFields < sizeof fields/sizeof fields[0];
       tok = strtok_r(NULL, ";", &savePtr)) {
    while (*tok == ' ' || *tok == '\t') ++tok;
    char* end = tok + strlen(tok);
    while (end > tok && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) {
      --end; *end = '\0';
    }
    if (*tok != '\0') fields[numFields++] = tok;
  }
  if (numFields == 0) return False;

  // The protocol token is the first field and determines the accepted shape.
  Boolean wantTCP;
  if (strcmp(fields[0], "RTP/AVP") == 0) {
    wantTCP = False;
  } else if (strcmp(fields[0], "RTP/AVP/TCP") == 0) {
    wantTCP = True;
  } else {
    return False; // unknown / unsupported transport (e.g. RTP/SAVP, RAW/RAW/UDP)
  }
  params.isTCP = wantTCP;

  Boolean sawMulticast = False;
  Boolean haveClientPortPair = False;
  unsigned clientRTPPort = 0, clientRTCPPort = 0;
  Boolean haveInterleavedPair = False;
  unsigned rtpChannel = 0, rtcpChannel = 0;

  for (unsigned i = 1; i < numFields; ++i) {
    char const* field = fields[i];
    if (strcmp(field, "unicast") == 0) {
      // Explicit unicast marker; the reconfiguration path is unicast-only.
    } else if (strcmp(field, "multicast") == 0) {
      sawMulticast = True;
    } else if (strncmp(field, "client_port=", 12) == 0) {
      unsigned a = 0, b = 0;
      if (parseKeyValuePair(field, "client_port", a, b, 65535)) {
        haveClientPortPair = True;
        clientRTPPort = a;
        clientRTCPPort = b;
      }
      // A malformed client_port pair is only fatal for the UDP shape; for a
      // TCP request it is irrelevant and ignored.
    } else if (strncmp(field, "interleaved=", 12) == 0) {
      unsigned a = 0, b = 0;
      if (parseKeyValuePair(field, "interleaved", a, b, 255)) {
        haveInterleavedPair = True;
        rtpChannel = a;
        rtcpChannel = b;
      }
    }
    // Other fields (destination=, ttl=, mode=, ...) are ignored: the server
    // always uses the RTSP control-connection peer address for plaintext
    // unicast destinations, exactly as the first SETUP path does.
  }

  if (sawMulticast) return False;

  if (!wantTCP) {
    // RTP/AVP over UDP: require the complete, valid client port pair, and no
    // interleaved channel pair (that belongs to the TCP shape).
    if (haveInterleavedPair) return False;
    if (!haveClientPortPair) return False;
    if (clientRTPPort == 0 || clientRTCPPort == 0) return False;
    if (clientRTPPort == clientRTCPPort) return False;
    params.clientRTPPortNum = (portNumBits)clientRTPPort;
    params.clientRTCPPortNum = (portNumBits)clientRTCPPort;
    return True;
  } else {
    // RTP/AVP/TCP: require an explicit, valid, distinct interleaved channel pair.
    if (!haveInterleavedPair) return False;
    if (rtpChannel == rtcpChannel) return False;
    params.rtpChannelId = (unsigned char)rtpChannel;
    params.rtcpChannelId = (unsigned char)rtcpChannel;
    return True;
  }
}

////////// OnDemandServerMediaSubsession reconfiguration entry point //////////

Destinations* OnDemandServerMediaSubsession
::sessionDestinations(unsigned clientSessionId) const {
  return (Destinations*)fDestinationsHashTable->Lookup((char const*)clientSessionId);
}

Boolean OnDemandServerMediaSubsession
::reconfigureTransport(unsigned clientSessionId, void* streamToken,
                       TransportReconfigParameters const& params,
                       TaskFunc* rtcpRRHandler, void* rtcpRRHandlerClientData,
                       ServerRequestAlternativeByteHandler* altByteHandler,
                       void* altByteHandlerClientData,
                       Port& serverRTPPort, Port& serverRTCPPort) {
  StreamState* streamState = (StreamState*)streamToken;
  if (streamState == NULL) return False;

  Destinations* oldDestinations = sessionDestinations(clientSessionId);

  // Build the new destination record from the validated parameters.
  Destinations* newDestinations;
  if (params.isTCP) {
    newDestinations = new Destinations(params.tcpSocketNum,
                                      params.rtpChannelId, params.rtcpChannelId,
                                      params.tlsState);
  } else {
    newDestinations = new Destinations(params.clientAddress,
                                       Port(params.clientRTPPortNum),
                                       Port(params.clientRTCPPortNum));
  }

  // Swap the live wiring (media destination + RTCP RR handler + TCP channel
  // registrations).  This never touches fMediaSource/fRTPSink/fRTCPInstance.
  streamState->reconfigureDestinations(oldDestinations, newDestinations,
                                       clientSessionId,
                                       rtcpRRHandler, rtcpRRHandlerClientData,
                                       altByteHandler, altByteHandlerClientData);

  // Replace the per-session Destinations hash entry.  BasicHashTable::Add
  // stores the new value and returns the previous one; delete the old record
  // only after the wiring swap has finished reading it.
  Destinations* displaced
    = (Destinations*)fDestinationsHashTable->Add((char const*)clientSessionId,
                                                  newDestinations);
  delete displaced;

  serverRTPPort = streamState->serverRTPPort();
  serverRTCPPort = streamState->serverRTCPPort();
  return True;
}

////////// StreamState destination swap //////////

// The RTCP-specific RR handler table keys TCP interleaved receivers by the
// hack used throughout live555: an AF_INET address whose s_addr holds the
// socket number, and a port equal to the RTCP interleaved channel id.
static void setTCPRRHandler(RTCPInstance* rtcpInstance, int tcpSocketNum,
                            unsigned char rtcpChannelId,
                            TaskFunc* handler, void* clientData) {
  if (rtcpInstance == NULL) return;
  struct sockaddr_storage key;
  memset(&key, 0, sizeof key);
  key.ss_family = AF_INET;
  ((struct sockaddr_in&)key).sin_addr.s_addr = (in_addr_t)tcpSocketNum;
  rtcpInstance->setSpecificRRHandler(key, Port((portNumBits)rtcpChannelId),
                                     handler, clientData);
}

static void unsetTCPRRHandler(RTCPInstance* rtcpInstance, int tcpSocketNum,
                              unsigned char rtcpChannelId) {
  if (rtcpInstance == NULL) return;
  struct sockaddr_storage key;
  memset(&key, 0, sizeof key);
  key.ss_family = AF_INET;
  ((struct sockaddr_in&)key).sin_addr.s_addr = (in_addr_t)tcpSocketNum;
  rtcpInstance->unsetSpecificRRHandler(key, Port((portNumBits)rtcpChannelId));
}

void StreamState::reconfigureDestinations(Destinations* oldDests,
                                         Destinations* newDests,
                                         unsigned clientSessionId,
                                         TaskFunc* rtcpRRHandler,
                                         void* rtcpRRHandlerClientData,
                                         ServerRequestAlternativeByteHandler* altByteHandler,
                                         void* altByteHandlerClientData) {
  if (newDests == NULL) return;

  Boolean const oldIsTCP = (oldDests != NULL && oldDests->isTCP);
  Boolean const newIsTCP = newDests->isTCP;

  // 1) Tear down a previous UDP destination.  The Groupsock destination lists
  //    and the UDP-keyed specific RR handler are independent of the TCP
  //    interleaved demux, so this is safe to do first.
  if (oldDests != NULL && !oldIsTCP) {
    if (fRTPgs != NULL) fRTPgs->removeDestination(clientSessionId);
    if (fRTCPgs != NULL && fRTCPgs != fRTPgs) {
      fRTCPgs->removeDestination(clientSessionId);
    }
    if (fRTCPInstance != NULL) {
      fRTCPInstance->unsetSpecificRRHandler(oldDests->addr, oldDests->rtcpPort);
    }
  }

  // 2) Install the new TCP endpoints.  When a TCP track changes channels on the
  //    same control connection, the new (socket,channel) registrations are
  //    added BEFORE the old ones are removed.  The repeat-SETUP request itself
  //    is being demultiplexed by this socket's SocketDescriptor read loop, and
  //    deregistering the last sub-channel inside that loop latches a deferred
  //    descriptor deletion; adding first keeps the sub-channel table non-empty
  //    so the descriptor (and its read handler) survives carrying the new
  //    channels.
  if (newIsTCP) {
    if (fRTPSink != NULL) {
      fRTPSink->addStreamSocket(newDests->tcpSocketNum,
                                newDests->rtpChannelId, newDests->tlsState);
      // Keep the RTSP control connection's byte handler installed on the
      // socket so non-interleaved RTSP requests continue to be parsed.
      RTPInterface::setServerRequestAlternativeByteHandler(
        fRTPSink->envir(), newDests->tcpSocketNum,
        altByteHandler, altByteHandlerClientData);
    }
    if (fRTCPInstance != NULL) {
      fRTCPInstance->addStreamSocket(newDests->tcpSocketNum,
                                    newDests->rtcpChannelId, newDests->tlsState);
      setTCPRRHandler(fRTCPInstance, newDests->tcpSocketNum,
                      newDests->rtcpChannelId,
                      rtcpRRHandler, rtcpRRHandlerClientData);
    }
  }

  // 3) Remove the old TCP endpoints whose (socket, channel) actually changed.
  //    Identical endpoints (a repeated SETUP with the same parameters) are
  //    left intact: step 2's addStreamSocket is idempotent and the RR handler
  //    record was atomically replaced with an equivalent one.
  if (oldDests != NULL && oldIsTCP) {
    Boolean const sameSocket = newIsTCP
      && newDests->tcpSocketNum == oldDests->tcpSocketNum;
    Boolean const rtpChannelUnchanged
      = sameSocket && newDests->rtpChannelId == oldDests->rtpChannelId;
    Boolean const rtcpChannelUnchanged
      = sameSocket && newDests->rtcpChannelId == oldDests->rtcpChannelId;

    if (!rtpChannelUnchanged && fRTPSink != NULL) {
      fRTPSink->removeStreamSocket(oldDests->tcpSocketNum,
                                   oldDests->rtpChannelId);
    }
    if (!rtcpChannelUnchanged && fRTCPInstance != NULL) {
      fRTCPInstance->removeStreamSocket(oldDests->tcpSocketNum,
                                        oldDests->rtcpChannelId);
      unsetTCPRRHandler(fRTCPInstance, oldDests->tcpSocketNum,
                        oldDests->rtcpChannelId);
    }
  }

  // 4) Install the new UDP endpoints.  addDestination() is idempotent for the
  //    same (sessionId, address, port), and setSpecificRRHandler() replaces any
  //    existing record for the key, so a later PLAY's startPlaying() re-wiring
  //    (e.g. after a PAUSE-then-switch) cannot create duplicates.
  if (!newIsTCP) {
    if (fRTPgs != NULL) {
      fRTPgs->addDestination(newDests->addr, newDests->rtpPort, clientSessionId);
    }
    if (fRTCPgs != NULL
        && !(fRTCPgs == fRTPgs && newDests->rtcpPort.num() == newDests->rtpPort.num())) {
      fRTCPgs->addDestination(newDests->addr, newDests->rtcpPort, clientSessionId);
    }
    if (fRTCPInstance != NULL) {
      fRTCPInstance->setSpecificRRHandler(newDests->addr, newDests->rtcpPort,
                                          rtcpRRHandler, rtcpRRHandlerClientData);
    }
  }
}
