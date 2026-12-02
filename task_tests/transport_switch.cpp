/**********
 * task_tests/transport_switch.cpp
 *
 * End-to-end assertions for RTSPServer::enableTransportReconfiguration().
 *
 * Drives a real in-process live555 RTSP server over loopback with raw RTSP
 * requests and real TCP/UDP packets:
 *   - a frame-advanceable TestFrameSource (one deterministic 20 ms PCMA frame
 *     per release, payload carries the global frame index),
 *   - real UDP capture sockets and a real RTSP control TCP connection whose
 *     interleaved '$' frames are parsed by the test itself,
 *   - no sleep-based completion: every wait is driven by the live555 event
 *     loop and completed by an actual packet/response (with a scheduler timer
 *     only as a failure deadline).
 *
 * Registers task_cases for the three required groups:
 *   migration  - UDP->TCP->UDP continuity (SSRC/seq/timestamp/payload),
 *                old/new destination silence and RTCP RR-handler migration;
 *   isolation  - two tracks on one connection with independent destinations
 *                and channel-conflict rejection, plus reuseFirstSource
 *                sharing where another subscriber is untouched;
 *   lifecycle  - switch while PAUSE (media resumes only after PLAY),
 *                idempotent re-SETUP, TCP channel change, malformed/unknown
 *                transport -> 461 with the old transport surviving, the
 *                feature-off legacy delete/recreate path, TEARDOWN and
 *                control-connection disconnect cleanup.
 **********/

#include "../task_support/check.h"

#include "liveMedia.hh"
#include "RTSPServer.hh"
#include "OnDemandServerMediaSubsession.hh"
#include "TransportReconfiguration.hh"
#include "BasicUsageEnvironment.hh"
#include "GroupsockHelper.hh"

#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>
#include <deque>
#include <map>
#include <functional>
#include <atomic>

namespace {

////////////////////////////////////////////////////////////
// Small helpers
////////////////////////////////////////////////////////////

static uint32_t be32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16)
       | (uint32_t(p[2]) << 8)  | uint32_t(p[3]);
}

static std::string hex8(u_int32_t v) {
  char buf[16];
  snprintf(buf, sizeof buf, "%08X", (unsigned)v);
  return std::string(buf);
}

static bool sendAll(int fd, const void* data, size_t len) {
  const char* p = (const char*)data;
  while (len > 0) {
    ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    p += n;
    len -= (size_t)n;
  }
  return true;
}

static int connectLoopback(unsigned short port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (connect(fd, (struct sockaddr*)&a, sizeof a) < 0) {
    close(fd);
    return -1;
  }
  makeSocketNonBlocking(fd);
  return fd;
}

static bool bindLoopbackUdp(unsigned short& portOut, int& fdOut) {
  int fd = socket(AF_INET, SOCK_DGRAM, 0);
  if (fd < 0) return false;
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = 0;
  if (bind(fd, (struct sockaddr*)&a, sizeof a) < 0) {
    close(fd);
    return false;
  }
  socklen_t len = sizeof a;
  if (getsockname(fd, (struct sockaddr*)&a, &len) < 0) {
    close(fd);
    return false;
  }
  portOut = ntohs(a.sin_port);
  makeSocketNonBlocking(fd);
  fdOut = fd;
  return true;
}

static void closeFd(int& fd) {
  if (fd >= 0) {
    close(fd);
    fd = -1;
  }
}

// Exposes the scheduler's one-step pump for deterministic flush loops
// (the production API only runs the full doEventLoop).
class TestScheduler : public BasicTaskScheduler {
public:
  TestScheduler() : BasicTaskScheduler(10000 /*granularity*/) {}
  void pumpOnce() { SingleStep(0); }
};

////////////////////////////////////////////////////////////
// Deterministic frame-advanceable test source
////////////////////////////////////////////////////////////

unsigned gTestSourceCreated = 0;
unsigned gTestSourceDestroyed = 0;

class TestFrameSource : public FramedSource {
public:
  TestFrameSource(UsageEnvironment& env, unsigned tag)
    : FramedSource(env), fTag(tag) {
    ++gTestSourceCreated;
  }
  virtual ~TestFrameSource() { ++gTestSourceDestroyed; }

  // Release one deterministic frame.  If the sink already has a pending
  // getNextFrame() (the normal state after PLAY), delivery is synchronous and
  // drives one RTP packet out immediately; otherwise the frame is dropped
  // (the test always releases after the sink is armed).
  void releaseFrame(unsigned frameIndex) {
    uint8_t payload[16];
    payload[0] = 'T'; payload[1] = 'S'; payload[2] = 'W'; payload[3] = '1';
    payload[4] = (uint8_t)fTag;
    payload[5] = 0;
    payload[6] = (uint8_t)((frameIndex >> 24) & 0xFF);
    payload[7] = (uint8_t)((frameIndex >> 16) & 0xFF);
    payload[8] = (uint8_t)((frameIndex >> 8) & 0xFF);
    payload[9] = (uint8_t)(frameIndex & 0xFF);
    for (unsigned i = 10; i < 16; ++i) {
      payload[i] = (uint8_t)(0xA0 + ((frameIndex + i) & 0x3F));
    }
    deliver(payload, sizeof payload, frameIndex);
  }

  unsigned tag() const { return fTag; }

protected:
  virtual void doGetNextFrame() override {
    // Frames are pushed by the test via releaseFrame(); until then the sink's
    // callbacks remain armed and the event loop stays idle.
  }

private:
  void deliver(const uint8_t* data, unsigned len, unsigned frameIndex) {
    if (!isCurrentlyAwaitingData() || fTo == NULL) return;
    unsigned n = len < fMaxSize ? len : fMaxSize;
    memcpy(fTo, data, n);
    fFrameSize = n;
    fNumTruncatedBytes = len - n;
    // Deterministic 20 ms frame timeline on the 8 kHz PCMA clock:
    // RTP timestamp = 8000 (base) + frameIndex*160.
    unsigned long long totalUs = 1000000ULL + (unsigned long long)frameIndex * 20000ULL;
    fPresentationTime.tv_sec = (time_t)(totalUs / 1000000ULL);
    fPresentationTime.tv_usec = (suseconds_t)(totalUs % 1000000ULL);
    fDurationInMicroseconds = 20000;
    afterGetting(this);
  }

  unsigned fTag;
};

class TestSubsession : public OnDemandServerMediaSubsession {
public:
  unsigned sourceCreations = 0;
  unsigned sinkCreations = 0;
  TestFrameSource* lastSource = NULL;
  RTPSink* lastSink = NULL;
  unsigned const tag;
  Boolean const reuse;

  TestSubsession(UsageEnvironment& env, unsigned tag_, Boolean reuse_)
    : OnDemandServerMediaSubsession(env, reuse_), tag(tag_), reuse(reuse_) {}

  void liveObjects(void* token, RTPSink*& sink, RTCPInstance*& rtcp) {
    getRTPSinkandRTCP(token, sink, rtcp);
  }

protected:
  virtual FramedSource* createNewStreamSource(unsigned /*clientSessionId*/,
                                              unsigned& bitrate) override {
    bitrate = 64; // kbps, as in the task's baseline
    ++sourceCreations;
    TestFrameSource* src = new TestFrameSource(envir(), tag);
    lastSource = src;
    return src;
  }

  virtual RTPSink* createNewRTPSink(Groupsock* rtpGroupsock,
                                   unsigned char /*rtpPayloadTypeIfDynamic*/,
                                   FramedSource* /*inputSource*/) override {
    ++sinkCreations;
    RTPSink* sink = SimpleRTPSink::createNew(envir(), rtpGroupsock,
                                             8 /*PCMA*/, 8000,
                                             "audio", "PCMA", 1, False);
    lastSink = sink;
    return sink;
  }
};

////////////////////////////////////////////////////////////
// Test RTSPServer with a liveness-token spy session
////////////////////////////////////////////////////////////

class TestClientSession : public RTSPServer::RTSPClientSession {
public:
  TestClientSession(RTSPServer& server, u_int32_t sessionId)
    : RTSPServer::RTSPClientSession(server, sessionId) {}

  TaskToken livenessToken() const { return fLivenessCheckTask; }
  void* trackToken(unsigned trackNum) {
    return trackNum < fNumStreamStates ? fStreamStates[trackNum].streamToken : NULL;
  }
};

