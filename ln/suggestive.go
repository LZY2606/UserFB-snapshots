package ln

import (
	"errors"
	"math"
)

// This file implements view-dependent suggestive contours.
//
// A suggestive contour is a zero crossing of the radial curvature
//
//	kr = (w . S w) / (w . w),   w = v - n (n . v)
//
// where S = dn/dp is the shape operator and v is the unit vector from the
// surface point to the eye. Only the part of the zero set where the
// derivative d = g . normalize(w) of kr along the projected view direction
// exceeds minDerivative is kept. Both kr and d are linear inside a triangle,
// so the extracted line passes through the triangle interior instead of
// following its edges.
//
// The input must be an orientation-consistent triangle manifold (boundaries
// are allowed). Vertices are welded by exact position equality only; no
// distance-based welding is used. Stitching of the extracted pieces uses the
// original vertex and edge topology, never floating-point proximity.

var (
	// ErrSuggestiveNonFinite reports NaN or infinite input geometry.
	ErrSuggestiveNonFinite = errors.New("ln: suggestive contours require finite mesh and eye coordinates")
	// ErrSuggestiveNegativeDerivative reports an invalid derivative threshold.
	ErrSuggestiveNegativeDerivative = errors.New("ln: suggestive contours require a finite, non-negative minDerivative")
	// ErrSuggestiveNonManifold reports a mesh that is not a consistently
	// oriented triangle manifold.
	ErrSuggestiveNonManifold = errors.New("ln: suggestive contours require a consistently oriented triangle manifold mesh")
)

// Mat3 is a 3x3 matrix in row-major order. SuggestiveContourField uses it to
// report the shape operator in world coordinates.
type Mat3 [3][3]float64

// MulVec multiplies the matrix by a column vector.
func (m Mat3) MulVec(v Vector) Vector {
	return Vector{
		m[0][0]*v.X + m[0][1]*v.Y + m[0][2]*v.Z,
		m[1][0]*v.X + m[1][1]*v.Y + m[1][2]*v.Z,
		m[2][0]*v.X + m[2][1]*v.Y + m[2][2]*v.Z,
	}
}

// SuggestiveContourField exposes the per-vertex surface quantities behind
// SuggestivePaths.
//
//   - Positions and Normals are the welded mesh vertices and their unit,
//     area-weighted normals.
//   - Kernels[i] is the shape operator S = dn/dp in world coordinates,
//     restricted to the tangent plane (Kernels[i] * n == 0).
//   - K is the radial curvature kr and D is the derivative d. They depend on
//     the eye and on whether the vertex survived all filters.
//   - Valid marks vertices that contribute to extraction: finite area,
//     full-rank shape fit, n.v > 0, ||w|| > 1e-8 and a full-rank gradient
//     fit.
//   - PrincipalMin/PrincipalMax are the principal curvatures of S.
//
// The tangent basis used internally is arbitrary; K, D, Kernels and the
// extracted world-space lines do not depend on it.
type SuggestiveContourField struct {
	Positions    []Vector
	Normals      []Vector
	Kernels      []Mat3
	K            []float64
	D            []float64
	Valid        []bool
	PrincipalMin []float64
	PrincipalMax []float64
}

type suggestiveFace struct {
	a, b, c int
}

type suggestiveTopology struct {
	positions []Vector
	faces     []suggestiveFace
	rings     [][]int
}

type suggestiveGeometry struct {
	normals []Vector
	basis1  []Vector
	basis2  []Vector
	// Symmetric shape operator in the (basis1, basis2) tangent basis:
	// S2 = [[sa, sb], [sb, sc]].
	sa, sb, sc   []float64
	valid        []bool
	principalMin []float64
	principalMax []float64
}

type suggestiveView struct {
	topo  *suggestiveTopology
	geom  *suggestiveGeometry
	k, d  []float64
	valid []bool
}

func isFiniteFloat(f float64) bool {
	return !math.IsNaN(f) && !math.IsInf(f, 0)
}

func vectorIsFinite(v Vector) bool {
	return isFiniteFloat(v.X) && isFiniteFloat(v.Y) && isFiniteFloat(v.Z)
}

func meshTrianglesFinite(triangles []*Triangle) bool {
	for _, t := range triangles {
		if t == nil || !vectorIsFinite(t.V1) || !vectorIsFinite(t.V2) || !vectorIsFinite(t.V3) {
			return false
		}
	}
	return true
}

