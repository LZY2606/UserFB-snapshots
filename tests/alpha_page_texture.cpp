// tests/alpha_page_texture.cpp
//
// Regression/acceptance suite for the explicit alpha-cutout BC7 page encoding
// path implemented in alpha_page_texture.cpp.
//
// The three required groups are registered through task_cases/task_case_count
// and executed by task_review/driver.c (attached by task_review/bin/c++); this
// file intentionally defines no main. Every content assertion goes through
// TASK_CHECK from task_review/check.h. Pages are read back with the production
// BC7 decoder (bc7decomp::unpack_bc7).
#include "task_review/check.h"

#include "alpha_page_texture.h"
#include "bc7decomp.h"
#include "rdo_bc_encoder.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

using namespace alpha_page;

namespace
{

// ---------------------------------------------------------------------------
// Deterministic test image helpers (tight RGBA rows, R,G,B,A order).
// ---------------------------------------------------------------------------
struct TestImage
{
    uint32_t w = 0;
    uint32_t h = 0;
    std::vector<uint8_t> rgba;

    TestImage() = default;
    TestImage(uint32_t width, uint32_t height)
        : w(width), h(height), rgba(static_cast<size_t>(width) * height * 4u, 0)
    {
    }

    void put(uint32_t x, uint32_t y, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
    {
        const size_t i = (static_cast<size_t>(y) * w + x) * 4u;
        rgba[i + 0] = r;
        rgba[i + 1] = g;
        rgba[i + 2] = b;
        rgba[i + 3] = a;
    }

    const uint8_t* data() const { return rgba.data(); }

    uint8_t alpha(uint32_t x, uint32_t y) const
    {
        return rgba[(static_cast<size_t>(y) * w + x) * 4u + 3u];
    }
};

// Leaf-like cutout page: green body inside an ellipse, with a boundary band
// whose alpha sits exactly on / one below the cutoff.
TestImage make_leaf_page(uint32_t w, uint32_t h, uint8_t cutoff)
{
    TestImage im(w, h);
    const float cx = w * 0.5f;
    const float cy = h * 0.5f;
    const float rx = std::max(1.0f, w * 0.42f);
    const float ry = std::max(1.0f, h * 0.42f);

    for (uint32_t y = 0; y < h; ++y)
    {
        for (uint32_t x = 0; x < w; ++x)
        {
            const float dx = (static_cast<float>(x) - cx) / rx;
            const float dy = (static_cast<float>(y) - cy) / ry;
            const float e = dx * dx + dy * dy;
            const bool inside = e <= 1.0f;
            const float edge = std::fabs(e - 1.0f);

            uint8_t a;
            if (inside)
                a = (edge < 0.14f) ? cutoff
                                   : static_cast<uint8_t>(220 + (20 * ((x * 7u + y * 13u) % 5u)) / 4u);
            else
                a = (edge < 0.14f && cutoff > 0) ? static_cast<uint8_t>(cutoff - 1u) : 0u;

            const uint8_t g = static_cast<uint8_t>(110 + (40 * ((x * 3u + y * 5u) % 7u) / 6u));
            im.put(x, y, static_cast<uint8_t>(40 + (x % 20u)), g,
                   static_cast<uint8_t>(45 + (y % 15u)), a);
        }
    }
    return im;
}

// Chain-link fence / wire page: thin gray wires on fully transparent texels.
TestImage make_fence_page(uint32_t w, uint32_t h, uint8_t cutoff)
{
    TestImage im(w, h);
    for (uint32_t y = 0; y < h; ++y)
    {
        for (uint32_t x = 0; x < w; ++x)
        {
            const bool wire = ((x % 6u) == 1u) || ((y % 6u) == 2u) || ((x + y) % 11u == 0u);
            uint8_t a = wire ? 210u : 0u;
            if (wire && (x % 6u) == 1u && (y % 4u) == 0u && cutoff >= 2)
                a = static_cast<uint8_t>(cutoff - 1u); // near-cutoff wire edge
            im.put(x, y, static_cast<uint8_t>(150 + (x % 10u)),
                   static_cast<uint8_t>(155 + (y % 8u)), 160, a);
        }
    }
    return im;
}

// 8x8 page tiled with the exact boundary patterns that reproduce the reported
// "extra ring": stock BC7 quantizes the cutoff-255 254/255 pattern to all 255.
TestImage make_straddle_page(uint8_t cutoff)
{
    const uint32_t w = 8, h = 8;
    TestImage im(w, h);
    for (uint32_t by = 0; by < h / 4u; ++by)
    {
        for (uint32_t bx = 0; bx < w / 4u; ++bx)
        {
            for (int y = 0; y < 4; ++y)
            {
                for (int x = 0; x < 4; ++x)
                {
                    const uint32_t X = bx * 4u + static_cast<uint32_t>(x);
                    const uint32_t Y = by * 4u + static_cast<uint32_t>(y);
                    uint8_t r, g, b, a;

                    if (cutoff == 255)
                    {
                        const bool visible = (x + y) >= 4;
                        r = static_cast<uint8_t>(200 + x * 10);
                        g = static_cast<uint8_t>(180 + y * 10);
                        b = 160;
                        a = visible ? 255u : 254u;
                    }
                    else if (cutoff == 1)
                    {
                        const bool visible = x >= 2;
                        r = g = b = 100;
                        a = visible ? 1u : 0u;
                    }
                    else // cutoff == 128
                    {
                        const bool visible = x >= 2;
                        r = static_cast<uint8_t>(40 + x * 30 + y * 5);
                        g = static_cast<uint8_t>(120 + x * 25 + y * 3);
                        b = static_cast<uint8_t>(50 + x * 10);
                        a = visible ? 128u : 127u;
                    }
                    im.put(X, Y, r, g, b, a);
                }
            }
        }
    }
    return im;
}

// High-frequency random RGB page: no lossy BC7 candidate can reach an MSE
// cap of 0, so the page must be reported as unmeetable.
TestImage make_noisy_page(uint32_t w, uint32_t h)
{
    TestImage im(w, h);
    uint32_t seed = 999u;
    auto rnd = [&seed]() -> uint8_t
    {
        seed = seed * 1103515245u + 12345u;
        return static_cast<uint8_t>((seed >> 16) & 0xFFu);
    };
    for (uint32_t y = 0; y < h; ++y)
    {
        for (uint32_t x = 0; x < w; ++x)
        {
            im.put(x, y, rnd(), rnd(), rnd(), ((x + y) & 1u) ? 128u : 127u);
        }
    }
    return im;
}

// Opaque smooth gradient page (alpha all 255).
TestImage make_opaque_page(uint32_t w, uint32_t h)
{
    TestImage im(w, h);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x)
            im.put(x, y, static_cast<uint8_t>(30 + (x * 200u / w)),
                   static_cast<uint8_t>(60 + (y * 180u / h)),
                   static_cast<uint8_t>(120 + ((x + y) * 60u / (w + h))), 255u);
    return im;
}

PageEncodeParams make_params(const TestImage& im, PageCoord coord, uint8_t cutoff,
                             float mse_cap, float rdo_lambda = 1.0f, bool use_rdo = true)
{
    PageEncodeParams p;
    p.coord = coord;
    p.width = im.w;
    p.height = im.h;
    p.rgba = im.data();
    p.alpha_cutoff = cutoff;
    p.max_block_rgb_mse = mse_cap;
    p.rdo_lambda = rdo_lambda;
    p.use_rdo = use_rdo;
    p.bc7_uber_level = 4;
    return p;
}

// ---------------------------------------------------------------------------
// Production-decoder readback checks.
// ---------------------------------------------------------------------------
struct ReadbackStats
{
    bool decode_failed = false;
    int class_violations = 0;       // decoded cutoff class differs from original
    int mse_cap_violations = 0;     // per-block masked RGB MSE above the cap
    int metric_mismatches = 0;      // reported per-block MSE != readback recompute
    float worst_mse = 0.0f;
};

ReadbackStats readback_check(const PageEncodeResult& page, const TestImage& img,
                            uint8_t cutoff, float mse_cap)
{
    ReadbackStats st;
    bc7decomp::color_rgba decoded[16];

    for (uint32_t by = 0; by < page.blocks_y; ++by)
    {
        for (uint32_t bx = 0; bx < page.blocks_x; ++bx)
        {
            const uint32_t index = bx + by * page.blocks_x;
            const uint8_t* block = page.bc7_blocks.data() + static_cast<size_t>(index) * 16u;

            if (!bc7decomp::unpack_bc7(block, decoded))
            {
                st.decode_failed = true;
                continue;
            }

            double squared_sum = 0.0;
            long rgb_components = 0;

            for (int ly = 0; ly < 4; ++ly)
            {
                for (int lx = 0; lx < 4; ++lx)
                {
                    const uint32_t px = bx * 4u + static_cast<uint32_t>(lx);
                    const uint32_t py = by * 4u + static_cast<uint32_t>(ly);
                    if (px >= img.w || py >= img.h)
                        continue; // fill texels outside the page are excluded

                    const size_t si = (static_cast<size_t>(py) * img.w + px) * 4u;
                    const int local = ly * 4 + lx;

                    const bool originally_visible = img.rgba[si + 3] >= cutoff;
                    const bool decoded_visible = decoded[local].a >= cutoff;
                    if (originally_visible != decoded_visible)
                        ++st.class_violations;

                    for (int c = 0; c < 3; ++c)
                    {
                        const int diff = static_cast<int>(img.rgba[si + c]) -
                                          static_cast<int>(decoded[local][c]);
                        squared_sum += static_cast<double>(diff) * diff;
                        ++rgb_components;
                    }
                }
            }

            const float block_mse = rgb_components > 0
                ? static_cast<float>(squared_sum / static_cast<double>(rgb_components))
                : 0.0f;
            st.worst_mse = std::max(st.worst_mse, block_mse);

            if (block_mse > mse_cap + 1e-6f)
                ++st.mse_cap_violations;

            if (index < page.block_rgb_mse.size() &&
                std::fabs(block_mse - page.block_rgb_mse[index]) > 1e-3f)
                ++st.metric_mismatches;
        }
    }
    return st;
}

const PageEncodeResult* find_page(const BatchEncodeResult& batch, int32_t x, int32_t y)
{
    for (const PageEncodeResult& page : batch.pages)
    {
        if (page.coord.x == x && page.coord.y == y)
            return &page;
    }
    return nullptr;
}

// Decode every block with the production decoder and return the decoded alpha
// of a page-local texel (used by the exact-threshold assertions).
uint8_t decoded_alpha_at(const PageEncodeResult& page, uint32_t px, uint32_t py)
{
    const uint32_t bx = px / 4u;
    const uint32_t by = py / 4u;
    const int local = static_cast<int>((py % 4u) * 4u + (px % 4u));
    const uint8_t* block = page.bc7_blocks.data() +
                           static_cast<size_t>(bx + by * page.blocks_x) * 16u;
    bc7decomp::color_rgba decoded[16];
    if (!bc7decomp::unpack_bc7(block, decoded))
        return 0xFFu;
    return decoded[local].a;
}

} // namespace

