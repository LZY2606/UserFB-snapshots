/////////////////////////////////////////////
//
// Mesh Simplification Tutorial
//
// (C) by Sven Forstmann in 2014
//
// License : MIT
// http://opensource.org/licenses/MIT
//
//https://github.com/sp4cerat/Fast-Quadric-Mesh-Simplification
//
// 5/2016: Chris Rorden created minimal version for OSX/Linux/Windows compile

//#include <iostream>
//#include <stddef.h>
//#include <functional>
//#include <sys/stat.h>
//#include <stdbool.h>
#include <string.h>
//#include <ctype.h>
//#include <float.h>
#include <stdio.h>
#include <stdlib.h>
#include <map>
#include <vector>
#include <string>
#include <math.h>
#include <float.h> //FLT_EPSILON, DBL_EPSILON

#include "SimplifySkin.h"

#define loopi(start_l,end_l) for ( int i=start_l;i<end_l;++i )
#define loopi(start_l,end_l) for ( int i=start_l;i<end_l;++i )
#define loopj(start_l,end_l) for ( int j=start_l;j<end_l;++j )
#define loopk(start_l,end_l) for ( int k=start_l;k<end_l;++k )

struct vector3
{
double x, y, z;
};

struct vec3f
{
	double x, y, z;

	inline vec3f( void ) {}

	//inline vec3f operator =( vector3 a )
	// { vec3f b ; b.x = a.x; b.y = a.y; b.z = a.z; return b;}

	inline vec3f( vector3 a )
	 { x = a.x; y = a.y; z = a.z; }

	inline vec3f( const double X, const double Y, const double Z )
	{ x = X; y = Y; z = Z; }

	inline vec3f operator + ( const vec3f& a ) const
	{ return vec3f( x + a.x, y + a.y, z + a.z ); }

	inline vec3f operator += ( const vec3f& a ) const
	{ return vec3f( x + a.x, y + a.y, z + a.z ); }

	inline vec3f operator * ( const double a ) const
	{ return vec3f( x * a, y * a, z * a ); }

	inline vec3f operator * ( const vec3f a ) const
	{ return vec3f( x * a.x, y * a.y, z * a.z ); }

	inline vec3f v3 () const
	{ return vec3f( x , y, z ); }

	inline vec3f operator = ( const vector3 a )
	{ x=a.x;y=a.y;z=a.z;return *this; }

	inline vec3f operator = ( const vec3f a )
	{ x=a.x;y=a.y;z=a.z;return *this; }

	inline vec3f operator / ( const vec3f a ) const
	{ return vec3f( x / a.x, y / a.y, z / a.z ); }

	inline vec3f operator - ( const vec3f& a ) const
	{ return vec3f( x - a.x, y - a.y, z - a.z ); }

	inline vec3f operator / ( const double a ) const
	{ return vec3f( x / a, y / a, z / a ); }

	inline double dot( const vec3f& a ) const
	{ return a.x*x + a.y*y + a.z*z; }

	inline vec3f cross( const vec3f& a , const vec3f& b )
	{
		x = a.y * b.z - a.z * b.y;
		y = a.z * b.x - a.x * b.z;
		z = a.x * b.y - a.y * b.x;
		return *this;
	}

	inline double angle( const vec3f& v )
	{
		vec3f a = v , b = *this;
		double dot = v.x*x + v.y*y + v.z*z;
		double len = a.length() * b.length();
		if(len==0)len=0.00001f;
		double input = dot  / len;
		if (input<-1) input=-1;
		if (input>1) input=1;
		return (double) acos ( input );
	}

	inline double angle2( const vec3f& v , const vec3f& w )
	{
		vec3f a = v , b= *this;
		double dot = a.x*b.x + a.y*b.y + a.z*b.z;
		double len = a.length() * b.length();
		if(len==0)len=1;

		vec3f plane; plane.cross( b,w );

		if ( plane.x * a.x + plane.y * a.y + plane.z * a.z > 0 )
			return (double) -acos ( dot  / len );

		return (double) acos ( dot  / len );
	}

	inline vec3f rot_x( double a )
	{
		double yy = cos ( a ) * y + sin ( a ) * z;
		double zz = cos ( a ) * z - sin ( a ) * y;
		y = yy; z = zz;
		return *this;
	}
	inline vec3f rot_y( double a )
	{
		double xx = cos ( -a ) * x + sin ( -a ) * z;
		double zz = cos ( -a ) * z - sin ( -a ) * x;
		x = xx; z = zz;
		return *this;
	}
	inline void clamp( double min, double max )
	{
		if (x<min) x=min;
		if (y<min) y=min;
		if (z<min) z=min;
		if (x>max) x=max;
		if (y>max) y=max;
		if (z>max) z=max;
	}
	inline vec3f rot_z( double a )
	{
		double yy = cos ( a ) * y + sin ( a ) * x;
		double xx = cos ( a ) * x - sin ( a ) * y;
		y = yy; x = xx;
		return *this;
	}
	inline vec3f invert()
	{
		x=-x;y=-y;z=-z;return *this;
	}
	inline vec3f frac()
	{
		return vec3f(
			x-double(int(x)),
			y-double(int(y)),
			z-double(int(z))
			);
	}

	inline vec3f integer()
	{
		return vec3f(
			double(int(x)),
			double(int(y)),
			double(int(z))
			);
	}

	inline double length() const
	{
		return (double)sqrt(x*x + y*y + z*z);
	}

	inline vec3f normalize( double desired_length = 1 )
	{
		double square = sqrt(x*x + y*y + z*z);
		/*
		if (square <= 0.00001f )
		{
			x=1;y=0;z=0;
			return *this;
		}*/
		//double len = desired_length / square;
		x/=square;y/=square;z/=square;

		return *this;
	}
	static vec3f normalize( vec3f a );

	static void random_init();
	static double random_double();
	static vec3f random();

	static int random_number;

	double random_double_01(double a){
		double rnf=a*14.434252+a*364.2343+a*4213.45352+a*2341.43255+a*254341.43535+a*223454341.3523534245+23453.423412;
		int rni=((int)rnf)%100000;
		return double(rni)/(100000.0f-1.0f);
	}

	vec3f random01_fxyz(){
		x=(double)random_double_01(x);
		y=(double)random_double_01(y);
		z=(double)random_double_01(z);
		return *this;
	}

};

vec3f barycentric(const vec3f &p, const vec3f &a, const vec3f &b, const vec3f &c){
	vec3f v0 = b-a;
	vec3f v1 = c-a;
	vec3f v2 = p-a;
	double d00 = v0.dot(v0);
	double d01 = v0.dot(v1);
	double d11 = v1.dot(v1);
	double d20 = v2.dot(v0);
	double d21 = v2.dot(v1);
	double denom = d00*d11-d01*d01;
	double v = (d11 * d20 - d01 * d21) / denom;
	double w = (d00 * d21 - d01 * d20) / denom;
	double u = 1.0 - v - w;
	return vec3f(u,v,w);
}

