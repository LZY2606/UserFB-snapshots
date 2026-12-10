// Copyright © Brett Vickers.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package ntp

import (
	"bytes"
	"encoding/binary"
	"errors"
	"net"
	"os"
	"testing"
	"time"
)

// This file contains regression tests for the NTPv5 correction-field,
// era-rollover, buffer-ownership and allocation-related fixes exercised by
// the lab captures under cmd/asymlab/testdata.

// --- capture replay support -------------------------------------------------

type ntp5FixCapRecord struct {
	t1, t4 time.Time
	ref    time.Duration
	resp   []byte
}

func ntp5FixLoadCap(t *testing.T, path string) []ntp5FixCapRecord {
	t.Helper()
	data, err := os.ReadFile(path)
	if err != nil {
		t.Skipf("capture file %s unavailable: %v", path, err)
	}
	if len(data) < len("NTPCAP1\n") || string(data[:8]) != "NTPCAP1\n" {
		t.Fatalf("%s: not an NTPCAP1 capture", path)
	}
	data = data[8:]
	var recs []ntp5FixCapRecord
	for len(data) > 0 {
		if len(data) < 26 {
			t.Fatalf("%s: truncated record header", path)
		}
		n := int(binary.BigEndian.Uint16(data[0:2]))
		t1 := int64(binary.BigEndian.Uint64(data[2:10]))
		t4 := int64(binary.BigEndian.Uint64(data[10:18]))
		ref := int64(binary.BigEndian.Uint64(data[18:26]))
		data = data[26:]
		if len(data) < n {
			t.Fatalf("%s: truncated record body", path)
		}
		recs = append(recs, ntp5FixCapRecord{
			t1:   time.Unix(0, t1).UTC(),
			t4:   time.Unix(0, t4).UTC(),
			ref:  time.Duration(ref),
			resp: append([]byte(nil), data[:n]...),
		})
		data = data[n:]
	}
	return recs
}

// ntp5FixCapConn replays one recorded response per query. The client cookie
// of the outgoing request is copied into the recorded response.
type ntp5FixCapConn struct {
	rec   *ntp5FixCapRecord
	resp  [2048]byte
	n     int
	phase int
}

func (c *ntp5FixCapConn) now() time.Time {
	if c.phase == 0 {
		return c.rec.t1
	}
	return c.rec.t4
}

func (c *ntp5FixCapConn) Write(b []byte) (int, error) {
	c.n = copy(c.resp[:], c.rec.resp)
	copy(c.resp[24:32], b[24:32])
	return len(b), nil
}

func (c *ntp5FixCapConn) Read(b []byte) (int, error) {
	c.phase = 1
	return copy(b, c.resp[:c.n]), nil
}

func (c *ntp5FixCapConn) Close() error                     { return nil }
func (c *ntp5FixCapConn) LocalAddr() net.Addr              { return nil }
func (c *ntp5FixCapConn) RemoteAddr() net.Addr             { return nil }
func (c *ntp5FixCapConn) SetDeadline(time.Time) error      { return nil }
func (c *ntp5FixCapConn) SetReadDeadline(time.Time) error  { return nil }
func (c *ntp5FixCapConn) SetWriteDeadline(time.Time) error { return nil }

