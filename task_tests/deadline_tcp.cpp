// Tests for the opt-in, deadline-aware RTP/RTCP-over-TCP send queue in RTPInterface.
//
// These drive the PRODUCTION entry points (RTPInterface::enableSendQueue / sendPacket /
// sendQueueStep) through injected in-memory substitutes, and check the ACTUAL bytes the
// production write path produces and the wait state it settles into. They do NOT re-implement
// the queue here: a test that proves only its own copy of the logic proves nothing about the
// code that ships (the exact failure class the repo's header-only models exist to avoid).
//
// Three groups, registered through task_support/check.h's task_cases:
//   framing   -- $$$'$'+channel+uint16 length+payload framing, byte cap, oversize refusal,
//                copied payload, default (non-queue) mode unchanged;
//   deadlines -- media clock / playout deadlines, RTP wraparound, fractional-deadline expiry,
//                a frame blocked on EAGAIN while later frames expire, capacity reclamation;
//   lifecycle -- short writes / EAGAIN / EINTR / hard error, channel removal, last-interface
//                teardown cancelling tasks, and fd reuse after teardown.
//
// The in-memory writer is scripted to replay short writes, EAGAIN, EINTR and a hard error exactly
// as asked; the clock is advanceable; both are wired through the public overrides.

#include "RTPInterface.hh"
#include "RTPPlayoutDeadline.hh"
#include "BasicUsageEnvironment.hh"
#include "GroupsockHelper.hh"
#include "check.h"

#include <map>
#include <vector>
#include <deque>
#include <cstdio>
#include <cstring>
#include <string>

////////// Test harness: scripted writer + advanceable clock //////////

struct ScriptStep {
  enum Kind { STEP_SHORT, STEP_EAGAIN, STEP_EINTR, STEP_FATAL, STEP_FULL } kind;
  unsigned shortBytes; // for STEP_SHORT: how many bytes to accept
};

struct WriterScript {
  std::deque<ScriptStep> steps; // consumed one per write() call; when empty -> FULL accepts all
  std::vector<unsigned char> out; // bytes actually written, concatenated
  int fatalErrno = ECONNRESET;
};

struct Clock {
  int64_t nowUs = 0;
};

static std::map<int, WriterScript*>& writerScripts() { static std::map<int, WriterScript*> s; return s; }
static Clock* g_clock = NULL;

static int64_t testClock(void*) { return g_clock ? g_clock->nowUs : 0; }

static int testWriter(void*, int sockNum, unsigned char const* data, unsigned bytes) {
  WriterScript* w = writerScripts()[sockNum];
  if (w == NULL) { return (int)bytes; } // no script: accept everything
  if (!w->steps.empty()) {
    ScriptStep s = w->steps.front(); w->steps.pop_front();
    switch (s.kind) {
      case ScriptStep::STEP_EAGAIN: errno = EAGAIN; return -1;
      case ScriptStep::STEP_EINTR:  errno = EINTR;  return -1;
      case ScriptStep::STEP_FATAL:  errno = w->fatalErrno; return -1;
      case ScriptStep::STEP_SHORT: {
        unsigned n = s.shortBytes > bytes ? bytes : s.shortBytes;
        for (unsigned i = 0; i < n; ++i) w->out.push_back(data[i]);
        return (int)n;
      }
      case ScriptStep::STEP_FULL: break;
    }
  }
  for (unsigned i = 0; i < bytes; ++i) w->out.push_back(data[i]);
  return (int)bytes;
}

////////// Environment + fixture helpers //////////

class TestOwner : public Medium {
public:
  TestOwner(UsageEnvironment& e) : Medium(e) {}
  ~TestOwner() {}
};

struct Fixture {
  TaskScheduler* scheduler;
  UsageEnvironment* env;
  Groupsock* gs;
  TestOwner* owner;
  RTPInterface* iface;
  int pair[2];      // a real socketpair, so the DEFAULT writer (real send()) has a live fd
  int sockNum;      // == pair[0]

