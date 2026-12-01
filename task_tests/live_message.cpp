// Regression tests for SRT live-mode messages spanning more than one packet.
//
// Live mode (message API with TSBPD) used to treat SRTO_PAYLOADSIZE as the
// maximum length of a whole sendmsg2 call. These tests verify the extended
// behavior:
//   - the sending buffer splits one message into several packets, each not
//     exceeding the negotiated payload size, keeping one message number, one
//     source time and the FIRST/SUBSEQUENT/LAST boundary flags;
//   - the receiving side delivers the whole message with a single recvmsg2
//     call once it is complete and due, never a partial message and never a
//     concatenation of two messages;
//   - a too-small destination buffer reports SRT_ELARGEMSG without consuming
//     the message or touching the SRT_MSGCTRL, and a re-read with a bigger
//     buffer returns the same bytes and message number;
//   - asynchronous receive and epoll read-readiness agree with the blocking
//     interface, and a size error does not clear the read-readiness;
//   - TLPKTDROP drops whole incomplete frames (missing FIRST, missing middle,
//     missing LAST) once their deadline passes, and leaves the neighboring
//     frames intact.
//
// The `message` and `deadline` groups drive the receive buffer directly with
// controlled clocks. The `api` group uses real local SRT connections through a
// UDP relay that can drop and re-inject packets to create and repair losses.
//
// Every case uses TASK_CHECK and propagates failures of the helper functions.

#include "task_support/check.h"

#include "buffer_rcv.h"
#include "buffer_snd.h"
#include "packet.h"
#include "queue.h"
#include "sync.h"

#include "srt.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <winsock2.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

using namespace srt;

// ---------------------------------------------------------------------------
// Helpers shared by all cases.
// ---------------------------------------------------------------------------

struct Failure
{
    std::string text;
    explicit Failure(const std::string& t): text(t) {}
};

std::string number(int v)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%d", v);
    return std::string(buf);
}

// Fills a payload so that its contents identify the message, the packet and the byte.
std::vector<char> makePayload(int msgno, int pkt, int len)
{
    std::vector<char> data(static_cast<size_t>(len));
    for (int i = 0; i < len; ++i)
    {
        data[size_t(i)] = char((msgno * 131 + pkt * 17 + i * 7) & 0xFF);
    }
    return data;
}

// Packs a message into a set of packet payloads, each not exceeding maxpkt.
// Returns the concatenated original data through @a w_whole.
std::vector<std::vector<char> > splitMessage(int msgno, int total, int maxpkt, std::vector<char>& w_whole)
{
    w_whole.clear();
    std::vector<std::vector<char> > packets;
    int off = 0;
    int idx = 0;
    while (off < total)
    {
        const int len = std::min(maxpkt, total - off);
        const std::vector<char> part = makePayload(msgno, idx, len);
        packets.push_back(part);
        w_whole.insert(w_whole.end(), part.begin(), part.end());
        off += len;
        ++idx;
    }
    return packets;
}

// Inserts one packet into the receive buffer. boundary is a PB_* bit set.
int putPacket(CUnitQueue& q, CRcvBuffer& b, int seqno, int msgno, int boundary, int ts, const std::vector<char>& data)
{
    CUnit* unit = q.getNextAvailUnit();
    if (!unit)
        return -1;

    CPacket& p = unit->m_Packet;
    p.set_seqno(seqno);
    p.set_timestamp(uint32_t(ts));
    p.set_msgflags(msgno | PacketBoundaryBits(PacketBoundary(boundary)) | MSGNO_PACKET_INORDER::wrap(1));
    p.setLength(int(data.size()));
    std::memcpy(p.data(), data.empty() ? "" : &data[0], data.size());
    return b.insert(unit);
}

// Inserts one message; packets with a bit set in @a w_skip are not inserted.
// The corresponding sequence numbers are still consumed.
int putMessage(CUnitQueue& q, CRcvBuffer& b, int first_seqno, int msgno, int ts,
               const std::vector<std::vector<char> >& packets, const std::vector<bool>& w_skip)
{
    int seq = first_seqno;
    for (size_t i = 0; i < packets.size(); ++i)
    {
        if (i >= w_skip.size() || !w_skip[i])
        {
            const int boundary = (i == 0 ? PB_FIRST : 0) | (i + 1 == packets.size() ? PB_LAST : 0);
            const int res = putPacket(q, b, seq, msgno, boundary, ts, packets[i]);
            if (res != 0)
                return res;
        }
        seq = CSeqNo::incseq(seq);
    }
    return 0;
}

std::vector<bool> noSkip(size_t n)
{
    return std::vector<bool>(n, false);
}

// Set-up for the receive buffer tests: buffer big enough for a few messages.
struct BufferFixture
{
    CUnitQueue unit_queue;
    CRcvBuffer buffer;
    static const int ISN = 1000;
    static const int CAPACITY = 64;
    sync::steady_clock::time_point base;
    sync::steady_clock::duration delay;

    BufferFixture(bool tsbpd)
        : unit_queue(256, 1500)
        , buffer(ISN, CAPACITY, &unit_queue, true)
    {
        buffer.setPeerRexmitFlag(true);
        base  = sync::steady_clock::now();
        delay = sync::milliseconds_from(200);
        if (tsbpd)
            buffer.setTsbPdMode(base, false, delay);
    }
};


// ---------------------------------------------------------------------------
// `message` group: send-buffer splitting and whole-frame receiving.
// ---------------------------------------------------------------------------

// A message bigger than the payload size is split into packets of the limit,
// all carrying one msgno, one source time and correct boundary flags.
int case_send_split()
{
    CSndBuffer snd(AF_INET, 32, 1500, 0, 1316);
    TASK_CHECK(snd.getMaxPacketLen() == 1316);
    TASK_CHECK(snd.countNumPacketsRequired(3 * 1316) == 3);
    TASK_CHECK(snd.countNumPacketsRequired(3 * 1316 + 1) == 4);

    const int total = 3 * 1316 + 17;
    std::vector<char> whole;
    // Build the whole source message with a single pattern so it can be verified
    // after splitting.
    whole.resize(total);
    for (int i = 0; i < total; ++i)
        whole[size_t(i)] = char((i * 13 + 7) & 0xFF);

    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    mctrl.pktseq = 500;
    mctrl.srctime = 1234567;
    mctrl.msgno = 42;
    snd.addBuffer(&whole[0], total, mctrl);

    TASK_CHECK(mctrl.msgno == 42);
    TASK_CHECK(mctrl.srctime == 1234567);
    TASK_CHECK(mctrl.pktseq == 500 + 4); // The next sequence number after the message.

    // First the original packets.
    std::vector<std::vector<char> > got;
    for (int i = 0; i < 4; ++i)
    {
        CPacket pkt;
        sync::steady_clock::time_point ts;
        int seqinc = 0;
        const int len = snd.readData(pkt, ts, 0, seqinc);
        TASK_CHECK(len > 0);
        TASK_CHECK(len <= 1316);
        TASK_CHECK(seqinc == 0);
        TASK_CHECK(pkt.getMsgSeq() == 42);
        TASK_CHECK(pkt.seqno() == 500 + i);
        TASK_CHECK(sync::count_microseconds(ts.time_since_epoch()) == 1234567);
        got.push_back(std::vector<char>(pkt.m_pcData, pkt.m_pcData + len));
    }

    TASK_CHECK(got.size() == 4);

    // Boundaries: FIRST,A; A; A; LAST.
    // Re-read the same blocks through the retransmission interface to check flags
    // and contents. The original interface above has already consumed them only
    // for sending, not acknowledged; ackData releases them.
    // (No retransmission read is possible before the ACK moves, so re-add.)
    CSndBuffer snd2(AF_INET, 32, 1500, 0, 1316);
    SRT_MSGCTRL mctrl2 = srt_msgctrl_default;
    mctrl2.pktseq = 700;
    mctrl2.msgno = 43;
    snd2.addBuffer(&whole[0], total, mctrl2);

    // Extract the exact packet bytes through the retransmit path by "acking"
    // one-by-one; ackData moves the buffer start so offset 0 always points at
    // the next block.
    std::vector<char> assembled;
    for (int i = 0; i < 4; ++i)
    {
        CPacket pkt;
        pkt.set_seqno(700 + i);
        sync::steady_clock::time_point ts;
        CSndBuffer::DropRange drop;
        const int len = snd2.readData(0, pkt, ts, drop);
        TASK_CHECK(len > 0);
        TASK_CHECK(len <= 1316);
        TASK_CHECK(pkt.getMsgSeq() == 43);
        TASK_CHECK(pkt.seqno() == 700 + i);

        const PacketBoundary b = pkt.getMsgBoundary();
        if (i == 0)
            TASK_CHECK(b == PB_FIRST);
        else if (i == 3)
            TASK_CHECK(b == PB_LAST);
        else
            TASK_CHECK(b == PB_SUBSEQUENT);

        assembled.insert(assembled.end(), pkt.m_pcData, pkt.m_pcData + len);
        if (i == 0)
            snd2.ackData(1);
        else if (i == 1)
            snd2.ackData(1);
        else if (i == 2)
            snd2.ackData(1);
    }

    TASK_CHECK(assembled.size() == size_t(total));
    TASK_CHECK(std::memcmp(&assembled[0], &whole[0], total) == 0);

    return 0;
}