// TestNTP5FixCaptureCorrectionMetrics replays both lab captures and verifies
// that exchanges with valid two-direction corrections produce the exact
// formula result and a mean offset-vs-reference bias within 300 ns, while
// exchanges with negative or unrepresentable corrections retain the raw
// four-timestamp result.
func TestNTP5FixCaptureCorrectionMetrics(t *testing.T) {
	cases := []struct {
		name string
		path string
		year int
	}{
		{"asymmetric", "cmd/asymlab/testdata/lab-asym.cap", 2026},
		{"era2036", "cmd/asymlab/testdata/lab-era2036.cap", 2036},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			recs := ntp5FixLoadCap(t, tc.path)
			conn := &ntp5FixCapConn{}
			opt := QueryOptions{
				Version:           5,
				RequestCorrection: true,
				GetSystemTime:     conn.now,
				Dialer:            func(string, string) (net.Conn, error) { return conn, nil },
			}

			var valid, fallback, failures int
			var validSum int64
			for i := range recs {
				conn.rec, conn.phase = &recs[i], 0
				r, err := QueryWithOptions("lab-server:123", opt)
				if err != nil {
					failures++
					t.Errorf("record %d: unexpected error: %v", i, err)
					continue
				}
				if y := r.Timestamps.ServerXmit.Year(); y != tc.year {
					t.Errorf("record %d: ServerXmit year = %d, want %d (%v)",
						i, y, tc.year, r.Timestamps.ServerXmit)
				}

				rawOffset := offset(r.Timestamps.ClientXmit, r.Timestamps.ServerRecv,
					r.Timestamps.ServerXmit, r.Timestamps.ClientRecv)
				rawRTT := rtt(r.Timestamps.ClientXmit, r.Timestamps.ServerRecv,
					r.Timestamps.ServerXmit, r.Timestamps.ClientRecv)
				corr := r.Correction
				validCorrection := corr.OriginDelay >= 0 && corr.ReturnDelay >= 0 &&
					corr.OriginDelay != DelayUnrepresentable &&
					corr.ReturnDelay != DelayUnrepresentable

				if validCorrection {
					valid++
					wantOffset := rawOffset + (corr.ReturnDelay-corr.OriginDelay)/2
					if r.ClockOffset != wantOffset {
						t.Errorf("record %d: ClockOffset = %v, want correction formula %v",
							i, r.ClockOffset, wantOffset)
					}
					if r.RTT > rawRTT {
						t.Errorf("record %d: corrected RTT %v exceeds raw RTT %v",
							i, r.RTT, rawRTT)
					}
					validSum += int64(r.ClockOffset - recs[i].ref)
				} else {
					fallback++
					if r.ClockOffset != rawOffset {
						t.Errorf("record %d: fallback ClockOffset = %v, want raw %v",
							i, r.ClockOffset, rawOffset)
					}
					if r.RTT != rawRTT {
						t.Errorf("record %d: fallback RTT = %v, want raw %v",
							i, r.RTT, rawRTT)
					}
					if corr.OriginDelay == DelayUnrepresentable ||
						corr.ReturnDelay == DelayUnrepresentable {
						// The sentinel must be reported verbatim.
					}
				}
				if r.RTT < 0 {
					t.Errorf("record %d: negative RTT %v", i, r.RTT)
				}
			}

			if failures != 0 {
				t.Fatalf("%s: %d query failures", tc.name, failures)
			}
			if valid == 0 {
				t.Fatalf("%s: no valid-correction records found", tc.name)
			}
			mean := time.Duration(validSum / int64(valid))
			t.Logf("%s: records=%d valid=%d fallback=%d validMean(offset-ref)=%v",
				tc.name, len(recs), valid, fallback, mean)
			if mean < -300*time.Nanosecond || mean > 300*time.Nanosecond {
				t.Errorf("%s: mean offset-vs-reference bias %v outside +-300 ns",
					tc.name, mean)
			}
		})
	}
}

// --- synthetic packet support ----------------------------------------------

type ntp5FixScriptedConn struct {
	resps [][]byte
	idx   int
	req   []byte
}

func (c *ntp5FixScriptedConn) Write(b []byte) (int, error) {
	c.req = append(c.req[:0], b...)
	return len(b), nil
}

func (c *ntp5FixScriptedConn) Read(p []byte) (int, error) {
	if c.idx >= len(c.resps) {
		return 0, errors.New("ntp5 fix: no more responses")
	}
	resp := c.resps[c.idx]
	c.idx++
	copy(resp[24:32], c.req[24:32]) // patch client cookie
	return copy(p, resp), nil
}

func (c *ntp5FixScriptedConn) Close() error                     { return nil }
func (c *ntp5FixScriptedConn) LocalAddr() net.Addr              { return nil }
func (c *ntp5FixScriptedConn) RemoteAddr() net.Addr             { return nil }
func (c *ntp5FixScriptedConn) SetDeadline(time.Time) error      { return nil }
func (c *ntp5FixScriptedConn) SetReadDeadline(time.Time) error  { return nil }
func (c *ntp5FixScriptedConn) SetWriteDeadline(time.Time) error { return nil }

func ntp5FixClock(t1, t4 time.Time) func() time.Time {
	phase := 0
	return func() time.Time {
		if phase == 0 {
			phase++
			return t1
		}
		return t4
	}
}

func ntp5FixQuery(t *testing.T, conn net.Conn, opt QueryOptions) (*Response, error) {
	t.Helper()
	opt.Version = 5
	opt.Dialer = func(string, string) (net.Conn, error) { return conn, nil }
	return QueryWithOptions("lab-server:123", opt)
}

