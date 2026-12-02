// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package gcc

import (
	"errors"
	"fmt"
	"sync"
	"time"

	"github.com/pion/interceptor"
	"github.com/pion/interceptor/internal/cc"
	"github.com/pion/rtp"
)

// probeTickInterval is the cadence of the default background probe scheduler.
// Manual mode (SendSideBWEManualProbe) drives the same production logic via
// SendSideBWE.TickProbe with an explicit clock.
const probeTickInterval = time.Millisecond

// Probe extension and protocol limits.
const (
	minProbePaddingSize = 1
	maxProbePaddingSize = 255
	minProbePacketCount = 4
	maxProbePacketCount = 64
	minProbeTWCCExtID   = 1
	maxProbeTWCCExtID   = 14
)

// Sentinel errors returned by the probe cluster entry points.
var (
	// ErrProbeNotEnabled is returned when StartProbe is called before
	// EnableProbeStream.
	ErrProbeNotEnabled = errors.New("probe stream is not enabled; call EnableProbeStream first")

	// ErrProbeInvalidConfig is returned when a probe stream or cluster
	// configuration violates the supported ranges.
	ErrProbeInvalidConfig = errors.New("invalid probe configuration")

	// ErrProbeClusterActive is returned when StartProbe is called while a
	// cluster is still in flight. The running cluster is left untouched.
	ErrProbeClusterActive = errors.New("a probe cluster is already active")

	// ErrProbeNoActiveCluster is returned by CancelProbe when no cluster is
	// active.
	ErrProbeNoActiveCluster = errors.New("no active probe cluster")

	// ErrProbePacerUnsupported is returned when the configured Pacer does not
	// implement ProbePacer and therefore cannot send probe clusters.
	ErrProbePacerUnsupported = errors.New("pacer does not support probe clusters: implement ProbePacer")

	// ErrProbeSSRCConflict is returned when the reserved probe SSRC is already
	// used by a media stream registered with the estimator.
	ErrProbeSSRCConflict = errors.New("probe SSRC conflicts with a registered media stream")

	// ErrProbeStreamAlreadyEnabled is returned when EnableProbeStream is called
	// more than once on the same estimator.
	ErrProbeStreamAlreadyEnabled = errors.New("probe stream is already enabled")

	// ErrProbeMissingBinder is returned when no header-extension binder is
	// supplied to EnableProbeStream.
	ErrProbeMissingBinder = errors.New("probe stream requires a header extension binder")

	// ErrProbeMissingWriter is returned when no downstream RTP writer is
	// supplied to EnableProbeStream.
	ErrProbeMissingWriter = errors.New("probe stream requires a downstream RTP writer")
)

// ProbeStatus is the terminal state of a probe cluster.
type ProbeStatus string

const (
	// ProbeStatusSuccess means the reception threshold and positive spans were
	// reached and a result was published.
	ProbeStatusSuccess ProbeStatus = "success"
	// ProbeStatusCanceled means the cluster was canceled through CancelProbe.
	ProbeStatusCanceled ProbeStatus = "canceled"
	// ProbeStatusTimeout means the cluster reached its deadline before
	// publishing a success result.
	ProbeStatusTimeout ProbeStatus = "timeout"
)

// ProbeStreamConfig describes the application-reserved, independent padding
// probe stream. The stream must be negotiated out of band (for example as a
// dedicated SSRC/payload type in the SDP) with a receiver that reports
// transport-wide CC feedback.
type ProbeStreamConfig struct {
	// SSRC is the independent SSRC reserved for probe packets. It must not
	// conflict with any media stream added through AddStream.
	SSRC uint32

	// PayloadType is the reserved RTP payload type used by probe packets.
	PayloadType uint8

	// ClockRate is the RTP timestamp clock rate in ticks per second (Hz),
	// for example 48000 for an audio-style clock or 90000 for video. It must
	// be positive. The probe RTP timestamp is derived from the local time
	// base StartTime using this rate; it never rewrites the media timeline.
	ClockRate uint32

	// StartSequence is the first RTP sequence number of the probe stream. It
	// is consumed once per actual probe attempt, including failed writes, and
	// is never rolled back.
	StartSequence uint16

	// StartTimestamp is the RTP timestamp paired with StartTime.
	StartTimestamp uint32

	// StartTime is the local monotonic time base paired with StartTimestamp.
	StartTime time.Time

	// TWCCExtensionID is the RFC 8285 one-byte header extension ID carrying
	// the transport-wide sequence. It must be in 1..14 and must match the
	// extension negotiated on the shared HeaderExtensionInterceptor.
	TWCCExtensionID uint8
}

