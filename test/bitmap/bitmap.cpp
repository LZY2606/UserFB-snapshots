/*
 * Copyright (C) 2021 magicxqq <xqq@xqq.im>. All rights reserved.
 *
 * This file is part of libaribcaption.
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS.
 */

// Tests for 0x35 bitmap data units, paint ordering and flashing phases.
// Built by task_support/run.sh target against task_support/check.h.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "aribcaption/aribcaption.h"
#include "aribcaption/aribcaption.hpp"
#include "decoder/bitmap_decoder.hpp"
#include "check.h"

using namespace aribcaption;
using aribcaption::internal::DecodeBitmapPng;
using aribcaption::internal::DecodeBitmapDataUnit;

namespace {

static void TaskAddChar(CaptionRegion& region);

// ---------------------------------------------------------------------------
// PES / data unit construction helpers
// ---------------------------------------------------------------------------

struct PesBuilder {
    std::vector<uint8_t> units;

    void AddDataUnit(uint8_t parameter, const std::vector<uint8_t>& payload) {
        units.push_back(0x1F);
        units.push_back(parameter);
        units.push_back(static_cast<uint8_t>((payload.size() >> 16) & 0xFF));
        units.push_back(static_cast<uint8_t>((payload.size() >> 8) & 0xFF));
        units.push_back(static_cast<uint8_t>(payload.size() & 0xFF));
        units.insert(units.end(), payload.begin(), payload.end());
    }

    std::vector<uint8_t> Build() const {
        std::vector<uint8_t> body;
        body.push_back(0x00);  // TMD = 0b00
        body.push_back(static_cast<uint8_t>((units.size() >> 16) & 0xFF));
        body.push_back(static_cast<uint8_t>((units.size() >> 8) & 0xFF));
        body.push_back(static_cast<uint8_t>(units.size() & 0xFF));
        body.insert(body.end(), units.begin(), units.end());

        std::vector<uint8_t> pes;
        pes.push_back(0x80);  // data_identifier
        pes.push_back(0xFF);  // private_stream_id
        pes.push_back(0xF0);  // PES_data_packet_header_length = 0
        pes.push_back(0x04);  // data_group_id = 0b0001 (statement)
        pes.push_back(0x00);
        pes.push_back(0x00);
        pes.push_back(static_cast<uint8_t>((body.size() >> 8) & 0xFF));
        pes.push_back(static_cast<uint8_t>(body.size() & 0xFF));
        pes.insert(pes.end(), body.begin(), body.end());
        return pes;
    }
};

std::vector<uint8_t> BuildBitmapUnit(int16_t x, int16_t y,
                                     const std::vector<uint8_t>& flc,
                                     const std::vector<uint8_t>& png) {
    std::vector<uint8_t> unit;
    unit.push_back(static_cast<uint8_t>((static_cast<uint16_t>(x) >> 8) & 0xFF));
    unit.push_back(static_cast<uint8_t>(static_cast<uint16_t>(x) & 0xFF));
    unit.push_back(static_cast<uint8_t>((static_cast<uint16_t>(y) >> 8) & 0xFF));
    unit.push_back(static_cast<uint8_t>(static_cast<uint16_t>(y) & 0xFF));
    unit.push_back(static_cast<uint8_t>(flc.size()));
    unit.insert(unit.end(), flc.begin(), flc.end());
    unit.insert(unit.end(), png.begin(), png.end());
    return unit;
}

// Statement text using the ARIB default graphic sets (G0 = Kanji, G1 = alphanumeric).
// ESC 0x28 0x4A selects G1 into GL, then ASCII 0x21..0x7E maps to fullwidth forms.
std::vector<uint8_t> TextUnit(const std::string& ascii) {
    std::vector<uint8_t> body;
    for (char c : ascii) {
        uint8_t code = static_cast<uint8_t>(c) & 0x7F;
        if (code >= 0x21 && code <= 0x7E) {
            body.push_back(static_cast<uint8_t>(code - 0x20 + 0x20));  // G-set offset
        } else if (code == ' ') {
            body.push_back(0x20);
        }
    }
    return body;
}

// Raw statement body (already encoded bytes), used for control codes.
std::vector<uint8_t> RawBytes(std::initializer_list<int> bytes) {
    std::vector<uint8_t> v;
    for (int b : bytes) {
        v.push_back(static_cast<uint8_t>(b));
    }
    return v;
}

// Message body that sets the alphanumeric GL and then emits ASCII text.
std::vector<uint8_t> AlphanumericText(const std::string& ascii) {
    std::vector<uint8_t> body = {0x1B, 0x28, 0x4A};  // ESC ( J => G1 (alphanumeric) into GL
    for (char c : ascii) {
        if (c == ' ') {
            body.push_back(0x20);
        } else {
            body.push_back(static_cast<uint8_t>(c));
        }
    }
    return body;
}

// ACPS with dot coordinates: ESC [ x ; y SP a  (a = 0x61)
std::vector<uint8_t> Acps(int x, int y) {
    std::string sx = std::to_string(x);
    std::string sy = std::to_string(y);
    std::vector<uint8_t> v = {0x9B};
    for (char c : sx) v.push_back(static_cast<uint8_t>(c));
    v.push_back(0x3B);
    for (char c : sy) v.push_back(static_cast<uint8_t>(c));
    v.push_back(0x20);
    v.push_back(0x61);
    return v;
}

void Append(std::vector<uint8_t>& dst, const std::vector<uint8_t>& src) {
    dst.insert(dst.end(), src.begin(), src.end());
}

// ---------------------------------------------------------------------------
// PNG fixtures
// ---------------------------------------------------------------------------

// Hand-written 3x2 indexed PNG (color type 3, depth 8, no interlace) with PLTE and tRNS.
// Palette: 0 = (255,0,0,255), 1 = (255,0,0,255) (same color, different index),
//          2 = (0,200,0,128)
// Indices row 0: {0,1,2}, row 1: {2,0,1}
const uint8_t kHandPng[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
    0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x02,
    0x08, 0x03, 0x00, 0x00, 0x00, 0xaa, 0xaa, 0x96, 0x28,
    0x00, 0x00, 0x00, 0x09, 0x50, 0x4c, 0x54, 0x45,
    0xff, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00, 0xc8, 0x00, 0x2d, 0xcb, 0x13,
    0x01, 0x00, 0x00, 0x00, 0x03, 0x74, 0x52, 0x4e, 0x53,
    0xff, 0xff, 0x80, 0x3a, 0x72, 0x8e, 0x61,
    0x00, 0x00, 0x00, 0x10, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0x63, 0x60,
    0x60, 0x64, 0x62, 0x60, 0x62, 0x60, 0x04, 0x00, 0x00, 0x1f, 0x00, 0x07,
    0xb5, 0xc3, 0x1b, 0x87,
    0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82
};

const uint8_t kRgbPng[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
    0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53, 0xde,
    0x00, 0x00, 0x00, 0x0c, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0x63, 0x10,
    0x50, 0x30, 0x00, 0x00, 0x00, 0xa4, 0x00, 0x61, 0x0a, 0x9b, 0xae, 0xde,
    0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82
};

const uint8_t kNoPalettePng[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
    0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
    0x08, 0x03, 0x00, 0x00, 0x00, 0xc3, 0xfc, 0x8f, 0xb8,
    0x00, 0x00, 0x00, 0x0b, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0x63, 0x60,
    0x60, 0x04, 0x00, 0x00, 0x04, 0x00, 0x02, 0x2c, 0xde, 0x48, 0xad,
    0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82
};

const uint8_t kBadIndexPng[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
    0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
    0x08, 0x03, 0x00, 0x00, 0x00, 0xc3, 0xfc, 0x8f, 0xb8,
    0x00, 0x00, 0x00, 0x06, 0x50, 0x4c, 0x54, 0x45, 0xff, 0x00, 0x00, 0x00,
    0xff, 0x00, 0xd2, 0x87, 0xef, 0x71,
    0x00, 0x00, 0x00, 0x0b, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0x63, 0x60,
    0x60, 0x02, 0x00, 0x00, 0x05, 0x00, 0x03, 0x8c, 0x42, 0xf1, 0x11,
    0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82
};

const uint8_t kTooWidePng[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
    0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x10, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x08, 0x03, 0x00, 0x00, 0x00, 0x86, 0x3d, 0xf0, 0x70,
    0x00, 0x00, 0x00, 0x03, 0x50, 0x4c, 0x54, 0x45, 0xff, 0x00, 0x00, 0x19,
    0xe2, 0x09, 0x37,
    0x00, 0x00, 0x00, 0x1a, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0xed, 0xc1,
    0x01, 0x0d, 0x00, 0x00, 0x00, 0xc2, 0xa0, 0xf7, 0x4f, 0x6d, 0x0f, 0x07,
    0x14, 0x00, 0x00, 0x00, 0xf0, 0x6f, 0x10, 0x02, 0x00, 0x01, 0xa5, 0x8c,
    0xa9, 0xbd,
    0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82
};

template <size_t N>
std::vector<uint8_t> Bytes(const uint8_t (&arr)[N]) {
    return std::vector<uint8_t>(arr, arr + N);
}

// A palette PNG whose indices form a horizontal gradient. Used by several cases.
struct PngSpec {
    int width = 0;
    int height = 0;
    uint8_t color_type = 3;
    std::vector<uint8_t> palette;    // RGB triples
    std::vector<uint8_t> alphas;     // optional tRNS bytes
    std::vector<uint8_t> indices;
    int filter = 0;                  // row filter type 0..4
    bool omit_plte = false;
};

uint32_t Crc32(const uint8_t* data, size_t length) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < length; i++) {
        crc ^= data[i];
        for (int k = 0; k < 8; k++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

void PushU32(std::vector<uint8_t>& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value >> 24));
    out.push_back(static_cast<uint8_t>(value >> 16));
    out.push_back(static_cast<uint8_t>(value >> 8));
    out.push_back(static_cast<uint8_t>(value));
}

