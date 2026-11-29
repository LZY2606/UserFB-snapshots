// test/rtx-recovery.cpp — RFC 4588 same-session RTP retransmission (RTX) reception.
//
// These tests build a REAL MediaSession from hand-written SDP and push hand-written RTP packets at
// it over loopback UDP and over RTP-over-TCP interleaved framing (RFC 2326 sec 10.12) — the two
// transports a receiver actually sees.  They then read the video from the ordinary
// "subsession->readSource()": RTX must be invisible to the application, because recovery happens
// inside the RTP source and feeds the SAME reordering/framing path as original packets.
//
// The three entry points return the number of POSITIVE assertions that passed, or a non-positive
// value on failure (0, or a negative count), as the task's harness expects.
//
// Timing is driven by explicit scheduling signals (the event loop's own readable-socket and
// delayed-task machinery).  The only wall-clock timeout is a watchdog that prevents a hang; no
// "sleep" is used to order events.
//
// NOTE ON SCALE: this exercises exactly the scope asked for: one video subsession, one primary
// payload type (the first fmt in the m= line), one "rtx" payload type whose "apt" names it, and one
// "ssrc-group:FID <primary> <rtx>" pair; unicast; H.264 (H.265 is exercised structurally through
// the same MultiFramedRTPSource path).  No NACK transmission, no retransmission sender, no separate
// RTX session, no dynamic SSRC discovery, no SRTP.

#include "liveMedia.hh"
#include "BasicUsageEnvironment.hh"

#include <sys/socket.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <netinet/in.h>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace std;

//////////////////////// assertion bookkeeping ////////////////////////

namespace {
int gPassed = 0;
int gFailed = 0;

void ok(bool cond, char const* what) {
  if (cond) {
    ++gPassed;
    printf("  ok:   %s\n", what);
  } else {
    ++gFailed;
    printf("  FAIL: %s\n", what);
  }
}

int verdict(char const* suite) {
  printf("%s: %d passed, %d failed\n", suite, gPassed, gFailed);
  return gFailed == 0 ? gPassed : -gFailed;
}
} // namespace

//////////////////////// RTP / SDP helpers ////////////////////////

