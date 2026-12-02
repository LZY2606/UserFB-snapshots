package m3u8

import (
	"errors"
	"strings"
	"testing"

	"github.com/Eyevinn/hls-m3u8/task_review/taskcheck"
)

// decodeTaskPlaylist decodes a hand-written playlist for a task test.
func decodeTaskPlaylist(c *taskcheck.C, manifest string, strict bool) *MediaPlaylist {
	p, typ, err := DecodeFrom(strings.NewReader(manifest), strict)
	c.Check(err == nil, "decode returned error %v for %s", err, manifest)
	c.Check(typ == MEDIA, "decoded playlist type = %v, want MEDIA", typ)
	if err != nil || typ != MEDIA {
		return nil
	}
	return p.(*MediaPlaylist)
}

const taskPlaylistURL = "https://example.com/hls/iframe.m3u8"

func frameByID(plan *TrickPreviewPlan, id uint64) *TrickPreviewFrame {
	for _, f := range plan.Frames {
		if f.ID == id {
			return f
		}
	}
	return nil
}

func readByID(plan *TrickPreviewPlan, id uint64) *TrickPreviewRead {
	for _, r := range plan.Reads {
		if r.ID == id {
			return r
		}
	}
	return nil
}

func sliceForFrame(read *TrickPreviewRead, frameID uint64) (TrickPreviewSlice, bool) {
	for _, s := range read.Slices {
		if s.FrameID == frameID {
			return s, true
		}
	}
	return TrickPreviewSlice{}, false
}

// TestTaskTrickPreviewBasic covers out-of-order and duplicate target positions,
// half-open boundary selection, full merging of adjacent ranges and the single
// initialization section that must precede the media read.
func TestTaskTrickPreviewBasic(t *testing.T) {
	const manifest = "#EXTM3U\n" +
		"#EXT-X-VERSION:7\n" +
		"#EXT-X-TARGETDURATION:2\n" +
		"#EXT-X-MEDIA-SEQUENCE:100\n" +
		"#EXT-X-PLAYLIST-TYPE:VOD\n" +
		"#EXT-X-MAP:URI=\"init.mp4\",BYTERANGE=\"100@0\"\n" +
		"#EXT-X-I-FRAMES-ONLY\n" +
		"#EXTINF:1.0,\n#EXT-X-BYTERANGE:50@1000\nvideo.m4s\n" +
		"#EXTINF:0.5,\n#EXT-X-BYTERANGE:40@1050\nvideo.m4s\n" +
		"#EXTINF:2.0,\n#EXT-X-BYTERANGE:60@1090\nvideo.m4s\n" +
		"#EXTINF:0.25,\n#EXT-X-BYTERANGE:30@1150\nvideo.m4s\n" +
		"#EXT-X-ENDLIST\n"

	taskcheck.Run(t, func(c *taskcheck.C) {
		p := decodeTaskPlaylist(c, manifest, true)
		if p == nil {
			return
		}
		// Request order is deliberately shuffled and repeats frames 0 and 2.
		targets := []int64{
			1_499_999, // frame 1: inside [1.0s, 1.5s), just below its end boundary
			1_500_000, // frame 2: exact boundary lands on the later frame
			3_600_000, // frame 3
			1_500_000, // frame 2 again: reuse
			0,         // frame 0
			3_499_999, // frame 2 again, just below its end boundary
		}
		plan, err := PlanTrickPreview(p, taskPlaylistURL, targets)
		c.Check(err == nil, "PlanTrickPreview error: %v", err)
		if err != nil {
			return
		}

		c.Check(len(plan.Requests) == len(targets), "requests = %d, want %d", len(plan.Requests), len(targets))
		wantFrameIDs := []uint64{1, 2, 3, 2, 0, 2}
		for i, want := range wantFrameIDs {
			c.Check(plan.Requests[i].Target == targets[i], "request %d target = %d", i, plan.Requests[i].Target)
			c.Check(plan.Requests[i].FrameID == want, "request %d frame = %d, want %d", i, plan.Requests[i].FrameID, want)
		}

		c.Check(len(plan.Frames) == 4, "frames = %d, want 4", len(plan.Frames))
		wantStarts := []int64{0, 1_000_000, 1_500_000, 3_500_000}
		wantSegIDs := []uint64{100, 101, 102, 103}
		wantOffsets := []int64{1000, 1050, 1090, 1150}
		wantLengths := []int64{50, 40, 60, 30}
		for i, f := range plan.Frames {
			c.Check(f.ID == uint64(i), "frame %d ID = %d", i, f.ID)
			c.Check(f.SegmentID == wantSegIDs[i], "frame %d segment = %d, want %d", i, f.SegmentID, wantSegIDs[i])
			c.Check(f.StartTime == wantStarts[i], "frame %d start = %d, want %d", i, f.StartTime, wantStarts[i])
			c.Check(f.URI.String() == "https://example.com/hls/video.m4s",
				"frame %d URI = %q", i, f.URI.String())
			c.Check(f.Range.Offset == wantOffsets[i], "frame %d offset = %d, want %d", i, f.Range.Offset, wantOffsets[i])
			c.Check(f.Range.Length == wantLengths[i], "frame %d length = %d, want %d", i, f.Range.Length, wantLengths[i])
			c.Check(f.Discontinuity == 0, "frame %d period = %d, want 0", i, f.Discontinuity)
			c.Check(f.Map != nil, "frame %d has no map", i)
		}

		// Everything is one adjacent resource with one map: exactly one merged read,
		// and it must not fetch any byte outside the selected ranges.
		c.Check(len(plan.Reads) == 1, "reads = %d, want 1", len(plan.Reads))
		read := plan.Reads[0]
		c.Check(read.Range == (ByteRange{Offset: 1000, Length: 180}), "merged range = %+v", read.Range)
		c.Check(len(read.FrameIDs) == 4, "merged read frames = %d", len(read.FrameIDs))
		c.Check(len(read.Slices) == 4, "merged read slices = %d", len(read.Slices))
		wantSliceOffsets := []int64{0, 50, 90, 150}
		for i, s := range read.Slices {
			c.Check(s.FrameID == uint64(i), "slice %d frame = %d", i, s.FrameID)
			c.Check(s.Offset == wantSliceOffsets[i], "slice %d offset = %d, want %d", i, s.Offset, wantSliceOffsets[i])
			c.Check(s.Length == wantLengths[i], "slice %d length = %d, want %d", i, s.Length, wantLengths[i])
			c.Check(s.Offset+s.Length <= read.Range.Length, "slice %d escapes merged read", i)
		}

		// One init fetch, deduplicated and recorded before the read.
		c.Check(len(plan.InitSections) == 1, "init sections = %d, want 1", len(plan.InitSections))
		init := plan.InitSections[0]
		c.Check(init.ID == 0, "init ID = %d", init.ID)
		c.Check(init.Map.URI == "https://example.com/hls/init.mp4", "init URI = %q", init.Map.URI)
		c.Check(init.Map.HasRange && init.Map.Range == (ByteRange{Offset: 0, Length: 100}), "init range = %+v", init.Map.Range)
		c.Check(len(init.ReadIDs) == 1 && init.ReadIDs[0] == 0, "init read ids = %v", init.ReadIDs)
	})
}

