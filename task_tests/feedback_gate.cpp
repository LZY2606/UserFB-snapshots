// Regression tests for the feedback silence protection
// (srtcore/feedback_gate.h, wired into CUDT::packData and
// CUDT::processCtrlAck).
//
// All cases drive the same narrow internal entries that the core
// uses, with explicit monotonic times - no sleeping, no sockets.
// Candidates come from a real CSndBuffer and a real CSndLossList.

#include "task_support/check.h"

#include <cstring>
#include <stdint.h>

#include "srtcore/buffer_snd.h"
#include "srtcore/common.h"
#include "srtcore/feedback_gate.h"
#include "srtcore/list.h"
#include "srtcore/packet.h"

typedef srt::sync::steady_clock::time_point time_point;

// Controlled monotonic time: milliseconds since a fixed epoch.
static time_point T(int64_t ms)
{
    return time_point() + srt::sync::milliseconds_from(ms);
}

// ------------------------------------------------------------------
// timing group
// ------------------------------------------------------------------

static int case_normal_sending(void)
{
    srt::FeedbackGate gate;
    TASK_CHECK(gate.configure(100, 10));
    TASK_CHECK(gate.isEnabled());

    time_point resume;
    // The first selected packet arms the silence timing.
    TASK_CHECK(gate.maySelect(T(0), true, resume));
    gate.noteSelected(T(0));
    TASK_CHECK(gate.isArmed());
    TASK_CHECK(!gate.isGated());

    // Everything inside the quiet window flows at the normal pace.
    for (int ms = 10; ms < 100; ms += 10)
    {
        TASK_CHECK(gate.maySelect(T(ms), true, resume));
        gate.noteSelected(T(ms));
        TASK_CHECK(!gate.isGated());
    }
    return 0;
}

static int case_silence_boundary(void)
{
    srt::FeedbackGate gate;
    TASK_CHECK(gate.configure(100, 25));

    time_point resume;
    gate.noteSelected(T(0));

    // Just before the boundary: still normal pace.
    TASK_CHECK(gate.maySelect(T(99), true, resume));
    gate.noteSelected(T(99));
    TASK_CHECK(!gate.isGated());

    // The boundary is reached: the gate engages and immediately
    // allows exactly one packet.
    TASK_CHECK(gate.maySelect(T(100), true, resume));
    gate.noteSelected(T(100));
    TASK_CHECK(gate.isGated());

    // Further selections must respect the probe interval.
    TASK_CHECK(!gate.maySelect(T(110), true, resume));
    TASK_CHECK(resume == T(125)); // a definite deadline
    TASK_CHECK(!gate.maySelect(T(124), true, resume));
    TASK_CHECK(gate.maySelect(T(125), true, resume));
    gate.noteSelected(T(125));

    // A late wakeup does not accumulate credits: one packet only.
    TASK_CHECK(gate.maySelect(T(500), true, resume));
    gate.noteSelected(T(500));
    TASK_CHECK(!gate.maySelect(T(500), true, resume));
    TASK_CHECK(resume == T(525));
    return 0;
}

static int case_shared_credit_contention(void)
{
    srt::FeedbackGate gate;
    TASK_CHECK(gate.configure(80, 30));

    // Real send buffer and loss list provide the candidates.
    srt::CSndBuffer   buffer(AF_INET, 16, 4, 0);
    srt::CSndLossList loss(1024);
    SRT_MSGCTRL ctl = srt_msgctrl_default;
    ctl.pktseq       = 200;
    const char input[] = "ABCDEFGH";
    buffer.addBuffer(input, 8, ctl);
    TASK_CHECK(loss.insert(200, 200) == 1); // one rexmit candidate

    time_point resume;
    gate.noteSelected(T(0));
    TASK_CHECK(gate.maySelect(T(80), true, resume));
    gate.noteSelected(T(80));
    TASK_CHECK(gate.isGated());

    // Both a retransmission and fresh data are pending; the probe
    // credit matured. The retransmission takes the single credit.
    TASK_CHECK(loss.getLossLength() > 0 && buffer.getCurrBufSize() > 0);
    TASK_CHECK(gate.maySelect(T(110), true, resume));
    TASK_CHECK(loss.popLostSeq() == 200);
    gate.noteSelected(T(110));

    // The fresh-data candidate has to wait: the credit is shared.
    TASK_CHECK(!gate.maySelect(T(110), true, resume));
    TASK_CHECK(resume == T(140));
    // The denial consumed nothing.
    TASK_CHECK(buffer.getCurrBufSize() == 2);
    TASK_CHECK(loss.getLossLength() == 0);

    // After the probe interval the fresh packet may go.
    TASK_CHECK(gate.maySelect(T(140), true, resume));
    return 0;
}