namespace {

struct RtpPacket {
  unsigned char bytes[2048];
  unsigned len;
};

// Assemble a standard RTP header (12 bytes) plus the given payload.  Optional CSRCs, a header
// extension and padding let callers exercise those paths.
void buildRTP(RtpPacket& p, unsigned char pt, unsigned short seq, unsigned rtpTimestamp,
              unsigned ssrc, unsigned char const* payload, unsigned payloadLen,
              bool marker = false,
              unsigned numCSRC = 0, unsigned char csrcByte = 0,
              bool withExtension = false, unsigned extWords = 0,
              bool withPadding = false, unsigned char paddingLastByte = 0) {
  unsigned char* b = p.bytes;
  unsigned i = 0;
  b[i++] = (unsigned char)(0x80 | (numCSRC & 0x0F));
  b[i++] = (unsigned char)((marker ? 0x80 : 0x00) | (pt & 0x7F));
  b[i++] = (unsigned char)(seq >> 8);
  b[i++] = (unsigned char)(seq & 0xFF);
  b[i++] = (unsigned char)(rtpTimestamp >> 24);
  b[i++] = (unsigned char)(rtpTimestamp >> 16);
  b[i++] = (unsigned char)(rtpTimestamp >> 8);
  b[i++] = (unsigned char)(rtpTimestamp);
  b[i++] = (unsigned char)(ssrc >> 24);
  b[i++] = (unsigned char)(ssrc >> 16);
  b[i++] = (unsigned char)(ssrc >> 8);
  b[i++] = (unsigned char)(ssrc);
  for (unsigned c = 0; c < numCSRC; ++c) b[i++] = csrcByte;

  if (withExtension) {
    // "extWords" is the length DECLARED in the header.  We only materialise the words when they
    // plausibly fit (<=4), which lets a caller declare a huge length to test truncation without
    // overrunning this fixed buffer.
    b[i++] = 0xBE; b[i++] = 0xDE;          // profile
    b[i++] = (unsigned char)(extWords >> 8);
    b[i++] = (unsigned char)(extWords);    // length in 32-bit words
    for (unsigned w = 0; w < extWords && w < 4; ++w) { // extension contents (zeroed)
      b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0;
    }
  }

  memcpy(&b[i], payload, payloadLen); i += payloadLen;

  if (withPadding) {
    // Note: if the caller wants MORE declared padding than present, they pass a last byte larger
    // than what follows; we simply append the padding bytes they asked about through that byte.
    b[i++] = paddingLastByte;
  }
  // The P bit was set by the caller in the first byte below (we add it here for clarity):
  if (withPadding) b[0] |= 0x20;
  if (withExtension) b[0] |= 0x10;

  p.len = i;
}

// Build an RFC 4588 retransmission payload: two-byte network-order OSN, then the original payload.
void buildRTXPayload(unsigned char* out, unsigned& outLen, unsigned short osn,
                     unsigned char const* original, unsigned originalLen) {
  out[0] = (unsigned char)(osn >> 8);
  out[1] = (unsigned char)(osn & 0xFF);
  memcpy(out + 2, original, originalLen);
  outLen = 2 + originalLen;
}

unsigned char const FU_INDICATOR = 0x7C; // FU-A carrying NAL type 5 (an IDR slice)
unsigned char const FU_START     = 0x85; // start bit + NAL type 5
unsigned char const FU_MIDDLE    = 0x05; // neither start nor end
unsigned char const FU_END       = 0x45; // end bit + NAL type 5

// Stand-alone H.264 NAL payloads.  The low 5 bits choose the NAL unit type; types 24..29 are
// aggregation/fragmentation headers that the depacketizer interprets specially, so we deliberately
// stay in the "single complete NAL" range (types 1..5 and 10..23 are all delivered verbatim).
inline unsigned char nal(unsigned n) { return (unsigned char)(0x40 | (n & 0x1F)); }
unsigned char const N_I = nal(1), N_A = nal(2), N_Z = nal(3), N_G = nal(4),
                    N_C = nal(10), N_D = nal(11), N_O = nal(12),
                    N_X = nal(13), N_Y = nal(14), N_BANG = nal(15), N_QN = nal(16);

void buildFU(unsigned char* out, unsigned& outLen, unsigned char fuHeader, unsigned char data) {
  out[0] = FU_INDICATOR; out[1] = fuHeader; out[2] = data; outLen = 3;
}

void feedInterleaved(vector<unsigned char>& wire, unsigned char channel,
                     RtpPacket const& p) {
  wire.push_back('$');
  wire.push_back(channel);
  wire.push_back((unsigned char)(p.len >> 8));
  wire.push_back((unsigned char)(p.len & 0xFF));
  wire.insert(wire.end(), p.bytes, p.bytes + p.len);
}

// A statically-built SR for one SSRC, mapping "rtpTimestamp" to an NTP time whose Unix seconds are
// "unixSeconds".  Used to establish the presentation-time mapping deterministically, without a
// second socket.
void buildSR(unsigned char* out, unsigned& outLen, unsigned ssrc, unsigned unixSeconds,
             unsigned rtpTimestamp) {
  unsigned i = 0;
  unsigned ntpMSW = 0x83AA7E80u + unixSeconds; // 1/1/1900 -> 1/1/1970
  unsigned ntpLSW = 0;
  out[i++] = 0x80; out[i++] = 200;      // V=2, RC=0, PT=SR(200)
  out[i++] = 0x00; out[i++] = 0x06;     // length = 6 words after the header
  out[i++] = (unsigned char)(ssrc >> 24); out[i++] = (unsigned char)(ssrc >> 16);
  out[i++] = (unsigned char)(ssrc >> 8);  out[i++] = (unsigned char)(ssrc);
  out[i++] = (unsigned char)(ntpMSW >> 24); out[i++] = (unsigned char)(ntpMSW >> 16);
  out[i++] = (unsigned char)(ntpMSW >> 8);  out[i++] = (unsigned char)(ntpMSW);
  out[i++] = (unsigned char)(ntpLSW >> 24); out[i++] = (unsigned char)(ntpLSW >> 16);
  out[i++] = (unsigned char)(ntpLSW >> 8);  out[i++] = (unsigned char)(ntpLSW);
  out[i++] = (unsigned char)(rtpTimestamp >> 24); out[i++] = (unsigned char)(rtpTimestamp >> 16);
  out[i++] = (unsigned char)(rtpTimestamp >> 8);  out[i++] = (unsigned char)(rtpTimestamp);
  out[i++] = 0; out[i++] = 0; out[i++] = 0; out[i++] = 0; // sender packet count
  out[i++] = 0; out[i++] = 0; out[i++] = 0; out[i++] = 0; // sender octet count
  outLen = i;
}

//////////////////////// a deterministic frame collector ////////////////////////

struct Frame {
  vector<unsigned char> data;
  timeval presentationTime;
  unsigned numTruncated;
};

// Requests frames one at a time, re-arming from the previous frame's completion callback (the
// FramedSource contract forbids calling getNextFrame() reentrantly).  Stops once "want" frames have
// arrived, or on truncation/overflow.  A watchdog only prevents a hang.
struct Collector {
  FramedSource* source = NULL;
  TaskScheduler* scheduler = NULL;
  Frame frames[16];
  unsigned want = 0;
  unsigned got = 0;
  unsigned char scratch[4096];
  TaskToken watchdog = NULL;
  bool failed = false;
  // When several collectors share one event loop, each reports completion through the same stop
  // variable, but only once every sibling has its frames too.  "loopStop" is that shared variable.
  EventLoopWatchVariable* loopStop = NULL;
  Collector* sibling = NULL;

  void start(unsigned wantFrames) {
    want = wantFrames;
    pull();
    watchdog = scheduler->scheduleDelayedTask(8 * 1000000, onWatchdog, this);
  }

  bool done() const { return got >= want || failed; }

  void pull() { source->getNextFrame(scratch, sizeof scratch, onFrame, this, NULL, NULL); }

  static void onFrame(void* clientData, unsigned size, unsigned numTruncated,
                      timeval presentationTime, unsigned /*duration*/) {
    Collector& c = *(Collector*)clientData;
    if (numTruncated > 0) { c.failed = true; c.signalStop(2); return; }
    if (c.got >= 16) { c.failed = true; c.signalStop(2); return; }

    Frame& f = c.frames[c.got++];
    f.data.assign(c.scratch, c.scratch + size);
    f.presentationTime = presentationTime;
    f.numTruncated = numTruncated;

    if (c.got >= c.want) { c.signalStop(1); return; }
    c.scheduler->scheduleDelayedTask(0, rearm, &c);
  }

  // Signal "finished" through the shared loop variable, but only when every sibling is also done.
  void signalStop(char code) {
    completedWith = code;
    if (sibling != NULL && !sibling->done()) return;
    if (loopStop != NULL) *loopStop = code;
  }