void PushChunk(std::vector<uint8_t>& out, const char type[5], const std::vector<uint8_t>& data) {
    PushU32(out, static_cast<uint32_t>(data.size()));
    std::vector<uint8_t> body(type, type + 4);
    body.insert(body.end(), data.begin(), data.end());
    out.insert(out.end(), body.begin(), body.end());
    PushU32(out, Crc32(body.data(), body.size()));
}

std::vector<uint8_t> Adler32(const std::vector<uint8_t>& data) {
    uint32_t a = 1, b = 0;
    for (uint8_t byte : data) {
        a = (a + byte) % 65521;
        b = (b + a) % 65521;
    }
    return {static_cast<uint8_t>(b >> 8), static_cast<uint8_t>(b),
            static_cast<uint8_t>(a >> 8), static_cast<uint8_t>(a)};
}

// Stored (uncompressed) DEFLATE stream, enough for tiny fixtures.
std::vector<uint8_t> ZlibStore(const std::vector<uint8_t>& raw) {
    std::vector<uint8_t> out = {0x78, 0x01};
    size_t offset = 0;
    while (offset < raw.size()) {
        size_t block = std::min<size_t>(raw.size() - offset, 65535);
        bool final_block = offset + block == raw.size();
        out.push_back(final_block ? 1 : 0);
        out.push_back(static_cast<uint8_t>(block & 0xFF));
        out.push_back(static_cast<uint8_t>(block >> 8));
        out.push_back(static_cast<uint8_t>((~block) & 0xFF));
        out.push_back(static_cast<uint8_t>((~block >> 8) & 0xFF));
        out.insert(out.end(), raw.begin() + static_cast<ptrdiff_t>(offset),
                   raw.begin() + static_cast<ptrdiff_t>(offset + block));
        offset += block;
    }
    std::vector<uint8_t> adler = Adler32(raw);
    out.insert(out.end(), adler.begin(), adler.end());
    return out;
}

std::vector<uint8_t> BuildPng(const PngSpec& spec) {
    std::vector<uint8_t> out = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};

    std::vector<uint8_t> ihdr;
    PushU32(ihdr, static_cast<uint32_t>(spec.width));
    PushU32(ihdr, static_cast<uint32_t>(spec.height));
    ihdr.push_back(8);
    ihdr.push_back(spec.color_type);
    ihdr.push_back(0);
    ihdr.push_back(0);
    ihdr.push_back(0);
    PushChunk(out, "IHDR", ihdr);

    if (!spec.omit_plte && spec.color_type == 3) {
        PushChunk(out, "PLTE", spec.palette);
        if (!spec.alphas.empty()) {
            PushChunk(out, "tRNS", spec.alphas);
        }
    }

    std::vector<uint8_t> raw;
    int bpp = spec.color_type == 2 ? 3 : 1;
    for (int y = 0; y < spec.height; y++) {
        raw.push_back(static_cast<uint8_t>(spec.filter));
        if (spec.filter == 0) {
            raw.insert(raw.end(),
                       spec.indices.begin() + static_cast<ptrdiff_t>(y) * spec.width * bpp,
                       spec.indices.begin() + static_cast<ptrdiff_t>(y + 1) * spec.width * bpp);
        } else if (spec.filter == 1) {
            for (int x = 0; x < spec.width; x++) {
                for (int c = 0; c < bpp; c++) {
                    int index = (y * spec.width + x) * bpp + c;
                    int left = x > 0 ? spec.indices[index - bpp] : 0;
                    raw.push_back(static_cast<uint8_t>(spec.indices[index] - left));
                }
            }
        } else if (spec.filter == 2) {
            for (int x = 0; x < spec.width; x++) {
                for (int c = 0; c < bpp; c++) {
                    int index = (y * spec.width + x) * bpp + c;
                    int up = y > 0 ? spec.indices[index - spec.width * bpp] : 0;
                    raw.push_back(static_cast<uint8_t>(spec.indices[index] - up));
                }
            }
        } else {
            // filter 3/4 are not used by the fixtures
            raw.insert(raw.end(),
                       spec.indices.begin() + static_cast<ptrdiff_t>(y) * spec.width * bpp,
                       spec.indices.begin() + static_cast<ptrdiff_t>(y + 1) * spec.width * bpp);
        }
    }

    PushChunk(out, "IDAT", ZlibStore(raw));
    PushChunk(out, "IEND", {});
    return out;
}

std::vector<uint8_t> MakePng(int width, int height, const std::vector<ColorRGBA>& palette,
                             const std::vector<uint8_t>& indices) {
    PngSpec spec;
    spec.width = width;
    spec.height = height;
    spec.indices = indices;
    for (const ColorRGBA& color : palette) {
        spec.palette.push_back(color.r);
        spec.palette.push_back(color.g);
        spec.palette.push_back(color.b);
        spec.alphas.push_back(color.a);
    }
    if (std::all_of(palette.begin(), palette.end(),
                    [](const ColorRGBA& color) { return color.a == 255; })) {
        spec.alphas.clear();
    }
    return BuildPng(spec);
}

// ---------------------------------------------------------------------------
// Rendering helpers
// ---------------------------------------------------------------------------

struct Pixel {
    uint8_t r = 0, g = 0, b = 0, a = 0;
};

Pixel SamplePixel(const RenderResult& result, int x, int y) {
    Pixel pixel;
    for (const Image& image : result.images) {
        int ix = x - image.dst_x;
        int iy = y - image.dst_y;
        if (ix >= 0 && iy >= 0 && ix < image.width && iy < image.height) {
            const uint8_t* p = image.bitmap.data() + static_cast<size_t>(iy) * image.stride + ix * 4;
            if (p[3] != 0 || pixel.a == 0) {
                pixel.r = p[0];
                pixel.g = p[1];
                pixel.b = p[2];
                pixel.a = p[3];
            }
        }
    }
    return pixel;
}

bool AlphaAt(const RenderResult& result, int x, int y) {
    return SamplePixel(result, x, y).a != 0;
}

// Render the single caption of a PES, expecting success.
struct Harness {
    Context context;
    Decoder decoder{context};
    Renderer renderer{context};
    DecodeResult decoded;
    std::unique_ptr<Caption> caption;

    bool Init(int frame_width = 960, int frame_height = 540) {
        bool ok = decoder.Initialize() &&
                  renderer.Initialize() &&
                  renderer.SetFrameSize(frame_width, frame_height) &&
                  renderer.SetMargins(0, 0, 0, 0);
        renderer.SetStrokeWidth(0);
        return ok;
    }

    bool Decode(const std::vector<uint8_t>& pes, int64_t pts) {
        return decoder.Decode(pes.data(), pes.size(), pts, decoded) == DecodeStatus::kGotCaption &&
               decoded.caption != nullptr;
    }

    bool Append() {
        caption = std::move(decoded.caption);
        return renderer.AppendCaption(*caption);
    }
};

// Build a statement PES that contains exactly one data unit.
std::vector<uint8_t> BuildPes(uint8_t parameter, const std::vector<uint8_t>& payload) {
    PesBuilder builder;
    builder.AddDataUnit(parameter, payload);
    return builder.Build();
}

// ---------------------------------------------------------------------------
// indexed_units
// ---------------------------------------------------------------------------

int TestPngDecodeMetadata() {
    CaptionBitmap bitmap;
    TASK_CHECK(DecodeBitmapPng(kHandPng, sizeof(kHandPng), bitmap));
    TASK_CHECK(bitmap.width == 3 && bitmap.height == 2);
    TASK_CHECK(bitmap.indices == std::vector<uint8_t>({0, 1, 2, 2, 0, 1}));
    TASK_CHECK(bitmap.palette.size() == 3);
    TASK_CHECK(bitmap.palette[0].u32 == bitmap.palette[1].u32);  // same color, different index
    TASK_CHECK(bitmap.palette[2].a == 128);                      // tRNS carried through
    TASK_CHECK(bitmap.flashing_indices.empty());

    // Unsupported PNG flavors are rejected
    CaptionBitmap rejected;
    TASK_CHECK(!DecodeBitmapPng(kRgbPng, sizeof(kRgbPng), rejected));
    TASK_CHECK(!DecodeBitmapPng(kNoPalettePng, sizeof(kNoPalettePng), rejected));
    TASK_CHECK(!DecodeBitmapPng(kBadIndexPng, sizeof(kBadIndexPng), rejected));
    TASK_CHECK(!DecodeBitmapPng(kTooWidePng, sizeof(kTooWidePng), rejected));
    TASK_CHECK(!DecodeBitmapPng(kHandPng, 10, rejected));  // truncated
    return 0;
}

