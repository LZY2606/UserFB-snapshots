// Copyright © Brett Vickers.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

// EXPERIMENTAL: This file implements NTP version 5 (NTPv5) protocol support.
// It is based on draft-ietf-ntp-ntpv5 and is subject to change as the
// specification evolves. Do not use in production environments.

package ntp

import (
	"bytes"
	"crypto/subtle"
	"encoding/binary"
	"errors"
	"math"
	"sync"
	"time"
)

// NTPv5 errors. Will move to ntp.go once NTPv5 is finalized.
var (
	ErrInvalidDraftID            = errors.New("invalid draft ID value in response")
	ErrInvalidExtensionField     = errors.New("invalid extension field in response")
	ErrInvalidReferenceRequest   = errors.New("invalid reference ID request")
	ErrUnexpectedCorrectionField = errors.New("unexpected correction extension field in response")
)

// Timescale represents the time reference system used by an NTPv5 server.
type Timescale uint8

const (
	// TimescaleUTC indicates Coordinated Universal Time (UTC) with leap
	// seconds.
	TimescaleUTC Timescale = 0

	// TimescaleTAI indicates International Atomic Time.
	TimescaleTAI Timescale = 1

	// TimescaleUT1 indicates Universal Time based on Earth's rotation.
	TimescaleUT1 Timescale = 2

	// TimescaleUTCSmeared indicates UTC with time-smeared leap seconds.
	TimescaleUTCSmeared Timescale = 3
)

// NTPv5 mode.
type modeV5 uint8

const (
	requestMode  modeV5 = 3
	responseMode modeV5 = 4
)

type extType uint16

const (
	extPadding            extType = 0xf501
	extMAC                extType = 0xf502
	extRefIDReq           extType = 0xf503
	extRefIDResp          extType = 0xf504
	extServerInfo         extType = 0xf505
	extCorrection         extType = 0xf506
	extRefTimestamp       extType = 0xf507
	extMonotonicTimestamp extType = 0xf508
	extSecondaryTimestamp extType = 0xf509
	extDraftID            extType = 0xf5ff
)

const (
	// The currently supported draft version.
	draftID = "draft-ietf-ntp-ntpv5-09"
)

// zeroBytes is a reusable zero-filled scratch buffer used when emitting
// fixed-size zero extension bodies, avoiding per-query heap allocations.
var zeroBytes [512]byte

// v5RequestBufPool reuses request buffers across queries. The Extension
// interface hands a *bytes.Buffer to ProcessQuery calls; pooling the buffer
// keeps high-frequency polling from repeatedly growing and allocating it.
var v5RequestBufPool = sync.Pool{
	New: func() any { return new(bytes.Buffer) },
}

// timeShortV5 is a 32-bit fixed-point (Q4.28) representation of the number
// of seconds elapsed with 4ns precision.
type timeShortV5 uint32

// Duration converts a timeShortV5 value to a Duration value.
func (t timeShortV5) Duration() time.Duration {
	t0 := uint64(t>>28) * nanoPerSec
	f1 := uint64(t&mask28) * nanoPerSec
	t1 := f1 >> 28
	t1 += uint64((f1&mask28)+half28) >> 28 // round half up
	return time.Duration(t0 + t1)
}

// toTimeShortV5 converts a Duration to a fixed-point timeShortV5
// representation.
func toTimeShortV5(d time.Duration) timeShortV5 {
	if d <= 0 {
		return 0
	}

	nsec := uint64(d)
	sec := nsec / nanoPerSec
	if sec > 15 {
		return 0xffff_ffff
	}

	remainder := nsec - sec*nanoPerSec
	remainderShifted := remainder << 28
	frac := (remainderShifted + nanoPerSec/2) / nanoPerSec
	return timeShortV5((sec << 28) | frac)
}