// TestTaskTrickPreviewImplicitOffsets covers omitted BYTERANGE offsets that
// continue the previous range of the same resource, and every way the
// continuation can be invalid.
func TestTaskTrickPreviewImplicitOffsets(t *testing.T) {
	const manifest = "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:2\n" +
		"#EXT-X-MAP:URI=\"init.mp4\"\n#EXT-X-I-FRAMES-ONLY\n" +
		"#EXTINF:1.0,\n#EXT-X-BYTERANGE:50@1000\nv.m4s\n" +
		"#EXTINF:0.5,\n#EXT-X-BYTERANGE:40\nv.m4s\n" +
		"#EXTINF:2,\n#EXT-X-BYTERANGE:60\nv.m4s\n" +
		"#EXT-X-ENDLIST\n"

	taskcheck.Run(t, func(c *taskcheck.C) {
		p := decodeTaskPlaylist(c, manifest, true)
		if p == nil {
			return
		}
		plan, err := PlanTrickPreview(p, taskPlaylistURL, []int64{0, 1_499_999, 1_500_000})
		c.Check(err == nil, "PlanTrickPreview error: %v", err)
		if err != nil {
			return
		}
		wantOffsets := []int64{1000, 1050, 1090}
		for i, f := range plan.Frames {
			c.Check(f.Range.Offset == wantOffsets[i], "frame %d offset = %d, want %d", i, f.Range.Offset, wantOffsets[i])
			c.Check(f.Map.HasRange == false, "frame %d map should have no byte range", i)
		}
		c.Check(plan.Frames[2].Range.End() == 1150, "last range end = %d, want 1150", plan.Frames[2].Range.End())

		// An implicit offset on the very first segment cannot continue anything.
		const firstOnly = "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n" +
			"#EXT-X-MAP:URI=\"init.mp4\"\n#EXT-X-I-FRAMES-ONLY\n" +
			"#EXTINF:1,\n#EXT-X-BYTERANGE:10\nv.m4s\n#EXT-X-ENDLIST\n"
		badFirst := decodeTaskPlaylist(c, firstOnly, false)
		if badFirst != nil {
			_, err = PlanTrickPreview(badFirst, taskPlaylistURL, []int64{0})
			c.Check(errors.Is(err, ErrTrickPreviewImplicitOffset), "first-segment implicit offset error = %v", err)
		}

		// A resource switch breaks the continuation. Strict parsing rejects this
		// text, so the playlist is decoded leniently and the planner must fail.
		const switched = "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n" +
			"#EXT-X-MAP:URI=\"init.mp4\"\n#EXT-X-I-FRAMES-ONLY\n" +
			"#EXTINF:1,\n#EXT-X-BYTERANGE:10@0\nv.m4s\n" +
			"#EXTINF:1,\n#EXT-X-BYTERANGE:20\nw.m4s\n#EXT-X-ENDLIST\n"
		badSwitch := decodeTaskPlaylist(c, switched, false)
		if badSwitch != nil {
			_, err = PlanTrickPreview(badSwitch, taskPlaylistURL, []int64{0})
			c.Check(errors.Is(err, ErrTrickPreviewImplicitOffset), "resource-switch implicit offset error = %v", err)
		}

		// A discontinuity between same-resource segments breaks it as well: the
		// continuation requires the same discontinuity period.
		const acrossDisc = "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n" +
			"#EXT-X-DISCONTINUITY-SEQUENCE:9\n" +
			"#EXT-X-MAP:URI=\"init.mp4\"\n#EXT-X-I-FRAMES-ONLY\n" +
			"#EXTINF:1,\n#EXT-X-BYTERANGE:10@0\nv.m4s\n" +
			"#EXT-X-DISCONTINUITY\n#EXTINF:1,\n#EXT-X-BYTERANGE:20\nv.m4s\n" +
			"#EXT-X-ENDLIST\n"
		badDisc := decodeTaskPlaylist(c, acrossDisc, true)
		if badDisc != nil {
			_, err = PlanTrickPreview(badDisc, taskPlaylistURL, []int64{0})
			c.Check(errors.Is(err, ErrTrickPreviewImplicitOffset), "cross-discontinuity implicit offset error = %v", err)
		}
	})
}