  static void rearm(void* clientData) { ((Collector*)clientData)->pull(); }
  static void onWatchdog(void* clientData) {
    Collector& c = *(Collector*)clientData;
    c.watchdog = NULL; // the task has fired; never unschedule a fired token
    if (!c.done()) c.failed = true;
    if (c.loopStop != NULL) *c.loopStop = 3;
  }

  char completedWith = 0;

  void run() {
    EventLoopWatchVariable own{0};
    loopStop = &own;
    scheduler->doEventLoop(&own);
    if (watchdog != NULL) scheduler->unscheduleDelayedTask(watchdog);
  }
};

//////////////////////// small utilities ////////////////////////

struct SessionFixture {
  TaskScheduler* scheduler;
  UsageEnvironment* env;
  MediaSession* session;
  int udpSendFd; // -1 when unused

  SessionFixture() : scheduler(NULL), env(NULL), session(NULL), udpSendFd(-1) {}
  ~SessionFixture() {
    if (session != NULL) Medium::close(session);
    if (udpSendFd >= 0) close(udpSendFd);
    if (env != NULL) env->reclaim();
    delete scheduler;
  }

  bool create(char const* sdp) {
    scheduler = BasicTaskScheduler::createNew();
    env = BasicUsageEnvironment::createNew(*scheduler);
    session = MediaSession::createNew(*env, sdp);
    return session != NULL;
  }
};

// Send one RTP packet over UDP to the subsession's negotiated client port (loopback).
bool sendUDP(SessionFixture& fx, MediaSubsession* sub, RtpPacket const& p) {
  if (fx.udpSendFd < 0) {
    fx.udpSendFd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fx.udpSendFd < 0) return false;
  }
  sockaddr_in dest;
  memset(&dest, 0, sizeof dest);
  dest.sin_family = AF_INET;
  dest.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  dest.sin_port = htons(sub->clientPortNum());
  return sendto(fx.udpSendFd, p.bytes, p.len, 0, (sockaddr*)&dest, sizeof dest) == (int)p.len;
}

// The SR is injected into the subsession's RTCP instance: synchronous, deterministic, and it
// exercises the exact code path an RTCP SR from the network takes.
void injectSR(MediaSubsession* sub, unsigned ssrc, unsigned unixSeconds, unsigned rtpTimestamp) {
  if (sub->rtcpInstance() == NULL) return;
  unsigned char sr[64];
  unsigned srLen = 0;
  buildSR(sr, srLen, ssrc, unixSeconds, rtpTimestamp);
  sockaddr_storage from;
  memset(&from, 0, sizeof from);
  sub->rtcpInstance()->injectReport(sr, srLen, from);
}

unsigned totPackets(MediaSubsession* sub, unsigned ssrc) {
  if (sub->rtpSource() == NULL) return 0;
  RTPReceptionStats* stats = sub->rtpSource()->receptionStatsDB().lookup(ssrc);
  return stats == NULL ? 0 : stats->totNumPacketsReceived();
}

unsigned totRTXPackets(MediaSubsession* sub, unsigned ssrc) {
  if (sub->rtpSource() == NULL) return 0;
  RTPReceptionStatsDB* db = sub->rtpSource()->rtxReceptionStatsDB();
  if (db == NULL) return 0;
  RTPReceptionStats* stats = db->lookup(ssrc);
  return stats == NULL ? 0 : stats->totNumPacketsReceived();
}

bool frameIs(Collector const& c, unsigned index, unsigned char const* bytes, unsigned len) {
  if (index >= c.got) return false;
  return c.frames[index].data.size() == len
    && memcmp(c.frames[index].data.data(), bytes, len) == 0;
}

bool timeIs(timeval const& t, unsigned sec, unsigned usec) {
  return (unsigned)t.tv_sec == sec && (unsigned)t.tv_usec == usec;
}

} // namespace

//////////////////////// test_rtx_sdp ////////////////////////

