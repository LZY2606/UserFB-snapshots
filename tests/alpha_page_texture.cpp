// tests/alpha_page_texture.cpp
//
// Regression tests for the explicit alpha-cutout page encoding path.
// Registered through task_cases/task_case_count and consumed by
// task_review/driver.c; assertions use TASK_CHECK.

#include <cmath>
#include <cstring>
#include <vector>

#include "task_review/check.h"
#include "alpha_page_texture.h"

namespace
{

	const uint8_t cOpaque = 255;
	const uint8_t cTransparent = 0;

	uint32_t xorshift(uint32_t& s)
	{
		uint32_t x = s;
		x ^= x << 13;
		x ^= x >> 17;
		x ^= x << 5;
		s = x;
		return x;
	}

	// Builds a page with a mix of opaque cutout leaves and transparent gap
	// texels, plus alpha values sitting exactly on the cutoff.
	std::vector<uint8_t> make_page(uint32_t w, uint32_t h, int cutoff, uint32_t seed)
	{
		std::vector<uint8_t> rgba((size_t)w * h * 4);
		for (uint32_t y = 0; y < h; y++)
		{
			for (uint32_t x = 0; x < w; x++)
			{
				uint8_t* p = &rgba[((size_t)y * w + x) * 4];

				const uint32_t n = xorshift(seed);
				const bool leaf = (((x / 3) + (y / 5) + (n & 3)) & 1) != 0;

				const uint8_t green = (uint8_t)(40 + ((n >> 8) % 140));
				const uint8_t red = (uint8_t)(30 + ((n >> 16) % 70));
				const uint8_t blue = (uint8_t)(20 + ((n >> 24) % 60));

				if (leaf)
				{
					p[0] = red; p[1] = green; p[2] = blue;
					p[3] = ((n & 7) == 0) ? (uint8_t)cutoff : cOpaque;
				}
				else
				{
					p[0] = (uint8_t)(red / 2); p[1] = (uint8_t)(green / 2); p[2] = (uint8_t)(blue / 2);
					p[3] = (((n & 5) == 0) && cutoff > 0) ? (uint8_t)(cutoff - 1) : cTransparent;
				}
			}
		}
		return rgba;
	}

	alpha_page::page_source make_source(uint32_t px, uint32_t py, uint32_t w, uint32_t h, const std::vector<uint8_t>& rgba)
	{
		alpha_page::page_source s;
		s.m_page_x = px;
		s.m_page_y = py;
		s.m_width = w;
		s.m_height = h;
		s.m_rgba = rgba.empty() ? nullptr : rgba.data();
		return s;
	}

	alpha_page::encode_params make_params(int cutoff, double max_mse)
	{
		alpha_page::encode_params p;
		p.m_alpha_cutoff = cutoff;
		p.m_max_rgb_mse = max_mse;
		p.m_bc7.m_rdo_lambda = 0.0f;
		return p;
	}

	// Independent verification: decode with the production BC7 decoder and
	// check every in-page texel's class plus the per-block RGB MSE. Padding
	// texels outside the original page are deliberately skipped.
	bool verify_page(const alpha_page::page_texture& page, const alpha_page::page_source& src,
		int cutoff, double max_mse, unsigned& bad_class, unsigned& bad_mse)
	{
		utils::image_u8 decoded;
		if (!alpha_page::decode_page(page, decoded))
			return false;

		if ((decoded.width() != page.m_width) || (decoded.height() != page.m_height))
			return false;
		if ((page.m_width != src.m_width) || (page.m_height != src.m_height))
			return false;

		bad_class = 0;
		bad_mse = 0;

		for (uint32_t by = 0; by < page.m_blocks_y; by++)
		{
			for (uint32_t bx = 0; bx < page.m_blocks_x; bx++)
			{
				double err = 0.0;
				uint32_t count = 0;

				for (uint32_t ty = 0; ty < 4; ty++)
				{
					for (uint32_t tx = 0; tx < 4; tx++)
					{
						const uint32_t x = bx * 4 + tx, y = by * 4 + ty;
						if ((x >= page.m_width) || (y >= page.m_height))
							continue;

						count++;

						const uint8_t* s = &src.m_rgba[((size_t)y * page.m_width + x) * 4];
						const utils::color_quad_u8& d = decoded(x, y);

						if ((s[3] >= cutoff) != (d.m_c[3] >= cutoff))
							bad_class++;

						const int dr = (int)s[0] - (int)d.m_c[0];
						const int dg = (int)s[1] - (int)d.m_c[1];
						const int db = (int)s[2] - (int)d.m_c[2];
						err += (double)(dr * dr + dg * dg + db * db);
					}
				}

				if (count && (err / (double)(count * 3) > max_mse))
					bad_mse++;
			}
		}

		return true;
	}

