package m3u8

/*
 Part of M3U8 parser & generator library.
 This file implements alignment of several media playlists onto one
 absolute program clock and cutting synchronized highlights out of
 them without downloading or re-encoding media.

 Copyright 2013-2019 The Project Developers.
 See the AUTHORS and LICENSE files at the top-level directory of this distribution
 and at https://github.com/grafov/m3u8/

 ॐ तारे तुत्तारे तुरे स्व
*/

import (
	"errors"
	"fmt"
	"math"
	"sort"
	"time"
)

// WallRange is a half-open absolute time interval [Start, End) on the
// program wall clock shared by every track of an aligned highlight.
type WallRange struct {
	Start time.Time
	End   time.Time
}

// wall clock bounds accepted for the origin, cuts and anchors.
const (
	wallMinYear = 1970
	wallMaxYear = 2100
)

// alignedSeg is a source media segment pinned to the absolute clock.
type alignedSeg struct {
	seg      *MediaSegment
	start    int64 // nanoseconds since the Unix epoch, inclusive
	end      int64 // nanoseconds since the Unix epoch, exclusive
	durNs    int64
	effMap   *Map // initialization section in effect for this segment
	playback int  // index in playback order
}

// checkWallTime verifies an absolute time stays inside the supported
// 1970-2100 window.
func checkWallTime(t time.Time, what string) error {
	if y := t.UTC().Year(); y < wallMinYear || y > wallMaxYear {
		return fmt.Errorf("%s %s is outside %d-%d", what, t.UTC().Format(DATETIME), wallMinYear, wallMaxYear)
	}
	return nil
}

// wallToNs converts an absolute time to nanoseconds since the Unix
// epoch. Callers must bound the time with checkWallTime first, so the
// conversion cannot overflow.
func wallToNs(t time.Time) int64 {
	return t.Unix()*1e9 + int64(t.Nanosecond())
}

// durationToNs converts a segment duration in seconds to nanoseconds
// following the math.Round(seconds*1e9) rule. Durations must be
// positive and finite.
func durationToNs(seconds float64) (int64, error) {
	if seconds <= 0 || math.IsNaN(seconds) || math.IsInf(seconds, 0) {
		return 0, fmt.Errorf("segment duration %v is not positive and finite", seconds)
	}
	ns := math.Round(seconds * 1e9)
	if ns <= 0 || ns > math.MaxInt64 {
		return 0, fmt.Errorf("segment duration %v does not fit nanoseconds", seconds)
	}
	return int64(ns), nil
}

// addNs adds two nanosecond quantities with overflow detection.
func addNs(a, b int64) (int64, error) {
	if (b > 0 && a > math.MaxInt64-b) || (b < 0 && a < math.MinInt64-b) {
		return 0, fmt.Errorf("nanosecond accumulation overflows: %d + %d", a, b)
	}
	return a + b, nil
}

// rejectUnsupported refuses playlist features the aligned cutter does
// not handle: encryption, SCTE cues, custom tags and I-frame-only
// playlists.
func rejectUnsupported(name string, p *MediaPlaylist, segs []*MediaSegment) error {
	if p.Iframe {
		return fmt.Errorf("track %q: I-frame-only playlists are not supported", name)
	}
	if p.Key != nil {
		return fmt.Errorf("track %q: EXT-X-KEY encryption is not supported", name)
	}
	if p.WV != nil {
		return fmt.Errorf("track %q: Widevine encryption metadata is not supported", name)
	}
	if len(p.Custom) > 0 {
		return fmt.Errorf("track %q: custom playlist tags are not supported", name)
	}
	for i, seg := range segs {
		if seg == nil {
			return fmt.Errorf("track %q: nil segment at playback position %d", name, i)
		}
		if seg.Key != nil {
			return fmt.Errorf("track %q: EXT-X-KEY encryption is not supported (segment %q)", name, seg.URI)
		}
		if seg.SCTE != nil {
			return fmt.Errorf("track %q: SCTE-35 cues are not supported (segment %q)", name, seg.URI)
		}
		if len(seg.Custom) > 0 {
			return fmt.Errorf("track %q: custom segment tags are not supported (segment %q)", name, seg.URI)
		}
	}
	return nil
}

