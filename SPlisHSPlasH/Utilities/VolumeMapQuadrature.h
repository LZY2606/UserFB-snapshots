#ifndef __VolumeMapQuadrature_h__
#define __VolumeMapQuadrature_h__

#include "SPlisHSPlasH/Common.h"
#include <Eigen/Dense>
#include <vector>

namespace Discregrid
{
	class CubicLagrangeDiscreteGrid;
}

namespace SPH
{
	/** \brief Fast, geometry-independent computation of the boundary volume
	* stored in a volume map (Bender et al. 2019).
	*
	* The boundary volume of a node at position x is the integral over its
	* kernel ball of the solid indicator and the kernel-weighted transition
	* region. The previous implementation evaluated a 32^3 tensor-product
	* Gauss rule for every grid node (including nodes far inside the solid),
	* which is slow and systematically overestimates the full volume because
	* the discontinuous solid indicator is not resolved by the rule.
	*
	* This implementation integrates in spherical coordinates about x:
	*  - Nodes deeper than one support radius inside the solid return the
	*    analytic kernel-ball volume exactly; nodes farther than two support
	*    radii outside return zero.
	*  - For nodes in the boundary band, each ray of a Fibonacci sphere is
	*    split at the roots of the signed distance field, so the solid
	*    indicator never jumps inside a quadrature cell. Inside segments are
	*    integrated analytically (r^3/3), outside segments with a radial
	*    Gauss-Legendre rule on the smooth kernel-weighted distance.
	* The scheme works for arbitrary triangle meshes (planes, edges, corners,
	* convex and concave geometry) because it only queries the same SDF field
	* that is already stored in the map.
	*/
	class VolumeMapQuadrature
	{
	public:
		/** Number of ray directions (equal solid angle Fibonacci sphere).
		* 200 directions are sufficient for both planar walls and curved
		* obstacle surfaces once each ray is split at its SDF roots. The
		* Fibonacci sphere is not monotonic in the direction count, so the
		* count was chosen from a measured worst-case error sweep rather than
		* maximized. */
		static constexpr unsigned int NumDirections = 200u;
		/** Number of uniform ray subintervals searched for SDF roots.
		* Four subintervals reliably isolate roots along curved SDF rays. */
		static constexpr unsigned int NumRaySubintervals = 4u;
		/** Bisection iterations used to isolate an SDF root. */
		static constexpr unsigned int NumBisections = 24u;
		/** Radial Gauss-Legendre order per smooth segment. */
		static constexpr unsigned int RadialGaussOrder = 12u;

		/** Compute the boundary volume at grid node @p x.
		* @param grid discrete grid whose field 0 is the signed distance field
		* @param x node position in the local frame of the grid
		* @param supportRadius kernel support radius
		*/
		static double boundaryVolume(Discregrid::CubicLagrangeDiscreteGrid const& grid,
			Eigen::Vector3d const& x, double supportRadius);

	private:
		/** Unit directions of the Fibonacci sphere (created once). */
		static const std::vector<Eigen::Vector3d>& directions();
	};
}

#endif
