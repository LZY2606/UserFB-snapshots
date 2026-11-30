// Command ink renders three styled line-art cases to one SVG:
// a solid crossing with a white gap around the nearer stroke, a dashed
// crossing whose gap keeps the far line continuous, and a near-parallel
// crossing where the depth ordering swaps inside the overlap.
package main

import (
	"fmt"
	"log"
	"math"
	"os"

	"github.com/fogleman/ln/ln"
)

type wire struct{ p ln.Paths }

func (w *wire) Compile()                         {}
func (w *wire) BoundingBox() ln.Box              { return w.p.BoundingBox() }
func (w *wire) Contains(ln.Vector, float64) bool { return false }
func (w *wire) Intersect(ln.Ray) ln.Hit          { return ln.NoHit }
func (w *wire) Paths() ln.Paths                  { return w.p }

func render(paths []ln.Path, styles []ln.InkStyle) ln.InkSegments {
	scene := ln.Scene{}
	for _, p := range paths {
		scene.Add(&wire{p: ln.Paths{p}})
	}
	segs, err := scene.RenderInkWithMatrix(ln.Identity(), ln.Vector{0, 0, 3}, 100, 100, 0,
		func(shapeIndex, pathIndex int) (ln.InkStyle, error) {
			return styles[shapeIndex], nil
		})
	if err != nil {
		log.Fatalf("ink render: %v", err)
	}
	return segs
}

func byID(segs ln.InkSegments, id uint64) []ln.InkSegment {
	var out []ln.InkSegment
	for _, s := range segs {
		if s.ID == id {
			out = append(out, s)
		}
	}
	return out
}

func shift(segs ln.InkSegments, dx float64) ln.InkSegments {
	out := make(ln.InkSegments, len(segs))
	for i, s := range segs {
		s.Points = append([]ln.Vector(nil), s.Points...)
		for j := range s.Points {
			s.Points[j].X += dx
		}
		out[i] = s
	}
	return out
}

func main() {
	if len(os.Args) != 2 {
		log.Fatal("usage: ink <output.svg>")
	}

	// Case 1: solid crossing. The far horizontal keeps x<=45 and x>=55.
	far := ln.Path{{-0.8, 0, 0.5}, {0.8, 0, 0.5}}
	near := ln.Path{{0, -0.8, 0}, {0, 0.8, 0}}
	solid := render([]ln.Path{far, near},
		[]ln.InkStyle{{ID: 1, Width: 2, Gap: 3}, {ID: 2, Width: 2, Gap: 3}})
	solidFar := byID(solid, 1)
	if len(solidFar) != 2 ||
		math.Abs(solidFar[0].Points[len(solidFar[0].Points)-1].X-45) > 1e-7 ||
		math.Abs(solidFar[1].Points[0].X-55) > 1e-7 {
		log.Fatalf("solid crossing check failed: %+v", solidFar)
	}
	fmt.Printf("case solid: far line split at s=%v and s=%v\n", solidFar[0].EndS, solidFar[1].StartS)

	// Case 2: dashed near line with the crossing center inside its gap; the
	// tangent round caps leave the far line as one continuous fragment.
	dashed := render([]ln.Path{far, near}, []ln.InkStyle{
		{ID: 1, Width: 2, Gap: 3},
		{ID: 2, Width: 2, Gap: 3, DashOn: 10, DashOff: 10, Phase: 15},
	})
	if len(byID(dashed, 1)) != 1 || len(byID(dashed, 2)) != 4 {
		log.Fatalf("dashed gap check failed: far=%d near=%d", len(byID(dashed, 1)), len(byID(dashed, 2)))
	}
	fmt.Printf("case dash: far line stays continuous across %d near ink fragments\n", len(byID(dashed, 2)))

	// Case 3: near-parallel lines whose depth swaps at the center s=40.
	a := ln.Path{{-0.8, -0.04, 0}, {0.8, -0.04, 0}}
	a[0].Z, a[1].Z = -0.5, 0.5
	b := ln.Path{{-0.8, 0.04, 0}, {0.8, 0.04, 0}}
	b[0].Z, b[1].Z = 0.5, -0.5
	swapped := render([]ln.Path{a, b},
		[]ln.InkStyle{{ID: 1, Width: 2, Gap: 3}, {ID: 2, Width: 2, Gap: 3}})
	sa, sb := byID(swapped, 1), byID(swapped, 2)
	if len(sa) != 1 || len(sb) != 1 ||
		math.Abs(sa[0].EndS-40) > 1e-7 || math.Abs(sb[0].StartS-40) > 1e-7 {
		log.Fatalf("depth swap check failed: %+v %+v", sa, sb)
	}
	fmt.Printf("case swap: lines truncate at the true switch s=40 (%v, %v)\n", sa[0].EndS, sb[0].StartS)

	// Lay the three 100x100 cases side by side on a 300x100 canvas.
	combined := ln.InkSegments{}
	combined = append(combined, shift(solid, 0)...)
	combined = append(combined, shift(dashed, 100)...)
	combined = append(combined, shift(swapped, 200)...)
	if err := combined.WriteToSVG(os.Args[1], 300, 100); err != nil {
		log.Fatalf("write svg: %v", err)
	}
	fmt.Printf("wrote %d expanded ink fragments to %s\n", len(combined), os.Args[1])
}
