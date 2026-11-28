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

/*
 * This source file contains the manually advanced media send queue (pacing).
 *
 * The pacing queue does not open sockets and does not start any timer or
 * goroutine: the application feeds media packets with QueuePaced and advances
 * the media clock explicitly with PumpPaced, handing over a monotonically
 * increasing "now". All sending happens through the session's registered
 * TransportWrite, thus an in-memory transport is sufficient to replay media.
 */

import (
	"io"
	"net"
	"sort"
	"time"
)

// pacedMaxCapacity bounds the per-stream queue length.
const pacedMaxCapacity = 256

// pacedTarget stores one frozen destination of a paced packet.
//
// The address is copied when the packet starts sending, so later modifications
// of the session's Address (or its removal) never touch an in-flight packet.
type pacedTarget struct {
	remoteIndex uint32
	addr        Address
	done        bool // a WriteDataTo to this target already succeeded
	canceled    bool // the target was removed from the session after freezing
}

// pacedPacket is one logical packet inside the pacing queue.
type pacedPacket struct {
	packet   *DataPacket // independent copy, never returned to the free list
	deadline time.Time   // baseTime mapped through the RTP media clock
	started  bool        // the target set was frozen
	sent     bool        // the first successful target write was counted
	targets  []*pacedTarget
}

// complete reports whether every frozen target is either delivered or canceled.
// A packet without any target is complete immediately.
func (p *pacedPacket) complete() bool {
	for _, t := range p.targets {
		if !t.done && !t.canceled {
			return false
		}
	}
	return true
}

// pacedStream holds the configuration and FIFO queue of one output stream.
type pacedStream struct {
	streamIndex   uint32
	clockRate     uint32
	baseTimestamp uint32
	baseTime      time.Time
	capacity      int

	queue []*pacedPacket

	// Media clock anchors of the last successfully queued packet.
	haveLast      bool
	lastTimestamp uint32
	lastSeq       uint16
}

// ConfigurePacing enables the manually advanced send queue for an output stream.
//
// The output stream must exist and be active, clockRate must be positive and
// capacity must be between 1 and 256. A stream may only be reconfigured while
// its queue is empty; a failed configuration leaves the session untouched.
//
//	streamIndex   - the index of the output stream as returned by NewSsrcStreamOut
//	clockRate      - the RTP clock rate in Hz used to map timestamps to deadlines
//	baseTimestamp  - RTP timestamp that maps to baseTime
//	baseTime       - wall clock anchor of baseTimestamp
//	capacity       - maximum number of packets held in the queue
func (rs *Session) ConfigurePacing(streamIndex uint32, clockRate uint32, baseTimestamp uint32, baseTime time.Time, capacity int) error {
	str := rs.streamsOut[streamIndex]
	if str == nil || str.streamStatus != active {
		return Error("Pacing requires an active output stream.")
	}
	if clockRate == 0 {
		return Error("Pacing clock rate must be positive.")
	}
	if capacity < 1 || capacity > pacedMaxCapacity {
		return Error("Pacing capacity must be between 1 and 256.")
	}
	if cfg, exists := rs.paced[streamIndex]; exists && len(cfg.queue) > 0 {
		return Error("Cannot reconfigure pacing while packets are queued.")
	}

	if rs.paced == nil {
		rs.paced = make(map[uint32]*pacedStream)
	}
	rs.paced[streamIndex] = &pacedStream{
		streamIndex:   streamIndex,
		clockRate:     clockRate,
		baseTimestamp: baseTimestamp,
		baseTime:      baseTime,
		capacity:      capacity,
	}
	return nil
}