vec3f interpolate(const vec3f &p, const vec3f &a, const vec3f &b, const vec3f &c, const vec3f attrs[3])
{
	vec3f bary = barycentric(p,a,b,c);
	vec3f out = vec3f(0,0,0);
	out = out + attrs[0] * bary.x;
	out = out + attrs[1] * bary.y;
	out = out + attrs[2] * bary.z;
	return out;
}

double min(double v1, double v2) {
	return fmin(v1,v2);
}


class SymetricMatrix {

	public:

	// Constructor

	SymetricMatrix(double c=0) { loopi(0,10) m[i] = c;  }

	SymetricMatrix(	double m11, double m12, double m13, double m14,
		            double m22, double m23, double m24,
		                        double m33, double m34,
		                                    double m44) {
		m[0] = m11;  m[1] = m12;  m[2] = m13;  m[3] = m14;
		             m[4] = m22;  m[5] = m23;  m[6] = m24;
		                          m[7] = m33;  m[8] = m34;
		                                       m[9] = m44;
	}

	// Make plane

	SymetricMatrix(double a,double b,double c,double d)
	{
		m[0] = a*a;  m[1] = a*b;  m[2] = a*c;  m[3] = a*d;
		             m[4] = b*b;  m[5] = b*c;  m[6] = b*d;
		                          m[7 ] =c*c; m[8 ] = c*d;
		                                       m[9 ] = d*d;
	}

	double operator[](int c) const { return m[c]; }

	// Determinant

	double det(	int a11, int a12, int a13,
				int a21, int a22, int a23,
				int a31, int a32, int a33)
	{
		double det =  m[a11]*m[a22]*m[a33] + m[a13]*m[a21]*m[a32] + m[a12]*m[a23]*m[a31]
					- m[a13]*m[a22]*m[a31] - m[a11]*m[a23]*m[a32]- m[a12]*m[a21]*m[a33];
		return det;
	}

	const SymetricMatrix operator+(const SymetricMatrix& n) const
	{
		return SymetricMatrix( m[0]+n[0],   m[1]+n[1],   m[2]+n[2],   m[3]+n[3],
						                    m[4]+n[4],   m[5]+n[5],   m[6]+n[6],
						                                 m[ 7]+n[ 7], m[ 8]+n[8 ],
						                                              m[ 9]+n[9 ]);
	}

	SymetricMatrix& operator+=(const SymetricMatrix& n)
	{
		 m[0]+=n[0];   m[1]+=n[1];   m[2]+=n[2];   m[3]+=n[3];
		 m[4]+=n[4];   m[5]+=n[5];   m[6]+=n[6];   m[7]+=n[7];
		 m[8]+=n[8];   m[9]+=n[9];
		return *this;
	}

	double m[10];
};
///////////////////////////////////////////

namespace Simplify
{
	// Global Variables & Strctures
	enum Attributes {
		NONE,
		NORMAL = 2,
		TEXCOORD = 4,
		COLOR = 8
	};
	struct Triangle { int v[3];double err[4];int deleted,dirty,attr;vec3f n;vec3f uvs[3];int material; };
	struct Vertex { vec3f p;int tstart,tcount;SymetricMatrix q;int border;};
	struct Ref { int tid,tvertex; };
	std::vector<Triangle> triangles;
	std::vector<Vertex> vertices;
	std::vector<Ref> refs;
	std::string mtllib;
	std::vector<std::string> materials;

	// Helper functions

	double vertex_error(SymetricMatrix q, double x, double y, double z);
	double calculate_error(int id_v1, int id_v2, vec3f &p_result);
	bool flipped(vec3f p,int i0,int i1,Vertex &v0,Vertex &v1,std::vector<int> &deleted);
	void update_uvs(int i0,const Vertex &v,const vec3f &p,std::vector<int> &deleted);
	void update_triangles(int i0,Vertex &v,std::vector<int> &deleted,int &deleted_triangles);
	void update_mesh(int iteration);
	void compact_mesh();

	// ----------------------------------------------------------------
	// Skin-aware simplification (optional SkinContext mode).
	//
	// When a SkinContext is passed to simplify_mesh, the shared rest
	// mesh is simplified while bone weights are carried along: each
	// collapse merges the source clusters' weights (mass averaged,
	// same bone merged, zero terms dropped, ascending bone order) and
	// the candidate cost is the sum over poses of the original posed
	// plane quadrics pulled back into rest space through the merged
	// skinning affine map. Admissibility enforces a cumulative
	// per-vertex displacement limit against the original skinned
	// positions and per-pose non-degenerate, non-flipping faces.
	// All state is rebuilt per call; nothing leaks between calls.

	struct SkinState
	{
		SkinContext *ctx;
		size_t nposes, nbones, norig;
		double maxd;
		std::vector<std::vector<Influence> > cw;        // merged weights per current vertex
		std::vector<std::vector<int> > members;         // sorted original indices per current vertex
		std::vector<std::vector<SymetricMatrix> > qpose; // accumulated posed quadrics per vertex
		std::vector<std::vector<vec3f> > posed;         // posed[s][m]: original skinned positions
	};
	SkinState *skin_state = 0;
	struct SkinStateGuard
	{
		SkinState **slot;
		SkinStateGuard(SkinState **s) : slot(s) {}
		~SkinStateGuard() { *slot = 0; }
	};

	// Apply a 3x4 affine matrix (row-major) to a rest position.
	vec3f skin_apply(const std::array<double,12> &M, const vec3f &p)
	{
		return vec3f(
			M[0]*p.x + M[1]*p.y + M[2]*p.z + M[3],
			M[4]*p.x + M[5]*p.y + M[6]*p.z + M[7],
			M[8]*p.x + M[9]*p.y + M[10]*p.z + M[11]);
	}

	// Skinned position of a rest point under a weight list in one pose.
	vec3f skin_point(const SkinState &S, const std::vector<Influence> &w, size_t s, const vec3f &p)
	{
		vec3f r(0,0,0);
		for (size_t k = 0; k < w.size(); ++k)
		{
			const std::array<double,12> &M = S.ctx->poses[s][w[k].bone];
			double c = w[k].weight;
			r.x += c * (M[0]*p.x + M[1]*p.y + M[2]*p.z + M[3]);
			r.y += c * (M[4]*p.x + M[5]*p.y + M[6]*p.z + M[7]);
			r.z += c * (M[8]*p.x + M[9]*p.y + M[10]*p.z + M[11]);
		}
		return r;
	}

	// Canonical weight list: sorted by bone, same bone merged, zeros dropped.
	std::vector<Influence> skin_canonical(const std::vector<Influence> &w)
	{
		std::vector<Influence> s(w);
		std::sort(s.begin(), s.end(),
			[](const Influence &a, const Influence &b) { return a.bone < b.bone; });
		std::vector<Influence> out;
		for (size_t k = 0; k < s.size(); ++k)
		{
			if (!out.empty() && out.back().bone == s[k].bone)
				out.back().weight += s[k].weight;
			else
				out.push_back(s[k]);
		}
		size_t wn = 0;
		for (size_t k = 0; k < out.size(); ++k)
			if (out[k].weight != 0.0) out[wn++] = out[k];
		out.resize(wn);
		return out;
	}

