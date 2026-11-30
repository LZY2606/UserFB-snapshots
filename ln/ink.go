package ln

import (
	"errors"
	"math"
	"sort"
)

// InkStyle describes the ink appearance of one source path.
//
// Width is the pixel stroke width and must be > 0. Gap is the extra white
// margin reserved around a nearer stroke when it crosses a farther one, and
// must be >= 0. DashOn == DashOff == 0 selects a solid line; otherwise both
// must be > 0 and give the on/off dash lengths measured in accumulated
// pixel arc length s. Phase shifts the dash grid and may be negative.
type InkStyle struct {
	ID      uint64
	Width   float64
	Gap     float64
	DashOn  float64
	DashOff float64
	Phase   float64
}

// InkStyleFunc returns the style for path pathIndex of the top-level shape
// shapeIndex (the shape's slot in Scene.Shapes and the path's slot in
// Shape.Paths).
type InkStyleFunc func(shapeIndex, pathIndex int) (InkStyle, error)

// InkSegment is one drawable fragment produced by RenderInk. Points are pixel
// coordinates; StartS/EndS are the accumulated pixel arc lengths along the
// complete source path, counting parts removed by clipping, occlusion and
// dashing. Fragments sharing coordinates but carrying different IDs are never
// merged.
type InkSegment struct {
	ID     uint64
	Width  float64
	Gap    float64
	StartS float64
	EndS   float64
	Points []Vector
}

// InkSegments is a sorted set of ink fragments, ordered by ID then StartS.
type InkSegments []InkSegment

const (
	inkDepthTol = 1e-10
	inkMinLen   = 1e-12
)

// RenderInk renders styled ink with the same LookAt/Perspective camera
// construction as Render and delegates to RenderInkWithMatrix.
func (s *Scene) RenderInk(eye, center, up Vector, width, height, fovy, near, far, step float64, style InkStyleFunc) (InkSegments, error) {
	aspect := width / height
	matrix := LookAt(eye, center, up)
	matrix = matrix.Perspective(fovy, aspect, near, far)
	return s.RenderInkWithMatrix(matrix, eye, width, height, step, style)
}

// RenderInkWithMatrix runs the full ink pipeline: solid-occlusion sampling,
// continuous homogeneous frustum clipping, arc-length accounting, dash
// expansion, freezing of candidate ink, and analytic crossing knock-out.
func (s *Scene) RenderInkWithMatrix(matrix Matrix, eye Vector, width, height, step float64, style InkStyleFunc) (InkSegments, error) {
	s.Compile()

	// Resolve and validate every style before any geometry is produced so an
	// error never publishes partial results.
	type styledPath struct {
		shape, path int
		p           Path
		st          InkStyle
	}
	var styled []styledPath
	seenIDs := map[uint64]bool{}
	for si, shape := range s.Shapes {
		paths := shape.Paths()
		for pi, p := range paths {
			if len(p) < 2 {
				continue
			}
			st, err := style(si, pi)
			if err != nil {
				return nil, err
			}
			if err := validateStyle(st); err != nil {
				return nil, err
			}
			if seenIDs[st.ID] {
				return nil, errors.New("ln: ink style IDs must be unique and non-zero")
			}
			seenIDs[st.ID] = true
			for _, v := range p {
				if !finiteVector(v) {
					return nil, errors.New("ln: source path contains non-finite coordinates")
				}
			}
			styled = append(styled, styledPath{si, pi, p, st})
		}
	}

	var candidates []*inkCandidate
	for _, sp := range styled {
		cs, err := buildCandidates(s, matrix, eye, width, height, step, sp.shape, sp.path, sp.p, sp.st)
		if err != nil {
			return nil, err
		}
		candidates = append(candidates, cs...)
	}

	// Freeze the candidate set: every crossing comparison below reads these
	// same segments, so a fragment that is itself knocked out still takes part
	// in all other comparisons.
	frozen := make([]inkCandidate, len(candidates))
	for i, c := range candidates {
		frozen[i] = *c
	}

	deletions := make([][]sInterval, len(frozen))
	for i := range frozen {
		for j := range frozen {
			if i == j || frozen[i].id == frozen[j].id {
				continue
			}
			iv := capsuleDeletions(&frozen[i], &frozen[j])
			if len(iv) > 0 {
				deletions[j] = append(deletions[j], iv...)
			}
		}
	}

	var result InkSegments
	for j, c := range frozen {
		pieces := cutCandidate(&c, unionIntervals(deletions[j]))
		for _, pts := range pieces {
			if len(pts) < 2 {
				continue
			}
			seg := InkSegment{
				ID:     c.id,
				Width:  c.width,
				Gap:    c.gap,
				StartS: pts[0].s,
				EndS:   pts[len(pts)-1].s,
				Points: make([]Vector, len(pts)),
			}
			for k, v := range pts {
				seg.Points[k] = v.pix
			}
			result = append(result, seg)
		}
	}

	sort.SliceStable(result, func(i, j int) bool {
		if result[i].ID != result[j].ID {
			return result[i].ID < result[j].ID
		}
		if result[i].StartS != result[j].StartS {
			return result[i].StartS < result[j].StartS
		}
		return result[i].EndS < result[j].EndS
	})
	return result, nil
}