// QueuePaced appends an independent copy of packet to the stream's send queue.
//
// The packet deadline is baseTime plus the signed 32-bit distance of the
// packet timestamp from the configured base timestamp, scaled by the clock
// rate. Negative media offsets are rejected and the usable media span is below
// 2^31 ticks, so the deadline computation cannot overflow. Timestamps must not
// move backwards relative to the last accepted packet (equal timestamps, for
// example consecutive fragments, are fine) and sequence numbers must advance
// strictly in 16-bit modulo order with a forward step below 32768; gaps are
// allowed. Duplicates, SSRC mismatches, freed or wrong-version packets and a
// full queue are rejected without advancing the accepted sequence or media
// clock. The queue keeps a private copy, so the caller may reuse or free the
// packet immediately.
func (rs *Session) QueuePaced(streamIndex uint32, packet *DataPacket) error {
	cfg, exists := rs.paced[streamIndex]
	if !exists {
		return Error("Pacing is not configured for this stream.")
	}
	if packet == nil || packet.isFree {
		return Error("Cannot queue a freed RTP packet.")
	}
	if (packet.buffer[0] & version2Bit) != version2Bit {
		return Error("Cannot queue an RTP packet with wrong version.")
	}
	str := rs.streamsOut[streamIndex]
	if str == nil || packet.Ssrc() != str.ssrc {
		return Error("Packet SSRC does not match the paced output stream.")
	}

	// Signed conversion rejects negative media offsets and guarantees a span
	// below 2^31 ticks; int64 math keeps the deadline inside time.Duration.
	delta := int32(packet.Timestamp() - cfg.baseTimestamp)
	if delta < 0 {
		return Error("Packet timestamp is before the pacing base timestamp.")
	}
	deadline := cfg.baseTime.Add(time.Duration(int64(delta) * int64(time.Second) / int64(cfg.clockRate)))

	if cfg.haveLast {
		if int32(packet.Timestamp()-cfg.lastTimestamp) < 0 {
			return Error("Packet timestamp moved backwards.")
		}
		step := packet.Sequence() - cfg.lastSeq
		if step == 0 || step >= (1<<15) {
			return Error("Sequence number must advance modulo 16 with a step below 32768.")
		}
	}
	if len(cfg.queue) >= cfg.capacity {
		return Error("Pacing queue is full.")
	}

	// All validation passed: clone the packet so the caller may mutate or free
	// the original. The clone never enters the free list.
	clone := packet.Clone()
	clone.isFree = false
	cfg.queue = append(cfg.queue, &pacedPacket{packet: clone, deadline: deadline})
	cfg.lastTimestamp = packet.Timestamp()
	cfg.lastSeq = packet.Sequence()
	cfg.haveLast = true
	return nil
}

// PumpPaced attempts all queued packets whose deadline is not later than now.
//
// Streams are arbitrated by the deadline of their queue head, ties breaking to
// the lower stream index, and packets within one stream keep enqueue order. A
// late pump catches up every due packet in one call without sleeping or moving
// the media anchors. A head packet that cannot be finished blocks the rest of
// its own stream but never the other streams.
//
// When a head packet starts sending its destination set is frozen from the
// remotes known at that moment, ordered by remote index; remotes added later
// only receive packets that have not started yet. Each destination is tracked
// separately: a write counts only when WriteDataTo returns no error and the
// full InUse length, failures and short writes are retried at the next pump,
// and a succeeded destination is never written again. Removed remotes count as
// canceled. The first error hit in attempt order is returned (short writes use
// io.ErrShortWrite); retired is the number of logical packets removed from the
// queue because all their destinations succeeded or were canceled.
//
// The caller guarantees that now is monotonic across calls.
func (rs *Session) PumpPaced(now time.Time) (retired int, err error) {
	blocked := make(map[uint32]bool)
	for {
		var cfg *pacedStream
		var streamIndex uint32
		var headDeadline time.Time
		found := false

		for index, candidate := range rs.paced {
			if blocked[index] || len(candidate.queue) == 0 {
				continue
			}
			head := candidate.queue[0]
			if head.deadline.After(now) {
				continue
			}
			if !found || head.deadline.Before(headDeadline) ||
				(head.deadline.Equal(headDeadline) && index < streamIndex) {
				found = true
				cfg = candidate
				streamIndex = index
				headDeadline = head.deadline
			}
		}
		if !found {
			return
		}

		pumpErr := rs.pumpOne(cfg, now)
		head := cfg.queue[0]
		if head.complete() {
			cfg.queue = cfg.queue[1:]
			retired++
		} else {
			blocked[streamIndex] = true
		}
		if pumpErr != nil && err == nil {
			err = pumpErr
		}
	}
}