func (m *Mesh) checkSuggestiveInput(eye Vector, checkThreshold bool, minDerivative float64) error {
	if !vectorIsFinite(eye) || !meshTrianglesFinite(m.Triangles) {
		return ErrSuggestiveNonFinite
	}
	if checkThreshold && (!isFiniteFloat(minDerivative) || minDerivative < 0) {
		return ErrSuggestiveNegativeDerivative
	}
	return nil
}

// buildSuggestiveTopology welds the triangle soup by exact position, ignores
// zero-area faces and validates that the result is an oriented manifold with
// manifold vertices (a single fan or chain of faces around every vertex).
func buildSuggestiveTopology(triangles []*Triangle) (*suggestiveTopology, error) {
	index := make(map[Vector]int)
	positions := make([]Vector, 0, len(triangles)*3)
	vertexOf := func(v Vector) int {
		if i, ok := index[v]; ok {
			return i
		}
		i := len(positions)
		index[v] = i
		positions = append(positions, v)
		return i
	}
	faces := make([]suggestiveFace, 0, len(triangles))
	for _, t := range triangles {
		a := vertexOf(t.V1)
		b := vertexOf(t.V2)
		c := vertexOf(t.V3)
		if a == b || b == c || c == a {
			continue
		}
		e1 := t.V2.Sub(t.V1)
		e2 := t.V3.Sub(t.V1)
		if e1.Cross(e2).LengthSquared() == 0 {
			continue // zero-area face
		}
		faces = append(faces, suggestiveFace{a, b, c})
	}

	type edgeUse struct {
		increasing bool
	}
	edges := make(map[[2]int][]edgeUse)
	addEdge := func(u, v int) {
		key := [2]int{u, v}
		if key[0] > key[1] {
			key[0], key[1] = key[1], key[0]
		}
		edges[key] = append(edges[key], edgeUse{u < v})
	}
	for _, f := range faces {
		addEdge(f.a, f.b)
		addEdge(f.b, f.c)
		addEdge(f.c, f.a)
	}
	for _, uses := range edges {
		if len(uses) > 2 {
			return nil, ErrSuggestiveNonManifold
		}
		if len(uses) == 2 && uses[0].increasing == uses[1].increasing {
			return nil, ErrSuggestiveNonManifold
		}
	}

	// Vertex manifoldness: the link graph around every vertex must be a
	// single chain or cycle (each link vertex appears at most twice and the
	// link is connected).
	linkVertices := make([]map[int]bool, len(positions))
	linkAdj := make([]map[int][]int, len(positions))
	linkDegree := make([]map[int]int, len(positions))
	for i := range positions {
		linkVertices[i] = make(map[int]bool)
		linkAdj[i] = make(map[int][]int)
		linkDegree[i] = make(map[int]int)
	}
	for _, f := range faces {
		addLink := func(center, x, y int) {
			linkVertices[center][x] = true
			linkVertices[center][y] = true
			linkDegree[center][x]++
			linkDegree[center][y]++
			linkAdj[center][x] = append(linkAdj[center][x], y)
			linkAdj[center][y] = append(linkAdj[center][y], x)
		}
		addLink(f.a, f.b, f.c)
		addLink(f.b, f.c, f.a)
		addLink(f.c, f.a, f.b)
	}
	for v, neighbors := range linkVertices {
		if len(neighbors) == 0 {
			continue
		}
		for x := range neighbors {
			if linkDegree[v][x] > 2 {
				return nil, ErrSuggestiveNonManifold
			}
		}
		var start int
		for x := range neighbors {
			start = x
			break
		}
		visited := map[int]bool{start: true}
		stack := []int{start}
		for len(stack) > 0 {
			x := stack[len(stack)-1]
			stack = stack[:len(stack)-1]
			for _, y := range linkAdj[v][x] {
				if !visited[y] {
					visited[y] = true
					stack = append(stack, y)
				}
			}
		}
		if len(visited) != len(neighbors) {
			return nil, ErrSuggestiveNonManifold
		}
	}

	rings := make([][]int, len(positions))
	seen := make([]map[int]bool, len(positions))
	for i := range seen {
		seen[i] = make(map[int]bool)
	}
	addNeighbor := func(i, j int) {
		if i == j || seen[i][j] {
			return
		}
		seen[i][j] = true
		rings[i] = append(rings[i], j)
	}
	for _, f := range faces {
		addNeighbor(f.a, f.b)
		addNeighbor(f.a, f.c)
		addNeighbor(f.b, f.a)
		addNeighbor(f.b, f.c)
		addNeighbor(f.c, f.a)
		addNeighbor(f.c, f.b)
	}
	return &suggestiveTopology{positions, faces, rings}, nil
}