func validateStyle(st InkStyle) error {
	switch {
	case st.ID == 0:
		return errors.New("ln: ink style ID must be non-zero")
	case !isFinite(st.Width) || st.Width <= 0:
		return errors.New("ln: ink Width must be > 0")
	case !isFinite(st.Gap) || st.Gap < 0:
		return errors.New("ln: ink Gap must be >= 0")
	case !isFinite(st.DashOn) || !isFinite(st.DashOff) || !isFinite(st.Phase):
		return errors.New("ln: ink dash parameters must be finite")
	case (st.DashOn == 0) != (st.DashOff == 0):
		return errors.New("ln: dash lengths must both be zero or both be positive")
	case st.DashOn < 0 || st.DashOff < 0:
		return errors.New("ln: dash lengths must be non-negative")
	}
	return nil
}

func isFinite(x float64) bool {
	return !math.IsNaN(x) && !math.IsInf(x, 0)
}

func finiteVector(v Vector) bool {
	return isFinite(v.X) && isFinite(v.Y) && isFinite(v.Z)
}

// inkV is a candidate vertex: pixel position, NDC depth and the accumulated
// source arc length s.
type inkV struct {
	pix Vector
	z   float64
	s   float64
}

type inkCandidate struct {
	id          uint64
	width, gap  float64
	shape, path int
	pts         []inkV
}

// mulH returns the raw homogeneous clip coordinates (x, y, z, w).
func mulH(m Matrix, v Vector) (x, y, z, w float64) {
	x = m.x00*v.X + m.x01*v.Y + m.x02*v.Z + m.x03
	y = m.x10*v.X + m.x11*v.Y + m.x12*v.Z + m.x13
	z = m.x20*v.X + m.x21*v.Y + m.x22*v.Z + m.x23
	w = m.x30*v.X + m.x31*v.Y + m.x32*v.Z + m.x33
	return
}

