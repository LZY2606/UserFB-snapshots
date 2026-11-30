#include "surface_component.h"

#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>

namespace {

// Reference field of the task: a 4x4x4 unit grid with two isolated negative
// samples and a positive background.
float dual_blob_field(float x, float y, float z)
{
	bool const first_blob = (x == 1.f && y == 1.f && z == 1.f);
	bool const second_blob = (x == 2.f && y == 2.f && z == 2.f);
	return (first_blob || second_blob) ? -1.f : 3.f;
}

} // namespace

int main(int argc, char** argv)
{
	if (argc != 2)
	{
		std::fprintf(stderr, "usage: %s output.obj\n", argv[0]);
		return 2;
	}

	isosurface::regular_grid_t const grid{0.f, 0.f, 0.f, 1.f, 1.f, 1.f, 4, 4, 4};
	// Seed on the x edge with lower endpoint (0, 1, 1): selects the disk
	// component around the negative sample (1, 1, 1).
	isosurface::grid_edge_t const seed{0, 1, 1, 0};

	isosurface::surface_component_result_t result;
	try
	{
		result = isosurface::surface_component(dual_blob_field, grid, seed, 0.f, 1024);
	}
	catch (std::exception const& error)
	{
		std::fprintf(stderr, "surface_component failed: %s\n", error.what());
		return 1;
	}

	std::FILE* output = std::fopen(argv[1], "w");
	if (output == nullptr)
	{
		std::fprintf(stderr, "cannot open %s for writing\n", argv[1]);
		return 1;
	}

	std::fprintf(
		output,
		"# connected surface component through seed edge (0,1,1), axis 0\n");
	std::fprintf(
		output,
		"# decoded_cells=%zu callback_samples=%zu patch_cells=%zu\n",
		result.decoded_cell_count,
		result.callback_count,
		result.patch_cells.size());

	for (int v = 0; v < result.mesh.V.rows(); ++v)
	{
		std::fprintf(
			output,
			"v %.9g %.9g %.9g\n",
			result.mesh.V(v, 0),
			result.mesh.V(v, 1),
			result.mesh.V(v, 2));
	}
	for (int f = 0; f < result.mesh.F.rows(); ++f)
	{
		// OBJ faces are one-based.
		std::fprintf(
			output,
			"f %d %d %d\n",
			result.mesh.F(f, 0) + 1,
			result.mesh.F(f, 1) + 1,
			result.mesh.F(f, 2) + 1);
	}

	std::fclose(output);
	std::printf(
		"wrote %s: vertices=%ld triangles=%ld cells=%zu callbacks=%zu\n",
		argv[1],
		long(result.mesh.V.rows()),
		long(result.mesh.F.rows()),
		result.decoded_cell_count,
		result.callback_count);
	return 0;
}
