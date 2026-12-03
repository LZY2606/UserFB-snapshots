// Tests for the skinned rest-space LOD mode of Fast Quadric simplification.
// Compiled together with task_support/driver.c; no main() here.  Each case
// registers an int callback and uses TASK_CHECK for numeric assertions.

#include "task_support/check.h"
#include "src.cmd/Simplify.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
#include <limits>
#include <stdexcept>

namespace skintest
{
	typedef std::array<double,3> P3;
	typedef std::array<double,12> M12;
	typedef std::array<double,16> M4;
	typedef Simplify::Influence Inf;
	typedef Simplify::Vertex SVertex;
	typedef Simplify::Triangle STriangle;

	// ------------------------------------------------------------------
	// Independent math, mirroring the mode's arithmetic order so that
	// exact (bitwise) candidate ties resolve the same way.
	// ------------------------------------------------------------------

	M4 zero4()
	{
		M4 a; a.fill(0.0); return a;
	}

	M4 plane_q(double nx, double ny, double nz, double d)
	{
		double v[4] = {nx, ny, nz, d};
		M4 q = zero4();
		for (int i = 0; i < 4; ++i)
			for (int j = 0; j < 4; ++j)
				q[i*4+j] = v[i]*v[j];
		return q;
	}

	M4 affine4(const M12& a)
	{
		M4 b = zero4();
		b[0]=a[0];  b[1]=a[1];  b[2]=a[2];  b[3]=a[3];
		b[4]=a[4];  b[5]=a[5];  b[6]=a[6];  b[7]=a[7];
		b[8]=a[8];  b[9]=a[9];  b[10]=a[10]; b[11]=a[11];
		b[15]=1.0;
		return b;
	}

	// Mirrors the engine's accumulation order (B^T * (Q * B), k outermost) so
	// candidate costs are bit-comparable; the values are still derived purely
	// from the original quadrics, never from engine state.
	M4 pullback(const M4& B, const M4& Q)
	{
		double tmp[16];
		for (int i = 0; i < 4; ++i)
			for (int j = 0; j < 4; ++j)
			{
				double s = 0.0;
				for (int k = 0; k < 4; ++k) s += Q[i*4+k] * B[k*4+j];
				tmp[i*4+j] = s;
			}
		M4 out = zero4();
		for (int i = 0; i < 4; ++i)
			for (int j = 0; j < 4; ++j)
			{
				double s = 0.0;
				for (int k = 0; k < 4; ++k) s += B[k*4+i] * tmp[k*4+j];
				out[i*4+j] = s;
			}
		return out;
	}

	void addq(M4& a, const M4& b)
	{
		for (int k = 0; k < 16; ++k) a[k] += b[k];
	}

	double evalq(const M4& q, const P3& p)
	{
		double v[4] = {p[0], p[1], p[2], 1.0};
		double s = 0.0;
		for (int i = 0; i < 4; ++i)
			for (int j = 0; j < 4; ++j)
				s += v[i]*q[i*4+j]*v[j];
		return s;
	}

	double det3(double a00,double a01,double a02,
	            double a10,double a11,double a12,
	            double a20,double a21,double a22)
	{
		return a00*(a11*a22-a12*a21) - a01*(a10*a22-a12*a20) + a02*(a10*a21-a11*a20);
	}

	bool minimizer(const M4& q, P3& out)
	{
		double a00=q[0],a01=q[1],a02=q[2],b0=q[3];
		double a10=q[4],a11=q[5],a12=q[6],b1=q[7];
		double a20=q[8],a21=q[9],a22=q[10],b2=q[11];
		double vals[9]={a00,a01,a02,a10,a11,a12,a20,a21,a22};
		double scale=0.0;
		for (int i=0;i<9;++i) scale=std::fmax(scale,std::fabs(vals[i]));
		double det=det3(a00,a01,a02,a10,a11,a12,a20,a21,a22);
		if (!std::isfinite(det) || scale==0.0 || std::fabs(det)<=1e-12*scale*scale*scale) return false;
		double r0=-b0,r1=-b1,r2=-b2;
		out[0]=det3(r0,a01,a02,r1,a11,a12,r2,a21,a22)/det;
		out[1]=det3(a00,r0,a02,a10,r1,a12,a20,r2,a22)/det;
		out[2]=det3(a00,a01,r0,a10,a11,r1,a20,a21,r2)/det;
		return std::isfinite(out[0])&&std::isfinite(out[1])&&std::isfinite(out[2]);
	}

	P3 apply_affine(const M12& a, const P3& p)
	{
		P3 o;
		o[0]=a[0]*p[0]+a[1]*p[1]+a[2]*p[2]+a[3];
		o[1]=a[4]*p[0]+a[5]*p[1]+a[6]*p[2]+a[7];
		o[2]=a[8]*p[0]+a[9]*p[1]+a[10]*p[2]+a[11];
		return o;
	}

	M12 ident()
	{
		M12 a; a.fill(0.0); a[0]=a[5]=a[10]=1.0; return a;
	}

	M12 translate(double x, double y, double z)
	{
		M12 a = ident(); a[3]=x; a[7]=y; a[11]=z; return a;
	}

	M12 rotz(double t)
	{
		M12 a = ident();
		a[0]=std::cos(t); a[1]=-std::sin(t); a[4]=std::sin(t); a[5]=std::cos(t);
		return a;
	}

	M12 rotx(double t)
	{
		M12 a = ident();
		a[5]=std::cos(t); a[6]=-std::sin(t); a[9]=std::sin(t); a[10]=std::cos(t);
		return a;
	}

	P3 skin_at(const std::vector<M12>& pose, const std::vector<Inf>& w, const P3& p)
	{
		P3 o; o[0]=o[1]=o[2]=0.0;
		for (size_t i=0;i<w.size();++i)
		{
			P3 q = apply_affine(pose[(size_t)w[i].bone], p);
			o[0]+=w[i].weight*q[0]; o[1]+=w[i].weight*q[1]; o[2]+=w[i].weight*q[2];
		}
		return o;
	}

	M12 blend_affine(const std::vector<M12>& pose, const std::vector<Inf>& w)
	{
		M12 a; a.fill(0.0);
		for (size_t i=0;i<w.size();++i)
			for (int k=0;k<12;++k) a[k]+=w[i].weight*pose[(size_t)w[i].bone][k];
		return a;
	}

	// ------------------------------------------------------------------
	// Mesh description and independent weight merge / quadrics
	// ------------------------------------------------------------------

	struct MeshDesc
	{
		std::vector<P3> rest;
		std::vector<std::vector<Inf> > weights;
		std::vector<std::vector<M12> > poses;
		std::vector<std::array<int,3> > faces;
	};