int TestDataUnitHeaderAndFlc() {
    std::vector<uint8_t> png = Bytes(kHandPng);
    std::vector<uint8_t> payload = BuildBitmapUnit(-7, 13, {1, 1, 2}, png);

    CaptionBitmap bitmap;
    TASK_CHECK(DecodeBitmapDataUnit(payload.data(), payload.size(), bitmap));
    TASK_CHECK(bitmap.x == -7 && bitmap.y == 13);
    TASK_CHECK(bitmap.width == 3 && bitmap.height == 2);
    TASK_CHECK(bitmap.flashing_indices == std::vector<uint8_t>({1, 2}));  // duplicates collapsed

    // FLC index outside the palette
    std::vector<uint8_t> bad_flc = BuildBitmapUnit(0, 0, {3}, png);
    TASK_CHECK(!DecodeBitmapDataUnit(bad_flc.data(), bad_flc.size(), bitmap));

    // Truncated header
    uint8_t truncated[] = {0x00, 0x01, 0x00};
    TASK_CHECK(!DecodeBitmapDataUnit(truncated, sizeof(truncated), bitmap));

    // FLC count longer than payload
    std::vector<uint8_t> clipped = BuildBitmapUnit(0, 0, {0, 1}, png);
    clipped.resize(6);
    TASK_CHECK(!DecodeBitmapDataUnit(clipped.data(), clipped.size(), bitmap));

    // Empty PNG after the header
    std::vector<uint8_t> empty_png_payload = BuildBitmapUnit(0, 0, {}, {});
    TASK_CHECK(!DecodeBitmapDataUnit(empty_png_payload.data(), empty_png_payload.size(), bitmap));
    return 0;
}

int TestPngDecodeFilteredScanlines() {
    // A 4x3 indexed PNG whose rows use PNG filter types Sub and Up.
    // LodePNG must reconstruct the indices exactly.
    PngSpec spec;
    spec.width = 4;
    spec.height = 3;
    spec.palette = {255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255};
    spec.alphas = {255, 128, 0, 255};
    spec.indices = {0, 1, 2, 3,
                    3, 2, 1, 0,
                    1, 3, 0, 2};
    std::vector<uint8_t> sub = BuildPng(([] {
        PngSpec s;
        s.width = 4;
        s.height = 3;
        s.palette = {255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255};
        s.alphas = {255, 128, 0, 255};
        s.indices = {0, 1, 2, 3, 3, 2, 1, 0, 1, 3, 0, 2};
        s.filter = 1;
        return s;
    })());

    CaptionBitmap bitmap;
    TASK_CHECK(DecodeBitmapPng(sub.data(), sub.size(), bitmap));
    TASK_CHECK(bitmap.indices == spec.indices);
    TASK_CHECK(bitmap.palette.size() == 4);
    TASK_CHECK(bitmap.palette[2].a == 0);
    return 0;
}

int TestDecoderProducesBitmapAndPaintOrder() {
    Harness harness;
    TASK_CHECK(harness.Init());
    std::vector<uint8_t> png = Bytes(kHandPng);
    std::vector<uint8_t> unit = BuildBitmapUnit(10, 20, {1}, png);
    std::vector<uint8_t> pes = BuildPes(0x35, unit);
    TASK_CHECK(harness.Decode(pes, 1000));

    const Caption& caption = *harness.decoded.caption;
    TASK_CHECK(caption.bitmaps.size() == 1);
    TASK_CHECK(caption.paint_order.size() == 1);
    TASK_CHECK(caption.paint_order[0].kind == CaptionPaintKind::kBitmap);
    TASK_CHECK(caption.paint_order[0].index == 0);
    TASK_CHECK(caption.text.empty());
    TASK_CHECK(caption.regions.empty());
    TASK_CHECK(caption.pts == 1000);

    const CaptionBitmap& bitmap = caption.bitmaps[0];
    TASK_CHECK(bitmap.x == 10 && bitmap.y == 20);
    TASK_CHECK(bitmap.width == 3 && bitmap.height == 2);
    TASK_CHECK(bitmap.indices == std::vector<uint8_t>({0, 1, 2, 2, 0, 1}));
    TASK_CHECK(bitmap.flashing_indices == std::vector<uint8_t>({1}));
    return 0;
}

int TestClearScreenDropsEarlierItemsWithBitmap() {
    Harness harness;
    TASK_CHECK(harness.Init());

    PesBuilder builder;
    // Text and a bitmap before CS
    builder.AddDataUnit(0x20, AlphanumericText("X"));
    builder.AddDataUnit(0x35, BuildBitmapUnit(50, 50, {}, Bytes(kHandPng)));
    // CS clears the screen, then new text and a new bitmap are transmitted
    builder.AddDataUnit(0x20, RawBytes({0x0C}));
    builder.AddDataUnit(0x20, AlphanumericText("Y"));
    builder.AddDataUnit(0x35, BuildBitmapUnit(60, 60, {}, Bytes(kHandPng)));
    std::vector<uint8_t> pes = builder.Build();

    TASK_CHECK(harness.Decode(pes, 1000));
    const Caption& caption = *harness.decoded.caption;
    TASK_CHECK((caption.flags & CaptionFlags::kCaptionFlagsClearScreen) != 0);

    // Only the post-CS items remain; earlier region, bitmap and their text are gone
    TASK_CHECK(caption.bitmaps.size() == 1);
    TASK_CHECK(caption.bitmaps[0].x == 60 && caption.bitmaps[0].y == 60);
    TASK_CHECK(caption.regions.size() == 1);
    TASK_CHECK(caption.regions[0].chars.size() == 1);
    // "Y" is a fullwidth alphanumeric in 3-byte UTF-8 under the default NSZ writing format
    TASK_CHECK(caption.text.size() == 3);
    TASK_CHECK(caption.paint_order.size() == 2);
    TASK_CHECK(caption.paint_order[0].kind == CaptionPaintKind::kRegion);
    TASK_CHECK(caption.paint_order[0].index == 0);
    TASK_CHECK(caption.paint_order[1].kind == CaptionPaintKind::kBitmap);
    TASK_CHECK(caption.paint_order[1].index == 0);
    TASK_CHECK(harness.Append());

    // Only the post-CS bitmap is painted
    RenderResult result;
    TASK_CHECK(harness.renderer.Render(1000, result) == RenderStatus::kGotImage);
    TASK_CHECK(AlphaAt(result, 60, 60));
    TASK_CHECK(!AlphaAt(result, 50, 50));
    return 0;
}

int TestBadBitmapIsRejectedWithoutHalfCaption() {
    Harness harness;
    TASK_CHECK(harness.Init());

    // Text followed by a bad bitmap in the same PES: kError, no partial caption
    std::vector<uint8_t> statement = AlphanumericText("AB");
    std::vector<uint8_t> bad_unit = BuildBitmapUnit(0, 0, {}, Bytes(kRgbPng));

    PesBuilder builder;
    builder.AddDataUnit(0x20, statement);
    builder.AddDataUnit(0x35, bad_unit);
    std::vector<uint8_t> pes = builder.Build();

    DecodeResult result;
    TASK_CHECK(harness.decoder.Decode(pes.data(), pes.size(), 2000, result) == DecodeStatus::kError);
    TASK_CHECK(result.caption == nullptr);

    // A following valid input still decodes: the decoder is not left in a broken state
    std::vector<uint8_t> good = BuildPes(0x35, BuildBitmapUnit(1, 1, {}, Bytes(kHandPng)));
    TASK_CHECK(harness.decoder.Decode(good.data(), good.size(), 2500, result) == DecodeStatus::kGotCaption);
    TASK_CHECK(result.caption != nullptr && result.caption->bitmaps.size() == 1);
    return 0;
}