// buildCandidates turns one source path into frozen ink candidates.
func buildCandidates(s *Scene, matrix Matrix, eye Vector, width, height, step float64, shapeIdx, pathIdx int, p Path, st InkStyle) ([]*inkCandidate, error) {
	samples := p
	if step > 0 {
		samples = p.Chop(step)
	}

	type sv struct {
		world          Vector
		hx, hy, hz, hw float64
		pix            Vector
		z              float64
		s              float64
	}
	vs := make([]sv, len(samples))
	for i, v := range samples {
		hx, hy, hz, hw := mulH(matrix, v)
		if !isFinite(hx) || !isFinite(hy) || !isFinite(hz) || !isFinite(hw) || hw <= 0 {
			return nil, errors.New("ln: source vertex must have finite clip coordinates with w > 0")
		}
		ndc := Vector{hx / hw, hy / hw, hz / hw}
		vs[i] = sv{
			world: v,
			hx:    hx, hy: hy, hz: hz, hw: hw,
			pix: Vector{(ndc.X + 1) * width / 2, (ndc.Y + 1) * height / 2, 0},
			z:   ndc.Z,
		}
	}
	// s accumulates pixel arc length over the whole sampled source path;
	// zero-length projected edges consume no length.
	for i := 1; i < len(vs); i++ {
		vs[i].s = vs[i-1].s + vs[i].pix.Distance(vs[i-1].pix)
	}

	// Solid occlusion: an edge survives only when both sampled endpoints are
	// visible, mirroring the original per-point visibility sampling.
	kept := make([]bool, len(vs)-1)
	for i := 0; i+1 < len(vs); i++ {
		kept[i] = s.Visible(eye, vs[i].world) && s.Visible(eye, vs[i+1].world)
	}

	viewportPoint := func(hx, hy, hz, hw float64) (Vector, float64) {
		ndc := Vector{hx / hw, hy / hw, hz / hw}
		return Vector{(ndc.X + 1) * width / 2, (ndc.Y + 1) * height / 2, 0}, ndc.Z
	}

	// Continuous clipping against the six homogeneous frustum planes, applied
	// per visible edge so the source parameter s is preserved at every cut.
	var fragments [][]inkV
	var cur []inkV
	flush := func() {
		if len(cur) >= 2 {
			fragments = append(fragments, cur)
		}
		cur = nil
	}
	for i := 0; i+1 < len(vs); i++ {
		if !kept[i] {
			flush()
			continue
		}
		a, b := vs[i], vs[i+1]
		lo, hi, ok := clipEdgeHomogeneous(a.hx, a.hy, a.hz, a.hw, b.hx, b.hy, b.hz, b.hw)
		if !ok {
			flush()
			continue
		}
		mkPoint := func(t float64) inkV {
			hx := a.hx + t*(b.hx-a.hx)
			hy := a.hy + t*(b.hy-a.hy)
			hz := a.hz + t*(b.hz-a.hz)
			hw := a.hw + t*(b.hw-a.hw)
			pix, z := viewportPoint(hx, hy, hz, hw)
			// s is pixel arc length: recover the straight-segment parameter of
			// the clipped point rather than reusing homogeneous t.
			ss := a.s
			if d := b.pix.Sub(a.pix); d.LengthSquared() > 0 {
				u := pix.Sub(a.pix).Dot(d) / d.LengthSquared()
				if u < 0 {
					u = 0
				} else if u > 1 {
					u = 1
				}
				ss = a.s + u*(b.s-a.s)
			}
			return inkV{pix: pix, z: z, s: ss}
		}
		p0, p1 := mkPoint(lo), mkPoint(hi)
		if p1.s-p0.s <= inkMinLen {
			flush()
			continue
		}
		if len(cur) == 0 {
			cur = []inkV{p0, p1}
		} else if lo == 0 && cur[len(cur)-1].s == p0.s {
			cur = append(cur, p1)
		} else {
			flush()
			cur = []inkV{p0, p1}
		}
	}
	flush()

	// Expand real ink (solid coverage or dash grid) on each clipped fragment.
	var out []*inkCandidate
	dashed := st.DashOn > 0 || st.DashOff > 0
	for _, frag := range fragments {
		var inkEdges [][2]inkV
		for i := 0; i+1 < len(frag); i++ {
			a, b := frag[i], frag[i+1]
			if b.s-a.s <= inkMinLen {
				continue
			}
			if !dashed {
				inkEdges = append(inkEdges, [2]inkV{a, b})
				continue
			}
			for _, iv := range dashIntervals(a.s, b.s, st.DashOn, st.DashOff, st.Phase) {
				inkEdges = append(inkEdges, [2]inkV{pointAtS(a, b, iv.lo), pointAtS(a, b, iv.hi)})
			}
		}
		// Join ink edges that are s-continuous on this source path.
		for _, e := range inkEdges {
			if len(out) > 0 {
				last := out[len(out)-1]
				if last.path == pathIdx && last.shape == shapeIdx && last.pts[len(last.pts)-1].s == e[0].s {
					last.pts = append(last.pts, e[1])
					continue
				}
			}
			out = append(out, &inkCandidate{
				id: st.ID, width: st.Width, gap: st.Gap,
				shape: shapeIdx, path: pathIdx,
				pts: []inkV{e[0], e[1]},
			})
		}
	}
	return out, nil
}