func (c ProbeStreamConfig) validate() error {
	if c.ClockRate == 0 {
		return fmt.Errorf("%w: ClockRate must be positive, got 0", ErrProbeInvalidConfig)
	}
	if c.TWCCExtensionID < minProbeTWCCExtID || c.TWCCExtensionID > maxProbeTWCCExtID {
		return fmt.Errorf("%w: TWCCExtensionID must be in %d..%d, got %d",
			ErrProbeInvalidConfig, minProbeTWCCExtID, maxProbeTWCCExtID, c.TWCCExtensionID)
	}
	if c.StartTime.IsZero() {
		return fmt.Errorf("%w: StartTime time base is required", ErrProbeInvalidConfig)
	}

	return nil
}

// ProbeStartConfig are the parameters of a single one-shot padding probe
// cluster.
type ProbeStartConfig struct {
	// TargetBitrate is the pacing target in bits per second used to derive the
	// minimum spacing between adjacent probe attempts. It must be positive.
	TargetBitrate int

	// PaddingSize is the RTP padding length in bytes per probe packet, 1..255.
	// The complete wire length is 20 (12-byte RTP header plus the rounded TWCC
	// extension area) + PaddingSize.
	PaddingSize int

	// PacketCount is the planned number of probe packets, 4..64.
	PacketCount int

	// Timeout bounds the cluster lifetime starting at StartProbe's clock
	// reading. It must be positive. Once now reaches start+timeout no further
	// packet is sent and no success result is published.
	Timeout time.Duration
}

func (c ProbeStartConfig) validate() error {
	if c.TargetBitrate <= 0 {
		return fmt.Errorf("%w: TargetBitrate must be positive, got %d", ErrProbeInvalidConfig, c.TargetBitrate)
	}
	if c.PaddingSize < minProbePaddingSize || c.PaddingSize > maxProbePaddingSize {
		return fmt.Errorf("%w: PaddingSize must be in %d..%d, got %d",
			ErrProbeInvalidConfig, minProbePaddingSize, maxProbePaddingSize, c.PaddingSize)
	}
	if c.PacketCount < minProbePacketCount || c.PacketCount > maxProbePacketCount {
		return fmt.Errorf("%w: PacketCount must be in %d..%d, got %d",
			ErrProbeInvalidConfig, minProbePacketCount, maxProbePacketCount, c.PacketCount)
	}
	if c.Timeout <= 0 {
		return fmt.Errorf("%w: Timeout must be positive, got %v", ErrProbeInvalidConfig, c.Timeout)
	}

	return nil
}

// ProbeResult is the immutable outcome of a finished probe cluster.
type ProbeResult struct {
	// ID is the cluster identifier assigned by SendSideBWE.
	ID uint64

	// Status is one of success, canceled or timeout.
	Status ProbeStatus

	// PlannedPackets is the configured PacketCount.
	PlannedPackets int

	// Attempted is the number of actual send attempts (one RTP sequence each,
	// including attempts whose writer failed or returned a short write).
	Attempted int

	// SentPackets is the number of packets whose write succeeded with at
	// least the complete wire length.
	SentPackets int

	// ReceivedPackets is the number of distinct probe transport sequences
	// with a first valid reception report. Duplicate, overlapping and later
	// loss reports do not change it.
	ReceivedPackets int

	// SendBitrate is the send-span estimate in bit/s (0 for non-success
	// clusters without a usable span).
	SendBitrate int

	// ReceiveBitrate is the receive-span estimate in bit/s.
	ReceiveBitrate int

	// Bitrate is the effective probe estimate: the smaller of SendBitrate and
	// ReceiveBitrate on success, 0 otherwise. It is not applied to the GCC
	// target bitrate.
	Bitrate int

	// StartedAt is the clock reading at cluster start.
	StartedAt time.Time

	// FinishedAt is the clock reading at termination.
	FinishedAt time.Time
}

