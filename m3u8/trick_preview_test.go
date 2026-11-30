package m3u8

import (
	"errors"
	"net/url"
	"strings"
	"testing"

	"github.com/Eyevinn/hls-m3u8/task_review/taskcheck"
)

// trickManifest covers out-of-order repeated targeting, an inserted
// discontinuity, a MAP switch, exact boundary hits and mergeable ranges.
const trickManifest = `#EXTM3U
#EXT-X-VERSION:7
#EXT-X-TARGETDURATION:4
#EXT-X-MEDIA-SEQUENCE:10
#EXT-X-PLAYLIST-TYPE:VOD
#EXT-X-I-FRAMES-ONLY
#EXT-X-MAP:URI="init.mp4",BYTERANGE="720@0"
#EXTINF:4.000000,
#EXT-X-BYTERANGE:1000@0
seg.mp4?token=a
#EXTINF:2.5,
#EXT-X-BYTERANGE:800
seg.mp4?token=a
#EXT-X-DISCONTINUITY
#EXTINF:4,
#EXT-X-BYTERANGE:500@2000
seg.mp4?token=a
#EXT-X-MAP:URI="init2.mp4"
#EXTINF:1.5,
#EXT-X-BYTERANGE:300@0
other.mp4
#EXT-X-ENDLIST
`

func TestTaskTrickPreviewPlan(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const base = "https://example.com/vod/iframe.m3u8"
		const seg = "https://example.com/vod/seg.mp4?token=a"
		const other = "https://example.com/vod/other.mp4"
		const init1 = "https://example.com/vod/init.mp4"
		const init2 = "https://example.com/vod/init2.mp4"

		// Out-of-order targets with a repeat; 4000000 and 10500000 are
		// exact segment boundaries and must select the later I-frame.
		targets := []int64{10500000, 100000, 4000000, 100000, 7000000}
		plan, err := PlanTrickPreview(strings.NewReader(trickManifest), base, targets)
		c.Check(err == nil, "plan failed: %v", err)
		if err != nil {
			return
		}

		wantFetches := []PreviewFetch{
			{Init: true, URI: init2, Offset: 0, Limit: 0},
			{Init: false, URI: other, Offset: 0, Limit: 300},
			{Init: true, URI: init1, Offset: 0, Limit: 720},
			{Init: false, URI: seg, Offset: 0, Limit: 1800}, // merged 1000@0 + 800@1000
			{Init: false, URI: seg, Offset: 2000, Limit: 500},
		}
		c.Check(len(plan.Fetches) == len(wantFetches),
			"fetches: got %d want %d (%+v)", len(plan.Fetches), len(wantFetches), plan.Fetches)
		for i, want := range wantFetches {
			if i < len(plan.Fetches) {
				c.Check(plan.Fetches[i] == want,
					"fetch %d: got %+v want %+v", i, plan.Fetches[i], want)
			}
		}

		wantPreviews := []TrickPreview{
			{TargetUs: 10500000, SeqId: 13, DiscontinuitySeq: 1, URI: other, Offset: 0, Limit: 300,
				Fetch: 1, SliceOffset: 0, InitFetch: 0, InitURI: init2, InitOffset: 0, InitLimit: 0},
			{TargetUs: 100000, SeqId: 10, DiscontinuitySeq: 0, URI: seg, Offset: 0, Limit: 1000,
				Fetch: 3, SliceOffset: 0, InitFetch: 2, InitURI: init1, InitOffset: 0, InitLimit: 720},
			{TargetUs: 4000000, SeqId: 11, DiscontinuitySeq: 0, URI: seg, Offset: 1000, Limit: 800,
				Fetch: 3, SliceOffset: 1000, InitFetch: 2, InitURI: init1, InitOffset: 0, InitLimit: 720},
			{TargetUs: 100000, SeqId: 10, DiscontinuitySeq: 0, URI: seg, Offset: 0, Limit: 1000,
				Fetch: 3, SliceOffset: 0, InitFetch: 2, InitURI: init1, InitOffset: 0, InitLimit: 720},
			{TargetUs: 7000000, SeqId: 12, DiscontinuitySeq: 1, URI: seg, Offset: 2000, Limit: 500,
				Fetch: 4, SliceOffset: 0, InitFetch: 2, InitURI: init1, InitOffset: 0, InitLimit: 720},
		}
		c.Check(len(plan.Previews) == len(wantPreviews),
			"previews: got %d want %d", len(plan.Previews), len(wantPreviews))
		for i, want := range wantPreviews {
			if i < len(plan.Previews) {
				c.Check(plan.Previews[i] == want,
					"preview %d:\n got %+v\nwant %+v", i, plan.Previews[i], want)
			}
		}

		// Every preview must resolve back to its own bytes inside the
		// merged fetch, and the init fetch must precede the media read.
		for i, pv := range plan.Previews {
			if pv.Fetch < len(plan.Fetches) && pv.InitFetch < len(plan.Fetches) {
				mf := plan.Fetches[pv.Fetch]
				c.Check(!mf.Init, "preview %d: media fetch %d is an init fetch", i, pv.Fetch)
				c.Check(pv.SliceOffset >= 0 && pv.SliceOffset+pv.Limit <= mf.Limit,
					"preview %d: slice %d+%d outside fetch limit %d", i, pv.SliceOffset, pv.Limit, mf.Limit)
				c.Check(mf.Offset+pv.SliceOffset == pv.Offset,
					"preview %d: slice does not map back to frame offset", i)
				inf := plan.Fetches[pv.InitFetch]
				c.Check(inf.Init, "preview %d: init fetch %d is a media fetch", i, pv.InitFetch)
				c.Check(pv.InitFetch < pv.Fetch,
					"preview %d: init fetch %d not before media fetch %d", i, pv.InitFetch, pv.Fetch)
			}
		}

		// The merged fetch must not cover the unselected gap [1800,2000).
		for _, f := range plan.Fetches {
			if !f.Init && f.URI == seg {
				c.Check(f.Offset+f.Limit <= 1800 || f.Offset >= 2000,
					"fetch reads unselected bytes: %+v", f)
			}
		}
	})
}

