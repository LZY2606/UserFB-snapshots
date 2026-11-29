package m3u8

/*
 Tests for the aligned highlight cutter: absolute clock
 reconstruction, synchronized cuts across tracks with different
 segment densities, and round trips through encode/decode.

 Copyright 2013-2019 The Project Developers.
 See the AUTHORS and LICENSE files at the top-level directory of this distribution
 and at https://github.com/grafov/m3u8/

 ॐ तारे तुत्तारे तुरे स्व
*/

import (
	"strings"
	"testing"
	"time"

	"github.com/grafov/m3u8/task_support/taskcheck"
)

// decodePlaylistStrict parses a media playlist in strict mode.
func decodePlaylistStrict(c *taskcheck.C, raw string) *MediaPlaylist {
	p, err := NewMediaPlaylist(0, 8)
	c.Check(err == nil, "create media playlist: %v", err)
	if err != nil {
		return nil
	}
	err = p.DecodeFrom(strings.NewReader(raw), true)
	c.Check(err == nil, "strict decode: %v", err)
	if err != nil {
		return nil
	}
	return p
}

// decodePlaylistErr parses a media playlist in strict mode and
// reports the decode error to the caller.
func decodePlaylistErr(raw string) error {
	p, err := NewMediaPlaylist(0, 8)
	if err != nil {
		return err
	}
	return p.DecodeFrom(strings.NewReader(raw), true)
}

func segURIs(segs []*MediaSegment) []string {
	uris := make([]string, 0, len(segs))
	for _, s := range segs {
		uris = append(uris, s.URI)
	}
	return uris
}

func equalURIs(segs []*MediaSegment, want ...string) bool {
	if len(segs) != len(want) {
		return false
	}
	for i, s := range segs {
		if s.URI != want[i] {
			return false
		}
	}
	return true
}

// totalDurationNs sums segment durations with the same rounding the
// aligned cutter uses.
func totalDurationNs(p *MediaPlaylist) int64 {
	var total int64
	for _, s := range p.GetAllSegments() {
		ns, err := durationToNs(s.Duration)
		if err != nil {
			return -1
		}
		total += ns
	}
	return total
}

