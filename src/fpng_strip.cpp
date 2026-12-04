// fpng_strip.cpp - unlicense (see end of fpng.cpp)
//
// Strip (band) encoded PNG support with random row-range access.
//
// This is the single translation unit that #include's fpng.cpp, so it can reuse
// the compressor's precomputed Huffman tables, bit-packing macros, CRC/Adler code
// and strict PNG/FPNG decompressors. Do not also compile fpng.cpp into a target
// that links this file.
//
// Wire format (all multi-byte integers in an fdSI entry are big-endian):
//
//   IHDR                         standard PNG image header
//   fdEC  (ancillary, private)   82,36,147,227, version=1
//   fdSI  (ancillary, private)   strip index (bit ranges, see fpng_strip.h)
//   IDAT (one or more chunks)    ONE concatenated zlib stream
//   IEND
//
// The zlib stream is 0x78 0x01, then one independently restartable Deflate block
// per strip, then one Adler-32 over the whole filtered raster. Every strip starts
// a fresh Deflate block whose first PNG row uses filter 0 (None) so the block never
// needs the previous strip's scanline, and the RLE parser only ever references
// bytes 3/4 back inside the current row - a Deflate match can therefore never reach
// into a previous strip.
//
// Per RFC 1951, two compressed blocks are NOT byte aligned: the next block header
// begins immediately at the following bit. Only stored (raw) blocks and the end of
// the stream align to a byte boundary. The index therefore stores BIT ranges, not
// byte ranges, and they are coordinates into the concatenated IDAT payload only.
#include "fpng_strip.h"

#include "fpng.cpp"

#include <stdio.h>
#include <string.h>

namespace fpng
{
	static const uint32_t FPNG_STRIP_INDEX_VERSION = 1;
	static const uint8_t FPNG_STRIP_INDEX_MAGIC[4] = { 'f', 'd', 'S', 'I' };
	// Maximum payload carried by a single physical IDAT chunk. The logical stream is
	// unaffected; splitting only changes how it is packaged into PNG chunks.
	static const uint32_t FPNG_MAX_IDAT_PAYLOAD = 8192;
	// Largest payload of a single stored (raw) Deflate block.
	static const uint32_t FPNG_RAW_BLOCK_MAX = 65535;
	// Number of Deflate bits occupied by the 2-byte zlib wrapper header.
	static const uint64_t FPNG_ZLIB_HEADER_BITS = 16;

	struct strip_build_entry
	{
		uint32_t m_first_row;
		uint32_t m_num_rows;
		uint64_t m_bit_begin;
		uint64_t m_bit_end;
		uint32_t m_raw_crc32;
	};

	// LSB-first bit sink. Deflate packs bits into the low bits of bytes, exactly the
	// ordering these helpers produce.
	struct bit_writer
	{
		std::vector<uint8_t> m_bytes;
		uint64_t m_bit_buf;
		int m_bit_count;

		bit_writer() : m_bit_buf(0), m_bit_count(0) {}

		void put(uint32_t value, int num_bits)
		{
			assert(num_bits >= 0 && num_bits <= 16);
			assert((uint64_t)value < ((uint64_t)1 << num_bits));
			m_bit_buf |= ((uint64_t)value) << m_bit_count;
			m_bit_count += num_bits;
			while (m_bit_count >= 8)
			{
				m_bytes.push_back((uint8_t)m_bit_buf);
				m_bit_buf >>= 8;
				m_bit_count -= 8;
			}
		}

		void put_bytes(const uint8_t* p, uint32_t n)
		{
			for (uint32_t i = 0; i < n; i++)
				put(p[i], 8);
		}

		// Pad with zero bits up to the next byte boundary (end of stream / raw block).
		void align_to_byte()
		{
			if (m_bit_count)
			{
				m_bytes.push_back((uint8_t)m_bit_buf);
				m_bit_buf = 0;
				m_bit_count = 0;
			}
		}

		uint64_t bit_position() const { return (uint64_t)m_bytes.size() * 8 + (uint64_t)m_bit_count; }
	};

	static inline void put_be32(std::vector<uint8_t>& buf, uint32_t v)
	{
		uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
		buf.insert(buf.end(), b, b + 4);
	}

	static inline void put_be64(std::vector<uint8_t>& buf, uint64_t v)
	{
		for (int i = 7; i >= 0; i--)
			buf.push_back((uint8_t)(v >> (i * 8)));
	}

	static inline uint32_t read_be32(const uint8_t* p)
	{
		return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
	}

	static inline uint64_t read_be64(const uint8_t* p)
	{
		uint64_t v = 0;
		for (int i = 0; i < 8; i++)
			v = (v << 8) | p[i];
		return v;
	}

	// Read num_bits (up to 32) LSB-first from a byte buffer at an absolute bit pos.
	static inline uint32_t read_bits_at(const uint8_t* data, uint64_t bit_pos, int num_bits)
	{
		uint32_t value = 0;
		for (int i = 0; i < num_bits; i++)
		{
			uint64_t bp = bit_pos + i;
			if (data[bp >> 3] & (1u << (bp & 7)))
				value |= (1u << i);
		}
		return value;
	}

	static void append_png_chunk(std::vector<uint8_t>& out, const char type[4], const uint8_t* data, uint32_t len)
	{
		put_be32(out, len);
		out.insert(out.end(), reinterpret_cast<const uint8_t*>(type), reinterpret_cast<const uint8_t*>(type) + 4);
		if (len)
			out.insert(out.end(), data, data + len);

		uint32_t crc = fpng_crc32(type, 4, FPNG_CRC32_INIT);
		crc = fpng_crc32(data, len, crc);
		put_be32(out, crc);
	}

	// Build the filtered (PNG scanline) bytes of one strip. The strip's first row
	// uses filter 0 (None), every following row uses filter 2 (Up) against the row
	// immediately before it - which always lives inside the same strip. When
	// all_none is set every row uses filter 0; this is what the stored (raw) Deflate
	// path requires and is still a fully standards-conformant PNG.
	static void build_filtered_strip(const uint8_t* pImage, uint32_t w, uint32_t num_chans,
		uint32_t first_row, uint32_t num_rows, bool all_none, std::vector<uint8_t>& filtered)
	{
		const uint32_t bpl = w * num_chans;
		filtered.resize((bpl + 1) * num_rows);
		uint32_t out_ofs = 0;

		for (uint32_t dy = 0; dy < num_rows; dy++)
		{
			const uint32_t y = first_row + dy;
			const uint8_t* pSrc = pImage + (size_t)y * bpl;
			const uint8_t* pPrev = (dy && !all_none) ? pImage + (size_t)(y - 1) * bpl : nullptr;
			apply_filter(all_none ? 0 : (dy ? 2 : 0), (int)w, (int)num_rows, num_chans, bpl, pSrc, pPrev, &filtered[out_ofs]);
			out_ofs += 1 + bpl;
		}
	}

