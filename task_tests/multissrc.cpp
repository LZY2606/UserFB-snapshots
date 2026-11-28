// task_tests/multissrc.cpp
//
// Regression tests for multi-SSRC reception in H264VideoRTPSource.
//
// Every case drives the *real* receiver: a H264VideoRTPSource reading from a
// Groupsock on the live555 event loop, fed by ordinary UDP datagrams from a
// loopback sender socket.  No decoder is involved; complete NAL units arrive
// through the normal getNextFrame() callback.
//
// The four groups required by task_support/run.sh:
//   isolation - two SSRCs interleaved on one channel; per-source reordering,
//               FU-A reassembly and ready-order delivery (incl. wrap-around)
//   loss      - missing FU-A start/middle fragments never form a NAL unit and
//               never block the other source; recovery afterwards
//   clock     - RTCP Sender Reports synchronize only their own SSRC
//   lifecycle - stopGettingFrames() drops all pending state; close() releases it

#include "H264VideoRTPSource.hh"
#include "RTCP.hh"
#include "BasicUsageEnvironment.hh"
#include "../task_support/check.h"

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

extern "C" {
#include "../task_support/check.h"
}

namespace {

unsigned const H264_PT = 96;
uint32_t const SSRC_A = 0x0A0A0A0A;
uint32_t const SSRC_B = 0x0B0B0B0B;

struct Delivered {
  uint32_t ssrc;
  uint16_t seq;
  uint32_t rtpTs;
  bool marker;
  bool synced;
  timeval presentationTime;
  std::vector<unsigned char> nal;
};

// A receiver under test: one Groupsock (bound to a loopback ephemeral port),
// one H264VideoRTPSource with multi-SSRC reception enabled, and a raw UDP
// socket used to inject RTP/RTCP datagrams.
struct Receiver {
  BasicTaskScheduler* scheduler;
  UsageEnvironment* env;
  sockaddr_storage addressStorage{};
  Groupsock* gs;
  H264VideoRTPSource* src;
  int sender;
  sockaddr_in destination{};
  std::vector<Delivered> delivered;
  EventLoopWatchVariable done{0};
  std::size_t wantedCount{0};
  static constexpr unsigned CAP = 1u << 16;
  unsigned char* buffer;

  static void afterGetting(void* clientData, unsigned frameSize,
                           unsigned /*numTruncatedBytes*/,
                           timeval presentationTime,
                           unsigned /*durationInMicroseconds*/) {
    auto& r = *static_cast<Receiver*>(clientData);
    Delivered d;
    d.ssrc = r.src->curPacketSSRC();
    d.seq = r.src->curPacketRTPSeqNum();
    d.rtpTs = r.src->curPacketRTPTimestamp();
    d.marker = r.src->curPacketMarkerBit();
    d.synced = r.src->hasBeenSynchronizedUsingRTCP();
    d.presentationTime = presentationTime;
    d.nal.assign(r.buffer, r.buffer + frameSize);
    r.delivered.push_back(std::move(d));
    r.src->getNextFrame(r.buffer, CAP, afterGetting, &r, nullptr, nullptr);
    // Stop the event loop promptly once enough NALs have arrived; the timeout
    // scheduled by runUntil() remains only as a safety net:
    if (r.delivered.size() >= r.wantedCount) r.done = 1;
  }

  Receiver(BasicTaskScheduler& sched, UsageEnvironment& environment)
    : scheduler(&sched), env(&environment), gs(nullptr), src(nullptr),
      sender(-1), buffer(new unsigned char[CAP]) {
    auto& ipv4 = reinterpret_cast<sockaddr_in&>(addressStorage);
    ipv4.sin_family = AF_INET;
    ipv4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    gs = new Groupsock(environment, addressStorage, Port(0), 1);
    if (::bind(gs->socketNum(),
               reinterpret_cast<sockaddr*>(&ipv4), sizeof ipv4) != 0) {
      std::fprintf(stderr, "bind failed: %s\n", std::strerror(errno));
    }
    sockaddr_in actual{};
    socklen_t len = sizeof actual;
    if (getsockname(gs->socketNum(),
                    reinterpret_cast<sockaddr*>(&actual), &len) != 0) {
      std::fprintf(stderr, "getsockname failed\n");
    }
    actual.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    destination = actual;

    sender = ::socket(AF_INET, SOCK_DGRAM, 0);
    src = H264VideoRTPSource::createNew(environment, gs, H264_PT);
    src->enableMultiSSRCReception(True);
  }