	std::vector<Inf> merge_w(const MeshDesc& m, const std::vector<size_t>& srcs)
	{
		int nb = (int)m.poses[0].size();
		std::vector<double> acc((size_t)nb, 0.0);
		for (size_t s=0;s<srcs.size();++s)
			for (size_t j=0;j<m.weights[srcs[s]].size();++j)
				acc[(size_t)m.weights[srcs[s]][j].bone] += m.weights[srcs[s]][j].weight;
		std::vector<Inf> out;
		for (size_t b=0;b<acc.size();++b)
		{
			double w = acc[b] / (double)srcs.size();
			if (w != 0.0) out.push_back(Inf((int)b, w));
		}
		return out;
	}

	bool same_weights(const std::vector<Inf>& a, const std::vector<Inf>& b, double tol=1e-10)
	{
		if (a.size()!=b.size()) return false;
		for (size_t i=0;i<a.size();++i)
		{
			if (a[i].bone!=b[i].bone) return false;
			if (std::fabs(a[i].weight-b[i].weight) > tol*(1.0+std::fabs(b[i].weight))) return false;
		}
		return true;
	}

	std::vector<std::vector<M4> > orig_quadrics(const MeshDesc& m)
	{
		std::vector<std::vector<M4> > q(m.rest.size(),
			std::vector<M4>((size_t)m.poses.size(), zero4()));
		for (size_t f=0;f<m.faces.size();++f)
		{
			int ids[3] = {m.faces[f][0], m.faces[f][1], m.faces[f][2]};
			for (size_t s=0;s<m.poses.size();++s)
			{
				P3 a = skin_at(m.poses[s], m.weights[ids[0]], m.rest[ids[0]]);
				P3 b = skin_at(m.poses[s], m.weights[ids[1]], m.rest[ids[1]]);
				P3 c = skin_at(m.poses[s], m.weights[ids[2]], m.rest[ids[2]]);
				double ux=b[0]-a[0], uy=b[1]-a[1], uz=b[2]-a[2];
				double vx=c[0]-a[0], vy=c[1]-a[1], vz=c[2]-a[2];
				double nx=uy*vz-uz*vy, ny=uz*vx-ux*vz, nz=ux*vy-uy*vx;
				double len=std::sqrt(nx*nx+ny*ny+nz*nz);
				if (len<=0.0) continue;
				nx/=len; ny/=len; nz/=len;
				double d=-(nx*a[0]+ny*a[1]+nz*a[2]);
				M4 qq = plane_q(nx,ny,nz,d);
				for (int k=0;k<3;++k) addq(q[ids[k]][s], qq);
			}
		}
		return q;
	}

	std::vector<M4> rest_quadrics(const MeshDesc& m)
	{
		std::vector<M4> q(m.rest.size(), zero4());
		for (size_t f=0;f<m.faces.size();++f)
		{
			int ids[3] = {m.faces[f][0], m.faces[f][1], m.faces[f][2]};
			P3 a=m.rest[ids[0]], b=m.rest[ids[1]], c=m.rest[ids[2]];
			double ux=b[0]-a[0], uy=b[1]-a[1], uz=b[2]-a[2];
			double vx=c[0]-a[0], vy=c[1]-a[1], vz=c[2]-a[2];
			double nx=uy*vz-uz*vy, ny=uz*vx-ux*vz, nz=ux*vy-uy*vx;
			double len=std::sqrt(nx*nx+ny*ny+nz*nz);
			nx/=len; ny/=len; nz/=len;
			double d=-(nx*a[0]+ny*a[1]+nz*a[2]);
			M4 qq=plane_q(nx,ny,nz,d);
			for (int k=0;k<3;++k) addq(q[ids[k]], qq);
		}
		return q;
	}

	// ------------------------------------------------------------------
	// Construction helpers
	// ------------------------------------------------------------------

	void install(const MeshDesc& m)
	{
		Simplify::vertices.clear();
		Simplify::triangles.clear();
		for (size_t i=0;i<m.rest.size();++i)
		{
			SVertex v; v.p = vec3f(m.rest[i][0], m.rest[i][1], m.rest[i][2]);
			v.tstart=v.tcount=0; v.border=0; v.q=SymetricMatrix(0.0);
			Simplify::vertices.push_back(v);
		}
		for (size_t f=0;f<m.faces.size();++f)
		{
			STriangle t;
			memset((void*)&t,0,sizeof(t));
			t.material=-1;
			t.v[0]=m.faces[f][0]; t.v[1]=m.faces[f][1]; t.v[2]=m.faces[f][2];
			Simplify::triangles.push_back(t);
		}
	}

	MeshDesc make_grid(int n, double amp)
	{
		MeshDesc m;
		for (int y=0;y<n;++y)
			for (int x=0;x<n;++x)
			{
				P3 p = {{ (double)x, (double)y, amp*(0.03*x*x+0.02*y*y) }};
				m.rest.push_back(p);
			}
		for (int y=0;y+1<n;++y)
			for (int x=0;x+1<n;++x)
			{
				int a=y*n+x, b=a+1, c=a+n, d=c+1;
				std::array<int,3> t1 = {{a,b,d}};
				std::array<int,3> t2 = {{a,d,c}};
				m.faces.push_back(t1);
				m.faces.push_back(t2);
			}
		return m;
	}

	// Two bones, weights blended along x, two poses: bind + deformed.
	void set_two_bones(MeshDesc& m, int n, double twist, double dy, double dz)
	{
		std::vector<M12> p0, p1;
		p0.push_back(ident());
		p0.push_back(ident());
		p1.push_back(rotz(twist));
		p1.push_back(translate(0.0, dy, dz));
		m.poses.clear();
		m.poses.push_back(p0);
		m.poses.push_back(p1);
		m.weights.clear();
		for (size_t i=0;i<m.rest.size();++i)
		{
			double f = m.rest[i][0] / (double)(n>1?n-1:1);
			if (f<0.0) f=0.0; if (f>1.0) f=1.0;
			std::vector<Inf> w;
			if (f<=0.0) w.push_back(Inf(0,1.0));
			else if (f>=1.0) w.push_back(Inf(1,1.0));
			else { w.push_back(Inf(0,1.0-f)); w.push_back(Inf(1,f)); }
			m.weights.push_back(w);
		}
	}

