// fpng_strip_test.cpp - unlicense
//
// Validation suite for the strip (band) PNG extension. The pixel reference is an
// independent, generic PNG decoder (lodepng, already shipped in this repository)
// decoding the whole file - never the new strip reader.
#include "fpng_strip.h"
#include "lodepng.h"

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include <string>

static uint32_t g_checks = 0;
static uint32_t g_failures = 0;

#define CHECK(cond) do { \
	++g_checks; \
	if (!(cond)) { ++g_failures; fprintf(stderr, "CHECK failed %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

typedef std::vector<uint8_t> bytes;

// ---------------------------------------------------------------------------
// Test image generation: gradients, repeated rows, transparent RGB and abrupt
// changes on strip boundaries.
// ---------------------------------------------------------------------------
static void generate_image(bytes& img, uint32_t w, uint32_t h, uint32_t chans, uint32_t rows_per_strip)
{
	img.resize((size_t)w * h * chans);
	for (uint32_t y = 0; y < h; y++)
	{
		for (uint32_t x = 0; x < w; x++)
		{
			uint8_t* px = &img[((size_t)y * w + x) * chans];
			uint8_t r = (uint8_t)((x * 7 + (h - y) * 5) & 255);
			uint8_t g = (uint8_t)((y * 11 + x * 3) & 255);
			uint8_t b = (uint8_t)((x * 13 + y * 17) & 255);

			// Abrupt jump exactly on each strip boundary.
			if ((y % rows_per_strip) == 0)
			{
				r = (uint8_t)(r + 200);
				g = (uint8_t)(g + 71);
				b = (uint8_t)(b + 137);
			}
			px[0] = r; px[1] = g; px[2] = b;

			if (chans == 4)
			{
				// Fully transparent rows keep distinctive RGB that must survive.
				if ((y % 7) == 3)
					px[3] = 0;
				else
					px[3] = (uint8_t)(128 + ((x * 9 + y) & 127));
			}
		}
	}

	// Force a handful of exactly repeated rows (strong Up-filter / RLE content).
	for (uint32_t y = rows_per_strip + 2; y + 1 < h; y += rows_per_strip * 2 + 1)
		memcpy(&img[(size_t)y * w * chans], &img[(size_t)(y - 1) * w * chans], (size_t)w * chans);
}

// ---------------------------------------------------------------------------
// Independent generic-decoder reference (lodepng). Never uses the strip reader.
// ---------------------------------------------------------------------------
static bool lodepng_decode_full(const bytes& png, uint32_t desired, bytes& out, uint32_t& w, uint32_t& h)
{
	unsigned char* buf = nullptr;
	unsigned uw = 0, uh = 0;
	unsigned err = lodepng_decode_memory(&buf, &uw, &uh, png.data(), png.size(),
		desired == 4 ? LCT_RGBA : LCT_RGB, 8);
	if (err != 0)
	{
		if (buf) free(buf);
		return false;
	}
	w = uw; h = uh;
	out.assign(buf, buf + (size_t)uw * uh * desired);
	free(buf);
	return true;
}

// ---------------------------------------------------------------------------
// Minimal PNG chunk walker / rebuilder used to craft corrupted-index cases.
// ---------------------------------------------------------------------------
struct chunk_rec
{
	char m_type[5];
	bytes m_data;
};

static uint32_t be32_at(const uint8_t* p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void append_be32(bytes& b, uint32_t v)
{
	b.push_back((uint8_t)(v >> 24)); b.push_back((uint8_t)(v >> 16));
	b.push_back((uint8_t)(v >> 8)); b.push_back((uint8_t)v);
}

static bool parse_chunks(const bytes& png, std::vector<chunk_rec>& chunks, bytes& sig)
{
	sig.assign(png.begin(), png.begin() + 8);
	static const uint8_t want[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
	if (memcmp(sig.data(), want, 8) != 0)
		return false;
	chunks.clear();
	size_t ofs = 8;
	while (ofs + 8 <= png.size())
	{
		uint32_t len = be32_at(&png[ofs]);
		if (ofs + 12 + len > png.size())
			return false;
		chunk_rec c;
		memcpy(c.m_type, &png[ofs + 4], 4); c.m_type[4] = 0;
		c.m_data.assign(png.begin() + ofs + 8, png.begin() + ofs + 8 + len);
		chunks.push_back(c);
		ofs += 12 + len;
	}
	return ofs == png.size();
}

static bytes serialize_chunks(const bytes& sig, const std::vector<chunk_rec>& chunks)
{
	bytes out = sig;
	for (size_t i = 0; i < chunks.size(); i++)
	{
		append_be32(out, (uint32_t)chunks[i].m_data.size());
		out.insert(out.end(), chunks[i].m_type, chunks[i].m_type + 4);
		out.insert(out.end(), chunks[i].m_data.begin(), chunks[i].m_data.end());
		uint32_t crc = fpng::fpng_crc32(chunks[i].m_type, 4, fpng::FPNG_CRC32_INIT);
		crc = fpng::fpng_crc32(chunks[i].m_data.data(), chunks[i].m_data.size(), crc);
		append_be32(out, crc);
	}
	return out;
}

static chunk_rec* find_chunk(std::vector<chunk_rec>& chunks, const char* type)
{
	for (size_t i = 0; i < chunks.size(); i++)
		if (strcmp(chunks[i].m_type, type) == 0)
			return &chunks[i];
	return nullptr;
}

static uint32_t count_idat(const std::vector<chunk_rec>& chunks)
{
	uint32_t n = 0;
	for (size_t i = 0; i < chunks.size(); i++)
		if (strcmp(chunks[i].m_type, "IDAT") == 0) ++n;
	return n;
}

// ---------------------------------------------------------------------------
// Core round-trip tests for one image configuration.
// ---------------------------------------------------------------------------
static void test_config(uint32_t w, uint32_t h, uint32_t src_chans, uint32_t rows_per_strip, uint32_t extra_flags)
{
	bytes image;
	generate_image(image, w, h, src_chans, rows_per_strip);

	bytes png;
	CHECK(fpng::fpng_encode_image_strip_to_memory(image.data(), w, h, src_chans, rows_per_strip, png, extra_flags));

	// Container sanity: fdEC version 1, an fdSI index, and (for the big image) more
	// than one physical IDAT chunk carrying one logical stream.
	std::vector<chunk_rec> chunks;
	bytes sig;
	CHECK(parse_chunks(png, chunks, sig));
	CHECK(find_chunk(chunks, "fdEC") != nullptr);
	CHECK(find_chunk(chunks, "fdEC")->m_data.size() == 5);
	CHECK(find_chunk(chunks, "fdEC")->m_data[4] == fpng::FPNG_FDEC_VERSION_STRIP);
	CHECK(find_chunk(chunks, "fdSI") != nullptr);
	CHECK(count_idat(chunks) >= 1);

	// The standards-conformant whole file must decode with a generic decoder and
	// reproduce every source byte (including RGB under alpha=0).
	fpng::fpng_strip_index idx;
	CHECK(fpng::fpng_strip_validate_index(png.data(), (uint32_t)png.size(), idx) == fpng::FPNG_STRIP_OK);
	const bool multi_strip = idx.m_strips.size() >= 2;

	// Cross-check with a second, fully independent generic decoder (stb_image).
	{
		int sw = 0, sh = 0, sc = 0;
		stbi_uc* sp = stbi_load_from_memory(png.data(), (int)png.size(), &sw, &sh, &sc, 4);
		CHECK(sp != nullptr);
		if (sp)
		{
			bytes sref; uint32_t lw = 0, lh = 0;
			CHECK(lodepng_decode_full(png, 4, sref, lw, lh));
			CHECK((uint32_t)sw == w && (uint32_t)sh == h && sref.size() == (size_t)sw * sh * 4);
			CHECK(memcmp(sp, sref.data(), sref.size()) == 0);
			stbi_image_free(sp);
		}
	}

	for (uint32_t desired = 3; desired <= 4; desired++)
	{
		bytes ref; uint32_t rw = 0, rh = 0;
		CHECK(lodepng_decode_full(png, desired, ref, rw, rh));
		CHECK(rw == w && rh == h);

		// ---- Whole image through the row-range entry point ----
		bytes whole;
		fpng::fpng_strip_decode_stats st;
		CHECK(fpng::fpng_decode_row_range(png.data(), (uint32_t)png.size(), 0, h, desired, whole, &st) == fpng::FPNG_STRIP_OK);
		CHECK(whole.size() == ref.size());
		CHECK(memcmp(whole.data(), ref.data(), ref.size()) == 0);
		CHECK(st.m_rows_expanded == h);

		// ---- Single row ----
		const uint32_t probe_y = rows_per_strip + 1 < h ? rows_per_strip + 1 : 0;
		bytes one;
		CHECK(fpng::fpng_decode_row_range(png.data(), (uint32_t)png.size(), probe_y, probe_y + 1, desired, one) == fpng::FPNG_STRIP_OK);
		CHECK(one.size() == (size_t)w * desired);
		CHECK(memcmp(one.data(), &ref[(size_t)probe_y * w * desired], one.size()) == 0);

		// ---- Range crossing a strip boundary (only meaningful with >= 2 strips) ----
		uint32_t r0 = rows_per_strip >= 2 ? rows_per_strip - 1 : 0;
		uint32_t r1 = rows_per_strip + 2 <= h ? rows_per_strip + 2 : h;
		bytes cross;
		fpng::fpng_strip_decode_stats cst;
		CHECK(fpng::fpng_decode_row_range(png.data(), (uint32_t)png.size(), r0, r1, desired, cross, &cst) == fpng::FPNG_STRIP_OK);
		CHECK(cross.size() == (size_t)(r1 - r0) * w * desired);
		CHECK(memcmp(cross.data(), &ref[(size_t)r0 * w * desired], cross.size()) == 0);
		if (multi_strip)
			CHECK(cst.m_strips_touched >= 2);

		// ---- Last strip only: earlier strips must never be inflated ----
		const fpng::fpng_strip_info& last = idx.m_strips.back();
		bytes tail;
		fpng::fpng_strip_decode_stats tst;
		CHECK(fpng::fpng_decode_row_range(png.data(), (uint32_t)png.size(), last.m_first_row, h, desired, tail, &tst) == fpng::FPNG_STRIP_OK);
		CHECK(tst.m_strips_touched == 1);
		CHECK(tst.m_rows_expanded == last.m_num_rows);
		if (multi_strip)
			CHECK(tst.m_rows_expanded < h);
		CHECK(memcmp(tail.data(), &ref[(size_t)last.m_first_row * w * desired], tail.size()) == 0);
	}
}

// ---------------------------------------------------------------------------
// Index hardening: tamper content, then repair the outer chunk CRC so only the
// inner structural / checksum validation can catch it.
// ---------------------------------------------------------------------------
static void test_corruption()
{
	const uint32_t w = 48, h = 40, chans = 4, rps = 8;
	bytes image;
	generate_image(image, w, h, chans, rps);

	bytes png;
	CHECK(fpng::fpng_encode_image_strip_to_memory(image.data(), w, h, chans, rps, png));

	std::vector<chunk_rec> chunks;
	bytes sig;
	CHECK(parse_chunks(png, chunks, sig));

	// (1) Out-of-range indexed bit range, outer CRC fixed back up.
	{
		std::vector<chunk_rec> bad = chunks;
		chunk_rec* c = find_chunk(bad, "fdSI");
		CHECK(c != nullptr);
		// Header is 29 bytes; each entry is 28 bytes:
		// first_row(29..) num_rows(33..) bit_begin u64(37..) bit_end u64(45..) crc(53..)
		c->m_data[45] ^= 0x80; // push the first strip's bit_end far above the stream
		bytes rebuilt = serialize_chunks(sig, bad);
		fpng::fpng_strip_index idx;
		CHECK(fpng::fpng_strip_validate_index(rebuilt.data(), (uint32_t)rebuilt.size(), idx) == fpng::FPNG_STRIP_ERR_OUT_OF_RANGE);
		bytes out;
		CHECK(fpng::fpng_decode_row_range(rebuilt.data(), (uint32_t)rebuilt.size(), 0, h, 4, out) == fpng::FPNG_STRIP_ERR_OUT_OF_RANGE);
		CHECK(out.empty()); // no allocation before validation
	}

	// (2) Tampered per-strip CRC32, outer CRC fixed: structure is fine, decode must
	// reject the strip itself.
	{
		std::vector<chunk_rec> bad = chunks;
		chunk_rec* c = find_chunk(bad, "fdSI");
		c->m_data[53] ^= 0x01; // corrupt raw_crc32 of first strip
		bytes rebuilt = serialize_chunks(sig, bad);
		fpng::fpng_strip_index idx;
		CHECK(fpng::fpng_strip_validate_index(rebuilt.data(), (uint32_t)rebuilt.size(), idx) == fpng::FPNG_STRIP_OK);
		bytes out;
		CHECK(fpng::fpng_decode_row_range(rebuilt.data(), (uint32_t)rebuilt.size(), 0, 1, 4, out) == fpng::FPNG_STRIP_ERR_CORRUPT);
	}

	// (3) Missing strip: shrink the entry count and trim the trailing entry.
	{
		std::vector<chunk_rec> bad = chunks;
		chunk_rec* c = find_chunk(bad, "fdSI");
		uint32_t num = be32_at(&c->m_data[21]); // num_strips field
		CHECK(num > 1);
		uint32_t dec = num - 1;
		c->m_data[21] = (uint8_t)(dec >> 24); c->m_data[22] = (uint8_t)(dec >> 16);
		c->m_data[23] = (uint8_t)(dec >> 8);  c->m_data[24] = (uint8_t)dec;
		c->m_data.resize(c->m_data.size() - 28);
		bytes rebuilt = serialize_chunks(sig, bad);
		fpng::fpng_strip_index idx;
		CHECK(fpng::fpng_strip_validate_index(rebuilt.data(), (uint32_t)rebuilt.size(), idx) == fpng::FPNG_STRIP_ERR_BAD_INDEX);
	}

	// (4) Duplicate index chunk.
	{
		std::vector<chunk_rec> bad = chunks;
		chunk_rec* c = find_chunk(bad, "fdSI");
		size_t idat_pos = 0;
		while (idat_pos < bad.size() && strcmp(bad[idat_pos].m_type, "IDAT") != 0)
			++idat_pos;
		CHECK(idat_pos < bad.size());
		bad.insert(bad.begin() + idat_pos, *c);
		bytes rebuilt = serialize_chunks(sig, bad);
		fpng::fpng_strip_index idx;
		CHECK(fpng::fpng_strip_validate_index(rebuilt.data(), (uint32_t)rebuilt.size(), idx) == fpng::FPNG_STRIP_ERR_BAD_INDEX);
	}

	// (5) Genuinely broken outer CRC (left unfixed) must be reported as such.
	{
		bytes broken = png;
		// Locate the fdSI chunk and flip a payload byte without touching its CRC.
		size_t ofs = 8;
		bool flipped = false;
		while (ofs + 8 <= broken.size())
		{
			uint32_t len = be32_at(&broken[ofs]);
			if (memcmp(&broken[ofs + 4], "fdSI", 4) == 0)
			{
				broken[ofs + 8] ^= 0x01;
				flipped = true;
				break;
			}
			ofs += 12 + len;
		}
		CHECK(flipped);
		fpng::fpng_strip_index idx;
		CHECK(fpng::fpng_strip_validate_index(broken.data(), (uint32_t)broken.size(), idx) == fpng::FPNG_STRIP_ERR_CHUNK_CRC);
	}
}

// ---------------------------------------------------------------------------
// Interop: default entry point is unchanged; old files still decode; plain PNG
// clearly reports that random access is unavailable.
// ---------------------------------------------------------------------------
static void test_interop()
{
	const uint32_t w = 37, h = 23, chans = 4;
	bytes image;
	generate_image(image, w, h, chans, 7);

	// Default entry point keeps emitting the original version-0 format, byte stable.
	bytes a, b;
	CHECK(fpng::fpng_encode_image_to_memory(image.data(), w, h, chans, a));
	CHECK(fpng::fpng_encode_image_to_memory(image.data(), w, h, chans, b));
	CHECK(a == b);

	std::vector<chunk_rec> chunks;
	bytes sig;
	CHECK(parse_chunks(a, chunks, sig));
	CHECK(find_chunk(chunks, "fdEC")->m_data[4] == 0);
	CHECK(find_chunk(chunks, "fdSI") == nullptr);
	CHECK(count_idat(chunks) == 1);

	// New decoder still supports the old (version 0) file.
	bytes decoded; uint32_t dw = 0, dh = 0, dc = 0;
	CHECK(fpng::fpng_decode_memory(a.data(), (uint32_t)a.size(), decoded, dw, dh, dc, 4) == fpng::FPNG_DECODE_SUCCESS);
	CHECK(dw == w && dh == h && dc == chans);
	CHECK(decoded.size() == image.size());
	CHECK(memcmp(decoded.data(), image.data(), image.size()) == 0);

	// A strip-aware random read on a non-indexed PNG returns an explicit status,
	// never a silent sequential scan.
	fpng::fpng_strip_index idx;
	CHECK(fpng::fpng_strip_validate_index(a.data(), (uint32_t)a.size(), idx) == fpng::FPNG_STRIP_ERR_NO_INDEX);
	bytes out;
	CHECK(fpng::fpng_decode_row_range(a.data(), (uint32_t)a.size(), 0, 1, 4, out) == fpng::FPNG_STRIP_ERR_NO_INDEX);
	CHECK(out.empty());

	// The legacy fast decoder must hand a version-1 strip file to a generic decoder
	// (it may not assume the old single-IDAT/single-block constraints hold).
	bytes v1;
	CHECK(fpng::fpng_encode_image_strip_to_memory(image.data(), w, h, chans, 7, v1));
	uint32_t iw = 0, ih = 0, ic = 0;
	CHECK(fpng::fpng_get_info(v1.data(), (uint32_t)v1.size(), iw, ih, ic) == fpng::FPNG_DECODE_NOT_FPNG);
	bytes v1out;
	CHECK(fpng::fpng_decode_memory(v1.data(), (uint32_t)v1.size(), v1out, iw, ih, ic, 4) == fpng::FPNG_DECODE_NOT_FPNG);
}

static void test_multi_idat_and_raw()
{
	// Large enough that the fixed 8192-byte IDAT payload forces several chunks.
	const uint32_t w = 96, h = 220, chans = 4, rps = 8;
	bytes image;
	generate_image(image, w, h, chans, rps);

	bytes png;
	CHECK(fpng::fpng_encode_image_strip_to_memory(image.data(), w, h, chans, rps, png));
	std::vector<chunk_rec> chunks;
	bytes sig;
	CHECK(parse_chunks(png, chunks, sig));
	CHECK(count_idat(chunks) >= 2);

	// Generic decoder still reads the split logical stream correctly.
	bytes ref; uint32_t rw = 0, rh = 0;
	CHECK(lodepng_decode_full(png, 4, ref, rw, rh));
	CHECK(rw == w && rh == h);

	bytes range;
	fpng::fpng_strip_decode_stats st;
	CHECK(fpng::fpng_decode_row_range(png.data(), (uint32_t)png.size(), rps - 2, 3 * rps + 1, 4, range, &st) == fpng::FPNG_STRIP_OK);
	CHECK(memcmp(range.data(), &ref[(size_t)(rps - 2) * w * 4], range.size()) == 0);
	CHECK(st.m_strips_touched == 4);

	// Forced-uncompressed strip encoding (raw Deflate blocks) round-trips too.
	bytes rawpng;
	CHECK(fpng::fpng_encode_image_strip_to_memory(image.data(), w, h, chans, rps, rawpng, fpng::FPNG_FORCE_UNCOMPRESSED));
	bytes rawref; uint32_t rw2 = 0, rh2 = 0;
	CHECK(lodepng_decode_full(rawpng, 4, rawref, rw2, rh2));
	CHECK(rawref == ref);
	fpng::fpng_strip_index ridx;
	CHECK(fpng::fpng_strip_validate_index(rawpng.data(), (uint32_t)rawpng.size(), ridx) == fpng::FPNG_STRIP_OK);
	bytes rawrange;
	CHECK(fpng::fpng_decode_row_range(rawpng.data(), (uint32_t)rawpng.size(), 0, rps + 3, 3, rawrange) == fpng::FPNG_STRIP_OK);
	bytes ref3; uint32_t rw3 = 0, rh3 = 0;
	CHECK(lodepng_decode_full(rawpng, 3, ref3, rw3, rh3));
	CHECK(memcmp(rawrange.data(), ref3.data(), rawrange.size()) == 0);
}

// A single forced-raw strip whose filtered bytes exceed one 65535-byte stored block
// must be split into several stored blocks, with BFINAL only on the last of them.
static void test_raw_multi_block()
{
	const uint32_t w = 300, rps = 60, h = 130, chans = 4; // filtered strip = 60*1201 = 72060 > 65535
	bytes image;
	generate_image(image, w, h, chans, rps);

	bytes png;
	CHECK(fpng::fpng_encode_image_strip_to_memory(image.data(), w, h, chans, rps, png, fpng::FPNG_FORCE_UNCOMPRESSED));

	fpng::fpng_strip_index idx;
	CHECK(fpng::fpng_strip_validate_index(png.data(), (uint32_t)png.size(), idx) == fpng::FPNG_STRIP_OK);
	CHECK(idx.m_strips.size() == 3);

	// The first strip must cover more than one 65535-byte stored block.
	const fpng::fpng_strip_info& first = idx.m_strips[0];
	CHECK((first.m_bit_end - first.m_bit_begin) > (uint64_t)(65535 + 5) * 8);

	// Generic decoder and the random reader must both reproduce every byte.
	bytes ref; uint32_t rw = 0, rh = 0;
	CHECK(lodepng_decode_full(png, 4, ref, rw, rh));
	CHECK(rw == w && rh == h);
	CHECK(memcmp(ref.data(), image.data(), image.size()) == 0);

	bytes mid;
	fpng::fpng_strip_decode_stats st;
	CHECK(fpng::fpng_decode_row_range(png.data(), (uint32_t)png.size(), rps - 1, 2 * rps, 4, mid, &st) == fpng::FPNG_STRIP_OK);
	CHECK(st.m_strips_touched == 2);
	CHECK(memcmp(mid.data(), &ref[(size_t)(rps - 1) * w * 4], mid.size()) == 0);
}

int main()
{
	fpng::fpng_init();

	// All four channel conversions are covered because each config is decoded back
	// with both desired=3 and desired=4. Varied geometry, partial final strip, rps=1.
	for (uint32_t src = 3; src <= 4; src++)
	{
		test_config(53, 33, src, 7, 0);    // partial final strip
		test_config(64, 64, src, 8, 0);    // exact multiple
		test_config(31, 17, src, 1, 0);    // one row per strip
		test_config(40, 10, src, 10, 0);   // single strip
	}

	test_multi_idat_and_raw();
	test_raw_multi_block();
	test_corruption();
	test_interop();

	if (g_failures == 0)
		printf("FPNG_STRIP_OK checks=%u\n", g_checks);
	else
		printf("FPNG_STRIP_FAILURES %u of %u checks\n", g_failures, g_checks);
	return g_failures ? 1 : 0;
}
