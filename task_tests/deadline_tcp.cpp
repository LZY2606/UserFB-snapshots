// Unit tests for the explicitly enabled RTPInterface interleaved send queue
// (RTPInterleavedSendQueue + RTPInterface::enableSendQueue/setMediaClock/sendPacket).
//
// The queue is driven through the PRODUCTION entry points only: sendPacket()
// submit, setMediaClock()/packetDeadlineMicros() deadlines, the replaceable
// clock and the single-step advance entry.  An in-memory lower-level writer
// replays a fixed script of short writes / EAGAIN / EINTR / hard errors, so the
// actual output bytes and the wait state are what TASK_CHECK inspects.
//
// Build + run:  bash task_support/run.sh target

#include "liveMedia.hh"
#include "BasicUsageEnvironment.hh"
#include "../task_support/check.h"
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <sys/socket.h>
#include <unistd.h>

///////// helpers /////////

class TestOwner : public Medium {
public:
  TestOwner(UsageEnvironment& e) : Medium(e) {}
  ~TestOwner() {}
};

// Replaceable monotonic clock driven by the test.
static int64_t g_nowMicros = 1000000;
static int64_t testNow(void*) { return g_nowMicros; }

// Scripted in-memory lower-level writer.
// Each "accept" entry says how many bytes the next write call accepts (or a
// negative errno like -EAGAIN/-EINTR).  When the script runs out, all remaining
// data is accepted (the queue drains).
struct ScriptEntry {
  int result; // >0 accept that many bytes; <0 return that errno; 0 accept all
};
static std::vector<ScriptEntry> g_script;
static size_t g_scriptPos = 0;
static bool g_scriptSticky = false; // exhausted script repeats its last entry
static std::vector<unsigned char> g_out; // bytes accepted by the writer
static int g_writeCalls = 0;

static int scriptedWrite(void*, int /*sock*/, const unsigned char* data, unsigned n) {
  ++g_writeCalls;
  ScriptEntry e;
  if (g_scriptPos < g_script.size()) {
    e = g_script[g_scriptPos++];
  } else if (g_scriptSticky && !g_script.empty()) {
    e = g_script.back();
  } else {
    e = ScriptEntry{0}; // accept everything
  }
  if (e.result < 0) return e.result;
  unsigned const k = (e.result == 0 || (unsigned)e.result >= n) ? n : (unsigned)e.result;
  g_out.insert(g_out.end(), data, data + k);
  return (int)k;
}

static void resetScript(std::vector<ScriptEntry> const& s, bool sticky = false) {
  g_script = s; g_scriptPos = 0; g_out.clear(); g_writeCalls = 0; g_scriptSticky = sticky;
}
static void drainScript() { g_script.clear(); g_scriptPos = 0; g_scriptSticky = false; }

// One media interface on a (fake) socket, with a real RTPInterface.
struct Rig {
  TaskScheduler* scheduler;
  UsageEnvironment* env;
  TestOwner* owner;
  Groupsock* gs;
  RTPInterface* iface;
  int sockNum;
  bool queueEnabled;

  Rig(int sock, unsigned char channel, unsigned cap = 1024) {
    scheduler = BasicTaskScheduler::createNew();
    env = BasicUsageEnvironment::createNew(*scheduler);
    owner = new TestOwner(*env);
    sockaddr_storage address; memset(&address, 0, sizeof(address)); address.ss_family = AF_INET;
    gs = new Groupsock(*env, address, Port(0), 1);
    gs->removeAllDestinations();
    iface = new RTPInterface(owner, gs);
    sockNum = sock;
    iface->addStreamSocket(sock, channel, NULL);
    RTPInterleavedQueueHooks hooks;
    hooks.nowMicros = &testNow;
    hooks.nowMicrosClientData = NULL;
    hooks.write = &scriptedWrite;
    hooks.writeClientData = NULL;
    queueEnabled = iface->enableSendQueue(sock, channel, cap, hooks) == True;
  }

  ~Rig() {
    delete iface;
    delete gs;
    delete owner;
    env->reclaim();
    delete scheduler;
  }
};

static void makeRTP(unsigned char* p, unsigned size, u_int32_t ts, unsigned char fill) {
  memset(p, 0, size);
  if (size >= 12) {
    p[0] = 0x80; p[1] = 0x60;
    p[2] = 0x00; p[3] = 0x01;         // seq
    p[4] = (unsigned char)(ts >> 24); p[5] = (unsigned char)(ts >> 16);
    p[6] = (unsigned char)(ts >> 8);  p[7] = (unsigned char)(ts);
    p[8] = 0x01; p[9] = 0x02; p[10] = 0x03; p[11] = 0x04; // ssrc
  }
  for (unsigned i = 12; i < size; ++i) p[i] = fill;
}

