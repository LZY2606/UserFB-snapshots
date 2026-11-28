// Copyright (C) 2011 Werner Dittmann
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.
//
// Authors: Werner Dittmann <Werner.Dittmann@t-online.de>
//

package rtp

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"net"
	"testing"
	"time"

	"github.com/wernerd/GoRTP/src/net/rtp/v2/task_support/taskcheck"
)

// memDelivery records one WriteDataTo call observed by the in-memory transport.
type memDelivery struct {
	port int
	ip   net.IP
	ssrc uint32
	seq  uint16
	ts   uint32
	data []byte
}

// memoryTransport replays RTP into memory: no socket, no goroutine. Per-data-port
// switches simulate failures and short writes so the pacing retry logic can be
// exercised against a real TransportWrite implementation.
type memoryTransport struct {
	deliveries []memDelivery
	order      []string
	failPorts  map[int]bool
	shortPorts map[int]bool
	failSeqs   map[uint16]bool
}

func newMemoryTransport() *memoryTransport {
	return &memoryTransport{
		failPorts:  make(map[int]bool),
		shortPorts: make(map[int]bool),
		failSeqs:   make(map[uint16]bool),
	}
}

func (m *memoryTransport) WriteDataTo(rp *DataPacket, addr *Address) (int, error) {
	m.order = append(m.order, fmt.Sprintf("%d:%d", addr.DataPort, rp.Sequence()))
	if m.failPorts[addr.DataPort] || m.failSeqs[rp.Sequence()] {
		return 0, errors.New("simulated unavailable destination")
	}
	wire := append([]byte(nil), rp.Buffer()[:rp.InUse()]...)
	m.deliveries = append(m.deliveries, memDelivery{
		port: addr.DataPort,
		ip:   append(net.IP(nil), addr.IPAddr...),
		ssrc: rp.Ssrc(),
		seq:  rp.Sequence(),
		ts:   rp.Timestamp(),
		data: wire,
	})
	if m.shortPorts[addr.DataPort] {
		return 1, nil
	}
	return rp.InUse(), nil
}

func (m *memoryTransport) WriteCtrlTo(rp *CtrlPacket, addr *Address) (int, error) {
	return rp.InUse(), nil
}
func (m *memoryTransport) SetToLower(TransportWrite)   {}
func (m *memoryTransport) CloseWrite()                 {}
func (m *memoryTransport) ListenOnTransports() error   { return nil }
func (m *memoryTransport) OnRecvData(*DataPacket) bool { return true }
func (m *memoryTransport) OnRecvCtrl(*CtrlPacket) bool { return true }
func (m *memoryTransport) SetCallUpper(TransportRecv)  {}
func (m *memoryTransport) CloseRecv()                  {}
func (m *memoryTransport) SetEndChannel(TransportEnd)  {}

// pacedEnv bundles a session, its memory transport and the two output streams.
type pacedEnv struct {
	rs      *Session
	tp      *memoryTransport
	a, b    uint32
	ssrcA   uint32
	ssrcB   uint32
	t0      time.Time
	remotes map[int]uint32 // data port -> remote index
}

func newPacedEnv(t *testing.T) *pacedEnv {
	t.Helper()
	tp := newMemoryTransport()
	rs := NewSession(tp, tp)

	own := &Address{IPAddr: net.IPv4(127, 0, 0, 1), DataPort: 9000, CtrlPort: 9001}
	a, errA := rs.NewSsrcStreamOut(own, 0x000000A0, 1000)
	if errA != "" {
		t.Fatalf("audio stream: %s", errA)
	}
	b, errB := rs.NewSsrcStreamOut(own, 0x000000B0, 2000)
	if errB != "" {
		t.Fatalf("video stream: %s", errB)
	}
	rs.SsrcStreamOutForIndex(a).SetPayloadType(0)  // PCMU, 8000 Hz
	rs.SsrcStreamOutForIndex(b).SetPayloadType(32) // MPV, 90000 Hz

	env := &pacedEnv{
		rs:      rs,
		tp:      tp,
		a:       a,
		b:       b,
		ssrcA:   rs.SsrcStreamOutForIndex(a).Ssrc(),
		ssrcB:   rs.SsrcStreamOutForIndex(b).Ssrc(),
		t0:      time.Unix(1_000_000, 0),
		remotes: make(map[int]uint32),
	}
	return env
}

