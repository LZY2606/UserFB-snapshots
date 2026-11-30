// © 2016 Steve McCoy under the MIT license. See LICENSE for details.

package ogg

import (
	"bytes"
	"encoding/binary"
	"errors"
	"io"
	"testing"

	"mccoy.space/g/ogg/task_support/taskcheck"
)

// testPage is a structurally parsed page from an in-memory recording.
type testPage struct {
	off        int64
	length     int64
	h          pageHeader
	lastLacing byte
}

// testGroup describes one group of audio packets written as consecutive
// pages. The recorder only produces a receipt after every page of the group
// has been written.
type testGroup struct {
	packets  [][]byte
	granule  int64
	bos, eos bool

	start, end    int64
	lastPageStart int64
	lastPageNum   uint32
	lastCRC       uint32
	lastGranule   int64
	pageCount     int
}

func (g testGroup) receipt() CommitReceipt {
	return CommitReceipt{
		Page:    g.lastPageNum,
		Offset:  g.lastPageStart,
		CRC:     g.lastCRC,
		Granule: g.lastGranule,
	}
}

// testPages parses a whole recording into page boundaries without consulting
// any recovery logic, so the test can make byte-level assertions of its own.
func testPages(t *testing.T, b []byte) []testPage {
	t.Helper()
	var pages []testPage
	off := int64(0)
	for off < int64(len(b)) {
		if off+headsz > int64(len(b)) {
			t.Fatalf("page header at %d runs past %d bytes", off, len(b))
		}
		hb := b[off : off+headsz]
		if !bytes.Equal(hb[0:4], []byte("OggS")) {
			t.Fatalf("page at %d lacks OggS capture pattern", off)
		}
		var h pageHeader
		if err := binary.Read(bytes.NewReader(hb), byteOrder, &h); err != nil {
			t.Fatalf("parse header at %d: %v", off, err)
		}
		n := int(h.Nsegs)
		if n < 1 {
			t.Fatalf("page at %d has no segments", off)
		}
		if off+headsz+int64(n) > int64(len(b)) {
			t.Fatalf("segment table at %d runs past end", off)
		}
		segs := b[off+headsz : off+headsz+int64(n)]
		payload := int64(0)
		for _, l := range segs {
			payload += int64(l)
		}
		length := int64(headsz) + int64(n) + payload
		if off+length > int64(len(b)) {
			t.Fatalf("page at %d runs past end: need %d, have %d", off, off+length, len(b))
		}
		pages = append(pages, testPage{
			off:        off,
			length:     length,
			h:          h,
			lastLacing: segs[n-1],
		})
		off += length
	}
	return pages
}

func testPagesInRange(pages []testPage, start, end int64) []testPage {
	var out []testPage
	for _, p := range pages {
		if p.off >= start && p.off < end {
			out = append(out, p)
		}
	}
	return out
}

// buildTestStream encodes groups consecutively and computes the receipt each
// group's recorder would have persisted.
func buildTestStream(t *testing.T, serial uint32, groups []testGroup) ([]byte, []testGroup) {
	t.Helper()
	var buf bytes.Buffer
	enc := NewEncoder(serial, &buf)
	for i := range groups {
		g := &groups[i]
		g.start = int64(buf.Len())
		var err error
		switch {
		case g.bos:
			err = enc.EncodeBOS(g.granule, g.packets)
		case g.eos:
			err = enc.EncodeEOS(g.granule, g.packets)
		default:
			err = enc.Encode(g.granule, g.packets)
		}
		if err != nil {
			t.Fatalf("encoding group %d: %v", i, err)
		}
		g.end = int64(buf.Len())
	}
	data := append([]byte(nil), buf.Bytes()...)
	pages := testPages(t, data)
	for i := range groups {
		g := &groups[i]
		found := false
		for _, p := range pages {
			if p.off >= g.start && p.off < g.end {
				found = true
				g.lastPageStart = p.off
				g.lastPageNum = p.h.Page
				g.lastCRC = p.h.Crc
				g.lastGranule = p.h.Granule
				g.pageCount++
			}
		}
		if !found {
			t.Fatalf("group %d encoded no pages", i)
		}
	}
	return data, groups
}