  Fixture() {
    scheduler = BasicTaskScheduler::createNew();
    env = BasicUsageEnvironment::createNew(*scheduler);
    sockaddr_storage address{}; address.ss_family = AF_INET;
    gs = new Groupsock(*env, address, Port(0), 1);
    gs->removeAllDestinations();
    owner = new TestOwner(*env);
    iface = new RTPInterface(owner, gs);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) { pair[0] = pair[1] = -1; }
    sockNum = pair[0];
  }
  ~Fixture() {
    delete iface;         // detaches the queue (last interface -> cancels tasks, frees state)
    delete owner;
    delete gs;
    env->reclaim();
    delete scheduler;
    if (pair[0] >= 0) { close(pair[0]); close(pair[1]); }
  }
};

// A fixture whose socket number is forced to 'sock', so a test can observe a specific fd and a
// reused fd explicitly. The underlying socketpair fd is whatever the OS gives us; we simply tell
// the RTPInterface to use 'sock' as the stream socket number (the writer is scripted by that
// number, so the real fd is irrelevant except for the default-mode test).
struct ForcedFixture {
  TaskScheduler* scheduler;
  UsageEnvironment* env;
  Groupsock* gs;
  TestOwner* owner;
  RTPInterface* iface;
  int pair[2];
  int sockNum;

  ForcedFixture(int sock) : sockNum(sock) {
    scheduler = BasicTaskScheduler::createNew();
    env = BasicUsageEnvironment::createNew(*scheduler);
    sockaddr_storage address{}; address.ss_family = AF_INET;
    gs = new Groupsock(*env, address, Port(0), 1);
    gs->removeAllDestinations();
    owner = new TestOwner(*env);
    iface = new RTPInterface(owner, gs);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) { pair[0] = pair[1] = -1; }
  }
  ~ForcedFixture() {
    delete iface;
    delete owner;
    delete gs;
    env->reclaim();
    delete scheduler;
    if (pair[0] >= 0) { close(pair[0]); close(pair[1]); }
  }
};

// Build an RTP packet with a given timestamp and a distinguishing payload byte.
static std::vector<unsigned char> makeRTP(uint32_t ts, unsigned char marker, unsigned payloadLen = 8) {
  std::vector<unsigned char> p(12 + payloadLen);
  p[0] = 0x80; p[1] = 96; p[2] = 0; p[3] = 1; // V=2, PT=96, seq=1
  p[4] = (unsigned char)(ts >> 24); p[5] = (unsigned char)(ts >> 16);
  p[6] = (unsigned char)(ts >> 8);  p[7] = (unsigned char)(ts);
  p[8] = 0; p[9] = 0; p[10] = 0; p[11] = 0; // SSRC
  for (unsigned i = 12; i < p.size(); ++i) p[i] = marker;
  return p;
}

// Count of complete '$' frames in the scripted writer's output. Verifies framing end-to-end.
static bool checkFrames(std::vector<unsigned char> const& out,
                        std::vector<std::pair<unsigned char, std::vector<unsigned char> > >& expected) {
  size_t i = 0, k = 0;
  while (i < out.size()) {
    if (i + 4 > out.size() || out[i] != '$') return false;
    unsigned char ch = out[i + 1];
    unsigned len = ((unsigned)out[i + 2] << 8) | out[i + 3];
    if (i + 4 + len > out.size()) return false;
    if (k >= expected.size()) return false;
    if (expected[k].first != ch) return false;
    if (len != expected[k].second.size()) return false;
    if (memcmp(&out[i + 4], expected[k].second.empty() ? NULL : &expected[k].second[0], len) != 0) return false;
    i += 4 + len;
    ++k;
  }
  return k == expected.size();
}

////////// framing //////////

