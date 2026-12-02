package m3u8

/*
 This file implements the VOD trick-preview fetch plan for EXT-X-I-FRAMES-ONLY
 media playlists. It turns a closed I-frame playlist and a batch of requested
 playback positions into the byte-range reads needed to fetch the matching
 I-frames, without issuing any HTTP requests itself.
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

// Sentinel errors returned by PlanTrickPreview. They are wrapped with context,
// so callers should use errors.Is.
var (
	// ErrTrickPreviewNotIFrame means the playlist does not carry EXT-X-I-FRAMES-ONLY.
	ErrTrickPreviewNotIFrame = errors.New("trick preview requires an EXT-X-I-FRAMES-ONLY playlist")
	// ErrTrickPreviewNotClosed means the playlist is not finished (no EXT-X-ENDLIST).
	ErrTrickPreviewNotClosed = errors.New("trick preview requires a closed VOD playlist")
	// ErrTrickPreviewEmpty means the playlist contains no media segments.
	ErrTrickPreviewEmpty = errors.New("trick preview playlist has no segments")
	// ErrTrickPreviewMissingMap means an I-frame segment has no effective EXT-X-MAP.
	ErrTrickPreviewMissingMap = errors.New("trick preview requires an EXT-X-MAP for every I-frame segment")
	// ErrTrickPreviewEncrypted means the playlist uses an encryption method other than NONE.
	ErrTrickPreviewEncrypted = errors.New("trick preview only supports unencrypted fMP4 I-frames")
	// ErrTrickPreviewBadByteRange means a segment lacks a positive-length EXT-X-BYTERANGE.
	ErrTrickPreviewBadByteRange = errors.New("trick preview requires a positive-length EXT-X-BYTERANGE for every segment")
	// ErrTrickPreviewImplicitOffset means a segment omits its byte-range offset without
	// a continuable media range on the immediately preceding segment.
	ErrTrickPreviewImplicitOffset = errors.New("trick preview cannot resolve an omitted byte-range offset")
	// ErrTrickPreviewBadDuration means an EXTINF duration is not a positive decimal value
	// exactly expressible in integer microseconds.
	ErrTrickPreviewBadDuration = errors.New("trick preview EXTINF duration is not representable as integer microseconds")
	// ErrTrickPreviewTimeOutsideWindow means a target time is not within the playlist timeline.
	ErrTrickPreviewTimeOutsideWindow = errors.New("trick preview target time is outside the playlist window")
	// ErrTrickPreviewBadURI means the playlist URL or a segment/MAP URI cannot be resolved.
	ErrTrickPreviewBadURI = errors.New("trick preview URI resolution failed")
)

// microsecondsPerSecond is the fixed scale of the trick-preview timeline.
const microsecondsPerSecond int64 = 1_000_000

// ByteRange is an inclusive-of-start, exclusive-of-end byte interval of a
// resource: bytes Offset through Offset+Length-1.
type ByteRange struct {
	Offset int64
	Length int64
}

// End returns the first byte after the range.
func (r ByteRange) End() int64 {
	return r.Offset + r.Length
}

// TrickPreviewMap describes a Media Initialization Section (EXT-X-MAP) that
// must be fetched before the media reads that depend on it.
type TrickPreviewMap struct {
	// URI is the resolved absolute URI of the initialization section. URI fragments
	// are dropped; query parameters are part of the identity.
	URI string
	// Range is the map's byte range. HasRange is false when EXT-X-MAP carried no
	// BYTERANGE, in which case the whole URI is fetched.
	Range    ByteRange
	HasRange bool
}

func (m *TrickPreviewMap) key() string {
	if m.HasRange {
		return fmt.Sprintf("%s|%d|%d", m.URI, m.Range.Offset, m.Range.Length)
	}
	return m.URI + "|"
}

// TrickPreviewFrame is the I-frame selected for one or more preview requests.
type TrickPreviewFrame struct {
	// ID identifies the frame within the plan and is referenced by requests,
	// reads and slices.
	ID uint64
	// SegmentID is the original media sequence number (EXT-X-MEDIA-SEQUENCE) of
	// the playlist entry carrying the I-frame.
	SegmentID uint64
	// Discontinuity is the discontinuity period of the segment, counted from
	// EXT-X-DISCONTINUITY-SEQUENCE.
	Discontinuity uint64
	// StartTime is the frame's start on the playlist timeline, in integer microseconds.
	StartTime int64
	// URI is the resolved resource address. The fragment is dropped, the query is kept.
	URI *url.URL
	// Range is the actual media byte range to read, with any omitted offset resolved.
	Range ByteRange
	// Map is the initialization section in effect for this frame.
	Map *TrickPreviewMap
}

// TrickPreviewSlice locates one selected I-frame inside a merged read.
type TrickPreviewSlice struct {
	// FrameID is the frame whose bytes occupy this slice.
	FrameID uint64
	// Offset is the slice start relative to the containing read's Range.Offset.
	Offset int64
	// Length is the slice length in bytes.
	Length int64
}

// TrickPreviewRead is one byte-range fetch for one or more selected I-frames.
// Adjacent ranges of the same resource, discontinuity period and effective map
// are merged; frames of different resources are never merged and no bytes
// outside the selected frame ranges are included.
type TrickPreviewRead struct {
	// ID identifies the read within the plan.
	ID uint64
	// URI is the resolved resource address.
	URI string
	// Discontinuity is the discontinuity period shared by every frame in the read.
	Discontinuity uint64
	// Range is the full byte range fetched by this read, the union of its slices.
	Range ByteRange
	// Map is the initialization section required before issuing this read. It is
	// listed in Plan.InitSections ahead of the read.
	Map *TrickPreviewMap
	// FrameIDs are the frames covered by the read, in EXTINF order.
	FrameIDs []uint64
	// Slices locate every covered frame inside Range, in EXTINF order.
	Slices []TrickPreviewSlice
}

// TrickPreviewInit is one initialization-section fetch, deduplicated by URI
// and range and ordered before the first media read that needs it.
type TrickPreviewInit struct {
	// ID identifies the init fetch within the plan.
	ID uint64
	// Map describes the initialization section being fetched.
	Map *TrickPreviewMap
	// ReadIDs are the media reads that use this initialization section.
	ReadIDs []uint64
}

// TrickPreviewRequest records which selected I-frame one input target maps to.
type TrickPreviewRequest struct {
	// Target is the requested playback position in integer microseconds.
	Target int64
	// FrameID is the selected frame. An exact segment boundary selects the later frame.
	FrameID uint64
}

// TrickPreviewPlan is the complete fetch plan. It owns copies of every piece
// of metadata it uses, so the source playlist can be released after planning.
type TrickPreviewPlan struct {
	// Requests maps every input target, in request order, to its selected frame.
	Requests []TrickPreviewRequest
	// Frames holds the unique selected I-frames, in EXTINF order.
	Frames []*TrickPreviewFrame
	// Reads holds the media byte-range fetches, in EXTINF order.
	Reads []*TrickPreviewRead
	// InitSections holds the initialization-section fetches in first-use order,
	// each placed before the first media read that uses it.
	InitSections []*TrickPreviewInit
}

// plannedFrame is the internal, playlist-derived frame record.
type plannedFrame struct {
	segmentID     uint64
	discontinuity uint64
	start         int64
	uri           *url.URL
	mediaRange    ByteRange
	map_          *TrickPreviewMap
	resourceKey   string
	mapKey        string
}

// PlanTrickPreview builds a VOD trick-preview fetch plan from a closed
// EXT-X-I-FRAMES-ONLY MediaPlaylist, its URL and a batch of target playback
// positions in integer microseconds, given in request order.
//
// The playlist is only read, never modified and never needed again after the
// call: all resolved addresses, ranges and maps are copied into the plan. No
// HTTP requests are issued. On any validation error the plan is nil and no
// partial plan is returned.
func PlanTrickPreview(p *MediaPlaylist, playlistURL string, targets []int64) (*TrickPreviewPlan, error) {
	if p == nil {
		return nil, errors.New("trick preview playlist is nil")
	}
	if !p.Iframe {
		return nil, ErrTrickPreviewNotIFrame
	}
	if !p.Closed {
		return nil, ErrTrickPreviewNotClosed
	}
	if p.Count() == 0 {
		return nil, ErrTrickPreviewEmpty
	}

	base, err := url.Parse(playlistURL)
	if err != nil || !base.IsAbs() {
		return nil, fmt.Errorf("%w: playlist URL %q", ErrTrickPreviewBadURI, playlistURL)
	}

	for _, key := range p.Keys {
		if key.Method != "" && key.Method != "NONE" {
			return nil, fmt.Errorf("%w: playlist uses METHOD=%s", ErrTrickPreviewEncrypted, key.Method)
		}
	}

	frames, total, err := buildTrickPreviewFrames(p, base)
	if err != nil {
		return nil, err
	}

	selected, requests, err := selectTrickPreviewFrames(frames, total, targets)
	if err != nil {
		return nil, err
	}

	reads, inits := compressTrickPreviewReads(selected)

	plan := &TrickPreviewPlan{
		Requests:     requests,
		Frames:       selected,
		Reads:        reads,
		InitSections: inits,
	}
	return plan, nil
}

// PlanTrickPreviewFrom decodes a closed EXT-X-I-FRAMES-ONLY media playlist
// from reader and builds its trick-preview fetch plan. It is a convenience
// wrapper over DecodeFrom and PlanTrickPreview; strict parsing is used so any
// playlist syntax error is reported rather than tolerated.
func PlanTrickPreviewFrom(reader io.Reader, playlistURL string, targets []int64) (*TrickPreviewPlan, error) {
	playlist, listType, err := DecodeFrom(reader, true)
	if err != nil {
		return nil, fmt.Errorf("trick preview playlist decode failed: %w", err)
	}
	if listType != MEDIA {
		return nil, fmt.Errorf("%w: decoded playlist type %v", ErrTrickPreviewNotIFrame, listType)
	}
	media := playlist.(*MediaPlaylist)
	plan, err := PlanTrickPreview(media, playlistURL, targets)
	if err != nil {
		return nil, err
	}
	return plan, nil
}

// buildTrickPreviewFrames validates every playlist entry and builds the
// half-open microsecond timeline, resolving URIs, maps and implicit offsets.
func buildTrickPreviewFrames(p *MediaPlaylist, base *url.URL) ([]plannedFrame, int64, error) {
	segs := p.GetAllSegments()
	frames := make([]plannedFrame, 0, len(segs))

	var (
		timePos      int64
		period       = p.DiscontinuitySeq
		effectiveMap *TrickPreviewMap
		mapCache     = make(map[string]*TrickPreviewMap)
		prevMedia    *plannedFrame
	)
	// The header EXT-X-MAP, if any, applies until the first per-segment override.
	if p.Map != nil {
		m, err := resolveTrickPreviewMap(p.Map, base, mapCache)
		if err != nil {
			return nil, 0, err
		}
		effectiveMap = m
	}

	for idx, seg := range segs {
		if seg.Discontinuity {
			period++
		}

		dur, err := parseEXTINFMicroseconds(seg.DurationText)
		if err != nil {
			return nil, 0, fmt.Errorf("%w: segment %d: %v", ErrTrickPreviewBadDuration, seg.SeqId, err)
		}

		if seg.Map != nil {
			m, err := resolveTrickPreviewMap(seg.Map, base, mapCache)
			if err != nil {
				return nil, 0, err
			}
			effectiveMap = m
		}
		if effectiveMap == nil {
			return nil, 0, fmt.Errorf("%w: segment %d", ErrTrickPreviewMissingMap, seg.SeqId)
		}
		for _, key := range seg.Keys {
			if key.Method != "" && key.Method != "NONE" {
				return nil, 0, fmt.Errorf("%w: segment %d uses METHOD=%s",
					ErrTrickPreviewEncrypted, seg.SeqId, key.Method)
			}
		}

		if seg.Limit <= 0 {
			return nil, 0, fmt.Errorf("%w: segment %d", ErrTrickPreviewBadByteRange, seg.SeqId)
		}

		resolved, err := resolveTrickPreviewURI(seg.URI, base)
		if err != nil {
			return nil, 0, fmt.Errorf("%w: segment %d: %v", ErrTrickPreviewBadURI, seg.SeqId, err)
		}
		resourceKey := resolved.String()

		offset := seg.Offset
		if !seg.OffsetExplicit {
			// An omitted offset continues the immediately preceding media segment's
			// range of the same resource and discontinuity period. Map lengths never
			// contribute to this continuation.
			if prevMedia == nil ||
				prevMedia.discontinuity != period ||
				prevMedia.resourceKey != resourceKey ||
				prevMedia.mediaRange.Length <= 0 {
				return nil, 0, fmt.Errorf("%w: segment %d", ErrTrickPreviewImplicitOffset, seg.SeqId)
			}
			offset = prevMedia.mediaRange.End()
		}

		frame := plannedFrame{
			segmentID:     seg.SeqId,
			discontinuity: period,
			start:         timePos,
			uri:           resolved,
			mediaRange:    ByteRange{Offset: offset, Length: seg.Limit},
			map_:          effectiveMap,
			resourceKey:   resourceKey,
			mapKey:        effectiveMap.key(),
		}
		frames = append(frames, frame)
		prevMedia = &frames[idx]

		timePos += dur
	}

	return frames, timePos, nil
}

// selectTrickPreviewFrames maps each target to its frame, reusing one frame
// record when several targets select the same I-frame. Exact boundaries fall
// on the later frame because the timeline is half-open. The returned frames
// are in EXTINF order regardless of the request order.
func selectTrickPreviewFrames(frames []plannedFrame, total int64, targets []int64) ([]*TrickPreviewFrame, []TrickPreviewRequest, error) {
	indexByTarget := make([]int, len(targets))
	chosen := make(map[int]struct{})

	for i, target := range targets {
		if target < 0 || target >= total {
			return nil, nil, fmt.Errorf("%w: target %d us is not within [0, %d)",
				ErrTrickPreviewTimeOutsideWindow, target, total)
		}
		// First frame whose start is strictly after the target; the selected frame
		// is the one immediately before it.
		next := sort.Search(len(frames), func(j int) bool { return frames[j].start > target })
		idx := next - 1
		indexByTarget[i] = idx
		chosen[idx] = struct{}{}
	}

	indices := make([]int, 0, len(chosen))
	for idx := range chosen {
		indices = append(indices, idx)
	}
	sort.Ints(indices)

	frameIDByIndex := make(map[int]uint64, len(indices))
	selected := make([]*TrickPreviewFrame, 0, len(indices))
	for id, idx := range indices {
		f := frames[idx]
		frame := &TrickPreviewFrame{
			ID:            uint64(id),
			SegmentID:     f.segmentID,
			Discontinuity: f.discontinuity,
			StartTime:     f.start,
			URI:           f.uri,
			Range:         f.mediaRange,
			Map:           f.map_,
		}
		frameIDByIndex[idx] = frame.ID
		selected = append(selected, frame)
	}

	requests := make([]TrickPreviewRequest, 0, len(targets))
	for i, target := range targets {
		requests = append(requests, TrickPreviewRequest{
			Target:  target,
			FrameID: frameIDByIndex[indexByTarget[i]],
		})
	}

	return selected, requests, nil
}

// compressTrickPreviewReads merges adjacent selected frames of the same
// resource, discontinuity period and effective map into single byte-range
// reads, and deduplicates the initialization sections they require.
func compressTrickPreviewReads(frames []*TrickPreviewFrame) ([]*TrickPreviewRead, []*TrickPreviewInit) {
	reads := make([]*TrickPreviewRead, 0)
	inits := make([]*TrickPreviewInit, 0)
	initByKey := make(map[string]*TrickPreviewInit)

	var current *TrickPreviewRead
	flush := func() {
		if current == nil {
			return
		}
		reads = append(reads, current)

		init, ok := initByKey[current.Map.key()]
		if !ok {
			init = &TrickPreviewInit{ID: uint64(len(inits)), Map: current.Map}
			initByKey[current.Map.key()] = init
			// First use of a map precedes the media read that needs it: inits are
			// collected in this order and returned ahead of the reads.
			inits = append(inits, init)
		}
		init.ReadIDs = append(init.ReadIDs, current.ID)
	}

	for _, frame := range frames {
		if current != nil && !current.mergeable(frame) {
			flush()
			current = nil
		}
		if current == nil {
			current = &TrickPreviewRead{
				ID:            uint64(len(reads)),
				URI:           frame.URI.String(),
				Discontinuity: frame.Discontinuity,
				Range:         frame.Range,
				Map:           frame.Map,
			}
		}
		current.addFrame(frame)
	}
	flush()

	return reads, inits
}

// mergeable reports whether frame extends read without fetching unselected
// bytes: same resource, period and map, and a truly adjacent byte range.
func (r *TrickPreviewRead) mergeable(frame *TrickPreviewFrame) bool {
	return r.URI == frame.URI.String() &&
		r.Discontinuity == frame.Discontinuity &&
		r.Map.equal(frame.Map) &&
		r.Range.End() == frame.Range.Offset
}

// addFrame appends a frame that mergeable approved, extending the union range.
func (r *TrickPreviewRead) addFrame(frame *TrickPreviewFrame) {
	if len(r.FrameIDs) == 0 {
		r.Range = frame.Range
	} else {
		r.Range.Length = frame.Range.End() - r.Range.Offset
	}
	r.FrameIDs = append(r.FrameIDs, frame.ID)
	r.Slices = append(r.Slices, TrickPreviewSlice{
		FrameID: frame.ID,
		Offset:  frame.Range.Offset - r.Range.Offset,
		Length:  frame.Range.Length,
	})
}

func (m *TrickPreviewMap) equal(other *TrickPreviewMap) bool {
	if m == nil || other == nil {
		return m == other
	}
	return m.key() == other.key()
}

// resolveTrickPreviewMap resolves a playlist map against the playlist URL and
// deduplicates the resulting plan maps by identity.
func resolveTrickPreviewMap(m *Map, base *url.URL, cache map[string]*TrickPreviewMap) (*TrickPreviewMap, error) {
	resolved, err := resolveTrickPreviewURI(m.URI, base)
	if err != nil {
		return nil, err
	}
	tm := &TrickPreviewMap{
		URI:      resolved.String(),
		HasRange: m.Limit > 0,
		Range:    ByteRange{Offset: m.Offset, Length: m.Limit},
	}
	key := tm.key()
	if cached, ok := cache[key]; ok {
		return cached, nil
	}
	cache[key] = tm
	return tm, nil
}

// resolveTrickPreviewURI resolves a possibly relative URI against the playlist
// URL. The URI fragment is ignored while the query is retained as part of the
// resource identity.
func resolveTrickPreviewURI(ref string, base *url.URL) (*url.URL, error) {
	rel, err := url.Parse(ref)
	if err != nil {
		return nil, err
	}
	resolved := base.ResolveReference(rel)
	if !resolved.IsAbs() {
		return nil, fmt.Errorf("resolved URI %q is not absolute", ref)
	}
	resolved.Fragment = ""
	return resolved, nil
}

// parseEXTINFMicroseconds converts the verbatim EXTINF duration text into
// integer microseconds. Only positive decimal values exactly representable in
// microseconds are accepted: a fractional part longer than six digits is
// rejected unless every digit after the sixth is zero. No floating-point
// rounding is ever performed.
func parseEXTINFMicroseconds(text string) (int64, error) {
	if text == "" {
		return 0, errors.New("empty duration")
	}
	body := text
	negative := false
	if body[0] == '-' {
		negative = true
		body = body[1:]
	}

	intPart, fracPart, hasDot := strings.Cut(body, ".")
	if intPart == "" || (hasDot && fracPart == "") {
		return 0, fmt.Errorf("malformed decimal duration %q", text)
	}
	for _, ch := range []byte(intPart) {
		if ch < '0' || ch > '9' {
			return 0, fmt.Errorf("malformed decimal duration %q", text)
		}
	}
	if hasDot {
		for _, ch := range []byte(fracPart) {
			if ch < '0' || ch > '9' {
				return 0, fmt.Errorf("malformed decimal duration %q", text)
			}
		}
		if len(fracPart) > 6 {
			for _, ch := range []byte(fracPart[6:]) {
				if ch != '0' {
					return 0, fmt.Errorf("duration %q has sub-microsecond precision", text)
				}
			}
			fracPart = fracPart[:6]
		}
		fracPart = fracPart + strings.Repeat("0", 6-len(fracPart))
	} else {
		fracPart = "000000"
	}

	whole, err := strconv.ParseInt(intPart, 10, 64)
	if err != nil {
		return 0, fmt.Errorf("duration %q out of range: %w", text, err)
	}
	frac, err := strconv.ParseInt(fracPart, 10, 64)
	if err != nil {
		return 0, fmt.Errorf("duration %q out of range: %w", text, err)
	}
	if whole > (1<<63-1)/microsecondsPerSecond {
		return 0, fmt.Errorf("duration %q out of range", text)
	}
	micros := whole*microsecondsPerSecond + frac
	if negative {
		micros = -micros
	}
	if micros <= 0 {
		return 0, fmt.Errorf("duration %q must be positive", text)
	}
	return micros, nil
}