  ~Receiver() {
    if (src != nullptr) Medium::close(src);
    if (sender >= 0) ::close(sender);
    delete gs;
    delete[] buffer;
  }

  void startReading() {
    src->getNextFrame(buffer, CAP, afterGetting, this, nullptr, nullptr);
  }

  static void setDone(void* p) {
    *static_cast<EventLoopWatchVariable*>(p) = 1;
  }

  // Pump the event loop until at least "wanted" NAL units have been delivered
  // or the timeout elapses.
  void runUntil(std::size_t wanted, int64_t timeoutMicroseconds = 500000) {
    wantedCount = wanted;
    done = (delivered.size() >= wanted) ? 1 : 0;
    TaskToken timeout = scheduler->scheduleDelayedTask(timeoutMicroseconds,
                                                       setDone, &done);
    scheduler->doEventLoop(&done);
    scheduler->unscheduleDelayedTask(timeout);
  }

  void pump(int64_t microseconds) {
    wantedCount = (std::size_t)-1; // a plain timer pump; ignore the count guard
    done = 0;
    TaskToken t = scheduler->scheduleDelayedTask(microseconds, setDone, &done);
    scheduler->doEventLoop(&done);
    scheduler->unscheduleDelayedTask(t);
  }

  void sendTo(sockaddr_in const& to, unsigned char const* data, unsigned len) {
    ssize_t n = ::sendto(sender, data, len, 0,
                         reinterpret_cast<sockaddr const*>(&to), sizeof to);
    if (n != (ssize_t)len) std::fprintf(stderr, "sendto failed\n");
  }