func TestAlignedClocks(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		base := time.Date(2026, 3, 1, 10, 0, 0, 0, time.UTC)
		at := func(sec int) time.Time { return base.Add(time.Duration(sec) * time.Second) }
		origin := time.Date(2026, 5, 1, 0, 0, 0, 0, time.UTC)

		// A single anchor in the middle of the window pins the whole
		// period backwards and forwards.
		mid := decodePlaylistStrict(c, `#EXTM3U
#EXT-X-TARGETDURATION:1
#EXTINF:1.0,m0
m0.ts
#EXTINF:1.0,m1
m1.ts
#EXT-X-PROGRAM-DATE-TIME:2026-03-01T10:00:02Z
#EXTINF:1.0,m2
m2.ts
#EXTINF:1.0,m3
m3.ts
#EXT-X-ENDLIST
`)
		out, err := AssembleAligned(map[string]*MediaPlaylist{"mid": mid},
			[]WallRange{{Start: at(1), End: at(3)}}, origin)
		c.Check(err == nil, "middle anchor assemble: %v", err)
		if err == nil {
			segs := out["mid"].GetAllSegments()
			c.Check(equalURIs(segs, "m1.ts", "m2.ts"), "middle anchor chain: %v", segURIs(segs))
			if len(segs) == 2 {
				c.Check(segs[0].ProgramDateTime.Equal(origin), "first PDT %s, want %s", segs[0].ProgramDateTime, origin)
				c.Check(segs[1].ProgramDateTime.Equal(origin.Add(time.Second)), "second PDT %s", segs[1].ProgramDateTime)
			}
		}

		// Two clock periods: the first carries two consistent
		// anchors, the second is anchored only on its last segment.
		// The cut spans the discontinuity.
		cross := decodePlaylistStrict(c, `#EXTM3U
#EXT-X-TARGETDURATION:1
#EXT-X-PROGRAM-DATE-TIME:2026-03-01T10:00:00Z
#EXTINF:1.0,a0
a0.ts
#EXT-X-PROGRAM-DATE-TIME:2026-03-01T10:00:01Z
#EXTINF:1.0,a1
a1.ts
#EXT-X-DISCONTINUITY
#EXTINF:1.0,b0
b0.ts
#EXT-X-PROGRAM-DATE-TIME:2026-03-01T10:00:03Z
#EXTINF:1.0,b1
b1.ts
#EXT-X-ENDLIST
`)
		out, err = AssembleAligned(map[string]*MediaPlaylist{"cross": cross},
			[]WallRange{{Start: at(1), End: at(4)}}, origin)
		c.Check(err == nil, "cross-period assemble: %v", err)
		if err == nil {
			segs := out["cross"].GetAllSegments()
			c.Check(equalURIs(segs, "a1.ts", "b0.ts", "b1.ts"), "cross-period chain: %v", segURIs(segs))
			if len(segs) == 3 {
				c.Check(!segs[0].Discontinuity, "first output segment must not open with a discontinuity")
				c.Check(segs[1].Discontinuity, "source discontinuity must be kept on b0")
				c.Check(!segs[2].Discontinuity, "direct successor b1 must not gain a discontinuity")
				for i, s := range segs {
					want := origin.Add(time.Duration(i) * time.Second)
					c.Check(s.ProgramDateTime.Equal(want), "segment %d PDT %s, want %s", i, s.ProgramDateTime, want)
				}
			}
		}

		// The source window slid and wrapped inside the ring buffer:
		// playback order is w1,w2,w3 while w3 sits at physical index 0.
		wp, err := NewMediaPlaylist(0, 3)
		c.Check(err == nil, "create wrapped playlist: %v", err)
		wrapSegs := []*MediaSegment{
			{URI: "w0.ts", Duration: 1},
			{URI: "w1.ts", Duration: 1, ProgramDateTime: at(1)},
			{URI: "w2.ts", Duration: 1},
		}
		for _, s := range wrapSegs {
			c.Check(wp.AppendSegment(s) == nil, "append %s", s.URI)
		}
		c.Check(wp.Remove() == nil, "remove head of wrapped playlist")
		c.Check(wp.AppendSegment(&MediaSegment{URI: "w3.ts", Duration: 1}) == nil, "append w3")
		c.Check(wp.Segments[0].URI == "w3.ts", "ring did not wrap, physical[0]=%q", wp.Segments[0].URI)
		out, err = AssembleAligned(map[string]*MediaPlaylist{"wrap": wp},
			[]WallRange{{Start: at(2), End: at(4)}}, origin)
		c.Check(err == nil, "wrapped window assemble: %v", err)
		if err == nil {
			segs := out["wrap"].GetAllSegments()
			c.Check(equalURIs(segs, "w2.ts", "w3.ts"), "wrapped playback order: %v", segURIs(segs))
		}

		// Two anchors inside one period contradict the durations.
		conflict := decodePlaylistStrict(c, `#EXTM3U
#EXT-X-TARGETDURATION:1
#EXT-X-PROGRAM-DATE-TIME:2026-03-01T10:00:00Z
#EXTINF:1.0,c0
c0.ts
#EXT-X-PROGRAM-DATE-TIME:2026-03-01T10:00:03Z
#EXTINF:1.0,c1
c1.ts
#EXT-X-ENDLIST
`)
		res, err := AssembleAligned(map[string]*MediaPlaylist{"conflict-track": conflict},
			[]WallRange{{Start: at(0), End: at(1)}}, origin)
		c.Check(res == nil, "anchor conflict must not return partial results")
		c.Check(err != nil && strings.Contains(err.Error(), "conflict-track"),
			"anchor conflict error must name the track: %v", err)

		// A discontinuity opens a period without any anchor; anchors
		// from the previous period must not be borrowed.
		gap := decodePlaylistStrict(c, `#EXTM3U
#EXT-X-TARGETDURATION:1
#EXT-X-PROGRAM-DATE-TIME:2026-03-01T10:00:00Z
#EXTINF:1.0,g0
g0.ts
#EXT-X-DISCONTINUITY
#EXTINF:1.0,g1
g1.ts
#EXT-X-ENDLIST
`)
		res, err = AssembleAligned(map[string]*MediaPlaylist{"gap-track": gap},
			[]WallRange{{Start: at(0), End: at(1)}}, origin)
		c.Check(res == nil, "missing anchor must not return partial results")
		c.Check(err != nil && strings.Contains(err.Error(), "gap-track") &&
			strings.Contains(err.Error(), "no PROGRAM-DATE-TIME anchor"),
			"missing anchor error: %v", err)

		// Two periods claim the same absolute time inside the cut.
		dup := decodePlaylistStrict(c, `#EXTM3U
#EXT-X-TARGETDURATION:1
#EXT-X-PROGRAM-DATE-TIME:2026-03-01T10:00:00Z
#EXTINF:1.0,d0
d0.ts
#EXT-X-DISCONTINUITY
#EXT-X-PROGRAM-DATE-TIME:2026-03-01T10:00:00Z
#EXTINF:1.0,d1
d1.ts
#EXT-X-ENDLIST
`)
		res, err = AssembleAligned(map[string]*MediaPlaylist{"dup-track": dup},
			[]WallRange{{Start: at(0), End: at(1)}}, origin)
		c.Check(res == nil, "duplicate coverage must not return partial results")
		c.Check(err != nil && strings.Contains(err.Error(), "dup-track") && strings.Contains(err.Error(), "cut #0"),
			"duplicate coverage error must name track and cut: %v", err)

		// Durations must be positive and finite.
		zero := decodePlaylistStrict(c, `#EXTM3U
#EXT-X-TARGETDURATION:1
#EXT-X-PROGRAM-DATE-TIME:2026-03-01T10:00:00Z
#EXTINF:0.0,z0
z0.ts
#EXT-X-ENDLIST
`)
		res, err = AssembleAligned(map[string]*MediaPlaylist{"zero-track": zero},
			[]WallRange{{Start: at(0), End: at(1)}}, origin)
		c.Check(res == nil && err != nil, "zero duration must fail")
		c.Check(err != nil && strings.Contains(err.Error(), "zero-track"), "zero duration error: %v", err)
	})
}

