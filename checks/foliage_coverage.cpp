// Coverage preserving mipmap generation review cases.
//
// The cases build RGBA8 2d array textures entirely on the CPU (no GPU), run
// the coverage mode from gli/coverage_mipmaps.hpp and assert the resulting
// bytes, including odd dimensions, alpha threshold quantization boundaries
// and view/window isolation. The legacy linear mipmap path is exercised as
// the compatibility reference.

#include "task_review/check.h"

#include "gli/texture2d_array.hpp"
#include "gli/generate_mipmaps.hpp"
#include "gli/coverage_mipmaps.hpp"

#include <cstdint>
#include <cstdlib>
#include <stdexcept>

namespace
{
	using gli::extent2d;
	using gli::texture2d_array;
	using gli::u8vec4;

	void put(texture2d_array & Texture, int X, int Y, std::size_t Layer, std::size_t Level, u8vec4 const & Texel)
	{
		Texture.store<u8vec4>(extent2d(X, Y), Layer, Level, Texel);
	}

	u8vec4 get(texture2d_array const & Texture, int X, int Y, std::size_t Layer, std::size_t Level)
	{
		return Texture.load<u8vec4>(extent2d(X, Y), Layer, Level);
	}

	unsigned coverage_count(texture2d_array const & Texture, std::size_t Layer, std::size_t Level, unsigned Threshold)
	{
		extent2d const Extent = Texture.extent(Level);
		unsigned Count = 0;
		for(int Y = 0; Y < Extent.y; ++Y)
		for(int X = 0; X < Extent.x; ++X)
		{
			if(get(Texture, X, Y, Layer, Level).a >= Threshold)
				++Count;
		}
		return Count;
	}

	// Independent brute force of the scale selection rule, used to prove the
	// production output follows the finite set s = k / 4096 and its discrete
	// tie breaking (closest to k = 4096, then smaller k).
	int brute_force_k(float const * AverageAlpha, std::size_t TargetCount,
		std::uint64_t BasePass, std::uint64_t BaseCount, unsigned Threshold)
	{
		int BestK = -1;
		std::int64_t BestDifference = 0;
		for(int CandidateK = 0; CandidateK <= 32768; ++CandidateK)
		{
			std::uint64_t Pass = 0;
			for(std::size_t Index = 0; Index < TargetCount; ++Index)
			{
				std::uint8_t const AlphaByte =
					gli::detail::coverage_quantize(AverageAlpha[Index] * CandidateK / 4096.0f);
				if(AlphaByte >= Threshold)
					++Pass;
			}
			std::int64_t const Difference =
				std::llabs(static_cast<std::int64_t>(Pass * BaseCount) - static_cast<std::int64_t>(BasePass * TargetCount));
			if(BestK < 0
				|| Difference < BestDifference
				|| (Difference == BestDifference && (std::abs(CandidateK - 4096) < std::abs(BestK - 4096)
					|| (std::abs(CandidateK - 4096) == std::abs(BestK - 4096) && CandidateK < BestK))))
			{
				BestDifference = Difference;
				BestK = CandidateK;
			}
		}
		return BestK;
	}
}//namespace