// ProbeStreamBinder is implemented by the shared
// github.com/pion/interceptor/pkg/twcc.HeaderExtensionInterceptor. Binding the
// probe stream through the same instance as the media streams makes the
// transport-wide sequence counter shared between media and probe egress.
type ProbeStreamBinder interface {
	BindLocalStream(info *interceptor.StreamInfo, writer interceptor.RTPWriter) interceptor.RTPWriter
}

// ProbePacer is the optional Pacer capability required to send probe clusters.
// WriteProbe must deliver one probe packet synchronously through the writer
// registered for its SSRC and return the real write result; the cluster
// scheduler owns timing and relies on the returned length/error.
type ProbePacer interface {
	Pacer
	WriteProbe(header *rtp.Header, payload []byte, attributes interceptor.Attributes) (int, error)
}

// MediaBudgetTicker is an optional capability for clock-driven pacers that
// flush their regular media FIFO during the estimator's shared scheduling
// tick. Pacers with their own media loop (LeakyBucketPacer) do not implement
// it.
type MediaBudgetTicker interface {
	TickMediaBudget(now time.Time)
}

type probeClusterState int

const (
	probeClusterActive probeClusterState = iota
	probeClusterFinished
)

// probePacket keeps the per-packet evidence needed for the result formula and
// for correlating fragmented/overlapping TWCC feedback.
type probePacket struct {
	rtpSeq   uint16
	twccRaw  uint16
	twccExp  uint32 // unwrapped transport sequence identity
	wireLen  int
	sentAt   time.Time
	received bool
	arrival  time.Time
}

// probeCluster is the in-flight cluster state. Its mu guards all mutable
// fields; writer and callback calls are never made while holding it.
type probeCluster struct {
	id        uint64
	stream    ProbeStreamConfig
	cfg       ProbeStartConfig
	wireLen   int
	spacing   time.Duration
	startedAt time.Time
	deadline  time.Time

	mu sync.Mutex

	state         probeClusterState
	result        *ProbeResult
	busy          bool
	nextRTPSeq    uint16
	nextAttemptAt time.Time

	attempted int
	sent      int
	received  int

	sendBytes   int64
	firstSentAt time.Time
	lastSentAt  time.Time
	packets     []*probePacket
	byTwcc      map[uint16]*probePacket
}

func newProbeCluster(id uint64, stream ProbeStreamConfig, cfg ProbeStartConfig, now time.Time) *probeCluster {
	wireLen := rtpFixedHeaderWireSize + cfg.PaddingSize
	spacingNs := (8*int64(wireLen)*int64(time.Second) + int64(cfg.TargetBitrate) - 1) / int64(cfg.TargetBitrate)

	return &probeCluster{
		id:            id,
		stream:        stream,
		cfg:           cfg,
		wireLen:       wireLen,
		spacing:       time.Duration(spacingNs),
		startedAt:     now,
		deadline:      now.Add(cfg.Timeout),
		nextRTPSeq:    stream.StartSequence,
		nextAttemptAt: now,
		byTwcc:        make(map[uint16]*probePacket),
	}
}

// rtpFixedHeaderWireSize is the serialized size of the fixed RTP header (12)
// plus the rounded one-byte TWCC extension area: 4-byte extension header,
// 1-byte extension element header, 2-byte transport sequence and 1 byte of
// alignment padding.
const rtpFixedHeaderWireSize = 20

// rtpTimestampLocked derives the probe RTP timestamp from the paired time
// base using the stream clock rate, wrapped at 32 bits.
func (c *probeCluster) rtpTimestampLocked(attemptAt time.Time) uint32 {
	deltaNs := attemptAt.Sub(c.stream.StartTime).Nanoseconds()
	ticks := deltaNs * int64(c.stream.ClockRate) / int64(time.Second)

	return uint32((uint64(c.stream.StartTimestamp) + uint64(ticks)) & 0xffffffff)
}

