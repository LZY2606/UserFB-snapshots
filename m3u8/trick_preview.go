package m3u8

/*
 This file implements a fetch-planning interface for trick-play preview
 over VOD I-frame playlists (EXT-X-I-FRAMES-ONLY). Given a closed I-frame
 Media Playlist and a set of target moments, it computes which byte ranges
 of which resources a player must GET to show the I-frame covering each
 target. It never performs any I/O beyond reading the playlist itself.
*/

import (
	"errors"
	"fmt"
	"io"
	"net/url"
	"sort"
	"strconv"
	"strings"
)

// Errors returned by PlanTrickPreview. Each distinct failure condition has
// its own sentinel so callers can react with errors.Is.
var (
	// ErrPreviewNotIframeVOD is returned when the input is not a closed
	// (EXT-X-ENDLIST) I-frames-only media playlist.
	ErrPreviewNotIframeVOD = errors.New("m3u8: not a closed I-frames-only playlist")
	// ErrPreviewNoByteRange is returned when an I-frame segment lacks a
	// positive-length EXT-X-BYTERANGE.
	ErrPreviewNoByteRange = errors.New("m3u8: I-frame segment lacks a positive-length EXT-X-BYTERANGE")
	// ErrPreviewEncrypted is returned when an I-frame segment is encrypted.
	// Only unencrypted fMP4 is supported.
	ErrPreviewEncrypted = errors.New("m3u8: I-frame segment is encrypted")
	// ErrPreviewMissingMap is returned when an I-frame segment has no
	// EXT-X-MAP Media Initialization Section in effect.
	ErrPreviewMissingMap = errors.New("m3u8: I-frame segment has no EXT-X-MAP")
	// ErrPreviewDuration is returned when an EXTINF duration is not a
	// positive decimal exactly representable in whole microseconds.
	ErrPreviewDuration = errors.New("m3u8: EXTINF duration not representable in whole microseconds")
	// ErrPreviewImplicitOffset is returned when EXT-X-BYTERANGE omits the
	// offset and the previous media segment is not a byte range of the same
	// resource in the same discontinuity period.
	ErrPreviewImplicitOffset = errors.New("m3u8: EXT-X-BYTERANGE omits offset without a matching previous range")
	// ErrPreviewOutOfWindow is returned when a target moment lies outside
	// the playlist timeline [0, total duration).
	ErrPreviewOutOfWindow = errors.New("m3u8: preview target outside the playlist timeline")
)

// PreviewFetch is a single byte-range GET the player must perform.
// Fetches are ordered so that an initialization fetch always precedes the
// first media fetch that depends on it.
type PreviewFetch struct {
	Init   bool   // Init is true for a Media Initialization Section (EXT-X-MAP) fetch.
	URI    string // URI is the absolute resource address resolved against the playlist URL.
	Offset int64  // Offset is the first byte to fetch.
	Limit  int64  // Limit is the number of bytes to fetch. Zero on an Init fetch means the whole resource.
}

// TrickPreview maps one requested moment to the I-frame that covers it.
// All fields are copies; the plan stays valid after the source playlist
// is released.
type TrickPreview struct {
	TargetUs         int64  // TargetUs is the requested moment in microseconds from the timeline start.
	SeqId            uint64 // SeqId is the segment sequence number of the selected I-frame.
	DiscontinuitySeq uint64 // DiscontinuitySeq is the discontinuity period of the selected I-frame.
	URI              string // URI is the absolute address of the media resource holding the I-frame.
	Offset           int64  // Offset is the absolute byte offset of the I-frame inside URI.
	Limit            int64  // Limit is the byte length of the I-frame.
	Fetch            int    // Fetch indexes TrickPreviewPlan.Fetches for the (possibly merged) media read.
	SliceOffset      int64  // SliceOffset is where this I-frame's bytes start inside that fetch.
	InitFetch        int    // InitFetch indexes TrickPreviewPlan.Fetches for the initialization section.
	InitURI          string // InitURI is the absolute address of the initialization section.
	InitOffset       int64  // InitOffset is the byte offset of the initialization section.
	InitLimit        int64  // InitLimit is the byte length of the initialization section (0 = whole resource).
}

// TrickPreviewPlan is the result of PlanTrickPreview: the byte ranges to
// fetch and, for every requested moment, which I-frame covers it.
type TrickPreviewPlan struct {
	Fetches  []PreviewFetch // Fetches are the deduplicated, ordered byte-range GETs.
	Previews []TrickPreview // Previews holds one entry per requested moment, in request order.
}

// previewFrame is the per-segment data the timeline is built from.
type previewFrame struct {
	seqId     uint64
	period    uint64
	uri       string
	offset    int64
	limit     int64
	startUs   int64
	durUs     int64
	mapURI    string
	mapOffset int64
	mapLimit  int64
}