// TestTaskTrickPreviewDiscontinuities checks period numbering from
// EXT-X-DISCONTINUITY-SEQUENCE and the ban on merging across periods.
func TestTaskTrickPreviewDiscontinuities(t *testing.T) {
	const manifest = "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n" +
		"#EXT-X-DISCONTINUITY-SEQUENCE:5\n" +
		"#EXT-X-MAP:URI=\"init.mp4\"\n#EXT-X-I-FRAMES-ONLY\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:10@0\nv.m4s\n" +
		"#EXT-X-DISCONTINUITY\n#EXTINF:1,\n#EXT-X-BYTERANGE:20@10\nv.m4s\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:30@30\nv.m4s\n" +
		"#EXT-X-ENDLIST\n"

	taskcheck.Run(t, func(c *taskcheck.C) {
		p := decodeTaskPlaylist(c, manifest, true)
		if p == nil {
			return
		}
		plan, err := PlanTrickPreview(p, taskPlaylistURL, []int64{0, 1_000_000, 2_000_000})
		c.Check(err == nil, "PlanTrickPreview error: %v", err)
		if err != nil {
			return
		}

		wantPeriods := []uint64{5, 6, 6}
		for i, f := range plan.Frames {
			c.Check(f.Discontinuity == wantPeriods[i], "frame %d period = %d, want %d", i, f.Discontinuity, wantPeriods[i])
		}

		// Frame 0 is alone in period 5; frames 1 and 2 merge inside period 6 even
		// though all three byte ranges are adjacent in the same resource.
		c.Check(len(plan.Reads) == 2, "reads = %d, want 2", len(plan.Reads))
		c.Check(plan.Reads[0].Discontinuity == 5 && plan.Reads[0].Range == (ByteRange{Offset: 0, Length: 10}),
			"read 0 = %+v period %d", plan.Reads[0].Range, plan.Reads[0].Discontinuity)
		c.Check(plan.Reads[1].Discontinuity == 6 && plan.Reads[1].Range == (ByteRange{Offset: 10, Length: 50}),
			"read 1 = %+v period %d", plan.Reads[1].Range, plan.Reads[1].Discontinuity)
		c.Check(len(plan.Reads[1].Slices) == 2, "read 1 slices = %d, want 2", len(plan.Reads[1].Slices))
		c.Check(len(plan.InitSections) == 1, "inits = %d, want 1 (map reused)", len(plan.InitSections))
		c.Check(len(plan.InitSections[0].ReadIDs) == 2, "init read ids = %v, want both reads", plan.InitSections[0].ReadIDs)
	})
}

