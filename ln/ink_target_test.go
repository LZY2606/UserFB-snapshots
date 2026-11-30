package ln

import (
	"errors"
	"math"
	"sort"
	"testing"

	"github.com/fogleman/ln/task_support/taskcheck"
)

// inkWire is a source of polylines that never occludes anything.
type inkWire struct{ p Paths }

func (w *inkWire) Compile()                      {}
func (w *inkWire) BoundingBox() Box              { return w.p.BoundingBox() }
func (w *inkWire) Contains(Vector, float64) bool { return false }
func (w *inkWire) Intersect(Ray) Hit             { return NoHit }
func (w *inkWire) Paths() Paths                  { return w.p }

const inkEps = 1e-9

func inkRender(t *testing.T, paths []Path, styles []InkStyle, step float64) InkSegments {
	t.Helper()
	sc := Scene{}
	for _, p := range paths {
		sc.Add(&inkWire{Paths{p}})
	}
	segs, err := sc.RenderInkWithMatrix(Identity(), Vector{0, 0, 3}, 100, 100, step,
		func(shapeIndex, pathIndex int) (InkStyle, error) { return styles[shapeIndex], nil })
	if err != nil {
		t.Fatal(err)
	}
	return segs
}

func inkByID(segs InkSegments, id uint64) []InkSegment {
	var out []InkSegment
	for _, s := range segs {
		if s.ID == id {
			out = append(out, s)
		}
	}
	return out
}