  void send(unsigned char const* data, unsigned len) {
    sendTo(destination, data, len);
  }
};

void put16(std::vector<unsigned char>& v, uint16_t x) {
  v.push_back((unsigned char)(x >> 8));
  v.push_back((unsigned char)(x & 0xFF));
}
void put32(std::vector<unsigned char>& v, uint32_t x) {
  v.push_back((unsigned char)(x >> 24));
  v.push_back((unsigned char)(x >> 16));
  v.push_back((unsigned char)(x >> 8));
  v.push_back((unsigned char)x);
}

// Build (and send) an RTP datagram.
std::vector<unsigned char> rtpPacket(uint32_t ssrc, uint16_t seq, uint32_t ts,
                                     bool marker,
                                     unsigned char const* payload, unsigned plen,
                                     unsigned char pt = H264_PT) {
  std::vector<unsigned char> p;
  p.push_back(0x80); // V=2, no padding/extension/CSRC
  p.push_back((unsigned char)((marker ? 0x80 : 0x00) | (pt & 0x7F)));
  put16(p, seq);
  put32(p, ts);
  put32(p, ssrc);
  p.insert(p.end(), payload, payload + plen);
  return p;
}

void sendSingle(Receiver& r, uint32_t ssrc, uint16_t seq, uint32_t ts,
                bool marker, std::vector<unsigned char> nal) {
  auto p = rtpPacket(ssrc, seq, ts, marker, nal.data(),
                     (unsigned)nal.size());
  r.send(p.data(), (unsigned)p.size());
}

// FU-A fragment. "position": 0 = start, 1 = middle, 2 = end, 3 = single (S+E)
void sendFUA(Receiver& r, uint32_t ssrc, uint16_t seq, uint32_t ts,
             bool marker, unsigned char nalHeader, int position,
             unsigned char const* fragment, unsigned fragmentLen) {
  unsigned char fuIndicator = (unsigned char)((nalHeader & 0xE0) | 28);
  unsigned char fuHeader = (unsigned char)(nalHeader & 0x1F);
  if (position == 0) fuHeader |= 0x80;
  else if (position == 2) fuHeader |= 0x40;
  else if (position == 3) fuHeader |= 0xC0;
  std::vector<unsigned char> payload{fuIndicator, fuHeader};
  payload.insert(payload.end(), fragment, fragment + fragmentLen);
  auto p = rtpPacket(ssrc, seq, ts, marker, payload.data(),
                     (unsigned)payload.size());
  r.send(p.data(), (unsigned)p.size());
}

void sendSTAPA(Receiver& r, uint32_t ssrc, uint16_t seq, uint32_t ts,
               bool marker,
               std::vector<std::vector<unsigned char>> const& nals) {
  std::vector<unsigned char> payload{0x78}; // NRI=3, type 24 (STAP-A)
  for (auto const& nal : nals) {
    put16(payload, (uint16_t)nal.size());
    payload.insert(payload.end(), nal.begin(), nal.end());
  }
  auto p = rtpPacket(ssrc, seq, ts, marker, payload.data(),
                     (unsigned)payload.size());
  r.send(p.data(), (unsigned)p.size());
}

bool nalEquals(Delivered const& d, std::vector<unsigned char> const& expected) {
  return d.nal.size() == expected.size()
      && std::memcmp(d.nal.data(), expected.data(), expected.size()) == 0;
}

// ---- isolation -------------------------------------------------------------

int isolation_interleaved_single_nals() {
  BasicTaskScheduler* sched = BasicTaskScheduler::createNew();
  UsageEnvironment* env = BasicUsageEnvironment::createNew(*sched);
  {
    Receiver r(*sched, *env);
    r.startReading();
    std::vector<unsigned char> nalA1{0x65, 0xA1};
    std::vector<unsigned char> nalB1{0x41, 0xB1};
    std::vector<unsigned char> nalA2{0x65, 0xA2};
    std::vector<unsigned char> nalB2{0x41, 0xB2};
    sendSingle(r, SSRC_A, 1, 1000, true, nalA1);
    sendSingle(r, SSRC_B, 1, 2000, true, nalB1);
    sendSingle(r, SSRC_A, 2, 1001, true, nalA2);
    sendSingle(r, SSRC_B, 2, 2001, true, nalB2);
    r.runUntil(4);

    TASK_CHECK(r.delivered.size() == 4);
    // Global ready order is the order in which complete NALs became ready:
    TASK_CHECK(r.delivered[0].ssrc == SSRC_A && nalEquals(r.delivered[0], nalA1));
    TASK_CHECK(r.delivered[1].ssrc == SSRC_B && nalEquals(r.delivered[1], nalB1));
    TASK_CHECK(r.delivered[2].ssrc == SSRC_A && r.delivered[2].seq == 2);
    TASK_CHECK(r.delivered[3].ssrc == SSRC_B && r.delivered[3].seq == 2);
    // Per-delivery metadata belongs to the NAL just delivered:
    TASK_CHECK(r.delivered[0].rtpTs == 1000 && r.delivered[1].rtpTs == 2000);
    TASK_CHECK(r.delivered[0].marker && r.delivered[1].marker);
  }
  env->reclaim();
  delete sched;
  return 0;
}

int isolation_fua_interleaved_with_other_source() {
  BasicTaskScheduler* scheduler = BasicTaskScheduler::createNew();
  UsageEnvironment* env = BasicUsageEnvironment::createNew(*scheduler);
  {
    Receiver r(*scheduler, *env);
    r.startReading();

    // A's FU-A begins but cannot complete yet:
    unsigned char aFrag1[] = {0x01};
    sendFUA(r, SSRC_A, 10, 0x11111111, false, 0x65, 0, aFrag1, 1);
    r.pump(50000); // let the datagram be processed; nothing is deliverable
    TASK_CHECK(r.delivered.empty());

    // B's complete NAL must be delivered while A is still waiting:
    std::vector<unsigned char> nalB{0x41, 0xBB};
    sendSingle(r, SSRC_B, 7, 0x22222222, true, nalB);
    r.runUntil(1);
    TASK_CHECK(r.delivered.size() == 1);
    TASK_CHECK(r.delivered[0].ssrc == SSRC_B
               && nalEquals(r.delivered[0], nalB));

    // A's remaining fragments arrive; A now completes:
    unsigned char aFrag2[] = {0x02, 0x03};
    unsigned char aFrag3[] = {0x04};
    sendFUA(r, SSRC_A, 11, 0x11111111, false, 0x65, 1, aFrag2, 2);
    // Deliberately give the end packet a different RTP timestamp: the
    // delivered NAL must keep the START fragment's timestamp.
    sendFUA(r, SSRC_A, 12, 0x99999999, true, 0x65, 2, aFrag3, 1);
    r.runUntil(2);

    TASK_CHECK(r.delivered.size() == 2);
    Delivered const& a = r.delivered[1];
    TASK_CHECK(a.ssrc == SSRC_A);
    std::vector<unsigned char> expectedA{0x65, 0x01, 0x02, 0x03, 0x04};
    TASK_CHECK(nalEquals(a, expectedA));
    // seq and marker from the end fragment; timestamp from the start:
    TASK_CHECK(a.seq == 12);
    TASK_CHECK(a.rtpTs == 0x11111111);
    TASK_CHECK(a.marker);
  }
  env->reclaim();
  delete scheduler;
  return 0;
}

int isolation_stapa_keeps_in_packet_order() {
  BasicTaskScheduler* scheduler = BasicTaskScheduler::createNew();
  UsageEnvironment* env = BasicUsageEnvironment::createNew(*scheduler);
  {
    Receiver r(*scheduler, *env);
    r.startReading();

    std::vector<unsigned char> sps{0x67, 0x42, 0x00};
    std::vector<unsigned char> pps{0x68, 0xce, 0x38};
    std::vector<unsigned char> nalB{0x41, 0x0B};
    sendSTAPA(r, SSRC_A, 3, 5000, false, {sps, pps});
    sendSingle(r, SSRC_B, 9, 6000, true, nalB);
    r.runUntil(3);

    TASK_CHECK(r.delivered.size() == 3);
    // STAP-A NALs keep their in-packet order and inherit the packet's metadata:
    TASK_CHECK(r.delivered[0].ssrc == SSRC_A
               && nalEquals(r.delivered[0], sps));
    TASK_CHECK(r.delivered[1].ssrc == SSRC_A
               && nalEquals(r.delivered[1], pps));
    TASK_CHECK(r.delivered[0].seq == 3 && r.delivered[1].seq == 3);
    TASK_CHECK(r.delivered[0].rtpTs == 5000 && r.delivered[1].rtpTs == 5000);
    TASK_CHECK(!r.delivered[0].marker && !r.delivered[1].marker);
    // B, arriving afterwards, follows in global ready order:
    TASK_CHECK(r.delivered[2].ssrc == SSRC_B
               && nalEquals(r.delivered[2], nalB));
  }
  env->reclaim();
  delete scheduler;
  return 0;
}

int isolation_duplicates_reordering_and_wrap() {
  BasicTaskScheduler* scheduler = BasicTaskScheduler::createNew();
  UsageEnvironment* env = BasicUsageEnvironment::createNew(*scheduler);
  {
    Receiver r(*scheduler, *env);
    r.startReading();

    // Out-of-order arrival within A's reorder window:
    sendSingle(r, SSRC_A, 65533, 30, true,
               std::vector<unsigned char>{0x65, 0xFD});
    sendSingle(r, SSRC_A, 65535, 50, true,
               std::vector<unsigned char>{0x65, 0xFF});
    sendSingle(r, SSRC_A, 65534, 40, true,
               std::vector<unsigned char>{0x65, 0xFE});
    // Duplicate of seq 65534 must be ignored:
    sendSingle(r, SSRC_A, 65534, 40, true,
               std::vector<unsigned char>{0x65, 0xFE});
    // B interleaved in the middle:
    sendSingle(r, SSRC_B, 100, 1000, true,
               std::vector<unsigned char>{0x41, 0xB0});

    // Wrap-around for A: 0, 1 (continuing from 65535):
    for (uint32_t i = 0; i < 2; ++i) {
      uint16_t seq = (uint16_t)i;
      sendSingle(r, SSRC_A, seq, 7000 + i * 10, true,
                 std::vector<unsigned char>{0x65, (unsigned char)(0x10 + i)});
    }
    r.runUntil(6); // 3 reordered + 1 B + 2 wrap

    TASK_CHECK(r.delivered.size() == 6);
    std::size_t k = 0;
    TASK_CHECK(r.delivered[k].ssrc == SSRC_A && r.delivered[k].seq == 65533); ++k;
    TASK_CHECK(r.delivered[k].ssrc == SSRC_A && r.delivered[k].seq == 65534); ++k;
    TASK_CHECK(r.delivered[k].ssrc == SSRC_A && r.delivered[k].seq == 65535); ++k;
    TASK_CHECK(r.delivered[k].ssrc == SSRC_B && r.delivered[k].seq == 100); ++k;
    TASK_CHECK(r.delivered[k].ssrc == SSRC_A && r.delivered[k].seq == 0); ++k;
    TASK_CHECK(r.delivered[k].ssrc == SSRC_A && r.delivered[k].seq == 1); ++k;

    // Exactly one delivery per sequence number (the duplicate was dropped):
    unsigned countSeq65534 = 0;
    for (auto const& d : r.delivered)
      if (d.ssrc == SSRC_A && d.seq == 65534) ++countSeq65534;
    TASK_CHECK(countSeq65534 == 1);
  }
  env->reclaim();
  delete scheduler;
  return 0;
}

// ---- loss ------------------------------------------------------------------

int loss_missing_fua_start_never_blocks_other_source() {
  BasicTaskScheduler* scheduler = BasicTaskScheduler::createNew();
  UsageEnvironment* env = BasicUsageEnvironment::createNew(*scheduler);
  {
    Receiver r(*scheduler, *env);
    r.startReading();

    // Continuation and end fragments without any start fragment:
    unsigned char fragMid[] = {0x02};
    unsigned char fragEnd[] = {0x03};
    sendFUA(r, SSRC_A, 20, 100, false, 0x65, 1, fragMid, 1);
    sendFUA(r, SSRC_A, 21, 100, true, 0x65, 2, fragEnd, 1);
    // B keeps delivering regardless:
    std::vector<unsigned char> nalB1{0x41, 0xB1};
    std::vector<unsigned char> nalB2{0x41, 0xB2};
    sendSingle(r, SSRC_B, 1, 200, true, nalB1);
    sendSingle(r, SSRC_B, 2, 201, true, nalB2);
    r.runUntil(2);
    TASK_CHECK(r.delivered.size() == 2);
    TASK_CHECK(r.delivered[0].ssrc == SSRC_B);
    TASK_CHECK(r.delivered[1].ssrc == SSRC_B);

    // A recovers with a subsequent complete NAL unit:
    std::vector<unsigned char> nalA{0x65, 0xAA};
    sendSingle(r, SSRC_A, 22, 110, true, nalA);
    r.runUntil(3);
    TASK_CHECK(r.delivered.size() == 3);
    TASK_CHECK(r.delivered[2].ssrc == SSRC_A
               && nalEquals(r.delivered[2], nalA));
  }
  env->reclaim();
  delete scheduler;
  return 0;
}

int loss_missing_fua_middle_then_recovery() {
  BasicTaskScheduler* scheduler = BasicTaskScheduler::createNew();
  UsageEnvironment* env = BasicUsageEnvironment::createNew(*scheduler);
  {
    Receiver r(*scheduler, *env);
    r.startReading();

    // Start fragment (seq 30), then an END fragment at seq 32 with 31 lost:
    unsigned char f1[] = {0x01};
    unsigned char f3[] = {0x03};
    sendFUA(r, SSRC_A, 30, 300, false, 0x65, 0, f1, 1);
    sendFUA(r, SSRC_A, 32, 300, true, 0x65, 2, f3, 1);
    // B is unaffected by A's gap:
    std::vector<unsigned char> nalB{0x41, 0xBB};
    sendSingle(r, SSRC_B, 50, 400, true, nalB);
    r.runUntil(1);
    TASK_CHECK(r.delivered.size() == 1);
    TASK_CHECK(r.delivered[0].ssrc == SSRC_B
               && nalEquals(r.delivered[0], nalB));

    // Let A's per-SSRC reorder threshold (100ms) elapse with seq 31 missing,
    // so the gapped end fragment (32) is released and marks the first FU-A
    // corrupt instead of holding up everything behind it:
    r.pump(150000);

    // A new, complete FU-A (start+end in legal single packets) recovers:
    unsigned char g1[] = {0x71, 0x72};
    unsigned char g2[] = {0x73};
    sendFUA(r, SSRC_A, 33, 310, false, 0x65, 0, g1, 2);
    sendFUA(r, SSRC_A, 34, 310, true, 0x65, 2, g2, 1);
    r.runUntil(2);
    TASK_CHECK(r.delivered.size() == 2);
    std::vector<unsigned char> expectedA{0x65, 0x71, 0x72, 0x73};
    TASK_CHECK(r.delivered[1].ssrc == SSRC_A
               && nalEquals(r.delivered[1], expectedA));
    TASK_CHECK(r.delivered[1].seq == 34 && r.delivered[1].rtpTs == 310);

    // The corrupt FU-A's partial bytes must never have been delivered:
    for (auto const& d : r.delivered) {
      TASK_CHECK(!(d.ssrc == SSRC_A && d.nal.size() == 2
                   && d.nal[0] == 0x65 && d.nal[1] == 0x01));
    }
  }
  env->reclaim();
  delete scheduler;
  return 0;
}

// ---- clock -----------------------------------------------------------------

int clock_rtcp_sender_report_is_per_ssrc() {
  BasicTaskScheduler* scheduler = BasicTaskScheduler::createNew();
  UsageEnvironment* env = BasicUsageEnvironment::createNew(*scheduler);
  {
    Receiver r(*scheduler, *env);

    // A second, independent Groupsock carries RTCP for this receiver:
    sockaddr_storage rtcpStorage{};
    auto& rtcpIpv4 = reinterpret_cast<sockaddr_in&>(rtcpStorage);
    rtcpIpv4.sin_family = AF_INET;
    rtcpIpv4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Groupsock rtcpGs(*env, rtcpStorage, Port(0), 1);
    TASK_CHECK(::bind(rtcpGs.socketNum(),
                      reinterpret_cast<sockaddr*>(&rtcpIpv4),
                      sizeof rtcpIpv4) == 0);
    sockaddr_in rtcpActual{};
    socklen_t len = sizeof rtcpActual;
    TASK_CHECK(getsockname(rtcpGs.socketNum(),
                           reinterpret_cast<sockaddr*>(&rtcpActual), &len) == 0);
    rtcpActual.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    RTCPInstance* rtcp = RTCPInstance::createNew(*env, &rtcpGs, 64,
                                                 (unsigned char const*)"cname",
                                                 NULL, r.src);
    TASK_CHECK(rtcp != NULL);
    r.startReading();

    // First packets from both sources create their reception-stats records:
    sendSingle(r, SSRC_A, 1, 450000, true,
               std::vector<unsigned char>{0x65, 0x01});
    sendSingle(r, SSRC_B, 1, 777, true,
               std::vector<unsigned char>{0x41, 0x01});
    r.runUntil(2);
    TASK_CHECK(r.delivered.size() == 2);
    TASK_CHECK(!r.delivered[0].synced && !r.delivered[1].synced);

    // Send a Sender Report for A only.
    // NTP MSW maps to Unix time 1000 (epoch offset 0x83AA7E80); RTP ts 450000.
    uint32_t const ntpMsw = 0x83AA7E80u + 1000u;
    std::vector<unsigned char> sr;
    sr.push_back(0x80); // V=2, RC=0
    sr.push_back(200);  // PT=SR
    put16(sr, 6);       // length in 32-bit words minus one
    put32(sr, SSRC_A);
    put32(sr, ntpMsw);  // NTP timestamp MSW
    put32(sr, 0);       // NTP timestamp LSW -> microseconds 0
    put32(sr, 450000);  // RTP timestamp
    put32(sr, 0);       // sender's packet count
    put32(sr, 0);       // sender's octet count
    r.sendTo(rtcpActual, sr.data(), (unsigned)sr.size());
    r.pump(200000); // let RTCP processing run

    // New packets: A one RTP clock second after the SR, B untouched by RTCP:
    sendSingle(r, SSRC_A, 2, 540000, true,
               std::vector<unsigned char>{0x65, 0x02});
    sendSingle(r, SSRC_B, 2, 778, true,
               std::vector<unsigned char>{0x41, 0x02});
    r.runUntil(4);
    TASK_CHECK(r.delivered.size() == 4);

    Delivered const& aAfter = r.delivered[2];
    Delivered const& bAfter = r.delivered[3];
    TASK_CHECK(aAfter.ssrc == SSRC_A && aAfter.synced);
    TASK_CHECK(bAfter.ssrc == SSRC_B && !bAfter.synced);
    // A's presentation time now comes from the SR mapping (Unix sec 1001):
    TASK_CHECK(aAfter.presentationTime.tv_sec == 1001);
    TASK_CHECK(aAfter.presentationTime.tv_usec == 0);

    // Reception statistics are per SSRC: A holds the SR, B never received one.
    RTPReceptionStats* statsA = r.src->receptionStatsDB().lookup(SSRC_A);
    RTPReceptionStats* statsB = r.src->receptionStatsDB().lookup(SSRC_B);
    TASK_CHECK(statsA != NULL && statsB != NULL);
    TASK_CHECK(statsA->lastReceivedSR_NTPmsw() == ntpMsw);
    TASK_CHECK(statsB->lastReceivedSR_time().tv_sec == 0
               && statsB->lastReceivedSR_time().tv_usec == 0);

    Medium::close(rtcp);
  }
  env->reclaim();
  delete scheduler;
  return 0;
}

// ---- lifecycle -------------------------------------------------------------

int lifecycle_stop_drops_all_pending_state() {
  BasicTaskScheduler* scheduler = BasicTaskScheduler::createNew();
  UsageEnvironment* env = BasicUsageEnvironment::createNew(*scheduler);
  {
    Receiver r(*scheduler, *env);
    r.startReading();

    // Nothing here can be delivered:
    //  - A: FU-A start without an end
    //  - A: a gapped packet (seq 12 while 11 is missing) held in reorder queue
    //  - B: FU-A start without an end
    unsigned char frag[] = {0x01};
    sendFUA(r, SSRC_A, 10, 100, false, 0x65, 0, frag, 1);
    sendSingle(r, SSRC_A, 12, 120, true,
               std::vector<unsigned char>{0x65, 0xDE, 0xAD});
    sendFUA(r, SSRC_B, 5, 200, false, 0x41, 0, frag, 1);
    r.pump(50000); // under the 100ms reorder threshold
    TASK_CHECK(r.delivered.empty());

    r.src->stopGettingFrames();

    // Re-arm on the same socket; only freshly sent NAL units may appear.
    r.delivered.clear();
    r.startReading();
    std::vector<unsigned char> freshA{0x65, 0xAA};
    std::vector<unsigned char> freshB{0x41, 0xBB};
    sendSingle(r, SSRC_A, 100, 1000, true, freshA);
    sendSingle(r, SSRC_B, 100, 2000, true, freshB);
    r.runUntil(2);

    TASK_CHECK(r.delivered.size() == 2);
    TASK_CHECK(r.delivered[0].ssrc == SSRC_A
               && nalEquals(r.delivered[0], freshA));
    TASK_CHECK(r.delivered[1].ssrc == SSRC_B
               && nalEquals(r.delivered[1], freshB));
    // The pre-stop gapped packet and fragments must never surface:
    for (auto const& d : r.delivered) {
      TASK_CHECK(d.seq != 12 && d.seq != 10 && d.seq != 5);
      TASK_CHECK(!(nalEquals(d, std::vector<unsigned char>{0x65, 0xDE, 0xAD})));
    }
  }
  env->reclaim();
  delete scheduler;
  return 0;
}

int lifecycle_close_releases_and_socket_is_reusable() {
  BasicTaskScheduler* scheduler = BasicTaskScheduler::createNew();
  UsageEnvironment* env = BasicUsageEnvironment::createNew(*scheduler);
  Groupsock* gs = nullptr;
  sockaddr_storage storage{};
  sockaddr_in destination{};
  int sender = -1;
  {
    auto& ipv4 = reinterpret_cast<sockaddr_in&>(storage);
    ipv4.sin_family = AF_INET;
    ipv4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    gs = new Groupsock(*env, storage, Port(0), 1);
    TASK_CHECK(::bind(gs->socketNum(), reinterpret_cast<sockaddr*>(&ipv4),
                      sizeof ipv4) == 0);
    sockaddr_in actual{};
    socklen_t len = sizeof actual;
    TASK_CHECK(getsockname(gs->socketNum(),
                           reinterpret_cast<sockaddr*>(&actual), &len) == 0);
    actual.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    destination = actual;
    sender = ::socket(AF_INET, SOCK_DGRAM, 0);

    // First generation: accumulate unfinished FU-A state, then close while a
    // read is outstanding.  All per-SSRC state must be released with the source.
    H264VideoRTPSource* src
      = H264VideoRTPSource::createNew(*env, gs, H264_PT);
    src->enableMultiSSRCReception(True);
    static unsigned char buf[1u << 16];
    struct Capture {
      H264VideoRTPSource* src;
      unsigned char* buf;
      EventLoopWatchVariable done{0};
      unsigned count{0};
      static void frame(void* p, unsigned, unsigned, timeval, unsigned) {
        auto* c = static_cast<Capture*>(p);
        ++c->count;
        c->src->getNextFrame(c->buf, 1u << 16, frame, c, nullptr, nullptr);
      }
    } capture{src, buf};
    src->getNextFrame(buf, sizeof buf, Capture::frame, &capture, nullptr,
                      nullptr);
    unsigned char frag[] = {0x01};
    std::vector<unsigned char> payload{
      (unsigned char)((0x65 & 0xE0) | 28), (unsigned char)(0x80 | (0x65 & 0x1F)),
      frag[0]};
    auto p = rtpPacket(SSRC_A, 1, 100, false, payload.data(),
                       (unsigned)payload.size());
    ::sendto(sender, p.data(), p.size(), 0,
             reinterpret_cast<sockaddr const*>(&destination),
             sizeof destination);
    // Give the background read handler a chance to ingest the fragment:
    EventLoopWatchVariable waited = 0;
    TaskToken t = scheduler->scheduleDelayedTask(50000,
                                                 Receiver::setDone, &waited);
    scheduler->doEventLoop(&waited);
    scheduler->unscheduleDelayedTask(t);
    TASK_CHECK(capture.count == 0); // an unfinished FU-A is not delivered

    Medium::close(src); // must release fragments and stop network reading
  }
  {
    // Second generation on the SAME groupsock/socket: a fresh source works,
    // proving the old background reader was torn down and state released.
    H264VideoRTPSource* src2
      = H264VideoRTPSource::createNew(*env, gs, H264_PT);
    src2->enableMultiSSRCReception(True);
    struct Capture2 {
      H264VideoRTPSource* src;
      EventLoopWatchVariable done{0};
      std::vector<Delivered> out;
      unsigned char buf[2048]{};
      static void frame(void* p, unsigned n, unsigned, timeval pts, unsigned) {
        auto* c = static_cast<Capture2*>(p);
        Delivered d;
        d.ssrc = c->src->curPacketSSRC();
        d.seq = c->src->curPacketRTPSeqNum();
        d.rtpTs = c->src->curPacketRTPTimestamp();
        d.marker = c->src->curPacketMarkerBit();
        d.synced = c->src->hasBeenSynchronizedUsingRTCP();
        d.presentationTime = pts;
        d.nal.assign(c->buf, c->buf + n);
        c->out.push_back(std::move(d));
        c->done = 1;
      }
    } capture2;
    capture2.src = src2;
    src2->getNextFrame(capture2.buf, sizeof capture2.buf, Capture2::frame,
                       &capture2, nullptr, nullptr);
    std::vector<unsigned char> nal{0x65, 0xCA, 0xFE};
    auto p2 = rtpPacket(SSRC_B, 9, 900, true, nal.data(),
                        (unsigned)nal.size());
    ::sendto(sender, p2.data(), p2.size(), 0,
             reinterpret_cast<sockaddr const*>(&destination),
             sizeof destination);
    TaskToken t2 = scheduler->scheduleDelayedTask(500000,
                                                  Receiver::setDone,
                                                  &capture2.done);
    scheduler->doEventLoop(&capture2.done);
    scheduler->unscheduleDelayedTask(t2);

    TASK_CHECK(capture2.out.size() == 1);
    TASK_CHECK(capture2.out[0].ssrc == SSRC_B);
    TASK_CHECK(capture2.out[0].seq == 9 && capture2.out[0].rtpTs == 900);
    TASK_CHECK(capture2.out[0].nal == nal);
    Medium::close(src2);
  }
  ::close(sender);
  delete gs;
  env->reclaim();
  delete scheduler;
  return 0;
}

} // namespace

// C linkage so task_support/driver.c can find these symbols directly.
extern "C" const struct task_case task_cases[] = {
  {"isolation", "interleaved_single_nals",
   isolation_interleaved_single_nals},
  {"isolation", "fua_interleaved_with_other_source",
   isolation_fua_interleaved_with_other_source},
  {"isolation", "stapa_in_packet_order",
   isolation_stapa_keeps_in_packet_order},
  {"isolation", "duplicates_reordering_wrap",
   isolation_duplicates_reordering_and_wrap},
  {"loss", "missing_fua_start_keeps_other_source",
   loss_missing_fua_start_never_blocks_other_source},
  {"loss", "missing_fua_middle_then_recovery",
   loss_missing_fua_middle_then_recovery},
  {"clock", "sender_report_per_ssrc",
   clock_rtcp_sender_report_is_per_ssrc},
  {"lifecycle", "stop_drops_pending_state",
   lifecycle_stop_drops_all_pending_state},
  {"lifecycle", "close_releases_state_socket_reusable",
   lifecycle_close_releases_and_socket_is_reusable},
};

extern "C" const size_t task_case_count
  = sizeof(task_cases) / sizeof(task_cases[0]);