// tangentBasis returns an arbitrary orthonormal basis of the tangent plane.
func tangentBasis(n Vector) (Vector, Vector) {
	axis := n.MinAxis()
	t1 := axis.Sub(n.MulScalar(axis.Dot(n)))
	if t1.LengthSquared() == 0 {
		t1 = Vector{0, 0, 1}.Sub(n.MulScalar(n.Z))
	}
	t1 = t1.Normalize()
	t2 := n.Cross(t1).Normalize()
	return t1, t2
}

// solveSymmetric3 solves the 3x3 normal equations of the symmetric shape
// operator fit and reports rank deficiency.
func solveSymmetric3(mat [3][3]float64, rhs [3]float64) ([3]float64, bool) {
	scale := 0.0
	for i := 0; i < 3; i++ {
		for j := 0; j < 3; j++ {
			if a := math.Abs(mat[i][j]); a > scale {
				scale = a
			}
		}
	}
	if scale == 0 || !isFiniteFloat(scale) {
		return [3]float64{}, false
	}
	a := mat
	b := rhs
	for col := 0; col < 3; col++ {
		pivot := col
		best := math.Abs(a[col][col])
		for r := col + 1; r < 3; r++ {
			if v := math.Abs(a[r][col]); v > best {
				best = v
				pivot = r
			}
		}
		if best <= 1e-12*scale {
			return [3]float64{}, false
		}
		if pivot != col {
			a[col], a[pivot] = a[pivot], a[col]
			b[col], b[pivot] = b[pivot], b[col]
		}
		inv := 1 / a[col][col]
		for r := col + 1; r < 3; r++ {
			f := a[r][col] * inv
			if f == 0 {
				continue
			}
			for c := col; c < 3; c++ {
				a[r][c] -= f * a[col][c]
			}
			b[r] -= f * b[col]
		}
	}
	var x [3]float64
	for r := 2; r >= 0; r-- {
		sum := b[r]
		for c := r + 1; c < 3; c++ {
			sum -= a[r][c] * x[c]
		}
		x[r] = sum / a[r][r]
	}
	for _, v := range x {
		if !isFiniteFloat(v) {
			return [3]float64{}, false
		}
	}
	return x, true
}

// solveSymmetric2 solves the 2x2 normal equations of the tangential gradient
// fit and reports rank deficiency.
func solveSymmetric2(m00, m01, m11, b0, b1 float64) (float64, float64, bool) {
	det := m00*m11 - m01*m01
	scale := math.Max(m00*m11, 1e-300)
	if !isFiniteFloat(det) || math.Abs(det) <= 1e-12*scale {
		return 0, 0, false
	}
	gx := (m11*b0 - m01*b1) / det
	gy := (m00*b1 - m01*b0) / det
	if !isFiniteFloat(gx) || !isFiniteFloat(gy) {
		return 0, 0, false
	}
	return gx, gy, true
}

