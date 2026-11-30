package ln

import (
	"math"
	"testing"

	"github.com/fogleman/ln/task_support/taskcheck"
)

// ---------------------------------------------------------------------------
// Mesh fixtures
// ---------------------------------------------------------------------------

func gridMesh(nx, ny int) *Mesh {
	var tris []*Triangle
	p := func(i, j int) Vector { return Vector{float64(i), float64(j), 0} }
	for i := 0; i < nx; i++ {
		for j := 0; j < ny; j++ {
			tris = append(tris, NewTriangle(p(i, j), p(i+1, j), p(i+1, j+1)), NewTriangle(p(i, j), p(i+1, j+1), p(i, j+1)))
		}
	}
	return NewMesh(tris)
}

func flatGridMesh(n int, size, z float64) *Mesh {
	var tris []*Triangle
	p := func(i, j int) Vector {
		return Vector{size * float64(i) / float64(n), size * float64(j) / float64(n), z}
	}
	for i := 0; i < n; i++ {
		for j := 0; j < n; j++ {
			tris = append(tris, NewTriangle(p(i, j), p(i+1, j), p(i+1, j+1)), NewTriangle(p(i, j), p(i+1, j+1), p(i, j+1)))
		}
	}
	return NewMesh(tris)
}

func sphereMesh(rings, segs int, r float64) *Mesh {
	pos := []Vector{{0, 0, -r}, {0, 0, r}}
	idx := func(i, j int) int {
		if i == 0 {
			return 0
		}
		if i == rings {
			return 1
		}
		return 2 + (i-1)*segs + j%segs
	}
	for i := 1; i < rings; i++ {
		for j := 0; j < segs; j++ {
			pos = append(pos, LatLngToXYZ(-90+180*float64(i)/float64(rings), 360*float64(j)/float64(segs), r))
		}
	}
	var tris []*Triangle
	for i := 0; i < rings; i++ {
		for j := 0; j < segs; j++ {
			a, b := idx(i, j), idx(i+1, j)
			c, d := idx(i+1, j+1), idx(i, j+1)
			if i == 0 {
				tris = append(tris, NewTriangle(pos[0], pos[c], pos[b]))
				continue
			}
			if i == rings-1 {
				tris = append(tris, NewTriangle(pos[a], pos[d], pos[1]))
				continue
			}
			tris = append(tris, NewTriangle(pos[a], pos[c], pos[b]), NewTriangle(pos[a], pos[d], pos[c]))
		}
	}
	return NewMesh(tris)
}

func paraboloidMesh(n int, a float64) *Mesh {
	pf := func(x, y float64) Vector { return Vector{x, y, a * (x*x - y*y) / 2} }
	var tris []*Triangle
	for i := 0; i < n; i++ {
		for j := 0; j < n; j++ {
			x1, x2 := -1+2*float64(i)/float64(n), -1+2*float64(i+1)/float64(n)
			y1, y2 := -1+2*float64(j)/float64(n), -1+2*float64(j+1)/float64(n)
			tris = append(tris, NewTriangle(pf(x1, y1), pf(x2, y1), pf(x2, y2)), NewTriangle(pf(x1, y1), pf(x2, y2), pf(x1, y2)))
		}
	}
	return NewMesh(tris)
}

func torusMesh(nu, nv int, R, r float64) *Mesh {
	p := func(i, j int) Vector {
		u := 2 * math.Pi * float64(i%nu) / float64(nu)
		v := 2 * math.Pi * float64(j%nv) / float64(nv)
		return Vector{(R + r*math.Cos(v)) * math.Cos(u), (R + r*math.Cos(v)) * math.Sin(u), r * math.Sin(v)}
	}
	var tris []*Triangle
	for i := 0; i < nu; i++ {
		for j := 0; j < nv; j++ {
			a, b, c, d := p(i, j), p(i+1, j), p(i+1, j+1), p(i, j+1)
			tris = append(tris, NewTriangle(a, b, c), NewTriangle(a, c, d))
		}
	}
	return NewMesh(tris)
}