// timeCorrectionV5 is a 64-bit signed correction value. The correction
// extension stores a switch-residence/queueing delay in nanoseconds encoded
// as a signed fixed-point value with 16 fractional bits: the raw wire value
// is the duration in nanoseconds shifted left by 16. A reserved sentinel
// value marks a correction that exceeds the representable range.
type timeCorrectionV5 uint64

// Duration converts a timeCorrectionV5 value to a Duration value.
func (t timeCorrectionV5) Duration() time.Duration {
	raw := uint64(t)

	// The all-ones value is the historical unrepresentable sentinel;
	// math.MaxInt64 is the sentinel used by the NTPv5 correction encoding
	// observed from transparent-clock equipment and lab captures.
	if raw == math.MaxUint64 || raw == math.MaxInt64 {
		return DelayUnrepresentable
	}

	// Arithmetic shift preserves the sign and discards the 16 fractional
	// bits (which are zero for whole-nanosecond correction values).
	return time.Duration(int64(raw) >> 16)
}

// messageV5 is an internal representation of an NTPv5 message.
type messageV5 struct {
	LiVnMode     uint8 // Leap Indicator (2) + Version (3) + Mode (3)
	Stratum      uint8
	Poll         int8
	Precision    int8
	RootDelay    timeShortV5
	RootDisp     timeShortV5
	Timescale    uint8
	Era          uint8
	Flags        uint16
	ServerCookie uint64
	ClientCookie uint64
	ReceiveTime  timestamp
	TransmitTime timestamp
}

// NTPv5 message flag values.
const (
	flagSynchronized = 1 << 0
	flagInterleaved  = 1 << 1
	flagAuthNAK      = 1 << 2
)

// setVersion sets the NTP protocol version on the message.
func (m *messageV5) setVersion(v int) {
	m.LiVnMode = (m.LiVnMode & 0xc7) | uint8(v)<<3
}

// setMode sets the NTP protocol mode on the message.
func (m *messageV5) setMode(md modeV5) {
	m.LiVnMode = (m.LiVnMode & 0xf8) | uint8(md)
}

// setLeap modifies the leap indicator on the message.
func (m *messageV5) setLeap(li LeapIndicator) {
	m.LiVnMode = (m.LiVnMode & 0x3f) | uint8(li)<<6
}

// getVersion returns the version value in the message.
func (m *messageV5) getVersion() int {
	return int((m.LiVnMode >> 3) & 0x7)
}

// getMode returns the mode value in the message.
func (m *messageV5) getMode() modeV5 {
	return modeV5(m.LiVnMode & 0x07)
}

// getLeap returns the leap indicator on the message.
func (m *messageV5) getLeap() LeapIndicator {
	return LeapIndicator((m.LiVnMode >> 6) & 0x03)
}

// v5EraWrap reports whether an inverted raw receive/transmit timestamp pair
// straddles an NTP era rollover. The receive counter sits at the very end
// of its era (within two seconds of the 2^32-second wrap) while the
// transmit counter sits at the very beginning of the next era. A raw
// inversion that does not match this pattern is a genuine server clock
// regression.
func v5EraWrap(recv, xmit timestamp) bool {
	if uint64(recv) <= uint64(xmit) {
		return false
	}
	recvSec := uint64(recv) >> 32
	xmitSec := uint64(xmit) >> 32
	return recvSec >= (1<<32)-2 && xmitSec <= 1
}

