// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package stats

import (
	"encoding/binary"
	"errors"
	"slices"
	"sync"
	"sync/atomic"
	"time"

	"github.com/pion/interceptor"
	"github.com/pion/interceptor/internal/ntp"
	"github.com/pion/interceptor/internal/sequencenumber"
	"github.com/pion/logging"
	"github.com/pion/rtcp"
	"github.com/pion/rtp"
)

// Stats contains all the available statistics of RTP streams.
type Stats struct {
	InboundRTPStreamStats
	OutboundRTPStreamStats
	RemoteInboundRTPStreamStats
	RemoteOutboundRTPStreamStats
}

type internalStats struct {
	inboundSequencerNumber           sequencenumber.Unwrapper
	inboundSequenceNumberInitialized bool
	inboundFirstSequenceNumber       int64
	inboundHighestSequenceNumber     int64

	inboundLastArrivalInitialized bool
	inboundLastArrival            time.Time
	// inboundLastRTPTimestamp is the RTP timestamp of the previous packet,
	// unwrapped across the 32-bit RTP timestamp wrap-around.
	inboundLastRTPTimestamp int64

	remoteInboundFirstSequenceNumberInitialized bool
	remoteInboundFirstSequenceNumber            int64

	lastSenderReports []uint64

	lastReceiverReferenceTimes []uint64

	InboundRTPStreamStats
	OutboundRTPStreamStats

	RemoteInboundRTPStreamStats
	RemoteOutboundRTPStreamStats
}

type incomingRTCP struct {
	ts   time.Time
	pkts []rtcp.Packet
	attr interceptor.Attributes
}

type outgoingRTP struct {
	ts         time.Time
	header     rtp.Header
	payloadLen int
	paddingLen int
	attr       interceptor.Attributes
}

type outgoingRTCP struct {
	ts   time.Time
	pkts []rtcp.Packet
	attr interceptor.Attributes
}

const (
	recorderIdle uint32 = iota
	recorderRunning
	recorderStopped
)

const (
	rtpHeaderLength          = 12
	rtpExtensionHeaderLength = 4
	csrcLength               = 4
	rtpPaddingBit            = 1 << 5
	rtpExtensionBit          = 1 << 4
	rtpCSRCMask              = 0x0F
)

var errShortRTPHeader = errors.New("RTP header too short")

type recorder struct {
	logger logging.LeveledLogger

	ssrc      uint32
	clockRate float64

	maxLastSenderReports          int
	maxLastReceiverReferenceTimes int

	latestStats *internalStats
	ms          *sync.Mutex // Locks latestStats
	state       uint32
}

func newRecorder(ssrc uint32, clockRate float64, loggerFactory logging.LoggerFactory) *recorder {
	return &recorder{
		logger:                        loggerFactory.NewLogger("stats_recorder"),
		ssrc:                          ssrc,
		clockRate:                     clockRate,
		maxLastSenderReports:          5,
		maxLastReceiverReferenceTimes: 5,
		latestStats:                   &internalStats{},
		ms:                            &sync.Mutex{},
	}
}

func (r *recorder) Stop() {
	atomic.StoreUint32(&r.state, recorderStopped)
}

func (r *recorder) GetStats() Stats {
	r.ms.Lock()
	defer r.ms.Unlock()

	return Stats{
		InboundRTPStreamStats:        r.latestStats.InboundRTPStreamStats,
		OutboundRTPStreamStats:       r.latestStats.OutboundRTPStreamStats,
		RemoteInboundRTPStreamStats:  r.latestStats.RemoteInboundRTPStreamStats,
		RemoteOutboundRTPStreamStats: r.latestStats.RemoteOutboundRTPStreamStats,
	}
}

// parsedRTPHeader holds the scalar RTP header fields the recorder needs. It
// contains no slices so parsing a packet never allocates on the heap.
type parsedRTPHeader struct {
	ssrc         uint32
	sequenceNum  uint16
	timestamp    uint32
	headerLength int
	padding      bool
}

