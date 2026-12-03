// Generates a character-like patch, runs the skinned rest-space LOD mode, and
// writes a text example: rest positions, sparse weights and face indices.
//
// Usage: skin_lod <output.txt>
//
// File format:
//   SKIN_LOD
//   v x y z
//   w <vertex> <bone> <weight>
//   f <i> <j> <k>        (zero based indices)
//
// The example also checks that the patch was decimated and that at least one
// non-bind pose reproduces the skinned positions independently.
//
// Notes on the displacement limit: max_displacement bounds how far the new
// representative may depart - in every supplied pose - from each original
// member's own skinned position.  It is a cumulative, per-vertex bound carried
// across the whole chain of collapses.  It is NOT a surface Hausdorff distance
// between the dense and simplified patches, and it says nothing about the
// continuous-time motion between the given poses: intermediate times are not
// constrained, only the poses actually passed in `poses`.

#include "src.cmd/Simplify.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace
{
	typedef std::array<double,3> P3;
	typedef std::array<double,12> M12;

	M12 ident()
	{
		M12 a; a.fill(0.0); a[0]=a[5]=a[10]=1.0; return a;
	}

	M12 rotate_y(double t)
	{
		M12 a = ident();
		a[0]=std::cos(t); a[2]=std::sin(t); a[8]=-std::sin(t); a[10]=std::cos(t);
		return a;
	}

	M12 translate(double x, double y, double z)
	{
		M12 a = ident(); a[3]=x; a[7]=y; a[11]=z; return a;
	}

	P3 apply_affine(const M12& a, const P3& p)
	{
		P3 o;
		o[0]=a[0]*p[0]+a[1]*p[1]+a[2]*p[2]+a[3];
		o[1]=a[4]*p[0]+a[5]*p[1]+a[6]*p[2]+a[7];
		o[2]=a[8]*p[0]+a[9]*p[1]+a[10]*p[2]+a[11];
		return o;
	}

	P3 skinned_at(const std::vector<M12>& pose, const std::vector<Simplify::Influence>& w, const P3& p)
	{
		P3 o; o[0]=o[1]=o[2]=0.0;
		for (size_t i=0;i<w.size();++i)
		{
			P3 q = apply_affine(pose[(size_t)w[i].bone], p);
			o[0]+=w[i].weight*q[0]; o[1]+=w[i].weight*q[1]; o[2]+=w[i].weight*q[2];
		}
		return o;
	}

	bool fail(const char* what)
	{
		std::fprintf(stderr, "skin_lod: %s\n", what);
		return false;
	}
}