	bool encode_and_verify(const std::vector<alpha_page::page_source>& sources, int cutoff, double max_mse,
		alpha_page::package& pkg)
	{
		const alpha_page::encode_params params = make_params(cutoff, max_mse);
		if (!alpha_page::encode_pages(sources.data(), sources.size(), params, pkg))
			return false;
		if (pkg.m_pages.size() != sources.size())
			return false;

		for (size_t i = 0; i < sources.size(); i++)
		{
			const alpha_page::page_texture* page = pkg.find(sources[i].m_page_x, sources[i].m_page_y);
			if (!page)
				return false;

			unsigned bad_class = 0, bad_mse = 0;
			if (!verify_page(*page, sources[i], cutoff, max_mse, bad_class, bad_mse))
				return false;
			if (bad_class || bad_mse)
				return false;
		}

		return true;
	}

	// Encodes two cutout pages and verifies the decoded result against the
	// original classification and the (permissive) error budget.
	int run_normal_encode()
	{
		std::vector<uint8_t> a = make_page(8, 8, 128, 0x12345678u);
		std::vector<uint8_t> b = make_page(12, 8, 128, 0x9ABCDEF0u);

		std::vector<alpha_page::page_source> sources;
		sources.push_back(make_source(0, 0, 8, 8, a));
		sources.push_back(make_source(1, 0, 12, 8, b));

		alpha_page::package pkg;
		TASK_CHECK(encode_and_verify(sources, 128, 100000.0, pkg));
		TASK_CHECK(pkg.ok());
		TASK_CHECK(pkg.m_pages.size() == 2);

		// Each page carries only its own blocks and is decodable on its own.
		TASK_CHECK(pkg.m_pages[0].m_blocks_x == 2 && pkg.m_pages[0].m_blocks_y == 2);
		TASK_CHECK(pkg.m_pages[0].m_blocks.size() == 4);
		TASK_CHECK(pkg.m_pages[1].m_blocks_x == 3 && pkg.m_pages[1].m_blocks_y == 2);
		TASK_CHECK(pkg.m_pages[1].m_blocks.size() == 6);

		utils::image_u8 alone;
		TASK_CHECK(alpha_page::decode_page(pkg.m_pages[1], alone));
		TASK_CHECK(alone.width() == 12 && alone.height() == 8);

		return 0;
	}

	// The same page must encode identically whether or not neighbouring pages
	// are present: the RDO match window restarts at each page boundary.
	int run_normal_page_isolation()
	{
		const int cutoff = 96;
		std::vector<uint8_t> a = make_page(20, 20, cutoff, 0xA5A5A5A5u);
		std::vector<uint8_t> b = make_page(20, 20, cutoff, 0x5A5A5A5Au);

		alpha_page::page_source src_a = make_source(0, 0, 20, 20, a);
		alpha_page::page_source src_b = make_source(1, 0, 20, 20, b);

		alpha_page::encode_params params = make_params(cutoff, 100000.0);
		params.m_bc7.m_rdo_lambda = 0.5f;
		params.m_bc7.m_rdo_multithreading = false;

		alpha_page::package solo_a, solo_b, pkg;
		TASK_CHECK(alpha_page::encode_pages(&src_a, 1, params, solo_a));
		TASK_CHECK(alpha_page::encode_pages(&src_b, 1, params, solo_b));
		TASK_CHECK(solo_a.ok() && solo_b.ok() && solo_a.m_pages.size() == 1 && solo_b.m_pages.size() == 1);

		// Sanity: each page is valid on its own.
		unsigned bad_class = 0, bad_mse = 0;
		TASK_CHECK(verify_page(solo_a.m_pages[0], src_a, cutoff, params.m_max_rgb_mse, bad_class, bad_mse));
		TASK_CHECK(bad_class == 0 && bad_mse == 0);
		TASK_CHECK(verify_page(solo_b.m_pages[0], src_b, cutoff, params.m_max_rgb_mse, bad_class, bad_mse));
		TASK_CHECK(bad_class == 0 && bad_mse == 0);

		alpha_page::page_source pair[2] = { src_a, src_b };
		TASK_CHECK(alpha_page::encode_pages(pair, 2, params, pkg));
		TASK_CHECK(pkg.ok() && pkg.m_pages.size() == 2);

		const alpha_page::page_texture* pa = pkg.find(0, 0);
		const alpha_page::page_texture* pb = pkg.find(1, 0);
		TASK_CHECK(pa != nullptr && pb != nullptr);

		TASK_CHECK(pa->m_blocks.size() == solo_a.m_pages[0].m_blocks.size());
		TASK_CHECK(memcmp(pa->m_blocks.data(), solo_a.m_pages[0].m_blocks.data(),
			pa->m_blocks.size() * sizeof(utils::block16)) == 0);

		TASK_CHECK(pb->m_blocks.size() == solo_b.m_pages[0].m_blocks.size());
		TASK_CHECK(memcmp(pb->m_blocks.data(), solo_b.m_pages[0].m_blocks.data(),
			pb->m_blocks.size() * sizeof(utils::block16)) == 0);

		return 0;
	}