// buildTimeline reconstructs the absolute clock of one track. The
// current ring window is read in playback order; every discontinuity
// opens a new clock period which must carry at least one
// PROGRAM-DATE-TIME anchor. Anchors are projected backwards and
// forwards over segment durations and must agree with each other at
// nanosecond precision. Anchors are never borrowed across a
// discontinuity.
func buildTimeline(name string, p *MediaPlaylist) ([]alignedSeg, error) {
	segs := p.GetAllSegments()
	if len(segs) == 0 {
		return nil, fmt.Errorf("track %q: playlist has no segments", name)
	}
	if err := rejectUnsupported(name, p, segs); err != nil {
		return nil, err
	}

	n := len(segs)
	durs := make([]int64, n)
	for i, seg := range segs {
		ns, err := durationToNs(seg.Duration)
		if err != nil {
			return nil, fmt.Errorf("track %q: segment %q: %v", name, seg.URI, err)
		}
		durs[i] = ns
	}

	// Split playback order into clock periods at discontinuities and
	// resolve every period from its own anchors.
	starts := make([]int64, n)
	periodStart := 0
	for periodEnd := 0; periodEnd <= n; periodEnd++ {
		if periodEnd < n && (periodEnd == 0 || !segs[periodEnd].Discontinuity) {
			continue
		}
		// Period is segs[periodStart:periodEnd].
		anchors := make([]int, 0, periodEnd-periodStart)
		for i := periodStart; i < periodEnd; i++ {
			if !segs[i].ProgramDateTime.IsZero() {
				anchors = append(anchors, i)
			}
		}
		if len(anchors) == 0 {
			return nil, fmt.Errorf("track %q: clock period starting at segment %q has no PROGRAM-DATE-TIME anchor", name, segs[periodStart].URI)
		}
		anchorNs := make([]int64, len(anchors))
		for k, a := range anchors {
			if err := checkWallTime(segs[a].ProgramDateTime, fmt.Sprintf("track %q anchor", name)); err != nil {
				return nil, err
			}
			anchorNs[k] = wallToNs(segs[a].ProgramDateTime)
		}
		base := anchors[0]
		starts[base] = anchorNs[0]
		var err error
		for i := base - 1; i >= periodStart; i-- {
			if starts[i], err = addNs(starts[i+1], -durs[i]); err != nil {
				return nil, fmt.Errorf("track %q: %v", name, err)
			}
		}
		for i := base + 1; i < periodEnd; i++ {
			if starts[i], err = addNs(starts[i-1], durs[i-1]); err != nil {
				return nil, fmt.Errorf("track %q: %v", name, err)
			}
		}
		// Every other anchor of the period must agree with the
		// durations exactly, nanosecond for nanosecond.
		for k := 1; k < len(anchors); k++ {
			if starts[anchors[k]] != anchorNs[k] {
				return nil, fmt.Errorf("track %q: conflicting PROGRAM-DATE-TIME anchors at segment %q: got %s, durations imply %s",
					name, segs[anchors[k]].URI,
					time.Unix(0, anchorNs[k]).UTC().Format(DATETIME),
					time.Unix(0, starts[anchors[k]]).UTC().Format(DATETIME))
			}
		}
		periodStart = periodEnd
	}

	// Pin segments to the clock and compute the initialization
	// section in effect for each of them. A map stays in effect until
	// the next one; it never switches back to none.
	out := make([]alignedSeg, n)
	effMap := p.Map
	for i, seg := range segs {
		if seg.Map != nil {
			effMap = seg.Map
		}
		end, err := addNs(starts[i], durs[i])
		if err != nil {
			return nil, fmt.Errorf("track %q: %v", name, err)
		}
		if err := checkWallTime(time.Unix(0, starts[i]).UTC(), fmt.Sprintf("track %q segment start", name)); err != nil {
			return nil, err
		}
		if err := checkWallTime(time.Unix(0, end).UTC(), fmt.Sprintf("track %q segment end", name)); err != nil {
			return nil, err
		}
		out[i] = alignedSeg{seg: seg, start: starts[i], end: end, durNs: durs[i], effMap: effMap, playback: i}
	}
	return out, nil
}