class TestRTSPServer : public RTSPServer {
public:
  static TestRTSPServer* create(UsageEnvironment& env, Port port,
                                unsigned reclamationSeconds) {
    int v4 = setUpOurSocket(env, port, AF_INET);
    int v6 = setUpOurSocket(env, port, AF_INET6);
    if (v4 < 0 && v6 < 0) return NULL;
    return new TestRTSPServer(env, v4, v6, port, NULL, reclamationSeconds);
  }

  unsigned listenPort() const { return ntohs(fServerPort.num()); }

  TestClientSession* findTestSession(u_int32_t id) {
    return dynamic_cast<TestClientSession*>(lookupClientSession(id));
  }

protected:
  TestRTSPServer(UsageEnvironment& env, int v4, int v6, Port port,
                 UserAuthenticationDatabase* authDB, unsigned reclamationSeconds)
    : RTSPServer(env, v4, v6, port, authDB, reclamationSeconds) {}

  virtual GenericMediaServer::ClientSession*
  createNewClientSession(u_int32_t sessionId) override {
    return new TestClientSession(*this, sessionId);
  }
};

////////////////////////////////////////////////////////////
// Event-loop gate (packet/response completion + failure deadline)
////////////////////////////////////////////////////////////

struct Gate {
  EventLoopWatchVariable done{0};
  bool timedOut = false;
  TaskToken guard = NULL;
  TaskScheduler* sched = NULL;

  static void timeoutProc(void* p) {
    Gate* g = (Gate*)p;
    g->timedOut = true;
    g->done = 1;
  }
  void reset() { done = 0; timedOut = false; }
  void arm(TaskScheduler& s, int timeoutUs = 5000000) {
    sched = &s;
    guard = s.scheduleDelayedTask((int64_t)timeoutUs, timeoutProc, this);
  }
  void wait() {
    sched->doEventLoop(&done);
    if (guard != NULL) sched->unscheduleDelayedTask(guard);
  }
  void signal() { done = 1; }
};

static void pumpSteps(TestScheduler& s, int steps) {
  // Each SingleStep dispatches at most one ready handler; flush pending I/O
  // (old-destination sockets, demux descriptors, ...) deterministically.
  for (int i = 0; i < steps; ++i) s.pumpOnce();
}

// Pump until the spy session's liveness token changes -- the observable effect
// of a matching specific RTCP RR handler invoking noteClientLiveness() -- or
// the step budget is exhausted.  This is state-driven (real packet processing),
// not a sleep-based wait.
static bool pumpUntilLiveness(TestClientSession* session, TaskToken before,
                              TestScheduler& s, int maxSteps = 96) {
  for (int i = 0; i < maxSteps; ++i) {
    s.pumpOnce();
    if (session->livenessToken() != before) return true;
  }
  return session->livenessToken() != before;
}

////////////////////////////////////////////////////////////
// Captured media logs
////////////////////////////////////////////////////////////

struct RtpPacket {
  unsigned char pt = 0;
  unsigned short seq = 0;
  unsigned int ts = 0, ssrc = 0;
  std::vector<uint8_t> payload;
};

struct DestLog {
  std::vector<RtpPacket> rtp;
  std::vector<std::vector<uint8_t>> rtcp;
  std::function<void()> onPacket;

  void feed(const uint8_t* p, size_t n) {
    if (n >= 2) {
      unsigned pt = p[1] & 0x7F;
      if (pt == 8 && n >= 12 && ((p[0] >> 6) == 2)) {
        RtpPacket pkt;
        pkt.pt = (unsigned char)pt;
        pkt.seq = (unsigned short)((p[2] << 8) | p[3]);
        pkt.ts = be32(p + 4);
        pkt.ssrc = be32(p + 8);
        unsigned cc = p[0] & 0x0F;
        size_t hdr = 12 + 4 * cc;
        if ((p[1] & 0x20) && n > hdr) hdr += p[n - 1];
        if (n >= hdr) pkt.payload.assign(p + hdr, p + n);
        rtp.push_back(pkt);
      } else if (pt == 200 || pt == 201 || pt == 204) {
        rtcp.emplace_back(p, p + n);
      }
    }
    if (onPacket) onPacket();
  }
};

struct UdpCap {
  int fd = -1;
  unsigned short port = 0;
  DestLog* log = NULL;

  ~UdpCap() { closeFd(fd); }
};

static void udpReadable(void* clientData, int /*mask*/) {
  UdpCap* cap = (UdpCap*)clientData;
  uint8_t buf[65536];
  for (;;) {
    ssize_t n = recv(cap->fd, buf, sizeof buf, 0);
    if (n > 0) {
      cap->log->feed(buf, (size_t)n);
    } else if (n == 0) {
      break;
    } else {
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
      break;
    }
  }
}

struct UdpPhase {
  TaskScheduler* sched = NULL;
  UdpCap rtpCap;
  UdpCap rtcpCap;
  DestLog rtpLog;
  DestLog rtcpLog;

  bool open(TaskScheduler& s) {
    sched = &s;
    unsigned short rp = 0, cp = 0;
    int rf = -1, cf = -1;
    if (!bindLoopbackUdp(rp, rf)) return false;
    if (!bindLoopbackUdp(cp, cf)) { close(rf); return false; }
    rtpCap.fd = rf; rtpCap.port = rp; rtpCap.log = &rtpLog;
    rtcpCap.fd = cf; rtcpCap.port = cp; rtcpCap.log = &rtcpLog;
    s.setBackgroundHandling(rtpCap.fd, SOCKET_READABLE, udpReadable, &rtpCap);
    s.setBackgroundHandling(rtcpCap.fd, SOCKET_READABLE, udpReadable, &rtcpCap);
    return true;
  }
  ~UdpPhase() {
    if (sched != NULL) {
      if (rtpCap.fd >= 0) sched->disableBackgroundHandling(rtpCap.fd);
      if (rtcpCap.fd >= 0) sched->disableBackgroundHandling(rtcpCap.fd);
    }
  }
};

static bool waitForRtp(TaskScheduler& s, DestLog& log, size_t target, Gate& g,
                       int timeoutUs = 5000000) {
  g.reset();
  log.onPacket = [&] { if (log.rtp.size() >= target) g.signal(); };
  g.arm(s, timeoutUs);
  g.wait();
  log.onPacket = NULL;
  return !g.timedOut && log.rtp.size() >= target;
}

static bool waitForRtcp(TaskScheduler& s, DestLog& log, size_t target, Gate& g,
                        int timeoutUs = 5000000) {
  g.reset();
  log.onPacket = [&] { if (log.rtcp.size() >= target) g.signal(); };
  g.arm(s, timeoutUs);
  g.wait();
  log.onPacket = NULL;
  return !g.timedOut && log.rtcp.size() >= target;
}

////////////////////////////////////////////////////////////
// Raw RTSP control connection with interleaved-frame demux
////////////////////////////////////////////////////////////

struct InterleavedFrame {
  unsigned char channel;
  std::vector<uint8_t> payload;
};

struct RtspConn {
  int fd = -1;
  TaskScheduler* sched = NULL;
  std::string buf;
  std::deque<std::string> responses;
  std::vector<InterleavedFrame> frames;
  std::map<unsigned char, DestLog*> routes;
  std::function<void()> onProgress;
  bool peerClosed = false;

  static void readableTrampoline(void* d, int) { ((RtspConn*)d)->onReadable(); }

  bool attach(TaskScheduler& s, unsigned short port) {
    fd = connectLoopback(port);
    if (fd < 0) return false;
    sched = &s;
    s.setBackgroundHandling(fd, SOCKET_READABLE | SOCKET_EXCEPTION,
                            readableTrampoline, this);
    return true;
  }
  void close() {
    if (sched != NULL && fd >= 0) sched->disableBackgroundHandling(fd);
    closeFd(fd);
  }
  ~RtspConn() { close(); }
  void sendText(const std::string& s) { sendAll(fd, s.data(), s.size()); }

  void onReadable() {
    uint8_t tmp[65536];
    for (;;) {
      ssize_t n = recv(fd, tmp, sizeof tmp, 0);
      if (n > 0) {
        buf.append((const char*)tmp, (size_t)n);
      } else if (n == 0) {
        peerClosed = true;
        break;
      } else {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
        peerClosed = true;
        break;
      }
    }
    parseBuffer();
    if (onProgress) onProgress();
  }