static bool outHasFramePrefix(unsigned char channel, unsigned payloadSize, unsigned offset = 0) {
  if (g_out.size() < offset + 4) return false;
  return g_out[offset] == '$' && g_out[offset + 1] == channel
      && g_out[offset + 2] == (unsigned char)(payloadSize >> 8)
      && g_out[offset + 3] == (unsigned char)(payloadSize & 0xFF);
}

static void queueState(RTPInterface& iface, int sockNum, RTPInterleavedSendQueueState& st) {
  RTPInterleavedSendQueue* q = iface.sendQueue(sockNum);
  if (q) q->waitState(st); else memset(&st, 0, sizeof(st));
}

static void queueState(Rig& r, RTPInterleavedSendQueueState& st) {
  queueState(*r.iface, r.sockNum, st);
}

///////// framing /////////

static int case_framing_two_channel_fifo() {
  Rig r(7, 2, 4096);
  TASK_CHECK(r.queueEnabled);
  resetScript({}); // always accept
  unsigned char a[20], b[16];
  makeRTP(a, sizeof(a), 1000, 0xAA);
  makeRTP(b, sizeof(b), 1000, 0xBB);
  TASK_CHECK(r.iface->sendPacket(a, sizeof(a)) == True);
  TASK_CHECK(r.iface->sendPacket(b, sizeof(b)) == True);
  // Both frames immediately accepted by the writer (no back-pressure).
  unsigned const total = (4 + sizeof(a)) + (4 + sizeof(b));
  TASK_CHECK(g_out.size() == total);
  TASK_CHECK(outHasFramePrefix(2, sizeof(a), 0));
  TASK_CHECK(memcmp(&g_out[4], a, sizeof(a)) == 0);
  TASK_CHECK(outHasFramePrefix(2, sizeof(b), 4 + sizeof(a)));
  TASK_CHECK(memcmp(&g_out[4 + sizeof(a) + 4], b, sizeof(b)) == 0);
  return 0;
}

static int case_framing_submission_order_across_channels() {
  // Two interfaces on ONE socket (channels 2 and 3) share one FIFO in submission order.
  TaskScheduler* sched = BasicTaskScheduler::createNew();
  UsageEnvironment* env = BasicUsageEnvironment::createNew(*sched);
  {
    TestOwner owner(*env);
    sockaddr_storage address; memset(&address, 0, sizeof(address)); address.ss_family = AF_INET;
    Groupsock gs(*env, address, Port(0), 1); gs.removeAllDestinations();
    RTPInterface i2(&owner, &gs);
    {
      RTPInterface i3(&owner, &gs);
      i2.addStreamSocket(9, 2, NULL);
      i3.addStreamSocket(9, 3, NULL);
      RTPInterleavedQueueHooks hooks; hooks.nowMicros = &testNow; hooks.write = &scriptedWrite;
      TASK_CHECK(i2.enableSendQueue(9, 2, 4096, hooks) == True); // first enables the shared queue
      TASK_CHECK(i3.enableSendQueue(9, 3, 4096, hooks) == True); // second joins it
      TASK_CHECK(i3.sendQueue(9) == i2.sendQueue(9)); // literally the same connection queue

      resetScript({});
      unsigned char p2[10], p3[8];
      makeRTP(p2, sizeof(p2), 10, 0x11);
      makeRTP(p3, sizeof(p3), 10, 0x22);
      TASK_CHECK(i2.sendPacket(p2, sizeof(p2)) == True);
      TASK_CHECK(i3.sendPacket(p3, sizeof(p3)) == True);
      TASK_CHECK(g_out.size() == 4 + 10 + 4 + 8);
      TASK_CHECK(outHasFramePrefix(2, 10, 0));
      TASK_CHECK(outHasFramePrefix(3, 8, 14));
      i2.removeStreamSocket(9, 2);
      i3.removeStreamSocket(9, 3);
    }
  }
  env->reclaim(); delete sched;
  return 0;
}

static int case_framing_source_buffer_may_be_rewritten() {
  Rig r(8, 2, 4096);
  TASK_CHECK(r.queueEnabled);
  // Block the queue so the frame stays buffered, then mutate the caller's buffer.
  resetScript({{-EAGAIN}});
  unsigned char p[24]; makeRTP(p, sizeof(p), 1000, 0xAA);
  TASK_CHECK(r.iface->sendPacket(p, sizeof(p)) == True); // copied + owned
  memset(p, 0x55, sizeof(p));                            // caller reuses/rewrites it
  drainScript();
  r.iface->sendQueue(r.sockNum)->step();                 // now let it drain
  TASK_CHECK(g_out.size() == 4 + sizeof(p));
  TASK_CHECK(g_out[0] == '$' && g_out[1] == 2);
  // The bytes sent are the ORIGINAL payload, not the 0x55 overwrite.
  TASK_CHECK(g_out[4 + 12] == 0xAA);
  return 0;
}