// ===========================================================================
// normal group
// ===========================================================================

static int case_normal_batch_readback(void)
{
    const TestImage leaf = make_leaf_page(16, 16, 128);
    const TestImage fence = make_fence_page(8, 8, 1);
    const TestImage opaque = make_opaque_page(16, 8);

    PageEncodeParams params[3];
    params[0] = make_params(leaf, PageCoord(0, 0), 128, 64.0f, 1.0f);
    params[1] = make_params(fence, PageCoord(64, 0), 1, 64.0f, 1.0f);
    params[2] = make_params(opaque, PageCoord(0, 64), 255, 32.0f, 0.0f, false);

    BatchEncodeResult batch;
    const bool batch_ok = encode_pages(params, 3, batch);
    TASK_CHECK(batch_ok);
    TASK_CHECK(batch.all_ok);
    TASK_CHECK(batch.pages.size() == 3);
    TASK_CHECK(batch.failures.empty());

    struct Expect { PageCoord coord; const TestImage* img; uint8_t cutoff; float cap; uint32_t blocks; };
    const Expect expects[3] = {
        { PageCoord(0, 0), &leaf, 128, 64.0f, 16 },  // 16x16 -> 4x4 blocks
        { PageCoord(64, 0), &fence, 1, 64.0f, 4 },   // 8x8  -> 2x2 blocks
        { PageCoord(0, 64), &opaque, 255, 32.0f, 8 },// 16x8 -> 4x2 blocks
    };

    for (const Expect& e : expects)
    {
        const PageEncodeResult* page = find_page(batch, e.coord.x, e.coord.y);
        TASK_CHECK(page != nullptr);
        if (page == nullptr)
            return 1;

        TASK_CHECK(page->ok);
        TASK_CHECK(page->failures.empty());
        TASK_CHECK(page->block_count == e.blocks);
        TASK_CHECK(page->blocks_x * page->blocks_y == e.blocks);
        TASK_CHECK(page->bc7_blocks.size() == static_cast<size_t>(e.blocks) * 16u);
        TASK_CHECK(page->block_rgb_mse.size() == e.blocks);
        TASK_CHECK(page->max_block_rgb_mse <= e.cap + 1e-6f);

        const ReadbackStats st = readback_check(*page, *e.img, e.cutoff, e.cap);
        TASK_CHECK(!st.decode_failed);
        TASK_CHECK(st.class_violations == 0);
        TASK_CHECK(st.mse_cap_violations == 0);
        TASK_CHECK(st.metric_mismatches == 0);
        TASK_CHECK(st.worst_mse <= e.cap + 1e-6f);
    }

    // Pages in the package are independent standalone BC7 payloads: each page
    // buffer starts with a valid BC7 mode byte and decodes block-by-block.
    for (const PageEncodeResult& page : batch.pages)
    {
        TASK_CHECK(page.bc7_blocks.size() % 16u == 0);
        for (size_t off = 0; off < page.bc7_blocks.size(); off += 16u)
            TASK_CHECK(page.bc7_blocks[off] != 0); // every block has a mode prefix
    }

    return 0;
}

