// Copyright 2026 The Manifold Authors.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

// Demonstrates RefinePreservingSurface: a model mixing smooth triangle patches
// (the sphere) with interior-marked quad patches (the planar cube faces),
// refined over several rounds along the original surface, then forked into two
// branches carrying different affine transforms. The refined result is
// written to the OBJ path given as the only command-line argument.

#include <fstream>
#include <iostream>
#include <stdexcept>

#include "manifold/manifold.h"
#include "manifold/refinement_atlas.h"

using namespace manifold;

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: " << argv[0] << " output.obj\n";
    return 2;
  }

  // The cube's planar face pairs get marked as interior quads by
  // SmoothByNormals, while the geodesic sphere stays triangle patches.
  Manifold cube = Manifold::Cube(vec3(1.0), true);
  Manifold sphere =
      Manifold::Sphere(0.35, 16).Translate(vec3(1.6, 0.0, 0.0));
  Manifold model = (cube + sphere)
                       .CalculateNormals(0, 30.0)
                       .SmoothByNormals();

  // Establish the atlas, then refine twice more; every round keeps evaluating
  // the same original smooth patches instead of re-fitting new tangents.
  Manifold refined = model.RefinePreservingSurface(3)
                         .RefinePreservingSurface(2)
                         .RefinePreservingSurface(2);

  // Two independent forks: non-uniform scale + rotation, and a mirror (which
  // reverses winding together with the lineage) plus a translation.
  Manifold branchA =
      refined.Scale(vec3(2.0, 1.0, 1.5))
          .Rotate(0.0, 35.0, 0.0)
          .RefinePreservingSurface(2);
  Manifold branchB =
      refined.Mirror(vec3(1.0, 0.0, 0.0))
          .Translate(vec3(-3.0, 0.0, 0.0))
          .RefinePreservingSurface(1);

  if (branchA.Status() != Manifold::Error::NoError ||
      branchB.Status() != Manifold::Error::NoError ||
      refined.RefinementSourceFaceCount() == 0 ||
      branchA.RefinementSourceFaceCount() !=
          refined.RefinementSourceFaceCount() ||
      branchB.RefinementSourceFaceCount() !=
          refined.RefinementSourceFaceCount()) {
    throw std::runtime_error("refinement atlas example failed");
  }

  std::ofstream out(argv[1]);
  if (!out) throw std::runtime_error("cannot open output OBJ path");
  if (!branchA.WriteOBJ(out)) throw std::runtime_error("WriteOBJ failed");
  std::cout << "REFINEMENT_ATLAS_EXAMPLE sources="
            << branchA.RefinementSourceFaceCount()
            << " tris=" << branchA.NumTri() << "\n";
  return 0;
}