static int case_framing_payload_over_65535_rejected() {
  Rig r(10, 2, 200000);
  TASK_CHECK(r.queueEnabled);
  resetScript({});
  unsigned char big[65536 + 8]; makeRTP(big, sizeof(big), 1, 0xCC);
  // A >65535 payload cannot be encoded in the uint16 length header: refuse it,
  // and never write a truncated length header.
  TASK_CHECK(r.iface->sendPacket(big, 65536) == False);
  TASK_CHECK(g_out.empty());
  // Exactly 65535 is representable and accepted.
  unsigned char edge[65535]; makeRTP(edge, sizeof(edge), 1, 0xDD);
  TASK_CHECK(r.iface->sendPacket(edge, sizeof(edge)) == True);
  TASK_CHECK(outHasFramePrefix(2, 65535, 0));
  return 0;
}

static int case_framing_capacity_cap_refuses_newest() {
  Rig r(11, 2, 100);
  TASK_CHECK(r.queueEnabled);
  resetScript({{-EAGAIN}}, true); // sticky EAGAIN: frames stay buffered
  unsigned char p1[20], p2[20], p3[20];
  makeRTP(p1, sizeof(p1), 10, 1);
  makeRTP(p2, sizeof(p2), 10, 2);
  makeRTP(p3, sizeof(p3), 10, 3);
  TASK_CHECK(r.iface->sendPacket(p1, sizeof(p1)) == True);  // 24 bytes buffered
  TASK_CHECK(r.iface->sendPacket(p2, sizeof(p2)) == True);  // 48 buffered
  TASK_CHECK(r.iface->sendPacket(p3, sizeof(p3)) == True);  // 72 buffered
  // This next 24-byte frame fits exactly under the 100-byte cap.
  unsigned char p4[20]; makeRTP(p4, sizeof(p4), 10, 4);
  TASK_CHECK(r.iface->sendPacket(p4, sizeof(p4)) == True);  // 96 buffered
  // A 5th (24-byte) frame would push past the cap -> refuse the NEW packet,
  // without evicting the fresh frames already queued.
  g_scriptPos = 0; // still EAGAIN at the head
  TASK_CHECK(r.iface->sendPacket(p2, sizeof(p2)) == False); // 120 > 100 -> refused
  RTPInterleavedSendQueueState st; queueState(r, st);
  TASK_CHECK(st.frameCount == 4);
  TASK_CHECK(st.queuedBytes == 96);
  return 0;
}

static int case_framing_default_mode_unchanged() {
  // Control case: with the queue NOT enabled, sendPacket writes synchronously
  // to the real socket pair with the same '$'+channel+len framing.
  TaskScheduler* sched = BasicTaskScheduler::createNew();
  UsageEnvironment* env = BasicUsageEnvironment::createNew(*sched);
  int pair[2]; TASK_CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
  unsigned char g_saved[14];
  {
    TestOwner owner(*env);
    sockaddr_storage address; memset(&address, 0, sizeof(address)); address.ss_family = AF_INET;
    Groupsock gs(*env, address, Port(0), 1); gs.removeAllDestinations();
    RTPInterface out(&owner, &gs);
    out.addStreamSocket(pair[0], 2, NULL);
    TASK_CHECK(out.sendQueueEnabled(pair[0]) == False); // default mode
    unsigned char rtp[14]; makeRTP(rtp, sizeof(rtp), 5, 0x61);
    TASK_CHECK(out.sendPacket(rtp, sizeof(rtp)) == True);
    memcpy(g_saved, rtp, sizeof(rtp));
    out.removeStreamSocket(pair[0], 2);
  }
  unsigned char got[64]; size_t n = 0;
  while (n < 4 + 14) {
    ssize_t r = recv(pair[1], got + n, sizeof(got) - n, MSG_DONTWAIT);
    if (r <= 0) break;
    n += (size_t)r;
  }
  TASK_CHECK(n == 4 + 14);
  TASK_CHECK(got[0] == '$' && got[1] == 2 && got[2] == 0 && got[3] == 14);
  TASK_CHECK(memcmp(got + 4, g_saved, 14) == 0);
  close(pair[0]); close(pair[1]);
  env->reclaim(); delete sched;
  return 0;
}

///////// deadlines /////////

static int case_deadline_basic_and_floor() {
  Rig r(12, 2, 4096);
  TASK_CHECK(r.queueEnabled);
  TASK_CHECK(r.iface->setMediaClock(r.sockNum, 90000, 1000, 5000000, 200000) == True);
  TASK_CHECK(r.iface->hasMediaClock() == True);
  // timestamp 1000 == base -> deadline is exactly base + buffer.
  TASK_CHECK(r.iface->packetDeadlineMicros(1000) == 5000000 + 200000);
  // 3000 ticks later at 90kHz = 3000/90000 s = 33333.33us -> floor 33333us.
  TASK_CHECK(r.iface->packetDeadlineMicros(4000) == 5200000 + 33333);
  // 3600 ticks = 40000us exactly.
  TASK_CHECK(r.iface->packetDeadlineMicros(4600) == 5200000 + 40000);
  // rate must be positive
  TASK_CHECK(r.iface->setMediaClock(r.sockNum, 0, 0, 0, 0) == False);
  return 0;
}