func (e *pacedEnv) addRemote(dataPort int) uint32 {
	idx, err := e.rs.AddRemote(&Address{
		IPAddr:   net.IPv4(127, 0, 0, 1),
		DataPort: dataPort,
		CtrlPort: dataPort + 1,
	})
	if err != nil {
		panic(err)
	}
	e.remotes[dataPort] = idx
	return idx
}

// makePacedPacket builds a fully specified packet for a paced stream.
func makePacedPacket(rs *Session, streamIndex, ssrc uint32, seq uint16, ts uint32, payload []byte) *DataPacket {
	p := rs.NewDataPacketForStream(streamIndex, ts)
	p.SetSsrc(ssrc)
	p.SetSequence(seq)
	p.SetTimestamp(ts)
	p.SetPayload(payload)
	return p
}

func wireOf(p *DataPacket) []byte {
	return append([]byte(nil), p.Buffer()[:p.InUse()]...)
}

// TestPacedTimeline covers configuration validation, media-clock deadline math,
// fragment and wrap handling, late catch-up, queue capacity and cancellation.
func TestPacedTimeline(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		env := newPacedEnv(t)
		rs := env.rs
		env.addRemote(8000)

		// --- configuration validation, failures must have no side effects ---
		c.Check(rs.ConfigurePacing(99, 8000, 0, env.t0, 4) != nil,
			"unknown stream must fail pacing configuration")
		c.Check(rs.ConfigurePacing(env.a, 0, 1000, env.t0, 4) != nil, "zero clock rate rejected")
		c.Check(rs.ConfigurePacing(env.a, 8000, 1000, env.t0, 0) != nil, "zero capacity rejected")
		c.Check(rs.ConfigurePacing(env.a, 8000, 1000, env.t0, 257) != nil, "capacity above 256 rejected")
		c.Check(rs.ConfigurePacing(env.a, 8000, 1000, env.t0, 1) == nil, "capacity 1 accepted")
		c.Check(rs.ConfigurePacing(env.a, 8000, 1000, env.t0, 256) == nil, "capacity 256 accepted")

		str := rs.SsrcStreamOutForIndex(env.a)
		str.streamStatus = isClosing
		c.Check(rs.ConfigurePacing(env.a, 8000, 1000, env.t0, 4) != nil, "inactive stream rejected")
		str.streamStatus = active
		c.Check(rs.ConfigurePacing(env.a, 8000, 1000, env.t0, 4) == nil, "active stream configured")

		// a queued packet blocks reconfiguration but leaves the old config working
		p := makePacedPacket(rs, env.a, env.ssrcA, 100, 1000, []byte{1})
		c.Check(rs.QueuePaced(env.a, p) == nil, "first packet queued")
		c.Check(rs.ConfigurePacing(env.a, 90000, 1000, env.t0, 4) != nil,
			"reconfiguration with queued packets rejected")
		retired, err := rs.PumpPaced(env.t0)
		c.Check(err == nil, "pump after failed reconfigure works")
		c.Check(retired == 1, "old configuration still drives the queue")
		c.Check(rs.ConfigurePacing(env.a, 8000, 1000, env.t0, 4) == nil,
			"reconfiguration with empty queue accepted")

		// --- same-timestamp fragments, monotonic timestamps and sequence rules ---
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 100, 1000, []byte{2})) == nil,
			"first fragment queued")
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 101, 1000, []byte{3})) == nil,
			"same-timestamp fragment queued")
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 102, 999, []byte{4})) != nil,
			"negative media offset rejected")
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 102, 1160, []byte{4})) == nil,
			"packet 20 ms later queued")
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 103, 1100, []byte{5})) != nil,
			"timestamp moving backwards rejected")
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 102, 1320, []byte{5})) != nil,
			"duplicate sequence rejected")
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 101, 1320, []byte{5})) != nil,
			"backwards sequence rejected")
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 102+32768, 1320, []byte{5})) != nil,
			"sequence step of 32768 rejected")
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 107, 1320, []byte{5})) == nil,
			"sequence gap allowed")
		// rejected packets must not advance the anchors: seq 107 is still the last accepted one,
		// and another packet at the same timestamp/sequence pair is accepted after a drain.
		retired, _ = rs.PumpPaced(env.t0.Add(time.Second))
		c.Check(retired == 4, "audio fragments drained in one late pump")

		// --- timestamp and sequence wraparound on the 90 kHz video stream ---
		wrapBase := uint32(0xFFFFFFF0)
		c.Check(rs.ConfigurePacing(env.b, 90000, wrapBase, env.t0, 4) == nil, "video pacing configured")
		c.Check(rs.QueuePaced(env.b, makePacedPacket(rs, env.b, env.ssrcB, 65534, wrapBase, []byte{6})) == nil,
			"pre-wrap packet 1 queued")
		c.Check(rs.QueuePaced(env.b, makePacedPacket(rs, env.b, env.ssrcB, 65535, wrapBase+8, []byte{7})) == nil,
			"pre-wrap packet 2 queued")
		c.Check(rs.QueuePaced(env.b, makePacedPacket(rs, env.b, env.ssrcB, 0, wrapBase+24, []byte{8})) == nil,
			"wrapped timestamp and sequence accepted")
		c.Check(rs.QueuePaced(env.b, makePacedPacket(rs, env.b, env.ssrcB, 1, wrapBase+20, []byte{9})) != nil,
			"backwards timestamp across wrap rejected")

		retired, _ = rs.PumpPaced(env.t0)
		c.Check(retired == 1, "only the zero-offset video packet is due at t0")
		c.Check(env.tp.deliveries[len(env.tp.deliveries)-1].seq == uint16(65534),
			"first video packet delivered")
		// 24 ticks at 90 kHz = 266.666... us; a pump one second later catches both remaining packets.
		retired, _ = rs.PumpPaced(env.t0.Add(time.Second))
		c.Check(retired == 2, "late pump catches up both wrapped video packets")
		lastTwo := env.tp.deliveries[len(env.tp.deliveries)-2:]
		c.Check(lastTwo[0].seq == uint16(65535) && lastTwo[1].seq == uint16(0),
			"video packet order preserved across the sequence wrap")

		// --- full queue rejection leaves the anchors untouched ---
		c.Check(rs.ConfigurePacing(env.a, 8000, 1000, env.t0, 2) == nil, "audio reconfigured to capacity 2")
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 200, 1000, []byte{10})) == nil,
			"queue slot 1 used")
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 201, 1160, []byte{11})) == nil,
			"queue slot 2 used")
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 202, 1320, []byte{12})) != nil,
			"full queue rejected")
		retired, _ = rs.PumpPaced(env.t0.Add(time.Second))
		c.Check(retired == 2, "queued packets drained")
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 202, 1320, []byte{12})) == nil,
			"rejected sequence accepted after the drain: anchors did not advance")

		// --- malformed packets ---
		freed := makePacedPacket(rs, env.a, env.ssrcA, 203, 1480, []byte{13})
		freed.FreePacket()
		c.Check(rs.QueuePaced(env.a, freed) != nil, "freed packet rejected")
		badVersion := makePacedPacket(rs, env.a, env.ssrcA, 203, 1480, []byte{13})
		badVersion.buffer[0] = 0
		c.Check(rs.QueuePaced(env.a, badVersion) != nil, "wrong version rejected")
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.b, env.ssrcB, 203, 1480, []byte{13})) != nil,
			"SSRC mismatch rejected")
		c.Check(rs.QueuePaced(env.a, nil) != nil, "nil packet rejected")

		// --- the queue owns an independent copy ---
		original := makePacedPacket(rs, env.a, env.ssrcA, 203, 1480, []byte{0xAA, 0xBB, 0xCC, 0xDD})
		expected := wireOf(original)
		c.Check(rs.QueuePaced(env.a, original) == nil, "mutation candidate queued")
		for i := range original.buffer {
			original.buffer[i] = 0xFF
		}
		original.FreePacket()
		retired, _ = rs.PumpPaced(env.t0.Add(time.Second))
		c.Check(retired == 2, "remaining packets pumped")
		got := env.tp.deliveries[len(env.tp.deliveries)-1]
		c.Check(bytes.Equal(got.data, expected), "frozen media bytes survive caller mutation and FreePacket")

		// --- cancellation and session close release the queues ---
		c.Check(rs.QueuePaced(env.b, makePacedPacket(rs, env.b, env.ssrcB, 2, wrapBase+32, []byte{14})) == nil,
			"video packet queued before cancel")
		rs.CancelPaced(env.b)
		c.Check(rs.QueuePaced(env.b, makePacedPacket(rs, env.b, env.ssrcB, 3, wrapBase+40, []byte{15})) != nil,
			"queue gone after CancelPaced")
		c.Check(rs.ConfigurePacing(env.b, 90000, wrapBase, env.t0, 4) == nil, "stream can be reconfigured after cancel")

		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 210, 1640, []byte{16})) == nil,
			"audio packet queued before close")
		c.Check(rs.QueuePaced(env.b, makePacedPacket(rs, env.b, env.ssrcB, 4, wrapBase+48, []byte{17})) == nil,
			"video packet queued before its stream closes")
		videoBefore := rs.SsrcStreamOutForIndex(env.b).SenderPacketCnt
		rs.SsrcStreamCloseForIndex(env.b) // no RTCP service: closing must still free the queue and return
		c.Check(rs.paced[env.b] == nil, "stream close released its paced queue")
		c.Check(rs.SsrcStreamOutForIndex(env.b).SenderPacketCnt == videoBefore, "stream close did not count unsent packets")
		rs.CloseSession() // RTCP service was never started: must still return and free the queue
		c.Check(len(rs.paced) == 0, "CloseSession released all paced queues")
	})
}

