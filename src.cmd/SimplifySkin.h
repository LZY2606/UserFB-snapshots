/////////////////////////////////////////////
//
// Skinned (rest-space) quadric support for the Fast Quadric simplifier.
//
// Included by Simplify.h before the main simplifier code.  This header only
// declares the public skinning data types plus small inline math helpers; it
// never defines a mesh of its own.
//
// A pose matrix is three rows of four doubles (row major):
//   | m0  m1  m2  m3 |
//   | m4  m5  m6  m7 |
//   | m8  m9  m10 m11|
// and already contains the inverse bind transform.
//
/////////////////////////////////////////////

#ifndef SIMPLIFY_SKIN_H
#define SIMPLIFY_SKIN_H

#include <array>
#include <vector>
#include <cmath>
#include <algorithm>

namespace Simplify
{
	// One bone influence.  Weights are non negative and, per vertex, sum to 1.
	struct Influence
	{
		int bone;
		double weight;

		Influence() : bone(0), weight(0.0) {}
		Influence(int b, double w) : bone(b), weight(w) {}
	};

	// One accepted collapse, expressed in terms of *original* input vertices.
	struct SkinCollapse
	{
		std::vector<size_t> sources;      // ascending original vertex ids
		std::array<double,3> rest_position;
		double cost;

		SkinCollapse() : cost(0.0)
		{
			rest_position[0] = rest_position[1] = rest_position[2] = 0.0;
		}
		SkinCollapse(const std::vector<size_t>& s, const std::array<double,3>& p, double c)
			: sources(s), rest_position(p), cost(c) {}
	};

	// Per-call skinning description.  `weights` describes the mesh passed to
	// simplify_mesh(); on return it describes the compacted result.
	struct SkinContext
	{
		std::vector<std::vector<Influence> > weights;
		std::vector<std::vector<std::array<double,12> > > poses;
		double max_displacement;
		std::vector<int> original_to_vertex;
		std::vector<SkinCollapse> accepted;

		SkinContext() : max_displacement(0.0) {}
	};

	namespace skin_detail
	{
		typedef std::array<double,16> Mat4;

		inline Mat4 zero4()
		{
			Mat4 a;
			a.fill(0.0);
			return a;
		}

		inline std::array<double,12> zero12()
		{
			std::array<double,12> a;
			a.fill(0.0);
			return a;
		}

		// Weighted sum of pose matrices: the affine map of a blended vertex.
		inline std::array<double,12> combine_affine(
			const std::vector<std::array<double,12> >& pose,
			const std::vector<Influence>& w)
		{
			std::array<double,12> a = zero12();
			for (size_t i = 0; i < w.size(); ++i)
			{
				const std::array<double,12>& m = pose[(size_t)w[i].bone];
				double c = w[i].weight;
				for (int k = 0; k < 12; ++k) a[k] += c * m[k];
			}
			return a;
		}

		// Merge bone weights by mass average, drop zero terms, ascending bone.
	 inline std::vector<Influence> merge_weights(
			const std::vector<std::vector<Influence> >& per_source)
		{
			std::vector<Influence> out;
			if (per_source.empty()) return out;
			size_t n = per_source.size();
			int maxbone = -1;
			for (size_t i = 0; i < n; ++i)
				for (size_t j = 0; j < per_source[i].size(); ++j)
					maxbone = std::max(maxbone, per_source[i][j].bone);
			if (maxbone < 0) return out;
			std::vector<double> acc((size_t)maxbone + 1, 0.0);
			for (size_t i = 0; i < n; ++i)
				for (size_t j = 0; j < per_source[i].size(); ++j)
					acc[(size_t)per_source[i][j].bone] += per_source[i][j].weight;
			for (size_t b = 0; b < acc.size(); ++b)
			{
				double w = acc[b] / (double)n;
				if (w != 0.0) out.push_back(Influence((int)b, w));
			}
			return out;
		}

		inline void apply_affine(const std::array<double,12>& a, double x, double y, double z, double out[3])
		{
			out[0] = a[0]*x + a[1]*y + a[2]*z + a[3];
			out[1] = a[4]*x + a[5]*y + a[6]*z + a[7];
			out[2] = a[8]*x + a[9]*y + a[10]*z + a[11];
		}

		// Lift a 3x4 affine map to homogeneous 4x4.
		inline Mat4 affine4(const std::array<double,12>& a)
		{
			Mat4 b = zero4();
			b[0] = a[0];  b[1] = a[1];  b[2]  = a[2];  b[3]  = a[3];
			b[4] = a[4];  b[5] = a[5];  b[6]  = a[6];  b[7]  = a[7];
			b[8] = a[8];  b[9] = a[9];  b[10] = a[10]; b[11] = a[11];
			b[15] = 1.0;
			return b;
		}