static int case_empty_candidate_then_refill(void)
{
    srt::FeedbackGate gate;
    TASK_CHECK(gate.configure(60, 10));

    time_point resume;
    // An empty candidate is let through, but neither arms the timer
    // nor consumes a credit.
    TASK_CHECK(gate.maySelect(T(0), false, resume));
    TASK_CHECK(!gate.isArmed());
    TASK_CHECK(gate.maySelect(T(1000), false, resume));
    TASK_CHECK(!gate.isArmed());

    // Data shows up much later: the silence timing starts only now.
    TASK_CHECK(gate.maySelect(T(1000), true, resume));
    gate.noteSelected(T(1000));
    TASK_CHECK(gate.isArmed());
    TASK_CHECK(!gate.isGated());

    // The quiet window is measured from the first real selection,
    // not from the empty attempts.
    TASK_CHECK(gate.maySelect(T(1059), true, resume));
    TASK_CHECK(!gate.isGated());
    TASK_CHECK(gate.maySelect(T(1060), true, resume));
    gate.noteSelected(T(1060));
    TASK_CHECK(gate.isGated());
    return 0;
}

static int case_config_switch_resets(void)
{
    srt::FeedbackGate gate;
    time_point resume;

    // Invalid combinations are rejected and preserve the state.
    TASK_CHECK(!gate.configure(49, 10));    // quiet below minimum
    TASK_CHECK(!gate.configure(60001, 10)); // quiet above maximum
    TASK_CHECK(!gate.configure(100, 0));    // probe missing
    TASK_CHECK(!gate.configure(100, 101));  // probe exceeds quiet
    TASK_CHECK(!gate.configure(0, 5));      // quiet missing
    TASK_CHECK(!gate.configure(-1, -1));    // negative values
    TASK_CHECK(!gate.isEnabled());

    TASK_CHECK(gate.configure(0, 0)); // disabling is valid
    TASK_CHECK(!gate.isEnabled());

    TASK_CHECK(gate.configure(100, 20));
    gate.noteSelected(T(0));
    TASK_CHECK(gate.maySelect(T(100), true, resume));
    gate.noteSelected(T(100));
    TASK_CHECK(gate.isGated());

    // Switching the configuration drops all runtime state: no stale
    // credits and no stale silence origin.
    TASK_CHECK(gate.configure(500, 50));
    TASK_CHECK(!gate.isArmed());
    TASK_CHECK(!gate.isGated());
    TASK_CHECK(gate.maySelect(T(200), true, resume));
    gate.noteSelected(T(200));
    TASK_CHECK(gate.maySelect(T(600), true, resume)); // 200+500 not reached
    TASK_CHECK(!gate.isGated());
    gate.noteSelected(T(700));
    TASK_CHECK(gate.isGated());

    // Disabling drops everything as well and lets traffic through.
    TASK_CHECK(gate.configure(0, 0));
    TASK_CHECK(!gate.isArmed());
    TASK_CHECK(!gate.isGated());
    TASK_CHECK(gate.maySelect(T(700), true, resume));
    return 0;
}

// ------------------------------------------------------------------
// ack group
// ------------------------------------------------------------------