// TestPacedDelivery exercises real transport bytes, target freezing, per-target
// retries, short writes, remote changes and cross-stream arbitration.
func TestPacedDelivery(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		env := newPacedEnv(t)
		rs, tp := env.rs, env.tp
		r1 := env.addRemote(8000)
		r2 := env.addRemote(8002)
		c.Check(rs.ConfigurePacing(env.a, 8000, 1000, env.t0, 8) == nil, "audio pacing configured")

		// --- real bytes, frozen target order, independent copies per target ---
		p1 := makePacedPacket(rs, env.a, env.ssrcA, 300, 1000, []byte{1, 2, 3, 4})
		expected1 := wireOf(p1)
		c.Check(rs.QueuePaced(env.a, p1) == nil, "p1 queued")
		retired, err := rs.PumpPaced(env.t0)
		c.Check(err == nil && retired == 1, "p1 delivered to both remotes")
		c.Check(len(tp.deliveries) == 2, "one write per frozen target")
		c.Check(tp.order[0] == "8000:300" && tp.order[1] == "8002:300",
			"targets attempted in ascending remote index order")
		for _, d := range tp.deliveries {
			c.Check(bytes.Equal(d.data, expected1), "transport got the real RTP bytes")
			c.Check(d.ssrc == env.ssrcA && d.ts == 1000, "delivery header fields intact")
		}

		// --- deadline arbitration: earlier head first, ties break to lower stream index ---
		c.Check(rs.ConfigurePacing(env.b, 90000, 0, env.t0, 4) == nil, "video configured")
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 301, 1080, []byte{5})) == nil,
			"audio head due at t0+10ms") // 80 ticks / 8000 Hz
		c.Check(rs.QueuePaced(env.b, makePacedPacket(rs, env.b, env.ssrcB, 400, 450, []byte{6})) == nil,
			"video head due at t0+5ms") // 450 ticks / 90000 Hz
		tp.order = nil
		_, err = rs.PumpPaced(env.t0.Add(20 * time.Millisecond))
		c.Check(err == nil, "arbitration pump clean")
		c.Check(tp.order[0] == "8000:400", "earliest deadline (video) wins across streams")
		c.Check(tp.order[2] == "8000:301" && tp.order[3] == "8002:301", "audio follows")

		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 302, 1240, []byte{7})) == nil,
			"audio tied deadline") // t0+30ms
		c.Check(rs.QueuePaced(env.b, makePacedPacket(rs, env.b, env.ssrcB, 401, 2700, []byte{8})) == nil,
			"video tied deadline") // t0+30ms
		tp.order = nil
		_, err = rs.PumpPaced(env.t0.Add(40 * time.Millisecond))
		c.Check(err == nil, "tie pump clean")
		c.Check(tp.order[0] == "8000:302", "equal deadlines break to the lower stream index")

		// --- partial target failure, then recovery: successful target is never retried ---
		tp.failPorts[8002] = true
		p2 := makePacedPacket(rs, env.a, env.ssrcA, 303, 1400, []byte{9})
		c.Check(rs.QueuePaced(env.a, p2) == nil, "p2 queued with one failing target")
		retired, err = rs.PumpPaced(env.t0.Add(time.Second))
		c.Check(err != nil && retired == 0, "failing target keeps the packet in the queue")
		deliveriesAfterFail := len(tp.deliveries)
		_, err = rs.PumpPaced(env.t0.Add(time.Second + time.Millisecond))
		c.Check(err != nil, "failure persists until the target recovers")
		tp.failPorts[8002] = false
		retired, err = rs.PumpPaced(env.t0.Add(2 * time.Second))
		c.Check(err == nil && retired == 1, "recovered target retires the packet")
		retryDeliveries := 0
		for _, d := range tp.deliveries[deliveriesAfterFail:] {
			if d.seq == 303 && d.port == 8000 {
				retryDeliveries++
			}
		}
		c.Check(retryDeliveries == 0, "succeeded target is not written again on retry")
		var r2Count int
		for _, d := range tp.deliveries {
			if d.seq == 303 && d.port == 8002 {
				r2Count++
			}
		}
		c.Check(r2Count == 1, "recovered target received exactly one copy")

		// --- short write maps to io.ErrShortWrite and is retried ---
		tp.shortPorts[8000] = true
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 304, 1560, []byte{10, 11})) == nil,
			"short-write packet queued")
		_, err = rs.PumpPaced(env.t0.Add(3 * time.Second))
		c.Check(errors.Is(err, io.ErrShortWrite), "short write reported as io.ErrShortWrite")
		tp.shortPorts[8000] = false
		retired, err = rs.PumpPaced(env.t0.Add(4 * time.Second))
		c.Check(err == nil && retired == 1, "short-write packet delivered after recovery")

		// --- removed target is canceled; a later target only gets later packets ---
		rs.RemoveRemote(r2)
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 305, 1720, []byte{12})) == nil,
			"packet after removal queued")
		retired, _ = rs.PumpPaced(env.t0.Add(5 * time.Second))
		c.Check(retired == 1, "packet with one remaining target retires")
		gotR1Only := tp.deliveries[len(tp.deliveries)-1]
		c.Check(gotR1Only.port == 8000 && gotR1Only.seq == uint16(305), "removed target got nothing")

		r3 := env.addRemote(8004)
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 306, 1880, []byte{13})) == nil,
			"packet after adding a new target queued")
		retired, _ = rs.PumpPaced(env.t0.Add(6 * time.Second))
		c.Check(retired == 1, "new-target packet retires")
		lastTwo := tp.deliveries[len(tp.deliveries)-2:]
		c.Check(lastTwo[0].port == 8000 && lastTwo[1].port == 8004, "new remote receives the new packet")
		var r3Seqs []uint16
		for _, d := range tp.deliveries {
			if d.port == 8004 {
				r3Seqs = append(r3Seqs, d.seq)
			}
		}
		c.Check(len(r3Seqs) == 1 && r3Seqs[0] == 306, "new remote never receives packets started before it joined")
		c.Check(r3 != r1 && r3 != r2, "remote indices are not reused")

		// --- frozen address survives caller mutation of the session Address ---
		tp.failPorts[8000] = true
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 307, 2040, []byte{14})) == nil,
			"freeze-check packet queued")
		_, err = rs.PumpPaced(env.t0.Add(7 * time.Second))
		c.Check(err != nil, "first attempt fails after freezing the target set")
		rs.remotes[r1].DataPort = 9998 // mutate the original address after the freeze
		rs.remotes[r1].IPAddr = net.IPv4(10, 0, 0, 1)
		tp.failPorts[8000] = false
		retired, err = rs.PumpPaced(env.t0.Add(8 * time.Second))
		c.Check(err == nil && retired == 1, "retry uses the frozen original address")
		lastDelivery := tp.deliveries[len(tp.deliveries)-1]
		c.Check(lastDelivery.port == 8000, "wire saw the original port, not 9998")
		c.Check(lastDelivery.ip.Equal(net.IPv4(127, 0, 0, 1)), "wire saw the original IP, not 10.0.0.1")

		// --- empty target set retires without counting as a send error ---
		for idx := range rs.remotes {
			rs.RemoveRemote(idx)
		}
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 308, 2200, []byte{15})) == nil,
			"no-target packet queued")
		deliveriesBefore := len(tp.deliveries)
		retired, err = rs.PumpPaced(env.t0.Add(9 * time.Second))
		c.Check(err == nil && retired == 1, "empty target set packet retired directly")
		c.Check(len(tp.deliveries) == deliveriesBefore, "empty target set produced no writes")

		// --- a blocked head only blocks its own stream ---
		env.addRemote(8000)
		env.addRemote(8002)
		tp.failSeqs[309] = true
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 309, 2360, []byte{16})) == nil,
			"blocked audio head queued")
		c.Check(rs.QueuePaced(env.b, makePacedPacket(rs, env.b, env.ssrcB, 402, 3600, []byte{17})) == nil,
			"video head queued alongside")
		tp.deliveries = tp.deliveries[:0]
		retired, err = rs.PumpPaced(env.t0.Add(10 * time.Second))
		c.Check(err != nil, "audio failure surfaced")
		c.Check(retired == 1, "the other stream still progressed")
		c.Check(len(tp.deliveries) == 2 && tp.deliveries[0].seq == uint16(402),
			"video packet delivered while audio head is blocked")
		delete(tp.failSeqs, 309)
		retired, err = rs.PumpPaced(env.t0.Add(11 * time.Second))
		c.Check(err == nil && retired == 1, "audio head recovers and retires")

		// --- dual-stream pumping without an RTCP service must return, never block on the ctrl channel ---
		env2 := newPacedEnv(t)
		env2.addRemote(8000)
		c.Check(env2.rs.ConfigurePacing(env2.a, 8000, 1000, env2.t0, 2) == nil, "audio configured, no RTCP service")
		c.Check(env2.rs.ConfigurePacing(env2.b, 90000, 0, env2.t0, 2) == nil, "video configured, no RTCP service")
		c.Check(env2.rs.QueuePaced(env2.a, makePacedPacket(env2.rs, env2.a, env2.ssrcA, 500, 1000, []byte{18})) == nil,
			"audio queued without RTCP service")
		c.Check(env2.rs.QueuePaced(env2.b, makePacedPacket(env2.rs, env2.b, env2.ssrcB, 600, 900, []byte{19})) == nil,
			"video queued without RTCP service")
		done := make(chan int, 1)
		go func() {
			n, pumpErr := env2.rs.PumpPaced(env2.t0.Add(time.Second))
			if pumpErr != nil {
				done <- -1
				return
			}
			done <- n
		}()
		select {
		case n := <-done:
			c.Check(n == 2, "dual-stream pump returned without an RTCP consumer")
		case <-time.After(2 * time.Second):
			c.Check(false, "dual-stream pump blocked on the RTCP control channel")
		}
	})
}