// queryManifest checks that query parameters belong to the resource
// identity while fragments are ignored, and that periods start from
// EXT-X-DISCONTINUITY-SEQUENCE.
const queryManifest = `#EXTM3U
#EXT-X-VERSION:7
#EXT-X-TARGETDURATION:2
#EXT-X-DISCONTINUITY-SEQUENCE:5
#EXT-X-I-FRAMES-ONLY
#EXT-X-MAP:URI="init.mp4"
#EXTINF:2,
#EXT-X-BYTERANGE:100@0
r.mp4?a=1
#EXTINF:2,
#EXT-X-BYTERANGE:100@100
r.mp4?a=2
#EXTINF:2,
#EXT-X-BYTERANGE:100@100
r.mp4?a=1#frag
#EXT-X-ENDLIST
`

func TestTaskTrickPreviewQueryIdentity(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const base = "https://example.com/v/pl.m3u8"
		const r1 = "https://example.com/v/r.mp4?a=1"
		const r2 = "https://example.com/v/r.mp4?a=2"
		const initURI = "https://example.com/v/init.mp4"

		plan, err := PlanTrickPreview(strings.NewReader(queryManifest), base,
			[]int64{0, 2000000, 4000000})
		c.Check(err == nil, "plan failed: %v", err)
		if err != nil {
			return
		}

		wantFetches := []PreviewFetch{
			{Init: true, URI: initURI, Offset: 0, Limit: 0},
			{Init: false, URI: r1, Offset: 0, Limit: 200}, // ?a=1 and ?a=1#frag merged
			{Init: false, URI: r2, Offset: 100, Limit: 100},
		}
		c.Check(len(plan.Fetches) == len(wantFetches),
			"fetches: got %d want %d (%+v)", len(plan.Fetches), len(wantFetches), plan.Fetches)
		for i, want := range wantFetches {
			if i < len(plan.Fetches) {
				c.Check(plan.Fetches[i] == want,
					"fetch %d: got %+v want %+v", i, plan.Fetches[i], want)
			}
		}

		wantPreviews := []TrickPreview{
			{TargetUs: 0, SeqId: 0, DiscontinuitySeq: 5, URI: r1, Offset: 0, Limit: 100,
				Fetch: 1, SliceOffset: 0, InitFetch: 0, InitURI: initURI},
			{TargetUs: 2000000, SeqId: 1, DiscontinuitySeq: 5, URI: r2, Offset: 100, Limit: 100,
				Fetch: 2, SliceOffset: 0, InitFetch: 0, InitURI: initURI},
			{TargetUs: 4000000, SeqId: 2, DiscontinuitySeq: 5, URI: r1, Offset: 100, Limit: 100,
				Fetch: 1, SliceOffset: 100, InitFetch: 0, InitURI: initURI},
		}
		c.Check(len(plan.Previews) == len(wantPreviews),
			"previews: got %d want %d", len(plan.Previews), len(wantPreviews))
		for i, want := range wantPreviews {
			if i < len(plan.Previews) {
				c.Check(plan.Previews[i] == want,
					"preview %d:\n got %+v\nwant %+v", i, plan.Previews[i], want)
			}
		}
	})
}

