// Extracts one branch of the two-sheet example field and writes it as OBJ.
//
//   component <output.obj>
//
// The field is -1 exactly at the lattice points (1,1,1) and (2,2,2) and +3
// everywhere else on a 4x4x4 unit-cell grid at the origin.  The two sheets
// share the cell (1,1,1) but are disjoint; the seed edge selects the sheet
// around (1,1,1).

#include "surface_component.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iomanip>

namespace {

float example_field(float x, float y, float z)
{
	int const i = static_cast<int>(std::lround(x));
	int const j = static_cast<int>(std::lround(y));
	int const k = static_cast<int>(std::lround(z));
	if ((i == 1 && j == 1 && k == 1) || (i == 2 && j == 2 && k == 2)) return -1.f;
	return 3.f;
}

} // namespace

int main(int argc, char** argv)
{
	if (argc != 2)
	{
		std::fprintf(stderr, "usage: %s <output.obj>\n", argv[0]);
		return 2;
	}

	isosurface::regular_grid_t const grid{0.f, 0.f, 0.f, 1.f, 1.f, 1.f, 4u, 4u, 4u};
	isosurface::grid_edge_t const seed{0, 1, 1, 0};

	isosurface::component_result_t const result =
		isosurface::surface_component(example_field, grid, seed, 0.f, 64u);

	std::ofstream out(argv[1]);
	if (!out)
	{
		std::fprintf(stderr, "cannot open %s\n", argv[1]);
		return 1;
	}

	out << std::setprecision(9);
	for (int r = 0; r < result.mesh.V.rows(); ++r)
		out << "v " << result.mesh.V(r, 0) << ' ' << result.mesh.V(r, 1) << ' '
		    << result.mesh.V(r, 2) << '\n';
	for (int r = 0; r < result.mesh.F.rows(); ++r)
		out << "f " << result.mesh.F(r, 0) + 1 << ' ' << result.mesh.F(r, 1) + 1 << ' '
		    << result.mesh.F(r, 2) + 1 << '\n';

	return 0;
}