// ---------------------------------------------------------------------------
// normal group: two odd sized (5x3) layers with different coverage ratios.
// Transparent texels carry high contrast hidden RGB that must never leak.
// ---------------------------------------------------------------------------
static int normal_odd_layers_coverage()
{
	texture2d_array Texture(gli::FORMAT_RGBA8_UNORM_PACK8, extent2d(5, 3), 2, 3);
	TASK_CHECK(Texture.levels() == 3 && Texture.layers() == 2);
	TASK_CHECK(Texture.extent(1) == extent2d(2, 1) && Texture.extent(2) == extent2d(1, 1));

	for(int Y = 0; Y < 3; ++Y)
	for(int X = 0; X < 5; ++X)
	{
		// Layer 0: checkerboard, 8 opaque texels out of 15, hidden white RGB.
		if((X + Y) % 2 == 0)
			put(Texture, X, Y, 0, 0, u8vec4(200, 160, 120, 255));
		else
			put(Texture, X, Y, 0, 0, u8vec4(255, 255, 255, 0));

		// Layer 1: 12 passing texels out of 15, hidden white RGB on the cutouts.
		std::uint8_t const Alpha = X < 3 ? 200 : (X == 3 ? 160 : 0);
		if(Alpha != 0)
			put(Texture, X, Y, 1, 0, u8vec4(10, 20, 30, Alpha));
		else
			put(Texture, X, Y, 1, 0, u8vec4(255, 255, 255, 0));
	}

	texture2d_array const Result = gli::generate_mipmaps_coverage(Texture, 128);
	TASK_CHECK(Result.format() == gli::FORMAT_RGBA8_UNORM_PACK8);
	TASK_CHECK(Result.layers() == 2 && Result.levels() == 3);

	// Base level is preserved byte for byte, hidden RGB included.
	TASK_CHECK(get(Result, 0, 0, 0, 0) == u8vec4(200, 160, 120, 255));
	TASK_CHECK(get(Result, 1, 0, 0, 0) == u8vec4(255, 255, 255, 0));
	TASK_CHECK(get(Result, 4, 0, 1, 0) == u8vec4(255, 255, 255, 0));
	TASK_CHECK(get(Result, 0, 0, 1, 0) == u8vec4(10, 20, 30, 200));

	// Layer 0: 8/15 base coverage, every generated texel keeps passing.
	TASK_CHECK(coverage_count(Result, 0, 0, 128) == 8);
	TASK_CHECK(coverage_count(Result, 0, 1, 128) == 2);
	TASK_CHECK(coverage_count(Result, 0, 2, 128) == 1);
	TASK_CHECK(get(Result, 0, 0, 0, 1) == u8vec4(200, 160, 120, 136));
	TASK_CHECK(get(Result, 1, 0, 0, 1) == u8vec4(200, 160, 120, 136));
	TASK_CHECK(get(Result, 0, 0, 0, 2) == u8vec4(200, 160, 120, 136));

	// Layer 1: 12/15 base coverage. The 5x3 -> 2x1 step needs scale k = 5022,
	// a real correction away from k = 4096, producing 245 and 128 alpha bytes.
	TASK_CHECK(coverage_count(Result, 1, 0, 128) == 12);
	TASK_CHECK(coverage_count(Result, 1, 1, 128) == 2);
	TASK_CHECK(coverage_count(Result, 1, 2, 128) == 1);
	TASK_CHECK(get(Result, 0, 0, 1, 1) == u8vec4(10, 20, 30, 245));
	TASK_CHECK(get(Result, 1, 0, 1, 1) == u8vec4(10, 20, 30, 128));
	// The 1x1 level is built from the uncorrected float averages, so its
	// alpha is 152 rather than the 187 a byte-feedback chain would produce.
	TASK_CHECK(get(Result, 0, 0, 1, 2) == u8vec4(10, 20, 30, 152));

	// Layers are corrected independently: the two chains hold different bytes.
	TASK_CHECK(get(Result, 0, 0, 0, 1).a != get(Result, 0, 0, 1, 1).a);

	// Hidden white RGB of transparent texels never reaches an opaque output.
	for(std::size_t Level = 1; Level < 3; ++Level)
	{
		extent2d const Extent = Result.extent(Level);
		for(std::size_t Layer = 0; Layer < 2; ++Layer)
		for(int Y = 0; Y < Extent.y; ++Y)
		for(int X = 0; X < Extent.x; ++X)
		{
			u8vec4 const Texel = get(Result, X, Y, Layer, Level);
			TASK_CHECK(Texel.a != 0 || (Texel.r == 0 && Texel.g == 0 && Texel.b == 0));
		}
	}
	return 0;
}