// TestTaskTrickPreviewMapSwitch covers switching the effective EXT-X-MAP,
// reusing a previously seen map, and the ban on merging across map changes.
func TestTaskTrickPreviewMapSwitch(t *testing.T) {
	const manifest = "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n" +
		"#EXT-X-MAP:URI=\"init-a.mp4\"\n#EXT-X-I-FRAMES-ONLY\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:10@0\nv.m4s\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:20@10\nv.m4s\n" +
		"#EXT-X-MAP:URI=\"init-b.mp4\"\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:30@30\nv.m4s\n" +
		"#EXT-X-MAP:URI=\"init-a.mp4\"\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:40@60\nv.m4s\n" +
		"#EXT-X-ENDLIST\n"

	taskcheck.Run(t, func(c *taskcheck.C) {
		p := decodeTaskPlaylist(c, manifest, true)
		if p == nil {
			return
		}
		plan, err := PlanTrickPreview(p, taskPlaylistURL, []int64{0, 1_000_000, 2_000_000, 3_000_000})
		c.Check(err == nil, "PlanTrickPreview error: %v", err)
		if err != nil {
			return
		}

		wantMaps := []string{
			"https://example.com/hls/init-a.mp4",
			"https://example.com/hls/init-a.mp4",
			"https://example.com/hls/init-b.mp4",
			"https://example.com/hls/init-a.mp4",
		}
		for i, f := range plan.Frames {
			c.Check(f.Map.URI == wantMaps[i], "frame %d map = %q, want %q", i, f.Map.URI, wantMaps[i])
		}

		c.Check(len(plan.Reads) == 3, "reads = %d, want 3", len(plan.Reads))
		c.Check(plan.Reads[0].Range == (ByteRange{Offset: 0, Length: 30}) && len(plan.Reads[0].Slices) == 2,
			"read 0 = %+v slices %d", plan.Reads[0].Range, len(plan.Reads[0].Slices))
		c.Check(plan.Reads[1].Range == (ByteRange{Offset: 30, Length: 30}) && len(plan.Reads[1].Slices) == 1,
			"read 1 = %+v", plan.Reads[1].Range)
		// Frames 2 and 3 are byte-adjacent but use different maps: no merge.
		c.Check(plan.Reads[2].Range == (ByteRange{Offset: 60, Length: 40}) && len(plan.Reads[2].Slices) == 1,
			"read 2 = %+v", plan.Reads[2].Range)
		c.Check(plan.Reads[2].Map.URI == "https://example.com/hls/init-a.mp4", "read 2 map = %q", plan.Reads[2].Map.URI)

		// Two distinct maps, in first-use order; map A is shared by reads 0 and 2.
		c.Check(len(plan.InitSections) == 2, "inits = %d, want 2", len(plan.InitSections))
		c.Check(plan.InitSections[0].Map.URI == "https://example.com/hls/init-a.mp4", "init 0 = %q", plan.InitSections[0].Map.URI)
		c.Check(plan.InitSections[1].Map.URI == "https://example.com/hls/init-b.mp4", "init 1 = %q", plan.InitSections[1].Map.URI)
		c.Check(len(plan.InitSections[0].ReadIDs) == 2 && plan.InitSections[0].ReadIDs[0] == 0 && plan.InitSections[0].ReadIDs[1] == 2,
			"init A read ids = %v", plan.InitSections[0].ReadIDs)
		c.Check(len(plan.InitSections[1].ReadIDs) == 1 && plan.InitSections[1].ReadIDs[0] == 1,
			"init B read ids = %v", plan.InitSections[1].ReadIDs)
	})
}