// parseIncomingRTPHeader extracts only the fields required for stats directly
// from the wire format. It is allocation-free and accepts exactly the packets
// that rtp.Header.Unmarshal would accept.
func parseIncomingRTPHeader(buf []byte) (parsedRTPHeader, error) {
	if len(buf) < rtpHeaderLength {
		return parsedRTPHeader{}, errShortRTPHeader
	}
	header := parsedRTPHeader{
		padding:      buf[0]&rtpPaddingBit != 0,
		sequenceNum:  binary.BigEndian.Uint16(buf[2:4]),
		timestamp:    binary.BigEndian.Uint32(buf[4:8]),
		ssrc:         binary.BigEndian.Uint32(buf[8:12]),
		headerLength: rtpHeaderLength,
	}
	csrcCount := int(buf[0] & rtpCSRCMask)
	header.headerLength += csrcCount * csrcLength
	if len(buf) < header.headerLength {
		return parsedRTPHeader{}, errShortRTPHeader
	}
	if buf[0]&rtpExtensionBit != 0 {
		extStart := header.headerLength
		if len(buf) < extStart+rtpExtensionHeaderLength {
			return parsedRTPHeader{}, errShortRTPHeader
		}
		// The extension data length is expressed in 32-bit words on the wire.
		extWords := int(binary.BigEndian.Uint16(buf[extStart+2:]))
		header.headerLength += rtpExtensionHeaderLength + extWords*4
		if len(buf) < header.headerLength {
			return parsedRTPHeader{}, errShortRTPHeader
		}
	}

	return header, nil
}

// unwrapRTPTimestamp returns the signed 32-bit modular difference between the
// current RTP timestamp and the previous (already unwrapped) one, correctly
// handling the 32-bit wrap-around as long as consecutive packets are less than
// 2^31 ticks apart.
func unwrapRTPTimestamp(lastUnwrapped int64, current uint32) int64 {
	return int64(int32(current - uint32(lastUnwrapped))) //nolint:gosec // G115
}

func (r *recorder) recordIncomingRTP(
	latestStats internalStats,
	ts time.Time,
	header parsedRTPHeader,
	payloadLen, paddingLen int,
) internalStats {
	if header.ssrc != r.ssrc {
		return latestStats
	}
	sequenceNumber := latestStats.inboundSequencerNumber.Unwrap(header.sequenceNum)
	if !latestStats.inboundSequenceNumberInitialized {
		latestStats.inboundFirstSequenceNumber = sequenceNumber
		latestStats.inboundSequenceNumberInitialized = true
	}
	if sequenceNumber > latestStats.inboundHighestSequenceNumber {
		latestStats.inboundHighestSequenceNumber = sequenceNumber
	}

	latestStats.InboundRTPStreamStats.PacketsReceived++
	expectedPackets := latestStats.inboundHighestSequenceNumber - latestStats.inboundFirstSequenceNumber + 1
	//nolint:gosec // G115
	latestStats.InboundRTPStreamStats.PacketsLost = expectedPackets -
		int64(latestStats.InboundRTPStreamStats.PacketsReceived)

	if !latestStats.inboundLastArrivalInitialized {
		latestStats.inboundLastArrival = ts
		latestStats.inboundLastRTPTimestamp = int64(header.timestamp)
		latestStats.inboundLastArrivalInitialized = true
	} else {
		// RFC 3550 section A.8: D(i) = (R(i)-R(i-1)) - (S(i)-S(i-1)), with
		// both deltas expressed in seconds. The RTP delta is unwrapped across
		// the 32-bit timestamp wrap and kept exact, while the arrival delta is
		// measured from the receive clock, so clock skew, reordering and
		// wrap-arounds are all handled without truncation.
		rtpDelta := unwrapRTPTimestamp(latestStats.inboundLastRTPTimestamp, header.timestamp)
		latestStats.inboundLastRTPTimestamp += rtpDelta
		d := ts.Sub(latestStats.inboundLastArrival).Seconds() - float64(rtpDelta)/r.clockRate
		if d < 0 {
			d = -d
		}
		latestStats.InboundRTPStreamStats.Jitter += (d - latestStats.InboundRTPStreamStats.Jitter) / 16.0
		latestStats.inboundLastArrival = ts
	}

	latestStats.LastPacketReceivedTimestamp = ts
	latestStats.HeaderBytesReceived += uint64(header.headerLength + paddingLen) //nolint:gosec // G115
	latestStats.BytesReceived += uint64(payloadLen)                             //nolint:gosec // G115

	return latestStats
}