	// Emit one dynamic-Huffman Deflate block (no zlib header, no Adler) for a strip
	// of 3-channel data. The block is NOT byte padded at the end, so another block
	// header can follow at the very next bit. Returns the number of whole bytes
	// written and leaves the residual 0..7 bits in out_tail/out_tail_bits; 0 = error.
	static uint32_t emit_dyn_block_3(const uint8_t* pImg, uint32_t w, uint32_t h, bool bfinal,
		uint8_t* pDst, uint32_t dst_buf_size, uint8_t& out_tail, int& out_tail_bits)
	{
		const uint32_t bpl = 1 + w * 3;
		if (dst_buf_size < sizeof(g_dyn_huff_3))
			return 0;

		// g_dyn_huff_3 begins with the 2-byte zlib header; copy only the Deflate part.
		memcpy(pDst, g_dyn_huff_3 + 2, sizeof(g_dyn_huff_3) - 2);
		uint32_t dst_ofs = (uint32_t)(sizeof(g_dyn_huff_3) - 2);

		if (bfinal)
			pDst[0] |= 1;
		else
			pDst[0] &= (uint8_t)~1u;

		uint64_t bit_buf = DYN_HUFF_3_BITBUF;
		int bit_buf_size = DYN_HUFF_3_BITBUF_SIZE;

		const uint8_t* pSrc = pImg;
		uint32_t src_ofs = 0;

		for (uint32_t y = 0; y < h; y++)
		{
			const uint32_t end_src_ofs = src_ofs + bpl;
			const uint32_t filter_lit = pSrc[src_ofs++];
			PUT_BITS_CZ(g_dyn_huff_3_codes[filter_lit].m_code, g_dyn_huff_3_codes[filter_lit].m_code_size);

			uint32_t prev_lits;
			{
				uint32_t lits = READ_RGB_PIXEL(pSrc + src_ofs);
				PUT_BITS_CZ(g_dyn_huff_3_codes[lits & 0xFF].m_code, g_dyn_huff_3_codes[lits & 0xFF].m_code_size);
				PUT_BITS_CZ(g_dyn_huff_3_codes[(lits >> 8) & 0xFF].m_code, g_dyn_huff_3_codes[(lits >> 8) & 0xFF].m_code_size);
				PUT_BITS_CZ(g_dyn_huff_3_codes[(lits >> 16)].m_code, g_dyn_huff_3_codes[(lits >> 16)].m_code_size);
				src_ofs += 3;
				prev_lits = lits;
			}

			PUT_BITS_FLUSH;

			while (src_ofs < end_src_ofs)
			{
				uint32_t lits = READ_RGB_PIXEL(pSrc + src_ofs);
				if (lits == prev_lits)
				{
					uint32_t match_len = 3;
					uint32_t max_match_len = minimum<int>(255, (int)(end_src_ofs - src_ofs));
					while (match_len < max_match_len)
					{
						if (READ_RGB_PIXEL(pSrc + src_ofs + match_len) != lits)
							break;
						match_len += 3;
					}
					uint32_t adj_match_len = match_len - 3;
					PUT_BITS_CZ(g_dyn_huff_3_codes[g_defl_len_sym[adj_match_len]].m_code, g_dyn_huff_3_codes[g_defl_len_sym[adj_match_len]].m_code_size);
					PUT_BITS(adj_match_len & g_bitmasks[g_defl_len_extra[adj_match_len]], g_defl_len_extra[adj_match_len] + 1);
					src_ofs += match_len;
				}
				else
				{
					PUT_BITS_CZ(g_dyn_huff_3_codes[lits & 0xFF].m_code, g_dyn_huff_3_codes[lits & 0xFF].m_code_size);
					PUT_BITS_CZ(g_dyn_huff_3_codes[(lits >> 8) & 0xFF].m_code, g_dyn_huff_3_codes[(lits >> 8) & 0xFF].m_code_size);
					PUT_BITS_CZ(g_dyn_huff_3_codes[(lits >> 16)].m_code, g_dyn_huff_3_codes[(lits >> 16)].m_code_size);
					prev_lits = lits;
					src_ofs += 3;
				}
				PUT_BITS_FLUSH;
			}
		}

		assert(src_ofs == h * bpl);
		assert(bit_buf_size <= 7);
		PUT_BITS_CZ(g_dyn_huff_3_codes[256].m_code, g_dyn_huff_3_codes[256].m_code_size);

		// Drain whole bytes but deliberately do NOT pad to a boundary: the next block
		// header must begin at the very next bit. Only a 0..7 bit tail remains.
		while (bit_buf_size >= 8)
		{
			if ((dst_ofs + 1) > dst_buf_size)
				return 0;
			pDst[dst_ofs++] = (uint8_t)bit_buf;
			bit_buf >>= 8;
			bit_buf_size -= 8;
		}

		out_tail = (uint8_t)bit_buf;
		out_tail_bits = bit_buf_size;
		return dst_ofs;
	}