  void parseBuffer() {
    size_t pos = 0;
    while (pos < buf.size()) {
      if ((unsigned char)buf[pos] == '$') {
        if (buf.size() - pos < 4) break;
        unsigned ch = (unsigned char)buf[pos + 1];
        unsigned len = ((unsigned char)buf[pos + 2] << 8)
                     | (unsigned char)buf[pos + 3];
        if (buf.size() - pos < 4 + len) break;
        InterleavedFrame f;
        f.channel = (unsigned char)ch;
        f.payload.assign(buf.begin() + (long)pos + 4,
                         buf.begin() + (long)pos + 4 + len);
        frames.push_back(f);
        std::map<unsigned char, DestLog*>::iterator it = routes.find((unsigned char)ch);
        if (it != routes.end() && it->second != NULL) {
          it->second->feed(f.payload.data(), f.payload.size());
        }
        pos += 4 + len;
      } else {
        size_t hend = buf.find("\r\n\r\n", pos);
        if (hend == std::string::npos) break;
        size_t headerEnd = hend + 4;
        std::string headers = buf.substr(pos, hend - pos);
        long contentLen = 0;
        std::string cl = getHeader(headers, "Content-Length");
        if (!cl.empty()) contentLen = strtol(cl.c_str(), NULL, 10);
        size_t msgEnd = headerEnd + (size_t)contentLen;
        if (buf.size() < msgEnd) break;
        responses.push_back(buf.substr(pos, msgEnd - pos));
        pos = msgEnd;
      }
    }
    if (pos > 0) buf.erase(0, pos);
  }

  static std::string getHeader(const std::string& msg, const std::string& name) {
    std::string needle = name + ":";
    size_t searchFrom = 0;
    for (;;) {
      size_t p = msg.find(needle, searchFrom);
      if (p == std::string::npos) return std::string();
      if (p == 0 || msg[p - 1] == '\n') {
        size_t v = p + needle.size();
        while (v < msg.size() && (msg[v] == ' ' || msg[v] == '\t')) ++v;
        size_t e = v;
        while (e < msg.size() && msg[e] != '\r' && msg[e] != '\n') ++e;
        return msg.substr(v, e - v);
      }
      searchFrom = p + 1;
    }
  }
};

////////////////////////////////////////////////////////////
// RTSP text helpers
////////////////////////////////////////////////////////////

static std::string rtspRequest(int cseq, const std::string& method,
                               const std::string& url,
                               const std::string& extraHeaders) {
  std::string r = method + " " + url + " RTSP/1.0\r\n";
  r += "CSeq: " + std::to_string(cseq) + "\r\n";
  if (!extraHeaders.empty()) r += extraHeaders;
  r += "\r\n";
  return r;
}

static int responseCSeq(const std::string& resp) {
  std::string v = RtspConn::getHeader(resp, "CSeq");
  return v.empty() ? -1 : atoi(v.c_str());
}

static int responseStatus(const std::string& resp) {
  if (resp.size() < 12 || resp.compare(0, 7, "RTSP/1.") != 0) return 0;
  size_t sp1 = resp.find(' ');
  if (sp1 == std::string::npos) return 0;
  size_t sp2 = resp.find(' ', sp1 + 1);
  std::string code = resp.substr(sp1 + 1, sp2 == std::string::npos ? std::string::npos
                                                                  : sp2 - sp1 - 1);
  return atoi(code.c_str());
}

static u_int32_t responseSessionId(const std::string& resp) {
  std::string v = RtspConn::getHeader(resp, "Session");
  if (v.empty()) return 0;
  size_t semi = v.find(';');
  if (semi != std::string::npos) v = v.substr(0, semi);
  return (u_int32_t)strtoul(v.c_str(), NULL, 16);
}

struct TransportInfo {
  bool isTCP = false;
  unsigned rtpChannel = 0, rtcpChannel = 0;
  unsigned clientRtp = 0, clientRtcp = 0;
  unsigned serverRtp = 0, serverRtcp = 0;
};

static bool findPair(const std::string& tv, const char* key,
                     unsigned& a, unsigned& b) {
  const char* p = strstr(tv.c_str(), key);
  if (p == NULL) return false;
  p += strlen(key);
  return sscanf(p, "%u-%u", &a, &b) == 2;
}

static TransportInfo parseTransportResponse(const std::string& resp) {
  TransportInfo t;
  std::string tv = RtspConn::getHeader(resp, "Transport");
  if (tv.empty()) return t;
  t.isTCP = tv.find("RTP/AVP/TCP") != std::string::npos;
  unsigned a = 0, b = 0;
  if (findPair(tv, "interleaved=", a, b)) { t.rtpChannel = a; t.rtcpChannel = b; }
  if (findPair(tv, "client_port=", a, b)) { t.clientRtp = a; t.clientRtcp = b; }
  if (findPair(tv, "server_port=", a, b)) { t.serverRtp = a; t.serverRtcp = b; }
  return t;
}

static std::string udpTransportHeader(unsigned rtpPort, unsigned rtcpPort) {
  return "Transport: RTP/AVP;unicast;client_port=" + std::to_string(rtpPort)
       + "-" + std::to_string(rtcpPort) + "\r\n";
}

static std::string tcpTransportHeader(unsigned rtpChannel, unsigned rtcpChannel) {
  return "Transport: RTP/AVP/TCP;unicast;interleaved=" + std::to_string(rtpChannel)
       + "-" + std::to_string(rtcpChannel) + "\r\n";
}

// Exchange one RTSP request/response over a RtspConn, synchronized by the
// event loop and the matching CSeq.  Returns the response (empty on timeout).
static std::string rtspExchange(RtspConn& conn, Gate& g, TaskScheduler& s,
                                int cseq, const std::string& request) {
  conn.sendText(request);
  g.reset();
  conn.onProgress = [&] {
    for (size_t i = 0; i < conn.responses.size(); ++i) {
      if (responseCSeq(conn.responses[i]) == cseq) { g.signal(); return; }
    }
  };
  g.arm(s, 6000000);
  g.wait();
  conn.onProgress = NULL;
  if (g.timedOut) return std::string();
  for (std::deque<std::string>::iterator it = conn.responses.begin();
       it != conn.responses.end(); ++it) {
    if (responseCSeq(*it) == cseq) {
      std::string r = *it;
      conn.responses.erase(it);
      return r;
    }
  }
  return std::string();
}

////////////////////////////////////////////////////////////
// Minimal RTCP packets and SR parsing
////////////////////////////////////////////////////////////

static std::vector<uint8_t> makeRrPacket(uint32_t ssrc) {
  std::vector<uint8_t> p(8, 0);
  p[0] = 0x80;       // V=2
  p[1] = 201;        // PT=RR
  p[2] = 0; p[3] = 1; // length = 1 (8 bytes)
  p[4] = (uint8_t)(ssrc >> 24); p[5] = (uint8_t)(ssrc >> 16);
  p[6] = (uint8_t)(ssrc >> 8);  p[7] = (uint8_t)ssrc;
  return p;
}

static void sendRrUdp(UdpCap& rtcpCap, unsigned short serverRtcpPort, uint32_t ssrc) {
  std::vector<uint8_t> rr = makeRrPacket(ssrc);
  sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_port = htons(serverRtcpPort);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  sendto(rtcpCap.fd, rr.data(), rr.size(), 0, (struct sockaddr*)&a, sizeof a);
}

static void sendRrTcp(RtspConn& conn, unsigned char rtcpChannel, uint32_t ssrc) {
  std::vector<uint8_t> rr = makeRrPacket(ssrc);
  uint8_t frame[12];
  frame[0] = '$';
  frame[1] = rtcpChannel;
  frame[2] = 0;
  frame[3] = (uint8_t)rr.size();
  memcpy(frame + 4, rr.data(), rr.size());
  conn.sendText(std::string((const char*)frame, sizeof frame));
}

// Locate an RTCP SR (PT=200) inside a (possibly compound) RTCP packet and
// return its SSRC and sender packet count.
static bool parseSrStats(const std::vector<uint8_t>& packet,
                         uint32_t& ssrcOut, uint32_t& packetCountOut) {
  size_t off = 0;
  while (off + 4 <= packet.size()) {
    unsigned pt = packet[off + 1];
    unsigned words = (unsigned(packet[off + 2]) << 8) | packet[off + 3];
    size_t len = 4 * (words + 1);
    if (off + len > packet.size()) break;
    if (pt == 200 && len >= 24) {
      ssrcOut = be32(packet.data() + off + 4);
      packetCountOut = be32(packet.data() + off + 20);
      return true;
    }
    off += len;
    if (words == 0) break;
  }
  return false;
}