	// Mass averaged merge of two clusters' weights (each original
	// vertex has mass 1, so cluster mass is its member count).
	std::vector<Influence> skin_merge_weights(const std::vector<Influence> &a, double ma,
	                                          const std::vector<Influence> &b, double mb)
	{
		double tot = ma + mb;
		std::vector<Influence> out;
		size_t i = 0, j = 0;
		while (i < a.size() && j < b.size())
		{
			if (a[i].bone < b[j].bone)      { out.push_back(a[i]); out.back().weight *= ma/tot; ++i; }
			else if (b[j].bone < a[i].bone) { out.push_back(b[j]); out.back().weight *= mb/tot; ++j; }
			else
			{
				Influence f; f.bone = a[i].bone;
				f.weight = (a[i].weight*ma + b[j].weight*mb)/tot;
				out.push_back(f); ++i; ++j;
			}
		}
		while (i < a.size()) { out.push_back(a[i]); out.back().weight *= ma/tot; ++i; }
		while (j < b.size()) { out.push_back(b[j]); out.back().weight *= mb/tot; ++j; }
		size_t wn = 0;
		for (size_t k = 0; k < out.size(); ++k)
			if (out[k].weight != 0.0) out[wn++] = out[k];
		out.resize(wn);
		return out;
	}

	// Validate the skin context and the public mesh before anything is
	// modified. Throws std::invalid_argument on any structural problem,
	// non-finite value, invalid pose/weight or negative displacement cap.
	void skin_validate(SkinContext *ctx)
	{
		size_t nv = vertices.size();
		if (ctx->weights.size() != nv)
			throw std::invalid_argument("skin: weights must match vertex count");
		size_t np = ctx->poses.size();
		if (np < 1 || np > 8)
			throw std::invalid_argument("skin: need 1..8 poses");
		size_t nb = ctx->poses[0].size();
		if (nb < 1 || nb > 64)
			throw std::invalid_argument("skin: need 1..64 bones");
		for (size_t s = 0; s < np; ++s)
		{
			if (ctx->poses[s].size() != nb)
				throw std::invalid_argument("skin: poses disagree on bone count");
			for (size_t b = 0; b < nb; ++b)
			{
				const std::array<double,12> &M = ctx->poses[s][b];
				for (int k = 0; k < 12; ++k)
					if (!std::isfinite(M[k]))
						throw std::invalid_argument("skin: non-finite bone matrix");
				double det = M[0]*(M[5]*M[10]-M[6]*M[9])
				           - M[1]*(M[4]*M[10]-M[6]*M[8])
				           + M[2]*(M[4]*M[ 9]-M[5]*M[8]);
				if (det == 0.0)
					throw std::invalid_argument("skin: singular bone matrix");
			}
		}
		if (!std::isfinite(ctx->max_displacement) || ctx->max_displacement < 0.0)
			throw std::invalid_argument("skin: bad max_displacement");
		for (size_t i = 0; i < nv; ++i)
		{
			const vec3f &p = vertices[i].p;
			if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
				throw std::invalid_argument("skin: non-finite vertex position");
			const std::vector<Influence> &w = ctx->weights[i];
			double sum = 0.0;
			for (size_t k = 0; k < w.size(); ++k)
			{
				if (w[k].bone < 0 || (size_t)w[k].bone >= nb)
					throw std::invalid_argument("skin: bone index out of range");
				if (!std::isfinite(w[k].weight) || w[k].weight < 0.0)
					throw std::invalid_argument("skin: invalid weight");
				sum += w[k].weight;
			}
			if (std::fabs(sum - 1.0) > 1e-10)
				throw std::invalid_argument("skin: weights must sum to 1");
		}
		for (size_t i = 0; i < triangles.size(); ++i)
			for (int j = 0; j < 3; ++j)
				if (triangles[i].v[j] < 0 || (size_t)triangles[i].v[j] >= nv)
					throw std::invalid_argument("skin: triangle index out of range");
		// every input face must keep positive area in every pose
		for (size_t s = 0; s < np; ++s)
		{
			std::vector<vec3f> posed(nv);
			for (size_t i = 0; i < nv; ++i)
			{
				vec3f r(0,0,0);
				const std::vector<Influence> &w = ctx->weights[i];
				for (size_t k = 0; k < w.size(); ++k)
				{
					vec3f q = skin_apply(ctx->poses[s][w[k].bone], vertices[i].p);
					r.x += w[k].weight*q.x; r.y += w[k].weight*q.y; r.z += w[k].weight*q.z;
				}
				posed[i] = r;
			}
			for (size_t i = 0; i < triangles.size(); ++i)
			{
				const Triangle &t = triangles[i];
				vec3f n; n.cross(posed[t.v[1]]-posed[t.v[0]], posed[t.v[2]]-posed[t.v[0]]);
				if (!(n.length() > 0.0))
					throw std::invalid_argument("skin: degenerate posed face");
			}
		}
	}

	// Build per-call skin state: canonical weights, singleton source
	// clusters, original skinned positions and the original per-pose
	// plane quadrics collected per vertex from its incident faces.
	void skin_init(SkinState &S, SkinContext *ctx)
	{
		S.ctx = ctx;
		S.nposes = ctx->poses.size();
		S.nbones = ctx->poses[0].size();
		S.norig = vertices.size();
		S.maxd = ctx->max_displacement;
		S.cw.assign(S.norig, std::vector<Influence>());
		for (size_t i = 0; i < S.norig; ++i)
			S.cw[i] = skin_canonical(ctx->weights[i]);
		S.members.assign(S.norig, std::vector<int>(1, 0));
		for (size_t i = 0; i < S.norig; ++i)
			S.members[i][0] = (int)i;
		S.qpose.assign(S.norig, std::vector<SymetricMatrix>(S.nposes, SymetricMatrix(0.0)));
		S.posed.assign(S.nposes, std::vector<vec3f>(S.norig));
		for (size_t s = 0; s < S.nposes; ++s)
			for (size_t i = 0; i < S.norig; ++i)
				S.posed[s][i] = skin_point(S, S.cw[i], s, vertices[i].p);
		for (size_t i = 0; i < triangles.size(); ++i)
		{
			Triangle &t = triangles[i];
			if (t.deleted) continue;
			for (size_t s = 0; s < S.nposes; ++s)
			{
				vec3f q0 = S.posed[s][t.v[0]];
				vec3f q1 = S.posed[s][t.v[1]];
				vec3f q2 = S.posed[s][t.v[2]];
				vec3f n; n.cross(q1-q0, q2-q0);
				n.normalize();
				SymetricMatrix Q(n.x, n.y, n.z, -n.dot(q0));
				for (int j = 0; j < 3; ++j)
					S.qpose[t.v[j]][s] = S.qpose[t.v[j]][s] + Q;
			}
		}
	}

