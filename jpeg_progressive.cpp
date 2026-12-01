// jpeg_progressive.cpp - Progressive (SOF2) JPEG scan writer for jpge.
//
// This file implements the progressive output path selected by
// jpge::params::m_progressive. It reuses the exact same color conversion,
// edge extension, downsampling, DCT and quantization as the baseline path
// (those run inside jpeg_encoder); here it only caches the quantized whole
// image coefficient blocks and emits the four fixed progressive scan groups:
//
//   1. interleaved DC first scan,        Ss=0 Se=0 Ah=0 Al=1 (all components)
//   2. one AC first scan per component,  Ss=1 Se=63 Ah=0 Al=1
//   3. interleaved DC refinement scan,   Ss=0 Se=0 Ah=1 Al=0 (all components)
//   4. one AC refinement scan per comp,  Ss=1 Se=63 Ah=1 Al=0
//
// The AC writers accumulate EOBRUN runs across adjacent blocks, and the
// refinement writer mirrors the canonical progressive refinement traversal
// (correction bits for already-significant coefficients interleaved with run
// skips, new +/-1 coefficients from formerly zero positions, ZRL and EOBRUN).
//
// Huffman tables are generated from the real symbol frequencies of the scan
// events. The event generator runs twice through the exact same code path
// (count mode then write mode), so statistics and packet writing can never
// disagree in event order.
#include "jpeg_progressive.h"

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <new>

namespace jpge
{
	namespace
	{
		// ---------------------------------------------------------------------
		// Canonical Huffman table construction from observed symbol frequencies.
		// ---------------------------------------------------------------------
		struct huff_tab
		{
			uint8 bits[17];    // bits[1..16] = number of codes of each length
			uint8 val[256];    // symbols, ordered by increasing code length
			uint32 code[256];  // canonical code for each symbol
			uint8 csize[256];  // canonical code length for each symbol
			uint32 freq[256];  // symbol frequencies (count mode)
		};

		struct hnode
		{
			uint32 w;
			int sym; // >= 0 for a leaf (0..255 real, 256 dummy), -1 for internal
			int l, r;
			int depth;
		};

		// Length-limit a code-length histogram to 16 bits while keeping a valid
		// prefix distribution (Kraft numerator normalized to 2^16).
		void enforce_max_code_size(int* num_codes, int max_code_size)
		{
			for (int i = max_code_size + 1; i <= 32; i++) num_codes[max_code_size] += num_codes[i];
			uint32 total = 0;
			for (int i = max_code_size; i > 0; i--)
				total += (((uint32)num_codes[i]) << (max_code_size - i));
			while (total != (1UL << max_code_size))
			{
				num_codes[max_code_size]--;
				for (int i = max_code_size - 1; i > 0; i--)
				{
					if (num_codes[i]) { num_codes[i]--; num_codes[i + 1] += 2; break; }
				}
				total--;
			}
		}

