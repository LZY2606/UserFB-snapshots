// alpha_page_texture.h
//
// Explicit, contract-checked BC7 page encoding path for alpha-cutout texture
// pages (leaves / chain-link fence cutouts, ...).
//
// The ordinary BC7/RDO entry points (bc7enc_compress_block,
// rdo_bc::rdo_bc_encoder) keep their historical behaviour; this module adds
// a page-oriented path on top of them. Each page is encoded independently:
//   * the caller supplies the page coordinate, the original w*h RGBA pixels,
//     the alpha cutoff (a texel is visible iff alpha >= cutoff) and a per-block
//     upper bound on the RGB mean squared error of the in-page texels;
//   * the page is padded to a 4x4 block grid with edge-replicated fill texels;
//     fill texels outside the original width/height never participate in the
//     classification mask or in the error metric;
//   * the existing BC7 initial encoder plus the existing RDO pass run per page,
//     so the RDO match/lookback window always restarts at the page boundary;
//   * every produced block is read back with the production BC7 decoder and
//     checked against (a) the original alpha-cutoff classification of every
//     in-page texel and (b) the per-block RGB MSE cap;
//   * blocks that fail are retried through a deterministic set of feasible
//     lower-cost candidates (prerdo initial block, cheaper bc7enc presets,
//     class-pinned alpha encodings, class-forced mode-6 blocks);
//   * if no candidate satisfies both constraints for a block, the failing
//     page is reported with explicit page/block/texel coordinates while every
//     other page in the batch remains independently valid and decodable.
//
// Output blocks are standard 16-byte BC7 blocks in row-major block order and
// can be decoded/uploaded as a standalone page payload.
#pragma once

#include <cstdint>
#include <cstddef>
#include <vector>
#include <string>

namespace alpha_page
{

// Coordinate of a page in the caller's page/atlas coordinate space. It is
// carried through results and failure reports; the encoder never addresses
// pixels with it (each page carries its own pixels).
struct PageCoord
{
    int32_t x = 0;
    int32_t y = 0;

    PageCoord() = default;
    PageCoord(int32_t px, int32_t py) : x(px), y(py) {}

    bool operator==(const PageCoord& other) const { return x == other.x && y == other.y; }
    bool operator!=(const PageCoord& other) const { return !(*this == other); }
};

struct PageEncodeParams
{
    PageCoord coord;

    // Original page pixel dimensions. They may be non-multiples of 4; the
    // encoder rounds the block grid up to ceil(width/4) x ceil(height/4).
    uint32_t width = 0;
    uint32_t height = 0;

    // width*height*4 bytes, R,G,B,A order, row-major, tight packing.
    const uint8_t* rgba = nullptr;

    // Visible classification: original texel is visible iff rgba[4*i+3] >=
    // alpha_cutoff. The comparison is inclusive, so alpha == cutoff is visible.
    uint8_t alpha_cutoff = 128;

    // Per-block cap on RGB MSE over the in-page texels of the block:
    //   sum over in-page texels and RGB channels of (decoded-src)^2
    //   -----------------------------------------------------------------
    //                 3 * (#in-page texels in block)
    // Must be finite and >= 0.
    float max_block_rgb_mse = 16.0f;

    // RDO lambda handed to the existing rdo_bc encoder. 0 keeps the initial
    // BC7 blocks only (no RDO pass).
    float rdo_lambda = 1.0f;

    // BC7 initial encoder uber level, clamped to [0, 4] (4 = slowest/best).
    uint32_t bc7_uber_level = 4;

    // If false, skip the RDO post-process entirely (equivalent to lambda 0).
    bool use_rdo = true;
};

// Coordinates of one block that could not be encoded within the contract.
struct BlockFailure
{
    PageCoord page;

    // Block coordinates inside the page's 4x4 block grid.
    uint32_t block_x = 0;
    uint32_t block_y = 0;