static int run_framing_basic_fifo() {
  g_clock = new Clock;
  ForcedFixture f(11);
  WriterScript* w = new WriterScript;
  writerScripts()[11] = w;

  RTPInterface::setSendQueueClock(*f.env, testClock, NULL);
  RTPInterface::setSendQueueWriter(*f.env, testWriter, NULL);

  f.iface->addStreamSocket(11, 2, NULL);
  TASK_CHECK(f.iface->enableSendQueue(1024));

  std::vector<unsigned char> p1 = makeRTP(1000, 0xA1);
  std::vector<unsigned char> p2 = makeRTP(1000, 0xA2); // same timestamp, second fragment
  std::vector<unsigned char> p3 = makeRTP(2000, 0xA3);
  TASK_CHECK(f.iface->sendPacket(&p1[0], p1.size()));
  TASK_CHECK(f.iface->sendPacket(&p2[0], p2.size()));
  TASK_CHECK(f.iface->sendPacket(&p3[0], p3.size()));

  // The caller may now overwrite its buffers: the queue owns copies.
  std::vector<unsigned char> p1orig = p1;
  p1.assign(p1.size(), 0xEE);
  p3.assign(p3.size(), 0xEE);

  unsigned w1 = RTPInterface::sendQueueStep(*f.env, 11);
  TASK_CHECK(w1 > 0);
  std::vector<std::pair<unsigned char, std::vector<unsigned char> > > exp;
  exp.push_back(std::make_pair((unsigned char)2, p1orig));
  exp.push_back(std::make_pair((unsigned char)2, p2));
  std::vector<unsigned char> p3orig = makeRTP(2000, 0xA3);
  exp.push_back(std::make_pair((unsigned char)2, p3orig));
  TASK_CHECK(checkFrames(w->out, exp));
  TASK_CHECK(RTPInterface::sendQueueOwedBytes(*f.env, 11) == 0);

  delete w; writerScripts()[11] = NULL; delete g_clock; g_clock = NULL;
  return 0;
}

static int run_framing_byte_cap() {
  g_clock = new Clock; g_clock->nowUs = 1000;
  ForcedFixture f(12);
  WriterScript* w = new WriterScript; writerScripts()[12] = w;
  RTPInterface::setSendQueueClock(*f.env, testClock, NULL);
  RTPInterface::setSendQueueWriter(*f.env, testWriter, NULL);

  f.iface->addStreamSocket(12, 2, NULL);
  // Cap room for a 12-byte payload frame (4+12=16). First frame fits; second would exceed.
  TASK_CHECK(f.iface->enableSendQueue(20));
  std::vector<unsigned char> a = makeRTP(100, 0x11, 0 /*payload*/); // 12-byte packet -> 16-byte frame
  std::vector<unsigned char> b = makeRTP(200, 0x22, 4);            // 16-byte packet -> 20-byte frame
  TASK_CHECK(f.iface->sendPacket(&a[0], a.size()));
  // The byte cap counts unwritten bytes: after 16 queued (not yet stepped), only 4 remain.
  TASK_CHECK(RTPInterface::sendQueueOwedBytes(*f.env, 12) == 16);
  Boolean const queued = f.iface->sendPacket(&b[0], b.size()); // needs 20 more, only 4 available
  TASK_CHECK(!queued); // refused; the already-queued fresh frame is NOT evicted

  RTPInterface::sendQueueStep(*f.env, 12);
  TASK_CHECK(RTPInterface::sendQueueOwedBytes(*f.env, 12) == 0);
  TASK_CHECK(RTPInterface::sendQueuePending(*f.env, 12) == False);

  delete w; writerScripts()[12] = NULL; delete g_clock; g_clock = NULL;
  return 0;
}

static int run_framing_oversize_refused() {
  ForcedFixture f(13);
  WriterScript* w = new WriterScript; writerScripts()[13] = w;
  RTPInterface::setSendQueueWriter(*f.env, testWriter, NULL);
  f.iface->addStreamSocket(13, 2, NULL);
  TASK_CHECK(f.iface->enableSendQueue(1000000));

  // A payload of 65536 cannot be framed by a 16-bit length; it must be refused, not truncated.
  std::vector<unsigned char> big(RTPPlayoutDeadline::MAX_PAYLOAD_BYTES + 1);
  big[0] = 0x80; big[1] = 96;
  TASK_CHECK(!f.iface->sendPacket(&big[0], big.size()));
  TASK_CHECK(RTPInterface::sendQueueOwedBytes(*f.env, 13) == 0);
  TASK_CHECK(w->out.empty());

  // Exactly 65535 IS framable.
  std::vector<unsigned char> ok(RTPPlayoutDeadline::MAX_PAYLOAD_BYTES);
  ok[0] = 0x80; ok[1] = 96;
  TASK_CHECK(f.iface->sendPacket(&ok[0], ok.size()));
  RTPInterface::sendQueueStep(*f.env, 13);
  TASK_CHECK(w->out.size() == 4 + RTPPlayoutDeadline::MAX_PAYLOAD_BYTES);
  TASK_CHECK(w->out[2] == 0xFF && w->out[3] == 0xFF); // full 16-bit length, not truncated

  delete w; writerScripts()[13] = NULL;
  return 0;
}