// expandTwccLocked unwraps a uint16 transport sequence against the previously
// recorded probe packet. The active cluster identity range stays below 32768,
// so forward uint16 distance is unambiguous across the 65535/0 boundary; the
// identity never wraps a full circle within a cluster.
func (c *probeCluster) expandTwccLocked(raw uint16) uint32 {
	if len(c.packets) == 0 {
		return uint32(raw)
	}
	last := c.packets[len(c.packets)-1].twccRaw
	delta := uint32(uint16(raw - last))

	return c.packets[len(c.packets)-1].twccExp + delta
}

// receptionThreshold returns ceil(0.8 * packetCount), at least 4 by config
// validation.
func receptionThreshold(packetCount int) int {
	return (4*packetCount + 4) / 5 // ceil(4N/5)
}

// computeRatesLocked evaluates the two span-based rates. Caller holds c.mu.
func (c *probeCluster) computeRatesLocked() (sendRate, receiveRate int, sendSpanNs, receiveSpanNs int64) {
	if !c.firstSentAt.IsZero() && c.lastSentAt.After(c.firstSentAt) {
		sendSpanNs = c.lastSentAt.Sub(c.firstSentAt).Nanoseconds()
		lastWire := c.packets[len(c.packets)-1].wireLen
		sendBytes := c.sendBytes - int64(lastWire)
		if sendBytes > 0 && sendSpanNs > 0 {
			sendRate = int(8 * sendBytes * int64(time.Second) / sendSpanNs)
		}
	}

	var recvBytes int64
	var minArrival, maxArrival time.Time
	var earliestWire int
	for _, pkt := range c.packets {
		if !pkt.received || pkt.arrival.IsZero() {
			continue
		}
		recvBytes += int64(pkt.wireLen)
		if minArrival.IsZero() || pkt.arrival.Before(minArrival) {
			minArrival = pkt.arrival
			earliestWire = pkt.wireLen
		}
		if maxArrival.IsZero() || pkt.arrival.After(maxArrival) {
			maxArrival = pkt.arrival
		}
	}
	if !minArrival.IsZero() && maxArrival.After(minArrival) {
		receiveSpanNs = maxArrival.Sub(minArrival).Nanoseconds()
		recvDeduct := recvBytes - int64(earliestWire)
		if recvDeduct > 0 && receiveSpanNs > 0 {
			receiveRate = int(8 * recvDeduct * int64(time.Second) / receiveSpanNs)
		}
	}

	return sendRate, receiveRate, sendSpanNs, receiveSpanNs
}

// buildResultLocked snapshots the cluster counters into a result. Caller
// holds c.mu.
func (c *probeCluster) buildResultLocked(status ProbeStatus, finishedAt time.Time) ProbeResult {
	sendRate, receiveRate, _, _ := c.computeRatesLocked()

	return ProbeResult{
		ID:              c.id,
		Status:          status,
		PlannedPackets:  c.cfg.PacketCount,
		Attempted:       c.attempted,
		SentPackets:     c.sent,
		ReceivedPackets: c.received,
		SendBitrate:     sendRate,
		ReceiveBitrate:  receiveRate,
		Bitrate:         0,
		StartedAt:       c.startedAt,
		FinishedAt:      finishedAt,
	}
}

// buildSuccessLocked validates the success preconditions and builds the
// success result with the effective (minimum) bitrate. Caller holds c.mu.
func (c *probeCluster) buildSuccessLocked(finishedAt time.Time) (ProbeResult, bool) {
	threshold := receptionThreshold(c.cfg.PacketCount)
	if c.received < threshold || c.received < minProbePacketCount {
		return ProbeResult{}, false
	}

	sendRate, receiveRate, sendSpanNs, receiveSpanNs := c.computeRatesLocked()
	if sendSpanNs <= 0 || receiveSpanNs <= 0 || sendRate <= 0 || receiveRate <= 0 {
		return ProbeResult{}, false
	}

	result := c.buildResultLocked(ProbeStatusSuccess, finishedAt)
	result.SendBitrate = sendRate
	result.ReceiveBitrate = receiveRate
	result.Bitrate = min(sendRate, receiveRate)

	return result, true
}

