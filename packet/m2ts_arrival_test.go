/*
MIT License

Copyright 2016 Comcast Cable Communications Management, LLC

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/

package packet_test

import (
	"bytes"
	"encoding/binary"
	"errors"
	"io"
	"testing"

	"github.com/Comcast/gots/v3/packet"
	"github.com/Comcast/gots/v3/psi"
	"github.com/Comcast/gots/v3/task_review/taskcheck"
)

const (
	testATSMod  = 1 << 30
	testATSMask = testATSMod - 1
	testMaxJump = 1000
)

// m2tsPrefix encodes a four byte M2TS prefix in network byte order: the top
// two bits are the copy permission and the low 30 bits are the arrival
// timestamp.
func m2tsPrefix(cp byte, ats uint32) [packet.M2TSPrefixSize]byte {
	var b [packet.M2TSPrefixSize]byte
	binary.BigEndian.PutUint32(b[:], (uint32(cp&0x3)<<30)|(ats&testATSMask))
	return b
}

// m2tsRecord prepends a hand written prefix to a real gots transport packet.
func m2tsRecord(pkt *packet.Packet, cp byte, ats uint32) []byte {
	rec := make([]byte, packet.M2TSRecordSize)
	pfx := m2tsPrefix(cp, ats)
	copy(rec[:packet.M2TSPrefixSize], pfx[:])
	copy(rec[packet.M2TSPrefixSize:], pkt[:])
	return rec
}

// taggedPayload builds a deterministic payload carrying tag in every byte
// relation, so individual packets can be recognized after delivery.
func taggedPayload(tag byte) []byte {
	pay := make([]byte, 120)
	for i := range pay {
		pay[i] = tag ^ byte(i)
	}
	return pay
}

// fragReader returns its data through arbitrarily small reads.
type fragReader struct {
	data []byte
	size int
}

func (f *fragReader) Read(p []byte) (int, error) {
	if len(f.data) == 0 {
		return 0, io.EOF
	}
	n := f.size
	if n > len(p) {
		n = len(p)
	}
	if n > len(f.data) {
		n = len(f.data)
	}
	copy(p, f.data[:n])
	f.data = f.data[n:]
	return n, nil
}

func drain(t *testing.T, c *taskcheck.C, r *packet.M2TSReader) ([]*packet.ArrivalPacket, error) {
	t.Helper()
	var got []*packet.ArrivalPacket
	for {
		ap, err := r.Read()
		if err != nil {
			return got, err
		}
		got = append(got, ap)
	}
}

// TestTaskM2TSClockGenerations covers duplicate arrival ticks, a 30 bit
// timestamp wrap inside one generation, an oversized positive jump and a
// backwards move, each of which must close the clock generation, plus prefix
// field decoding and byte offsets relative to the reader start.
func TestTaskM2TSClockGenerations(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const maxATS = testATSMask
		specs := []struct {
			pid   int
			cc    uint8
			cp    byte
			ats   uint32
			gen   int
			start bool
		}{
			{0x100, 0, 0, maxATS - 200, 1, true},
			{0x101, 1, 3, maxATS - 200, 1, false}, // duplicate tick: delta zero
			{0x102, 2, 1, maxATS - 50, 1, false},  // narrow forward step
			{0x103, 3, 2, 200, 1, false},          // wraps the 30 bit modulus, narrow forward delta
			{0x104, 4, 0, 1250, 2, true},          // jump larger than maxPositiveJump
			{0x105, 5, 2, 2250, 2, false},         // delta exactly maxPositiveJump stays in generation two
			{0x106, 6, 1, 800, 3, true},           // backwards move
			{0x107, 7, 3, 810, 3, false},
		}

		var stream []byte
		wantPkts := make([]*packet.Packet, len(specs))
		for i, s := range specs {
			pkt := packet.CreatePacketWithPayload(s.pid, s.cc, taggedPayload(byte(i+1)))
			wantPkts[i] = pkt
			stream = append(stream, m2tsRecord(pkt, s.cp, s.ats)...)
		}

		r := packet.NewM2TSReader(bytes.NewReader(stream), testMaxJump, 256)
		got, derr := drain(t, c, r)
		c.Check(errors.Is(derr, io.EOF), "clean stream must end at io.EOF, got %v", derr)
		c.Check(len(got) == len(specs), "delivered %d packets, want %d", len(got), len(specs))
		c.Check(r.Offset() == int64(len(stream)), "final offset %d, want %d", r.Offset(), len(stream))

		for i, s := range specs {
			if i >= len(got) {
				break
			}
			ap := got[i]
			c.Check(ap.ArrivalTime == s.ats, "pkt %d arrival %d, want %d", i, ap.ArrivalTime, s.ats)
			c.Check(ap.CopyPermission == s.cp, "pkt %d copy permission %d, want %d", i, ap.CopyPermission, s.cp)
			c.Check(ap.Generation == s.gen, "pkt %d generation %d, want %d", i, ap.Generation, s.gen)
			c.Check(ap.GenerationStart == s.start, "pkt %d generation start %v, want %v", i, ap.GenerationStart, s.start)
			c.Check(ap.Offset == int64(i*packet.M2TSRecordSize), "pkt %d offset %d, want %d", i, ap.Offset, i*packet.M2TSRecordSize)

			wantPrefix := m2tsPrefix(s.cp, s.ats)
			c.Check(ap.PrefixBytes == wantPrefix, "pkt %d raw prefix bytes mismatch", i)
			c.Check(packet.Pid(&ap.Packet) == s.pid, "pkt %d pid %d, want %d", i, packet.Pid(&ap.Packet), s.pid)
			c.Check(packet.ContinuityCounter(&ap.Packet) == s.cc, "pkt %d cc %d, want %d", i, packet.ContinuityCounter(&ap.Packet), s.cc)
			c.Check(packet.Equal(&ap.Packet, wantPkts[i]), "pkt %d delivered bytes differ from the original packet", i)
			gotPay, perr := packet.Payload(&ap.Packet)
			wantPay := taggedPayload(byte(i + 1))
			c.Check(perr == nil && len(gotPay) >= len(wantPay) && bytes.Equal(gotPay[:len(wantPay)], wantPay), "pkt %d payload mismatch: %v", i, perr)
		}

		_, err := r.Read()
		c.Check(errors.Is(err, io.EOF), "clean boundary EOF, got %v", err)
		c.Check(r.Generation() == 3, "final generation %d, want 3", r.Generation())
	})
}

// TestTaskM2TSRealignFalseSync drives physical damage containing a decoy
// triple of 192 byte spaced 0x47 syncs with an implausible prefix step and
// 0x47 bytes floating in real packet payloads; neither may win realignment.
func TestTaskM2TSRealignFalseSync(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		r0 := packet.CreatePacketWithPayload(0x200, 0, taggedPayload(0x0A))
		r1 := packet.CreatePacketWithPayload(0x201, 1, taggedPayload(0x0B))
		r2 := packet.CreatePacketWithPayload(0x202, 2, taggedPayload(0x0C))
		r3 := packet.CreatePacketWithPayload(0x203, 3, taggedPayload(0x0D))

		// Plant payload false syncs at the same payload index in every real
		// record: they land 192 bytes apart, mimicking packet headers. The
		// four byte "prefix" ahead of the payload sync is forced to take a
		// backwards arrival step so the candidate cannot confirm.
		for _, p := range []*packet.Packet{r1, r2} {
			pay, _ := packet.Payload(p)
			binary.BigEndian.PutUint32(pay[6:10], 10)
			pay[10] = packet.SyncByte
		}
		pay2, _ := packet.Payload(r2)
		binary.BigEndian.PutUint32(pay2[6:10], 5) // backwards from the r1 decoy prefix
		pay3, _ := packet.Payload(r3)
		pay3[10] = packet.SyncByte

		const damage = 400
		var stream []byte
		stream = append(stream, m2tsRecord(r0, 0, 1000)...)
		garbage := make([]byte, damage)
		for i := range garbage {
			garbage[i] = 0x11
		}
		garbage[4] = 0x22 // current boundary loses its transport sync
		// Decoy candidate at damage offset 8: three spaced syncs, bad step.
		garbage[8+3] = packet.SyncByte
		garbage[8+192+3] = packet.SyncByte
		garbage[8+384+3] = packet.SyncByte
		binary.BigEndian.PutUint32(garbage[8:12], 900000)
		binary.BigEndian.PutUint32(garbage[8+192:8+196], 10) // backwards
		stream = append(stream, garbage...)
		trueStart := int64(packet.M2TSRecordSize + damage)
		stream = append(stream, m2tsRecord(r1, 2, 20000)...)
		stream = append(stream, m2tsRecord(r2, 2, 20300)...)
		stream = append(stream, m2tsRecord(r3, 2, 20600)...)

		r := packet.NewM2TSReader(&fragReader{data: append([]byte(nil), stream...), size: 7}, testMaxJump, 500)
		got, derr := drain(t, c, r)
		c.Check(errors.Is(derr, io.EOF), "realigned stream must end at io.EOF, got %v", derr)
		c.Check(len(got) == 4, "delivered %d packets, want 4, no tentative data may escape", len(got))
		if len(got) == 4 {
			c.Check(got[0].Offset == 0 && got[0].Generation == 1 && got[0].GenerationStart, "first packet anchorage wrong")
			c.Check(packet.Equal(&got[0].Packet, r0), "first packet corrupted before damage")
			c.Check(got[1].Offset == trueStart, "realigned offset %d, want %d", got[1].Offset, trueStart)
			c.Check(got[1].Generation == 2 && got[1].GenerationStart, "new generation must be published at new alignment")
			c.Check(got[2].Offset == trueStart+packet.M2TSRecordSize && got[2].Generation == 2, "second realigned packet wrong")
			c.Check(got[3].Offset == trueStart+2*packet.M2TSRecordSize && got[3].Generation == 2, "third realigned packet wrong")
			c.Check(packet.Equal(&got[1].Packet, r1), "realigned r1 bytes mismatch")
			c.Check(packet.Equal(&got[2].Packet, r2), "realigned r2 bytes mismatch")
			c.Check(packet.Equal(&got[3].Packet, r3), "realigned r3 bytes mismatch")
		}

		// The same damage must fail once the budget cannot reach the true
		// boundary, and nothing past the last good packet is delivered.
		short := packet.NewM2TSReader(bytes.NewReader(stream), testMaxJump, 100)
		first, ferr := short.Read()
		c.Check(ferr == nil && first != nil && first.Offset == 0, "budget run must still deliver the first packet")
		_, aerr := short.Read()
		c.Check(errors.Is(aerr, packet.ErrM2TSAlignment), "want ErrM2TSAlignment within short budget, got %v", aerr)

		// With no scan budget at all the damaged boundary is unreachable.
		zero := packet.NewM2TSReader(bytes.NewReader(stream), testMaxJump, 0)
		zfirst, zerr := zero.Read()
		c.Check(zerr == nil && zfirst != nil && zfirst.Offset == 0, "zero budget must still deliver the aligned first packet")
		_, zaerr := zero.Read()
		c.Check(errors.Is(zaerr, packet.ErrM2TSAlignment), "want ErrM2TSAlignment with zero budget, got %v", zaerr)

		// Leading garbage before any generation: the first packet must be
		// found and start generation one at its true offset.
		var lead []byte
		lead = append(lead, make([]byte, 30)...)
		lead = append(lead, m2tsRecord(r1, 0, 30000)...)
		lead = append(lead, m2tsRecord(r2, 0, 30300)...)
		lead = append(lead, m2tsRecord(r3, 0, 30600)...)
		lr := packet.NewM2TSReader(&fragReader{data: lead, size: 1}, testMaxJump, 200)
		lgot, lerr := drain(t, c, lr)
		c.Check(errors.Is(lerr, io.EOF), "leading garbage run must end at io.EOF, got %v", lerr)
		c.Check(len(lgot) == 3, "leading garbage run delivered %d packets, want 3", len(lgot))
		if len(lgot) == 3 {
			c.Check(lgot[0].Offset == 30 && lgot[0].Generation == 1 && lgot[0].GenerationStart, "first generation not anchored at 30")
			c.Check(packet.Equal(&lgot[0].Packet, r1), "leading-garbage r1 bytes mismatch")
			c.Check(lgot[1].Generation == 1 && lgot[2].Generation == 1, "generation must continue after realignment")
		}
	})
}

// TestTaskM2TSDeletedByte removes one byte inside a frame after its header.
// The damaged frame is still delivered at its old boundary, but the next
// boundary shifts one byte backwards; realignment must recover the true
// sync inside the one record lookback, including under one byte reads.
func TestTaskM2TSDeletedByte(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		originals := make([]*packet.Packet, 5)
		var intact []byte
		for i := range originals {
			pkt := packet.CreatePacketWithPayload(0x300+i, uint8(i), taggedPayload(byte(0x20+i)))
			originals[i] = pkt
			intact = append(intact, m2tsRecord(pkt, 1, 5000+uint32(i)*300)...)
		}

		const deletedAbs = 250 // inside record one, after its prefix and sync
		c.Check(deletedAbs > packet.M2TSPrefixSize, "deletion point must leave the header intact")
		damaged := append(append([]byte(nil), intact[:deletedAbs]...), intact[deletedAbs+1:]...)

		for _, frag := range []int{1, 7, 4096} {
			r := packet.NewM2TSReader(&fragReader{data: append([]byte(nil), damaged...), size: frag}, testMaxJump, 64)
			got, derr := drain(t, c, r)
			c.Check(errors.Is(derr, io.EOF), "frag %d want clean EOF, got %v", frag, derr)
			c.Check(len(got) == 5, "frag %d delivered %d packets, want 5", frag, len(got))
			if len(got) != 5 {
				continue
			}
			c.Check(got[0].Offset == 0 && got[0].Generation == 1, "frag %d first packet wrong", frag)
			c.Check(packet.Equal(&got[0].Packet, originals[0]), "frag %d first packet bytes wrong", frag)

			// The frame containing the deletion is physically still framed at
			// 192 and keeps its original prefix, so it is delivered as-is.
			c.Check(got[1].Offset == packet.M2TSRecordSize && got[1].Generation == 1, "frag %d damaged frame position wrong", frag)
			headerGood := bytes.Equal(got[1].Packet[:deletedAbs-packet.M2TSRecordSize-packet.M2TSPrefixSize],
				originals[1][:deletedAbs-packet.M2TSRecordSize-packet.M2TSPrefixSize])
			c.Check(headerGood, "frag %d pre-deletion header bytes must survive", frag)

			// Everything from record two shifts back by exactly one byte and
			// starts a new generation at the recovered alignment.
			for i := 2; i < 5; i++ {
				wantOff := int64(i*packet.M2TSRecordSize - 1)
				c.Check(got[i].Offset == wantOff, "frag %d pkt %d offset %d, want %d", frag, i, got[i].Offset, wantOff)
				c.Check(got[i].Generation == 2, "frag %d pkt %d generation %d, want 2", frag, i, got[i].Generation)
				c.Check(got[i].GenerationStart == (i == 2), "frag %d pkt %d generation start flag wrong", frag, i)
				c.Check(packet.Equal(&got[i].Packet, originals[i]), "frag %d pkt %d recovered bytes mismatch", frag, i)
				c.Check(packet.Pid(&got[i].Packet) == 0x300+i, "frag %d pkt %d pid wrong", frag, i)
				c.Check(packet.ContinuityCounter(&got[i].Packet) == uint8(i), "frag %d pkt %d cc wrong", frag, i)
			}
		}
	})
}

// TestTaskM2TSHalfSpace proves the modular half space rule is independent of
// the caller's maximum positive jump: even with the jump limit opened all the
// way, a backwards move and a delta on the 2^29 boundary still close the
// generation, while ordinary forward steps keep it.
func TestTaskM2TSHalfSpace(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const half = int64(1) << 29
		const mod = int64(1) << 30
		openJump := uint32(mod - 1)
		specs := []struct {
			ats   uint32
			gen   int
			start bool
		}{
			{1000, 1, true},
			{500, 2, true},                      // backwards: modular delta lands in the half space
			{600, 2, false},                     // narrow forward step inside generation two
			{600 + uint32(half), 3, true},       // delta exactly the 2^29 half space boundary
			{600 + uint32(half) + 10, 3, false}, // small forward step continues generation three
		}

		var stream []byte
		for i, s := range specs {
			pkt := packet.CreatePacketWithPayload(0x500+i, uint8(i), taggedPayload(byte(0x50+i)))
			stream = append(stream, m2tsRecord(pkt, 0, s.ats)...)
		}

		r := packet.NewM2TSReader(bytes.NewReader(stream), openJump, 64)
		got, derr := drain(t, c, r)
		c.Check(errors.Is(derr, io.EOF), "half space stream must end at io.EOF, got %v", derr)
		c.Check(len(got) == len(specs), "delivered %d packets, want %d", len(got), len(specs))
		for i, s := range specs {
			if i >= len(got) {
				break
			}
			c.Check(got[i].ArrivalTime == s.ats, "pkt %d arrival %d, want %d", i, got[i].ArrivalTime, s.ats)
			c.Check(got[i].Generation == s.gen, "pkt %d generation %d, want %d", i, got[i].Generation, s.gen)
			c.Check(got[i].GenerationStart == s.start, "pkt %d generation start %v, want %v", i, got[i].GenerationStart, s.start)
		}
		c.Check(r.Generation() == 3, "final generation %d, want 3", r.Generation())
	})
}

// TestTaskM2TSTruncationAndEOF distinguishes a clean boundary EOF from a
// partial trailing record, including a partial prefix.
func TestTaskM2TSTruncationAndEOF(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		p0 := packet.CreatePacketWithPayload(0x400, 0, taggedPayload(0x40))
		p1 := packet.CreatePacketWithPayload(0x401, 1, taggedPayload(0x41))
		two := append(m2tsRecord(p0, 0, 7000), m2tsRecord(p1, 0, 7300)...)

		clean := packet.NewM2TSReader(bytes.NewReader(two), testMaxJump, 64)
		got, cerr := drain(t, c, clean)
		c.Check(errors.Is(cerr, io.EOF), "boundary aligned end must be io.EOF, got %v", cerr)
		c.Check(len(got) == 2, "clean stream delivered %d packets, want 2", len(got))

		empty := packet.NewM2TSReader(bytes.NewReader(nil), testMaxJump, 64)
		_, err := empty.Read()
		c.Check(errors.Is(err, io.EOF), "empty stream must be io.EOF, got %v", err)

		partial := append(append([]byte(nil), two...), make([]byte, 37)...)
		tr := packet.NewM2TSReader(bytes.NewReader(partial), testMaxJump, 64)
		tgot, terr0 := drain(t, c, tr)
		c.Check(errors.Is(terr0, packet.ErrM2TSTruncated), "half packet tail must be ErrM2TSTruncated, got %v", terr0)
		c.Check(len(tgot) == 2, "truncated stream delivered %d packets, want 2", len(tgot))
		_, terr := tr.Read()
		c.Check(errors.Is(terr, packet.ErrM2TSTruncated), "truncation must remain reported on the next read, got %v", terr)

		tiny := append(append([]byte(nil), m2tsRecord(p0, 0, 7000)...), 0x00, 0x11)
		ir := packet.NewM2TSReader(&fragReader{data: tiny, size: 1}, testMaxJump, 64)
		igot, ierr0 := drain(t, c, ir)
		c.Check(errors.Is(ierr0, packet.ErrM2TSTruncated), "partial prefix must be ErrM2TSTruncated, got %v", ierr0)
		c.Check(len(igot) == 1, "prefix-only tail run delivered %d packets, want 1", len(igot))
		_, ierr := ir.Read()
		c.Check(errors.Is(ierr, packet.ErrM2TSTruncated), "prefix truncation must remain reported, got %v", ierr)
	})
}

// TestTaskM2TSPlainTSRegression proves the ordinary 188 byte packet path and
// its existing consumers keep their interface and behavior; the M2TS prefix
// is never fed into plain TS parsing.
func TestTaskM2TSPlainTSRegression(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		var plain bytes.Buffer
		plain.Write(packet.TestPatPacket[:])
		null := packet.Create(packet.NullPacketPid)
		plain.Write(null[:])
		c.Check(plain.Len() == 2*packet.PacketSize, "plain TS fixture size %d", plain.Len())

		pat, err := psi.ReadPAT(bytes.NewReader(plain.Bytes()))
		c.Check(err == nil, "plain TS PAT read failed: %v", err)
		if err == nil {
			c.Check(len(pat.ProgramMap()) == 1, "plain TS PAT program count %d", len(pat.ProgramMap()))
			c.Check(pat.ProgramMap()[1] == 100, "plain TS PAT program map %v", pat.ProgramMap())
		}
	})
}