static int run_framing_default_mode_unchanged() {
  // Queue mode NOT enabled: sendPacket must go out immediately through the ordinary TCP path,
  // exactly as before (the baseline contract the task must preserve). Uses a REAL socketpair so
  // the production send() writer actually runs and its bytes are read back.
  Fixture f; // real pair[0]/pair[1]
  f.iface->addStreamSocket(f.sockNum, 7, NULL);
  std::vector<unsigned char> p = makeRTP(5, 0x55);
  TASK_CHECK(f.iface->sendPacket(&p[0], p.size()));
  // The ordinary path writes the '$'+channel+len+payload frame synchronously.
  std::vector<unsigned char> out;
  unsigned char buf[512];
  for (;;) {
    ssize_t r = recv(f.pair[1], buf, sizeof(buf), MSG_DONTWAIT);
    if (r <= 0) break;
    for (ssize_t i = 0; i < r; ++i) out.push_back(buf[i]);
  }
  TASK_CHECK(out.size() == 4 + p.size());
  TASK_CHECK(out[0] == '$' && out[1] == 7 && out[2] == 0 && out[3] == (unsigned char)p.size());
  TASK_CHECK(memcmp(&out[4], &p[0], p.size()) == 0);
  // No queue was ever created, so nothing is pending on the queue path.
  TASK_CHECK(RTPInterface::sendQueuePending(*f.env, f.sockNum) == False);
  TASK_CHECK(f.iface->sendQueueEnabled() == False);
  return 0;
}

////////// deadlines //////////

// floor division helper used to express the expected negative-deadline value.
static int64_t floorDiv(int64_t a, int64_t b) {
  int64_t q = a / b;
  if ((a % b) != 0 && ((a % b) < 0) != (b < 0)) --q;
  return q;
}

static int run_deadlines_rtp_wraparound() {
  // Base timestamp near the 32-bit wrap. A later timestamp that has wrapped must get a positive
  // (future) deadline, not a huge negative one.
  using namespace RTPPlayoutDeadline;
  uint32_t const base = 0xFFFFF000u;
  uint32_t const later = 0x00001000u; // 0x2000 ticks past base, across the wrap
  int64_t const d = deadlineUs(later, base, 90000, /*localBaseUs*/0, /*playoutBufferUs*/0);
  // 0x2000 / 90000 s = 8192 * 1e6 / 90000 us ~= 91022 us (floor)
  int64_t const want = ((int64_t)0x2000 * 1000000) / 90000;
  TASK_CHECK(d == want);
  TASK_CHECK(d > 0);

  // A timestamp just BEFORE the base is negative (in the past), rounded DOWN.
  uint32_t const before = base - 1;
  int64_t const d2 = deadlineUs(before, base, 90000, 0, 0);
  TASK_CHECK(d2 < 0);
  int64_t const wantNeg = floorDiv(((int64_t)(-1) * 1000000), 90000);
  TASK_CHECK(d2 == wantNeg);
  return 0;
}