// TestInkPhase covers arc-length accounting, the global dash grid, negative
// phase, clipping detours, zero-length edges and solid coverage.
func TestInkPhase(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// solid line: one fragment covering the whole s domain [0,80].
		solid := inkRender(t, []Path{{{-0.8, 0, 0}, {0.8, 0, 0}}},
			[]InkStyle{{ID: 1, Width: 2}}, 0)
		s1 := inkByID(solid, 1)
		c.Check(len(s1) == 1, "solid line yields one fragment, got %d", len(s1))
		c.Check(math.Abs(s1[0].StartS) < inkEps && math.Abs(s1[0].EndS-80) < inkEps,
			"solid covers full s domain [0,80], got [%v,%v]", s1[0].StartS, s1[0].EndS)

		// dashed 10/10, phase 0: bands [0,10] [20,30] [40,50] [60,70].
		dashed := inkRender(t, []Path{{{-0.8, 0, 0}, {0.8, 0, 0}}},
			[]InkStyle{{ID: 2, Width: 2, DashOn: 10, DashOff: 10}}, 0)
		d := inkByID(dashed, 2)
		want := [][2]float64{{0, 10}, {20, 30}, {40, 50}, {60, 70}}
		c.Check(len(d) == len(want), "phase 0 produces %d dash bands, got %d", len(want), len(d))
		for i, iv := range want {
			if i < len(d) {
				c.Check(math.Abs(d[i].StartS-iv[0]) < inkEps && math.Abs(d[i].EndS-iv[1]) < inkEps,
					"band %d bounds [%v,%v], got [%v,%v]", i, iv[0], iv[1], d[i].StartS, d[i].EndS)
			}
		}

		// negative phase: grid shifts, period on+off.
		neg := inkRender(t, []Path{{{-0.8, 0, 0}, {0.8, 0, 0}}},
			[]InkStyle{{ID: 3, Width: 2, DashOn: 10, DashOff: 10, Phase: -5}}, 0)
		n := inkByID(neg, 3)
		wantNeg := [][2]float64{{5, 15}, {25, 35}, {45, 55}, {65, 75}}
		c.Check(len(n) == len(wantNeg), "negative phase produces %d bands, got %d", len(wantNeg), len(n))
		for i, iv := range wantNeg {
			if i < len(n) {
				c.Check(math.Abs(n[i].StartS-iv[0]) < inkEps && math.Abs(n[i].EndS-iv[1]) < inkEps,
					"neg band %d [%v,%v], got [%v,%v]", i, iv[0], iv[1], n[i].StartS, n[i].EndS)
			}
		}
		// phase shift by a whole period reproduces the original grid.
		period := inkRender(t, []Path{{{-0.8, 0, 0}, {0.8, 0, 0}}},
			[]InkStyle{{ID: 4, Width: 2, DashOn: 10, DashOff: 10, Phase: -20}}, 0)
		p4 := inkByID(period, 4)
		c.Check(len(p4) == len(d), "full-period phase shift keeps band count")
		if len(p4) == len(d) {
			c.Check(math.Abs(p4[0].StartS-d[0].StartS) < inkEps, "full-period phase shift restarts nothing")
		}

		// viewport detour: the line runs past both NDC sides. Clipped parts
		// still count toward s, and dash bands stay on the global grid.
		longLine := inkRender(t, []Path{{{-2.5, 0, 0}, {2.5, 0, 0}}},
			[]InkStyle{{ID: 5, Width: 2, DashOn: 25, DashOff: 25}}, 0)
		lo := inkByID(longLine, 5)
		c.Check(len(lo) >= 2, "clipped dashed line yields several bands, got %d", len(lo))
		c.Check(math.Abs(lo[0].StartS-100) < 1e-7,
			"clipped-away length is counted: visible s starts at 75, first ink band at 100, got %v", lo[0].StartS)
		for _, s := range lo {
			r0 := math.Mod(s.StartS, 50)
			r1 := math.Mod(s.EndS, 50)
			grid0 := math.Abs(r0) < 1e-7 || math.Abs(r0-25) < 1e-7
			grid1 := math.Abs(r1) < 1e-7 || math.Abs(r1-25) < 1e-7
			c.Check(grid0 && grid1, "band [%v,%v] still lies on the global dash grid", s.StartS, s.EndS)
			for _, v := range s.Points {
				c.Check(v.X >= -1e-7 && v.X <= 100+1e-7, "clipped pixel inside viewport, got %v", v.X)
			}
		}

		// zero-length source edge consumes no arc length.
		fold := inkRender(t, []Path{{{-0.8, 0, 0}, {-0.8, 0, 0}, {0.8, 0, 0}}},
			[]InkStyle{{ID: 6, Width: 2}}, 0)
		f := inkByID(fold, 6)
		c.Check(len(f) == 1 && math.Abs(f[0].EndS-80) < inkEps,
			"zero-length edge adds no length, got %v", f)
	})
}