// ---------------------------------------------------------------------------
// boundary group: 2x2 alpha [255,127,127,127] at threshold 128. The single
// 1x1 texel must fail the test using the largest usable k, never landing on
// the value that crosses the quantization boundary.
// ---------------------------------------------------------------------------
static int boundary_two_by_two_quantization()
{
	texture2d_array Texture(gli::FORMAT_RGBA8_UNORM_PACK8, extent2d(2, 2), 1, 2);
	put(Texture, 0, 0, 0, 0, u8vec4(255, 0, 0, 255));
	put(Texture, 1, 0, 0, 0, u8vec4(0, 255, 0, 127));
	put(Texture, 0, 1, 0, 0, u8vec4(0, 0, 255, 127));
	put(Texture, 1, 1, 0, 0, u8vec4(255, 255, 0, 127));

	texture2d_array const Result = gli::generate_mipmaps_coverage(Texture, 128);
	TASK_CHECK(Result.extent(1) == extent2d(1, 1));

	// Base coverage is 1/4; with one destination texel, failing (coverage 0)
	// is strictly closer than passing (coverage 1).
	u8vec4 const Out = get(Result, 0, 0, 0, 1);
	TASK_CHECK(Out == u8vec4(153, 102, 51, 127));
	TASK_CHECK(Out.a < 128);

	// Brute force the same discrete rule: every failing scale ties on the
	// coverage difference, so the one closest to k = 4096 wins, which is
	// k = 3284. k = 3285 already quantizes to 128 and would cross the test.
	float const AverageAlpha = (255.0f + 127.0f + 127.0f + 127.0f) / (4.0f * 255.0f);
	int const SelectedK = brute_force_k(&AverageAlpha, 1, 1, 4, 128);
	TASK_CHECK(SelectedK == 3284);
	TASK_CHECK(gli::detail::coverage_quantize(AverageAlpha * 3284.0f / 4096.0f) == 127);
	TASK_CHECK(gli::detail::coverage_quantize(AverageAlpha * 3285.0f / 4096.0f) == 128);

	// Without any scale the averaged alpha byte (159) would pass the test.
	TASK_CHECK(gli::detail::coverage_quantize(AverageAlpha) == 159);

	// The legacy linear path corner samples texel (0,0), keeps alpha 255 and
	// therefore passes the alpha test where the coverage mode must fail.
	texture2d_array const Legacy = gli::generate_mipmaps(Texture, gli::FILTER_LINEAR);
	u8vec4 const LegacyOut = get(Legacy, 0, 0, 0, 1);
	TASK_CHECK(LegacyOut == u8vec4(255, 0, 0, 255));
	TASK_CHECK(LegacyOut.a >= 128 && Out.a < 128);
	return 0;
}

// Threshold extremes plus zero alpha hidden colors at a thin edge.
static int boundary_threshold_extremes()
{
	// Threshold 255: only one of four texels passes; the averaged texel must
	// stay below 255 even though its averaged alpha (254/255) is very high.
	texture2d_array Strict(gli::FORMAT_RGBA8_UNORM_PACK8, extent2d(2, 2), 1, 2);
	put(Strict, 0, 0, 0, 0, u8vec4(1, 2, 3, 255));
	put(Strict, 1, 0, 0, 0, u8vec4(4, 5, 6, 254));
	put(Strict, 0, 1, 0, 0, u8vec4(7, 8, 9, 254));
	put(Strict, 1, 1, 0, 0, u8vec4(10, 11, 12, 254));
	texture2d_array const StrictResult = gli::generate_mipmaps_coverage(Strict, 255);
	TASK_CHECK(coverage_count(StrictResult, 0, 0, 255) == 1);
	TASK_CHECK(coverage_count(StrictResult, 0, 1, 255) == 0);
	TASK_CHECK(get(StrictResult, 0, 0, 0, 1) == u8vec4(5, 6, 7, 254));

	// Threshold 1 with a single nearly invisible texel: the three fully
	// transparent texels carry saturated hidden RGB that must be dropped.
	texture2d_array Hidden(gli::FORMAT_RGBA8_UNORM_PACK8, extent2d(2, 2), 1, 2);
	put(Hidden, 0, 0, 0, 0, u8vec4(255, 0, 0, 1));
	put(Hidden, 1, 0, 0, 0, u8vec4(0, 255, 0, 0));
	put(Hidden, 0, 1, 0, 0, u8vec4(0, 0, 255, 0));
	put(Hidden, 1, 1, 0, 0, u8vec4(255, 255, 255, 0));
	texture2d_array const HiddenResult = gli::generate_mipmaps_coverage(Hidden, 1);
	TASK_CHECK(get(HiddenResult, 0, 0, 0, 1) == u8vec4(0, 0, 0, 0));
	TASK_CHECK(coverage_count(HiddenResult, 0, 1, 1) == 0);
	return 0;
}