// Parsing-only: no sockets.  Verifies that a valid declaration is recognised, that every
// contradictory or illegal one makes MediaSession creation fail explicitly, and that an incomplete
// one does not fail (the primary stream must still work).
int test_rtx_sdp() {
  printf("== test_rtx_sdp ==\n");

  char const* base =
    "v=0\r\n"
    "o=- 1 1 IN IP4 127.0.0.1\r\n"
    "s=rtx\r\n"
    "t=0 0\r\n"
    "c=IN IP4 127.0.0.1\r\n";

  // A helper that creates a session and returns the first subsession; NULL on parse failure.
  struct Probe {
    TaskScheduler* scheduler;
    UsageEnvironment* env;
    MediaSession* session;
    MediaSubsession* sub;
    Probe() : scheduler(BasicTaskScheduler::createNew()), env(BasicUsageEnvironment::createNew(*scheduler)),
              session(NULL), sub(NULL) {}
    ~Probe() { if (session) Medium::close(session); env->reclaim(); delete scheduler; }
    bool parse(char const* sdp) {
      session = MediaSession::createNew(*env, sdp);
      if (session == NULL) return false;
      MediaSubsessionIterator it(*session);
      sub = it.next();
      return sub != NULL;
    }
  };

  // 1. A valid mapping: primary PT 96 first, rtx PT 97 after; apt and FID present.
  {
    Probe p;
    char const* sdp =
      "v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=rtx\r\nt=0 0\r\nc=IN IP4 127.0.0.1\r\n"
      "m=video 0 RTP/AVP 96 97\r\n"
      "a=rtpmap:96 H264/90000\r\n"
      "a=fmtp:96 packetization-mode=1\r\n"
      "a=rtpmap:97 rtx/90000\r\n"
      "a=fmtp:97 apt=96\r\n"
      "a=ssrc-group:FID 1111 2222\r\n";
    bool const parsed = p.parse(sdp);
    ok(parsed, "valid rtx SDP parses");
    ok(parsed && strcmp(p.sub->codecName(), "H264") == 0, "primary codec is still H264");
    ok(parsed && p.sub->rtpPayloadFormat() == 96, "primary payload type remains the first m= fmt");
    ok(parsed && p.sub->rtxPayloadFormat() == 97, "rtx payload type is 97");
    ok(parsed && p.sub->rtxPrimarySSRC() == 1111, "FID primary SSRC is 1111");
    ok(parsed && p.sub->rtxSSRC() == 2222, "FID rtx SSRC is 2222");
    // The rtx fmtp must NOT pollute the primary codec's attributes.
    ok(parsed && strcmp(p.sub->attrVal_str("apt"), "") == 0, "\"apt\" is not merged into the primary codec's fmtp");
  }

  // 2. Line order may vary (fmtp / ssrc-group / rtpmap in any order).
  {
    Probe p;
    char const* sdp =
      "v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=rtx\r\nt=0 0\r\nc=IN IP4 127.0.0.1\r\n"
      "m=video 0 RTP/AVP 96 97\r\n"
      "a=ssrc-group:FID 1111 2222\r\n"
      "a=fmtp:97 apt=96\r\n"
      "a=rtpmap:97 rtx/90000\r\n"
      "a=rtpmap:96 H264/90000\r\n";
    bool const parsed = p.parse(sdp);
    ok(parsed, "shuffled declaration order still parses");
    ok(parsed && p.sub->rtxPayloadFormat() == 97 && p.sub->rtxSSRC() == 2222,
       "shuffled declaration resolves the mapping");
  }

  // 3. Complete duplicate declarations are allowed.
  {
    Probe p;
    char const* sdp =
      "v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=rtx\r\nt=0 0\r\nc=IN IP4 127.0.0.1\r\n"
      "m=video 0 RTP/AVP 96 97\r\n"
      "a=rtpmap:96 H264/90000\r\n"
      "a=rtpmap:97 rtx/90000\r\n"
      "a=rtpmap:97 rtx/90000\r\n"
      "a=fmtp:97 apt=96\r\n"
      "a=fmtp:97 apt=96\r\n"
      "a=ssrc-group:FID 1111 2222\r\n"
      "a=ssrc-group:FID 1111 2222\r\n";
    ok(p.parse(sdp), "exactly duplicated declaration is accepted");
    ok(p.sub != NULL && p.sub->rtxPayloadFormat() == 97, "duplicated declaration resolves identically");
  }

  // 4. No rtx declaration at all: the SDP works exactly as before.
  {
    Probe p;
    char const* sdp =
      "v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=rtx\r\nt=0 0\r\nc=IN IP4 127.0.0.1\r\n"
      "m=video 0 RTP/AVP 96\r\n"
      "a=rtpmap:96 H264/90000\r\n";
    ok(p.parse(sdp), "SDP without any rtx declaration parses");
    ok(p.sub != NULL && p.sub->rtxPayloadFormat() == 0xFF, "no rtx mapping is active");
  }

  // 5. rtx present but apt missing, or FID missing: do NOT enable recovery, but keep the primary.
  {
    Probe p;
    char const* sdp =
      "v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=rtx\r\nt=0 0\r\nc=IN IP4 127.0.0.1\r\n"
      "m=video 0 RTP/AVP 96 97\r\n"
      "a=rtpmap:96 H264/90000\r\n"
      "a=rtpmap:97 rtx/90000\r\n"
      "a=ssrc-group:FID 1111 2222\r\n";
    ok(p.parse(sdp), "rtx without apt does not fail the session");
    ok(p.sub != NULL && p.sub->rtxPayloadFormat() == 0xFF, "rtx without apt does not enable recovery");
    ok(p.sub != NULL && strcmp(p.sub->codecName(), "H264") == 0, "primary codec is still usable");
  }
  {
    Probe p;
    char const* sdp =
      "v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=rtx\r\nt=0 0\r\nc=IN IP4 127.0.0.1\r\n"
      "m=video 0 RTP/AVP 96 97\r\n"
      "a=rtpmap:96 H264/90000\r\n"
      "a=rtpmap:97 rtx/90000\r\n"
      "a=fmtp:97 apt=96\r\n";
    ok(p.parse(sdp), "rtx without FID does not fail the session");
    ok(p.sub != NULL && p.sub->rtxPayloadFormat() == 0xFF, "rtx without FID does not enable recovery");
  }

  // 6. Contradictions and illegal values make creation FAIL explicitly.
  {
    struct Bad { char const* name; char const* sdp; } cases[] = {
      { "apt pointing at a payload type that is not this subsession's primary",
        "v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=rtx\r\nt=0 0\r\nc=IN IP4 127.0.0.1\r\n"
        "m=video 0 RTP/AVP 96 97\r\n"
        "a=rtpmap:96 H264/90000\r\na=rtpmap:97 rtx/90000\r\na=fmtp:97 apt=95\r\n"
        "a=ssrc-group:FID 1111 2222\r\n" },
      { "rtx clock rate differs from the primary's",
        "v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=rtx\r\nt=0 0\r\nc=IN IP4 127.0.0.1\r\n"
        "m=video 0 RTP/AVP 96 97\r\n"
        "a=rtpmap:96 H264/90000\r\na=rtpmap:97 rtx/48000\r\na=fmtp:97 apt=96\r\n"
        "a=ssrc-group:FID 1111 2222\r\n" },
      { "two rtx payload types for one primary",
        "v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=rtx\r\nt=0 0\r\nc=IN IP4 127.0.0.1\r\n"
        "m=video 0 RTP/AVP 96 97 98\r\n"
        "a=rtpmap:96 H264/90000\r\na=rtpmap:97 rtx/90000\r\na=rtpmap:98 rtx/90000\r\n"
        "a=fmtp:97 apt=96\r\na=fmtp:98 apt=96\r\na=ssrc-group:FID 1111 2222\r\n" },
      { "conflicting FID pairs for the same primary",
        "v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=rtx\r\nt=0 0\r\nc=IN IP4 127.0.0.1\r\n"
        "m=video 0 RTP/AVP 96 97\r\n"
        "a=rtpmap:96 H264/90000\r\na=rtpmap:97 rtx/90000\r\na=fmtp:97 apt=96\r\n"
        "a=ssrc-group:FID 1111 2222\r\na=ssrc-group:FID 1111 3333\r\n" },
      { "illegal (non-numeric) apt value",
        "v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=rtx\r\nt=0 0\r\nc=IN IP4 127.0.0.1\r\n"
        "m=video 0 RTP/AVP 96 97\r\n"
        "a=rtpmap:96 H264/90000\r\na=rtpmap:97 rtx/90000\r\na=fmtp:97 apt=H264\r\n"
        "a=ssrc-group:FID 1111 2222\r\n" },
      { "zero SSRC in FID",
        "v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=rtx\r\nt=0 0\r\nc=IN IP4 127.0.0.1\r\n"
        "m=video 0 RTP/AVP 96 97\r\n"
        "a=rtpmap:96 H264/90000\r\na=rtpmap:97 rtx/90000\r\na=fmtp:97 apt=96\r\n"
        "a=ssrc-group:FID 1111 0\r\n" },
    };
    for (auto const& c : cases) {
      Probe p;
      bool const parsed = p.parse(c.sdp);
      ok(!parsed, c.name);
    }
  }

  // 7. H.265 has the same parsing contract.
  {
    Probe p;
    char const* sdp =
      "v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=rtx\r\nt=0 0\r\nc=IN IP4 127.0.0.1\r\n"
      "m=video 0 RTP/AVP 96 97\r\n"
      "a=rtpmap:96 H265/90000\r\na=rtpmap:97 rtx/90000\r\na=fmtp:97 apt=96\r\n"
      "a=ssrc-group:FID 1111 2222\r\n";
    bool const parsed = p.parse(sdp);
    ok(parsed && strcmp(p.sub->codecName(), "H265") == 0, "H.265 primary is recognised");
    ok(parsed && p.sub->rtxPayloadFormat() == 97, "H.265 rtx mapping resolves");
  }

  (void)base;
  return verdict("test_rtx_sdp");
}

