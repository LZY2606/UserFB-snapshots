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
#include <array>
#include <stdexcept>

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

// Skinned rest-space LOD support (types + inline helpers only; no mesh here).
#include "SimplifySkin.h"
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
	// Compaction variant that also reports the pre-compaction -> final vertex map.
	void compact_mesh(std::vector<int>* vertex_map);

	// Skinned rest-space LOD helpers (see SimplifySkin.h for the public types).

	void skin_validate( const SkinContext* ctx, const std::vector<Vertex>& verts,
	                    const std::vector<Triangle>& tris )
	{
		using namespace skin_detail;
		if(!ctx) throw std::invalid_argument("skin context is null");
		int np=(int)ctx->poses.size();
		if(np<1||np>8) throw std::invalid_argument("poses must have 1..8 entries");
		if(ctx->poses[0].empty()) throw std::invalid_argument("pose must have at least one bone");
		int nb=(int)ctx->poses[0].size();
		if(nb<1||nb>64) throw std::invalid_argument("bone count must be 1..64");
		if(!(ctx->max_displacement>=0.0)||!std::isfinite(ctx->max_displacement))
			throw std::invalid_argument("max_displacement must be finite and non negative");
		if(ctx->weights.size()!=verts.size())
			throw std::invalid_argument("weights count must equal vertex count");

		for(int s=0;s<np;++s)
		{
			const std::vector<std::array<double,12> >& pose=ctx->poses[s];
			if((int)pose.size()!=nb) throw std::invalid_argument("pose bone count mismatch");
			for(int b=0;b<nb;++b)
			{
				const std::array<double,12>& m=pose[b];
				for(int k=0;k<12;++k)
					if(!std::isfinite(m[k])) throw std::invalid_argument("pose matrix not finite");
				double maxcol=0.0;
				for(int col=0;col<3;++col)
				{
					double len=m[col]*m[col]+m[4+col]*m[4+col]+m[8+col]*m[8+col];
					maxcol=std::max(maxcol,len);
				}
				double det=det3(m[0],m[1],m[2],m[4],m[5],m[6],m[8],m[9],m[10]);
				if(!std::isfinite(det)||maxcol<=0.0||std::fabs(det)<=1e-12*maxcol*std::sqrt(maxcol))
					throw std::invalid_argument("pose matrix not invertible");
			}
		}

		for(size_t i=0;i<verts.size();++i)
			if(!std::isfinite(verts[i].p.x)||!std::isfinite(verts[i].p.y)||!std::isfinite(verts[i].p.z))
				throw std::invalid_argument("vertex position not finite");
		for(size_t i=0;i<tris.size();++i)
			for(int k=0;k<3;++k)
				if(tris[i].v[k]<0||(size_t)tris[i].v[k]>=verts.size())
					throw std::invalid_argument("triangle index out of range");

		for(size_t i=0;i<ctx->weights.size();++i)
		{
			const std::vector<Influence>& w=ctx->weights[i];
			double sum=0.0;
			for(size_t j=0;j<w.size();++j)
			{
				if(w[j].bone<0||w[j].bone>=nb) throw std::invalid_argument("bone index out of range");
				if(!std::isfinite(w[j].weight)||w[j].weight<0.0)
					throw std::invalid_argument("weight not finite and non negative");
				sum+=w[j].weight;
			}
			if(std::fabs(sum-1.0)>1e-10) throw std::invalid_argument("weights must sum to 1");
		}

		// Input faces must be positively oriented (non degenerate).
		for(size_t i=0;i<tris.size();++i)
		{
			const Triangle& t=tris[i];
			const vec3f& a=verts[t.v[0]].p;
			const vec3f& b=verts[t.v[1]].p;
			const vec3f& c=verts[t.v[2]].p;
			double ux=b.x-a.x, uy=b.y-a.y, uz=b.z-a.z;
			double vx=c.x-a.x, vy=c.y-a.y, vz=c.z-a.z;
			double nx=uy*vz-uz*vy, ny=uz*vx-ux*vz, nz=ux*vy-uy*vx;
			double len2=nx*nx+ny*ny+nz*nz;
			if(!std::isfinite(len2)||len2<=0.0)
				throw std::invalid_argument("input face is degenerate");

			// Every pose must also keep a non degenerate (positive-area) face.
			for(int s=0;s<np;++s)
			{
				std::array<double,12> ma=combine_affine(ctx->poses[(size_t)s],ctx->weights[(size_t)t.v[0]]);
				std::array<double,12> mb=combine_affine(ctx->poses[(size_t)s],ctx->weights[(size_t)t.v[1]]);
				std::array<double,12> mc=combine_affine(ctx->poses[(size_t)s],ctx->weights[(size_t)t.v[2]]);
				double pa[3],pb[3],pc[3];
				apply_affine(ma,a.x,a.y,a.z,pa);
				apply_affine(mb,b.x,b.y,b.z,pb);
				apply_affine(mc,c.x,c.y,c.z,pc);
				double pux=pb[0]-pa[0], puy=pb[1]-pa[1], puz=pb[2]-pa[2];
				double pvx=pc[0]-pa[0], pvy=pc[1]-pa[1], pvz=pc[2]-pa[2];
				double pnx=puy*pvz-puz*pvy, pny=puz*pvx-pux*pvz, pnz=pux*pvy-puy*pvx;
				double plen2=pnx*pnx+pny*pny+pnz*pnz;
				if(!std::isfinite(plen2)||plen2<=0.0)
					throw std::invalid_argument("input face is degenerate in a pose");
			}
		}
	}

	void skin_apply_rest( SkinContext* ctx, const std::vector<Vertex>& verts,
	                      const std::vector<Triangle>& tris, skin_detail::SkinState& st );
	bool skin_plan_edge( const std::vector<Vertex>& verts,
	                     skin_detail::SkinState& st, int i0, int i1,
	                     double& out_cost, double out_pos[3] );
	void skin_accept_edge( SkinContext* ctx, skin_detail::SkinState& st, int i0, int i1,
	                       const double pos[3], double cost );
	void skin_finalize( SkinContext* ctx, skin_detail::SkinState& st,
	                    const std::vector<int>& vmap );

	//
	// Main simplification function
	//
	// target_count  : target nr. of triangles
	// agressiveness : sharpness to increase the threshold.
	//                 5..8 are good numbers
	//                 more iterations yield higher quality
	//

	void simplify_mesh(int target_count, double agressiveness=7, bool verbose=false, SkinContext* skin=0)
	{
		skin_detail::SkinState skin_state;
		if(skin) skin_apply_rest(skin,vertices,triangles,skin_state);

		// init
		loopi(0,triangles.size())
		{
			triangles[i].deleted=0;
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
			bool use_skin = (skin != 0);
			loopi(0,triangles.size())
			{
				Triangle &t=triangles[i];
				// In skinned mode the true pulled-back cost drives the threshold
				// schedule, so every surviving edge is examined; the static rest
				// error is only a pre-filter in static mode.
				if(!use_skin && t.err[3]>threshold) continue;
				if(t.deleted) continue;
				if(t.dirty) continue;

				loopj(0,3)if(use_skin || t.err[j]<threshold)
				{

					int i0=t.v[ j     ]; Vertex &v0 = vertices[i0];
					int i1=t.v[(j+1)%3]; Vertex &v1 = vertices[i1];
					// Border check
					if(v0.border != v1.border)  continue;

					// Compute vertex to collapse to
					vec3f p;
					double skin_cost=0.0;
					double skin_pos[3]={0,0,0};
					if(use_skin)
					{
						// Reject this edge unless a legal candidate position exists.
						if(!skin_plan_edge(vertices,skin_state,i0,i1,skin_cost,skin_pos)) continue;
						// The true cost still takes part in the original threshold schedule.
						if(!(skin_cost <= threshold)) continue;
						p=vec3f(skin_pos[0],skin_pos[1],skin_pos[2]);
					}
					else
					{
						calculate_error(i0,i1,p);
					}

					deleted0.resize(v0.tcount); // normals temporarily
					deleted1.resize(v1.tcount); // normals temporarily
					// don't remove if flipped (the original rest-mesh guard still applies)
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

					if(use_skin)
					{
						skin_accept_edge(skin,skin_state,i0,i1,skin_pos,skin_cost);
					}
					break;
				}
				// done?
				if(triangle_count-deleted_triangles<=target_count)break;
			}
		}
		// clean up mesh
		std::vector<int> skin_vmap;
		if(skin) compact_mesh(&skin_vmap);
		else compact_mesh();
		if(skin) skin_finalize(skin,skin_state,skin_vmap);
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
		compact_mesh(static_cast<std::vector<int>*>(0));
	}

	// Compacts the mesh.  When `vertex_map` is non null it receives, for every
	// pre-compaction vertex index, the surviving vertex index (or -1).
	void compact_mesh(std::vector<int>* vertex_map)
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
		if(vertex_map)
		{
			vertex_map->assign(vertices.size(),-1);
			loopi(0,vertices.size())
			if(vertices[i].tcount) (*vertex_map)[i]=vertices[i].tstart;
		}
		loopi(0,triangles.size())
		{
			Triangle &t=triangles[i];
			loopj(0,3)t.v[j]=vertices[t.v[j]].tstart;
		}
		vertices.resize(dst);
	}

	// Forward declaration for the overload used above.
	void compact_mesh(std::vector<int>* vertex_map);

	// ---------------------------------------------------------------------
	// Skinned rest-space LOD implementation
	// ---------------------------------------------------------------------

	// Ascending union of two ascending source lists.
	static void skin_merge_sources(const std::vector<size_t>& a, const std::vector<size_t>& b,
	                               std::vector<size_t>& dst)
	{
		dst.clear();
		dst.reserve(a.size()+b.size());
		size_t i=0,j=0;
		while(i<a.size()&&j<b.size())
		{
			if(a[i]<b[j]) dst.push_back(a[i++]);
			else if(b[j]<a[i]) dst.push_back(b[j++]);
			else { dst.push_back(a[i]); ++i; ++j; }
		}
		while(i<a.size()) dst.push_back(a[i++]);
		while(j<b.size()) dst.push_back(b[j++]);
	}

	void skin_apply_rest( SkinContext* ctx, const std::vector<Vertex>& verts,
	                      const std::vector<Triangle>& tris, skin_detail::SkinState& st )
	{
		using namespace skin_detail;
		skin_validate(ctx, verts, tris);
		st = SkinState();
		st.np = (int)ctx->poses.size();
		st.nb = (int)ctx->poses[0].size();
		st.input_vertex_count = verts.size();
		st.max_disp = ctx->max_displacement;
		st.poses = ctx->poses;
		st.orig_weights = ctx->weights;
		st.cur_weights = ctx->weights;
		st.sources.assign(verts.size(), std::vector<size_t>());
		for (size_t i = 0; i < verts.size(); ++i) st.sources[i].push_back(i);
		ctx->accepted.clear();

		// Original skinned position of every original vertex, per pose.
		std::vector<std::array<double,3> >& sk = st.orig_skinned;
		sk.assign(verts.size() * (size_t)st.np, std::array<double,3>());
		for (size_t i = 0; i < verts.size(); ++i)
			for (int s = 0; s < st.np; ++s)
			{
				std::array<double,12> a = combine_affine(st.poses[(size_t)s], st.orig_weights[i]);
				double out[3];
				apply_affine(a, verts[i].p.x, verts[i].p.y, verts[i].p.z, out);
				std::array<double,3> v = {{ out[0], out[1], out[2] }};
				sk[i * (size_t)st.np + (size_t)s] = v;
			}

		// For every original vertex and every pose, accumulate the plane
		// quadrics of the original skinned faces incident to it.  These original
		// terms are the only thing later summed per source cluster; faces are
		// never rebuilt to reconstruct them.
		st.orig_quad.assign(verts.size(), std::vector<Mat4>((size_t)st.np, zero4()));
		for (size_t ti = 0; ti < tris.size(); ++ti)
		{
			const Triangle& t = tris[ti];
			int ids[3] = { t.v[0], t.v[1], t.v[2] };
			for (int s = 0; s < st.np; ++s)
			{
				std::array<double,3> pa = sk[(size_t)ids[0] * st.np + s];
				std::array<double,3> pb = sk[(size_t)ids[1] * st.np + s];
				std::array<double,3> pc = sk[(size_t)ids[2] * st.np + s];
				double ux = pb[0]-pa[0], uy = pb[1]-pa[1], uz = pb[2]-pa[2];
				double vx = pc[0]-pa[0], vy = pc[1]-pa[1], vz = pc[2]-pa[2];
				double nx = uy*vz - uz*vy;
				double ny = uz*vx - ux*vz;
				double nz = ux*vy - uy*vx;
				double len = std::sqrt(nx*nx + ny*ny + nz*nz);
				if (len <= 0.0 || !std::isfinite(len)) continue;
				nx /= len; ny /= len; nz /= len;
				double d = -(nx*pa[0] + ny*pa[1] + nz*pa[2]);
				Mat4 q = plane_quadric(nx, ny, nz, d);
				for (int k = 0; k < 3; ++k) add_to(st.orig_quad[(size_t)ids[k]][(size_t)s], q);
			}
		}
		st.q = st.orig_quad;
		st.cur_affine.assign(verts.size(), std::vector<std::array<double,12> >((size_t)st.np));
		for (size_t i = 0; i < verts.size(); ++i)
			for (int s = 0; s < st.np; ++s)
				st.cur_affine[i][(size_t)s] = combine_affine(st.poses[(size_t)s], st.cur_weights[i]);
		st.pending = false;
	}

	// Candidate check for the affected surviving triangles, using only the local
	// face stars of the two endpoints.  Faces containing both endpoints are
	// removed by the collapse and are skipped.  For every other touched face, in
	// every pose, the un-normalized normals before and after must have a positive
	// dot product and the after normal must be non degenerate.
	static bool skin_star_legal(int vid, int i0, int i1, const double p[3],
	                            const skin_detail::SkinState& st,
	                            const std::vector<std::array<double,12> >& maff)
	{
		using namespace skin_detail;
		const Vertex& v = vertices[(size_t)vid];
		for (int k = 0; k < v.tcount; ++k)
		{
			const Ref& r = refs[(size_t)v.tstart + k];
			const Triangle& t = triangles[(size_t)r.tid];
			if (t.deleted) continue;
			int has0=0, has1=0;
			for (int j=0;j<3;++j)
			{
				if (t.v[j]==i0) has0=1;
				if (t.v[j]==i1) has1=1;
			}
			if (has0 && has1) continue; // removed by this collapse

			int ids[3] = { t.v[0], t.v[1], t.v[2] };
			for (int s = 0; s < st.np; ++s)
			{
				double before[3][3], after[3][3];
				for (int j=0;j<3;++j)
				{
					int id=ids[j];
					double qx=vertices[(size_t)id].p.x, qy=vertices[(size_t)id].p.y, qz=vertices[(size_t)id].p.z;
					apply_affine(st.cur_affine[(size_t)id][(size_t)s], qx, qy, qz, before[j]);
					if (id==i0 || id==i1)
						apply_affine(maff[(size_t)s], p[0], p[1], p[2], after[j]);
					else
						apply_affine(st.cur_affine[(size_t)id][(size_t)s], qx, qy, qz, after[j]);
				}
				double n0[3], n1[3];
				n0[0]=(before[1][1]-before[0][1])*(before[2][2]-before[0][2])
				      -(before[1][2]-before[0][2])*(before[2][1]-before[0][1]);
				n0[1]=(before[1][2]-before[0][2])*(before[2][0]-before[0][0])
				      -(before[1][0]-before[0][0])*(before[2][2]-before[0][2]);
				n0[2]=(before[1][0]-before[0][0])*(before[2][1]-before[0][1])
				      -(before[1][1]-before[0][1])*(before[2][0]-before[0][0]);
				n1[0]=(after[1][1]-after[0][1])*(after[2][2]-after[0][2])
				      -(after[1][2]-after[0][2])*(after[2][1]-after[0][1]);
				n1[1]=(after[1][2]-after[0][2])*(after[2][0]-after[0][0])
				      -(after[1][0]-after[0][0])*(after[2][2]-after[0][2]);
				n1[2]=(after[1][0]-after[0][0])*(after[2][1]-after[0][1])
				      -(after[1][1]-after[0][1])*(after[2][0]-after[0][0]);
				double len2 = n1[0]*n1[0]+n1[1]*n1[1]+n1[2]*n1[2];
				if (!std::isfinite(len2) || len2 <= 0.0) return false;
				double dot = n0[0]*n1[0]+n0[1]*n1[1]+n0[2]*n1[2];
				if (!std::isfinite(dot) || dot <= 0.0) return false;
			}
		}
		return true;
	}

	// Plan one edge collapse under skinning.  Returns false when no legal
	// candidate exists; otherwise fills the cost and chosen rest position and
	// stashes the merged binding for skin_accept_edge().
	bool skin_plan_edge( const std::vector<Vertex>& verts,
	                     skin_detail::SkinState& st, int i0, int i1,
	                     double& out_cost, double out_pos[3] )
	{
		using namespace skin_detail;
		st.pending = false;
		out_cost = 0.0;
		out_pos[0] = out_pos[1] = out_pos[2] = 0.0;
		if (st.np <= 0) return false;

		std::vector<size_t> msrc;
		skin_merge_sources(st.sources[(size_t)i0], st.sources[(size_t)i1], msrc);
		if (msrc.empty()) return false;

		// Mass-averaged weights of the merged original members.
		std::vector<std::vector<Influence> > per(msrc.size());
		for (size_t m = 0; m < msrc.size(); ++m) per[m] = st.orig_weights[msrc[m]];
		std::vector<Influence> mw = merge_weights(per);

		// Per pose: merged skinned affine map, then the sum of the original
		// plane quadrics of the members pulled back into rest space.
		std::vector<std::array<double,12> > maff((size_t)st.np);
		Mat4 total = zero4();
		for (int s = 0; s < st.np; ++s)
		{
			maff[(size_t)s] = combine_affine(st.poses[(size_t)s], mw);
			Mat4 qsum = zero4();
			for (size_t m = 0; m < msrc.size(); ++m)
				add_to(qsum, st.orig_quad[msrc[m]][(size_t)s]);
			add_to(total, pullback(affine4(maff[(size_t)s]), qsum));
		}

		// Candidates: both endpoints, midpoint, and the unique minimizer when
		// the 3x3 system is non singular (a singular system is not inverted).
		double cand[4][3];
		int ncand = 0;
		cand[ncand][0]=verts[(size_t)i0].p.x; cand[ncand][1]=verts[(size_t)i0].p.y; cand[ncand][2]=verts[(size_t)i0].p.z; ++ncand;
		cand[ncand][0]=verts[(size_t)i1].p.x; cand[ncand][1]=verts[(size_t)i1].p.y; cand[ncand][2]=verts[(size_t)i1].p.z; ++ncand;
		cand[ncand][0]=0.5*(verts[(size_t)i0].p.x+verts[(size_t)i1].p.x);
		cand[ncand][1]=0.5*(verts[(size_t)i0].p.y+verts[(size_t)i1].p.y);
		cand[ncand][2]=0.5*(verts[(size_t)i0].p.z+verts[(size_t)i1].p.z); ++ncand;
		double mint[3];
		if (minimizer(total, mint))
		{
			cand[ncand][0]=mint[0]; cand[ncand][1]=mint[1]; cand[ncand][2]=mint[2]; ++ncand;
		}

		bool have = false;
		double best_cost = 0.0, best[3] = {0,0,0};
		for (int c = 0; c < ncand; ++c)
		{
			double p[3] = { cand[c][0], cand[c][1], cand[c][2] };

			// Cumulative displacement: every original member, every pose, measured
			// against that member's original skinned position.
			bool ok = true;
			for (size_t m = 0; m < msrc.size() && ok; ++m)
				for (int s = 0; s < st.np && ok; ++s)
				{
					double tmp[3];
					apply_affine(maff[(size_t)s], p[0], p[1], p[2], tmp);
					double dx = tmp[0]-st.orig_skinned[msrc[m]*(size_t)st.np+(size_t)s][0];
					double dy = tmp[1]-st.orig_skinned[msrc[m]*(size_t)st.np+(size_t)s][1];
					double dz = tmp[2]-st.orig_skinned[msrc[m]*(size_t)st.np+(size_t)s][2];
					double dist = std::sqrt(dx*dx+dy*dy+dz*dz);
					if (!std::isfinite(dist)) { ok=false; break; }
					if (dist > st.max_disp + 1e-9 + 1e-9*dist) ok = false;
				}
			if (!ok) continue;

			if (!skin_star_legal(i0,i0,i1,p,st,maff)) continue;
			if (!skin_star_legal(i1,i0,i1,p,st,maff)) continue;

			double cost = eval(total, p[0], p[1], p[2]);
			if (!std::isfinite(cost)) continue;
			if (!have || cost < best_cost ||
			    (cost == best_cost && lex_less(p[0],p[1],p[2], best[0],best[1],best[2])))
			{
				have = true; best_cost = cost;
				best[0]=p[0]; best[1]=p[1]; best[2]=p[2];
			}
		}
		if (!have) return false;

		st.pending = true;
		st.pending_weights = mw;
		st.pending_affine = maff;
		st.pending_sources = msrc;
		out_cost = best_cost;
		out_pos[0]=best[0]; out_pos[1]=best[1]; out_pos[2]=best[2];
		return true;
	}

	void skin_accept_edge( SkinContext* ctx, skin_detail::SkinState& st, int i0, int i1,
	                       const double pos[3], double cost )
	{
		using namespace skin_detail;
		if (!st.pending) return;
		SkinCollapse rec(st.pending_sources,
			std::array<double,3>{{pos[0],pos[1],pos[2]}}, cost);
		ctx->accepted.push_back(rec);

		st.cur_weights[(size_t)i0] = st.pending_weights;
		st.sources[(size_t)i0] = st.pending_sources;
		for (int s = 0; s < st.np; ++s)
		{
			add_to(st.q[(size_t)i0][(size_t)s], st.q[(size_t)i1][(size_t)s]);
			st.cur_affine[(size_t)i0][(size_t)s] = st.pending_affine[(size_t)s];
		}
		st.pending = false;
	}

	void skin_finalize( SkinContext* ctx, skin_detail::SkinState& st,
	                    const std::vector<int>& vmap )
	{
		int nfinal = 0;
		for (size_t i = 0; i < vmap.size(); ++i) if (vmap[i] >= 0) nfinal = std::max(nfinal, vmap[i]+1);

		ctx->weights.assign((size_t)nfinal, std::vector<Influence>());
		for (size_t i = 0; i < vmap.size() && i < st.cur_weights.size(); ++i)
			if (vmap[i] >= 0) ctx->weights[(size_t)vmap[i]] = st.cur_weights[i];

		ctx->original_to_vertex.assign(st.input_vertex_count, -1);
		for (size_t i = 0; i < vmap.size() && i < st.sources.size(); ++i)
			if (vmap[i] >= 0)
				for (size_t k = 0; k < st.sources[i].size(); ++k)
				{
					size_t o = st.sources[i][k];
					if (o < ctx->original_to_vertex.size())
						ctx->original_to_vertex[o] = vmap[i];
				}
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