// TestTaskTrickPreviewBoundaries pins the half-open timeline rule, including
// the exact-boundary-goes-to-the-later-frame rule and out-of-window errors.
func TestTaskTrickPreviewBoundaries(t *testing.T) {
	const manifest = "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n" +
		"#EXT-X-MAP:URI=\"init.mp4\"\n#EXT-X-I-FRAMES-ONLY\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:10@0\nv.m4s\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:10@10\nv.m4s\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:10@20\nv.m4s\n" +
		"#EXT-X-ENDLIST\n"

	taskcheck.Run(t, func(c *taskcheck.C) {
		p := decodeTaskPlaylist(c, manifest, true)
		if p == nil {
			return
		}
		targets := []int64{0, 999_999, 1_000_000, 2_000_000, 2_999_999}
		plan, err := PlanTrickPreview(p, taskPlaylistURL, targets)
		c.Check(err == nil, "PlanTrickPreview error: %v", err)
		if err != nil {
			return
		}
		want := []uint64{0, 0, 1, 2, 2}
		for i, r := range plan.Requests {
			c.Check(r.FrameID == want[i], "target %d selected frame %d, want %d", r.Target, r.FrameID, want[i])
		}

		for _, outside := range [][2]int64{{3_000_000, 0}, {-1, 0}} {
			_, err := PlanTrickPreview(p, taskPlaylistURL, []int64{outside[0]})
			c.Check(errors.Is(err, ErrTrickPreviewTimeOutsideWindow), "target %d error = %v", outside[0], err)
		}
	})
}

// TestTaskTrickPreviewQueryAndFragment verifies that the query is part of the
// resource (and map) identity while URI fragments are ignored.
func TestTaskTrickPreviewQueryAndFragment(t *testing.T) {
	const manifest = "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n" +
		"#EXT-X-MAP:URI=\"init.mp4?track=v\"\n#EXT-X-I-FRAMES-ONLY\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:10@0\nv.m4s?token=a\n" +
		"#EXT-X-MAP:URI=\"init.mp4?track=v#section\"\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:20@10\nv.m4s?token=a#frag\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:30@30\nv.m4s?token=b\n" +
		"#EXT-X-ENDLIST\n"

	taskcheck.Run(t, func(c *taskcheck.C) {
		p := decodeTaskPlaylist(c, manifest, true)
		if p == nil {
			return
		}
		plan, err := PlanTrickPreview(p, taskPlaylistURL, []int64{0, 1_000_000, 2_000_000})
		c.Check(err == nil, "PlanTrickPreview error: %v", err)
		if err != nil {
			return
		}

		c.Check(plan.Frames[0].URI.String() == "https://example.com/hls/v.m4s?token=a",
			"frame 0 URI = %q", plan.Frames[0].URI.String())
		c.Check(plan.Frames[1].URI.String() == "https://example.com/hls/v.m4s?token=a",
			"fragment must be dropped, frame 1 URI = %q", plan.Frames[1].URI.String())
		c.Check(plan.Frames[2].URI.String() == "https://example.com/hls/v.m4s?token=b",
			"frame 2 URI = %q", plan.Frames[2].URI.String())

		// Frames 0 and 1 share resource + map (map fragments are ignored too), so
		// they merge; frame 2 has a different query and must stay separate.
		c.Check(len(plan.Reads) == 2, "reads = %d, want 2", len(plan.Reads))
		c.Check(plan.Reads[0].Range == (ByteRange{Offset: 0, Length: 30}), "read 0 = %+v", plan.Reads[0].Range)
		c.Check(plan.Reads[1].Range == (ByteRange{Offset: 30, Length: 30}), "read 1 = %+v", plan.Reads[1].Range)
		c.Check(len(plan.InitSections) == 1, "inits = %d, want 1 (fragment must not split maps)", len(plan.InitSections))
		c.Check(plan.InitSections[0].Map.URI == "https://example.com/hls/init.mp4?track=v",
			"init URI = %q", plan.InitSections[0].Map.URI)
	})
}