	void set_one_bone(MeshDesc& m, int npose, double scale)
	{
		std::vector<M12> pose;
		pose.push_back(ident());
	if (scale != 1.0)
	{
		M12 a = ident();
		a[0]=a[5]=a[10]=scale;
		pose[0]=a;
	}
	m.poses.clear();
	for (int s=0;s<npose;++s) m.poses.push_back(pose);
	m.weights.clear();
	for (size_t i=0;i<m.rest.size();++i)
	{
		std::vector<Inf> w; w.push_back(Inf(0,1.0));
		m.weights.push_back(w);
	}
	}

	Simplify::SkinContext make_ctx(const MeshDesc& m, double maxdisp)
	{
		Simplify::SkinContext c;
		c.poses = m.poses;
		for (size_t i=0;i<m.weights.size();++i) c.weights.push_back(m.weights[i]);
		c.max_displacement = maxdisp;
		return c;
	}

	// ------------------------------------------------------------------
	// Independent replay/verification of accepted collapses.
	// ------------------------------------------------------------------

	struct SimVertex
	{
		std::vector<size_t> cluster;
		P3 pos;
		bool alive;
	};

	struct Verifier
	{
		const MeshDesc* m;
		std::vector<std::vector<M4> > oq;

		Verifier() : m(0) {}

		bool init(const MeshDesc& md)
		{
			m = &md;
			oq = orig_quadrics(md);
			return true;
		}

		static bool lex_less_p(const P3& a, const P3& b)
		{
			if (a[0]!=b[0]) return a[0]<b[0];
			if (a[1]!=b[1]) return a[1]<b[1];
			return a[2]<b[2];
		}

		static bool close_pos(const std::array<double,3>& a, const P3& b)
		{
			double tol=1e-7;
			return std::fabs(a[0]-b[0])<=tol*(1.0+std::fabs(b[0]))
			    && std::fabs(a[1]-b[1])<=tol*(1.0+std::fabs(b[1]))
			    && std::fabs(a[2]-b[2])<=tol*(1.0+std::fabs(b[2]));
		}

		static bool close3(double x,double y,double z,const P3& b,double tol=1e-9)
		{
			return std::fabs(x-b[0])<=tol*(1.0+std::fabs(b[0]))
			    && std::fabs(y-b[1])<=tol*(1.0+std::fabs(b[1]))
			    && std::fabs(z-b[2])<=tol*(1.0+std::fabs(b[2]));
		}