static int case_duplicate_and_lite_ack(void)
{
    srt::FeedbackGate gate;
    TASK_CHECK(gate.configure(50, 10));

    time_point resume;
    gate.noteSelected(T(0));
    TASK_CHECK(gate.maySelect(T(50), true, resume));
    gate.noteSelected(T(50));
    TASK_CHECK(gate.isGated());

    const int32_t frontier = 100;
    // A repeated full ACK does not advance the frontier...
    TASK_CHECK(!srt::feedbackGateFullAckAdvances(frontier, 100));
    // ...and neither does an old one.
    TASK_CHECK(!srt::feedbackGateFullAckAdvances(frontier, 90));

    // A LITE ACK is classified by its payload length. Core handles it
    // in a separate branch that keeps the regular ACK/losslist/window
    // accounting but never reaches the gate.
    TASK_CHECK(srt::feedbackGateIsLiteAck(sizeof(int32_t)));
    TASK_CHECK(!srt::feedbackGateIsLiteAck(16)); // SMALL full ACK

    // Still throttled: neither a duplicate full ACK nor a LITE ACK
    // could reset the gate.
    TASK_CHECK(!gate.maySelect(T(55), true, resume));
    TASK_CHECK(resume == T(60));
    TASK_CHECK(gate.isGated());
    return 0;
}

static int case_full_ack_advances(void)
{
    srt::FeedbackGate gate;
    TASK_CHECK(gate.configure(50, 10));

    time_point resume;
    gate.noteSelected(T(0));
    TASK_CHECK(gate.maySelect(T(50), true, resume));
    gate.noteSelected(T(50));
    TASK_CHECK(gate.isGated());
    TASK_CHECK(!gate.maySelect(T(55), true, resume));

    int32_t frontier = 100;
    TASK_CHECK(srt::feedbackGateFullAckAdvances(frontier, 101));
    frontier = 101;

    // The advancing full ACK restores the normal pace immediately and
    // reports that the gate had been throttling (so core wakes the
    // sender). Credits missed during the silence are not repaid.
    TASK_CHECK(gate.noteFullAck(T(56)));
    TASK_CHECK(!gate.isGated());
    TASK_CHECK(gate.maySelect(T(56), true, resume));
    gate.noteSelected(T(56));

    // The silence timing restarted at the ACK.
    TASK_CHECK(gate.maySelect(T(105), true, resume));
    TASK_CHECK(!gate.isGated());

    // Another advancing ACK while not throttling is harmless.
    TASK_CHECK(srt::feedbackGateFullAckAdvances(frontier, 102));
    TASK_CHECK(!gate.noteFullAck(T(106)));
    return 0;
}

static int case_seqno_wraparound(void)
{
    const int32_t MAXSEQ = 0x7FFFFFFF; // 31-bit sequence space

    // A frontier close to the wrap: sequence numbers past zero still
    // advance it.
    int32_t frontier = MAXSEQ - 5;
    TASK_CHECK(srt::feedbackGateFullAckAdvances(frontier, MAXSEQ));
    TASK_CHECK(srt::feedbackGateFullAckAdvances(frontier, 0));
    TASK_CHECK(srt::feedbackGateFullAckAdvances(frontier, 10));
    // Values at or behind the frontier do not.
    TASK_CHECK(!srt::feedbackGateFullAckAdvances(frontier, frontier));
    TASK_CHECK(!srt::feedbackGateFullAckAdvances(frontier, frontier - 1));

    // A frontier already past zero is not confused by old high values.
    frontier = 10;
    TASK_CHECK(!srt::feedbackGateFullAckAdvances(frontier, MAXSEQ - 5));
    TASK_CHECK(srt::feedbackGateFullAckAdvances(frontier, 11));

    // The gate itself recovers across the wrap.
    srt::FeedbackGate gate;
    TASK_CHECK(gate.configure(50, 10));
    time_point resume;
    gate.noteSelected(T(0));
    TASK_CHECK(gate.maySelect(T(50), true, resume));
    gate.noteSelected(T(50));
    TASK_CHECK(gate.isGated());

    frontier = MAXSEQ - 5;
    TASK_CHECK(srt::feedbackGateFullAckAdvances(frontier, 3));
    frontier = 3;
    TASK_CHECK(gate.noteFullAck(T(60)));
    TASK_CHECK(!gate.isGated());
    TASK_CHECK(gate.maySelect(T(60), true, resume));
    return 0;
}