// findChain locates the unique continuous chain of complete segments
// covering the half-open cut [cs, ce) in playback order. Cut edges
// must coincide with segment boundaries, the chain must not have gaps
// or overlaps, and no other clock period may cover any time inside
// the cut.
func findChain(timeline []alignedSeg, cs, ce int64) (int, int, error) {
	lo, hi := -1, -1
	for i, s := range timeline {
		if s.end <= cs || s.start >= ce {
			continue // no overlap with the open cut interior
		}
		if s.start < cs || s.end > ce {
			return 0, 0, fmt.Errorf("cut boundary does not fall on a segment boundary (segment covers %s..%s)",
				time.Unix(0, s.start).UTC().Format(DATETIME), time.Unix(0, s.end).UTC().Format(DATETIME))
		}
		if s.start == cs {
			if lo != -1 {
				return 0, 0, errors.New("cut start is covered by more than one clock period")
			}
			lo = i
		}
		if s.end == ce {
			if hi != -1 {
				return 0, 0, errors.New("cut end is covered by more than one clock period")
			}
			hi = i
		}
	}
	if lo == -1 {
		return 0, 0, fmt.Errorf("no segment starts at cut start %s", time.Unix(0, cs).UTC().Format(DATETIME))
	}
	if hi == -1 {
		return 0, 0, fmt.Errorf("no segment ends at cut end %s", time.Unix(0, ce).UTC().Format(DATETIME))
	}
	if hi < lo {
		return 0, 0, errors.New("cut boundaries are not connected by one continuous segment chain")
	}
	for i := lo; i < hi; i++ {
		if timeline[i].end != timeline[i+1].start {
			return 0, 0, fmt.Errorf("gap or overlap between consecutive segments at %s and %s",
				time.Unix(0, timeline[i].end).UTC().Format(DATETIME),
				time.Unix(0, timeline[i+1].start).UTC().Format(DATETIME))
		}
	}
	for i, s := range timeline {
		if i >= lo && i <= hi {
			continue
		}
		if s.end > cs && s.start < ce {
			return 0, 0, fmt.Errorf("time inside the cut is also covered by segment %q of another clock period", s.seg.URI)
		}
	}
	return lo, hi, nil
}