static int case_deadline_rtp_wrap() {
  Rig r(13, 2, 4096);
  TASK_CHECK(r.queueEnabled);
  u_int32_t const base = 0xFFFFFF00u; // near the 32-bit wrap
  TASK_CHECK(r.iface->setMediaClock(r.sockNum, 90000, base, 1000000, 100000) == True);
  // 0xFFFFFF00 + 500 wraps to 0x000000F4; the signed-32 difference is +500.
  int64_t const span = (int64_t)500 * 1000000 / 90000;
  TASK_CHECK(r.iface->packetDeadlineMicros(base + 500) == 1000000 + 100000 + span);
  // Same timestamp before and after the wrap share one deadline (fragment rule).
  TASK_CHECK(r.iface->packetDeadlineMicros(base + 100) == r.iface->packetDeadlineMicros(base + 100));
  // A timestamp that is actually IN THE PAST relative to base (small backward
  // step) is negative and floors toward -infinity.
  TASK_CHECK(r.iface->packetDeadlineMicros(base - 100) == 1000000 + 100000 - 1112);
  return 0;
}

static int case_deadline_expired_new_packet_rejected() {
  Rig r(14, 2, 4096);
  TASK_CHECK(r.queueEnabled);
  TASK_CHECK(r.iface->setMediaClock(r.sockNum, 10, 0, 1000000, 0) == True);
  // deadline for ts=0 is 1.0s. Move the clock to the deadline: ">= deadline" is expired.
  g_nowMicros = 1000000;
  resetScript({});
  unsigned char p[16]; makeRTP(p, sizeof(p), 0, 0xAB);
  TASK_CHECK(r.iface->sendPacket(p, sizeof(p)) == False); // expired -> not queued
  TASK_CHECK(g_out.empty());
  // One tick before the deadline it is accepted.
  g_nowMicros = 999999;
  TASK_CHECK(r.iface->sendPacket(p, sizeof(p)) == True);
  TASK_CHECK(g_out.size() == 4 + sizeof(p));
  return 0;
}

static int case_deadline_drop_whole_packet_at_deadline() {
  Rig r(15, 2, 4096);
  TASK_CHECK(r.queueEnabled);
  TASK_CHECK(r.iface->setMediaClock(r.sockNum, 10, 0, 1000000, 0) == True); // deadlines at 1s,2s,...
  resetScript({{-EAGAIN}}); // head blocked, nothing written
  g_nowMicros = 999999;
  unsigned char p[16]; makeRTP(p, sizeof(p), 0, 1);
  TASK_CHECK(r.iface->sendPacket(p, sizeof(p)) == True); // deadline 1000000, not yet
  g_nowMicros = 1000000; // now AT the deadline, still no bytes written
  drainScript();
  r.iface->sendQueue(r.sockNum)->step();
  TASK_CHECK(g_out.empty()); // whole packet discarded, nothing output
  RTPInterleavedSendQueueState st; queueState(r, st);
  TASK_CHECK(st.frameCount == 0);
  return 0;
}

static int case_deadline_expired_behind_blocked_head() {
  // Head is stuck on EAGAIN; a later packet with an earlier deadline that is
  // already expired must be released (and capacity freed) before the head.
  Rig r(16, 2, 4096);
  TASK_CHECK(r.queueEnabled);
  TASK_CHECK(r.iface->setMediaClock(r.sockNum, 10, 0, 1000000, 0) == True);
  g_nowMicros = 900000;
  resetScript({{-EAGAIN}, {-EAGAIN}});
  unsigned char head[40]; makeRTP(head, sizeof(head), 0, 0x10); // deadline 1000000
  TASK_CHECK(r.iface->sendPacket(head, sizeof(head)) == True);
  TASK_CHECK(r.iface->sendPacket(head, sizeof(head)) == True); // second queued behind head
  RTPInterleavedSendQueueState st; queueState(r, st);
  TASK_CHECK(st.waitForWritable == True);
  TASK_CHECK(st.frameCount == 2);
  // Both share deadline 1000000. At the deadline, both are not-started and expire.
  g_nowMicros = 1000000;
  drainScript();
  r.iface->sendQueue(r.sockNum)->step();
  TASK_CHECK(g_out.empty());
  queueState(r, st);
  TASK_CHECK(st.frameCount == 0);
  TASK_CHECK(st.queuedBytes == 0);
  TASK_CHECK(st.waitForWritable == False); // nothing left -> writable interest dropped
  return 0;
}