// PlanTrickPreview reads a closed I-frames-only Media Playlist from r and
// plans the byte-range fetches needed to preview each target moment.
// playlistURL is the URL the playlist was fetched from and is used to
// resolve relative URIs. targets holds the requested moments in
// microseconds from the start of the timeline; each target is matched to
// the I-frame whose half-open interval [start, start+duration) contains
// it, so an exact boundary selects the later I-frame.
//
// The plan performs no HTTP requests. If any target is out of window or
// the playlist is not usable for trick preview, an error is returned and
// no partial plan is produced.
func PlanTrickPreview(r io.Reader, playlistURL string, targets []int64) (*TrickPreviewPlan, error) {
	base, err := url.Parse(playlistURL)
	if err != nil {
		return nil, fmt.Errorf("m3u8: invalid playlist URL: %w", err)
	}
	pl, listType, err := DecodeFrom(r, true)
	if err != nil {
		return nil, err
	}
	if listType != MEDIA {
		return nil, ErrPreviewNotIframeVOD
	}
	return planTrickPreview(pl.(*MediaPlaylist), base, targets)
}

// planTrickPreview builds the plan from an already decoded playlist.
// It only reads the playlist; everything returned is a copy.
func planTrickPreview(p *MediaPlaylist, base *url.URL, targets []int64) (*TrickPreviewPlan, error) {
	if !p.Iframe || !p.Closed {
		return nil, ErrPreviewNotIframeVOD
	}
	n := int(p.Count())
	frames := make([]previewFrame, 0, n)
	period := p.DiscontinuitySeq
	curMap := p.Map
	var startUs int64
	for i := 0; i < n; i++ {
		seg := p.Segments[i]
		if seg == nil {
			continue
		}
		if seg.Discontinuity {
			period++
		}
		for _, k := range seg.Keys {
			if k.Method != "" && k.Method != "NONE" {
				return nil, fmt.Errorf("%w: segment %d uses METHOD=%s", ErrPreviewEncrypted, seg.SeqId, k.Method)
			}
		}
		if seg.Limit <= 0 {
			return nil, fmt.Errorf("%w: segment %d", ErrPreviewNoByteRange, seg.SeqId)
		}
		durUs, err := parseDurationMicros(seg.DurationText)
		if err != nil {
			return nil, fmt.Errorf("%w: segment %d EXTINF %q", ErrPreviewDuration, seg.SeqId, seg.DurationText)
		}
		if seg.Map != nil {
			curMap = seg.Map
		}
		if curMap == nil {
			return nil, fmt.Errorf("%w: segment %d", ErrPreviewMissingMap, seg.SeqId)
		}
		uri, err := resolvePreviewResource(base, seg.URI)
		if err != nil {
			return nil, fmt.Errorf("m3u8: segment %d: %w", seg.SeqId, err)
		}
		var offset int64
		if seg.RangeOffsetExplicit {
			offset = seg.Offset
		} else {
			// An omitted offset continues the previous media range, which must
			// belong to the same discontinuity period and the same resolved
			// resource. The offset is derived from that range alone, never
			// from the initialization section.
			if len(frames) == 0 {
				return nil, fmt.Errorf("%w: segment %d has no previous range", ErrPreviewImplicitOffset, seg.SeqId)
			}
			prev := frames[len(frames)-1]
			if prev.period != period || prev.uri != uri {
				return nil, fmt.Errorf("%w: segment %d", ErrPreviewImplicitOffset, seg.SeqId)
			}
			offset = prev.offset + prev.limit
		}
		mapURI, err := resolvePreviewResource(base, curMap.URI)
		if err != nil {
			return nil, fmt.Errorf("m3u8: segment %d map: %w", seg.SeqId, err)
		}
		frames = append(frames, previewFrame{
			seqId:     seg.SeqId,
			period:    period,
			uri:       uri,
			offset:    offset,
			limit:     seg.Limit,
			startUs:   startUs,
			durUs:     durUs,
			mapURI:    mapURI,
			mapOffset: curMap.Offset,
			mapLimit:  curMap.Limit,
		})
		startUs += durUs
	}
	totalUs := startUs

	// Locate every target on the timeline. Any out-of-window target fails
	// the whole plan; no partial plan is produced.
	sel := make([]int, len(targets)) // frame index per target
	for ti, t := range targets {
		if t < 0 || t >= totalUs {
			return nil, fmt.Errorf("%w: target %dus not in [0, %dus)", ErrPreviewOutOfWindow, t, totalUs)
		}
		// First frame whose half-open interval ends after t.
		idx := sort.Search(len(frames), func(i int) bool {
			return frames[i].startUs+frames[i].durUs > t
		})
		sel[ti] = idx
	}

	// Deduplicate: targets selecting the same I-frame share one read.
	type mergeGroup struct {
		indices []int // selected frame indices in this group
		end     int64 // first byte after the group
	}
	distinct := make(map[int]bool)
	for _, idx := range sel {
		distinct[idx] = true
	}
	order := make([]int, 0, len(distinct))
	for idx := range distinct {
		order = append(order, idx)
	}
	sort.Slice(order, func(a, b int) bool {
		fa, fb := frames[order[a]], frames[order[b]]
		if fa.uri != fb.uri {
			return fa.uri < fb.uri
		}
		return fa.offset < fb.offset
	})
	// Merge only truly adjacent ranges of the same resource, discontinuity
	// period and effective initialization section. Unselected bytes are
	// never fetched, so a gap always splits the group.
	var groups []mergeGroup
	for _, idx := range order {
		f := frames[idx]
		if len(groups) > 0 {
			g := &groups[len(groups)-1]
			pf := frames[g.indices[len(g.indices)-1]]
			if pf.uri == f.uri && pf.period == f.period &&
				pf.mapURI == f.mapURI && pf.mapOffset == f.mapOffset && pf.mapLimit == f.mapLimit &&
				g.end == f.offset {
				g.indices = append(g.indices, idx)
				g.end = f.offset + f.limit
				continue
			}
		}
		groups = append(groups, mergeGroup{indices: []int{idx}, end: f.offset + f.limit})
	}

	// Emit fetches: media fetches in group order, each preceded by the
	// initialization fetch of its map unless that exact map (same address
	// and range) was already fetched.
	type mapKey struct {
		uri           string
		offset, limit int64
	}
	initFetchOf := make(map[mapKey]int)
	mediaFetchOf := make(map[int]int) // frame index -> fetch index
	sliceOf := make(map[int]int64)    // frame index -> offset inside the fetch
	plan := &TrickPreviewPlan{Previews: make([]TrickPreview, len(targets))}
	for _, g := range groups {
		f := frames[g.indices[0]]
		key := mapKey{f.mapURI, f.mapOffset, f.mapLimit}
		if _, ok := initFetchOf[key]; !ok {
			initFetchOf[key] = len(plan.Fetches)
			plan.Fetches = append(plan.Fetches, PreviewFetch{
				Init:   true,
				URI:    f.mapURI,
				Offset: f.mapOffset,
				Limit:  f.mapLimit,
			})
		}
		mediaIdx := len(plan.Fetches)
		plan.Fetches = append(plan.Fetches, PreviewFetch{
			URI:    f.uri,
			Offset: f.offset,
			Limit:  g.end - f.offset,
		})
		for _, idx := range g.indices {
			mediaFetchOf[idx] = mediaIdx
			sliceOf[idx] = frames[idx].offset - f.offset
		}
	}

	for ti, t := range targets {
		idx := sel[ti]
		f := frames[idx]
		key := mapKey{f.mapURI, f.mapOffset, f.mapLimit}
		plan.Previews[ti] = TrickPreview{
			TargetUs:         t,
			SeqId:            f.seqId,
			DiscontinuitySeq: f.period,
			URI:              f.uri,
			Offset:           f.offset,
			Limit:            f.limit,
			Fetch:            mediaFetchOf[idx],
			SliceOffset:      sliceOf[idx],
			InitFetch:        initFetchOf[key],
			InitURI:          f.mapURI,
			InitOffset:       f.mapOffset,
			InitLimit:        f.mapLimit,
		}
	}
	return plan, nil
}