    // Page-local pixel coordinate of the first in-page texel that violated the
    // classification (or the first metric witness when only MSE failed).
    uint32_t first_texel_x = 0;
    uint32_t first_texel_y = 0;

    // True when the output block changed the alpha-cutoff class of at least
    // one in-page texel relative to the original page.
    bool classification_violation = false;

    // True when no tried candidate could bring the verified per-block RGB MSE
    // at or below max_block_rgb_mse while preserving classification.
    bool mse_cap_unmet = false;

    // Best verified RGB MSE observed across all tried candidates for the block
    // (a candidate may still have violated classification).
    float best_observed_rgb_mse = 0.0f;

    // Cap that was requested for the block.
    float requested_rgb_mse_cap = 0.0f;

    // Alpha values at the first offending texel (when a classification
    // violation was observed on the primary path block).
    uint8_t original_alpha = 0;
    uint8_t decoded_alpha = 0;

    // Human-readable reason, static storage.
    const char* reason = "";
};

struct PageEncodeResult
{
    PageCoord coord;

    // True only when every block of the page passed both checks.
    bool ok = false;

    // Non-empty when the parameters themselves were invalid (no encoding
    // attempted).
    std::string error;

    uint32_t width = 0;    // original page width
    uint32_t height = 0;   // original page height
    uint32_t blocks_x = 0; // ceil(width/4)
    uint32_t blocks_y = 0; // ceil(height/4)
    uint32_t block_count = 0;

    // block_count * 16 bytes of BC7 blocks, row-major (block index =
    // block_y * blocks_x + block_x). Independent of any other page.
    std::vector<uint8_t> bc7_blocks;

    // Verified final per-block RGB MSE over in-page texels, same metric as
    // PageEncodeParams::max_block_rgb_mse. Size == block_count.
    std::vector<float> block_rgb_mse;

    // Maximum of block_rgb_mse.
    float max_block_rgb_mse = 0.0f;

    // Number of blocks whose accepted bytes came from a constrained repair
    // candidate rather than the primary RDO/initial path.
    uint32_t repaired_block_count = 0;

    // Detailed failure coordinates; empty when ok.
    std::vector<BlockFailure> failures;
};

struct BatchEncodeResult
{
    // True iff every submitted page encoded within its contract.
    bool all_ok = false;

    // One entry per submitted page, in submission order.
    std::vector<PageEncodeResult> pages;

    // Flattened copy of every PageEncodeResult::failures, with page coords.
    std::vector<BlockFailure> failures;
};

// Encode a single page. Returns true iff result.ok (all blocks satisfy the
// classification and MSE contract). On invalid arguments returns false and
// fills result.error. The function is deterministic and uses no shared
// per-page mutable encoding state.
bool encode_page(const PageEncodeParams& params, PageEncodeResult& result);

// Encode a batch of pages. Pages are fully independent: the RDO window of
// each page restarts at its own boundary and results for a given PageCoord
// are byte-identical regardless of submission order. A failing page is reported
// in its own PageEncodeResult/failures; successful pages remain valid.
// Returns true iff count > 0, pointers are valid and every page succeeded.
bool encode_pages(const PageEncodeParams* pages, size_t count, BatchEncodeResult& result);

// Production-decoder wrapper: decode one 16-byte BC7 block to 16 RGBA pixels
// (R,G,B,A per pixel, block row-major). Returns false for an invalid block.
bool decode_bc7_block_rgba(const uint8_t* block16, uint8_t rgba16_out[64]);

// Metric used by the page path, exposed so callers/tests can recompute it.
// src_rgba16 and dec_rgba16 each point at 16 RGBA pixels in 4x4 block order.
// in_page16[i] != 0 marks texel i as belonging to the original page
// (inside width/height); padding texels are ignored. Returns the mean squared
// RGB error averaged over the marked texels and the three RGB channels.
float block_rgb_mse_masked(const uint8_t* src_rgba16, const uint8_t* dec_rgba16,
                           const uint8_t* in_page16);

} // namespace alpha_page
