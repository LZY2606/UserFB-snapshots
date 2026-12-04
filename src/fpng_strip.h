// fpng_strip.h - unlicense (see end of fpng.cpp)
//
// Optional FPNG extension: strip (band) encoded PNG's with random row-range access.
//
// A strip PNG is still an entirely ordinary, standards-conformant PNG that any
// general purpose PNG decoder can read. The only additions are:
//   - the version byte carried in the private "fdEC" ancillary chunk, and
//   - one extra private ancillary index chunk ("fdSI") describing every strip.
//
// The compressed image data is a SINGLE valid zlib stream (one zlib wrapper, one
// Adler-32 checksum at the end). It is made of independently restartable Deflate
// blocks, one per strip, so a requested row range only has to inflate the strips
// it intersects. The index never stores uncompressed pixels: only row counts,
// compressed bit ranges and per-strip CRC-32's of the reconstructed raster.
#pragma once

#include "fpng.h"
#include <stdint.h>
#include <stddef.h>
#include <vector>

namespace fpng
{
	// Marker/version stored in the 5-byte private fdEC ancillary chunk.
	// Version 0 is the original single-block FPNG file and remains the default.
	// Version 1 is the strip-capable file described by this header.
	static const uint8_t FPNG_FDEC_VERSION_STRIP = 1;

	// Name of the private ancillary chunk that holds the strip index.
	static const char FPNG_STRIP_INDEX_CHUNK_TYPE[4] = { 'f', 'd', 'S', 'I' };

	// One entry of the strip index. Compressed ranges are BIT coordinates into the
	// *concatenated* IDAT payload (the single logical zlib stream), measured from the
	// first Deflate bit (the byte right after the 2-byte zlib header). PNG chunk
	// headers and CRC's are never part of those coordinates.
	struct fpng_strip_info
	{
		uint32_t m_first_row;       // index of the first image row held by this strip
		uint32_t m_num_rows;        // number of image rows (the final strip may be short)
		uint64_t m_bit_begin;       // first Deflate bit of this strip's block sequence
		uint64_t m_bit_end;         // one past the last Deflate bit of the strip
		uint32_t m_raw_crc32;       // CRC32 of the reconstructed, unfiltered raster bytes of the strip
	};

	// Result of validating/parsing a strip index. The index is treated strictly as
	// untrusted input: every field is range checked before any output allocation.
	struct fpng_strip_index
	{
		uint32_t m_width;
		uint32_t m_height;
		uint32_t m_channels;        // 3 or 4, as stored in the file
		uint32_t m_rows_per_strip;  // requested band height (last strip may contain fewer rows)
		uint32_t m_idat_total;      // total bytes of the concatenated IDAT / zlib stream
		std::vector<fpng_strip_info> m_strips;
	};

	// Extra error codes for strip/random-access operations. They deliberately do not
	// reuse FPNG_DECODE_NOT_FPNG: a malformed index is a hard error, not a hint to
	// hand the file to another decoder.
	enum
	{
		FPNG_STRIP_OK = 0,
		FPNG_STRIP_ERR_INVALID_ARG = FPNG_DECODE_FILE_SEEK_FAILED + 1,
		FPNG_STRIP_ERR_NOT_PNG,
		FPNG_STRIP_ERR_NO_INDEX,            // valid PNG, but no fdSI: random access is not available
		FPNG_STRIP_ERR_BAD_VERSION,
		FPNG_STRIP_ERR_BAD_INDEX,           // index failed structural validation (coverage/order/overlap/...)
		FPNG_STRIP_ERR_CHUNK_CRC,           // a PNG chunk's outer CRC32 did not match
		FPNG_STRIP_ERR_OUT_OF_RANGE,        // requested row range or indexed bit range is out of bounds
		FPNG_STRIP_ERR_CORRUPT,             // a strip's CRC32 / zlib check did not match
	};

	// ---- Encoding ----------------------------------------------------------------

	// Strip-aware encoding. The target number of rows per strip is given explicitly
	// and clamped to [1, h]. flags currently honors FPNG_FORCE_UNCOMPRESSED (stored
	// Deflate blocks, filter 0); the restartable per-strip blocks always use the
	// precomputed single-pass Huffman tables, so FPNG_ENCODE_SLOWER does not apply.
	// The ordinary fpng_encode_image_* entry points are untouched and keep producing
	// the exact original version-0 byte stream.
	bool fpng_encode_image_strip_to_memory(const void* pImage, uint32_t w, uint32_t h, uint32_t num_chans,
		uint32_t rows_per_strip, std::vector<uint8_t>& out_buf, uint32_t flags = 0);

#ifndef FPNG_NO_STDIO
	bool fpng_encode_image_strip_to_file(const char* pFilename, const void* pImage, uint32_t w, uint32_t h,
		uint32_t num_chans, uint32_t rows_per_strip, uint32_t flags = 0);
#endif

	// ---- Index / random access ---------------------------------------------------

	// Read-only counters describing how much work a random-access decode performed.
	// A caller can assert rows_expanded == number of rows in the intersected strips,
	// proving that strips before the requested range were never inflated.
	struct fpng_strip_decode_stats
	{
		uint32_t m_strips_touched;   // number of strips that had to be inflated
		uint32_t m_rows_expanded;    // number of image rows actually reconstructed
		uint64_t m_compressed_bytes; // compressed bytes consumed for those strips
		void reset() { m_strips_touched = 0; m_rows_expanded = 0; m_compressed_bytes = 0; }
	};

	// Strictly validate the file and its strip index without decoding any pixels.
	// Returns FPNG_STRIP_OK and fills *out_index on success. Returns
	// FPNG_STRIP_ERR_NO_INDEX for a valid PNG that simply has no strip index.
	int fpng_strip_validate_index(const void* pImage, uint32_t image_size, fpng_strip_index& out_index);

#ifndef FPNG_NO_STDIO
	int fpng_strip_validate_index_file(const char* pFilename, fpng_strip_index& out_index);
#endif

	// Decode the half-open row range [first_row, last_row). desired_channels must be
	// 3 or 4; all four channel conversions 3->3, 3->4, 4->3 and 4->4 are supported.
	//
	// Only the strips intersected by the range are inflated - the whole image is
	// never decoded first and cropped afterwards. out has (last_row-first_row) rows,
	// tightly packed with desired_channels bytes per pixel, and is byte-for-byte
	// identical to the matching rows of a full fpng_decode_memory() of the same file
	// (including the RGB channels of fully transparent pixels).
	int fpng_decode_row_range(const void* pImage, uint32_t image_size,
		uint32_t first_row, uint32_t last_row, uint32_t desired_channels,
		std::vector<uint8_t>& out, fpng_strip_decode_stats* stats = nullptr);

#ifndef FPNG_NO_STDIO
	int fpng_decode_row_range_file(const char* pFilename,
		uint32_t first_row, uint32_t last_row, uint32_t desired_channels,
		std::vector<uint8_t>& out, fpng_strip_decode_stats* stats = nullptr);
#endif

} // namespace fpng
