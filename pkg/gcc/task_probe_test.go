// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package gcc

import (
	"errors"
	"fmt"
	"math"
	"sync"
	"testing"
	"time"

	"github.com/pion/interceptor"
	"github.com/pion/interceptor/pkg/twcc"
	"github.com/pion/interceptor/task_support/taskcheck"
	"github.com/pion/rtcp"
	"github.com/pion/rtp"
)

// tpClock is a replaceable monotonic-ish clock for deterministic manual ticks.
type tpClock struct {
	mu sync.Mutex
	t  time.Time
}

func newTPClock(t time.Time) *tpClock {
	return &tpClock{t: t}
}

func (c *tpClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()

	return c.t
}

func (c *tpClock) Set(t time.Time) {
	c.mu.Lock()
	c.t = t
	c.mu.Unlock()
}

// tpMemWriter records the real marshaled RTP bytes of every write. It can
// inject write errors and short returns keyed by RTP sequence number, and
// optionally run a hook before returning.
type tpMemWriter struct {
	mu       sync.Mutex
	wires    [][]byte
	calls    int
	failRTP  map[uint16]error
	shortRTP map[uint16]int
	hook     func(h *rtp.Header, wire []byte) (int, error)
}

func newTPMemWriter() *tpMemWriter {
	return &tpMemWriter{
		failRTP:  map[uint16]error{},
		shortRTP: map[uint16]int{},
	}
}

func (w *tpMemWriter) Write(h *rtp.Header, payload []byte, _ interceptor.Attributes) (int, error) {
	wire, err := (&rtp.Packet{Header: *h, Payload: payload}).Marshal()
	if err != nil {
		return 0, err
	}

	w.mu.Lock()
	w.wires = append(w.wires, append([]byte(nil), wire...))
	w.calls++
	w.mu.Unlock()

	if w.hook != nil {
		return w.hook(h, wire)
	}
	if failErr, ok := w.failRTP[h.SequenceNumber]; ok {
		return len(wire), failErr
	}
	if shortN, ok := w.shortRTP[h.SequenceNumber]; ok {
		return shortN, nil
	}

	return len(wire), nil
}

func (w *tpMemWriter) count() int {
	w.mu.Lock()
	defer w.mu.Unlock()

	return w.calls
}

func (w *tpMemWriter) wireSnapshot() [][]byte {
	w.mu.Lock()
	defer w.mu.Unlock()

	out := make([][]byte, len(w.wires))
	for i, wire := range w.wires {
		out[i] = append([]byte(nil), wire...)
	}

	return out
}

func tpParseWire(c *taskcheck.C, wire []byte) *rtp.Packet {
	pkt := &rtp.Packet{}
	if err := pkt.Unmarshal(wire); err != nil {
		c.Check(false, "rtp.Packet.Unmarshal failed: %v", err)

		return nil
	}

	return pkt
}

// tpFBRun describes one contiguous RunLengthChunk in a TWCC report.
type tpFBRun struct {
	symbol uint16
	count  uint16
	deltas []*rtcp.RecvDelta
}

func tpSmallDeltas(n int, gapUs int64) []*rtcp.RecvDelta {
	deltas := make([]*rtcp.RecvDelta, n)
	for i := range deltas {
		deltas[i] = &rtcp.RecvDelta{Type: rtcp.TypeTCCPacketReceivedSmallDelta, Delta: gapUs}
	}

	return deltas
}

// tpSendTWCC builds a TransportLayerCC feedback, marshals it, unmarshals the
// wire bytes (the production decode path) and hands the packets to
// SendSideBWE.WriteRTCP.
func tpSendTWCC(c *taskcheck.C, bwe *SendSideBWE, mediaSSRC uint32, base uint16, refTime uint32, runs []tpFBRun) {
	chunks := make([]rtcp.PacketStatusChunk, 0, len(runs))
	deltas := []*rtcp.RecvDelta{}
	statusCount := uint16(0)
	for _, run := range runs {
		chunks = append(chunks, &rtcp.RunLengthChunk{
			Type:               rtcp.TypeTCCRunLengthChunk,
			PacketStatusSymbol: run.symbol,
			RunLength:          run.count,
		})
		statusCount += run.count
		deltas = append(deltas, run.deltas...)
	}

	fb := &rtcp.TransportLayerCC{
		Header: rtcp.Header{
			Type:  rtcp.TypeTransportSpecificFeedback,
			Count: rtcp.FormatTCC,
		},
		SenderSSRC:         99,
		MediaSSRC:          mediaSSRC,
		BaseSequenceNumber: base,
		PacketStatusCount:  statusCount,
		ReferenceTime:      refTime,
		PacketChunks:       chunks,
		RecvDeltas:         deltas,
	}
	fb.Header.Length = uint16(fb.MarshalSize()/4 - 1)

	wire, err := fb.Marshal()
	c.Check(err == nil, "TWCC feedback marshal failed: %v", err)
	if err != nil {
		return
	}
	pkts, err := rtcp.Unmarshal(wire)
	c.Check(err == nil, "TWCC feedback unmarshal failed: %v", err)
	if err != nil || len(pkts) != 1 {
		c.Check(false, "TWCC unmarshal returned %d packets, err=%v", len(pkts), err)

		return
	}
	c.Check(bwe.WriteRTCP(pkts, nil) == nil, "WriteRTCP rejected TWCC feedback")
}

// tpSpacing computes the configured minimum attempt spacing in nanoseconds,
// matching probeCluster's formula.
func tpSpacing(cfg ProbeStartConfig) time.Duration {
	wireLen := rtpFixedHeaderWireSize + cfg.PaddingSize
	ns := (8*int64(wireLen)*int64(time.Second) + int64(cfg.TargetBitrate) - 1) / int64(cfg.TargetBitrate)

	return time.Duration(ns)
}

// tpStreamConfig returns a valid reserved probe stream configuration.
func tpStreamConfig(base time.Time) ProbeStreamConfig {
	return ProbeStreamConfig{
		SSRC:            4242,
		PayloadType:     100,
		ClockRate:       48000,
		StartSequence:   1000,
		StartTimestamp:  0x00100000,
		StartTime:       base,
		TWCCExtensionID: 2,
	}
}

func tpStartConfig() ProbeStartConfig {
	return ProbeStartConfig{
		TargetBitrate: 1_000_000,
		PaddingSize:   100,
		PacketCount:   8,
		Timeout:       time.Hour,
	}
}

// tpHarness wires a manual-clock SendSideBWE with a shared HeaderExtensionInterceptor.
type tpHarness struct {
	c        *taskcheck.C
	clk      *tpClock
	bwe      *SendSideBWE
	hei      *twcc.HeaderExtensionInterceptor
	pacer    Pacer
	probeW   *tpMemWriter
	mediaW   *tpMemWriter
	mediaOut interceptor.RTPWriter
}

func newTPHarness(c *taskcheck.C, pacer Pacer) *tpHarness {
	base := time.Unix(1700000000, 0)
	clk := newTPClock(base)
	bwe, err := NewSendSideBWE(
		SendSideBWEPacer(pacer),
		SendSideBWEClock(clk.Now),
		SendSideBWEManualProbe(),
	)
	c.Check(err == nil, "NewSendSideBWE failed: %v", err)
	if err != nil {
		return nil
	}

	return &tpHarness{
		c:     c,
		clk:   clk,
		bwe:   bwe,
		hei:   &twcc.HeaderExtensionInterceptor{},
		pacer: pacer,
	}
}

func (h *tpHarness) enableProbe(cfg ProbeStreamConfig) {
	h.probeW = newTPMemWriter()
	err := h.bwe.EnableProbeStream(cfg, h.hei, h.probeW)
	h.c.Check(err == nil, "EnableProbeStream failed: %v", err)
}