		// Builds a legal canonical Huffman table from freq[0..255]. A dummy leaf
		// with weight 1 participates in length shaping and is then dropped from
		// the emitted table (one code is left unused at the longest length), which
		// guarantees no real symbol receives the all-1 code.
		bool build_huff_tab(const uint32* freq, huff_tab& t)
		{
			// The destination may alias the source frequency array (caller passes
			// t.freq), so snapshot the counts before clearing the table.
			uint32 saved_freq[256];
			memcpy(saved_freq, freq, sizeof(saved_freq));
			memset(&t, 0, sizeof(t));
			memcpy(t.freq, saved_freq, sizeof(t.freq));

			int real_sym[256];
			uint32 real_w[256];
			int nreal = 0;
			for (int i = 0; i < 256; i++)
			{
				if (saved_freq[i]) { real_sym[nreal] = i; real_w[nreal] = saved_freq[i]; nreal++; }
			}
			if (nreal == 0) return false;

			// Build a Huffman tree with a small binary min-heap over node indices.
			hnode nodes[514];
			int nn = 0;
			int heap[514];
			int hn = 0;

			auto heap_less = [&](int a, int b) -> bool
			{
				if (nodes[a].w != nodes[b].w) return nodes[a].w < nodes[b].w;
				return a < b;
			};
			auto heap_push = [&](int idx)
			{
				int i = hn++;
				heap[i] = idx;
				while (i > 0)
				{
					int p = (i - 1) >> 1;
					if (!heap_less(heap[i], heap[p])) break;
					int tmp = heap[i]; heap[i] = heap[p]; heap[p] = tmp;
					i = p;
				}
			};
			auto heap_pop = [&]() -> int
			{
				int top = heap[0];
				heap[0] = heap[--hn];
				int i = 0;
				for (;;)
				{
					int l = (i << 1) + 1, r = l + 1, best = i;
					if (l < hn && heap_less(heap[l], heap[best])) best = l;
					if (r < hn && heap_less(heap[r], heap[best])) best = r;
					if (best == i) break;
					int tmp = heap[i]; heap[i] = heap[best]; heap[best] = tmp;
					i = best;
				}
				return top;
			};

			for (int i = 0; i < nreal; i++)
			{
				nodes[nn].w = real_w[i]; nodes[nn].sym = real_sym[i];
				nodes[nn].l = nodes[nn].r = -1; nodes[nn].depth = 0;
				heap_push(nn++);
			}
			// Dummy leaf (symbol 256, never emitted).
			nodes[nn].w = 1; nodes[nn].sym = 256;
			nodes[nn].l = nodes[nn].r = -1; nodes[nn].depth = 0;
			heap_push(nn++);

			while (hn > 1)
			{
				int a = heap_pop();
				int b = heap_pop();
				nodes[nn].w = nodes[a].w + nodes[b].w;
				nodes[nn].sym = -1;
				nodes[nn].l = a; nodes[nn].r = b; nodes[nn].depth = 0;
				heap_push(nn++);
			}
			int root = heap_pop();

			// Compute leaf depths.
			int dstack[514], sp = 0;
			dstack[sp++] = root;
			while (sp > 0)
			{
				int u = dstack[--sp];
				if (nodes[u].l >= 0)
				{
					nodes[nodes[u].l].depth = nodes[u].depth + 1;
					nodes[nodes[u].r].depth = nodes[u].depth + 1;
					dstack[sp++] = nodes[u].l;
					dstack[sp++] = nodes[u].r;
				}
			}

			int length_of[257]; memset(length_of, 0, sizeof(length_of));
			int num_codes[33]; memset(num_codes, 0, sizeof(num_codes));
			for (int u = 0; u < nn; u++)
			{
				if (nodes[u].sym >= 0)
				{
					int d = nodes[u].depth;
					if (d > 32) d = 32;
					length_of[nodes[u].sym] = d;
					num_codes[d]++;
				}
			}
			enforce_max_code_size(num_codes, 16);

			// Order real symbols by their tree depth (then symbol id) so the
			// enforced length buckets receive a sensible assignment.
			int order[256];
			for (int i = 0; i < nreal; i++) order[i] = real_sym[i];
			for (int i = 1; i < nreal; i++)
				for (int j = i; j > 0; j--)
				{
					int a = order[j - 1], b = order[j];
					int da = length_of[a] > 16 ? 16 : length_of[a];
					int db = length_of[b] > 16 ? 16 : length_of[b];
					if (da > db || (da == db && a > b)) { int tmp = order[j - 1]; order[j - 1] = order[j]; order[j] = tmp; }
					else break;
				}

			for (int l = 1; l <= 16; l++) t.bits[l] = static_cast<uint8>(num_codes[l]);

			// Drop the dummy from the highest non-empty bucket (it is not in val).
			for (int l = 16; l >= 1; l--)
			{
				if (t.bits[l]) { t.bits[l]--; break; }
			}

			int oi = 0;
			for (int l = 1; l <= 16; l++)
				for (int i = 0; i < t.bits[l]; i++)
				{
					t.val[oi] = static_cast<uint8>(order[oi]);
					++oi;
				}
			int nval = oi;
			if (nval != nreal) return false;

			// Canonical code assignment from bits/val.
			uint8 huff_size[257]; uint32 huff_code[257];
			int p = 0;
			for (int l = 1; l <= 16; l++)
				for (int i = 0; i < t.bits[l]; i++)
					huff_size[p++] = static_cast<uint8>(l);
			huff_size[p] = 0;

			uint32 code = 0;
			int si = huff_size[0];
			p = 0;
			while (huff_size[p])
			{
				while (huff_size[p] == si) huff_code[p++] = code++;
				code <<= 1;
				si++;
			}

			for (int ord = 0; ord < nval; ord++)
			{
				uint8 sym = t.val[ord];
				t.code[sym] = huff_code[ord];
				t.csize[sym] = huff_size[ord];
				// The reserved gap from the removed dummy must keep the all-1 code
				// unassigned to every real symbol.
				if (t.csize[sym] > 0 && t.code[sym] == ((1u << t.csize[sym]) - 1u))
					return false;
			}
			return true;
		}

