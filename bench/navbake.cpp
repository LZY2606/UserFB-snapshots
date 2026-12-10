// navbake: headless single-tile navmesh bake, OBJ -> Recast -> Detour navmesh data.
// Usage: navbake mesh.obj [--cs 0.3] [--ch 0.2] [--sample-dist 6] [--sample-error 1]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <vector>
#include <string>
#include <chrono>
#include "Recast.h"
#include "RecastAlloc.h"
#include "DetourAlloc.h"
#include "DetourNavMeshBuilder.h"

static size_t g_live = 0, g_peak = 0, g_count = 0;
static void* trackAlloc(size_t n) {
	size_t* p = (size_t*)malloc(n + 16); if (!p) return 0; p[0] = n;
	g_live += n; g_count++; if (g_live > g_peak) g_peak = g_live; return (char*)p + 16;
}
static void trackFree(void* q) { if (!q) return; size_t* p = (size_t*)((char*)q - 16); g_live -= p[0]; free(p); }
static void* rcA(size_t n, rcAllocHint) { return trackAlloc(n); }
static void* dtA(size_t n, dtAllocHint) { return trackAlloc(n); }

struct Ctx : rcContext {
	std::chrono::steady_clock::time_point st[RC_MAX_TIMERS]; double acc[RC_MAX_TIMERS];
	Ctx() : rcContext(true) { memset(acc, 0, sizeof(acc)); }
	void doResetTimers() override { memset(acc, 0, sizeof(acc)); }
	void doStartTimer(const rcTimerLabel l) override { st[l] = std::chrono::steady_clock::now(); }
	void doStopTimer(const rcTimerLabel l) override { acc[l] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - st[l]).count(); }
	int doGetAccumulatedTime(const rcTimerLabel l) const override { return (int)(acc[l] * 1000); }
	void doLog(const rcLogCategory c, const char* m, const int) override { if (c == RC_LOG_ERROR) fprintf(stderr, "error: %s\n", m); }
};

static unsigned long long fnv(unsigned long long h, const void* d, size_t n) {
	const unsigned char* p = (const unsigned char*)d; for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ULL; } return h;
}