	// Alpha exactly on the cutoff must stay visible after decoding, alpha one
	// below must stay invisible. The page is 7x5, so the padding texels in the
	// last block column and row must not affect the result.
	int run_boundary_cutoff_and_padding()
	{
		const int cutoff = 128;

		std::vector<uint8_t> rgba((size_t)7 * 5 * 4);
		for (uint32_t y = 0; y < 5; y++)
		{
			for (uint32_t x = 0; x < 7; x++)
			{
				uint8_t* p = &rgba[((size_t)y * 7 + x) * 4];
				p[0] = (uint8_t)(40 + x * 12);
				p[1] = (uint8_t)(60 + y * 10);
				p[2] = (uint8_t)(90 + x * 5);
				p[3] = (x < 4) ? (uint8_t)cutoff : (uint8_t)(cutoff - 1);
			}
		}

		std::vector<alpha_page::page_source> sources;
		sources.push_back(make_source(3, 2, 7, 5, rgba));

		alpha_page::package pkg;
		TASK_CHECK(encode_and_verify(sources, cutoff, 100000.0, pkg));
		TASK_CHECK(pkg.ok());

		const alpha_page::page_texture* page = pkg.find(3, 2);
		TASK_CHECK(page != nullptr);
		TASK_CHECK(page->m_width == 7 && page->m_height == 5);
		TASK_CHECK(page->m_blocks_x == 2 && page->m_blocks_y == 2);

		utils::image_u8 decoded;
		TASK_CHECK(alpha_page::decode_page(*page, decoded));
		TASK_CHECK(decoded.width() == 7 && decoded.height() == 5);

		for (uint32_t y = 0; y < 5; y++)
			for (uint32_t x = 0; x < 7; x++)
				TASK_CHECK((rgba[((size_t)y * 7 + x) * 4 + 3] >= cutoff) == (decoded(x, y).m_c[3] >= cutoff));

		TASK_CHECK(decoded(0, 0).m_c[3] >= cutoff);
		TASK_CHECK(decoded(6, 0).m_c[3] < cutoff);

		return 0;
	}