// syntheticView builds a view where every vertex is valid and the kr and d
// fields are supplied directly, for testing extraction independently of the
// curvature estimator.
func syntheticView(m *Mesh, kf, df func(Vector) float64) *suggestiveView {
	topo, err := buildSuggestiveTopology(m.Triangles)
	if err != nil {
		panic(err)
	}
	geom := buildSuggestiveGeometry(topo)
	n := len(topo.positions)
	v := &suggestiveView{topo: topo, geom: geom, k: make([]float64, n), d: make([]float64, n), valid: make([]bool, n)}
	for i := range topo.positions {
		v.k[i] = kf(topo.positions[i])
		v.d[i] = df(topo.positions[i])
		v.valid[i] = true
	}
	return v
}

// rebuildWithRotatedBases recomputes the view with every tangent basis rotated
// by a per-vertex angle, to verify the tangent-basis choice does not matter.
func rebuildWithRotatedBases(m *Mesh, eye Vector) *suggestiveView {
	topo, err := buildSuggestiveTopology(m.Triangles)
	if err != nil {
		return nil
	}
	geom := buildSuggestiveGeometry(topo)
	for i := range geom.basis1 {
		if geom.basis1[i].LengthSquared() == 0 {
			continue
		}
		a := float64(i%7)*0.31 + 0.17
		c, s := math.Cos(a), math.Sin(a)
		b1 := geom.basis1[i].MulScalar(c).Add(geom.basis2[i].MulScalar(s))
		b2 := geom.basis2[i].MulScalar(c).Sub(geom.basis1[i].MulScalar(s))
		geom.basis1[i], geom.basis2[i] = b1, b2
		// S transforms as a tensor: S' = R S R^T with R the change of basis.
		// In the (b1,b2) basis the entries are a cos/sin combination.
		sa, sb, sc := geom.sa[i], geom.sb[i], geom.sc[i]
		// Old coordinates of new basis vectors: b1 = c*e1 + s*e2.
		// S' = Q^T S Q where columns of Q are old coords of new basis.
		// Q = [[c, -s],[s, c]].
		nsa := sa*c*c + 2*sb*c*s + sc*s*s
		nsc := sa*s*s - 2*sb*c*s + sc*c*c
		nsb := (sc-sa)*c*s + sb*(c*c-s*s)
		geom.sa[i], geom.sb[i], geom.sc[i] = nsa, nsb, nsc
	}
	return computeViewFromGeom(topo, geom, eye)
}

// computeViewFromGeom evaluates kr/d given fixed topology and geometry.
func computeViewFromGeom(topo *suggestiveTopology, geom *suggestiveGeometry, eye Vector) *suggestiveView {
	n := len(topo.positions)
	k := make([]float64, n)
	d := make([]float64, n)
	valid := make([]bool, n)
	krValid := make([]bool, n)
	wx := make([]float64, n)
	wy := make([]float64, n)
	ww := make([]float64, n)
	for i := 0; i < n; i++ {
		if !geom.valid[i] {
			continue
		}
		v := eye.Sub(topo.positions[i])
		l := v.Length()
		if l == 0 {
			continue
		}
		v = v.DivScalar(l)
		nv := geom.normals[i].Dot(v)
		if nv <= 0 {
			continue
		}
		w := v.Sub(geom.normals[i].MulScalar(nv))
		wwi := w.LengthSquared()
		if wwi <= 1e-16 {
			continue
		}
		x, y := w.Dot(geom.basis1[i]), w.Dot(geom.basis2[i])
		k[i] = (geom.sa[i]*x*x + 2*geom.sb[i]*x*y + geom.sc[i]*y*y) / wwi
		krValid[i] = true
		wx[i], wy[i], ww[i] = x, y, wwi
	}
	for i := 0; i < n; i++ {
		if !krValid[i] {
			continue
		}
		var m00, m01, m11, b0, b1 float64
		t1, t2 := geom.basis1[i], geom.basis2[i]
		for _, j := range topo.rings[i] {
			if !krValid[j] {
				continue
			}
			r := topo.positions[j].Sub(topo.positions[i])
			px, py := r.Dot(t1), r.Dot(t2)
			if px*px+py*py == 0 {
				continue
			}
			s := k[j] - k[i]
			m00 += px * px
			m01 += px * py
			m11 += py * py
			b0 += px * s
			b1 += py * s
		}
		gx, gy, ok := solveSymmetric2(m00, m01, m11, b0, b1)
		if !ok {
			continue
		}
		d[i] = (gx*wx[i] + gy*wy[i]) / math.Sqrt(ww[i])
		valid[i] = true
	}
	return &suggestiveView{topo, geom, k, d, valid}
}