// TestInkCrossing exercises analytic capsule coverage with the continuous
// depth inequality, dashing, tie rules, freeze semantics and invariances.
func TestInkCrossing(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// reference solid crossing: far horizontal z=.5, near vertical z=0,
		// Width=2 Gap=3 -> erase radius 5 around the near centerline.
		far := Path{{-0.8, 0, 0.5}, {0.8, 0, 0.5}}
		near := Path{{0, -0.8, 0}, {0, 0.8, 0}}
		styles := []InkStyle{{ID: 1, Width: 2, Gap: 3}, {ID: 2, Width: 2, Gap: 3}}
		segs := inkRender(t, []Path{far, near}, styles, 0)
		fs := inkByID(segs, 1)
		c.Check(len(fs) == 2, "far line split into two fragments, got %d", len(fs))
		if len(fs) == 2 {
			c.Check(math.Abs(fs[0].EndS-35) < 1e-7 && math.Abs(fs[1].StartS-45) < 1e-7,
				"far line keeps x<=45 and x>=55 (s cuts 35/45), got %v %v", fs[0].EndS, fs[1].StartS)
			c.Check(math.Abs(fs[0].Points[len(fs[0].Points)-1].X-45) < 1e-7 &&
				math.Abs(fs[1].Points[0].X-55) < 1e-7,
				"cut pixel positions are 45 and 55")
		}
		ns := inkByID(segs, 2)
		c.Check(len(ns) == 1 && math.Abs(ns[0].StartS) < inkEps && math.Abs(ns[0].EndS-80) < inkEps,
			"near line stays intact")
		// coincident cut coordinates but different IDs stay separate.
		c.Check(len(segs) == 3, "fragments with different IDs are never merged, got %d", len(segs))

		// dashed near line with the crossing inside its gap: round caps are
		// tangent to the far line, so the far line stays continuous.
		stylesD := []InkStyle{
			{ID: 1, Width: 2, Gap: 3},
			{ID: 2, Width: 2, Gap: 3, DashOn: 10, DashOff: 10, Phase: 15},
		}
		segsD := inkRender(t, []Path{far, near}, stylesD, 0)
		c.Check(len(inkByID(segsD, 1)) == 1, "dashed gap leaves the far line continuous")
		c.Check(len(inkByID(segsD, 2)) == 4, "near line expanded into four real ink fragments")

		// depth swaps inside an overlapping capsule region.
		a := Path{{-0.8, -0.04, 0}, {0.8, -0.04, 0}}
		a[0].Z, a[1].Z = -0.5, 0.5
		b := Path{{-0.8, 0.04, 0}, {0.8, 0.04, 0}}
		b[0].Z, b[1].Z = 0.5, -0.5
		swapStyles := []InkStyle{{ID: 1, Width: 2, Gap: 3}, {ID: 2, Width: 2, Gap: 3}}
		swap := inkRender(t, []Path{a, b}, swapStyles, 0)
		gotA, gotB := inkByID(swap, 1), inkByID(swap, 2)
		c.Check(len(gotA) == 1 && len(gotB) == 1, "swap yields one fragment per line")
		c.Check(math.Abs(gotA[0].EndS-40) < 1e-7 && math.Abs(gotB[0].StartS-40) < 1e-7,
			"both lines truncate at the true depth switch s=40, got %v %v", gotA[0].EndS, gotB[0].StartS)

		// independent dense pixel-space reference with bisection (1e-7 target).
		radius := 1.0 + 3.0 + 1.0
		cover := func(t float64) bool {
			px, py := 10+80*t, 52.0
			lam := math.Max(0, math.Min(1, (px-10)/80))
			dist := math.Hypot(px-(10+80*lam), py-48)
			za, zb := -0.5+lam, 0.5-t
			return dist < radius && za < zb-inkDepthTol
		}
		var flip float64
		found := false
		for i := 1; i < 200001; i++ {
			tt := float64(i) / 200000
			if cover(tt) != cover(0) {
				flip, found = tt, true
				break
			}
		}
		c.Check(found, "numeric reference locates the depth switch")
		if found {
			lo, hi := flip-1.0/200000, flip
			for k := 0; k < 60; k++ {
				m := (lo + hi) / 2
				if cover(m) == cover(lo) {
					lo = m
				} else {
					hi = m
				}
			}
			numericS := (lo + hi) / 2 * 80
			c.Check(math.Abs(numericS-gotB[0].StartS) < 1e-7,
				"analytic switch %v matches numeric %v within 1e-7", gotB[0].StartS, numericS)
		}

		// three-ID cyclic crossing at two distinct positions.
		h := Path{{-0.8, 0, 0.3}, {0.8, 0, 0.3}}
		d1 := Path{{-0.4, -0.8, 0.1}, {0.2, 0.8, 0.1}}
		d2 := Path{{0.6, 0.8, 0}, {0.2, -0.8, 0}}
		cycStyles := []InkStyle{
			{ID: 1, Width: 2, Gap: 2}, {ID: 2, Width: 2, Gap: 2}, {ID: 3, Width: 2, Gap: 2},
		}
		cyc := inkRender(t, []Path{h, d1, d2}, cycStyles, 0)
		c.Check(len(inkByID(cyc, 1)) == 3, "cyclic crossing punches two holes in the far horizontal")
		full := d2[0].Distance(d2[1]) * 50
		d3 := inkByID(cyc, 3)
		c.Check(len(d3) == 1 && d3[0].StartS < inkEps && math.Abs(d3[0].EndS-full) < 1e-7,
			"the nearest line is never deleted")

		// equal depth: the smaller ID wins the tie band.
		eq := inkRender(t,
			[]Path{{{-0.8, 0, 0.2}, {0.8, 0, 0.2}}, {{0, -0.8, 0.2}, {0, 0.8, 0.2}}},
			[]InkStyle{{ID: 7, Width: 2, Gap: 3}, {ID: 3, Width: 2, Gap: 3}}, 0)
		c.Check(len(inkByID(eq, 7)) == 2 && len(inkByID(eq, 3)) == 1,
			"equal depth resolves to the smaller ID")

		// same-ID self-crossing polyline never deletes itself.
		self := Path{{-0.8, -0.8, 0}, {0.8, 0.8, 0}, {0.8, -0.8, 0}, {-0.8, 0.8, 0}}
		selfOut := inkRender(t, []Path{self}, []InkStyle{{ID: 9, Width: 2}}, 0)
		c.Check(len(inkByID(selfOut, 9)) == 1, "same-ID fragments do not erase each other at folds")

		// doubled-back source line: the dash grid is global over s in [0,160].
		back := Path{{-0.8, 0, 0.5}, {0.8, 0, 0.5}, {-0.8, 0, 0.5}}
		backOut := inkRender(t, []Path{back},
			[]InkStyle{{ID: 10, Width: 2, DashOn: 10, DashOff: 10}}, 0)
		bo := inkByID(backOut, 10)
		total := 0.0
		for _, s := range bo {
			total += s.EndS - s.StartS
		}
		c.Check(len(bo) == 8 && math.Abs(total-80) < 1e-7,
			"folded path keeps one global phase: %d bands, inked %v", len(bo), total)

		// frozen candidate set: B is partly knocked out by A but still erases C.
		lineA := Path{{-0.8, 0.2, 0}, {0.8, 0.2, 0}}       // y=60, nearest
		lineB := Path{{0, -0.8, 0.2}, {0, 0.8, 0.2}}       // x=50, wide
		lineC := Path{{-0.8, -0.2, 0.5}, {0.8, -0.2, 0.5}} // y=40, far
		freezeStyles := []InkStyle{
			{ID: 1, Width: 2, Gap: 0}, {ID: 2, Width: 6, Gap: 4}, {ID: 3, Width: 2, Gap: 0},
		}
		freeze := inkRender(t, []Path{lineA, lineB, lineC}, freezeStyles, 0)
		c.Check(len(inkByID(freeze, 1)) == 1, "freeze: nearest line A intact")
		c.Check(len(inkByID(freeze, 2)) >= 2, "freeze: B is itself cut by A")
		c.Check(len(inkByID(freeze, 3)) == 2, "freeze: frozen B still erases C where A cannot reach")

		// chopping refinement must not move the analytic boundaries.
		ref0 := inkRender(t, []Path{far, near}, styles, 0)
		ref1 := inkRender(t, []Path{far, near}, styles, 0.07)
		c.Check(len(ref0) == len(ref1), "refinement preserves fragment count %d vs %d", len(ref0), len(ref1))
		if len(ref0) == len(ref1) {
			maxErr := 0.0
			for i := range ref0 {
				maxErr = math.Max(maxErr, math.Abs(ref0[i].StartS-ref1[i].StartS))
				maxErr = math.Max(maxErr, math.Abs(ref0[i].EndS-ref1[i].EndS))
			}
			c.Check(maxErr < 1e-7, "refinement keeps boundaries within 1e-7, err=%v", maxErr)
		}

		// swapping scene shape order while keeping IDs gives identical output.
		sc1, sc2 := Scene{}, Scene{}
		sc1.Add(&inkWire{Paths{far}})
		sc1.Add(&inkWire{Paths{near}})
		sc2.Add(&inkWire{Paths{near}})
		sc2.Add(&inkWire{Paths{far}})
		run := func(sc *Scene, idOf func(int) uint64) InkSegments {
			out, err := sc.RenderInkWithMatrix(Identity(), Vector{0, 0, 3}, 100, 100, 0,
				func(si, pi int) (InkStyle, error) {
					return InkStyle{ID: idOf(si), Width: 2, Gap: 3}, nil
				})
			if err != nil {
				t.Fatal(err)
			}
			return out
		}
		o1 := run(&sc1, func(si int) uint64 { return uint64(si + 1) })
		o2 := run(&sc2, func(si int) uint64 { return uint64(2 - si) })
		same := len(o1) == len(o2)
		if same {
			for i := range o1 {
				if o1[i].ID != o2[i].ID || math.Abs(o1[i].StartS-o2[i].StartS) > inkEps ||
					math.Abs(o1[i].EndS-o2[i].EndS) > inkEps {
					same = false
				}
			}
		}
		c.Check(same, "shape reorder with stable IDs yields the same sorted output")
	})
}