	// Emit one dynamic-Huffman Deflate block for a strip of 4-channel data.
	static uint32_t emit_dyn_block_4(const uint8_t* pImg, uint32_t w, uint32_t h, bool bfinal,
		uint8_t* pDst, uint32_t dst_buf_size, uint8_t& out_tail, int& out_tail_bits)
	{
		const uint32_t bpl = 1 + w * 4;
		if (dst_buf_size < sizeof(g_dyn_huff_4))
			return 0;

		memcpy(pDst, g_dyn_huff_4 + 2, sizeof(g_dyn_huff_4) - 2);
		uint32_t dst_ofs = (uint32_t)(sizeof(g_dyn_huff_4) - 2);

		if (bfinal)
			pDst[0] |= 1;
		else
			pDst[0] &= (uint8_t)~1u;

		uint64_t bit_buf = DYN_HUFF_4_BITBUF;
		int bit_buf_size = DYN_HUFF_4_BITBUF_SIZE;

		const uint8_t* pSrc = pImg;
		uint32_t src_ofs = 0;

		for (uint32_t y = 0; y < h; y++)
		{
			const uint32_t end_src_ofs = src_ofs + bpl;
			const uint32_t filter_lit = pSrc[src_ofs++];
			PUT_BITS_CZ(g_dyn_huff_4_codes[filter_lit].m_code, g_dyn_huff_4_codes[filter_lit].m_code_size);
			PUT_BITS_FLUSH;

			uint32_t prev_lits;
			{
				uint32_t lits = READ_LE32(pSrc + src_ofs);
				PUT_BITS_CZ(g_dyn_huff_4_codes[lits & 0xFF].m_code, g_dyn_huff_4_codes[lits & 0xFF].m_code_size);
				PUT_BITS_CZ(g_dyn_huff_4_codes[(lits >> 8) & 0xFF].m_code, g_dyn_huff_4_codes[(lits >> 8) & 0xFF].m_code_size);
				PUT_BITS_CZ(g_dyn_huff_4_codes[(lits >> 16) & 0xFF].m_code, g_dyn_huff_4_codes[(lits >> 16) & 0xFF].m_code_size);
				if (bit_buf_size >= 49)
					PUT_BITS_FLUSH;
				PUT_BITS_CZ(g_dyn_huff_4_codes[(lits >> 24)].m_code, g_dyn_huff_4_codes[(lits >> 24)].m_code_size);
				src_ofs += 4;
				prev_lits = lits;
			}

			PUT_BITS_FLUSH;

			while (src_ofs < end_src_ofs)
			{
				uint32_t lits = READ_LE32(pSrc + src_ofs);
				if (lits == prev_lits)
				{
					uint32_t match_len = 4;
					uint32_t max_match_len = minimum<int>(252, (int)(end_src_ofs - src_ofs));
					while (match_len < max_match_len)
					{
						if (READ_LE32(pSrc + src_ofs + match_len) != lits)
							break;
						match_len += 4;
					}
					uint32_t adj_match_len = match_len - 3;
					const uint32_t match_code_bits = g_dyn_huff_4_codes[g_defl_len_sym[adj_match_len]].m_code_size;
					const uint32_t len_extra_bits = g_defl_len_extra[adj_match_len];

					if (match_len == 4)
					{
						uint32_t lit_bits = g_dyn_huff_4_codes[lits & 0xFF].m_code_size + g_dyn_huff_4_codes[(lits >> 8) & 0xFF].m_code_size +
							g_dyn_huff_4_codes[(lits >> 16) & 0xFF].m_code_size + g_dyn_huff_4_codes[(lits >> 24)].m_code_size;
						if ((match_code_bits + len_extra_bits + 1) > lit_bits)
							goto do_literals4;
					}

					PUT_BITS_CZ(g_dyn_huff_4_codes[g_defl_len_sym[adj_match_len]].m_code, match_code_bits);
					PUT_BITS(adj_match_len & g_bitmasks[g_defl_len_extra[adj_match_len]], len_extra_bits + 1);
					src_ofs += match_len;
				}
				else
				{
				do_literals4:
					PUT_BITS_CZ(g_dyn_huff_4_codes[lits & 0xFF].m_code, g_dyn_huff_4_codes[lits & 0xFF].m_code_size);
					PUT_BITS_CZ(g_dyn_huff_4_codes[(lits >> 8) & 0xFF].m_code, g_dyn_huff_4_codes[(lits >> 8) & 0xFF].m_code_size);
					PUT_BITS_CZ(g_dyn_huff_4_codes[(lits >> 16) & 0xFF].m_code, g_dyn_huff_4_codes[(lits >> 16) & 0xFF].m_code_size);
					if (bit_buf_size >= 49)
						PUT_BITS_FLUSH;
					PUT_BITS_CZ(g_dyn_huff_4_codes[(lits >> 24)].m_code, g_dyn_huff_4_codes[(lits >> 24)].m_code_size);
					src_ofs += 4;
					prev_lits = lits;
				}
				PUT_BITS_FLUSH;
			}
		}

		assert(src_ofs == h * bpl);
		assert(bit_buf_size <= 7);
		PUT_BITS_CZ(g_dyn_huff_4_codes[256].m_code, g_dyn_huff_4_codes[256].m_code_size);

		// Drain whole bytes but deliberately do NOT pad to a boundary: the next block
		// header must begin at the very next bit. Only a 0..7 bit tail remains.
		while (bit_buf_size >= 8)
		{
			if ((dst_ofs + 1) > dst_buf_size)
				return 0;
			pDst[dst_ofs++] = (uint8_t)bit_buf;
			bit_buf >>= 8;
			bit_buf_size -= 8;
		}

		out_tail = (uint8_t)bit_buf;
		out_tail_bits = bit_buf_size;
		return dst_ofs;
	}

	// Emit a strip's dynamic block into scratch then append its whole bytes and
	// residual tail bits to the shared stream, preserving bit-level contiguity.
	static bool append_dyn_strip(bit_writer& bw, const uint8_t* filtered, uint32_t filtered_size,
		uint32_t w, uint32_t num_rows, uint32_t num_chans, bool bfinal, std::vector<uint8_t>& scratch)
	{
		scratch.resize((size_t)filtered_size * 2 + sizeof(g_dyn_huff_3) + 16);
		uint8_t tail = 0;
		int tail_bits = 0;
		uint32_t n = (num_chans == 3)
			? emit_dyn_block_3(filtered, w, num_rows, bfinal, scratch.data(), (uint32_t)scratch.size(), tail, tail_bits)
			: emit_dyn_block_4(filtered, w, num_rows, bfinal, scratch.data(), (uint32_t)scratch.size(), tail, tail_bits);
		if (!n)
			return false;
		bw.put_bytes(scratch.data(), n);
		if (tail_bits)
			bw.put(tail, tail_bits);
		return true;
	}

	// Emit a strip as stored (raw, BTYPE=0) Deflate blocks, byte aligned. Only the
	// final stored block of the final strip carries BFINAL.
	static void append_raw_strip(bit_writer& bw, const uint8_t* pSrc, uint32_t src_len, bool bfinal)
	{
		bw.align_to_byte();
		uint32_t src_ofs = 0;
		while (src_ofs < src_len)
		{
			uint32_t n = minimum<uint32_t>(FPNG_RAW_BLOCK_MAX, src_len - src_ofs);
			bool last = (src_ofs + n) == src_len;
			bw.put((last && bfinal) ? 1 : 0, 1);
			bw.put(0, 2); // BTYPE = stored
			bw.align_to_byte();
			bw.m_bytes.push_back((uint8_t)(n & 0xFF));
			bw.m_bytes.push_back((uint8_t)((n >> 8) & 0xFF));
			bw.m_bytes.push_back((uint8_t)(~n & 0xFF));
			bw.m_bytes.push_back((uint8_t)((~n >> 8) & 0xFF));
			bw.put_bytes(pSrc + src_ofs, n);
			src_ofs += n;
		}
	}