//nolint:cyclop
func (r *recorder) recordOutgoingRTCP(latestStats internalStats, v *outgoingRTCP) internalStats {
	for _, pkt := range v.pkts {
		// The SSRC check is performed for most of the cases but not all. The
		// reason is that ReceiverReferenceTimeReportBlocks don't have
		// destination SSRCs but must still be recorded.
		switch rtcpPkt := pkt.(type) {
		case *rtcp.FullIntraRequest:
			if !contains(pkt.DestinationSSRC(), r.ssrc) {
				r.logger.Debugf("skipping outgoing RTCP pkt: %v", pkt)

				continue
			}
			latestStats.InboundRTPStreamStats.FIRCount++
		case *rtcp.PictureLossIndication:
			if !contains(pkt.DestinationSSRC(), r.ssrc) {
				r.logger.Debugf("skipping outgoing RTCP pkt: %v", pkt)

				continue
			}
			latestStats.InboundRTPStreamStats.PLICount++
		case *rtcp.TransportLayerNack:
			if !contains(pkt.DestinationSSRC(), r.ssrc) {
				r.logger.Debugf("skipping outgoing RTCP pkt: %v", pkt)

				continue
			}
			latestStats.InboundRTPStreamStats.NACKCount++
		case *rtcp.SenderReport:
			if !contains(pkt.DestinationSSRC(), r.ssrc) {
				r.logger.Debugf("skipping outgoing RTCP pkt: %v", pkt)

				continue
			}
			latestStats.lastSenderReports = append(latestStats.lastSenderReports, rtcpPkt.NTPTime)
			if len(latestStats.lastSenderReports) > r.maxLastSenderReports {
				latestStats.lastSenderReports = latestStats.lastSenderReports[len(
					latestStats.lastSenderReports,
				)-r.maxLastSenderReports:]
			}
		case *rtcp.ExtendedReport:
			for _, block := range rtcpPkt.Reports {
				if xr, ok := block.(*rtcp.ReceiverReferenceTimeReportBlock); ok {
					latestStats.lastReceiverReferenceTimes = append(latestStats.lastReceiverReferenceTimes, xr.NTPTimestamp)
					if len(latestStats.lastReceiverReferenceTimes) > r.maxLastReceiverReferenceTimes {
						latestStats.lastReceiverReferenceTimes = latestStats.lastReceiverReferenceTimes[len(
							latestStats.lastReceiverReferenceTimes,
						)-r.maxLastReceiverReferenceTimes:]
					}
				}
			}
		}
	}

	return latestStats
}

func (r *recorder) recordOutgoingRTP(latestStats internalStats, v *outgoingRTP) internalStats {
	if v.header.SSRC != r.ssrc {
		return latestStats
	}
	headerSize := v.header.MarshalSize()
	latestStats.OutboundRTPStreamStats.PacketsSent++
	latestStats.OutboundRTPStreamStats.BytesSent += uint64(v.payloadLen) //nolint:gosec // G115
	latestStats.HeaderBytesSent += uint64(headerSize + v.paddingLen)     //nolint:gosec // G115
	if !latestStats.remoteInboundFirstSequenceNumberInitialized {
		latestStats.remoteInboundFirstSequenceNumber = int64(v.header.SequenceNumber)
		latestStats.remoteInboundFirstSequenceNumberInitialized = true
	}

	return latestStats
}