static int run_deadlines_expire_before_start() {
  g_clock = new Clock; g_clock->nowUs = 0;
  ForcedFixture f(21);
  WriterScript* w = new WriterScript; writerScripts()[21] = w;
  RTPInterface::setSendQueueClock(*f.env, testClock, NULL);
  RTPInterface::setSendQueueWriter(*f.env, testWriter, NULL);

  f.iface->addStreamSocket(21, 2, NULL);
  TASK_CHECK(f.iface->enableSendQueue(4096));
  // clock rate 1000 Hz, base ts 1000 == local base 0, playout buffer 50ms. A packet with ts 1000
  // is due at 50000us; ts 2000 at 1050000us.
  TASK_CHECK(f.iface->setSendQueueMediaClock(1000, 1000, 0, 50000));

  // At now = 0, a frame due at 50000us is fresh; a frame with ts in the past (ts 0 -> -1000000us
  // offset +50ms = -950000us) is already expired and must be refused at enqueue.
  std::vector<unsigned char> late = makeRTP(0, 0xBAD);
  TASK_CHECK(!f.iface->sendPacket(&late[0], late.size()));
  TASK_CHECK(RTPInterface::sendQueueOwedBytes(*f.env, 21) == 0);

  std::vector<unsigned char> fresh = makeRTP(1000, 0xF1);
  TASK_CHECK(f.iface->sendPacket(&fresh[0], fresh.size()));
  TASK_CHECK(RTPInterface::sendQueueOwedBytes(*f.env, 21) == 4 + fresh.size());

  // Advance past the fresh frame's deadline without stepping: the next step expires it
  // (no bytes were ever written for it), writing nothing.
  g_clock->nowUs = 60000;
  unsigned written = RTPInterface::sendQueueStep(*f.env, 21);
  TASK_CHECK(written == 0);         // nothing written
  TASK_CHECK(w->out.empty());
  TASK_CHECK(RTPInterface::sendQueueOwedBytes(*f.env, 21) == 0);

  delete w; writerScripts()[21] = NULL; delete g_clock; g_clock = NULL;
  return 0;
}

static int run_deadlines_fractional() {
  using namespace RTPPlayoutDeadline;
  // 90kHz: one tick = 11.111..us. Timestamp 1 tick past base -> floor(1e6/90000) = 11us.
  int64_t const d = deadlineUs(1, 0, 90000, 0, 0);
  TASK_CHECK(d == 11);
  // 10 ticks -> 111111us floor (111.111..ms).
  TASK_CHECK(deadlineUs(10, 0, 90000, 0, 0) == 111111);
  // Playout buffer adds on top, in microseconds.
  TASK_CHECK(deadlineUs(0, 0, 90000, 100000, 1000000) == 1100000);
  return 0;
}

static int run_deadlines_expired_behind_blocked_head() {
  // The head is blocked on EAGAIN (an in-progress frame that MUST finish). A later not-started
  // frame behind it expires and its capacity must be freed even while the head is stuck.
  g_clock = new Clock; g_clock->nowUs = 0;
  ForcedFixture f(22);
  WriterScript* w = new WriterScript;
  writerScripts()[22] = w;

  RTPInterface::setSendQueueClock(*f.env, testClock, NULL);
  RTPInterface::setSendQueueWriter(*f.env, testWriter, NULL);
  f.iface->addStreamSocket(22, 2, NULL);
  TASK_CHECK(f.iface->enableSendQueue(4096));
  TASK_CHECK(f.iface->setSendQueueMediaClock(1000, 1000, 0, 0)); // due == local base + offset

  // First frame due at 1000000us (ts 1000 == offset 0... wait: ts 1000 - base 1000 = 0 -> due 0).
  // Give it a real future deadline by using ts 2000 => due 1000000us, and immediately block it:
  // the writer's first call accepts only 2 bytes (header) then EAGAINs, so the frame is in progress
  // and can never be expired.
  std::vector<unsigned char> head = makeRTP(2000, 0x11, 200); // due 1s
  w->steps.push_back({ScriptStep::STEP_SHORT, 2}); // accept 2 bytes of header
  w->steps.push_back({ScriptStep::STEP_EAGAIN, 0});
  TASK_CHECK(f.iface->sendPacket(&head[0], head.size()));
  RTPInterface::sendQueueStep(*f.env, 22); // writes 2 bytes, then EAGAIN -> head in progress
  TASK_CHECK(w->out.size() == 2);
  TASK_CHECK(RTPInterface::sendQueueOwedBytes(*f.env, 22) == (4 + head.size()) - 2);

  // A second frame behind it, due at 0 (ts 1000) — will expire at now=0 already? due = 0, so
  // isExpired(0,0) is true: it would have been refused at enqueue. Use a near-future one instead
  // by advancing the clock after enqueue.
  std::vector<unsigned char> behind = makeRTP(1001, 0x22, 4); // due 1000us
  TASK_CHECK(f.iface->sendPacket(&behind[0], behind.size())); // fresh at now=0 (due 1000us)

  // Advance past both deadlines. The head is in progress -> must stay. The not-started frame
  // behind it is expired -> must be dropped and its capacity freed.
  g_clock->nowUs = 2000000;
  unsigned const before = RTPInterface::sendQueueOwedBytes(*f.env, 22);
  RTPInterface::sendQueueStep(*f.env, 22); // writer next step = EAGAIN (script exhausted)
  unsigned const after = RTPInterface::sendQueueOwedBytes(*f.env, 22);
  TASK_CHECK(after < before);          // capacity released by the expired behind-frame
  TASK_CHECK(after == (4 + head.size()) - 2); // only the in-progress head remains

  // Now let the head finish (script empty -> writer accepts all). Its full remaining body goes out,
  // proving an in-progress frame is never truncated by a later expiry.
  delete w;
  w = new WriterScript; writerScripts()[22] = w;
  RTPInterface::sendQueueStep(*f.env, 22);
  TASK_CHECK(RTPInterface::sendQueueOwedBytes(*f.env, 22) == 0);
  delete w; writerScripts()[22] = NULL; delete g_clock; g_clock = NULL;
  return 0;
}