// SendSideBWE probe entry points.

// SendSideBWEClock replaces the clock used by probe start/tick/feedback
// processing. The default is time.Now; tests pass a controlled clock.
func SendSideBWEClock(now func() time.Time) Option {
	return func(e *SendSideBWE) error {
		e.nowFn = now

		return nil
	}
}

// now returns the shared clock used by probe start, ticks and WriteRTCP.
func (e *SendSideBWE) now() time.Time {
	if e.nowFn != nil {
		return e.nowFn()
	}

	return time.Now()
}

// SendSideBWEManualProbe disables the background probe ticker. The caller
// drives the identical production scheduling logic through
// SendSideBWE.TickProbe. With this option no probe goroutine is started.
func SendSideBWEManualProbe() Option {
	return func(e *SendSideBWE) error {
		e.manualProbeTick = true

		return nil
	}
}

// EnableProbeStream reserves the independent padding probe stream. binder is
// the shared HeaderExtensionInterceptor (the same instance used for the media
// streams) that assigns transport-wide sequences; downstream is the final
// RTP writer that receives the marshaled probe packets. The probe stream is
// disabled by default until this method succeeds.
func (e *SendSideBWE) EnableProbeStream(
	cfg ProbeStreamConfig,
	binder ProbeStreamBinder,
	downstream interceptor.RTPWriter,
) error {
	if e.isClosed() {
		return ErrSendSideBWEClosed
	}
	if err := cfg.validate(); err != nil {
		return err
	}
	if binder == nil {
		return ErrProbeMissingBinder
	}
	if downstream == nil {
		return ErrProbeMissingWriter
	}

	e.lock.Lock()
	if _, conflict := e.mediaSSRCs[cfg.SSRC]; conflict {
		e.lock.Unlock()

		return fmt.Errorf("%w: ssrc=%d", ErrProbeSSRCConflict, cfg.SSRC)
	}
	e.lock.Unlock()

	e.probeMu.Lock()
	defer e.probeMu.Unlock()
	if e.probeCfg != nil {
		return ErrProbeStreamAlreadyEnabled
	}
	if e.probeSeqKnown == nil {
		e.probeSeqKnown = make(map[uint16]struct{})
	}

	// Register the probe SSRC with the pacer. The registered closure mirrors
	// AddStream: it records the TWCC send history (so WriteRTCP can decode
	// feedback against the shared FeedbackAdapter) and then hands the packet
	// to the application downstream writer. The header already carries the
	// TWCC extension because the shared binder wraps this entry.
	e.pacer.AddStream(cfg.SSRC, interceptor.RTPWriterFunc(
		func(header *rtp.Header, payload []byte, attributes interceptor.Attributes) (int, error) {
			if attributes == nil {
				attributes = make(interceptor.Attributes)
			}
			attributes.Set(cc.TwccExtensionAttributesKey, cfg.TWCCExtensionID)
			if err := e.feedbackAdapter.OnSent(e.now(), header, len(payload), attributes); err != nil {
				return 0, err
			}

			return downstream.Write(header, payload, attributes)
		},
	))

	info := &interceptor.StreamInfo{
		SSRC:        cfg.SSRC,
		PayloadType: cfg.PayloadType,
		ClockRate:   cfg.ClockRate,
		RTPHeaderExtensions: []interceptor.RTPHeaderExtension{
			{URI: transportCCURI, ID: int(cfg.TWCCExtensionID)},
		},
	}

	// The scheduler calls the binder-bound egress; the binder assigns the
	// shared transport sequence before the packet reaches the pacer's
	// synchronous probe path.
	probeEntry := interceptor.RTPWriterFunc(
		func(header *rtp.Header, payload []byte, attributes interceptor.Attributes) (int, error) {
			probePacer, ok := e.pacer.(ProbePacer)
			if !ok {
				return 0, fmt.Errorf("%w: %T", ErrProbePacerUnsupported, e.pacer)
			}

			return probePacer.WriteProbe(header, payload, attributes)
		},
	)
	e.probeEgress = binder.BindLocalStream(info, probeEntry)

	cfgCopy := cfg
	e.probeCfg = &cfgCopy

	return nil
}