func (h *tpHarness) wireMedia(ssrc uint32, payloadType uint8, clockRate uint32, extID uint8) {
	h.mediaW = newTPMemWriter()
	info := &interceptor.StreamInfo{
		SSRC:        ssrc,
		PayloadType: payloadType,
		ClockRate:   clockRate,
		RTPHeaderExtensions: []interceptor.RTPHeaderExtension{
			{URI: transportCCURI, ID: int(extID)},
		},
	}
	h.mediaOut = h.hei.BindLocalStream(info, h.bwe.AddStream(info, h.mediaW))
}

// driveAllTicks sends ticks at exact spacing multiples for packets 2..N; the
// first packet is already sent synchronously by StartProbe.
func (h *tpHarness) driveAllTicks(cfg ProbeStartConfig) {
	spacing := tpSpacing(cfg)
	t0 := h.clk.Now()
	for i := 1; i < cfg.PacketCount; i++ {
		now := t0.Add(time.Duration(i) * spacing)
		h.clk.Set(now)
		h.bwe.TickProbe(now)
	}
}

func tpWaitFor(c *taskcheck.C, timeout time.Duration, fn func() bool) bool {
	deadline := time.Now().Add(timeout)
	for time.Now().Before(deadline) {
		if fn() {
			return true
		}
		time.Sleep(5 * time.Millisecond)
	}

	return fn()
}

// tpAdvanceHEICounter burns n transport sequence numbers through the shared
// HEI via a throwaway binding, used to place probe sequences across 65535/0.
func tpAdvanceHEICounter(c *taskcheck.C, hei *twcc.HeaderExtensionInterceptor, n int) {
	info := &interceptor.StreamInfo{
		SSRC:        999999,
		PayloadType: 127,
		ClockRate:   1000,
		RTPHeaderExtensions: []interceptor.RTPHeaderExtension{
			{URI: transportCCURI, ID: 1},
		},
	}
	dummy := hei.BindLocalStream(info, interceptor.RTPWriterFunc(
		func(*rtp.Header, []byte, interceptor.Attributes) (int, error) { return 0, nil },
	))
	var advanceErr error
	for i := 0; i < n; i++ {
		_, advanceErr = dummy.Write(&rtp.Header{
			Version:        2,
			PayloadType:    127,
			SSRC:           999999,
			SequenceNumber: uint16(i), //nolint:gosec // G115
			Timestamp:      uint32(i), //nolint:gosec // G115
		}, nil, nil)
		if advanceErr != nil {
			break
		}
	}
	c.Check(advanceErr == nil, "dummy HEI advance of %d sequences failed: %v", n, advanceErr)
}

// tpScriptedPacer is a clock-driven pacer that records call order and flushes
// its media FIFO only when TickMediaBudget runs inside a scheduling tick.
type tpScriptedPacer struct {
	mu      sync.Mutex
	writers map[uint32]interceptor.RTPWriter
	events  []string
	queue   []tpScriptedItem
}

type tpScriptedItem struct {
	header     *rtp.Header
	payload    []byte
	attributes interceptor.Attributes
}

func newTPScriptedPacer() *tpScriptedPacer {
	return &tpScriptedPacer{writers: make(map[uint32]interceptor.RTPWriter)}
}

var (
	_ Pacer             = (*tpScriptedPacer)(nil)
	_ ProbePacer        = (*tpScriptedPacer)(nil)
	_ MediaBudgetTicker = (*tpScriptedPacer)(nil)
)

func (p *tpScriptedPacer) AddStream(ssrc uint32, writer interceptor.RTPWriter) {
	p.mu.Lock()
	p.writers[ssrc] = writer
	p.mu.Unlock()
}

func (p *tpScriptedPacer) SetTargetBitrate(int) {}

func (p *tpScriptedPacer) Close() error { return nil }

func (p *tpScriptedPacer) Write(header *rtp.Header, payload []byte, attributes interceptor.Attributes) (int, error) {
	p.mu.Lock()
	p.queue = append(p.queue, tpScriptedItem{header: header, payload: payload, attributes: attributes})
	p.mu.Unlock()

	return header.MarshalSize() + len(payload), nil
}

func (p *tpScriptedPacer) WriteProbe(header *rtp.Header, payload []byte, attributes interceptor.Attributes) (int, error) {
	p.mu.Lock()
	p.events = append(p.events, "probe-write")
	writer := p.writers[header.SSRC]
	p.mu.Unlock()
	if writer == nil {
		return 0, ErrUnknownStream
	}

	return writer.Write(header, payload, attributes)
}

func (p *tpScriptedPacer) TickMediaBudget(_ time.Time) {
	p.mu.Lock()
	p.events = append(p.events, "media-budget")
	queue := p.queue
	p.queue = nil
	writers := p.writers
	p.mu.Unlock()

	for _, item := range queue {
		if writer, ok := writers[item.header.SSRC]; ok {
			_, _ = writer.Write(item.header, item.payload, item.attributes)
		}
	}
}

func (p *tpScriptedPacer) eventTail() []string {
	p.mu.Lock()
	defer p.mu.Unlock()
	if len(p.events) < 2 {
		return append([]string(nil), p.events...)
	}

	return append([]string(nil), p.events[len(p.events)-2:]...)
}

// tpPlainPacer implements only the original Pacer interface: no probe support.
type tpPlainPacer struct {
	writers map[uint32]interceptor.RTPWriter
}

func newTPPlainPacer() *tpPlainPacer {
	return &tpPlainPacer{writers: make(map[uint32]interceptor.RTPWriter)}
}

var _ Pacer = (*tpPlainPacer)(nil)

func (p *tpPlainPacer) AddStream(ssrc uint32, writer interceptor.RTPWriter) {
	p.writers[ssrc] = writer
}

func (p *tpPlainPacer) SetTargetBitrate(int) {}

func (p *tpPlainPacer) Close() error { return nil }

func (p *tpPlainPacer) Write(header *rtp.Header, payload []byte, attributes interceptor.Attributes) (int, error) {
	if writer, ok := p.writers[header.SSRC]; ok {
		return writer.Write(header, payload, attributes)
	}

	return 0, fmt.Errorf("%w: %d", ErrUnknownStream, header.SSRC)
}

// tpCancelWriter blocks a chosen probe RTP sequence inside Write until the
// test releases it, then cancels the cluster from within the callback.
type tpCancelWriter struct {
	mu       sync.Mutex
	calls    int
	blockSeq uint16
	entered  chan struct{}
	release  chan struct{}
	result   chan *ProbeResult
	bwe      *SendSideBWE
}

func (w *tpCancelWriter) Write(h *rtp.Header, _ []byte, _ interceptor.Attributes) (int, error) {
	w.mu.Lock()
	w.calls++
	shouldBlock := h.SequenceNumber == w.blockSeq
	w.mu.Unlock()

	if shouldBlock {
		w.entered <- struct{}{}
		<-w.release
		result, err := w.bwe.CancelProbe()
		if err == nil {
			w.result <- result
		} else {
			w.result <- nil
		}
	}

	return rtpFixedHeaderWireSize + 100, nil
}

func (w *tpCancelWriter) callCount() int {
	w.mu.Lock()
	defer w.mu.Unlock()

	return w.calls
}