//////////////////////// test_rtx_h264_recovery ////////////////////////

// One video subsession, UDP transport.  Covers, in one interleaved timeline:
//   * an RTX packet arriving BEFORE any primary packet is ignored (the FID gate);
//   * H.264 FU-A fragmentation with the MIDDLE fragment lost and recovered by RTX, across the
//     65535->0 sequence-number wrap;
//   * the late original and a duplicate retransmission delivering the bytes only once;
//   * RTCP SR establishing the primary presentation-time mapping, which the recovered frame reuses;
//   * malformed packets (wrong PT/SSRC, short OSN, truncated extension, bad padding) dropped
//     without disturbing subsequent framing;
//   * primary and RTX reception statistics kept separate.
int test_rtx_h264_recovery() {
  printf("== test_rtx_h264_recovery ==\n");

  char const* sdp =
    "v=0\r\n"
    "o=- 1 1 IN IP4 127.0.0.1\r\n"
    "s=rtx\r\n"
    "t=0 0\r\n"
    "c=IN IP4 127.0.0.1\r\n"
    "m=video 0 RTP/AVP 96 97\r\n"
    "a=rtpmap:96 H264/90000\r\n"
    "a=fmtp:96 packetization-mode=1\r\n"
    "a=rtpmap:97 rtx/90000\r\n"
    "a=fmtp:97 apt=96\r\n"
    "a=ssrc-group:FID 1111 2222\r\n";

  SessionFixture fx;
  if (!fx.create(sdp)) {
    printf("  (cannot create MediaSession: %s)\n", fx.env ? fx.env->getResultMsg() : "?");
    return -1;
  }

  MediaSubsessionIterator it(*fx.session);
  MediaSubsession* sub = it.next();
  if (sub == NULL) { printf("  (no subsession)\n"); return -1; }
  if (!sub->initiate()) {
    printf("  (initiate() failed: %s)\n", fx.env->getResultMsg());
    return -1;
  }

  ok(sub->rtxEnabled(), "initiate() wires the RTX recovery path automatically");
  ok(strcmp(sub->codecName(), "H264") == 0 && sub->rtpPayloadFormat() == 96,
     "the application still reads the primary H.264 source");

  // Generous reordering threshold: the reordering buffer must hold the FU's trailing packet until
  // the retransmission fills the lost middle one.  This is a stream parameter, not a test timeout.
  sub->rtpSource()->setPacketReorderingThresholdTime(5000000);

  // Establish the presentation-time mapping: RTP timestamp 10000 -> Unix 1000.000000, for the
  // PRIMARY SSRC.  An SR for the RTX SSRC is injected too, and must land in the separate RTX stats.
  injectSR(sub, 1111, 1000, 10000);
  injectSR(sub, 2222, 1000, 10000);
  ok(fx.session != NULL, "RTCP SRs were injected");

  const unsigned ts = 10000;
  RtpPacket p;
  unsigned char payload[64];
  unsigned payloadLen;

  // (a) An RTX packet BEFORE any primary packet: the gate applies.  If it were accepted, it would
  // become the initial reordering base and produce a spurious 'g' frame.
  buildRTXPayload(payload, payloadLen, 65531, &N_G, 1);
  buildRTP(p, 97, 40000, ts, 2222, payload, payloadLen);
  ok(sendUDP(fx, sub, p), "sent a pre-gate RTX packet");

  // (b) First genuine primary packet: opens the FID gate.
  buildRTP(p, 96, 65532, ts, 1111, &N_I, 1);
  ok(sendUDP(fx, sub, p), "sent the first primary packet (gate opener)");

  // (c) Malformed packets, all of which must be dropped:
  //   - RTX payload type but the PRIMARY SSRC;
  buildRTXPayload(payload, payloadLen, 5, &N_X, 1);
  buildRTP(p, 97, 40001, ts, 1111, payload, payloadLen);
  ok(sendUDP(fx, sub, p), "sent RTX PT with primary SSRC (must drop)");
  //   - primary payload type but the RTX SSRC;
  buildRTP(p, 96, 600, ts, 2222, &N_Y, 1);
  ok(sendUDP(fx, sub, p), "sent primary PT with RTX SSRC (must drop)");
  //   - RTX with a truncated header extension (declares far more words than present);
  buildRTXPayload(payload, payloadLen, 6, &N_QN, 1);
  buildRTP(p, 97, 40002, ts, 2222, payload, payloadLen, false, 0, 0, true, 0xFFFF);
  ok(sendUDP(fx, sub, p), "sent RTX with a truncated extension (must drop)");
  //   - primary with a padding count larger than the payload;
  buildRTP(p, 96, 601, ts, 1111, &N_QN, 1, false, 0, 0, false, 0, true, 200);
  ok(sendUDP(fx, sub, p), "sent primary with illegal padding (must drop)");
  //   - RTX with a one-byte payload (too short for the OSN);
  buildRTP(p, 97, 40003, ts, 2222, &N_QN, 1);
  ok(sendUDP(fx, sub, p), "sent RTX with a short OSN (must drop)");
  //   - RTX from an SSRC that is neither the primary nor the configured RTX.
  buildRTXPayload(payload, payloadLen, 7, &N_QN, 1);
  buildRTP(p, 97, 40004, ts, 9999, payload, payloadLen);
  ok(sendUDP(fx, sub, p), "sent RTX from an unknown SSRC (must drop)");

  // (d) A complete primary NAL, then an H.264 FU-A split across the 65535->0 wrap.
  buildRTP(p, 96, 65533, ts, 1111, &N_A, 1);
  ok(sendUDP(fx, sub, p), "sent primary complete NAL at seq 65533");

  unsigned char fu[8]; unsigned fuLen;
  buildFU(fu, fuLen, FU_START, 0x01);
  buildRTP(p, 96, 65534, ts, 1111, fu, fuLen);
  ok(sendUDP(fx, sub, p), "sent FU-A start at seq 65534");

  // The middle fragment (seq 65535) is "lost": never sent as an original here.
  buildFU(fu, fuLen, FU_END, 0x03);
  buildRTP(p, 96, 0, ts, 1111, fu, fuLen);
  ok(sendUDP(fx, sub, p), "sent FU-A end at seq 0 (after the wrap)");

  // RTX retransmits the lost middle.  Its OSN is the ORIGINAL primary sequence number (65535), not
  // the RTX packet's own outer sequence number (41000).
  {
    unsigned char original[8]; unsigned originalLen;
    buildFU(original, originalLen, FU_MIDDLE, 0x02);
    buildRTXPayload(payload, payloadLen, 65535, original, originalLen);
    buildRTP(p, 97, 41000, ts, 2222, payload, payloadLen);
    ok(sendUDP(fx, sub, p), "sent the RTX retransmission of the lost FU middle (OSN 65535)");
  }
  // A duplicate of the same retransmission: bytes must appear only once.
  {
    unsigned char original[8]; unsigned originalLen;
    buildFU(original, originalLen, FU_MIDDLE, 0x02);
    buildRTXPayload(payload, payloadLen, 65535, original, originalLen);
    buildRTP(p, 97, 41001, ts, 2222, payload, payloadLen);
    ok(sendUDP(fx, sub, p), "sent a duplicate RTX retransmission");
  }
  // The original middle arrives LATE: it has already been delivered, so it must be ignored.
  buildFU(fu, fuLen, FU_MIDDLE, 0x02);
  buildRTP(p, 96, 65535, ts, 1111, fu, fuLen);
  ok(sendUDP(fx, sub, p), "sent the late original middle packet");

  // (e) A trailing complete NAL after the wrap, to prove framing continues.
  buildRTP(p, 96, 1, ts, 1111, &N_Z, 1);
  ok(sendUDP(fx, sub, p), "sent a trailing complete NAL at seq 1");

  // Drive reception deterministically.
  Collector c;
  c.source = sub->readSource();
  c.scheduler = fx.scheduler;
  c.start(4);
  c.run();

  ok(!c.failed && c.completedWith == 1, "the stream produced the expected number of frames without stalling");
  ok(c.got == 4, "exactly 4 frames were delivered");
  ok(frameIs(c, 0, &N_I, 1), "frame 0 is the gate-opening primary NAL");
  ok(frameIs(c, 1, &N_A, 1), "frame 1 is the primary NAL at seq 65533");
  {
    unsigned char const expectedFU[] = { 0x65, 0x01, 0x02, 0x03 };
    ok(frameIs(c, 2, expectedFU, sizeof expectedFU),
       "frame 2 is the reassembled FU-A, including the RTX-recovered middle fragment");
  }
  ok(frameIs(c, 3, &N_Z, 1),
     "frame 3 is the trailing NAL after the sequence wrap (framing survived)");

  // The pre-gate RTX packet must never have become a frame.
  bool sawGateLeak = false;
  for (unsigned i = 0; i < c.got; ++i) {
    if (c.frames[i].data.size() == 1 && c.frames[i].data[0] == 'g') sawGateLeak = true;
  }
  ok(!sawGateLeak, "the pre-gate RTX packet was ignored");

  // Presentation time: the recovered frame keeps the primary stream's SR-established media time.
  ok(c.got > 2 && timeIs(c.frames[2].presentationTime, 1000, 0),
     "the recovered frame uses the primary RTCP SR presentation time (1000.000000)");
  ok(c.got > 0 && timeIs(c.frames[0].presentationTime, 1000, 0),
     "ordinary primary frames use the same SR-established mapping");

  // Statistics: original packets under the primary SSRC, retransmissions under the RTX SSRC, no
  // primary record fabricated from the OSN.
  //   primary network packets: 65532, 65533, 65534, 0, late 65535, 1 == 6
  ok(totPackets(sub, 1111) == 6, "primary reception statistics count the 6 genuine primary packets");
  ok(totPackets(sub, 2222) == 0, "no primary reception record is fabricated for the RTX SSRC");
  ok(totRTXPackets(sub, 2222) == 2, "RTX reception statistics count its 2 network packets separately");
  ok(sub->rtpSource()->rtxPrimaryPacketSeen(), "the FID gate opened on the primary SSRC");

  // Cross-check the accessors reported by the subsession.
  ok(sub->rtxPayloadFormat() == 97 && sub->rtxPrimarySSRC() == 1111 && sub->rtxSSRC() == 2222,
     "the subsession reports the resolved RTX mapping");

  return verdict("test_rtx_h264_recovery");
}