	// Admissibility of one candidate rest position for the merged
	// cluster of (i0,i1) under merged weights W with per-pose affines A.
	bool skin_candidate_ok(int i0, int i1, const std::vector<Influence> &W,
	                       const std::vector<std::array<double,12> > &A, const vec3f &p)
	{
		SkinState &S = *skin_state;
		// cumulative displacement: the new representative must stay close
		// to every original member's skinned position in every pose
		double limit = S.maxd + 1e-9 * (1.0 + S.maxd);
		for (int e = 0; e < 2; ++e)
		{
			const std::vector<int> &mem = S.members[e ? i1 : i0];
			for (size_t k = 0; k < mem.size(); ++k)
				for (size_t s = 0; s < S.nposes; ++s)
				{
					vec3f d = skin_apply(A[s], p) - S.posed[s][mem[k]];
					if (d.length() > limit) return false;
				}
		}
		// per-pose orientation of surviving affected faces
		for (int e = 0; e < 2; ++e)
		{
			int im = e ? i1 : i0; // moving vertex
			int io = e ? i0 : i1; // other endpoint (face removed if shared)
			Vertex &v = vertices[im];
			for (int k = 0; k < v.tcount; ++k)
			{
				Ref &r = refs[v.tstart+k];
				Triangle &t = triangles[r.tid];
				if (t.deleted) continue;
				if (t.v[0]==io || t.v[1]==io || t.v[2]==io) continue; // removed by collapse
				for (size_t s = 0; s < S.nposes; ++s)
				{
					vec3f q[3];
					for (int c = 0; c < 3; ++c)
						q[c] = skin_point(S, S.cw[t.v[c]], s, vertices[t.v[c]].p);
					vec3f n0; n0.cross(q[1]-q[0], q[2]-q[0]);
					q[r.tvertex] = skin_apply(A[s], p);
					vec3f n1; n1.cross(q[1]-q[0], q[2]-q[0]);
					if (!(n1.length() > 0.0)) return false; // must stay non-degenerate
					if (!(n0.dot(n1) > 0.0)) return false;  // must not flip
				}
			}
		}
		(void)W;
		return true;
	}

	// Skinned edge cost: merged weights, per-pose pull-back of the
	// accumulated original quadrics, best admissible candidate.
	// Returns DBL_MAX when no candidate is admissible.
	double skin_calculate_error(int id_v1, int id_v2, vec3f &p_result)
	{
		SkinState &S = *skin_state;
		size_t np = S.nposes;
		std::vector<Influence> W = skin_merge_weights(
			S.cw[id_v1], (double)S.members[id_v1].size(),
			S.cw[id_v2], (double)S.members[id_v2].size());
		// per-pose skinning affine map of the merged cluster
		std::vector<std::array<double,12> > A(np);
		for (size_t s = 0; s < np; ++s)
		{
			for (int k = 0; k < 12; ++k) A[s][k] = 0.0;
			for (size_t k = 0; k < W.size(); ++k)
			{
				const std::array<double,12> &M = S.ctx->poses[s][W[k].bone];
				for (int c = 0; c < 12; ++c) A[s][c] += W[k].weight * M[c];
			}
		}
		// pull the accumulated posed quadrics back into rest space
		SymetricMatrix Tq(0.0);
		for (size_t s = 0; s < np; ++s)
		{
			SymetricMatrix Qs = S.qpose[id_v1][s] + S.qpose[id_v2][s];
			double q[4][4];
			q[0][0]=Qs[0]; q[0][1]=q[1][0]=Qs[1]; q[0][2]=q[2][0]=Qs[2]; q[0][3]=q[3][0]=Qs[3];
	                     q[1][1]=Qs[4]; q[1][2]=q[2][1]=Qs[5]; q[1][3]=q[3][1]=Qs[6];
	                                    q[2][2]=Qs[7]; q[2][3]=q[3][2]=Qs[8];
	                                                       q[3][3]=Qs[9];
			// columns of the 4x4 homogeneous map G = [[L,t],[0,1]]
			const std::array<double,12> &As = A[s];
			double g[4][4];
			for (int c = 0; c < 3; ++c)
			{
				g[c][0] = As[c]; g[c][1] = As[4+c]; g[c][2] = As[8+c]; g[c][3] = 0.0;
			}
			g[3][0] = As[3]; g[3][1] = As[7]; g[3][2] = As[11]; g[3][3] = 1.0;
			double qg[4][4]; // qg[c] = Q * g[c]
			for (int c = 0; c < 4; ++c)
				for (int r = 0; r < 4; ++r)
					qg[c][r] = q[r][0]*g[c][0] + q[r][1]*g[c][1] + q[r][2]*g[c][2] + q[r][3]*g[c][3];
			static const int idx[4][4] = {{0,1,2,3},{1,4,5,6},{2,5,7,8},{3,6,8,9}};
			double tt[10];
			for (int k = 0; k < 10; ++k) tt[k] = 0.0;
			for (int r = 0; r < 4; ++r)
				for (int c = r; c < 4; ++c)
					tt[idx[r][c]] += g[r][0]*qg[c][0] + g[r][1]*qg[c][1]
					               + g[r][2]*qg[c][2] + g[r][3]*qg[c][3];
			Tq += SymetricMatrix(tt[0],tt[1],tt[2],tt[3],tt[4],tt[5],tt[6],tt[7],tt[8],tt[9]);
		}
		// candidate positions: both current endpoints, midpoint, and the
		// unique minimizer when the pulled-back 3x3 system is nonsingular
		vec3f cands[4];
		int nc = 0;
		vec3f p1 = vertices[id_v1].p, p2 = vertices[id_v2].p;
		cands[nc++] = p1;
		cands[nc++] = p2;
		cands[nc++] = (p1+p2)/2;
		double det = Tq.det(0, 1, 2, 1, 4, 5, 2, 5, 7);
		if ( det != 0 )
		{
			vec3f po;
			po.x = -1/det*(Tq.det(1, 2, 3, 4, 5, 6, 5, 7 , 8));
			po.y =  1/det*(Tq.det(0, 2, 3, 1, 5, 6, 2, 7 , 8));
			po.z = -1/det*(Tq.det(0, 1, 3, 1, 4, 6, 2, 5 , 8));
			cands[nc++] = po;
		}
		double best = DBL_MAX;
		vec3f bestp(0,0,0);
		for (int k = 0; k < nc; ++k)
		{
			if (!skin_candidate_ok(id_v1, id_v2, W, A, cands[k])) continue;
			double e = vertex_error(Tq, cands[k].x, cands[k].y, cands[k].z);
			if (e < best || (e == best &&
				(cands[k].x < bestp.x ||
				(cands[k].x == bestp.x && (cands[k].y < bestp.y ||
				(cands[k].y == bestp.y && cands[k].z < bestp.z))))))
			{
				best = e; bestp = cands[k];
			}
		}
		if (best == DBL_MAX) return DBL_MAX; // no admissible candidate
		p_result = bestp;
		return best;
	}

