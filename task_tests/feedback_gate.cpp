/*
 * SRT - Secure, Reliable, Transport
 * Copyright (c) 2024 Haivision Systems Inc.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 *
 */

// Feedback gate regression. Three groups are registered:
//   - timing:      quiet boundary, probe rhythm, credit handling, config switch
//   - ack:         LITE/FULL/repeated ACK, NAK, keepalive, wraparound, re-arm
//   - integration: real CSndBuffer + CSndLossList + CPacket driven through the
//                  core explicit-time packData/processCtrl entries, checking
//                  payloads and sender statistics.
//
// All time is supplied explicitly as monotonic time points: there is no sleep
// and no network socket.

#include "platform_sys.h"

#include <cstring>
#include <new>

// check.h and its driver (task_support/driver.c) are both built with the C++
// compiler by the harness, so the symbols share ordinary C++ linkage. The
// include path is repo-relative because the harness only adds "-I." here.
#include "task_support/check.h"

#include "core.h"
#include "api.h"
#include "queue.h"
#include "channel.h"
#include "crypto.h"
#include "buffer_snd.h"
#include "buffer_rcv.h"
#include "list.h"
#include "packet.h"
#include "feedback_gate.h"
#include "srt.h"

using namespace srt;
using namespace srt::sync;

namespace srt {

typedef FeedbackGate::time_point tp;

tp at_ms(int64_t ms)
{
    return steady_clock::time_point() + milliseconds_from(ms);
}

// In-memory CUDT sender: real sending buffer, loss lists, congestion control
// and packet selection, but no bound socket and no worker thread. The friend
// declaration FeedbackGateHarness in core.h/queue.h grants access to the state
// and the narrow explicit-time entries shared with production.
struct FeedbackGateHarness
{
    static const int PAYLOAD = 1316;
    static const int WINDOW  = 1024;

    CUDTSocket* psock;
    CUDT&       u;

    CTimer      timer;
    CChannel    channel;
    CUnitQueue* unitq;
    CSndQueue*  sndq;

    FeedbackGateHarness()
        : psock(new CUDTSocket())
        , u(psock->core())
        , timer()
        , channel()
        , unitq(new CUnitQueue(64, 1500))
        , sndq(new CSndQueue())
    {
        // A sender queue without init(): no worker thread is started, but the
        // sender list and a channel are available for ACKACK/reschedule calls.
        sndq->m_pTimer    = &timer;
        sndq->m_pChannel  = &channel;
        sndq->m_pSndUList = new CSndUList(&timer);
        u.m_pSndQueue     = sndq;

        u.m_pSndBuffer   = new CSndBuffer(AF_INET, 64, PAYLOAD, 0);
        u.m_pSndLossList = new CSndLossList(WINDOW * 2);
        u.m_pRcvLossList = new CRcvLossList(WINDOW);
        u.m_pRcvBuffer   = new CRcvBuffer(0, 64, unitq, true);

        // Encryption is compiled out in this build; the crypter still has to
        // exist because packUniqueData() consults it.
        u.m_pCryptoControl.reset(new CCryptoControl(u.m_SocketID));
        if (!u.m_pCryptoControl->init(HSD_INITIATOR, u.m_config, false, false))
            throw std::bad_alloc();

        // open() marks the socket operational and creates the scheduling nodes.
        u.open();

        // Payload size must be fixed before the live congestion controller is
        // created, because LiveCC derives its window and send period from it.
        u.m_iMaxDataPayloadSize = PAYLOAD;
        u.m_config.zExpPayloadSize = PAYLOAD;

        // Real congestion controller ("live") so windows and send interval are
        // computed exactly as in production.
        if (u.setupCC() != SRT_REJ_UNKNOWN)
            throw std::bad_alloc();

        u.setInitialSndSeq(0);
        u.m_iFlowWindowSize   = WINDOW;
        u.m_iCongestionWindow = WINDOW;
        u.m_bOpened           = true;
        u.m_bConnected        = true;
        // Keep retransmissions ahead of unique packets when a loss is present.
        u.m_bPeerTLPktDrop    = false;
        u.m_bPeerNakReport    = false;
        u.m_bPeerRexmitFlag   = false;
        u.m_PeerID            = 1;
    }