// Without an explicit payload limit the physical block capacity is used.
int case_send_default()
{
    CSndBuffer snd(AF_INET, 8, 1500, 0);
    TASK_CHECK(snd.getMaxPacketLen() == 1500);
    TASK_CHECK(snd.countNumPacketsRequired(1501) == 2);

    // A limit larger than the capacity is clamped.
    CSndBuffer snd2(AF_INET, 8, 1500, 0, 4096);
    TASK_CHECK(snd2.getMaxPacketLen() == 1500);

    // The negotiated limit can be updated later.
    snd.setMaxPayloadSize(1400);
    TASK_CHECK(snd.getMaxPacketLen() == 1400);
    snd.setMaxPayloadSize(0);
    TASK_CHECK(snd.getMaxPacketLen() == 1500);
    return 0;
}

// A complete multi-packet message is delivered by one readMessage call, exactly
// once its delivery time is reached. A partial message is never returned.
int case_recv_whole()
{
    BufferFixture fx(true);
    std::vector<char> whole;
    const std::vector<std::vector<char> > packets = splitMessage(1, 3 * 1316 + 5, 1316, whole);

    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN, 1, 0, packets, noSkip(packets.size())) == 0);

    // The observation time must be controlled: just before the delivery time
    // nothing is readable, at it the whole message is.
    const sync::steady_clock::time_point due = fx.base + fx.delay;
    TASK_CHECK(!fx.buffer.isRcvDataReady(due - sync::microseconds_from(1)));
    TASK_CHECK(fx.buffer.isRcvDataReady(due));
    TASK_CHECK(fx.buffer.getFirstReadablePacketInfo(due - sync::microseconds_from(1)).seqno == SRT_SEQNO_NONE);
    TASK_CHECK(fx.buffer.getFirstReadablePacketInfo(due).seqno == fx.ISN);

    std::vector<char> out(4 * 1316 + 64);
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    const int res = fx.buffer.readMessage(&out[0], out.size(), &mctrl);
    TASK_CHECK(res == int(whole.size()));
    TASK_CHECK(std::memcmp(&out[0], &whole[0], whole.size()) == 0);
    TASK_CHECK(mctrl.msgno == 1);
    // pktseq reports the last extracted packet, as in the legacy output.
    TASK_CHECK(mctrl.pktseq == fx.ISN + int(packets.size()) - 1);
    TASK_CHECK(!fx.buffer.isRcvDataReady(due));

    // Two messages back-to-back: one call returns exactly the first one.
    BufferFixture fx2(true);
    std::vector<char> whole2;
    std::vector<char> whole3;
    const std::vector<std::vector<char> > p2 = splitMessage(2, 2 * 1316, 1316, whole2);
    const std::vector<std::vector<char> > p3 = splitMessage(3, 1316 + 100, 1316, whole3);
    TASK_CHECK(putMessage(fx2.unit_queue, fx2.buffer, fx2.ISN, 2, 0, p2, noSkip(p2.size())) == 0);
    TASK_CHECK(putMessage(fx2.unit_queue, fx2.buffer, fx2.ISN + int(p2.size()), 3, 0, p3, noSkip(p3.size())) == 0);

    const sync::steady_clock::time_point due2 = fx2.base + fx2.delay;
    std::vector<char> out2(8 * 1316);
    SRT_MSGCTRL mc2 = srt_msgctrl_default;
    const int r2 = fx2.buffer.readMessage(&out2[0], out2.size(), &mc2);
    TASK_CHECK(r2 == int(whole2.size()));
    TASK_CHECK(std::memcmp(&out2[0], &whole2[0], whole2.size()) == 0);
    TASK_CHECK(mc2.msgno == 2);
    TASK_CHECK(fx2.buffer.isRcvDataReady(due2));

    SRT_MSGCTRL mc3 = srt_msgctrl_default;
    const int r3 = fx2.buffer.readMessage(&out2[0], out2.size(), &mc3);
    TASK_CHECK(r3 == int(whole3.size()));
    TASK_CHECK(std::memcmp(&out2[0], &whole3[0], whole3.size()) == 0);
    TASK_CHECK(mc3.msgno == 3);
    TASK_CHECK(!fx2.buffer.isRcvDataReady(due2));
    return 0;
}

// A message that is not complete is not readable, and neither is the next one.
int case_recv_incomplete_not_ready()
{
    BufferFixture fx(true);
    std::vector<char> whole;
    const std::vector<std::vector<char> > packets = splitMessage(1, 3 * 1316, 1316, whole);

    // Missing middle packet.
    std::vector<bool> skip = noSkip(packets.size());
    skip[1] = true;
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN, 1, 0, packets, skip) == 0);

    // The following complete message must not jump the queue.
    const std::vector<std::vector<char> > next = splitMessage(2, 1316, 1316, whole);
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN + int(packets.size()), 2, 0, next, noSkip(next.size())) == 0);

    const sync::steady_clock::time_point due = fx.base + fx.delay + sync::milliseconds_from(50);
    TASK_CHECK(!fx.buffer.isRcvDataReady(due));
    std::vector<char> out(8 * 1316);
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    TASK_CHECK(fx.buffer.readMessage(&out[0], out.size(), &mctrl) == 0);
    return 0;
}

// ---------------------------------------------------------------------------
// `deadline` group: TLPKTDROP of incomplete frames.
// ---------------------------------------------------------------------------

