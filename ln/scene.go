package ln

type Scene struct {
	Shapes []Shape
	Tree   *Tree

	// meshRevisions records the geometry revision of each *Mesh that the
	// current Tree was built from. When a mesh is transformed, Compile
	// rebuilds the tree so occlusion reflects the new geometry.
	meshRevisions map[*Mesh]uint64
}

func (s *Scene) Compile() {
	for _, shape := range s.Shapes {
		shape.Compile()
	}
	if s.Tree != nil {
		if len(s.meshRevisions) != 0 {
			for mesh, rev := range s.meshRevisions {
				if mesh.revision != rev {
					s.Tree = nil
					break
				}
			}
		}
	}
	if s.Tree == nil {
		s.Tree = NewTree(s.Shapes)
		s.meshRevisions = make(map[*Mesh]uint64)
		for _, shape := range s.Shapes {
			if mesh, ok := shape.(*Mesh); ok {
				s.meshRevisions[mesh] = mesh.revision
			}
		}
	}
}

func (s *Scene) Add(shape Shape) {
	s.Shapes = append(s.Shapes, shape)
}

func (s *Scene) Intersect(r Ray) Hit {
	return s.Tree.Intersect(r)
}

func (s *Scene) Visible(eye, point Vector) bool {
	v := eye.Sub(point)
	r := Ray{point, v.Normalize()}
	hit := s.Intersect(r)
	return hit.T >= v.Length()
}

func (s *Scene) Paths() Paths {
	var result Paths
	for _, shape := range s.Shapes {
		result = append(result, shape.Paths()...)
	}
	return result
}

// SuggestivePaths returns the sectional paths of every shape in the scene:
// *Mesh shapes contribute their view-dependent suggestive contours and all
// other shapes contribute their ordinary Paths.
func (s *Scene) SuggestivePaths(eye Vector, minDerivative float64) (Paths, error) {
	var result Paths
	for _, shape := range s.Shapes {
		if mesh, ok := shape.(*Mesh); ok {
			paths, err := mesh.SuggestivePaths(eye, minDerivative)
			if err != nil {
				return nil, err
			}
			result = append(result, paths...)
			continue
		}
		result = append(result, shape.Paths()...)
	}
	return result, nil
}

func (s *Scene) Render(eye, center, up Vector, width, height, fovy, near, far, step float64) Paths {
	aspect := width / height
	matrix := LookAt(eye, center, up)
	matrix = matrix.Perspective(fovy, aspect, near, far)
	return s.RenderWithMatrix(matrix, eye, width, height, step)
}

func (s *Scene) RenderWithMatrix(matrix Matrix, eye Vector, width, height, step float64) Paths {
	s.Compile()
	paths := s.Paths()
	if step > 0 {
		paths = paths.Chop(step)
	}
	paths = paths.Filter(&ClipFilter{matrix, eye, s})
	if step > 0 {
		paths = paths.Simplify(1e-6)
	}
	matrix = Translate(Vector{1, 1, 0}).Scale(Vector{width / 2, height / 2, 0})
	paths = paths.Transform(matrix)
	return paths
}

// RenderSuggestive renders the scene with suggestive contours instead of the
// mesh wireframe. Camera parameters match Render; minDerivative is applied to
// the radial-curvature derivative. It returns an error from the suggestive
// extraction (for example a non-manifold mesh or invalid inputs).
func (s *Scene) RenderSuggestive(eye, center, up Vector, width, height, fovy, near, far, step, minDerivative float64) (Paths, error) {
	aspect := width / height
	matrix := LookAt(eye, center, up)
	matrix = matrix.Perspective(fovy, aspect, near, far)
	return s.RenderSuggestiveWithMatrix(matrix, eye, width, height, step, minDerivative)
}

// RenderSuggestiveWithMatrix is RenderSuggestive with an explicit view matrix.
func (s *Scene) RenderSuggestiveWithMatrix(matrix Matrix, eye Vector, width, height, step, minDerivative float64) (Paths, error) {
	s.Compile()
	paths, err := s.SuggestivePaths(eye, minDerivative)
	if err != nil {
		return nil, err
	}
	if step > 0 {
		paths = paths.Chop(step)
	}
	paths = paths.Filter(&ClipFilter{matrix, eye, s})
	if step > 0 {
		paths = paths.Simplify(1e-6)
	}
	matrix = Translate(Vector{1, 1, 0}).Scale(Vector{width / 2, height / 2, 0})
	paths = paths.Transform(matrix)
	return paths, nil
}