	// A zero error budget cannot be met by a noisy opaque block. The call must
	// fail, name the exact page/block/texel, and still return every page that
	// did encode within the same constraints.
	int run_boundary_unsatisfiable_budget()
	{
		const int cutoff = 100;

		std::vector<uint8_t> noisy(16 * 4, 0);
		for (uint32_t i = 0; i < 16; i++)
		{
			noisy[i * 4 + 0] = (uint8_t)(10 + (i * 17) % 200);
			noisy[i * 4 + 1] = (uint8_t)(20 + (i * 29) % 180);
			noisy[i * 4 + 2] = (uint8_t)(30 + (i * 41) % 160);
			noisy[i * 4 + 3] = cOpaque;
		}

		std::vector<uint8_t> flat_a(8 * 8 * 4), flat_b(8 * 8 * 4);
		for (uint32_t i = 0; i < 8 * 8; i++)
		{
			flat_a[i * 4 + 0] = 120; flat_a[i * 4 + 1] = 80; flat_a[i * 4 + 2] = 40; flat_a[i * 4 + 3] = cOpaque;
			flat_b[i * 4 + 0] = 30; flat_b[i * 4 + 1] = 160; flat_b[i * 4 + 2] = 90; flat_b[i * 4 + 3] = cOpaque;
		}

		std::vector<alpha_page::page_source> mixed;
		mixed.push_back(make_source(0, 0, 8, 8, flat_a));
		mixed.push_back(make_source(1, 0, 4, 4, noisy));
		mixed.push_back(make_source(2, 0, 8, 8, flat_b));

		alpha_page::package partial;
		const alpha_page::encode_params impossible = make_params(cutoff, 0.0);
		TASK_CHECK(!alpha_page::encode_pages(mixed.data(), mixed.size(), impossible, partial));
		TASK_CHECK(!partial.ok());

		// The bad page is omitted and reported.
		TASK_CHECK(partial.find(1, 0) == nullptr);
		TASK_CHECK(!partial.m_failures.empty());

		for (size_t i = 0; i < partial.m_failures.size(); i++)
		{
			const alpha_page::encode_failure& f = partial.m_failures[i];
			TASK_CHECK(f.m_page_x == 1 && f.m_page_y == 0);
			TASK_CHECK(f.m_block_x == 0 && f.m_block_y == 0);
			TASK_CHECK(f.m_texel_x < 4 && f.m_texel_y < 4);
			TASK_CHECK(f.m_reason == alpha_page::cFailure_rgb_mse);
		}

		// The other pages were already readable and remain available.
		TASK_CHECK(partial.m_pages.size() == 2);
		TASK_CHECK(partial.find(0, 0) != nullptr);
		TASK_CHECK(partial.find(2, 0) != nullptr);

		return 0;
	}

	// Submitting the same pages in a different order, or twice, must produce
	// identical blocks. The ordinary BC7 entry point must keep its behaviour.
	int run_compatibility_order()
	{
		const int cutoff = 100;

		std::vector<uint8_t> a = make_page(9, 11, cutoff, 0xDEADBEEFu);
		std::vector<uint8_t> b = make_page(6, 6, cutoff, 0x0BADF00Du);
		std::vector<uint8_t> c = make_page(4, 4, cutoff, 0xFEEDFACEu);

		std::vector<alpha_page::page_source> order1;
		order1.push_back(make_source(5, 1, 9, 11, a));
		order1.push_back(make_source(0, 0, 6, 6, b));
		order1.push_back(make_source(2, 7, 4, 4, c));

		std::vector<alpha_page::page_source> order2;
		order2.push_back(order1[2]);
		order2.push_back(order1[0]);
		order2.push_back(order1[1]);

		alpha_page::encode_params params = make_params(cutoff, 100000.0);
		params.m_bc7.m_rdo_lambda = 1.0f;
		params.m_bc7.m_rdo_multithreading = false;

		alpha_page::package p1, p2, p3;
		TASK_CHECK(alpha_page::encode_pages(order1.data(), order1.size(), params, p1));
		TASK_CHECK(alpha_page::encode_pages(order2.data(), order2.size(), params, p2));
		TASK_CHECK(alpha_page::encode_pages(order1.data(), order1.size(), params, p3));

		TASK_CHECK(p1.ok() && p2.ok() && p3.ok());
		TASK_CHECK(p1.m_pages.size() == 3 && p2.m_pages.size() == 3 && p3.m_pages.size() == 3);

		// Output is ordered by coordinate, independent of submission order.
		for (size_t i = 0; i < p1.m_pages.size(); i++)
		{
			TASK_CHECK(p1.m_pages[i].m_page_x == p2.m_pages[i].m_page_x);
			TASK_CHECK(p1.m_pages[i].m_page_y == p2.m_pages[i].m_page_y);
			TASK_CHECK(p1.m_pages[i].m_blocks.size() == p2.m_pages[i].m_blocks.size());
			TASK_CHECK(memcmp(p1.m_pages[i].m_blocks.data(), p2.m_pages[i].m_blocks.data(),
				p1.m_pages[i].m_blocks.size() * sizeof(utils::block16)) == 0);
		}

		// A repeat of the exact same batch is byte-identical.
		for (size_t i = 0; i < p1.m_pages.size(); i++)
			TASK_CHECK(memcmp(p1.m_pages[i].m_blocks.data(), p3.m_pages[i].m_blocks.data(),
				p1.m_pages[i].m_blocks.size() * sizeof(utils::block16)) == 0);

		// Every page still satisfies the classification and error constraints.
		for (size_t i = 0; i < order1.size(); i++)
		{
			unsigned bad_class = 0, bad_mse = 0;
			TASK_CHECK(verify_page(*p1.find(order1[i].m_page_x, order1[i].m_page_y), order1[i],
				cutoff, params.m_max_rgb_mse, bad_class, bad_mse));
			TASK_CHECK(bad_class == 0 && bad_mse == 0);
		}

		return 0;
	}