// TestTaskTrickPreviewCompression checks that unselected frames create gaps
// that are never over-fetched, that only genuinely adjacent ranges merge, and
// that every request can be re-cut to its own slice inside the merged object.
func TestTaskTrickPreviewCompression(t *testing.T) {
	const manifest = "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n" +
		"#EXT-X-MAP:URI=\"init.mp4\"\n#EXT-X-I-FRAMES-ONLY\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:10@0\nv.m4s\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:10@10\nv.m4s\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:10@20\nv.m4s\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:10@30\nv.m4s\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:10@40\nv.m4s\n" +
		"#EXT-X-ENDLIST\n"

	taskcheck.Run(t, func(c *taskcheck.C) {
		p := decodeTaskPlaylist(c, manifest, true)
		if p == nil {
			return
		}

		// Sparse selection: frames 0, 2, 4 with frame 1 and 3 unselected.
		sparse, err := PlanTrickPreview(p, taskPlaylistURL, []int64{0, 2_000_000, 4_000_000})
		c.Check(err == nil, "sparse plan error: %v", err)
		if err == nil {
			c.Check(len(sparse.Reads) == 3, "sparse reads = %d, want 3", len(sparse.Reads))
			for i, r := range sparse.Reads {
				c.Check(r.Range.Length == 10, "sparse read %d length = %d, must not over-fetch", i, r.Range.Length)
				c.Check(len(r.Slices) == 1 && r.Slices[0].Offset == 0, "sparse read %d slice = %+v", i, r.Slices)
			}
			c.Check(sparse.Reads[0].Range.Offset == 0 && sparse.Reads[1].Range.Offset == 20 && sparse.Reads[2].Range.Offset == 40,
				"sparse read offsets = %d %d %d",
				sparse.Reads[0].Range.Offset, sparse.Reads[1].Range.Offset, sparse.Reads[2].Range.Offset)
		}

		// Dense selection in shuffled request order, including a re-cut to frames
		// already covered by a merged read.
		dense, err := PlanTrickPreview(p, taskPlaylistURL, []int64{4_000_000, 0, 1_000_000, 3_000_000})
		c.Check(err == nil, "dense plan error: %v", err)
		if err != nil {
			return
		}
		c.Check(len(dense.Frames) == 4, "dense frames = %d, want 4", len(dense.Frames))
		c.Check(len(dense.Reads) == 2, "dense reads = %d, want 2", len(dense.Reads))
		c.Check(dense.Reads[0].Range == (ByteRange{Offset: 0, Length: 20}), "dense read 0 = %+v", dense.Reads[0].Range)
		c.Check(dense.Reads[1].Range == (ByteRange{Offset: 30, Length: 20}), "dense read 1 = %+v", dense.Reads[1].Range)
		c.Check(len(dense.Reads[0].Slices) == 2 && len(dense.Reads[1].Slices) == 2, "dense slice counts")

		// Every request must resolve to a slice of its frame inside a read, with the
		// slice boundaries matching the frame's original media byte range.
		for _, req := range dense.Requests {
			frame := frameByID(dense, req.FrameID)
			c.Check(frame != nil, "request frame %d missing", req.FrameID)
			if frame == nil {
				continue
			}
			var host *TrickPreviewRead
			for _, r := range dense.Reads {
				for _, id := range r.FrameIDs {
					if id == frame.ID {
						host = r
					}
				}
			}
			c.Check(host != nil, "frame %d not hosted by any read", frame.ID)
			if host == nil {
				continue
			}
			s, ok := sliceForFrame(host, frame.ID)
			c.Check(ok, "frame %d has no slice in its read", frame.ID)
			c.Check(host.Range.Offset+s.Offset == frame.Range.Offset, "frame %d slice start mismatch", frame.ID)
			c.Check(s.Length == frame.Range.Length, "frame %d slice length mismatch", frame.ID)
			c.Check(s.Offset+s.Length <= host.Range.Length, "frame %d slice escapes read", frame.ID)
		}
	})
}