int TestCInterfaceRoundTrip() {
    Harness harness;
    TASK_CHECK(harness.Init());
    std::vector<uint8_t> pes = BuildPes(0x35, BuildBitmapUnit(4, 5, {2}, Bytes(kHandPng)));
    TASK_CHECK(harness.Decode(pes, 1000));
    harness.caption = std::move(harness.decoded.caption);

    // C++ -> C
    aribcc_caption_t c_caption;
    memset(&c_caption, 0, sizeof(c_caption));
    c_caption.type = static_cast<aribcc_captiontype_t>(harness.caption->type);
    c_caption.pts = harness.caption->pts;
    c_caption.wait_duration = harness.caption->wait_duration;
    c_caption.plane_width = harness.caption->plane_width;
    c_caption.plane_height = harness.caption->plane_height;

    aribcc_bitmap_t c_bitmap;
    memset(&c_bitmap, 0, sizeof(c_bitmap));
    const CaptionBitmap& bitmap = harness.caption->bitmaps[0];
    c_bitmap.x = bitmap.x;
    c_bitmap.y = bitmap.y;
    c_bitmap.width = bitmap.width;
    c_bitmap.height = bitmap.height;
    c_bitmap.indices = const_cast<uint8_t*>(bitmap.indices.data());
    c_bitmap.indices_size = bitmap.indices.size();
    std::vector<aribcc_color_t> palette;
    for (const ColorRGBA& color : bitmap.palette) {
        palette.push_back(color.u32);
    }
    c_bitmap.palette = palette.data();
    c_bitmap.palette_count = palette.size();
    c_bitmap.flashing_indices = const_cast<uint8_t*>(bitmap.flashing_indices.data());
    c_bitmap.flashing_count = bitmap.flashing_indices.size();

    aribcc_paint_item_t c_paint = {ARIBCC_PAINT_BITMAP, 0};
    c_caption.bitmaps = &c_bitmap;
    c_caption.bitmap_count = 1;
    c_caption.paint_order = &c_paint;
    c_caption.paint_count = 1;

    aribcc_renderer_t* renderer = aribcc_renderer_alloc(reinterpret_cast<aribcc_context_t*>(&harness.context));
    TASK_CHECK(renderer != nullptr);
    TASK_CHECK(aribcc_renderer_initialize(renderer, ARIBCC_CAPTIONTYPE_CAPTION,
                                          ARIBCC_FONTPROVIDER_TYPE_AUTO, ARIBCC_TEXTRENDERER_TYPE_AUTO));
    TASK_CHECK(aribcc_renderer_set_frame_size(renderer, 960, 540));
    TASK_CHECK(aribcc_renderer_set_margins(renderer, 0, 0, 0, 0));
    TASK_CHECK(aribcc_renderer_append_caption(renderer, &c_caption));

    aribcc_render_result_t out;
    memset(&out, 0, sizeof(out));
    TASK_CHECK(aribcc_renderer_render(renderer, 1000, &out) >= ARIBCC_RENDER_STATUS_GOT_IMAGE);
    TASK_CHECK(out.image_count == 1);

    auto c_alpha = [&out](int x, int y) -> int {
        int alpha = 0;
        for (uint32_t i = 0; i < out.image_count; i++) {
            aribcc_image_t& image = out.images[i];
            int ix = x - image.dst_x;
            int iy = y - image.dst_y;
            if (ix >= 0 && iy >= 0 && ix < image.width && iy < image.height) {
                alpha = image.bitmap[static_cast<size_t>(iy) * image.stride + ix * 4 + 3];
            }
        }
        return alpha;
    };
    TASK_CHECK(c_alpha(4, 5) == 255);
    TASK_CHECK(c_alpha(5, 5) == 255);  // index 1, opaque
    TASK_CHECK(c_alpha(6, 5) != 0);    // index 2, translucent

    // Flashing phase in the C renderer: index 2 hidden at 1500
    aribcc_render_result_cleanup(&out);
    memset(&out, 0, sizeof(out));
    TASK_CHECK(aribcc_renderer_render(renderer, 1500, &out) >= ARIBCC_RENDER_STATUS_GOT_IMAGE);
    TASK_CHECK(c_alpha(6, 5) == 0);
    TASK_CHECK(c_alpha(4, 5) == 255);

    // Switch affects only this instance and invalidates the cache
    aribcc_renderer_set_bitmap_flashing_enabled(renderer, false);
    aribcc_render_result_cleanup(&out);
    memset(&out, 0, sizeof(out));
    TASK_CHECK(aribcc_renderer_render(renderer, 1500, &out) == ARIBCC_RENDER_STATUS_GOT_IMAGE);
    TASK_CHECK(c_alpha(6, 5) != 0);

    aribcc_render_result_cleanup(&out);
    aribcc_renderer_free(renderer);
    return 0;
}

int TestCInterfaceDecodeHandoff() {
    Harness harness;
    TASK_CHECK(harness.Init());

    aribcc_context_t* context = reinterpret_cast<aribcc_context_t*>(&harness.context);
    aribcc_decoder_t* decoder = aribcc_decoder_alloc(context);
    TASK_CHECK(decoder != nullptr);
    TASK_CHECK(aribcc_decoder_initialize(decoder, ARIBCC_ENCODING_SCHEME_AUTO,
                                         ARIBCC_CAPTIONTYPE_CAPTION, ARIBCC_PROFILE_A,
                                         ARIBCC_LANGUAGEID_FIRST));

    std::vector<uint8_t> pes = BuildPes(0x35, BuildBitmapUnit(2, 3, {0}, Bytes(kHandPng)));
    aribcc_caption_t caption;
    memset(&caption, 0, sizeof(caption));
    TASK_CHECK(aribcc_decoder_decode(decoder, pes.data(), pes.size(), 700, &caption) ==
                ARIBCC_DECODE_STATUS_GOT_CAPTION);

    // Decoder-produced C caption keeps indices + palette + flashing + paint order
    TASK_CHECK(caption.bitmap_count == 1);
    TASK_CHECK(caption.paint_count == 1);
    TASK_CHECK(caption.paint_order[0].kind == ARIBCC_PAINT_BITMAP);
    TASK_CHECK(caption.bitmaps[0].indices_size == 6);
    TASK_CHECK(caption.bitmaps[0].palette_count == 3);
    TASK_CHECK(caption.bitmaps[0].flashing_count == 1);
    TASK_CHECK(caption.bitmaps[0].flashing_indices[0] == 0);
    TASK_CHECK(caption.bitmaps[0].palette[0] == caption.bitmaps[0].palette[1]);

    aribcc_renderer_t* renderer = aribcc_renderer_alloc(context);
    TASK_CHECK(renderer != nullptr);
    TASK_CHECK(aribcc_renderer_initialize(renderer, ARIBCC_CAPTIONTYPE_CAPTION,
                                          ARIBCC_FONTPROVIDER_TYPE_AUTO, ARIBCC_TEXTRENDERER_TYPE_AUTO));
    TASK_CHECK(aribcc_renderer_set_frame_size(renderer, 960, 540));
    TASK_CHECK(aribcc_renderer_set_margins(renderer, 0, 0, 0, 0));
    TASK_CHECK(aribcc_renderer_append_caption(renderer, &caption));

    aribcc_render_result_t out;
    memset(&out, 0, sizeof(out));
    TASK_CHECK(aribcc_renderer_render(renderer, 700, &out) == ARIBCC_RENDER_STATUS_GOT_IMAGE);
    TASK_CHECK(out.image_count == 1);
    TASK_CHECK(out.pts == 700);

    // Repeated cleanup is safe and zeroes the nested fields
    aribcc_caption_cleanup(&caption);
    aribcc_caption_cleanup(&caption);
    TASK_CHECK(caption.bitmaps == nullptr && caption.bitmap_count == 0);
    TASK_CHECK(caption.paint_order == nullptr && caption.paint_count == 0);

    aribcc_render_result_cleanup(&out);
    aribcc_renderer_free(renderer);
    aribcc_decoder_free(decoder);
    return 0;
}

int TestBadBitmapLeavesAcceptedTextState() {
    Harness harness;
    TASK_CHECK(harness.Init());

    // First a good caption with text is decoded and accepted by the renderer
    std::vector<uint8_t> text_pes = BuildPes(0x20, AlphanumericText("OK"));
    TASK_CHECK(harness.Decode(text_pes, 1000));
    TASK_CHECK(harness.decoded.caption->regions.size() == 1);
    TASK_CHECK(harness.Append());

    // Then a bad bitmap: decode reports kError and yields no caption
    std::vector<uint8_t> bad_pes = BuildPes(0x35, BuildBitmapUnit(0, 0, {}, Bytes(kNoPalettePng)));
    DecodeResult bad_result;
    TASK_CHECK(harness.decoder.Decode(bad_pes.data(), bad_pes.size(), 1500, bad_result) == DecodeStatus::kError);
    TASK_CHECK(bad_result.caption == nullptr);

    // The previously accepted caption still renders
    RenderResult out;
    TASK_CHECK(harness.renderer.Render(1000, out) == RenderStatus::kGotImage);
    TASK_CHECK(!out.images.empty());
    return 0;
}

// ---------------------------------------------------------------------------
// ordered_pixels
// ---------------------------------------------------------------------------

// DRCS data unit (0x30, 1-byte codes). Character code 0x4121 maps to the 1-byte DRCS1 set
// with key 0x21, exactly like the bundled sample data.
std::vector<uint8_t> DRCSPayload() {
    return {
        0x01,              // number_of_code
        0x41, 0x21,        // character_code: DRCS1 (0x41), char 0x21
        0x01,              // number_of_font
        0x00,              // font_id = 0, mode = 0 (bitmap font)
        0x00,              // depth = N + 2 = 2 (1 bit per pixel)
        0x02, 0x02,        // width = 2, height = 2
        0xF0               // pixels: 2x2, top row fully set (MSB first)
    };
}