static int case_idle_rearm(void)
{
    srt::FeedbackGate gate;
    TASK_CHECK(gate.configure(50, 10));

    time_point resume;
    gate.noteSelected(T(0));
    TASK_CHECK(gate.isArmed());

    // Nothing in flight and nothing to send: the timing is released.
    gate.noteIdle();
    TASK_CHECK(!gate.isArmed());
    TASK_CHECK(!gate.isGated());

    // An advancing full ACK while idle does not re-arm the timer;
    // arming only happens on a selection.
    TASK_CHECK(!gate.noteFullAck(T(10)));
    TASK_CHECK(!gate.isArmed());

    // The next selection starts a fresh silence period.
    TASK_CHECK(gate.maySelect(T(1000), true, resume));
    gate.noteSelected(T(1000));
    TASK_CHECK(gate.isArmed());
    TASK_CHECK(gate.maySelect(T(1049), true, resume));
    TASK_CHECK(!gate.isGated());
    TASK_CHECK(gate.maySelect(T(1050), true, resume));
    gate.noteSelected(T(1050));
    TASK_CHECK(gate.isGated());

    // Going idle while gated disengages the gate.
    gate.noteIdle();
    TASK_CHECK(!gate.isGated());
    TASK_CHECK(gate.maySelect(T(1051), true, resume));
    return 0;
}

// ------------------------------------------------------------------
// integration group
// ------------------------------------------------------------------

namespace
{

// Drives the same coordination entries that CUDT::packData and
// CUDT::processCtrlAck use, over a real send buffer and loss list.
struct ReplaySender
{
    srt::FeedbackGate gate;
    srt::CSndBuffer   buffer;
    srt::CSndLossList loss;
    int32_t           last_data_ack; // mirrors CUDT::m_iSndLastDataAck
    int32_t           curr_seq;      // mirrors CUDT::m_iSndCurrSeqNo
    unsigned          sent_packets;  // mirrors the sent statistics
    unsigned          sent_bytes;

    explicit ReplaySender(int32_t isn)
        : buffer(AF_INET, 16, 4, 0)
        , loss(1024)
        , last_data_ack(isn)
        , curr_seq(srt::CSeqNo::decseq(isn))
        , sent_packets(0)
        , sent_bytes(0)
    {
    }

    // Mirrors the gate coordination inside CUDT::packData: the gate is
    // consulted before anything is extracted, and only an actual
    // extraction consumes the credit.
    // @return payload length, 0 when there is no candidate, -1 when
    //         the gate denied the selection (w_resume is set).
    int select(srt::CPacket& w_pkt, const time_point& now, time_point& w_resume)
    {
        const bool has_candidate = loss.getLossLength() > 0
            || buffer.peekNextOriginal() != time_point();
        if (!gate.maySelect(now, has_candidate, w_resume))
            return -1;

        if (loss.getLossLength() > 0)
        {
            // Retransmission path (CUDT::packLostData /
            // CUDT::extractCleanRexmitPacket).
            const int32_t seq = loss.popLostSeq();
            if (seq == SRT_SEQNO_NONE)
                return 0;
            const int offset = srt::CSeqNo::seqoff(last_data_ack, seq);
            if (offset < 0)
                return 0;
            w_pkt.set_seqno(seq);
            srt::CSndBuffer::DropRange         drop;
            srt::sync::steady_clock::time_point origin;
            const int len = buffer.readData(offset, (w_pkt), (origin), (drop));
            if (len > 0)
            {
                sent_packets += 1;
                sent_bytes += (unsigned) len;
                gate.noteSelected(now);
            }
            return len;
        }

        // Fresh data path (CUDT::packUniqueData).
        srt::sync::steady_clock::time_point origin;
        int       skipped = 0;
        const int len     = buffer.readData((w_pkt), (origin), 0, (skipped));
        if (len > 0)
        {
            curr_seq = srt::CSeqNo::incseq(curr_seq, skipped + 1);
            sent_packets += 1;
            sent_bytes += (unsigned) len;
            gate.noteSelected(now);
        }
        return len;
    }
};

} // namespace