// TestTaskTrickPreviewPreciseTimeline pins exact integer-microsecond parsing
// without any float rounding and the rejection of sub-microsecond precision.
func TestTaskTrickPreviewPreciseTimeline(t *testing.T) {
	const manifest = "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:2\n" +
		"#EXT-X-MAP:URI=\"init.mp4\"\n#EXT-X-I-FRAMES-ONLY\n" +
		"#EXTINF:0.000001,\n#EXT-X-BYTERANGE:10@0\nv.m4s\n" +
		"#EXTINF:1.0000010,\n#EXT-X-BYTERANGE:10@10\nv.m4s\n" +
		"#EXTINF:0.1,\n#EXT-X-BYTERANGE:10@20\nv.m4s\n" +
		"#EXT-X-ENDLIST\n"

	taskcheck.Run(t, func(c *taskcheck.C) {
		p := decodeTaskPlaylist(c, manifest, true)
		if p == nil {
			return
		}
		plan, err := PlanTrickPreview(p, taskPlaylistURL, []int64{0, 1, 1_000_002})
		c.Check(err == nil, "PlanTrickPreview error: %v", err)
		if err != nil {
			return
		}
		// 1us; then 1 + 1_000_001 = 1_000_002us; then + 100_000us.
		wantStarts := []int64{0, 1, 1_000_002}
		for i, f := range plan.Frames {
			c.Check(f.StartTime == wantStarts[i], "frame %d start = %d, want %d", i, f.StartTime, wantStarts[i])
		}
		c.Check(plan.Requests[1].FrameID == 1, "exact 1us boundary must select the later frame, got %d", plan.Requests[1].FrameID)
		c.Check(plan.Requests[2].FrameID == 2, "exact 1000002us boundary must select the later frame, got %d", plan.Requests[2].FrameID)

		// A seventh, non-zero fractional digit cannot be represented in microseconds.
		for _, bad := range []string{
			"#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n#EXT-X-MAP:URI=\"i.mp4\"\n#EXT-X-I-FRAMES-ONLY\n" +
				"#EXTINF:0.0000009,\n#EXT-X-BYTERANGE:10@0\nv.m4s\n#EXT-X-ENDLIST\n",
			"#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n#EXT-X-MAP:URI=\"i.mp4\"\n#EXT-X-I-FRAMES-ONLY\n" +
				"#EXTINF:1.0000005,\n#EXT-X-BYTERANGE:10@0\nv.m4s\n#EXT-X-ENDLIST\n",
			"#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n#EXT-X-MAP:URI=\"i.mp4\"\n#EXT-X-I-FRAMES-ONLY\n" +
				"#EXTINF:0,\n#EXT-X-BYTERANGE:10@0\nv.m4s\n#EXT-X-ENDLIST\n",
			"#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n#EXT-X-MAP:URI=\"i.mp4\"\n#EXT-X-I-FRAMES-ONLY\n" +
				"#EXTINF:-0.5,\n#EXT-X-BYTERANGE:10@0\nv.m4s\n#EXT-X-ENDLIST\n",
		} {
			badP := decodeTaskPlaylist(c, bad, true)
			if badP != nil {
				_, err := PlanTrickPreview(badP, taskPlaylistURL, []int64{0})
				c.Check(errors.Is(err, ErrTrickPreviewBadDuration), "bad duration error = %v", err)
			}
		}
	})
}

// TestTaskTrickPreviewErrors covers every playlist-level validation failure:
// each must return its sentinel error and no partial plan.
func TestTaskTrickPreviewErrors(t *testing.T) {
	header := func(extra string) string {
		return "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n#EXT-X-I-FRAMES-ONLY\n" + extra
	}
	oneSeg := "#EXTINF:1,\n#EXT-X-BYTERANGE:10@0\nv.m4s\n#EXT-X-ENDLIST\n"

	taskcheck.Run(t, func(c *taskcheck.C) {
		cases := []struct {
			name     string
			strict   bool
			manifest string
			want     error
		}{
			{"missing map", true, header(oneSeg), ErrTrickPreviewMissingMap},
			{"not closed", true, "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n#EXT-X-MAP:URI=\"i.mp4\"\n#EXT-X-I-FRAMES-ONLY\n" +
				"#EXTINF:1,\n#EXT-X-BYTERANGE:10@0\nv.m4s\n", ErrTrickPreviewNotClosed},
			{"not iframe", true, "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n#EXT-X-MAP:URI=\"i.mp4\"\n" +
				oneSeg, ErrTrickPreviewNotIFrame},
			{"encrypted", true, header("#EXT-X-KEY:METHOD=AES-128,URI=\"key.bin\"\n#EXT-X-MAP:URI=\"i.mp4\"\n" + oneSeg), ErrTrickPreviewEncrypted},
			{"no byte range", true, header("#EXT-X-MAP:URI=\"i.mp4\"\n#EXTINF:1,\nv.m4s\n#EXT-X-ENDLIST\n"), ErrTrickPreviewBadByteRange},
			{"empty playlist", true, "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n#EXT-X-MAP:URI=\"i.mp4\"\n#EXT-X-I-FRAMES-ONLY\n#EXT-X-ENDLIST\n", ErrTrickPreviewEmpty},
		}
		for _, tc := range cases {
			p := decodeTaskPlaylist(c, tc.manifest, tc.strict)
			if p == nil {
				continue
			}
			plan, err := PlanTrickPreview(p, taskPlaylistURL, []int64{0})
			c.Check(errors.Is(err, tc.want), "%s: error = %v, want %v", tc.name, err, tc.want)
			c.Check(plan == nil, "%s: returned a non-nil plan on error", tc.name)
		}

		// METHOD=NONE explicitly is still an unencrypted fMP4 playlist.
		okManifest := header("#EXT-X-KEY:METHOD=NONE\n#EXT-X-MAP:URI=\"i.mp4\"\n" + oneSeg)
		okP := decodeTaskPlaylist(c, okManifest, true)
		if okP != nil {
			plan, err := PlanTrickPreview(okP, taskPlaylistURL, []int64{0})
			c.Check(err == nil, "METHOD=NONE plan error: %v", err)
			c.Check(plan != nil && len(plan.Frames) == 1, "METHOD=NONE plan frames = %v", plan)
		}

		// A relative playlist URL cannot resolve segment addresses.
		good := decodeTaskPlaylist(c, header("#EXT-X-MAP:URI=\"i.mp4\"\n"+oneSeg), true)
		if good != nil {
			_, err := PlanTrickPreview(good, "iframe.m3u8", []int64{0})
			c.Check(errors.Is(err, ErrTrickPreviewBadURI), "relative playlist URL error = %v", err)
		}
	})
}