////////// lifecycle //////////

static int run_lifecycle_short_eagain_eintr() {
  // Exercise the write loop directly against the scripted writer: a short write resumes from the
  // offset, EAGAIN waits (no data consumed), EINTR retries without consuming data.
  g_clock = new Clock; g_clock->nowUs = 0;
  ForcedFixture f(31);
  WriterScript* w = new WriterScript; writerScripts()[31] = w;
  RTPInterface::setSendQueueClock(*f.env, testClock, NULL);
  RTPInterface::setSendQueueWriter(*f.env, testWriter, NULL);
  f.iface->addStreamSocket(31, 2, NULL);
  TASK_CHECK(f.iface->enableSendQueue(4096));

  std::vector<unsigned char> p = makeRTP(70, 0x31, 40);
  TASK_CHECK(f.iface->sendPacket(&p[0], p.size()));
  unsigned const total = 4 + p.size();

  // SHORT (2), EINTR (consume nothing), SHORT (3), EAGAIN (consume nothing), FULL (rest).
  w->steps.push_back({ScriptStep::STEP_SHORT, 2});
  w->steps.push_back({ScriptStep::STEP_EINTR, 0});
  w->steps.push_back({ScriptStep::STEP_SHORT, 3});
  w->steps.push_back({ScriptStep::STEP_EAGAIN, 0});
  unsigned written = RTPInterface::sendQueueStep(*f.env, 31);
  // 2 + 3 accepted before EAGAIN; the EINTR and EAGAIN calls consumed nothing.
  TASK_CHECK(w->out.size() == 5);
  TASK_CHECK(written == 5);
  TASK_CHECK(RTPInterface::sendQueueOwedBytes(*f.env, 31) == total - 5);
  TASK_CHECK(RTPInterface::sendQueuePending(*f.env, 31));

  // Drain the rest (script empty -> accepts all).
  RTPInterface::sendQueueStep(*f.env, 31);
  TASK_CHECK(w->out.size() == total);
  TASK_CHECK(RTPInterface::sendQueueOwedBytes(*f.env, 31) == 0);

  // The actual frames must be intact and correctly framed (resumed from the right offsets).
  std::vector<std::pair<unsigned char, std::vector<unsigned char> > > exp;
  exp.push_back(std::make_pair((unsigned char)2, p));
  TASK_CHECK(checkFrames(w->out, exp));

  delete w; writerScripts()[31] = NULL; delete g_clock; g_clock = NULL;
  return 0;
}

static int run_lifecycle_hard_error() {
  g_clock = new Clock; g_clock->nowUs = 0;
  ForcedFixture f(32);
  WriterScript* w = new WriterScript; writerScripts()[32] = w;
  RTPInterface::setSendQueueClock(*f.env, testClock, NULL);
  RTPInterface::setSendQueueWriter(*f.env, testWriter, NULL);
  f.iface->addStreamSocket(32, 2, NULL);
  TASK_CHECK(f.iface->enableSendQueue(4096));

  std::vector<unsigned char> p = makeRTP(80, 0x41, 10);
  TASK_CHECK(f.iface->sendPacket(&p[0], p.size()));
  w->steps.push_back({ScriptStep::STEP_FATAL, 0}); // ECONNRESET on the first write
  RTPInterface::sendQueueStep(*f.env, 32);
  // The queue is terminated: state freed, nothing pending, no bytes out.
  TASK_CHECK(w->out.empty());
  TASK_CHECK(RTPInterface::sendQueuePending(*f.env, 32) == False);
  TASK_CHECK(RTPInterface::sendQueueOwedBytes(*f.env, 32) == 0);
  // Further sends into a terminated queue fail rather than silently vanish.
  TASK_CHECK(!f.iface->sendPacket(&p[0], p.size()));

  delete w; writerScripts()[32] = NULL; delete g_clock; g_clock = NULL;
  return 0;
}