// ---------------------------------------------------------------------------
// compatibility group
// ---------------------------------------------------------------------------

// Same texture object and render format, legacy and coverage mode compared.
static int compatibility_legacy_contrast()
{
	texture2d_array Hidden(gli::FORMAT_RGBA8_UNORM_PACK8, extent2d(2, 2), 1, 2);
	put(Hidden, 0, 0, 0, 0, u8vec4(255, 0, 0, 1));
	put(Hidden, 1, 0, 0, 0, u8vec4(0, 255, 0, 0));
	put(Hidden, 0, 1, 0, 0, u8vec4(0, 0, 255, 0));
	put(Hidden, 1, 1, 0, 0, u8vec4(255, 255, 255, 0));

	texture2d_array const Legacy = gli::generate_mipmaps(Hidden, gli::FILTER_LINEAR);
	texture2d_array const Coverage = gli::generate_mipmaps_coverage(Hidden, 1);

	TASK_CHECK(Legacy.format() == Coverage.format());
	TASK_CHECK(Legacy.levels() == Coverage.levels() && Legacy.layers() == Coverage.layers());

	// Legacy corner sampling keeps texel (0,0): hidden red survives and the
	// alpha test passes; the coverage mode zeroes the whole output instead.
	TASK_CHECK(get(Legacy, 0, 0, 0, 1) == u8vec4(255, 0, 0, 1));
	TASK_CHECK(get(Coverage, 0, 0, 0, 1) == u8vec4(0, 0, 0, 0));
	TASK_CHECK(get(Legacy, 0, 0, 0, 1) != get(Coverage, 0, 0, 0, 1));
	return 0;
}

// Unsupported formats and invalid thresholds are reported, not asserted away.
static int compatibility_unsupported_format()
{
	texture2d_array const R8(gli::FORMAT_R8_UNORM_PACK8, extent2d(2, 2), 1, 2);
	bool Threw = false;
	try
	{
		gli::generate_mipmaps_coverage(R8, 128);
	}
	catch(std::runtime_error const &)
	{
		Threw = true;
	}
	TASK_CHECK(Threw);

	texture2d_array const Rgba8(gli::FORMAT_RGBA8_UNORM_PACK8, extent2d(2, 2), 1, 2);
	bool ThrewZero = false;
	bool ThrewLarge = false;
	try
	{
		gli::generate_mipmaps_coverage(Rgba8, 0);
	}
	catch(std::runtime_error const &)
	{
		ThrewZero = true;
	}
	try
	{
		gli::generate_mipmaps_coverage(Rgba8, 256);
	}
	catch(std::runtime_error const &)
	{
		ThrewLarge = true;
	}
	TASK_CHECK(ThrewZero && ThrewLarge);

	// A valid call on the same format still succeeds.
	texture2d_array const Ok = gli::generate_mipmaps_coverage(Rgba8, 128);
	TASK_CHECK(!Ok.empty() && Ok.format() == gli::FORMAT_RGBA8_UNORM_PACK8);
	return 0;
}