int main(int argc, char** argv) {
	if (argc < 2) { fprintf(stderr, "usage: navbake mesh.obj [--cs 0.3] [--ch 0.2] [--sample-dist 6] [--sample-error 1]\n"); return 2; }
	float cs = 0.3f, ch = 0.2f, sampleDist = 6.0f, sampleError = 1.0f;
	for (int i = 2; i + 1 < argc; i += 2) {
		if (!strcmp(argv[i], "--cs")) cs = (float)atof(argv[i + 1]);
		else if (!strcmp(argv[i], "--ch")) ch = (float)atof(argv[i + 1]);
		else if (!strcmp(argv[i], "--sample-dist")) sampleDist = (float)atof(argv[i + 1]);
		else if (!strcmp(argv[i], "--sample-error")) sampleError = (float)atof(argv[i + 1]);
		else { fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
	}
	rcAllocSetCustom(rcA, trackFree); dtAllocSetCustom(dtA, trackFree);
	std::vector<float> v; std::vector<int> t;
	FILE* f = fopen(argv[1], "r"); if (!f) { perror(argv[1]); return 2; }
	char line[512];
	while (fgets(line, sizeof line, f)) {
		if (line[0] == 'v' && line[1] == ' ') { float x, y, z; sscanf(line + 2, "%f %f %f", &x, &y, &z); v.push_back(x); v.push_back(y); v.push_back(z); }
		else if (line[0] == 'f' && line[1] == ' ') { int a, b, c; sscanf(line + 2, "%d %d %d", &a, &b, &c); t.push_back(a - 1); t.push_back(b - 1); t.push_back(c - 1); }
	}
	fclose(f);
	int nv = v.size() / 3, nt = t.size() / 3;
	Ctx ctx; rcConfig cfg; memset(&cfg, 0, sizeof cfg);
	cfg.cs = cs; cfg.ch = ch; cfg.walkableSlopeAngle = 45; cfg.walkableHeight = (int)ceilf(2.0f / ch); cfg.walkableClimb = (int)floorf(0.9f / ch);
	cfg.walkableRadius = (int)ceilf(0.6f / cs); cfg.maxEdgeLen = (int)(12 / cs); cfg.maxSimplificationError = 1.3f;
	cfg.minRegionArea = 64; cfg.mergeRegionArea = 400; cfg.maxVertsPerPoly = 6; cfg.detailSampleDist = sampleDist < 0.9f ? 0 : cs * sampleDist; cfg.detailSampleMaxError = ch * sampleError;
	rcCalcBounds(v.data(), nv, cfg.bmin, cfg.bmax); rcCalcGridSize(cfg.bmin, cfg.bmax, cs, &cfg.width, &cfg.height);
	auto T0 = std::chrono::steady_clock::now();
	ctx.startTimer(RC_TIMER_TOTAL);
	rcHeightfield* hf = rcAllocHeightfield();
	rcCreateHeightfield(&ctx, *hf, cfg.width, cfg.height, cfg.bmin, cfg.bmax, cs, ch);
	std::vector<unsigned char> areas(nt, 0);
	rcMarkWalkableTriangles(&ctx, cfg.walkableSlopeAngle, v.data(), nv, t.data(), nt, areas.data());
	if (!rcRasterizeTriangles(&ctx, v.data(), nv, t.data(), areas.data(), nt, *hf, cfg.walkableClimb)) return 3;
	rcFilterLowHangingWalkableObstacles(&ctx, cfg.walkableClimb, *hf);
	rcFilterLedgeSpans(&ctx, cfg.walkableHeight, cfg.walkableClimb, *hf);
	rcFilterWalkableLowHeightSpans(&ctx, cfg.walkableHeight, *hf);
	rcCompactHeightfield* chf = rcAllocCompactHeightfield();
	if (!rcBuildCompactHeightfield(&ctx, cfg.walkableHeight, cfg.walkableClimb, *hf, *chf)) return 3;
	rcFreeHeightField(hf);
	if (!rcErodeWalkableArea(&ctx, cfg.walkableRadius, *chf)) return 3;
	if (!rcBuildDistanceField(&ctx, *chf)) return 3;
	if (!rcBuildRegions(&ctx, *chf, 0, cfg.minRegionArea, cfg.mergeRegionArea)) return 3;
	rcContourSet* cset = rcAllocContourSet();
	if (!rcBuildContours(&ctx, *chf, cfg.maxSimplificationError, cfg.maxEdgeLen, *cset)) return 3;
	rcPolyMesh* pm = rcAllocPolyMesh();
	if (!rcBuildPolyMesh(&ctx, *cset, cfg.maxVertsPerPoly, *pm)) return 3;
	rcPolyMeshDetail* dm = rcAllocPolyMeshDetail();
	if (!rcBuildPolyMeshDetail(&ctx, *pm, *chf, cfg.detailSampleDist, cfg.detailSampleMaxError, *dm)) return 3;
	rcFreeCompactHeightfield(chf); rcFreeContourSet(cset);
	for (int i = 0; i < pm->npolys; i++) { pm->flags[i] = 1; }
	dtNavMeshCreateParams p; memset(&p, 0, sizeof p);
	p.verts = pm->verts; p.vertCount = pm->nverts; p.polys = pm->polys; p.polyAreas = pm->areas; p.polyFlags = pm->flags; p.polyCount = pm->npolys; p.nvp = pm->nvp;
	p.detailMeshes = dm->meshes; p.detailVerts = dm->verts; p.detailVertsCount = dm->nverts; p.detailTris = dm->tris; p.detailTriCount = dm->ntris;
	p.walkableHeight = 2; p.walkableRadius = 0.6f; p.walkableClimb = 0.9f; rcVcopy(p.bmin, pm->bmin); rcVcopy(p.bmax, pm->bmax); p.cs = cs; p.ch = ch; p.buildBvTree = true;
	unsigned char* nd = 0; int nds = 0;
	if (!dtCreateNavMeshData(&p, &nd, &nds)) { fprintf(stderr, "dtCreateNavMeshData failed\n"); return 3; }
	ctx.stopTimer(RC_TIMER_TOTAL);
	double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - T0).count();
	unsigned long long h = fnv(1469598103934665603ULL, nd, nds);
	printf("grid %dx%d tris %d polys %d verts %d detailTris %d navbytes %d hash %016llx\n", cfg.width, cfg.height, nt, pm->npolys, pm->nverts, dm->ntris, nds, h);
	printf("wall %.1f ms peak_heap %zu allocs %zu\n", ms, g_peak, g_count);
	dtFree(nd); rcFreePolyMesh(pm); rcFreePolyMeshDetail(dm);
	return 0;
}