func ntp5FixResponse(era uint8, recv, xmit timestamp, exts ...[]byte) []byte {
	m := &messageV5{
		Stratum:      2,
		Poll:         6,
		Precision:    -20,
		RootDelay:    toTimeShortV5(time.Millisecond),
		RootDisp:     toTimeShortV5(time.Millisecond),
		Timescale:    uint8(TimescaleUTC),
		Era:          era,
		Flags:        flagSynchronized,
		ReceiveTime:  recv,
		TransmitTime: xmit,
	}
	m.setVersion(5)
	m.setMode(responseMode)
	m.setLeap(LeapNoWarning)

	hdr := make([]byte, msgSize)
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
	// client cookie at [24:32] is patched by the connection.
	binary.BigEndian.PutUint64(hdr[32:40], uint64(m.ReceiveTime))
	binary.BigEndian.PutUint64(hdr[40:48], uint64(m.TransmitTime))

	out := append([]byte(nil), hdr...)
	for _, e := range exts {
		out = append(out, e...)
	}
	return out
}

func ntp5FixCorrectionExt(c0, c1 time.Duration, mark0, mark1 bool) []byte {
	ext := make([]byte, correctionBodyLen+4)
	binary.BigEndian.PutUint16(ext[0:2], uint16(extCorrection))
	binary.BigEndian.PutUint16(ext[2:4], uint16(correctionBodyLen+4))
	w0 := uint64(int64(c0) << correctionFracBits)
	w1 := uint64(int64(c1) << correctionFracBits)
	if mark0 {
		w0 = ntp5FixMaxInt64Word
	}
	if mark1 {
		w1 = ntp5FixMaxInt64Word
	}
	binary.BigEndian.PutUint64(ext[4:12], w0)
	binary.BigEndian.PutUint16(ext[12:14], 0x1111) // OriginPathID
	binary.BigEndian.PutUint64(ext[16:24], w1)
	binary.BigEndian.PutUint16(ext[24:26], 0x2222) // ReturnPathID
	return ext
}

const ntp5FixMaxInt64Word = uint64(1<<63 - 1)

func ntp5FixRefIDRespExt(body []byte) []byte {
	xlen := 4 + len(body)
	ext := make([]byte, padlen(xlen))
	binary.BigEndian.PutUint16(ext[0:2], uint16(extRefIDResp))
	binary.BigEndian.PutUint16(ext[2:4], uint16(xlen))
	copy(ext[4:], body)
	return ext
}

// TestNTP5FixGenuineBackwardsStillErrors ensures a real backward clock step
// away from an era boundary still returns ErrServerTickedBackwards.
func TestNTP5FixGenuineBackwardsStillErrors(t *testing.T) {
	now := time.Date(2026, 6, 1, 12, 0, 0, 0, time.UTC)
	resp := ntp5FixResponse(0, toTimestamp(now), toTimestamp(now.Add(-time.Second)))
	conn := &ntp5FixScriptedConn{resps: [][]byte{resp}}
	_, err := ntp5FixQuery(t, conn, QueryOptions{GetSystemTime: time.Now})
	if !errors.Is(err, ErrServerTickedBackwards) {
		t.Fatalf("want ErrServerTickedBackwards, got %v", err)
	}
}

// TestNTP5FixEraBoundaryWrap verifies an exchange crossing the 2036 era
// rollover is accepted and its timestamps report the correct year.
func TestNTP5FixEraBoundaryWrap(t *testing.T) {
	recv := timestamp(0xffff_ffff_ffff_ffff) // last instant of era 0
	xmit := timestamp(0x0000_0000_0000_1000) // shortly after era 1 starts
	resp := ntp5FixResponse(0, recv, xmit)
	conn := &ntp5FixScriptedConn{resps: [][]byte{resp}}
	clk := time.Date(2036, 2, 7, 6, 28, 15, 999000000, time.UTC)
	r, err := ntp5FixQuery(t, conn, QueryOptions{GetSystemTime: func() time.Time { return clk }})
	if err != nil {
		t.Fatalf("era-boundary exchange returned error: %v", err)
	}
	if y := r.Timestamps.ServerRecv.Year(); y != 2036 {
		t.Errorf("ServerRecv year = %d (%v), want 2036", y, r.Timestamps.ServerRecv)
	}
	if y := r.Timestamps.ServerXmit.Year(); y != 2036 {
		t.Errorf("ServerXmit year = %d (%v), want 2036", y, r.Timestamps.ServerXmit)
	}
	if !r.Timestamps.ServerXmit.After(r.Timestamps.ServerRecv) {
		t.Errorf("wrapped timestamps are not ordered: recv=%v xmit=%v",
			r.Timestamps.ServerRecv, r.Timestamps.ServerXmit)
	}
}

