/*
 * Mip isolation packing checks.
 *
 * Three islands of different sizes and orientations are packed with
 * PackOptions::mipIsolation. Each island's protected pixel footprint is
 * independently projected into the per-page mip grids (level 0 cells are one
 * texel, each level doubles the edge, partial cells are truncated to the page)
 * and compared against the ownership records returned by the library.
 *
 * There is no main(): task_review/driver.c supplies it and discovers these
 * cases through task_cases / task_case_count.
 */
#include "task_review/check.h"
#include "source/xatlas/xatlas.h"
#include "source/xatlas/xatlas_c.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <tuple>
#include <vector>

namespace {

struct Island
{
	float x0, y0, x1, y1;
};

struct Footprint
{
	uint32_t chartIndex;
	int page;
	int px0, py0, px1, py1; // inclusive full-resolution pixel bounds on the page
	int srcW, srcH; // source island dimensions in texels
};

struct Fixture
{
	xatlas::Atlas *atlas = nullptr;
	std::vector<Island> islands;
	int resolution = 0;
	int maxMipLevel = 0;
};

typedef std::tuple<int, int, int, int> CellKey; // page, level, cellX, cellY

static int addIslands(xatlas::Atlas *atlas, const std::vector<Island> &islands)
{
	std::vector<float> uv;
	std::vector<uint32_t> indices;
	for (const Island &is : islands) {
		const uint32_t base = (uint32_t)(uv.size() / 2);
		uv.insert(uv.end(), {is.x0, is.y0, is.x1, is.y0, is.x0, is.y1, is.x1, is.y1});
		indices.insert(indices.end(), {base, base + 1, base + 2, base + 2, base + 1, base + 3});
	}
	xatlas::UvMeshDecl decl{};
	decl.vertexUvData = uv.data();
	decl.vertexStride = 2 * sizeof(float);
	decl.vertexCount = (uint32_t)(uv.size() / 2);
	decl.indexData = indices.data();
	decl.indexCount = (uint32_t)indices.size();
	decl.indexFormat = xatlas::IndexFormat::UInt32;
	TASK_CHECK(xatlas::AddUvMesh(atlas, decl) == xatlas::AddMeshError::Success);
	xatlas::ComputeCharts(atlas);
	return 0;
}

static xatlas::PackOptions makeOptions(int resolution, int maxMipLevel, bool mip, bool createImage)
{
	xatlas::PackOptions options{};
	options.bilinear = false;
	options.padding = 0;
	options.bruteForce = true; // deterministic placement, no RNG
	options.rotateCharts = true;
	options.rotateChartsToAxis = false;
	options.createImage = createImage;
	options.resolution = (uint32_t)resolution;
	options.texelsPerUnit = 1.0f;
	options.mipIsolation = mip;
	options.maxMipLevel = (uint32_t)maxMipLevel;
	return options;
}

// Derives every island's full-resolution protected footprint directly from the
// output UVs rather than trusting any library-internal grid.
static int collectFootprints(const Fixture &fx, std::vector<Footprint> &out)
{
	const xatlas::Mesh &mesh = fx.atlas->meshes[0];
	TASK_CHECK(mesh.chartCount == fx.islands.size());
	for (uint32_t chart = 0; chart < mesh.chartCount; chart++) {
		float minU = 1e30f, minV = 1e30f, maxU = -1e30f, maxV = -1e30f;
		int page = -1;
		for (uint32_t v = 0; v < mesh.vertexCount; v++) {
			if (mesh.vertexArray[v].chartIndex != (int32_t)chart)
				continue;
			page = mesh.vertexArray[v].atlasIndex;
			minU = std::min(minU, mesh.vertexArray[v].uv[0]);
			minV = std::min(minV, mesh.vertexArray[v].uv[1]);
			maxU = std::max(maxU, mesh.vertexArray[v].uv[0]);
			maxV = std::max(maxV, mesh.vertexArray[v].uv[1]);
		}
		TASK_CHECK(page >= 0);
		Footprint fp;
		fp.chartIndex = chart;
		fp.page = page;
		fp.px0 = (int)ceilf(minU - 0.5f);
		fp.py0 = (int)ceilf(minV - 0.5f);
		fp.px1 = (int)floorf(maxU - 0.5f);
		fp.py1 = (int)floorf(maxV - 0.5f);
		const Island &is = fx.islands[chart];
		fp.srcW = (int)ceilf(is.x1 - is.x0);
		fp.srcH = (int)ceilf(is.y1 - is.y0);
		TASK_CHECK(fp.px1 >= fp.px0 && fp.py1 >= fp.py0);
		out.push_back(fp);
	}
	return 0;
}

// Independently projects every protected texel into every protected level and
// asserts: one owner per cell, exact equality with the library records, and that
// cells stay inside the truncated page grid.
static int verifyOwnership(const Fixture &fx)
{
	std::vector<Footprint> footprints;
	if (collectFootprints(fx, footprints))
		return 1;
	std::map<CellKey, uint32_t> expectedOwner;
	std::set<CellKey> expectedCells;
	bool sawOddTexel = false;
	for (const Footprint &fp : footprints) {
		for (int y = fp.py0; y <= fp.py1; y++) {
			for (int x = fp.px0; x <= fp.px1; x++) {
				// Pixels live on a fixed page; clamp defensively like the library does.
				const int px = std::min(std::max(x, 0), fx.resolution - 1);
				const int py = std::min(std::max(y, 0), fx.resolution - 1);
				if ((px | py) & 1)
					sawOddTexel = true; // odd texel positions are exercised
				for (int level = 0; level <= fx.maxMipLevel; level++) {
					const int cellSize = 1 << level;
					const int gridSize = (fx.resolution + cellSize - 1) / cellSize;
					const int cellX = std::min(px / cellSize, gridSize - 1);
					const int cellY = std::min(py / cellSize, gridSize - 1);
					const CellKey key{fp.page, level, cellX, cellY};
					auto it = expectedOwner.find(key);
					TASK_CHECK(it == expectedOwner.end() || it->second == fp.chartIndex); // one owner per cell
					expectedOwner[key] = fp.chartIndex;
					expectedCells.insert(key);
				}
			}
		}
	}
	// Every projected set must include at least one odd texel: pre-filling a fixed
	// even ring instead of using the real rotated/translated footprint would miss
	// these and land islands in different coarse cells.
	TASK_CHECK(sawOddTexel);
	// Compare against the library's exposed ownership records.
	const uint32_t recordCount = xatlas::GetMipCellOwnershipCount(fx.atlas);
	TASK_CHECK(recordCount == expectedCells.size());
	std::vector<xatlas::MipCellOwner> records(recordCount);
	const uint32_t copied = xatlas::GetMipCellOwnership(fx.atlas, records.data(), recordCount);
	TASK_CHECK(copied == recordCount);
	std::set<CellKey> actualCells;
	for (const xatlas::MipCellOwner &rec : records) {
		const CellKey key{(int)rec.page, (int)rec.level, (int)rec.cellX, (int)rec.cellY};
		TASK_CHECK(actualCells.insert(key).second); // unique (page, level, cell)
		auto it = expectedOwner.find(key);
		TASK_CHECK(it != expectedOwner.end() && it->second == rec.chartIndex); // owner matches projection
		actualCells.insert(key);
		// Records must respect the truncated grid bounds of their page and level.
		const int cellSize = 1 << (int)rec.level;
		const int gridSize = (fx.resolution + cellSize - 1) / cellSize;
		TASK_CHECK((int)rec.cellX < gridSize && (int)rec.cellY < gridSize);
	}
	TASK_CHECK(actualCells == expectedCells);
	return 0;
}

static int anyRotated(const std::vector<Footprint> &fps)
{
	for (const Footprint &fp : fps) {
		const int fw = fp.px1 - fp.px0 + 1;
		const int fh = fp.py1 - fp.py0 + 1;
		if ((fp.srcW > fp.srcH && fh > fw) || (fp.srcH > fp.srcW && fw > fh))
			return 1;
	}
	return 0;
}

// ---------------- normal group: basic packing and ownership ----------------

static int normal_pack_succeeds_with_three_islands()
{
	Fixture fx;
	fx.islands = {{0, 0, 4, 3}, {10, 0, 12, 5}, {20, 0, 23, 3}}; // three distinct sizes/shapes
	fx.resolution = 16;
	fx.maxMipLevel = 2;
	fx.atlas = xatlas::Create();
	TASK_CHECK(addIslands(fx.atlas, fx.islands) == 0);
	const xatlas::PackResult result = xatlas::PackChartsStatus(fx.atlas, makeOptions(fx.resolution, fx.maxMipLevel, true, true));
	TASK_CHECK(result.status == xatlas::PackStatus::Success);
	TASK_CHECK(fx.atlas->chartCount == 3);
	TASK_CHECK(xatlas::GetMipCellOwnershipCount(fx.atlas) > 0);
	if (verifyOwnership(fx)) {
		xatlas::Destroy(fx.atlas);
		return 1;
	}
	xatlas::Destroy(fx.atlas);
	return 0;
}

static int normal_rotation_uses_rotated_footprint()
{
	Fixture fx;
	// A wide short island and a tall narrow one force at least one 90 degree turn.
	fx.islands = {{0, 0, 4, 3}, {10, 0, 12, 5}, {20, 0, 23, 3}};
	fx.resolution = 16;
	fx.maxMipLevel = 2;
	fx.atlas = xatlas::Create();
	TASK_CHECK(addIslands(fx.atlas, fx.islands) == 0);
	const xatlas::PackResult result = xatlas::PackChartsStatus(fx.atlas, makeOptions(fx.resolution, fx.maxMipLevel, true, false));
	TASK_CHECK(result.status == xatlas::PackStatus::Success);
	std::vector<Footprint> fps;
	if (collectFootprints(fx, fps)) {
		xatlas::Destroy(fx.atlas);
		return 1;
	}
	TASK_CHECK(anyRotated(fps) != 0);
	if (verifyOwnership(fx)) {
		xatlas::Destroy(fx.atlas);
		return 1;
	}
	xatlas::Destroy(fx.atlas);
	return 0;
}

static int normal_scale_unchanged_by_mip_collisions()
{
	// The chart scale decided by texelsPerUnit must not shrink to dodge mip cells.
	Fixture fx;
	fx.islands = {{0, 0, 4, 3}, {10, 0, 12, 5}, {20, 0, 23, 3}};
	fx.resolution = 16;
	fx.maxMipLevel = 2;
	fx.atlas = xatlas::Create();
	TASK_CHECK(addIslands(fx.atlas, fx.islands) == 0);
	TASK_CHECK(xatlas::PackChartsStatus(fx.atlas, makeOptions(fx.resolution, fx.maxMipLevel, false, false)).status == xatlas::PackStatus::Success);
	std::vector<Footprint> plain;
	if (collectFootprints(fx, plain)) {
		xatlas::Destroy(fx.atlas);
		return 1;
	}
	xatlas::Destroy(fx.atlas);

	fx.atlas = xatlas::Create();
	TASK_CHECK(addIslands(fx.atlas, fx.islands) == 0);
	TASK_CHECK(xatlas::PackChartsStatus(fx.atlas, makeOptions(fx.resolution, fx.maxMipLevel, true, false)).status == xatlas::PackStatus::Success);
	std::vector<Footprint> isolated;
	if (collectFootprints(fx, isolated)) {
		xatlas::Destroy(fx.atlas);
		return 1;
	}
	TASK_CHECK(plain.size() == isolated.size());
	for (size_t i = 0; i < plain.size(); i++) {
		int plainDims[2] = {plain[i].px1 - plain[i].px0 + 1, plain[i].py1 - plain[i].py0 + 1};
		int isoDims[2] = {isolated[i].px1 - isolated[i].px0 + 1, isolated[i].py1 - isolated[i].py0 + 1};
		// Rotation may swap the axes, so compare the unordered dimensions: the
		// texel footprint must never be shrunk to resolve a mip collision.
		if (plainDims[0] > plainDims[1]) {
			const int t = plainDims[0]; plainDims[0] = plainDims[1]; plainDims[1] = t;
		}
		if (isoDims[0] > isoDims[1]) {
			const int t = isoDims[0]; isoDims[0] = isoDims[1]; isoDims[1] = t;
		}
		TASK_CHECK(plainDims[0] == isoDims[0] && plainDims[1] == isoDims[1]);
	}
	xatlas::Destroy(fx.atlas);
	return 0;
}

// ---------------- boundary group: edges, odd offsets, paging ----------------

static int boundary_odd_offset_coarse_cells()
{
	// Odd footprint dimensions produce odd texel coordinates; their coarse cell
	// membership is computed from the actual pixels, not an even prefilled ring.
	Fixture fx;
	fx.islands = {{0, 0, 2, 2}, {10, 0, 12, 4}, {20, 0, 24, 2}};
	fx.resolution = 32;
	fx.maxMipLevel = 1;
	fx.atlas = xatlas::Create();
	TASK_CHECK(addIslands(fx.atlas, fx.islands) == 0);
	TASK_CHECK(xatlas::PackChartsStatus(fx.atlas, makeOptions(fx.resolution, fx.maxMipLevel, true, false)).status == xatlas::PackStatus::Success);
	std::vector<Footprint> fps;
	if (collectFootprints(fx, fps)) {
		xatlas::Destroy(fx.atlas);
		return 1;
	}
	bool oddTexel = false;
	for (const Footprint &fp : fps) {
		for (int y = fp.py0; y <= fp.py1 && !oddTexel; y++)
			for (int x = fp.px0; x <= fp.px1; x++)
				if ((x | y) & 1) {
					oddTexel = true;
					// An odd and an even neighbour map to different level-1 cells.
					TASK_CHECK((x / 2) != ((x + 1) / 2) || (y / 2) != ((y + 1) / 2));
					break;
				}
	}
	TASK_CHECK(oddTexel);
	if (verifyOwnership(fx)) {
		xatlas::Destroy(fx.atlas);
		return 1;
	}
	xatlas::Destroy(fx.atlas);
	return 0;
}

static int boundary_page_edge_truncation()
{
	// 18 is not a multiple of the level-3 cell edge (8): the last cell spans only
	// 2 texels and must be truncated rather than extending past the page.
	Fixture fx;
	fx.islands = {{0, 0, 12, 16}, {30, 0, 46, 3}, {60, 0, 63, 17}};
	fx.resolution = 18;
	fx.maxMipLevel = 3;
	fx.atlas = xatlas::Create();
	TASK_CHECK(addIslands(fx.atlas, fx.islands) == 0);
	TASK_CHECK(xatlas::PackChartsStatus(fx.atlas, makeOptions(fx.resolution, fx.maxMipLevel, true, false)).status == xatlas::PackStatus::Success);
	const int cellSize = 1 << fx.maxMipLevel;
	const int gridSize = (fx.resolution + cellSize - 1) / cellSize;
	const int edgeSpan = fx.resolution - (gridSize - 1) * cellSize;
	TASK_CHECK(edgeSpan < cellSize); // a genuinely truncated edge cell exists
	const uint32_t count = xatlas::GetMipCellOwnershipCount(fx.atlas);
	std::vector<xatlas::MipCellOwner> records(count);
	TASK_CHECK(xatlas::GetMipCellOwnership(fx.atlas, records.data(), count) == count);
	bool sawEdgeCell = false;
	for (const xatlas::MipCellOwner &rec : records) {
		// Grid size depends on the record's own level; do not use the max-level grid for lower levels.
		const int recCellSize = 1 << (int)rec.level;
		const int recGridSize = (fx.resolution + recCellSize - 1) / recCellSize;
		TASK_CHECK((int)rec.cellX < recGridSize && (int)rec.cellY < recGridSize); // never out of page
		if ((int)rec.level == fx.maxMipLevel && ((int)rec.cellX == gridSize - 1 || (int)rec.cellY == gridSize - 1))
			sawEdgeCell = true;
	}
	TASK_CHECK(sawEdgeCell);
	if (verifyOwnership(fx)) {
		xatlas::Destroy(fx.atlas);
		return 1;
	}
	xatlas::Destroy(fx.atlas);
	return 0;
}

static int boundary_split_across_two_pages()
{
	// Large islands cannot all keep their protected cells disjoint on one page,
	// so packing opens a second page while keeping every page internally valid.
	Fixture fx;
	fx.islands = {{0, 0, 8, 8}, {20, 0, 30, 10}, {40, 0, 46, 6}};
	fx.resolution = 20;
	fx.maxMipLevel = 2;
	fx.atlas = xatlas::Create();
	TASK_CHECK(addIslands(fx.atlas, fx.islands) == 0);
	const xatlas::PackResult result = xatlas::PackChartsStatus(fx.atlas, makeOptions(fx.resolution, fx.maxMipLevel, true, false));
	TASK_CHECK(result.status == xatlas::PackStatus::Success);
	TASK_CHECK(fx.atlas->atlasCount == 2);
	TASK_CHECK(result.atlasCount == fx.atlas->atlasCount);
	std::vector<Footprint> fps;
	if (collectFootprints(fx, fps)) {
		xatlas::Destroy(fx.atlas);
		return 1;
	}
	std::set<int> usedPages;
	for (const Footprint &fp : fps)
		usedPages.insert(fp.page);
	TASK_CHECK(usedPages.size() == 2);
	if (verifyOwnership(fx)) {
		xatlas::Destroy(fx.atlas);
		return 1;
	}
	xatlas::Destroy(fx.atlas);
	return 0;
}

// ---------------- compatibility group: API contracts and legacy mode ----------------

static int compatibility_invalid_options_rejected()
{
	const std::vector<Island> islands = {{0, 0, 3, 3}};
	xatlas::Atlas *atlas = xatlas::Create();
	TASK_CHECK(addIslands(atlas, islands) == 0);
	xatlas::PackOptions base = makeOptions(16, 2, true, false);
	xatlas::PackOptions badResolution = base;
	badResolution.resolution = 0; // mip isolation needs a fixed non-zero page size
	TASK_CHECK(xatlas::PackChartsStatus(atlas, badResolution).status == xatlas::PackStatus::InvalidOption);
	xatlas::PackOptions badScale = base;
	badScale.texelsPerUnit = 0.0f;
	TASK_CHECK(xatlas::PackChartsStatus(atlas, badScale).status == xatlas::PackStatus::InvalidOption);
	xatlas::PackOptions badLevel = base;
	badLevel.maxMipLevel = 31; // not a finite, bounded protected level
	TASK_CHECK(xatlas::PackChartsStatus(atlas, badLevel).status == xatlas::PackStatus::InvalidOption);
	xatlas::PackOptions badFinite = base;
	badFinite.texelsPerUnit = INFINITY; // the scale must be finite
	TASK_CHECK(xatlas::PackChartsStatus(atlas, badFinite).status == xatlas::PackStatus::InvalidOption);
	badFinite.texelsPerUnit = NAN;
	TASK_CHECK(xatlas::PackChartsStatus(atlas, badFinite).status == xatlas::PackStatus::InvalidOption);
	// Nothing was published by the rejected calls.
	TASK_CHECK(atlas->atlasCount == 0 && atlas->meshes == nullptr);
	TASK_CHECK(xatlas::GetMipCellOwnershipCount(atlas) == 0);
	// The atlas still accepts a valid pack afterwards.
	TASK_CHECK(xatlas::PackChartsStatus(atlas, base).status == xatlas::PackStatus::Success);
	TASK_CHECK(xatlas::GetMipCellOwnershipCount(atlas) > 0);
	xatlas::Destroy(atlas);
	return 0;
}

static bool alwaysCancel(xatlas::ProgressCategory, int, void *)
{
	return false;
}

static int compatibility_cancel_keeps_previous_layout()
{
	const std::vector<Island> islands = {{0, 0, 3, 3}, {10, 0, 13, 13}, {20, 0, 24, 12}};
	Fixture fx;
	fx.islands = islands;
	fx.resolution = 16;
	fx.maxMipLevel = 2;
	fx.atlas = xatlas::Create();
	TASK_CHECK(addIslands(fx.atlas, islands) == 0);
	TASK_CHECK(xatlas::PackChartsStatus(fx.atlas, makeOptions(fx.resolution, fx.maxMipLevel, true, true)).status == xatlas::PackStatus::Success);
	const uint32_t savedPages = fx.atlas->atlasCount;
	const uint32_t savedOwners = xatlas::GetMipCellOwnershipCount(fx.atlas);
	const uint32_t *savedImage = fx.atlas->image;
	TASK_CHECK(savedImage != nullptr && savedOwners > 0);
	xatlas::SetProgressCallback(fx.atlas, alwaysCancel, nullptr);
	const xatlas::PackResult canceled = xatlas::PackChartsStatus(fx.atlas, makeOptions(fx.resolution, fx.maxMipLevel, true, true));
	TASK_CHECK(canceled.status == xatlas::PackStatus::Canceled);
	// The previous successful layout, including its image markers, is retained.
	TASK_CHECK(fx.atlas->atlasCount == savedPages);
	TASK_CHECK(xatlas::GetMipCellOwnershipCount(fx.atlas) == savedOwners);
	TASK_CHECK(fx.atlas->image == savedImage);
	xatlas::SetProgressCallback(fx.atlas, nullptr, nullptr);
	xatlas::Destroy(fx.atlas);
	return 0;
}

static int compatibility_legacy_pack_and_markers_preserved()
{
	const std::vector<Island> islands = {{0, 0, 3, 3}, {10, 0, 13, 13}, {20, 0, 23, 11}};
	xatlas::Atlas *atlas = xatlas::Create();
	TASK_CHECK(addIslands(atlas, islands) == 0);
	xatlas::PackOptions options = makeOptions(16, 0, false, true); // default-style pack, no isolation
	xatlas::PackCharts(atlas, options); // legacy void entry point
	TASK_CHECK(atlas->atlasCount >= 1);
	TASK_CHECK(atlas->image != nullptr);
	uint32_t chartMarked = 0;
	const uint32_t texelCount = atlas->width * atlas->height * atlas->atlasCount;
	for (uint32_t i = 0; i < texelCount; i++) {
		if (atlas->image[i] & xatlas::kImageHasChartIndexBit)
			chartMarked++;
	}
	TASK_CHECK(chartMarked > 0); // original full-resolution image markers intact
	TASK_CHECK(xatlas::GetMipCellOwnershipCount(atlas) == 0); // no isolation records without the option
	xatlas::Destroy(atlas);
	return 0;
}

static int compatibility_status_and_c_abi_conventions()
{
	// The three failure modes must be distinguishable from each other and success.
	TASK_CHECK(xatlas::PackStatus::Success != xatlas::PackStatus::InvalidOption);
	TASK_CHECK(xatlas::PackStatus::InvalidOption != xatlas::PackStatus::EmptyPageNoPlacement);
	TASK_CHECK(xatlas::PackStatus::EmptyPageNoPlacement != xatlas::PackStatus::Canceled);
	TASK_CHECK(xatlas::PackStatus::Canceled != xatlas::PackStatus::Success);
	// The C entry points mirror the C++ types and enum ordering (same ABI convention).
	static_assert(sizeof(xatlasPackResult) == sizeof(xatlas::PackResult), "pack result layout mismatch");
	static_assert(sizeof(xatlasMipCellOwner) == sizeof(xatlas::MipCellOwner), "mip owner layout mismatch");
	static_assert(sizeof(xatlasPackOptions) == sizeof(xatlas::PackOptions), "pack options layout mismatch");
	TASK_CHECK((int)XATLAS_PACK_STATUS_SUCCESS == (int)xatlas::PackStatus::Success);
	TASK_CHECK((int)XATLAS_PACK_STATUS_INVALID_OPTION == (int)xatlas::PackStatus::InvalidOption);
	TASK_CHECK((int)XATLAS_PACK_STATUS_EMPTY_PAGE_NO_PLACEMENT == (int)xatlas::PackStatus::EmptyPageNoPlacement);
	TASK_CHECK((int)XATLAS_PACK_STATUS_CANCELED == (int)xatlas::PackStatus::Canceled);
	return 0;
}

// Exercises the C entry point itself (not just layout parity): the stateful pack,
// ownership query and the distinguishable error codes must all work through xatlas_c.h.
static int compatibility_c_entry_stateful_pack()
{
	const Island islands[] = {{0, 0, 3, 3}, {10, 0, 12, 5}, {20, 0, 24, 2}};
	xatlasAtlas *atlas = xatlasCreate();
	TASK_CHECK(atlas != nullptr);
	std::vector<float> uv;
	std::vector<uint32_t> indices;
	for (const Island &is : islands) {
		const uint32_t base = (uint32_t)(uv.size() / 2);
		uv.insert(uv.end(), {is.x0, is.y0, is.x1, is.y0, is.x0, is.y1, is.x1, is.y1});
		indices.insert(indices.end(), {base, base + 1, base + 2, base + 2, base + 1, base + 3});
	}
	xatlasUvMeshDecl decl;
	xatlasUvMeshDeclInit(&decl);
	decl.vertexUvData = uv.data();
	decl.vertexStride = 2 * sizeof(float);
	decl.vertexCount = (uint32_t)(uv.size() / 2);
	decl.indexData = indices.data();
	decl.indexCount = (uint32_t)indices.size();
	decl.indexFormat = XATLAS_INDEX_FORMAT_UINT32;
	TASK_CHECK(xatlasAddUvMesh(atlas, &decl) == XATLAS_ADD_MESH_ERROR_SUCCESS);
	xatlasComputeCharts(atlas, nullptr);
	xatlasPackOptions options;
	xatlasPackOptionsInit(&options);
	options.bilinear = false;
	options.bruteForce = true;
	options.rotateChartsToAxis = false;
	options.resolution = 16;
	options.texelsPerUnit = 1.0f;
	options.mipIsolation = true;
	options.maxMipLevel = 2;
	const xatlasPackResult ok = xatlasPackChartsStatus(atlas, &options);
	TASK_CHECK(ok.status == XATLAS_PACK_STATUS_SUCCESS);
	TASK_CHECK(ok.atlasCount >= 1);
	const uint32_t ownerCount = xatlasGetMipCellOwnershipCount(atlas);
	TASK_CHECK(ownerCount > 0);
	std::vector<xatlasMipCellOwner> cells(ownerCount);
	TASK_CHECK(xatlasGetMipCellOwnership(atlas, cells.data(), ownerCount) == ownerCount);
	// Each protected cell is unique within its page and level and stays on its page.
	std::set<CellKey> seen;
	for (const xatlasMipCellOwner &cell : cells) {
		const int cellSize = 1 << (int)cell.level;
		const int gridSize = (16 + cellSize - 1) / cellSize;
		TASK_CHECK((int)cell.cellX < gridSize && (int)cell.cellY < gridSize);
		TASK_CHECK(seen.insert(CellKey{(int)cell.page, (int)cell.level, (int)cell.cellX, (int)cell.cellY}).second);
	}
	// An invalid option through the C entry returns the same distinguishable code.
	xatlasPackOptions bad = options;
	bad.resolution = 0;
	const xatlasPackResult invalid = xatlasPackChartsStatus(atlas, &bad);
	TASK_CHECK(invalid.status == XATLAS_PACK_STATUS_INVALID_OPTION);
	xatlasDestroy(atlas);
	return 0;
}

} // namespace

extern "C" {
const struct task_case task_cases[] = {
	{"normal", "pack_succeeds_with_three_islands", normal_pack_succeeds_with_three_islands},
	{"normal", "rotation_uses_rotated_footprint", normal_rotation_uses_rotated_footprint},
	{"normal", "scale_unchanged_by_mip_collisions", normal_scale_unchanged_by_mip_collisions},
	{"boundary", "odd_offset_coarse_cells", boundary_odd_offset_coarse_cells},
	{"boundary", "page_edge_truncation", boundary_page_edge_truncation},
	{"boundary", "split_across_two_pages", boundary_split_across_two_pages},
	{"compatibility", "invalid_options_rejected", compatibility_invalid_options_rejected},
	{"compatibility", "cancel_keeps_previous_layout", compatibility_cancel_keeps_previous_layout},
	{"compatibility", "legacy_pack_and_markers_preserved", compatibility_legacy_pack_and_markers_preserved},
	{"compatibility", "status_and_c_abi_conventions", compatibility_status_and_c_abi_conventions},
	{"compatibility", "c_entry_stateful_pack", compatibility_c_entry_stateful_pack},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
}