// queryV5 performs an NTPv5 time query using the provided connection.
func queryV5(conn conn, opt *QueryOptions) (*Response, error) {
	// Generate a random client cookie. The response cookie needs to match.
	clientCookie, err := randUint64()
	if err != nil {
		return nil, err
	}

	// Decode the authentication key if symmetric key authentication has been
	// requested.
	var authKey []byte
	if opt.Auth.Type != AuthNone {
		authKey, err = decodeAuthKey(opt.Auth)
		if err != nil {
			return nil, err
		}
	}

	// Acquire a reusable request buffer. buildV5Request fills it with the
	// NTPv5 message and most extension fields.
	xmitBuf := v5RequestBufPool.Get().(*bytes.Buffer)
	xmitBuf.Reset()
	defer v5RequestBufPool.Put(xmitBuf)

	if err := buildV5Request(xmitBuf, opt, clientCookie); err != nil {
		return nil, err
	}

	// Update the transmit timestamp at the last possible moment.
	clientXmitTime := opt.GetSystemTime()
	binary.BigEndian.PutUint64(xmitBuf.Bytes()[40:], uint64(toTimestamp(clientXmitTime)))

	// The MAC extension field must be appended after the transmit timestamp
	// has been written.
	if authKey != nil {
		mac := calcMAC(opt.Version, opt.Auth.Type, authKey, xmitBuf.Bytes())
		writeExtMAC(xmitBuf, opt.Auth.KeyID, mac)
	}

	// The correction extension field must be last. It is not covered by the
	// MAC.
	if opt.RequestCorrection {
		writeExtCorrection(xmitBuf)
	}

	// Send the request message.
	_, err = conn.Write(xmitBuf.Bytes())
	if err != nil {
		return nil, err
	}

	// Receive the response message, capturing the kernel-level receive
	// timestamp if possible.
	recvMsg, clientRecvTime, err := conn.Read()
	if err != nil {
		return nil, err
	}

	// Allow package extensions to process the response buffer. The buffer
	// contains the complete message, including any multi-kilobyte extension
	// fields.
	for i := len(opt.Extensions) - 1; i >= 0; i-- {
		err = opt.Extensions[i].ProcessResponse(recvMsg)
		if err != nil {
			return nil, err
		}
	}

	// Parse the response message.
	m, err := parseV5Response(recvMsg)
	if err != nil {
		return nil, err
	}

	// Validate the client cookie.
	if m.ClientCookie != clientCookie {
		return nil, ErrServerResponseMismatch
	}

	// Resolve the server timestamps to absolute times. The header carries a
	// single era byte, but an exchange can straddle an era rollover; in that
	// case the transmit timestamp belongs to the following era.
	recvEra := m.Era
	xmitEra := m.Era
	if v5EraWrap(m.ReceiveTime, m.TransmitTime) {
		xmitEra++
	}
	serverRecvTime := m.ReceiveTime.Time(recvEra)
	serverXmitTime := m.TransmitTime.Time(xmitEra)

	// A resolved receive timestamp after the transmit timestamp means the
	// server clock genuinely moved backwards.
	if serverXmitTime.Before(serverRecvTime) {
		return nil, ErrServerTickedBackwards
	}

	// Timestamp aliases for readability.
	t1 := clientXmitTime
	t2 := serverRecvTime
	t3 := serverXmitTime
	t4 := clientRecvTime

	// Prepare the response struct.
	r := &Response{
		ClockOffset:    offset(t1, t2, t3, t4),
		RTT:            rtt(t1, t2, t3, t4),
		Timestamps:     ProtocolTimestamps{t1, t2, t3, t4},
		Precision:      toInterval(m.Precision),
		Version:        5,
		Stratum:        m.Stratum,
		Timescale:      Timescale(m.Timescale),
		Era:            m.Era,
		RootDelay:      m.RootDelay.Duration(),
		RootDispersion: m.RootDisp.Duration(),
		Leap:           m.getLeap(),
		MinError:       minError(t1, t2, t3, t4),
		Poll:           toInterval(m.Poll),
		Flags:          0,
		ServerCookie:   m.ServerCookie,
		Time:           t3,
	}

	// Calculate root distance.
	r.RootDistance = rootDistance(r.RTT, r.RootDelay, r.RootDispersion)

	// Determine response flags.
	if m.Flags&flagSynchronized != 0 {
		r.Flags |= FlagSynchronized
	}
	if m.Flags&flagInterleaved != 0 {
		r.Flags |= FlagInterleaved
	}

	// Check for an authentication NAK.
	if m.Flags&flagAuthNAK != 0 {
		r.authErr = ErrAuthNAK
	}

	// Process extension fields.
	offset := msgSize
	curr := recvMsg[offset:]
	for len(curr) >= 4 {
		xtype := extType(binary.BigEndian.Uint16(curr[0:2]))
		xlen := int(binary.BigEndian.Uint16(curr[2:4]))
		if len(curr) < xlen {
			return nil, ErrInvalidExtensionField
		}

		body := curr[4:xlen]

		switch xtype {
		case extPadding:
			// Ignore padding.

		case extMAC:
			if len(body[4:]) != getMACSize(opt.Version, opt.Auth.Type) {
				return nil, ErrAuthFailed
			}
			mac := calcMAC(opt.Version, opt.Auth.Type, authKey, recvMsg[:offset])
			if subtle.ConstantTimeCompare(mac, body[4:]) == 0 {
				r.authErr = ErrAuthFailed
			}

		case extRefIDResp:
			// Copy the filter values out of the receive buffer so the
			// returned Response remains stable after the connection's
			// buffer is reused by a later query.
			r.ReferenceIDFilterValues = append([]byte(nil), body...)

		case extServerInfo:
			bits := binary.BigEndian.Uint16(body[0:2])
			for v := 1; v <= 5; v++ {
				if bits&(1<<uint16(v-1)) != 0 {
					r.SupportedVersions = append(r.SupportedVersions, v)
				}
			}

		case extCorrection:
			if !opt.RequestCorrection {
				return nil, ErrUnexpectedCorrectionField
			}
			if len(body) != 24 {
				return nil, ErrInvalidExtensionField
			}
			r.Correction.OriginDelay = timeCorrectionV5(binary.BigEndian.Uint64(body[0:8])).Duration()
			r.Correction.OriginPathID = binary.BigEndian.Uint16(body[8:10])
			r.Correction.ReturnDelay = timeCorrectionV5(binary.BigEndian.Uint64(body[12:20])).Duration()
			r.Correction.ReturnPathID = binary.BigEndian.Uint16(body[20:22])

			c0 := r.Correction.OriginDelay
			c1 := r.Correction.ReturnDelay

			// Apply the corrections only when both directions report valid,
			// non-negative delays. Negative values and the
			// DelayUnrepresentable sentinel fall back to the original
			// four-timestamp result, with the raw correction values still
			// reported in r.Correction.
			if c0 >= 0 && c1 >= 0 {
				// Remove the switch queueing/residence delays from the RTT.
				// Since both corrections are non-negative, the corrected
				// RTT can never exceed the uncorrected RTT.
				r.RTT -= c0 + c1

				// The four-timestamp offset is biased by half the
				// difference between the uplink and downlink corrections.
				// Remove that asymmetry so the corrected offset matches
				// the correction values exactly.
				r.ClockOffset += (c1 - c0) / 2
			}

		case extRefTimestamp:
			if len(body) != 8 {
				return nil, ErrInvalidExtensionField
			}
			r.ReferenceTime = timestamp(binary.BigEndian.Uint64(body)).Time(m.Era)

		case extMonotonicTimestamp:
			if len(body) != 12 {
				return nil, ErrInvalidExtensionField
			}
			monotonicRecvTime := timestamp(binary.BigEndian.Uint64(body[4:12])).Time(m.Era)
			r.MonotonicOffset = monotonicRecvTime.Sub(serverRecvTime)
			r.MonotonicEpochID = binary.BigEndian.Uint32(body[0:4])

		case extSecondaryTimestamp:
			if len(body) != 12 {
				return nil, ErrInvalidExtensionField
			}
			era2 := uint8(body[1])
			time2 := timestamp(binary.BigEndian.Uint64(body[4:12])).Time(era2)
			r.TimescaleOffsets = append(r.TimescaleOffsets, TimescaleOffset{
				Timescale: Timescale(body[0]),
				Offset:    time2.Sub(serverRecvTime),
			})

		case extDraftID:
			if string(body[:len(draftID)]) != draftID {
				return nil, ErrInvalidDraftID
			}
		}

		offset += padlen(xlen)
		curr = recvMsg[offset:]
	}

	return r, r.authErr
}

