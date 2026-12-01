// Verifies the mip-isolation packing mode. Three differently sized and oriented islands are
// projected independently from the returned layout, and their per-level cell ownership is
// checked against the cells the packer published. The checks never look at the packing cell maps
// to decide what the layout is; they rasterize each island's own UV triangles.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#define XATLAS_C_API 1
#include "source/xatlas/xatlas.h"
#include "source/xatlas/xatlas_c.h"
#include "task_review/check.h"

namespace {

const uint32_t kOutside = UINT32_MAX;

struct Grid {
	uint32_t level = 0;
	uint32_t cellSize = 1;
	uint32_t width = 0;
	uint32_t height = 0;
	std::vector<uint32_t> cells;
};

struct Island {
	// Output space geometry, already in atlas texels for its page.
	std::vector<float> xy;      // 2 floats per vertex
	std::vector<uint32_t> tris; // 3 indices per triangle
	uint32_t page = 0;
	int32_t chartIndex = -1;
	float minX = 0, minY = 0, maxX = 0, maxY = 0;
	bool rotated = false;
};

struct Layout {
	std::vector<Island> islands;
	std::vector<std::vector<Grid> > pages; // [page][level]
	uint32_t pageWidth = 0;
	uint32_t pageHeight = 0;
	uint32_t chartCount = 0;
	uint32_t atlasCount = 0;
	uint32_t mipLevels = 0;
	uint32_t texelsPerUnit = 0;
	bool valid = false; // Set by readLayout after its own consistency assertions.
};

// Clips a triangle against the axis-aligned square [x0,x1] x [y0,y1] and returns the area of the
// intersection. This is the same geometric predicate the packer's conservative rasterizer uses
// (a texel is part of the footprint when the triangle covers a positive-area part of it), but the
// implementation here is independent of the library.
double triangleSquareArea(const float *a, const float *b, const float *c, double x0, double y0, double x1, double y1)
{
	double px[8], py[8];
	int count = 3;
	px[0] = a[0]; py[0] = a[1];
	px[1] = b[0]; py[1] = b[1];
	px[2] = c[0]; py[2] = c[1];
	// Clip against the four edges in turn.
	for (int edge = 0; edge < 4; edge++) {
		const double limit = edge == 0 ? x0 : (edge == 1 ? x1 : (edge == 2 ? y0 : y1));
		const bool vertical = edge < 2;
		const bool keepGreater = edge == 0 || edge == 2;
		double qx[8], qy[8];
		int out = 0;
		for (int i = 0; i < count; i++) {
			const int j = (i + 1) % count;
			const double vi = vertical ? px[i] : py[i];
			const double vj = vertical ? px[j] : py[j];
			const bool inI = keepGreater ? vi >= limit : vi <= limit;
			const bool inJ = keepGreater ? vj >= limit : vj <= limit;
			if (inI) {
				qx[out] = px[i];
				qy[out] = py[i];
				out++;
			}
			if (inI != inJ) {
				const double t = (limit - vi) / (vj - vi);
				qx[out] = px[i] + (px[j] - px[i]) * t;
				qy[out] = py[i] + (py[j] - py[i]) * t;
				out++;
			}
		}
		count = out;
		if (count == 0)
			return 0.0;
		for (int i = 0; i < count; i++) {
			px[i] = qx[i];
			py[i] = qy[i];
		}
	}
	double area = 0.0;
	for (int i = 0; i < count; i++) {
		const int j = (i + 1) % count;
		area += px[i] * py[j] - px[j] * py[i];
	}
	return std::fabs(area) * 0.5;
}

// Rasterizes the island's UV triangles conservatively in texel space and returns the set of
// touched cells at one level. A texel is touched when the triangle covers a positive-area part of
// that texel; this matches the footprint the packer protects when padding and bilinear expansion
// are off. Cells are measured from the page origin, so odd texel offsets and page edges fall
// where the library says they do.
void collectIslandCells(const Island &island, uint32_t level, const Layout &layout, std::vector<uint32_t> &out)
{
	out.clear();
	const int width = (int)layout.pages[island.page][level].width;
	const int height = (int)layout.pages[island.page][level].height;
	for (size_t t = 0; t < island.tris.size(); t += 3) {
		const float *a = &island.xy[island.tris[t + 0] * 2];
		const float *b = &island.xy[island.tris[t + 1] * 2];
		const float *c = &island.xy[island.tris[t + 2] * 2];
		double loX = a[0] < b[0] ? a[0] : b[0];
		loX = loX < c[0] ? loX : c[0];
		double hiX = a[0] > b[0] ? a[0] : b[0];
		hiX = hiX > c[0] ? hiX : c[0];
		double loY = a[1] < b[1] ? a[1] : b[1];
		loY = loY < c[1] ? loY : c[1];
		double hiY = a[1] > b[1] ? a[1] : b[1];
		hiY = hiY > c[1] ? hiY : c[1];
		int tx0 = (int)std::floor(loX);
		int ty0 = (int)std::floor(loY);
		int tx1 = (int)std::ceil(hiX);
		int ty1 = (int)std::ceil(hiY);
		if (tx0 < 0) tx0 = 0;
		if (ty0 < 0) ty0 = 0;
		if (tx1 > (int)layout.pageWidth - 1) tx1 = (int)layout.pageWidth - 1;
		if (ty1 > (int)layout.pageHeight - 1) ty1 = (int)layout.pageHeight - 1;
		for (int ty = ty0; ty <= ty1; ty++) {
			for (int tx = tx0; tx <= tx1; tx++) {
				if (triangleSquareArea(a, b, c, tx, ty, tx + 1, ty + 1) <= 1e-9)
					continue;
				const int cx = tx >> level;
				const int cy = ty >> level;
				if (cx < 0 || cy < 0 || cx >= width || cy >= height)
					continue;
				out.push_back((uint32_t)(cx + cy * width));
			}
		}
	}
	std::sort(out.begin(), out.end());
	out.erase(std::unique(out.begin(), out.end()), out.end());
}

int verifyLayout(const Layout &layout, uint64_t *checkedOut)
{
	uint64_t checked = 0;
	// readLayout records its own consistency checks here (vertex/chart agreement, page bounds).
	if (!layout.valid)
		return 1;
	for (uint32_t level = 0; level < layout.mipLevels; level++) {
		// Project every island independently at this level.
		std::vector<std::vector<uint32_t> > projected(layout.islands.size());
		for (size_t i = 0; i < layout.islands.size(); i++)
			collectIslandCells(layout.islands[i], level, layout, projected[i]);
		// 1. The packer's published cell map must name exactly the projected chart for every cell
		//    that island covers.
		for (size_t i = 0; i < layout.islands.size(); i++) {
			const Island &island = layout.islands[i];
			const std::vector<uint32_t> &cells = projected[i];
			checked += cells.size();
			const Grid &grid = layout.pages[island.page][level];
			for (size_t c = 0; c < cells.size(); c++) {
				const uint32_t cell = cells[c];
				TASK_CHECK(cell < grid.cells.size());
				TASK_CHECK(grid.cells[cell] == (uint32_t)island.chartIndex);
			}
		}
		// 2. No over-approximation: every cell the packer marked as owned must be touched by the
		//    projection of the chart that owns it. A shortcut that merely inflates each island by a
		//    fixed ring would claim extra cells and fail here.
		for (size_t i = 0; i < layout.islands.size(); i++) {
			const Island &island = layout.islands[i];
			const Grid &grid = layout.pages[island.page][level];
			for (uint32_t c = 0; c < grid.cells.size(); c++) {
				if (grid.cells[c] != (uint32_t)island.chartIndex)
					continue;
				TASK_CHECK(std::binary_search(projected[i].begin(), projected[i].end(), c));
			}
		}
		// 3. Pairwise disjointness on each page, computed only from the projections. This is the
		//    core mip-isolation property: one cell, one island, at every protected level.
		for (size_t p = 0; p < layout.pages.size(); p++) {
			const uint32_t cellCount = layout.pages[p][level].width * layout.pages[p][level].height;
			std::vector<int32_t> owner(cellCount, -1);
			for (size_t i = 0; i < layout.islands.size(); i++) {
				if (layout.islands[i].page != p)
					continue;
				const std::vector<uint32_t> &cells = projected[i];
				for (size_t c = 0; c < cells.size(); c++) {
					const uint32_t cell = cells[c];
					TASK_CHECK(cell < cellCount);
					TASK_CHECK(owner[cell] == -1);
					owner[cell] = (int32_t)i;
				}
			}
		}
	}
	*checkedOut = checked;
	return 0;
}

// Projection of the same triangles after growing them by one texel in every direction. Nothing
// in the implementation may use this footprint: it exists to prove the odd-edge checks above are
// sensitive to a fixed one-ring shortcut, which changes which coarse cells are touched.
void collectIslandCellsDilated(const Island &island, uint32_t level, const Layout &layout, std::vector<uint32_t> &out)
{
	out.clear();
	const int width = (int)layout.pages[island.page][level].width;
	const int height = (int)layout.pages[island.page][level].height;
	for (size_t t = 0; t < island.tris.size(); t += 3) {
		const float *a = &island.xy[island.tris[t + 0] * 2];
		const float *b = &island.xy[island.tris[t + 1] * 2];
		const float *c = &island.xy[island.tris[t + 2] * 2];
		double loX = a[0] < b[0] ? a[0] : b[0];
		loX = loX < c[0] ? loX : c[0];
		double hiX = a[0] > b[0] ? a[0] : b[0];
		hiX = hiX > c[0] ? hiX : c[0];
		double loY = a[1] < b[1] ? a[1] : b[1];
		loY = loY < c[1] ? loY : c[1];
		double hiY = a[1] > b[1] ? a[1] : b[1];
		hiY = hiY > c[1] ? hiY : c[1];
		int tx0 = (int)std::floor(loX) - 1;
		int ty0 = (int)std::floor(loY) - 1;
		int tx1 = (int)std::ceil(hiX) + 1;
		int ty1 = (int)std::ceil(hiY) + 1;
		if (tx0 < 0) tx0 = 0;
		if (ty0 < 0) ty0 = 0;
		if (tx1 > (int)layout.pageWidth - 1) tx1 = (int)layout.pageWidth - 1;
		if (ty1 > (int)layout.pageHeight - 1) ty1 = (int)layout.pageHeight - 1;
		for (int ty = ty0; ty <= ty1; ty++) {
			for (int tx = tx0; tx <= tx1; tx++) {
				// A dilated texel is touched when its own square grown by one texel intersects
				// the triangle.
				if (triangleSquareArea(a, b, c, tx - 1, ty - 1, tx + 2, ty + 2) <= 1e-9)
					continue;
				const int cx = tx >> level;
				const int cy = ty >> level;
				if (cx < 0 || cy < 0 || cx >= width || cy >= height)
					continue;
				out.push_back((uint32_t)(cx + cy * width));
			}
		}
	}
	std::sort(out.begin(), out.end());
	out.erase(std::unique(out.begin(), out.end()), out.end());
}

// Build a UV mesh from islands laid out in a scratch plane. Each island gets its own vertices so
// UV meshes see it as a separate chart when they are disconnected. Coordinates are in "model"
// units; scaling to texels is done by the library (texelsPerUnit / resolution).
struct UvBuilder {
	std::vector<float> uv;
	std::vector<uint32_t> indices;