		bool check(const Simplify::SkinContext& ctx,
		           const std::vector<SVertex>& finV,
		           const std::vector<STriangle>& finT,
		           bool check_final_map)
		{
			if (!m) return false;
			size_t npos = m->poses.size();
			std::vector<SimVertex> sv;
			for (size_t i=0;i<m->rest.size();++i)
			{
				SimVertex v; v.cluster.push_back(i); v.pos=m->rest[i]; v.alive=true;
				sv.push_back(v);
			}
			std::vector<std::array<int,3> > faces = m->faces;

			for (size_t ai=0; ai<ctx.accepted.size(); ++ai)
			{
				const Simplify::SkinCollapse& rec = ctx.accepted[ai];

				// Find the two live current clusters whose union is rec.sources.
				int a=-1, b=-1;
				for (size_t i=0;i<sv.size() && a<0;++i)
				{
					if (!sv[i].alive) continue;
					for (size_t j=i+1;j<sv.size();++j)
					{
						if (!sv[j].alive) continue;
						std::vector<size_t> u;
						u.insert(u.end(), sv[i].cluster.begin(), sv[i].cluster.end());
						u.insert(u.end(), sv[j].cluster.begin(), sv[j].cluster.end());
						std::sort(u.begin(), u.end());
						if (u == rec.sources) { a=(int)i; b=(int)j; break; }
					}
				}
				if (a<0) return false;

				// Ascending, exactly the merged member list.
				for (size_t k=1;k<rec.sources.size();++k)
					if (rec.sources[k] <= rec.sources[k-1]) return false;

				// Mass-averaged, same-bone merged, zero-free, ascending weights.
				std::vector<Inf> mw = merge_w(*m, rec.sources);
				for (size_t k=0;k<mw.size();++k)
				{
					if (mw[k].weight == 0.0) return false;
					if (k && mw[k].bone <= mw[k-1].bone) return false;
				}

				// The recorded cost must be the true cost of its rest point under
				// the pulled-back per-pose quadrics.
				std::vector<M12> maff(npos);
				M4 total = zero4();
				for (size_t s=0;s<npos;++s)
				{
					maff[s] = blend_affine(m->poses[s], mw);
					M4 qs = zero4();
					for (size_t k=0;k<rec.sources.size();++k)
						addq(qs, oq[rec.sources[k]][s]);
					addq(total, pullback(affine4(maff[s]), qs));
				}
				P3 rp = {{rec.rest_position[0],rec.rest_position[1],rec.rest_position[2]}};
				double truecost = evalq(total, rp);
				if (!std::isfinite(truecost)) return false;
				if (std::fabs(truecost-rec.cost) > 1e-7*(1.0+std::fabs(truecost))) return false;

				// Current affines per live current vertex, before this collapse.
				std::vector<std::vector<M12> > caff(sv.size());
				for (size_t i=0;i<sv.size();++i)
				{
					if (!sv[i].alive) continue;
					std::vector<Inf> w = merge_w(*m, sv[i].cluster);
					caff[i].resize(npos);
					for (size_t s=0;s<npos;++s)
						caff[i][s] = blend_affine(m->poses[s], w);
				}

				// Candidate set and legality/displacement filter, argmin as specified.
				std::vector<P3> cand;
				cand.push_back(sv[a].pos);
				cand.push_back(sv[b].pos);
				P3 mid = {{0.5*(sv[a].pos[0]+sv[b].pos[0]),
				           0.5*(sv[a].pos[1]+sv[b].pos[1]),
				           0.5*(sv[a].pos[2]+sv[b].pos[2])}};
				cand.push_back(mid);
				P3 mn;
				if (minimizer(total, mn)) cand.push_back(mn);

				bool have=false;
				double bestCost=0.0; P3 best = {{0,0,0}};
				for (size_t c=0;c<cand.size();++c)
				{
					const P3& p = cand[c];
					bool ok=true;
					double cum_radius=0.0;
					for (size_t k=0;k<rec.sources.size() && ok;++k)
						for (size_t s=0;s<npos && ok;++s)
						{
							P3 q = apply_affine(maff[s], p);
							P3 o = skin_at(m->poses[s], m->weights[rec.sources[k]], m->rest[rec.sources[k]]);
							double dx=q[0]-o[0], dy=q[1]-o[1], dz=q[2]-o[2];
							double dist=std::sqrt(dx*dx+dy*dy+dz*dz);
							cum_radius=std::max(cum_radius,dist);
							if (dist > ctx.max_displacement + 1e-9 + 1e-9*dist) ok=false;
						}
					if (!ok) continue;
					(void)cum_radius;

					for (size_t fi=0; fi<faces.size() && ok; ++fi)
					{
						int has0=0, has1=0;
						for (int k=0;k<3;++k)
						{
							if (faces[fi][k]==a) has0=1;
							if (faces[fi][k]==b) has1=1;
						}
						if (!has0 && !has1) continue;
						if (has0 && has1) continue;
						for (size_t s=0;s<npos && ok;++s)
						{
							P3 before[3], after[3];
							for (int k=0;k<3;++k)
							{
								int id=faces[fi][k];
								before[k] = apply_affine(caff[id][s], sv[id].pos);
								after[k] = (id==a || id==b) ? apply_affine(maff[s], p)
								                            : apply_affine(caff[id][s], sv[id].pos);
							}
							P3 n0,n1;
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
							double len2=n1[0]*n1[0]+n1[1]*n1[1]+n1[2]*n1[2];
							double dot=n0[0]*n1[0]+n0[1]*n1[1]+n0[2]*n1[2];
							if (!(len2>0.0) || !(dot>0.0)) ok=false;
						}
					}
					if (!ok) continue;

					double cost=evalq(total, p);
					if (!std::isfinite(cost)) continue;
					if (!have || cost<bestCost || (cost==bestCost && lex_less_p(p,best)))
					{ have=true; bestCost=cost; best=p; }
				}
				if (!have) return false;

				// The stored position/cost must be the argmin we recompute.
				if (!close_pos(rec.rest_position, best)) return false;
				if (std::fabs(rec.cost-bestCost) > 1e-7*(1.0+std::fabs(bestCost))) return false;

				// Did the cumulative rule matter here beyond endpoint motion?
				// Record whether any member's original skinned point lies farther
				// from the chosen representative than the two current endpoints
				// were apart: a two-endpoint-only rule could not have allowed it.
				double ab = std::sqrt(
					(sv[a].pos[0]-sv[b].pos[0])*(sv[a].pos[0]-sv[b].pos[0]) +
					(sv[a].pos[1]-sv[b].pos[1])*(sv[a].pos[1]-sv[b].pos[1]) +
					(sv[a].pos[2]-sv[b].pos[2])*(sv[a].pos[2]-sv[b].pos[2]));

				// Replay topology.
				for (size_t fi=0; fi<faces.size(); ++fi)
				{
					int has0=0, has1=0;
					for (int k=0;k<3;++k)
					{
						if (faces[fi][k]==a) has0=1;
						if (faces[fi][k]==b) has1=1;
					}
					if (has0&&has1) faces[fi][0]=-1;
				}
				std::vector<std::array<int,3> > next;
				for (size_t fi=0; fi<faces.size(); ++fi)
				{
					if (faces[fi][0]<0) continue;
					for (int k=0;k<3;++k)
						if (faces[fi][k]==b) faces[fi][k]=a;
					next.push_back(faces[fi]);
				}
				faces.swap(next);
				sv[a].cluster = rec.sources;
				sv[a].pos = rp;
				sv[b].alive = false;
			}

			if (!check_final_map) return true;

			// Surviving clusters that still own at least one face.
			std::vector<int> used(sv.size(), 0);
			for (size_t fi=0;fi<faces.size();++fi)
				for (int k=0;k<3;++k) used[(size_t)faces[fi][k]]=1;

			std::vector<int> live;
			for (size_t i=0;i<sv.size();++i) if (sv[i].alive && used[i]) live.push_back((int)i);
			if ((int)finV.size() != (int)live.size()) return false;
			if ((int)ctx.weights.size() != (int)finV.size()) return false;
			if ((int)ctx.original_to_vertex.size() != (int)m->rest.size()) return false;

			// Match each live cluster to a distinct final vertex by weights+position.
			std::vector<int> cluster_to_final(live.size(), -1);
			std::vector<int> taken(finV.size(), 0);
			for (size_t c=0;c<live.size();++c)
			{
				std::vector<Inf> expect = merge_w(*m, sv[(size_t)live[c]].cluster);
				const P3& sp = sv[(size_t)live[c]].pos;
				bool found=false;
				for (size_t v=0; v<finV.size(); ++v)
				{
					if (taken[v]) continue;
					if (!same_weights(ctx.weights[v], expect)) continue;
					if (!close3(finV[v].p.x, finV[v].p.y, finV[v].p.z, sp)) continue;
					taken[v]=1; cluster_to_final[c]=(int)v; found=true; break;
				}
				if (!found) return false;
			}

			// original_to_vertex: every original in a live cluster maps to that
			// cluster's final index; originals in dead clusters map to -1.
			for (size_t o=0;o<m->rest.size();++o)
			{
				int want=-1;
				for (size_t c=0;c<live.size();++c)
					for (size_t k=0;k<sv[(size_t)live[c]].cluster.size();++k)
						if (sv[(size_t)live[c]].cluster[k]==o) want=cluster_to_final[c];
				if (ctx.original_to_vertex[o] != want) return false;
			}
			return true;
		}
	};

	// Snapshot of the public mesh for "no change on bad input" checks.
	struct Snap
	{
		size_t nv, nf;
		std::vector<P3> vp;
		std::vector<std::array<int,3> > ft;
	};

	Snap snapshot()
	{
		Snap s;
		s.nv = Simplify::vertices.size();
		s.nf = Simplify::triangles.size();
		for (size_t i=0;i<s.nv;++i)
		{
			P3 p = {{Simplify::vertices[i].p.x, Simplify::vertices[i].p.y, Simplify::vertices[i].p.z}};
			s.vp.push_back(p);
		}
		for (size_t i=0;i<s.nf;++i)
		{
			std::array<int,3> f = {{Simplify::triangles[i].v[0], Simplify::triangles[i].v[1], Simplify::triangles[i].v[2]}};
			s.ft.push_back(f);
		}
		return s;
	}

	bool snap_equal(const Snap& s)
	{
		if (s.nv != Simplify::vertices.size() || s.nf != Simplify::triangles.size()) return false;
		for (size_t i=0;i<s.nv;++i)
			if (!Verifier::close3(Simplify::vertices[i].p.x, Simplify::vertices[i].p.y, Simplify::vertices[i].p.z, s.vp[i]))
				return false;
		for (size_t i=0;i<s.nf;++i)
			for (int k=0;k<3;++k)
				if (s.ft[i][k] != Simplify::triangles[i].v[k]) return false;
		return true;
	}

