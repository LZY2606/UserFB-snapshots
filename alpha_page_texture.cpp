// alpha_page_texture.cpp
//
// Explicit contract-checked BC7 page encoding path. See alpha_page_texture.h
// for the contract. This file is additive: it does not modify the ordinary
// BC7 encoder or the RDO encoder entry points, whose behaviour is preserved.
#include "alpha_page_texture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

#include "bc7decomp.h"
#include "utils.h"
// bc7enc.h is unguarded and is already included by rdo_bc_encoder.h; do not
// include it a second time in this translation unit.
#include "rdo_bc_encoder.h"

namespace alpha_page
{

namespace
{

constexpr uint32_t kBlockSize = 4;
constexpr uint32_t kBlockBytes = 16; // BC7 block is always 16 bytes

uint32_t round_up_to_block(uint32_t v) { return (v + kBlockSize - 1u) & ~(kBlockSize - 1u); }

bool finite_non_negative(float v)
{
    return std::isfinite(v) && v >= 0.0f;
}

// Result of reading one BC7 block back through the production decoder and
// checking it against the original page contract.
struct BlockCheck
{
    bool decode_ok = false;
    bool class_ok = false;
    float rgb_mse = 0.0f;
    int first_violation_local = -1; // 4x4 block-local texel index, or -1
    uint8_t orig_alpha[16] = {};
    uint8_t dec_alpha[16] = {};
};

// Verify a 16-byte BC7 block that belongs to page block grid coordinate
// (block_x, block_y). Only texels inside the original page (px < width,
// py < height) participate; padded texels are ignored for both classification
// and error.
BlockCheck verify_block(const uint8_t* page_rgba, uint32_t width, uint32_t height,
                        uint32_t block_x, uint32_t block_y, uint8_t alpha_cutoff,
                        const uint8_t* block16)
{
    BlockCheck check;

    bc7decomp::color_rgba decoded[16];
    check.decode_ok = bc7decomp::unpack_bc7(block16, decoded);
    if (!check.decode_ok)
        return check;

    double squared_sum = 0.0;
    long rgb_components = 0;
    bool classification_ok = true;
    int first_violation = -1;

    for (int ly = 0; ly < static_cast<int>(kBlockSize); ++ly)
    {
        for (int lx = 0; lx < static_cast<int>(kBlockSize); ++lx)
        {
            const int local = ly * static_cast<int>(kBlockSize) + lx;
            const uint32_t px = block_x * kBlockSize + static_cast<uint32_t>(lx);
            const uint32_t py = block_y * kBlockSize + static_cast<uint32_t>(ly);

            // Fill texels beyond the original page dimensions are excluded.
            if (px >= width || py >= height)
                continue;

            const uint8_t* src = page_rgba + (static_cast<size_t>(py) * width + px) * 4u;

            check.orig_alpha[local] = src[3];
            check.dec_alpha[local] = decoded[local].a;

            for (int channel = 0; channel < 3; ++channel)
            {
                const int diff = static_cast<int>(src[channel]) - static_cast<int>(decoded[local][channel]);
                squared_sum += static_cast<double>(diff) * diff;
                ++rgb_components;
            }

            const bool originally_visible = src[3] >= alpha_cutoff; // inclusive cutoff
            const bool decoded_visible = decoded[local].a >= alpha_cutoff;
            if (originally_visible != decoded_visible)
            {
                classification_ok = false;
                if (first_violation < 0)
                    first_violation = local;
            }
        }
    }

    check.class_ok = classification_ok;
    check.first_violation_local = first_violation;
    check.rgb_mse = rgb_components > 0 ? static_cast<float>(squared_sum / static_cast<double>(rgb_components)) : 0.0f;
    return check;
}

// Encode one 4x4 RGBA block with the stock bc7enc entry point using a small
// deterministic parameter preset. All presets are "lower-cost candidates"
// relative to the default uber-4/64-partition initial block where appropriate.
void encode_candidate(uint8_t out_block[kBlockBytes], const utils::color_quad_u8 src[16],
                      uint32_t uber_level, uint32_t mode_mask, uint32_t max_partitions,
                      bool force_selectors, const uint8_t forced_selectors[16],
                      bool linear_weights)
{
    bc7enc_compress_block_params params;
    bc7enc_compress_block_params_init(&params);
    if (linear_weights)
        bc7enc_compress_block_params_init_linear_weights(&params);

    params.m_uber_level = std::min<uint32_t>(BC7ENC_MAX_UBER_LEVEL, uber_level);
    params.m_mode_mask = mode_mask;
    params.m_max_partitions = max_partitions;

    if (force_selectors && forced_selectors != nullptr)
    {
        params.m_force_selectors = true;
        std::memcpy(params.m_selectors, forced_selectors, sizeof(params.m_selectors));
    }

    bc7enc_compress_block(out_block, src, &params);
}

void local_to_page_coord(uint32_t block_x, uint32_t block_y, int local,
                         uint32_t width, uint32_t height,
                         uint32_t& texel_x, uint32_t& texel_y)
{
    int resolved = local;
    if (resolved < 0)
    {
        resolved = 0;
        bool found = false;
        for (int ly = 0; ly < 4 && !found; ++ly)
        {
            for (int lx = 0; lx < 4; ++lx)
            {
                if (block_x * 4u + static_cast<uint32_t>(lx) < width &&
                    block_y * 4u + static_cast<uint32_t>(ly) < height)
                {
                    resolved = ly * 4 + lx;
                    found = true;
                    break;
                }
            }
        }
    }

    const int lx = resolved & 3;
    const int ly = resolved >> 2;
    texel_x = block_x * 4u + static_cast<uint32_t>(lx);
    texel_y = block_y * 4u + static_cast<uint32_t>(ly);
}

} // namespace

bool decode_bc7_block_rgba(const uint8_t* block16, uint8_t rgba16_out[64])
{
    if (block16 == nullptr || rgba16_out == nullptr)
        return false;

    bc7decomp::color_rgba decoded[16];
    if (!bc7decomp::unpack_bc7(block16, decoded))
        return false;

    for (int i = 0; i < 16; ++i)
    {
        rgba16_out[i * 4 + 0] = decoded[i].r;
        rgba16_out[i * 4 + 1] = decoded[i].g;
        rgba16_out[i * 4 + 2] = decoded[i].b;
        rgba16_out[i * 4 + 3] = decoded[i].a;
    }
    return true;
}

float block_rgb_mse_masked(const uint8_t* src_rgba16, const uint8_t* dec_rgba16,
                           const uint8_t* in_page16)
{
    if (src_rgba16 == nullptr || dec_rgba16 == nullptr || in_page16 == nullptr)
        return 0.0f;

    double squared_sum = 0.0;
    long components = 0;
    for (int i = 0; i < 16; ++i)
    {
        if (!in_page16[i])
            continue;
        for (int c = 0; c < 3; ++c)
        {
            const int diff = static_cast<int>(src_rgba16[i * 4 + c]) -
                              static_cast<int>(dec_rgba16[i * 4 + c]);
            squared_sum += static_cast<double>(diff) * diff;
            ++components;
        }
    }
    return components > 0 ? static_cast<float>(squared_sum / static_cast<double>(components)) : 0.0f;
}

bool encode_page(const PageEncodeParams& params, PageEncodeResult& result)
{
    result = PageEncodeResult{};
    result.coord = params.coord;

    // ---- Argument validation -------------------------------------------------
    if (params.rgba == nullptr)
    {
        result.error = "alpha_page::encode_page: null RGBA pixel pointer";
        return false;
    }
    if (params.width == 0 || params.height == 0)
    {
        result.error = "alpha_page::encode_page: page width and height must be non-zero";
        return false;
    }
    if (static_cast<uint64_t>(params.width) * params.height > 0x40000000ULL)
    {
        result.error = "alpha_page::encode_page: page dimensions are too large";
        return false;
    }
    if (!finite_non_negative(params.max_block_rgb_mse))
    {
        result.error = "alpha_page::encode_page: max_block_rgb_mse must be finite and >= 0";
        return false;
    }
    if (!std::isfinite(params.rdo_lambda) || params.rdo_lambda < 0.0f)
    {
        result.error = "alpha_page::encode_page: rdo_lambda must be finite and >= 0";
        return false;
    }

    const uint32_t width = params.width;
    const uint32_t height = params.height;
    const uint8_t cutoff = params.alpha_cutoff;
    const float mse_cap = params.max_block_rgb_mse;

    result.width = width;
    result.height = height;
    result.blocks_x = round_up_to_block(width) / kBlockSize;
    result.blocks_y = round_up_to_block(height) / kBlockSize;
    result.block_count = result.blocks_x * result.blocks_y;
    result.bc7_blocks.assign(static_cast<size_t>(result.block_count) * kBlockBytes, 0);
    result.block_rgb_mse.assign(result.block_count, 0.0f);

    // ---- Build the 4-aligned working image with edge-replicated fill --------
    // Fill texels outside the original page are only there so BC7 blocks are
    // full 4x4 units; verify_block() excludes them from mask and error.
    utils::image_u8 padded(round_up_to_block(width), round_up_to_block(height));
    for (uint32_t y = 0; y < padded.height(); ++y)
    {
        const uint32_t sy = std::min(y, height - 1u);
        for (uint32_t x = 0; x < padded.width(); ++x)
        {
            const uint32_t sx = std::min(x, width - 1u);
            const uint8_t* src = params.rgba + (static_cast<size_t>(sy) * width + sx) * 4u;
            padded(x, y).set(src[0], src[1], src[2], src[3]);
        }
    }

    // ---- Primary path: existing BC7 initial encoder + existing RDO pass ------
    // A fresh rdo_bc_encoder per page makes the ERT lookback/match window
    // restart at the first block of this page.
    rdo_bc::rdo_bc_params rdo_params;
    rdo_params.m_dxgi_format = DXGI_FORMAT_BC7_UNORM;
    rdo_params.m_status_output = false;
    rdo_params.m_rdo_multithreading = false;
    rdo_params.m_rdo_max_threads = 1;
    rdo_params.m_rdo_lambda = params.use_rdo ? params.rdo_lambda : 0.0f;
    rdo_params.m_bc7_uber_level = static_cast<int>(std::min<uint32_t>(BC7ENC_MAX_UBER_LEVEL,
                                                                     params.bc7_uber_level));
    rdo_params.m_bc7enc_max_partitions_to_scan = BC7ENC_MAX_PARTITIONS;
    rdo_params.m_use_bc7e = false;

    rdo_bc::rdo_bc_encoder codec;
    if (!codec.init(padded, rdo_params) || !codec.encode())
    {
        result.error = "alpha_page::encode_page: underlying BC7/RDO encoder failed";
        return false;
    }

    const uint8_t* rdo_blocks = static_cast<const uint8_t*>(codec.get_blocks());
    const uint8_t* prerdo_blocks = static_cast<const uint8_t*>(codec.get_prerdo_blocks());
    if (rdo_blocks == nullptr || codec.get_total_blocks() != result.block_count)
    {
        result.error = "alpha_page::encode_page: encoder returned an unexpected block layout";
        return false;
    }

    // ---- Per-block contract verification + constrained repair ----------------
    bool page_ok = true;
    float page_max_mse = 0.0f;

    for (uint32_t block_y = 0; block_y < result.blocks_y; ++block_y)
    {
        for (uint32_t block_x = 0; block_x < result.blocks_x; ++block_x)
        {
            const uint32_t index = block_x + block_y * result.blocks_x;
            uint8_t* out_block = result.bc7_blocks.data() + static_cast<size_t>(index) * kBlockBytes;
            const uint8_t* rdo_block = rdo_blocks + static_cast<size_t>(index) * kBlockBytes;
            std::memcpy(out_block, rdo_block, kBlockBytes);

            BlockCheck primary = verify_block(params.rgba, width, height, block_x, block_y, cutoff, rdo_block);

            float final_mse = primary.rgb_mse;
            bool repaired = false;

            const bool primary_feasible = primary.decode_ok &&
                                          primary.class_ok &&
                                          primary.rgb_mse <= mse_cap;

            if (!primary_feasible)
            {
                // Source 4x4 pixels for this block from the padded image.
                utils::color_quad_u8 src_pixels[16];
                padded.get_block(block_x, block_y, kBlockSize, kBlockSize, src_pixels);

                // Class of every block-local texel; padding texels inherit the
                // edge-replicated class of the real texel they fill from.
                uint8_t class_visible[16];
                uint8_t forced_selectors[16];
                for (int local = 0; local < 16; ++local)
                {
                    const int lx = local & 3;
                    const int ly = local >> 2;
                    const uint32_t px = block_x * 4u + static_cast<uint32_t>(lx);
                    const uint32_t py = block_y * 4u + static_cast<uint32_t>(ly);
                    uint8_t alpha;
                    if (px < width && py < height)
                        alpha = params.rgba[(static_cast<size_t>(py) * width + px) * 4u + 3];
                    else
                        alpha = src_pixels[local].a;
                    class_visible[local] = (alpha >= cutoff) ? 1u : 0u;
                    // Mode-6 selectors 0 and 15 address the two endpoints.
                    forced_selectors[local] = class_visible[local] ? 15u : 0u;
                }

                // Class-pinned encode source: push the alpha plane to the
                // strongest class-safe representatives (0 / 255). RGB is
                // untouched because the cap covers RGB only.
                utils::color_quad_u8 pinned_pixels[16];
                std::memcpy(pinned_pixels, src_pixels, sizeof(src_pixels));
                for (int local = 0; local < 16; ++local)
                    pinned_pixels[local].a = class_visible[local] ? 255u : 0u;

                std::vector<std::array<uint8_t, kBlockBytes>> candidates;
                candidates.reserve(12);

                auto add_raw_block = [&](const uint8_t* bytes) {
                    std::array<uint8_t, kBlockBytes> candidate;
                    std::memcpy(candidate.data(), bytes, kBlockBytes);
                    candidates.push_back(candidate);
                };

                // 1) The BC7 initial block before RDO (the historical initial
                //    candidate the RDO pass started from).
                if (prerdo_blocks != nullptr)
                    add_raw_block(prerdo_blocks + static_cast<size_t>(index) * kBlockBytes);

                // 2) Cheaper/lower-cost stock BC7 presets on the original block.
                {
                    std::array<uint8_t, kBlockBytes> candidate{};
                    encode_candidate(candidate.data(), src_pixels, 0, UINT32_MAX, BC7ENC_MAX_PARTITIONS,
                                     false, nullptr, true);
                    candidates.push_back(candidate);
                }
                {
                    std::array<uint8_t, kBlockBytes> candidate{};
                    encode_candidate(candidate.data(), src_pixels, 2, UINT32_MAX, BC7ENC_MAX_PARTITIONS,
                                     false, nullptr, true);
                    candidates.push_back(candidate);
                }
                {
                    std::array<uint8_t, kBlockBytes> candidate{};
                    encode_candidate(candidate.data(), src_pixels, 4, 1u << 6, BC7ENC_MAX_PARTITIONS,
                                     false, nullptr, true);
                    candidates.push_back(candidate);
                }
                {
                    std::array<uint8_t, kBlockBytes> candidate{};
                    encode_candidate(candidate.data(), src_pixels, 0, 1u << 6, BC7ENC_MAX_PARTITIONS,
                                     false, nullptr, true);
                    candidates.push_back(candidate);
                }
                {
                    std::array<uint8_t, kBlockBytes> candidate{};
                    encode_candidate(candidate.data(), src_pixels, 0, UINT32_MAX, 0,
                                     false, nullptr, true);
                    candidates.push_back(candidate);
                }

                // 3) Class-pinned alpha candidates.
                {
                    std::array<uint8_t, kBlockBytes> candidate{};
                    encode_candidate(candidate.data(), pinned_pixels, 4, UINT32_MAX, BC7ENC_MAX_PARTITIONS,
                                     false, nullptr, true);
                    candidates.push_back(candidate);
                }
                {
                    std::array<uint8_t, kBlockBytes> candidate{};
                    encode_candidate(candidate.data(), pinned_pixels, 4, 1u << 6, BC7ENC_MAX_PARTITIONS,
                                     false, nullptr, true);
                    candidates.push_back(candidate);
                }
                {
                    std::array<uint8_t, kBlockBytes> candidate{};
                    encode_candidate(candidate.data(), pinned_pixels, 0, 1u << 6, BC7ENC_MAX_PARTITIONS,
                                     false, nullptr, true);
                    candidates.push_back(candidate);
                }

                // 4) Class-forced mode-6 blocks: every texel is pinned to
                //    endpoint 0 / endpoint 1 by its cutoff class, so the
                //    decoded alpha cannot interpolate across the cutoff.
                {
                    std::array<uint8_t, kBlockBytes> candidate{};
                    encode_candidate(candidate.data(), src_pixels, 4, 1u << 6, BC7ENC_MAX_PARTITIONS,
                                     true, forced_selectors, true);
                    candidates.push_back(candidate);
                }
                {
                    std::array<uint8_t, kBlockBytes> candidate{};
                    encode_candidate(candidate.data(), src_pixels, 0, 1u << 6, BC7ENC_MAX_PARTITIONS,
                                     true, forced_selectors, true);
                    candidates.push_back(candidate);
                }
                {
                    std::array<uint8_t, kBlockBytes> candidate{};
                    encode_candidate(candidate.data(), pinned_pixels, 4, 1u << 6, BC7ENC_MAX_PARTITIONS,
                                     true, forced_selectors, true);
                    candidates.push_back(candidate);
                }

                // ---- Evaluate every candidate with the production decoder ----
                bool found_feasible = false;
                float best_feasible_mse = std::numeric_limits<float>::infinity();
                std::array<uint8_t, kBlockBytes> best_candidate{};
                float best_observed_mse = primary.rgb_mse;

                for (const auto& candidate : candidates)
                {
                    const BlockCheck candidate_check =
                        verify_block(params.rgba, width, height, block_x, block_y, cutoff,
                                     candidate.data());

                    if (candidate_check.decode_ok)
                        best_observed_mse = std::min(best_observed_mse, candidate_check.rgb_mse);

                    if (candidate_check.decode_ok && candidate_check.class_ok &&
                        candidate_check.rgb_mse <= mse_cap &&
                        candidate_check.rgb_mse < best_feasible_mse)
                    {
                        best_feasible_mse = candidate_check.rgb_mse;
                        best_candidate = candidate;
                        found_feasible = true;
                    }
                }

                if (found_feasible)
                {
                    std::memcpy(out_block, best_candidate.data(), kBlockBytes);
                    final_mse = best_feasible_mse;
                    repaired = std::memcmp(best_candidate.data(), rdo_block, kBlockBytes) != 0;
                }
                else
                {
                    BlockFailure failure;
                    failure.page = params.coord;
                    failure.block_x = block_x;
                    failure.block_y = block_y;
                    failure.classification_violation = !primary.class_ok;
                    failure.mse_cap_unmet = true; // no candidate satisfied both constraints
                    failure.best_observed_rgb_mse = best_observed_mse;
                    failure.requested_rgb_mse_cap = mse_cap;

                    uint32_t texel_x = 0, texel_y = 0;
                    local_to_page_coord(block_x, block_y, primary.first_violation_local,
                                        width, height, texel_x, texel_y);
                    failure.first_texel_x = texel_x;
                    failure.first_texel_y = texel_y;
                    if (primary.first_violation_local >= 0)
                    {
                        const int local = primary.first_violation_local;
                        failure.original_alpha = primary.orig_alpha[local];
                        failure.decoded_alpha = primary.dec_alpha[local];
                    }

                    if (!primary.decode_ok)
                        failure.reason = "production BC7 decoder rejected the primary block";
                    else if (failure.classification_violation)
                        failure.reason = "candidate crosses the alpha cutoff class and no candidate satisfies both classification and RGB MSE cap";
                    else
                        failure.reason = "no BC7 candidate meets the per-block RGB MSE cap while preserving the alpha cutoff class";

                    result.failures.push_back(failure);
                    page_ok = false;
                }
            }

            result.block_rgb_mse[index] = final_mse;
            page_max_mse = std::max(page_max_mse, final_mse);
            if (repaired)
                ++result.repaired_block_count;
        }
    }

    result.max_block_rgb_mse = page_max_mse;
    result.ok = page_ok && result.failures.empty();
    return result.ok;
}

bool encode_pages(const PageEncodeParams* pages, size_t count, BatchEncodeResult& result)
{
    result = BatchEncodeResult{};

    if (pages == nullptr || count == 0)
        return false;

    result.pages.reserve(count);
    bool all_ok = true;

    for (size_t i = 0; i < count; ++i)
    {
        PageEncodeResult page_result;
        const bool page_ok = encode_page(pages[i], page_result);

        for (const BlockFailure& failure : page_result.failures)
            result.failures.push_back(failure);

        if (!page_ok)
            all_ok = false;

        result.pages.push_back(std::move(page_result));
    }

    result.all_ok = all_ok;
    return all_ok;
}

} // namespace alpha_page