	bool fpng_encode_image_strip_to_memory(const void* pImage, uint32_t w, uint32_t h, uint32_t num_chans,
		uint32_t rows_per_strip, std::vector<uint8_t>& out_buf, uint32_t flags)
	{
		out_buf.resize(0);

		if (!endian_check())
		{
			assert(0);
			return false;
		}
		if ((w < 1) || (h < 1) || (w * (uint64_t)h > UINT32_MAX) || (w > FPNG_MAX_SUPPORTED_DIM) || (h > FPNG_MAX_SUPPORTED_DIM))
		{
			assert(0);
			return false;
		}
		if ((num_chans != 3) && (num_chans != 4))
		{
			assert(0);
			return false;
		}
		if (!pImage)
		{
			assert(0);
			return false;
		}

		if (rows_per_strip == 0)
			rows_per_strip = h;
		else if (rows_per_strip > h)
			rows_per_strip = h;

		const uint8_t* pImg = static_cast<const uint8_t*>(pImage);
		const uint32_t bpl = w * num_chans;

		// Forced-uncompressed strips use only filter 0 so the generic raw-block
		// decompressor can reconstruct them; otherwise first-row None / rest Up.
		const bool force_raw = (flags & FPNG_FORCE_UNCOMPRESSED) != 0;

		std::vector<strip_build_entry> entries;
		std::vector<uint8_t> scratch;
		bit_writer bw;
		bw.put(0x78, 8);
		bw.put(0x01, 8);

		uint32_t total_adler = FPNG_ADLER32_INIT;
		uint32_t row = 0;

		while (row < h)
		{
			uint32_t num_rows = minimum<uint32_t>(rows_per_strip, h - row);
			bool bfinal = (row + num_rows) == h;

			std::vector<uint8_t> filtered;
			build_filtered_strip(pImg, w, num_chans, row, num_rows, force_raw, filtered);
			total_adler = fpng_adler32(filtered.data(), filtered.size(), total_adler);

			const uint64_t bit_begin = bw.bit_position() - FPNG_ZLIB_HEADER_BITS;

			if (force_raw)
			{
				append_raw_strip(bw, filtered.data(), (uint32_t)filtered.size(), bfinal);
			}
			else if (!append_dyn_strip(bw, filtered.data(), (uint32_t)filtered.size(),
				w, num_rows, num_chans, bfinal, scratch))
			{
				assert(0);
				return false;
			}

			const uint64_t bit_end = bw.bit_position() - FPNG_ZLIB_HEADER_BITS;

			strip_build_entry e;
			e.m_first_row = row;
			e.m_num_rows = num_rows;
			e.m_bit_begin = bit_begin;
			e.m_bit_end = bit_end;

			// CRC-32 of the reconstructed, unfiltered raster bytes of the strip.
			uint32_t crc = FPNG_CRC32_INIT;
			for (uint32_t dy = 0; dy < num_rows; dy++)
				crc = fpng_crc32(pImg + (size_t)(row + dy) * bpl, bpl, crc);
			e.m_raw_crc32 = crc;

			entries.push_back(e);
			row += num_rows;
		}

		// End the single logical Deflate stream on a byte boundary, then its Adler-32.
		bw.align_to_byte();
		put_be32(bw.m_bytes, total_adler);
		const std::vector<uint8_t>& zlib = bw.m_bytes;
		const uint32_t idat_total = (uint32_t)zlib.size();

		// ---- Assemble the PNG container ----
		static const uint8_t s_png_sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
		static const uint8_t s_color_type[] = { 0x00, 0x00, 0x04, 0x02, 0x06 };
		out_buf.insert(out_buf.end(), s_png_sig, s_png_sig + 8);

		{
			uint8_t ihdr[13];
			ihdr[0] = (uint8_t)(w >> 24); ihdr[1] = (uint8_t)(w >> 16); ihdr[2] = (uint8_t)(w >> 8); ihdr[3] = (uint8_t)w;
			ihdr[4] = (uint8_t)(h >> 24); ihdr[5] = (uint8_t)(h >> 16); ihdr[6] = (uint8_t)(h >> 8); ihdr[7] = (uint8_t)h;
			ihdr[8] = 8;
			ihdr[9] = s_color_type[num_chans];
			ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
			append_png_chunk(out_buf, "IHDR", ihdr, sizeof(ihdr));
		}

		{
			uint8_t fdec[5] = { 82, 36, 147, 227, FPNG_FDEC_VERSION_STRIP };
			append_png_chunk(out_buf, "fdEC", fdec, sizeof(fdec));
		}

		{
			std::vector<uint8_t> index;
			index.insert(index.end(), FPNG_STRIP_INDEX_MAGIC, FPNG_STRIP_INDEX_MAGIC + 4);
			index.push_back((uint8_t)FPNG_STRIP_INDEX_VERSION);
			put_be32(index, w);
			put_be32(index, h);
			put_be32(index, num_chans);
			put_be32(index, rows_per_strip);
			put_be32(index, (uint32_t)entries.size());
			put_be32(index, idat_total);
			for (size_t i = 0; i < entries.size(); i++)
			{
				put_be32(index, entries[i].m_first_row);
				put_be32(index, entries[i].m_num_rows);
				put_be64(index, entries[i].m_bit_begin);
				put_be64(index, entries[i].m_bit_end);
				put_be32(index, entries[i].m_raw_crc32);
			}
			append_png_chunk(out_buf, "fdSI", index.data(), (uint32_t)index.size());
		}

		// One logical zlib stream, possibly split across several physical IDAT chunks.
		for (uint32_t ofs = 0; ofs < idat_total; )
		{
			uint32_t n = minimum<uint32_t>(FPNG_MAX_IDAT_PAYLOAD, idat_total - ofs);
			append_png_chunk(out_buf, "IDAT", zlib.data() + ofs, n);
			ofs += n;
		}

		append_png_chunk(out_buf, "IEND", nullptr, 0);
		return true;
	}

#ifndef FPNG_NO_STDIO
	bool fpng_encode_image_strip_to_file(const char* pFilename, const void* pImage, uint32_t w, uint32_t h,
		uint32_t num_chans, uint32_t rows_per_strip, uint32_t flags)
	{
		std::vector<uint8_t> out_buf;
		if (!fpng_encode_image_strip_to_memory(pImage, w, h, num_chans, rows_per_strip, out_buf, flags))
			return false;

		FILE* pFile = nullptr;
#ifdef _MSC_VER
		fopen_s(&pFile, pFilename, "wb");
#else
		pFile = fopen(pFilename, "wb");
#endif
		if (!pFile)
			return false;
		bool ok = fwrite(out_buf.data(), 1, out_buf.size(), pFile) == out_buf.size();
		return (fclose(pFile) != EOF) && ok;
	}
#endif