// buildV5Request creates an NTPv5 request message and adds all extension
// fields except for the MAC and correction extension fields. It writes into
// the provided buffer, which is owned and pooled by the caller.
func buildV5Request(buf *bytes.Buffer, opt *QueryOptions, clientCookie uint64) error {
	// Build the NTPv5 message header directly into a fixed-size scratch
	// array to avoid binary.Write reflection allocations on the hot path.
	m := messageV5{
		Precision:    0,
		Stratum:      0,
		Poll:         0,
		RootDelay:    0,
		RootDisp:     0,
		Timescale:    uint8(opt.Timescale),
		Era:          0,
		Flags:        0,
		ServerCookie: opt.ServerCookie,
		ClientCookie: clientCookie,
		ReceiveTime:  0,
		TransmitTime: 0,
	}
	m.setVersion(5)
	m.setMode(requestMode)
	m.setLeap(LeapNoWarning)

	if opt.RequestInterleavedMode {
		m.Flags |= flagInterleaved
	}

	var hdr [msgSize]byte
	hdr[0] = m.LiVnMode
	hdr[1] = m.Stratum
	hdr[2] = byte(m.Poll)
	hdr[3] = byte(m.Precision)
	binary.BigEndian.PutUint32(hdr[4:8], uint32(m.RootDelay))
	binary.BigEndian.PutUint32(hdr[8:12], uint32(m.RootDisp))
	hdr[12] = m.Timescale
	hdr[13] = m.Era
	binary.BigEndian.PutUint16(hdr[14:16], m.Flags)
	binary.BigEndian.PutUint64(hdr[16:24], m.ServerCookie)
	binary.BigEndian.PutUint64(hdr[24:32], m.ClientCookie)
	binary.BigEndian.PutUint64(hdr[32:40], uint64(m.ReceiveTime))
	binary.BigEndian.PutUint64(hdr[40:48], uint64(m.TransmitTime))
	buf.Write(hdr[:])

	// The draft identification extension field will be removed once NTPv5 is
	// finalized.
	writeExtDraftID(buf)

	if opt.RequestReferenceID.ChunkSize > 0 {
		request := opt.RequestReferenceID
		if request.ChunkOffset+request.ChunkSize > 512 ||
			request.ChunkOffset%4 != 0 ||
			request.ChunkSize%4 != 0 {
			return ErrInvalidReferenceRequest
		}
		writeExtRefIDRequest(buf, opt.RequestReferenceID)
	}

	if opt.RequestSupportedVersions {
		writeExtServerInfo(buf)
	}

	if opt.RequestReferenceTime {
		writeRefTimestamp(buf)
	}

	if opt.RequestMonotonic {
		writeExtMonotonicTimestamp(buf)
	}

	if opt.AdditionalTimescales != nil {
		visited := make(map[Timescale]bool)
		visited[opt.Timescale] = true
		for _, ts := range opt.AdditionalTimescales {
			if !visited[ts] {
				visited[ts] = true
				writeExtSecondaryTimestamp(buf, ts)
			}
		}
	}

	// Allow package extensions to process modify the transmit buffer.
	for _, e := range opt.Extensions {
		if err := e.ProcessQuery(buf); err != nil {
			return err
		}
	}

	return nil
}