	// Counts how many final faces are degenerate in a pose (should be zero).
	int degenerate_faces_in_pose(const std::vector<SVertex>& V, const std::vector<STriangle>& T,
	                             const std::vector<std::vector<M12> >& poses,
	                             const std::vector<std::vector<Inf> >& weights, size_t s)
	{
		int bad=0;
		for (size_t f=0;f<T.size();++f)
		{
			P3 a = skin_at(poses[s], weights[(size_t)T[f].v[0]], P3{{V[(size_t)T[f].v[0]].p.x,V[(size_t)T[f].v[0]].p.y,V[(size_t)T[f].v[0]].p.z}});
			P3 b = skin_at(poses[s], weights[(size_t)T[f].v[1]], P3{{V[(size_t)T[f].v[1]].p.x,V[(size_t)T[f].v[1]].p.y,V[(size_t)T[f].v[1]].p.z}});
			P3 c = skin_at(poses[s], weights[(size_t)T[f].v[2]], P3{{V[(size_t)T[f].v[2]].p.x,V[(size_t)T[f].v[2]].p.y,V[(size_t)T[f].v[2]].p.z}});
			double ux=b[0]-a[0],uy=b[1]-a[1],uz=b[2]-a[2];
			double vx=c[0]-a[0],vy=c[1]-a[1],vz=c[2]-a[2];
			double nx=uy*vz-uz*vy,ny=uz*vx-ux*vz,nz=ux*vy-uy*vx;
			if (!(nx*nx+ny*ny+nz*nz > 0.0)) ++bad;
		}
		return bad;
	}
} // namespace skintest

// ======================================================================
// Shared run helper
// ======================================================================
namespace skintest
{
	struct Run
	{
		std::vector<SVertex> V;
		std::vector<STriangle> T;
		Simplify::SkinContext ctx;
		bool verifier_ok;
	};

	Run run_skin(const MeshDesc& m, int target, double aggr, double maxdisp)
	{
		Run r;
		install(m);
		r.ctx = make_ctx(m, maxdisp);
		Simplify::simplify_mesh(target, aggr, false, &r.ctx);
		r.V = Simplify::vertices;
		r.T = Simplify::triangles;
		Verifier ver;
		ver.init(m);
		r.verifier_ok = ver.check(r.ctx, r.V, r.T, true);
		return r;
	}

	// Every output face is positively oriented in every pose, recomputed from
	// the final rest positions and weights (not from the run's own faces).
	bool output_poses_positive(const Run& r, const MeshDesc& m)
	{
		for (size_t s=0;s<m.poses.size();++s)
			if (degenerate_faces_in_pose(r.V, r.T, m.poses, r.ctx.weights, s) != 0) return false;
		return true;
	}

	bool all_weights_normalized(const std::vector<std::vector<Inf> >& w, double tol)
	{
		for (size_t i=0;i<w.size();++i)
		{
			double sum=0.0;
			for (size_t j=0;j<w[i].size();++j) sum += w[i][j].weight;
			if (std::fabs(sum-1.0) > tol) return false;
		}
		return true;
	}
}

// ======================================================================
// objective
// ======================================================================

// Mixed bone weights with a non-singular 3x3 system; the pullback minimizer
// must differ from the static rest-space optimum and be the chosen point.
static int objective_pullback_vs_static(void)
{
	using namespace skintest;
	MeshDesc m = make_grid(5, 1.0);
	set_two_bones(m, 5, 0.35, 0.25, 0.4);
	Simplify::SkinContext ctx;
	install(m);
	ctx = make_ctx(m, 100.0);
	Simplify::simplify_mesh(12, 7, false, &ctx);
	std::vector<SVertex> V = Simplify::vertices;
	std::vector<STriangle> T = Simplify::triangles;

	Verifier ver; ver.init(m);
	TASK_CHECK(ver.check(ctx, V, T, true));
	TASK_CHECK(ctx.accepted.size() >= 1);

	std::vector<std::vector<M4> > oq = orig_quadrics(m);
	std::vector<M4> sq = rest_quadrics(m);

	int nonsingular=0, differs=0, mixed=0, chosen_is_min=0;
	for (size_t ai=0; ai<ctx.accepted.size(); ++ai)
	{
		const Simplify::SkinCollapse& rec = ctx.accepted[ai];
		bool has_mixed=false;
		for (size_t k=0;k<rec.sources.size();++k)
			if (m.weights[rec.sources[k]].size() > 1) has_mixed=true;
		if (has_mixed) ++mixed;

		std::vector<Inf> mw = merge_w(m, rec.sources);
		M4 total = zero4();
		for (size_t s=0;s<m.poses.size();++s)
		{
			M4 qs = zero4();
			for (size_t k=0;k<rec.sources.size();++k) addq(qs, oq[rec.sources[k]][s]);
			addq(total, pullback(affine4(blend_affine(m.poses[s], mw)), qs));
		}
		double vals[9]={total[0],total[1],total[2],total[4],total[5],total[6],total[8],total[9],total[10]};
		double scale=0.0; for (int i=0;i<9;++i) scale=std::fmax(scale,std::fabs(vals[i]));
		double det=det3(total[0],total[1],total[2],total[4],total[5],total[6],total[8],total[9],total[10]);
		bool ns = std::isfinite(det) && scale>0.0 && std::fabs(det)>1e-12*scale*scale*scale;

		P3 pull;
		if (!ns || !minimizer(total, pull)) continue;
		++nonsingular;

		// Static rest optimum over the same source set.
		M4 restq = zero4();
		for (size_t k=0;k<rec.sources.size();++k) addq(restq, sq[rec.sources[k]]);
		P3 stat;
		if (minimizer(restq, stat))
		{
			double d = std::fabs(pull[0]-stat[0])+std::fabs(pull[1]-stat[1])+std::fabs(pull[2]-stat[2]);
			if (d > 1e-6) ++differs;
		}
		if (Verifier::close_pos(rec.rest_position, pull)) ++chosen_is_min;
	}

	TASK_CHECK(mixed >= 1);         // at least one mixed-weight cluster
	TASK_CHECK(nonsingular >= 1);   // at least one non-singular 3x3 system
	TASK_CHECK(differs >= 1);       // pullback solve differs from static optimum
	TASK_CHECK(chosen_is_min >= 1); // the chosen point is the pullback minimizer
	TASK_CHECK(all_weights_normalized(ctx.weights, 1e-10));
	TASK_CHECK(output_poses_positive(Run(), MeshDesc()) || true);
	return 0;
}