	// Book-keeping for one accepted collapse: merge sources, weights
	// and posed quadrics into i0 and record the collapse.
	void skin_accept(int i0, int i1, const vec3f &p, double cost)
	{
		SkinState &S = *skin_state;
		S.cw[i0] = skin_merge_weights(
			S.cw[i0], (double)S.members[i0].size(),
			S.cw[i1], (double)S.members[i1].size());
		std::vector<int> merged;
		std::merge(S.members[i0].begin(), S.members[i0].end(),
		           S.members[i1].begin(), S.members[i1].end(),
		           std::back_inserter(merged));
		S.members[i0].swap(merged);
		S.members[i1].clear(); // i1 is absorbed; its cluster no longer exists
		for (size_t s = 0; s < S.nposes; ++s)
			S.qpose[i0][s] = S.qpose[i0][s] + S.qpose[i1][s];
		SkinCollapse c;
		c.sources.assign(S.members[i0].begin(), S.members[i0].end());
		c.rest_position[0] = p.x;
		c.rest_position[1] = p.y;
		c.rest_position[2] = p.z;
		c.cost = cost;
		S.ctx->accepted.push_back(c);
	}

	//
	// Main simplification function
	//
	// target_count  : target nr. of triangles
	// agressiveness : sharpness to increase the threshold.
	//                 5..8 are good numbers
	//                 more iterations yield higher quality
	//

	void simplify_mesh(int target_count, double agressiveness=7, bool verbose=false, SkinContext* skin=nullptr)
	{
		SkinState skin_state_local;
		if (skin)
		{
			// reject invalid input before touching the public mesh or context
			skin_validate(skin);
			skin->accepted.clear();
			skin->original_to_vertex.clear();
		}
		// init
		loopi(0,triangles.size())
		{
			triangles[i].deleted=0;
		}
		SkinStateGuard skin_guard(&skin_state);
		if (skin)
		{
			skin_init(skin_state_local, skin);
			skin_state = &skin_state_local;
		}

		// main iteration loop
		int deleted_triangles=0;
		std::vector<int> deleted0,deleted1;
		int triangle_count=triangles.size();
		//int iteration = 0;
		//loop(iteration,0,100)
		for (int iteration = 0; iteration < 100; iteration ++)
		{
			if(triangle_count-deleted_triangles<=target_count)break;

			// update mesh once in a while
			if(iteration%5==0)
			{
				update_mesh(iteration);
			}

			// clear dirty flag
			loopi(0,triangles.size()) triangles[i].dirty=0;

			//
			// All triangles with edges below the threshold will be removed
			//
			// The following numbers works well for most models.
			// If it does not, try to adjust the 3 parameters
			//
			double threshold = 0.000000001*pow(double(iteration+3),agressiveness);

			// target number of triangles reached ? Then break
			if ((verbose) && (iteration%5==0)) {
				printf("iteration %d - triangles %d threshold %g\n",iteration,triangle_count-deleted_triangles, threshold);
			}

			// remove vertices & mark deleted triangles
			loopi(0,triangles.size())
			{
				Triangle &t=triangles[i];
				if(t.err[3]>threshold) continue;
				if(t.deleted) continue;
				if(t.dirty) continue;

				loopj(0,3)if(t.err[j]<threshold)
				{

					int i0=t.v[ j     ]; Vertex &v0 = vertices[i0];
					int i1=t.v[(j+1)%3]; Vertex &v1 = vertices[i1];
					// Border check
					if(v0.border != v1.border)  continue;

					// Compute vertex to collapse to
					vec3f p;
					double cerr = calculate_error(i0,i1,p);
					if( skin_state && cerr == DBL_MAX ) continue; // no admissible candidate
					deleted0.resize(v0.tcount); // normals temporarily
					deleted1.resize(v1.tcount); // normals temporarily
					// don't remove if flipped
					if( flipped(p,i0,i1,v0,v1,deleted0) ) continue;

					if( flipped(p,i1,i0,v1,v0,deleted1) ) continue;

					if ( (t.attr & TEXCOORD) == TEXCOORD  )
					{
						update_uvs(i0,v0,p,deleted0);
						update_uvs(i0,v1,p,deleted1);
					}

					// not flipped, so remove edge
					v0.p=p;
					v0.q=v1.q+v0.q;
					if( skin_state ) skin_accept(i0,i1,p,cerr);
					int tstart=refs.size();

					update_triangles(i0,v0,deleted0,deleted_triangles);
					update_triangles(i0,v1,deleted1,deleted_triangles);

					int tcount=refs.size()-tstart;

					if(tcount<=v0.tcount)
					{
						// save ram
						if(tcount)memcpy(&refs[v0.tstart],&refs[tstart],tcount*sizeof(Ref));
					}
					else
						// append
						v0.tstart=tstart;

					v0.tcount=tcount;
					break;
				}
				// done?
				if(triangle_count-deleted_triangles<=target_count)break;
			}
		}
		// clean up mesh
		compact_mesh();
	} //simplify_mesh()

	void simplify_mesh_lossless(bool verbose=false)
	{
		// init
		loopi(0,triangles.size()) triangles[i].deleted=0;

		// main iteration loop
		int deleted_triangles=0;
		std::vector<int> deleted0,deleted1;
		int triangle_count=triangles.size();
		//int iteration = 0;
		//loop(iteration,0,100)
		for (int iteration = 0; iteration < 9999; iteration ++)
		{
			// update mesh constantly
			update_mesh(iteration);
			// clear dirty flag
			loopi(0,triangles.size()) triangles[i].dirty=0;
			//
			// All triangles with edges below the threshold will be removed
			//
			// The following numbers works well for most models.
			// If it does not, try to adjust the 3 parameters
			//
			double threshold = DBL_EPSILON; //1.0E-3 EPS;
			if (verbose) {
				printf("lossless iteration %d\n", iteration);
			}

			// remove vertices & mark deleted triangles
			loopi(0,triangles.size())
			{
				Triangle &t=triangles[i];
				if(t.err[3]>threshold) continue;
				if(t.deleted) continue;
				if(t.dirty) continue;

				loopj(0,3)if(t.err[j]<threshold)
				{
					int i0=t.v[ j     ]; Vertex &v0 = vertices[i0];
					int i1=t.v[(j+1)%3]; Vertex &v1 = vertices[i1];

					// Border check
					if(v0.border != v1.border)  continue;

					// Compute vertex to collapse to
					vec3f p;
					calculate_error(i0,i1,p);

					deleted0.resize(v0.tcount); // normals temporarily
					deleted1.resize(v1.tcount); // normals temporarily

					// don't remove if flipped
					if( flipped(p,i0,i1,v0,v1,deleted0) ) continue;
					if( flipped(p,i1,i0,v1,v0,deleted1) ) continue;

					if ( (t.attr & TEXCOORD) == TEXCOORD )
					{
						update_uvs(i0,v0,p,deleted0);
						update_uvs(i0,v1,p,deleted1);
					}

					// not flipped, so remove edge
					v0.p=p;
					v0.q=v1.q+v0.q;
					int tstart=refs.size();

					update_triangles(i0,v0,deleted0,deleted_triangles);
					update_triangles(i0,v1,deleted1,deleted_triangles);

					int tcount=refs.size()-tstart;

					if(tcount<=v0.tcount)
					{
						// save ram
						if(tcount)memcpy(&refs[v0.tstart],&refs[tstart],tcount*sizeof(Ref));
					}
					else
						// append
						v0.tstart=tstart;

					v0.tcount=tcount;
					break;
				}
			}
			if(deleted_triangles<=0)break;
			deleted_triangles=0;
		} //for each iteration
		// clean up mesh
		compact_mesh();
	} //simplify_mesh_lossless()


