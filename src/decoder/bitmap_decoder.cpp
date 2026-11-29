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
 * MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE.
 */

#include "decoder/bitmap_decoder.hpp"
#include <cstring>
#include "lodepng.h"

namespace aribcaption::internal {

static constexpr size_t kMaxBitmapPixels = 1048576;
static constexpr unsigned kMaxBitmapSide = 4096;

static bool DecodeBitmapPngInternal(const uint8_t* png_data, size_t png_size,
                                    CaptionBitmap& out_bitmap) {
    if (png_data == nullptr || png_size == 0) {
        return false;
    }

    // Validate the IHDR before touching the compressed data, so that allocation is bounded
    lodepng::State state;
    unsigned width = 0;
    unsigned height = 0;
    unsigned error = lodepng_inspect(&width, &height, &state, png_data, png_size);
    if (error != 0) {
        return false;
    }

    if (width == 0 || height == 0 || width > kMaxBitmapSide || height > kMaxBitmapSide) {
        return false;
    }

    size_t pixel_count = static_cast<size_t>(width) * static_cast<size_t>(height);
    if (pixel_count > kMaxBitmapPixels) {
        return false;
    }

    // Restrict the decoder to the one supported PNG flavor before decompression
    if (state.info_png.color.colortype != LCT_PALETTE ||
            state.info_png.color.bitdepth != 8 ||
            state.info_png.interlace_method != 0) {
        return false;
    }

    // Use a fresh state for decoding: reusing one across inspect + decode is discouraged
    lodepng::State decode_state;
    decode_state.info_raw.colortype = LCT_PALETTE;
    decode_state.info_raw.bitdepth = 8;

    std::vector<uint8_t> indices;
    error = lodepng::decode(indices, width, height, decode_state, png_data, png_size);
    if (error != 0) {
        return false;
    }

    // Same color type and bit depth: lodepng hands back one index byte per pixel
    if (indices.size() != pixel_count) {
        return false;
    }

    size_t palette_size = decode_state.info_png.color.palettesize;
    if (palette_size < 1 || palette_size > 256 || decode_state.info_png.color.palette == nullptr) {
        // A missing PLTE is rejected here; the ARIB implicit predefined palette is unsupported
        return false;
    }

    for (size_t i = 0; i < indices.size(); i++) {
        if (indices[i] >= palette_size) {
            return false;
        }
    }

    std::vector<ColorRGBA> palette(palette_size);
    for (size_t i = 0; i < palette_size; i++) {
        const unsigned char* entry = decode_state.info_png.color.palette + i * 4;
        palette[i] = ColorRGBA(entry[0], entry[1], entry[2], entry[3]);
    }

    CaptionBitmap bitmap;
    bitmap.x = 0;
    bitmap.y = 0;
    bitmap.width = static_cast<int>(width);
    bitmap.height = static_cast<int>(height);
    bitmap.indices = std::move(indices);
    bitmap.palette = std::move(palette);

    out_bitmap = std::move(bitmap);
    return true;
}

bool DecodeBitmapPng(const uint8_t* png_data, size_t png_size, CaptionBitmap& out_bitmap) {
    return DecodeBitmapPngInternal(png_data, png_size, out_bitmap);
}

bool DecodeBitmapDataUnit(const uint8_t* data, size_t length, CaptionBitmap& out_bitmap) {
    if (data == nullptr || length < 5) {
        return false;
    }

    int16_t bitmap_x = static_cast<int16_t>((static_cast<uint16_t>(data[0]) << 8) | data[1]);
    int16_t bitmap_y = static_cast<int16_t>((static_cast<uint16_t>(data[2]) << 8) | data[3]);
    uint8_t flc_count = data[4];

    if (length < 5 + static_cast<size_t>(flc_count)) {
        return false;
    }

    const uint8_t* png_data = data + 5 + flc_count;
    size_t png_size = length - 5 - flc_count;

    CaptionBitmap bitmap;
    if (!DecodeBitmapPngInternal(png_data, png_size, bitmap)) {
        return false;
    }

    std::vector<uint8_t> flashing;
    flashing.reserve(flc_count);
    for (size_t i = 0; i < flc_count; i++) {
        uint8_t index = data[5 + i];
        if (index >= bitmap.palette.size()) {
            return false;
        }
        bool duplicated = false;
        for (uint8_t existing : flashing) {
            if (existing == index) {
                duplicated = true;
                break;
            }
        }
        if (!duplicated) {
            flashing.push_back(index);
        }
    }

    bitmap.x = bitmap_x;
    bitmap.y = bitmap_y;
    bitmap.flashing_indices = std::move(flashing);

    out_bitmap = std::move(bitmap);
    return true;
}

}  // namespace aribcaption::internal