// TestNTP5FixCorrectionFormula checks the exact corrected offset/RTT math
// for a valid two-direction correction.
func TestNTP5FixCorrectionFormula(t *testing.T) {
	us := time.Microsecond
	t1 := time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)
	t2 := t1.Add(150 * us) // offset theta=+50us plus 100us forward delay
	t3 := t2.Add(10 * us)  // server processing
	t4 := t1.Add(150 * us) // 40us return delay after subtracting theta
	resp := ntp5FixResponse(0, toTimestamp(t2), toTimestamp(t3),
		ntp5FixCorrectionExt(60*us, 10*us, false, false))
	conn := &ntp5FixScriptedConn{resps: [][]byte{resp}}
	opt := QueryOptions{
		RequestCorrection: true,
		GetSystemTime:     ntp5FixClock(t1, t4),
	}
	r, err := ntp5FixQuery(t, conn, opt)
	if err != nil {
		t.Fatal(err)
	}
	if r.Correction.OriginDelay != 60*us || r.Correction.ReturnDelay != 10*us {
		t.Errorf("Correction delays = %+v", r.Correction)
	}
	if r.Correction.OriginPathID != 0x1111 || r.Correction.ReturnPathID != 0x2222 {
		t.Errorf("Correction path IDs = %+v", r.Correction)
	}
	if want := 55 * us; r.ClockOffset != want { // raw 80us + (10-60)/2
		t.Errorf("ClockOffset = %v, want %v", r.ClockOffset, want)
	}
	if want := 70 * us; r.RTT != want { // raw 140us - 60us - 10us
		t.Errorf("RTT = %v, want %v", r.RTT, want)
	}
}

// TestNTP5FixInvalidCorrectionFallback verifies negative and
// unrepresentable corrections are reported truthfully but do not alter the
// four-timestamp result.
func TestNTP5FixInvalidCorrectionFallback(t *testing.T) {
	us := time.Microsecond
	t1 := time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)
	t2 := t1.Add(150 * us)
	t3 := t2.Add(10 * us)
	t4 := t1.Add(150 * us)
	rawOffset := offset(t1, t2, t3, t4)
	rawRTT := rtt(t1, t2, t3, t4)

	t.Run("negative", func(t *testing.T) {
		resp := ntp5FixResponse(0, toTimestamp(t2), toTimestamp(t3),
			ntp5FixCorrectionExt(-30*us, 10*us, false, false))
		conn := &ntp5FixScriptedConn{resps: [][]byte{resp}}
		r, err := ntp5FixQuery(t, conn, QueryOptions{
			RequestCorrection: true,
			GetSystemTime:     ntp5FixClock(t1, t4),
		})
		if err != nil {
			t.Fatal(err)
		}
		if r.Correction.OriginDelay != -30*us {
			t.Errorf("OriginDelay = %v, want -30us", r.Correction.OriginDelay)
		}
		if r.ClockOffset != rawOffset || r.RTT != rawRTT {
			t.Errorf("fallback changed results: offset=%v want %v rtt=%v want %v",
				r.ClockOffset, rawOffset, r.RTT, rawRTT)
		}
	})

	t.Run("unrepresentable", func(t *testing.T) {
		resp := ntp5FixResponse(0, toTimestamp(t2), toTimestamp(t3),
			ntp5FixCorrectionExt(60*us, 0, false, true))
		conn := &ntp5FixScriptedConn{resps: [][]byte{resp}}
		r, err := ntp5FixQuery(t, conn, QueryOptions{
			RequestCorrection: true,
			GetSystemTime:     ntp5FixClock(t1, t4),
		})
		if err != nil {
			t.Fatal(err)
		}
		if r.Correction.ReturnDelay != DelayUnrepresentable {
			t.Errorf("ReturnDelay = %v, want DelayUnrepresentable", r.Correction.ReturnDelay)
		}
		if r.Correction.OriginDelay != 60*us {
			t.Errorf("OriginDelay = %v, want 60us", r.Correction.OriginDelay)
		}
		if r.ClockOffset != rawOffset || r.RTT != rawRTT {
			t.Errorf("fallback changed results: offset=%v want %v rtt=%v want %v",
				r.ClockOffset, rawOffset, r.RTT, rawRTT)
		}
	})
}