func TestTaskTrickPreviewErrors(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const head = "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:2\n#EXT-X-I-FRAMES-ONLY\n"
		const tail = "#EXT-X-ENDLIST\n"
		good := head +
			"#EXT-X-MAP:URI=\"init.mp4\"\n" +
			"#EXTINF:2,\n#EXT-X-BYTERANGE:100@0\ns.mp4\n" + tail

		cases := []struct {
			name     string
			manifest string
			targets  []int64
			wantErr  error
		}{
			{"not iframe", "#EXTM3U\n#EXT-X-TARGETDURATION:2\n#EXTINF:2,\n#EXT-X-BYTERANGE:100@0\ns.mp4\n" + tail,
				[]int64{0}, ErrPreviewNotIframeVOD},
			{"not closed", head + "#EXT-X-MAP:URI=\"init.mp4\"\n#EXTINF:2,\n#EXT-X-BYTERANGE:100@0\ns.mp4\n",
				[]int64{0}, ErrPreviewNotIframeVOD},
			{"missing map", head + "#EXTINF:2,\n#EXT-X-BYTERANGE:100@0\ns.mp4\n" + tail,
				[]int64{0}, ErrPreviewMissingMap},
			{"encrypted", head + "#EXT-X-MAP:URI=\"init.mp4\"\n" +
				"#EXT-X-KEY:METHOD=AES-128,URI=\"k.key\"\n" +
				"#EXTINF:2,\n#EXT-X-BYTERANGE:100@0\ns.mp4\n" + tail,
				[]int64{0}, ErrPreviewEncrypted},
			{"duration beyond micros", head + "#EXT-X-MAP:URI=\"init.mp4\"\n" +
				"#EXTINF:1.0000005,\n#EXT-X-BYTERANGE:100@0\ns.mp4\n" + tail,
				[]int64{0}, ErrPreviewDuration},
			{"duration not positive", head + "#EXT-X-MAP:URI=\"init.mp4\"\n" +
				"#EXTINF:0,\n#EXT-X-BYTERANGE:100@0\ns.mp4\n" + tail,
				[]int64{0}, ErrPreviewDuration},
			{"duration not decimal", head + "#EXT-X-MAP:URI=\"init.mp4\"\n" +
				"#EXTINF:1e0,\n#EXT-X-BYTERANGE:100@0\ns.mp4\n" + tail,
				[]int64{0}, ErrPreviewDuration},
			{"no byterange", head + "#EXT-X-MAP:URI=\"init.mp4\"\n#EXTINF:2,\ns.mp4\n" + tail,
				[]int64{0}, ErrPreviewNoByteRange},
			{"empty byterange", head + "#EXT-X-MAP:URI=\"init.mp4\"\n" +
				"#EXTINF:2,\n#EXT-X-BYTERANGE:0@0\ns.mp4\n" + tail,
				[]int64{0}, ErrPreviewNoByteRange},
			{"implicit offset across discontinuity", head + "#EXT-X-MAP:URI=\"init.mp4\"\n" +
				"#EXTINF:2,\n#EXT-X-BYTERANGE:100@0\ns.mp4\n" +
				"#EXT-X-DISCONTINUITY\n" +
				"#EXTINF:2,\n#EXT-X-BYTERANGE:100\ns.mp4\n" + tail,
				[]int64{0}, ErrPreviewImplicitOffset},
			{"target at end", good, []int64{2000000}, ErrPreviewOutOfWindow},
			{"negative target", good, []int64{-1}, ErrPreviewOutOfWindow},
		}
		for _, tc := range cases {
			plan, err := PlanTrickPreview(strings.NewReader(tc.manifest),
				"https://example.com/v/pl.m3u8", tc.targets)
			c.Check(errors.Is(err, tc.wantErr),
				"%s: got err=%v want %v", tc.name, err, tc.wantErr)
			c.Check(plan == nil, "%s: no partial plan expected, got %+v", tc.name, plan)
		}

		// An omitted offset on the very first segment is already rejected
		// by the strict media parser before planning.
		firstImplicit := head + "#EXT-X-MAP:URI=\"init.mp4\"\n" +
			"#EXTINF:2,\n#EXT-X-BYTERANGE:100\ns.mp4\n" + tail
		plan, err := PlanTrickPreview(strings.NewReader(firstImplicit),
			"https://example.com/v/pl.m3u8", []int64{0})
		c.Check(err != nil, "implicit offset on first segment must fail")
		c.Check(plan == nil, "implicit offset on first segment: no partial plan, got %+v", plan)

		// METHOD=NONE is not encryption.
		noneKey := head + "#EXT-X-MAP:URI=\"init.mp4\"\n" +
			"#EXT-X-KEY:METHOD=NONE\n" +
			"#EXTINF:2,\n#EXT-X-BYTERANGE:100@0\ns.mp4\n" + tail
		plan, err = PlanTrickPreview(strings.NewReader(noneKey),
			"https://example.com/v/pl.m3u8", []int64{0})
		c.Check(err == nil, "METHOD=NONE must be accepted: %v", err)
		c.Check(plan != nil && len(plan.Previews) == 1, "METHOD=NONE: bad plan %+v", plan)

		// Zero digits beyond the sixth decimal place are exact.
		zeros := head + "#EXT-X-MAP:URI=\"init.mp4\"\n" +
			"#EXTINF:1.0000000,\n#EXT-X-BYTERANGE:100@0\ns.mp4\n" + tail
		plan, err = PlanTrickPreview(strings.NewReader(zeros),
			"https://example.com/v/pl.m3u8", []int64{999999})
		c.Check(err == nil, "trailing zeros beyond 6 decimals must be accepted: %v", err)
		if err == nil {
			c.Check(plan.Previews[0].SeqId == 0, "zeros: got %+v", plan.Previews[0])
		}
	})
}