// buildSuggestiveGeometry computes normals, tangent bases and shape operators.
// These are independent of the eye.
func buildSuggestiveGeometry(topo *suggestiveTopology) *suggestiveGeometry {
	n := len(topo.positions)
	g := &suggestiveGeometry{
		normals:      make([]Vector, n),
		basis1:       make([]Vector, n),
		basis2:       make([]Vector, n),
		sa:           make([]float64, n),
		sb:           make([]float64, n),
		sc:           make([]float64, n),
		valid:        make([]bool, n),
		principalMin: make([]float64, n),
		principalMax: make([]float64, n),
	}
	// Vertex normals from the sum of oriented triangle area vectors.
	for _, f := range topo.faces {
		p1 := topo.positions[f.a]
		p2 := topo.positions[f.b]
		p3 := topo.positions[f.c]
		area := p2.Sub(p1).Cross(p3.Sub(p1)) // twice the area vector
		g.normals[f.a] = g.normals[f.a].Add(area)
		g.normals[f.b] = g.normals[f.b].Add(area)
		g.normals[f.c] = g.normals[f.c].Add(area)
	}
	// Normalize every normal before any vertex uses its neighbors.
	for i := range g.normals {
		l2 := g.normals[i].LengthSquared()
		if l2 == 0 || !isFiniteFloat(l2) {
			continue
		}
		g.normals[i] = g.normals[i].DivScalar(math.Sqrt(l2))
	}
	for i := range g.normals {
		if g.normals[i].LengthSquared() == 0 {
			continue
		}
		t1, t2 := tangentBasis(g.normals[i])
		g.basis1[i], g.basis2[i] = t1, t2

		// Fit the symmetric shape operator S = dn/dp in the tangent basis by
		// minimizing sum ||S p - q||^2 over the unique one-ring, where p and
		// q are the projections of the position and normal differences.
		var mat [3][3]float64
		var rhs [3]float64
		samples := 0
		for _, j := range topo.rings[i] {
			if g.normals[j].LengthSquared() == 0 {
				continue
			}
			r := topo.positions[j].Sub(topo.positions[i])
			px, py := r.Dot(t1), r.Dot(t2)
			if px*px+py*py == 0 {
				continue
			}
			dn := g.normals[j].Sub(g.normals[i])
			qx, qy := dn.Dot(t1), dn.Dot(t2)
			mat[0][0] += px * px
			mat[0][1] += px * py
			mat[1][0] += px * py
			mat[1][1] += px*px + py*py
			mat[1][2] += px * py
			mat[2][1] += px * py
			mat[2][2] += py * py
			rhs[0] += px * qx
			rhs[1] += px*qy + py*qx
			rhs[2] += py * qy
			samples++
		}
		if samples < 2 {
			continue
		}
		sol, ok := solveSymmetric3(mat, rhs)
		if !ok {
			continue
		}
		g.sa[i], g.sb[i], g.sc[i] = sol[0], sol[1], sol[2]
		mean := 0.5 * (sol[0] + sol[2])
		disc := math.Sqrt(0.25*(sol[0]-sol[2])*(sol[0]-sol[2]) + sol[1]*sol[1])
		g.principalMin[i] = mean - disc
		g.principalMax[i] = mean + disc
		g.valid[i] = true
	}
	return g
}

// suggestiveData returns the cached topology and geometry, rebuilding after a
// Transform. Errors are not cached.
func (m *Mesh) suggestiveData() (*suggestiveTopology, *suggestiveGeometry, error) {
	if m.suggestiveTopo == nil {
		topo, err := buildSuggestiveTopology(m.Triangles)
		if err != nil {
			return nil, nil, err
		}
		m.suggestiveTopo = topo
		m.suggestiveGeom = buildSuggestiveGeometry(topo)
	}
	return m.suggestiveTopo, m.suggestiveGeom, nil
}

// computeSuggestiveView evaluates the eye-dependent field. Only the
// eye-independent topology and geometry are cached on the mesh, so views of a
// shared mesh can be interleaved safely.
func (m *Mesh) computeSuggestiveView(eye Vector) (*suggestiveView, error) {
	topo, geom, err := m.suggestiveData()
	if err != nil {
		return nil, err
	}
	n := len(topo.positions)
	k := make([]float64, n)
	d := make([]float64, n)
	krValid := make([]bool, n)
	wx := make([]float64, n)
	wy := make([]float64, n)
	ww := make([]float64, n)
	for i := 0; i < n; i++ {
		if !geom.valid[i] || !vectorIsFinite(topo.positions[i]) {
			continue
		}
		v := eye.Sub(topo.positions[i])
		l := v.Length()
		if l == 0 || !isFiniteFloat(l) {
			continue
		}
		v = v.DivScalar(l)
		nv := geom.normals[i].Dot(v)
		if nv <= 0 {
			continue
		}
		w := v.Sub(geom.normals[i].MulScalar(nv))
		wwi := w.LengthSquared()
		if wwi <= 1e-16 || !isFiniteFloat(wwi) {
			continue
		}
		t1, t2 := geom.basis1[i], geom.basis2[i]
		x, y := w.Dot(t1), w.Dot(t2)
		k[i] = (geom.sa[i]*x*x + 2*geom.sb[i]*x*y + geom.sc[i]*y*y) / wwi
		if !isFiniteFloat(k[i]) {
			continue
		}
		krValid[i] = true
		wx[i], wy[i], ww[i] = x, y, wwi
	}

	// Fit the tangential gradient of kr on the one-ring. Neighbor validity is
	// the kr-stage validity so the fit is independent of evaluation order.
	valid := make([]bool, n)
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
		dx := (gx*wx[i] + gy*wy[i]) / math.Sqrt(ww[i])
		if !isFiniteFloat(dx) {
			continue
		}
		d[i] = dx
		valid[i] = true
	}
	return &suggestiveView{topo, geom, k, d, valid}, nil
}

