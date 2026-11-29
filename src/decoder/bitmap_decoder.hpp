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

#ifndef ARIBCAPTION_BITMAP_DECODER_HPP
#define ARIBCAPTION_BITMAP_DECODER_HPP

#include <cstddef>
#include <cstdint>
#include "aribcaption/caption.hpp"

namespace aribcaption::internal {

/**
 * Decode a standalone PNG image into an indexed CaptionBitmap.
 *
 * Only color type 3 (indexed), bit depth 8, non-interlaced PNGs with a PLTE chunk
 * (and an optional tRNS chunk) are supported. Every pixel index must be smaller than
 * the palette size. x / y are left at 0 and no flashing indices are set.
 *
 * On any error the function returns false and leaves @p out_bitmap untouched.
 */
bool DecodeBitmapPng(const uint8_t* png_data, size_t png_size, CaptionBitmap& out_bitmap);

/**
 * Decode the payload of a 0x35 data unit into an indexed CaptionBitmap.
 *
 * The payload layout is:
 *     int16be x, int16be y, uint8 FLC count, uint8 FLC indices[FLC count], PNG
 *
 * Every pixel index and every FLC index must be smaller than the palette size.
 *
 * On any error the function returns false and leaves @p out_bitmap untouched.
 */
bool DecodeBitmapDataUnit(const uint8_t* data, size_t length, CaptionBitmap& out_bitmap);

}  // namespace aribcaption::internal

#endif  // ARIBCAPTION_BITMAP_DECODER_HPP