	// decode_page and encode_pages reject malformed input explicitly.
	int run_compatibility_rejects_bad_input()
	{
		alpha_page::page_texture broken;
		broken.m_width = 4;
		broken.m_height = 4;
		broken.m_blocks_x = 1;
		broken.m_blocks_y = 1;

		utils::image_u8 out;
		TASK_CHECK(!alpha_page::decode_page(broken, out));

		std::vector<uint8_t> page = make_page(4, 4, 128, 0x13572468u);

		alpha_page::page_source bad = make_source(0, 0, 4, 4, page);
		bad.m_rgba = nullptr;

		alpha_page::package pkg;
		TASK_CHECK(!alpha_page::encode_pages(&bad, 1, make_params(128, 100000.0), pkg));
		TASK_CHECK(pkg.m_pages.empty());
		TASK_CHECK(pkg.m_failures.size() == 1);
		TASK_CHECK(pkg.m_failures[0].m_reason == alpha_page::cFailure_invalid_input);

		// An out-of-range alpha cutoff is rejected outright.
		alpha_page::page_source good = make_source(0, 0, 4, 4, page);
		alpha_page::package bad_params;
		TASK_CHECK(!alpha_page::encode_pages(&good, 1, make_params(256, 100000.0), bad_params));
		TASK_CHECK(!alpha_page::encode_pages(&good, 1, make_params(128, -1.0), bad_params));

		// Zero pages is a valid, empty package.
		alpha_page::package empty;
		TASK_CHECK(alpha_page::encode_pages(nullptr, 0, make_params(128, 1.0), empty));
		TASK_CHECK(empty.ok() && empty.m_pages.empty());

		// The ordinary BC7 entry point still behaves exactly as it did before
		// the page path was added.
		utils::image_u8 plain(8, 4);
		for (unsigned y = 0; y < 4; y++)
			for (unsigned x = 0; x < 8; x++)
				plain(x, y).set(x < 4 ? 40 : 200, 30, 80, 255);

		rdo_bc::rdo_bc_params plain_params;
		plain_params.m_status_output = false;
		plain_params.m_rdo_lambda = 0.0f;
		plain_params.m_dxgi_format = DXGI_FORMAT_BC7_UNORM;

		rdo_bc::rdo_bc_encoder codec;
		TASK_CHECK(codec.init(plain, plain_params));
		TASK_CHECK(codec.encode());
		TASK_CHECK(codec.get_total_blocks() == 2);

		utils::image_u8 plain_dec;
		TASK_CHECK(codec.unpack_blocks(plain_dec));
		TASK_CHECK(plain_dec(1, 1).r < 50 && plain_dec(6, 1).r > 190 && plain_dec(6, 1).a >= 250);

		return 0;
	}

} // namespace

extern const struct task_case task_cases[];
extern const size_t task_case_count;

const struct task_case task_cases[] =
{
	{ "normal", "cutout_pages_encode_and_decode", run_normal_encode },
	{ "normal", "page_rdo_window_is_isolated", run_normal_page_isolation },

	{ "boundary", "cutoff_exact_and_non_multiple_of_four", run_boundary_cutoff_and_padding },
	{ "boundary", "unsatisfiable_budget_reports_coordinates", run_boundary_unsatisfiable_budget },

	{ "compatibility", "order_independent_and_repeatable", run_compatibility_order },
	{ "compatibility", "invalid_input_rejected_plain_bc7_preserved", run_compatibility_rejects_bad_input },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