// TestProbeSchedule covers deterministic probe scheduling, wire format,
// padding/RTP-clock/TWCC wrap, media ordering and write faults.
func TestProbeSchedule(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// 1. Basic cluster: first packet immediate, exact spacing, wire layout.
		{
			h := newTPHarness(c, NewNoOpPacer())
			c.Check(h != nil, "harness created")
			if h == nil {
				return
			}
			defer func() { _ = h.bwe.Close() }()

			base := h.clk.Now()
			streamCfg := tpStreamConfig(base)
			h.enableProbe(streamCfg)
			startCfg := tpStartConfig() // 8 packets, padding 100 -> wire 120, 1Mbps
			id, err := h.bwe.StartProbe(startCfg)
			c.Check(err == nil && id == 1, "StartProbe returned id=1, err=%v id=%d", err, id)
			c.Check(h.probeW.count() == 1, "first probe packet sent immediately at start, count=%d", h.probeW.count())

			spacing := tpSpacing(startCfg)
			c.Check(spacing == 960*time.Microsecond, "spacing formula = 960us, got %v", spacing)

			// A tick before the due time sends nothing.
			early := base.Add(spacing / 2)
			h.clk.Set(early)
			h.bwe.TickProbe(early)
			c.Check(h.probeW.count() == 1, "early tick sends no packet, count=%d", h.probeW.count())

			// On-time ticks send the remaining packets at the configured cadence.
			for i := 1; i < startCfg.PacketCount; i++ {
				now := base.Add(time.Duration(i) * spacing)
				h.clk.Set(now)
				h.bwe.TickProbe(now)
			}
			c.Check(h.probeW.count() == startCfg.PacketCount, "all planned attempts ran, count=%d", h.probeW.count())

			wires := h.probeW.wireSnapshot()
			c.Check(len(wires) == 8, "memory writer recorded 8 real RTP wires, got %d", len(wires))
			for i, wire := range wires {
				pkt := tpParseWire(c, wire)
				if pkt == nil {
					continue
				}
				c.Check(len(wire) == 20+startCfg.PaddingSize,
					"packet %d wire length = 20+padding (%d), got %d", i, 20+startCfg.PaddingSize, len(wire))
				c.Check(pkt.Header.Version == 2, "packet %d RTP version 2", i)
				c.Check(pkt.Header.Marker == false, "packet %d marker bit false", i)
				c.Check(pkt.Header.PayloadType == streamCfg.PayloadType, "packet %d payload type", i)
				c.Check(pkt.Header.SSRC == streamCfg.SSRC, "packet %d probe SSRC", i)
				c.Check(pkt.Header.SequenceNumber == streamCfg.StartSequence+uint16(i),
					"packet %d RTP seq = %d, got %d", i, streamCfg.StartSequence+uint16(i), pkt.Header.SequenceNumber)
				c.Check(pkt.Header.Padding == true && pkt.Header.PaddingSize == byte(startCfg.PaddingSize),
					"packet %d padding flag/size", i)
				c.Check(wire[len(wire)-1] == byte(startCfg.PaddingSize), "packet %d last byte is padding length", i)

				expectedTS := uint32((uint64(streamCfg.StartTimestamp) +
					uint64(int64(i)*spacing.Nanoseconds()*int64(streamCfg.ClockRate)/int64(time.Second))) & 0xffffffff)
				c.Check(pkt.Header.Timestamp == expectedTS,
					"packet %d timestamp follows clock base: want %d got %d", i, expectedTS, pkt.Header.Timestamp)

				tccRaw := pkt.Header.GetExtension(streamCfg.TWCCExtensionID)
				var tcc rtp.TransportCCExtension
				c.Check(tcc.Unmarshal(tccRaw) == nil, "packet %d carries TWCC extension id %d", i, streamCfg.TWCCExtensionID)
				c.Check(tcc.TransportSequence == uint16(i), "packet %d shared TWCC seq = %d", i, uint16(i))
			}

			cluster := h.bwe.activeProbe
			c.Check(cluster != nil, "cluster still active before feedback")
			if cluster != nil {
				cluster.mu.Lock()
				c.Check(cluster.attempted == 8 && cluster.sent == 8, "cluster counters attempted=8 sent=8")
				c.Check(cluster.nextAttemptAt.Equal(base.Add(time.Duration(8)*spacing)),
					"next due anchored after last attempt + spacing")
				cluster.mu.Unlock()
			}
		}

		// 2. Media keeps FIFO/timestamp; the same tick runs media budget first;
		//    a late wake sends exactly one probe and re-anchors the interval.
		{
			h := newTPHarness(c, newTPScriptedPacer())
			c.Check(h != nil, "scripted harness created")
			if h == nil {
				return
			}
			defer func() { _ = h.bwe.Close() }()

			base := h.clk.Now()
			h.wireMedia(7, 96, 90000, 1)
			h.enableProbe(tpStreamConfig(base))
			startCfg := ProbeStartConfig{TargetBitrate: 1_000_000, PaddingSize: 100, PacketCount: 4, Timeout: time.Hour}
			_, err := h.bwe.StartProbe(startCfg)
			c.Check(err == nil, "StartProbe with scripted pacer: %v", err)
			spacing := tpSpacing(startCfg)

			// Two original media packets queued through the normal media path.
			mediaPayloads := [][]byte{{0x61, 0x01}, {0x62, 0x02}}
			for i, payload := range mediaPayloads {
				_, werr := h.mediaOut.Write(&rtp.Header{
					Version:        2,
					PayloadType:    96,
					SSRC:           7,
					SequenceNumber: uint16(500 + i),       //nolint:gosec // G115
					Timestamp:      uint32(90000 + i*900), //nolint:gosec // G115
				}, payload, nil)
				c.Check(werr == nil, "media write %d queued: %v", i, werr)
			}
			c.Check(h.mediaW.count() == 0, "media stays FIFO-queued until the tick budget step")

			t1 := base.Add(spacing)
			h.clk.Set(t1)
			h.bwe.TickProbe(t1)

			scripted := h.pacer.(*tpScriptedPacer)
			tail := scripted.eventTail()
			c.Check(len(tail) == 2 && tail[0] == "media-budget" && tail[1] == "probe-write",
				"tick runs media budget before one probe attempt, events=%v", tail)
			c.Check(h.mediaW.count() == 2, "media budget flushed both queued media packets")
			c.Check(h.probeW.count() == 2, "probe packet 2 sent in the same tick")

			mediaWires := h.mediaW.wireSnapshot()
			for i, wire := range mediaWires {
				pkt := tpParseWire(c, wire)
				if pkt == nil {
					continue
				}
				c.Check(pkt.Header.SequenceNumber == uint16(500+i), "media FIFO seq %d preserved", 500+i)
				c.Check(pkt.Header.Timestamp == uint32(90000+i*900), "media own timestamp preserved: %d", pkt.Header.Timestamp)
				c.Check(string(pkt.Payload) == string(mediaPayloads[i]), "media payload %d intact", i)
				var tcc rtp.TransportCCExtension
				c.Check(tcc.Unmarshal(pkt.Header.GetExtension(1)) == nil, "media packet %d got shared TWCC ext", i)
			}
			// Media consumed TWCC sequences 1 and 2 (first probe took 0).
			mediaPKT0 := tpParseWire(c, mediaWires[0])
			var mediaTCC rtp.TransportCCExtension
			_ = mediaTCC.Unmarshal(mediaPKT0.Header.GetExtension(1))
			c.Check(mediaTCC.TransportSequence == 1, "media TWCC seq follows shared counter, got %d", mediaTCC.TransportSequence)

			// Very late wake: only one probe, interval re-anchored at this attempt.
			late := base.Add(10 * spacing)
			h.clk.Set(late)
			h.bwe.TickProbe(late)
			c.Check(h.probeW.count() == 3, "late wake sends exactly one probe, count=%d", h.probeW.count())
			cluster := h.bwe.activeProbe
			cluster.mu.Lock()
			c.Check(cluster.nextAttemptAt.Equal(late.Add(spacing)), "interval re-anchored at actual late attempt")
			cluster.mu.Unlock()

			// On the new cadence the last packet goes out.
			t4 := late.Add(spacing)
			h.clk.Set(t4)
			h.bwe.TickProbe(t4)
			c.Check(h.probeW.count() == 4, "final probe sent on re-anchored cadence")
			h.bwe.TickProbe(t4.Add(spacing))
			c.Check(h.probeW.count() == 4, "no catch-up burst after planned count exhausted")
		}

		// 3. RTP timestamp wrap and TWCC crossing 65535/0 with expanded identity.
		{
			h := newTPHarness(c, NewNoOpPacer())
			c.Check(h != nil, "wrap harness created")
			if h == nil {
				return
			}
			defer func() { _ = h.bwe.Close() }()

			tpAdvanceHEICounter(c, h.hei, 65534)

			base := h.clk.Now()
			streamCfg := ProbeStreamConfig{
				SSRC:            5252,
				PayloadType:     101,
				ClockRate:       90000,
				StartSequence:   65535,
				StartTimestamp:  math.MaxUint32 - 100,
				StartTime:       base,
				TWCCExtensionID: 2,
			}
			h.enableProbe(streamCfg)
			startCfg := ProbeStartConfig{
				TargetBitrate: 16800, // wire=21 -> spacing exactly 10ms
				PaddingSize:   1,
				PacketCount:   4,
				Timeout:       time.Minute,
			}
			c.Check(tpSpacing(startCfg) == 10*time.Millisecond, "wrap spacing = 10ms, got %v", tpSpacing(startCfg))
			id, err := h.bwe.StartProbe(startCfg)
			c.Check(err == nil, "wrap cluster start: %v", err)
			h.driveAllTicks(startCfg)

			wires := h.probeW.wireSnapshot()
			wantRTP := []uint16{65535, 0, 1, 2}
			wantTWCC := []uint16{65534, 65535, 0, 1}
			wantTS := []uint32{
				math.MaxUint32 - 100,
				799, // (2^32-1-100 + 900) mod 2^32
				1699,
				2599,
			}
			for i, wire := range wires {
				pkt := tpParseWire(c, wire)
				if pkt == nil {
					continue
				}
				c.Check(pkt.Header.SequenceNumber == wantRTP[i], "RTP seq wrap [%d] got %d", i, pkt.Header.SequenceNumber)
				c.Check(pkt.Header.Timestamp == wantTS[i], "RTP clock wrap [%d] want %d got %d", i, wantTS[i], pkt.Header.Timestamp)
				var tcc rtp.TransportCCExtension
				c.Check(tcc.Unmarshal(pkt.Header.GetExtension(2)) == nil, "TWCC ext parse [%d]", i)
				c.Check(tcc.TransportSequence == wantTWCC[i], "TWCC cross-zero [%d] want %d got %d", i, wantTWCC[i], tcc.TransportSequence)
				c.Check(len(wire) == 21, "padding=1 wire length 21, got %d", len(wire))
				c.Check(wire[len(wire)-1] == 1, "single padding byte is its length")
			}

			cluster := h.bwe.activeProbe
			c.Check(cluster != nil, "wrap cluster active for expansion check")
			if cluster != nil {
				cluster.mu.Lock()
				wantExp := []uint32{65534, 65535, 65536, 65537}
				for i, pkt := range cluster.packets {
					c.Check(pkt.twccExp == wantExp[i], "expanded TWCC identity [%d] want %d got %d", i, wantExp[i], pkt.twccExp)
				}
				cluster.mu.Unlock()
			}

			// Feedback spanning the wrap decodes and completes the cluster.
			tpSendTWCC(c, h.bwe, 5252, 65534, 10, []tpFBRun{{
				symbol: rtcp.TypeTCCPacketReceivedSmallDelta,
				count:  4,
				deltas: tpSmallDeltas(4, 1000),
			}})
			res := h.bwe.GetProbeResult()
			c.Check(res != nil && res.ID == id && res.Status == ProbeStatusSuccess && res.ReceivedPackets == 4,
				"cross-zero feedback completes cluster: %+v", res)
		}

		// 4. Writer errors and short writes consume RTP/TWCC identities but are
		//    not recorded as sent; the cluster finishes as timeout here.
		{
			h := newTPHarness(c, NewNoOpPacer())
			c.Check(h != nil, "fault harness created")
			if h == nil {
				return
			}
			defer func() { _ = h.bwe.Close() }()

			base := h.clk.Now()
			streamCfg := ProbeStreamConfig{
				SSRC: 6262, PayloadType: 102, ClockRate: 48000,
				StartSequence: 200, StartTimestamp: 7, StartTime: base, TWCCExtensionID: 3,
			}
			h.enableProbe(streamCfg)
			startCfg := ProbeStartConfig{TargetBitrate: 1_000_000, PaddingSize: 50, PacketCount: 8, Timeout: time.Hour}
			h.probeW.failRTP[202] = errors.New("injected writer failure")
			h.probeW.shortRTP[205] = 60 // complete wire would be 70 bytes
			_, err := h.bwe.StartProbe(startCfg)
			c.Check(err == nil, "fault cluster start: %v", err)
			h.driveAllTicks(startCfg)

			c.Check(h.probeW.count() == 8, "every attempt reached the writer including faults, calls=%d", h.probeW.count())
			wires := h.probeW.wireSnapshot()
			gotSeqs := make([]uint16, len(wires))
			for i, wire := range wires {
				pkt := tpParseWire(c, wire)
				if pkt != nil {
					gotSeqs[i] = pkt.Header.SequenceNumber
				}
			}
			wantSeqs := []uint16{200, 201, 202, 203, 204, 205, 206, 207}
			c.Check(fmtSliceEqual(gotSeqs, wantSeqs), "failed writes do not roll back RTP sequence: %v", gotSeqs)

			cluster := h.bwe.activeProbe
			c.Check(cluster != nil, "fault cluster active")
			if cluster != nil {
				cluster.mu.Lock()
				c.Check(cluster.attempted == 8, "attempted=8 got %d", cluster.attempted)
				c.Check(cluster.sent == 6, "error+short write excluded from sent: %d", cluster.sent)
				c.Check(len(cluster.packets) == 6, "six recorded packets")
				cluster.mu.Unlock()
			}
			h.bwe.probeMu.Lock()
			c.Check(len(h.bwe.probeSeqKnown) == 8, "all eight TWCC identities known to probe path, got %d", len(h.bwe.probeSeqKnown))
			h.bwe.probeMu.Unlock()

			deadlineTick := base.Add(time.Hour + time.Second)
			h.clk.Set(deadlineTick)
			h.bwe.TickProbe(deadlineTick)
			res := h.bwe.GetProbeResult()
			c.Check(res != nil && res.Status == ProbeStatusTimeout && res.Attempted == 8 && res.SentPackets == 6,
				"fault cluster times out with counts: %+v", res)
		}
	})
}