// Statement body: ESC ( SP A selects DRCS1 (1-byte) into G0, then 0x21 emits its glyph.
std::vector<uint8_t> DRCSText() {
    return RawBytes({0x1B, 0x28, 0x20, 0x41, 0x21});
}

// DRCS, then a bitmap, then text: paint order must be region, bitmap, region.
int TestInterleavedDrcsBitmapText() {
    Harness harness;
    TASK_CHECK(harness.Init());
    harness.renderer.SetReplaceDRCS(false);

    PesBuilder builder;
    builder.AddDataUnit(0x30, DRCSPayload());
    builder.AddDataUnit(0x20, DRCSText());
    builder.AddDataUnit(0x35, BuildBitmapUnit(200, 100, {}, Bytes(kHandPng)));
    builder.AddDataUnit(0x20, AlphanumericText("B"));
    std::vector<uint8_t> pes = builder.Build();

    TASK_CHECK(harness.Decode(pes, 1000));
    const Caption& caption = *harness.decoded.caption;

    // DRCS1 (map index 1) keyed by 0x21: drcs code = (1 << 16) | 0x21
    constexpr uint32_t kDrcsCode = (1u << 16) | 0x21;
    TASK_CHECK(caption.drcs_map.count(kDrcsCode) == 1);
    TASK_CHECK(caption.regions.size() == 2);
    TASK_CHECK(caption.regions[0].chars.size() == 1);
    TASK_CHECK(caption.regions[0].chars[0].type == CaptionCharType::kDRCS);
    TASK_CHECK(caption.regions[0].chars[0].drcs_code == kDrcsCode);
    TASK_CHECK(caption.bitmaps.size() == 1);
    TASK_CHECK(caption.paint_order.size() == 3);
    TASK_CHECK(caption.paint_order[0].kind == CaptionPaintKind::kRegion);
    TASK_CHECK(caption.paint_order[0].index == 0);
    TASK_CHECK(caption.paint_order[1].kind == CaptionPaintKind::kBitmap);
    TASK_CHECK(caption.paint_order[2].kind == CaptionPaintKind::kRegion);
    TASK_CHECK(caption.paint_order[2].index == 1);

    TASK_CHECK(harness.Append());
    RenderResult result;
    TASK_CHECK(harness.renderer.Render(1000, result) == RenderStatus::kGotImage);
    // The bitmap still paints its expected pixels; the DRCS region is present in the same
    // caption and precedes the bitmap in paint order (verified above).
    TASK_CHECK(AlphaAt(result, 200, 100));
    return 0;
}

// Two text runs with a bitmap between them: paint order must be region, bitmap, region.
int TestInterleavedTextBitmapText() {
    Harness harness;
    TASK_CHECK(harness.Init());

    PesBuilder builder;
    // Text run 1 at origin
    builder.AddDataUnit(0x20, AlphanumericText("A"));
    // Bitmap between the runs
    builder.AddDataUnit(0x35, BuildBitmapUnit(200, 100, {}, Bytes(kHandPng)));
    // Text run 2 continues at the current active position (adjacent to run 1)
    builder.AddDataUnit(0x20, AlphanumericText("B"));
    std::vector<uint8_t> pes = builder.Build();

    TASK_CHECK(harness.Decode(pes, 1000));
    const Caption& caption = *harness.decoded.caption;
    TASK_CHECK(caption.regions.size() == 2);           // bitmap forced a region break
    TASK_CHECK(caption.bitmaps.size() == 1);
    TASK_CHECK(caption.paint_order.size() == 3);
    TASK_CHECK(caption.paint_order[0].kind == CaptionPaintKind::kRegion);
    TASK_CHECK(caption.paint_order[0].index == 0);
    TASK_CHECK(caption.paint_order[1].kind == CaptionPaintKind::kBitmap);
    TASK_CHECK(caption.paint_order[1].index == 0);
    TASK_CHECK(caption.paint_order[2].kind == CaptionPaintKind::kRegion);
    TASK_CHECK(caption.paint_order[2].index == 1);

    // The two regions hold the two text characters and do not overlap
    TASK_CHECK(caption.regions[0].chars.size() == 1);
    TASK_CHECK(caption.regions[1].chars.size() == 1);
    TASK_CHECK(caption.text.size() >= 2);  // one glyph per run (fullwidth mapping in NSZ)
    // The second region starts exactly where the first ended: bitmap did not move the active position
    const CaptionChar& first_char = caption.regions[0].chars[0];
    const CaptionChar& second_char = caption.regions[1].chars[0];
    TASK_CHECK(second_char.x == first_char.x + first_char.section_width());
    return 0;
}

// The bitmap painted after a region covers the region's pixels in the output.
int TestPaintOrderControlsOverlap() {
    Harness harness;
    TASK_CHECK(harness.Init());

    // Text glyph "A" is placed at its default position. A fully opaque bitmap of the same
    // region size, transmitted afterwards, must cover it in the output.
    PesBuilder builder;
    builder.AddDataUnit(0x20, RawBytes({0x9B, '0', ';', '0', ' ', 'a'}));  // ACPS(0,0)
    builder.AddDataUnit(0x20, AlphanumericText("A"));
    builder.AddDataUnit(0x35, BuildBitmapUnit(0, 0, {}, Bytes(kHandPng)));
    std::vector<uint8_t> pes = builder.Build();

    TASK_CHECK(harness.Decode(pes, 1000));
    TASK_CHECK(harness.Append());

    RenderResult result;
    TASK_CHECK(harness.renderer.Render(1000, result) == RenderStatus::kGotImage);
    TASK_CHECK(result.images.size() == 2);

    // Bitmap wins where it is present: index 0/1 are opaque red at the top-left
    Pixel covered = SamplePixel(result, 1, 1);
    TASK_CHECK(covered.a == 255);
    TASK_CHECK(covered.r == 255 && covered.g == 0 && covered.b == 0);
    return 0;
}

int TestNegativeCoordinatesClippedToPlane() {
    Harness harness;
    TASK_CHECK(harness.Init(960, 540));

    std::vector<uint8_t> png = Bytes(kHandPng);
    // Place the 3x2 bitmap at (-1, -1): only its lower right 2x1 part survives the plane clip
    std::vector<uint8_t> pes = BuildPes(0x35, BuildBitmapUnit(-1, -1, {}, png));
    TASK_CHECK(harness.Decode(pes, 1000));
    TASK_CHECK(harness.Append());

    RenderResult result;
    TASK_CHECK(harness.renderer.Render(1000, result) == RenderStatus::kGotImage);
    TASK_CHECK(result.images.size() == 1);

    const Image& image = result.images[0];
    TASK_CHECK(image.dst_x == 0);
    TASK_CHECK(image.dst_y == 0);
    TASK_CHECK(image.width == 2);
    TASK_CHECK(image.height == 1);

    // Surviving source row is row 1: indices {2,0,1}; clipped to the last two {0,1}
    // -> both are opaque red
    TASK_CHECK(SamplePixel(result, 0, 0).a == 255);
    TASK_CHECK(SamplePixel(result, 1, 0).a == 255);
    TASK_CHECK(!AlphaAt(result, 2, 0));
    return 0;
}

int TestNonIntegerScalingNearestNeighbor() {
    // Frame 2000x1200: caption area 2000x1125 centered vertically at y=37. Plane 960x540 maps
    // with a non-integer scale of 2000/960 = 1125/540 = 2.08333...
    Harness harness;
    TASK_CHECK(harness.Init(2000, 1200));

    std::vector<uint8_t> png = Bytes(kHandPng);
    std::vector<uint8_t> pes = BuildPes(0x35, BuildBitmapUnit(0, 0, {}, png));
    TASK_CHECK(harness.Decode(pes, 1000));
    TASK_CHECK(harness.Append());

    RenderResult result;
    TASK_CHECK(harness.renderer.Render(1000, result) == RenderStatus::kGotImage);
    TASK_CHECK(result.images.size() == 1);

    const Image& image = result.images[0];
    TASK_CHECK(image.dst_x == 0);
    TASK_CHECK(image.dst_y == 37);
    TASK_CHECK(image.width == 6);
    TASK_CHECK(image.height == 4);

    // Column mapping: src = floor((x + 0.5) / (2000/960))
    const double scale = 2000.0 / 960.0;
    for (int x = 0; x < 6; x++) {
        int src = static_cast<int>((x + 0.5) / scale);
        uint8_t expected_alpha = src == 2 ? 128 : 255;
        Pixel top = SamplePixel(result, x, 37);
        TASK_CHECK(top.a == expected_alpha);
        // Row 1 pattern is {2,0,1}
        int src_row1 = 0;
        switch (src) {
            case 0: src_row1 = 2; break;
            case 1: src_row1 = 0; break;
            default: src_row1 = 1; break;
        }
        Pixel bottom = SamplePixel(result, x, 37 + 3);
        uint8_t expected_bottom = src_row1 == 2 ? 128 : 255;
        TASK_CHECK(bottom.a == expected_bottom);
    }
    return 0;
}