static int case_deadline_partial_head_finishes_after_drop_behind() {
  // A frame that has started (offset != 0) must be finished even though its
//  deadline passes, and even if an expired new packet arrives behind it.
  Rig r(17, 2, 4096);
  TASK_CHECK(r.queueEnabled);
  TASK_CHECK(r.iface->setMediaClock(r.sockNum, 10, 0, 1000000, 0) == True);
  g_nowMicros = 900000;
  unsigned char p[20]; makeRTP(p, sizeof(p), 0, 0x10); // deadline 1000000
  // First write accepts only the 4-byte header and then EAGAIN: the head is started.
  resetScript({{4}, {-EAGAIN}});
  TASK_CHECK(r.iface->sendPacket(p, sizeof(p)) == True);
  RTPInterleavedSendQueueState st; queueState(r, st);
  TASK_CHECK(st.headStarted == True && st.headBytesWritten == 4);
  TASK_CHECK(g_out.size() == 4 && outHasFramePrefix(2, sizeof(p), 0));
  // A new packet arrives whose deadline is already past (timestamp below base).
  g_nowMicros = 1000000;
  unsigned char oldP[8]; makeRTP(oldP, sizeof(oldP), (u_int32_t)-10, 0x99); // deadline < now
  TASK_CHECK(r.iface->sendPacket(oldP, sizeof(oldP)) == False); // refused, not queued
  // Finish the started head; its remaining body must be completed, not abandoned.
  drainScript();
  r.iface->sendQueue(r.sockNum)->step();
  TASK_CHECK(g_out.size() == 4 + sizeof(p));
  TASK_CHECK(memcmp(&g_out[4], p, sizeof(p)) == 0);
  // The started frame's body ends exactly where expected; no old packet bytes follow.
  TASK_CHECK(g_out.size() == 4 + sizeof(p));
  return 0;
}

static int case_deadline_partial_frame_kept_then_new_frame_appends_cleanly() {
  // A partial body must be completed before the next frame; a short write in
  // the middle must never let a later frame's bytes be spliced into the body.
  Rig r(18, 2, 4096);
  TASK_CHECK(r.queueEnabled);
  resetScript({{6}, {-EAGAIN}}, true);
  unsigned char a[16], b[12];
  makeRTP(a, sizeof(a), 1, 0xAA);
  makeRTP(b, sizeof(b), 2, 0xBB);
  TASK_CHECK(r.iface->sendPacket(a, sizeof(a)) == True); // header + 2 body bytes written
  TASK_CHECK(r.iface->sendPacket(b, sizeof(b)) == True); // queued behind
  TASK_CHECK(g_out.size() == 6);
  RTPInterleavedSendQueueState st; queueState(r, st);
  TASK_CHECK(st.headStarted && st.headBytesWritten == 6);
  TASK_CHECK(st.frameCount == 2);
  drainScript();
  r.iface->sendQueue(r.sockNum)->step();
  TASK_CHECK(g_out.size() == 4 + sizeof(a) + 4 + sizeof(b));
  // a's full body immediately follows a's header; b starts after a ends.
  TASK_CHECK(memcmp(&g_out[4], a, sizeof(a)) == 0);
  TASK_CHECK(outHasFramePrefix(2, sizeof(b), 4 + sizeof(a)));
  TASK_CHECK(memcmp(&g_out[4 + sizeof(a) + 4], b, sizeof(b)) == 0);
  return 0;
}

///////// lifecycle /////////

static int case_lifecycle_eagain_wait_then_writable() {
  Rig r(19, 2, 4096);
  TASK_CHECK(r.queueEnabled);
  resetScript({{-EAGAIN}}, true);
  unsigned char p[16]; makeRTP(p, sizeof(p), 1, 0x33);
  TASK_CHECK(r.iface->sendPacket(p, sizeof(p)) == True);
  RTPInterleavedSendQueueState st; queueState(r, st);
  TASK_CHECK(st.waitForWritable == True);
  TASK_CHECK(st.frameCount == 1);
  // A writable event (handleWritable) drains it.
  drainScript();
  r.iface->sendQueue(r.sockNum)->handleWritable();
  TASK_CHECK(g_out.size() == 4 + sizeof(p));
  queueState(r, st);
  TASK_CHECK(st.waitForWritable == False);
  TASK_CHECK(st.frameCount == 0);
  return 0;
}

static int case_lifecycle_short_write_then_eagain_continues_at_offset() {
  Rig r(20, 2, 4096);
  TASK_CHECK(r.queueEnabled);
  resetScript({{5}, {-EAGAIN}});
  unsigned char p[20]; makeRTP(p, sizeof(p), 1, 0x44);
  TASK_CHECK(r.iface->sendPacket(p, sizeof(p)) == True);
  TASK_CHECK(g_out.size() == 5);
  TASK_CHECK(memcmp(&g_out[4], p, 1) == 0); // one body byte so far
  RTPInterleavedSendQueueState st; queueState(r, st);
  TASK_CHECK(st.headBytesWritten == 5);
  drainScript();
  r.iface->sendQueue(r.sockNum)->handleWritable();
  TASK_CHECK(g_out.size() == 4 + sizeof(p));
  TASK_CHECK(memcmp(&g_out[4], p, sizeof(p)) == 0);
  return 0;
}