// TestProbeFeedback covers TWCC decode accumulation: split/overlap/duplicate
// reports, loss-then-recovery, thresholds, span guards and rate math.
func TestProbeFeedback(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// 1. Exact rate math with one consolidated report; probe ACKs stay out
		//    of the GCC target/loss samples.
		{
			h := newTPHarness(c, NewNoOpPacer())
			c.Check(h != nil, "rate harness created")
			if h == nil {
				return
			}
			defer func() { _ = h.bwe.Close() }()

			base := h.clk.Now()
			h.enableProbe(tpStreamConfig(base))
			startCfg := tpStartConfig() // N=8, W=120, target=1Mbps, spacing=960us
			id, err := h.bwe.StartProbe(startCfg)
			c.Check(err == nil, "rate cluster start: %v", err)
			h.driveAllTicks(startCfg)

			tpSendTWCC(c, h.bwe, 4242, 0, 10, []tpFBRun{{
				symbol: rtcp.TypeTCCPacketReceivedSmallDelta,
				count:  8,
				deltas: tpSmallDeltas(8, 1000), // 1ms arrival gaps
			}})

			res := h.bwe.GetProbeResult()
			c.Check(res != nil, "success result published")
			if res != nil {
				c.Check(res.ID == id && res.Status == ProbeStatusSuccess, "result id/status: %+v", res)
				c.Check(res.PlannedPackets == 8 && res.Attempted == 8, "counts planned/attempted")
				c.Check(res.SentPackets == 8 && res.ReceivedPackets == 8, "sent/received = 8")
				c.Check(res.SendBitrate == 1_000_000, "sendRate exact 1Mbps, got %d", res.SendBitrate)
				c.Check(res.ReceiveBitrate == 960_000, "receiveRate exact 960kbps, got %d", res.ReceiveBitrate)
				c.Check(res.Bitrate == 960_000, "effective takes the min, got %d", res.Bitrate)
				c.Check(!res.StartedAt.IsZero() && res.FinishedAt.After(res.StartedAt), "timestamps set")
			}
			stats := h.bwe.GetStats()
			probeStat, ok := stats["probe"].(*ProbeResult)
			c.Check(ok && probeStat != nil && probeStat.ID == id, "GetStats exposes latest probe result")
			c.Check(h.bwe.GetTargetBitrate() == latestBitrate, "probe result does not change GCC target: %d", h.bwe.GetTargetBitrate())
			h.bwe.lossController.lock.Lock()
			c.Check(h.bwe.lossController.averageLoss == 0, "probe ACKs do not feed loss samples")
			h.bwe.lossController.lock.Unlock()
		}

		// 2. Split + overlapping + duplicate reports accumulate unique first
		//    receptions and keep the earliest arrival.
		{
			h := newTPHarness(c, NewNoOpPacer())
			c.Check(h != nil, "split harness created")
			if h == nil {
				return
			}
			defer func() { _ = h.bwe.Close() }()

			base := h.clk.Now()
			h.enableProbe(tpStreamConfig(base))
			startCfg := tpStartConfig() // threshold ceil(0.8*8)=7
			_, err := h.bwe.StartProbe(startCfg)
			c.Check(err == nil, "split cluster start: %v", err)
			h.driveAllTicks(startCfg)

			// Report A: sequences 0..3 received.
			tpSendTWCC(c, h.bwe, 4242, 0, 10, []tpFBRun{{
				symbol: rtcp.TypeTCCPacketReceivedSmallDelta, count: 4, deltas: tpSmallDeltas(4, 1000),
			}})
			c.Check(h.bwe.GetProbeResult() == nil, "threshold 7 not reached after 4 receipts")
			h.bwe.probeMu.Lock()
			c.Check(h.bwe.activeProbe != nil, "cluster still active after partial feedback")
			h.bwe.probeMu.Unlock()

			// Report B overlaps 2..3 and adds 4..5 (deltas would place 2/3
			// earlier on the report's own timeline; first reception wins).
			tpSendTWCC(c, h.bwe, 4242, 2, 10, []tpFBRun{{
				symbol: rtcp.TypeTCCPacketReceivedSmallDelta, count: 4, deltas: tpSmallDeltas(4, 2000),
			}})
			cluster := h.bwe.activeProbe
			c.Check(cluster != nil, "cluster active after overlap report")
			if cluster != nil {
				cluster.mu.Lock()
				c.Check(cluster.received == 6, "unique received after overlap = 6, got %d", cluster.received)
				pkt2 := cluster.byTwcc[2]
				c.Check(pkt2 != nil && pkt2.received, "seq 2 recorded")
				// Report A marked seq2 after 3 x 1000us from ref base.
				refBase := time.Time{}.Add(10 * 64 * time.Millisecond)
				wantArrival := refBase.Add(3 * time.Millisecond)
				c.Check(pkt2.arrival.Equal(wantArrival), "first arrival kept on overlap: want %v got %v", wantArrival, pkt2.arrival)
				cluster.mu.Unlock()
			}

			// Report C covers 4..7, overlapping 4..5 -> reaches threshold 7+
			// and all 8 unique.
			tpSendTWCC(c, h.bwe, 4242, 4, 10, []tpFBRun{{
				symbol: rtcp.TypeTCCPacketReceivedSmallDelta, count: 4, deltas: tpSmallDeltas(4, 1000),
			}})
			res := h.bwe.GetProbeResult()
			c.Check(res != nil && res.Status == ProbeStatusSuccess && res.ReceivedPackets == 8,
				"split/overlap reports complete with 8 unique: %+v", res)

			// Duplicate of report A after publication changes nothing.
			tpSendTWCC(c, h.bwe, 4242, 0, 10, []tpFBRun{{
				symbol: rtcp.TypeTCCPacketReceivedSmallDelta, count: 4, deltas: tpSmallDeltas(4, 1000),
			}})
			resAfterDup := h.bwe.GetProbeResult()
			c.Check(resAfterDup != nil && resAfterDup.ID == res.ID && resAfterDup.ReceivedPackets == 8,
				"duplicate reports do not recount or rewrite result")
		}

		// 3. Not-received reports do not lose packets; a later received report
		//   补报 fills them; a later loss report after success is ignored.
		{
			h := newTPHarness(c, NewNoOpPacer())
			c.Check(h != nil, "recovery harness created")
			if h == nil {
				return
			}
			defer func() { _ = h.bwe.Close() }()

			base := h.clk.Now()
			h.enableProbe(tpStreamConfig(base))
			startCfg := ProbeStartConfig{TargetBitrate: 1_000_000, PaddingSize: 100, PacketCount: 5, Timeout: time.Hour} // threshold 4
			id, err := h.bwe.StartProbe(startCfg)
			c.Check(err == nil, "recovery cluster start: %v", err)
			h.driveAllTicks(startCfg)

			// Mixed report: received, lost, received, lost, received -> 3.
			tpSendTWCC(c, h.bwe, 4242, 0, 10, []tpFBRun{
				{symbol: rtcp.TypeTCCPacketReceivedSmallDelta, count: 1, deltas: tpSmallDeltas(1, 1000)},
				{symbol: rtcp.TypeTCCPacketNotReceived, count: 1},
				{symbol: rtcp.TypeTCCPacketReceivedSmallDelta, count: 1, deltas: tpSmallDeltas(1, 1000)},
				{symbol: rtcp.TypeTCCPacketNotReceived, count: 1},
				{symbol: rtcp.TypeTCCPacketReceivedSmallDelta, count: 1, deltas: tpSmallDeltas(1, 1000)},
			})
			c.Check(h.bwe.GetProbeResult() == nil, "3 received < threshold 4, no result")
			cluster := h.bwe.activeProbe
			c.Check(cluster != nil, "cluster active after mixed report")
			if cluster != nil {
				cluster.mu.Lock()
				c.Check(cluster.received == 3, "three first receptions, got %d", cluster.received)
				c.Check(!cluster.byTwcc[1].received && !cluster.byTwcc[3].received, "loss symbols mark nothing received")
				cluster.mu.Unlock()
			}

			// 补报 for sequences 1..3 (1 and 3 were previously lost, 2 is a
			// duplicate): a received run starting at base 1 covers all three.
			tpSendTWCC(c, h.bwe, 4242, 1, 10, []tpFBRun{{
				symbol: rtcp.TypeTCCPacketReceivedSmallDelta, count: 3, deltas: tpSmallDeltas(3, 1000),
			}})
			res := h.bwe.GetProbeResult()
			c.Check(res != nil && res.ID == id && res.Status == ProbeStatusSuccess && res.ReceivedPackets == 5,
				"lost packets recovered by later report: %+v", res)

			// A full not-received report after success must not withdraw.
			tpSendTWCC(c, h.bwe, 4242, 0, 10, []tpFBRun{{
				symbol: rtcp.TypeTCCPacketNotReceived, count: 5,
			}})
			resAfterLoss := h.bwe.GetProbeResult()
			c.Check(resAfterLoss != nil && resAfterLoss.Status == ProbeStatusSuccess && resAfterLoss.ReceivedPackets == 5,
				"later loss status cannot withdraw received packets")
		}

		// 4. Threshold boundaries for N=4, N=6 and N=10.
		{
			cases := []struct {
				n         int
				threshold int
			}{
				{4, 4},
				{6, 5}, // ceil(4.8)
				{10, 8},
			}
			for _, tc := range cases {
				h := newTPHarness(c, NewNoOpPacer())
				c.Check(h != nil, "threshold harness N=%d", tc.n)
				if h == nil {
					continue
				}
				base := h.clk.Now()
				h.enableProbe(tpStreamConfig(base))
				startCfg := ProbeStartConfig{TargetBitrate: 1_000_000, PaddingSize: 100, PacketCount: tc.n, Timeout: time.Hour}
				_, err := h.bwe.StartProbe(startCfg)
				c.Check(err == nil, "N=%d start: %v", tc.n, err)
				h.driveAllTicks(startCfg)

				// Report threshold-1 received packets in one run.
				needBefore := tc.threshold - 1
				tpSendTWCC(c, h.bwe, 4242, 0, 10, []tpFBRun{{
					symbol: rtcp.TypeTCCPacketReceivedSmallDelta, count: uint16(needBefore), //nolint:gosec // G115
					deltas: tpSmallDeltas(needBefore, 1000),
				}})
				c.Check(h.bwe.GetProbeResult() == nil, "N=%d: %d receipts below threshold %d -> no result", tc.n, needBefore, tc.threshold)

				// One more report for the next sequence reaches the threshold.
				tpSendTWCC(c, h.bwe, 4242, uint16(needBefore), 10, []tpFBRun{{ //nolint:gosec // G115
					symbol: rtcp.TypeTCCPacketReceivedSmallDelta, count: 1, deltas: tpSmallDeltas(1, 1000),
				}})
				res := h.bwe.GetProbeResult()
				c.Check(res != nil && res.Status == ProbeStatusSuccess && res.ReceivedPackets == tc.threshold,
					"N=%d publishes at threshold %d, result=%+v", tc.n, tc.threshold, res)
				_ = h.bwe.Close()
			}
		}

		// 5. Zero receive span (identical arrival times) blocks success; the
		//    cluster expires as timeout.
		{
			h := newTPHarness(c, NewNoOpPacer())
			c.Check(h != nil, "zero-span harness created")
			if h == nil {
				return
			}
			defer func() { _ = h.bwe.Close() }()

			base := h.clk.Now()
			h.enableProbe(tpStreamConfig(base))
			startCfg := ProbeStartConfig{TargetBitrate: 1_000_000, PaddingSize: 100, PacketCount: 4, Timeout: 10 * time.Millisecond}
			id, err := h.bwe.StartProbe(startCfg)
			c.Check(err == nil, "zero-span start: %v", err)
			h.driveAllTicks(startCfg)
			// All deltas zero -> all arrivals identical -> receive span 0.
			tpSendTWCC(c, h.bwe, 4242, 0, 10, []tpFBRun{{
				symbol: rtcp.TypeTCCPacketReceivedSmallDelta, count: 4, deltas: tpSmallDeltas(4, 0),
			}})
			c.Check(h.bwe.GetProbeResult() == nil, "zero receive span prevents success")
			deadline := base.Add(11 * time.Millisecond)
			h.clk.Set(deadline)
			h.bwe.TickProbe(deadline)
			res := h.bwe.GetProbeResult()
			c.Check(res != nil && res.ID == id && res.Status == ProbeStatusTimeout, "zero-span cluster times out: %+v", res)
		}
	})
}