int TestScalingWithMarginsAndLetterbox() {
    // Frame 200x100: plane 960x540 maps to a 177x100 caption area centered at x=11.
    Harness harness;
    TASK_CHECK(harness.Init(200, 100));

    // A 300x200 bitmap at plane (0,0) is large enough to cover several target pixels
    std::vector<uint8_t> png = MakePng(300, 200, {ColorRGBA(255, 0, 0, 255)},
                                       std::vector<uint8_t>(300 * 200, 0));
    TASK_CHECK(!png.empty());
    std::vector<uint8_t> pes = BuildPes(0x35, BuildBitmapUnit(0, 0, {}, png));
    TASK_CHECK(harness.Decode(pes, 1000));
    TASK_CHECK(harness.Append());

    RenderResult result;
    TASK_CHECK(harness.renderer.Render(1000, result) == RenderStatus::kGotImage);
    TASK_CHECK(result.images.size() == 1);

    const Image& image = result.images[0];
    TASK_CHECK(image.dst_x == 11);
    TASK_CHECK(image.dst_y == 0);
    TASK_CHECK(image.dst_x + image.width <= 200);
    TASK_CHECK(image.dst_y + image.height <= 100);
    TASK_CHECK(SamplePixel(result, 11, 0).a == 255);
    return 0;
}

int TestTranslucentPaletteBlending() {
    Harness harness;
    TASK_CHECK(harness.Init());

    // Bitmap of index 2 only (green, alpha 128)
    std::vector<uint8_t> png = MakePng(1, 1, {ColorRGBA(0, 200, 0, 128)}, {0});
    TASK_CHECK(!png.empty());
    std::vector<uint8_t> pes = BuildPes(0x35, BuildBitmapUnit(5, 5, {}, png));
    TASK_CHECK(harness.Decode(pes, 1000));
    TASK_CHECK(harness.Append());

    RenderResult result;
    TASK_CHECK(harness.renderer.Render(1000, result) == RenderStatus::kGotImage);
    Pixel pixel = SamplePixel(result, 5, 5);
    TASK_CHECK(pixel.a == 128);
    // Premultiply/unpremultiply round-trips within one step of the source color
    TASK_CHECK(pixel.g >= 195 && pixel.g <= 205);
    TASK_CHECK(pixel.r == 0);
    return 0;
}

int TestNegativeMarginsCropBitmap() {
    // Frame 960x540 with margins -100: the video area is 1160x740 starting at (-100,-100)
    // and the 960x540 plane is scaled to fit it (scale 1160/960), so the caption area starts
    // at x = -100. A bitmap at plane (0,0) therefore renders at negative frame coordinates,
    // which is allowed, but it must still be clipped to the video area.
    Harness harness;
    TASK_CHECK(harness.Init(960, 540));
    TASK_CHECK(harness.renderer.SetMargins(-100, -100, -100, -100));

    std::vector<uint8_t> png = MakePng(200, 100, {ColorRGBA(255, 0, 0, 255)},
                                       std::vector<uint8_t>(200 * 100, 0));
    std::vector<uint8_t> pes = BuildPes(0x35, BuildBitmapUnit(0, 0, {}, png));
    TASK_CHECK(harness.Decode(pes, 1000));
    TASK_CHECK(harness.Append());

    RenderResult result;
    TASK_CHECK(harness.renderer.Render(1000, result) == RenderStatus::kGotImage);
    TASK_CHECK(result.images.size() == 1);

    const double scale = 1160.0 / 960.0;
    int expected_begin_x = static_cast<int>(std::ceil(0.0 * scale - 100.0 - 0.5));
    int expected_end_x = static_cast<int>(std::ceil(200.0 * scale - 100.0 - 0.5));

    const Image& image = result.images[0];
    TASK_CHECK(image.dst_x == expected_begin_x);
    TASK_CHECK(image.dst_x + image.width == expected_end_x);
    TASK_CHECK(image.dst_x == -100);
    TASK_CHECK(image.dst_x + image.width == 142);
    TASK_CHECK(image.dst_y < 0);

    // The bitmap is drawn inside the video area and absent outside it
    TASK_CHECK(AlphaAt(result, -100, image.dst_y));
    TASK_CHECK(!AlphaAt(result, -101, image.dst_y));
    return 0;
}

int TestSameColorDifferentFlashingIndex() {
    Harness harness;
    TASK_CHECK(harness.Init());

    // 2x1 image: indices {0, 1}; both palette entries are the same opaque red, only index 1 flashes
    std::vector<uint8_t> png = MakePng(2, 1,
                                       {ColorRGBA(255, 0, 0, 255), ColorRGBA(255, 0, 0, 255)},
                                       {0, 1});
    std::vector<uint8_t> pes = BuildPes(0x35, BuildBitmapUnit(10, 10, {1}, png));
    TASK_CHECK(harness.Decode(pes, 1000));
    const CaptionBitmap& bitmap = harness.decoded.caption->bitmaps[0];
    TASK_CHECK(bitmap.palette[0].u32 == bitmap.palette[1].u32);
    TASK_CHECK(bitmap.indices == std::vector<uint8_t>({0, 1}));
    TASK_CHECK(harness.Append());

    RenderResult even;
    TASK_CHECK(harness.renderer.Render(1000, even) == RenderStatus::kGotImage);
    TASK_CHECK(SamplePixel(even, 10, 10).a == 255);
    TASK_CHECK(SamplePixel(even, 11, 10).a == 255);

    RenderResult odd;
    TASK_CHECK(harness.renderer.Render(1500, odd) == RenderStatus::kGotImage);
    TASK_CHECK(SamplePixel(odd, 10, 10).a == 255);   // index 0 still visible
    TASK_CHECK(SamplePixel(odd, 11, 10).a == 0);     // index 1 hidden
    return 0;
}

int TestMergeRegionImagesKeepsOrder() {
    Harness harness;
    TASK_CHECK(harness.Init());
    harness.renderer.SetMergeRegionImages(true);

    PesBuilder builder;
    builder.AddDataUnit(0x20, AlphanumericText("A"));
    builder.AddDataUnit(0x35, BuildBitmapUnit(100, 100, {}, Bytes(kHandPng)));
    std::vector<uint8_t> pes = builder.Build();

    TASK_CHECK(harness.Decode(pes, 1000));
    TASK_CHECK(harness.Append());

    RenderResult result;
    TASK_CHECK(harness.renderer.Render(1000, result) == RenderStatus::kGotImage);
    TASK_CHECK(result.images.size() == 1);  // merged into one image

    Pixel bitmap_pixel = SamplePixel(result, 100, 100);
    TASK_CHECK(bitmap_pixel.a == 255 && bitmap_pixel.r == 255);
    return 0;
}

// ---------------------------------------------------------------------------
// phase_cache
// ---------------------------------------------------------------------------

int TestPhaseBoundaries() {
    Harness harness;
    TASK_CHECK(harness.Init());

    std::vector<uint8_t> png = MakePng(2, 1,
                                       {ColorRGBA(255, 0, 0, 255), ColorRGBA(255, 0, 0, 255)},
                                       {0, 1});
    std::vector<uint8_t> pes = BuildPes(0x35, BuildBitmapUnit(10, 10, {1}, png));
    TASK_CHECK(harness.Decode(pes, 1000));
    TASK_CHECK(harness.Append());

    // Phase 0 covers [1000, 1500)
    RenderResult a;
    TASK_CHECK(harness.renderer.Render(1000, a) == RenderStatus::kGotImage);
    TASK_CHECK(a.pts == 1000);
    TASK_CHECK(a.duration == 500);
    TASK_CHECK(SamplePixel(a, 11, 10).a == 255);

    // Phase 1 covers [1500, 2000): flashing index hidden
    RenderResult b;
    TASK_CHECK(harness.renderer.Render(1500, b) == RenderStatus::kGotImage);
    TASK_CHECK(b.pts == 1500);
    TASK_CHECK(b.duration == 500);
    TASK_CHECK(SamplePixel(b, 11, 10).a == 0);

    // Last millisecond of phase 1: same phase as the previous query, so the cache reports unchanged
    RenderResult c;
    TASK_CHECK(harness.renderer.Render(1999, c) == RenderStatus::kGotImageUnchanged);
    TASK_CHECK(c.pts == 1500);
    TASK_CHECK(c.duration == 500);

    // Phase 2 goes back to the visible state
    RenderResult d;
    TASK_CHECK(harness.renderer.Render(2000, d) == RenderStatus::kGotImage);
    TASK_CHECK(d.pts == 2000);
    TASK_CHECK(SamplePixel(d, 11, 10).a == 255);
    return 0;
}