// parseV5Response parses the NTPv5 response message from a buffer.
func parseV5Response(data []byte) (*messageV5, error) {
	if len(data) < msgSize {
		return nil, ErrInvalidTime
	}

	m := &messageV5{}
	m.LiVnMode = data[0]
	m.Stratum = data[1]
	m.Poll = int8(data[2])
	m.Precision = int8(data[3])
	m.RootDelay = timeShortV5(binary.BigEndian.Uint32(data[4:8]))
	m.RootDisp = timeShortV5(binary.BigEndian.Uint32(data[8:12]))
	m.Timescale = data[12]
	m.Era = data[13]
	m.Flags = binary.BigEndian.Uint16(data[14:16])
	m.ServerCookie = binary.BigEndian.Uint64(data[16:24])
	m.ClientCookie = binary.BigEndian.Uint64(data[24:32])
	m.ReceiveTime = timestamp(binary.BigEndian.Uint64(data[32:40]))
	m.TransmitTime = timestamp(binary.BigEndian.Uint64(data[40:48]))

	// Check for invalid fields in the response message.
	if m.getMode() != responseMode {
		return nil, ErrInvalidMode
	}
	if m.TransmitTime == timestamp(0) {
		return nil, ErrInvalidTransmitTime
	}
	if m.ReceiveTime > m.TransmitTime && !v5EraWrap(m.ReceiveTime, m.TransmitTime) {
		return nil, ErrServerTickedBackwards
	}
	if m.getVersion() != 5 {
		return nil, ErrInvalidProtocolVersion
	}

	return m, nil
}