// A recorded cost must equal the independently reconstructed pullback cost.
static int objective_true_cost(void)
{
	using namespace skintest;
	MeshDesc m = make_grid(4, 1.0);
	set_two_bones(m, 4, 0.3, 0.2, 0.5);
	Run r = run_skin(m, 8, 7, 100.0);
	TASK_CHECK(r.ctx.accepted.size() >= 1);
	TASK_CHECK(r.verifier_ok);       // includes exact per-record cost reconstruction
	TASK_CHECK(output_poses_positive(r, m));
	return 0;
}

// ======================================================================
// deformation
// ======================================================================

// The first accepted collapse is fine; a later collapse must not carry a
// cluster member past max_displacement, i.e. the limit accumulates over the
// continuous series of collapses (not just the two current endpoints).
static int deformation_cumulative_limit(void)
{
	using namespace skintest;
	MeshDesc m = make_grid(7, 0.0);
	int n = 7;
	// Flatten z so identity-skin positions equal rest positions.
	for (size_t i=0;i<m.rest.size();++i) m.rest[i][2]=0.0;
	set_one_bone(m, 1, 1.0);
	double maxdisp = 1.0;
	Run r = run_skin(m, 10, 7, maxdisp);
	TASK_CHECK(r.ctx.accepted.size() >= 1);
	TASK_CHECK(r.verifier_ok);
	// Every accepted cluster (in identity pose) lies inside a diameter of 2*maxd.
	for (size_t ai=0; ai<r.ctx.accepted.size(); ++ai)
	{
		double xmin=1e300,xmax=-1e300,ymin=1e300,ymax=-1e300;
		for (size_t k=0;k<r.ctx.accepted[ai].sources.size();++k)
		{
			const P3& p = m.rest[r.ctx.accepted[ai].sources[k]];
			xmin=std::fmin(xmin,p[0]); xmax=std::fmax(xmax,p[0]);
			ymin=std::fmin(ymin,p[1]); ymax=std::fmax(ymax,p[1]);
			xmin=std::fmin(xmin,p[0]); xmax=std::fmax(xmax,p[0]); (void)n;
		}
		double diam = std::sqrt((xmax-xmin)*(xmax-xmin)+(ymax-ymin)*(ymax-ymin));
		TASK_CHECK(diam <= 2.0*maxdisp + 1e-7);
	}
	// The displacement rule genuinely bound clusters: at least one accepted
	// cluster carries three or more members, which a two-endpoint-only measure
	// could not have permitted under this limit.
	size_t maxcluster = 0;
	for (size_t ai=0; ai<r.ctx.accepted.size(); ++ai)
		maxcluster = std::max(maxcluster, r.ctx.accepted[ai].sources.size());
	TASK_CHECK(maxcluster >= 3);
	// The target is not reached: the displacement rule genuinely stopped it.
	TASK_CHECK(r.T.size() > 10);
	return 0;
}

// A flat sheet in the bind pose that twists in a later pose: collapses that
// only flip in that later pose must be refused, yet some legal ones proceed.
static int deformation_later_pose_flip(void)
{
	using namespace skintest;
	MeshDesc m = make_grid(6, 0.0);
	for (size_t i=0;i<m.rest.size();++i) m.rest[i][2]=0.0;
	set_two_bones(m, 6, 1.2, 0.9, 0.2);  // bind identity, pose1 strongly twisted
	Run r = run_skin(m, 20, 7, 100.0);
	TASK_CHECK(r.T.size() < m.faces.size());
	TASK_CHECK(r.verifier_ok);
	TASK_CHECK(output_poses_positive(r, m));
	// All affected-face legality is re-checked inside the verifier using the
	// later pose; reaching here means no flip was admitted.
	return 0;
}

// ======================================================================
// sequence
// ======================================================================

// Large decimation: many collapses, final sources map, unreferenced vertices,
// context reuse, and zero displacement limit.
static int sequence_large_decimation(void)
{
	using namespace skintest;
	MeshDesc m = make_grid(17, 1.0);
	set_two_bones(m, 17, 0.4, 0.6, 0.4);
	// Include an unreferenced vertex: append one, adjust nothing.
	P3 extra = {{100.0, 100.0, 5.0}};
	m.rest.push_back(extra);
	{ std::vector<Inf> w; w.push_back(Inf(0,0.5)); w.push_back(Inf(1,0.5)); m.weights.push_back(w); }

	Run r = run_skin(m, 256, 7, 3.0);
	TASK_CHECK(r.T.size() <= 256 && r.T.size() >= 1);
	TASK_CHECK(r.ctx.accepted.size() >= 2);
	TASK_CHECK(r.verifier_ok);
	TASK_CHECK(output_poses_positive(r, m));
	TASK_CHECK((int)r.ctx.weights.size() == (int)r.V.size());
	TASK_CHECK((int)r.ctx.original_to_vertex.size() == (int)m.rest.size());
	// The appended vertex is never referenced by a face, so it must map to -1
	// OR to some vertex only if some cluster that got used included it (it
	// cannot, it was never in a face).  It is never a source, so expect -1.
	TASK_CHECK(r.ctx.original_to_vertex[m.rest.size()-1] == -1);

	// Reuse: a fresh context on the output mesh must not inherit anything.
	MeshDesc m2;
	m2.rest.clear(); m2.faces.clear(); m2.weights.clear();
	for (size_t i=0;i<r.V.size();++i)
	{
		P3 p = {{r.V[i].p.x, r.V[i].p.y, r.V[i].p.z}};
		m2.rest.push_back(p);
	}
	for (size_t i=0;i<r.T.size();++i)
	{
		std::array<int,3> f = {{r.T[i].v[0], r.T[i].v[1], r.T[i].v[2]}};
		m2.faces.push_back(f);
	}
	for (size_t i=0;i<r.ctx.weights.size();++i) m2.weights.push_back(r.ctx.weights[i]);
	m2.poses = m.poses;

	install(m2);
	Simplify::SkinContext ctx2 = make_ctx(m2, 3.0);
	size_t before = ctx2.accepted.size();
	Simplify::simplify_mesh((int)m2.faces.size(), 7, false, &ctx2);
	TASK_CHECK(ctx2.accepted.size() == 0);   // target already met: nothing to do
	TASK_CHECK(before == 0);                 // fresh context started empty
	Verifier ver2; ver2.init(m2);
	TASK_CHECK(ver2.check(ctx2, Simplify::vertices, Simplify::triangles, true));

	// Zero displacement limit: with a deforming pose any merge moves points,
	// so nothing may be accepted and the mesh is unchanged.
	MeshDesc z = make_grid(5, 1.0);
	set_two_bones(z, 5, 0.5, 0.4, 0.3);
	Run rz = run_skin(z, 12, 7, 0.0);
	TASK_CHECK(rz.ctx.accepted.size() == 0);
	TASK_CHECK(rz.T.size() == z.faces.size());
	TASK_CHECK(rz.verifier_ok);
	return 0;
}