		// Coarse AC value encoded in the Al=1 first scan. Amplitude and sign are
		// handled separately: the magnitude is shifted (truncated toward zero) and
		// the sign is re-applied, so a negative odd coefficient does not go through
		// an arithmetic right shift as its amplitude.
		inline int ac_first_coarse(int q)
		{
			if (q > 0) return q >> 1;
			if (q < 0) return -((-q) >> 1);
			return 0;
		}

		// Reconstructed coefficient state after the Al=1 AC first scan (the decoder
		// stores the Huffman value shifted left by Al).
		inline int ac_refine_base(int q)
		{
			if (q > 0) return q - (q & 1);
			if (q < 0) return q + ((-q) & 1);
			return 0;
		}

		inline int floor_log2_capped14(int T)
		{
			int r = 0;
			while (r < 14 && (1 << (r + 1)) <= T) r++;
			return r;
		}
	} // anonymous namespace

	struct progressive_backend::impl
	{
		output_stream* stream;
		bool write_ok;
		int mode; // 0 = frequency counting, 1 = bit writing

		int nc;
		int hs[3], vs[3];
		int img_w, img_h;
		int cbw[3], cbh[3];   // padded interleaved MCU block grid
		int nbw[3], nbh[3];   // natural per-component non-interleaved block grid
		int nblk[3];
		int32 qt[2][64];
		int16* coef[3];       // coef[c][(by*cbw[c]+bx)*64 + k], k in zigzag order

		uint8 obuf[2048];
		int opos;

		uint32 acc;           // pending entropy bits, right aligned
		int nacc;

		huff_tab dc[2], ac[2]; // table 0 = component 0 (Y), table 1 = components 1/2

		impl() : stream(NULL), write_ok(true), mode(0), nc(0), img_w(0), img_h(0), opos(0), acc(0), nacc(0)
		{
			for (int c = 0; c < 3; c++) { hs[c] = vs[c] = cbw[c] = cbh[c] = nbw[c] = nbh[c] = nblk[c] = 0; coef[c] = NULL; }
			memset(qt, 0, sizeof(qt));
		}
		~impl()
		{
			for (int c = 0; c < 3; c++) free(coef[c]);
		}