static int case_normal_repeat_deterministic(void)
{
    const TestImage image = make_leaf_page(12, 12, 128);
    const PageEncodeParams params = make_params(image, PageCoord(11, 22), 128, 200.0f, 1.3f);

    PageEncodeResult first;
    PageEncodeResult second;
    TASK_CHECK(encode_page(params, first));
    TASK_CHECK(encode_page(params, second));
    TASK_CHECK(first.ok && second.ok);
    TASK_CHECK(first.coord == PageCoord(11, 22));
    TASK_CHECK(first.bc7_blocks == second.bc7_blocks);
    TASK_CHECK(first.block_rgb_mse == second.block_rgb_mse);
    TASK_CHECK(first.repaired_block_count == second.repaired_block_count);
    TASK_CHECK(first.max_block_rgb_mse == second.max_block_rgb_mse);

    const ReadbackStats st = readback_check(first, image, 128, 200.0f);
    TASK_CHECK(!st.decode_failed);
    TASK_CHECK(st.class_violations == 0);
    TASK_CHECK(st.mse_cap_violations == 0);
    return 0;
}

// ===========================================================================
// boundary group
// ===========================================================================

static int case_boundary_exact_cutoff(void)
{
    // Inclusive cutoff semantics: alpha == cutoff is visible and must decode
    // to a value still >= cutoff; alpha == cutoff-1 must stay below it.
    const uint8_t cutoffs[3] = { 1, 128, 255 };

    for (uint8_t cutoff : cutoffs)
    {
        const TestImage image = make_straddle_page(cutoff);
        const PageEncodeParams params = make_params(image, PageCoord(100 + cutoff, 200),
                                                     cutoff, 128.0f, 1.0f);
        PageEncodeResult page;
        TASK_CHECK(encode_page(params, page));
        TASK_CHECK(page.ok);
        TASK_CHECK(page.failures.empty());
        TASK_CHECK(page.block_count == 4);
        TASK_CHECK(page.bc7_blocks.size() == 64u);

        const ReadbackStats st = readback_check(page, image, cutoff, 128.0f);
        TASK_CHECK(!st.decode_failed);
        TASK_CHECK(st.class_violations == 0);
        TASK_CHECK(st.mse_cap_violations == 0);
        TASK_CHECK(st.metric_mismatches == 0);

        int at_threshold = 0;
        int below_threshold = 0;
        for (uint32_t y = 0; y < image.h; ++y)
        {
            for (uint32_t x = 0; x < image.w; ++x)
            {
                const uint8_t src_a = image.alpha(x, y);
                const uint8_t dec_a = decoded_alpha_at(page, x, y);
                if (src_a == cutoff)
                {
                    ++at_threshold;
                    TASK_CHECK(dec_a >= cutoff); // exactly-on-threshold stays visible
                }
                if (cutoff > 0 && src_a == static_cast<uint8_t>(cutoff - 1u))
                {
                    ++below_threshold;
                    TASK_CHECK(dec_a < cutoff);  // just-below stays discarded
                }
            }
        }
        TASK_CHECK(at_threshold > 0);
        TASK_CHECK(below_threshold > 0);

        // The cutoff=255 fixture is the reproduced ring case: the primary
        // path needs constrained repair for every block.
        if (cutoff == 255)
        {
            TASK_CHECK(page.repaired_block_count >= 1);
            for (uint32_t y = 0; y < image.h; ++y)
                for (uint32_t x = 0; x < image.w; ++x)
                    if (image.alpha(x, y) == 254u)
                        TASK_CHECK(decoded_alpha_at(page, x, y) < 255u);
        }
    }
    return 0;
}