// StartProbe begins a one-shot padding probe cluster. The first packet is sent
// immediately using the estimator clock; later attempts are paced with the
// configured minimum spacing and at most one packet per TickProbe call.
//
// It returns the cluster ID. Invalid configuration or an already active
// cluster leaves all existing state untouched.
func (e *SendSideBWE) StartProbe(cfg ProbeStartConfig) (uint64, error) {
	if e.isClosed() {
		return 0, ErrSendSideBWEClosed
	}
	if err := cfg.validate(); err != nil {
		return 0, err
	}

	e.probeMu.Lock()
	stream := e.probeCfg
	if stream == nil {
		e.probeMu.Unlock()

		return 0, ErrProbeNotEnabled
	}
	if _, ok := e.pacer.(ProbePacer); !ok {
		e.probeMu.Unlock()

		return 0, fmt.Errorf("%w: %T", ErrProbePacerUnsupported, e.pacer)
	}
	if e.activeProbe != nil {
		e.probeMu.Unlock()

		return 0, ErrProbeClusterActive
	}
	now := e.now()
	e.nextProbeID++
	cluster := newProbeCluster(e.nextProbeID, *stream, cfg, now)
	e.activeProbe = cluster
	e.probeMu.Unlock()

	// Default mode starts the normal ticker on first use; manual mode drives
	// TickProbe directly and never spawns this goroutine.
	if !e.manualProbeTick {
		e.probeLoopOnce.Do(func() { go e.probeLoop() })
	}

	// The first packet goes out at start time.
	e.probeAttempt(cluster, now)
	e.maybeCompleteProbe(cluster, now)

	return cluster.id, nil
}

// CancelProbe cancels the active cluster and publishes its canceled result.
// It returns the published result. No writer or callback is invoked while
// holding cluster state locks.
func (e *SendSideBWE) CancelProbe() (*ProbeResult, error) {
	e.probeMu.Lock()
	cluster := e.activeProbe
	if cluster == nil {
		e.probeMu.Unlock()

		return nil, ErrProbeNoActiveCluster
	}

	cluster.mu.Lock()
	if cluster.state != probeClusterActive {
		result := cluster.result
		cluster.mu.Unlock()
		e.probeMu.Unlock()
		if result != nil {
			copyResult := *result

			return &copyResult, nil
		}

		return nil, ErrProbeNoActiveCluster
	}

	result := cluster.buildResultLocked(ProbeStatusCanceled, e.now())
	cluster.result = &result
	cluster.state = probeClusterFinished
	e.activeProbe = nil
	e.lastProbeResult = cluster.result
	cluster.mu.Unlock()
	e.probeMu.Unlock()

	copyResult := result

	return &copyResult, nil
}

// GetProbeResult returns a copy of the most recently finished probe cluster
// result, or nil if no cluster has finished yet. The result is never updated
// after publication.
func (e *SendSideBWE) GetProbeResult() *ProbeResult {
	e.probeMu.Lock()
	defer e.probeMu.Unlock()

	if e.lastProbeResult == nil {
		return nil
	}
	result := *e.lastProbeResult

	return &result
}

// TickProbe drives one production scheduling step at the given clock time.
// The default background ticker calls this same method; manual test clocks
// call it directly. First the regular media budget step runs (for clock
// driven pacers implementing MediaBudgetTicker), then at most one due probe
// packet is attempted.
func (e *SendSideBWE) TickProbe(now time.Time) {
	if e.isClosed() {
		return
	}
	if budgetPacer, ok := e.pacer.(MediaBudgetTicker); ok && e.pacer != nil {
		budgetPacer.TickMediaBudget(now)
	}
	e.probeTick(now)
}