func (r *recorder) recordIncomingRR(
	latestStats internalStats,
	reports []rtcp.ReceptionReport,
	ts time.Time,
) internalStats {
	for _, report := range reports {
		if report.SSRC != r.ssrc {
			continue
		}
		if latestStats.remoteInboundFirstSequenceNumberInitialized {
			cycles := uint64(report.LastSequenceNumber&0xFFFF0000) >> 16
			nr := uint64(report.LastSequenceNumber & 0x0000FFFF)
			highest := cycles*(0xFFFF+1) + nr
			//nolint:gosec // G115
			expected := int64(highest) - latestStats.remoteInboundFirstSequenceNumber + 1
			received := max(expected-int64(report.TotalLost), 0)
			//nolint:gosec // G115
			latestStats.RemoteInboundRTPStreamStats.PacketsReceived = uint64(received)
		}
		latestStats.RemoteInboundRTPStreamStats.PacketsLost = int64(report.TotalLost)
		latestStats.RemoteInboundRTPStreamStats.Jitter = float64(report.Jitter) / r.clockRate

		if report.Delay != 0 && report.LastSenderReport != 0 {
			for i := min(r.maxLastSenderReports, len(latestStats.lastSenderReports)) - 1; i >= 0; i-- {
				lastReport := latestStats.lastSenderReports[i]
				if (lastReport&0x0000FFFFFFFF0000)>>16 == uint64(report.LastSenderReport) {
					dlsr := time.Duration(float64(report.Delay) / 65536.0 * float64(time.Second))
					latestStats.RemoteInboundRTPStreamStats.RoundTripTime = (ts.Add(-dlsr)).Sub(ntp.ToTime(lastReport))
					latestStats.RemoteInboundRTPStreamStats.TotalRoundTripTime += latestStats.RemoteInboundRTPStreamStats.RoundTripTime
					latestStats.RemoteInboundRTPStreamStats.RoundTripTimeMeasurements++

					break
				}
			}
		}
		latestStats.FractionLost = float64(report.FractionLost) / 256.0
	}

	return latestStats
}

func (r *recorder) recordIncomingXR(latestStats internalStats, pkt *rtcp.ExtendedReport, ts time.Time) internalStats {
	for _, report := range pkt.Reports {
		if xr, ok := report.(*rtcp.DLRRReportBlock); ok {
			for _, xrReport := range xr.Reports {
				if xrReport.LastRR != 0 && xrReport.DLRR != 0 && xrReport.SSRC == r.ssrc {
					for i := min(r.maxLastReceiverReferenceTimes, len(latestStats.lastReceiverReferenceTimes)) - 1; i >= 0; i-- {
						lastRR := latestStats.lastReceiverReferenceTimes[i]
						if (lastRR&0x0000FFFFFFFF0000)>>16 == uint64(xrReport.LastRR) {
							dlrr := time.Duration(float64(xrReport.DLRR) / 65536.0 * float64(time.Second))
							latestStats.RemoteOutboundRTPStreamStats.RoundTripTime = (ts.Add(-dlrr)).Sub(ntp.ToTime(lastRR))
							//nolint:lll
							latestStats.RemoteOutboundRTPStreamStats.TotalRoundTripTime += latestStats.RemoteOutboundRTPStreamStats.RoundTripTime
							latestStats.RemoteOutboundRTPStreamStats.RoundTripTimeMeasurements++
						}
					}
				}
			}
		}
	}

	return latestStats
}

func contains(ls []uint32, e uint32) bool {
	return slices.Contains(ls, e)
}