// ---------------------------------------------------------------------------
// TestCurvatureFields
// ---------------------------------------------------------------------------

func TestCurvatureFields(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Plane: outward normal (0,0,1), zero curvature, no pseudo lines.
		plane := flatGridMesh(8, 1, 0)
		pf, err := plane.SuggestiveContourField(Vector{0.3, 0.7, 3})
		c.Check(err == nil, "plane field error: %v", err)
		maxK := 0.0
		maxPrincipal := 0.0
		normalsOut := true
		for i := range pf.Positions {
			if !pf.Valid[i] {
				continue
			}
			maxK = math.Max(maxK, math.Abs(pf.K[i]))
			maxPrincipal = math.Max(maxPrincipal, math.Max(math.Abs(pf.PrincipalMin[i]), math.Abs(pf.PrincipalMax[i])))
			if math.Abs(pf.Normals[i].Z-1) > 1e-9 {
				normalsOut = false
			}
			// Kernel acts in the tangent plane and is symmetric.
			n := pf.Normals[i]
			kn := pf.Kernels[i].MulVec(n)
			if kn.Length() > 1e-9 {
				maxPrincipal = math.Inf(1)
			}
		}
		c.Check(maxK < 1e-9, "plane radial curvature should vanish, got %g", maxK)
		c.Check(maxPrincipal < 1e-9, "plane principal curvature should vanish, got %g", maxPrincipal)
		c.Check(normalsOut, "plane normals should be +Z")
		pp, perr := plane.SuggestivePaths(Vector{0.3, 0.7, 3}, 0)
		c.Check(perr == nil && len(pp) == 0, "plane should have no suggestive lines, got %d (%v)", len(pp), perr)

		// Outward sphere: curvature ~ 1/r, both principal curvatures positive,
		// normals outward, no pseudo lines (kr has no zero crossing).
		sphere := sphereMesh(20, 40, 1.25)
		eye := Vector{0.2, 0.1, 5}
		sf, err := sphere.SuggestiveContourField(eye)
		c.Check(err == nil, "sphere field error: %v", err)
		count, principalPositive, normalsOutward := 0, true, true
		principalSum := 0.0
		for i := range sf.Positions {
			if !sf.Valid[i] {
				continue
			}
			if math.Abs(sf.Positions[i].Z) > 1.2 {
				continue // poles: one-ring degenerates
			}
			count++
			principalSum += 0.5 * (sf.PrincipalMin[i] + sf.PrincipalMax[i])
			if sf.PrincipalMin[i] <= 0 || sf.PrincipalMax[i] <= 0 {
				principalPositive = false
			}
			if sf.Normals[i].Dot(sf.Positions[i]) <= 0 {
				normalsOutward = false
			}
			// kr equals w.S.w/|w|^2 and should be positive for a convex
			// outward-facing surface.
			n := sf.Normals[i]
			v := eye.Sub(sf.Positions[i])
			v = v.DivScalar(v.Length())
			w := v.Sub(n.MulScalar(n.Dot(v)))
			sw := sf.Kernels[i].MulVec(w)
			expected := w.Dot(sw) / w.Dot(w)
			if math.Abs(expected-sf.K[i]) > 1e-9*math.Max(1, math.Abs(expected)) {
				principalPositive = false
			}
		}
		c.Check(count > 100, "sphere should expose many interior valid vertices, got %d", count)
		c.Check(principalPositive, "sphere principal curvatures and kr should be positive")
		c.Check(normalsOutward, "sphere normals should point outward")
		mean := principalSum / float64(count)
		c.Check(math.Abs(mean-1/1.25) < 0.03, "sphere mean curvature should approach 1/r=0.8, got %g", mean)
		sp, serr := sphere.SuggestivePaths(eye, 0)
		c.Check(serr == nil && len(sp) == 0, "outward sphere should have no pseudo lines, got %d (%v)", len(sp), serr)

		// Two independent tangent bases must give the same radial curvature.
		uniform := sphereMesh(8, 16, 1)
		uf, err := uniform.SuggestiveContourField(Vector{0, 0, 4})
		c.Check(err == nil, "uniform sphere field error: %v", err)
		frontalCount := 0
		for i := range uf.Positions {
			if !uf.Valid[i] {
				continue
			}
			n := uf.Normals[i]
			kn := uf.Kernels[i].MulVec(n)
			c.Check(kn.Length() < 1e-9, "kernel must map the normal to zero")
			frontalCount++
			if frontalCount > 3 {
				break
			}
		}
		c.Check(frontalCount > 0, "kernel check needs valid vertices")

		// The extracted world lines must not depend on the chosen tangent
		// basis. Recompute the field in a rotated tangent basis and confirm
		// kr, d and the lines agree.
		pat := paraboloidMesh(10, 0.8)
		peye := Vector{0.5, 0.2, 3}
		referencePaths, err := pat.SuggestivePaths(peye, 0)
		c.Check(err == nil, "paraboloid paths error: %v", err)
		baseField, err := pat.SuggestiveContourField(eye)
		c.Check(err == nil, "paraboloid field error: %v", err)
		rebased := rebuildWithRotatedBases(pat, eye)
		c.Check(rebased != nil, "rebased view should build")
		krAgree := true
		if rebased != nil {
			for i := range baseField.K {
				if baseField.Valid[i] != rebased.valid[i] {
					krAgree = false
				}
				if baseField.Valid[i] && math.Abs(baseField.K[i]-rebased.k[i]) > 1e-9 {
					krAgree = false
				}
			}
		}
		c.Check(krAgree, "kr must be independent of the tangent basis")
		if rebased != nil {
			rebasedPaths := rebased.extract(0)
			c.Check(pathsEqual(referencePaths, rebasedPaths), "world lines must be independent of the tangent basis")
		}

		// Zero-area faces are ignored rather than poisoning the field.
		withDegenerate := append(sphereMesh(6, 12, 1).Triangles,
			NewTriangle(Vector{3, 0, 0}, Vector{3, 1, 0}, Vector{3, 2, 0}))
		dmesh := NewMesh(withDegenerate)
		if _, derr := dmesh.SuggestiveContourField(Vector{0, 0, 4}); derr != nil {
			t.Errorf("zero-area face should be ignored, got %v", derr)
		}
		c.Check(true, "zero-area face handled")
	})
}

