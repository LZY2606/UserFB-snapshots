// © 2026 Steve McCoy under the MIT license. See LICENSE for details.

package ogg

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"strings"
	"testing"

	"mccoy.space/g/ogg/task_support/taskcheck"
)

// resumeSerial is the expected single logical-stream serial used by the
// recovery regression.
const resumeSerial uint32 = 0x5245534D // "RESM"

// resumeMemFile is an in-memory addressable recording file with append-only
// writes and explicit trimming, standing in for the device's media file.
type resumeMemFile struct {
	data []byte
}

func (m *resumeMemFile) ReadAt(p []byte, off int64) (int, error) {
	if off < 0 || off > int64(len(m.data)) {
		return 0, io.EOF
	}
	n := copy(p, m.data[off:])
	if n < len(p) {
		return n, io.EOF
	}
	return n, nil
}

func (m *resumeMemFile) Write(p []byte) (int, error) {
	m.data = append(m.data, p...)
	return len(p), nil
}

func (m *resumeMemFile) Truncate(n int64) error {
	if n < 0 || n > int64(len(m.data)) {
		return fmt.Errorf("truncate %d outside file length %d", n, len(m.data))
	}
	m.data = m.data[:n]
	return nil
}

// resumeLayoutPage is the independently parsed layout of one reference page.
type resumeLayoutPage struct {
	off        int64
	size       int64
	seq        uint32
	crc        uint32
	granule    int64
	serial     uint32
	headerType byte
	nsegs      int
	lastLacing byte
}

// parseResumeLayout walks data with its own header/lacing parser and verifies
// every page CRC. It is independent of ResumeRecording's scanner so the
// test's expected offsets and receipts are not derived from the code under
// test.
func parseResumeLayout(data []byte) ([]resumeLayoutPage, error) {
	var pages []resumeLayoutPage
	pos := 0
	for pos < len(data) {
		if len(data)-pos < headsz {
			return nil, fmt.Errorf("short page header at offset %d", pos)
		}
		h := data[pos : pos+headsz]
		if string(h[0:4]) != string(oggs) {
			return nil, fmt.Errorf("missing OggS magic at offset %d", pos)
		}
		nsegs := int(h[26])
		if nsegs < 1 {
			return nil, ErrBadSegs
		}
		segStart := pos + headsz
		segEnd := segStart + nsegs
		if segEnd > len(data) {
			return nil, fmt.Errorf("short segment table at offset %d", pos)
		}
		segtbl := data[segStart:segEnd]
		payloadLen := 0
		for _, l := range segtbl {
			payloadLen += int(l)
		}
		size := headsz + nsegs + payloadLen
		end := pos + size
		if end > len(data) {
			return nil, fmt.Errorf("truncated page at offset %d", pos)
		}

		page := data[pos:end]
		storedCRC := binary.LittleEndian.Uint32(h[22:26])
		page[22], page[23], page[24], page[25] = 0, 0, 0, 0
		calcCRC := crc32(page)
		binary.LittleEndian.PutUint32(page[22:26], storedCRC)
		if calcCRC != storedCRC {
			return nil, fmt.Errorf("CRC mismatch on page at offset %d: stored %08x calc %08x", pos, storedCRC, calcCRC)
		}

		pages = append(pages, resumeLayoutPage{
			off:        int64(pos),
			size:       int64(size),
			seq:        binary.LittleEndian.Uint32(h[18:22]),
			crc:        storedCRC,
			granule:    int64(binary.LittleEndian.Uint64(h[6:14])),
			serial:     binary.LittleEndian.Uint32(h[14:18]),
			headerType: h[5],
			nsegs:      nsegs,
			lastLacing: segtbl[nsegs-1],
		})
		pos = end
	}
	return pages, nil
}