static int case_boundary_non_multiple_of_four(void)
{
    const TestImage leaf = make_leaf_page(5, 7, 128);
    const TestImage fence = make_fence_page(13, 9, 1);

    // Explicit 3x3 page: a single 4x4 block with only 9 in-page texels and a
    // clean cutoff edge through the real domain (column 0 is alpha cutoff-1,
    // columns 1..2 are exactly cutoff). The implementation's edge replication
    // fills the remaining block texels from the page border.
    TestImage tiny(3, 3);
    const uint8_t tiny_alpha[9] = { 127, 128, 128,
                                    127, 128, 128,
                                    127, 128, 128 };
    for (uint32_t y = 0; y < 3; ++y)
        for (uint32_t x = 0; x < 3; ++x)
            tiny.put(x, y, static_cast<uint8_t>(40 + x * 30 + y * 5),
                     static_cast<uint8_t>(120 + x * 25 + y * 3),
                     static_cast<uint8_t>(50 + x * 10),
                     tiny_alpha[y * 3 + x]);

    struct Case { const TestImage* img; PageCoord coord; uint8_t cutoff; float cap;
                  uint32_t bx; uint32_t by; };
    const Case cases[3] = {
        { &leaf, PageCoord(7, 9), 128, 512.0f, 2, 2 },   // ceil(5/4)=2, ceil(7/4)=2
        { &fence, PageCoord(100, 100), 1, 256.0f, 4, 3 },// ceil(13/4)=4, ceil(9/4)=3
        { &tiny, PageCoord(3, 3), 128, 128.0f, 1, 1 },   // 3x3 -> 1x1 block
    };

    for (const Case& c : cases)
    {
        const PageEncodeParams params = make_params(*c.img, c.coord, c.cutoff, c.cap,
                                                    c.img->w == 5 ? 0.5f : 1.0f);
        PageEncodeResult page;
        TASK_CHECK(encode_page(params, page));
        TASK_CHECK(page.ok);
        TASK_CHECK(page.failures.empty());
        TASK_CHECK(page.width == c.img->w);
        TASK_CHECK(page.height == c.img->h);
        TASK_CHECK(page.blocks_x == c.bx);
        TASK_CHECK(page.blocks_y == c.by);
        TASK_CHECK(page.block_count == c.bx * c.by);
        TASK_CHECK(page.bc7_blocks.size() == static_cast<size_t>(c.bx * c.by) * 16u);

        const ReadbackStats st = readback_check(page, *c.img, c.cutoff, c.cap);
        TASK_CHECK(!st.decode_failed);
        TASK_CHECK(st.class_violations == 0);
        TASK_CHECK(st.mse_cap_violations == 0);
        TASK_CHECK(st.metric_mismatches == 0);
    }

    // The 3x3 page's nine real texels keep their exact classes after roundtrip.
    const PageEncodeParams tiny_params = make_params(tiny, PageCoord(3, 3), 128, 128.0f, 0.0f, false);
    PageEncodeResult tiny_page;
    TASK_CHECK(encode_page(tiny_params, tiny_page));
    for (uint32_t y = 0; y < 3; ++y)
    {
        for (uint32_t x = 0; x < 3; ++x)
        {
            const uint8_t src_a = tiny.alpha(x, y);
            const uint8_t dec_a = decoded_alpha_at(tiny_page, x, y);
            TASK_CHECK((src_a >= 128) == (dec_a >= 128));
        }
    }
    return 0;
}