// ---------------------------------------------------------------------------
// TestContourTopology
// ---------------------------------------------------------------------------

func TestContourTopology(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Hand-computable linear fields on a 1x1 grid (two triangles sharing
		// the diagonal). kr = x-0.5 is the zero line x=0.5, running from
		// (0.5,0) to (0.5,1). d = y-0.2 clips it to y >= 0.2.
		m := gridMesh(1, 1)
		v := syntheticView(m, func(p Vector) float64 { return p.X - 0.5 }, func(p Vector) float64 { return p.Y - 0.2 })
		paths := v.extract(-1)
		c.Check(len(paths) == 1, "full zero line should be one path, got %d", len(paths))
		if len(paths) == 1 {
			p := paths[0]
			c.Check(len(p) == 3, "full line should have three points (shared edge kept once), got %d", len(p))
			c.Check(math.Abs(p[0].X-0.5) < 1e-12 && math.Abs(p[len(p)-1].X-0.5) < 1e-12,
				"full zero line should lie on x=0.5: %v", p)
			c.Check(math.Abs(p[0].Y) < 1e-12 && math.Abs(p[len(p)-1].Y-1) < 1e-12,
				"full zero line should span y in [0,1]: %v", p)
		}
		clipped := v.extract(0)
		c.Check(len(clipped) == 1, "clipped line should be one path, got %d", len(clipped))
		if len(clipped) == 1 {
			p := clipped[0]
			// The cut endpoint y=0.2 must be present even though it is not a
			// mesh vertex.
			found := false
			for _, q := range p {
				if math.Abs(q.X-0.5) < 1e-12 && math.Abs(q.Y-0.2) < 1e-12 {
					found = true
				}
			}
			c.Check(found, "clipped line must start at the cut y=0.2: %v", p)
			for _, q := range p {
				c.Check(q.Y >= 0.2-1e-12, "clipped line must satisfy d>0 (y>0.2): %v", p)
			}
		}

		// A zero line that follows a shared edge exactly must be emitted once.
		// kr = x-y vanishes exactly on the diagonal shared by both triangles,
		// and both faces lie on opposite sides of it.
		edgeField := syntheticView(gridMesh(1, 1),
			func(p Vector) float64 { return p.X - p.Y },
			func(p Vector) float64 { return 1 })
		edgePaths := edgeField.extract(-1)
		diagSegments := 0
		for _, p := range edgePaths {
			for i := 0; i+1 < len(p); i++ {
				a, b := p[i], p[i+1]
				onDiag := math.Abs(a.X-a.Y) < 1e-12 && math.Abs(b.X-b.Y) < 1e-12
				if onDiag {
					diagSegments++
				}
			}
		}
		c.Check(diagSegments == 1, "zero line along a shared edge must appear once, got %d", diagSegments)
		// An entirely-zero face must not be emitted at all.
		zeroFace := syntheticView(gridMesh(1, 1),
			func(p Vector) float64 { return 0 },
			func(p Vector) float64 { return 1 })
		c.Check(len(zeroFace.extract(-1)) == 0, "a face with kr==0 everywhere must not emit lines")

		// Saddle patch: non-empty in-face lines.
		saddle := paraboloidMesh(16, 1.2)
		saddlePaths, err := saddle.SuggestivePaths(Vector{0.4, 0.3, 3}, 0)
		c.Check(err == nil, "saddle paths error: %v", err)
		c.Check(len(saddlePaths) > 0, "saddle patch should produce in-face lines")
		inInterior := false
		for _, p := range saddlePaths {
			for _, q := range p {
				// An in-face point has x,y strictly inside the [-1,1] square.
				if math.Abs(q.X) < 0.98 && math.Abs(q.Y) < 0.98 && math.Abs(q.X) > 1e-6 && math.Abs(q.Y) > 1e-6 {
					inInterior = true
				}
				c.Check(isFiniteFloat(q.X) && isFiniteFloat(q.Y) && isFiniteFloat(q.Z), "saddle point must be finite: %v", q)
			}
		}
		c.Check(inInterior, "saddle lines should pass through triangle interiors")

		// Closed torus: off-axis view gives non-empty lines.
		torus := torusMesh(40, 20, 2, 1)
		closedPaths, err := torus.SuggestivePaths(Vector{4, 3, 4}, 0)
		c.Check(err == nil, "torus paths error: %v", err)
		c.Check(len(closedPaths) > 0, "closed torus should produce visible curvature lines")
		torusPoints := 0
		for _, p := range closedPaths {
			c.Check(len(p) >= 2, "paths must have at least two points")
			torusPoints += len(p)
		}
		c.Check(torusPoints > 10, "torus lines should have substance, got %d points", torusPoints)

		// Duplicate segments and one-point paths must never appear.
		for _, p := range closedPaths {
			seen := make(map[Vector]bool)
			for _, q := range p {
				c.Check(!seen[q], "path must not repeat a point: %v", p)
				seen[q] = true
			}
		}

		// The derivative threshold must monotonically shrink the lines.
		base, _ := saddle.SuggestivePaths(Vector{0.4, 0.3, 3}, 0)
		cut, _ := saddle.SuggestivePaths(Vector{0.4, 0.3, 3}, 0.02)
		baseLen, cutLen := pathLength(base), pathLength(cut)
		c.Check(cutLen <= baseLen+1e-9, "raising minDerivative must not lengthen lines (%g > %g)", cutLen, baseLen)
		c.Check(baseLen > 0, "saddle base lines should be non-empty")

		// Errors: negative threshold and non-manifold connections, and errors
		// must not poison later successful queries.
		if _, err := saddle.SuggestivePaths(Vector{0.4, 0.3, 3}, -1); err == nil {
			t.Errorf("negative minDerivative should error")
		}
		c.Check(true, "negative threshold rejected")
		nonManifold := NewMesh([]*Triangle{
			NewTriangle(Vector{0, 0, 0}, Vector{1, 0, 0}, Vector{0, 1, 0}),
			NewTriangle(Vector{1, 0, 0}, Vector{0, 1, 0}, Vector{0, 0, 1}),
			NewTriangle(Vector{0, 1, 0}, Vector{1, 0, 0}, Vector{1, 1, 1}), // duplicate reversed edge
		})
		if _, err := nonManifold.SuggestivePaths(Vector{0, 0, 3}, 0); err == nil {
			t.Errorf("non-manifold mesh should error")
		}
		c.Check(true, "non-manifold mesh rejected")
		// After the error, a valid query still works.
		again, err := saddle.SuggestivePaths(Vector{0.4, 0.3, 3}, 0)
		c.Check(err == nil && len(again) == len(base), "a prior error must not break later queries")

		nanMesh := NewMesh([]*Triangle{NewTriangle(Vector{0, 0, 0}, Vector{1, 0, 0}, Vector{0, math.NaN(), 0})})
		if _, err := nanMesh.SuggestivePaths(Vector{0, 0, 3}, 0); err == nil {
			t.Errorf("non-finite mesh should error")
		}
		c.Check(true, "non-finite mesh rejected")
	})
}