int TestSamePtsDifferentPhaseUpdatesImage() {
    Harness harness;
    TASK_CHECK(harness.Init());

    std::vector<uint8_t> png = MakePng(2, 1,
                                       {ColorRGBA(255, 0, 0, 255), ColorRGBA(255, 0, 0, 255)},
                                       {0, 1});
    std::vector<uint8_t> pes = BuildPes(0x35, BuildBitmapUnit(10, 10, {1}, png));
    TASK_CHECK(harness.Decode(pes, 1000));
    TASK_CHECK(harness.Append());

    RenderResult first;
    TASK_CHECK(harness.renderer.Render(1000, first) == RenderStatus::kGotImage);
    TASK_CHECK(SamplePixel(first, 11, 10).a == 255);

    // Same caption PTS, different phase: image must change (not "unchanged")
    TASK_CHECK(harness.renderer.TryRender(1500) == RenderStatus::kGotImage);
    RenderResult second;
    TASK_CHECK(harness.renderer.Render(1500, second) == RenderStatus::kGotImage);
    TASK_CHECK(SamplePixel(second, 11, 10).a == 0);

    // The first returned image must not have been mutated by the later query
    TASK_CHECK(SamplePixel(first, 11, 10).a == 255);
    return 0;
}

int TestTryRenderPhaseCacheAndReverse() {
    Harness harness;
    TASK_CHECK(harness.Init());

    std::vector<uint8_t> png = MakePng(2, 1,
                                       {ColorRGBA(255, 0, 0, 255), ColorRGBA(255, 0, 0, 255)},
                                       {0, 1});
    std::vector<uint8_t> pes = BuildPes(0x35, BuildBitmapUnit(10, 10, {1}, png));
    TASK_CHECK(harness.Decode(pes, 1000));
    TASK_CHECK(harness.Append());

    RenderResult out;
    TASK_CHECK(harness.renderer.Render(1000, out) == RenderStatus::kGotImage);

    // Same phase: TryRender reports unchanged
    TASK_CHECK(harness.renderer.TryRender(1200) == RenderStatus::kGotImageUnchanged);
    RenderResult same;
    TASK_CHECK(harness.renderer.Render(1200, same) == RenderStatus::kGotImageUnchanged);

    // Reverse: query phase 1 first, then go back to phase 0 and get a fresh image
    TASK_CHECK(harness.renderer.TryRender(1500) == RenderStatus::kGotImage);
    RenderResult phase1;
    TASK_CHECK(harness.renderer.Render(1500, phase1) == RenderStatus::kGotImage);
    TASK_CHECK(SamplePixel(phase1, 11, 10).a == 0);

    TASK_CHECK(harness.renderer.TryRender(1000) == RenderStatus::kGotImage);
    RenderResult back;
    TASK_CHECK(harness.renderer.Render(1000, back) == RenderStatus::kGotImage);
    TASK_CHECK(SamplePixel(back, 11, 10).a == 255);
    return 0;
}

int TestFlashingSwitchIsolationAndInvalidation() {
    Harness a;
    Harness b;
    TASK_CHECK(a.Init());
    TASK_CHECK(b.Init());

    std::vector<uint8_t> png = MakePng(2, 1,
                                       {ColorRGBA(255, 0, 0, 255), ColorRGBA(255, 0, 0, 255)},
                                       {0, 1});
    std::vector<uint8_t> pes = BuildPes(0x35, BuildBitmapUnit(10, 10, {1}, png));

    TASK_CHECK(a.Decode(pes, 1000));
    TASK_CHECK(a.Append());
    // Re-decode with a fresh decoder for the second renderer
    TASK_CHECK(b.Decode(pes, 1000));
    TASK_CHECK(b.Append());

    RenderResult ra;
    TASK_CHECK(a.renderer.Render(1500, ra) == RenderStatus::kGotImage);
    TASK_CHECK(SamplePixel(ra, 11, 10).a == 0);

    // Disable flashing on renderer A only
    a.renderer.SetBitmapFlashingEnabled(false);
    TASK_CHECK(a.renderer.TryRender(1500) == RenderStatus::kGotImage);  // cache invalidated
    RenderResult ra2;
    TASK_CHECK(a.renderer.Render(1500, ra2) == RenderStatus::kGotImage);
    TASK_CHECK(SamplePixel(ra2, 11, 10).a == 255);  // always visible now

    // B still flashes
    RenderResult rb;
    TASK_CHECK(b.renderer.Render(1500, rb) == RenderStatus::kGotImage);
    TASK_CHECK(SamplePixel(rb, 11, 10).a == 0);

    // Re-enable on A: cache invalidated again, flashing returns
    a.renderer.SetBitmapFlashingEnabled(true);
    TASK_CHECK(a.renderer.TryRender(1500) == RenderStatus::kGotImage);
    RenderResult ra3;
    TASK_CHECK(a.renderer.Render(1500, ra3) == RenderStatus::kGotImage);
    TASK_CHECK(SamplePixel(ra3, 11, 10).a == 0);

    // Duration reporting is unchanged when flashing is disabled
    a.renderer.SetBitmapFlashingEnabled(false);
    RenderResult ra4;
    TASK_CHECK(a.renderer.Render(1500, ra4) == RenderStatus::kGotImage);
    TASK_CHECK(ra4.pts == 1000);
    TASK_CHECK(ra4.duration == DURATION_INDEFINITE);
    return 0;
}

int TestFullyTransparentPhaseReturnsNoImage() {
    Harness harness;
    TASK_CHECK(harness.Init());

    // 1x1 bitmap of a single flashing translucent index
    std::vector<uint8_t> png = MakePng(1, 1, {ColorRGBA(255, 0, 0, 255)}, {0});
    std::vector<uint8_t> pes = BuildPes(0x35, BuildBitmapUnit(0, 0, {0}, png));
    TASK_CHECK(harness.Decode(pes, 1000));
    TASK_CHECK(harness.Append());

    RenderResult visible;
    TASK_CHECK(harness.renderer.Render(1000, visible) == RenderStatus::kGotImage);
    TASK_CHECK(!visible.images.empty());

    // Odd phase: the only pixel is the flashing index, so the caption is invisible
    RenderResult hidden;
    TASK_CHECK(harness.renderer.Render(1500, hidden) == RenderStatus::kNoImage);
    TASK_CHECK(hidden.images.empty());
    TASK_CHECK(harness.renderer.TryRender(1500) == RenderStatus::kNoImage);

    // Back to even phase: a fresh image is produced (not a stale cached one)
    RenderResult again;
    TASK_CHECK(harness.renderer.Render(1000, again) == RenderStatus::kGotImage);
    TASK_CHECK(!again.images.empty());

    // The previously returned visible image is still valid
    TASK_CHECK(!visible.images.empty());
    return 0;
}

int TestBitmapOnlyCaptionRenders() {
    Harness harness;
    TASK_CHECK(harness.Init());

    std::vector<uint8_t> pes = BuildPes(0x35, BuildBitmapUnit(3, 4, {}, Bytes(kHandPng)));
    TASK_CHECK(harness.Decode(pes, 1000));
    TASK_CHECK(harness.decoded.caption->regions.empty());
    TASK_CHECK(harness.decoded.caption->bitmaps.size() == 1);
    TASK_CHECK(harness.Append());

    RenderResult result;
    TASK_CHECK(harness.renderer.Render(1000, result) == RenderStatus::kGotImage);
    TASK_CHECK(result.images.size() == 1);
    TASK_CHECK(AlphaAt(result, 3, 4));
    return 0;
}

int TestPhaseIntervalClampedByCaptionEnd() {
    Harness harness;
    TASK_CHECK(harness.Init());

    // Caption with TIME control: wait_duration = 700ms (7 * 100)
    std::vector<uint8_t> text = RawBytes({0x9D, 0x20, 0x07});
    Append(text, AlphanumericText("A"));
    PesBuilder builder;
    builder.AddDataUnit(0x20, text);
    builder.AddDataUnit(0x35, BuildBitmapUnit(10, 10, {1}, Bytes(kHandPng)));
    std::vector<uint8_t> pes = builder.Build();

    TASK_CHECK(harness.Decode(pes, 1000));
    TASK_CHECK(harness.decoded.caption->wait_duration == 700);
    TASK_CHECK(harness.Append());

    // Phase 1 would end at 2000, but the caption ends at 1700
    RenderResult result;
    TASK_CHECK(harness.renderer.Render(1500, result) == RenderStatus::kGotImage);
    TASK_CHECK(result.pts == 1500);
    TASK_CHECK(result.duration == 200);  // 1500..1700
    return 0;
}

int TestPhaseIntervalClampedByNextCaption() {
    Harness harness;
    TASK_CHECK(harness.Init());

    std::vector<uint8_t> png = MakePng(2, 1,
                                       {ColorRGBA(255, 0, 0, 255), ColorRGBA(255, 0, 0, 255)},
                                       {0, 1});
    std::vector<uint8_t> pes = BuildPes(0x35, BuildBitmapUnit(10, 10, {1}, png));
    TASK_CHECK(harness.Decode(pes, 1000));
    TASK_CHECK(harness.Append());

    RenderResult first;
    TASK_CHECK(harness.renderer.Render(1000, first) == RenderStatus::kGotImage);
    // Flashing caption: the reported interval is the current phase, not the whole caption
    TASK_CHECK(first.pts == 1000);
    TASK_CHECK(first.duration == 500);

    // Append a later caption at 1800: it bounds the phase interval and invalidates the cache
    Caption next;
    next.pts = 1800;
    next.wait_duration = DURATION_INDEFINITE;
    next.plane_width = 960;
    next.plane_height = 540;
    TASK_CHECK(harness.renderer.AppendCaption(next));
    TASK_CHECK(harness.renderer.TryRender(1000) == RenderStatus::kGotImage);

    RenderResult bounded;
    TASK_CHECK(harness.renderer.Render(1500, bounded) == RenderStatus::kGotImage);
    TASK_CHECK(bounded.pts == 1500);
    TASK_CHECK(bounded.duration == 300);  // 1500..1800
    return 0;
}