// clipEdgeHomogeneous intersects a homogeneous line segment with
// -w <= x,y,z <= w (w > 0 at the endpoints) and returns the surviving
// parameter interval.
func clipEdgeHomogeneous(ax, ay, az, aw, bx, by, bz, bw float64) (lo, hi float64, ok bool) {
	lo, hi = 0, 1
	g := func(x, y, z, w float64) [6]float64 {
		return [6]float64{x + w, w - x, y + w, w - y, z + w, w - z}
	}
	g0 := g(ax, ay, az, aw)
	g1 := g(bx, by, bz, bw)
	const eps = 1e-15
	for k := 0; k < 6; k++ {
		d := g1[k] - g0[k]
		if math.Abs(d) <= eps {
			if g0[k] < 0 {
				return 0, 0, false
			}
			continue
		}
		t := -g0[k] / d
		if d < 0 {
			if t < hi {
				hi = t
			}
		} else {
			if t > lo {
				lo = t
			}
		}
		if lo > hi {
			return 0, 0, false
		}
	}
	if hi-lo <= inkMinLen {
		return 0, 0, false
	}
	if lo < 0 {
		lo = 0
	}
	if hi > 1 {
		hi = 1
	}
	return lo, hi, lo <= hi
}

// pointAtS interpolates a vertex at arc length s along the straight screen
// edge a->b; NDC depth is linear along the screen segment.
func pointAtS(a, b inkV, s float64) inkV {
	u := (s - a.s) / (b.s - a.s)
	if u < 0 {
		u = 0
	} else if u > 1 {
		u = 1
	}
	return inkV{
		pix: a.pix.Add(b.pix.Sub(a.pix).MulScalar(u)),
		z:   a.z + u*(b.z-a.z),
		s:   s,
	}
}

type sInterval struct{ lo, hi float64 }

// dashIntervals returns the inked s sub-intervals of [s0, s1]. Ink is present
// where mod(s+phase, on+off) is in [0, on). The grid is global to the source
// path, so detours, clipping and occlusion never restart the phase.
func dashIntervals(s0, s1, on, off, phase float64) []sInterval {
	period := on + off
	boundaries := map[float64]struct{}{}
	add := func(s float64) {
		if s > s0+inkMinLen && s < s1-inkMinLen {
			boundaries[s] = struct{}{}
		}
	}
	k0 := math.Floor((s0+phase)/period) - 1
	k1 := math.Ceil((s1+phase)/period) + 1
	for k := k0; k <= k1; k++ {
		add(k*period - phase)      // ink starts
		add(k*period - phase + on) // ink ends
	}
	var cuts []float64
	for s := range boundaries {
		cuts = append(cuts, s)
	}
	sort.Float64s(cuts)

	var result []sInterval
	prev := s0
	inked := func(s float64) bool {
		r := math.Mod(s+phase, period)
		if r < 0 {
			r += period
		}
		return r >= 0 && r < on
	}
	emit := func(lo, hi float64) {
		if hi-lo > inkMinLen && inked((lo+hi)/2) {
			result = append(result, sInterval{lo, hi})
		}
	}
	for _, c := range cuts {
		emit(prev, c)
		prev = c
	}
	emit(prev, s1)
	return result
}

