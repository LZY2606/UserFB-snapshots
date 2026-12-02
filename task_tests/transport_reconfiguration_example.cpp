/**********
 * task_tests/transport_reconfiguration_example.cpp
 *
 * A minimal, self-contained local example of the opt-in RTSP transport
 * reconfiguration feature added to RTSPServer.
 *
 * It serves a synthetic PCMA (G.711 mu-law, 8 kHz, 20 ms frames) track on
 * rtsp://127.0.0.1:18554/pcma/track1 with
 *
 *     server->enableTransportReconfiguration(True);
 *
 * enabled BEFORE any client connects.  A client may then issue a second
 * SETUP for the same Session/track to move the track between UDP and TCP
 * interleaved without a PLAY, and without the server recreating the source,
 * RTPSink or RTCPInstance (SSRC / RTP sequence / timestamp / RTCP stats stay
 * continuous).
 *
 * Build (from the repository root, after task_support/build.sh has produced
 * the static libraries):
 *
 *   c++ -std=c++20 -DNO_OPENSSL=1 -I. \
 *     -IliveMedia/include -Igroupsock/include -IUsageEnvironment/include \
 *     -IBasicUsageEnvironment/include \
 *     task_tests/transport_reconfiguration_example.cpp \
 *     .task-build/liveMedia.a .task-build/groupsock.a \
 *     .task-build/BasicUsageEnvironment.a .task-build/UsageEnvironment.a \
 *     -o /tmp/transport_reconfiguration_example
 *
 * Run:
 *
 *   /tmp/transport_reconfiguration_example
 *
 * Then, for example, with a raw RTSP client (or the task's own
 * task_tests/transport_switch.cpp suite), first SETUP/PLAY over UDP and then
 * re-SETUP the same track with:
 *
 *   SETUP rtsp://127.0.0.1:18554/pcma/track1 RTSP/1.0
 *   CSeq: 3
 *   Session: <id-from-first-SETUP>
 *   Transport: RTP/AVP/TCP;unicast;interleaved=0-1
 *
 * The 200 response carries the new "Transport: RTP/AVP/TCP;...;interleaved=0-1"
 * line and the same Session id; media immediately follows on channels 0/1.
 * Send another SETUP with "Transport: RTP/AVP;unicast;client_port=<r>-<r+1>"
 * to move back to UDP.  See task_tests/TRANSPORT_RECONFIGURATION.md for the
 * full contract and limitations.
 **********/

#include "liveMedia.hh"
#include "RTSPServer.hh"
#include "OnDemandServerMediaSubsession.hh"
#include "BasicUsageEnvironment.hh"
#include "GroupsockHelper.hh"

#include <cstdio>
#include <cstring>
#include <sys/time.h>

// A tiny push-style PCMA source that emits one 160-byte (20 ms) frame every
// 20 ms.  The frame payload is a simple deterministic tone-like pattern; the
// RTPSink treats it as opaque PCMA payload.
class PcmaFrameSource : public FramedSource {
public:
  static PcmaFrameSource* createNew(UsageEnvironment& env) {
    return new PcmaFrameSource(env);
  }
  virtual ~PcmaFrameSource() {
    envir().taskScheduler().unscheduleDelayedTask(fNextFrameTask);
  }

protected:
  explicit PcmaFrameSource(UsageEnvironment& env) : FramedSource(env) {}

  virtual void doGetNextFrame() override {
    // Schedule the next frame; the event loop fires deliverFrame().
    fNextFrameTask = envir().taskScheduler().scheduleDelayedTask(
        20000 /*microseconds = 20 ms*/, deliverFrame, this);
  }

private:
  static void deliverFrame(void* clientData) {
    ((PcmaFrameSource*)clientData)->deliver();
  }

  void deliver() {
    fNextFrameTask = NULL;
    if (!isCurrentlyAwaitingData() || fTo == NULL) return;

    unsigned const kFrameBytes = 160; // 20 ms of 8-bit 8 kHz PCMA
    unsigned n = fMaxSize < kFrameBytes ? fMaxSize : kFrameBytes;
    for (unsigned i = 0; i < n; ++i) {
      // Alternating mu-law-ish bytes so the payload is visibly live.
      fTo[i] = (unsigned char)(0xD5 ^ ((fFrameCount + i) & 0x3F));
    }
    fFrameSize = n;
    fNumTruncatedBytes = 0;
    gettimeofday(&fPresentationTime, NULL);
    fDurationInMicroseconds = 20000;
    ++fFrameCount;
    afterGetting(this);
  }

  TaskToken fNextFrameTask = NULL;
  unsigned fFrameCount = 0;
};

class ExamplePcmaSubsession : public OnDemandServerMediaSubsession {
public:
  static ExamplePcmaSubsession* createNew(UsageEnvironment& env) {
    return new ExamplePcmaSubsession(env);
  }

protected:
  explicit ExamplePcmaSubsession(UsageEnvironment& env)
    : OnDemandServerMediaSubsession(env, False /*reuseFirstSource*/) {}

  virtual FramedSource* createNewStreamSource(unsigned /*clientSessionId*/,
                                             unsigned& estBitrate) override {
    estBitrate = 64; // kbps (PCMA ~64 kbps)
    return PcmaFrameSource::createNew(envir());
  }

  virtual RTPSink* createNewRTPSink(Groupsock* rtpGroupsock,
                                   unsigned char /*rtpPayloadTypeIfDynamic*/,
                                   FramedSource* /*inputSource*/) override {
    return SimpleRTPSink::createNew(envir(), rtpGroupsock,
                                   8 /*static PCMA payload type*/,
                                   8000 /*clock rate*/,
                                   "audio", "PCMA",
                                   1 /*channels*/,
                                   False /*allowMultipleFramesPerPacket*/);
  }
};

int main() {
  TaskScheduler* scheduler = BasicTaskScheduler::createNew();
  UsageEnvironment* env = BasicUsageEnvironment::createNew(*scheduler);

  // Port 0 would also work (the chosen port is reported in the startup line);
  // a fixed port keeps the example instructions stable.
  RTSPServer* server = RTSPServer::createNew(*env, Port(18554),
                                             NULL /*authDB*/,
                                             65 /*reclamationSeconds*/);
  if (server == NULL) {
    fprintf(stderr,
            "Failed to create RTSP server on port 18554: %s\n"
            "Make sure local TCP binding is permitted and the port is free.\n",
            env->getResultMsg());
    env->reclaim();
    delete scheduler;
    return 1;
  }

  // THE feature switch: must be set before clients connect.  Default is off.
  server->enableTransportReconfiguration(True);

  ServerMediaSession* sms = ServerMediaSession::createNew(*env, "pcma");
  sms->addSubsession(ExamplePcmaSubsession::createNew(*env));
  server->addServerMediaSession(sms);

  printf("RTSP transport-reconfiguration example\n");
  printf("  URL: rtsp://127.0.0.1:18554/pcma/track1\n");
  printf("  Re-SETUP the same Session/track with a new Transport: header to\n");
  printf("  switch UDP <-> RTP/AVP/TCP interleaved without a new PLAY.\n");
  printf("  Press Ctrl-C to stop.\n");
  fflush(stdout);

  env->taskScheduler().doEventLoop(); // never returns in this example

  Medium::close(server);
  env->reclaim();
  delete scheduler;
  return 0;
}