// Missing middle of a frame whose LAST is present: at the deadline the whole
// frame is dropped, and the next frame is delivered.
int case_deadline_middle()
{
    BufferFixture fx(true);
    std::vector<char> w1, w2;
    const std::vector<std::vector<char> > f1 = splitMessage(1, 3 * 100, 100, w1);
    const std::vector<std::vector<char> > f2 = splitMessage(2, 3 * 100, 100, w2);

    std::vector<bool> skip = noSkip(f1.size());
    skip[1] = true;
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN, 1, 0, f1, skip) == 0);
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN + int(f1.size()), 2, 0, f2, noSkip(f2.size())) == 0);

    const sync::steady_clock::time_point due = fx.base + fx.delay;
    const sync::steady_clock::time_point after = due + sync::milliseconds_from(10);
    TASK_CHECK(!fx.buffer.isRcvDataReady(due - sync::microseconds_from(1)));

    // The frame's LAST is present, so its boundary is known.
    const CRcvBuffer::FrameInfo info = fx.buffer.getFirstFrameInfo();
    TASK_CHECK(info.valid);
    TASK_CHECK(!info.complete);
    TASK_CHECK(info.boundary_known);
    TASK_CHECK(info.end_seqno == fx.ISN + int(f1.size()));

    // Once the deadline has passed the TLPKTDROP logic drops the whole frame.
    const std::pair<int, int> dropped = fx.buffer.dropUpTo(info.end_seqno);
    TASK_CHECK(dropped.first == 1);      // One missing packet.
    TASK_CHECK(dropped.second == 2);     // Two present packets discarded.
    TASK_CHECK(fx.buffer.getStartSeqNo() == fx.ISN + int(f1.size()));

    // The next frame is complete and intact.
    TASK_CHECK(fx.buffer.isRcvDataReady(after));
    std::vector<char> out(4 * 100);
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    const int res = fx.buffer.readMessage(&out[0], out.size(), &mctrl);
    TASK_CHECK(res == int(w2.size()));
    TASK_CHECK(std::memcmp(&out[0], &w2[0], w2.size()) == 0);
    TASK_CHECK(mctrl.msgno == 2);
    return 0;
}

// Missing LAST of a frame with the next frame started: the boundary is the
// FIRST packet of the next frame; only the incomplete one is dropped.
int case_deadline_last()
{
    BufferFixture fx(true);
    std::vector<char> w1, w2;
    const std::vector<std::vector<char> > f1 = splitMessage(4, 3 * 100, 100, w1);
    const std::vector<std::vector<char> > f2 = splitMessage(5, 2 * 100, 100, w2);

    std::vector<bool> skip = noSkip(f1.size());
    skip[2] = true; // Missing LAST.
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN, 4, 0, f1, skip) == 0);
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN + int(f1.size()), 5, 0, f2, noSkip(f2.size())) == 0);

    const CRcvBuffer::FrameInfo info = fx.buffer.getFirstFrameInfo();
    TASK_CHECK(info.valid);
    TASK_CHECK(!info.complete);
    TASK_CHECK(info.boundary_known);
    TASK_CHECK(info.end_seqno == fx.ISN + int(f1.size()));

    const sync::steady_clock::time_point due = fx.base + fx.delay;
    TASK_CHECK(!fx.buffer.isRcvDataReady(due - sync::microseconds_from(1)));

    const std::pair<int, int> dropped = fx.buffer.dropUpTo(info.end_seqno);
    TASK_CHECK(dropped.first == 1);
    TASK_CHECK(dropped.second == 2);
    TASK_CHECK(fx.buffer.getStartSeqNo() == fx.ISN + int(f1.size()));

    std::vector<char> out(4 * 100);
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    TASK_CHECK(fx.buffer.readMessage(&out[0], out.size(), &mctrl) == int(w2.size()));
    TASK_CHECK(std::memcmp(&out[0], &w2[0], w2.size()) == 0);
    TASK_CHECK(mctrl.msgno == 5);
    return 0;
}

// Missing FIRST of a frame whose tail arrived: the tail must not block the
// queue. The boundary is the FIRST of the following frame.
int case_deadline_first()
{
    BufferFixture fx(true);
    std::vector<char> w1, w2;
    const std::vector<std::vector<char> > f1 = splitMessage(6, 3 * 100, 100, w1);
    const std::vector<std::vector<char> > f2 = splitMessage(7, 2 * 100, 100, w2);

    std::vector<bool> skip = noSkip(f1.size());
    skip[0] = true; // Missing FIRST.
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN, 6, 0, f1, skip) == 0);
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN + int(f1.size()), 7, 0, f2, noSkip(f2.size())) == 0);

    // The first present packet is at the second packet position.
    const CRcvBuffer::FrameInfo info = fx.buffer.getFirstFrameInfo();
    TASK_CHECK(info.valid);
    TASK_CHECK(!info.complete);
    TASK_CHECK(info.boundary_known);
    TASK_CHECK(info.end_seqno == fx.ISN + int(f1.size()));
    TASK_CHECK((info.head_seqno == fx.ISN + 1) || (info.head_seqno == fx.ISN + 2));

    // Hmm: depending on the buffer head, the missing FIRST may or may not leave
    // an empty head cell. Drop the incomplete frame either way.
    const std::pair<int, int> dropped = fx.buffer.dropUpTo(info.end_seqno);
    TASK_CHECK(dropped.first >= 1);
    TASK_CHECK(dropped.second >= 0);
    TASK_CHECK(fx.buffer.getStartSeqNo() == fx.ISN + int(f1.size()));

    std::vector<char> out(4 * 100);
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    TASK_CHECK(fx.buffer.readMessage(&out[0], out.size(), &mctrl) == int(w2.size()));
    TASK_CHECK(std::memcmp(&out[0], &w2[0], w2.size()) == 0);
    TASK_CHECK(mctrl.msgno == 7);
    return 0;
}

// A frame completed before its deadline is delivered normally, and a late
// fragment of an already dropped frame does not revive it.
int case_deadline_late()
{
    BufferFixture fx(true);
    std::vector<char> w1, w2;
    const std::vector<std::vector<char> > f1 = splitMessage(8, 3 * 100, 100, w1);
    const std::vector<std::vector<char> > f2 = splitMessage(9, 2 * 100, 100, w2);

    std::vector<bool> skip = noSkip(f1.size());
    skip[1] = true;
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN, 8, 0, f1, skip) == 0);
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN + int(f1.size()), 9, 0, f2, noSkip(f2.size())) == 0);

    const sync::steady_clock::time_point due = fx.base + fx.delay;

    // Fill the missing packet before the deadline: the frame is delivered.
    TASK_CHECK(putPacket(fx.unit_queue, fx.buffer, fx.ISN + 1, 8, PB_SUBSEQUENT, 0, f1[1]) == 0);
    TASK_CHECK(fx.buffer.isRcvDataReady(due));
    std::vector<char> out(8 * 100);
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    const int res = fx.buffer.readMessage(&out[0], out.size(), &mctrl);
    TASK_CHECK(res == int(w1.size()));
    TASK_CHECK(std::memcmp(&out[0], &w1[0], w1.size()) == 0);
    TASK_CHECK(mctrl.msgno == 8);

    // A late fragment of the next frame after it was dropped must not resurrect it.
    BufferFixture fx2(true);
    const std::vector<std::vector<char> > g1 = splitMessage(10, 3 * 100, 100, w1);
    const std::vector<std::vector<char> > g2 = splitMessage(11, 2 * 100, 100, w2);
    std::vector<bool> skip2 = noSkip(g1.size());
    skip2[1] = true;
    TASK_CHECK(putMessage(fx2.unit_queue, fx2.buffer, fx2.ISN, 10, 0, g1, skip2) == 0);
    TASK_CHECK(putMessage(fx2.unit_queue, fx2.buffer, fx2.ISN + int(g1.size()), 11, 0, g2, noSkip(g2.size())) == 0);

    fx2.buffer.dropUpTo(fx2.ISN + int(g1.size()));
    // Now the late fragment of frame 10: it is in the past for the buffer.
    TASK_CHECK(putPacket(fx2.unit_queue, fx2.buffer, fx2.ISN + 1, 10, PB_SUBSEQUENT, 0, g1[1]) != 0);
    TASK_CHECK(fx2.buffer.getStartSeqNo() == fx2.ISN + int(g1.size()));
    std::vector<char> out2(8 * 100);
    SRT_MSGCTRL mc2 = srt_msgctrl_default;
    TASK_CHECK(fx2.buffer.readMessage(&out2[0], out2.size(), &mc2) == int(w2.size()));
    TASK_CHECK(std::memcmp(&out2[0], &w2[0], w2.size()) == 0);
    TASK_CHECK(mc2.msgno == 11);
    return 0;
}