static int case_fresh_and_rexmit_replay(void)
{
    ReplaySender snd(100);
    TASK_CHECK(snd.gate.configure(50, 20));

    SRT_MSGCTRL ctl = srt_msgctrl_default;
    ctl.pktseq       = 100;
    const char input[] = "ABCDEFGH";
    snd.buffer.addBuffer(input, 8, ctl);
    TASK_CHECK(snd.buffer.getCurrBufSize() == 2);

    srt::CPacket pkt;
    time_point   resume;

    // t=0: the first fresh packet arms the silence timing.
    TASK_CHECK(snd.select(pkt, T(0), resume) == 4);
    TASK_CHECK(std::memcmp(pkt.data(), input, 4) == 0);
    TASK_CHECK(pkt.seqno() == 100);
    TASK_CHECK(snd.gate.isArmed());

    // t=10: the second fresh packet, still inside the quiet window.
    TASK_CHECK(snd.select(pkt, T(10), resume) == 4);
    TASK_CHECK(std::memcmp(pkt.data(), input + 4, 4) == 0);
    // Both packets are sent but still unacknowledged.
    TASK_CHECK(snd.buffer.getCurrBufSize() == 2);
    TASK_CHECK(snd.buffer.peekNextOriginal() == time_point());

    // The peer reports packet 100 lost (NAK): a rexmit candidate.
    TASK_CHECK(snd.loss.insert(100, 100) == 1);

    // t=50: the quiet period elapsed - the gate engages and lets one
    // packet out immediately; the retransmission takes it.
    TASK_CHECK(snd.select(pkt, T(50), resume) == 4);
    TASK_CHECK(std::memcmp(pkt.data(), input, 4) == 0);
    TASK_CHECK(pkt.seqno() == 100);
    TASK_CHECK(snd.gate.isGated());
    TASK_CHECK(snd.loss.getLossLength() == 0);

    // Another loss shows up, but the probe interval has not elapsed.
    TASK_CHECK(snd.loss.insert(101, 101) == 1);
    TASK_CHECK(snd.select(pkt, T(55), resume) == -1);
    TASK_CHECK(resume == T(70));
    // The denial consumed nothing: the loss record, the payload and
    // the sent statistics are all untouched.
    TASK_CHECK(snd.loss.getLossLength() == 1);
    TASK_CHECK(snd.sent_packets == 3);
    TASK_CHECK(snd.sent_bytes == 12);

    // t=70: the probe credit matured - the retransmission leaves.
    TASK_CHECK(snd.select(pkt, T(70), resume) == 4);
    TASK_CHECK(std::memcmp(pkt.data(), input + 4, 4) == 0);
    TASK_CHECK(pkt.seqno() == 101);
    TASK_CHECK(snd.loss.getLossLength() == 0);
    TASK_CHECK(snd.sent_packets == 4);
    TASK_CHECK(snd.sent_bytes == 16);
    return 0;
}