func TestAlignedCuts(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		base := time.Date(2026, 4, 1, 8, 0, 0, 0, time.UTC)
		at := func(sec int) time.Time { return base.Add(time.Duration(sec) * time.Second) }
		origin := time.Date(2026, 6, 1, 12, 0, 0, 0, time.UTC)

		// Video: two segments of two seconds, anchored only on the
		// second one. Audio: four segments of one second, anchored in
		// the middle. Different densities, same wall clock.
		video := decodePlaylistStrict(c, `#EXTM3U
#EXT-X-TARGETDURATION:2
#EXTINF:2.0,v0
v0.ts
#EXT-X-PROGRAM-DATE-TIME:2026-04-01T08:00:02Z
#EXTINF:2.0,v1
v1.ts
#EXT-X-ENDLIST
`)
		audio := decodePlaylistStrict(c, `#EXTM3U
#EXT-X-TARGETDURATION:1
#EXT-X-PROGRAM-DATE-TIME:2026-04-01T08:00:01Z
#EXTINF:1.0,a0
a0.ts
#EXTINF:1.0,a1
a1.ts
#EXTINF:1.0,a2
a2.ts
#EXTINF:1.0,a3
a3.ts
#EXT-X-ENDLIST
`)
		tracks := map[string]*MediaPlaylist{"video": video, "audio": audio}

		// The shared [2s,4s) cut yields one video segment and two
		// audio segments with equal total duration.
		out, err := AssembleAligned(tracks, []WallRange{{Start: at(2), End: at(4)}}, origin)
		c.Check(err == nil, "aligned cut [2,4): %v", err)
		if err == nil {
			vsegs := out["video"].GetAllSegments()
			asegs := out["audio"].GetAllSegments()
			c.Check(equalURIs(vsegs, "v1.ts"), "video chain: %v", segURIs(vsegs))
			c.Check(equalURIs(asegs, "a1.ts", "a2.ts"), "audio chain: %v", segURIs(asegs))
			c.Check(totalDurationNs(out["video"]) == totalDurationNs(out["audio"]),
				"total durations differ: %d vs %d", totalDurationNs(out["video"]), totalDurationNs(out["audio"]))
			c.Check(totalDurationNs(out["video"]) == int64(2*time.Second), "total %d ns", totalDurationNs(out["video"]))
			if len(vsegs) == 1 && len(asegs) == 2 {
				c.Check(vsegs[0].ProgramDateTime.Equal(origin), "video PDT %s", vsegs[0].ProgramDateTime)
				c.Check(asegs[0].ProgramDateTime.Equal(origin), "audio PDT[0] %s", asegs[0].ProgramDateTime)
				c.Check(asegs[1].ProgramDateTime.Equal(origin.Add(time.Second)), "audio PDT[1] %s", asegs[1].ProgramDateTime)
			}
		}

		// [1s,4s) has no boundary on the video track: the whole call
		// fails even though audio alone would match. The same inputs
		// then succeed again with a valid cut.
		res, err := AssembleAligned(tracks, []WallRange{{Start: at(1), End: at(4)}}, origin)
		c.Check(res == nil, "no common boundary must not return partial results")
		c.Check(err != nil && strings.Contains(err.Error(), "video") && strings.Contains(err.Error(), "cut #0"),
			"no common boundary error must name track and cut: %v", err)
		res, err = AssembleAligned(tracks, []WallRange{{Start: at(2), End: at(4)}}, origin)
		c.Check(err == nil && res != nil, "assemble after a failure must succeed: %v", err)

		// Cuts may repeat and run in reverse chronological order.
		rep, err := AssembleAligned(map[string]*MediaPlaylist{"audio": audio},
			[]WallRange{{Start: at(2), End: at(4)}, {Start: at(1), End: at(2)}, {Start: at(2), End: at(4)}}, origin)
		c.Check(err == nil, "repeated/reversed cuts: %v", err)
		if err == nil {
			segs := rep["audio"].GetAllSegments()
			c.Check(equalURIs(segs, "a1.ts", "a2.ts", "a0.ts", "a1.ts", "a2.ts"),
				"repeated/reversed chain: %v", segURIs(segs))
			if len(segs) == 5 {
				wantDisc := []bool{false, false, true, false, false}
				for i, s := range segs {
					c.Check(s.Discontinuity == wantDisc[i], "segment %d discontinuity=%v, want %v", i, s.Discontinuity, wantDisc[i])
					c.Check(s.ProgramDateTime.Equal(origin.Add(time.Duration(i)*time.Second)),
						"segment %d PDT %s", i, s.ProgramDateTime)
				}
				// The repeated source segment a2.ts is deep-copied:
				// mutating one occurrence touches nothing else.
				segs[1].URI = "tampered.ts"
				c.Check(segs[4].URI == "a2.ts", "repeated selection aliases source segment: %q", segs[4].URI)
				c.Check(audio.GetAllSegments()[2].URI == "a2.ts", "source playlist mutated: %q", audio.GetAllSegments()[2].URI)
				segs[1].URI = "a2.ts"
			}
		}

		// Implicit byte-range offsets inherit from the adjacent
		// previous segment with the same URI; the initialization
		// section switches in the middle of the playlist.
		ranged := decodePlaylistStrict(c, `#EXTM3U
#EXT-X-TARGETDURATION:1
#EXT-X-MAP:URI="init-a.mp4",BYTERANGE=100@0
#EXT-X-PROGRAM-DATE-TIME:2026-04-01T08:00:00Z
#EXTINF:1.0,
#EXT-X-BYTERANGE:10@0
seg.ts
#EXTINF:1.0,
#EXT-X-BYTERANGE:10
seg.ts
#EXT-X-MAP:URI="init-b.mp4",BYTERANGE=80@500
#EXTINF:1.0,
#EXT-X-BYTERANGE:10
seg.ts
#EXT-X-ENDLIST
`)
		rsegs := ranged.GetAllSegments()
		c.Check(len(rsegs) == 3, "ranged playlist segments: %d", len(rsegs))
		if len(rsegs) == 3 {
			c.Check(rsegs[0].Limit == 10 && rsegs[0].Offset == 0, "explicit zero offset: %d@%d", rsegs[0].Limit, rsegs[0].Offset)
			c.Check(rsegs[1].Offset == 10, "omitted offset must inherit 0+10: %d", rsegs[1].Offset)
			c.Check(rsegs[2].Offset == 20, "omitted offset must inherit 10+10: %d", rsegs[2].Offset)
		}
		rout, err := AssembleAligned(map[string]*MediaPlaylist{"ranged": ranged},
			[]WallRange{{Start: at(1), End: at(3)}}, origin)
		c.Check(err == nil, "ranged assemble: %v", err)
		if err == nil {
			osegs := rout["ranged"].GetAllSegments()
			c.Check(len(osegs) == 2, "ranged output segments: %d", len(osegs))
			if len(osegs) == 2 {
				c.Check(osegs[0].Map != nil && osegs[0].Map.URI == "init-a.mp4", "first map: %+v", osegs[0].Map)
				c.Check(osegs[1].Map != nil && osegs[1].Map.URI == "init-b.mp4", "switched map: %+v", osegs[1].Map)
			}
			encoded := rout["ranged"].Encode().String()
			c.Check(strings.Contains(encoded, "#EXT-X-BYTERANGE:10@10"), "explicit offset 10:\n%s", encoded)
			c.Check(strings.Contains(encoded, "#EXT-X-BYTERANGE:10@20"), "explicit offset 20:\n%s", encoded)
			c.Check(strings.Contains(encoded, `#EXT-X-MAP:URI="init-a.mp4",BYTERANGE=100@0`), "map a explicit:\n%s", encoded)
			c.Check(strings.Contains(encoded, `#EXT-X-MAP:URI="init-b.mp4",BYTERANGE=80@500`), "map b explicit:\n%s", encoded)
			idxA := strings.Index(encoded, "init-a.mp4")
			idxB := strings.Index(encoded, "init-b.mp4")
			c.Check(idxA >= 0 && idxB > idxA, "map switch order in output:\n%s", encoded)
		}

		// Strict byte-range parsing rejects bad omissions and values.
		c.Check(decodePlaylistErr(`#EXTM3U
#EXT-X-TARGETDURATION:1
#EXTINF:1.0,
#EXT-X-BYTERANGE:10
first.ts
#EXT-X-ENDLIST
`) != nil, "omitted offset without a predecessor must fail")
		c.Check(decodePlaylistErr(`#EXTM3U
#EXT-X-TARGETDURATION:1
#EXTINF:1.0,
#EXT-X-BYTERANGE:10@0
a.ts
#EXTINF:1.0,
#EXT-X-BYTERANGE:10
b.ts
#EXT-X-ENDLIST
`) != nil, "omitted offset across a URI change must fail")
		c.Check(decodePlaylistErr(`#EXTM3U
#EXT-X-TARGETDURATION:1
#EXTINF:1.0,
#EXT-X-BYTERANGE:0@0
a.ts
#EXT-X-ENDLIST
`) != nil, "non-positive range length must fail")
		c.Check(decodePlaylistErr(`#EXTM3U
#EXT-X-TARGETDURATION:1
#EXTINF:1.0,
#EXT-X-BYTERANGE:10@-5
a.ts
#EXT-X-ENDLIST
`) != nil, "negative range offset must fail")

		// Input validation.
		_, err = AssembleAligned(nil, []WallRange{{Start: at(0), End: at(1)}}, origin)
		c.Check(err != nil, "empty inputs must fail")
		_, err = AssembleAligned(tracks, nil, origin)
		c.Check(err != nil, "empty cuts must fail")
		_, err = AssembleAligned(map[string]*MediaPlaylist{"": audio}, []WallRange{{Start: at(1), End: at(2)}}, origin)
		c.Check(err != nil, "empty track name must fail")
		_, err = AssembleAligned(tracks, []WallRange{{Start: at(2), End: at(2)}}, origin)
		c.Check(err != nil, "empty cut must fail")
		_, err = AssembleAligned(tracks, []WallRange{{Start: at(3), End: at(2)}}, origin)
		c.Check(err != nil, "reversed cut must fail")
		_, err = AssembleAligned(tracks, []WallRange{{Start: at(2), End: at(4)}}, time.Date(2200, 1, 1, 0, 0, 0, 0, time.UTC))
		c.Check(err != nil, "origin outside 1970-2100 must fail")
		_, err = AssembleAligned(tracks, []WallRange{{Start: time.Date(1960, 1, 1, 0, 0, 0, 0, time.UTC), End: at(1)}}, origin)
		c.Check(err != nil, "cut outside 1970-2100 must fail")

		// Unsupported features are rejected explicitly.
		encrypted := decodePlaylistStrict(c, `#EXTM3U
#EXT-X-TARGETDURATION:1
#EXT-X-KEY:METHOD=AES-128,URI="key.bin"
#EXT-X-PROGRAM-DATE-TIME:2026-04-01T08:00:00Z
#EXTINF:1.0,k0
k0.ts
#EXT-X-ENDLIST
`)
		res, err = AssembleAligned(map[string]*MediaPlaylist{"enc-track": encrypted},
			[]WallRange{{Start: at(0), End: at(1)}}, origin)
		c.Check(res == nil && err != nil, "encrypted input must fail")
		c.Check(err != nil && strings.Contains(err.Error(), "enc-track"), "encryption error must name the track: %v", err)
	})
}