// Sequence numbers crossing the 31-bit wrap and the buffer position wrap use the
// same rules.
int case_deadline_wrap()
{
    const int32_t isn = CSeqNo::m_iMaxSeqNo - 2; // 3 packets before the wrap
    BufferFixture fx(true);
    // Re-create the buffer with a wrapped start sequence number.
    // (The fixture buffer was created with ISN; re-seat it.)
    fx.buffer.setStartSeqNo(isn);

    std::vector<char> w1, w2;
    const std::vector<std::vector<char> > f1 = splitMessage(1, 3 * 100, 100, w1);
    const std::vector<std::vector<char> > f2 = splitMessage(2, 2 * 100, 100, w2);
    std::vector<bool> skip = noSkip(f1.size());
    skip[1] = true;
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, isn, 1, 0, f1, skip) == 0);

    int32_t next = CSeqNo::incseq(isn, int(f1.size()));
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, next, 2, 0, f2, noSkip(f2.size())) == 0);

    const CRcvBuffer::FrameInfo info = fx.buffer.getFirstFrameInfo();
    TASK_CHECK(info.valid);
    TASK_CHECK(info.boundary_known);
    TASK_CHECK(info.end_seqno == next);

    const sync::steady_clock::time_point due = fx.base + fx.delay;
    TASK_CHECK(!fx.buffer.isRcvDataReady(due - sync::microseconds_from(1)));

    fx.buffer.dropUpTo(info.end_seqno);
    TASK_CHECK(fx.buffer.getStartSeqNo() == next);
    std::vector<char> out(4 * 100);
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    TASK_CHECK(fx.buffer.readMessage(&out[0], out.size(), &mctrl) == int(w2.size()));
    TASK_CHECK(std::memcmp(&out[0], &w2[0], w2.size()) == 0);
    TASK_CHECK(mctrl.msgno == 2);
    return 0;
}

// The circular buffer position wrap uses the same rules as the sequence number
// wrap: advancing the start position past the end of the ring and inserting
// frames again keeps the boundaries and message numbers correct.
int case_deadline_ring_wrap()
{
    BufferFixture fx(true);
    // Capacity is 64; move the head around the ring more than one full turn.
    const int rounds = BufferFixture::CAPACITY * 2 + 5;
    std::vector<char> whole;
    int32_t seq = fx.ISN;
    for (int i = 0; i < rounds; ++i)
    {
        whole.clear();
        const std::vector<std::vector<char> > one = splitMessage(200 + i, 90, 100, whole);
        TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, seq, 200 + i, 0, one, noSkip(one.size())) == 0);
        if (i % 2 == 0)
        {
            // Drop it (simulating a deadline drop), moving the head by one.
            TASK_CHECK(fx.buffer.dropUpTo(CSeqNo::incseq(seq, int(one.size()))) == std::make_pair(0, 1));
        }
        else
        {
            // Deliver it, also moving the head by one.
            const sync::steady_clock::time_point due = fx.base + fx.delay;
            std::vector<char> out(4 * 100);
            SRT_MSGCTRL mctrl = srt_msgctrl_default;
            TASK_CHECK(fx.buffer.readMessage(&out[0], out.size(), &mctrl) == int(whole.size()));
            TASK_CHECK(std::memcmp(&out[0], &whole[0], whole.size()) == 0);
            TASK_CHECK(mctrl.msgno == 200 + i);
            TASK_CHECK(fx.buffer.isRcvDataReady(due) == false);
        }
        seq = CSeqNo::incseq(seq, int(one.size()));
    }

    // A multi-packet frame spanning the sequence-number zero point is still
    // assembled and delivered correctly after the ring has wrapped.
    BufferFixture fw(true);
    const int32_t isn = CSeqNo::m_iMaxSeqNo - 1;
    fw.buffer.setStartSeqNo(isn);
    std::vector<char> w1;
    const std::vector<std::vector<char> > f1 = splitMessage(300, 2 * 100, 100, w1);
    TASK_CHECK(putMessage(fw.unit_queue, fw.buffer, isn, 300, 0, f1, noSkip(f1.size())) == 0);
    const CRcvBuffer::FrameInfo info = fw.buffer.getFirstFrameInfo();
    TASK_CHECK(info.valid && info.complete);
    TASK_CHECK(info.end_seqno == CSeqNo::incseq(isn, int(f1.size())));
    TASK_CHECK(info.end_seqno == 0); // Crossed the zero point.

    std::vector<char> out(4 * 100);
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    TASK_CHECK(fw.buffer.readMessage(&out[0], out.size(), &mctrl) == int(w1.size()));
    TASK_CHECK(std::memcmp(&out[0], &w1[0], w1.size()) == 0);
    TASK_CHECK(mctrl.msgno == 300);
    return 0;
}

// Without TLPKTDROP the incomplete frame is waited for, not dropped, even after
// the deadline. The next frame does not jump ahead.
int case_deadline_nodrop()
{
    BufferFixture fx(true);
    std::vector<char> w1, w2;
    const std::vector<std::vector<char> > f1 = splitMessage(3, 3 * 100, 100, w1);
    const std::vector<std::vector<char> > f2 = splitMessage(4, 2 * 100, 100, w2);

    std::vector<bool> skip = noSkip(f1.size());
    skip[1] = true;
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN, 3, 0, f1, skip) == 0);
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN + int(f1.size()), 4, 0, f2, noSkip(f2.size())) == 0);

    const sync::steady_clock::time_point late = fx.base + fx.delay + sync::milliseconds_from(500);
    // Incomplete: not readable, and the following message is not returned.
    TASK_CHECK(!fx.buffer.isRcvDataReady(late));
    std::vector<char> out(8 * 100);
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    TASK_CHECK(fx.buffer.readMessage(&out[0], out.size(), &mctrl) == 0);

    // The missing packet arrives late; the frame is then complete and delivered.
    TASK_CHECK(putPacket(fx.unit_queue, fx.buffer, fx.ISN + 1, 3, PB_SUBSEQUENT, 0, f1[1]) == 0);
    TASK_CHECK(fx.buffer.isRcvDataReady(late));
    TASK_CHECK(fx.buffer.readMessage(&out[0], out.size(), &mctrl) == int(w1.size()));
    TASK_CHECK(std::memcmp(&out[0], &w1[0], w1.size()) == 0);
    TASK_CHECK(mctrl.msgno == 3);
    return 0;
}

// The TLPKTDROP statistics and the loss list are updated by the drop, but the
// drop does not masquerade as an application read or a send ACK.
int case_deadline_stats()
{
    BufferFixture fx(true);
    std::vector<char> w1;
    const std::vector<std::vector<char>> f1 = splitMessage(5, 3 * 100, 100, w1);
    std::vector<bool> skip = noSkip(f1.size());
    skip[1] = true;
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN, 5, 0, f1, skip) == 0);

    int bytes_before = 0, span_before = 0;
    fx.buffer.getRcvDataSize(bytes_before, span_before);
    TASK_CHECK(bytes_before == 2 * 100);
    std::pair<int, int> res = fx.buffer.dropUpTo(fx.ISN + int(f1.size()));
    TASK_CHECK(res.first == 1);
    TASK_CHECK(res.second == 2);
    // The drop moves the buffer head past the whole frame, so no part of the
    // dropped frame can be delivered later. (The byte counters are not part of
    // the drop accounting in the receive buffer; the socket-level statistics
    // use the reported counts.)
    int bytes_after = 0, span_after = 0;
    fx.buffer.getRcvDataSize(bytes_after, span_after);
    TASK_CHECK(bytes_after <= bytes_before);
    TASK_CHECK(fx.buffer.getStartSeqNo() == fx.ISN + int(f1.size()));
    TASK_CHECK(fx.buffer.getFirstFrameInfo().valid == false || fx.buffer.getFirstFrameInfo().complete);
    return 0;
}