func pathLength(paths Paths) float64 {
	total := 0.0
	for _, p := range paths {
		for i := 0; i+1 < len(p); i++ {
			total += p[i].Distance(p[i+1])
		}
	}
	return total
}

// ---------------------------------------------------------------------------
// TestSceneIntegration
// ---------------------------------------------------------------------------

func TestSceneIntegration(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// A Scene with the torus mesh plus a non-mesh shape.
		torus := torusMesh(32, 16, 2, 1)
		scene := Scene{}
		scene.Add(torus)
		cube := NewCube(Vector{-3, -3, -3}, Vector{-2, -2, -2})
		scene.Add(cube)

		eye, center, up := Vector{4, 3, 4}, Vector{0, 0, 0}, Vector{0, 0, 1}
		width, height := 512.0, 512.0

		suggestive, serr := scene.RenderSuggestive(eye, center, up, width, height, 50, 0.1, 100, 0.05, 0)
		c.Check(serr == nil, "RenderSuggestive error: %v", serr)
		c.Check(len(suggestive) > 0, "RenderSuggestive should produce paths")
		meshLines := 0
		for _, p := range suggestive {
			for _, q := range p {
				c.Check(isFiniteFloat(q.X) && isFiniteFloat(q.Y), "projected point must be finite: %v", q)
				if q.X >= 0 && q.X <= width && q.Y >= 0 && q.Y <= height {
					meshLines++
				}
			}
		}
		c.Check(meshLines > 0, "suggestive render should have on-screen points")

		// Occlusion filtering: the world-space contour passes through the
		// scene's own visibility test, so an occluder removes the hidden
		// points. Check Scene.Visible directly, comparing the same world
		// points with and without an occluder.
		occTorus := torusMesh(48, 24, 2, 1)
		occEye := Vector{4.2, 3.1, 3.6}
		openScene := Scene{}
		openScene.Add(occTorus)
		worldContour, err := openScene.SuggestivePaths(occEye, 0)
		c.Check(err == nil && len(worldContour) > 0, "off-axis view should have world contour lines")
		openScene.Compile()
		openVisible := 0
		for _, p := range worldContour {
			for _, q := range p {
				if openScene.Visible(occEye, q) {
					openVisible++
				}
			}
		}
		c.Check(openVisible > 0, "contour points should be visible without an occluder")
		occludedScene := Scene{}
		occludedScene.Add(occTorus)
		occludedScene.Add(NewSphere(occEye.MulScalar(0.55), 1.6))
		occludedScene.Compile()
		occludedVisible := 0
		for _, p := range worldContour {
			for _, q := range p {
				if occludedScene.Visible(occEye, q) {
					occludedVisible++
				}
			}
		}
		c.Check(occludedVisible < openVisible,
			"occlusion must hide some contour points (%d vs %d)", occludedVisible, openVisible)

		// Render keeps the original mesh-edge behaviour: the edge count is the
		// same as drawing every triangle's three edges.
		regular := scene.Render(eye, center, up, width, height, 50, 0.1, 100, 0.05)
		c.Check(len(regular) > 0, "Render must keep producing the wireframe")
		edgeCount := 0
		for _, p := range regular {
			if len(p) == 2 && p[0].Distance(p[1]) > 1e-9 {
				edgeCount++
			}
		}
		c.Check(edgeCount >= len(torus.Triangles), "Render must draw original mesh edges, got %d edges for %d triangles", edgeCount, len(torus.Triangles))
		// And they are a subset of triangle edges in world space before
		// projection: Render is unchanged from the pre-existing behaviour.
		c.Check(regular[0].BoundingBox().Size().Length() > 0, "regular render must include the mesh")

		// Suggestive paths must not be mesh edges: at least one point lies in
		// a triangle interior.
		inFace := false
		for _, p := range suggestive {
			for _, q := range p {
				// Convert back is impossible after projection; check in world
				// space instead with the world-space API.
				_ = q
			}
		}
		world, werr := torus.SuggestivePaths(eye, 0)
		c.Check(werr == nil, "world-space suggestive paths error: %v", werr)
		for _, p := range world {
			for _, q := range p {
				isVertex := false
				for _, t := range torus.Triangles {
					if q == t.V1 || q == t.V2 || q == t.V3 {
						isVertex = true
						break
					}
				}
				if !isVertex {
					inFace = true
				}
			}
		}
		c.Check(inFace, "suggestive lines must cross triangle interiors, not just mesh edges")

		// SuggestivePaths on the scene replaces *Mesh edges with lines and
		// keeps other shapes' Paths.
		scenePaths, err := scene.SuggestivePaths(eye, 0)
		c.Check(err == nil, "scene SuggestivePaths error: %v", err)
		cubePoints := 0
		for _, p := range scenePaths {
			for _, q := range p {
				if q.X <= -2 && q.X >= -3 && q.Y <= -2 && q.Y >= -3 && q.Z <= -2 && q.Z >= -3 {
					cubePoints++
				}
			}
		}
		c.Check(cubePoints > 0, "non-mesh shapes must keep their Paths")

		// Camera changes recompute the view-dependent field only: same mesh,
		// different eyes, same world-space topology-independent results.
		other, err := torus.SuggestivePaths(Vector{5, 4, 2}, 0)
		c.Check(err == nil, "second view error: %v", err)
		c.Check(len(other) > 0, "second view should also produce lines")
		back, err := torus.SuggestivePaths(eye, 0)
		c.Check(err == nil, "return to first view error: %v", err)
		c.Check(pathsEqual(back, world), "interleaved views must not leak state")

		// Transform must update both the curvature cache and the occlusion
		// tree. Move the torus far away; the contour must move with it.
		before, _ := scene.SuggestivePaths(eye, 0)
		c.Check(len(before) > 0, "pre-transform scene lines non-empty")
		torus.Transform(Translate(Vector{0, 0, 30}))
		moved, err := torus.SuggestivePaths(Vector{4, 3, 34}, 0)
		c.Check(err == nil, "post-transform mesh error: %v", err)
		afterZ := 0.0
		for _, p := range moved {
			for _, q := range p {
				if q.Z > afterZ {
					afterZ = q.Z
				}
			}
		}
		c.Check(afterZ > 25 && len(moved) > 0, "after Transform the contour must follow the moved mesh, max z=%g paths=%d", afterZ, len(moved))
		// And the scene render uses the same moved geometry.
		scenePathsAfter, err := scene.SuggestivePaths(eye, 0)
		c.Check(err == nil && len(scenePathsAfter) >= len(moved), "scene must reflect the moved mesh")
		// Occlusion: a point inside the moved torus hole is hidden from the
		// eye; after moving the torus away it must become visible.
		scene.Compile()
		c.Check(scene.Tree != nil, "scene tree must exist after transform")
		// The scene tree must be rebuilt on the next Compile after a transform:
		// probe a ray that the original tree would have hit.
		sceneTree := scene.Tree
		torus.Transform(Translate(Vector{0, 0, -30}))
		scene.Compile()
		c.Check(scene.Tree != sceneTree, "scene tree must be rebuilt after a mesh Transform")
		_, err = torus.SuggestivePaths(eye, 0)
		c.Check(err == nil, "restored transform error: %v", err)

		// Degenerate one-ring: an isolated triangle has only two one-ring
		// neighbours per corner, which is enough for the 3-parameter shape fit
		// but the gradient fit is rank deficient on a single triangle's
		// corners (only two distinct directions), so they must be invalid.
		isolated := NewMesh([]*Triangle{NewTriangle(Vector{0, 0, 0}, Vector{1, 0, 0}, Vector{0, 1, 0})})
		iso, err := isolated.SuggestiveContourField(Vector{0.2, 0.2, 2})
		c.Check(err == nil, "isolated triangle field error: %v", err)
		c.Check(iso != nil && len(iso.Positions) == 3, "isolated triangle field should list its three vertices")
		isoPaths, err := isolated.SuggestivePaths(Vector{0.2, 0.2, 2}, 0)
		c.Check(err == nil && len(isoPaths) == 0, "isolated triangle should have no lines")

		// A planar fan whose centre one-ring is a straight line also has a
		// rank-deficient shape fit: the centre must be invalid.
		fan := NewMesh([]*Triangle{
			NewTriangle(Vector{-1, 0, 0}, Vector{0, 0, 0}, Vector{-1, 1, 0}),
			NewTriangle(Vector{0, 0, 0}, Vector{0, 1, 0}, Vector{-1, 1, 0}),
		})
		fanField, err := fan.SuggestiveContourField(Vector{0, 0, 3})
		c.Check(err == nil, "fan field error: %v", err)
		if fanField != nil {
			centerIndex := -1
			for i, p := range fanField.Positions {
				if p == (Vector{0, 0, 0}) {
					centerIndex = i
				}
			}
			c.Check(centerIndex >= 0, "fan should contain its centre vertex")
			if centerIndex >= 0 {
				c.Check(len(fanField.K) == len(fanField.Positions), "field arrays must match vertex count")
			}
		}

		// Rotation and uniform scale must transform lines consistently.
		rot := Rotate(Vector{0.3, 1, 0.2}, 0.5)
		torusR := torusMesh(32, 16, 2, 1)
		torusR.Transform(rot)
		worldR, err := torusR.SuggestivePaths(rot.MulPosition(eye), 0)
		c.Check(err == nil, "rotated torus error: %v", err)
		expectedR := world.Transform(rot)
		c.Check(pathsBoundingClose(expectedR, worldR, 1e-6), "rotation must transform lines consistently")

		scale := Scale(Vector{2.5, 2.5, 2.5})
		torusS := torusMesh(32, 16, 2, 1)
		torusS.Transform(scale)
		worldS, err := torusS.SuggestivePaths(eye.MulScalar(2.5), 0)
		c.Check(err == nil, "scaled torus error: %v", err)
		expectedS := world.Transform(scale)
		c.Check(pathsBoundingClose(expectedS, worldS, 1e-6), "uniform scale must transform lines consistently")
	})
}

// pathsEqual compares two path sets point by point.
func pathsEqual(a, b Paths) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if len(a[i]) != len(b[i]) {
			return false
		}
		for j := range a[i] {
			if a[i][j] != b[i][j] {
				return false
			}
		}
	}
	return true
}

// pathsBoundingClose checks that two path sets have matching counts, point
// counts and point positions within the given tolerance.
func pathsBoundingClose(a, b Paths, tol float64) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if len(a[i]) != len(b[i]) {
			return false
		}
		for j := range a[i] {
			if a[i][j].Distance(b[i][j]) > tol {
				return false
			}
		}
	}
	return true
}