// SuggestiveContourField evaluates the per-vertex field used by
// SuggestivePaths for the given eye. It is intended for inspection and
// testing. An invalid eye or non-finite mesh returns ErrSuggestiveNonFinite.
func (m *Mesh) SuggestiveContourField(eye Vector) (*SuggestiveContourField, error) {
	if err := m.checkSuggestiveInput(eye, false, 0); err != nil {
		return nil, err
	}
	view, err := m.computeSuggestiveView(eye)
	if err != nil {
		return nil, err
	}
	geom := view.geom
	n := len(view.topo.positions)
	field := &SuggestiveContourField{
		Positions:    append([]Vector(nil), view.topo.positions...),
		Normals:      append([]Vector(nil), geom.normals...),
		Kernels:      make([]Mat3, n),
		K:            view.k,
		D:            view.d,
		Valid:        view.valid,
		PrincipalMin: append([]float64(nil), geom.principalMin...),
		PrincipalMax: append([]float64(nil), geom.principalMax...),
	}
	for i := 0; i < n; i++ {
		if !geom.valid[i] {
			continue
		}
		t1, t2 := geom.basis1[i], geom.basis2[i]
		a, b, c := geom.sa[i], geom.sb[i], geom.sc[i]
		for row := 0; row < 3; row++ {
			for col := 0; col < 3; col++ {
				field.Kernels[i][row][col] =
					a*vecComponent(t1, row)*vecComponent(t1, col) +
						b*(vecComponent(t1, row)*vecComponent(t2, col)+vecComponent(t2, row)*vecComponent(t1, col)) +
						c*vecComponent(t2, row)*vecComponent(t2, col)
			}
		}
	}
	return field, nil
}

func vecComponent(v Vector, row int) float64 {
	switch row {
	case 0:
		return v.X
	case 1:
		return v.Y
	default:
		return v.Z
	}
}

// SuggestivePaths extracts view-dependent suggestive-contour lines as seen
// from eye. Lines are the zero set of kr clipped to d > minDerivative; they
// pass through triangle interiors rather than following mesh edges.
//
// The mesh must be an orientation-consistent triangle manifold. Vertices are
// welded by exact position only. Non-finite input, a negative minDerivative
// and non-manifold connections return an error, and an error does not
// invalidate later successful queries.
func (m *Mesh) SuggestivePaths(eye Vector, minDerivative float64) (Paths, error) {
	if err := m.checkSuggestiveInput(eye, true, minDerivative); err != nil {
		return nil, err
	}
	view, err := m.computeSuggestiveView(eye)
	if err != nil {
		return nil, err
	}
	return view.extract(minDerivative), nil
}

// suggestiveEnd is the stable topological identity of a contour endpoint.
//
//	kind 1: mesh vertex a
//	kind 2: interior point of mesh edge (a,b)
//	kind 3: derivative cut in triangle a, slot b
//	kind 4: derivative cut on mesh edge (a,b), adjacent to kept vertex c
type suggestiveEnd struct {
	kind uint8
	a    int32
	b    int32
	c    int32
}

func vertexEnd(v int) suggestiveEnd { return suggestiveEnd{kind: 1, a: int32(v)} }

func edgeEnd(u, v int) suggestiveEnd {
	if u > v {
		u, v = v, u
	}
	return suggestiveEnd{kind: 2, a: int32(u), b: int32(v)}
}

func cutEnd(tri, slot int) suggestiveEnd {
	return suggestiveEnd{kind: 3, a: int32(tri), b: int32(slot)}
}

