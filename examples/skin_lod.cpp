// Skin-aware LOD example.
//
// Builds a small animated character patch (a gently curved "shoulder"
// sheet driven by two bones), simplifies it once with the skinned mode
// of simplify_mesh() and writes a text LOD that carries one shared rest
// mesh plus sparse bone weights, so a runtime can keep animating the
// reduced mesh with the original bone transforms.
//
// Usage:
//   skin-example <output.txt>
//
// Output format (all indices are zero based):
//   SKIN_LOD            first line
//   v x y z             rest position of one vertex
//   w vertex bone w     one sparse bone weight (weights per vertex sum to 1)
//   f i j k             one triangle
//
// Note on the displacement limit: max_displacement is a *cumulative*
// per-vertex limit measured between the new representative and the
// original skinned positions of every source vertex it replaces, in each
// supplied pose. It is NOT a surface Hausdorff distance bound between
// the original and simplified surfaces, and it says nothing about
// continuous-time motion between the given poses - only the listed pose
// samples are constrained.

#include "src.cmd/Simplify.h"
#include <cstdio>
#include <cmath>
#include <vector>

int main(int argc, char **argv)
{
	if (argc < 2)
	{
		std::fprintf(stderr, "usage: %s <output.txt>\n", argv[0]);
		return 1;
	}
	using namespace Simplify;

	// character patch: 21x21 grid, gently curved like a shoulder
	const int N = 21;
	for (int y = 0; y < N; ++y)
		for (int x = 0; x < N; ++x)
		{
			Vertex v = {};
			double fx = x - 10.0, fy = y - 10.0;
			v.p = vec3f(x, y, 0.5*std::sin(fx*0.25) + 0.02*(fx*fx + fy*fy)/10.0);
			vertices.push_back(v);
		}
	for (int y = 0; y < N-1; ++y)
		for (int x = 0; x < N-1; ++x)
		{
			int a = y*N+x, b = a+1, c = a+N, d = c+1;
			Triangle t = {};
			t.v[0]=a; t.v[1]=b; t.v[2]=d; t.attr=0; t.material=-1;
			triangles.push_back(t);
			t.v[0]=a; t.v[1]=d; t.v[2]=c;
			triangles.push_back(t);
		}

	// two bones: upper arm (0) and forearm (1), smooth blend over x
	SkinContext ctx;
	ctx.weights.assign(vertices.size(), std::vector<Influence>());
	for (size_t i = 0; i < vertices.size(); ++i)
	{
		double w1 = (vertices[i].p.x - 6.0) / 9.0;
		if (w1 < 0.0) w1 = 0.0;
		if (w1 > 1.0) w1 = 1.0;
		Influence a; a.bone = 0; a.weight = 1.0 - w1;
		Influence b; b.bone = 1; b.weight = w1;
		if (a.weight > 0.0) ctx.weights[i].push_back(a);
		if (b.weight > 0.0) ctx.weights[i].push_back(b);
	}
	// pose 0: bind pose (identity). pose 1: forearm rotated 0.5 rad.
	std::array<double,12> I = {{1,0,0,0, 0,1,0,0, 0,0,1,0}};
	std::array<double,12> R = I;
	double ca = std::cos(0.5), sa = std::sin(0.5);
	R[0]=ca; R[1]=-sa; R[4]=sa; R[5]=ca;
	ctx.poses.assign(2, std::vector<std::array<double,12> >(2, I));
	ctx.poses[1][1] = R;
	ctx.max_displacement = 2.0;

	// keep the original data for verification
	std::vector<vec3f> orig_pos(vertices.size());
	for (size_t i = 0; i < vertices.size(); ++i) orig_pos[i] = vertices[i].p;
	std::vector<std::vector<Influence> > orig_w = ctx.weights;
	size_t orig_tris = triangles.size();

	int target = (int)(orig_tris / 3);
	simplify_mesh(target, 7, false, &ctx);

	if (triangles.empty() || triangles.size() > (size_t)target)
	{
		std::fprintf(stderr, "reduction failed: %zu faces left (target %d)\n",
		             triangles.size(), target);
		return 1;
	}
	if (ctx.weights.size() != vertices.size() ||
	    ctx.original_to_vertex.size() != orig_pos.size())
	{
		std::fprintf(stderr, "inconsistent skin output\n");
		return 1;
	}

	// verify a non-bind pose: recompute posed positions from the output
	// rest mesh and weights; every representative must stay within the
	// displacement limit of its original sources in pose 1.
	{
		double limit = ctx.max_displacement + 1e-9*(1.0 + ctx.max_displacement);
		std::vector<std::vector<size_t> > members(vertices.size());
		for (size_t m = 0; m < orig_pos.size(); ++m)
			if (ctx.original_to_vertex[m] >= 0)
				members[ctx.original_to_vertex[m]].push_back(m);
		for (size_t k = 0; k < vertices.size(); ++k)
		{
			vec3f posed(0,0,0);
			for (size_t j = 0; j < ctx.weights[k].size(); ++j)
			{
				const Influence &in = ctx.weights[k][j];
				vec3f q = skin_apply(ctx.poses[1][in.bone], vertices[k].p);
				posed += q * in.weight;
			}
			for (size_t j = 0; j < members[k].size(); ++j)
			{
				size_t m = members[k][j];
				vec3f orig(0,0,0);
				for (size_t u = 0; u < orig_w[m].size(); ++u)
				{
					vec3f q = skin_apply(ctx.poses[1][orig_w[m][u].bone], orig_pos[m]);
					orig += q * orig_w[m][u].weight;
				}
				vec3f d = posed - orig;
				if (d.length() > limit)
				{
					std::fprintf(stderr, "pose 1 displacement violated: %g > %g\n",
					             d.length(), limit);
					return 1;
				}
			}
		}
	}

	FILE *f = std::fopen(argv[1], "w");
	if (!f)
	{
		std::fprintf(stderr, "cannot write %s\n", argv[1]);
		return 1;
	}
	std::fprintf(f, "SKIN_LOD\n");
	for (size_t i = 0; i < vertices.size(); ++i)
		std::fprintf(f, "v %.9g %.9g %.9g\n",
		             vertices[i].p.x, vertices[i].p.y, vertices[i].p.z);
	for (size_t i = 0; i < ctx.weights.size(); ++i)
		for (size_t j = 0; j < ctx.weights[i].size(); ++j)
			std::fprintf(f, "w %zu %d %.9g\n",
			             i, ctx.weights[i][j].bone, ctx.weights[i][j].weight);
	for (size_t i = 0; i < triangles.size(); ++i)
		std::fprintf(f, "f %d %d %d\n",
		             triangles[i].v[0], triangles[i].v[1], triangles[i].v[2]);
	std::fclose(f);

	std::printf("SKIN_LOD_EXAMPLE_OK faces=%zu->%zu vertices=%zu collapses=%zu\n",
	            orig_tris, triangles.size(), vertices.size(), ctx.accepted.size());
	std::printf("note: max_displacement is a cumulative per-vertex limit, not a\n"
	            "surface Hausdorff bound, and it constrains only the listed poses,\n"
	            "not continuous-time motion between them.\n");
	return 0;
}