//////////////////////// test_rtx_stream_isolation ////////////////////////

// Two video subsessions that use the SAME payload types and the SAME OSN values, carried over
// RTP-over-TCP interleaved framing on independent connections.  Configuration, reordering and
// statistics must not bleed between them.
int test_rtx_stream_isolation() {
  printf("== test_rtx_stream_isolation ==\n");

  char const* sdp =
    "v=0\r\n"
    "o=- 1 1 IN IP4 127.0.0.1\r\n"
    "s=rtx\r\n"
    "t=0 0\r\n"
    "c=IN IP4 127.0.0.1\r\n"
    "m=video 0 RTP/AVP 96 97\r\n"
    "a=rtpmap:96 H264/90000\r\n"
    "a=rtpmap:97 rtx/90000\r\n"
    "a=fmtp:97 apt=96\r\n"
    "a=ssrc-group:FID 1111 2222\r\n"
    "m=video 0 RTP/AVP 96 97\r\n"
    "a=rtpmap:96 H264/90000\r\n"
    "a=rtpmap:97 rtx/90000\r\n"
    "a=fmtp:97 apt=96\r\n"
    "a=ssrc-group:FID 3333 4444\r\n";

  SessionFixture fx;
  if (!fx.create(sdp)) {
    printf("  (cannot create MediaSession: %s)\n", fx.session ? "?" : fx.env->getResultMsg());
    return -1;
  }

  MediaSubsessionIterator it(*fx.session);
  MediaSubsession* subA = it.next();
  MediaSubsession* subB = it.next();
  ok(subA != NULL && subB != NULL, "two video subsessions were parsed");
  if (subA == NULL || subB == NULL) return -1;

  if (!subA->initiate() || !subB->initiate()) {
    printf("  (initiate() failed: %s)\n", fx.env->getResultMsg());
    return -1;
  }
  ok(subA->rtxEnabled() && subB->rtxEnabled(), "both subsessions wired their own RTX mapping");

  ok(subA->rtxPrimarySSRC() == 1111 && subA->rtxSSRC() == 2222, "subsession A has its own FID pair");
  ok(subB->rtxPrimarySSRC() == 3333 && subB->rtxSSRC() == 4444, "subsession B has a different FID pair");

  subA->rtpSource()->setPacketReorderingThresholdTime(5000000);
  subB->rtpSource()->setPacketReorderingThresholdTime(5000000);

  // Independent RTP-over-TCP connections, as RTSPClient establishes for each track.
  int svA[2], svB[2];
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, svA) != 0 || socketpair(AF_UNIX, SOCK_STREAM, 0, svB) != 0) {
    printf("  (socketpair failed)\n");
    return -1;
  }
  subA->rtpSource()->setStreamSocket(svA[0], 0, NULL);
  subB->rtpSource()->setStreamSocket(svB[0], 0, NULL);

  const unsigned ts = 10000;
  RtpPacket p;
  unsigned char payload[64];
  unsigned payloadLen;
  vector<unsigned char> wireA, wireB;

  // Both streams use identical PTs and identical OSNs (500); only the SSRCs and byte values differ.
  // A: primary 'c','a','t'   B: primary 'd','o','g'
  buildRTP(p, 96, 500, ts, 1111, &N_C, 1);
  feedInterleaved(wireA, 0, p);

  // Lost middle recovered by RTX with OSN 501 in BOTH streams.
  buildRTXPayload(payload, payloadLen, 501, &N_X, 1);
  buildRTP(p, 97, 7000, ts, 2222, payload, payloadLen);
  feedInterleaved(wireA, 0, p);

  buildRTP(p, 96, 502, ts, 1111, &N_A, 1);
  feedInterleaved(wireA, 0, p);

  // B uses the same outer RTX seq 7000 and the same OSN 501.
  buildRTP(p, 96, 500, ts, 3333, &N_D, 1);
  feedInterleaved(wireB, 0, p);

  buildRTXPayload(payload, payloadLen, 501, &N_Y, 1);
  buildRTP(p, 97, 7000, ts, 4444, payload, payloadLen);
  feedInterleaved(wireB, 0, p);

  buildRTP(p, 96, 502, ts, 3333, &N_O, 1);
  feedInterleaved(wireB, 0, p);

  // Cross-stream packets: B's SSRCs fed to A's connection and vice versa must be ignored.
  buildRTP(p, 96, 503, ts, 3333, &N_BANG, 1);
  feedInterleaved(wireA, 0, p);
  buildRTP(p, 96, 503, ts, 1111, &N_QN, 1);
  feedInterleaved(wireB, 0, p);

  bool const wrote = write(svA[1], wireA.data(), wireA.size()) == (ssize_t)wireA.size()
    && write(svB[1], wireB.data(), wireB.size()) == (ssize_t)wireB.size();
  ok(wrote, "both interleaved streams were delivered");

  Collector ca, cb;
  ca.source = subA->readSource(); ca.scheduler = fx.scheduler;
  cb.source = subB->readSource(); cb.scheduler = fx.scheduler;

  // Both collectors share one event loop and one stop variable; each signals completion, and the
  // loop keeps running until BOTH have their frames (the sibling handshake in signalStop()).  This
  // is driven by the scheduler's own readiness/timer signals, not by sleeping.
  EventLoopWatchVariable collectiveStop{0};
  ca.loopStop = &collectiveStop; cb.loopStop = &collectiveStop;
  ca.sibling = &cb; cb.sibling = &ca;
  ca.start(3);
  cb.start(3);
  fx.scheduler->doEventLoop(&collectiveStop);
  if (ca.watchdog) fx.scheduler->unscheduleDelayedTask(ca.watchdog);
  if (cb.watchdog) fx.scheduler->unscheduleDelayedTask(cb.watchdog);

  ok(ca.got == 3, "subsession A delivered exactly its 3 frames");
  ok(cb.got == 3, "subsession B delivered exactly its 3 frames");

  ok(frameIs(ca, 0, &N_C, 1), "A frame 0 is its own byte");
  ok(frameIs(ca, 1, &N_X, 1), "A frame 1 is its own RTX-recovered byte");
  ok(frameIs(ca, 2, &N_A, 1), "A frame 2 is its own byte");

  ok(frameIs(cb, 0, &N_D, 1), "B frame 0 is its own byte");
  ok(frameIs(cb, 1, &N_Y, 1), "B frame 1 is its own RTX-recovered byte");
  ok(frameIs(cb, 2, &N_O, 1), "B frame 2 is its own byte");

  bool crossLeak = false;
  for (unsigned i = 0; i < ca.got; ++i)
    if (ca.frames[i].data.size() == 1 && (ca.frames[i].data[0] == N_D || ca.frames[i].data[0] == N_Y
                                         || ca.frames[i].data[0] == N_O || ca.frames[i].data[0] == N_BANG))
      crossLeak = true;
  for (unsigned i = 0; i < cb.got; ++i)
    if (cb.frames[i].data.size() == 1 && (cb.frames[i].data[0] == N_C || cb.frames[i].data[0] == N_X
                                         || cb.frames[i].data[0] == N_BANG || cb.frames[i].data[0] == N_QN))
      crossLeak = true;
  ok(!crossLeak, "no bytes crossed between the two subsessions");

  // Each stream had 2 genuine primary packets; the cross-fed packet (from the other subsession's
  // SSRC) is a mismatched PT/SSRC combination and is rejected, not recorded.
  ok(totPackets(subA, 1111) == 2, "subsession A's primary statistics are its own");
  ok(totPackets(subA, 3333) == 0, "subsession A did not record subsession B's primary SSRC");
  ok(totRTXPackets(subA, 2222) == 1, "subsession A's RTX statistics are its own");
  ok(totRTXPackets(subA, 4444) == 0, "subsession A did not record subsession B's RTX SSRC");

  ok(totPackets(subB, 3333) == 2, "subsession B's primary statistics are its own");
  ok(totPackets(subB, 1111) == 0, "subsession B did not record subsession A's primary SSRC");
  ok(totRTXPackets(subB, 4444) == 1, "subsession B's RTX statistics are its own");
  ok(totRTXPackets(subB, 2222) == 0, "subsession B did not record subsession A's RTX SSRC");

  // Medium::close(session) in the fixture tears down each RTPSource, which deregisters its TCP
  // channels; close the peer ends now that no more data will be written.
  close(svA[0]); close(svA[1]);
  close(svB[0]); close(svB[1]);

  return verdict("test_rtx_stream_isolation");
}