// A layer/level subview shares the source storage: untouched layers, levels
// outside the window and the source itself must all be preserved.
static int compatibility_window_isolation()
{
	texture2d_array Texture(gli::FORMAT_RGBA8_UNORM_PACK8, extent2d(4, 2), 3, 3);
	for(std::size_t Layer = 0; Layer < 3; ++Layer)
	for(std::size_t Level = 1; Level < 3; ++Level)
		Texture.clear<u8vec4>(Layer, 0, Level, u8vec4(9, 9, 9, 9));

	for(int Y = 0; Y < 2; ++Y)
	for(int X = 0; X < 4; ++X)
	{
		put(Texture, X, Y, 0, 0, (X + Y) % 2 == 0 ? u8vec4(10, 20, 30, 255) : u8vec4(255, 255, 255, 0));
		put(Texture, X, Y, 1, 0, u8vec4(40, 80, 120, 200));
		put(Texture, X, Y, 2, 0, u8vec4(255, 0, 255, 0));
	}

	// Window: storage layer 1 only, storage levels 1..2.
	texture2d_array const Window(Texture, 1, 1, 1, 2);
	TASK_CHECK(Window.layers() == 1 && Window.levels() == 2);
	TASK_CHECK(Window.extent(0) == extent2d(2, 1) && Window.extent(1) == extent2d(1, 1));

	// Seed the window base level (storage level 1 of layer 1).
	put(Texture, 0, 0, 1, 1, u8vec4(40, 80, 120, 200));
	put(Texture, 1, 0, 1, 1, u8vec4(40, 80, 120, 200));

	texture2d_array const Result = gli::generate_mipmaps_coverage(Window, 128);

	// The window base level is preserved, the next level is regenerated.
	TASK_CHECK(get(Result, 0, 0, 0, 0) == u8vec4(40, 80, 120, 200));
	TASK_CHECK(get(Result, 1, 0, 0, 0) == u8vec4(40, 80, 120, 200));
	TASK_CHECK(get(Result, 0, 0, 0, 1) == u8vec4(40, 80, 120, 200));
	TASK_CHECK(coverage_count(Result, 0, 1, 128) == 1);

	// The shared source storage is untouched, including unselected layers,
	// levels outside the window and hidden RGB behind zero alpha.
	TASK_CHECK(get(Texture, 0, 0, 0, 1) == u8vec4(9, 9, 9, 9));
	TASK_CHECK(get(Texture, 0, 0, 2, 2) == u8vec4(9, 9, 9, 9));
	TASK_CHECK(get(Texture, 0, 0, 1, 1) == u8vec4(40, 80, 120, 200));
	TASK_CHECK(get(Texture, 0, 0, 2, 0) == u8vec4(255, 0, 255, 0));
	TASK_CHECK(get(Texture, 0, 0, 0, 0) == u8vec4(10, 20, 30, 255));
	return 0;
}

// Generation may start from a non-zero mip level of the shared storage.
static int compatibility_nonzero_base_level()
{
	texture2d_array Texture(gli::FORMAT_RGBA8_UNORM_PACK8, extent2d(4, 2), 1, 3);
	Texture.clear<u8vec4>(0, 0, 0, u8vec4(7, 7, 7, 7));
	Texture.clear<u8vec4>(0, 0, 2, u8vec4(9, 9, 9, 9));

	// Storage level 1 is a 2x1 checkerboard window, two passing of four.
	put(Texture, 0, 0, 0, 1, u8vec4(10, 20, 30, 255));
	put(Texture, 1, 0, 0, 1, u8vec4(255, 255, 255, 0));

	texture2d_array const Window(Texture, 0, 0, 1, 2);
	TASK_CHECK(Window.levels() == 2 && Window.extent(0) == extent2d(2, 1));

	texture2d_array const Result = gli::generate_mipmaps_coverage(Window, 128);

	// Window base preserved, generated 1x1 texel keeps the 2/4 coverage alive.
	TASK_CHECK(get(Result, 0, 0, 0, 0) == u8vec4(10, 20, 30, 255));
	TASK_CHECK(get(Result, 1, 0, 0, 0) == u8vec4(255, 255, 255, 0));
	TASK_CHECK(get(Result, 0, 0, 0, 1) == u8vec4(10, 20, 30, 128));
	TASK_CHECK(coverage_count(Result, 0, 1, 128) == 1);

	// Levels outside the window remain in the shared source storage.
	TASK_CHECK(get(Texture, 0, 0, 0, 0) == u8vec4(7, 7, 7, 7));
	TASK_CHECK(get(Texture, 0, 0, 0, 2) == u8vec4(9, 9, 9, 9));
	return 0;
}

extern "C" const struct task_case task_cases[] = {
	{"normal", "odd_layers_coverage", normal_odd_layers_coverage},
	{"boundary", "two_by_two_quantization", boundary_two_by_two_quantization},
	{"boundary", "threshold_extremes", boundary_threshold_extremes},
	{"compatibility", "legacy_contrast", compatibility_legacy_contrast},
	{"compatibility", "unsupported_format", compatibility_unsupported_format},
	{"compatibility", "window_isolation", compatibility_window_isolation},
	{"compatibility", "nonzero_base_level", compatibility_nonzero_base_level},
};

extern "C" const std::size_t task_case_count =
	sizeof(task_cases) / sizeof(task_cases[0]);