//nolint:cyclop
func (r *recorder) recordIncomingRTCP(latestStats internalStats, incoming *incomingRTCP) internalStats {
	for _, pkt := range incoming.pkts {
		if !contains(pkt.DestinationSSRC(), r.ssrc) {
			r.logger.Debugf("skipping incoming RTCP pkt: %v", pkt)

			continue
		}
		switch pkt := pkt.(type) {
		case *rtcp.TransportLayerNack:
			if pkt.MediaSSRC == r.ssrc {
				latestStats.OutboundRTPStreamStats.NACKCount++
			}
		case *rtcp.FullIntraRequest:
			if pkt.MediaSSRC == r.ssrc {
				latestStats.OutboundRTPStreamStats.FIRCount++
			}
		case *rtcp.PictureLossIndication:
			if pkt.MediaSSRC == r.ssrc {
				latestStats.OutboundRTPStreamStats.PLICount++
			}
		case *rtcp.ReceiverReport:
			latestStats = r.recordIncomingRR(latestStats, pkt.Reports, incoming.ts)
		case *rtcp.SenderReport:
			latestStats.RemoteOutboundRTPStreamStats.PacketsSent = uint64(pkt.PacketCount)
			latestStats.RemoteOutboundRTPStreamStats.BytesSent = uint64(pkt.OctetCount)
			latestStats.RemoteTimeStamp = ntp.ToTime(pkt.NTPTime)
			latestStats.ReportsSent++
			latestStats = r.recordIncomingRR(latestStats, pkt.Reports, incoming.ts)

		case *rtcp.ExtendedReport:
			return r.recordIncomingXR(latestStats, pkt, incoming.ts)
		}
	}

	return latestStats
}

func (r *recorder) Start() {
	atomic.CompareAndSwapUint32(&r.state, recorderIdle, recorderRunning)
}

func (r *recorder) QueueIncomingRTP(ts time.Time, buf []byte, _ interceptor.Attributes) {
	if atomic.LoadUint32(&r.state) != recorderRunning {
		return
	}
	header, err := parseIncomingRTPHeader(buf)
	if err != nil {
		r.logger.Warnf("failed to get RTP Header, skipping incoming RTP packet in stats calculation: %v", err)

		return
	}
	payloadLen := len(buf) - header.headerLength
	paddingLen := 0
	if header.padding && payloadLen > 0 {
		paddingLen = min(int(buf[len(buf)-1]), payloadLen)
	}
	r.ms.Lock()
	*r.latestStats = r.recordIncomingRTP(
		*r.latestStats,
		ts,
		header,
		payloadLen-paddingLen,
		paddingLen,
	)
	r.ms.Unlock()
}

func (r *recorder) QueueIncomingRTCP(ts time.Time, buf []byte, attr interceptor.Attributes) {
	if atomic.LoadUint32(&r.state) != recorderRunning {
		return
	}
	if attr == nil {
		attr = make(interceptor.Attributes)
	}
	pkts, err := attr.GetRTCPPackets(buf)
	if err != nil {
		r.logger.Warnf("failed to get RTCP packets, skipping incoming RTCP packet in stats calculation: %v", err)

		return
	}
	r.ms.Lock()
	*r.latestStats = r.recordIncomingRTCP(*r.latestStats, &incomingRTCP{
		ts:   ts,
		pkts: pkts,
		attr: attr,
	})
	r.ms.Unlock()
}

func (r *recorder) QueueOutgoingRTP(ts time.Time, header *rtp.Header, payload []byte, attr interceptor.Attributes) {
	if atomic.LoadUint32(&r.state) != recorderRunning {
		return
	}
	hdr := header.Clone()
	paddingLen := 0
	if hdr.Padding {
		paddingLen = int(hdr.PaddingSize)
	}
	r.ms.Lock()
	*r.latestStats = r.recordOutgoingRTP(*r.latestStats, &outgoingRTP{
		ts:         ts,
		header:     hdr,
		payloadLen: len(payload),
		paddingLen: paddingLen,
		attr:       attr,
	})
	r.ms.Unlock()
}

func (r *recorder) QueueOutgoingRTCP(ts time.Time, pkts []rtcp.Packet, attr interceptor.Attributes) {
	if atomic.LoadUint32(&r.state) != recorderRunning {
		return
	}
	r.ms.Lock()
	*r.latestStats = r.recordOutgoingRTCP(*r.latestStats, &outgoingRTCP{
		ts:   ts,
		pkts: pkts,
		attr: attr,
	})
	r.ms.Unlock()
}