static bool latestSrStats(DestLog& log, uint32_t& ssrc, uint32_t& packets) {
  for (size_t i = log.rtcp.size(); i-- > 0;) {
    if (parseSrStats(log.rtcp[i], ssrc, packets)) return true;
  }
  return false;
}

////////////////////////////////////////////////////////////
// Continuity checker across a sequence of phase logs
////////////////////////////////////////////////////////////

struct StreamExpect {
  unsigned nextFrameIndex = 0;
  unsigned short nextSeq = 0;
  uint32_t ssrc = 0;
  bool haveBase = false;
  unsigned tag = 0;

  int checkLog(const DestLog& log) { return checkRange(log, 0); }

  // Check only packets [from, end) against the running continuity state
  // (used when a log grows across several synchronized bursts).
  int checkRange(const DestLog& log, size_t from) {
    for (size_t i = from; i < log.rtp.size(); ++i) {
      const RtpPacket& p = log.rtp[i];
      TASK_CHECK(p.pt == 8);
      TASK_CHECK(p.payload.size() >= 16);
      TASK_CHECK(p.payload[0] == 'T' && p.payload[1] == 'S'
                 && p.payload[2] == 'W' && p.payload[3] == '1');
      TASK_CHECK(p.payload[4] == tag);
      uint32_t fi = be32(p.payload.data() + 6);
      if (!haveBase) {
        haveBase = true;
        ssrc = p.ssrc;
        nextSeq = p.seq;
        TASK_CHECK(fi == 0);
      }
      TASK_CHECK(p.ssrc == ssrc);
      TASK_CHECK(fi == nextFrameIndex);
      TASK_CHECK(p.seq == nextSeq);
      // Deterministic timeline: base RTP ts 8000 (1 second at 8 kHz) + 160/frame.
      TASK_CHECK(p.ts == 8000u + fi * 160u);
      ++nextFrameIndex;
      nextSeq = (unsigned short)(nextSeq + 1);
    }
    return 0;
  }
};

////////////////////////////////////////////////////////////
// Per-case world
////////////////////////////////////////////////////////////

struct World {
  TestScheduler* sched = NULL;
  UsageEnvironment* env = NULL;
  TestRTSPServer* server = NULL;
  Gate gate;

  explicit World(bool reconfigurationEnabled = true, unsigned reclamationSeconds = 30) {
    sched = new TestScheduler();
    env = BasicUsageEnvironment::createNew(*sched);
    server = TestRTSPServer::create(*env, Port(0), reclamationSeconds);
    if (server != NULL) {
      server->enableTransportReconfiguration(reconfigurationEnabled);
    }
  }
  ~World() { shutdown(); }

  void shutdown() {
    if (server != NULL) { Medium::close(server); server = NULL; }
    if (env != NULL) { env->reclaim(); env = NULL; }
    if (sched != NULL) { delete sched; sched = NULL; }
  }

  unsigned port() const { return server != NULL ? server->listenPort() : 0; }

  ServerMediaSession* newSms(const char* name) {
    return ServerMediaSession::createNew(*env, name);
  }
  TestSubsession* addTrack(ServerMediaSession* sms, unsigned tag, Boolean reuse) {
    TestSubsession* sub = new TestSubsession(*env, tag, reuse);
    sms->addSubsession(sub);
    return sub;
  }
  void publish(ServerMediaSession* sms) { server->addServerMediaSession(sms); }
};

struct Client {
  RtspConn conn;
  int cseq = 0;
  u_int32_t sessionId = 0;
  TestClientSession* session = NULL;

  bool connect(World& w, unsigned short port) {
    return conn.attach(*w.sched, port);
  }
  std::string request(World& w, const std::string& method,
                      const std::string& url, const std::string& extra = "") {
    ++cseq;
    return rtspExchange(conn, w.gate, *w.sched, cseq,
                        rtspRequest(cseq, method, url, extra));
  }
  // SETUP; automatically carries the Session id after the first SETUP.
  TransportInfo setup(World& w, const std::string& url, const std::string& transportHeader) {
    std::string extra = transportHeader;
    if (sessionId != 0) extra += "Session: " + hex8(sessionId) + "\r\n";
    std::string resp = request(w, "SETUP", url, extra);
    TransportInfo t;
    if (responseStatus(resp) == 200) {
      t = parseTransportResponse(resp);
      u_int32_t sid = responseSessionId(resp);
      if (sid != 0) sessionId = sid;
      session = w.server->findTestSession(sessionId);
    }
    return t;
  }
  std::string within(World& w, const std::string& method, const std::string& url) {
    std::string extra;
    if (sessionId != 0) extra = "Session: " + hex8(sessionId) + "\r\n";
    return request(w, method, url, extra);
  }
  void close() { conn.close(); }
};

// Release one frame and wait until exactly one new RTP packet lands in log.
static bool stepFrame(World& w, TestFrameSource& src, DestLog& log,
                      unsigned frameIndex) {
  size_t target = log.rtp.size() + 1;
  src.releaseFrame(frameIndex);
  return waitForRtp(*w.sched, log, target, w.gate);
}

// Release ONE frame from a shared (reuseFirstSource) source and wait until the
// single RTP packet has been fanned out to BOTH destination logs.
static bool stepFrameFanout(World& w, TestFrameSource& src,
                            DestLog& logA, DestLog& logB, unsigned frameIndex) {
  size_t targetA = logA.rtp.size() + 1;
  size_t targetB = logB.rtp.size() + 1;
  src.releaseFrame(frameIndex);
  if (!waitForRtp(*w.sched, logA, targetA, w.gate)) return false;
  if (logB.rtp.size() < targetB) {
    if (!waitForRtp(*w.sched, logB, targetB, w.gate)) return false;
  }
  return true;
}

} // anonymous namespace

////////////////////////////////////////////////////////////
// GROUP migration: continuous send + RR migration UDP->TCP->UDP
////////////////////////////////////////////////////////////