// resolvePreviewResource resolves uri against the playlist URL. The URI
// fragment is ignored, while the query stays part of the resource identity.
func resolvePreviewResource(base *url.URL, uri string) (string, error) {
	ref, err := url.Parse(uri)
	if err != nil {
		return "", fmt.Errorf("invalid URI %q: %w", uri, err)
	}
	abs := base.ResolveReference(ref)
	abs.Fragment = ""
	return abs.String(), nil
}

// parseDurationMicros parses a positive decimal duration in seconds and
// returns it in whole microseconds. Durations with a non-zero digit beyond
// the sixth decimal place are rejected instead of being rounded.
func parseDurationMicros(s string) (int64, error) {
	intPart, fracPart := s, ""
	if i := strings.IndexByte(s, '.'); i >= 0 {
		intPart, fracPart = s[:i], s[i+1:]
	}
	if intPart == "" && fracPart == "" {
		return 0, errors.New("empty duration")
	}
	for _, c := range intPart {
		if c < '0' || c > '9' {
			return 0, fmt.Errorf("invalid digit %q", c)
		}
	}
	for _, c := range fracPart {
		if c < '0' || c > '9' {
			return 0, fmt.Errorf("invalid digit %q", c)
		}
	}
	if len(fracPart) > 6 {
		if strings.TrimRight(fracPart[6:], "0") != "" {
			return 0, errors.New("duration has non-zero digits beyond microseconds")
		}
		fracPart = fracPart[:6]
	}
	secs := uint64(0)
	if intPart != "" {
		var err error
		secs, err = strconv.ParseUint(intPart, 10, 43) // 2^43 us ~ 101 days
		if err != nil {
			return 0, err
		}
	}
	fracUs := uint64(0)
	if fracPart != "" {
		fracPart = fracPart + strings.Repeat("0", 6-len(fracPart))
		var err error
		fracUs, err = strconv.ParseUint(fracPart, 10, 20)
		if err != nil {
			return 0, err
		}
	}
	us := secs*1_000_000 + fracUs
	if us == 0 {
		return 0, errors.New("duration must be positive")
	}
	return int64(us), nil
}