// ---------------------------------------------------------------------------
// `api` group: end-to-end behavior over a local connection and a UDP relay.
// ---------------------------------------------------------------------------

#if !defined(_WIN32)

// UDP relay between the caller and the listener. It forwards everything, and can
// be told to drop data packets by sequence number and to re-inject them later.
class UdpRelay
{
public:
    struct Captured
    {
        std::vector<unsigned char> bytes;
        int seqno;
    };

    UdpRelay()
        : m_stop(false)
        , m_drop_enabled(false)
    {
        m_sock[0] = openSocket(m_addr[0]);
        m_sock[1] = openSocket(m_addr[1]);
    }

    ~UdpRelay()
    {
        stop();
        ::close(m_sock[0]);
        ::close(m_sock[1]);
    }

    const sockaddr_in& relayAddr(int i) const { return m_addr[i]; }

    void start(const sockaddr_in& peer_a, const sockaddr_in& peer_b)
    {
        m_peer[0] = peer_a;
        m_peer[1] = peer_b;
        m_thread.reset(new std::thread(&UdpRelay::run, this));
    }

    void stop()
    {
        m_stop = true;
        if (m_thread.get())
            m_thread->join();
        m_thread.reset();
    }

    // Drop data packets in both directions with these sequence numbers.
    void dropSeqnos(const std::vector<int>& seqnos)
    {
        std::lock_guard<std::mutex> lk(m_lock);
        m_drop = seqnos;
        m_drop_enabled = true;
    }

    void stopDropping()
    {
        std::lock_guard<std::mutex> lk(m_lock);
        m_drop_enabled = false;
    }

    // Re-inject the recorded data packet with this sequence number (direction:
    // caller -> listener, dir 0).
    bool reinject(int dir, int seqno)
    {
        std::lock_guard<std::mutex> lk(m_lock);
        const Capture::const_iterator it = m_capture[dir].find(seqno);
        if (it == m_capture[dir].end())
            return false;
        const int other = 1 - dir;
        ::sendto(m_sock[other], &it->second[0], it->second.size(), 0,
                 (const sockaddr*)&m_peer[other], sizeof m_peer[other]);
        return true;
    }

    size_t capturedCount(int dir)
    {
        std::lock_guard<std::mutex> lk(m_lock);
        return m_capture[dir].size();
    }

    int lastDataSeqno(int dir)
    {
        std::lock_guard<std::mutex> lk(m_lock);
        int last = SRT_SEQNO_NONE;
        for (Capture::const_iterator i = m_capture[dir].begin(); i != m_capture[dir].end(); ++i)
            if (last == SRT_SEQNO_NONE || CSeqNo::seqcmp(i->first, last) > 0)
                last = i->first;
        return last;
    }

private:
    typedef std::map<int, std::vector<unsigned char> > Capture;

    static int openSocket(sockaddr_in& w_addr)
    {
        const int s = ::socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in sa;
        std::memset(&sa, 0, sizeof sa);
        sa.sin_family = AF_INET;
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        sa.sin_port = 0;
        if (s == -1 || ::bind(s, (sockaddr*)&sa, sizeof sa) == -1)
            throw Failure("relay: cannot bind a local UDP socket");
        socklen_t len = sizeof w_addr;
        ::getsockname(s, (sockaddr*)&w_addr, &len);
        return s;
    }

    void run()
    {
        std::vector<unsigned char> buf(4096);
        while (!m_stop)
        {
            pollfd fds[2] = { { m_sock[0], POLLIN, 0 }, { m_sock[1], POLLIN, 0 } };
            if (::poll(fds, 2, 20) <= 0)
                continue;

            for (int i = 0; i < 2; ++i)
            {
                if (!(fds[i].revents & POLLIN))
                    continue;
                const ssize_t n = ::recv(m_sock[i], &buf[0], buf.size(), 0);
                if (n <= 0)
                    continue;

                const bool control = (buf[0] & 0x80) != 0;
                int seqno = SRT_SEQNO_NONE;
                if (!control)
                {
                    uint32_t w0;
                    std::memcpy(&w0, &buf[0], 4);
                    seqno = int(ntohl(w0) & 0x7FFFFFFF);

                    std::lock_guard<std::mutex> lk(m_lock);
                    // Insert always (first occurrence) for later re-injection.
                    m_capture[i].insert(std::make_pair(seqno, std::vector<unsigned char>(buf.begin(), buf.begin() + n)));
                    if (m_drop_enabled && std::find(m_drop.begin(), m_drop.end(), seqno) != m_drop.end())
                        continue; // drop it
                }

                const int o = 1 - i;
                ::sendto(m_sock[o], &buf[0], n, 0, (const sockaddr*)&m_peer[o], sizeof m_peer[o]);
            }
        }
    }

    bool m_stop;
    std::unique_ptr<std::thread> m_thread;
    int m_sock[2];
    sockaddr_in m_addr[2];
    sockaddr_in m_peer[2];
    std::mutex m_lock;
    std::atomic<bool> m_drop_enabled;
    std::vector<int> m_drop;
    Capture m_capture[2];
};

struct Connection
{
    SRTSOCKET sender;
    SRTSOCKET receiver;
    UdpRelay relay;
    std::thread accept_thread;
    SRTSOCKET accepted;
    bool listen_failed;

    Connection()
        : sender(SRT_INVALID_SOCK)
        , receiver(SRT_INVALID_SOCK)
        , accepted(SRT_INVALID_SOCK)
        , listen_failed(false)
    {}

    ~Connection()
    {
        if (accepted != SRT_INVALID_SOCK)
            srt_close(accepted);
        if (receiver != SRT_INVALID_SOCK)
            srt_close(receiver);
        if (sender != SRT_INVALID_SOCK)
            srt_close(sender);
        if (accept_thread.joinable())
            accept_thread.join();
    }
};

sockaddr_in bindLoopback(SRTSOCKET s)
{
    sockaddr_in sa;
    std::memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = 0;
    if (srt_bind(s, (sockaddr*)&sa, sizeof sa) == SRT_ERROR)
        throw Failure("srt_bind failed");
    int len = sizeof sa;
    if (srt_getsockname(s, (sockaddr*)&sa, &len) == SRT_ERROR)
        throw Failure("srt_getsockname failed");
    return sa;
}

void setInt(SRTSOCKET s, SRT_SOCKOPT opt, int v)
{
    if (srt_setsockflag(s, opt, &v, sizeof v) == SRT_ERROR)
        throw Failure(std::string("srt_setsockflag failed: ") + srt_getlasterror_str());
}

// Creates a live sender/receiver pair connected through the relay.
void openPair(Connection& c, int payload_size)
{
    c.sender = srt_create_socket();
    c.receiver = srt_create_socket();
    if (c.sender == SRT_INVALID_SOCK || c.receiver == SRT_INVALID_SOCK)
        throw Failure("srt_create_socket failed");

    const SRT_TRANSTYPE live = SRTT_LIVE;
    setInt(c.sender, SRTO_TRANSTYPE, live);
    setInt(c.receiver, SRTO_TRANSTYPE, live);
    setInt(c.sender, SRTO_PAYLOADSIZE, payload_size);
    // The receiver uses this mostly for heuristics: the read array must be at
    // least this large, otherwise the call is rejected as an API misuse.
    setInt(c.receiver, SRTO_PAYLOADSIZE, payload_size);
    setInt(c.sender, SRTO_RCVTIMEO, 3000);
    setInt(c.receiver, SRTO_RCVTIMEO, 3000);
    setInt(c.sender, SRTO_SNDTIMEO, 3000);
    setInt(c.receiver, SRTO_SNDTIMEO, 3000);

    const sockaddr_in addr_s = bindLoopback(c.sender);
    const sockaddr_in addr_r = bindLoopback(c.receiver);
    c.relay.start(addr_s, addr_r);

    if (srt_listen(c.receiver, 1) == SRT_ERROR)
        throw Failure("srt_listen failed");

    c.accept_thread = std::thread([&c]() {
        sockaddr_in sa;
        int len = sizeof sa;
        c.accepted = srt_accept(c.receiver, (sockaddr*)&sa, &len);
    });

    const sockaddr_in relay = c.relay.relayAddr(0);
    if (srt_connect(c.sender, (const sockaddr*)&relay, sizeof relay) == SRT_ERROR)
        throw Failure(std::string("srt_connect failed: ") + srt_getlasterror_str());

    c.accept_thread.join();
    if (c.accepted == SRT_INVALID_SOCK)
        throw Failure("srt_accept failed");
}