static int case_boundary_ring_regression_anchor(void)
{
    // Anchor the regression: on the ring fixture the stock high-quality BC7
    // entry (the same initial encoder the page path starts from) really does
    // push cutoff-255-invisible 254 texels to decoded alpha 255.
    const TestImage ring = make_straddle_page(255);

    bc7enc_compress_block_params bp;
    bc7enc_compress_block_params_init(&bp);
    bc7enc_compress_block_params_init_linear_weights(&bp);
    bp.m_uber_level = 4;
    bp.m_max_partitions = BC7ENC_MAX_PARTITIONS;

    int naive_violations = 0;
    for (uint32_t by = 0; by < 2; ++by)
    {
        for (uint32_t bx = 0; bx < 2; ++bx)
        {
            uint8_t block_pixels[64];
            for (int y = 0; y < 4; ++y)
                for (int x = 0; x < 4; ++x)
                {
                    const size_t si = (static_cast<size_t>(by * 4u + y) * ring.w + (bx * 4u + x)) * 4u;
                    std::memcpy(block_pixels + (y * 4 + x) * 4, ring.rgba.data() + si, 4);
                }
            uint8_t block[16];
            bc7enc_compress_block(block, block_pixels, &bp);

            bc7decomp::color_rgba dec[16];
            TASK_CHECK(bc7decomp::unpack_bc7(block, dec));
            for (int i = 0; i < 16; ++i)
            {
                const uint8_t src_a = block_pixels[i * 4 + 3];
                if ((src_a >= 255) != (dec[i].a >= 255))
                    ++naive_violations;
            }
        }
    }
    TASK_CHECK(naive_violations > 0); // fixture is discriminating

    // The explicit page path must eliminate the ring while meeting the cap.
    const PageEncodeParams params = make_params(ring, PageCoord(255, 255), 255, 128.0f, 1.0f);
    PageEncodeResult page;
    TASK_CHECK(encode_page(params, page));
    TASK_CHECK(page.ok);
    TASK_CHECK(page.failures.empty());
    TASK_CHECK(page.repaired_block_count >= 1);

    const ReadbackStats st = readback_check(page, ring, 255, 128.0f);
    TASK_CHECK(!st.decode_failed);
    TASK_CHECK(st.class_violations == 0);
    TASK_CHECK(st.mse_cap_violations == 0);
    return 0;
}

