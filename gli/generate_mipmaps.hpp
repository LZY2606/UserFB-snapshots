/// @brief Include to generate mipmaps of textures.
/// @file gli/generate_mipmaps.hpp

#pragma once

#include "texture1d.hpp"
#include "texture1d_array.hpp"
#include "texture2d.hpp"
#include "texture2d_array.hpp"
#include "texture3d.hpp"
#include "texture_cube.hpp"
#include "texture_cube_array.hpp"
#include "sampler.hpp"

#include <vector>

namespace gli
{
	/// Allocate a texture and generate all the mipmaps of the texture using the Minification filter.
	template <typename texture_type>
	texture_type generate_mipmaps(texture_type const& Texture, filter Minification);

	/// Allocate a texture and generate the mipmaps of the texture from the BaseLevel to the MaxLevel included using the Minification filter.
	texture1d generate_mipmaps(
		texture1d const& Texture,
		texture1d::size_type BaseLevel, texture1d::size_type MaxLevel,
		filter Minification);

	/// Allocate a texture and generate the mipmaps of the texture from the BaseLayer to the MaxLayer and from the BaseLevel to the MaxLevel included levels using the Minification filter.
	texture1d_array generate_mipmaps(
		texture1d_array const& Texture,
		texture1d_array::size_type BaseLayer, texture1d_array::size_type MaxLayer,
		texture1d_array::size_type BaseLevel, texture1d_array::size_type MaxLevel,
		filter Minification);

	/// Allocate a texture and generate the mipmaps of the texture from the BaseLevel to the MaxLevel included using the Minification filter.
	texture2d generate_mipmaps(
		texture2d const& Texture,
		texture2d::size_type BaseLevel, texture2d::size_type MaxLevel,
		filter Minification);

	/// Allocate a texture and generate the mipmaps of the texture from the BaseLayer to the MaxLayer and from the BaseLevel to the MaxLevel included levels using the Minification filter.
	texture2d_array generate_mipmaps(
		texture2d_array const& Texture,
		texture2d_array::size_type BaseLayer, texture2d_array::size_type MaxLayer,
		texture2d_array::size_type BaseLevel, texture2d_array::size_type MaxLevel,
		filter Minification);

	/// Generate the mipmaps of a 2D array texture in place, preserving the alpha test coverage of each layer.
	///
	/// The alpha of each generated level is scaled by a single factor k/4096 per level and per layer
	/// (k an integer in [0, 32768]) chosen so that the ratio of texels passing the alpha test
	/// (alpha byte >= AlphaThreshold, AlphaThreshold in [1, 255]) stays as close as possible to the
	/// pass ratio of the base level of the window for that layer. Ties are broken by preferring the
	/// factor closest to 1 (k closest to 4096), then the smaller k.
	///
	/// Downsampling is performed in linear space with premultiplied alpha using area averaging:
	/// the i-th destination texel covers [i*SrcLen/DstLen, (i+1)*SrcLen/DstLen) on each source axis,
	/// including fractional coverage of the outer edge texels. Each level is generated from the
	/// floating point averages of the previous level before any coverage correction is applied.
	/// Written texels are linear, non-premultiplied RGBA8: RGB is restored with the uncorrected
	/// average alpha as divisor and texels whose average alpha is zero or whose final alpha byte
	/// is zero get a zero RGB so that hidden colors of transparent texels never leak out.
	///
	/// Generation reads and writes the existing texture object, which may be a view starting at a
	/// non-zero mip or array layer: the source level, the levels outside [BaseLevel, MaxLevel] and
	/// the layers outside [BaseLayer, MaxLayer] are left untouched, including unselected layers
	/// sharing the underlying storage.
	///
	/// Only FORMAT_RGBA8_UNORM_PACK8 is supported; anything else is reported to stderr and false is returned.
	///
	/// @param Scales If not NULL, receives the chosen k of each generated level, ordered by layer then by level.
	bool generate_mipmaps_alpha_coverage(
		texture2d_array const& Texture,
		texture2d_array::size_type BaseLayer, texture2d_array::size_type MaxLayer,
		texture2d_array::size_type BaseLevel, texture2d_array::size_type MaxLevel,
		unsigned int AlphaThreshold,
		std::vector<unsigned int>* Scales = NULL);

	/// Generate all the mipmaps of a 2D array texture in place, preserving the alpha test coverage of each layer.
	bool generate_mipmaps_alpha_coverage(
		texture2d_array const& Texture,
		unsigned int AlphaThreshold,
		std::vector<unsigned int>* Scales = NULL);

	/// Allocate a texture and generate the mipmaps of the texture from the BaseLevel to the MaxLevel included using the Minification filter.
	texture3d generate_mipmaps(
		texture3d const& Texture,
		texture3d::size_type BaseLevel, texture3d::size_type MaxLevel,
		filter Minification);

	/// Allocate a texture and generate the mipmaps of the texture from the BaseLayer to the MaxLayer, from the BaseFace to the MaxFace and from the BaseLevel to the MaxLevel included levels using the Minification filter.
	texture_cube generate_mipmaps(
		texture_cube const& Texture,
		texture_cube::size_type BaseFace, texture_cube::size_type MaxFace,
		texture_cube::size_type BaseLevel, texture_cube::size_type MaxLevel,
		filter Minification);

	/// Allocate a texture and generate the mipmaps of the texture from the BaseLayer to the MaxLayer and from the BaseLevel to the MaxLevel included levels using the Minification filter.
	texture_cube_array generate_mipmaps(
		texture_cube_array const& Texture,
		texture_cube_array::size_type BaseLayer, texture_cube_array::size_type MaxLayer,
		texture_cube_array::size_type BaseFace, texture_cube_array::size_type MaxFace,
		texture_cube_array::size_type BaseLevel, texture_cube_array::size_type MaxLevel,
		filter Minification);
}//namespace gli

#include "./core/generate_mipmaps.inl"