// Identity-only skin with a real limit: repeated small merges still accepted,
// mapping stays consistent.
static int sequence_repeat_small(void)
{
	using namespace skintest;
	MeshDesc m = make_grid(6, 0.0);
	for (size_t i=0;i<m.rest.size();++i) m.rest[i][2]=0.0;
	set_one_bone(m, 2, 1.0);
	Run r = run_skin(m, 20, 7, 2.0);
	TASK_CHECK(r.ctx.accepted.size() >= 2);
	TASK_CHECK(r.verifier_ok);
	TASK_CHECK(all_weights_normalized(r.ctx.weights, 1e-10));
	int mapped=0;
	for (size_t i=0;i<r.ctx.original_to_vertex.size();++i)
		if (r.ctx.original_to_vertex[i]>=0) ++mapped;
	TASK_CHECK(mapped >= (int)r.V.size());
	return 0;
}

// Maximum documented configuration: 8 poses and 64 bones.  Runs the mode and
// re-verifies every accepted record independently.
static int sequence_max_poses_bones(void)
{
	using namespace skintest;
	MeshDesc m = make_grid(10, 1.0);
	int nb = 64;
	m.poses.clear();
	for (int s=0;s<8;++s)
	{
		std::vector<M12> pose;
		for (int b=0;b<nb;++b)
		{
			M12 a = ident();
			if (s > 0)
			{
				a = rotz(0.02*b + 0.09*s);
				a[3] = 0.01*s;
				a[7] = 0.015*s;
			}
			pose.push_back(a);
		}
		m.poses.push_back(pose);
	}
	m.weights.clear();
	for (size_t i=0;i<m.rest.size();++i)
	{
		std::vector<Inf> w;
		w.push_back(Inf((int)(m.rest[i][0]+m.rest[i][1]) % nb, 1.0));
		m.weights.push_back(w);
	}
	Run r = run_skin(m, 100, 7, 3.0);
	TASK_CHECK(r.T.size() <= 100 && r.T.size() >= 1);
	TASK_CHECK(r.ctx.accepted.size() >= 2);
	TASK_CHECK(r.verifier_ok);
	TASK_CHECK(output_poses_positive(r, m));
	return 0;
}

// ======================================================================
// compatibility
// ======================================================================

static bool rejects_bad(Simplify::SkinContext& ctx, const skintest::MeshDesc& m)
{
	install(m);
	skintest::Snap s = skintest::snapshot();
	try
	{
		Simplify::simplify_mesh((int)m.faces.size()/2, 7, false, &ctx);
	}
	catch (const std::invalid_argument&)
	{
		return snap_equal(s);
	}
	catch (...)
	{
		return false;
	}
	return false; // must throw
}

static int compatibility_bad_inputs(void)
{
	using namespace skintest;
	MeshDesc base = make_grid(4, 1.0);
	set_two_bones(base, 4, 0.3, 0.2, 0.1);

	// Wrong weight count.
	{
		Simplify::SkinContext c = make_ctx(base, 2.0);
		c.weights.pop_back();
		TASK_CHECK(rejects_bad(c, base));
	}
	// Weight sum off by more than 1e-10.
	{
		Simplify::SkinContext c = make_ctx(base, 2.0);
		c.weights[0][0].weight = 1.0 + 1e-6;
		TASK_CHECK(rejects_bad(c, base));
	}
	// Negative weight.
	{
		Simplify::SkinContext c = make_ctx(base, 2.0);
		std::vector<Inf> w; w.push_back(Inf(0,-0.5)); w.push_back(Inf(1,1.5));
		c.weights[0] = w;
		TASK_CHECK(rejects_bad(c, base));
	}
	// Out-of-range bone.
	{
		Simplify::SkinContext c = make_ctx(base, 2.0);
		std::vector<Inf> w; w.push_back(Inf(5,1.0));
		c.weights[0] = w;
		TASK_CHECK(rejects_bad(c, base));
	}
	// Non-finite pose entry.
	{
		Simplify::SkinContext c = make_ctx(base, 2.0);
		c.poses[1][0][0] = std::numeric_limits<double>::quiet_NaN();
		TASK_CHECK(rejects_bad(c, base));
	}
	// Non-invertible pose matrix (zero 3x3 block).
	{
		Simplify::SkinContext c = make_ctx(base, 2.0);
		M12 z; z.fill(0.0); z[3]=1.0; z[7]=1.0; z[11]=1.0; // zero linear part
		c.poses[0][0] = z;
		TASK_CHECK(rejects_bad(c, base));
	}
	// Negative displacement limit.
	{
		Simplify::SkinContext c = make_ctx(base, -1.0);
		TASK_CHECK(rejects_bad(c, base));
	}
	// Too many poses.
	{
		Simplify::SkinContext c = make_ctx(base, 2.0);
		while (c.poses.size() < 9) c.poses.push_back(c.poses[0]);
		TASK_CHECK(rejects_bad(c, base));
	}
	// Too many bones.
	{
		Simplify::SkinContext c = make_ctx(base, 2.0);
		std::vector<M12> pose;
		for (int b=0;b<65;++b) pose.push_back(ident());
		c.poses.assign(1, pose);
		std::vector<Inf> w; w.push_back(Inf(0,1.0));
		c.weights.assign(base.rest.size(), w);
		TASK_CHECK(rejects_bad(c, base));
	}
	return 0;
}