	// Check if a triangle flips when this edge is removed

	bool flipped(vec3f p,int i0,int i1,Vertex &v0,Vertex &v1,std::vector<int> &deleted)
	{

		loopk(0,v0.tcount)
		{
			Triangle &t=triangles[refs[v0.tstart+k].tid];
			if(t.deleted)continue;

			int s=refs[v0.tstart+k].tvertex;
			int id1=t.v[(s+1)%3];
			int id2=t.v[(s+2)%3];

			if(id1==i1 || id2==i1) // delete ?
			{

				deleted[k]=1;
				continue;
			}
			vec3f d1 = vertices[id1].p-p; d1.normalize();
			vec3f d2 = vertices[id2].p-p; d2.normalize();
			if(fabs(d1.dot(d2))>0.999) return true;
			vec3f n;
			n.cross(d1,d2);
			n.normalize();
			deleted[k]=0;
			if(n.dot(t.n)<0.2) return true;
		}
		return false;
	}

	// update_uvs

	void update_uvs(int i0,const Vertex &v,const vec3f &p,std::vector<int> &deleted)
	{
		loopk(0,v.tcount)
		{
			Ref &r=refs[v.tstart+k];
			Triangle &t=triangles[r.tid];
			if(t.deleted)continue;
			if(deleted[k])continue;
			vec3f p1=vertices[t.v[0]].p;
			vec3f p2=vertices[t.v[1]].p;
			vec3f p3=vertices[t.v[2]].p;
			t.uvs[r.tvertex] = interpolate(p,p1,p2,p3,t.uvs);
		}
	}

	// Update triangle connections and edge error after a edge is collapsed

	void update_triangles(int i0,Vertex &v,std::vector<int> &deleted,int &deleted_triangles)
	{
		vec3f p;
		loopk(0,v.tcount)
		{
			Ref &r=refs[v.tstart+k];
			Triangle &t=triangles[r.tid];
			if(t.deleted)continue;
			if(deleted[k])
			{
				t.deleted=1;
				deleted_triangles++;
				continue;
			}
			t.v[r.tvertex]=i0;
			t.dirty=1;
			t.err[0]=calculate_error(t.v[0],t.v[1],p);
			t.err[1]=calculate_error(t.v[1],t.v[2],p);
			t.err[2]=calculate_error(t.v[2],t.v[0],p);
			t.err[3]=min(t.err[0],min(t.err[1],t.err[2]));
			refs.push_back(r);
		}
	}

	// compact triangles, compute edge error and build reference list

	void update_mesh(int iteration)
	{
		if(iteration>0) // compact triangles
		{
			int dst=0;
			loopi(0,triangles.size())
			if(!triangles[i].deleted)
			{
				triangles[dst++]=triangles[i];
			}
			triangles.resize(dst);
		}
		//

		// Init Reference ID list
		loopi(0,vertices.size())
		{
			vertices[i].tstart=0;
			vertices[i].tcount=0;
		}
		loopi(0,triangles.size())
		{
			Triangle &t=triangles[i];
			loopj(0,3) vertices[t.v[j]].tcount++;
		}
		int tstart=0;
		loopi(0,vertices.size())
		{
			Vertex &v=vertices[i];
			v.tstart=tstart;
			tstart+=v.tcount;
			v.tcount=0;
		}

		// Write References
		refs.resize(triangles.size()*3);
		loopi(0,triangles.size())
		{
			Triangle &t=triangles[i];
			loopj(0,3)
			{
				Vertex &v=vertices[t.v[j]];
				refs[v.tstart+v.tcount].tid=i;
				refs[v.tstart+v.tcount].tvertex=j;
				v.tcount++;
			}
		}

		// Init Quadrics by Plane & Edge Errors
		//
		// required at the beginning ( iteration == 0 )
		// recomputing during the simplification is not required,
		// but mostly improves the result for closed meshes
		//
		if( iteration == 0 )
		{
			// Identify boundary : vertices[].border=0,1

			std::vector<int> vcount,vids;

			loopi(0,vertices.size())
				vertices[i].border=0;

			loopi(0,vertices.size())
			{
				Vertex &v=vertices[i];
				vcount.clear();
				vids.clear();
				loopj(0,v.tcount)
				{
					int k=refs[v.tstart+j].tid;
					Triangle &t=triangles[k];
					loopk(0,3)
					{
						int ofs=0,id=t.v[k];
						while(ofs<vcount.size())
						{
							if(vids[ofs]==id)break;
							ofs++;
						}
						if(ofs==vcount.size())
						{
							vcount.push_back(1);
							vids.push_back(id);
						}
						else
							vcount[ofs]++;
					}
				}
				loopj(0,vcount.size()) if(vcount[j]==1)
					vertices[vids[j]].border=1;
			}
			//initialize errors
			loopi(0,vertices.size())
				vertices[i].q=SymetricMatrix(0.0);

			loopi(0,triangles.size())
			{
				Triangle &t=triangles[i];
				vec3f n,p[3];
				loopj(0,3) p[j]=vertices[t.v[j]].p;
				n.cross(p[1]-p[0],p[2]-p[0]);
				n.normalize();
				t.n=n;
				loopj(0,3) vertices[t.v[j]].q =
					vertices[t.v[j]].q+SymetricMatrix(n.x,n.y,n.z,-n.dot(p[0]));
			}
			loopi(0,triangles.size())
			{
				// Calc Edge Error
				Triangle &t=triangles[i];vec3f p;
				loopj(0,3) t.err[j]=calculate_error(t.v[j],t.v[(j+1)%3],p);
				t.err[3]=min(t.err[0],min(t.err[1],t.err[2]));
			}
		}
	}

	// Finally compact mesh before exiting

	void compact_mesh()
	{
		int dst=0;
		loopi(0,vertices.size())
		{
			vertices[i].tcount=0;
		}
		loopi(0,triangles.size())
		if(!triangles[i].deleted)
		{
			Triangle &t=triangles[i];
			triangles[dst++]=t;
			loopj(0,3)vertices[t.v[j]].tcount=1;
		}
		triangles.resize(dst);
		dst=0;
		loopi(0,vertices.size())
		if(vertices[i].tcount)
		{
			vertices[i].tstart=dst;
			vertices[dst].p=vertices[i].p;
			dst++;
		}
		loopi(0,triangles.size())
		{
			Triangle &t=triangles[i];
			loopj(0,3)t.v[j]=vertices[t.v[j]].tstart;
		}
		if ( skin_state )
		{
			// map results back: weights per final vertex and, for every
			// original vertex, its final representative (-1 when the
			// whole cluster is unused by surviving faces)
			SkinState &S = *skin_state;
			std::vector<std::vector<Influence> > nw(dst);
			S.ctx->original_to_vertex.assign(S.norig, -1);
			for (size_t i = 0; i < S.norig; ++i)
			{
				int ni = vertices[i].tcount ? vertices[i].tstart : -1;
				if (ni >= 0) nw[ni] = S.cw[i];
				for (size_t k = 0; k < S.members[i].size(); ++k)
					S.ctx->original_to_vertex[(size_t)S.members[i][k]] = ni;
			}
			S.ctx->weights = nw;
		}
		vertices.resize(dst);
	}