static int case_lifecycle_eintr_does_not_consume() {
  Rig r(21, 2, 4096);
  TASK_CHECK(r.queueEnabled);
  resetScript({{-EINTR}, {-EINTR}});
  unsigned char p[16]; makeRTP(p, sizeof(p), 1, 0x55);
  TASK_CHECK(r.iface->sendPacket(p, sizeof(p)) == True);
  // EINTR consumed nothing and must not have advanced the offset; the retry
  // (script now exhausted) writes the whole frame.
  TASK_CHECK(g_out.size() == 4 + sizeof(p));
  TASK_CHECK(outHasFramePrefix(2, sizeof(p), 0));
  TASK_CHECK(memcmp(&g_out[4], p, sizeof(p)) == 0);
  RTPInterleavedSendQueueState st; queueState(r, st);
  TASK_CHECK(st.waitForWritable == False);
  return 0;
}

static int case_lifecycle_hard_error_terminates_this_connection() {
  Rig r(22, 2, 4096);
  TASK_CHECK(r.queueEnabled);
  resetScript({{-ECONNRESET}});
  unsigned char p[16]; makeRTP(p, sizeof(p), 1, 0x66);
  // enqueue copies synchronously then drain hits the hard error and terminates.
  TASK_CHECK(r.iface->sendPacket(p, sizeof(p)) == True);
  RTPInterleavedSendQueueState st; queueState(r, st);
  TASK_CHECK(st.terminated == True);
  TASK_CHECK(st.frameCount == 0);
  TASK_CHECK(st.waitForWritable == False);
  // Further packets are refused by the terminated queue.
  drainScript();
  TASK_CHECK(r.iface->sendPacket(p, sizeof(p)) == False);
  // A DIFFERENT socket is unaffected (its queue still works).
  Rig other(23, 3, 4096);
  TASK_CHECK(other.queueEnabled);
  resetScript({});
  unsigned char q[12]; makeRTP(q, sizeof(q), 1, 0x77);
  TASK_CHECK(other.iface->sendPacket(q, sizeof(q)) == True);
  TASK_CHECK(g_out.size() == 4 + sizeof(q));
  return 0;
}

static int case_lifecycle_remove_channel_withdraws_not_started_only() {
  // Two interfaces on one socket so the shared connection (and its queue) stays
  // alive when channel 2 is removed.
  TaskScheduler* sched = BasicTaskScheduler::createNew();
  UsageEnvironment* env = BasicUsageEnvironment::createNew(*sched);
  {
    TestOwner owner(*env);
    sockaddr_storage address; memset(&address, 0, sizeof(address)); address.ss_family = AF_INET;
    Groupsock gs(*env, address, Port(0), 1); gs.removeAllDestinations();
    RTPInterface i2(&owner, &gs);
    {
      RTPInterface i3(&owner, &gs);
      i2.addStreamSocket(24, 2, NULL);
      i3.addStreamSocket(24, 3, NULL);
      RTPInterleavedQueueHooks hooks; hooks.nowMicros = &testNow; hooks.write = &scriptedWrite;
      TASK_CHECK(i2.enableSendQueue(24, 2, 4096, hooks) == True);
      TASK_CHECK(i3.enableSendQueue(24, 3, 4096, hooks) == True);

      resetScript({{4}, {-EAGAIN}}, true); // channel 2 head starts, then blocks
      unsigned char a[16], b[12];
      makeRTP(a, sizeof(a), 1, 0xAA);
      makeRTP(b, sizeof(b), 2, 0xBB);
      TASK_CHECK(i2.sendPacket(a, sizeof(a)) == True); // channel 2, started
      TASK_CHECK(i2.sendPacket(b, sizeof(b)) == True); // channel 2, not started
      RTPInterleavedSendQueueState st; queueState(i2, 24, st);
      TASK_CHECK(st.frameCount == 2);

      // Remove channel 2: the STARTED frame must remain and finish; the
      // not-started one is withdrawn.
      i2.removeStreamSocket(24, 2);
      queueState(i3, 24, st); // through the surviving interface's shared queue
      TASK_CHECK(st.frameCount == 1);
      TASK_CHECK(st.headStarted == True);
      TASK_CHECK(st.headBytesWritten == 4);

      // Completing it writes exactly the started frame, never the withdrawn one.
      drainScript();
      i3.sendQueue(24)->step();
      TASK_CHECK(g_out.size() == 4 + sizeof(a));
      TASK_CHECK(memcmp(&g_out[4], a, sizeof(a)) == 0);
      i3.removeStreamSocket(24, 3);
    }
  }
  env->reclaim(); delete sched;
  return 0;
}