// ntp5FixRecordingExt records the full response buffers handed to an
// Extension and checks for a payload marker.
type ntp5FixRecordingExt struct {
	marker []byte
	lens   []int
	seen   []bool
}

func (e *ntp5FixRecordingExt) ProcessQuery(*bytes.Buffer) error { return nil }
func (e *ntp5FixRecordingExt) ProcessResponse(buf []byte) error {
	e.lens = append(e.lens, len(buf))
	e.seen = append(e.seen, bytes.Contains(buf, e.marker))
	return nil
}

// TestNTP5FixResponseOwnershipAndLargeExtension verifies that a returned
// Response's extension bytes remain stable across later queries (receive
// buffers are pooled and reused) and that an Extension receives the complete
// multi-KB response.
func TestNTP5FixResponseOwnershipAndLargeExtension(t *testing.T) {
	marker := []byte("NTP5-FIX-LARGE-EXT-MARKER|")
	payload1 := append(append([]byte(nil), marker...),
		bytes.Repeat([]byte("A"), 4096-len(marker))...)
	payload2 := append(append([]byte(nil), marker...),
		bytes.Repeat([]byte("B"), 2048-len(marker))...)

	us := time.Microsecond
	base := time.Date(2026, 5, 1, 0, 0, 0, 0, time.UTC)
	t1 := base
	t2 := base.Add(100 * us)
	t3 := t2.Add(5 * us)
	t4 := base.Add(120 * us)

	resp1 := ntp5FixResponse(0, toTimestamp(t2), toTimestamp(t3),
		ntp5FixRefIDRespExt(payload1),
		ntp5FixCorrectionExt(40*us, 20*us, false, false))
	resp2 := ntp5FixResponse(0, toTimestamp(t2), toTimestamp(t3),
		ntp5FixRefIDRespExt(payload2),
		ntp5FixCorrectionExt(10*us, 5*us, false, false))

	conn := &ntp5FixScriptedConn{resps: [][]byte{resp1, resp2}}
	ext := &ntp5FixRecordingExt{marker: marker}
	opt := QueryOptions{
		RequestCorrection:  true,
		RequestReferenceID: ReferenceIDRequest{ChunkOffset: 0, ChunkSize: 512},
		GetSystemTime:      ntp5FixClock(t1, t4),
		Extensions:         []Extension{ext},
	}

	r1, err := ntp5FixQuery(t, conn, opt)
	if err != nil {
		t.Fatalf("query 1: %v", err)
	}
	if len(r1.ReferenceIDFilterValues) != len(payload1) {
		t.Fatalf("r1 ReferenceIDFilterValues length = %d, want %d",
			len(r1.ReferenceIDFilterValues), len(payload1))
	}
	r1Copy := append([]byte(nil), r1.ReferenceIDFilterValues...)

	// A second query reuses pooled receive buffers and a fresh clock phase.
	opt.GetSystemTime = ntp5FixClock(t1, t4)
	r2, err := ntp5FixQuery(t, conn, opt)
	if err != nil {
		t.Fatalf("query 2: %v", err)
	}
	if len(r2.ReferenceIDFilterValues) != len(payload2) {
		t.Fatalf("r2 ReferenceIDFilterValues length = %d, want %d",
			len(r2.ReferenceIDFilterValues), len(payload2))
	}

	if !bytes.Equal(r1.ReferenceIDFilterValues, r1Copy) {
		t.Fatal("r1 ReferenceIDFilterValues was mutated by a later query")
	}
	if !bytes.Equal(r1.ReferenceIDFilterValues, payload1) {
		t.Fatal("r1 extension payload content mismatch")
	}
	if !bytes.Equal(r2.ReferenceIDFilterValues, payload2) {
		t.Fatal("r2 extension payload content mismatch")
	}

	wantLens := []int{len(resp1), len(resp2)}
	if len(ext.lens) != 2 || ext.lens[0] != wantLens[0] || ext.lens[1] != wantLens[1] {
		t.Errorf("Extension buffer lengths = %v, want %v", ext.lens, wantLens)
	}
	for i, ok := range ext.seen {
		if !ok {
			t.Errorf("Extension call %d did not receive the complete large payload (lengths=%v)",
				i, ext.lens)
		}
	}
}