// ===========================================================================
// compatibility group
// ===========================================================================

static int case_compat_order_and_window_restart(void)
{
    const TestImage leaf = make_leaf_page(12, 12, 128);
    const TestImage fence = make_fence_page(7, 5, 1); // non-multiple edge page
    const TestImage ring = make_straddle_page(255);

    PageEncodeParams a = make_params(leaf, PageCoord(1, 2), 128, 200.0f, 1.3f);
    PageEncodeParams b = make_params(fence, PageCoord(3, 4), 1, 200.0f, 1.3f);
    PageEncodeParams c = make_params(ring, PageCoord(5, 6), 255, 200.0f, 1.3f);

    PageEncodeParams forward[3] = { a, b, c };
    PageEncodeParams shuffled[3] = { c, a, b }; // same coordinates, different submission order

    BatchEncodeResult batch_forward;
    BatchEncodeResult batch_shuffled;
    TASK_CHECK(encode_pages(forward, 3, batch_forward));
    TASK_CHECK(encode_pages(shuffled, 3, batch_shuffled));
    TASK_CHECK(batch_forward.all_ok && batch_shuffled.all_ok);

    const int coords[3][2] = { { 1, 2 }, { 3, 4 }, { 5, 6 } };
    for (const auto& cd : coords)
    {
        const PageEncodeResult* pf = find_page(batch_forward, cd[0], cd[1]);
        const PageEncodeResult* ps = find_page(batch_shuffled, cd[0], cd[1]);
        TASK_CHECK(pf != nullptr && ps != nullptr);
        if (pf == nullptr || ps == nullptr)
            return 1;

        TASK_CHECK(pf->ok && ps->ok);
        // Out-of-order submission of identical coordinate pages is identical.
        TASK_CHECK(pf->bc7_blocks == ps->bc7_blocks);
        TASK_CHECK(pf->block_rgb_mse == ps->block_rgb_mse);
        TASK_CHECK(pf->repaired_block_count == ps->repaired_block_count);

        // Encoding the page alone (fresh encoder -> RDO window starts at the
        // page boundary) matches its result inside the multi-page batch, i.e.
        // no lookback state leaks across page boundaries.
        PageEncodeResult solo;
        PageEncodeParams solo_params = (cd[0] == 1) ? a : (cd[0] == 3 ? b : c);
        TASK_CHECK(encode_page(solo_params, solo));
        TASK_CHECK(solo.ok);
        TASK_CHECK(solo.bc7_blocks == pf->bc7_blocks);
        TASK_CHECK(solo.block_rgb_mse == pf->block_rgb_mse);
    }
    return 0;
}