// TestInkScene drives the real Cube occlusion and a perspective camera whose
// vertices carry different clip w.
func TestInkScene(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		eye, center, up := Vector{0, 0, 6}, Vector{}, Vector{0, 1, 0}
		matrix := LookAt(eye, center, up).Perspective(60, 1, 0.1, 20)
		sc := Scene{}
		sc.Add(NewCube(Vector{-1, -1, -1}, Vector{1, 1, 1}))
		behind := Path{{-4, 0, -2}, {4, 0, -2}}      // dashed, hidden by cube mid-way
		front := Path{{-3, 1.5, 1.0}, {3, 1.5, 2.0}} // solid, slanted in depth
		sc.Add(&inkWire{Paths{behind}})
		sc.Add(&inkWire{Paths{front}})

		var seen [3]map[int]bool
		for i := range seen {
			seen[i] = map[int]bool{}
		}
		style := func(shapeIndex, pathIndex int) (InkStyle, error) {
			seen[shapeIndex][pathIndex] = true
			switch shapeIndex {
			case 1:
				return InkStyle{ID: 100, Width: 2, Gap: 1, DashOn: 15, DashOff: 10, Phase: 3}, nil
			case 2:
				return InkStyle{ID: 200, Width: 2, Gap: 1}, nil
			default:
				return InkStyle{ID: uint64(10 + pathIndex), Width: 2, Gap: 1}, nil
			}
		}
		segs, err := sc.RenderInkWithMatrix(matrix, eye, 200, 200, 0.05, style)
		c.Check(err == nil, "scene render succeeds: %v", err)
		c.Check(len(segs) > 0, "scene produces fragments")

		// every emitted pixel is finite and inside the viewport.
		for _, s := range segs {
			for _, v := range s.Points {
				c.Check(!math.IsNaN(v.X) && !math.IsInf(v.X, 0) && v.X >= -1e-7 && v.X <= 200+1e-7 &&
					v.Y >= -1e-7 && v.Y <= 200+1e-7, "fragment pixel stays in the viewport: %v", v)
			}
		}

		// perspective clip w is positive and differs between and within paths.
		_, _, _, wb0 := mulH(matrix, behind[0])
		_, _, _, wb1 := mulH(matrix, behind[1])
		_, _, _, wf0 := mulH(matrix, front[0])
		_, _, _, wf1 := mulH(matrix, front[1])
		c.Check(wb0 > 0 && wb1 > 0 && wf0 > 0 && wf1 > 0, "all clip w are positive")
		c.Check(math.Abs(wf0-wf1) > 1e-9, "slanted front line has varying w: %v vs %v", wf0, wf1)
		c.Check(math.Abs(wb0-wf0) > 1e-9, "depth layers have different w: %v vs %v", wb0, wf0)

		// the dashed behind line is interrupted by the real cube, and every
		// surviving fragment still sits inside a global dash grid band.
		bd := inkByID(segs, 100)
		c.Check(len(bd) >= 3, "occluded dashed line yields several fragments, got %d", len(bd))
		sort.Slice(bd, func(i, j int) bool { return bd[i].StartS < bd[j].StartS })
		gap := 0.0
		for i := 1; i < len(bd); i++ {
			gap = math.Max(gap, bd[i].StartS-bd[i-1].EndS)
		}
		c.Check(gap > 20, "cube occlusion leaves a substantial s gap, got %v", gap)
		for _, s := range bd {
			inBand := false
			for k := -2; k < 30; k++ {
				lo := float64(k)*25 - 3
				hi := lo + 15
				if s.StartS >= lo-1e-7 && s.EndS <= hi+1e-7 {
					inBand = true
					break
				}
			}
			c.Check(inBand, "occluded fragment [%v,%v] keeps the original dash phase", s.StartS, s.EndS)
		}

		// the solid front line is frustum clipped: removed length is counted.
		fr := inkByID(segs, 200)
		c.Check(len(fr) >= 1, "front line is visible")
		if len(fr) > 0 {
			c.Check(fr[0].StartS > 1, "clipped-away front length counts toward s, StartS=%v", fr[0].StartS)
			minX, maxX := fr[0].Points[0].X, fr[0].Points[0].X
			for _, v := range fr[0].Points {
				minX, maxX = math.Min(minX, v.X), math.Max(maxX, v.X)
			}
			c.Check(minX <= 1e-6 && maxX >= 200-1e-6, "front line reaches both viewport sides")
		}

		// style callback attribution: cube shape slot 0 exposes 12 paths.
		c.Check(len(seen[0]) == 12, "cube contributes 12 styled paths, got %d", len(seen[0]))
		c.Check(seen[1][0] && seen[2][0], "wire shapes are attributed to their own slots")

		// RenderInk builds the same LookAt/Perspective matrix itself.
		direct, derr := sc.RenderInk(eye, center, up, 200, 200, 60, 0.1, 20, 0.05, style)
		c.Check(derr == nil, "RenderInk succeeds: %v", derr)
		eq := len(direct) == len(segs)
		if eq {
			for i := range direct {
				if direct[i].ID != segs[i].ID || math.Abs(direct[i].StartS-segs[i].StartS) > inkEps ||
					math.Abs(direct[i].EndS-segs[i].EndS) > inkEps {
					eq = false
				}
			}
		}
		c.Check(eq, "RenderInk and RenderInkWithMatrix agree")

		// errors publish no partial results.
		boom := errors.New("style unavailable")
		partial, perr := sc.RenderInkWithMatrix(matrix, eye, 200, 200, 0.05,
			func(int, int) (InkStyle, error) { return InkStyle{}, boom })
		c.Check(perr != nil && partial == nil, "callback error returns no fragments")
		bad, berr := sc.RenderInkWithMatrix(matrix, eye, 200, 200, 0.05,
			func(int, int) (InkStyle, error) { return InkStyle{ID: 1, Width: -1}, nil })
		c.Check(berr != nil && bad == nil, "invalid style returns no fragments")

		// the original Render/RenderWithMatrix/Paths behavior is untouched.
		c.Check(len(sc.Paths()) == 14, "Scene.Paths still aggregates all source paths")
		plain := sc.Render(eye, center, up, 200, 200, 60, 0.1, 20, 0.05)
		c.Check(len(plain) > 0, "original Render still produces unstyled paths")
		c.Check(len(plain.ToSVG(200, 200)) > 0, "original Paths SVG still serializes")
	})
}