int TestPtsNoptsRejectedByRenderer() {
    Caption caption;
    caption.pts = PTS_NOPTS;
    caption.plane_width = 960;
    caption.plane_height = 540;

    Context context;
    Renderer renderer(context);
    TASK_CHECK(renderer.Initialize());
    TASK_CHECK(renderer.SetFrameSize(960, 540));
    TASK_CHECK(!renderer.AppendCaption(caption));

    // A decoded result keeps PTS_NOPTS (decoder passes it through)
    Harness harness;
    TASK_CHECK(harness.Init());
    std::vector<uint8_t> pes = BuildPes(0x35, BuildBitmapUnit(0, 0, {}, Bytes(kHandPng)));
    TASK_CHECK(harness.Decode(pes, PTS_NOPTS));
    TASK_CHECK(harness.decoded.caption->pts == PTS_NOPTS);
    TASK_CHECK(!harness.renderer.AppendCaption(*harness.decoded.caption));
    return 0;
}

int TestInvalidManualCaptionRejected() {
    Context context;
    Renderer renderer(context);
    TASK_CHECK(renderer.Initialize());
    TASK_CHECK(renderer.SetFrameSize(960, 540));
    TASK_CHECK(renderer.SetMargins(0, 0, 0, 0));

    // Bitmap with no paint order is invalid
    {
        Caption caption;
        caption.pts = 1000;
        caption.plane_width = 960;
        caption.plane_height = 540;
        CaptionBitmap bitmap;
        bitmap.width = 1;
        bitmap.height = 1;
        bitmap.indices = {0};
        bitmap.palette = {ColorRGBA(255, 0, 0, 255)};
        caption.bitmaps.push_back(bitmap);
        TASK_CHECK(!renderer.AppendCaption(caption));
    }

    // Wrong index byte count
    {
        Caption caption;
        caption.pts = 1000;
        caption.plane_width = 960;
        caption.plane_height = 540;
        CaptionBitmap bitmap;
        bitmap.width = 2;
        bitmap.height = 1;
        bitmap.indices = {0};
        bitmap.palette = {ColorRGBA(255, 0, 0, 255)};
        caption.bitmaps.push_back(bitmap);
        caption.paint_order.push_back({CaptionPaintKind::kBitmap, 0});
        TASK_CHECK(!renderer.AppendCaption(caption));
    }

    // Paint order references a missing region
    {
        Caption caption;
        caption.pts = 1000;
        caption.plane_width = 960;
        caption.plane_height = 540;
        caption.paint_order.push_back({CaptionPaintKind::kRegion, 3});
        TASK_CHECK(!renderer.AppendCaption(caption));
    }

    // Duplicate paint item
    {
        Caption caption;
        caption.pts = 1000;
        caption.plane_width = 960;
        caption.plane_height = 540;
        CaptionRegion region;
        TaskAddChar(region);
        caption.regions.push_back(region);
        caption.paint_order.push_back({CaptionPaintKind::kRegion, 0});
        caption.paint_order.push_back({CaptionPaintKind::kRegion, 0});
        TASK_CHECK(!renderer.AppendCaption(caption));
    }

    // None of the rejected captions blocked a later valid one
    {
        Caption caption;
        caption.pts = 1000;
        caption.plane_width = 960;
        caption.plane_height = 540;
        TASK_CHECK(renderer.AppendCaption(caption));
    }
    return 0;
}

int TestLegacyCaptionUnchanged() {
    Harness harness;
    TASK_CHECK(harness.Init());

    std::vector<uint8_t> text_pes = BuildPes(0x20, AlphanumericText("HI"));
    TASK_CHECK(harness.Decode(text_pes, 1000));
    const Caption& caption = *harness.decoded.caption;
    TASK_CHECK(caption.bitmaps.empty());
    TASK_CHECK(caption.paint_order.size() == 1);
    TASK_CHECK(caption.paint_order[0].kind == CaptionPaintKind::kRegion);
    TASK_CHECK(harness.Append());

    RenderResult first;
    TASK_CHECK(harness.renderer.Render(1000, first) == RenderStatus::kGotImage);
    TASK_CHECK(first.pts == 1000);
    TASK_CHECK(first.duration == DURATION_INDEFINITE);

    // Same caption, same PTS: unchanged, exactly as before bitmap support
    TASK_CHECK(harness.renderer.TryRender(1200) == RenderStatus::kGotImageUnchanged);
    RenderResult second;
    TASK_CHECK(harness.renderer.Render(1200, second) == RenderStatus::kGotImageUnchanged);
    return 0;
}

// Helper used above: append a minimal text char to a region
static void TaskAddChar(CaptionRegion& region) {
    CaptionChar ch;
    ch.type = CaptionCharType::kText;
    ch.codepoint = 'A';
    ch.u8str[0] = 'A';
    ch.u8str[1] = '\0';
    ch.x = 0;
    ch.y = 0;
    ch.char_width = 36;
    ch.char_height = 36;
    ch.char_horizontal_spacing = 4;
    ch.char_vertical_spacing = 24;
    ch.char_horizontal_scale = 1.0f;
    ch.char_vertical_scale = 1.0f;
    ch.text_color = ColorRGBA(255, 255, 255, 255);
    ch.back_color = ColorRGBA(0, 0, 0, 0);
    region.x = 0;
    region.y = 0;
    region.width = 36;
    region.height = 36;
    region.chars.push_back(ch);
}

}  // namespace

// ---------------------------------------------------------------------------
// Case registration (task_support/check.h)
// ---------------------------------------------------------------------------

extern const struct task_case task_cases[] = {
    {"indexed_units", "png_metadata", TestPngDecodeMetadata},
    {"indexed_units", "png_filters", TestPngDecodeFilteredScanlines},
    {"indexed_units", "unit_header_flc", TestDataUnitHeaderAndFlc},
    {"indexed_units", "decoder_bitmap_order", TestDecoderProducesBitmapAndPaintOrder},
    {"indexed_units", "bad_bitmap_error", TestBadBitmapIsRejectedWithoutHalfCaption},
    {"indexed_units", "clear_screen_items", TestClearScreenDropsEarlierItemsWithBitmap},
    {"indexed_units", "c_round_trip", TestCInterfaceRoundTrip},
    {"indexed_units", "c_decode_handoff", TestCInterfaceDecodeHandoff},
    {"indexed_units", "bad_bitmap_keeps_text", TestBadBitmapLeavesAcceptedTextState},
    {"ordered_pixels", "text_bitmap_text", TestInterleavedTextBitmapText},
    {"ordered_pixels", "drcs_bitmap_text", TestInterleavedDrcsBitmapText},
    {"ordered_pixels", "paint_order_overlap", TestPaintOrderControlsOverlap},
    {"ordered_pixels", "negative_clip", TestNegativeCoordinatesClippedToPlane},
    {"ordered_pixels", "non_integer_scale", TestNonIntegerScalingNearestNeighbor},
    {"ordered_pixels", "margins_letterbox", TestScalingWithMarginsAndLetterbox},
    {"ordered_pixels", "negative_margins", TestNegativeMarginsCropBitmap},
    {"ordered_pixels", "translucent_palette", TestTranslucentPaletteBlending},
    {"ordered_pixels", "same_color_flash", TestSameColorDifferentFlashingIndex},
    {"ordered_pixels", "merge_images_order", TestMergeRegionImagesKeepsOrder},
    {"phase_cache", "phase_boundaries", TestPhaseBoundaries},
    {"phase_cache", "same_pts_new_phase", TestSamePtsDifferentPhaseUpdatesImage},
    {"phase_cache", "try_render_reverse", TestTryRenderPhaseCacheAndReverse},
    {"phase_cache", "switch_isolation", TestFlashingSwitchIsolationAndInvalidation},
    {"phase_cache", "transparent_phase", TestFullyTransparentPhaseReturnsNoImage},
    {"phase_cache", "bitmap_only", TestBitmapOnlyCaptionRenders},
    {"phase_cache", "clamp_caption_end", TestPhaseIntervalClampedByCaptionEnd},
    {"phase_cache", "clamp_next_caption", TestPhaseIntervalClampedByNextCaption},
    {"phase_cache", "nopts_rejected", TestPtsNoptsRejectedByRenderer},
    {"phase_cache", "invalid_manual_rejected", TestInvalidManualCaptionRejected},
    {"phase_cache", "legacy_unchanged", TestLegacyCaptionUnchanged},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