// pumpOne performs at most one write attempt per unfinished target of the
// stream's head packet and applies the send statistics exactly once.
func (rs *Session) pumpOne(cfg *pacedStream, now time.Time) error {
	head := cfg.queue[0]

	if !head.started {
		head.started = true
		indexes := make([]uint32, 0, len(rs.remotes))
		for index := range rs.remotes {
			indexes = append(indexes, index)
		}
		sort.Slice(indexes, func(a, b int) bool { return indexes[a] < indexes[b] })
		for _, index := range indexes {
			remote := rs.remotes[index]
			if remote == nil {
				continue
			}
			// Deep-copy the address, including the net.IP backing array: later caller
			// mutations of the session Address must never reach the wire.
			frozen := *remote
			if remote.IPAddr != nil {
				frozen.IPAddr = append(net.IP(nil), remote.IPAddr...)
			}
			head.targets = append(head.targets, &pacedTarget{remoteIndex: index, addr: frozen})
		}
	}

	var firstErr error
	newlySucceeded := false
	for _, target := range head.targets {
		if target.done || target.canceled {
			continue
		}
		if _, exists := rs.remotes[target.remoteIndex]; !exists {
			target.canceled = true
			continue
		}
		n, writeErr := rs.transportWrite.WriteDataTo(head.packet, &target.addr)
		if writeErr == nil && n == head.packet.InUse() {
			target.done = true
			newlySucceeded = true
			continue
		}
		if writeErr == nil {
			writeErr = io.ErrShortWrite
		}
		if firstErr == nil {
			firstErr = writeErr
		}
	}

	if newlySucceeded && !head.sent {
		head.sent = true
		rs.countPacedSend(cfg, head, now)
	}
	return firstErr
}

// countPacedSend updates the output stream statistics for the first successful
// target write of a packet. Retries and canceling the remaining targets must
// not count the packet again or move lastPacketTime away from the first success.
func (rs *Session) countPacedSend(cfg *pacedStream, head *pacedPacket, now time.Time) {
	str := rs.streamsOut[cfg.streamIndex]
	if str == nil {
		return
	}
	str.SenderPacketCnt++
	str.SenderOctectCnt += uint32(len(head.packet.Payload()))

	str.streamMutex.Lock()
	if !str.sender && rs.rtcpCtrlChan != nil {
		if rs.rtcpServiceActive {
			rs.rtcpCtrlChan <- rtcpIncrementSender
		} else {
			// Without an RTCP service nobody consumes the control channel: never block.
			select {
			case rs.rtcpCtrlChan <- rtcpIncrementSender:
			default:
			}
		}
		str.sender = true
	}
	str.statistics.lastPacketTime = now.UnixNano()
	str.streamMutex.Unlock()
	rs.weSent = true
}

// CancelPaced drops the queued copies of a stream and removes its pacing
// configuration. Already recorded send statistics are unchanged, and packets
// that never started sending do not become sent packets.
func (rs *Session) CancelPaced(streamIndex uint32) {
	rs.removePaced(streamIndex)
}

// removePaced is the internal cleanup used by CancelPaced and stream/session close.
func (rs *Session) removePaced(streamIndex uint32) {
	if cfg, exists := rs.paced[streamIndex]; exists {
		cfg.queue = nil
		delete(rs.paced, streamIndex)
	}
}