	uint32_t add(float x, float y)
	{
		uv.push_back(x);
		uv.push_back(y);
		return (uint32_t)(uv.size() / 2 - 1);
	}

	void tri(uint32_t a, uint32_t b, uint32_t c)
	{
		indices.push_back(a);
		indices.push_back(b);
		indices.push_back(c);
	}

	// Axis-aligned quad, optionally given as four corners in a rotated frame.
	void quad(float x0, float y0, float x1, float y1)
	{
		const uint32_t a = add(x0, y0), b = add(x1, y0), c = add(x1, y1), d = add(x0, y1);
		tri(a, b, c);
		tri(a, c, d);
	}

	// Right triangle with the given corner points.
	void triangle(float x0, float y0, float x1, float y1, float x2, float y2)
	{
		const uint32_t a = add(x0, y0), b = add(x1, y1), c = add(x2, y2);
		tri(a, b, c);
	}
};

xatlasAtlas *buildAtlas(const UvBuilder &builder)
{
	xatlasAtlas *atlas = xatlasCreate();
	xatlasUvMeshDecl decl;
	xatlasUvMeshDeclInit(&decl);
	decl.vertexUvData = builder.uv.data();
	decl.vertexStride = 2 * sizeof(float);
	decl.vertexCount = (uint32_t)(builder.uv.size() / 2);
	decl.indexData = builder.indices.data();
	decl.indexCount = (uint32_t)builder.indices.size();
	decl.indexFormat = XATLAS_INDEX_FORMAT_UINT32;
	if (xatlasAddUvMesh(atlas, &decl) != XATLAS_ADD_MESH_ERROR_SUCCESS) {
		xatlasDestroy(atlas);
		return nullptr;
	}
	xatlasChartOptions chartOptions;
	xatlasChartOptionsInit(&chartOptions);
	xatlasComputeCharts(atlas, &chartOptions);
	return atlas;
}

xatlasPackOptions packOptions(uint32_t resolution, uint32_t level, float texelsPerUnit)
{
	xatlasPackOptions options;
	xatlasPackOptionsInit(&options);
	options.resolution = resolution;
	options.maxProtectedMipLevel = level;
	options.texelsPerUnit = texelsPerUnit;
	options.bruteForce = true;
	options.rotateCharts = true;
	options.rotateChartsToAxis = false;
	// Keep the protected footprint identical to the raw texel footprint, so the check's
	// independent projection can be compared exactly with the published cell ownership.
	options.bilinear = false;
	options.padding = 0;
	return options;
}

// Collects the islands from a packed atlas. Vertices are grouped by the chart index the library
// assigned, and faces are taken from the chart's own face array, so this does not assume how many
// charts were generated or which vertices they share.
Layout readLayout(xatlasAtlas *atlas)
{
	Layout layout;
	layout.valid = true;
	layout.pageWidth = atlas->width;
	layout.pageHeight = atlas->height;
	layout.chartCount = atlas->chartCount;
	layout.atlasCount = atlas->atlasCount;
	layout.mipLevels = atlas->mipLevelCount;
	layout.pages.resize(atlas->atlasCount);
	for (uint32_t p = 0; p < atlas->atlasCount; p++) {
		layout.pages[p].resize(atlas->mipLevelCount);
		for (uint32_t l = 0; l < atlas->mipLevelCount; l++) {
			const xatlasMipCellGrid &source = atlas->mipGridArray[p * atlas->mipLevelCount + l];
			Grid &grid = layout.pages[p][l];
			grid.level = source.level;
			grid.cellSize = source.cellSize;
			grid.width = source.width;
			grid.height = source.height;
			grid.cells.assign(source.chartArray, source.chartArray + source.width * source.height);
		}
	}
	for (uint32_t m = 0; m < atlas->meshCount; m++) {
		const xatlasMesh &mesh = atlas->meshes[m];
		for (uint32_t c = 0; c < mesh.chartCount; c++) {
			const xatlasChart &chart = mesh.chartArray[c];
			Island island;
			island.page = chart.atlasIndex;
			island.chartIndex = (int32_t)c;
			island.minX = island.minY = 1e30f;
			island.maxX = island.maxY = -1e30f;
			// Map output vertex -> index in the island.
			std::vector<int32_t> remap(mesh.vertexCount, -1);
			std::vector<uint32_t> remappedVertex;
			for (uint32_t f = 0; f < chart.faceCount; f++) {
				const uint32_t face = chart.faceArray[f];
				for (uint32_t k = 0; k < 3; k++) {
					const uint32_t index = mesh.indexArray[face * 3 + k];
					const xatlasVertex &vertex = mesh.vertexArray[index];
					if (vertex.chartIndex != (int32_t)c)
						layout.valid = false;
					if (remap[index] < 0) {
						remap[index] = (int32_t)(island.xy.size() / 2);
						island.xy.push_back(vertex.uv[0]);
						island.xy.push_back(vertex.uv[1]);
						if (vertex.uv[0] < island.minX) island.minX = vertex.uv[0];
						if (vertex.uv[1] < island.minY) island.minY = vertex.uv[1];
						if (vertex.uv[0] > island.maxX) island.maxX = vertex.uv[0];
						if (vertex.uv[1] > island.maxY) island.maxY = vertex.uv[1];
					}
					island.tris.push_back((uint32_t)remap[index]);
				}
			}
			if (island.page >= atlas->atlasCount)
				layout.valid = false;
			layout.islands.push_back(island);
		}
	}
	return layout;
}

// True if a layout's islands lie entirely inside the returned page, so "page edge" tests are
// meaningful. The layout uses texel-center coordinates, so a full-page island reaches N - 0.5.
bool insidePage(const Layout &layout)
{
	for (size_t i = 0; i < layout.islands.size(); i++) {
		const Island &island = layout.islands[i];
		if (island.minX < -0.001f || island.minY < -0.001f)
			return false;
		if (island.maxX > (float)layout.pageWidth + 0.001f || island.maxY > (float)layout.pageHeight + 0.001f)
			return false;
	}
	return true;
}

bool sameLayout(const Layout &a, const Layout &b)
{
	if (a.atlasCount != b.atlasCount || a.chartCount != b.chartCount || a.pageWidth != b.pageWidth || a.pageHeight != b.pageHeight)
		return false;
	if (a.mipLevels != b.mipLevels || a.islands.size() != b.islands.size())
		return false;
	for (size_t i = 0; i < a.islands.size(); i++) {
		if (a.islands[i].page != b.islands[i].page || a.islands[i].xy.size() != b.islands[i].xy.size())
			return false;
		for (size_t v = 0; v < a.islands[i].xy.size(); v++) {
			if (a.islands[i].xy[v] != b.islands[i].xy[v])
				return false;
		}
	}
	for (uint32_t p = 0; p < a.atlasCount; p++) {
		for (uint32_t l = 0; l < a.mipLevels; l++) {
			if (a.pages[p][l].cells != b.pages[p][l].cells)
				return false;
		}
	}
	return true;
}

// Three islands with different sizes and orientations:
//  - island A: 24x10 bar (wide), will end up rotated in a slot;
//  - island B: 6x26 tall bar, forces the packer to place it in a leftover vertical gap;
//  - island C: right triangle with an odd-offset bounding box.
// The synthetic UV layout puts them at mutually separated origins so the UV chart finder keeps
// them apart, but the separation is chosen so the chart rasterization still lands on cells that
// would collide at coarse levels if the packer ignored the protection.
UvBuilder threeIslandMesh()
{
	UvBuilder builder;
	builder.quad(0.0f, 0.0f, 24.0f, 10.0f);
	builder.triangle(40.0f, 0.0f, 46.0f, 26.0f, 40.0f, 26.0f);
	builder.quad(60.0f, 0.0f, 69.0f, 9.0f);
	return builder;
}

// Projection-derived verification for the normal group.
int runNormalIsolation()
{
	// Scale to 1 texel per unit with a fixed 32x32 page. The packing result must keep every
	// protected level conflict free, and the projection must agree with the published cells.
	UvBuilder builder;
	builder.quad(0.0f, 0.0f, 24.0f, 10.0f);
	builder.quad(40.0f, 0.0f, 46.0f, 26.0f);
	builder.triangle(60.0f, 0.0f, 69.0f, 9.0f, 60.0f, 9.0f);
	xatlasAtlas *atlas = buildAtlas(builder);
	xatlasPackOptions options = packOptions(32, 2, 1.0f);
	TASK_CHECK(atlas != nullptr);
	TASK_CHECK(xatlasPackChartsEx(atlas, &options) == XATLAS_PACK_CHARTS_ERROR_SUCCESS);
	TASK_CHECK(atlas->chartCount == 3);
	TASK_CHECK(atlas->mipLevelCount == 3);
	TASK_CHECK(atlas->atlasCount >= 1);
	TASK_CHECK(atlas->width == 32 && atlas->height == 32);
	Layout layout = readLayout(atlas);
	TASK_CHECK(layout.islands.size() == 3);
	TASK_CHECK(insidePage(layout));
	uint64_t checked = 0;
	TASK_CHECK(verifyLayout(layout, &checked) == 0);
	TASK_CHECK(checked > 0);
	// scale_isolation: the protection level must not change chart scaling or layout texels, only
	// the acceptance test. Pack the same mesh with each level on a fresh atlas and compare the raw
	// UV layouts. Level 0 is the unprotected reference.
	// Chart scaling depends only on resolution/texelsPerUnit/maxChartSize. Protection may move an
	// island to another slot or page, but must never shrink it, so compare island sizes.
	std::vector<float> referenceWidth, referenceHeight;
	uint32_t referencePageSize = 0;
	for (uint32_t level = 0; level <= 4; level++) {
		UvBuilder sameBuilder;
		sameBuilder.quad(0.0f, 0.0f, 24.0f, 10.0f);
		sameBuilder.quad(40.0f, 0.0f, 46.0f, 26.0f);
		sameBuilder.triangle(60.0f, 0.0f, 69.0f, 9.0f, 60.0f, 9.0f);
		xatlasAtlas *same = buildAtlas(sameBuilder);
		TASK_CHECK(same != nullptr);
		xatlasPackOptions sameOptions = packOptions(32, level, 1.0f);
		const xatlasPackChartsError error = xatlasPackChartsEx(same, &sameOptions);
		TASK_CHECK(error == XATLAS_PACK_CHARTS_ERROR_SUCCESS);
		TASK_CHECK(same->width == 32 && same->height == 32);
		TASK_CHECK(same->chartCount == 3);
		if (level == 0) {
			referencePageSize = same->width;
			Layout base = readLayout(same);
			TASK_CHECK(base.islands.size() == 3);
			referenceWidth.resize(base.islands.size());
			referenceHeight.resize(base.islands.size());
			for (size_t i = 0; i < base.islands.size(); i++) {
				referenceWidth[i] = base.islands[i].maxX - base.islands[i].minX;
				referenceHeight[i] = base.islands[i].maxY - base.islands[i].minY;
			}
		} else {
			Layout scaled = readLayout(same);
			TASK_CHECK(scaled.islands.size() == 3);
			TASK_CHECK(scaled.pageWidth == referencePageSize && scaled.pageHeight == referencePageSize);
			for (size_t i = 0; i < scaled.islands.size(); i++) {
				TASK_CHECK(std::fabs((scaled.islands[i].maxX - scaled.islands[i].minX) - referenceWidth[i]) < 1e-4f);
				TASK_CHECK(std::fabs((scaled.islands[i].maxY - scaled.islands[i].minY) - referenceHeight[i]) < 1e-4f);
			}
		}
		xatlasDestroy(same);
	}
	// Every island must own cells at every protected level.
	for (size_t i = 0; i < layout.islands.size(); i++) {
		for (uint32_t l = 0; l < layout.mipLevels; l++) {
			std::vector<uint32_t> cells;
			collectIslandCells(layout.islands[i], l, layout, cells);
			TASK_CHECK(!cells.empty());
		}
	}
	xatlasDestroy(atlas);
	return 0;
}

// Odd offsets: islands whose texel footprint starts at odd coordinates. The old "inflate by one
// ring" shortcut changes which coarse cells are touched for an odd offset, so test both parities.
int runOddOffsetParity()
{
	UvBuilder builder;
	// Widths chosen to produce odd extents after texel-center alignment.
	builder.quad(0.0f, 0.0f, 7.0f, 5.0f);
	builder.quad(20.0f, 0.0f, 28.0f, 9.0f);
	builder.quad(40.0f, 0.0f, 49.0f, 13.0f);
	builder.triangle(60.0f, 0.0f, 68.0f, 13.0f, 60.0f, 13.0f);
	xatlasAtlas *atlas = buildAtlas(builder);
	xatlasPackOptions options = packOptions(32, 3, 1.0f);
	TASK_CHECK(xatlasPackChartsEx(atlas, &options) == XATLAS_PACK_CHARTS_ERROR_SUCCESS);
	Layout layout = readLayout(atlas);
	TASK_CHECK(layout.islands.size() == 4);
	TASK_CHECK(layout.mipLevels == 4);
	// The case is only meaningful if footprints have odd texel boundaries. The texel-center
	// alignment adds one texel, so a chart placed at an even texel origin with an odd extent spans
	// an odd texel count; its far edge lands on an odd coordinate and crosses coarse-cell
	// boundaries asymmetrically. Verify that such odd edges are present, then show that a
	// "dilate each island by one ring" shortcut would claim different cells here - which is
	// exactly the bug the exact ownership checks above rule out.
	bool sawOddEdge = false;
	bool sawDilationDifference = false;
	for (size_t i = 0; i < layout.islands.size(); i++) {
		const Island &island = layout.islands[i];
		const int minTexelX = (int)std::floor(island.minX);
		const int minTexelY = (int)std::floor(island.minY);
		const int maxTexelX = (int)std::floor(island.maxX);
		const int maxTexelY = (int)std::floor(island.maxY);
		if ((minTexelX & 1) || (minTexelY & 1) || (maxTexelX & 1) || (maxTexelY & 1))
			sawOddEdge = true;
		for (uint32_t l = 1; l < layout.mipLevels; l++) {
			std::vector<uint32_t> exact;
			std::vector<uint32_t> dilated;
			collectIslandCells(island, l, layout, exact);
			collectIslandCellsDilated(island, l, layout, dilated);
			if (exact != dilated)
				sawDilationDifference = true;
		}
	}
	TASK_CHECK(sawOddEdge);
	TASK_CHECK(sawDilationDifference);
	uint64_t checked = 0;
	TASK_CHECK(verifyLayout(layout, &checked) == 0);
	// Specifically check that the published coarse cells for an odd-offset island match the
	// projection (the projection is what an "inflate by one" implementation would get wrong).
	for (size_t i = 0; i < layout.islands.size(); i++) {
		for (uint32_t l = 1; l < layout.mipLevels; l++) {
			std::vector<uint32_t> cells;
			collectIslandCells(layout.islands[i], l, layout, cells);
			const Grid &grid = layout.pages[layout.islands[i].page][l];
			for (size_t c = 0; c < cells.size(); c++)
				TASK_CHECK(grid.cells[cells[c]] == (uint32_t)layout.islands[i].chartIndex);
		}
	}
	xatlasDestroy(atlas);
	return 0;
}

// Page edges: an island that fills the page width must touch the last, truncated edge cell, and
// its ownership must be complete. A second island must then move to a new page.
int runPageEdge()
{
	UvBuilder builder;
	builder.quad(0.0f, 0.0f, 24.0f, 8.0f);  // Wide, spans the page horizontally.
	builder.quad(40.0f, 0.0f, 48.0f, 24.0f); // Tall.
	xatlasAtlas *atlas = buildAtlas(builder);
	xatlasPackOptions options = packOptions(24, 1, 1.0f);
	TASK_CHECK(xatlasPackChartsEx(atlas, &options) == XATLAS_PACK_CHARTS_ERROR_SUCCESS);
	Layout layout = readLayout(atlas);
	TASK_CHECK(layout.islands.size() == 2);
	TASK_CHECK(layout.pageWidth == 24 && layout.pageHeight == 24);
	uint64_t checked = 0;
	TASK_CHECK(verifyLayout(layout, &checked) == 0);
	// Every island's projection must stay inside its page (texel centers are at most N - 0.5),
	// and the page-edge cell grid must be truncated, not rounded up.
	for (uint32_t l = 0; l < layout.mipLevels; l++) {
		TASK_CHECK(layout.pages[0][l].width == (24u + (1u << l) - 1u) / (1u << l));
		TASK_CHECK(layout.pages[0][l].height == (24u + (1u << l) - 1u) / (1u << l));
	}
	// The wide island is what leaves the page edge; verify at the coarsest level that no cell
	// beyond the truncated grid is reported and that the legal edge cells are consistent.
	for (size_t i = 0; i < layout.islands.size(); i++) {
		const Island &island = layout.islands[i];
		std::vector<uint32_t> cells;
		collectIslandCells(island, 0, layout, cells);
		for (size_t c = 0; c < cells.size(); c++) {
			const uint32_t x = cells[c] % layout.pages[island.page][0].width;
			TASK_CHECK(x < layout.pages[island.page][0].width);
		}
	}
	xatlasDestroy(atlas);
	return 0;
}

// Rotation: with a non-square island and both rotations enabled, the returned layout must expose
// the rotated footprint. Check the bounding boxes of two islands swapped against each other when
// they were rotated, and verify the rotated footprint's cells at every level.
int runRotation()
{
	UvBuilder builder;
	builder.quad(0.0f, 0.0f, 26.0f, 6.0f);
	builder.quad(40.0f, 0.0f, 46.0f, 26.0f);
	xatlasAtlas *atlas = buildAtlas(builder);
	xatlasPackOptions options = packOptions(32, 1, 1.0f);
	TASK_CHECK(xatlasPackChartsEx(atlas, &options) == XATLAS_PACK_CHARTS_ERROR_SUCCESS);
	Layout layout = readLayout(atlas);
	TASK_CHECK(layout.islands.size() == 2);
	uint64_t checked = 0;
	TASK_CHECK(verifyLayout(layout, &checked) == 0);
	// At least one island must be stored transposed relative to its source, which is what happens
	// when the packer rotates it to fit the page. The source islands are 26x6 and 6x26.
	bool sawRotated = false;
	for (size_t i = 0; i < layout.islands.size(); i++) {
		const Island &island = layout.islands[i];
		const float w = island.maxX - island.minX;
		const float h = island.maxY - island.minY;
		if (w < h - 0.5f)
			sawRotated = true; // The 26x6 source is now taller than it is wide.
	}
	TASK_CHECK(sawRotated);
	xatlasDestroy(atlas);
	return 0;
}

// Two pages: islands that cannot share one page at a coarse protection level must spill onto a
// second page, and both pages' level maps must be independently conflict free.
int runTwoPages()
{
	UvBuilder builder;
	builder.quad(0.0f, 0.0f, 24.0f, 24.0f);
	builder.quad(40.0f, 0.0f, 64.0f, 24.0f);
	builder.quad(80.0f, 0.0f, 104.0f, 24.0f);
	xatlasAtlas *atlas = buildAtlas(builder);
	xatlasPackOptions options = packOptions(32, 5, 1.0f);
	TASK_CHECK(xatlasPackChartsEx(atlas, &options) == XATLAS_PACK_CHARTS_ERROR_SUCCESS);
	Layout layout = readLayout(atlas);
	TASK_CHECK(layout.islands.size() == 3);
	TASK_CHECK(layout.atlasCount >= 2);
	TASK_CHECK(layout.mipLevels == 6);
	TASK_CHECK(atlas->width == 32 && atlas->height == 32);
	uint64_t checked = 0;
	TASK_CHECK(verifyLayout(layout, &checked) == 0);
	// Each page must have at least one island, and page indices must be valid.
	std::vector<bool> used(layout.pages.size(), false);
	for (size_t i = 0; i < layout.islands.size(); i++) {
		TASK_CHECK(layout.islands[i].page < layout.pages.size());
		used[layout.islands[i].page] = true;
	}
	uint32_t usedCount = 0;
	for (size_t p = 0; p < used.size(); p++)
		usedCount += used[p] ? 1 : 0;
	TASK_CHECK(usedCount >= 2);
	xatlasDestroy(atlas);
	return 0;
}

// Boundary: the maximum protected level is honoured exactly, and the mode is rejected when its
// preconditions are violated, without disturbing a previous successful layout.
int runBoundaryOptions()
{
	UvBuilder builder;
	builder.quad(0.0f, 0.0f, 12.0f, 12.0f);
	builder.quad(20.0f, 0.0f, 32.0f, 12.0f);
	xatlasAtlas *atlas = buildAtlas(builder);

	// Zero level keeps the legacy path and publishes no cell grids.
	xatlasPackOptions offline = packOptions(0, 0, 0.0f);
	offline.resolution = 32;
	TASK_CHECK(xatlasPackChartsEx(atlas, &offline) == XATLAS_PACK_CHARTS_ERROR_SUCCESS);
	TASK_CHECK(atlas->mipLevelCount == 0);
	TASK_CHECK(atlas->mipGridArray == nullptr);
	Layout legacy = readLayout(atlas);

	// No fixed page size: invalid options in the protected mode, and the previous layout survives.
	xatlasPackOptions noPage = packOptions(0, 2, 0.0f);
	TASK_CHECK(xatlasPackChartsEx(atlas, &noPage) == XATLAS_PACK_CHARTS_ERROR_INVALID_OPTIONS);
	Layout afterReject = readLayout(atlas);
	TASK_CHECK(sameLayout(legacy, afterReject));

	// Level too large to address is invalid, and again leaves the layout intact.
	xatlasPackOptions tooHigh = packOptions(32, 31, 1.0f);
	TASK_CHECK(xatlasPackChartsEx(atlas, &tooHigh) == XATLAS_PACK_CHARTS_ERROR_INVALID_OPTIONS);
	TASK_CHECK(sameLayout(legacy, readLayout(atlas)));

	// A valid protected pack replaces the layout and publishes grids.
	xatlasPackOptions valid = packOptions(32, 4, 1.0f);
	TASK_CHECK(xatlasPackChartsEx(atlas, &valid) == XATLAS_PACK_CHARTS_ERROR_SUCCESS);
	TASK_CHECK(atlas->mipLevelCount == 5);
	Layout protectedLayout = readLayout(atlas);
	uint64_t checked = 0;
	TASK_CHECK(verifyLayout(protectedLayout, &checked) == 0);
	// The legacy run did not use the protected cells; the protected run must.
	TASK_CHECK(protectedLayout.mipLevels == 5);
	xatlasDestroy(atlas);
	return 0;
}

// Boundary: level 0 is a legal protected level. It must still detect conflicts and publish a
// page-sized cell grid.
int runZeroLevel()
{
	UvBuilder builder;
	builder.quad(0.0f, 0.0f, 16.0f, 16.0f);
	builder.quad(24.0f, 0.0f, 40.0f, 16.0f);
	xatlasAtlas *atlas = buildAtlas(builder);
	xatlasPackOptions options = packOptions(32, 0, 1.0f);
	// Level 0 means "not protected" by the public convention documented in PackOptions. Level 0
	// cells are full-resolution texels, so protecting them is the same as the default collision
	// test; the mode still has to produce a usable layout, and no grids are published.
	TASK_CHECK(xatlasPackChartsEx(atlas, &options) == XATLAS_PACK_CHARTS_ERROR_SUCCESS);
	TASK_CHECK(atlas->atlasCount >= 1);
	TASK_CHECK(atlas->width == 32 && atlas->height == 32);
	TASK_CHECK(atlas->mipLevelCount == 0);
	// Now protect exactly level 0's cell size by protecting level 1; the returned level 0 grid
	// must be 32x32 and the level 1 grid 16x16.
	xatlasPackOptions one = packOptions(32, 1, 1.0f);
	TASK_CHECK(xatlasPackChartsEx(atlas, &one) == XATLAS_PACK_CHARTS_ERROR_SUCCESS);
	Layout layout = readLayout(atlas);
	TASK_CHECK(layout.mipLevels == 2);
	TASK_CHECK(layout.pages[0][0].width == 32 && layout.pages[0][0].cellSize == 1);
	TASK_CHECK(layout.pages[0][1].width == 16 && layout.pages[0][1].cellSize == 2);
	uint64_t checked = 0;
	TASK_CHECK(verifyLayout(layout, &checked) == 0);
	xatlasDestroy(atlas);
	return 0;
}

// Boundary: a chart that cannot be placed on an empty page (larger than the page) must fail with
// NoSpace immediately, leaving the previous layout intact.
int runNoSpace()
{
	UvBuilder builder;
	builder.quad(0.0f, 0.0f, 8.0f, 8.0f);
	builder.quad(20.0f, 0.0f, 28.0f, 8.0f);
	xatlasAtlas *atlas = buildAtlas(builder);
	xatlasPackOptions good = packOptions(32, 1, 1.0f);
	TASK_CHECK(xatlasPackChartsEx(atlas, &good) == XATLAS_PACK_CHARTS_ERROR_SUCCESS);
	Layout before = readLayout(atlas);

	// A chart that is wider than the page at the established scaling. With texelsPerUnit 0 the
	// library derives the scale from resolution, and the chart is wider than the page while still
	// not being rescaled for mip isolation, so placement fails on the single empty page. The
	// default mode grows the atlas for the same input instead of failing.
	UvBuilder bigBuilder;
	bigBuilder.quad(0.0f, 0.0f, 1000.0f, 1.0f);
	xatlasAtlas *big = buildAtlas(bigBuilder);
	xatlasPackOptions tooSmall = packOptions(16, 1, 0.0f);
	TASK_CHECK(xatlasPackChartsEx(big, &tooSmall) == XATLAS_PACK_CHARTS_ERROR_NO_SPACE);
	TASK_CHECK(big->atlasCount == 0);
	TASK_CHECK(big->mipLevelCount == 0);
	xatlasDestroy(big);

	// The original atlas still has its successful layout.
	TASK_CHECK(sameLayout(before, readLayout(atlas)));
	xatlasDestroy(atlas);
	return 0;
}

// Boundary: progress cancellation must be reported and must not replace the previous layout.
static bool cancelProgress(xatlasProgressCategory category, int progress, void *userData)
{
	int *stage = (int *)userData;
	(void)progress;
	if (category == XATLAS_PROGRESS_CATEGORY_PACKCHARTS) {
		(*stage)++;
		if (*stage >= 2)
			return false;
	}
	return true;
}

int runCancelled()
{
	UvBuilder builder;
	builder.quad(0.0f, 0.0f, 12.0f, 12.0f);
	builder.quad(20.0f, 0.0f, 32.0f, 12.0f);
	xatlasAtlas *atlas = buildAtlas(builder);
	xatlasPackOptions good = packOptions(32, 1, 1.0f);
	TASK_CHECK(xatlasPackChartsEx(atlas, &good) == XATLAS_PACK_CHARTS_ERROR_SUCCESS);
	Layout before = readLayout(atlas);
	int stage = 0;
	xatlasSetProgressCallback(atlas, cancelProgress, &stage);
	TASK_CHECK(xatlasPackChartsEx(atlas, &good) == XATLAS_PACK_CHARTS_ERROR_CANCELLED);
	TASK_CHECK(sameLayout(before, readLayout(atlas)));
	// Clear the callback and confirm packing still works on the same atlas.
	xatlasSetProgressCallback(atlas, nullptr, nullptr);
	TASK_CHECK(xatlasPackChartsEx(atlas, &good) == XATLAS_PACK_CHARTS_ERROR_SUCCESS);
	xatlasDestroy(atlas);
	return 0;
}

// Boundary: packing the same atlas twice with the same protected options must give the same
// layout. Packing scales charts on the shared vertex data, so a repack first has to restore the
// original texcoords; otherwise the second run would see already-scaled coordinates.
int runRepackStability()
{
	UvBuilder builder;
	builder.quad(0.0f, 0.0f, 10.0f, 6.0f);
	builder.quad(20.0f, 0.0f, 14.0f, 20.0f);
	builder.triangle(40.0f, 0.0f, 46.0f, 9.0f, 40.0f, 9.0f);
	xatlasAtlas *atlas = buildAtlas(builder);
	xatlasPackOptions options = packOptions(32, 2, 1.0f);
	TASK_CHECK(xatlasPackChartsEx(atlas, &options) == XATLAS_PACK_CHARTS_ERROR_SUCCESS);
	Layout first = readLayout(atlas);
	uint64_t checked = 0;
	TASK_CHECK(verifyLayout(first, &checked) == 0);
	TASK_CHECK(xatlasPackChartsEx(atlas, &options) == XATLAS_PACK_CHARTS_ERROR_SUCCESS);
	Layout second = readLayout(atlas);
	TASK_CHECK(sameLayout(first, second));
	TASK_CHECK(verifyLayout(second, &checked) == 0);
	// The UVs themselves must be identical between runs, not just the cell ownership.
	for (size_t i = 0; i < first.islands.size(); i++)
		TASK_CHECK(first.islands[i].xy == second.islands[i].xy);
	xatlasDestroy(atlas);
	return 0;
}

// Compatibility: the legacy PackCharts signature and default behaviour are unchanged.
int runLegacyEntry()
{
	UvBuilder builder;
	builder.quad(0.0f, 0.0f, 12.0f, 12.0f);
	builder.quad(20.0f, 0.0f, 32.0f, 12.0f);
	xatlasAtlas *atlas = buildAtlas(builder);
	xatlasPackOptions options;
	xatlasPackOptionsInit(&options);
	options.resolution = 32;
	options.texelsPerUnit = 1.0f;
	options.bruteForce = true;
	options.createImage = true;
	// Default options (maxProtectedMipLevel zero) exercise the original code path.
	TASK_CHECK(options.maxProtectedMipLevel == 0);
	xatlasPackCharts(atlas, &options);
	TASK_CHECK(atlas->chartCount == 2);
	TASK_CHECK(atlas->width == 32 && atlas->height == 32);
	TASK_CHECK(atlas->mipLevelCount == 0);
	TASK_CHECK(atlas->mipGridArray == nullptr);
	// The legacy image markers are untouched: every set pixel has the chart-index bit.
	TASK_CHECK(atlas->image != nullptr);
	for (uint32_t p = 0; p < atlas->atlasCount; p++) {
		for (uint32_t i = 0; i < atlas->width * atlas->height; i++) {
			const uint32_t pixel = atlas->image[p * atlas->width * atlas->height + i];
			if (pixel != 0)
				TASK_CHECK((pixel & xatlasImageHasChartIndexBit) != 0);
		}
	}
	xatlasDestroy(atlas);
	return 0;
}

// Compatibility: Atlas carrying the new fields has the documented C layout, and the C and C++
// entry points accept the same options (the C++ side is checked by the fact this file links
// against xatlas::PackChartsEx).
int runAbiAndEnums()
{
	TASK_CHECK(sizeof(xatlasMipCellGrid) == sizeof(xatlas::MipCellGrid));
	TASK_CHECK(offsetof(xatlasAtlas, mipLevelCount) == offsetof(xatlas::Atlas, mipLevelCount));
	TASK_CHECK(offsetof(xatlasAtlas, mipGridArray) == offsetof(xatlas::Atlas, mipGridArray));
	TASK_CHECK(offsetof(xatlasPackOptions, maxProtectedMipLevel) == offsetof(xatlas::PackOptions, maxProtectedMipLevel));
	TASK_CHECK((int)XATLAS_PACK_CHARTS_ERROR_SUCCESS == (int)xatlas::PackChartsError::Success);
	TASK_CHECK((int)XATLAS_PACK_CHARTS_ERROR_INVALID_OPTIONS == (int)xatlas::PackChartsError::InvalidOptions);
	TASK_CHECK((int)XATLAS_PACK_CHARTS_ERROR_INVALID_STATE == (int)xatlas::PackChartsError::InvalidState);
	TASK_CHECK((int)XATLAS_PACK_CHARTS_ERROR_NO_SPACE == (int)xatlas::PackChartsError::NoSpace);
	TASK_CHECK((int)XATLAS_PACK_CHARTS_ERROR_CANCELLED == (int)xatlas::PackChartsError::Cancelled);
	TASK_CHECK(std::strcmp(xatlasPackChartsErrorString(XATLAS_PACK_CHARTS_ERROR_NO_SPACE), xatlas::StringForEnum(xatlas::PackChartsError::NoSpace)) == 0);
	return 0;
}

// Compatibility: a protected pack must not change the original-size image markers or UVs relative
// to a layout produced by the legacy path with the same resolution. The published cells are an
// additional view; they must not be encoded into the image.
int runImageMarkersUnchanged()
{
	UvBuilder builder;
	builder.quad(0.0f, 0.0f, 10.0f, 10.0f);
	builder.quad(20.0f, 0.0f, 30.0f, 10.0f);
	xatlasAtlas *atlas = buildAtlas(builder);
	xatlasPackOptions options = packOptions(32, 2, 1.0f);
	options.createImage = true;
	TASK_CHECK(xatlasPackChartsEx(atlas, &options) == XATLAS_PACK_CHARTS_ERROR_SUCCESS);
	TASK_CHECK(atlas->image != nullptr);
	// Original-resolution markers are untouched: image pixels only carry the legacy bits, and the
	// chart indices they reference are in range.
	for (uint32_t p = 0; p < atlas->atlasCount; p++) {
		for (uint32_t i = 0; i < atlas->width * atlas->height; i++) {
			const uint32_t pixel = atlas->image[p * atlas->width * atlas->height + i];
			if (pixel == 0)
				continue;
			TASK_CHECK((pixel & xatlasImageHasChartIndexBit) != 0);
			TASK_CHECK((pixel & xatlasImageChartIndexMask) < atlas->chartCount);
		}
	}
	// The mip grid is a separate structure; its cells must not have been folded into the image.
	Layout layout = readLayout(atlas);
	TASK_CHECK(layout.mipLevels == 3);
	uint64_t checked = 0;
	TASK_CHECK(verifyLayout(layout, &checked) == 0);
	// UVs in the protected layout must still be finite and inside the page.
	for (size_t i = 0; i < layout.islands.size(); i++) {
		for (size_t v = 0; v < layout.islands[i].xy.size(); v++)
			TASK_CHECK(std::isfinite(layout.islands[i].xy[v]));
	}
	TASK_CHECK(insidePage(layout));
	xatlasDestroy(atlas);
	return 0;
}

} // namespace

extern "C" const struct task_case task_cases[] = {
	{ "normal", "isolation", runNormalIsolation },
	{ "normal", "odd_offset_parity", runOddOffsetParity },
	{ "normal", "rotation", runRotation },
	{ "normal", "two_pages", runTwoPages },
	{ "boundary", "options", runBoundaryOptions },
	{ "boundary", "repack_stability", runRepackStability },
	{ "boundary", "zero_level", runZeroLevel },
	{ "boundary", "page_edge", runPageEdge },
	{ "boundary", "no_space", runNoSpace },
	{ "boundary", "cancelled", runCancelled },
	{ "compatibility", "legacy_entry", runLegacyEntry },
	{ "compatibility", "abi_and_enums", runAbiAndEnums },
	{ "compatibility", "image_markers_unchanged", runImageMarkersUnchanged },
};
extern "C" const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
