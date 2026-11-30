// Command suggestive renders a torus with view-dependent suggestive contours
// and writes the result to an SVG file.
//
// Usage:
//
//	go run ./cmd/suggestive out.svg
package main

import (
	"fmt"
	"math"
	"os"

	"github.com/fogleman/ln/ln"
)

func torus(nu, nv int, R, r float64) *ln.Mesh {
	point := func(i, j int) ln.Vector {
		u := 2 * math.Pi * float64(i%nu) / float64(nu)
		v := 2 * math.Pi * float64(j%nv) / float64(nv)
		return ln.Vector{
			X: (R + r*math.Cos(v)) * math.Cos(u),
			Y: (R + r*math.Cos(v)) * math.Sin(u),
			Z: r * math.Sin(v),
		}
	}
	var triangles []*ln.Triangle
	for i := 0; i < nu; i++ {
		for j := 0; j < nv; j++ {
			a, b := point(i, j), point(i+1, j)
			c, d := point(i+1, j+1), point(i, j+1)
			triangles = append(triangles,
				ln.NewTriangle(a, b, c),
				ln.NewTriangle(a, c, d),
			)
		}
	}
	return ln.NewMesh(triangles)
}

func main() {
	if len(os.Args) != 2 {
		fmt.Fprintln(os.Stderr, "usage: suggestive <output.svg>")
		os.Exit(2)
	}
	output := os.Args[1]

	mesh := torus(96, 48, 2, 1)
	scene := ln.Scene{}
	scene.Add(mesh)

	const width, height = 800.0, 800.0
	eye := ln.Vector{X: 4.2, Y: 3.1, Z: 3.6}
	center := ln.Vector{}
	up := ln.Vector{Z: 1}

	paths, err := scene.RenderSuggestive(eye, center, up, width, height, 45, 0.1, 100, 0.01, 0.002)
	if err != nil {
		fmt.Fprintln(os.Stderr, "suggestive render:", err)
		os.Exit(1)
	}
	if len(paths) == 0 {
		fmt.Fprintln(os.Stderr, "suggestive render produced no lines")
		os.Exit(1)
	}
	if err := paths.WriteToSVG(output, width, height); err != nil {
		fmt.Fprintln(os.Stderr, "write svg:", err)
		os.Exit(1)
	}
	total := 0
	for _, p := range paths {
		total += len(p)
	}
	fmt.Printf("wrote %s: %d paths, %d points\n", output, len(paths), total)
}