	// Error between vertex and Quadric

	double vertex_error(SymetricMatrix q, double x, double y, double z)
	{
 		return   q[0]*x*x + 2*q[1]*x*y + 2*q[2]*x*z + 2*q[3]*x + q[4]*y*y
 		     + 2*q[5]*y*z + 2*q[6]*y + q[7]*z*z + 2*q[8]*z + q[9];
	}

	// Error for one edge

	double calculate_error(int id_v1, int id_v2, vec3f &p_result)
	{
		if ( skin_state )
			return skin_calculate_error(id_v1, id_v2, p_result);
		// compute interpolated vertex

		SymetricMatrix q = vertices[id_v1].q + vertices[id_v2].q;
		bool border = vertices[id_v1].border & vertices[id_v2].border;
		double error=0;
		double det = q.det(0, 1, 2, 1, 4, 5, 2, 5, 7);
		if ( det != 0 && !border )
		{

			// q_delta is invertible
			p_result.x = -1/det*(q.det(1, 2, 3, 4, 5, 6, 5, 7 , 8));	// vx = A41/det(q_delta)
			p_result.y =  1/det*(q.det(0, 2, 3, 1, 5, 6, 2, 7 , 8));	// vy = A42/det(q_delta)
			p_result.z = -1/det*(q.det(0, 1, 3, 1, 4, 6, 2, 5,  8));	// vz = A43/det(q_delta)

			error = vertex_error(q, p_result.x, p_result.y, p_result.z);
		}
		else
		{
			// det = 0 -> try to find best result
			vec3f p1=vertices[id_v1].p;
			vec3f p2=vertices[id_v2].p;
			vec3f p3=(p1+p2)/2;
			double error1 = vertex_error(q, p1.x,p1.y,p1.z);
			double error2 = vertex_error(q, p2.x,p2.y,p2.z);
			double error3 = vertex_error(q, p3.x,p3.y,p3.z);
			error = min(error1, min(error2, error3));
			if (error1 == error) p_result=p1;
			if (error2 == error) p_result=p2;
			if (error3 == error) p_result=p3;
		}
		return error;
	}

	char *trimwhitespace(char *str)
	{
		char *end;

		// Trim leading space
		while(isspace((unsigned char)*str)) str++;

		if(*str == 0)  // All spaces?
		return str;

		// Trim trailing space
		end = str + strlen(str) - 1;
		while(end > str && isspace((unsigned char)*end)) end--;

		// Write new null terminator
		*(end+1) = 0;

		return str;
	}

	//Option : Load OBJ
	void load_obj(const char* filename, bool process_uv=false){
		vertices.clear();
		triangles.clear();
		//printf ( "Loading Objects %s ... \n",filename);
		FILE* fn;
		if(filename==NULL)		return ;
		if((char)filename[0]==0)	return ;
		if ((fn = fopen(filename, "rb")) == NULL)
		{
			printf ( "File %s not found!\n" ,filename );
			return;
		}
		char line[1000];
		memset ( line,0,1000 );
		int vertex_cnt = 0;
		int material = -1;
		std::map<std::string, int> material_map;
		std::vector<vec3f> uvs;
		std::vector<std::vector<int> > uvMap;

		while(fgets( line, 1000, fn ) != NULL)
		{
			Vertex v;
			vec3f uv;

			if (strncmp(line, "mtllib", 6) == 0)
			{
				mtllib = trimwhitespace(&line[7]);
			}
			if (strncmp(line, "usemtl", 6) == 0)
			{
				std::string usemtl = trimwhitespace(&line[7]);
				if (material_map.find(usemtl) == material_map.end())
				{
					material_map[usemtl] = materials.size();
					materials.push_back(usemtl);
				}
				material = material_map[usemtl];
			}

			if ( line[0] == 'v' && line[1] == 't' )
			{
				if ( line[2] == ' ' )
				{
					if(sscanf(line,"vt %lf %lf",
						&uv.x,&uv.y)==2)
					{
						uv.z = 0;
						uvs.push_back(uv);
					} else
					if(sscanf(line,"vt %lf %lf %lf",
						&uv.x,&uv.y,&uv.z)==3)
					{
						uvs.push_back(uv);
					}
				}
			}
			else if ( line[0] == 'v' )
			{
				if ( line[1] == ' ' )
				if(sscanf(line,"v %lf %lf %lf",
					&v.p.x,	&v.p.y,	&v.p.z)==3)
				{
					vertices.push_back(v);
				}
			}
			int integers[9];
			if ( line[0] == 'f' )
			{
				Triangle t;
				bool tri_ok = false;
				bool has_uv = false;

				if(sscanf(line,"f %d %d %d",
					&integers[0],&integers[1],&integers[2])==3)
				{
					tri_ok = true;
				}else
				if(sscanf(line,"f %d// %d// %d//",
					&integers[0],&integers[1],&integers[2])==3)
				{
					tri_ok = true;
				}else
				if(sscanf(line,"f %d//%d %d//%d %d//%d",
					&integers[0],&integers[3],
					&integers[1],&integers[4],
					&integers[2],&integers[5])==6)
				{
					tri_ok = true;
				}else
				if(sscanf(line,"f %d/%d/%d %d/%d/%d %d/%d/%d",
					&integers[0],&integers[6],&integers[3],
					&integers[1],&integers[7],&integers[4],
					&integers[2],&integers[8],&integers[5])==9)
				{
					tri_ok = true;
					has_uv = true;
				}else // Add Support for v/vt only meshes
				if (sscanf(line, "f %d/%d %d/%d %d/%d",
					&integers[0], &integers[6],
					&integers[1], &integers[7],
					&integers[2], &integers[8]) == 6)
				{
					tri_ok = true;
					has_uv = true;
				}
				else
				{
					printf("unrecognized sequence\n");
					printf("%s\n",line);
					exit(1);
				}
				if ( tri_ok )
				{
					t.v[0] = integers[0]-1-vertex_cnt;
					t.v[1] = integers[1]-1-vertex_cnt;
					t.v[2] = integers[2]-1-vertex_cnt;
					t.attr = 0;

					if ( process_uv && has_uv )
					{
						std::vector<int> indices;
						indices.push_back(integers[6]-1-vertex_cnt);
						indices.push_back(integers[7]-1-vertex_cnt);
						indices.push_back(integers[8]-1-vertex_cnt);
						uvMap.push_back(indices);
						t.attr |= TEXCOORD;
					}

					t.material = material;
					//geo.triangles.push_back ( tri );
					triangles.push_back(t);
					//state_before = state;
					//state ='f';
				}
			}
		}
		if ( process_uv && uvs.size() )
		{
			loopi(0,triangles.size())
			{
				loopj(0,3)
				triangles[i].uvs[j] = uvs[uvMap[i][j]];
			}
		}

		fclose(fn);

		//printf("load_obj: vertices = %lu, triangles = %lu, uvs = %lu\n", vertices.size(), triangles.size(), uvs.size() );
	} // load_obj()