// TestProbeLifecycle covers enable/start validation, cancel semantics,
// cancel-from-writer deadlock freedom via explicit signals, timeout boundary,
// new clusters after cancel and late old feedback, Close cleanup and the
// default ticker path.
func TestProbeLifecycle(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		base := time.Unix(1700000000, 0)

		// 1. Configuration and capability validation.
		{
			clk := newTPClock(base)
			bwe, err := NewSendSideBWE(
				SendSideBWEPacer(NewNoOpPacer()),
				SendSideBWEClock(clk.Now),
				SendSideBWEManualProbe(),
			)
			c.Check(err == nil, "validation bwe created: %v", err)
			defer func() { _ = bwe.Close() }()

			_, err = bwe.StartProbe(tpStartConfig())
			c.Check(errors.Is(err, ErrProbeNotEnabled), "StartProbe before enable: %v", err)

			badClock := tpStreamConfig(base)
			badClock.ClockRate = 0
			c.Check(errors.Is(bwe.EnableProbeStream(badClock, &twcc.HeaderExtensionInterceptor{}, newTPMemWriter()), ErrProbeInvalidConfig),
				"ClockRate=0 rejected")

			badExtLow := tpStreamConfig(base)
			badExtLow.TWCCExtensionID = 0
			c.Check(errors.Is(bwe.EnableProbeStream(badExtLow, &twcc.HeaderExtensionInterceptor{}, newTPMemWriter()), ErrProbeInvalidConfig),
				"TWCC ext ID 0 rejected")
			badExtHigh := tpStreamConfig(base)
			badExtHigh.TWCCExtensionID = 15
			c.Check(errors.Is(bwe.EnableProbeStream(badExtHigh, &twcc.HeaderExtensionInterceptor{}, newTPMemWriter()), ErrProbeInvalidConfig),
				"TWCC ext ID 15 rejected")

			good := tpStreamConfig(base)
			c.Check(errors.Is(bwe.EnableProbeStream(good, nil, newTPMemWriter()), ErrProbeMissingBinder), "nil binder rejected")
			c.Check(errors.Is(bwe.EnableProbeStream(good, &twcc.HeaderExtensionInterceptor{}, nil), ErrProbeMissingWriter), "nil writer rejected")

			// Invalid start parameters do not create a cluster.
			cases := []ProbeStartConfig{
				{TargetBitrate: 0, PaddingSize: 100, PacketCount: 8, Timeout: time.Second},
				{TargetBitrate: 1000, PaddingSize: 0, PacketCount: 8, Timeout: time.Second},
				{TargetBitrate: 1000, PaddingSize: 256, PacketCount: 8, Timeout: time.Second},
				{TargetBitrate: 1000, PaddingSize: 100, PacketCount: 3, Timeout: time.Second},
				{TargetBitrate: 1000, PaddingSize: 100, PacketCount: 65, Timeout: time.Second},
				{TargetBitrate: 1000, PaddingSize: 100, PacketCount: 8, Timeout: 0},
			}
			for i, bad := range cases {
				_, err := bwe.StartProbe(bad)
				c.Check(errors.Is(err, ErrProbeInvalidConfig), "bad start config #%d rejected: %v", i, err)
				c.Check(bwe.GetProbeResult() == nil, "bad start config #%d leaves no result", i)
			}

			// SSRC conflict with a registered media stream.
			hei := &twcc.HeaderExtensionInterceptor{}
			mediaInfo := &interceptor.StreamInfo{
				SSRC:                good.SSRC,
				PayloadType:         96,
				ClockRate:           90000,
				RTPHeaderExtensions: []interceptor.RTPHeaderExtension{{URI: transportCCURI, ID: 1}},
			}
			bwe.AddStream(mediaInfo, newTPMemWriter())
			c.Check(errors.Is(bwe.EnableProbeStream(good, hei, newTPMemWriter()), ErrProbeSSRCConflict),
				"probe SSRC conflicting with media rejected")
		}

		// 2. A custom pacer implementing only the original Pacer interface is
		//    accepted for enable but StartProbe returns a clear error; the
		//    existing Pacer implementations still compile and satisfy Pacer.
		{
			pacer := newTPPlainPacer()
			clk := newTPClock(base)
			bwe, err := NewSendSideBWE(
				SendSideBWEPacer(pacer),
				SendSideBWEClock(clk.Now),
				SendSideBWEManualProbe(),
			)
			c.Check(err == nil, "plain-pacer bwe created: %v", err)
			defer func() { _ = bwe.Close() }()

			c.Check(func() bool {
				var _ Pacer = (*tpPlainPacer)(nil)
				var _ Pacer = NewNoOpPacer()
				var _ Pacer = NewLeakyBucketPacer(1000)
				return true
			}(),
				"existing Pacer implementations still satisfy the unchanged interface")

			cfg := tpStreamConfig(base)
			c.Check(bwe.EnableProbeStream(cfg, &twcc.HeaderExtensionInterceptor{}, newTPMemWriter()) == nil,
				"enable with unsupported pacer succeeds (capability checked at start)")
			_, err = bwe.StartProbe(tpStartConfig())
			c.Check(errors.Is(err, ErrProbePacerUnsupported), "StartProbe on custom pacer without probe support: %v", err)
			c.Check(bwe.GetProbeResult() == nil, "failed start publishes no result")
			_, err = bwe.CancelProbe()
			c.Check(errors.Is(err, ErrProbeNoActiveCluster), "cancel with no cluster: %v", err)
		}

		// 3. Double start fails and preserves the running cluster; cancel
		//    publishes and a second cancel reports no active cluster.
		{
			h := newTPHarness(c, NewNoOpPacer())
			c.Check(h != nil, "lifecycle harness created")
			if h == nil {
				return
			}
			defer func() { _ = h.bwe.Close() }()

			h.enableProbe(tpStreamConfig(h.clk.Now()))
			id1, err := h.bwe.StartProbe(tpStartConfig())
			c.Check(err == nil && id1 == 1, "first start id=1: %v", err)
			_, err = h.bwe.StartProbe(tpStartConfig())
			c.Check(errors.Is(err, ErrProbeClusterActive), "second concurrent start rejected: %v", err)
			h.bwe.probeMu.Lock()
			c.Check(h.bwe.activeProbe != nil && h.bwe.activeProbe.id == id1, "old cluster state preserved")
			h.bwe.probeMu.Unlock()

			cancelRes, err := h.bwe.CancelProbe()
			c.Check(err == nil && cancelRes != nil && cancelRes.Status == ProbeStatusCanceled && cancelRes.ID == id1,
				"cancel publishes canceled result: %+v err=%v", cancelRes, err)
			c.Check(cancelRes.Attempted == 1 && cancelRes.SentPackets == 1, "cancel result counts first packet: %+v", cancelRes)
			_, err = h.bwe.CancelProbe()
			c.Check(errors.Is(err, ErrProbeNoActiveCluster), "double cancel errors: %v", err)
		}

		// 4. Cancel then a new cluster; late reports for the old cluster never
		//    attach to the new one.
		{
			h := newTPHarness(c, NewNoOpPacer())
			c.Check(h != nil, "new-cluster harness created")
			if h == nil {
				return
			}
			defer func() { _ = h.bwe.Close() }()

			h.enableProbe(tpStreamConfig(h.clk.Now()))
			startA := ProbeStartConfig{TargetBitrate: 1_000_000, PaddingSize: 50, PacketCount: 4, Timeout: time.Minute}
			idA, err := h.bwe.StartProbe(startA)
			c.Check(err == nil, "cluster A start: %v", err)
			h.driveAllTicks(startA)
			resA, err := h.bwe.CancelProbe()
			c.Check(err == nil && resA.Status == ProbeStatusCanceled && resA.ID == idA && resA.Attempted == 4 && resA.SentPackets == 4,
				"cluster A canceled after all attempts: %+v", resA)

			startB := ProbeStartConfig{TargetBitrate: 500_000, PaddingSize: 80, PacketCount: 4, Timeout: time.Minute}
			idB, err := h.bwe.StartProbe(startB)
			c.Check(err == nil && idB == idA+1, "cluster B gets a new id: idA=%d idB=%d err=%v", idA, idB, err)
			h.driveAllTicks(startB)

			// Late feedback for A's TWCC sequences 0..3 (B owns 4..7 on the
			// shared counter).
			tpSendTWCC(c, h.bwe, 4242, 0, 10, []tpFBRun{{
				symbol: rtcp.TypeTCCPacketReceivedSmallDelta, count: 4, deltas: tpSmallDeltas(4, 1000),
			}})
			h.bwe.probeMu.Lock()
			active := h.bwe.activeProbe
			h.bwe.probeMu.Unlock()
			c.Check(active != nil && active.received == 0, "late old report does not reach new cluster, received=%d", active.received)
			latest := h.bwe.GetProbeResult()
			c.Check(latest != nil && latest.ID == idA && latest.Status == ProbeStatusCanceled, "latest result still A before B completes")

			// B's own feedback (base 4) completes B.
			tpSendTWCC(c, h.bwe, 4242, 4, 10, []tpFBRun{{
				symbol: rtcp.TypeTCCPacketReceivedSmallDelta, count: 4, deltas: tpSmallDeltas(4, 1000),
			}})
			resB := h.bwe.GetProbeResult()
			c.Check(resB != nil && resB.ID == idB && resB.Status == ProbeStatusSuccess && resB.ReceivedPackets == 4,
				"new cluster B succeeds: %+v", resB)

			// Another late old report after B finished cannot modify B.
			tpSendTWCC(c, h.bwe, 4242, 0, 11, []tpFBRun{{
				symbol: rtcp.TypeTCCPacketReceivedSmallDelta, count: 4, deltas: tpSmallDeltas(4, 1000),
			}})
			resBAfter := h.bwe.GetProbeResult()
			c.Check(resBAfter != nil && resBAfter.ID == idB && resBAfter.ReceivedPackets == 4 && resBAfter.Status == ProbeStatusSuccess,
				"late old report after new cluster result ignored")
		}

		// 5. Cancel from inside a writer callback must not deadlock. Explicit
		//    channels establish ordering; no sleep-based ordering.
		{
			clk := newTPClock(base)
			bwe, err := NewSendSideBWE(
				SendSideBWEPacer(NewNoOpPacer()),
				SendSideBWEClock(clk.Now),
				SendSideBWEManualProbe(),
			)
			c.Check(err == nil, "deadlock-test bwe created: %v", err)
			cw := &tpCancelWriter{
				blockSeq: 1001, // second probe RTP sequence (first is 1000)
				entered:  make(chan struct{}, 1),
				release:  make(chan struct{}),
				result:   make(chan *ProbeResult, 1),
				bwe:      bwe,
			}
			streamCfg := ProbeStreamConfig{
				SSRC: 777, PayloadType: 101, ClockRate: 48000,
				StartSequence: 1000, StartTimestamp: 1, StartTime: base, TWCCExtensionID: 3,
			}
			c.Check(bwe.EnableProbeStream(streamCfg, &twcc.HeaderExtensionInterceptor{}, cw) == nil, "deadlock-test enable")
			startCfg := ProbeStartConfig{TargetBitrate: 1_000_000, PaddingSize: 100, PacketCount: 4, Timeout: time.Minute}
			id, err := bwe.StartProbe(startCfg)
			c.Check(err == nil && id == 1, "deadlock-test start: %v", err)
			c.Check(cw.callCount() == 1, "first packet written before blocked second, calls=%d", cw.callCount())

			t1 := base.Add(tpSpacing(startCfg))
			clk.Set(t1)
			tickDone := make(chan struct{})
			go func() {
				bwe.TickProbe(t1)
				close(tickDone)
			}()

			select {
			case <-cw.entered:
				c.Check(true, "blocked writer callback signaled entry")
			case <-time.After(5 * time.Second):
				c.Check(false, "blocked writer callback was never entered")
				_ = bwe.Close()

				return
			}
			close(cw.release)

			var cancelled *ProbeResult
			select {
			case cancelled = <-cw.result:
				c.Check(cancelled != nil && cancelled.Status == ProbeStatusCanceled,
					"CancelProbe inside writer returned promptly: %+v", cancelled)
			case <-time.After(5 * time.Second):
				c.Check(false, "CancelProbe deadlocked while holding the writer call")
			}
			select {
			case <-tickDone:
				c.Check(true, "TickProbe returned after the writer completed")
			case <-time.After(5 * time.Second):
				c.Check(false, "TickProbe did not return (possible lock deadlock)")
			}

			res := bwe.GetProbeResult()
			c.Check(res != nil && res.Status == ProbeStatusCanceled && res.ID == id, "cancel result published")
			if res != nil {
				c.Check(res.Attempted == 2, "in-flight attempt counted: attempted=%d", res.Attempted)
				c.Check(res.SentPackets == 1, "late completion after cancel cannot modify result: sent=%d", res.SentPackets)
			}
			c.Check(bwe.Close() == nil, "deadlock-test Close")
		}

		// 6. Timeout boundary: at now == start+timeout no packet is sent and
		//    late feedback cannot publish success.
		{
			h := newTPHarness(c, NewNoOpPacer())
			c.Check(h != nil, "timeout harness created")
			if h == nil {
				return
			}
			// Own close below; do not use the harness defer.
			base := h.clk.Now()
			h.enableProbe(tpStreamConfig(base))
			startCfg := ProbeStartConfig{TargetBitrate: 1_000_000, PaddingSize: 100, PacketCount: 4, Timeout: 5 * time.Millisecond}
			id, err := h.bwe.StartProbe(startCfg)
			c.Check(err == nil, "timeout cluster start: %v", err)

			t1 := base.Add(time.Millisecond) // due (spacing 960us) -> packet 2
			h.clk.Set(t1)
			h.bwe.TickProbe(t1)
			c.Check(h.probeW.count() == 2, "packet 2 sent before deadline, count=%d", h.probeW.count())

			deadline := base.Add(5 * time.Millisecond) // exactly the boundary
			h.clk.Set(deadline)
			h.bwe.TickProbe(deadline)
			res := h.bwe.GetProbeResult()
			c.Check(res != nil && res.ID == id && res.Status == ProbeStatusTimeout, "exact deadline terminates timeout: %+v", res)
			c.Check(res.Attempted == 2 && h.probeW.count() == 2, "nothing sent at/after deadline")

			h.clk.Set(base.Add(100 * time.Millisecond))
			tpSendTWCC(c, h.bwe, 4242, 0, 10, []tpFBRun{{
				symbol: rtcp.TypeTCCPacketReceivedSmallDelta, count: 4, deltas: tpSmallDeltas(4, 1000),
			}})
			resLate := h.bwe.GetProbeResult()
			c.Check(resLate != nil && resLate.Status == ProbeStatusTimeout && resLate.ReceivedPackets == 0,
				"late feedback after timeout cannot publish success: %+v", resLate)
			c.Check(h.bwe.Close() == nil, "timeout harness Close")
		}

		// 7. Close releases probe state and keeps the media close convention;
		//    the real LeakyBucketPacer path is used.
		{
			clk := newTPClock(base)
			bwe, err := NewSendSideBWE(
				SendSideBWEPacer(NewLeakyBucketPacer(100000)),
				SendSideBWEClock(clk.Now),
				SendSideBWEManualProbe(),
			)
			c.Check(err == nil, "leaky close bwe created: %v", err)
			w := newTPMemWriter()
			cfg := tpStreamConfig(base)
			c.Check(bwe.EnableProbeStream(cfg, &twcc.HeaderExtensionInterceptor{}, w) == nil, "enable on LeakyBucketPacer")
			_, err = bwe.StartProbe(tpStartConfig())
			c.Check(err == nil, "start on LeakyBucketPacer: %v", err)
			c.Check(bwe.Close() == nil, "Close closes estimator and pacer")
			bwe.probeMu.Lock()
			c.Check(bwe.activeProbe == nil, "in-flight probe records released on Close")
			bwe.probeMu.Unlock()
			_, err = bwe.StartProbe(tpStartConfig())
			c.Check(errors.Is(err, ErrSendSideBWEClosed), "StartProbe after Close: %v", err)
			c.Check(errors.Is(bwe.WriteRTCP(nil, nil), ErrSendSideBWEClosed), "WriteRTCP after Close")
		}

		// 8. Default mode runs the normal ticker goroutine and exercises the
		//    same production scheduling + feedback completion path.
		{
			realBase := time.Now()
			bwe, err := NewSendSideBWE(SendSideBWEPacer(NewNoOpPacer()))
			c.Check(err == nil, "default-ticker bwe created: %v", err)
			w := newTPMemWriter()
			hei := &twcc.HeaderExtensionInterceptor{}
			cfg := ProbeStreamConfig{
				SSRC: 8888, PayloadType: 102, ClockRate: 90000,
				StartSequence: 1, StartTimestamp: 1, StartTime: realBase, TWCCExtensionID: 4,
			}
			c.Check(bwe.EnableProbeStream(cfg, hei, w) == nil, "default-mode enable")
			startCfg := ProbeStartConfig{TargetBitrate: 200_000, PaddingSize: 100, PacketCount: 4, Timeout: 10 * time.Second}
			id, err := bwe.StartProbe(startCfg)
			c.Check(err == nil, "default-mode start: %v", err)

			sentAll := tpWaitFor(c, 3*time.Second, func() bool { return w.count() == 4 })
			c.Check(sentAll, "default ticker sent all 4 probes (count=%d)", w.count())

			tpSendTWCC(c, bwe, 8888, 0, 10, []tpFBRun{{
				symbol: rtcp.TypeTCCPacketReceivedSmallDelta, count: 4, deltas: tpSmallDeltas(4, 1000),
			}})
			published := tpWaitFor(c, 3*time.Second, func() bool {
				r := bwe.GetProbeResult()

				return r != nil && r.ID == id && r.Status == ProbeStatusSuccess
			})
			c.Check(published, "default ticker cluster published success")
			res := bwe.GetProbeResult()
			c.Check(res != nil && res.ReceivedPackets == 4 && res.Bitrate > 0, "default-mode result valid: %+v", res)
			c.Check(bwe.Close() == nil, "default-mode Close")
		}
	})
}

func fmtSliceEqual(a, b []uint16) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}

	return true
}
