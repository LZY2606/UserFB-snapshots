// alpha_page_texture.cpp
//
// Explicit, opt-in page encoding path for alpha-cutout BC7 pages.
//
// The ordinary rdo_bc::rdo_bc_encoder entry point is untouched: this file
// drives it once per page and then adds the hard per-texel constraints that
// the generic RDO pass knows nothing about. See alpha_page_texture.h for the
// contract.
//
// Implementation notes:
//   * Every page is compressed by its own rdo_bc_encoder instance, so the
//     encoder's lookback/match window always restarts at the page boundary.
//   * Pages are processed in a coordinate/content order that does not depend
//     on submission order, which makes the package deterministic.
//   * The initial bc7enc blocks and the RDO post-processed blocks are both
//     treated as candidates. A candidate is used only if it preserves the
//     alpha classification of every in-page texel and keeps the per-block RGB
//     MSE within the caller's cap.
//   * If neither normal candidate is feasible, two constrained candidates are
//     attempted: a BC7 mode 6 encode over alpha-snapped source texels, and a
//     directly packed mode 6 block whose selector set is restricted to the
//     alpha-class-feasible selectors.
//   * When a block still cannot satisfy both constraints, the page is omitted
//     from the package and a failure record with page/block/texel coordinates
//     is emitted. Pages that did encode remain usable.