// probeLoop is the default background tick source. It never runs in manual
// mode.
func (e *SendSideBWE) probeLoop() {
	ticker := time.NewTicker(probeTickInterval)
	defer ticker.Stop()

	for {
		select {
		case <-e.close:
			return
		case now := <-ticker.C:
			e.TickProbe(now)
		}
	}
}

func (e *SendSideBWE) probeTick(now time.Time) {
	e.probeMu.Lock()
	cluster := e.activeProbe
	e.probeMu.Unlock()
	if cluster == nil {
		return
	}

	// Deadline boundary: now reaching start+timeout stops all sending and
	// all success publication.
	if !now.Before(cluster.deadline) {
		e.finishProbeTimeout(cluster, now)

		return
	}

	cluster.mu.Lock()
	active := cluster.state == probeClusterActive
	due := !now.Before(cluster.nextAttemptAt)
	cluster.mu.Unlock()
	if !active || !due {
		return
	}

	e.probeAttempt(cluster, now)
	e.maybeCompleteProbe(cluster, now)
}

// probeAttempt performs exactly one probe send attempt. The RTP sequence is
// consumed here, before the writer call, and is never rolled back. Cluster
// locks are released around the writer call so a writer callback (for example
// one that cancels the cluster) cannot deadlock.
func (e *SendSideBWE) probeAttempt(cluster *probeCluster, attemptAt time.Time) {
	cluster.mu.Lock()
	if cluster.state != probeClusterActive || cluster.busy {
		cluster.mu.Unlock()

		return
	}
	if cluster.attempted >= cluster.cfg.PacketCount {
		// All planned attempts are done; later ticks must not send extras.
		cluster.mu.Unlock()

		return
	}
	cluster.busy = true
	rtpSeq := cluster.nextRTPSeq
	cluster.nextRTPSeq++
	cluster.attempted++
	// The next spacing is anchored to this actual attempt time, so late
	// wake-ups never catch up by bursting.
	cluster.nextAttemptAt = attemptAt.Add(cluster.spacing)
	timestamp := cluster.rtpTimestampLocked(attemptAt)
	header := &rtp.Header{
		Version:        2,
		PayloadType:    cluster.stream.PayloadType,
		Marker:         false,
		Padding:        true,
		PaddingSize:    byte(cluster.cfg.PaddingSize), //nolint:gosec // G115: validated 1..255
		SequenceNumber: rtpSeq,
		Timestamp:      timestamp,
		SSRC:           cluster.stream.SSRC,
	}
	extID := cluster.stream.TWCCExtensionID
	egress := e.probeEgress
	cluster.mu.Unlock()

	n, writeErr := egress.Write(header, nil, nil)

	rawSeq, rawOK := readTransportSequence(header, extID)
	if rawOK {
		e.addKnownProbeSeq(rawSeq)
	}

	cluster.mu.Lock()
	defer cluster.mu.Unlock()
	cluster.busy = false

	// If the cluster terminated while the writer call was in flight, its late
	// completion must not modify the published result or a new cluster.
	if cluster.state != probeClusterActive {
		return
	}
	// A writer error or a short write means the packet is not recorded as
	// sent. The RTP sequence and attempt count remain consumed.
	if writeErr != nil || n < cluster.wireLen || !rawOK {
		return
	}

	pkt := &probePacket{
		rtpSeq:  rtpSeq,
		twccRaw: rawSeq,
		twccExp: cluster.expandTwccLocked(rawSeq),
		wireLen: cluster.wireLen,
		sentAt:  attemptAt,
	}
	cluster.packets = append(cluster.packets, pkt)
	cluster.byTwcc[rawSeq] = pkt
	cluster.sent++
	cluster.sendBytes += int64(cluster.wireLen)
	if cluster.firstSentAt.IsZero() {
		cluster.firstSentAt = attemptAt
	}
	cluster.lastSentAt = attemptAt
}

