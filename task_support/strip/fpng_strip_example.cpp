// fpng_strip_example.cpp - unlicense
//
// Tiny end-to-end example: write a strip-capable FPNG PNG to disk, then read back
// only a handful of middle rows without inflating the rest of the image.
#include "fpng_strip.h"

#include <stdio.h>
#include <vector>

int main(int argc, char** argv)
{
	const char* pFilename = (argc > 1) ? argv[1] : "strip_example.png";

	fpng::fpng_init();

	const uint32_t w = 64, h = 64, channels = 4, rows_per_strip = 8;
	std::vector<uint8_t> image((size_t)w * h * channels);

	for (uint32_t y = 0; y < h; y++)
		for (uint32_t x = 0; x < w; x++)
		{
			uint8_t* px = &image[((size_t)y * w + x) * channels];
			px[0] = (uint8_t)(x * 4);          // R
			px[1] = (uint8_t)(y * 4);          // G
			px[2] = (uint8_t)((x + y) * 2);    // B
			px[3] = (y % 16 == 0) ? 0 : 255;   // a few fully transparent rows
		}

	if (!fpng::fpng_encode_image_strip_to_file(pFilename, image.data(), w, h, channels, rows_per_strip))
	{
		fprintf(stderr, "strip encode failed\n");
		return 1;
	}

	fpng::fpng_strip_index index;
	int status = fpng::fpng_strip_validate_index_file(pFilename, index);
	if (status != fpng::FPNG_STRIP_OK)
	{
		fprintf(stderr, "index validation failed: %d\n", status);
		return 1;
	}

	// Read only rows [20, 28), converted to 24bpp RGB.
	const uint32_t first_row = 20, last_row = 28, desired = 3;
	std::vector<uint8_t> rows;
	fpng::fpng_strip_decode_stats stats;
	status = fpng::fpng_decode_row_range_file(pFilename, first_row, last_row, desired, rows, &stats);
	if (status != fpng::FPNG_STRIP_OK)
	{
		fprintf(stderr, "row range decode failed: %d\n", status);
		return 1;
	}

	printf("decoded rows [%u,%u) in %u-channel output\n", first_row, last_row, desired);
	printf("strips touched = %u, rows expanded = %u, compressed bytes = %llu\n",
		stats.m_strips_touched, stats.m_rows_expanded, (unsigned long long)stats.m_compressed_bytes);

	// The range crosses one 8-row strip boundary, so exactly two strips are touched.
	if (stats.m_strips_touched != 2 || stats.m_rows_expanded != 2 * rows_per_strip)
	{
		fprintf(stderr, "unexpected expansion stats\n");
		return 1;
	}

	return 0;
}