		// Plane quadric (n . x + d)^2 as a symmetric 4x4 matrix.
		inline Mat4 plane_quadric(double nx, double ny, double nz, double d)
		{
			double v[4] = { nx, ny, nz, d };
			Mat4 q = zero4();
			for (int i = 0; i < 4; ++i)
				for (int j = 0; j < 4; ++j)
					q[i*4+j] = v[i]*v[j];
			return q;
		}

		inline void add_to(Mat4& dst, const Mat4& src)
		{
			for (int k = 0; k < 16; ++k) dst[k] += src[k];
		}

		// B^T Q B: pull a pose-space quadric back to rest space.
		inline Mat4 pullback(const Mat4& B, const Mat4& Q)
		{
			double tmp[16];
			for (int i = 0; i < 4; ++i)
				for (int j = 0; j < 4; ++j)
				{
					double s = 0.0;
					for (int k = 0; k < 4; ++k) s += Q[i*4+k] * B[k*4+j];
					tmp[i*4+j] = s;
				}
			Mat4 out = zero4();
			for (int i = 0; i < 4; ++i)
				for (int j = 0; j < 4; ++j)
				{
					double s = 0.0;
					for (int k = 0; k < 4; ++k) s += B[k*4+i] * tmp[k*4+j];
					out[i*4+j] = s;
				}
			return out;
		}

		inline double eval(const Mat4& q, double x, double y, double z)
		{
			double v[4] = { x, y, z, 1.0 };
			double s = 0.0;
			for (int i = 0; i < 4; ++i)
				for (int j = 0; j < 4; ++j)
					s += v[i] * q[i*4+j] * v[j];
			return s;
		}

		inline double det3(double a00, double a01, double a02,
		                   double a10, double a11, double a12,
		                   double a20, double a21, double a22)
		{
			return a00 * (a11*a22 - a12*a21)
			     - a01 * (a10*a22 - a12*a20)
			     + a02 * (a10*a21 - a11*a20);
		}

		// Unique minimizer of the rest-space quadric, when the 3x3 system is
		// non singular.  A singular system is reported as "no minimizer" rather
		// than being inverted.
		inline bool minimizer(const Mat4& q, double out[3])
		{
			double a00 = q[0],  a01 = q[1],  a02 = q[2],  b0 = q[3];
			double a10 = q[4],  a11 = q[5],  a12 = q[6],  b1 = q[7];
			double a20 = q[8],  a21 = q[9],  a22 = q[10], b2 = q[11];

			double scale = 0.0;
			double vals[9] = { a00,a01,a02,a10,a11,a12,a20,a21,a22 };
			for (int i = 0; i < 9; ++i) scale = std::max(scale, std::fabs(vals[i]));
			double det = det3(a00,a01,a02,a10,a11,a12,a20,a21,a22);
			if (!std::isfinite(det)) return false;
			if (scale == 0.0 || std::fabs(det) <= 1e-12 * scale * scale * scale) return false;

			double rx = -b0, ry = -b1, rz = -b2;
			double dx = det3(rx,a01,a02, ry,a11,a12, rz,a21,a22);
			double dy = det3(a00,rx,a02, a10,ry,a12, a20,rz,a22);
			double dz = det3(a00,a01,rx, a10,a11,ry, a20,a21,rz);
			out[0] = dx / det;
			out[1] = dy / det;
			out[2] = dz / det;
			return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
		}

		inline bool lex_less(double ax, double ay, double az,
		                     double bx, double by, double bz)
		{
			if (ax != bx) return ax < bx;
			if (ay != by) return ay < by;
			return az < bz;
		}

		// Internal scratch state for one skinned simplify_mesh call.  It is
		// rebuilt from scratch every call so no state leaks between calls.
		struct SkinState
		{
			int np;    // number of poses
			int nb;    // number of bones
			size_t input_vertex_count;
			double max_disp;
			std::vector<std::vector<std::array<double,12> > > poses; // copy of poses
			std::vector<std::vector<Influence> > orig_weights; // input weights
			std::vector<std::vector<Influence> > cur_weights;  // per current vertex
			std::vector<std::vector<size_t> > sources;          // per current vertex
			std::vector<std::vector<Mat4> > orig_quad;          // [orig vertex][pose]
			std::vector<std::vector<Mat4> > q;                  // [current vertex][pose]
			std::vector<std::vector<std::array<double,12> > > cur_affine; // [vertex][pose]
			std::vector<std::array<double,3> > orig_skinned;    // [vertex*np+pose]

			// Pending result of the last successful plan.
			bool pending;
			std::vector<Influence> pending_weights;
			std::vector<std::array<double,12> > pending_affine; // [pose]
			std::vector<size_t> pending_sources;

			SkinState() : np(0), nb(0), input_vertex_count(0), max_disp(0.0),
			              pending(false) {}
		};
	} // namespace skin_detail
} // namespace Simplify

#endif