    ~FeedbackGateHarness()
    {
        // Destroy the socket (and its CUDT buffers/loss lists) first while the
        // unit queue and sender queue are still alive, then release the rest.
        delete psock;
        delete sndq;
        delete unitq;
    }

    // Add @a npackets full-size messages with distinct, recognizable content.
    void addMessages(int npackets, char fill, int32_t startseq)    {
        char* block = new char[npackets * PAYLOAD];
        for (int i = 0; i < npackets * PAYLOAD; ++i)
            block[i] = fill;
        SRT_MSGCTRL ctl = srt_msgctrl_default;
        ctl.pktseq = startseq;
        u.m_pSndBuffer->addBuffer(block, npackets * PAYLOAD, ctl);
        delete[] block;
    }

    // Re-anchor all sending sequence state. Only valid on a fresh harness
    // before any packet is scheduled; addBuffer() then derives its block
    // sequence numbers from this ISN.
    void reseed(int32_t isn)
    {
        u.setInitialSndSeq(isn);
    }

    bool select(const tp& now, CPacket& out, tp& nexttime)
    {
        // The in-memory harness never runs the real rate-estimation feedback
        // loop, so a processed ACK would let LiveCC shrink the congestion
        // window toward zero. Pin a generous window before every selection:
        // window sizing is orthogonal to the gate pacing under test.
        u.m_iFlowWindowSize   = WINDOW;
        u.m_iCongestionWindow = WINDOW;
        sockaddr_any src;
        return u.packData(out, nexttime, src, now);
    }

    void process(const tp& now, CPacket& ctrl)
    {
        u.processCtrl(ctrl, now);
    }

    // rcvlastack: past-the-end sequence acknowledged (ACKD_RCVLASTACK).
    // ackseq: ACK packet sequence number (header add-info).
    void fillAck(CPacket& p, int32_t rcvlastack, int32_t ackseq, bool lite)
    {
        const size_t n = lite ? 1 : 4;
        p.allocate(n * sizeof(int32_t));
        int32_t* d = reinterpret_cast<int32_t*>(p.data());
        d[0] = rcvlastack;
        if (!lite)
        {
            d[1] = 100000; // RTT us
            d[2] = 25000;  // RTTVAR us
            d[3] = WINDOW; // buffer left
        }
        p.pack(UMSG_ACK, &ackseq, d, n * sizeof(int32_t));
        p.set_id(1);
    }

    void fillKeepalive(CPacket& p)
    {
        const int32_t zero = 0;
        p.pack(UMSG_KEEPALIVE, &zero);
        p.set_id(1);
    }

    void fillNak(CPacket& p, int32_t lo, int32_t hi)
    {
        p.allocate(2 * sizeof(int32_t));
        int32_t* d = reinterpret_cast<int32_t*>(p.data());
        d[0] = lo;
        d[1] = hi;
        p.pack(UMSG_LOSSREPORT, NULL, d, 2 * sizeof(int32_t));
        p.set_id(1);
    }

    void fullAck(const tp& now, int32_t rcvlastack, int32_t ackseq)
    {
        CPacket p;
        fillAck(p, rcvlastack, ackseq, false);
        process(now, p);
    }

    void liteAck(const tp& now, int32_t rcvlastack)
    {
        CPacket p;
        fillAck(p, rcvlastack, 1, true);
        process(now, p);
    }

    bool configure(int quiet_ms, int probe_ms)
    {
        return u.setFeedbackGateConfig(quiet_ms, probe_ms);
    }

    bool canSelect(const tp& now) { return u.m_feedbackGate.canSelect(now); }
    bool gated(const tp& now)    { return u.m_feedbackGate.gated(now); }
    bool armed()                 { return u.m_feedbackGate.armed(); }
    bool gateEnabled()           { return u.m_feedbackGate.enabled(); }
    int  insertLoss(int32_t lo, int32_t hi) { return u.m_pSndLossList->insert(lo, hi); }