	// ---------------------------------------------------------------------------
	// Index parsing / validation
	// ---------------------------------------------------------------------------

	struct parsed_png
	{
		uint32_t m_width;
		uint32_t m_height;
		uint32_t m_channels;
		uint8_t m_fdec_version;
		bool m_have_fdec;
		bool m_have_index;
		std::vector<uint8_t> m_index_data;
		std::vector<uint8_t> m_idat;      // concatenated IDAT payload = logical zlib stream
	};

	static int strip_parse_png(const void* pImage, uint32_t image_size, parsed_png& out)
	{
		static const uint8_t s_png_sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
		out.m_width = 0;
		out.m_height = 0;
		out.m_channels = 0;
		out.m_fdec_version = 0xFF;
		out.m_have_fdec = false;
		out.m_have_index = false;
		out.m_index_data.clear();
		out.m_idat.clear();

		if ((!pImage) || (image_size < sizeof(s_png_sig) + sizeof(png_ihdr) + sizeof(png_iend)))
			return FPNG_STRIP_ERR_INVALID_ARG;
		if (memcmp(pImage, s_png_sig, 8) != 0)
			return FPNG_STRIP_ERR_NOT_PNG;

		const uint8_t* p = static_cast<const uint8_t*>(pImage) + 8;
		const uint8_t* p_end = static_cast<const uint8_t*>(pImage) + image_size;

		if ((size_t)(p_end - p) < sizeof(png_ihdr))
			return FPNG_STRIP_ERR_NOT_PNG;
		const png_ihdr& ihdr = *reinterpret_cast<const png_ihdr*>(p);
		if (READ_BE32(&ihdr.m_prefix.m_length) != IHDR_EXPECTED_LENGTH)
			return FPNG_STRIP_ERR_NOT_PNG;
		if (fpng_crc32(ihdr.m_prefix.m_type, 4 + IHDR_EXPECTED_LENGTH, FPNG_CRC32_INIT) != READ_BE32(&ihdr.m_crc32))
			return FPNG_STRIP_ERR_CHUNK_CRC;

		out.m_width = READ_BE32(&ihdr.m_width);
		out.m_height = READ_BE32(&ihdr.m_height);
		if (!out.m_width || !out.m_height || out.m_width > FPNG_MAX_SUPPORTED_DIM || out.m_height > FPNG_MAX_SUPPORTED_DIM)
			return FPNG_STRIP_ERR_BAD_INDEX;
		if ((uint64_t)out.m_width * out.m_height > (1ULL << 30))
			return FPNG_STRIP_ERR_BAD_INDEX;
		if (ihdr.m_bitdepth != 8 || ihdr.m_comp_method || ihdr.m_filter_method || ihdr.m_interlace_method)
			return FPNG_STRIP_ERR_BAD_INDEX;
		if (ihdr.m_color_type == 2)
			out.m_channels = 3;
		else if (ihdr.m_color_type == 6)
			out.m_channels = 4;
		else
			return FPNG_STRIP_ERR_BAD_INDEX;

		p += sizeof(png_ihdr);
		bool saw_iend = false;

		while (p < p_end)
		{
			if ((size_t)(p_end - p) < sizeof(png_chunk_prefix) + sizeof(uint32_t))
				return FPNG_STRIP_ERR_BAD_INDEX;

			const png_chunk_prefix* pChunk = reinterpret_cast<const png_chunk_prefix*>(p);
			uint32_t chunk_len = READ_BE32(&pChunk->m_length);
			if ((uint64_t)(p - static_cast<const uint8_t*>(pImage)) + sizeof(uint32_t) * 2 + (uint64_t)chunk_len + sizeof(uint32_t) > image_size)
				return FPNG_STRIP_ERR_BAD_INDEX;

			for (uint32_t i = 0; i < 4; i++)
			{
				uint8_t c = pChunk->m_type[i];
				bool upper = (c >= 65) && (c <= 90), lower = (c >= 97) && (c <= 122);
				if ((!upper) && (!lower))
					return FPNG_STRIP_ERR_BAD_INDEX;
			}

			const uint8_t* chunk_data = p + sizeof(uint32_t) * 2;
			uint32_t expected_crc = READ_BE32(chunk_data + chunk_len);

			// Every outer chunk CRC is verified - including IDAT, which the legacy
			// decoder skipped. A patched index cannot hide behind a stale CRC.
			uint32_t actual_crc = fpng_crc32(pChunk->m_type, 4, FPNG_CRC32_INIT);
			actual_crc = fpng_crc32(chunk_data, chunk_len, actual_crc);
			if (actual_crc != expected_crc)
				return FPNG_STRIP_ERR_CHUNK_CRC;

			char type[5] = { (char)pChunk->m_type[0], (char)pChunk->m_type[1], (char)pChunk->m_type[2], (char)pChunk->m_type[3], 0 };

			if (strcmp(type, "IEND") == 0)
			{
				saw_iend = true;
				p += sizeof(png_chunk_prefix) + chunk_len + sizeof(uint32_t);
				break;
			}
			else if (strcmp(type, "IDAT") == 0)
			{
				out.m_idat.insert(out.m_idat.end(), chunk_data, chunk_data + chunk_len);
			}
			else if (strcmp(type, "fdEC") == 0)
			{
				if (out.m_have_fdec || chunk_len != 5)
					return FPNG_STRIP_ERR_BAD_INDEX;
				if (chunk_data[0] != 82 || chunk_data[1] != 36 || chunk_data[2] != 147 || chunk_data[3] != 227)
					return FPNG_STRIP_ERR_BAD_INDEX;
				out.m_fdec_version = chunk_data[4];
				out.m_have_fdec = true;
			}
			else if (strcmp(type, "fdSI") == 0)
			{
				if (out.m_have_index)
					return FPNG_STRIP_ERR_BAD_INDEX; // duplicate index
				out.m_index_data.assign(chunk_data, chunk_data + chunk_len);
				out.m_have_index = true;
			}
			else
			{
				if ((type[0] & 32) == 0)
					return FPNG_STRIP_ERR_BAD_INDEX; // unknown critical chunk
			}

			p += sizeof(png_chunk_prefix) + chunk_len + sizeof(uint32_t);
		}

		if (!saw_iend || p != p_end)
			return FPNG_STRIP_ERR_BAD_INDEX;

		// A valid PNG without a strip index (a generic PNG or a version-0 FPNG file)
		// explicitly does not support random access rather than failing hard.
		if (!out.m_have_index)
			return FPNG_STRIP_ERR_NO_INDEX;

		// An index is present, so the marker must identify a supported strip version.
		if (!out.m_have_fdec || out.m_fdec_version != FPNG_FDEC_VERSION_STRIP)
			return FPNG_STRIP_ERR_BAD_VERSION;
		if (out.m_idat.size() < 6)
			return FPNG_STRIP_ERR_BAD_INDEX;

		return FPNG_STRIP_OK;
	}