static int case_migration_continuity(void) {
  World w(true /*reconfiguration*/, 30);
  TASK_CHECK(w.server != NULL);

  ServerMediaSession* sms = w.newSms("mig");
  TestSubsession* sub = w.addTrack(sms, 1, False);
  w.publish(sms);
  const std::string url = "rtsp://127.0.0.1:" + std::to_string(w.port()) + "/mig/track1";

  Client c;
  TASK_CHECK(c.connect(w, w.port()));

  // ---- Phase 1: plain UDP setup + PLAY ----
  UdpPhase udp1;
  TASK_CHECK(udp1.open(*w.sched));
  c.conn.routes.clear();
  TransportInfo t1 = c.setup(w, url, udpTransportHeader(udp1.rtpCap.port, udp1.rtcpCap.port));
  TASK_CHECK(responseStatus(c.request(w, "PLAY", url,
        "Session: " + hex8(c.sessionId) + "\r\n")) == 200);
  TASK_CHECK(c.session != NULL);

  void* token = c.session->trackToken(0);
  TASK_CHECK(token != NULL);
  RTPSink* sinkBefore = NULL;
  RTCPInstance* rtcpBefore = NULL;
  sub->liveObjects(token, sinkBefore, rtcpBefore);
  TASK_CHECK(sinkBefore != NULL && rtcpBefore != NULL);
  TASK_CHECK(sub->sourceCreations == 1);
  TASK_CHECK(sub->sinkCreations == 1);

  TestFrameSource* src = sub->lastSource;
  TASK_CHECK(src != NULL);

  StreamExpect expect;
  expect.tag = 1;

  // Four frames over UDP; each release is synchronized to one received packet.
  for (unsigned i = 0; i < 4; ++i) {
    TASK_CHECK(stepFrame(w, *src, udp1.rtpLog, i));
  }
  TASK_CHECK(expect.checkLog(udp1.rtpLog) == 0);
  uint32_t ssrc = expect.ssrc;
  TASK_CHECK(ssrc != 0);

  // An immediate SR from the SAME RTCP instance reports the four RTP packets.
  rtcpBefore->sendReport();
  TASK_CHECK(waitForRtcp(*w.sched, udp1.rtcpLog, udp1.rtcpLog.rtcp.size() + 1, w.gate));
  uint32_t srSsrc = 0, srPackets = 0;
  TASK_CHECK(latestSrStats(udp1.rtcpLog, srSsrc, srPackets));
  TASK_CHECK(srSsrc == ssrc);
  TASK_CHECK(srPackets == 4);

  // RR handler migration probe: token changes when a matching RR arrives.
  TaskToken tokUdp = c.session->livenessToken();
  sendRrUdp(udp1.rtcpCap, (unsigned short)t1.serverRtcp, 0xC0FFEE01u);
  TASK_CHECK(pumpUntilLiveness(c.session, tokUdp, *w.sched)); // UDP RR handler wired

  // ---- Switch UDP -> TCP interleaved channels 0-1 ----
  DestLog tcpRtp, tcpRtcp;
  c.conn.routes[0] = &tcpRtp;
  c.conn.routes[1] = &tcpRtcp;
  size_t oldUdpRtpCount = udp1.rtpLog.rtp.size();
  size_t oldUdpRtcpCount = udp1.rtcpLog.rtcp.size();

  TransportInfo t2 = c.setup(w, url, tcpTransportHeader(0, 1));
  // c.setup consumed the 200 response; the parsed Transport line proves success.
  TASK_CHECK(t2.isTCP);
  TASK_CHECK(t2.rtpChannel == 0 && t2.rtcpChannel == 1);
  TASK_CHECK(c.session->trackToken(0) == token); // same StreamState/token
  RTPSink* sinkMid = NULL; RTCPInstance* rtcpMid = NULL;
  sub->liveObjects(token, sinkMid, rtcpMid);
  TASK_CHECK(sinkMid == sinkBefore && rtcpMid == rtcpBefore); // objects preserved
  TASK_CHECK(sub->sourceCreations == 1 && sub->sinkCreations == 1); // no rebuild

  // The re-SETUP itself renewed liveness; capture the token after it.
  TaskToken tokAfterSetupTcp = c.session->livenessToken();

  // Old UDP RR key must no longer renew this session: send an RR from the old
  // UDP RTCP socket to the unchanged server RTCP port, then flush enough
  // event steps for any (wrongly still-registered) handler to run.
  sendRrUdp(udp1.rtcpCap, (unsigned short)t1.serverRtcp, 0xC0FFEE01u);
  pumpSteps(*w.sched, 48);
  TASK_CHECK(c.session->livenessToken() == tokAfterSetupTcp); // old RR handler gone

  // New TCP interleaved RR (channel 1) must reach the original liveness handler.
  sendRrTcp(c.conn, 1, 0xC0FFEE01u);
  TASK_CHECK(pumpUntilLiveness(c.session, tokAfterSetupTcp, *w.sched));

  // Four more frames now travel over TCP, indices 4..7 with continuous seq/ts.
  for (unsigned i = 4; i < 8; ++i) {
    TASK_CHECK(stepFrame(w, *src, tcpRtp, i));
  }
  TASK_CHECK(expect.checkLog(tcpRtp) == 0);
  TASK_CHECK(tcpRtp.rtp.size() == 4);
  TASK_CHECK(tcpRtp.rtp[0].ssrc == ssrc);
  TASK_CHECK(tcpRtp.rtp[0].seq == (unsigned short)(udp1.rtpLog.rtp.back().seq + 1));
  TASK_CHECK(tcpRtp.rtp[0].ts == 8000u + 4u * 160u);

  // Explicit SR over the new TCP RTCP channel: packet count must have grown
  // to 8 on the SAME RTPSink/RTCPInstance statistics.
  rtcpBefore->sendReport();
  TASK_CHECK(waitForRtcp(*w.sched, tcpRtcp, tcpRtcp.rtcp.size() + 1, w.gate));
  uint32_t sr2Ssrc = 0, sr2Packets = 0;
  TASK_CHECK(latestSrStats(tcpRtcp, sr2Ssrc, sr2Packets));
  TASK_CHECK(sr2Ssrc == ssrc);
  TASK_CHECK(sr2Packets == 8);

  // Drain and prove the old UDP destination got no further RTP/RTCP.
  pumpSteps(*w.sched, 24);
  TASK_CHECK(udp1.rtpLog.rtp.size() == oldUdpRtpCount);
  TASK_CHECK(udp1.rtcpLog.rtcp.size() == oldUdpRtcpCount);

  // ---- Switch TCP -> UDP with a NEW port pair (phase 3) ----
  UdpPhase udp3;
  TASK_CHECK(udp3.open(*w.sched));
  c.conn.routes.erase(0);
  c.conn.routes.erase(1);
  TransportInfo t3 = c.setup(w, url, udpTransportHeader(udp3.rtpCap.port, udp3.rtcpCap.port));
  TASK_CHECK(!t3.isTCP);
  TASK_CHECK(t3.clientRtp == udp3.rtpCap.port && t3.clientRtcp == udp3.rtcpCap.port);
  TASK_CHECK(c.session->trackToken(0) == token);
  TASK_CHECK(sub->sourceCreations == 1);

  TaskToken tokAfterSetupUdp3 = c.session->livenessToken();
  // The old TCP RTCP channel key is gone: an interleaved RR on ch1 must not renew.
  sendRrTcp(c.conn, 1, 0xC0FFEE01u);
  pumpSteps(*w.sched, 48);
  TASK_CHECK(c.session->livenessToken() == tokAfterSetupUdp3);
  // The new UDP RTCP key works.
  sendRrUdp(udp3.rtcpCap, (unsigned short)t3.serverRtcp, 0xC0FFEE01u);
  TASK_CHECK(pumpUntilLiveness(c.session, tokAfterSetupUdp3, *w.sched));

  for (unsigned i = 8; i < 12; ++i) {
    TASK_CHECK(stepFrame(w, *src, udp3.rtpLog, i));
  }
  TASK_CHECK(expect.checkLog(udp3.rtpLog) == 0);
  TASK_CHECK(udp3.rtpLog.rtp[0].seq == (unsigned short)(tcpRtp.rtp.back().seq + 1));
  TASK_CHECK(udp3.rtpLog.rtp[0].ts == 8000u + 8u * 160u);

  // Old TCP channels must not carry the new frames: every post-switch frame
  // was routed to the UDP log; the conn's raw frame list channel check is
  // done in the lifecycle case; here just confirm no TCP-routed packets.
  pumpSteps(*w.sched, 16);
  TASK_CHECK(tcpRtp.rtp.size() == 4);
  TASK_CHECK(tcpRtcp.rtcp.size() >= 1); // the SR we explicitly sent

  // Clean teardown of the track/session.
  std::string td = c.within(w, "TEARDOWN", url);
  TASK_CHECK(responseStatus(td) == 200);
  pumpSteps(*w.sched, 8);
  TASK_CHECK(w.server->findTestSession(c.sessionId) == NULL);

  c.close();
  return 0;
}

////////////////////////////////////////////////////////////
// GROUP isolation: two tracks on one connection
////////////////////////////////////////////////////////////