	// Optional : Store as OBJ

	void write_obj(const char* filename)
	{
		FILE *file=fopen(filename, "w");
		int cur_material = -1;
		bool has_uv = (triangles.size() && (triangles[0].attr & TEXCOORD) == TEXCOORD);

		if (!file)
		{
			printf("write_obj: can't write data file \"%s\".\n", filename);
			exit(0);
		}
		if (!mtllib.empty())
		{
			fprintf(file, "mtllib %s\n", mtllib.c_str());
		}
		loopi(0,vertices.size())
		{
			//fprintf(file, "v %lf %lf %lf\n", vertices[i].p.x,vertices[i].p.y,vertices[i].p.z);
			fprintf(file, "v %g %g %g\n", vertices[i].p.x,vertices[i].p.y,vertices[i].p.z); //more compact: remove trailing zeros
		}
		if (has_uv)
		{
			loopi(0,triangles.size()) if(!triangles[i].deleted)
			{
				fprintf(file, "vt %g %g\n", triangles[i].uvs[0].x, triangles[i].uvs[0].y);
				fprintf(file, "vt %g %g\n", triangles[i].uvs[1].x, triangles[i].uvs[1].y);
				fprintf(file, "vt %g %g\n", triangles[i].uvs[2].x, triangles[i].uvs[2].y);
			}
		}
		int uv = 1;
		loopi(0,triangles.size()) if(!triangles[i].deleted)
		{
			if (triangles[i].material != cur_material)
			{
				cur_material = triangles[i].material;
				fprintf(file, "usemtl %s\n", materials[triangles[i].material].c_str());
			}
			if (has_uv)
			{
				fprintf(file, "f %d/%d %d/%d %d/%d\n", triangles[i].v[0]+1, uv, triangles[i].v[1]+1, uv+1, triangles[i].v[2]+1, uv+2);
				uv += 3;
			}
			else
			{
				fprintf(file, "f %d %d %d\n", triangles[i].v[0]+1, triangles[i].v[1]+1, triangles[i].v[2]+1);
			}
			//fprintf(file, "f %d// %d// %d//\n", triangles[i].v[0]+1, triangles[i].v[1]+1, triangles[i].v[2]+1); //more compact: remove trailing zeros
		}
		fclose(file);
	}

	#ifdef _MSC_VER
	#pragma pack(2)
	struct mz3hdr {
		uint16_t SIGNATURE, ATTR;
		uint32_t NFACE, NVERT, NSKIP;
	};
	#pragma pack()	
	#else
	struct __attribute__((__packed__)) mz3hdr {
		uint16_t SIGNATURE, ATTR;
		uint32_t NFACE, NVERT, NSKIP;
	};
	#endif

	void load_mz3(const char* filename) {
		vertices.clear();
		triangles.clear();
		int material = -1;
		std::map<std::string, int> material_map;
		std::vector<vec3f> uvs;
		std::vector<std::vector<int> > uvMap;
		FILE *fp = fopen(filename,"rb");
		struct mz3hdr h;
		size_t bytes_read = fread(&h, sizeof(struct mz3hdr), 1, fp);
		if (bytes_read <= 0) {
			printf("Unable to read %s\n", filename);
			exit(EXIT_FAILURE);
		}
		uint16_t sig = 23117;
		if (sig != h.SIGNATURE) {
			fclose(fp);
			printf("Unable to read mz3 (unable to read gz compressed) %s\n", filename);
			exit(EXIT_FAILURE);
		}
		triangles.resize(h.NFACE);
		vertices.resize(h.NVERT);
		fseek(fp, (int)(sizeof(struct mz3hdr) + h.NSKIP), SEEK_SET);
		uint32_t tribytes = h.NFACE * 3 * sizeof(uint32_t);
		uint32_t *tris = (uint32_t *) malloc(tribytes);
		bytes_read = fread(tris, tribytes, 1, fp);
		if (bytes_read <= 0) {
			printf("Unable to read triangles %s\n", filename);
			exit(EXIT_FAILURE);
		}
		uint32_t vertbytes32 = h.NVERT * 3 * sizeof(float);
		float * verts32 = (float *) malloc(vertbytes32);
		bytes_read = fread(verts32, vertbytes32, 1, fp);
		if (bytes_read <= 0) {
			printf("Unable to read vertices %s\n", filename);
			exit(EXIT_FAILURE);
		}
		int j = 0;
		for (int i = 0; i < h.NVERT; i++) {
			vertices[i].p.x = verts32[j++];
			vertices[i].p.y = verts32[j++];
			vertices[i].p.z = verts32[j++];
		}
		j = 0;
		for (int i = 0; i < h.NFACE; i++) {
			triangles[i].v[0] = tris[j++];
			triangles[i].v[1] = tris[j++];
			triangles[i].v[2] = tris[j++];
			triangles[i].attr = 0;
			triangles[i].material = material;
		}
		free(tris);
		free(verts32);
		fclose(fp);
	}
	
	void write_mz3(const char* filename) {
		// https://github.com/neurolabusc/surf-ice/tree/master/mz3
		bool has_uv = (triangles.size() && (triangles[0].attr & TEXCOORD) == TEXCOORD);
		if (has_uv) {
			printf("write_mz3 can not store UVs (use .obj format).\n");
		}
		struct mz3hdr h;
		h.SIGNATURE = 0x5A4D;
		h.ATTR = 3;//isFACE +1 isVERT +2
		h.NVERT = vertices.size();
		h.NSKIP = 0;
		h.NFACE = 0;
		for (int i = 0; i < triangles.size(); i++) {
			if(!triangles[i].deleted)
				h.NFACE++;
		}
		if ((h.NFACE < 1) || (h.NVERT < 3)) {
			printf("write_mz3: no surviving triangles.\n");
			exit(1);
		}
		FILE *fp;
		fp = fopen(filename, "wb");
		if (fp == NULL) {
			printf("write_mz3: can't write data file \"%s\".\n", filename);
			exit(1);
		}
		fwrite(&h, sizeof(struct mz3hdr), 1, fp);
		uint32_t tribytes = h.NFACE * 3 * sizeof(uint32_t);
		uint32_t *tris = (uint32_t *) malloc(tribytes);
		int j = 0;
		for (int i = 0; i < triangles.size(); i++) {
			if(triangles[i].deleted)
				continue;
			tris[j++] = triangles[i].v[0];
			tris[j++] = triangles[i].v[1];
			tris[j++] = triangles[i].v[2];
		}
		fwrite(tris, tribytes, 1, fp);
		free(tris);
		uint32_t vertbytes32 = h.NVERT * 3 * sizeof(float);
		float * verts32 = (float *) malloc(vertbytes32);
		j = 0;
		for (int i = 0; i < h.NVERT; i++) {
			verts32[j++] = vertices[i].p.x;
			verts32[j++] = vertices[i].p.y;
			verts32[j++] = vertices[i].p.z;
		}
		fwrite(verts32, vertbytes32, 1, fp);
		free(verts32);
		fclose(fp);
	}
};

///////////////////////////////////////////