		bool init(output_stream* s, int n, const uint8 h[3], const uint8 v[3],
		          int w, int hh, const int cbw_[3], const int cbh_[3], const int32 q[2][64])
		{
			stream = s; write_ok = true; mode = 0;
			opos = 0; acc = 0; nacc = 0;
			nc = n; img_w = w; img_h = hh;
			for (int c = 0; c < 3; c++)
			{
				hs[c] = h[c]; vs[c] = v[c];
				cbw[c] = cbw_[c]; cbh[c] = cbh_[c];
				coef[c] = NULL; nblk[c] = 0;
			}
			memcpy(qt, q, sizeof(qt));

			int Hmax = 0, Vmax = 0;
			for (int c = 0; c < nc; c++)
			{
				if (hs[c] > Hmax) Hmax = hs[c];
				if (vs[c] > Vmax) Vmax = vs[c];
			}

			for (int c = 0; c < nc; c++)
			{
				// Same block-count formula as the decoder's calc_mcu_block_order().
				long long nw = ((((long long)img_w * hs[c] + (Hmax - 1)) / Hmax) + 7) / 8;
				long long nh = ((((long long)img_h * vs[c] + (Vmax - 1)) / Vmax) + 7) / 8;
				nbw[c] = (int)nw; nbh[c] = (int)nh;
				if (nbw[c] < 1) nbw[c] = 1;
				if (nbh[c] < 1) nbh[c] = 1;

				nblk[c] = cbw[c] * cbh[c];
				if (nblk[c] <= 0 || cbw[c] < nbw[c] || cbh[c] < nbh[c]) return false;

				// Check the multiply-add size before allocating the coefficient cache.
				uint64_t elems = (uint64_t)nblk[c] * 64u;
				if (elems > (uint64_t)((size_t)~0) / sizeof(int16)) return false;
				coef[c] = static_cast<int16*>(calloc((size_t)elems, sizeof(int16)));
				if (!coef[c]) return false;
			}
			return true;
		}

		int16* block_ptr(int c, int bx, int by)
		{
			return coef[c] + (static_cast<size_t>(by) * cbw[c] + bx) * 64;
		}

		bool store_block(int c, int bx, int by, const int16 coeff[64])
		{
			if (c < 0 || c >= nc) return false;
			if (bx < 0 || bx >= cbw[c] || by < 0 || by >= cbh[c]) return false;
			memcpy(block_ptr(c, bx, by), coeff, 64 * sizeof(int16));
			return true;
		}

		// ---- low level output ------------------------------------------------
		bool flush_obuf()
		{
			if (opos > 0)
			{
				if (!stream->put_buf(obuf, opos)) { write_ok = false; opos = 0; return false; }
				opos = 0;
			}
			return true;
		}
		void put_byte(uint8 b)
		{
			if (!write_ok) return;
			obuf[opos++] = b;
			if (opos == (int)sizeof(obuf)) flush_obuf();
		}
		void put_word(uint v) { put_byte(static_cast<uint8>(v >> 8)); put_byte(static_cast<uint8>(v & 0xFF)); }
		void put_marker(int marker) { put_byte(0xFF); put_byte(static_cast<uint8>(marker)); }
		void put_entropy_byte(uint8 b)
		{
			put_byte(b);
			if (b == 0xFF) put_byte(0x00); // FF byte stuffing inside entropy data
		}
		void put_bits(uint32 v, int n)
		{
			if (!write_ok || n <= 0) return;
			uint32 mask = (n >= 32) ? 0xFFFFFFFFu : ((1u << n) - 1u);
			acc = (acc << n) | (v & mask);
			nacc += n;
			while (nacc >= 8)
			{
				nacc -= 8;
				uint8 b = static_cast<uint8>((acc >> nacc) & 0xFFu);
				put_entropy_byte(b);
				acc = nacc ? (acc & ((1u << nacc) - 1u)) : 0;
			}
		}
		void align_entropy()
		{
			if (nacc > 0) put_bits((1u << (8 - nacc)) - 1u, 8 - nacc); // pad with 1 bits
			flush_obuf();
		}

		void huff_symbol(int kind /*0=DC 1=AC*/, int c, uint8 sym)
		{
			int tid = (c == 0) ? 0 : 1;
			if (mode == 0)
			{
				if (kind == 0) dc[tid].freq[sym]++; else ac[tid].freq[sym]++;
				return;
			}
			huff_tab& t = (kind == 0) ? dc[tid] : ac[tid];
			if (t.csize[sym] == 0) { write_ok = false; return; } // symbol has no defined code
			put_bits(t.code[sym], t.csize[sym]);
		}
		void raw_bits(uint32 v, int n) { if (mode == 1) put_bits(v, n); }