	// Size of one on-disk index entry: 2 u32 row fields, 2 u64 bit ranges, 1 u32 crc.
	static const uint32_t FPNG_STRIP_ENTRY_SIZE = 4 + 4 + 8 + 8 + 4;
	static const uint32_t FPNG_STRIP_INDEX_HEADER_SIZE = 4 + 1 + 6 * 4;

	static int strip_validate_entries(const parsed_png& png, fpng_strip_index& idx)
	{
		const std::vector<uint8_t>& d = png.m_index_data;
		if (d.size() < FPNG_STRIP_INDEX_HEADER_SIZE)
			return FPNG_STRIP_ERR_BAD_INDEX;
		if (memcmp(d.data(), FPNG_STRIP_INDEX_MAGIC, 4) != 0)
			return FPNG_STRIP_ERR_BAD_INDEX;
		if (d[4] != FPNG_STRIP_INDEX_VERSION)
			return FPNG_STRIP_ERR_BAD_VERSION;

		const uint8_t* q = d.data() + 5;
		uint32_t iw = read_be32(q + 0);
		uint32_t ih = read_be32(q + 4);
		uint32_t ic = read_be32(q + 8);
		uint32_t rows_per_strip = read_be32(q + 12);
		uint32_t num_strips = read_be32(q + 16);
		uint32_t idat_total = read_be32(q + 20);
		q += 24;

		if (iw != png.m_width || ih != png.m_height || ic != png.m_channels)
			return FPNG_STRIP_ERR_BAD_INDEX;
		if (ic != 3 && ic != 4)
			return FPNG_STRIP_ERR_BAD_INDEX;
		if (rows_per_strip == 0 || num_strips == 0)
			return FPNG_STRIP_ERR_BAD_INDEX;
		if (idat_total != png.m_idat.size())
			return FPNG_STRIP_ERR_BAD_INDEX;
		if ((uint64_t)d.size() != (uint64_t)FPNG_STRIP_INDEX_HEADER_SIZE + (uint64_t)num_strips * FPNG_STRIP_ENTRY_SIZE)
			return FPNG_STRIP_ERR_BAD_INDEX;

		if (idat_total < 2 + 4 || png.m_idat[0] != 0x78 || png.m_idat[1] != 0x01)
			return FPNG_STRIP_ERR_BAD_INDEX;

		// Total Deflate payload bits available between the zlib header and Adler-32.
		const uint64_t total_deflate_bits = ((uint64_t)idat_total - 2 - 4) * 8;

		idx.m_width = iw;
		idx.m_height = ih;
		idx.m_channels = ic;
		idx.m_rows_per_strip = rows_per_strip;
		idx.m_idat_total = idat_total;
		idx.m_strips.resize(0);
		idx.m_strips.reserve(num_strips);

		uint32_t expected_row = 0;
		uint64_t expected_bit = 0;

		for (uint32_t i = 0; i < num_strips; i++)
		{
			fpng_strip_info e;
			e.m_first_row = read_be32(q + 0);
			e.m_num_rows = read_be32(q + 4);
			e.m_bit_begin = read_be64(q + 8);
			e.m_bit_end = read_be64(q + 16);
			e.m_raw_crc32 = read_be32(q + 24);
			q += FPNG_STRIP_ENTRY_SIZE;

			// Row coverage: ordered, contiguous, no overlap, no gaps.
			if (e.m_first_row != expected_row || e.m_num_rows == 0)
				return FPNG_STRIP_ERR_BAD_INDEX;
			if ((uint64_t)e.m_first_row + e.m_num_rows > ih)
				return FPNG_STRIP_ERR_BAD_INDEX;
			if (i + 1 < num_strips && e.m_num_rows != rows_per_strip)
				return FPNG_STRIP_ERR_BAD_INDEX;

			// Bit ranges: contiguous, non-empty, ordered, fully inside the stream.
			if (e.m_bit_begin != expected_bit || e.m_bit_end <= e.m_bit_begin)
				return FPNG_STRIP_ERR_BAD_INDEX;
			if (e.m_bit_end > total_deflate_bits)
				return FPNG_STRIP_ERR_OUT_OF_RANGE;

			const bool is_final_strip = (i + 1 == num_strips);
			const uint64_t abs_begin = FPNG_ZLIB_HEADER_BITS + e.m_bit_begin;

			// First block header: BFINAL in bit 0, BTYPE in bits 1..2.
			uint32_t bfinal = read_bits_at(png.m_idat.data(), abs_begin, 1);
			uint32_t btype = read_bits_at(png.m_idat.data(), abs_begin + 1, 2);
			if (btype != 0 && btype != 2)
				return FPNG_STRIP_ERR_BAD_INDEX;

			bool strip_final_bit = false;

			if (btype == 2)
			{
				// A compressed strip is exactly one dynamic-Huffman block, so its bit
				// range begins on a block header and BFINAL must match its position.
				if (bfinal != (is_final_strip ? 1u : 0u))
					return FPNG_STRIP_ERR_BAD_INDEX;
				strip_final_bit = (bfinal != 0);
			}
			else
			{
				// Stored blocks must be byte aligned; walk every header to prove the
				// range ends exactly on a block boundary.
				if ((abs_begin & 7) != 0)
					return FPNG_STRIP_ERR_BAD_INDEX;

				uint64_t cur = e.m_bit_begin;
				bool any = false;
				while (cur < e.m_bit_end)
				{
					const uint64_t abs_cur = FPNG_ZLIB_HEADER_BITS + cur;
					if ((abs_cur & 7) != 0)
						return FPNG_STRIP_ERR_BAD_INDEX;
					uint32_t hdr = read_bits_at(png.m_idat.data(), abs_cur, 3);
					uint32_t block_final = hdr & 1;
					const uint8_t* rb = png.m_idat.data() + (abs_cur >> 3);
					uint32_t len = (uint32_t)rb[1] | ((uint32_t)rb[2] << 8);
					uint32_t nlen = (uint32_t)rb[3] | ((uint32_t)rb[4] << 8);
					if (len != (nlen ^ 0xFFFF))
						return FPNG_STRIP_ERR_BAD_INDEX;
					if (any && block_final)
						return FPNG_STRIP_ERR_BAD_INDEX;
					strip_final_bit = (block_final != 0);
					cur += (uint64_t)(5 + len) * 8;
					any = true;
				}
				if (cur != e.m_bit_end || !any)
					return FPNG_STRIP_ERR_BAD_INDEX;
				if (strip_final_bit != is_final_strip)
					return FPNG_STRIP_ERR_BAD_INDEX;
			}

			expected_row = e.m_first_row + e.m_num_rows;
			expected_bit = e.m_bit_end;
			idx.m_strips.push_back(e);
		}

		if (expected_row != ih)
			return FPNG_STRIP_ERR_BAD_INDEX;

		// The final block's EOB is padded with zero bits to the byte boundary that
		// immediately precedes the Adler-32 trailer.
		const uint64_t last_end = idx.m_strips.back().m_bit_end;
		const uint64_t aligned_end = (last_end + 7) & ~(uint64_t)7;
		if (aligned_end != total_deflate_bits)
			return FPNG_STRIP_ERR_BAD_INDEX;
		for (uint64_t pad = last_end; pad < aligned_end; pad++)
		{
			if (read_bits_at(png.m_idat.data(), FPNG_ZLIB_HEADER_BITS + pad, 1) != 0)
				return FPNG_STRIP_ERR_BAD_INDEX;
		}

		return FPNG_STRIP_OK;
	}