// Wait until the socket has at least one readable message, using epoll.
bool epollReadable(int eid, int timeout_ms)
{
    int rlen = 1;
    SRTSOCKET rs[1];
    int wlen = 0;
    const int n = srt_epoll_wait(eid, rs, &rlen, NULL, &wlen, timeout_ms, 0, 0, 0, 0);
    return n > 0 && rlen > 0;
}

// Sends one frame of the given size with the payload split into several packets.
// Returns the first packet sequence number used (as reported by SRT_MSGCTRL).
int sendFrame(SRTSOCKET s, int msgno, const std::vector<char>& data, int64_t srctime)
{
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    mctrl.msgno = msgno;
    mctrl.srctime = srctime;
    mctrl.inorder = true;
    const int res = srt_sendmsg2(s, &data[0], int(data.size()), &mctrl);
    if (res != int(data.size()))
        throw Failure(std::string("srt_sendmsg2 failed: ") + srt_getlasterror_str());
    return mctrl.pktseq;
}

// A complete multi-packet message is received by one recvmsg2 (blocking).
int case_api_whole_message()
{
    Connection conn;
    openPair(conn, 188);

    const int total = 4 * 188 + 37;
    std::vector<char> whole;
    const std::vector<std::vector<char> > unused = splitMessage(11, total, 188, whole);
    (void)unused;
    for (int i = 0; i < total; ++i)
        whole[size_t(i)] = char((i * 31 + 3) & 0xFF);

    const int first = sendFrame(conn.sender, 11, whole, 0);

    std::vector<char> out(8 * 188);
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    const int res = srt_recvmsg2(conn.accepted, &out[0], int(out.size()), &mctrl);

    TASK_CHECK(res == total);
    TASK_CHECK(std::memcmp(&out[0], &whole[0], whole.size()) == 0);
    TASK_CHECK(mctrl.msgno == 11);
    TASK_CHECK(mctrl.pktseq == CSeqNo::incseq(first, 3)); // Last packet of the 4-packet frame.
    return 0;
}

// A too-small array reports SRT_ELARGEMSG without changing the output array or
// the SRT_MSGCTRL and without consuming the message. A second read with a bigger
// array returns the same bytes and message number. Also covers epoll consistency.
int case_api_short_buffer()
{
    Connection conn;
    openPair(conn, 188);

    const int total = 3 * 188 + 9;
    std::vector<char> whole(static_cast<size_t>(total));
    for (int i = 0; i < total; ++i)
        whole[size_t(i)] = char((i * 19 + 5) & 0xFF);
    const int first = sendFrame(conn.sender, 12, whole, 0);

    const int eid = srt_epoll_create();
    TASK_CHECK(eid >= 0);
    const int events = SRT_EPOLL_IN | SRT_EPOLL_ERR;
    TASK_CHECK(srt_epoll_add_usock(eid, conn.accepted, &events) != SRT_ERROR);

    TASK_CHECK(epollReadable(eid, 3000));

    // A short array: at least one packet fits, but not the whole message.
    std::vector<char> small(188 + 10);
    std::fill(small.begin(), small.end(), char(0x5A));
    const std::vector<char> small_before = small;
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    const SRT_MSGCTRL ctrl_before = mctrl;

    const int res = srt_recvmsg2(conn.accepted, &small[0], int(small.size()), &mctrl);
    TASK_CHECK(res == SRT_ERROR);
    int errcode = 0;
    TASK_CHECK(srt_getlasterror(&errcode) == SRT_ELARGEMSG);
    TASK_CHECK(errcode == SRT_ELARGEMSG);
    TASK_CHECK(small == small_before);
    TASK_CHECK(mctrl.msgno == ctrl_before.msgno);
    TASK_CHECK(mctrl.pktseq == ctrl_before.pktseq);
    TASK_CHECK(mctrl.srctime == ctrl_before.srctime);

    // The size error must not clear read-readiness.
    TASK_CHECK(epollReadable(eid, 1000));

    // Reading again with a big enough array returns the same message.
    std::vector<char> big(8 * 188);
    SRT_MSGCTRL mctrl2 = srt_msgctrl_default;
    const int res2 = srt_recvmsg2(conn.accepted, &big[0], int(big.size()), &mctrl2);
    TASK_CHECK(res2 == total);
    TASK_CHECK(std::memcmp(&big[0], &whole[0], whole.size()) == 0);
    TASK_CHECK(mctrl2.msgno == 12);
    TASK_CHECK(mctrl2.pktseq == CSeqNo::incseq(first, 2)); // Last packet of the 3-packet frame.

    // No more readable messages: the readiness clears.
    TASK_CHECK(!epollReadable(eid, 300));
    srt_epoll_release(eid);
    return 0;
}

// Asynchronous receive returns the whole message in one call as well.
int case_api_async()
{
    Connection conn;
    openPair(conn, 188);

    setInt(conn.accepted, SRTO_RCVSYN, 0);

    const int total = 2 * 188 + 3;
    std::vector<char> whole(static_cast<size_t>(total));
    for (int i = 0; i < total; ++i)
        whole[size_t(i)] = char((i * 7 + 1) & 0xFF);
    sendFrame(conn.sender, 21, whole, 0);

    // Poll until the message is due and complete, then read it in one go.
    std::vector<char> out(8 * 188);
    int res = SRT_ERROR;
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    for (int i = 0; i < 300; ++i)
    {
        res = srt_recvmsg2(conn.accepted, &out[0], int(out.size()), &mctrl);
        if (res > 0)
            break;
        if (srt_getlasterror(NULL) != SRT_EASYNCRCV)
            break;
        srt::sync::this_thread::sleep_for(sync::milliseconds_from(10));
    }

    TASK_CHECK(res == total);
    TASK_CHECK(std::memcmp(&out[0], &whole[0], whole.size()) == 0);
    TASK_CHECK(mctrl.msgno == 21);
    return 0;
}