// maybeCompleteProbe publishes a success result once all planned attempts are
// done and the first-valid-reception threshold and positive spans are met.
func (e *SendSideBWE) maybeCompleteProbe(cluster *probeCluster, at time.Time) {
	cluster.mu.Lock()
	if cluster.state != probeClusterActive {
		cluster.mu.Unlock()

		return
	}
	if cluster.attempted < cluster.cfg.PacketCount {
		cluster.mu.Unlock()

		return
	}
	result, ok := cluster.buildSuccessLocked(at)
	cluster.mu.Unlock()
	if !ok {
		return
	}

	e.publishProbeResult(cluster, &result)
}

func (e *SendSideBWE) finishProbeTimeout(cluster *probeCluster, at time.Time) *ProbeResult {
	e.probeMu.Lock()
	defer e.probeMu.Unlock()

	cluster.mu.Lock()
	defer cluster.mu.Unlock()
	if cluster.state != probeClusterActive {
		if cluster.result != nil {
			copyResult := *cluster.result

			return &copyResult
		}

		return nil
	}

	result := cluster.buildResultLocked(ProbeStatusTimeout, at)
	cluster.result = &result
	cluster.state = probeClusterFinished
	if e.activeProbe == cluster {
		e.activeProbe = nil
	}
	e.lastProbeResult = cluster.result

	copyResult := result

	return &copyResult
}

// evaluateActiveProbe is called from WriteRTCP so freshly decoded feedback
// can complete a cluster. A deadline reached in feedback time terminates the
// cluster as timeout instead of publishing success.
func (e *SendSideBWE) evaluateActiveProbe(now time.Time) {
	e.probeMu.Lock()
	cluster := e.activeProbe
	e.probeMu.Unlock()
	if cluster == nil {
		return
	}

	if !now.Before(cluster.deadline) {
		e.finishProbeTimeout(cluster, now)

		return
	}
	e.maybeCompleteProbe(cluster, now)
}

func (e *SendSideBWE) publishProbeResult(cluster *probeCluster, result *ProbeResult) {
	e.probeMu.Lock()
	defer e.probeMu.Unlock()
	if e.activeProbe == cluster {
		e.activeProbe = nil
	}
	e.lastProbeResult = result
}

func (e *SendSideBWE) addKnownProbeSeq(seq uint16) {
	e.probeMu.Lock()
	defer e.probeMu.Unlock()
	if e.probeSeqKnown == nil {
		e.probeSeqKnown = make(map[uint16]struct{})
	}
	e.probeSeqKnown[seq] = struct{}{}
}

// routeProbeAck attributes one decoded TWCC acknowledgment to the active probe
// cluster (recording first valid reception) or to a probe sequence belonging
// to a finished cluster. It returns true when the ack is a probe ack and
// must not enter the media loss/delay controllers.
func (e *SendSideBWE) routeProbeAck(ack cc.Acknowledgment) bool {
	e.probeMu.Lock()
	cluster := e.activeProbe
	_, known := e.probeSeqKnown[ack.SequenceNumber]
	e.probeMu.Unlock()

	if cluster == nil {
		return known
	}

	cluster.mu.Lock()
	defer cluster.mu.Unlock()
	if cluster.state != probeClusterActive {
		return known
	}

	pkt, ok := cluster.byTwcc[ack.SequenceNumber]
	if !ok {
		return known
	}
	// Only a non-zero arrival is a valid reception. The first report that
	// reaches the packet wins; later loss/duplicate/overlapping reports never
	// withdraw or recount it.
	if !ack.Arrival.IsZero() && !pkt.received {
		pkt.received = true
		pkt.arrival = ack.Arrival
		cluster.received++
	}

	return true
}

func readTransportSequence(header *rtp.Header, extID uint8) (uint16, bool) {
	if header == nil || extID == 0 {
		return 0, false
	}
	raw := header.GetExtension(extID)
	if len(raw) == 0 {
		return 0, false
	}
	var ext rtp.TransportCCExtension
	if err := ext.Unmarshal(raw); err != nil {
		return 0, false
	}

	return ext.TransportSequence, true
}