// TestTaskTrickPreviewFromReader exercises the io.Reader entry point that
// decodes the I-frame playlist itself before planning.
func TestTaskTrickPreviewFromReader(t *testing.T) {
	const manifest = "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n" +
		"#EXT-X-MAP:URI=\"init.mp4\"\n#EXT-X-I-FRAMES-ONLY\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:10@0\nv.m4s\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:10@10\nv.m4s\n#EXT-X-ENDLIST\n"

	taskcheck.Run(t, func(c *taskcheck.C) {
		plan, err := PlanTrickPreviewFrom(strings.NewReader(manifest), taskPlaylistURL, []int64{1_000_000})
		c.Check(err == nil, "PlanTrickPreviewFrom error: %v", err)
		if err != nil {
			return
		}
		c.Check(len(plan.Frames) == 1 && plan.Frames[0].SegmentID == 1, "frame = %+v", plan.Frames)
		c.Check(len(plan.Reads) == 1 && plan.Reads[0].Range == (ByteRange{Offset: 10, Length: 10}),
			"read = %+v", plan.Reads)

		// A malformed playlist is a decode error, not a planner sentinel.
		_, err = PlanTrickPreviewFrom(strings.NewReader("not a playlist\n"), taskPlaylistURL, []int64{0})
		c.Check(err != nil, "malformed playlist must error, got nil")

		// A master playlist cannot drive a trick preview.
		const master = "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=100,URI=\"v.m3u8\"\n"
		_, err = PlanTrickPreviewFrom(strings.NewReader(master), taskPlaylistURL, []int64{0})
		c.Check(errors.Is(err, ErrTrickPreviewNotIFrame), "master playlist error = %v", err)
	})
}

// TestTaskTrickPreviewPlaylistReleasable verifies that the plan copies all
// metadata it needs, so the playlist can be released before the plan is used.
func TestTaskTrickPreviewPlaylistReleasable(t *testing.T) {
	const manifest = "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n" +
		"#EXT-X-MAP:URI=\"init.mp4\",BYTERANGE=\"8@0\"\n#EXT-X-I-FRAMES-ONLY\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:10@0\nv.m4s?x=1\n" +
		"#EXTINF:1,\n#EXT-X-BYTERANGE:10@10\nv.m4s?x=1\n" +
		"#EXT-X-ENDLIST\n"

	taskcheck.Run(t, func(c *taskcheck.C) {
		p := decodeTaskPlaylist(c, manifest, true)
		if p == nil {
			return
		}
		plan, err := PlanTrickPreview(p, taskPlaylistURL, []int64{0, 1_000_000})
		c.Check(err == nil, "PlanTrickPreview error: %v", err)
		if err != nil {
			return
		}

		wantRead := ByteRange{Offset: 0, Length: 20}
		wantURI := "https://example.com/hls/v.m4s?x=1"
		wantMapURI := "https://example.com/hls/init.mp4"

		// Return the playlist and its pooled segments; the plan must remain valid.
		p.ReleasePlaylist()

		c.Check(len(plan.Frames) == 2, "frames after release = %d", len(plan.Frames))
		for i, f := range plan.Frames {
			c.Check(f.URI.String() == wantURI, "frame %d URI after release = %q", i, f.URI.String())
			c.Check(f.Map.URI == wantMapURI, "frame %d map after release = %q", i, f.Map.URI)
		}
		c.Check(len(plan.Reads) == 1 && plan.Reads[0].Range == wantRead,
			"read after release = %+v", plan.Reads)
		c.Check(len(plan.Reads[0].Slices) == 2, "slices after release = %d", len(plan.Reads[0].Slices))
		c.Check(len(plan.InitSections) == 1 && plan.InitSections[0].Map.Range == (ByteRange{Offset: 0, Length: 8}),
			"init after release = %+v", plan.InitSections)
	})
}