// collectResumePackets reassembles logical packets straight from the lacing
// values, including packets that span multiple pages via 255 segments and
// the zero-length terminator after an exact multiple of 255.
func collectResumePackets(data []byte) ([][]byte, error) {
	var packets [][]byte
	var cur []byte
	pos := 0
	for pos < len(data) {
		if len(data)-pos < headsz {
			return nil, io.ErrUnexpectedEOF
		}
		h := data[pos : pos+headsz]
		if string(h[0:4]) != string(oggs) {
			return nil, fmt.Errorf("missing OggS magic at offset %d", pos)
		}
		nsegs := int(h[26])
		if nsegs < 1 {
			return nil, ErrBadSegs
		}
		segtbl := data[pos+headsz : pos+headsz+nsegs]
		payloadLen := 0
		for _, l := range segtbl {
			payloadLen += int(l)
		}
		payloadStart := pos + headsz + nsegs
		end := payloadStart + payloadLen
		if end > len(data) {
			return nil, io.ErrUnexpectedEOF
		}
		payload := data[payloadStart:end]

		off := 0
		for _, l := range segtbl {
			if l == mss {
				cur = append(cur, payload[off:off+mss]...)
				off += mss
				continue
			}
			cur = append(cur, payload[off:off+int(l)]...)
			off += int(l)
			packets = append(packets, cur)
			cur = nil
		}
		pos = end
	}
	if cur != nil {
		return nil, errors.New("packet left unterminated at end of file")
	}
	return packets, nil
}

func resumePacketsEqual(got, want [][]byte) bool {
	if len(got) != len(want) {
		return false
	}
	for i := range got {
		if !bytes.Equal(got[i], want[i]) {
			return false
		}
	}
	return true
}

func resumePacketCount(packets [][]byte, want []byte) int {
	n := 0
	for _, p := range packets {
		if bytes.Equal(p, want) {
			n++
		}
	}
	return n
}

func resumePacketSummary(packets [][]byte) string {
	parts := make([]string, len(packets))
	for i, p := range packets {
		parts[i] = fmt.Sprintf("#%d(len=%d)", i, len(p))
	}
	return "[" + strings.Join(parts, " ") + "]"
}

// drainDecoder drains the existing page Decoder over data and returns the
// number of pages decoded without error.
func drainResumeDecoder(c *taskcheck.C, data []byte, label string) int {
	d := NewDecoder(bytes.NewReader(data))
	n := 0
	for {
		_, err := d.Decode()
		if errors.Is(err, io.EOF) {
			break
		}
		c.Check(err == nil, "[%s] existing Decode path failed after resume: %v", label, err)
		if err != nil {
			return n
		}
		n++
	}
	return n
}