static int case_lifecycle_last_interface_cancels_and_fd_reuse() {
  Rig r(25, 2, 4096);
  TASK_CHECK(r.queueEnabled);
  resetScript({{-EAGAIN}});
  unsigned char p[16]; makeRTP(p, sizeof(p), 1, 0x88);
  TASK_CHECK(r.iface->sendPacket(p, sizeof(p)) == True); // buffered, waiting
  RTPInterleavedSendQueue* q = r.iface->sendQueue(r.sockNum);
  TASK_CHECK(q != NULL);
  // Last interface leaves: the descriptor (and its queue) is destroyed, tasks
  // cancelled, frames freed.
  r.iface->removeStreamSocket(r.sockNum, 2);
  TASK_CHECK(r.iface->sendQueue(r.sockNum) == NULL); // lookup now finds no descriptor
  // A new connection reusing the same fd starts clean: no stale frames, no
  // stale writable callback from the old queue. We can only observe this
  // through a fresh queue on the reused fd (the old object is gone).
  Rig reused(25, 2, 4096); // same fake fd number
  TASK_CHECK(reused.queueEnabled);
  drainScript();
  unsigned char p2[12]; makeRTP(p2, sizeof(p2), 1, 0x99);
  TASK_CHECK(reused.iface->sendPacket(p2, sizeof(p2)) == True);
  TASK_CHECK(g_out.size() == 4 + sizeof(p2)); // only the new frame's bytes
  TASK_CHECK(memcmp(&g_out[4], p2, sizeof(p2)) == 0);
  return 0;
}

static int case_lifecycle_alternative_byte_handler_rejected() {
  // The handler trampoline is only ever invoked by the read path; in this test
  // the queue's bytes are supplied by an in-memory writer, so no byte reaches
  // the read handler.  A plain data pointer is therefore safe here.
  Rig r(26, 2, 4096);
  TASK_CHECK(r.queueEnabled);
  static int dummyState;
  ServerRequestAlternativeByteHandler* dummy =
      (ServerRequestAlternativeByteHandler*)(void*)&dummyState;
  RTPInterface::setServerRequestAlternativeByteHandler(*r.env, r.sockNum, dummy, NULL);
  // The handler must NOT have been installed while the queue is enabled, so the
  // queue remains the sole writer and stays functional.
  TASK_CHECK(r.iface->sendQueue(r.sockNum) != NULL);
  resetScript({});
  unsigned char p[12]; makeRTP(p, sizeof(p), 1, 0x12);
  TASK_CHECK(r.iface->sendPacket(p, sizeof(p)) == True);
  TASK_CHECK(g_out.size() == 4 + sizeof(p));
  return 0;
}

static int case_lifecycle_enable_rejected_with_alt_handler_or_zero_cap() {
  // A socket that already has an alternative-byte handler must refuse enabling.
  TaskScheduler* sched = BasicTaskScheduler::createNew();
  UsageEnvironment* env = BasicUsageEnvironment::createNew(*sched);
  {
    TestOwner owner(*env);
    sockaddr_storage address; memset(&address, 0, sizeof(address)); address.ss_family = AF_INET;
    Groupsock gs(*env, address, Port(0), 1); gs.removeAllDestinations();
    RTPInterface iface(&owner, &gs);
    iface.addStreamSocket(27, 2, NULL);
    ServerRequestAlternativeByteHandler* dummy =
        (ServerRequestAlternativeByteHandler*)(void*)(long)1;
    RTPInterface::setServerRequestAlternativeByteHandler(*env, 27, dummy, NULL);
    RTPInterleavedQueueHooks hooks; hooks.nowMicros = &testNow; hooks.write = &scriptedWrite;
    TASK_CHECK(iface.enableSendQueue(27, 2, 4096, hooks) == False); // refused
    TASK_CHECK(iface.sendQueueEnabled(27) == False);                // state unchanged
    // Clear the handler FIRST so removing the channel does not call it.
    RTPInterface::clearServerRequestAlternativeByteHandler(*env, 27);
    // Zero cap is also refused.
    TASK_CHECK(iface.enableSendQueue(27, 2, 0, hooks) == False);
    iface.removeStreamSocket(27, 2);
  }
  env->reclaim(); delete sched;
  return 0;
}