	int fpng_strip_validate_index(const void* pImage, uint32_t image_size, fpng_strip_index& out_index)
	{
		parsed_png png;
		int status = strip_parse_png(pImage, image_size, png);
		if (status != FPNG_STRIP_OK)
			return status;
		return strip_validate_entries(png, out_index);
	}

#ifndef FPNG_NO_STDIO
	int fpng_strip_validate_index_file(const char* pFilename, fpng_strip_index& out_index)
	{
		FILE* pFile = nullptr;
#ifdef _MSC_VER
		fopen_s(&pFile, pFilename, "rb");
#else
		pFile = fopen(pFilename, "rb");
#endif
		if (!pFile)
			return FPNG_STRIP_ERR_INVALID_ARG;
		if (fseek(pFile, 0, SEEK_END) != 0) { fclose(pFile); return FPNG_STRIP_ERR_BAD_INDEX; }
		long fs = ftell(pFile);
		if (fs < 0 || (uint64_t)fs > UINT32_MAX) { fclose(pFile); return FPNG_STRIP_ERR_BAD_INDEX; }
		if (fseek(pFile, 0, SEEK_SET) != 0) { fclose(pFile); return FPNG_STRIP_ERR_BAD_INDEX; }
		std::vector<uint8_t> buf((size_t)fs);
		bool ok = fread(buf.data(), 1, buf.size(), pFile) == buf.size();
		fclose(pFile);
		if (!ok)
			return FPNG_STRIP_ERR_BAD_INDEX;
		return fpng_strip_validate_index(buf.data(), (uint32_t)buf.size(), out_index);
	}
#endif

	// ---------------------------------------------------------------------------
	// Random row-range decode
	// ---------------------------------------------------------------------------

	// Extract the bit range [bit_begin, bit_end) (Deflate-relative coordinates) into
	// a freshly byte-aligned buffer by re-reading bits LSB-first.
	static void extract_bit_range(const std::vector<uint8_t>& idat, uint64_t bit_begin, uint64_t bit_end,
		std::vector<uint8_t>& out)
	{
		const uint64_t abs_begin = FPNG_ZLIB_HEADER_BITS + bit_begin;
		const uint64_t num_bits = bit_end - bit_begin;
		const uint64_t num_bytes = (num_bits + 7) / 8;
		out.resize((size_t)num_bytes);

		uint64_t src_bit = abs_begin;
		for (uint64_t i = 0; i < num_bytes; i++)
		{
			uint8_t byte = 0;
			int take = (int)minimum<uint64_t>(8, num_bits - i * 8);
			for (int k = 0; k < take; k++)
			{
				uint64_t bp = src_bit++;
				if (idat[(size_t)(bp >> 3)] & (1u << (bp & 7)))
					byte |= (uint8_t)(1u << k);
			}
			out[i] = byte;
		}
	}

	static int strip_decode_one(const parsed_png& png, const fpng_strip_info& e,
		std::vector<uint8_t>& strip_pix)
	{
		std::vector<uint8_t> block_bits;
		extract_bit_range(png.m_idat, e.m_bit_begin, e.m_bit_end, block_bits);

		const uint64_t abs_begin = FPNG_ZLIB_HEADER_BITS + e.m_bit_begin;
		const uint32_t first_btype = read_bits_at(png.m_idat.data(), abs_begin + 1, 2);
		if (first_btype != 0 && first_btype != 2)
			return FPNG_STRIP_ERR_CORRUPT;

		if (first_btype == 2)
		{
			// One dynamic block: force BFINAL so it stands alone as a legal stream.
			block_bits[0] |= 1;
		}
		else
		{
			// A raw strip may hold several stored blocks; clear all BFINAL bits then
			// set it on the final block. The validator already proved this walk.
			uint32_t cur = 0;
			uint32_t last_hdr = 0;
			while (cur < block_bits.size())
			{
				block_bits[cur] &= (uint8_t)~1u;
				last_hdr = cur;
				uint32_t len = (uint32_t)block_bits[cur + 1] | ((uint32_t)block_bits[cur + 2] << 8);
				cur += 5 + len;
			}
			block_bits[last_hdr] |= 1;
		}

		// Standalone legal zlib stream: header, normalized block(s), Adler placeholder,
		// plus read-ahead slack for the bit reader.
		std::vector<uint8_t> single;
		single.reserve(2 + block_bits.size() + 8);
		single.push_back(0x78);
		single.push_back(0x01);
		single.insert(single.end(), block_bits.begin(), block_bits.end());
		const uint32_t zlib_len = (uint32_t)single.size() + 4;
		single.resize(zlib_len + 4, 0);

		const uint32_t w = png.m_width;
		strip_pix.resize((size_t)w * e.m_num_rows * png.m_channels);

		bool ok = false;
		// Decode in the file's native channel layout so the stored CRC covers exactly
		// the reconstructed bytes; channel conversion happens afterwards.
		if (png.m_channels == 3)
			ok = fpng_pixel_zlib_decompress_3<3>(single.data(), (uint32_t)single.size(), zlib_len, strip_pix.data(), w, e.m_num_rows);
		else
			ok = fpng_pixel_zlib_decompress_4<4>(single.data(), (uint32_t)single.size(), zlib_len, strip_pix.data(), w, e.m_num_rows);
		if (!ok)
			return FPNG_STRIP_ERR_CORRUPT;

		uint32_t crc = FPNG_CRC32_INIT;
		crc = fpng_crc32(strip_pix.data(), strip_pix.size(), crc);
		if (crc != e.m_raw_crc32)
			return FPNG_STRIP_ERR_CORRUPT;

		return FPNG_STRIP_OK;
	}