func edgeCutEnd(u, v, kept int) suggestiveEnd {
	if u > v {
		u, v = v, u
	}
	return suggestiveEnd{kind: 4, a: int32(u), b: int32(v), c: int32(kept)}
}

func endLess(p, q suggestiveEnd) bool {
	if p.kind != q.kind {
		return p.kind < q.kind
	}
	if p.a != q.a {
		return p.a < q.a
	}
	if p.b != q.b {
		return p.b < q.b
	}
	return p.c < q.c
}

type suggestiveCorner struct {
	pos Vector
	id  suggestiveEnd
	d   float64
}

type suggestiveSegment struct {
	a, b     Vector
	idA, idB suggestiveEnd
}

// clipChord keeps the part of a chord where the linearly interpolated
// derivative exceeds want. Both cut endpoints are preserved. When a cut
// coincides exactly with an endpoint its identity is retained so the piece can
// still stitch to its neighbours; otherwise the new cut point carries no
// identity and the caller assigns one.
func clipChord(p, q suggestiveCorner, want float64) []suggestiveCorner {
	pIn := p.d > want
	qIn := q.d > want
	if !pIn && !qIn {
		return nil
	}
	if pIn && qIn {
		return []suggestiveCorner{p, q}
	}
	f := (want - p.d) / (q.d - p.d)
	if !(f >= 0 && f <= 1) || !isFiniteFloat(f) {
		return nil
	}
	var cut suggestiveCorner
	switch {
	case f == 0:
		cut = p
	case f == 1:
		cut = q
	default:
		cut = suggestiveCorner{pos: p.pos.Add(q.pos.Sub(p.pos).MulScalar(f)), d: want}
	}
	if pIn {
		return []suggestiveCorner{p, cut}
	}
	return []suggestiveCorner{cut, q}
}

func (v *suggestiveView) extract(minDerivative float64) Paths {
	b := newSuggestiveBuilder()
	pos := v.topo.positions
	for fi, f := range v.topo.faces {
		ia, ib, ic := f.a, f.b, f.c
		if !v.valid[ia] || !v.valid[ib] || !v.valid[ic] {
			continue
		}
		k1, k2, k3 := v.k[ia], v.k[ib], v.k[ic]
		d1, d2, d3 := v.d[ia], v.d[ib], v.d[ic]
		zeros := 0
		for _, kk := range [3]float64{k1, k2, k3} {
			if kk == 0 {
				zeros++
			}
		}
		if zeros == 3 {
			continue // entire face has kr == 0
		}
		vertexCorner := func(i int, dd float64) suggestiveCorner {
			return suggestiveCorner{pos: pos[i], id: vertexEnd(i), d: dd}
		}
		edgeCorner := func(u, w int, ku, kw, du, dw float64) suggestiveCorner {
			alpha := ku / (ku - kw)
			if alpha == 0 {
				return vertexCorner(u, du)
			}
			if alpha == 1 {
				return vertexCorner(w, dw)
			}
			p := pos[u].Add(pos[w].Sub(pos[u]).MulScalar(alpha))
			return suggestiveCorner{pos: p, id: edgeEnd(u, w), d: du + alpha*(dw-du)}
		}
		var corners []suggestiveCorner
		var edgeA, edgeB int
		switch zeros {
		case 2:
			switch {
			case k1 == 0 && k2 == 0:
				edgeA, edgeB = ia, ib
			case k2 == 0 && k3 == 0:
				edgeA, edgeB = ib, ic
			default:
				edgeA, edgeB = ic, ia
			}
			corners = []suggestiveCorner{vertexCorner(edgeA, v.d[edgeA]), vertexCorner(edgeB, v.d[edgeB])}
		case 1:
			if k1 == 0 {
				if k2*k3 < 0 {
					corners = []suggestiveCorner{vertexCorner(ia, d1), edgeCorner(ib, ic, k2, k3, d2, d3)}
				}
			} else if k2 == 0 {
				if k3*k1 < 0 {
					corners = []suggestiveCorner{vertexCorner(ib, d2), edgeCorner(ic, ia, k3, k1, d3, d1)}
				}
			} else if k1*k2 < 0 {
				corners = []suggestiveCorner{vertexCorner(ic, d3), edgeCorner(ia, ib, k1, k2, d1, d2)}
			}
		default:
			if k1*k2 < 0 {
				corners = append(corners, edgeCorner(ia, ib, k1, k2, d1, d2))
			}
			if k2*k3 < 0 {
				corners = append(corners, edgeCorner(ib, ic, k2, k3, d2, d3))
			}
			if k3*k1 < 0 {
				corners = append(corners, edgeCorner(ic, ia, k3, k1, d3, d1))
			}
		}
		if len(corners) != 2 {
			continue
		}
		pieces := clipChord(corners[0], corners[1], minDerivative)
		if len(pieces) != 2 {
			continue
		}
		for i := range pieces {
			if pieces[i].id.kind != 0 {
				continue
			}
			if zeros == 2 {
				// The cut lies on the shared mesh edge; key it by the edge
				// and the kept endpoint. d is per-vertex, so the larger-d
				// endpoint is the same vertex in both adjacent faces.
				kept := edgeA
				if v.d[edgeB] > v.d[edgeA] {
					kept = edgeB
				}
				pieces[i].id = edgeCutEnd(edgeA, edgeB, kept)
			} else {
				pieces[i].id = cutEnd(fi, i)
			}
		}
		b.add(pieces[0], pieces[1])
	}
	return b.paths()
}