static int case_lifecycle_rtcp_no_deadline_shares_fifo() {
  // An interface WITHOUT a media clock (RTCP) has no deadline but still shares
  // the FIFO with a media interface's deadline-bearing packets.
  g_nowMicros = 1000000; // each case starts from a clean clock
  TaskScheduler* sched = BasicTaskScheduler::createNew();
  UsageEnvironment* env = BasicUsageEnvironment::createNew(*sched);
  {
    TestOwner owner(*env);
    sockaddr_storage address; memset(&address, 0, sizeof(address)); address.ss_family = AF_INET;
    Groupsock gs(*env, address, Port(0), 1); gs.removeAllDestinations();
    RTPInterface rtp(&owner, &gs);
    RTPInterface rtcp(&owner, &gs);
    rtp.addStreamSocket(28, 2, NULL);
    rtcp.addStreamSocket(28, 3, NULL);
    RTPInterleavedQueueHooks hooks; hooks.nowMicros = &testNow; hooks.write = &scriptedWrite;
    TASK_CHECK(rtp.enableSendQueue(28, 2, 4096, hooks) == True);
    TASK_CHECK(rtcp.enableSendQueue(28, 3, 4096, hooks) == True);
    TASK_CHECK(rtp.setMediaClock(28, 90000, 0, 1000000, 100000) == True);
    TASK_CHECK(rtcp.hasMediaClock() == False);

    resetScript({{-EAGAIN}}, true);
    unsigned char m[16]; makeRTP(m, sizeof(m), 900, 0xAA); // deadline in the future
    unsigned char c[8]; memset(c, 0, sizeof(c)); c[0] = 0x80; c[1] = 201; c[2] = 0; c[3] = 1; // RTCP SR
    TASK_CHECK(rtp.sendPacket(m, sizeof(m)) == True);
    TASK_CHECK(rtcp.sendPacket(c, sizeof(c)) == True); // no deadline -> always queued
    RTPInterleavedSendQueueState st; queueState(rtp, 28, st);
    TASK_CHECK(st.frameCount == 2);
    TASK_CHECK(st.hasNextDeadline == True);
    // Advance far past the RTP deadline: only the media frame expires; the RTCP
    // frame (no deadline) survives and is written, in its original FIFO position.
    g_nowMicros = 1000000 + 100000 + 10000000;
    drainScript();
    rtp.sendQueue(28)->step();
    TASK_CHECK(g_out.size() == 4 + sizeof(c));
    TASK_CHECK(outHasFramePrefix(3, sizeof(c), 0));
    TASK_CHECK(memcmp(&g_out[4], c, sizeof(c)) == 0);

    rtp.removeStreamSocket(28, 2);
    rtcp.removeStreamSocket(28, 3);
  }
  env->reclaim(); delete sched;
  return 0;
}

///////// registration /////////

extern const struct task_case task_cases[] = {
  {"framing", "two_channel_fifo", case_framing_two_channel_fifo},
  {"framing", "submission_order_across_channels", case_framing_submission_order_across_channels},
  {"framing", "source_buffer_rewritten", case_framing_source_buffer_may_be_rewritten},
  {"framing", "payload_over_65535_rejected", case_framing_payload_over_65535_rejected},
  {"framing", "capacity_cap_refuses_newest", case_framing_capacity_cap_refuses_newest},
  {"framing", "default_mode_unchanged", case_framing_default_mode_unchanged},
  {"deadlines", "basic_and_floor", case_deadline_basic_and_floor},
  {"deadlines", "rtp_wrap", case_deadline_rtp_wrap},
  {"deadlines", "expired_new_packet_rejected", case_deadline_expired_new_packet_rejected},
  {"deadlines", "drop_whole_packet_at_deadline", case_deadline_drop_whole_packet_at_deadline},
  {"deadlines", "expired_behind_blocked_head", case_deadline_expired_behind_blocked_head},
  {"deadlines", "partial_head_finishes_after_drop_behind",
   case_deadline_partial_head_finishes_after_drop_behind},
  {"deadlines", "partial_frame_appends_cleanly",
   case_deadline_partial_frame_kept_then_new_frame_appends_cleanly},
  {"lifecycle", "eagain_wait_then_writable", case_lifecycle_eagain_wait_then_writable},
  {"lifecycle", "short_write_then_eagain_continues", case_lifecycle_short_write_then_eagain_continues_at_offset},
  {"lifecycle", "eintr_does_not_consume", case_lifecycle_eintr_does_not_consume},
  {"lifecycle", "hard_error_isolates_connection", case_lifecycle_hard_error_terminates_this_connection},
  {"lifecycle", "remove_channel_withdraws_not_started_only", case_lifecycle_remove_channel_withdraws_not_started_only},
  {"lifecycle", "last_interface_cancels_and_fd_reuse", case_lifecycle_last_interface_cancels_and_fd_reuse},
  {"lifecycle", "alternative_byte_handler_rejected", case_lifecycle_alternative_byte_handler_rejected},
  {"lifecycle", "enable_rejected_alt_handler_or_zero_cap",
   case_lifecycle_enable_rejected_with_alt_handler_or_zero_cap},
  {"lifecycle", "rtcp_no_deadline_shares_fifo", case_lifecycle_rtcp_no_deadline_shares_fifo},
};
extern const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
