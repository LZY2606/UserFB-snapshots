#include "../sampler1d.hpp"
#include "../sampler1d_array.hpp"
#include "../sampler2d.hpp"
#include "../sampler2d_array.hpp"
#include "../sampler3d.hpp"
#include "../sampler_cube.hpp"
#include "../sampler_cube_array.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace gli
{
namespace detail
{
	// Linear space texel with premultiplied alpha used by the alpha coverage mip chain.
	struct alpha_coverage_texel
	{
		double R, G, B, A;
	};

	inline unsigned char alpha_coverage_quantize(double Value)
	{
		double const Clamped = Value < 0.0 ? 0.0 : (Value > 1.0 ? 1.0 : Value);
		return static_cast<unsigned char>(std::floor(255.0 * Clamped + 0.5));
	}

	// Area average downsampling: destination texel i covers [i*SrcLen/DstLen, (i+1)*SrcLen/DstLen)
	// on each source axis so odd dimensions still accumulate the whole actual outer edge.
	inline std::vector<alpha_coverage_texel> alpha_coverage_downsample(
		std::vector<alpha_coverage_texel> const& Src, std::size_t SrcW, std::size_t SrcH,
		std::size_t DstW, std::size_t DstH)
	{
		std::vector<alpha_coverage_texel> Dst(DstW * DstH);
		for(std::size_t y = 0; y < DstH; ++y)
		{
			double const BeginY = static_cast<double>(y) * static_cast<double>(SrcH) / static_cast<double>(DstH);
			double const EndY = static_cast<double>(y + 1) * static_cast<double>(SrcH) / static_cast<double>(DstH);
			std::size_t const FirstY = static_cast<std::size_t>(std::floor(BeginY));
			std::size_t const LastY = static_cast<std::size_t>(std::ceil(EndY));
			for(std::size_t x = 0; x < DstW; ++x)
			{
				double const BeginX = static_cast<double>(x) * static_cast<double>(SrcW) / static_cast<double>(DstW);
				double const EndX = static_cast<double>(x + 1) * static_cast<double>(SrcW) / static_cast<double>(DstW);
				std::size_t const FirstX = static_cast<std::size_t>(std::floor(BeginX));
				std::size_t const LastX = static_cast<std::size_t>(std::ceil(EndX));

				double SumR = 0.0, SumG = 0.0, SumB = 0.0, SumA = 0.0, Weight = 0.0;
				for(std::size_t sy = FirstY; sy < LastY; ++sy)
				{
					double const WeightY = std::min(EndY, static_cast<double>(sy) + 1.0) - std::max(BeginY, static_cast<double>(sy));
					for(std::size_t sx = FirstX; sx < LastX; ++sx)
					{
						double const WeightX = std::min(EndX, static_cast<double>(sx) + 1.0) - std::max(BeginX, static_cast<double>(sx));
						double const W = WeightX * WeightY;
						alpha_coverage_texel const& Texel = Src[sy * SrcW + sx];
						SumR += Texel.R * W;
						SumG += Texel.G * W;
						SumB += Texel.B * W;
						SumA += Texel.A * W;
						Weight += W;
					}
				}

				alpha_coverage_texel& Out = Dst[y * DstW + x];
				Out.R = SumR / Weight;
				Out.G = SumG / Weight;
				Out.B = SumB / Weight;
				Out.A = SumA / Weight;
			}
		}
		return Dst;
	}

	// Pick the alpha scale k/4096 minimizing |pass ratio - target ratio|; ties break toward
	// the k closest to 4096, then the smaller k. The averages are computed once and only the
	// quantization of each candidate is re-evaluated here.
	inline unsigned int alpha_coverage_select_scale(
		std::vector<double> const& AvgAlpha,
		long long TargetNum, long long TargetDen,
		unsigned int AlphaThreshold)
	{
		static unsigned int const ScaleMax = 32768;

		// Smallest k making each texel pass the alpha test (ScaleMax + 1 when none does).
		std::vector<unsigned int> MinScale;
		MinScale.reserve(AvgAlpha.size());
		for(std::size_t i = 0; i < AvgAlpha.size(); ++i)
		{
			unsigned int Lo = 0, Hi = ScaleMax + 1;
			while(Lo < Hi)
			{
				unsigned int const Mid = Lo + (Hi - Lo) / 2;
				if(alpha_coverage_quantize(AvgAlpha[i] * (Mid / 4096.0)) >= AlphaThreshold)
					Hi = Mid;
				else
					Lo = Mid + 1;
			}
			MinScale.push_back(Lo);
		}
		std::sort(MinScale.begin(), MinScale.end());

		long long const Texels = static_cast<long long>(AvgAlpha.size());
		long long BestDiff = -1, BestDist = -1;
		unsigned int BestScale = 0;
		long long Pass = 0;
		std::size_t Index = 0;
		for(unsigned int k = 0; k <= ScaleMax; ++k)
		{
			while(Index < MinScale.size() && MinScale[Index] == k)
			{
				++Pass;
				++Index;
			}
			long long Diff = Pass * TargetDen - TargetNum * Texels;
			if(Diff < 0)
				Diff = -Diff;
			long long Dist = static_cast<long long>(k) - 4096;
			if(Dist < 0)
				Dist = -Dist;
			if(BestDiff < 0 || Diff < BestDiff || (Diff == BestDiff && (Dist < BestDist || (Dist == BestDist && k < BestScale))))
			{
				BestDiff = Diff;
				BestDist = Dist;
				BestScale = k;
			}
		}
		return BestScale;
	}
}//namespace detail

	inline texture1d generate_mipmaps(
		texture1d const& Texture,
		texture1d::size_type BaseLevel, texture1d::size_type MaxLevel,
		filter Minification)
	{
		fsampler1D Sampler(Texture, WRAP_CLAMP_TO_EDGE);
		Sampler.generate_mipmaps(BaseLevel, MaxLevel, Minification);
		return Sampler();
	}

	inline texture1d_array generate_mipmaps(
		texture1d_array const& Texture,
		texture1d_array::size_type BaseLayer, texture1d_array::size_type MaxLayer,
		texture1d_array::size_type BaseLevel, texture1d_array::size_type MaxLevel,
		filter Minification)
	{
		fsampler1DArray Sampler(Texture, WRAP_CLAMP_TO_EDGE);
		Sampler.generate_mipmaps(BaseLayer, MaxLayer, BaseLevel, MaxLevel, Minification);
		return Sampler();
	}

	inline texture2d generate_mipmaps(
		texture2d const& Texture,
		texture2d::size_type BaseLevel, texture2d::size_type MaxLevel,
		filter Minification)
	{
		fsampler2D Sampler(Texture, WRAP_CLAMP_TO_EDGE);
		Sampler.generate_mipmaps(BaseLevel, MaxLevel, Minification);
		return Sampler();
	}

	inline texture2d_array generate_mipmaps(
		texture2d_array const& Texture,
		texture2d_array::size_type BaseLayer, texture2d_array::size_type MaxLayer,
		texture2d_array::size_type BaseLevel, texture2d_array::size_type MaxLevel,
		filter Minification)
	{
		fsampler2DArray Sampler(Texture, WRAP_CLAMP_TO_EDGE);
		Sampler.generate_mipmaps(BaseLayer, MaxLayer, BaseLevel, MaxLevel, Minification);
		return Sampler();
	}

	inline texture3d generate_mipmaps(
		texture3d const& Texture,
		texture3d::size_type BaseLevel, texture3d::size_type MaxLevel,
		filter Minification)
	{
		fsampler3D Sampler(Texture, WRAP_CLAMP_TO_EDGE);
		Sampler.generate_mipmaps(BaseLevel, MaxLevel, Minification);
		return Sampler();
	}

	inline texture_cube generate_mipmaps(
		texture_cube const& Texture,
		texture_cube::size_type BaseFace, texture_cube::size_type MaxFace,
		texture_cube::size_type BaseLevel, texture_cube::size_type MaxLevel,
		filter Minification)
	{
		fsamplerCube Sampler(Texture, WRAP_CLAMP_TO_EDGE);
		Sampler.generate_mipmaps(BaseFace, MaxFace, BaseLevel, MaxLevel, Minification);
		return Sampler();
	}

	inline texture_cube_array generate_mipmaps(
		texture_cube_array const& Texture,
		texture_cube_array::size_type BaseLayer, texture_cube_array::size_type MaxLayer,
		texture_cube_array::size_type BaseFace, texture_cube_array::size_type MaxFace,
		texture_cube_array::size_type BaseLevel, texture_cube_array::size_type MaxLevel,
		filter Minification)
	{
		fsamplerCubeArray Sampler(Texture, WRAP_CLAMP_TO_EDGE);
		Sampler.generate_mipmaps(BaseLayer, MaxLayer, BaseFace, MaxFace, BaseLevel, MaxLevel, Minification);
		return Sampler();
	}

	template <>
	inline texture1d generate_mipmaps<texture1d>(texture1d const& Texture, filter Minification)
	{
		return generate_mipmaps(Texture, Texture.base_level(), Texture.max_level(), Minification);
	}

	template <>
	inline texture1d_array generate_mipmaps<texture1d_array>(texture1d_array const& Texture, filter Minification)
	{
		return generate_mipmaps(Texture, Texture.base_layer(), Texture.max_layer(), Texture.base_level(), Texture.max_level(), Minification);
	}

	template <>
	inline texture2d generate_mipmaps<texture2d>(texture2d const& Texture, filter Minification)
	{
		return generate_mipmaps(Texture, Texture.base_level(), Texture.max_level(), Minification);
	}

	template <>
	inline texture2d_array generate_mipmaps<texture2d_array>(texture2d_array const& Texture, filter Minification)
	{
		return generate_mipmaps(Texture, Texture.base_layer(), Texture.max_layer(), Texture.base_level(), Texture.max_level(), Minification);
	}

	template <>
	inline texture3d generate_mipmaps<texture3d>(texture3d const& Texture, filter Minification)
	{
		return generate_mipmaps(Texture, Texture.base_level(), Texture.max_level(), Minification);
	}

	template <>
	inline texture_cube generate_mipmaps<texture_cube>(texture_cube const& Texture, filter Minification)
	{
		return generate_mipmaps(Texture, Texture.base_face(), Texture.max_face(), Texture.base_level(), Texture.max_level(), Minification);
	}

	template <>
	inline texture_cube_array generate_mipmaps<texture_cube_array>(texture_cube_array const& Texture, filter Minification)
	{
		return generate_mipmaps(Texture, Texture.base_layer(), Texture.max_layer(), Texture.base_face(), Texture.max_face(), Texture.base_level(), Texture.max_level(), Minification);
	}

	inline bool generate_mipmaps_alpha_coverage(
		texture2d_array const& Texture,
		texture2d_array::size_type BaseLayer, texture2d_array::size_type MaxLayer,
		texture2d_array::size_type BaseLevel, texture2d_array::size_type MaxLevel,
		unsigned int AlphaThreshold,
		std::vector<unsigned int>* Scales)
	{
		typedef texture2d_array::size_type size_type;

		if(Texture.empty())
		{
			std::fprintf(stderr, "gli::generate_mipmaps_alpha_coverage: empty texture\n");
			return false;
		}
		if(Texture.format() != FORMAT_RGBA8_UNORM_PACK8)
		{
			std::fprintf(stderr, "gli::generate_mipmaps_alpha_coverage: unsupported format %d, only FORMAT_RGBA8_UNORM_PACK8 is supported\n", static_cast<int>(Texture.format()));
			return false;
		}
		if(AlphaThreshold < 1 || AlphaThreshold > 255)
		{
			std::fprintf(stderr, "gli::generate_mipmaps_alpha_coverage: alpha threshold %u outside [1, 255]\n", AlphaThreshold);
			return false;
		}
		if(BaseLayer > MaxLayer || MaxLayer >= Texture.layers() || BaseLevel > MaxLevel || MaxLevel >= Texture.levels())
		{
			std::fprintf(stderr, "gli::generate_mipmaps_alpha_coverage: layer/level window outside the texture view\n");
			return false;
		}

		// View copy sharing the storage of the existing texture object: writes land in the
		// selected window only, everything else in the underlying storage is preserved.
		texture2d_array Output(Texture);
		if(Scales)
			Scales->clear();

		for(size_type Layer = BaseLayer; Layer <= MaxLayer; ++Layer)
		{
			texture2d_array::extent_type const BaseExtent = Texture.extent(BaseLevel);
			long long const BaseTexels = static_cast<long long>(BaseExtent.x) * static_cast<long long>(BaseExtent.y);

			// Target coverage of this layer, from the base level of the selected window.
			long long BasePass = 0;
			std::vector<detail::alpha_coverage_texel> Chain(static_cast<std::size_t>(BaseTexels));
			for(int y = 0; y < BaseExtent.y; ++y)
			for(int x = 0; x < BaseExtent.x; ++x)
			{
				u8vec4 const Texel = Texture.load<u8vec4>(texture2d_array::extent_type(x, y), Layer, BaseLevel);
				double const A = static_cast<double>(Texel.a) / 255.0;
				if(Texel.a >= AlphaThreshold)
					++BasePass;
				detail::alpha_coverage_texel& Out = Chain[static_cast<std::size_t>(y) * static_cast<std::size_t>(BaseExtent.x) + static_cast<std::size_t>(x)];
				Out.R = static_cast<double>(Texel.r) / 255.0 * A;
				Out.G = static_cast<double>(Texel.g) / 255.0 * A;
				Out.B = static_cast<double>(Texel.b) / 255.0 * A;
				Out.A = A;
			}

			for(size_type Level = BaseLevel; Level < MaxLevel; ++Level)
			{
				texture2d_array::extent_type const SrcExtent = Texture.extent(Level);
				texture2d_array::extent_type const DstExtent = Texture.extent(Level + 1);

				std::vector<detail::alpha_coverage_texel> Down = detail::alpha_coverage_downsample(
					Chain,
					static_cast<std::size_t>(SrcExtent.x), static_cast<std::size_t>(SrcExtent.y),
					static_cast<std::size_t>(DstExtent.x), static_cast<std::size_t>(DstExtent.y));

				std::vector<double> AvgAlpha(Down.size());
				for(std::size_t i = 0; i < Down.size(); ++i)
					AvgAlpha[i] = Down[i].A;

				unsigned int const Scale = detail::alpha_coverage_select_scale(AvgAlpha, BasePass, BaseTexels, AlphaThreshold);
				if(Scales)
					Scales->push_back(Scale);
				double const Factor = static_cast<double>(Scale) / 4096.0;

				for(int y = 0; y < DstExtent.y; ++y)
				for(int x = 0; x < DstExtent.x; ++x)
				{
					detail::alpha_coverage_texel const& Texel = Down[static_cast<std::size_t>(y) * static_cast<std::size_t>(DstExtent.x) + static_cast<std::size_t>(x)];
					u8vec4 Out(0, 0, 0, 0);
					Out.a = detail::alpha_coverage_quantize(Texel.A * Factor);
					if(Texel.A > 0.0 && Out.a != 0)
					{
						Out.r = detail::alpha_coverage_quantize(Texel.R / Texel.A);
						Out.g = detail::alpha_coverage_quantize(Texel.G / Texel.A);
						Out.b = detail::alpha_coverage_quantize(Texel.B / Texel.A);
					}
					Output.store<u8vec4>(texture2d_array::extent_type(x, y), Layer, Level + 1, Out);
				}

				// The next level is generated from the averages before the coverage correction.
				Chain.swap(Down);
			}
		}
		return true;
	}

	inline bool generate_mipmaps_alpha_coverage(
		texture2d_array const& Texture,
		unsigned int AlphaThreshold,
		std::vector<unsigned int>* Scales)
	{
		if(Texture.empty())
		{
			std::fprintf(stderr, "gli::generate_mipmaps_alpha_coverage: empty texture\n");
			return false;
		}
		return generate_mipmaps_alpha_coverage(Texture, 0, Texture.layers() - 1, 0, Texture.levels() - 1, AlphaThreshold, Scales);
	}
}//namespace gli
