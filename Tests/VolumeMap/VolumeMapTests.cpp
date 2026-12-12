#include "SPlisHSPlasH/Common.h"

#define CATCH_CONFIG_MAIN

#include "catch.hpp"
#include "SPlisHSPlasH/Utilities/VolumeMapQuadrature.h"

#include "Discregrid/All"

#include <cmath>

using namespace SPH;

namespace
{
	// Builds a cubic Lagrange grid whose field 0 is the signed distance to a
	// plane (positive on the fluid side, negative inside the solid), matching
	// the inverted-map convention used for container walls.
	Discregrid::CubicLagrangeDiscreteGrid makePlaneGrid(const double supportRadius,
		const double planeDistance)
	{
		const double extent = 3.0 * supportRadius;
		Eigen::AlignedBox3d domain;
		domain.min() = Eigen::Vector3d::Constant(-extent);
		domain.max() = Eigen::Vector3d::Constant(extent);
		Discregrid::CubicLagrangeDiscreteGrid grid(domain, { 12u, 12u, 12u });

		// Solid occupies z <= -planeDistance; SDF is d(x) = z + planeDistance.
		grid.addFunction([planeDistance](Eigen::Vector3d const& p) { return p.z() + planeDistance; }, false);
		return grid;
	}

	double ballVolume(double const r)
	{
		return 4.0 / 3.0 * M_PI * r * r * r;
	}
}

TEST_CASE("VolumeMapQuadrature zoning", "[volume_map]")
{
	constexpr double R = 0.1;

	SECTION("deep inside the solid returns the exact ball volume")
	{
		auto grid = makePlaneGrid(R, -2.0 * R);
		const double v = VolumeMapQuadrature::boundaryVolume(grid, Eigen::Vector3d::Zero(), R);
		REQUIRE(v == Approx(ballVolume(R)).epsilon(1.0e-12));
	}

	SECTION("far outside returns zero")
	{
		auto grid = makePlaneGrid(R, 3.0 * R);
		const double v = VolumeMapQuadrature::boundaryVolume(grid, Eigen::Vector3d::Zero(), R);
		REQUIRE(v == Approx(0.0).margin(1.0e-15));
	}
}

TEST_CASE("VolumeMapQuadrature planar wall accuracy", "[volume_map]")
{
	constexpr double R = 0.1;
	const double ball = ballVolume(R);

	// Boundary volume must be monotonic and within the physical bounds.
	double previous = ball;
	for (int i = -9; i <= 9; ++i)
	{
		const double d = i * 0.1 * R;
		auto grid = makePlaneGrid(R, d);
		const double v = VolumeMapQuadrature::boundaryVolume(grid, Eigen::Vector3d::Zero(), R);

		REQUIRE(v >= 0.0);
		REQUIRE(v <= Approx(ball).margin(1.0e-6));
		REQUIRE(v <= Approx(previous).margin(1.0e-5));
		previous = v;
	}

	SECTION("a node one support radius outside the wall is far below full volume")
	{
		auto grid = makePlaneGrid(R, R);
		const double v = VolumeMapQuadrature::boundaryVolume(grid, Eigen::Vector3d::Zero(), R);
		REQUIRE(v < 0.35 * ball);
		REQUIRE(v > 0.0);
	}

	SECTION("results are scale invariant under a uniform length rescale")
	{
		const double R2 = 0.025;
		auto gridA = makePlaneGrid(R, 0.3 * R);
		auto gridB = makePlaneGrid(R2, 0.3 * R2);
		const double va = VolumeMapQuadrature::boundaryVolume(gridA, Eigen::Vector3d::Zero(), R) / ballVolume(R);
		const double vb = VolumeMapQuadrature::boundaryVolume(gridB, Eigen::Vector3d::Zero(), R2) / ballVolume(R2);
		REQUIRE(va == Approx(vb).epsilon(1.0e-6));
	}
}