// writeBE16 appends a big-endian uint16 to the buffer without allocating.
func writeBE16(buf *bytes.Buffer, v uint16) {
	var b [2]byte
	binary.BigEndian.PutUint16(b[:], v)
	buf.Write(b[:])
}

// writeBE32 appends a big-endian uint32 to the buffer without allocating.
func writeBE32(buf *bytes.Buffer, v uint32) {
	var b [4]byte
	binary.BigEndian.PutUint32(b[:], v)
	buf.Write(b[:])
}

// writeBE64 appends a big-endian uint64 to the buffer without allocating.
func writeBE64(buf *bytes.Buffer, v uint64) {
	var b [8]byte
	binary.BigEndian.PutUint64(b[:], v)
	buf.Write(b[:])
}

func writeExtDraftID(buf *bytes.Buffer) {
	writeBE16(buf, uint16(extDraftID))
	writeBE16(buf, uint16(4+len(draftID)))
	buf.WriteString(draftID)
	buf.Write(pad(len(draftID)))
}

func writeExtRefIDRequest(buf *bytes.Buffer, req ReferenceIDRequest) {
	writeBE16(buf, uint16(extRefIDReq))
	writeBE16(buf, req.ChunkSize+4)
	writeBE16(buf, req.ChunkOffset)
	buf.Write(zeroBytes[:req.ChunkSize-2])
}

func writeExtServerInfo(buf *bytes.Buffer) {
	writeBE16(buf, uint16(extServerInfo))
	writeBE16(buf, 8)
	writeBE32(buf, 0)
}

func writeExtMAC(buf *bytes.Buffer, keyID uint32, mac []byte) {
	writeBE16(buf, uint16(extMAC))
	writeBE16(buf, uint16(8+len(mac)))
	writeBE32(buf, keyID)
	buf.Write(mac)
}

func writeExtCorrection(buf *bytes.Buffer) {
	writeBE16(buf, uint16(extCorrection))
	writeBE16(buf, 28)
	buf.Write(zeroBytes[:24])
}

func writeRefTimestamp(buf *bytes.Buffer) {
	writeBE16(buf, uint16(extRefTimestamp))
	writeBE16(buf, 12)
	writeBE64(buf, 0)
}

func writeExtMonotonicTimestamp(buf *bytes.Buffer) {
	writeBE16(buf, uint16(extMonotonicTimestamp))
	writeBE16(buf, 16)
	writeBE32(buf, 0)
	writeBE64(buf, 0)
}

func writeExtSecondaryTimestamp(buf *bytes.Buffer, timescale Timescale) {
	writeBE16(buf, uint16(extSecondaryTimestamp))
	writeBE16(buf, 16)
	buf.WriteByte(uint8(timescale))
	buf.Write(zeroBytes[:11])
}

var padBytes = make([]byte, 4)

func padlen(len int) int {
	return (len + 3) & ^3
}

func pad(len int) []byte {
	return padBytes[:padlen(len)-len]
}