// AssembleAligned cuts every track of inputs along the same absolute
// wall-clock ranges and assembles one closed VOD highlight playlist
// per track. Cuts are applied in the given order and may repeat or
// run in reverse chronological order. Every cut edge must coincide
// with complete segment boundaries of every track; segments are
// referenced whole, never split. The returned playlists start at
// sequence number 0, share the same total duration, and carry a fresh
// continuous program clock starting at origin. The inputs and their
// encode caches are left untouched. On any failure the result is nil
// and the error names the track and the cut position.
func AssembleAligned(inputs map[string]*MediaPlaylist, cuts []WallRange, origin time.Time) (map[string]*MediaPlaylist, error) {
	if len(inputs) == 0 {
		return nil, errors.New("no input tracks")
	}
	if len(cuts) == 0 {
		return nil, errors.New("no cuts")
	}
	if err := checkWallTime(origin, "origin"); err != nil {
		return nil, err
	}
	cutNs := make([][2]int64, len(cuts))
	for i, c := range cuts {
		if err := checkWallTime(c.Start, fmt.Sprintf("cut #%d start", i)); err != nil {
			return nil, err
		}
		if err := checkWallTime(c.End, fmt.Sprintf("cut #%d end", i)); err != nil {
			return nil, err
		}
		if !c.Start.Before(c.End) {
			return nil, fmt.Errorf("cut #%d is empty or reversed: %s..%s", i,
				c.Start.UTC().Format(DATETIME), c.End.UTC().Format(DATETIME))
		}
		cutNs[i] = [2]int64{wallToNs(c.Start), wallToNs(c.End)}
	}

	names := make([]string, 0, len(inputs))
	for name := range inputs {
		if name == "" {
			return nil, errors.New("track name must not be empty")
		}
		if inputs[name] == nil {
			return nil, fmt.Errorf("track %q: nil playlist", name)
		}
		names = append(names, name)
	}
	sort.Strings(names)

	// Reconstruct every track's clock and match every cut before
	// building anything, so a failure never yields partial results.
	timelines := make(map[string][]alignedSeg, len(names))
	chains := make(map[string][][2]int, len(names))
	var totalNs int64
	for _, name := range names {
		timeline, err := buildTimeline(name, inputs[name])
		if err != nil {
			return nil, err
		}
		trackChains := make([][2]int, len(cuts))
		for i, c := range cuts {
			lo, hi, err := findChain(timeline, cutNs[i][0], cutNs[i][1])
			if err != nil {
				return nil, fmt.Errorf("track %q cut #%d [%s,%s): %v", name, i,
					c.Start.UTC().Format(DATETIME), c.End.UTC().Format(DATETIME), err)
			}
			trackChains[i] = [2]int{lo, hi}
		}
		timelines[name] = timeline
		chains[name] = trackChains
	}
	for i := range cuts {
		d, err := addNs(cutNs[i][1], -cutNs[i][0])
		if err != nil {
			return nil, err
		}
		if totalNs, err = addNs(totalNs, d); err != nil {
			return nil, fmt.Errorf("total highlight duration overflows: %v", err)
		}
	}
	if err := checkWallTime(origin.Add(time.Duration(totalNs)), "highlight end"); err != nil {
		return nil, err
	}

	result := make(map[string]*MediaPlaylist, len(names))
	for _, name := range names {
		timeline := timelines[name]
		total := 0
		for _, ch := range chains[name] {
			total += ch[1] - ch[0] + 1
		}
		out, err := NewMediaPlaylist(0, uint(total))
		if err != nil {
			return nil, fmt.Errorf("track %q: %v", name, err)
		}
		out.MediaType = VOD

		var (
			cumNs   int64
			prevIdx = -1
			first   = true
			hasMap  bool
			hasRang bool
			outMap  Map
			mapSet  bool
		)
		for ci := range cuts {
			lo, hi := chains[name][ci][0], chains[name][ci][1]
			for i := lo; i <= hi; i++ {
				src := timeline[i]
				seg := &MediaSegment{
					Title:           src.seg.Title,
					URI:             src.seg.URI,
					Duration:        src.seg.Duration,
					Limit:           src.seg.Limit,
					Offset:          src.seg.Offset,
					ProgramDateTime: origin.Add(time.Duration(cumNs)),
				}
				if src.seg.Limit > 0 {
					hasRang = true
				}
				// The first highlight segment never opens with a
				// discontinuity. Later segments carry one when the
				// source segment did or when it is not the direct
				// successor of the previously emitted segment.
				if !first && (src.seg.Discontinuity || src.playback != prevIdx+1) {
					seg.Discontinuity = true
				}
				// Re-declare the initialization section in effect
				// whenever it changes inside the highlight.
				if src.effMap != nil && (!mapSet || *src.effMap != outMap) {
					m := *src.effMap
					seg.Map = &m
					outMap = m
					mapSet = true
					hasMap = true
				}
				if err := out.AppendSegment(seg); err != nil {
					return nil, fmt.Errorf("track %q: %v", name, err)
				}
				cumNs += src.durNs
				prevIdx = src.playback
				first = false
			}
		}
		if hasMap {
			version(&out.ver, 5) // EXT-X-MAP requires protocol version 5
		} else if hasRang {
			version(&out.ver, 4) // EXT-X-BYTERANGE requires protocol version 4
		}
		out.Close()
		result[name] = out
	}
	return result, nil
}