static int case_isolation_two_tracks(void) {
  World w(true, 30);
  TASK_CHECK(w.server != NULL);

  ServerMediaSession* sms = w.newSms("iso");
  TestSubsession* sub1 = w.addTrack(sms, 11, False);
  TestSubsession* sub2 = w.addTrack(sms, 22, False);
  w.publish(sms);
  const std::string url1 = "rtsp://127.0.0.1:" + std::to_string(w.port()) + "/iso/track1";
  const std::string url2 = "rtsp://127.0.0.1:" + std::to_string(w.port()) + "/iso/track2";

  Client c;
  TASK_CHECK(c.connect(w, w.port()));

  UdpPhase u1, u2;
  TASK_CHECK(u1.open(*w.sched));
  TASK_CHECK(u2.open(*w.sched));

  TransportInfo t1 = c.setup(w, url1, udpTransportHeader(u1.rtpCap.port, u1.rtcpCap.port));
  TASK_CHECK(!t1.isTCP);
  TransportInfo t2 = c.setup(w, url2, udpTransportHeader(u2.rtpCap.port, u2.rtcpCap.port));
  TASK_CHECK(!t2.isTCP);
  TASK_CHECK(responseStatus(c.within(w, "PLAY", "rtsp://127.0.0.1:" + std::to_string(w.port()) + "/iso")) == 200);

  TestFrameSource* s1 = sub1->lastSource;
  TestFrameSource* s2 = sub2->lastSource;
  TASK_CHECK(s1 != NULL && s2 != NULL && s1 != s2);
  TASK_CHECK(sub1->sourceCreations == 1 && sub2->sourceCreations == 1);

  StreamExpect e1, e2; e1.tag = 11; e2.tag = 22;
  for (unsigned i = 0; i < 3; ++i) {
    TASK_CHECK(stepFrame(w, *s1, u1.rtpLog, i));
    TASK_CHECK(stepFrame(w, *s2, u2.rtpLog, i));
  }
  TASK_CHECK(e1.checkLog(u1.rtpLog) == 0);
  TASK_CHECK(e2.checkLog(u2.rtpLog) == 0);
  TASK_CHECK(e1.ssrc != e2.ssrc); // separate sinks/SSRCs

  // Switch track1 to TCP channels 0-1; track2 stays UDP.
  DestLog t1Rtp, t1Rtcp;
  c.conn.routes[0] = &t1Rtp;
  c.conn.routes[1] = &t1Rtcp;
  TransportInfo n1 = c.setup(w, url1, tcpTransportHeader(0, 1));
  TASK_CHECK(n1.isTCP && n1.rtpChannel == 0 && n1.rtcpChannel == 1);
  TASK_CHECK(sub1->sourceCreations == 1);
  size_t u2RtpBefore = u2.rtpLog.rtp.size();

  // Switch track2 to TCP channels 2-3 (must not conflict with track1's 0-1).
  DestLog t2Rtp, t2Rtcp;
  c.conn.routes[2] = &t2Rtp;
  c.conn.routes[3] = &t2Rtcp;
  TransportInfo n2 = c.setup(w, url2, tcpTransportHeader(2, 3));
  TASK_CHECK(n2.isTCP && n2.rtpChannel == 2 && n2.rtcpChannel == 3);
  TASK_CHECK(sub2->sourceCreations == 1);

  // Drive both tracks over their new TCP channels.
  for (unsigned i = 3; i < 6; ++i) {
    TASK_CHECK(stepFrame(w, *s1, t1Rtp, i));
    TASK_CHECK(stepFrame(w, *s2, t2Rtp, i));
  }
  e1.nextFrameIndex = 3; e1.nextSeq = u1.rtpLog.rtp.back().seq + 1;
  e1.haveBase = true;
  TASK_CHECK(e1.checkLog(t1Rtp) == 0);
  e2.nextFrameIndex = 3; e2.nextSeq = u2.rtpLog.rtp.back().seq + 1;
  e2.haveBase = true;
  TASK_CHECK(e2.checkLog(t2Rtp) == 0);
  TASK_CHECK(t1Rtp.rtp[0].ssrc == e1.ssrc);
  TASK_CHECK(t2Rtp.rtp[0].ssrc == e2.ssrc);

  // Track2's old UDP destination must have stopped receiving once it moved TCP.
  pumpSteps(*w.sched, 16);
  TASK_CHECK(u2.rtpLog.rtp.size() == u2RtpBefore);

  // Channel conflict: re-SETUP track2 asking for track1's channels 0-1 -> 461.
  std::string sessionHdr = "Session: " + hex8(c.sessionId) + "\r\n";
  std::string bad = c.request(w, "SETUP", url2,
                              tcpTransportHeader(0, 1) + sessionHdr);
  TASK_CHECK(responseStatus(bad) == 461);
  // Track2 must keep working on its established channels 2-3.
  TASK_CHECK(stepFrame(w, *s2, t2Rtp, 6));
  TASK_CHECK(t2Rtp.rtp.size() == 4);
  TASK_CHECK(t2Rtp.rtp.back().payload[4] == 22);

  // Invalid pair on track1 -> 461 and track1 keeps its channels 0-1.
  std::string bad2 = c.request(w, "SETUP", url1,
                               tcpTransportHeader(5, 5) + sessionHdr);
  TASK_CHECK(responseStatus(bad2) == 461);
  TASK_CHECK(stepFrame(w, *s1, t1Rtp, 6));
  TASK_CHECK(t1Rtp.rtp.size() == 4);

  c.close();
  return 0;
}

static int case_isolation_reuse_first_source(void) {
  World w(true, 30);
  TASK_CHECK(w.server != NULL);

  ServerMediaSession* sms = w.newSms("reuse");
  TestSubsession* sub = w.addTrack(sms, 7, True /*reuseFirstSource*/);
  w.publish(sms);
  const std::string url = "rtsp://127.0.0.1:" + std::to_string(w.port()) + "/reuse/track1";

  // Subscriber A: UDP.
  Client a;
  TASK_CHECK(a.connect(w, w.port()));
  UdpPhase ua;
  TASK_CHECK(ua.open(*w.sched));
  TransportInfo ta = a.setup(w, url, udpTransportHeader(ua.rtpCap.port, ua.rtcpCap.port));
  TASK_CHECK(!ta.isTCP);
  TASK_CHECK(responseStatus(a.within(w, "PLAY", url)) == 200);
  TASK_CHECK(a.session != NULL);
  void* tokenA = a.session->trackToken(0);
  TASK_CHECK(tokenA != NULL);
  TestFrameSource* src = sub->lastSource;
  TASK_CHECK(src != NULL);
  TASK_CHECK(sub->sourceCreations == 1);
  TASK_CHECK(sub->sinkCreations == 1);

  // Subscriber B: a second control connection + session, same shared source.
  Client b;
  TASK_CHECK(b.connect(w, w.port()));
  UdpPhase ub;
  TASK_CHECK(ub.open(*w.sched));
  TransportInfo tb = b.setup(w, url, udpTransportHeader(ub.rtpCap.port, ub.rtcpCap.port));
  TASK_CHECK(!tb.isTCP);
  TASK_CHECK(responseStatus(b.within(w, "PLAY", url)) == 200);
  TASK_CHECK(b.session != NULL);
  void* tokenB = b.session->trackToken(0);
  TASK_CHECK(tokenB == tokenA); // same reused StreamState
  TASK_CHECK(sub->sourceCreations == 1 && sub->sinkCreations == 1); // no rebuild

  StreamExpect ea, eb; ea.tag = 7; eb.tag = 7;
  for (unsigned i = 0; i < 4; ++i) {
    // One source frame fans out to both subscribers' UDP destinations.
    TASK_CHECK(stepFrameFanout(w, *src, ua.rtpLog, ub.rtpLog, i));
  }
  TASK_CHECK(ea.checkLog(ua.rtpLog) == 0);
  TASK_CHECK(eb.checkLog(ub.rtpLog) == 0);
  TASK_CHECK(ea.ssrc == eb.ssrc); // same sink/SSRC for both subscribers

  size_t bCountBeforeSwitch = ub.rtpLog.rtp.size();
  uint16_t bSeqBefore = ub.rtpLog.rtp.back().seq;

  // Reconfigure ONLY subscriber A: UDP -> TCP on A's own control connection.
  DestLog aTcpRtp, aTcpRtcp;
  a.conn.routes[0] = &aTcpRtp;
  a.conn.routes[1] = &aTcpRtcp;
  TransportInfo na = a.setup(w, url, tcpTransportHeader(0, 1));
  TASK_CHECK(na.isTCP);
  TASK_CHECK(a.session->trackToken(0) == tokenA);
  TASK_CHECK(sub->sourceCreations == 1 && sub->sinkCreations == 1);

  // Drive three more frames; A gets them over TCP, B must keep getting UDP.
  StreamExpect eaTcp; eaTcp.tag = 7;
  eaTcp.haveBase = true; eaTcp.ssrc = ea.ssrc;
  eaTcp.nextFrameIndex = 4; eaTcp.nextSeq = (unsigned short)(ea.nextSeq);
  for (unsigned i = 4; i < 7; ++i) {
    // The shared sink sends each frame to A's new TCP channel and B's UDP.
    TASK_CHECK(stepFrameFanout(w, *src, aTcpRtp, ub.rtpLog, i));
  }
  TASK_CHECK(eaTcp.checkLog(aTcpRtp) == 0);
  TASK_CHECK(ub.rtpLog.rtp.size() == bCountBeforeSwitch + 3);
  TASK_CHECK(ub.rtpLog.rtp.back().seq == (unsigned short)(bSeqBefore + 3)); // B uninterrupted

  // A's old UDP destination is silent; B's destination is untouched.
  pumpSteps(*w.sched, 16);
  TASK_CHECK(ua.rtpLog.rtp.size() == 4);
  TASK_CHECK(ub.rtpLog.rtp.size() == 7);

  // Switch A back to UDP on fresh ports; B still unaffected.
  UdpPhase ua2;
  TASK_CHECK(ua2.open(*w.sched));
  a.conn.routes.erase(0); a.conn.routes.erase(1);
  TransportInfo na2 = a.setup(w, url, udpTransportHeader(ua2.rtpCap.port, ua2.rtcpCap.port));
  TASK_CHECK(!na2.isTCP);
  TASK_CHECK(na2.clientRtp == ua2.rtpCap.port && na2.clientRtcp == ua2.rtcpCap.port);
  for (unsigned i = 7; i < 9; ++i) {
    TASK_CHECK(stepFrameFanout(w, *src, ua2.rtpLog, ub.rtpLog, i));
  }
  TASK_CHECK(ua2.rtpLog.rtp.size() == 2);
  TASK_CHECK(ub.rtpLog.rtp.size() == 9);
  TASK_CHECK(sub->sourceCreations == 1);

  // Tear down B only (track TEARDOWN on B's session); the shared source and A
  // must survive because the StreamState reference count is > 1.
  std::string tdB = b.within(w, "TEARDOWN", url);
  TASK_CHECK(responseStatus(tdB) == 200);
  pumpSteps(*w.sched, 8);
  TASK_CHECK(w.server->findTestSession(b.sessionId) == NULL); // B's session reclaimed
  // A still receives: one more frame to A's current UDP destination.
  TASK_CHECK(stepFrame(w, *src, ua2.rtpLog, 9));
  TASK_CHECK(ua2.rtpLog.rtp.size() == 3);
  TASK_CHECK(sub->sourceCreations == 1);

  a.close();
  b.close();
  return 0;
}