// TestPacedReports verifies send accounting and the RTCP sender report counters.
func TestPacedReports(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		env := newPacedEnv(t)
		rs, tp := env.rs, env.tp
		r1 := env.addRemote(8000)
		r2 := env.addRemote(8002)
		c.Check(rs.ConfigurePacing(env.a, 8000, 1000, env.t0, 8) == nil, "audio pacing configured")
		c.Check(rs.ConfigurePacing(env.b, 90000, 0, env.t0, 8) == nil, "video pacing configured")

		audio := rs.SsrcStreamOutForIndex(env.a)
		now1 := env.t0.Add(100 * time.Millisecond)

		// first packet: one count, real payload octets, sender flag and lastPacketTime from now
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 700, 1000, []byte{1, 2, 3, 4})) == nil,
			"4-octet packet queued")
		retired, err := rs.PumpPaced(now1)
		c.Check(err == nil && retired == 1, "first packet fully delivered")
		c.Check(audio.SenderPacketCnt == 1, "one logical packet counted once despite two targets")
		c.Check(audio.SenderOctectCnt == 4, "payload octets counted once")
		c.Check(audio.sender && rs.weSent, "stream and session marked as sending")
		c.Check(audio.statistics.lastPacketTime == now1.UnixNano(), "lastPacketTime taken from the pump now")

		// SR built through the existing RTCP path reflects the same counters
		rc := rs.buildRtcpPkt(audio, 0)
		info := rc.toSenderInfo(rtcpHeaderLength + rtcpSsrcLength)
		c.Check(info.packetCount() == 1 && info.octetCount() == 4, "SR carries the paced packet and octet counts")
		rc.FreePacket()

		// partial failure: first success counts at now2; retry at now3 must not recount or move the time
		tp.failPorts[8002] = true
		now2 := env.t0.Add(200 * time.Millisecond)
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 701, 1160, []byte{5, 6, 7, 8, 9, 10})) == nil,
			"6-octet packet with one failing target queued")
		retired, err = rs.PumpPaced(now2)
		c.Check(err != nil && retired == 0, "partial failure keeps the packet queued")
		c.Check(audio.SenderPacketCnt == 2, "first successful target counted the logical packet")
		c.Check(audio.SenderOctectCnt == 10, "octets accumulated with the first success")
		c.Check(audio.statistics.lastPacketTime == now2.UnixNano(), "lastPacketTime is the first-success now")

		now3 := env.t0.Add(300 * time.Millisecond)
		tp.failPorts[8002] = false
		retired, err = rs.PumpPaced(now3)
		c.Check(err == nil && retired == 1, "retry finishes the packet")
		c.Check(audio.SenderPacketCnt == 2, "retry does not recount the packet")
		c.Check(audio.SenderOctectCnt == 10, "retry does not re-add octets")
		c.Check(audio.statistics.lastPacketTime == now2.UnixNano(), "retry leaves lastPacketTime at the first success")

		// packet that never reaches any target is not counted, even when later canceled/retired
		tp.failPorts[8000] = true
		rs.RemoveRemote(r2)
		now4 := env.t0.Add(400 * time.Millisecond)
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 702, 1320, []byte{11, 12})) == nil,
			"doomed packet queued")
		retired, err = rs.PumpPaced(now4)
		c.Check(err != nil && retired == 0, "sole target fails, no success recorded")
		c.Check(audio.SenderPacketCnt == 2, "failed-only packet not counted")
		rs.RemoveRemote(r1)
		retired, err = rs.PumpPaced(env.t0.Add(500 * time.Millisecond))
		c.Check(err == nil && retired == 1, "canceling the last target retires the packet")
		c.Check(audio.SenderPacketCnt == 2 && audio.SenderOctectCnt == 10,
			"all-canceled packet with no success stays out of the statistics")

		// empty frozen set retires without counting
		c.Check(rs.QueuePaced(env.a, makePacedPacket(rs, env.a, env.ssrcA, 703, 1480, []byte{13})) == nil,
			"no-target packet queued")
		retired, _ = rs.PumpPaced(env.t0.Add(600 * time.Millisecond))
		c.Check(retired == 1 && audio.SenderPacketCnt == 2, "empty target set does not count as a send")

		// the second stream keeps independent counters
		tp.failPorts = make(map[int]bool)
		env.addRemote(8000)
		video := rs.SsrcStreamOutForIndex(env.b)
		c.Check(rs.QueuePaced(env.b, makePacedPacket(rs, env.b, env.ssrcB, 800, 900, []byte{20, 21, 22})) == nil,
			"video packet queued")
		retired, err = rs.PumpPaced(env.t0.Add(700 * time.Millisecond))
		c.Check(err == nil && retired == 1, "video packet delivered")
		c.Check(video.SenderPacketCnt == 1 && video.SenderOctectCnt == 3, "video counters are independent")
		c.Check(audio.SenderPacketCnt == 2, "audio counters untouched by video traffic")
		rcVideo := rs.buildRtcpPkt(video, 0)
		videoInfo := rcVideo.toSenderInfo(rtcpHeaderLength + rtcpSsrcLength)
		c.Check(videoInfo.packetCount() == 1 && videoInfo.octetCount() == 3, "video SR shows its own counters")
		rcVideo.FreePacket()
		rcAudio := rs.buildRtcpPkt(audio, 0)
		audioInfo := rcAudio.toSenderInfo(rtcpHeaderLength + rtcpSsrcLength)
		c.Check(audioInfo.packetCount() == 2 && audioInfo.octetCount() == 10, "audio SR still shows its own counters")
		rcAudio.FreePacket()

		// cancellation preserves everything already counted
		rs.CancelPaced(env.a)
		c.Check(audio.SenderPacketCnt == 2 && audio.SenderOctectCnt == 10,
			"CancelPaced leaves the send statistics intact")
	})
}
