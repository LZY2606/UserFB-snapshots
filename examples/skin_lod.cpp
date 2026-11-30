//
// examples/skin_lod.cpp
//
// Generates a small skinned character patch (a gently curved 17x17 sheet
// driven by two bones), runs the skin-aware quadric simplification, and
// writes the shared rest mesh plus sparse skin weights as text.
//
// Usage:
//   skin-example <output-file>
//
// Output format (zero-based indices):
//   SKIN_LOD                 first line
//   v x y z                  one output rest vertex
//   w vertex bone weight     one sparse, strictly positive influence
//   f i j k                  one output triangle
//
// Important semantics of the max_displacement budget:
//   * It bounds the cumulative distance, in every supplied pose, between a
//     surviving representative and each original vertex absorbed into its
//     collapse cluster (measured on the skinned positions).
//   * It is NOT a surface Hausdorff distance: it does not compare points of
//     the old and new surfaces directly and says nothing about gaps between
//     them.
//   * It does NOT constrain the continuous motion between two given poses.
//     Only the explicitly provided pose frames are checked; nothing
//     interpolates or limits animation over time.
//

#include <cstdio>
#include <cstring>
#include <cmath>
#include <vector>
#include <array>
#include <string>

#include "../src.cmd/Simplify.h"

using namespace Simplify;

namespace {

const int GRID = 17;

std::array<double,12> identity_matrix()
{
	std::array<double,12> m = {{1,0,0,0, 0,1,0,0, 0,0,1,0}};
	return m;
}

std::array<double,12> rot_y(double a)
{
	double c = std::cos(a), s = std::sin(a);
	std::array<double,12> m = {{c,0,s,0, 0,1,0,0, -s,0,c,0}};
	return m;
}

vec3f skin_at(const SkinContext& k, int pose, const vec3f& p,
              const std::vector<Influence>& w)
{
	vec3f r(0,0,0);
	for (size_t i = 0; i < w.size(); ++i)
	{
		const std::array<double,12>& m = k.poses[pose][w[i].bone];
		vec3f q(m[0]*p.x+m[1]*p.y+m[2]*p.z+m[3],
		        m[4]*p.x+m[5]*p.y+m[6]*p.z+m[7],
		        m[8]*p.x+m[9]*p.y+m[10]*p.z+m[11]);
		r.x += w[i].weight*q.x;
		r.y += w[i].weight*q.y;
		r.z += w[i].weight*q.z;
	}
	return r;
}

} // namespace

int main(int argc, char** argv)
{
	if (argc != 2)
	{
		std::printf("usage: %s <output-file>\n",
		            argc > 0 ? argv[0] : "skin-example");
		std::printf("writes a SKIN_LOD text mesh with rest positions,\n"
		            "sparse bone weights and triangle indices.\n");
		return 1;
	}

	// Build the character patch: 17x17 vertices, 512 triangles.
	for (int y = 0; y < GRID; ++y)
		for (int x = 0; x < GRID; ++x)
		{
			Vertex v;
			v = Vertex();
			v.p = vec3f((double)x, (double)y,
			            0.06*x*x + 0.04*y*y);
			vertices.push_back(v);
		}
	for (int y = 0; y < GRID-1; ++y)
		for (int x = 0; x < GRID-1; ++x)
		{
			int a = y*GRID+x, b = a+1, c = a+GRID, d = c+1;
			Triangle t;
			t = Triangle();
			t.material = 0;
			t.v[0]=a; t.v[1]=b; t.v[2]=d; triangles.push_back(t);
			t.v[0]=a; t.v[1]=d; t.v[2]=c; triangles.push_back(t);
		}
	const size_t input_faces = triangles.size();

	// Two bones with a bind pose (identity) and one bent frame.  The bone
	// matrices already include the inverse bind transform as required by
	// SkinContext.
	SkinContext ctx;
	ctx.max_displacement = 3.0;
	ctx.poses.resize(2);
	for (int b = 0; b < 2; ++b) ctx.poses[0].push_back(identity_matrix());
	ctx.poses[1].push_back(rot_y(0.6));
	ctx.poses[1].push_back(rot_y(-0.42));

	for (int y = 0; y < GRID; ++y)
		for (int x = 0; x < GRID; ++x)
		{
			double w1 = (double)x/(double)(GRID-1);
			std::vector<Influence> inf;
			Influence a; a.bone = 0; a.weight = 1.0-w1; inf.push_back(a);
			Influence b; b.bone = 1; b.weight = w1;      inf.push_back(b);
			ctx.weights.push_back(inf);
		}

	simplify_mesh(256, 7, false, &ctx);

	if (triangles.empty() || triangles.size() > 256 ||
	    triangles.size() >= input_faces)
	{
		std::fprintf(stderr,
			"skin-example: bad reduction %zu -> %zu faces\n",
			input_faces, triangles.size());
		return 2;
	}
	if (ctx.weights.size() != vertices.size())
	{
		std::fprintf(stderr, "skin-example: weights/vertices mismatch\n");
		return 2;
	}

	// Independently recompute the bent-frame positions from the output rest
	// mesh and sparse weights, and check they stay finite and non-degenerate.
	for (size_t i = 0; i < vertices.size(); ++i)
	{
		double sum = 0.0;
		for (size_t u = 0; u < ctx.weights[i].size(); ++u)
		{
			if (!(ctx.weights[i][u].weight > 0.0)) return 3;
			sum += ctx.weights[i][u].weight;
		}
		if (std::fabs(sum-1.0) > 1e-9) return 3;
		vec3f posed = skin_at(ctx, 1, vertices[i].p, ctx.weights[i]);
		if (!std::isfinite(posed.x) || !std::isfinite(posed.y) ||
		    !std::isfinite(posed.z))
			return 3;
	}
	for (size_t fi = 0; fi < triangles.size(); ++fi)
	{
		const Triangle& t = triangles[fi];
		vec3f a[3];
		for (int u = 0; u < 3; ++u)
			a[u] = skin_at(ctx, 1, vertices[t.v[u]].p,
			               ctx.weights[t.v[u]]);
		vec3f n; n.cross(a[1]-a[0], a[2]-a[0]);
		if (!(n.dot(n) > 0.0)) return 3;
	}

	FILE* out = std::fopen(argv[1], "w");
	if (!out)
	{
		std::fprintf(stderr, "skin-example: cannot open %s\n", argv[1]);
		return 4;
	}
	std::fprintf(out, "SKIN_LOD\n");
	for (size_t i = 0; i < vertices.size(); ++i)
		std::fprintf(out, "v %.10g %.10g %.10g\n",
		             vertices[i].p.x, vertices[i].p.y, vertices[i].p.z);
	for (size_t i = 0; i < ctx.weights.size(); ++i)
		for (size_t u = 0; u < ctx.weights[i].size(); ++u)
			std::fprintf(out, "w %zu %d %.10g\n",
			             i, ctx.weights[i][u].bone,
			             ctx.weights[i][u].weight);
	for (size_t i = 0; i < triangles.size(); ++i)
		std::fprintf(out, "f %d %d %d\n",
		             triangles[i].v[0], triangles[i].v[1],
		             triangles[i].v[2]);
	std::fclose(out);

	std::printf("SKIN_EXAMPLE_OK input_faces=%zu output_faces=%zu "
	            "output_vertices=%zu collapses=%zu\n",
	            input_faces, triangles.size(), vertices.size(),
	            ctx.accepted.size());
	std::printf("note: max_displacement is a per-vertex cumulative skinned\n"
	            "distance limit, not a Hausdorff distance, and it does not\n"
	            "constrain continuous motion between the supplied poses.\n");
	return 0;
}