// TestResumeRecording exercises the recovery entry point: it records a BOS
// group plus two committed audio groups and a third, multi-page group, cuts
// the third group at several distinct positions, resumes from the per-group
// receipts and continues with a new group, then verifies byte-level prefix
// preservation, page sequence numbers and exact packet reconstruction.
func TestResumeRecording(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// ---- Audio payloads for the reference recording -------------------
		bosPacket := []byte("RESUME-BOS-PACKET-0001") // 22 bytes
		group1A := []byte("GROUP1-AUDIO-PACKET-AAAA") // 24 bytes
		group1B := bytes.Repeat([]byte{0x42}, 255*3)  // 765 = 3*255
		group2 := []byte("GROUP2-AUDIO-PACKET-BBBB")  // 24 bytes
		group3Big := make([]byte, 70000)              // spans two pages
		for i := range group3Big {
			group3Big[i] = byte((i*7 + 3) % 251)
		}
		group4A := []byte("GROUP4-AFTER-RESUME-0") // 21 bytes
		group4B := []byte("GROUP4-AFTER-RESUME-1") // 21 bytes

		// ---- Record BOS + two complete groups + the in-flight third group --
		var ref resumeMemFile
		enc := NewEncoder(resumeSerial, &ref)
		if err := enc.EncodeBOS(0, [][]byte{bosPacket}); err != nil {
			c.Check(false, "EncodeBOS: %v", err)
			return
		}
		bosLastSeq := enc.page - 1
		if err := enc.Encode(100, [][]byte{group1A, group1B}); err != nil {
			c.Check(false, "group 1 Encode: %v", err)
			return
		}
		group1LastSeq := enc.page - 1
		if err := enc.Encode(200, [][]byte{group2}); err != nil {
			c.Check(false, "group 2 Encode: %v", err)
			return
		}
		group2LastSeq := enc.page - 1
		if err := enc.Encode(300, [][]byte{group3Big}); err != nil {
			c.Check(false, "group 3 Encode: %v", err)
			return
		}
		group3LastSeq := enc.page - 1
		full := append([]byte(nil), ref.data...)

		layout, err := parseResumeLayout(full)
		c.Check(err == nil, "independent reference layout parse: %v", err)
		if err != nil {
			return
		}
		c.Check(len(layout) == 5, "reference recording must have 5 pages, got %d", len(layout))
		if len(layout) != 5 {
			return
		}

		// ---- Byte-level layout expectations, including lacing edge cases ---
		c.Check(layout[0].seq == 0 && layout[0].off == 0 && layout[0].headerType&BOS != 0,
			"page 0 must be the BOS page with sequence 0 at offset 0")
		c.Check(layout[0].serial == resumeSerial && layout[0].granule == 0,
			"page 0 serial/granule wrong: %+v", layout[0])
		c.Check(layout[0].lastLacing == byte(len(bosPacket)),
			"BOS page last lacing must be packet length %d, got %d", len(bosPacket), layout[0].lastLacing)

		c.Check(layout[1].seq == 1 && layout[1].granule == 100 && layout[1].nsegs == 5,
			"group 1 page must be seq 1 granule 100 with 5 lacing values, got %+v", layout[1])
		c.Check(layout[1].lastLacing == 0,
			"765-byte packet (3*255) must end with a zero terminator segment, last lacing=%d", layout[1].lastLacing)
		c.Check(layout[1].crc == binary.LittleEndian.Uint32(full[layout[1].off+22:layout[1].off+26]),
			"layout CRC must match the header field")

		c.Check(layout[2].seq == 2 && layout[2].granule == 200 &&
			layout[2].lastLacing == byte(len(group2)),
			"group 2 page layout wrong: %+v", layout[2])

		c.Check(layout[3].seq == 3 && layout[3].granule == 300 &&
			layout[3].nsegs == 255 && layout[3].lastLacing == 255 &&
			layout[3].size == maxPageSize,
			"group 3 first page must be a full 255-segment page still carrying an open packet: %+v", layout[3])
		c.Check(layout[4].seq == 4 && layout[4].granule == 300 &&
			layout[4].nsegs == 20 && layout[4].lastLacing == 130,
			"group 3 final page must end the big packet with last lacing 130: %+v", layout[4])

		for i := 1; i < len(layout); i++ {
			c.Check(layout[i].off == layout[i-1].off+layout[i-1].size,
				"pages %d and %d must be strictly adjacent", i-1, i)
		}
		c.Check(layout[len(layout)-1].off+layout[len(layout)-1].size == int64(len(full)),
			"parsed pages must cover the whole reference file")

		// ---- Receipts as saved by the recorder per committed group ---------
		receiptOf := func(p resumeLayoutPage) CommitReceipt {
			return CommitReceipt{
				Serial:  resumeSerial,
				Page:    p.seq,
				CRC:     p.crc,
				Offset:  p.off,
				Granule: p.granule,
			}
		}
		committedReceipts := []CommitReceipt{
			receiptOf(layout[bosLastSeq]),
			receiptOf(layout[group1LastSeq]),
			receiptOf(layout[group2LastSeq]),
		}
		allReceipts := append(append([]CommitReceipt{}, committedReceipts...), receiptOf(layout[group3LastSeq]))
		group2End := layout[group2LastSeq].off + layout[group2LastSeq].size

		expectedPacketsAfterCut := [][]byte{
			bosPacket, group1A, group1B, group2, group4A, group4B,
		}

		// ---- Cut the third group at several distinct positions -------------
		cuts := []struct {
			name string
			at   int64
		}{
			{"torn-group3-header", layout[3].off + 7},
			{"torn-group3-segment-table", layout[3].off + headsz + 4},
			{"complete-open-group3-page", layout[4].off}, // exactly the end of group 3 page 1
			{"torn-group3-final-page", layout[4].off + 100},
		}

		for _, cut := range cuts {
			label := cut.name
			f := &resumeMemFile{data: append([]byte(nil), full[:cut.at]...)}

			rs, err := ResumeRecording(f, resumeSerial, committedReceipts)
			c.Check(err == nil, "[%s] ResumeRecording returned error: %v", label, err)
			if err != nil || rs == nil {
				continue
			}

			c.Check(!rs.Closed, "[%s] a truncated non-EOS recording must not be reported closed", label)
			c.Check(rs.Serial == resumeSerial, "[%s] recovered serial=%d", label, rs.Serial)
			c.Check(rs.Keep == group2End, "[%s] Keep=%d but commit boundary is %d (end of group 2)", label, rs.Keep, group2End)
			c.Check(rs.NextPage == uint32(group2LastSeq+1),
				"[%s] NextPage=%d want %d", label, rs.NextPage, group2LastSeq+1)
			c.Check(rs.Granule == 200, "[%s] latest committed granule=%d want 200", label, rs.Granule)
			c.Check(rs.Commit != nil && rs.Commit.Page == uint32(group2LastSeq),
				"[%s] commit receipt must be group 2's page %d, got %+v", label, group2LastSeq, rs.Commit)
			c.Check(bytes.Equal(f.data[:rs.Keep], full[:rs.Keep]),
				"[%s] recovery must be read-only and leave retained bytes untouched", label)

			// The caller owns the truncation decision: trim to the reported
			// commit boundary before appending the next group.
			c.Check(f.Truncate(rs.Keep) == nil, "[%s] caller truncate failed", label)

			// Expected continuation bytes produced independently with an
			// encoder seeded at the recovered page number.
			var wantBuf bytes.Buffer
			wantEnc := NewEncoderAt(resumeSerial, rs.NextPage, &wantBuf)
			if err := wantEnc.Encode(400, [][]byte{group4A, group4B}); err != nil {
				c.Check(false, "[%s] expected continuation encode: %v", label, err)
				continue
			}

			// Continue recording through the recovered state.
			contEnc := rs.NewEncoder(f)
			if err := contEnc.Encode(400, [][]byte{group4A, group4B}); err != nil {
				c.Check(false, "[%s] continuation encode failed: %v", label, err)
				continue
			}

			// Byte-level checks: preserved pages were not rewritten and the
			// appended pages are exactly the encoder output at the right seq.
			c.Check(bytes.Equal(f.data[:rs.Keep], full[:rs.Keep]),
				"[%s] pages before the truncation point were rewritten", label)
			c.Check(bytes.Equal(f.data[rs.Keep:], wantBuf.Bytes()),
				"[%s] appended bytes do not match a fresh encoder at NextPage", label)

			nh := f.data[rs.Keep : rs.Keep+headsz]
			c.Check(string(nh[0:4]) == "OggS", "[%s] continuation page lacks OggS magic", label)
			c.Check(nh[4] == 0, "[%s] continuation page stream version=%d", label, nh[4])
			c.Check(binary.LittleEndian.Uint32(nh[14:18]) == resumeSerial,
				"[%s] continuation page serial wrong", label)
			c.Check(binary.LittleEndian.Uint32(nh[18:22]) == rs.NextPage,
				"[%s] continuation page sequence=%d want %d", label,
				binary.LittleEndian.Uint32(nh[18:22]), rs.NextPage)
			c.Check(int64(binary.LittleEndian.Uint64(nh[6:14])) == 400,
				"[%s] continuation page granule wrong", label)

			// The whole resumed file must parse with valid CRCs.
			newLayout, lerr := parseResumeLayout(f.data)
			c.Check(lerr == nil, "[%s] resumed file layout/CRC: %v", label, lerr)
			c.Check(len(newLayout) == len(layout[:group2LastSeq+1])+1,
				"[%s] resumed file must contain the %d retained pages plus one new page, got %d",
				label, group2LastSeq+1, len(newLayout))
			if len(newLayout) > 0 {
				last := newLayout[len(newLayout)-1]
				c.Check(last.seq == rs.NextPage && last.granule == 400,
					"[%s] final parsed page seq=%d granule=%d", label, last.seq, last.granule)
			}

			// Packet-level check: committed packets intact, torn group gone,
			// new group present exactly once (neither missing nor duplicated).
			packets, perr := collectResumePackets(f.data)
			c.Check(perr == nil, "[%s] packet reassembly: %v", label, perr)
			c.Check(resumePacketsEqual(packets, expectedPacketsAfterCut),
				"[%s] reconstructed packets mismatch: got %s, want lengths [22 24 765 24 21 21]",
				label, resumePacketSummary(packets))
			c.Check(resumePacketCount(packets, group4A) == 1 && resumePacketCount(packets, group4B) == 1,
				"[%s] the continued group's packets must appear exactly once", label)
			c.Check(resumePacketCount(packets, group3Big) == 0,
				"[%s] the torn third group's partial packet must not be restored", label)

			// The existing Decoder (with its resync behavior) still works on
			// the resumed stream and sees exactly the retained + new pages.
			decodedPages := drainResumeDecoder(c, f.data, label)
			c.Check(decodedPages == int(group2LastSeq+2),
				"[%s] Decoder decoded %d pages, want %d", label, decodedPages, group2LastSeq+2)
		}

		// ---- A receipt matching a page still inside an open packet is
		// skipped; recovery falls back to the previous complete commit. -----
		{
			label := "open-continuation-receipt"
			cut := layout[4].off // file ends right after group 3's open page 1
			f := &resumeMemFile{data: append([]byte(nil), full[:cut]...)}
			openReceipt := receiptOf(layout[3]) // wrongly points at the open page
			receipts := append(append([]CommitReceipt{}, committedReceipts...), openReceipt)

			rs, err := ResumeRecording(f, resumeSerial, receipts)
			c.Check(err == nil, "[%s] ResumeRecording error: %v", label, err)
			if err == nil && rs != nil {
				c.Check(!rs.Closed, "[%s] must not be closed", label)
				c.Check(rs.Commit != nil && rs.Commit.Page == uint32(group2LastSeq),
					"[%s] open last-lacing=255 receipt must be rejected and fall back to group 2, got %+v",
					label, rs.Commit)
				c.Check(rs.Keep == group2End, "[%s] Keep=%d want %d", label, rs.Keep, group2End)
				c.Check(rs.NextPage == uint32(group2LastSeq+1), "[%s] NextPage=%d", label, rs.NextPage)
			}
		}

		// ---- A corrupt middle page stops the strict scan; later OggS pages
		// are never reached by resynchronization. ---------------------------
		{
			label := "corrupt-middle-page"
			bad := append([]byte(nil), full...)
			p1 := layout[1]
			payloadOff := p1.off + headsz + int64(p1.nsegs)
			bad[payloadOff+3] ^= 0xFF // flip a group-1 payload byte -> page 1 CRC fails
			f := &resumeMemFile{data: bad}

			rs, err := ResumeRecording(f, resumeSerial, allReceipts)
			c.Check(err == nil, "[%s] ResumeRecording error: %v", label, err)
			if err == nil && rs != nil {
				c.Check(rs.Commit != nil && rs.Commit.Page == uint32(bosLastSeq),
					"[%s] strict scan must stop at the bad page and fall back to BOS receipt, got %+v",
					label, rs.Commit)
				c.Check(rs.Keep == layout[1].off, "[%s] Keep=%d want bad page offset %d", label, rs.Keep, layout[1].off)
				c.Check(rs.NextPage == 1, "[%s] NextPage=%d want 1", label, rs.NextPage)

				c.Check(f.Truncate(rs.Keep) == nil, "[%s] truncate failed", label)
				ce := rs.NewEncoder(f)
				if err := ce.Encode(400, [][]byte{group4A, group4B}); err != nil {
					c.Check(false, "[%s] continuation encode: %v", label, err)
				}
				packets, perr := collectResumePackets(f.data)
				c.Check(perr == nil, "[%s] packet reassembly: %v", label, perr)
				c.Check(resumePacketsEqual(packets, [][]byte{bosPacket, group4A, group4B}),
					"[%s] resumed packets must be BOS + new group only: %s", label, resumePacketSummary(packets))
				c.Check(drainResumeDecoder(c, f.data, label) == 2,
					"[%s] Decoder must see BOS + continuation pages", label)
			}
		}

		// ---- A bad-magic page in the middle must not be skipped to reach
		// the seemingly normal OggS pages that follow it. -------------------
		{
			label := "bad-magic-gap"
			bad := append([]byte(nil), full...)
			copy(bad[layout[2].off:layout[2].off+4], "XXXX") // clobber group 2 page magic
			f := &resumeMemFile{data: bad}

			rs, err := ResumeRecording(f, resumeSerial, allReceipts)
			c.Check(err == nil, "[%s] ResumeRecording error: %v", label, err)
			if err == nil && rs != nil {
				c.Check(rs.Commit != nil && rs.Commit.Page == uint32(group1LastSeq),
					"[%s] must stop at the bad-magic page and commit group 1, got %+v", label, rs.Commit)
				c.Check(rs.Keep == layout[2].off, "[%s] Keep=%d want bad page offset %d", label, rs.Keep, layout[2].off)
				c.Check(rs.NextPage == uint32(group1LastSeq+1), "[%s] NextPage=%d want %d", label, rs.NextPage, group1LastSeq+1)
				c.Check(rs.Granule == 100, "[%s] Granule=%d want 100", label, rs.Granule)

				c.Check(f.Truncate(rs.Keep) == nil, "[%s] truncate failed", label)
				ce := rs.NewEncoder(f)
				if err := ce.Encode(400, [][]byte{group4A, group4B}); err != nil {
					c.Check(false, "[%s] continuation encode: %v", label, err)
				}
				packets, perr := collectResumePackets(f.data)
				c.Check(perr == nil, "[%s] packet reassembly: %v", label, perr)
				c.Check(resumePacketsEqual(packets, [][]byte{bosPacket, group1A, group1B, group4A, group4B}),
					"[%s] group 2 behind the bad page must be discarded and new group kept: %s",
					label, resumePacketSummary(packets))
				c.Check(drainResumeDecoder(c, f.data, label) == int(group1LastSeq+2),
					"[%s] Decoder must see BOS + group1 + continuation pages", label)
			}
		}

		// ---- Intact file with all receipts: commit at group 3 and append --
		{
			label := "intact-all-receipts"
			f := &resumeMemFile{data: append([]byte(nil), full...)}
			rs, err := ResumeRecording(f, resumeSerial, allReceipts)
			c.Check(err == nil, "[%s] ResumeRecording error: %v", label, err)
			if err == nil && rs != nil {
				c.Check(!rs.Closed, "[%s] stream without EOS must be resumable", label)
				c.Check(rs.Commit != nil && rs.Commit.Page == uint32(group3LastSeq),
					"[%s] newest matching receipt must commit group 3 page %d, got %+v", label, group3LastSeq, rs.Commit)
				c.Check(rs.Keep == int64(len(full)), "[%s] Keep=%d want full length %d", label, rs.Keep, len(full))
				c.Check(rs.NextPage == uint32(group3LastSeq+1), "[%s] NextPage=%d want %d", label, rs.NextPage, group3LastSeq+1)
				c.Check(rs.Granule == 300, "[%s] Granule=%d want 300", label, rs.Granule)

				ce := rs.NewEncoder(f)
				if err := ce.Encode(400, [][]byte{group4A, group4B}); err != nil {
					c.Check(false, "[%s] continuation encode: %v", label, err)
				}
				packets, perr := collectResumePackets(f.data)
				c.Check(perr == nil, "[%s] packet reassembly: %v", label, perr)
				wantPackets := [][]byte{
					bosPacket, group1A, group1B, group2, group3Big, group4A, group4B,
				}
				c.Check(resumePacketsEqual(packets, wantPackets),
					"[%s] all packets including spanning group 3 must survive exactly once: %s",
					label, resumePacketSummary(packets))
				c.Check(drainResumeDecoder(c, f.data, label) == 6,
					"[%s] Decoder must drain 6 pages (5 reference + 1 continuation)", label)
			}
		}

		// ---- Complete EOS file: only report closed --------------------------
		{
			label := "complete-eos"
			var eosFile resumeMemFile
			ee := NewEncoder(resumeSerial, &eosFile)
			if err := ee.EncodeBOS(0, [][]byte{[]byte("eos-bos-packet")}); err != nil {
				c.Check(false, "[%s] EncodeBOS: %v", label, err)
			}
			if err := ee.EncodeEOS(9, [][]byte{[]byte("eos-last-packet")}); err != nil {
				c.Check(false, "[%s] EncodeEOS: %v", label, err)
			}
			rs, err := ResumeRecording(&eosFile, resumeSerial, nil)
			c.Check(err == nil, "[%s] ResumeRecording error: %v", label, err)
			if err == nil && rs != nil {
				c.Check(rs.Closed, "[%s] fully landed EOS must be reported closed", label)
				c.Check(rs.Keep == int64(len(eosFile.data)), "[%s] Keep=%d want %d", label, rs.Keep, len(eosFile.data))
				c.Check(rs.Granule == 9, "[%s] closed granule=%d want 9", label, rs.Granule)
				c.Check(rs.Commit == nil, "[%s] closed stream must not select a receipt", label)
			}
		}

		// ---- Wrong expected serial is rejected by the strict scan -----------
		{
			label := "wrong-serial"
			f := &resumeMemFile{data: append([]byte(nil), full[:layout[4].off]...)}
			rs, err := ResumeRecording(f, resumeSerial+1, committedReceipts)
			c.Check(err == ErrNoCommitReceipt, "[%s] want ErrNoCommitReceipt, got rs=%v err=%v", label, rs, err)
		}

		// ---- Nil addressable file is a usage error -------------------------
		{
			rs, err := ResumeRecording(nil, resumeSerial, committedReceipts)
			c.Check(err != nil && rs == nil, "nil ReaderAt must return an error and no state, got rs=%v err=%v", rs, err)
		}
	})
}