		// ---- markers ---------------------------------------------------------
		void emit_app0()
		{
			put_marker(0xE0);
			put_word(2 + 4 + 1 + 2 + 1 + 2 + 2 + 1 + 1); // same length as jpge's JFIF APP0
			put_byte(0x4A); put_byte(0x46); put_byte(0x49); put_byte(0x46); /* "JFIF" */
			put_byte(0);
			put_byte(1); put_byte(1); /* version 1.1 */
			put_byte(0);               /* density units */
			put_word(1); put_word(1); /* X/Y density */
			put_byte(0); put_byte(0); /* no thumbnail */
		}
		void emit_dqt()
		{
			int tables = (nc == 3) ? 2 : 1;
			for (int t = 0; t < tables; t++)
			{
				put_marker(0xDB);
				put_word(64 + 1 + 2);
				put_byte(static_cast<uint8>(t)); // Pq=0 (8 bit), Tq=t
				for (int j = 0; j < 64; j++) put_byte(static_cast<uint8>(qt[t][j]));
			}
		}
		void emit_sof2()
		{
			put_marker(0xC2); // SOF2 = progressive DCT
			put_word(3 * nc + 8);
			put_byte(8);
			put_word(img_h);
			put_word(img_w);
			put_byte(static_cast<uint8>(nc));
			for (int c = 0; c < nc; c++)
			{
				put_byte(static_cast<uint8>(c + 1));
				put_byte(static_cast<uint8>((hs[c] << 4) + vs[c]));
				put_byte(c > 0 ? 1 : 0); // quant table selector
			}
		}
		void emit_dht_one(const huff_tab& t, int id, bool ac_flag)
		{
			put_marker(0xC4);
			int length = 0;
			for (int i = 1; i <= 16; i++) length += t.bits[i];
			put_word(length + 2 + 1 + 16);
			put_byte(static_cast<uint8>(id + (ac_flag ? 0x10 : 0)));
			for (int i = 1; i <= 16; i++) put_byte(t.bits[i]);
			for (int i = 0; i < length; i++) put_byte(t.val[i]);
		}
		void emit_dhts()
		{
			emit_dht_one(dc[0], 0, false);
			emit_dht_one(ac[0], 0, true);
			if (nc == 3)
			{
				emit_dht_one(dc[1], 1, false);
				emit_dht_one(ac[1], 1, true);
			}
		}
		void emit_sos(const int* comp_ids, const int* dc_tabs, const int* ac_tabs, int n,
		              int ss, int se, int ah, int al)
		{
			put_marker(0xDA);
			put_word(2 + 1 + 2 * n + 3);
			put_byte(static_cast<uint8>(n));
			for (int i = 0; i < n; i++)
			{
				put_byte(static_cast<uint8>(comp_ids[i]));
				put_byte(static_cast<uint8>((dc_tabs[i] << 4) + ac_tabs[i]));
			}
			put_byte(static_cast<uint8>(ss));
			put_byte(static_cast<uint8>(se));
			put_byte(static_cast<uint8>((ah << 4) + al));
		}

		// ---- block order iterators ------------------------------------------
		// Interleaved MCU order, exactly matching jpeg_encoder::process_mcu_row and
		// the decoder's MCU block traversal: MCU raster, then per component its
		// h*v blocks in (ly outer, lx inner) order. Includes edge padding blocks.
		template <class F>
		void each_interleaved(F f)
		{
			int nmy = cbh[0] / vs[0];
			int nmx = cbw[0] / hs[0];
			for (int my = 0; my < nmy; my++)
			{
				for (int mx = 0; mx < nmx; mx++)
				{
					for (int c = 0; c < nc; c++)
					{
						for (int ly = 0; ly < vs[c]; ly++)
							for (int lx = 0; lx < hs[c]; lx++)
								f(c, mx * hs[c] + lx, my * vs[c] + ly);
					}
				}
			}
		}