#include "alpha_page_texture.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace alpha_page
{

	namespace
	{

		const uint32_t cMaxPageDimension = 1u << 16;
		const int cMaxBlocksPerPage = 1 << 20;

		inline uint32_t round_up_4(uint32_t v) { return (v + 3u) & ~3u; }

		inline uint32_t popcount32(uint32_t v)
		{
			uint32_t n = 0;
			while (v) { v &= v - 1; n++; }
			return n;
		}

		inline int clamp_int(int v, int lo, int hi) { return (v < lo) ? lo : ((v > hi) ? hi : v); }

		inline uint32_t interp_w(uint32_t w, uint32_t lo, uint32_t hi)
		{
			return (lo * (64u - w) + hi * w + 32u) >> 6u;
		}

		struct block_eval
		{
			bool m_class_ok;
			bool m_mse_ok;
			bool m_decode_ok;
			uint32_t m_class_texel;   // first texel whose class was lost
			uint32_t m_worst_texel;   // in-page texel with the largest RGB error
			double m_rgb_mse;

			block_eval() :
				m_class_ok(false), m_mse_ok(false), m_decode_ok(false),
				m_class_texel(0xFFFFFFFFu), m_worst_texel(0),
				m_rgb_mse(std::numeric_limits<double>::max())
			{
			}
		};

		// Evaluates one decoded block against the caller's constraints.
		// in_page_texel[] selects the texels that belong to the original page.
		static void evaluate_block(const uint8_t* pBlock,
			const utils::color_quad_u8 src[16], const bool in_page_texel[16],
			int alpha_cutoff, double max_rgb_mse, block_eval& out)
		{
			out = block_eval();

			bc7decomp::color_rgba dec[16];
			if (!bc7decomp::unpack_bc7(pBlock, dec))
				return;
			out.m_decode_ok = true;
			out.m_class_ok = true;

			double total_err = 0.0;
			uint32_t num_in_page = 0;
			double worst_err = -1.0;

			for (uint32_t i = 0; i < 16; i++)
			{
				if (!in_page_texel[i])
					continue;

				num_in_page++;

				const bool src_visible = (src[i].m_c[3] >= alpha_cutoff);
				const bool dec_visible = (dec[i].m_comps[3] >= alpha_cutoff);
				if (src_visible != dec_visible)
				{
					out.m_class_ok = false;
					if (out.m_class_texel == 0xFFFFFFFFu)
						out.m_class_texel = i;
				}

				const int dr = (int)src[i].m_c[0] - (int)dec[i].m_comps[0];
				const int dg = (int)src[i].m_c[1] - (int)dec[i].m_comps[1];
				const int db = (int)src[i].m_c[2] - (int)dec[i].m_comps[2];
				const double err = (double)(dr * dr + dg * dg + db * db);
				total_err += err;

				if (err > worst_err)
				{
					worst_err = err;
					out.m_worst_texel = i;
				}
			}

			if (out.m_class_texel == 0xFFFFFFFFu)
				out.m_class_texel = out.m_worst_texel;

			if (num_in_page)
				out.m_rgb_mse = total_err / (double)(num_in_page * 3);

			out.m_mse_ok = (out.m_rgb_mse <= max_rgb_mse);
		}

		static bool block_is_feasible(const block_eval& e)
		{
			return e.m_decode_ok && e.m_class_ok && e.m_mse_ok;
		}

		// Result of a constrained mode 6 pack attempt.
		struct packed_block
		{
			utils::block16 m_block;
			bool m_ok;
			packed_block() : m_ok(false) { m_block.m_vals[0] = m_block.m_vals[1] = 0; }
		};

		static const uint32_t g_weights4[16] =
		{
			0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64
		};

		static void put_bits(uint64_t& lo, uint64_t& hi, int& bit_ofs, uint64_t value, int num_bits)
		{
			for (int i = 0; i < num_bits; i++)
			{
				const uint64_t bit = (value >> i) & 1ULL;
				if (bit_ofs < 64)
					lo |= bit << bit_ofs;
				else
					hi |= bit << (bit_ofs - 64);
				bit_ofs++;
			}
		}

		// Directly packs a BC7 mode 6 block. Alpha endpoints are chosen so that
		// the supplied selector masks cannot move an in-page texel across the
		// cutoff. RGB endpoints are fitted by least squares over those masks.
		static bool pack_constrained_mode6(const utils::color_quad_u8 src[16],
			const bool in_page_texel[16], int alpha_cutoff, uint32_t selector_mask[16],
			uint8_t selectors[16], uint32_t alpha_lo, uint32_t alpha_hi,
			packed_block& out)
		{
			// selector_mask[] must already contain the alpha-feasible selectors.
			// Seed the selectors with a luma projection, clamped into the masks.
			int luma_min = 255, luma_max = 0;
			for (uint32_t i = 0; i < 16; i++)
			{
				const int l = src[i].get_luma();
				luma_min = std::min(luma_min, l);
				luma_max = std::max(luma_max, l);
			}

			for (uint32_t i = 0; i < 16; i++)
			{
				const int l = src[i].get_luma();
				const int ideal = (luma_max > luma_min) ? ((l - luma_min) * 15 + (luma_max - luma_min) / 2) / (luma_max - luma_min) : 0;
				int best = -1, best_dist = 0x7FFFFFFF;
				for (int s = 0; s < 16; s++)
				{
					if (!(selector_mask[i] & (1u << s)))
						continue;
					const int d = std::abs(s - ideal);
					if (d < best_dist)
					{
						best_dist = d;
						best = s;
					}
				}
				if (best < 0)
					return false;
				selectors[i] = (uint8_t)best;
			}

			double rgb_lo[3] = { 0, 0, 0 }, rgb_hi[3] = { 255, 255, 255 };

			for (int iter = 0; iter < 6; iter++)
			{
				// Least squares endpoints for the current selector assignment.
				for (int c = 0; c < 3; c++)
				{
					double A = 0, B = 0, C = 0, D = 0, E = 0;
					for (uint32_t i = 0; i < 16; i++)
					{
						const double u = (64.0 - g_weights4[selectors[i]]) / 64.0;
						const double v = g_weights4[selectors[i]] / 64.0;
						const double x = src[i].m_c[c];
						A += u * u; B += u * v; C += v * v; D += u * x; E += v * x;
					}
					const double det = A * C - B * B;
					if (std::fabs(det) < 1e-9)
					{
						double mean = 0;
						for (uint32_t i = 0; i < 16; i++)
							mean += src[i].m_c[c];
						mean /= 16.0;
						rgb_lo[c] = rgb_hi[c] = mean;
					}
					else
					{
						rgb_lo[c] = (D * C - E * B) / det;
						rgb_hi[c] = (A * E - B * D) / det;
					}
					rgb_lo[c] = std::min(255.0, std::max(0.0, rgb_lo[c]));
					rgb_hi[c] = std::min(255.0, std::max(0.0, rgb_hi[c]));
				}

				const uint32_t qlo[3] =
				{
					(uint32_t)clamp_int((int)std::floor(rgb_lo[0] + .5), 0, 255),
					(uint32_t)clamp_int((int)std::floor(rgb_lo[1] + .5), 0, 255),
					(uint32_t)clamp_int((int)std::floor(rgb_lo[2] + .5), 0, 255)
				};
				const uint32_t qhi[3] =
				{
					(uint32_t)clamp_int((int)std::floor(rgb_hi[0] + .5), 0, 255),
					(uint32_t)clamp_int((int)std::floor(rgb_hi[1] + .5), 0, 255),
					(uint32_t)clamp_int((int)std::floor(rgb_hi[2] + .5), 0, 255)
				};

				bool changed = false;
				for (uint32_t i = 0; i < 16; i++)
				{
					int best = -1;
					double best_err = std::numeric_limits<double>::max();
					for (int s = 0; s < 16; s++)
					{
						if (!(selector_mask[i] & (1u << s)))
							continue;
						const uint32_t w = g_weights4[s];
						double e = 0;
						for (int c = 0; c < 3; c++)
						{
							const int p = (int)interp_w(w, qlo[c], qhi[c]);
							const double d = (double)src[i].m_c[c] - p;
							e += d * d;
						}
						if (e < best_err)
						{
							best_err = e;
							best = s;
						}
					}
					if (best < 0)
						return false;
					if ((uint8_t)best != selectors[i])
					{
						selectors[i] = (uint8_t)best;
						changed = true;
					}
				}

				if (!changed && iter >= 2)
					break;
			}

			// Convert the fitted RGB endpoints back to 7-bit + p-bit form.
			const uint32_t qlo[3] =
			{
				(uint32_t)clamp_int((int)std::floor(rgb_lo[0] + .5), 0, 255),
				(uint32_t)clamp_int((int)std::floor(rgb_lo[1] + .5), 0, 255),
				(uint32_t)clamp_int((int)std::floor(rgb_lo[2] + .5), 0, 255)
			};
			const uint32_t qhi[3] =
			{
				(uint32_t)clamp_int((int)std::floor(rgb_hi[0] + .5), 0, 255),
				(uint32_t)clamp_int((int)std::floor(rgb_hi[1] + .5), 0, 255),
				(uint32_t)clamp_int((int)std::floor(rgb_hi[2] + .5), 0, 255)
			};

			if (alpha_lo > 255 || alpha_hi > 255)
				return false;

			for (uint32_t i = 0; i < 16; i++)
			{
				if (in_page_texel[i])
				{
					const uint32_t a = interp_w(g_weights4[selectors[i]], alpha_lo, alpha_hi);
					const bool src_visible = (src[i].m_c[3] >= alpha_cutoff);
					const bool dec_visible = (a >= (uint32_t)alpha_cutoff);
					if (src_visible != dec_visible)
						return false;
				}
			}

			// Sanity: anchor selector (texel 0) must fit its 3-bit field.
			if (selectors[0] > 7)
				return false;

			uint64_t lo = 0, hi = 0;
			int bit_ofs = 0;
			put_bits(lo, hi, bit_ofs, 1ULL << 6, 7);

			// Mode 6 shares one p-bit across all four low-endpoint components and
			// one across all four high-endpoint components. Pick p-bits that
			// reproduce the fitted RGB channels as closely as possible.
			uint32_t p0 = 0, p1 = 0;
			double best_p_err = std::numeric_limits<double>::max();
			for (uint32_t tp0 = 0; tp0 < 2; tp0++)
			{
				for (uint32_t tp1 = 0; tp1 < 2; tp1++)
				{
					double e = 0;
					for (int c = 0; c < 3; c++)
					{
						const int lo8 = (int)((qlo[c] & ~1u) | tp0);
						const int hi8 = (int)((qhi[c] & ~1u) | tp1);
						const double dl = lo8 - (int)qlo[c];
						const double dh = hi8 - (int)qhi[c];
						e += dl * dl + dh * dh;
					}
					// Alpha endpoints must remain exactly as selected.
					if (((alpha_lo & 1u) != tp0) || ((alpha_hi & 1u) != tp1))
						e += 1e6;
					if (e < best_p_err)
					{
						best_p_err = e;
						p0 = tp0;
						p1 = tp1;
					}
				}
			}

			const uint32_t rgb_lo8[3] =
			{
				(qlo[0] & ~1u) | p0, (qlo[1] & ~1u) | p0, (qlo[2] & ~1u) | p0
			};
			const uint32_t rgb_hi8[3] =
			{
				(qhi[0] & ~1u) | p1, (qhi[1] & ~1u) | p1, (qhi[2] & ~1u) | p1
			};

			put_bits(lo, hi, bit_ofs, rgb_lo8[0] >> 1, 7);
			put_bits(lo, hi, bit_ofs, rgb_hi8[0] >> 1, 7);
			put_bits(lo, hi, bit_ofs, rgb_lo8[1] >> 1, 7);
			put_bits(lo, hi, bit_ofs, rgb_hi8[1] >> 1, 7);
			put_bits(lo, hi, bit_ofs, rgb_lo8[2] >> 1, 7);
			put_bits(lo, hi, bit_ofs, rgb_hi8[2] >> 1, 7);
			put_bits(lo, hi, bit_ofs, alpha_lo >> 1, 7);
			put_bits(lo, hi, bit_ofs, alpha_hi >> 1, 7);
			put_bits(lo, hi, bit_ofs, p0, 1);
			put_bits(lo, hi, bit_ofs, p1, 1);
			put_bits(lo, hi, bit_ofs, selectors[0], 3);
			for (uint32_t i = 1; i < 16; i++)
				put_bits(lo, hi, bit_ofs, selectors[i], 4);

			if (bit_ofs != 128)
				return false;

			out.m_block.m_vals[0] = lo;
			out.m_block.m_vals[1] = hi;
			out.m_ok = true;
			return true;
		}

		// Builds a constrained mode 6 candidate. Returns false when mode 6
		// cannot keep the class of at least one in-page texel.
		static bool build_constrained_candidate(const utils::color_quad_u8 src[16],
			const bool in_page_texel[16], int alpha_cutoff, packed_block& out)
		{
			out = packed_block();

			bool has_visible = false, has_invisible = false;
			for (uint32_t i = 0; i < 16; i++)
			{
				if (!in_page_texel[i])
					continue;
				if (src[i].m_c[3] >= alpha_cutoff)
					has_visible = true;
				else
					has_invisible = true;
			}

			if (!has_visible && !has_invisible)
				return false;

			uint32_t alpha_lo = 0, alpha_hi = 0;
			uint32_t mask_all[16];

			if (!has_invisible)
			{
				alpha_lo = alpha_hi = 255;
				for (uint32_t i = 0; i < 16; i++)
					mask_all[i] = (i == 0) ? 0x00FFu : 0xFFFFu;
			}
			else if (!has_visible)
			{
				alpha_lo = alpha_hi = 0;
				for (uint32_t i = 0; i < 16; i++)
					mask_all[i] = (i == 0) ? 0x00FFu : 0xFFFFu;
			}
			else
			{
				// Mixed block: 0/255 endpoints give exact selector-controlled
				// alpha. Try both endpoint orders and keep the one that leaves
				// the most usable selectors (the anchor has to be checked too).
				bool found = false;
				int best_score = -1;
				uint32_t best_lo = 0, best_hi = 0;
				uint32_t best_masks[16];

				for (int rev = 0; rev < 2; rev++)
				{
					const uint32_t lo_v = rev ? 255u : 0u;
					const uint32_t hi_v = rev ? 0u : 255u;

					uint32_t masks[16];
					int score = 0;
					bool ok = true;

					for (uint32_t i = 0; i < 16; i++)
					{
						if (!in_page_texel[i])
						{
							masks[i] = 0xFFFF;
							continue;
						}

						const bool visible = (src[i].m_c[3] >= alpha_cutoff);
						uint32_t m = 0;
						for (uint32_t s = 0; s < 16; s++)
						{
							const uint32_t a = interp_w(g_weights4[s], lo_v, hi_v);
							if ((a >= (uint32_t)alpha_cutoff) == visible)
								m |= 1u << s;
						}

						// Texel 0 stores its selector in 3 bits (0..7).
						if (i == 0)
							m &= 0x00FFu;

						if (!m)
						{
							ok = false;
							break;
						}
						masks[i] = m;
						score += (int)popcount32(m);
					}

					if (ok && score > best_score)
					{
						best_score = score;
						best_lo = lo_v;
						best_hi = hi_v;
						memcpy(best_masks, masks, sizeof(best_masks));
						found = true;
					}
				}

				if (!found)
					return false;

				alpha_lo = best_lo;
				alpha_hi = best_hi;
				memcpy(mask_all, best_masks, sizeof(mask_all));

				// The selector mask depends on the endpoint order; pass the
				// matrix through the generic packer using those endpoints.
				uint8_t selectors[16];
				return pack_constrained_mode6(src, in_page_texel, alpha_cutoff, mask_all,
					selectors, alpha_lo, alpha_hi, out);
			}

			uint8_t selectors[16];
			return pack_constrained_mode6(src, in_page_texel, alpha_cutoff, mask_all,
				selectors, alpha_lo, alpha_hi, out);
		}

		// Encodes alpha-snapped source texels with bc7enc mode 6. This usually
		// produces a better RGB fit than the hand packed fallback while still
		// keeping alpha far away from the cutoff. Padding texels are snapped
		// too so they cannot drag the fit; they are never checked.
		static bool build_snapped_candidate(const utils::color_quad_u8 src[16],
			const bool in_page_texel[16], int alpha_cutoff,
			const bc7enc_compress_block_params& base_params, utils::block16& out)
		{
			color_rgba snapped[16];
			for (uint32_t i = 0; i < 16; i++)
			{
				snapped[i] = *reinterpret_cast<const color_rgba*>(&src[i]);
				snapped[i].m_c[3] = in_page_texel[i] && (src[i].m_c[3] >= alpha_cutoff) ? 255 : 0;
			}

			bc7enc_compress_block_params p;
			bc7enc_compress_block_params_init(&p);
			bc7enc_compress_block_params_init_linear_weights(&p);
			p.m_mode_mask = 1u << 6;
			p.m_max_partitions = 0;
			p.m_uber_level = std::min<uint32_t>(1u, base_params.m_uber_level);
			p.m_try_least_squares = true;
			p.m_mode17_partition_estimation_filterbank = false;
			p.m_quant_mode6_endpoints = false;
			p.m_force_alpha = true;

			bc7enc_compress_block(&out, snapped, &p);
			return true;
		}

		struct page_entry
		{
			size_t m_input_index;
			page_source m_src;
		};

		static int compare_page_entries(const void* pa, const void* pb)
		{
			const page_entry* a = (const page_entry*)pa;
			const page_entry* b = (const page_entry*)pb;

			if (a->m_src.m_page_y != b->m_src.m_page_y)
				return (a->m_src.m_page_y < b->m_src.m_page_y) ? -1 : 1;
			if (a->m_src.m_page_x != b->m_src.m_page_x)
				return (a->m_src.m_page_x < b->m_src.m_page_x) ? -1 : 1;
			if (a->m_src.m_width != b->m_src.m_width)
				return (a->m_src.m_width < b->m_src.m_width) ? -1 : 1;
			if (a->m_src.m_height != b->m_src.m_height)
				return (a->m_src.m_height < b->m_src.m_height) ? -1 : 1;

			const bool a_null = (a->m_src.m_rgba == nullptr);
			const bool b_null = (b->m_src.m_rgba == nullptr);
			if (a_null != b_null)
				return a_null ? -1 : 1;

			if (!a_null)
			{
				const size_t a_size = (size_t)a->m_src.m_width * a->m_src.m_height * 4;
				const size_t b_size = (size_t)b->m_src.m_width * b->m_src.m_height * 4;
				const size_t common = std::min(a_size, b_size);
				const int c = memcmp(a->m_src.m_rgba, b->m_src.m_rgba, common);
				if (c)
					return (c < 0) ? -1 : 1;
				if (a_size != b_size)
					return (a_size < b_size) ? -1 : 1;
			}

			// Exact duplicates produce identical output either way; keep the
			// comparison total for deterministic sorting.
			if (a->m_input_index != b->m_input_index)
				return (a->m_input_index < b->m_input_index) ? -1 : 1;
			return 0;
		}

		static bool source_is_valid(const page_source& src)
		{
			if ((!src.m_width) || (!src.m_height) || (!src.m_rgba))
				return false;
			if ((src.m_width > cMaxPageDimension) || (src.m_height > cMaxPageDimension))
				return false;

			const uint64_t blocks_x = (src.m_width + 3u) / 4u;
			const uint64_t blocks_y = (src.m_height + 3u) / 4u;
			if (blocks_x * blocks_y > (uint64_t)cMaxBlocksPerPage)
				return false;

			return true;
		}

		static bool encode_one_page(const page_source& src, const encode_params& params,
			page_texture& page_out, std::vector<encode_failure>& failures)
		{
			if (!source_is_valid(src))
			{
				encode_failure f;
				f.m_page_x = src.m_page_x;
				f.m_page_y = src.m_page_y;
				f.m_block_x = 0;
				f.m_block_y = 0;
				f.m_texel_x = 0;
				f.m_texel_y = 0;
				f.m_reason = cFailure_invalid_input;
				f.m_rgb_mse = 0.0;
				failures.push_back(f);
				return false;
			}

			const uint32_t width = src.m_width, height = src.m_height;
			const uint32_t padded_w = round_up_4(width), padded_h = round_up_4(height);

			utils::image_u8 image(width, height);
			for (uint32_t y = 0; y < height; y++)
			{
				for (uint32_t x = 0; x < width; x++)
				{
					const uint8_t* p = src.m_rgba + ((size_t)y * width + x) * 4;
					image(x, y).set(p[0], p[1], p[2], p[3]);
				}
			}
			image.crop_dup_borders(padded_w, padded_h);

			rdo_bc::rdo_bc_params rdo_params = params.m_bc7;
			rdo_params.m_dxgi_format = DXGI_FORMAT_BC7_UNORM;
			rdo_params.m_y_flip = false;

			rdo_bc::rdo_bc_encoder encoder;
			if ((!encoder.init(image, rdo_params)) || (!encoder.encode()))
			{
				encode_failure f;
				f.m_page_x = src.m_page_x;
				f.m_page_y = src.m_page_y;
				f.m_block_x = 0;
				f.m_block_y = 0;
				f.m_texel_x = 0;
				f.m_texel_y = 0;
				f.m_reason = cFailure_invalid_input;
				f.m_rgb_mse = 0.0;
				failures.push_back(f);
				return false;
			}

			const uint32_t blocks_x = (width + 3u) / 4u;
			const uint32_t blocks_y = (height + 3u) / 4u;
			const uint32_t total_blocks = blocks_x * blocks_y;

			const utils::block16* p_final = (const utils::block16*)encoder.get_blocks();
			const utils::block16* p_prerdo = (const utils::block16*)encoder.get_prerdo_blocks();

			bc7enc_compress_block_params snap_base;
			bc7enc_compress_block_params_init(&snap_base);
			snap_base.m_uber_level = (uint32_t)std::max(0, std::min(4, rdo_params.m_bc7_uber_level));

			std::vector<utils::block16> chosen(total_blocks);
			bool page_ok = true;

			for (uint32_t by = 0; by < blocks_y; by++)
			{
				for (uint32_t bx = 0; bx < blocks_x; bx++)
				{
					const uint32_t block_index = bx + by * blocks_x;

					utils::color_quad_u8 src_block[16];
					bool in_page[16];
					image.get_block(bx, by, 4, 4, src_block);
					for (uint32_t ty = 0; ty < 4; ty++)
						for (uint32_t tx = 0; tx < 4; tx++)
							in_page[tx + ty * 4] = (bx * 4 + tx < width) && (by * 4 + ty < height);

					const uint8_t* candidates[2];
					candidates[0] = (const uint8_t*)&p_final[block_index];
					candidates[1] = (const uint8_t*)&p_prerdo[block_index];
					const bool is_rdo_available = (rdo_params.m_rdo_lambda > 0.0f);

					utils::block16 constrained[2];
					int num_constrained = 0;
					{
						build_snapped_candidate(src_block, in_page, params.m_alpha_cutoff, snap_base, constrained[num_constrained]);
						num_constrained++;

						packed_block packed;
						if (build_constrained_candidate(src_block, in_page, params.m_alpha_cutoff, packed))
							constrained[num_constrained++] = packed.m_block;
					}

					// Bring every candidate into a single list so priority,
					// acceptance and failure reporting all see the same data.
					const uint8_t* all[4];
					block_eval evals[4];
					int num_candidates = 0;
					for (int c = 0; c < 2; c++)
					{
						if ((c == 0) && (!is_rdo_available))
							continue;
						all[num_candidates] = candidates[c];
						evaluate_block(all[num_candidates], src_block, in_page,
							params.m_alpha_cutoff, params.m_max_rgb_mse, evals[num_candidates]);
						num_candidates++;
					}
					for (int c = 0; c < num_constrained; c++)
					{
						all[num_candidates] = (const uint8_t*)&constrained[c];
						evaluate_block(all[num_candidates], src_block, in_page,
							params.m_alpha_cutoff, params.m_max_rgb_mse, evals[num_candidates]);
						num_candidates++;
					}

					// Priority: RDO result, initial bc7enc block, then the two
					// constrained fallbacks.
					int chosen_candidate = -1;
					for (int c = 0; c < num_candidates; c++)
					{
						if (block_is_feasible(evals[c]))
						{
							chosen_candidate = c;
							break;
						}
					}

					if (chosen_candidate >= 0)
					{
						memcpy(&chosen[block_index], all[chosen_candidate], sizeof(utils::block16));
						continue;
					}

					// No candidate worked. Report the precise coordinates from
					// the candidate that came closest in RGB error.
					page_ok = false;

					double best_mse = std::numeric_limits<double>::max();
					uint32_t report_texel = 0;
					bool any_class_fail = false;
					bool any_mse_fail = false;

					for (int c = 0; c < num_candidates; c++)
					{
						const block_eval& e = evals[c];
						if (!e.m_decode_ok)
							continue;

						any_class_fail = any_class_fail || (!e.m_class_ok);
						any_mse_fail = any_mse_fail || (!e.m_mse_ok);
						if (e.m_rgb_mse <= best_mse)
						{
							best_mse = e.m_rgb_mse;
							report_texel = e.m_class_ok ? e.m_worst_texel : e.m_class_texel;
						}
					}

					const uint32_t tx = report_texel & 3u;
					const uint32_t ty = report_texel >> 2;

					failure_reason reason;
					if (any_class_fail && any_mse_fail)
						reason = cFailure_alpha_class_and_rgb_mse;
					else if (any_class_fail)
						reason = cFailure_alpha_class;
					else
						reason = cFailure_rgb_mse;

					encode_failure f;
					f.m_page_x = src.m_page_x;
					f.m_page_y = src.m_page_y;
					f.m_block_x = bx;
					f.m_block_y = by;
					f.m_texel_x = bx * 4 + tx;
					f.m_texel_y = by * 4 + ty;
					f.m_reason = reason;
					f.m_rgb_mse = (best_mse == std::numeric_limits<double>::max()) ? 0.0 : best_mse;
					failures.push_back(f);
				}
			}

			if (!page_ok)
				return false;

			page_out.m_page_x = src.m_page_x;
			page_out.m_page_y = src.m_page_y;
			page_out.m_width = width;
			page_out.m_height = height;
			page_out.m_blocks_x = blocks_x;
			page_out.m_blocks_y = blocks_y;
			page_out.m_blocks = chosen;
			return true;
		}

		static bool compare_failures(const encode_failure& a, const encode_failure& b)
		{
			if (a.m_page_y != b.m_page_y) return a.m_page_y < b.m_page_y;
			if (a.m_page_x != b.m_page_x) return a.m_page_x < b.m_page_x;
			if (a.m_block_y != b.m_block_y) return a.m_block_y < b.m_block_y;
			if (a.m_block_x != b.m_block_x) return a.m_block_x < b.m_block_x;
			if (a.m_texel_y != b.m_texel_y) return a.m_texel_y < b.m_texel_y;
			if (a.m_texel_x != b.m_texel_x) return a.m_texel_x < b.m_texel_x;
			return (int)a.m_reason < (int)b.m_reason;
		}

	} // anonymous namespace

	encode_params::encode_params() :
		m_alpha_cutoff(128),
		m_max_rgb_mse(0.0)
	{
	}

	const page_texture* package::find(uint32_t page_x, uint32_t page_y) const
	{
		for (size_t i = 0; i < m_pages.size(); i++)
			if ((m_pages[i].m_page_x == page_x) && (m_pages[i].m_page_y == page_y))
				return &m_pages[i];
		return nullptr;
	}

	bool encode_pages(const page_source* pages, size_t count, const encode_params& params, package& out)
	{
		out.m_pages.clear();
		out.m_failures.clear();

		if (((!pages) && count) || (params.m_alpha_cutoff < 0) || (params.m_alpha_cutoff > 255) ||
			(!std::isfinite(params.m_max_rgb_mse)) || (params.m_max_rgb_mse < 0.0))
		{
			return false;
		}

		if (!count)
			return true;

		// The BC7 compressor's static tables must exist even if the caller
		// never encoded anything before.
		bc7enc_compress_block_init();

		std::vector<page_entry> entries(count);
		for (size_t i = 0; i < count; i++)
		{
			entries[i].m_input_index = i;
			entries[i].m_src = pages[i];
		}
		std::sort(entries.begin(), entries.end(), [](const page_entry& a, const page_entry& b)
		{
			return compare_page_entries(&a, &b) < 0;
		});

		for (size_t i = 0; i < entries.size(); i++)
		{
			page_texture page;
			std::vector<encode_failure> failures;
			if (encode_one_page(entries[i].m_src, params, page, failures))
			{
				out.m_pages.push_back(page);
			}
			else
			{
				for (size_t j = 0; j < failures.size(); j++)
					out.m_failures.push_back(failures[j]);
			}
		}

		std::sort(out.m_failures.begin(), out.m_failures.end(), compare_failures);

		return out.m_failures.empty();
	}

	bool decode_page(const page_texture& page, utils::image_u8& out)
	{
		if ((!page.m_width) || (!page.m_height) || (!page.m_blocks_x) || (!page.m_blocks_y))
			return false;
		if (page.m_blocks.size() != (size_t)page.m_blocks_x * page.m_blocks_y)
			return false;

		out.init(page.m_width, page.m_height);

		for (uint32_t by = 0; by < page.m_blocks_y; by++)
		{
			for (uint32_t bx = 0; bx < page.m_blocks_x; bx++)
			{
				bc7decomp::color_rgba dec[16];
				const utils::block16& block = page.m_blocks[bx + by * page.m_blocks_x];
				if (!bc7decomp::unpack_bc7(&block, dec))
					return false;

				for (uint32_t ty = 0; ty < 4; ty++)
				{
					const uint32_t y = by * 4 + ty;
					if (y >= page.m_height)
						break;
					for (uint32_t tx = 0; tx < 4; tx++)
					{
						const uint32_t x = bx * 4 + tx;
						if (x >= page.m_width)
							break;
						out(x, y).set(dec[tx + ty * 4].m_comps[0], dec[tx + ty * 4].m_comps[1],
							dec[tx + ty * 4].m_comps[2], dec[tx + ty * 4].m_comps[3]);
					}
				}
			}
		}

		return true;
	}

} // namespace alpha_page