func testBigPacket(n int, seed byte) []byte {
	p := make([]byte, n)
	for i := range p {
		p[i] = byte((int(seed) + 7*i) % 251)
	}
	return p
}

func testConcatPackets(groups ...[][]byte) [][]byte {
	var out [][]byte
	for _, g := range groups {
		out = append(out, g...)
	}
	return out
}

// testLogicalPackets decodes a recording and reassembles packets split across
// continuation pages, so tests can compare whole packets rather than
// per-page fragments.
func testLogicalPackets(t *testing.T, b []byte) [][]byte {
	t.Helper()
	d := NewDecoder(bytes.NewReader(b))
	var out [][]byte
	var pending []byte
	open := false
	for {
		p, err := d.Decode()
		if err == io.EOF {
			break
		}
		if err != nil {
			t.Fatalf("decoding resumed recording: %v", err)
		}
		for i, frag := range p.Packets {
			if i == 0 && p.Type&COP != 0 && open {
				pending = append(pending, frag...)
			} else {
				if open {
					out = append(out, pending)
				}
				pending = append([]byte(nil), frag...)
				open = true
			}
			// Only the last packet of a page may continue on the next page.
			if i < len(p.Packets)-1 {
				out = append(out, pending)
				pending = nil
				open = false
			}
		}
	}
	if open {
		out = append(out, pending)
	}
	return out
}

