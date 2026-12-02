/// @brief Coverage preserving mipmap generation for 2d array textures.
/// @file gli/coverage_mipmaps.hpp
///
/// Ordinary mipmap generation lets small alpha cutout leaves pop in and out
/// between levels, and hidden RGB of fully transparent texels can bleed into
/// the silhouette once the image is shrunk. This file adds an explicit
/// coverage mode to mipmap generation: every generated level picks, per layer
/// and per level, a single alpha scale from a finite set so that the level's
/// alpha-test coverage, measured against a fixed alpha reference threshold,
/// stays as close as possible to the coverage of that layer's base level.
///
/// The downsampling itself is a linear-space area average using premultiplied
/// alpha. Target pixel i covers source axis interval
/// [i * source / target, (i + 1) * source / target), so odd dimensions still
/// account for the whole outer edge. Each level is generated from the
/// floating point area average of the previous level bytes before any
/// coverage correction is applied.

#pragma once

#include "texture2d_array.hpp"
#include "format.hpp"
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace gli
{
	/// Generate a mipmap chain whose alpha tested coverage follows the base
	/// level coverage of each layer.
	///
	/// @param Texture Source 2d array texture, may be a view covering only a
	/// subset of layers and levels. Only RGBA8 unorm textures are supported.
	/// @param AlphaThreshold Alpha reference value in [1, 255]; a texel passes
	/// when its alpha byte is greater than or equal to the threshold.
	///
	/// The source texture, the levels outside of the view window and layers
	/// not selected by a view are left untouched; a new texture object using
	/// the same render format is returned. Unsupported formats and invalid
	/// thresholds are reported through std::runtime_error.
	inline texture2d_array generate_mipmaps_coverage(
		texture2d_array const & Texture, unsigned AlphaThreshold);

	namespace detail
	{
		// Quantize a linear [0, 1] value to a byte using floor(255 * v + 0.5).
		inline std::uint8_t coverage_quantize(double Value)
		{
			if(Value < 0.0)
				Value = 0.0;
			if(Value > 1.0)
				Value = 1.0;
			return static_cast<std::uint8_t>(std::floor(Value * 255.0 + 0.5));
		}

		// One texel kept as uncorrected premultiplied linear floats. The alpha
		// component is the plain (unpremultiplied) averaged coverage value.
		// Double precision is retained across the whole chain so quantization
		// boundaries are not perturbed by intermediate float truncation.
		struct coverage_pixel
		{
			double PremultipliedR;
			double PremultipliedG;
			double PremultipliedB;
			double Alpha;
		};

		// Area average of one target texel from a premultiplied float level.
		// Source stores premultiplied RGBA, so averaging its components keeps
		// the premultiplication consistent across the whole chain. Integer
		// exact coverage intervals on each axis give target pixel i coverage
		// [i * source / target, (i + 1) * source / target).
		inline coverage_pixel coverage_area_average(
			std::vector<coverage_pixel> const & Source, int SourceWidth, int SourceHeight,
			int TargetX, int TargetY, int TargetWidth, int TargetHeight)
		{
			// Integer exact coverage intervals on each axis: target pixel i
			// covers [i * source / target, (i + 1) * source / target).
			int const StartX = TargetX * SourceWidth;
			int const EndX = (TargetX + 1) * SourceWidth;
			int const StartY = TargetY * SourceHeight;
			int const EndY = (TargetY + 1) * SourceHeight;

			double AccumR = 0.0;
			double AccumG = 0.0;
			double AccumB = 0.0;
			double AccumA = 0.0;
			std::int64_t WeightSum = 0;

			for(int SourceY = StartY / TargetHeight; SourceY <= (EndY - 1) / TargetHeight; ++SourceY)
			{
				int const CoverY = EndY < (SourceY + 1) * TargetHeight ? EndY : (SourceY + 1) * TargetHeight;
				int const BeginY = StartY > SourceY * TargetHeight ? StartY : SourceY * TargetHeight;
				int const LengthY = CoverY - BeginY;
				if(LengthY <= 0)
					continue;

				for(int SourceX = StartX / TargetWidth; SourceX <= (EndX - 1) / TargetWidth; ++SourceX)
				{
					int const CoverX = EndX < (SourceX + 1) * TargetWidth ? EndX : (SourceX + 1) * TargetWidth;
					int const BeginX = StartX > SourceX * TargetWidth ? StartX : SourceX * TargetWidth;
					int const LengthX = CoverX - BeginX;
					if(LengthX <= 0)
						continue;

					std::int64_t const Weight = static_cast<std::int64_t>(LengthX) * LengthY;
					WeightSum += Weight;

					coverage_pixel const & Pixel = Source[SourceY * SourceWidth + SourceX];
					AccumR += static_cast<double>(Pixel.PremultipliedR) * Weight;
					AccumG += static_cast<double>(Pixel.PremultipliedG) * Weight;
					AccumB += static_cast<double>(Pixel.PremultipliedB) * Weight;
					AccumA += static_cast<double>(Pixel.Alpha) * Weight;
				}
			}

			coverage_pixel Result;
			Result.PremultipliedR = AccumR / WeightSum;
			Result.PremultipliedG = AccumG / WeightSum;
			Result.PremultipliedB = AccumB / WeightSum;
			Result.Alpha = AccumA / WeightSum;
			GLI_ASSERT(WeightSum == static_cast<std::int64_t>(SourceWidth) * SourceHeight);
			return Result;
		}

		// Choose one alpha scale s = k / 4096, k in [0, 32768], per level and
		// layer. Ties on the coverage difference resolve towards k closest to
		// 4096, then towards the smaller k. The comparison is carried out on
		// integer coverage counts so it is independent of floating point.
		inline int coverage_select_scale(
			std::vector<coverage_pixel> const & Average,
			std::uint64_t BasePass, std::uint64_t BaseCount,
			unsigned AlphaThreshold)
		{
			std::uint64_t const TargetCount = static_cast<std::uint64_t>(Average.size());
			std::uint64_t BestDifference = 0;
			int BestK = -1;

			for(int CandidateK = 0; CandidateK <= 32768; ++CandidateK)
			{
				double const Scale = static_cast<double>(CandidateK) / 4096.0;
				std::uint64_t Pass = 0;
				for(std::size_t PixelIndex = 0; PixelIndex < Average.size(); ++PixelIndex)
				{
					std::uint8_t const AlphaByte = coverage_quantize(Average[PixelIndex].Alpha * Scale);
					if(AlphaByte >= AlphaThreshold)
						++Pass;
				}

				// |Pass / TargetCount - BasePass / BaseCount|, numerator only.
				std::uint64_t const PassWeighted = Pass * BaseCount;
				std::uint64_t const TargetWeighted = BasePass * TargetCount;
				std::uint64_t const Difference =
					PassWeighted >= TargetWeighted ? PassWeighted - TargetWeighted : TargetWeighted - PassWeighted;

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
	}//namespace detail

	inline texture2d_array generate_mipmaps_coverage(
		texture2d_array const & Texture, unsigned AlphaThreshold)
	{
		if(Texture.empty())
			throw std::runtime_error("generate_mipmaps_coverage: texture is empty");
		if(Texture.target() != TARGET_2D_ARRAY)
			throw std::runtime_error("generate_mipmaps_coverage: only 2d texture arrays are supported");
		if(Texture.format() != FORMAT_RGBA8_UNORM_PACK8)
			throw std::runtime_error("generate_mipmaps_coverage: only FORMAT_RGBA8_UNORM_PACK8 is supported");
		if(AlphaThreshold < 1 || AlphaThreshold > 255)
			throw std::runtime_error("generate_mipmaps_coverage: alpha threshold must be in [1, 255]");

		texture2d_array::size_type const Layers = Texture.layers();
		texture2d_array::size_type const Levels = Texture.levels();
		extent2d const BaseExtent = Texture.extent(0);

		// New texture object, same storage format and level layout; every
		// existing byte is preserved before coverage correction runs.
		texture2d_array Result(Texture.format(), BaseExtent, Layers, Levels);
		for(texture2d_array::size_type Layer = 0; Layer < Layers; ++Layer)
		for(texture2d_array::size_type Level = 0; Level < Levels; ++Level)
		{
			GLI_ASSERT(Result.size(Level) == Texture.size(Level));
			std::memcpy(
				Result.data(Layer, 0, Level),
				Texture.data(Layer, 0, Level),
				Texture.size(Level));
		}

		for(texture2d_array::size_type Layer = 0; Layer < Layers; ++Layer)
		{
			extent2d const LayerExtent = Result.extent(0);
			std::uint64_t BasePass = 0;
			std::uint64_t const BaseCount = static_cast<std::uint64_t>(LayerExtent.x) * LayerExtent.y;
			for(int Y = 0; Y < LayerExtent.y; ++Y)
			for(int X = 0; X < LayerExtent.x; ++X)
			{
				u8vec4 const Texel = Result.load<u8vec4>(extent2d(X, Y), Layer, 0);
				if(Texel.a >= AlphaThreshold)
					++BasePass;
			}

			// Uncorrected premultiplied float level feeding the next
			// downsample. Level 0 is derived once from the straight RGBA8 base.
			std::vector<detail::coverage_pixel> FloatCurrent(BaseCount);
			for(int Y = 0; Y < LayerExtent.y; ++Y)
			for(int X = 0; X < LayerExtent.x; ++X)
			{
				u8vec4 const Texel = Result.load<u8vec4>(extent2d(X, Y), Layer, 0);
				double const Alpha = static_cast<double>(Texel.a) / 255.0;
				FloatCurrent[static_cast<std::size_t>(Y) * LayerExtent.x + X] = detail::coverage_pixel{
					static_cast<double>(Texel.r) / 255.0 * Alpha,
					static_cast<double>(Texel.g) / 255.0 * Alpha,
					static_cast<double>(Texel.b) / 255.0 * Alpha,
					Alpha};
			}

			for(texture2d_array::size_type Level = 0; Level + 1 < Levels; ++Level)
			{
				extent2d const SourceExtent = Result.extent(Level);
				extent2d const TargetExtent = Result.extent(Level + 1);

				// The next level always comes from the uncorrected float
				// average, never from the corrected, quantized bytes.
				std::vector<detail::coverage_pixel> Average(
					static_cast<std::size_t>(TargetExtent.x) * TargetExtent.y);
				for(int Y = 0; Y < TargetExtent.y; ++Y)
				for(int X = 0; X < TargetExtent.x; ++X)
					Average[static_cast<std::size_t>(Y) * TargetExtent.x + X] = detail::coverage_area_average(
						FloatCurrent, SourceExtent.x, SourceExtent.y, X, Y, TargetExtent.x, TargetExtent.y);

				int const SelectedK = detail::coverage_select_scale(
					Average, BasePass, BaseCount, AlphaThreshold);
				double const Scale = static_cast<double>(SelectedK) / 4096.0;

				for(int Y = 0; Y < TargetExtent.y; ++Y)
				for(int X = 0; X < TargetExtent.x; ++X)
				{
					detail::coverage_pixel const & Pixel =
						Average[static_cast<std::size_t>(Y) * TargetExtent.x + X];
					std::uint8_t const AlphaByte = detail::coverage_quantize(Pixel.Alpha * Scale);

					u8vec4 Texel;
					// A zero averaged alpha or a zero final alpha drops the RGB
					// so hidden colors of transparent sources cannot leak.
					if(Pixel.Alpha <= 0.0 || AlphaByte == 0)
					{
						Texel = u8vec4(0, 0, 0, AlphaByte);
					}
					else
					{
						// Undo the premultiplication using the uncorrected
						// average alpha and write straight RGBA8.
						Texel = u8vec4(
							detail::coverage_quantize(Pixel.PremultipliedR / Pixel.Alpha),
							detail::coverage_quantize(Pixel.PremultipliedG / Pixel.Alpha),
							detail::coverage_quantize(Pixel.PremultipliedB / Pixel.Alpha),
							AlphaByte);
					}
					Result.store<u8vec4>(extent2d(X, Y), Layer, Level + 1, Texel);
				}

				FloatCurrent = std::move(Average);
			}
		}

		return Result;
	}
}//namespace gli