static int run_lifecycle_remove_channel() {
  // Removing the channel drops only the interface's NOT-STARTED frames. An in-progress frame must
  // still be finished; a frame from a DIFFERENT interface (on the same connection) is untouched.
  g_clock = new Clock; g_clock->nowUs = 0;
  ForcedFixture f(33);
  ForcedFixture f2(33); // second interface on the SAME socket
  WriterScript* w = new WriterScript; writerScripts()[33] = w;
  RTPInterface::setSendQueueClock(*f.env, testClock, NULL);
  RTPInterface::setSendQueueWriter(*f.env, testWriter, NULL);
  RTPInterface::setSendQueueClock(*f2.env, testClock, NULL);
  RTPInterface::setSendQueueWriter(*f2.env, testWriter, NULL);

  f.iface->addStreamSocket(33, 2, NULL);
  f2.iface->addStreamSocket(33, 3, NULL);
  TASK_CHECK(f.iface->enableSendQueue(4096));
  TASK_CHECK(f2.iface->enableSendQueue(4096));

  std::vector<unsigned char> a = makeRTP(90, 0x51, 20);
  std::vector<unsigned char> b = makeRTP(90, 0x52, 20);
  std::vector<unsigned char> c = makeRTP(90, 0x53, 20); // channel 3
  TASK_CHECK(f.iface->sendPacket(&a[0], a.size()));   // not started
  TASK_CHECK(f.iface->sendPacket(&b[0], b.size()));   // not started
  TASK_CHECK(f2.iface->sendPacket(&c[0], c.size()));  // channel 3, not started

  // Start 'a' only (accept its header), then block it.
  w->steps.push_back({ScriptStep::STEP_SHORT, 4});
  w->steps.push_back({ScriptStep::STEP_EAGAIN, 0});
  RTPInterface::sendQueueStep(*f.env, 33);
  TASK_CHECK(w->out.size() == 4); // header of 'a' partially... 4 bytes exactly = full header
  TASK_CHECK(RTPInterface::sendQueueOwedBytes(*f.env, 33) == (4+a.size()) - 4 + (4+b.size()) + (4+c.size()));

  // Remove channel 2's interface: 'a' is in progress (keep), 'b' is not started (drop).
  f.iface->removeStreamSocket(33, 2);
  TASK_CHECK(RTPInterface::sendQueueOwedBytes(*f.env, 33)
             == (4+a.size()) - 4 + (4+c.size()));
  // Nothing was written for 'b', so 'a' must not be followed by a truncated body glued to 'b'.
  TASK_CHECK(w->out.size() == 4);

  // Finish 'a', then 'c' (the other interface's frame) should still go out correctly.
  delete w; w = new WriterScript; writerScripts()[33] = w;
  RTPInterface::sendQueueStep(*f.env, 33);
  std::vector<std::pair<unsigned char, std::vector<unsigned char> > > exp;
  exp.push_back(std::make_pair((unsigned char)2, a));
  exp.push_back(std::make_pair((unsigned char)3, c));
  TASK_CHECK(checkFrames(w->out, exp));
  TASK_CHECK(RTPInterface::sendQueueOwedBytes(*f.env, 33) == 0);

  delete w; writerScripts()[33] = NULL; delete g_clock; g_clock = NULL;
  return 0;
}