// capsuleDeletions analytically finds the s intervals of target B that must
// be erased because near segment A's capsule (width, gap and round caps)
// covers B while A is no farther than B.
func capsuleDeletions(a, b *inkCandidate) []sInterval {
	rA := a.width/2 + a.gap
	rB := b.width / 2
	radius := rA + rB
	radius2 := radius * radius

	var result []sInterval
	for j := 0; j+1 < len(b.pts); j++ {
		b0, b1 := b.pts[j], b.pts[j+1]
		edgeLen := b1.s - b0.s
		if edgeLen <= inkMinLen {
			continue
		}
		v := b1.pix.Sub(b0.pix)
		for i := 0; i+1 < len(a.pts); i++ {
			a0, a1 := a.pts[i], a.pts[i+1]
			dA := a1.pix.Sub(a0.pix)
			la2 := dA.LengthSquared()
			if la2 <= inkMinLen {
				continue
			}
			// Foot parameter lambda(t) = (g0 + gd*t) / |dA|^2, clamped to
			// [0,1]; the clamp roots split the edge into at most three
			// constant/linear-foot regions.
			g0 := b0.pix.Sub(a0.pix).Dot(dA)
			g1 := b1.pix.Sub(a0.pix).Dot(dA)
			gd := g1 - g0
			var cuts []float64
			if math.Abs(gd) > inkMinLen {
				if t := -g0 / gd; t > 0 && t < 1 {
					cuts = append(cuts, t)
				}
				if t := (la2 - g0) / gd; t > 0 && t < 1 {
					cuts = append(cuts, t)
				}
				sort.Float64s(cuts)
			}
			pieces := [][2]float64{{0, 1}}
			if len(cuts) > 0 {
				pieces = nil
				prev := 0.0
				for _, c := range cuts {
					pieces = append(pieces, [2]float64{prev, c})
					prev = c
				}
				pieces = append(pieces, [2]float64{prev, 1})
			}
			for _, pc := range pieces {
				tm := (pc[0] + pc[1]) / 2
				lambda := (g0 + gd*tm) / la2
				// Coverage: squared distance to the (clamped) foot on A.
				var q0, q1 Vector
				switch {
				case lambda <= 0:
					q0 = b0.pix.Sub(a0.pix)
					q1 = v
				case lambda >= 1:
					q0 = b0.pix.Sub(a1.pix)
					q1 = v
				default:
					c1 := dA.MulScalar(gd / la2)
					c0 := a0.pix.Add(dA.MulScalar(g0 / la2))
					q0 = b0.pix.Sub(c0)
					q1 = v.Sub(c1)
				}
				qa := q1.Dot(q1)
				qb := 2 * q0.Dot(q1)
				qc := q0.Dot(q0) - radius2
				cl, ch, covered := solveQuadLE(qa, qb, qc, pc[0], pc[1])
				if !covered {
					continue
				}
				// Depth: z of the foot on A and z of B's centerline are both
				// linear in t within this region.
				deltaAt := func(t float64) float64 {
					lam := (g0 + gd*t) / la2
					if lam < 0 {
						lam = 0
					} else if lam > 1 {
						lam = 1
					}
					za := a0.z + lam*(a1.z-a0.z)
					zb := b0.z + t*(b1.z-b0.z)
					return za - zb
				}
				d0 := deltaAt(cl)
				d1 := deltaAt(ch)
				alpha := d1 - d0
				beta := d0 - alpha*cl
				// Smaller ID wins the |depth| <= 1e-10 tie band.
				threshold := -inkDepthTol
				if a.id < b.id {
					threshold = inkDepthTol
				}
				dl, dh, won := solveLinearLE(alpha, beta-threshold, cl, ch)
				if !won {
					continue
				}
				if dh-dl > inkMinLen {
					result = append(result, sInterval{
						b0.s + dl*edgeLen,
						b0.s + dh*edgeLen,
					})
				}
			}
		}
	}
	return result
}