static int case_ack_resume_and_rearm(void)
{
    ReplaySender snd(100);
    TASK_CHECK(snd.gate.configure(50, 20));

    SRT_MSGCTRL ctl = srt_msgctrl_default;
    ctl.pktseq       = 100;
    const char input[] = "ABCDEFGH";
    snd.buffer.addBuffer(input, 8, ctl);

    srt::CPacket pkt;
    time_point   resume;
    int32_t      full_ack_frontier = 100; // mirrors CUDT::m_iSndLastFullAck

    TASK_CHECK(snd.select(pkt, T(0), resume) == 4);
    TASK_CHECK(snd.select(pkt, T(10), resume) == 4);

    // The peer reports packet 100 lost.
    TASK_CHECK(snd.loss.insert(100, 100) == 1);

    // t=50: the gate engages; the retransmission of 100 goes out.
    TASK_CHECK(snd.select(pkt, T(50), resume) == 4);
    TASK_CHECK(snd.gate.isGated());
    TASK_CHECK(snd.loss.insert(100, 100) == 1); // reported lost again

    // A repeated full ACK does not advance the frontier: no resume.
    TASK_CHECK(!srt::feedbackGateFullAckAdvances(full_ack_frontier, 100));
    TASK_CHECK(snd.select(pkt, T(60), resume) == -1);
    TASK_CHECK(resume == T(70));

    // A LITE ACK is a valid packet for the regular accounting, but it
    // must not touch the gate.
    TASK_CHECK(srt::feedbackGateIsLiteAck(sizeof(int32_t)));
    TASK_CHECK(snd.select(pkt, T(65), resume) == -1);

    // t=66: a full ACK that strictly advances the frontier arrives.
    TASK_CHECK(srt::feedbackGateFullAckAdvances(full_ack_frontier, 102));
    full_ack_frontier = 102;
    // The regular ACK/losslist/buffer bookkeeping keeps its semantics
    // (mirrors CUDT::updateSndLossListOnACK).
    const int acked = srt::CSeqNo::seqoff(snd.last_data_ack, 102);
    TASK_CHECK(acked == 2);
    snd.last_data_ack = 102;
    snd.loss.removeUpTo(srt::CSeqNo::decseq(102));
    snd.buffer.ackData(acked);
    TASK_CHECK(snd.loss.getLossLength() == 0);
    TASK_CHECK(snd.buffer.getCurrBufSize() == 0);

    // The gate restores the normal pace immediately...
    TASK_CHECK(snd.gate.noteFullAck(T(66)));
    TASK_CHECK(!snd.gate.isGated());
    // ...and with nothing in flight and nothing buffered it disarms.
    snd.gate.noteIdle();
    TASK_CHECK(!snd.gate.isArmed());

    // New data at t=500: the silence timing restarts from here.
    ctl         = srt_msgctrl_default;
    ctl.pktseq  = 102;
    snd.buffer.addBuffer(input, 4, ctl);
    TASK_CHECK(snd.select(pkt, T(500), resume) == 4);
    TASK_CHECK(std::memcmp(pkt.data(), input, 4) == 0);
    TASK_CHECK(pkt.seqno() == 102);
    TASK_CHECK(snd.gate.isArmed());
    TASK_CHECK(!snd.gate.isGated());

    TASK_CHECK(snd.sent_packets == 4);
    TASK_CHECK(snd.sent_bytes == 16);
    return 0;
}

// ------------------------------------------------------------------

const struct task_case task_cases[] = {
    {"timing", "normal_sending", case_normal_sending},
    {"timing", "silence_boundary", case_silence_boundary},
    {"timing", "shared_credit_contention", case_shared_credit_contention},
    {"timing", "empty_candidate_then_refill", case_empty_candidate_then_refill},
    {"timing", "config_switch_resets", case_config_switch_resets},
    {"ack", "duplicate_and_lite_ack", case_duplicate_and_lite_ack},
    {"ack", "full_ack_advances", case_full_ack_advances},
    {"ack", "seqno_wraparound", case_seqno_wraparound},
    {"ack", "idle_rearm", case_idle_rearm},
    {"integration", "fresh_and_rexmit_replay", case_fresh_and_rexmit_replay},
    {"integration", "ack_resume_and_rearm", case_ack_resume_and_rearm},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