func TestAlignedRoundTrip(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		base := time.Date(2026, 7, 1, 0, 0, 0, 0, time.UTC)
		at := func(sec int) time.Time { return base.Add(time.Duration(sec) * time.Second) }
		origin := time.Date(2026, 8, 1, 0, 0, 0, 0, time.UTC)

		video := decodePlaylistStrict(c, `#EXTM3U
#EXT-X-TARGETDURATION:2
#EXT-X-MAP:URI="init-v.mp4",BYTERANGE=64@0
#EXT-X-PROGRAM-DATE-TIME:2026-07-01T00:00:00Z
#EXTINF:2.0,x0
x0.ts
#EXTINF:2.0,x1
x1.ts
#EXT-X-DISCONTINUITY
#EXT-X-PROGRAM-DATE-TIME:2026-07-01T00:00:04Z
#EXTINF:2.0,x2
x2.ts
#EXTINF:2.0,x3
x3.ts
#EXT-X-ENDLIST
`)
		audio := decodePlaylistStrict(c, `#EXTM3U
#EXT-X-TARGETDURATION:1
#EXT-X-PROGRAM-DATE-TIME:2026-07-01T00:00:00Z
#EXTINF:1.0,y0
y0.ts
#EXTINF:1.0,y1
y1.ts
#EXTINF:1.0,y2
y2.ts
#EXTINF:1.0,y3
y3.ts
#EXTINF:1.0,y4
y4.ts
#EXTINF:1.0,y5
y5.ts
#EXTINF:1.0,y6
y6.ts
#EXTINF:1.0,y7
y7.ts
#EXT-X-ENDLIST
`)
		tracks := map[string]*MediaPlaylist{"video": video, "audio": audio}

		// The inputs and their encode caches stay untouched.
		videoBefore := video.Encode().String()
		audioBefore := audio.Encode().String()

		cuts := []WallRange{{Start: at(2), End: at(4)}, {Start: at(4), End: at(6)}}
		out, err := AssembleAligned(tracks, cuts, origin)
		c.Check(err == nil, "round trip assemble: %v", err)
		if err != nil {
			return
		}
		c.Check(video.Encode().String() == videoBefore, "video input changed after assemble")
		c.Check(audio.Encode().String() == audioBefore, "audio input changed after assemble")

		vout, aout := out["video"], out["audio"]
		c.Check(vout.Count() == 2, "video highlight count: %d", vout.Count())
		c.Check(aout.Count() == 4, "audio highlight count: %d", aout.Count())
		c.Check(uint(len(vout.GetAllSegments())) == vout.Count(), "video GetAllSegments length")
		c.Check(uint(len(aout.GetAllSegments())) == aout.Count(), "audio GetAllSegments length")
		for name, p := range map[string]*MediaPlaylist{"video": vout, "audio": aout} {
			c.Check(p.SeqNo == 0, "%s: media sequence %d, want 0", name, p.SeqNo)
			c.Check(p.DiscontinuitySeq == 0, "%s: discontinuity sequence %d, want 0", name, p.DiscontinuitySeq)
			c.Check(p.Closed, "%s: highlight must be closed", name)
			c.Check(p.MediaType == VOD, "%s: highlight must be VOD", name)
			c.Check(totalDurationNs(p) == int64(4*time.Second), "%s: total %d ns", name, totalDurationNs(p))
		}
		vsegs := vout.GetAllSegments()
		asegs := aout.GetAllSegments()
		c.Check(equalURIs(vsegs, "x1.ts", "x2.ts"), "video chain: %v", segURIs(vsegs))
		c.Check(equalURIs(asegs, "y2.ts", "y3.ts", "y4.ts", "y5.ts"), "audio chain: %v", segURIs(asegs))
		if len(vsegs) == 2 {
			c.Check(!vsegs[0].Discontinuity, "first highlight segment must not have a discontinuity")
			c.Check(vsegs[1].Discontinuity, "source discontinuity on x2 must be kept")
			c.Check(vsegs[0].ProgramDateTime.Equal(origin), "video PDT[0] %s", vsegs[0].ProgramDateTime)
			c.Check(vsegs[1].ProgramDateTime.Equal(origin.Add(2*time.Second)), "video PDT[1] %s", vsegs[1].ProgramDateTime)
			c.Check(vsegs[0].Map != nil && vsegs[0].Map.URI == "init-v.mp4", "video map: %+v", vsegs[0].Map)
		}
		if len(asegs) == 4 {
			for i, s := range asegs {
				c.Check(s.ProgramDateTime.Equal(origin.Add(time.Duration(i)*time.Second)),
					"audio PDT[%d] %s, want %s", i, s.ProgramDateTime, origin.Add(time.Duration(i)*time.Second))
			}
			c.Check(!asegs[2].Discontinuity, "direct successor across a cut boundary stays clean")
		}

		// Encoded highlights are closed VOD playlists on a fresh
		// clock; no trace of the original absolute times remains.
		venc := vout.Encode().String()
		c.Check(strings.Contains(venc, "#EXT-X-MEDIA-SEQUENCE:0"), "sequence header:\n%s", venc)
		c.Check(strings.Contains(venc, "#EXT-X-ENDLIST"), "endlist:\n%s", venc)
		c.Check(!strings.Contains(venc, "DISCONTINUITY-SEQUENCE"), "no discontinuity sequence expected:\n%s", venc)
		c.Check(strings.Contains(venc, "#EXT-X-PROGRAM-DATE-TIME:2026-08-01T00:00:00Z"), "new clock:\n%s", venc)
		c.Check(!strings.Contains(venc, "2026-07-01"), "original absolute times must not survive:\n%s", venc)
		c.Check(strings.Contains(venc, "#EXT-X-DISCONTINUITY\n"), "kept discontinuity:\n%s", venc)

		// Save, re-read, and cut the highlight once more.
		re := decodePlaylistStrict(c, venc)
		c.Check(re.Count() == 2, "re-read count: %d", re.Count())
		newOrigin := time.Date(2026, 9, 1, 0, 0, 0, 0, time.UTC)
		reout, err := AssembleAligned(map[string]*MediaPlaylist{"re": re},
			[]WallRange{{Start: origin, End: origin.Add(4 * time.Second)}}, newOrigin)
		c.Check(err == nil, "assemble of the re-read highlight: %v", err)
		if err == nil {
			rsegs := reout["re"].GetAllSegments()
			c.Check(equalURIs(rsegs, "x1.ts", "x2.ts"), "re-cut chain: %v", segURIs(rsegs))
			if len(rsegs) == 2 {
				c.Check(rsegs[0].ProgramDateTime.Equal(newOrigin), "re-cut PDT[0] %s", rsegs[0].ProgramDateTime)
				c.Check(rsegs[1].ProgramDateTime.Equal(newOrigin.Add(2*time.Second)), "re-cut PDT[1] %s", rsegs[1].ProgramDateTime)
			}
		}

		// Mutating one output after ResetCache affects neither the
		// other output nor the source playlist.
		aenc := aout.Encode().String()
		if len(vsegs) == 2 {
			vsegs[0].URI = "tampered.ts"
			vsegs[0].Map.URI = "tampered-init.mp4"
			vsegs[0].ProgramDateTime = time.Date(2031, 1, 1, 0, 0, 0, 0, time.UTC)
			vout.ResetCache()
			tampered := vout.Encode().String()
			c.Check(strings.Contains(tampered, "tampered.ts"), "tamper not visible in its own playlist")
			c.Check(aout.Encode().String() == aenc, "mutating one output changed another output")
			c.Check(video.Encode().String() == videoBefore, "mutating an output changed the source")
			c.Check(video.Map != nil && video.Map.URI == "init-v.mp4", "source default map mutated: %+v", video.Map)
		}
	})
}