// solveQuadLE returns the sub-interval of [lo,hi] where a t^2+b t+c <= 0.
// The geometry here always has a >= 0, so the solution is a single interval.
func solveQuadLE(a, b, c, lo, hi float64) (float64, float64, bool) {
	const eps = 1e-18
	if math.Abs(a) <= eps {
		return solveLinearLE(b, c, lo, hi)
	}
	disc := b*b - 4*a*c
	if disc < 0 {
		if a > 0 {
			return 0, 0, false
		}
		return lo, hi, true
	}
	if disc == 0 {
		// Tangency: the <= 0 set is a single zero-length point, which carries
		// no ink area and therefore produces no deletion interval.
		return 0, 0, false
	}
	sd := math.Sqrt(disc)
	q := -0.5 * (b + math.Copysign(sd, b))
	r1 := q / a
	r2 := c / q
	if r1 > r2 {
		r1, r2 = r2, r1
	}
	if a < 0 {
		// Convex-down parabola <= 0 outside the roots: report the covered
		// part touching the requested window.
		if c <= 0 {
			return lo, hi, true
		}
		return 0, 0, false
	}
	cl := math.Max(lo, r1)
	ch := math.Min(hi, r2)
	if ch < cl {
		return 0, 0, false
	}
	return cl, ch, true
}

// solveLinearLE returns the sub-interval of [lo,hi] where a t+b <= 0.
func solveLinearLE(a, b, lo, hi float64) (float64, float64, bool) {
	const eps = 1e-18
	if math.Abs(a) <= eps {
		if b <= 0 {
			return lo, hi, true
		}
		return 0, 0, false
	}
	t := -b / a
	if a > 0 {
		if t <= lo {
			return 0, 0, false
		}
		return lo, math.Min(hi, t), true
	}
	if t >= hi {
		return 0, 0, false
	}
	return math.Max(lo, t), hi, true
}

func unionIntervals(iv []sInterval) []sInterval {
	if len(iv) == 0 {
		return nil
	}
	sort.Slice(iv, func(i, j int) bool { return iv[i].lo < iv[j].lo })
	merged := []sInterval{iv[0]}
	for _, x := range iv[1:] {
		last := &merged[len(merged)-1]
		if x.lo <= last.hi+inkMinLen {
			if x.hi > last.hi {
				last.hi = x.hi
			}
		} else {
			merged = append(merged, x)
		}
	}
	return merged
}

// cutCandidate removes the union of deletion intervals (given in source s)
// and returns the remaining positive-length polylines, joining pieces only
// across s-continuous vertices of this one candidate.
func cutCandidate(c *inkCandidate, deletions []sInterval) [][]inkV {
	var pieces [][]inkV
	var cur []inkV
	flush := func() {
		if len(cur) >= 2 {
			pieces = append(pieces, cur)
		}
		cur = nil
	}
	for i := 0; i+1 < len(c.pts); i++ {
		a, b := c.pts[i], c.pts[i+1]
		if b.s-a.s <= inkMinLen {
			continue
		}
		type span struct{ lo, hi float64 }
		var kept []span
		pos := a.s
		for _, d := range deletions {
			dl := math.Max(d.lo, a.s)
			dh := math.Min(d.hi, b.s)
			if dh <= dl {
				continue
			}
			if dl > pos+inkMinLen {
				kept = append(kept, span{pos, dl})
			}
			if dh > pos {
				pos = dh
			}
		}
		if pos < b.s-inkMinLen {
			kept = append(kept, span{pos, b.s})
		}
		for k, sp := range kept {
			p0 := pointAtS(a, b, sp.lo)
			p1 := pointAtS(a, b, sp.hi)
			if p1.s-p0.s <= inkMinLen {
				continue
			}
			if k == 0 && len(cur) > 0 && cur[len(cur)-1].s == p0.s {
				cur = append(cur, p1)
			} else {
				flush()
				cur = []inkV{p0, p1}
			}
		}
		if len(kept) == 0 {
			flush()
		}
	}
	flush()
	return pieces
}