		bool ac_first_block_all_zero(int c, int bidx)
		{
			int by = bidx / nbw[c], bx = bidx % nbw[c];
			const int16* q = block_ptr(c, bx, by);
			for (int k = 1; k < 64; k++)
				if (ac_first_coarse(q[k]) != 0) return false;
			return true;
		}

		bool ac_refine_block_has_new(int c, int bidx)
		{
			int by = bidx / nbw[c], bx = bidx % nbw[c];
			const int16* q = block_ptr(c, bx, by);
			for (int k = 1; k < 64; k++)
				if (ac_refine_base(q[k]) == 0 && q[k] != 0) return true;
			return false;
		}

		// ---- scan 1: interleaved DC first, Al=1 ------------------------------
		void gen_dc_first()
		{
			int pred[3] = { 0, 0, 0 };
			each_interleaved([&](int c, int bx, int by)
			{
				int q0 = block_ptr(c, bx, by)[0];
				// Arithmetic floor-by-2 coarse DC (portable equivalent of q0 >> 1).
				int cv = q0 / 2 - ((q0 < 0 && (q0 % 2 != 0)) ? 1 : 0);
				int diff = cv - pred[c];
				pred[c] = cv;

				int mag = diff < 0 ? -diff : diff;
				int nbits = 0;
				for (uint32 t = static_cast<uint32>(mag); t; t >>= 1) nbits++;

				huff_symbol(0, c, static_cast<uint8>(nbits));
				if (nbits)
				{
					uint32 mask = (1u << nbits) - 1u;
					uint32 bits = (diff < 0)
						? (static_cast<uint32>(diff - 1) & mask)
						: (static_cast<uint32>(diff) & mask);
					raw_bits(bits, nbits);
				}
			});
		}

		// ---- scan 3: interleaved DC refinement, Ah=1 Al=0 --------------------
		// One raw correction bit per block (the low bit of the original DC).
		void gen_dc_refine()
		{
			each_interleaved([&](int c, int bx, int by)
			{
				int q0 = block_ptr(c, bx, by)[0];
				raw_bits(static_cast<uint32>((q0 % 2 != 0) ? 1 : 0), 1);
			});
		}

		// ---- scan 2: per-component AC first, Ss=1 Se=63 Al=1 -----------------
		void gen_ac_first(int c)
		{
			int nb = nbw[c] * nbh[c];
			int b = 0;
			while (b < nb)
			{
				int by = b / nbw[c], bx = b % nbw[c];
				const int16* q = block_ptr(c, bx, by);

				int run_len = 0;
				for (int k = 1; k < 64; k++)
				{
					int cv = ac_first_coarse(q[k]);
					if (cv == 0) { run_len++; continue; }

					while (run_len >= 16)
					{
						huff_symbol(1, c, 0xF0); // ZRL
						run_len -= 16;
					}

					int mag = cv < 0 ? -cv : cv;
					int nbits = 1;
					for (uint32 t = static_cast<uint32>(mag); t >>= 1; ) nbits++;

					huff_symbol(1, c, static_cast<uint8>((run_len << 4) + nbits));
					uint32 mask = (1u << nbits) - 1u;
					if (cv < 0)
						raw_bits(static_cast<uint32>(cv - 1) & mask, nbits);
					else
						raw_bits(static_cast<uint32>(cv) & mask, nbits);
					run_len = 0;
				}

				// If the last coded coefficient is at spectral index 63 (no trailing
				// zeros), the decoder's bounded k-loop ends the block without reading
				// an EOB/EOBRUN symbol; emitting one would shift the next block.
				if (run_len == 0)
				{
					b += 1;
					continue;
				}

				// Terminate this block and accumulate the EOBRUN run across following
				// fully-zero blocks until the next block with a nonzero event, the
				// format limit (r<=14 -> T<=32767), or the end of the scan.
				int z = 0;
				while (b + 1 + z < nb && ac_first_block_all_zero(c, b + 1 + z)) z++;
				int T = 1 + z;
				if (T > 32767) T = 32767;
				int r = floor_log2_capped14(T);
				int ext = T - (1 << r);
				huff_symbol(1, c, static_cast<uint8>(r << 4)); // EOBRUN (size nibble 0)
				if (r) raw_bits(static_cast<uint32>(ext), r);

				b += T; // the EOBRUN symbol covers this block plus T-1 followers
			}
		}

