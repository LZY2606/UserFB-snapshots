// Standalone inspector for .cdm volume map caches (not part of the main build).
#include <Discregrid/All>
#include <Eigen/Dense>
#include <iostream>
#include <iomanip>
#include <limits>

int main(int argc, char** argv)
{
	if (argc < 2)
	{
		std::cerr << "usage: inspect_cdm file.cdm [supportRadius]\n";
		return 1;
	}
	const double supportRadius = argc >= 3 ? std::stod(argv[2]) : 0.1;

	Discregrid::CubicLagrangeDiscreteGrid grid(argv[1]);
	const double ballVol = 4.0 / 3.0 * M_PI * supportRadius * supportRadius * supportRadius;

	std::cout << std::setprecision(8);
	std::cout << "kernel ball volume (4/3 pi R^3) = " << ballVol << "\n\n";
	std::cout << "probe along +x through the wall at x=1 (inverted box => solid outside)\n";
	std::cout << "x\tdist(field0)\tvol(field1)\n";
	for (int i = 0; i <= 30; ++i)
	{
		const double x = 0.80 + i * 0.02;
		const Eigen::Vector3d p(x, 0.35, 0.0);
		const double d = grid.interpolate(0u, p);
		const double v = grid.interpolate(1u, p);
		std::cout << x << "\t" << d << "\t"
		          << (v == std::numeric_limits<double>::max() ? std::numeric_limits<double>::quiet_NaN() : v) << "\n";
	}

	// deep inside solid, several points
	std::cout << "\ndeep-solid probes (expect full volume)\n";
	for (const auto& p : { Eigen::Vector3d(1.3, 0.35, 0.0), Eigen::Vector3d(0.0, 1.2, 0.0),
	                       Eigen::Vector3d(-1.25, 0.35, 0.9) })
	{
		const double d = grid.interpolate(0u, p);
		const double v = grid.interpolate(1u, p);
		std::cout << p.transpose() << "  dist=" << d << "  vol=" << v
		          << "  vol/ballVol=" << (v / ballVol) << "\n";
	}
	return 0;
}