// reuseManifest switches MAP and switches back to an identical MAP, which
// must reuse the same init fetch.
const reuseManifest = `#EXTM3U
#EXT-X-VERSION:7
#EXT-X-TARGETDURATION:2
#EXT-X-I-FRAMES-ONLY
#EXT-X-MAP:URI="init.mp4",BYTERANGE="100@0"
#EXTINF:2,
#EXT-X-BYTERANGE:100@0
a.mp4
#EXT-X-MAP:URI="init.mp4",BYTERANGE="100@0"
#EXTINF:2,
#EXT-X-BYTERANGE:100@100
b.mp4
#EXT-X-ENDLIST
`

func TestTaskTrickPreviewReleaseAndMapReuse(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const base = "https://example.com/v/pl.m3u8"
		const initURI = "https://example.com/v/init.mp4"

		pl, listType, err := DecodeFrom(strings.NewReader(reuseManifest), true)
		c.Check(err == nil && listType == MEDIA, "decode: typ=%v err=%v", listType, err)
		if err != nil {
			return
		}
		mp := pl.(*MediaPlaylist)
		baseURL, err := url.Parse(base)
		c.Check(err == nil, "base URL: %v", err)

		plan, err := planTrickPreview(mp, baseURL, []int64{0, 2000000})
		c.Check(err == nil, "plan failed: %v", err)
		if err != nil {
			return
		}

		// The player may release the playlist once the plan exists.
		mp.ReleasePlaylist()
		// Churn the segment pool to prove the plan holds no references.
		for i := 0; i < 3; i++ {
			other, _, derr := DecodeFrom(strings.NewReader(trickManifest), true)
			c.Check(derr == nil, "churn decode: %v", derr)
			if derr == nil {
				other.(*MediaPlaylist).ReleasePlaylist()
			}
		}

		wantFetches := []PreviewFetch{
			{Init: true, URI: initURI, Offset: 0, Limit: 100},
			{Init: false, URI: "https://example.com/v/a.mp4", Offset: 0, Limit: 100},
			{Init: false, URI: "https://example.com/v/b.mp4", Offset: 100, Limit: 100},
		}
		c.Check(len(plan.Fetches) == len(wantFetches),
			"fetches after release: got %+v want %+v", plan.Fetches, wantFetches)
		for i, want := range wantFetches {
			if i < len(plan.Fetches) {
				c.Check(plan.Fetches[i] == want,
					"fetch %d after release: got %+v want %+v", i, plan.Fetches[i], want)
			}
		}
		c.Check(len(plan.Previews) == 2, "previews: got %+v", plan.Previews)
		if len(plan.Previews) == 2 {
			c.Check(plan.Previews[0].SeqId == 0 && plan.Previews[0].Fetch == 1 &&
				plan.Previews[0].InitFetch == 0 && plan.Previews[0].InitURI == initURI &&
				plan.Previews[0].InitLimit == 100,
				"preview 0 after release: %+v", plan.Previews[0])
			c.Check(plan.Previews[1].SeqId == 1 && plan.Previews[1].Fetch == 2 &&
				plan.Previews[1].InitFetch == 0 && plan.Previews[1].InitURI == initURI,
				"preview 1 after release: %+v", plan.Previews[1])
		}
	})
}