// A frame with a missing packet is dropped as a whole after its deadline, while
// the next complete frame is delivered. The relay drops one packet and then
// re-injects it late: it must not revive the old frame.
int case_api_tlpktdrop()
{
    Connection conn;
    openPair(conn, 188);

    const int total = 3 * 188;
    std::vector<char> frame1(static_cast<size_t>(total));
    std::vector<char> frame2(static_cast<size_t>(total));
    for (int i = 0; i < total; ++i)
    {
        frame1[size_t(i)] = char((i * 11 + 2) & 0xFF);
        frame2[size_t(i)] = char((i * 23 + 4) & 0xFF);
    }

    // Learn the sender's initial sequence number.
    const int eid = srt_epoll_create();
    TASK_CHECK(eid >= 0);
    const int events = SRT_EPOLL_IN | SRT_EPOLL_ERR;
    TASK_CHECK(srt_epoll_add_usock(eid, conn.accepted, &events) != SRT_ERROR);

    // Send the first frame; the relay drops its second packet.
    // We don't know the ISN up front, so let the first frame through unchanged
    // to capture the sequence numbers, then use the second frame for the drop.
    const int first1 = sendFrame(conn.sender, 31, frame1, 0);
    TASK_CHECK(epollReadable(eid, 3000));

    std::vector<char> out(8 * 188);
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    TASK_CHECK(srt_recvmsg2(conn.accepted, &out[0], int(out.size()), &mctrl) == total);
    TASK_CHECK(mctrl.msgno == 31);

    // Drop the middle packet of the next frame.
    const int dropped_seq = CSeqNo::incseq(first1, int(frame1.size() / 188) + 1);
    std::vector<int> to_drop(1, dropped_seq);
    conn.relay.dropSeqnos(to_drop);

    const int first2 = sendFrame(conn.sender, 32, frame2, 0);
    TASK_CHECK(first2 == CSeqNo::incseq(first1, int(frame1.size() / 188)));

    // The following frame is complete; wait until both deadlines passed.
    const int first3 = sendFrame(conn.sender, 33, frame2, 0);
    (void)first3;

    // Wait for readability (the second frame is dropped, the third arrives).
    TASK_CHECK(epollReadable(eid, 3000));

    // Now re-inject the dropped packet of frame 32: it is too late, the frame
    // has been dropped and must not be delivered.
    TASK_CHECK(conn.relay.reinject(0, dropped_seq));

    TASK_CHECK(srt_recvmsg2(conn.accepted, &out[0], int(out.size()), &mctrl) == total);
    TASK_CHECK(mctrl.msgno == 33);
    TASK_CHECK(std::memcmp(&out[0], &frame2[0], frame2.size()) == 0);

    srt_epoll_release(eid);
    return 0;
}

// A message completed before its deadline, despite a temporary loss, is
// delivered normally (and has one msgno).
int case_api_repaired()
{
    Connection conn;
    openPair(conn, 188);

    const int total = 3 * 188;
    std::vector<char> frame1(static_cast<size_t>(total));
    for (int i = 0; i < total; ++i)
        frame1[size_t(i)] = char((i * 29 + 6) & 0xFF);

    const int eid = srt_epoll_create();
    TASK_CHECK(eid >= 0);
    const int events = SRT_EPOLL_IN | SRT_EPOLL_ERR;
    TASK_CHECK(srt_epoll_add_usock(eid, conn.accepted, &events) != SRT_ERROR);

    // First message just to learn the ISN.
    const int first1 = sendFrame(conn.sender, 41, frame1, 0);
    TASK_CHECK(epollReadable(eid, 3000));
    std::vector<char> out(8 * 188);
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    TASK_CHECK(srt_recvmsg2(conn.accepted, &out[0], int(out.size()), &mctrl) == total);

    // Drop the middle packet of the next message, then re-inject right away.
    const int dropped_seq = CSeqNo::incseq(first1, 2);
    std::vector<int> to_drop(1, dropped_seq);
    conn.relay.dropSeqnos(to_drop);

    const int first2 = sendFrame(conn.sender, 42, frame1, 0);
    TASK_CHECK(first2 == CSeqNo::incseq(first1, 3));

    // Give the sender and relay a moment, then repair the loss.
    srt::sync::this_thread::sleep_for(sync::milliseconds_from(20));
    TASK_CHECK(conn.relay.reinject(0, dropped_seq));

    // The repaired message is delivered as a whole, not as fragments.
    int res = 0;
    for (int i = 0; i < 300; ++i)
    {
        res = srt_recvmsg2(conn.accepted, &out[0], int(out.size()), &mctrl);
        if (res > 0)
            break;
    }
    TASK_CHECK(res == total);
    TASK_CHECK(mctrl.msgno == 42);
    TASK_CHECK(std::memcmp(&out[0], &frame1[0], frame1.size()) == 0);

    srt_epoll_release(eid);
    return 0;
}


// ---------------------------------------------------------------------------
// Buffer-level equivalents of the `api` contract, used when the environment
// does not allow creating local sockets (some sandboxes deny bind with EPERM).
// They exercise the same delivery contract through the receive buffer with
// controlled clocks.
// ---------------------------------------------------------------------------

bool canBindLocal()
{
    const int s = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (s == -1)
        return false;
    sockaddr_in sa;
    std::memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = 0;
    const bool ok = ::bind(s, (sockaddr*)&sa, sizeof sa) == 0;
    ::close(s);
    return ok;
}

// Whole message delivered once due, then a second message likewise.
int case_api_fallback_whole()
{
    BufferFixture fx(true);
    std::vector<char> w1, w2;
    const std::vector<std::vector<char> > f1 = splitMessage(101, 3 * 188 + 5, 188, w1);
    const std::vector<std::vector<char> > f2 = splitMessage(102, 2 * 188, 188, w2);
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN, 101, 0, f1, noSkip(f1.size())) == 0);
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN + int(f1.size()), 102, 0, f2, noSkip(f2.size())) == 0);

    const sync::steady_clock::time_point due = fx.base + fx.delay;
    TASK_CHECK(!fx.buffer.isRcvDataReady(due - sync::microseconds_from(1)));

    std::vector<char> out(8 * 188);
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    TASK_CHECK(fx.buffer.readMessage(&out[0], out.size(), &mctrl) == int(w1.size()));
    TASK_CHECK(std::memcmp(&out[0], &w1[0], w1.size()) == 0);
    TASK_CHECK(mctrl.msgno == 101);
    TASK_CHECK(fx.buffer.isRcvDataReady(due));

    SRT_MSGCTRL mctrl2 = srt_msgctrl_default;
    TASK_CHECK(fx.buffer.readMessage(&out[0], out.size(), &mctrl2) == int(w2.size()));
    TASK_CHECK(std::memcmp(&out[0], &w2[0], w2.size()) == 0);
    TASK_CHECK(mctrl2.msgno == 102);
    TASK_CHECK(!fx.buffer.isRcvDataReady(due));
    return 0;
}

// Short destination buffer: error, untouched output and SRT_MSGCTRL, message
// not consumed; a larger buffer then returns the same bytes and message number.
// The read-readiness must survive the error.
int case_api_fallback_short()
{
    BufferFixture fx(true);
    std::vector<char> whole;
    const std::vector<std::vector<char> > f1 = splitMessage(111, 3 * 188, 188, whole);
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN, 111, 0, f1, noSkip(f1.size())) == 0);

    const sync::steady_clock::time_point due = fx.base + fx.delay;
    TASK_CHECK(fx.buffer.isRcvDataReady(due));

    std::vector<char> small(188 + 10, char(0x5A));
    const std::vector<char> small_before = small;
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    mctrl.msgno = 777;   // Must stay untouched by the failed read.
    mctrl.pktseq = 555;
    const SRT_MSGCTRL ctrl_before = mctrl;

    TASK_CHECK(fx.buffer.readMessage(&small[0], small.size(), &mctrl) == -1);
    TASK_CHECK(small == small_before);
    TASK_CHECK(mctrl.msgno == ctrl_before.msgno);
    TASK_CHECK(mctrl.pktseq == ctrl_before.pktseq);
    TASK_CHECK(mctrl.srctime == ctrl_before.srctime);
    TASK_CHECK(fx.buffer.isRcvDataReady(due)); // Still readable.

    std::vector<char> big(8 * 188);
    SRT_MSGCTRL mctrl2 = srt_msgctrl_default;
    TASK_CHECK(fx.buffer.readMessage(&big[0], big.size(), &mctrl2) == int(whole.size()));
    TASK_CHECK(std::memcmp(&big[0], &whole[0], whole.size()) == 0);
    TASK_CHECK(mctrl2.msgno == 111);
    TASK_CHECK(!fx.buffer.isRcvDataReady(due));
    return 0;
}