////////////////////////////////////////////////////////////
// GROUP lifecycle: pause / repeat / rejection / legacy / close
////////////////////////////////////////////////////////////

static int case_lifecycle_pause_repeat_teardown(void) {
  World w(true, 30);
  TASK_CHECK(w.server != NULL);

  ServerMediaSession* sms = w.newSms("life");
  TestSubsession* sub = w.addTrack(sms, 3, False);
  w.publish(sms);
  const std::string url = "rtsp://127.0.0.1:" + std::to_string(w.port()) + "/life/track1";

  Client c;
  TASK_CHECK(c.connect(w, w.port()));
  UdpPhase u1;
  TASK_CHECK(u1.open(*w.sched));
  TransportInfo t1 = c.setup(w, url, udpTransportHeader(u1.rtpCap.port, u1.rtcpCap.port));
  TASK_CHECK(!t1.isTCP);
  TASK_CHECK(responseStatus(c.within(w, "PLAY", url)) == 200);
  TestFrameSource* src = sub->lastSource;
  TASK_CHECK(src != NULL);
  StreamExpect expect; expect.tag = 3;

  for (unsigned i = 0; i < 3; ++i) TASK_CHECK(stepFrame(w, *src, u1.rtpLog, i));
  TASK_CHECK(expect.checkLog(u1.rtpLog) == 0);

  // PAUSE: no media afterwards until the next PLAY.
  TASK_CHECK(responseStatus(c.within(w, "PAUSE", url)) == 200);
  pumpSteps(*w.sched, 8);
  size_t pausedRtp = u1.rtpLog.rtp.size();

  // Switch UDP -> TCP while paused.  The new TCP destination must stay silent.
  DestLog tcpRtp, tcpRtcp;
  c.conn.routes[0] = &tcpRtp;
  c.conn.routes[1] = &tcpRtcp;
  TransportInfo t2 = c.setup(w, url, tcpTransportHeader(0, 1));
  TASK_CHECK(t2.isTCP && t2.rtpChannel == 0 && t2.rtcpChannel == 1);
  pumpSteps(*w.sched, 24); // let any stray/pending traffic drain
  TASK_CHECK(tcpRtp.rtp.empty()); // paused switch sends no media
  TASK_CHECK(u1.rtpLog.rtp.size() == pausedRtp);

  // Next PLAY resumes on the NEW TCP destination with continuous sequence/time.
  TASK_CHECK(responseStatus(c.within(w, "PLAY", url)) == 200);
  for (unsigned i = 3; i < 6; ++i) TASK_CHECK(stepFrame(w, *src, tcpRtp, i));
  TASK_CHECK(expect.checkLog(tcpRtp) == 0);
  TASK_CHECK(tcpRtp.rtp[0].seq == (unsigned short)(u1.rtpLog.rtp.back().seq + 1));

  // Re-SETUP with the SAME parameters: must succeed and not duplicate routes.
  size_t framesBeforeSame = c.conn.frames.size();
  TransportInfo tSame = c.setup(w, url, tcpTransportHeader(0, 1));
  TASK_CHECK(tSame.isTCP && tSame.rtpChannel == 0);
  size_t countBeforeSameBurst = tcpRtp.rtp.size(); // 3 packets from the PLAY resume
  for (unsigned i = 6; i < 8; ++i) TASK_CHECK(stepFrame(w, *src, tcpRtp, i));
  TASK_CHECK(tcpRtp.rtp.size() == 5); // exactly one packet per frame, no duplicates
  // Only validate the two NEW packets against the running continuity state;
  // the first three were already checked after PLAY resumed.
  TASK_CHECK(expect.checkRange(tcpRtp, countBeforeSameBurst) == 0);
  (void)framesBeforeSame;

  // Change TCP channels 0-1 -> 4-5.
  c.conn.routes.erase(0); c.conn.routes.erase(1);
  DestLog newTcpRtp, newTcpRtcp;
  c.conn.routes[4] = &newTcpRtp;
  c.conn.routes[5] = &newTcpRtcp;
  TransportInfo t3 = c.setup(w, url, tcpTransportHeader(4, 5));
  TASK_CHECK(t3.isTCP && t3.rtpChannel == 4 && t3.rtcpChannel == 5);
  size_t rawFramesBefore = c.conn.frames.size();
  for (unsigned i = 8; i < 11; ++i) TASK_CHECK(stepFrame(w, *src, newTcpRtp, i));
  TASK_CHECK(expect.checkLog(newTcpRtp) == 0);
  // Every interleaved RTP frame observed after the channel change used ch4;
  // no stale ch0/ch1 frames.
  for (size_t i = rawFramesBefore; i < c.conn.frames.size(); ++i) {
    TASK_CHECK(c.conn.frames[i].channel == 4 || c.conn.frames[i].channel == 5);
  }
  pumpSteps(*w.sched, 12);
  TASK_CHECK(tcpRtp.rtp.size() == 5); // old channel log receives nothing new

  // Switch TCP -> UDP with a fresh pair.
  UdpPhase u2;
  TASK_CHECK(u2.open(*w.sched));
  c.conn.routes.erase(4); c.conn.routes.erase(5);
  TransportInfo t4 = c.setup(w, url, udpTransportHeader(u2.rtpCap.port, u2.rtcpCap.port));
  TASK_CHECK(!t4.isTCP);
  for (unsigned i = 11; i < 14; ++i) TASK_CHECK(stepFrame(w, *src, u2.rtpLog, i));
  TASK_CHECK(expect.checkLog(u2.rtpLog) == 0);

  // Aggregate TEARDOWN closes the session and all tracks.
  std::string td = c.within(w, "TEARDOWN", "rtsp://127.0.0.1:" + std::to_string(w.port()) + "/life");
  TASK_CHECK(responseStatus(td) == 200);
  pumpSteps(*w.sched, 8);
  TASK_CHECK(w.server->findTestSession(c.sessionId) == NULL);

  c.close();
  return 0;
}

