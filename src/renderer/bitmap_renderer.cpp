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

#include "renderer/bitmap_renderer.hpp"
#include <algorithm>
#include <cassert>
#include <cmath>
#include "renderer/alphablend.hpp"
#include "renderer/bitmap.hpp"

namespace aribcaption {

namespace {

bool IsValidBitmapMetadata(const CaptionBitmap& bitmap) {
    if (bitmap.width <= 0 || bitmap.height <= 0) {
        return false;
    }
    if (bitmap.width > 4096 || bitmap.height > 4096) {
        return false;
    }
    size_t pixel_count = static_cast<size_t>(bitmap.width) * static_cast<size_t>(bitmap.height);
    if (pixel_count > 1048576) {
        return false;
    }
    if (bitmap.indices.size() != pixel_count) {
        return false;
    }
    if (bitmap.palette.empty() || bitmap.palette.size() > 256) {
        return false;
    }
    for (uint8_t index : bitmap.indices) {
        if (index >= bitmap.palette.size()) {
            return false;
        }
    }
    for (uint8_t index : bitmap.flashing_indices) {
        if (index >= bitmap.palette.size()) {
            return false;
        }
    }
    return true;
}

// Integer range of target pixels whose center maps into the given source range.
bool MapCoverRange(double source_begin, double source_end, double scale, int area_origin,
                   int limit_begin, int limit_end, int& out_begin, int& out_end) {
    double begin = source_begin * scale + area_origin - 0.5;
    double end = source_end * scale + area_origin - 0.5;

    int64_t range_begin = static_cast<int64_t>(std::ceil(begin));
    int64_t range_end = static_cast<int64_t>(std::ceil(end));

    range_begin = std::max(range_begin, static_cast<int64_t>(limit_begin));
    range_end = std::min(range_end, static_cast<int64_t>(limit_end));
    if (range_begin >= range_end) {
        return false;
    }
    out_begin = static_cast<int>(range_begin);
    out_end = static_cast<int>(range_end);
    return true;
}

}  // namespace

void BitmapRenderer::SetOriginalPlaneSize(int plane_width, int plane_height) {
    assert(plane_width > 0 && plane_height > 0);
    plane_width_ = plane_width;
    plane_height_ = plane_height;
    plane_inited_ = true;
}

void BitmapRenderer::SetTargetCaptionAreaRect(const Rect& rect) {
    caption_area_start_x_ = rect.left;
    caption_area_start_y_ = rect.top;
    caption_area_width_ = rect.width();
    caption_area_height_ = rect.height();
    caption_area_inited_ = true;
}

void BitmapRenderer::SetVideoAreaRect(const Rect& rect) {
    video_area_start_x_ = rect.left;
    video_area_start_y_ = rect.top;
    video_area_width_ = rect.width();
    video_area_height_ = rect.height();
    video_area_inited_ = true;
}

bool BitmapRenderer::PrepareMapping(const CaptionBitmap& bitmap,
                                    Mapping& out_mapping) const {
    if (!IsValidBitmapMetadata(bitmap)) {
        return false;
    }
    if (!plane_inited_ || !caption_area_inited_ || !video_area_inited_) {
        return false;
    }
    if (plane_width_ <= 0 || plane_height_ <= 0 ||
            caption_area_width_ <= 0 || caption_area_height_ <= 0 ||
            video_area_width_ <= 0 || video_area_height_ <= 0) {
        return false;
    }

    double x_scale = static_cast<double>(caption_area_width_) / static_cast<double>(plane_width_);
    double y_scale = static_cast<double>(caption_area_height_) / static_cast<double>(plane_height_);
    if (x_scale <= 0.0 || y_scale <= 0.0) {
        return false;
    }

    // Clip the bitmap rect to the caption plane first (signed arithmetic, so negative
    // positions are never reinterpreted as unsigned), then map it into the caption area.
    int64_t plane_left = std::max<int64_t>(bitmap.x, 0);
    int64_t plane_top = std::max<int64_t>(bitmap.y, 0);
    int64_t plane_right = std::min<int64_t>(static_cast<int64_t>(bitmap.x) + bitmap.width, plane_width_);
    int64_t plane_bottom = std::min<int64_t>(static_cast<int64_t>(bitmap.y) + bitmap.height, plane_height_);
    if (plane_left >= plane_right || plane_top >= plane_bottom) {
        return false;
    }

    int dst_begin_x = 0;
    int dst_end_x = 0;
    int dst_begin_y = 0;
    int dst_end_y = 0;
    if (!MapCoverRange(static_cast<double>(plane_left), static_cast<double>(plane_right), x_scale,
                       caption_area_start_x_, video_area_start_x_,
                       video_area_start_x_ + video_area_width_, dst_begin_x, dst_end_x)) {
        return false;
    }
    if (!MapCoverRange(static_cast<double>(plane_top), static_cast<double>(plane_bottom), y_scale,
                       caption_area_start_y_, video_area_start_y_,
                       video_area_start_y_ + video_area_height_, dst_begin_y, dst_end_y)) {
        return false;
    }

    out_mapping.dst_x = dst_begin_x;
    out_mapping.dst_y = dst_begin_y;
    out_mapping.dst_width = dst_end_x - dst_begin_x;
    out_mapping.dst_height = dst_end_y - dst_begin_y;
    out_mapping.area_start_x = caption_area_start_x_;
    out_mapping.area_start_y = caption_area_start_y_;
    out_mapping.x_scale = x_scale;
    out_mapping.y_scale = y_scale;
    return true;
}

bool BitmapRenderer::IsIndexHidden(const CaptionBitmap& bitmap, uint8_t index, bool hide_flashing) const {
    if (!hide_flashing) {
        return false;
    }
    for (uint8_t flashing : bitmap.flashing_indices) {
        if (flashing == index) {
            return true;
        }
    }
    return false;
}

auto BitmapRenderer::SampleIndex(const CaptionBitmap& bitmap, const Mapping& mapping,
                                 int dst_x, int dst_y) const -> int {
    // Nearest-neighbor: source = floor((target pixel center - mapped origin) / scale)
    double source_x = (static_cast<double>(dst_x) + 0.5 - mapping.area_start_x) / mapping.x_scale - bitmap.x;
    double source_y = (static_cast<double>(dst_y) + 0.5 - mapping.area_start_y) / mapping.y_scale - bitmap.y;
    int64_t src_x = static_cast<int64_t>(std::floor(source_x));
    int64_t src_y = static_cast<int64_t>(std::floor(source_y));
    if (src_x < 0 || src_y < 0 || src_x >= bitmap.width || src_y >= bitmap.height) {
        return -1;
    }
    return bitmap.indices[static_cast<size_t>(src_y) * bitmap.width + src_x];
}

bool BitmapRenderer::HasVisiblePixels(const CaptionBitmap& bitmap, bool hide_flashing, bool& out_has_visible) const {
    out_has_visible = false;

    if (!IsValidBitmapMetadata(bitmap)) {
        return false;
    }

    Mapping mapping;
    if (!PrepareMapping(bitmap, mapping)) {
        return true;
    }

    for (int y = mapping.dst_y; y < mapping.dst_y + mapping.dst_height; y++) {
        for (int x = mapping.dst_x; x < mapping.dst_x + mapping.dst_width; x++) {
            int index = SampleIndex(bitmap, mapping, x, y);
            if (index < 0) {
                continue;
            }
            if (IsIndexHidden(bitmap, static_cast<uint8_t>(index), hide_flashing)) {
                continue;
            }
            if (bitmap.palette[index].a != 0) {
                out_has_visible = true;
                return true;
            }
        }
    }
    return true;
}

bool BitmapRenderer::RenderCaptionBitmap(const CaptionBitmap& bitmap, bool hide_flashing,
                                         Image& out_image, bool& out_has_visible_pixels) const {
    out_has_visible_pixels = false;

    if (!IsValidBitmapMetadata(bitmap)) {
        return false;
    }

    Mapping mapping;
    if (!PrepareMapping(bitmap, mapping)) {
        // Entirely clipped away: a valid bitmap that produces no pixels
        return true;
    }

    Bitmap target(mapping.dst_width, mapping.dst_height, PixelFormat::kRGBA8888);

    for (int y = 0; y < mapping.dst_height; y++) {
        ColorRGBA* line = target.GetPixelAt(0, y);
        for (int x = 0; x < mapping.dst_width; x++) {
            int index = SampleIndex(bitmap, mapping, mapping.dst_x + x, mapping.dst_y + y);
            if (index < 0 || IsIndexHidden(bitmap, static_cast<uint8_t>(index), hide_flashing)) {
                line[x] = ColorRGBA(0);
                continue;
            }
            ColorRGBA color = bitmap.palette[index];
            if (color.a == 0) {
                line[x] = ColorRGBA(0);
                continue;
            }
            line[x] = alphablend::Premultiply(color);
            out_has_visible_pixels = true;
        }
    }

    if (!out_has_visible_pixels) {
        return true;
    }

    out_image = Bitmap::ToImage(std::move(target));
    out_image.dst_x = mapping.dst_x;
    out_image.dst_y = mapping.dst_y;
    return true;
}

}  // namespace aribcaption
