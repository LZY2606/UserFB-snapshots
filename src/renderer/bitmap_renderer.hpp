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

#ifndef ARIBCAPTION_BITMAP_RENDERER_HPP
#define ARIBCAPTION_BITMAP_RENDERER_HPP

#include "aribcaption/caption.hpp"
#include "aribcaption/image.hpp"
#include "renderer/rect.hpp"

namespace aribcaption {

/**
 * Renders indexed CaptionBitmaps into premultiplied RGBA images.
 *
 * Geometry follows RegionRenderer: the caption plane is mapped into the caption area
 * computed by RendererImpl::AdjustCaptionArea, then the valid target range is clipped
 * to the video area. Sampling is nearest-neighbor at floor((pixel_center - origin) / scale).
 */
class BitmapRenderer {
public:
    BitmapRenderer() = default;
    ~BitmapRenderer() = default;
public:
    void SetOriginalPlaneSize(int plane_width, int plane_height);
    void SetTargetCaptionAreaRect(const Rect& rect);
    void SetVideoAreaRect(const Rect& rect);

    /**
     * Render one bitmap.
     *
     * @param bitmap         indexed bitmap to render
     * @param hide_flashing  true during an odd flashing phase: pixels whose palette index
     *                       is listed in bitmap.flashing_indices are made transparent
     * @param out_image      premultiplied RGBA image; valid only if the function returns true
     *                       and out_has_visible_pixels is true
     * @param out_has_visible_pixels  whether any target pixel has non-zero alpha
     * @return false only if the bitmap metadata is invalid
     */
    bool RenderCaptionBitmap(const CaptionBitmap& bitmap, bool hide_flashing,
                             Image& out_image, bool& out_has_visible_pixels) const;

    /**
     * Check whether rendering the bitmap would produce any non-transparent pixel,
     * using exactly the same geometry and sampling as RenderCaptionBitmap().
     */
    bool HasVisiblePixels(const CaptionBitmap& bitmap, bool hide_flashing, bool& out_has_visible) const;
public:
    BitmapRenderer(const BitmapRenderer&) = delete;
    BitmapRenderer& operator=(const BitmapRenderer&) = delete;
private:
    struct Mapping {
        int dst_x = 0;          // absolute left of the clipped target range
        int dst_y = 0;          // absolute top of the clipped target range
        int dst_width = 0;
        int dst_height = 0;
        int area_start_x = 0;   // absolute origin of the caption area
        int area_start_y = 0;
        double x_scale = 1.0;   // caption_area / plane
        double y_scale = 1.0;
    };
    bool PrepareMapping(const CaptionBitmap& bitmap, Mapping& out_mapping) const;
    int SampleIndex(const CaptionBitmap& bitmap, const Mapping& mapping, int dst_x, int dst_y) const;
    bool IsIndexHidden(const CaptionBitmap& bitmap, uint8_t index, bool hide_flashing) const;
private:
    bool plane_inited_ = false;
    int plane_width_ = 0;
    int plane_height_ = 0;

    bool caption_area_inited_ = false;
    int caption_area_start_x_ = 0;
    int caption_area_start_y_ = 0;
    int caption_area_width_ = 0;
    int caption_area_height_ = 0;

    bool video_area_inited_ = false;
    int video_area_start_x_ = 0;
    int video_area_start_y_ = 0;
    int video_area_width_ = 0;
    int video_area_height_ = 0;
};

}  // namespace aribcaption

#endif  // ARIBCAPTION_BITMAP_RENDERER_HPP