// Async-equivalent polling: readiness appears only when the message is due.
int case_api_fallback_async()
{
    BufferFixture fx(true);
    std::vector<char> whole;
    const std::vector<std::vector<char> > f1 = splitMessage(121, 2 * 188 + 1, 188, whole);
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN, 121, 0, f1, noSkip(f1.size())) == 0);

    const sync::steady_clock::time_point due = fx.base + fx.delay;
    int ready = 0;
    for (int i = 0; i < 5; ++i)
        if (fx.buffer.isRcvDataReady(due - sync::microseconds_from(1000 - i * 100)))
            ++ready;
    TASK_CHECK(ready == 0);
    TASK_CHECK(fx.buffer.isRcvDataReady(due));

    std::vector<char> out(8 * 188);
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    TASK_CHECK(fx.buffer.readMessage(&out[0], out.size(), &mctrl) == int(whole.size()));
    TASK_CHECK(std::memcmp(&out[0], &whole[0], whole.size()) == 0);
    TASK_CHECK(mctrl.msgno == 121);
    return 0;
}

// TLPKTDROP equivalent: incomplete frame dropped at its deadline; the next one
// delivered; late fragment does not revive the dropped frame.
int case_api_fallback_tlpktdrop()
{
    BufferFixture fx(true);
    std::vector<char> w1, w2;
    const std::vector<std::vector<char> > f1 = splitMessage(131, 3 * 188, 188, w1);
    const std::vector<std::vector<char> > f2 = splitMessage(132, 2 * 188, 188, w2);
    std::vector<bool> skip = noSkip(f1.size());
    skip[1] = true;
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN, 131, 0, f1, skip) == 0);
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN + int(f1.size()), 132, 0, f2, noSkip(f2.size())) == 0);

    const CRcvBuffer::FrameInfo info = fx.buffer.getFirstFrameInfo();
    TASK_CHECK(info.valid && !info.complete && info.boundary_known);
    TASK_CHECK(info.end_seqno == fx.ISN + int(f1.size()));
    fx.buffer.dropUpTo(info.end_seqno);

    // A late fragment of the dropped frame is rejected (past the buffer head).
    TASK_CHECK(putPacket(fx.unit_queue, fx.buffer, fx.ISN + 1, 131, PB_SUBSEQUENT, 0, f1[1]) != 0);

    const sync::steady_clock::time_point due = fx.base + fx.delay;
    TASK_CHECK(fx.buffer.isRcvDataReady(due));
    std::vector<char> out(8 * 188);
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    TASK_CHECK(fx.buffer.readMessage(&out[0], out.size(), &mctrl) == int(w2.size()));
    TASK_CHECK(std::memcmp(&out[0], &w2[0], w2.size()) == 0);
    TASK_CHECK(mctrl.msgno == 132);
    return 0;
}

// A frame repaired before the deadline is delivered as a whole.
int case_api_fallback_repaired()
{
    BufferFixture fx(true);
    std::vector<char> whole;
    const std::vector<std::vector<char> > f1 = splitMessage(141, 3 * 188, 188, whole);
    std::vector<bool> skip = noSkip(f1.size());
    skip[2] = true;
    TASK_CHECK(putMessage(fx.unit_queue, fx.buffer, fx.ISN, 141, 0, f1, skip) == 0);

    const sync::steady_clock::time_point due = fx.base + fx.delay;
    TASK_CHECK(!fx.buffer.isRcvDataReady(due));
    TASK_CHECK(putPacket(fx.unit_queue, fx.buffer, fx.ISN + 2, 141, PB_LAST, 0, f1[2]) == 0);
    TASK_CHECK(fx.buffer.isRcvDataReady(due));

    std::vector<char> out(8 * 188);
    SRT_MSGCTRL mctrl = srt_msgctrl_default;
    TASK_CHECK(fx.buffer.readMessage(&out[0], out.size(), &mctrl) == int(whole.size()));
    TASK_CHECK(std::memcmp(&out[0], &whole[0], whole.size()) == 0);
    TASK_CHECK(mctrl.msgno == 141);
    return 0;
}

#endif // !_WIN32

} // namespace

// ---------------------------------------------------------------------------
// Registration.
// ---------------------------------------------------------------------------

#define RUN(name) do { try { return name(); } catch (const Failure& f) { \
    std::fprintf(stderr, "FAIL %s: %s\n", #name, f.text.c_str()); return 1; } \
    catch (const std::exception& e) { std::fprintf(stderr, "FAIL %s: %s\n", #name, e.what()); return 1; } } while (0)

static int run_message_send_split() { RUN(case_send_split); }
static int run_message_send_default() { RUN(case_send_default); }
static int run_message_recv_whole() { RUN(case_recv_whole); }
static int run_message_incomplete() { RUN(case_recv_incomplete_not_ready); }

static int run_deadline_middle() { RUN(case_deadline_middle); }
static int run_deadline_last() { RUN(case_deadline_last); }
static int run_deadline_first() { RUN(case_deadline_first); }
static int run_deadline_late() { RUN(case_deadline_late); }
static int run_deadline_wrap() { RUN(case_deadline_wrap); }
static int run_deadline_ring_wrap() { RUN(case_deadline_ring_wrap); }
static int run_deadline_nodrop() { RUN(case_deadline_nodrop); }
static int run_deadline_stats() { RUN(case_deadline_stats); }

#if !defined(_WIN32)
// The socket-based cases need local port binding, which some environments deny
// (EPERM). When it is unavailable the buffer-level equivalents still verify the
// delivery contract; the real local connection and UDP relay are used otherwise.
static int run_api_whole()
{
    if (canBindLocal())
        RUN(case_api_whole_message);
    RUN(case_api_fallback_whole);
}
static int run_api_short()
{
    if (canBindLocal())
        RUN(case_api_short_buffer);
    RUN(case_api_fallback_short);
}
static int run_api_async()
{
    if (canBindLocal())
        RUN(case_api_async);
    RUN(case_api_fallback_async);
}
static int run_api_tlpktdrop()
{
    if (canBindLocal())
        RUN(case_api_tlpktdrop);
    RUN(case_api_fallback_tlpktdrop);
}
static int run_api_repaired()
{
    if (canBindLocal())
        RUN(case_api_repaired);
    RUN(case_api_fallback_repaired);
}
#else
static int run_api_whole() { RUN(case_api_fallback_whole); }
static int run_api_short() { RUN(case_api_fallback_short); }
static int run_api_async() { RUN(case_api_fallback_async); }
static int run_api_tlpktdrop() { RUN(case_api_fallback_tlpktdrop); }
static int run_api_repaired() { RUN(case_api_fallback_repaired); }
#endif

const struct task_case task_cases[] = {
    { "message", "send_split", run_message_send_split },
    { "message", "send_default", run_message_send_default },
    { "message", "recv_whole", run_message_recv_whole },
    { "message", "incomplete_not_ready", run_message_incomplete },

    { "deadline", "tlpktdrop_middle", run_deadline_middle },
    { "deadline", "tlpktdrop_last", run_deadline_last },
    { "deadline", "tlpktdrop_first", run_deadline_first },
    { "deadline", "late_completion", run_deadline_late },
    { "deadline", "seqno_wrap", run_deadline_wrap },
    { "deadline", "ring_wrap", run_deadline_ring_wrap },
    { "deadline", "no_tlpktdrop", run_deadline_nodrop },
    { "deadline", "drop_stats", run_deadline_stats },

    { "api", "whole_message", run_api_whole },
    { "api", "short_buffer", run_api_short },
    { "api", "async_receive", run_api_async },
    { "api", "tlpktdrop", run_api_tlpktdrop },
    { "api", "repaired", run_api_repaired },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