	static void strip_convert_row(const uint8_t* src, uint32_t src_chans, uint8_t* dst, uint32_t dst_chans, uint32_t w)
	{
		if (src_chans == dst_chans)
		{
			memcpy(dst, src, (size_t)w * src_chans);
			return;
		}
		for (uint32_t x = 0; x < w; x++)
		{
			dst[x * dst_chans + 0] = src[x * src_chans + 0];
			dst[x * dst_chans + 1] = src[x * src_chans + 1];
			dst[x * dst_chans + 2] = src[x * src_chans + 2];
			if (dst_chans == 4)
				dst[x * 4 + 3] = 0xFF; // 3 -> 4 expansion matches fpng_decode_memory()
		}
	}

	int fpng_decode_row_range(const void* pImage, uint32_t image_size,
		uint32_t first_row, uint32_t last_row, uint32_t desired_channels,
		std::vector<uint8_t>& out, fpng_strip_decode_stats* stats)
	{
		out.resize(0);
		if (stats)
			stats->reset();

		if ((!pImage) || (desired_channels != 3 && desired_channels != 4))
			return FPNG_STRIP_ERR_INVALID_ARG;

		// Validate everything about the index before allocating any output.
		parsed_png png;
		int status = strip_parse_png(pImage, image_size, png);
		if (status != FPNG_STRIP_OK)
			return status;

		fpng_strip_index idx;
		status = strip_validate_entries(png, idx);
		if (status != FPNG_STRIP_OK)
			return status;

		if (first_row >= last_row || last_row > idx.m_height)
			return FPNG_STRIP_ERR_OUT_OF_RANGE;

		// Locate the contiguous run of strips intersecting the half-open range.
		uint32_t first_strip = 0, last_strip = 0;
		bool found_first = false;
		for (uint32_t i = 0; i < (uint32_t)idx.m_strips.size(); i++)
		{
			const fpng_strip_info& e = idx.m_strips[i];
			uint32_t s0 = e.m_first_row;
			uint32_t s1 = e.m_first_row + e.m_num_rows;
			bool intersects = (s0 < last_row) && (s1 > first_row);
			if (intersects)
			{
				if (!found_first) { first_strip = i; found_first = true; }
				last_strip = i;
			}
		}
		if (!found_first)
			return FPNG_STRIP_ERR_OUT_OF_RANGE;

		const uint32_t w = idx.m_width;
		out.resize((size_t)(last_row - first_row) * w * desired_channels);

		uint32_t strips_touched = 0, rows_expanded = 0;
		uint64_t compressed_bits = 0;

		for (uint32_t i = first_strip; i <= last_strip; i++)
		{
			const fpng_strip_info& e = idx.m_strips[i];
			std::vector<uint8_t> strip_pix;
			status = strip_decode_one(png, e, strip_pix);
			if (status != FPNG_STRIP_OK)
			{
				out.resize(0);
				return status;
			}

			strips_touched++;
			rows_expanded += e.m_num_rows;
			compressed_bits += (e.m_bit_end - e.m_bit_begin);

			const uint32_t src_bpl = w * idx.m_channels;
			const uint32_t dst_bpl = w * desired_channels;

			for (uint32_t ly = 0; ly < e.m_num_rows; ly++)
			{
				uint32_t global_row = e.m_first_row + ly;
				if (global_row < first_row || global_row >= last_row)
					continue;
				const uint8_t* src_row = strip_pix.data() + (size_t)ly * src_bpl;
				uint8_t* dst_row = out.data() + (size_t)(global_row - first_row) * dst_bpl;
				strip_convert_row(src_row, idx.m_channels, dst_row, desired_channels, w);
			}
		}

		if (stats)
		{
			stats->m_strips_touched = strips_touched;
			stats->m_rows_expanded = rows_expanded;
			stats->m_compressed_bytes = (compressed_bits + 7) / 8;
		}
		return FPNG_STRIP_OK;
	}

#ifndef FPNG_NO_STDIO
	int fpng_decode_row_range_file(const char* pFilename,
		uint32_t first_row, uint32_t last_row, uint32_t desired_channels,
		std::vector<uint8_t>& out, fpng_strip_decode_stats* stats)
	{
		FILE* pFile = nullptr;
#ifdef _MSC_VER
		fopen_s(&pFile, pFilename, "rb");
#else
		pFile = fopen(pFilename, "rb");
#endif
		if (!pFile)
			return FPNG_STRIP_ERR_INVALID_ARG;
		if (fseek(pFile, 0, SEEK_END) != 0) { fclose(pFile); return FPNG_STRIP_ERR_BAD_INDEX; }
		long fs = ftell(pFile);
		if (fs < 0 || (uint64_t)fs > UINT32_MAX) { fclose(pFile); return FPNG_STRIP_ERR_BAD_INDEX; }
		if (fseek(pFile, 0, SEEK_SET) != 0) { fclose(pFile); return FPNG_STRIP_ERR_BAD_INDEX; }
		std::vector<uint8_t> buf((size_t)fs);
		bool ok = fread(buf.data(), 1, buf.size(), pFile) == buf.size();
		fclose(pFile);
		if (!ok)
			return FPNG_STRIP_ERR_BAD_INDEX;
		return fpng_decode_row_range(buf.data(), (uint32_t)buf.size(), first_row, last_row, desired_channels, out, stats);
	}
#endif

} // namespace fpng
