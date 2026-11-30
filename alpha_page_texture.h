// alpha_page_texture.h
//
// Explicit page-oriented BC7 encoding path for alpha-cutout textures whose
// pages are uploaded (and LZ-compressed) individually.
//
// The ordinary BC7 entry point in rdo_bc_encoder is left untouched. This path
// wraps it per page and adds hard, per-texel constraints:
//
//   * A texel inside the original page is "visible" when its source alpha is
//     >= alpha_cutoff. Every decoded texel inside the original page must keep
//     the same visible/invisible classification. Texels in the 4x4 block
//     padding outside the original page width/height never take part in the
//     mask or error comparisons.
//   * Each block's RGB mean squared error, measured over the in-page texels
//     only, must be <= max_rgb_mse.
//
// The initial bc7enc block and any RDO replacement are treated as candidates.
// A candidate is accepted only when it satisfies both constraints. If no
// candidate (including a constrained mode 6 fallback) satisfies them, the
// exact page/block/texel is reported and that page is omitted; every other
// page that encoded successfully stays available in the package.
//
// Pages are encoded independently: the RDO match window never spans a page
// boundary, and pages are emitted in coordinate order, so submitting the same
// set of pages in a different order produces byte-identical output.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <vector>

#include "utils.h"
#include "rdo_bc_encoder.h"

namespace alpha_page
{

	struct page_source
	{
		// Destination page coordinate. Also used to order the output package.
		uint32_t m_page_x;
		uint32_t m_page_y;

		// Original (unpadded) page dimensions in texels. Must be non-zero.
		uint32_t m_width;
		uint32_t m_height;

		// m_width * m_height RGBA texels, R first, 4 bytes per texel.
		const uint8_t* m_rgba;

		page_source() :
			m_page_x(0), m_page_y(0), m_width(0), m_height(0), m_rgba(nullptr)
		{
		}
	};

	struct encode_params
	{
		// Alpha >= m_alpha_cutoff is visible. Valid range is [0, 255].
		int m_alpha_cutoff;

		// Per-block cap on mean squared error over the R, G and B channels of
		// the in-page texels. MSE = sum(error^2) / (in_page_texels * 3).
		double m_max_rgb_mse;

		// Underlying BC7/RDO settings. m_dxgi_format and m_y_flip are forced by
		// the page path (BC7_UNORM, no flip) so that a page can be decoded and
		// uploaded independently in its original orientation.
		rdo_bc::rdo_bc_params m_bc7;

		encode_params();
	};

	enum failure_reason
	{
		cFailure_invalid_input = 0,
		cFailure_alpha_class = 1,
		cFailure_rgb_mse = 2,
		cFailure_alpha_class_and_rgb_mse = 3
	};

	struct encode_failure
	{
		uint32_t m_page_x;
		uint32_t m_page_y;
		uint32_t m_block_x;   // BC7 block inside the page
		uint32_t m_block_y;
		uint32_t m_texel_x;   // first offending in-page texel, page-relative
		uint32_t m_texel_y;
		failure_reason m_reason;
		double m_rgb_mse;     // measured over the block's in-page texels
	};

	struct page_texture
	{
		uint32_t m_page_x;
		uint32_t m_page_y;
		uint32_t m_width;     // original dimensions, without block padding
		uint32_t m_height;
		uint32_t m_blocks_x;
		uint32_t m_blocks_y;

		// Row-major m_blocks_x * m_blocks_y BC7 blocks. This is a complete,
		// independently uploadable page.
		utils::block16_vec m_blocks;

		page_texture() :
			m_page_x(0), m_page_y(0), m_width(0), m_height(0), m_blocks_x(0), m_blocks_y(0)
		{
		}
	};

	struct package
	{
		// Successfully encoded pages, sorted by (m_page_y, m_page_x).
		std::vector<page_texture> m_pages;

		// Blocks that could not satisfy the constraints, sorted by page and
		// block coordinate. Pages listed here are omitted from m_pages.
		std::vector<encode_failure> m_failures;

		bool ok() const { return m_failures.empty(); }

		const page_texture* find(uint32_t page_x, uint32_t page_y) const;
	};

	// Encodes count pages. Returns true when every submitted page encoded and
	// met the constraints. On failure the returned package still contains all
	// pages that did encode successfully, plus precise failure coordinates.
	bool encode_pages(const page_source* pages, size_t count, const encode_params& params, package& out);

	// Decodes one page with the production BC7 decoder (bc7decomp). The output
	// image is m_width x m_height, i.e. block padding is removed again.
	bool decode_page(const page_texture& page, utils::image_u8& out);

} // namespace alpha_page