		// ---- scan 4: per-component AC refinement, Ah=1 Al=0 ------------------
		void gen_ac_refine(int c)
		{
			int nb = nbw[c] * nbh[c];
			int b = 0;
			while (b < nb)
			{
				int by = b / nbw[c], bx = b % nbw[c];
				const int16* q = block_ptr(c, bx, by);

				int k = 1;

				// Emit all new-significant events (q = +/-1 at positions whose
				// first-scan base is zero), with ZRL chunks and correction bits for
				// already-significant coefficients encountered inside each run.
				for (;;)
				{
					int j = -1;
					for (int p = k; p <= 63; p++)
					{
						if (ac_refine_base(q[p]) == 0 && q[p] != 0) { j = p; break; }
					}
					if (j < 0) break;

					// Split runs longer than 15 zero-base positions with ZRL.
					for (;;)
					{
						int zc = 0;
						for (int p = k; p < j; p++) if (ac_refine_base(q[p]) == 0) zc++;
						if (zc <= 15) break;

						int zeros = 0, z16 = -1;
						for (int p = k; p <= 63; p++)
						{
							if (ac_refine_base(q[p]) == 0)
							{
								zeros++;
								if (zeros == 16) { z16 = p; break; }
							}
						}
						huff_symbol(1, c, 0xF0); // ZRL is read before its run walk
						for (int p = k; p < z16; p++)
						{
							if (ac_refine_base(q[p]) != 0)
								raw_bits(static_cast<uint32>((q[p] % 2 != 0) ? 1 : 0), 1);
						}
						k = z16 + 1;
					}

					int R = 0;
					for (int p = k; p < j; p++) if (ac_refine_base(q[p]) == 0) R++;

					huff_symbol(1, c, static_cast<uint8>((R << 4) | 0x01)); // new sig, size 1
					raw_bits(static_cast<uint32>(q[j] > 0 ? 1 : 0), 1);      // sign: 1=+1, 0=-1
					for (int p = k; p < j; p++)
					{
						if (ac_refine_base(q[p]) != 0)
							raw_bits(static_cast<uint32>((q[p] % 2 != 0) ? 1 : 0), 1);
					}
					k = j + 1;
				}

				int tail_k = k;

				// If the last new coefficient was placed at spectral index 63, the
				// decoder's bounded outer loop exits before reading another symbol,
				// so this block has no EOBRUN terminator and starts no group.
				if (tail_k > 63)
				{
					b += 1;
					continue;
				}

				// EOBRUN group: this block's remaining correction tail plus the maximal
				// run of following blocks that have no new-significant event.
				int g = 0;
				while (b + 1 + g < nb && !ac_refine_block_has_new(c, b + 1 + g)) g++;

				int T = 1 + g;
				if (T > 32767) T = 32767;
				int r = floor_log2_capped14(T);
				int ext = T - (1 << r);
				huff_symbol(1, c, static_cast<uint8>(r << 4));
				if (r) raw_bits(static_cast<uint32>(ext), r);

				// Correction bits for the declaring block's unprocessed tail.
				for (int p = tail_k; p <= 63; p++)
				{
					if (ac_refine_base(q[p]) != 0)
						raw_bits(static_cast<uint32>((q[p] % 2 != 0) ? 1 : 0), 1);
				}
				// Correction bits for every block covered by the EOBRUN run.
				for (int t = 1; t < T; t++)
				{
					int bb = b + t;
					int bby = bb / nbw[c], bbx = bb % nbw[c];
					const int16* qq = block_ptr(c, bbx, bby);
					for (int p = 1; p <= 63; p++)
					{
						if (ac_refine_base(qq[p]) != 0)
							raw_bits(static_cast<uint32>((qq[p] % 2 != 0) ? 1 : 0), 1);
					}
				}

				b += T;
			}
		}