    uint32_t sentPackets()
    {
        ScopedLock lk(u.m_StatsLock);
        return u.m_stats.sndr.sent.total.count();
    }
    uint32_t uniquePackets()
    {
        ScopedLock lk(u.m_StatsLock);
        return u.m_stats.sndr.sentUnique.total.count();
    }
    uint32_t retransPackets()
    {
        ScopedLock lk(u.m_StatsLock);
        return u.m_stats.sndr.sentRetrans.total.count();
    }
    int bufferSize() { return u.m_pSndBuffer->getCurrBufSize(); }
    int lossLength() { return u.m_pSndLossList->getLossLength(); }
    int32_t currSeq() { return u.m_iSndCurrSeqNo.load(); }
    int32_t lastAck() { return u.m_iSndLastAck.load(); }
};

// ---------------------------------------------------------------------------
// timing group
// ---------------------------------------------------------------------------

int timing_config_validation()
{
    TASK_CHECK(FeedbackGate::validConfig(0, 0));
    TASK_CHECK(FeedbackGate::validConfig(50, 1));
    TASK_CHECK(FeedbackGate::validConfig(60000, 60000));
    TASK_CHECK(FeedbackGate::validConfig(100, 20));

    TASK_CHECK(!FeedbackGate::validConfig(0, 20));
    TASK_CHECK(!FeedbackGate::validConfig(100, 0));
    TASK_CHECK(!FeedbackGate::validConfig(49, 1));
    TASK_CHECK(!FeedbackGate::validConfig(60001, 1));
    TASK_CHECK(!FeedbackGate::validConfig(-1, -1));
    TASK_CHECK(!FeedbackGate::validConfig(100, 101));
    return 0;
}

int timing_disabled_passes_through()
{
    FeedbackGate g;
    TASK_CHECK(!g.enabled());
    // Disabled gate always allows, never arms and never asks for a wakeup.
    TASK_CHECK(g.canSelect(at_ms(0)));
    g.noteSelection(at_ms(10));
    g.noteSent(at_ms(10));
    TASK_CHECK(!g.armed());
    TASK_CHECK(is_zero(g.nextWakeup(at_ms(999))));
    TASK_CHECK(g.canSelect(at_ms(999)));
    return 0;
}

int timing_quiet_boundary_and_first_probe()
{
    FeedbackGate g;
    TASK_CHECK(g.configure(100, 20));

    // The quiet timer starts at the first successful selection.
    g.noteSelection(at_ms(1000));
    TASK_CHECK(g.armed());
    TASK_CHECK(!g.gated(at_ms(1099)));
    TASK_CHECK(g.canSelect(at_ms(1099)));

    // Exactly quiet_ms after the start the gate closes, but one packet is
    // immediately available at the boundary.
    TASK_CHECK(g.gated(at_ms(1100)));
    TASK_CHECK(g.canSelect(at_ms(1100)));
    g.noteSent(at_ms(1100));

    // The second packet must wait for the probe interval.
    TASK_CHECK(!g.canSelect(at_ms(1101)));
    TASK_CHECK(!g.canSelect(at_ms(1119)));
    TASK_CHECK(g.canSelect(at_ms(1120)));
    g.noteSent(at_ms(1120));

    TASK_CHECK(g.nextWakeup(at_ms(1120)) == at_ms(1140));
    return 0;
}

int timing_late_wakeup_no_credit_accumulation()
{
    FeedbackGate g;
    TASK_CHECK(g.configure(100, 20));
    g.noteSelection(at_ms(0));

    TASK_CHECK(g.canSelect(at_ms(100)));
    g.noteSent(at_ms(100));

    // A late wakeup skips several intervals; it must still grant a single
    // packet, not a burst.
    TASK_CHECK(g.canSelect(at_ms(100 + 20 * 5)));
    g.noteSent(at_ms(100 + 20 * 5));
    TASK_CHECK(!g.canSelect(at_ms(100 + 20 * 5 + 1)));
    TASK_CHECK(g.canSelect(at_ms(100 + 20 * 6)));
    return 0;
}

int timing_empty_candidate_keeps_credit()
{
    FeedbackGate g;
    TASK_CHECK(g.configure(100, 20));
    g.noteSelection(at_ms(0));

    // Enter the gated region with the boundary credit still unused.
    TASK_CHECK(g.gated(at_ms(100)));
    TASK_CHECK(is_zero(g.nextWakeup(at_ms(100)))); // credit available now

    // A wakeup that finds no candidate must not consume anything: no noteSent
    // call is made, so the boundary packet remains immediately selectable.
    TASK_CHECK(g.canSelect(at_ms(150)));
    g.noteSent(at_ms(150));
    TASK_CHECK(!g.canSelect(at_ms(151)));
    return 0;
}

int timing_idle_disarms_and_rearms()
{
    FeedbackGate g;
    TASK_CHECK(g.configure(100, 20));
    g.noteSelection(at_ms(0));
    TASK_CHECK(g.armed());

    // No in-flight and no pending data: timing is dropped.
    g.noteIdle();
    TASK_CHECK(!g.armed());
    TASK_CHECK(!g.gated(at_ms(500)));
    TASK_CHECK(is_zero(g.nextWakeup(at_ms(500))));

    // New data flow starts a brand new quiet period.
    g.noteSelection(at_ms(1000));
    TASK_CHECK(g.armed());
    TASK_CHECK(!g.gated(at_ms(1099)));
    TASK_CHECK(g.gated(at_ms(1100)));
    return 0;
}

int timing_reconfigure_clears_state()
{
    FeedbackGate g;
    TASK_CHECK(g.configure(100, 20));
    g.noteSelection(at_ms(0));
    TASK_CHECK(g.canSelect(at_ms(100)));
    g.noteSent(at_ms(100));
    TASK_CHECK(g.armed());

    // Switching parameters drops every timer and the outstanding credit.
    TASK_CHECK(g.configure(200, 50));
    TASK_CHECK(!g.armed());
    TASK_CHECK(g.quietMs() == 200 && g.probeMs() == 50);
    TASK_CHECK(g.canSelect(at_ms(101))); // not gated until re-armed

    // Disabling and re-enabling must not deadlock or retain old credit.
    TASK_CHECK(g.configure(0, 0));
    TASK_CHECK(!g.enabled());
    TASK_CHECK(g.configure(100, 20));
    TASK_CHECK(g.enabled() && !g.armed());
    return 0;
}

int timing_packet_pair_cannot_bypass_probe_rhythm()
{
    FeedbackGate g;
    TASK_CHECK(g.configure(100, 20));
    g.noteSelection(at_ms(0));

    // Enter the gated region and consume the single boundary credit.
    TASK_CHECK(g.canSelect(at_ms(100)));
    g.noteSent(at_ms(100));

    // A packet pair would normally send two packets back to back; the gate must
    // reject an immediate second selection even at the same instant, releasing
    // exactly one more only after a full probe interval.
    TASK_CHECK(!g.canSelect(at_ms(100)));
    TASK_CHECK(!g.canSelect(at_ms(101)));
    TASK_CHECK(g.canSelect(at_ms(120)));
    g.noteSent(at_ms(120));
    TASK_CHECK(!g.canSelect(at_ms(120)));
    return 0;
}

// ---------------------------------------------------------------------------
// ack group
// ---------------------------------------------------------------------------

int ack_advancing_full_resets_quiet()
{
    FeedbackGate g;
    TASK_CHECK(g.configure(100, 20));
    g.noteSelection(at_ms(0));
    TASK_CHECK(g.gated(at_ms(100)));

    // A strictly advancing FULL ACK restores the normal rhythm immediately;
    // credit owed during silence is not repaid.
    g.noteAdvancingAck(at_ms(150));
    TASK_CHECK(!g.gated(at_ms(150)));
    TASK_CHECK(g.canSelect(at_ms(150)));
    // Fresh quiet period measured from the ACK instant.
    TASK_CHECK(!g.gated(at_ms(249)));
    TASK_CHECK(g.gated(at_ms(250)));
    return 0;
}

int ack_repeated_full_and_lite_do_not_reset()
{
    FeedbackGateHarness h;
    TASK_CHECK(h.configure(100, 20));

    h.addMessages(1, 'A', 0);

    CPacket p;
    tp next;
    TASK_CHECK(h.select(at_ms(0), p, next)); // arms at t=0

    // A repeated FULL ACK stays at the current frontier (RCVLASTACK == 0) and
    // must be discarded by the full-ack guard without touching the timer.
    h.fullAck(at_ms(50), 0, 7);
    h.fullAck(at_ms(60), 0, 8);
    // A LITE ACK at the same frontier is processed for window accounting but
    // never resets the quiet timer.
    h.liteAck(at_ms(70), 0);

    // The original quiet boundary still applies.
    TASK_CHECK(!h.gated(at_ms(99)));
    TASK_CHECK(h.gated(at_ms(100)));
    TASK_CHECK(h.armed());
    return 0;
}

int ack_nak_and_keepalive_do_not_reset()
{
    FeedbackGateHarness h;
    TASK_CHECK(h.configure(100, 20));

    h.addMessages(1, 'B', 0);

    CPacket p;
    tp next;
    TASK_CHECK(h.select(at_ms(0), p, next));

    CPacket nak;
    h.fillNak(nak, 0, 0);
    h.process(at_ms(40), nak);
    CPacket ka;
    h.fillKeepalive(ka);
    h.process(at_ms(45), ka);

    TASK_CHECK(!h.gated(at_ms(99)));
    TASK_CHECK(h.gated(at_ms(100)));
    return 0;
}

int ack_full_ack_advances_then_gate_releases()
{
    FeedbackGateHarness h;
    TASK_CHECK(h.configure(100, 20));

    h.addMessages(3, 'C', 0); // seq 0, 1, 2

    CPacket p;
    tp next;
    TASK_CHECK(h.select(at_ms(0), p, next));
    TASK_CHECK(h.select(at_ms(1), p, next));
    TASK_CHECK(h.currSeq() == 1);

    // The boundary probe sends the third packet, then credit is exhausted.
    TASK_CHECK(h.select(at_ms(100), p, next));
    TASK_CHECK(p.seqno() == 2);
    TASK_CHECK(!h.canSelect(at_ms(101)));

    // An advancing FULL ACK covering all three packets clears the gate.
    h.fullAck(at_ms(105), 3, 11);
    TASK_CHECK(!h.gated(at_ms(105)));
    TASK_CHECK(h.canSelect(at_ms(105)));
    TASK_CHECK(h.lastAck() == 3);
    return 0;
}

int ack_sequence_wraparound()
{
    FeedbackGateHarness h;
    TASK_CHECK(h.configure(100, 20));

    const int32_t isn = CSeqNo::m_iMaxSeqNo - 1; // 0x7FFFFFFE
    h.reseed(isn);
    h.addMessages(3, 'D', isn);                  // ...FFFFFE, FFFFFFF, 0

    CPacket p;
    tp next;
    TASK_CHECK(h.select(at_ms(0), p, next));
    TASK_CHECK(p.seqno() == CSeqNo::m_iMaxSeqNo - 1);
    TASK_CHECK(h.select(at_ms(1), p, next));
    TASK_CHECK(p.seqno() == CSeqNo::m_iMaxSeqNo);
    TASK_CHECK(h.select(at_ms(2), p, next));
    TASK_CHECK(p.seqno() == 0); // wrapped

    // FULL ACK advancing across the 31-bit wrap boundary.
    h.fullAck(at_ms(50), 1, 21);
    TASK_CHECK(h.lastAck() == 1);
    TASK_CHECK(CSeqNo::seqoff(isn, h.lastAck()) == 3);
    // The advancing ACK (before the quiet deadline) keeps the gate open.
    TASK_CHECK(!h.gated(at_ms(99)));

    // A second wrap step is handled correctly too. First schedule seq 1 so the
    // next FULL ACK stays within the sent frontier.
    h.addMessages(1, 'd', 1);
    TASK_CHECK(h.select(at_ms(55), p, next));
    TASK_CHECK(p.seqno() == 1);
    h.fullAck(at_ms(60), 2, 22);
    TASK_CHECK(h.lastAck() == 2);
    return 0;
}

int ack_idle_rearm_through_core()
{
    FeedbackGateHarness h;
    TASK_CHECK(h.configure(100, 20));

    h.addMessages(1, 'E', 0);

    CPacket p;
    tp next;
    TASK_CHECK(h.select(at_ms(0), p, next)); // send the only packet
    TASK_CHECK(h.armed());

    // Ack it: buffer empties and flight span returns to zero.
    h.fullAck(at_ms(10), 1, 31);
    TASK_CHECK(h.bufferSize() == 0);

    // A subsequent selection finds no candidate and no in-flight packet, so the
    // quiet timer is disarmed rather than left running.
    TASK_CHECK(!h.select(at_ms(20), p, next));
    TASK_CHECK(!h.armed());

    // Fresh data re-arms a new quiet period.
    h.addMessages(1, 'E', 1);
    TASK_CHECK(h.select(at_ms(1000), p, next));
    TASK_CHECK(h.armed());
    TASK_CHECK(!h.gated(at_ms(1099)));
    TASK_CHECK(h.gated(at_ms(1100)));
    return 0;
}

// ---------------------------------------------------------------------------
// integration group
// ---------------------------------------------------------------------------

int integration_normal_sending_unchanged_when_disabled()
{
    FeedbackGateHarness h;
    TASK_CHECK(!h.gateEnabled());

    h.addMessages(2, 'a', 0); // two full-size packets

    CPacket a, b, c;
    tp next;
    TASK_CHECK(h.select(at_ms(0), a, next));
    TASK_CHECK(a.getLength() == static_cast<size_t>(FeedbackGateHarness::PAYLOAD));
    TASK_CHECK(h.select(at_ms(1), b, next));
    TASK_CHECK(b.getLength() == static_cast<size_t>(FeedbackGateHarness::PAYLOAD));
    TASK_CHECK(!h.select(at_ms(2), c, next)); // empty

    TASK_CHECK(h.sentPackets() == 2);
    TASK_CHECK(h.uniquePackets() == 2);
    TASK_CHECK(h.retransPackets() == 0);
    TASK_CHECK(h.currSeq() == 1);
    return 0;
}

int integration_gate_blocks_then_probes()
{
    FeedbackGateHarness h;
    TASK_CHECK(h.configure(100, 20));

    h.addMessages(5, 'F', 0); // five packets

    CPacket p;
    tp next;

    // Before the deadline every available packet flows normally.
    TASK_CHECK(h.select(at_ms(0), p, next));
    TASK_CHECK(h.select(at_ms(1), p, next));
    TASK_CHECK(h.sentPackets() == 2);

    // At the boundary one probe is free; the next selection is blocked.
    TASK_CHECK(h.select(at_ms(100), p, next));
    TASK_CHECK(h.sentPackets() == 3);
    TASK_CHECK(!h.select(at_ms(101), p, next));
    TASK_CHECK(h.sentPackets() == 3); // rejected selection adds no statistic

    // Probe cadence: exactly one packet per probe interval.
    TASK_CHECK(!h.select(at_ms(119), p, next));
    TASK_CHECK(h.select(at_ms(120), p, next));
    TASK_CHECK(h.sentPackets() == 4);
    TASK_CHECK(!h.select(at_ms(121), p, next));
    TASK_CHECK(h.select(at_ms(140), p, next));
    TASK_CHECK(h.sentPackets() == 5);
    // All five blocks were read (the buffer block count only drops on ACK,
    // matching the baseline readData/ackData semantics), so no further
    // candidate remains and the current sequence reached the last block.
    TASK_CHECK(h.currSeq() == 4);
    CPacket tail;
    TASK_CHECK(!h.select(at_ms(160), tail, next));
    return 0;
}

int integration_rexmit_shares_single_credit()
{
    FeedbackGateHarness h;
    TASK_CHECK(h.configure(100, 20));

    h.addMessages(3, 'G', 0); // seq 0, 1, 2

    CPacket p;
    tp next;
    TASK_CHECK(h.select(at_ms(0), p, next));
    TASK_CHECK(h.select(at_ms(1), p, next));
    TASK_CHECK(h.select(at_ms(2), p, next));

    // Report seq 1 lost and queue a fresh original packet (seq 3).
    TASK_CHECK(h.insertLoss(1, 1) == 1);
    h.addMessages(1, 'H', 3);
    TASK_CHECK(h.lossLength() == 1);

    // Silence: at the boundary the single credit goes to the retransmission
    // because rexmit has priority in this configuration.
    TASK_CHECK(h.select(at_ms(100), p, next));
    TASK_CHECK(h.retransPackets() == 1);
    TASK_CHECK(h.uniquePackets() == 3);
    TASK_CHECK(p.seqno() == 1);
    TASK_CHECK(h.lossLength() == 0); // the loss record was popped and consumed

    // The original candidate waits for the next probe interval: one shared
    // credit, no bypass.
    TASK_CHECK(!h.select(at_ms(101), p, next));
    TASK_CHECK(h.uniquePackets() == 3);
    TASK_CHECK(h.select(at_ms(120), p, next));
    TASK_CHECK(h.uniquePackets() == 4);
    TASK_CHECK(p.seqno() == 3);
    return 0;
}

int integration_empty_candidate_then_refill()
{
    FeedbackGateHarness h;
    TASK_CHECK(h.configure(100, 20));

    h.addMessages(1, 'I', 0);

    CPacket p;
    tp next;
    TASK_CHECK(h.select(at_ms(0), p, next)); // arm, drain buffer

    TASK_CHECK(h.gated(at_ms(100)));

    // Nothing to send: no statistic is added. With an empty buffer and zero
    // flight span the core also disarms the quiet timer (true idle).
    const uint32_t before = h.sentPackets();
    TASK_CHECK(!h.select(at_ms(105), p, next));
    TASK_CHECK(h.sentPackets() == before);

    // Refill: data flows immediately on the next selection.
    h.addMessages(1, 'J', 1);
    TASK_CHECK(h.select(at_ms(106), p, next));
    TASK_CHECK(p.seqno() == 1);
    TASK_CHECK(h.sentPackets() == before + 1);
    return 0;
}

int integration_advancing_ack_restores_pace_and_stats()
{
    FeedbackGateHarness h;
    TASK_CHECK(h.configure(100, 20));

    h.addMessages(4, 'K', 0); // seq 0..3

    CPacket p;
    tp next;
    for (int i = 0; i < 4; ++i)
        TASK_CHECK(h.select(at_ms(i), p, next));
    TASK_CHECK(h.sentPackets() == 4);

    // The quiet period started at t=0, so by t=101 the gate is active.
    TASK_CHECK(h.gated(at_ms(101)));

    // Advancing FULL ACK clears the gate and frees the buffer accounting.
    h.fullAck(at_ms(102), 4, 41);
    TASK_CHECK(!h.gated(at_ms(102)));
    TASK_CHECK(h.canSelect(at_ms(102)));
    TASK_CHECK(h.bufferSize() == 0);

    // New data flows at the normal rhythm again without probe spacing.
    h.addMessages(2, 'L', 4); // seq 4, 5
    TASK_CHECK(h.select(at_ms(103), p, next));
    TASK_CHECK(h.select(at_ms(104), p, next));
    TASK_CHECK(h.sentPackets() == 6);
    TASK_CHECK(h.uniquePackets() == 6);
    return 0;
}

} // namespace srt