static int run_lifecycle_fd_reuse() {
  // After the last interface leaves, the queue's state, tasks and fd hooks are all gone. Reusing
  // the same fd for a fresh fixture must not resurrect any of it.
  g_clock = new Clock; g_clock->nowUs = 0;
  {
    ForcedFixture f(34);
    WriterScript* w = new WriterScript; writerScripts()[34] = w;
    RTPInterface::setSendQueueClock(*f.env, testClock, NULL);
    RTPInterface::setSendQueueWriter(*f.env, testWriter, NULL);
    f.iface->addStreamSocket(34, 2, NULL);
    TASK_CHECK(f.iface->enableSendQueue(4096));
    std::vector<unsigned char> p = makeRTP(1, 0x61);
    TASK_CHECK(f.iface->sendPacket(&p[0], p.size()));
    // Do not step: leave one frame queued. The Fixture destructor deletes the interface, which
    // detaches (last member) and destroys the queue, freeing the frame.
    TASK_CHECK(RTPInterface::sendQueueOwedBytes(*f.env, 34) == 4 + p.size());
    delete w; writerScripts()[34] = NULL;
  }
  // The fd is now "free". A new queue on the same fd starts empty, with no stale bytes.
  {
    ForcedFixture f(34);
    WriterScript* w = new WriterScript; writerScripts()[34] = w;
    TASK_CHECK(RTPInterface::sendQueueOwedBytes(*f.env, 34) == 0);
    TASK_CHECK(RTPInterface::sendQueuePending(*f.env, 34) == False);
    f.iface->addStreamSocket(34, 2, NULL);
    TASK_CHECK(f.iface->enableSendQueue(4096));
    std::vector<unsigned char> q = makeRTP(2, 0x62);
    TASK_CHECK(f.iface->sendPacket(&q[0], q.size()));
    RTPInterface::sendQueueStep(*f.env, 34);
    std::vector<std::pair<unsigned char, std::vector<unsigned char> > > exp;
    exp.push_back(std::make_pair((unsigned char)2, q));
    TASK_CHECK(checkFrames(w->out, exp));
    delete w; writerScripts()[34] = NULL;
  }
  delete g_clock; g_clock = NULL;
  return 0;
}

static int run_lifecycle_alt_handler_refused() {
  // Enabling on a connection with an alternative-byte handler must be REFUSED with state unchanged.
  ForcedFixture f(35);
  f.iface->addStreamSocket(35, 2, NULL);
  RTPInterface::setServerRequestAlternativeByteHandler(*f.env, 35, NULL, NULL); // no-op handler
  // Register a real handler: use a harmless function that ignores bytes.
  static int dummyClient = 0;
  struct H { static void fn(void* cd, u_int8_t) { (void)cd; } };
  RTPInterface::setServerRequestAlternativeByteHandler(*f.env, 35, &H::fn, &dummyClient);
  TASK_CHECK(!f.iface->enableSendQueue(4096));     // refused
  TASK_CHECK(f.iface->sendQueueEnabled() == False); // state unchanged
  RTPInterface::clearServerRequestAlternativeByteHandler(*f.env, 35);
  // With the handler cleared, enabling succeeds and normal sends still work.
  TASK_CHECK(f.iface->enableSendQueue(4096));
  std::vector<unsigned char> p = makeRTP(3, 0x71);
  TASK_CHECK(f.iface->sendPacket(&p[0], p.size()));
  return 0;
}

////////// registration //////////

const struct task_case task_cases[] = {
  // framing
  {"framing", "basic_fifo",            run_framing_basic_fifo},
  {"framing", "byte_cap",              run_framing_byte_cap},
  {"framing", "oversize_refused",      run_framing_oversize_refused},
  {"framing", "default_mode_unchanged", run_framing_default_mode_unchanged},
  // deadlines
  {"deadlines", "rtp_wraparound",           run_deadlines_rtp_wraparound},
  {"deadlines", "expire_before_start",      run_deadlines_expire_before_start},
  {"deadlines", "fractional",               run_deadlines_fractional},
  {"deadlines", "expired_behind_blocked",   run_deadlines_expired_behind_blocked_head},
  // lifecycle
  {"lifecycle", "short_eagain_eintr",   run_lifecycle_short_eagain_eintr},
  {"lifecycle", "hard_error",           run_lifecycle_hard_error},
  {"lifecycle", "remove_channel",       run_lifecycle_remove_channel},
  {"lifecycle", "fd_reuse",             run_lifecycle_fd_reuse},
  {"lifecycle", "alt_handler_refused",  run_lifecycle_alt_handler_refused},
};
const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
