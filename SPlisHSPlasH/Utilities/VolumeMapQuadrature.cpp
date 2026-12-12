#include "VolumeMapQuadrature.h"

#include "Discregrid/All"

#include <cmath>
#include <limits>

using namespace Eigen;

namespace SPH
{
	namespace
	{
		// Gauss-Legendre rule of order 12 on [-1, 1].
		constexpr unsigned int RadialOrder = VolumeMapQuadrature::RadialGaussOrder;
		const double RadialNodes[RadialOrder] = {
			-0.9815606342467192, -0.9041172563704749, -0.7699026741943047, -0.5873179542866175,
			-0.3678314989981802, -0.1252334085861853,  0.1252334085861853,  0.3678314989981802,
			 0.5873179542866175,  0.7699026741943047,  0.9041172563704749,  0.9815606342467192
		};
		const double RadialWeights[RadialOrder] = {
			0.0471753363865118, 0.1069393259953184, 0.1600783285433462, 0.2031674267230659,
			0.2334925365383548, 0.2491470458134028, 0.2491470458134028, 0.2334925365383548,
			0.2031674267230659, 0.1600783285433462, 0.1069393259953184, 0.0471753363865118
		};

		// Cubic spline weight normalized by its value at the center, matching
		// CubicKernel::W / CubicKernel::W_zero with smoothing length h = R/2.
		// Implemented directly from the kernel polynomial so the result does not
		// depend on the global kernel initialization state.
		double normalizedKernel(double dist, double supportRadius)
		{
			if (dist <= 0.0)
				return 1.0;
			const double q = 2.0 * dist / supportRadius;
			if (q >= 2.0)
				return 0.0;
			if (q <= 1.0)
				return 1.0 - 1.5 * q * q + 0.75 * q * q * q;
			const double f = 2.0 - q;
			return 0.25 * f * f * f;
		}
	}

	const std::vector<Vector3d>& VolumeMapQuadrature::directions()
	{
		static const std::vector<Vector3d> dirs = [] {
			std::vector<Vector3d> d;
			d.reserve(NumDirections);
			const double goldenAngle = M_PI * (3.0 - std::sqrt(5.0));
			for (unsigned int i = 0; i < NumDirections; ++i)
			{
				const double z = 1.0 - 2.0 * (i + 0.5) / NumDirections;
				const double r = std::sqrt(std::max(0.0, 1.0 - z * z));
				const double angle = goldenAngle * i;
				d.emplace_back(r * std::cos(angle), r * std::sin(angle), z);
			}
			return d;
		}();
		return dirs;
	}

	double VolumeMapQuadrature::boundaryVolume(Discregrid::CubicLagrangeDiscreteGrid const& grid,
		Vector3d const& x, double const supportRadius)
	{
		const double distX = grid.interpolate(0u, x);

		// Analytic zoning: nothing to integrate far outside or deep inside.
		if (distX > 2.0 * supportRadius)
			return 0.0;
		const double ballVolume = 4.0 / 3.0 * M_PI * supportRadius * supportRadius * supportRadius;
		if (distX <= -supportRadius)
			return ballVolume;

		const auto& domain = grid.domain();
		// Samples are clipped to the grid domain so that rays leaving the domain
		// see a constant distance instead of an invalid value.
		auto signedDistance = [&](Vector3d const& p) -> double
		{
			const Vector3d q = p.cwiseMax(domain.min()).cwiseMin(domain.max());
			return grid.interpolate(0u, q);
		};

		const auto& dirs = directions();
		const double solidAngle = 4.0 * M_PI / NumDirections;
		constexpr unsigned int M = NumRaySubintervals;
		const double invMax = std::numeric_limits<double>::max();

		double total = 0.0;
		for (Vector3d const& u : dirs)
		{
			// Sample the SDF along the ray and locate all sign changes.
			double sd[M + 1];
			for (unsigned int s = 0; s <= M; ++s)
			{
				const double r = supportRadius * static_cast<double>(s) / M;
				sd[s] = signedDistance(x + r * u);
				if (sd[s] == invMax)
					sd[s] = 2.0 * supportRadius;
			}

			double roots[M];
			unsigned int nRoots = 0;
			for (unsigned int s = 0; s < M; ++s)
			{
				const bool insideA = sd[s] <= 0.0;
				const bool insideB = sd[s + 1] <= 0.0;
				if (insideA == insideB)
					continue;
				double a = supportRadius * static_cast<double>(s) / M;
				double b = supportRadius * static_cast<double>(s + 1) / M;
				double fa = sd[s];
				for (unsigned int it = 0; it < NumBisections; ++it)
				{
					const double m = 0.5 * (a + b);
					const double fm = signedDistance(x + m * u);
					if ((fm <= 0.0) == (fa <= 0.0))
					{
						a = m;
						fa = fm;
					}
					else
					{
						b = m;
					}
				}
				const double root = 0.5 * (a + b);
				if (nRoots == 0 || root - roots[nRoots - 1] > 1.0e-12 * supportRadius)
					roots[nRoots++] = root;
			}

			// Walk the ray segments; inside segments are analytic, outside
			// segments are smooth in the SDF and use radial Gauss integration.
			double prev = 0.0;
			bool inside = sd[0] <= 0.0;
			double rayVolume = 0.0;
			for (unsigned int k = 0; k <= nRoots; ++k)
			{
				const double next = (k < nRoots) ? roots[k] : supportRadius;
				if (next > prev)
				{
					if (inside)
					{
						// integral of r^2 over [prev, next]
						rayVolume += (next * next * next - prev * prev * prev) / 3.0;
					}
					else
					{
						const double half = 0.5 * (next - prev);
						const double mid = 0.5 * (next + prev);
						double weighted = 0.0;
						for (unsigned int g = 0; g < RadialOrder; ++g)
						{
							const double r = mid + half * RadialNodes[g];
							double d = signedDistance(x + r * u);
							if (d == invMax)
								d = 2.0 * supportRadius;
							if (0.0 < d && d < supportRadius)
								weighted += RadialWeights[g] * r * r * normalizedKernel(d, supportRadius);
						}
						rayVolume += half * weighted;
					}
				}
				prev = next;
				inside = !inside;
			}
			total += rayVolume;
		}
		return solidAngle * total;
	}
}