type suggestiveBuilder struct {
	segments []suggestiveSegment
	seen     map[[2]suggestiveEnd]bool
}

func newSuggestiveBuilder() *suggestiveBuilder {
	return &suggestiveBuilder{seen: make(map[[2]suggestiveEnd]bool)}
}

func (b *suggestiveBuilder) add(p, q suggestiveCorner) {
	if !vectorIsFinite(p.pos) || !vectorIsFinite(q.pos) {
		return
	}
	if p.pos.DistanceSquared(q.pos) == 0 {
		return
	}
	if p.id == q.id {
		return
	}
	key := [2]suggestiveEnd{p.id, q.id}
	if endLess(key[1], key[0]) {
		key[0], key[1] = key[1], key[0]
	}
	if b.seen[key] {
		return
	}
	b.seen[key] = true
	b.segments = append(b.segments, suggestiveSegment{a: p.pos, b: q.pos, idA: p.id, idB: q.id})
}

func (b *suggestiveBuilder) paths() Paths {
	incident := make(map[suggestiveEnd][]int)
	for i, s := range b.segments {
		incident[s.idA] = append(incident[s.idA], i)
		incident[s.idB] = append(incident[s.idB], i)
	}
	used := make([]bool, len(b.segments))
	var result Paths
	for start := range b.segments {
		if used[start] {
			continue
		}
		used[start] = true
		// Extend the tail.
		var tail []Vector
		cur := b.segments[start].idB
		for {
			next := -1
			free := 0
			for _, j := range incident[cur] {
				if !used[j] {
					free++
					next = j
				}
			}
			if free != 1 {
				break
			}
			used[next] = true
			if b.segments[next].idA == cur {
				tail = append(tail, b.segments[next].b)
				cur = b.segments[next].idB
			} else {
				tail = append(tail, b.segments[next].a)
				cur = b.segments[next].idA
			}
		}
		// Extend the head.
		var head []Vector
		cur = b.segments[start].idA
		for {
			next := -1
			free := 0
			for _, j := range incident[cur] {
				if !used[j] {
					free++
					next = j
				}
			}
			if free != 1 {
				break
			}
			used[next] = true
			if b.segments[next].idB == cur {
				head = append(head, b.segments[next].a)
				cur = b.segments[next].idA
			} else {
				head = append(head, b.segments[next].b)
				cur = b.segments[next].idB
			}
		}
		path := make(Path, 0, len(head)+2+len(tail))
		for i := len(head) - 1; i >= 0; i-- {
			path = append(path, head[i])
		}
		path = append(path, b.segments[start].a, b.segments[start].b)
		path = append(path, tail...)
		result = append(result, path)
	}
	// Drop non-finite paths and collapse consecutive duplicate positions.
	var clean Paths
	for _, path := range result {
		var out Path
		ok := true
		for _, p := range path {
			if !vectorIsFinite(p) {
				ok = false
				break
			}
			if len(out) > 0 && out[len(out)-1] == p {
				continue
			}
			out = append(out, p)
		}
		if ok && len(out) > 1 {
			clean = append(clean, out)
		}
	}
	return clean
}