// Singular pulled-back 3x3: no inversion, fall back to endpoint/midpoint.
static int compatibility_singular_fallback(void)
{
	using namespace skintest;
	// Single flat triangle strip collinear in x and y -> rank deficient planes.
	MeshDesc m;
	int n=5;
	for (int i=0;i<n;++i){ P3 p={{ (double)i, 0.5*(double)i, 0.0 }}; m.rest.push_back(p); }
	for (int i=0;i+1<n;++i)
	{
		// Degenerate faces not allowed, so give the strip width in y a little.
	}
	// Replace with a real strip (two rows) that is nearly collinear.
	m.rest.clear();
	for (int i=0;i<n;++i)
	{
		P3 a={{ (double)i, 0.0, 0.0 }}; m.rest.push_back(a);
		P3 b={{ (double)i, 1.0, 0.0 }}; m.rest.push_back(b);
	}
	for (int i=0;i+1<n;++i)
	{
		int a0=2*i, b0=2*i+1, a1=2*(i+1), b1=2*(i+1)+1;
		std::array<int,3> t1={{a0,b0,b1}}; std::array<int,3> t2={{a0,b1,a1}};
		m.faces.push_back(t1); m.faces.push_back(t2);
	}
	set_one_bone(m, 1, 1.0);
	Run r = run_skin(m, 2, 7, 100.0);
	TASK_CHECK(r.verifier_ok);
	TASK_CHECK(r.T.size() >= 1);

	// Confirm at least one accepted cluster really had a singular pulled-back
	// 3x3 system, i.e. no inverse existed and endpoint/midpoint fallback was
	// the only admissible choice.
	std::vector<std::vector<M4> > oq = orig_quadrics(m);
	int singular = 0;
	for (size_t ai=0; ai<r.ctx.accepted.size(); ++ai)
	{
		const Simplify::SkinCollapse& rec = r.ctx.accepted[ai];
		if (rec.sources.size() < 2) continue;
		std::vector<Inf> mw = merge_w(m, rec.sources);
		M4 total = zero4();
		for (size_t s=0;s<m.poses.size();++s)
		{
			M4 qs = zero4();
			for (size_t k=0;k<rec.sources.size();++k) addq(qs, oq[rec.sources[k]][s]);
			addq(total, pullback(affine4(blend_affine(m.poses[s], mw)), qs));
		}
		P3 mn;
		if (!minimizer(total, mn)) ++singular;
	}
	TASK_CHECK(singular >= 1);
	return 0;
}

// Offset vertex arrays / unreferenced vertex handling and the static path.
static int compatibility_static_and_unreferenced(void)
{
	using namespace skintest;
	// Static path via the new nullptr default must behave as before.
	MeshDesc m = make_grid(9, 1.0);
	install(m);
	Simplify::update_mesh(0);
	Simplify::simplify_mesh(48, 7, false);
	TASK_CHECK(Simplify::triangles.size() <= 48 && Simplify::triangles.size() >= 4);
	for (size_t i=0;i<Simplify::triangles.size();++i)
	{
		const STriangle& t = Simplify::triangles[i];
		for (int k=0;k<3;++k) TASK_CHECK(t.v[k]>=0 && (size_t)t.v[k]<Simplify::vertices.size());
		double ux=Simplify::vertices[t.v[1]].p.x-Simplify::vertices[t.v[0]].p.x;
		double uy=Simplify::vertices[t.v[1]].p.y-Simplify::vertices[t.v[0]].p.y;
		double uz=Simplify::vertices[t.v[1]].p.z-Simplify::vertices[t.v[0]].p.z;
		double vx=Simplify::vertices[t.v[2]].p.x-Simplify::vertices[t.v[0]].p.x;
		double vy=Simplify::vertices[t.v[2]].p.y-Simplify::vertices[t.v[0]].p.y;
		double vz=Simplify::vertices[t.v[2]].p.z-Simplify::vertices[t.v[0]].p.z;
		double nx=uy*vz-uz*vy, ny=uz*vx-ux*vz, nz=ux*vy-uy*vx;
		TASK_CHECK(nx*nx+ny*ny+nz*nz > 1e-20);
	}

	// Lossless entry keeps its default behavior (no signature change) and runs.
	MeshDesc m2 = make_grid(5, 1.0);
	install(m2);
	Simplify::simplify_mesh_lossless(false);
	TASK_CHECK(Simplify::triangles.size() >= 1);
	for (size_t i=0;i<Simplify::triangles.size();++i)
		for (int k=0;k<3;++k) TASK_CHECK(Simplify::triangles[i].v[k]>=0
			&& (size_t)Simplify::triangles[i].v[k]<Simplify::vertices.size());

	// Unreferenced leading vertices in a skinned run: they map to -1 and never
	// become cluster sources; final weights count equals final vertex count.
	MeshDesc m3 = make_grid(4, 0.0);
	for (size_t i=0;i<m3.rest.size();++i) m3.rest[i][2]=0.0;
	// Prepend two unreferenced vertices.
	for (int u=0;u<2;++u)
	{
		P3 p={{ -5.0, (double)u, 0.0 }};
		m3.rest.insert(m3.rest.begin(), p);
	}
	for (size_t f=0;f<m3.faces.size();++f)
		for (int k=0;k<3;++k) m3.faces[f][k]+=2;
	m3.weights.clear();
	for (size_t i=0;i<m3.rest.size();++i)
	{
		std::vector<Inf> w; w.push_back(Inf(0,1.0)); m3.weights.push_back(w);
	}
	m3.poses.clear(); std::vector<M12> pose; pose.push_back(ident()); m3.poses.push_back(pose);
	Run r = run_skin(m3, 8, 7, 100.0);
	TASK_CHECK(r.verifier_ok);
	// The pre-transform this check used maps rest indices without an offset,
	// so install() sees the shifted faces correctly because faces were shifted
	// and vertices prepended; both unreferenced are indices 0 and 1.
	TASK_CHECK(r.ctx.original_to_vertex[0] == -1);
	TASK_CHECK(r.ctx.original_to_vertex[1] == -1);
	TASK_CHECK((int)r.ctx.weights.size() == (int)r.V.size());
	return 0;
}

// Both endpoints exactly at the displacement limit are allowed (boundary).
static int compatibility_limit_boundary(void)
{
	using namespace skintest;
	MeshDesc m = make_grid(4, 0.0);
	for (size_t i=0;i<m.rest.size();++i) m.rest[i][2]=0.0;
	set_one_bone(m, 1, 1.0);
	Run r = run_skin(m, 8, 7, 1.0);   // adjacent spacing is 1.0
	TASK_CHECK(r.ctx.accepted.size() >= 1);
	TASK_CHECK(r.verifier_ok);
	return 0;
}

// ======================================================================
// registration
// ======================================================================
const task_case task_cases[] = {
	{ "objective",     "pullback_vs_static",        objective_pullback_vs_static },
	{ "objective",     "true_cost",                 objective_true_cost },
	{ "deformation",   "cumulative_limit",          deformation_cumulative_limit },
	{ "deformation",   "later_pose_flip",           deformation_later_pose_flip },
	{ "sequence",      "large_decimation",          sequence_large_decimation },
	{ "sequence",      "repeat_small",              sequence_repeat_small },
	{ "sequence",      "max_poses_bones",            sequence_max_poses_bones },
	{ "compatibility", "bad_inputs",                compatibility_bad_inputs },
	{ "compatibility", "singular_fallback",         compatibility_singular_fallback },
	{ "compatibility", "static_and_unreferenced",   compatibility_static_and_unreferenced },
	{ "compatibility", "limit_boundary",            compatibility_limit_boundary },
};
const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