// TestTaskTrickPreviewNormalPlaylist pins that reading and writing plain
// Media Playlists is unchanged, while the parser exposes the raw duration
// text and the byterange offset explicitness the planner relies on.
func TestTaskTrickPreviewNormalPlaylist(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const manifest = "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:5\n" +
			"#EXT-X-MEDIA-SEQUENCE:3\n" +
			"#EXTINF:4.5,\n#EXT-X-BYTERANGE:1000@200\npart.ts\n" +
			"#EXTINF:4,\nwhole.ts\n#EXT-X-ENDLIST\n"
		p, listType, err := DecodeFrom(strings.NewReader(manifest), true)
		c.Check(err == nil && listType == MEDIA, "decode: typ=%v err=%v", listType, err)
		if err != nil {
			return
		}
		mp := p.(*MediaPlaylist)
		c.Check(mp.Count() == 2, "count=%d", mp.Count())
		c.Check(mp.Segments[0].DurationText == "4.5",
			"duration text: %q", mp.Segments[0].DurationText)
		c.Check(mp.Segments[0].RangeOffsetExplicit, "offset must be explicit")
		c.Check(mp.Segments[0].Offset == 200 && mp.Segments[0].Limit == 1000,
			"range: %+v", mp.Segments[0])
		c.Check(mp.Segments[1].DurationText == "4",
			"duration text: %q", mp.Segments[1].DurationText)
		c.Check(!mp.Segments[1].RangeOffsetExplicit, "no byterange, no explicit offset")

		enc := mp.Encode().String()
		c.Check(strings.Contains(enc, "#EXTINF:4.500,"), "encode lost EXTINF: %s", enc)
		c.Check(strings.Contains(enc, "#EXT-X-BYTERANGE:1000@200"),
			"encode lost byterange: %s", enc)
		c.Check(strings.Contains(enc, "part.ts") && strings.Contains(enc, "whole.ts"),
			"encode lost segments: %s", enc)
		c.Check(strings.Contains(enc, "#EXT-X-ENDLIST"), "encode lost endlist: %s", enc)
	})
}