func TestResumeRecording(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const serial = uint32(0x5eed)
		g1 := testGroup{
			bos:     true,
			granule: 100,
			packets: [][]byte{[]byte("group-one-a"), []byte("group-one-b")},
		}
		g2 := testGroup{
			granule: 200,
			// Spans multiple pages, so the second group is not one page.
			packets: [][]byte{testBigPacket(mps+2000, 3)},
		}
		g3 := testGroup{
			granule: 300,
			// The first page ends with a 255 lacing value: its last packet
			// continues onto the group's final page.
			packets: [][]byte{testBigPacket(mps+3000, 9), []byte("group-three-tail")},
		}

		full, groups := buildTestStream(t, serial, []testGroup{g1, g2, g3})
		pages := testPages(t, full)
		receipts12 := []CommitReceipt{groups[0].receipt(), groups[1].receipt()}

		c.Check(groups[1].pageCount >= 2,
			"second group should span multiple pages, got %d page(s)", groups[1].pageCount)
		c.Check(groups[1].lastGranule == g2.granule,
			"second group receipt granule = %d, want %d", groups[1].lastGranule, g2.granule)

		g3Pages := testPagesInRange(pages, groups[2].start, groups[2].end)
		c.Check(len(g3Pages) >= 2,
			"third group should span multiple pages, got %d page(s)", len(g3Pages))
		if len(g3Pages) >= 2 {
			c.Check(g3Pages[0].lastLacing == mss,
				"third group's first page should end mid-packet, last lacing = %d", g3Pages[0].lastLacing)
		}

		type cutCase struct {
			name  string
			off   int64
			extra []CommitReceipt
		}
		var cuts []cutCase
		cuts = append(cuts, cutCase{name: "inside page header", off: groups[2].start + 4})
		cuts = append(cuts, cutCase{name: "inside segment table", off: groups[2].start + headsz + 3})
		cuts = append(cuts, cutCase{
			name: "inside page payload",
			off:  groups[2].start + headsz + int64(g3Pages[0].h.Nsegs) + 50,
		})
		if len(g3Pages) >= 2 {
			// The first page of the third group landed completely, but its
			// last packet is still open. A receipt that exactly matches this
			// real page must still be rejected.
			cuts = append(cuts, cutCase{
				name: "after a complete continuation page",
				off:  g3Pages[0].off + g3Pages[0].length,
				extra: []CommitReceipt{{
					Page:    g3Pages[0].h.Page,
					Offset:  g3Pages[0].off,
					CRC:     g3Pages[0].h.Crc,
					Granule: g3Pages[0].h.Granule,
				}},
			})
		}
		// The whole third group is present on disk, but its receipt is wrong
		// in one field at a time, so it was never committed.
		badGranule := groups[2].receipt()
		badGranule.Granule = groups[2].granule + 1
		badCRC := groups[2].receipt()
		badCRC.CRC ^= 1
		badPage := groups[2].receipt()
		badPage.Page = groups[2].lastPageNum + 1
		badOffset := groups[2].receipt()
		badOffset.Offset = groups[2].lastPageStart + 1
		cuts = append(cuts, cutCase{
			name:  "after the whole third group with mismatched receipts",
			off:   groups[2].end,
			extra: []CommitReceipt{badGranule, badCRC, badPage, badOffset},
		})

		next := testGroup{
			granule: 400,
			packets: [][]byte{[]byte("group-four-a"), []byte("group-four-b")},
		}

		for _, tc := range cuts {
			truncated := append([]byte(nil), full[:tc.off]...)
			receipts := append(append([]CommitReceipt(nil), receipts12...), tc.extra...)

			st, err := ResumeRecording(bytes.NewReader(truncated), serial, receipts)
			c.Check(err == nil, "%s: unexpected resume error: %v", tc.name, err)
			if err != nil {
				continue
			}

			wantOffset := groups[1].end
			c.Check(st.Committed, "%s: expected the second group to be the commit point", tc.name)
			c.Check(!st.Closed, "%s: truncated recording must not report closed", tc.name)
			c.Check(st.Offset == wantOffset,
				"%s: retain %d bytes, want %d (end of second group)", tc.name, st.Offset, wantOffset)
			c.Check(st.NextPage == groups[1].lastPageNum+1,
				"%s: next page = %d, want %d", tc.name, st.NextPage, groups[1].lastPageNum+1)
			c.Check(st.Granule == groups[1].granule,
				"%s: last committed granule = %d, want %d", tc.name, st.Granule, groups[1].granule)

			if st.Offset < 0 || st.Offset > int64(len(truncated)) {
				c.Check(false, "%s: resume offset %d outside the recording (%d bytes)",
					tc.name, st.Offset, len(truncated))
				continue
			}

			// The bytes kept for the commit point must still be the original
			// bytes: nothing before the truncation point may be rewritten.
			c.Check(bytes.Equal(truncated[:st.Offset], full[:st.Offset]),
				"%s: retained prefix differs from the original recording", tc.name)
			c.Check(st.Offset == groups[2].start,
				"%s: retained prefix ends at %d, want the third group's start %d",
				tc.name, st.Offset, groups[2].start)
			c.Check(bytes.Equal(truncated[groups[1].start:st.Offset], full[groups[1].start:groups[1].end]),
				"%s: second committed group was not preserved byte for byte", tc.name)

			// Continue recording a fresh group from the recovered state. The
			// caller truncates (here in memory) and the encoder resumes at the
			// reported page sequence number.
			out := append([]byte(nil), truncated[:st.Offset]...)
			w := bytes.NewBuffer(out)
			enc := st.NewEncoder(w)
			if err := enc.Encode(next.granule, next.packets); err != nil {
				t.Fatalf("%s: encoding after resume: %v", tc.name, err)
			}
			resumed := append([]byte(nil), w.Bytes()...)

			c.Check(bytes.Equal(resumed[:st.Offset], full[:st.Offset]),
				"%s: pages retained before truncation were rewritten", tc.name)

			newPages := testPages(t, resumed[st.Offset:])
			c.Check(len(newPages) >= 1, "%s: no page encoded after resume", tc.name)
			if len(newPages) >= 1 {
				c.Check(newPages[0].h.Page == st.NextPage,
					"%s: first new page sequence = %d, want %d", tc.name, newPages[0].h.Page, st.NextPage)
			}
			for i, p := range newPages {
				c.Check(p.h.Page == st.NextPage+uint32(i),
					"%s: new page %d sequence = %d, want %d", tc.name, i, p.h.Page, st.NextPage+uint32(i))
			}

			got := testLogicalPackets(t, resumed)
			want := testConcatPackets(groups[0].packets, groups[1].packets, next.packets)
			c.Check(len(got) == len(want),
				"%s: decoded %d packets after resume, want %d", tc.name, len(got), len(want))
			for i := 0; i < len(got) && i < len(want); i++ {
				c.Check(bytes.Equal(got[i], want[i]),
					"%s: restored packet %d differs from the expected packet", tc.name, i)
			}
		}

		// A bad page in the middle must stop the scan; later pages that still
		// carry a valid OggS capture pattern must not be adopted.
		corrupt := append([]byte(nil), full...)
		g2Pages := testPagesInRange(pages, groups[1].start, groups[1].end)
		c.Check(len(g2Pages) >= 1, "second group should have at least one page")
		if len(g2Pages) >= 1 {
			bad := g2Pages[0]
			// A byte inside the page payload, after the header and segment
			// table, so only the CRC reveals the corruption.
			idx := bad.off + headsz + int64(bad.h.Nsegs) + 2
			corrupt[idx] ^= 0xff

			st, err := ResumeRecording(bytes.NewReader(corrupt), serial, receipts12)
			c.Check(err == nil, "corrupt middle: unexpected resume error: %v", err)
			c.Check(st.Committed, "corrupt middle: expected an earlier committed point")
			c.Check(st.Offset == groups[0].end,
				"corrupt middle: retain %d bytes, want %d (end of first group)", st.Offset, groups[0].end)
			c.Check(st.NextPage == groups[0].lastPageNum+1,
				"corrupt middle: next page = %d, want %d", st.NextPage, groups[0].lastPageNum+1)
			c.Check(st.Granule == groups[0].granule,
				"corrupt middle: granule = %d, want %d", st.Granule, groups[0].granule)
			c.Check(!st.Closed, "corrupt middle: must not report closed")
		}

		// A completed EOS page means the logical stream is already closed.
		closed1 := testGroup{bos: true, granule: 10, packets: [][]byte{[]byte("closed-a")}}
		closed2 := testGroup{granule: 20, packets: [][]byte{[]byte("closed-b")}}
		closed3 := testGroup{eos: true, granule: 30, packets: [][]byte{[]byte("closed-c")}}
		closedData, closedGroups := buildTestStream(t, serial,
			[]testGroup{closed1, closed2, closed3})
		closedReceipts := []CommitReceipt{
			closedGroups[0].receipt(),
			closedGroups[1].receipt(),
		}

		st, err := ResumeRecording(bytes.NewReader(closedData), serial, closedReceipts)
		c.Check(err == nil, "closed stream: unexpected resume error: %v", err)
		c.Check(st.Closed, "closed stream: complete EOS page should report closed")
		c.Check(st.Offset == int64(len(closedData)),
			"closed stream: retain %d bytes, want %d", st.Offset, len(closedData))
		c.Check(st.Granule == closed3.granule,
			"closed stream: granule = %d, want %d", st.Granule, closed3.granule)

		// The same EOS page cut short is not closed; recovery falls back to
		// the last complete commit.
		cutClosed := closedData[:len(closedData)-3]
		st, err = ResumeRecording(bytes.NewReader(cutClosed), serial, closedReceipts)
		c.Check(err == nil, "truncated EOS: unexpected resume error: %v", err)
		c.Check(!st.Closed, "truncated EOS: must not report closed")
		c.Check(st.Offset == closedGroups[1].end,
			"truncated EOS: retain %d bytes, want %d", st.Offset, closedGroups[1].end)
		c.Check(st.NextPage == closedGroups[1].lastPageNum+1,
			"truncated EOS: next page = %d, want %d", st.NextPage, closedGroups[1].lastPageNum+1)

		// Without any matching receipt and without EOS there is no safe
		// resume point; the caller is told to keep nothing.
		st, err = ResumeRecording(bytes.NewReader(full), serial, nil)
		c.Check(err == nil, "no receipts: unexpected resume error: %v", err)
		c.Check(!st.Closed, "no receipts: must not report closed")
		c.Check(!st.Committed, "no receipts: must not report a commit point")
		c.Check(st.Offset == 0, "no receipts: retain %d bytes, want 0", st.Offset)

		// Receipts are matched by content, not by slice order: a receipt for
		// the second group still wins when it comes before the first group's
		// receipt in the list.
		st, err = ResumeRecording(bytes.NewReader(full),
			serial, []CommitReceipt{groups[1].receipt(), groups[0].receipt()})
		c.Check(err == nil, "reversed receipts: unexpected resume error: %v", err)
		c.Check(st.Offset == groups[1].end,
			"reversed receipts: retain %d bytes, want %d", st.Offset, groups[1].end)
		c.Check(st.Granule == groups[1].granule,
			"reversed receipts: granule = %d, want %d", st.Granule, groups[1].granule)

		// When the third group did finish writing and its receipt exists, the
		// most recent matching receipt (the third group) is the commit point.
		allReceipts := []CommitReceipt{
			groups[0].receipt(), groups[1].receipt(), groups[2].receipt(),
		}
		st, err = ResumeRecording(bytes.NewReader(full), serial, allReceipts)
		c.Check(err == nil, "third group committed: unexpected resume error: %v", err)
		c.Check(st.Committed, "third group committed: expected a commit point")
		c.Check(st.Offset == groups[2].end,
			"third group committed: retain %d bytes, want %d", st.Offset, groups[2].end)
		c.Check(st.NextPage == groups[2].lastPageNum+1,
			"third group committed: next page = %d, want %d", st.NextPage, groups[2].lastPageNum+1)
		c.Check(st.Granule == groups[2].granule,
			"third group committed: granule = %d, want %d", st.Granule, groups[2].granule)

		// A packet whose length is an exact multiple of 255 is terminated by
		// a zero-length lacing segment. The page that carries such a packet
		// therefore ends its last packet even though its preceding lacing
		// value was 255, so a receipt for it is usable.
		exact := testGroup{
			bos:     true,
			granule: 55,
			packets: [][]byte{testBigPacket(mss*5, 4)},
		}
		exactData, exactGroups := buildTestStream(t, serial, []testGroup{exact})
		exactPages := testPages(t, exactData)
		c.Check(len(exactPages) == 1, "exact-multiple group should be one page, got %d", len(exactPages))
		if len(exactPages) == 1 {
			p := exactPages[0]
			segTbl := exactData[p.off+headsz : p.off+headsz+int64(p.h.Nsegs)]
			c.Check(int(p.h.Nsegs) == 6,
				"exact-multiple page should have 6 segments, got %d", p.h.Nsegs)
			c.Check(len(segTbl) > 0 && segTbl[len(segTbl)-1] == 0,
				"exact-multiple packet should end with a zero-length lacing segment")
			c.Check(p.lastLacing == 0,
				"exact-multiple page should end a packet, final lacing = %d", p.lastLacing)
		}
		st, err = ResumeRecording(bytes.NewReader(exactData), serial,
			[]CommitReceipt{exactGroups[0].receipt()})
		c.Check(err == nil, "exact-multiple: unexpected resume error: %v", err)
		c.Check(st.Committed, "exact-multiple: expected a commit point")
		c.Check(st.Offset == int64(len(exactData)),
			"exact-multiple: retain %d bytes, want %d", st.Offset, len(exactData))
		c.Check(st.NextPage == 1, "exact-multiple: next page = %d, want 1", st.NextPage)

		// A recording that does not start with a BOS page for this serial is
		// rejected rather than resumed.
		st, err = ResumeRecording(bytes.NewReader(full), serial+1, receipts12)
		c.Check(err != nil, "wrong serial: expected an error")
		c.Check(err != nil && errors.Is(err, ErrBadSerial),
			"wrong serial: expected ErrBadSerial, got %v", err)
		st, err = ResumeRecording(bytes.NewReader(full[headsz:]), serial, receipts12)
		c.Check(err != nil, "missing BOS: expected an error")
		c.Check(err != nil && errors.Is(err, ErrNoBOS),
			"missing BOS: expected ErrNoBOS, got %v", err)
	})
}