const struct task_case task_cases[] = {
    // timing
    {"timing", "config_validation",              timing_config_validation},
    {"timing", "disabled_passes_through",        timing_disabled_passes_through},
    {"timing", "quiet_boundary_and_first_probe", timing_quiet_boundary_and_first_probe},
    {"timing", "late_wakeup_no_credit",          timing_late_wakeup_no_credit_accumulation},
    {"timing", "empty_candidate_keeps_credit",   timing_empty_candidate_keeps_credit},
    {"timing", "idle_disarms_and_rearms",        timing_idle_disarms_and_rearms},
    {"timing", "reconfigure_clears_state",       timing_reconfigure_clears_state},
    {"timing", "packet_pair_no_bypass",          timing_packet_pair_cannot_bypass_probe_rhythm},
    // ack
    {"ack", "advancing_full_resets_quiet",     ack_advancing_full_resets_quiet},
    {"ack", "repeated_full_and_lite_ignored",  ack_repeated_full_and_lite_do_not_reset},
    {"ack", "nak_and_keepalive_ignored",       ack_nak_and_keepalive_do_not_reset},
    {"ack", "full_ack_releases_gate",          ack_full_ack_advances_then_gate_releases},
    {"ack", "sequence_wraparound",             ack_sequence_wraparound},
    {"ack", "idle_rearm_through_core",         ack_idle_rearm_through_core},
    // integration
    {"integration", "normal_sending_disabled",     integration_normal_sending_unchanged_when_disabled},
    {"integration", "gate_blocks_then_probes",     integration_gate_blocks_then_probes},
    {"integration", "rexmit_shares_single_credit", integration_rexmit_shares_single_credit},
    {"integration", "empty_candidate_then_refill", integration_empty_candidate_then_refill},
    {"integration", "ack_restores_pace_and_stats", integration_advancing_ack_restores_pace_and_stats},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