static int case_compat_ordinary_bc7_entry_unchanged(void)
{
    // The ordinary rdo_bc entry must keep its historical behaviour. This is
    // the same driving sequence as task_baseline/baseline.cpp.
    utils::image_u8 image(8, 4);
    for (uint32_t y = 0; y < 4; ++y)
        for (uint32_t x = 0; x < 8; ++x)
            image(x, y).set(x < 4 ? 40 : 200, 30, 80, 255);

    rdo_bc::rdo_bc_params params;
    params.m_dxgi_format = DXGI_FORMAT_BC7_UNORM;
    params.m_status_output = false;
    params.m_rdo_lambda = 0.0f;

    rdo_bc::rdo_bc_encoder codec;
    TASK_CHECK(codec.init(image, params));
    TASK_CHECK(codec.encode());

    utils::image_u8 decoded;
    TASK_CHECK(codec.unpack_blocks(decoded));
    TASK_CHECK(codec.get_total_blocks() == 2);
    TASK_CHECK(decoded(1, 1).r < 50);
    TASK_CHECK(decoded(6, 1).r > 190);
    TASK_CHECK(decoded(6, 1).a >= 250);

    // Direct stock BC7 block entry plus the production decoder roundtrip on a
    // uniform RGBA block is exact for this representable color.
    uint8_t pixels[64];
    for (int i = 0; i < 16; ++i)
    {
        pixels[i * 4 + 0] = 60;
        pixels[i * 4 + 1] = 140;
        pixels[i * 4 + 2] = 60;
        pixels[i * 4 + 3] = 200;
    }

    bc7enc_compress_block_params bp;
    bc7enc_compress_block_params_init(&bp);
    bc7enc_compress_block_params_init_linear_weights(&bp);

    uint8_t block[16];
    const bool has_alpha = bc7enc_compress_block(block, pixels, &bp);
    TASK_CHECK(has_alpha == true);

    uint8_t rgba_out[64];
    TASK_CHECK(decode_bc7_block_rgba(block, rgba_out));
    for (int i = 0; i < 16; ++i)
    {
        TASK_CHECK(rgba_out[i * 4 + 0] == 60);
        TASK_CHECK(rgba_out[i * 4 + 1] == 140);
        TASK_CHECK(rgba_out[i * 4 + 2] == 60);
        TASK_CHECK(rgba_out[i * 4 + 3] == 200);
    }
    return 0;
}

static int case_compat_partial_failure_reports_coordinates(void)
{
    const TestImage good_a = make_leaf_page(8, 8, 128);
    const TestImage bad = make_noisy_page(8, 8);          // impossible cap 0
    const TestImage good_b = make_fence_page(8, 8, 1);

    PageEncodeParams params[3];
    params[0] = make_params(good_a, PageCoord(10, 20), 128, 64.0f, 1.0f);
    params[1] = make_params(bad, PageCoord(40, 40), 128, 0.0f, 1.0f);
    params[2] = make_params(good_b, PageCoord(80, 80), 1, 64.0f, 1.0f);

    BatchEncodeResult batch;
    const bool batch_ok = encode_pages(params, 3, batch);
    TASK_CHECK(!batch_ok);
    TASK_CHECK(!batch.all_ok);
    TASK_CHECK(batch.pages.size() == 3);

    const PageEncodeResult* bad_page = find_page(batch, 40, 40);
    const PageEncodeResult* good_page_a = find_page(batch, 10, 20);
    const PageEncodeResult* good_page_b = find_page(batch, 80, 80);
    TASK_CHECK(bad_page != nullptr && good_page_a != nullptr && good_page_b != nullptr);
    if (bad_page == nullptr || good_page_a == nullptr || good_page_b == nullptr)
        return 1;

    // The unmeetable page is explicitly failed with per-block coordinates.
    TASK_CHECK(!bad_page->ok);
    TASK_CHECK(bad_page->failures.size() == bad_page->block_count);
    TASK_CHECK(bad_page->bc7_blocks.size() == bad_page->block_count * 16u);
    TASK_CHECK(batch.failures.size() == bad_page->failures.size());

    for (const BlockFailure& f : bad_page->failures)
    {
        TASK_CHECK(f.page == PageCoord(40, 40));
        TASK_CHECK(f.block_x < bad_page->blocks_x);
        TASK_CHECK(f.block_y < bad_page->blocks_y);
        TASK_CHECK(f.first_texel_x < bad_page->width);
        TASK_CHECK(f.first_texel_y < bad_page->height);
        TASK_CHECK(f.mse_cap_unmet);
        TASK_CHECK(f.best_observed_rgb_mse > 0.0f);
        TASK_CHECK(f.requested_rgb_mse_cap == 0.0f);
        TASK_CHECK(f.reason != nullptr && f.reason[0] != '\0');
        bool found_in_batch = false;
        for (const BlockFailure& bf : batch.failures)
        {
            if (bf.page == PageCoord(40, 40) && bf.block_x == f.block_x && bf.block_y == f.block_y)
                found_in_batch = true;
        }
        TASK_CHECK(found_in_batch);
    }

    // Already-readable other pages stay valid and decode cleanly.
    TASK_CHECK(good_page_a->ok);
    TASK_CHECK(good_page_a->failures.empty());
    TASK_CHECK(good_page_b->ok);
    TASK_CHECK(good_page_b->failures.empty());

    const ReadbackStats ra = readback_check(*good_page_a, good_a, 128, 64.0f);
    TASK_CHECK(!ra.decode_failed);
    TASK_CHECK(ra.class_violations == 0);
    TASK_CHECK(ra.mse_cap_violations == 0);

    const ReadbackStats rb = readback_check(*good_page_b, good_b, 1, 64.0f);
    TASK_CHECK(!rb.decode_failed);
    TASK_CHECK(rb.class_violations == 0);
    TASK_CHECK(rb.mse_cap_violations == 0);

    return 0;
}