		// ---- top level ------------------------------------------------------
		bool finish()
		{
			// Pass 1: count exactly the symbols the writers will emit. The generator
			// functions are the same ones used in write mode below.
			mode = 0;
			memset(dc, 0, sizeof(dc));
			memset(ac, 0, sizeof(ac));

			gen_dc_first();
			for (int c = 0; c < nc; c++) gen_ac_first(c);
			gen_dc_refine();
			for (int c = 0; c < nc; c++) gen_ac_refine(c);

			if (!build_huff_tab(dc[0].freq, dc[0])) return false;
			if (!build_huff_tab(ac[0].freq, ac[0])) return false;
			if (nc == 3)
			{
				if (!build_huff_tab(dc[1].freq, dc[1])) return false;
				if (!build_huff_tab(ac[1].freq, ac[1])) return false;
			}

			// Pass 2: write the file.
			mode = 1;
			write_ok = true;

			put_marker(0xD8); // SOI
			emit_app0();
			emit_dqt();
			emit_sof2();
			emit_dhts();

			// Scan group 1: interleaved DC first, Al=1.
			{
				int ids[3] = { 1, 2, 3 };
				int dct[3] = { 0, 1, 1 };
				int act[3] = { 0, 1, 1 };
				emit_sos(ids, dct, act, nc, 0, 0, 0, 1);
				gen_dc_first();
				align_entropy();
			}

			// Scan group 2: one AC first scan per component.
			for (int c = 0; c < nc; c++)
			{
				int id = c + 1;
				int tab = (c == 0) ? 0 : 1;
				emit_sos(&id, &tab, &tab, 1, 1, 63, 0, 1);
				gen_ac_first(c);
				align_entropy();
			}

			// Scan group 3: interleaved DC refinement, Ah=1 Al=0.
			{
				int ids[3] = { 1, 2, 3 };
				int dct[3] = { 0, 1, 1 };
				int act[3] = { 0, 1, 1 };
				emit_sos(ids, dct, act, nc, 0, 0, 1, 0);
				gen_dc_refine();
				align_entropy();
			}

			// Scan group 4: one AC refinement scan per component.
			for (int c = 0; c < nc; c++)
			{
				int id = c + 1;
				int tab = (c == 0) ? 0 : 1;
				emit_sos(&id, &tab, &tab, 1, 1, 63, 1, 0);
				gen_ac_refine(c);
				align_entropy();
			}

			put_marker(0xD9); // single EOI
			flush_obuf();
			return write_ok;
		}
	};

	progressive_backend::progressive_backend() : m_p(new(std::nothrow) impl())
	{
	}

	progressive_backend::~progressive_backend()
	{
		delete m_p;
	}

	bool progressive_backend::init(output_stream* stream, int nc, const uint8 hs[3], const uint8 vs[3],
	                              int img_w, int img_h, const int cbw[3], const int cbh[3],
	                              const int32 qt[2][64])
	{
		if (!m_p) return false;
		return m_p->init(stream, nc, hs, vs, img_w, img_h, cbw, cbh, qt);
	}

	bool progressive_backend::store_block(int component, int bx, int by, const int16 coeff[64])
	{
		if (!m_p) return false;
		return m_p->store_block(component, bx, by, coeff);
	}

	bool progressive_backend::finish()
	{
		if (!m_p) return false;
		return m_p->finish();
	}

	void progressive_backend::deinit()
	{
		// The impl destructor releases the coefficient cache; jpeg_encoder deletes
		// the backend object itself in deinit().
	}

} // namespace jpge