static int case_lifecycle_rejections_keep_transport(void) {
  World w(true, 30);
  TASK_CHECK(w.server != NULL);

  ServerMediaSession* sms = w.newSms("rej");
  TestSubsession* sub = w.addTrack(sms, 4, False);
  w.publish(sms);
  const std::string url = "rtsp://127.0.0.1:" + std::to_string(w.port()) + "/rej/track1";

  Client c;
  TASK_CHECK(c.connect(w, w.port()));
  UdpPhase u1;
  TASK_CHECK(u1.open(*w.sched));
  TransportInfo t1 = c.setup(w, url, udpTransportHeader(u1.rtpCap.port, u1.rtcpCap.port));
  TASK_CHECK(!t1.isTCP);
  TASK_CHECK(responseStatus(c.within(w, "PLAY", url)) == 200);
  TestFrameSource* src = sub->lastSource;
  TASK_CHECK(src != NULL);
  TASK_CHECK(stepFrame(w, *src, u1.rtpLog, 0));
  size_t goodCount = u1.rtpLog.rtp.size();

  // Each malformed/unknown re-SETUP must be 461; the good UDP transport keeps
  // working after every rejection.
  const char* badTransports[] = {
    "Transport: RTP/AVP;unicast;client_port=0-0\r\n",          // zero ports
    "Transport: RTP/AVP;unicast;client_port=5000-5000\r\n",   // equal ports
    "Transport: RTP/AVP;unicast;client_port=65536-65537\r\n", // out of 16-bit range
    "Transport: RTP/AVP;unicast\r\n",                          // missing pair
    "Transport: RTP/AVP/TCP;unicast;interleaved=1-1\r\n",      // equal channels
    "Transport: RTP/AVP/TCP;unicast;interleaved=256-257\r\n",  // out of 0..255
    "Transport: RTP/AVP/TCP;unicast\r\n",                      // missing channels
    "Transport: RTP/SAVP;unicast;client_port=5004-5005\r\n",   // unknown protocol
    "Transport: RAW/RAW/UDP;unicast;client_port=5004-5005\r\n",// unsupported mode
    "Transport: RTP/AVP;multicast;client_port=5004-5005\r\n",  // multicast rejected
    "Transport: RTP/AVP;unicast;client_port=5004\r\n",          // single port (incomplete pair)
  };
  for (size_t i = 0; i < sizeof badTransports / sizeof badTransports[0]; ++i) {
    std::string resp = c.request(w, "SETUP", url,
                                 std::string(badTransports[i])
                                 + "Session: " + hex8(c.sessionId) + "\r\n");
    TASK_CHECK(responseStatus(resp) == 461);
    // Original destination still receives the next frame.
    TASK_CHECK(stepFrame(w, *src, u1.rtpLog, 1u + (unsigned)i));
    TASK_CHECK(u1.rtpLog.rtp.size() == goodCount + i + 1);
  }

  // A valid re-SETUP to a new UDP pair still succeeds after the rejections.
  UdpPhase u2;
  TASK_CHECK(u2.open(*w.sched));
  TransportInfo t2 = c.setup(w, url, udpTransportHeader(u2.rtpCap.port, u2.rtcpCap.port));
  TASK_CHECK(!t2.isTCP);
  TASK_CHECK(stepFrame(w, *src, u2.rtpLog, 99));
  TASK_CHECK(u2.rtpLog.rtp.size() == 1);

  c.close();
  return 0;
}

static int case_lifecycle_feature_off_legacy_path(void) {
  // With the flag left at its default (off), a repeat SETUP keeps the
  // historical pause/delete/recreate behavior: the live source/sink are
  // rebuilt and the source-creation counter grows.
  World w(false /*reconfiguration disabled*/, 30);
  TASK_CHECK(w.server != NULL);

  ServerMediaSession* sms = w.newSms("legacy");
  TestSubsession* sub = w.addTrack(sms, 5, False);
  w.publish(sms);
  const std::string url = "rtsp://127.0.0.1:" + std::to_string(w.port()) + "/legacy/track1";

  Client c;
  TASK_CHECK(c.connect(w, w.port()));
  UdpPhase u1;
  TASK_CHECK(u1.open(*w.sched));
  TransportInfo t1 = c.setup(w, url, udpTransportHeader(u1.rtpCap.port, u1.rtcpCap.port));
  TASK_CHECK(!t1.isTCP);
  TASK_CHECK(responseStatus(c.within(w, "PLAY", url)) == 200);
  TestFrameSource* src1 = sub->lastSource;
  TASK_CHECK(src1 != NULL);
  TASK_CHECK(sub->sourceCreations == 1);
  TASK_CHECK(stepFrame(w, *src1, u1.rtpLog, 0));
  TASK_CHECK(u1.rtpLog.rtp.size() == 1);

  // Repeat SETUP with new ports under the legacy path -> old stream deleted,
  // a brand-new source/sink/StreamState created.
  UdpPhase u2;
  TASK_CHECK(u2.open(*w.sched));
  TransportInfo t2 = c.setup(w, url, udpTransportHeader(u2.rtpCap.port, u2.rtcpCap.port));
  TASK_CHECK(!t2.isTCP);
  TASK_CHECK(sub->sourceCreations == 2);
  TASK_CHECK(sub->sinkCreations == 2);
  TestFrameSource* src2 = sub->lastSource;
  TASK_CHECK(src2 != NULL && src2 != src1);

  // The legacy re-SETUP does not auto-play; a fresh PLAY starts the new stream.
  TASK_CHECK(responseStatus(c.within(w, "PLAY", url)) == 200);
  TASK_CHECK(stepFrame(w, *src2, u2.rtpLog, 0));
  TASK_CHECK(u2.rtpLog.rtp.size() == 1);
  TASK_CHECK(u2.rtpLog.rtp[0].ssrc != 0);

  c.close();
  return 0;
}

static int case_lifecycle_control_disconnect(void) {
  World w(true, 30);
  TASK_CHECK(w.server != NULL);

  ServerMediaSession* sms = w.newSms("disc");
  TestSubsession* sub = w.addTrack(sms, 6, False);
  w.publish(sms);
  const std::string url = "rtsp://127.0.0.1:" + std::to_string(w.port()) + "/disc/track1";

  Client c;
  TASK_CHECK(c.connect(w, w.port()));
  UdpPhase u1;
  TASK_CHECK(u1.open(*w.sched));
  c.setup(w, url, udpTransportHeader(u1.rtpCap.port, u1.rtcpCap.port));
  TASK_CHECK(responseStatus(c.within(w, "PLAY", url)) == 200);
  TestFrameSource* src = sub->lastSource;
  TASK_CHECK(src != NULL);
  TASK_CHECK(stepFrame(w, *src, u1.rtpLog, 0));

  // Move the track to TCP interleaved on the control connection so the
  // fTCPStreamingDatabase registry holds this (session,track).
  DestLog tcpRtp, tcpRtcp;
  c.conn.routes[0] = &tcpRtp;
  c.conn.routes[1] = &tcpRtcp;
  TransportInfo t = c.setup(w, url, tcpTransportHeader(0, 1));
  TASK_CHECK(t.isTCP);
  TASK_CHECK(stepFrame(w, *src, tcpRtp, 1));
  TASK_CHECK(tcpRtp.rtp.size() == 1);

  u_int32_t sid = c.sessionId;
  TASK_CHECK(sid != 0);

  // Drop the control connection without TEARDOWN.  The server must observe
  // EOF, run stopTCPStreamingOnSocket()/deleteStreamByTrack(), and reclaim the
  // client session (no dangling TCP channel/callback).
  c.close();
  bool reclaimed = false;
  for (int i = 0; i < 300; ++i) {
    w.sched->pumpOnce();
    if (w.server->findTestSession(sid) == NULL) { reclaimed = true; break; }
  }
  TASK_CHECK(reclaimed);

  // Give any deferred descriptor destruction / handler handoff a chance to run.
  pumpSteps(*w.sched, 16);
  TASK_CHECK(w.server->findTestSession(sid) == NULL);
  return 0;
}

////////////////////////////////////////////////////////////
// task_cases registration (consumed by task_support/driver.c)
////////////////////////////////////////////////////////////

const struct task_case task_cases[] = {
  { "migration",  "udp_tcp_udp_continuity_and_rr_migration",
    case_migration_continuity },

  { "isolation",  "two_tracks_independent_destinations_and_channel_conflict",
    case_isolation_two_tracks },
  { "isolation",  "reuse_first_source_other_subscriber_untouched",
    case_isolation_reuse_first_source },

  { "lifecycle", "pause_switch_repeat_channel_change_teardown",
    case_lifecycle_pause_repeat_teardown },
  { "lifecycle", "invalid_and_unknown_transport_returns_461_keeps_old",
    case_lifecycle_rejections_keep_transport },
  { "lifecycle", "feature_disabled_keeps_legacy_delete_recreate",
    case_lifecycle_feature_off_legacy_path },
  { "lifecycle", "control_connection_disconnect_cleans_channels",
    case_lifecycle_control_disconnect },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