static int case_compat_invalid_arguments(void)
{
    const TestImage image = make_leaf_page(8, 8, 128);
    PageEncodeResult result;

    PageEncodeParams null_pixels = make_params(image, PageCoord(0, 0), 128, 16.0f);
    null_pixels.rgba = nullptr;
    TASK_CHECK(!encode_page(null_pixels, result));
    TASK_CHECK(!result.ok);
    TASK_CHECK(!result.error.empty());

    PageEncodeParams zero_width = make_params(image, PageCoord(0, 0), 128, 16.0f);
    zero_width.width = 0;
    TASK_CHECK(!encode_page(zero_width, result));
    TASK_CHECK(!result.ok);

    PageEncodeParams negative_cap = make_params(image, PageCoord(0, 0), 128, -1.0f);
    TASK_CHECK(!encode_page(negative_cap, result));
    TASK_CHECK(!result.ok);

    PageEncodeParams nan_cap = make_params(image, PageCoord(0, 0), 128,
                                           std::numeric_limits<float>::quiet_NaN());
    TASK_CHECK(!encode_page(nan_cap, result));
    TASK_CHECK(!result.ok);

    BatchEncodeResult batch;
    TASK_CHECK(!encode_pages(nullptr, 0, batch));
    PageEncodeParams* no_pages = nullptr;
    TASK_CHECK(!encode_pages(no_pages, 1, batch));
    TASK_CHECK(!batch.all_ok);

    // The RDO-disabled branch (initial BC7 only) also satisfies the contract.
    const PageEncodeParams no_rdo = make_params(image, PageCoord(7, 7), 128, 64.0f, 0.0f, false);
    PageEncodeResult no_rdo_result;
    TASK_CHECK(encode_page(no_rdo, no_rdo_result));
    TASK_CHECK(no_rdo_result.ok);
    const ReadbackStats st = readback_check(no_rdo_result, image, 128, 64.0f);
    TASK_CHECK(!st.decode_failed);
    TASK_CHECK(st.class_violations == 0);
    TASK_CHECK(st.mse_cap_violations == 0);
    return 0;
}

// Registration consumed by task_review/driver.c (linked by the review wrapper).
extern "C" const struct task_case task_cases[] = {
    { "normal", "normal_batch_readback", case_normal_batch_readback },
    { "normal", "normal_repeat_deterministic", case_normal_repeat_deterministic },

    { "boundary", "boundary_exact_cutoff", case_boundary_exact_cutoff },
    { "boundary", "boundary_non_multiple_of_four", case_boundary_non_multiple_of_four },
    { "boundary", "boundary_ring_regression_anchor", case_boundary_ring_regression_anchor },

    { "compatibility", "compat_order_and_window_restart", case_compat_order_and_window_restart },
    { "compatibility", "compat_ordinary_bc7_entry_unchanged", case_compat_ordinary_bc7_entry_unchanged },
    { "compatibility", "compat_partial_failure_reports_coordinates", case_compat_partial_failure_reports_coordinates },
    { "compatibility", "compat_invalid_arguments", case_compat_invalid_arguments },
};

extern "C" const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