int main(int argc, char** argv)
{
	if (argc != 2) { fail("usage: skin_lod <output.txt>"); return 2; }
	const char* outpath = argv[1];

	// A gently curved character-like sheet: 17x17 rest positions with a mild
	// bulge, weighted between two bones along x, plus an unused vertex.
	const int N = 17;
	typedef std::vector<P3> VP;
	Simplify::vertices.clear();
	Simplify::triangles.clear();

	for (int y=0;y<N;++y)
		for (int x=0;x<N;++x)
		{
			P3 p = {{ (double)x, (double)y, 0.4*std::sin(0.35*x) + 0.15*std::sin(0.5*y) }};
			Simplify::Vertex v;
			v.p = vec3f(p[0], p[1], p[2]);
			Simplify::vertices.push_back(v);
		}
	// An unreferenced vertex at the end must be dropped from the result.
	{
		Simplify::Vertex v;
		v.p = vec3f(200.0, 200.0, 50.0);
		Simplify::vertices.push_back(v);
	}

	for (int y=0;y+1<N;++y)
		for (int x=0;x+1<N;++x)
		{
			int a=y*N+x, b=a+1, c=a+N, d=c+1;
			Simplify::Triangle t;
			std::memset((void*)&t, 0, sizeof(t));
			t.material = -1;
			t.v[0]=a; t.v[1]=b; t.v[2]=d;
			Simplify::triangles.push_back(t);
			t.v[0]=a; t.v[1]=d; t.v[2]=c;
			Simplify::triangles.push_back(t);
		}

	// Two poses: explicit bind pose, then a bend.  Matrices already include
	// the inverse bind transform (here: identity bind, so pose matrices are
	// the world transforms of each bone).
	std::vector<M12> bind, bent;
	bind.push_back(ident());
	bind.push_back(ident());
	bent.push_back(rotate_y(0.20));          // left bone rotates about y
	bent.push_back(translate(0.0, 0.35, 0.0) ); // right bone lifts

	std::vector<std::vector<M12> > poses;
	poses.push_back(bind);
	poses.push_back(bent);

	// Weights: smooth blend between bone 0 and bone 1 along x.
	typedef std::vector<std::vector<Simplify::Influence> > WP;
	WP weights;
	for (int i=0;i<(int)Simplify::vertices.size();++i)
	{
		std::vector<Simplify::Influence> w;
		if (i >= N*N)
		{
			w.push_back(Simplify::Influence(0, 1.0));
		}
		else
		{
			double f = (double)(i % N) / (double)(N-1);
			if (f <= 0.0) w.push_back(Simplify::Influence(0, 1.0));
			else if (f >= 1.0) w.push_back(Simplify::Influence(1, 1.0));
			else
			{
				w.push_back(Simplify::Influence(0, 1.0-f));
				w.push_back(Simplify::Influence(1, f));
			}
		}
		weights.push_back(w);
	}

	size_t input_faces = Simplify::triangles.size();

	Simplify::SkinContext ctx;
	ctx.weights = weights;
	ctx.poses = poses;
	ctx.max_displacement = 3.0;

	int target = 256;
	Simplify::simplify_mesh(target, 7, false, &ctx);

	if (Simplify::triangles.empty()) { fail("no faces survived"); return 1; }
	if (Simplify::triangles.size() >= input_faces) { fail("no reduction"); return 1; }
	if (Simplify::triangles.size() > (size_t)target) { fail("target not met enough"); return 1; }
	if (ctx.weights.size() != Simplify::vertices.size()) { fail("weights/vertices mismatch"); return 1; }
	if (ctx.original_to_vertex.size() != (size_t)(N*N+1)) { fail("original map size"); return 1; }

	// Independent check: in the non-bind pose, every final vertex's stored rest
	// position and weights reproduce a finite position, and every face keeps a
	// positive area.
	for (size_t i=0;i<Simplify::vertices.size();++i)
	{
		if (ctx.weights[i].empty()) { fail("empty weight vector"); return 1; }
		double sum=0.0;
		for (size_t j=0;j<ctx.weights[i].size();++j) sum += ctx.weights[i][j].weight;
		if (std::fabs(sum-1.0) > 1e-10) { fail("weights not normalized"); return 1; }
	}
	for (size_t s=1;s<poses.size();++s)
	{
		for (size_t f=0;f<Simplify::triangles.size();++f)
		{
			const Simplify::Triangle& t = Simplify::triangles[f];
			P3 p[3];
			for (int k=0;k<3;++k)
			{
				int id=t.v[k];
				P3 rp = {{ Simplify::vertices[id].p.x, Simplify::vertices[id].p.y, Simplify::vertices[id].p.z }};
				p[k] = skinned_at(poses[s], ctx.weights[(size_t)id], rp);
				if (!std::isfinite(p[k][0]+p[k][1]+p[k][2])) { fail("non finite skinned position"); return 1; }
			}
			double ux=p[1][0]-p[0][0], uy=p[1][1]-p[0][1], uz=p[1][2]-p[0][2];
			double vx=p[2][0]-p[0][0], vy=p[2][1]-p[0][1], vz=p[2][2]-p[0][2];
			double nx=uy*vz-uz*vy, ny=uz*vx-ux*vz, nz=ux*vy-uy*vx;
			if (!(nx*nx+ny*ny+nz*nz > 0.0)) { fail("degenerate face in a pose"); return 1; }
		}
	}

	FILE* out = std::fopen(outpath, "w");
	if (!out) { fail("cannot open output"); return 1; }
	std::fprintf(out, "SKIN_LOD\n");
	for (size_t i=0;i<Simplify::vertices.size();++i)
		std::fprintf(out, "v %.10g %.10g %.10g\n",
			Simplify::vertices[i].p.x, Simplify::vertices[i].p.y, Simplify::vertices[i].p.z);
	for (size_t i=0;i<ctx.weights.size();++i)
		for (size_t j=0;j<ctx.weights[i].size();++j)
			std::fprintf(out, "w %d %d %.10g\n", (int)i, ctx.weights[i][j].bone, ctx.weights[i][j].weight);
	for (size_t f=0;f<Simplify::triangles.size();++f)
		std::fprintf(out, "f %d %d %d\n",
			Simplify::triangles[f].v[0], Simplify::triangles[f].v[1], Simplify::triangles[f].v[2]);
	std::fclose(out);

	std::printf("SKIN_LOD_OK faces=%zu vertices=%zu accepted=%zu\n",
		Simplify::triangles.size(), Simplify::vertices.size(), ctx.accepted.size());
	return 0;
}
