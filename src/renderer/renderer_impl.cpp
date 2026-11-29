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
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include <cmath>
#include <algorithm>
#include <iterator>
#include "aribcaption/context.hpp"
#include "renderer/alphablend.hpp"
#include "renderer/bitmap.hpp"
#include "renderer/canvas.hpp"
#include "renderer/renderer_impl.hpp"

namespace aribcaption::internal {

namespace {

// Saturating helpers; the PTS sentinel never reaches these (AppendCaption rejects it),
// but a hostile input could still be close to the int64 limits.
int64_t SafeAdd(int64_t a, int64_t b) {
    if (b > 0 && a > INT64_MAX - b) {
        return INT64_MAX;
    }
    if (b < 0 && a < INT64_MIN - b) {
        return INT64_MIN;
    }
    return a + b;
}

int64_t SafeSub(int64_t a, int64_t b) {
    if (b > 0 && a < INT64_MIN + b) {
        return INT64_MIN;
    }
    if (b < 0 && a > INT64_MAX + b) {
        return INT64_MAX;
    }
    return a - b;
}

int64_t SafeMul(int64_t a, int64_t b) {
    if (a == 0 || b == 0) {
        return 0;
    }
    if (a > 0) {
        if (b > 0 && a > INT64_MAX / b) return INT64_MAX;
        if (b < 0 && b < INT64_MIN / a) return INT64_MIN;
    } else {
        if (b > 0 && a < INT64_MIN / b) return INT64_MIN;
        if (b < 0 && a < INT64_MAX / b) return INT64_MAX;
    }
    return a * b;
}

}  // namespace

RendererImpl::RendererImpl(Context& context)
    : context_(context), log_(GetContextLogger(context)), region_renderer_(context) {}

RendererImpl::~RendererImpl() = default;

bool RendererImpl::Initialize(CaptionType caption_type,
                              FontProviderType font_provider_type,
                              TextRendererType text_renderer_type) {
    expected_caption_type_ = caption_type;
    LoadDefaultFontFamilies();
    return region_renderer_.Initialize(font_provider_type, text_renderer_type);
}

void RendererImpl::LoadDefaultFontFamilies() {
    // Japanese fonts, also used as fallback for symbols (e.g. music symbols) that latin fonts usually lack
    std::vector<std::string> jpn_font_family;
#if defined(_WIN32)
    jpn_font_family = {
        "Windows TV MaruGothic",
        "Noto Sans JP",
        "MS Gothic",
    };
#elif defined(__APPLE__)
    jpn_font_family = {
        "Hiragino Maru Gothic ProN",
        "Hiragino Sans",
    };
#elif defined(__ANDROID__)
    // FontProviderAndroid resolves "sans-serif" to the Japanese font for jpn
#else  // Linux, or other platforms
    jpn_font_family = {
        "Noto Sans CJK JP",
        "Noto Sans CJK",
        "Source Han Sans JP",
    };
#endif

    // Default fonts for Japanese (jpn)
    std::vector<std::string> jpn_default_font_family = jpn_font_family;
    jpn_default_font_family.emplace_back("sans-serif");
    language_font_family_[ThreeCC("jpn")] = std::move(jpn_default_font_family);

    // Default fonts for latin languages, fallback to Japanese fonts for missing symbols
    std::vector<std::string> latin_default_font_family = { "sans-serif" };
    latin_default_font_family.insert(latin_default_font_family.end(),
                                     jpn_font_family.begin(), jpn_font_family.end());
    language_font_family_[0] = latin_default_font_family;  // Default language (0)
    language_font_family_[ThreeCC("eng")] = latin_default_font_family;  // English
    language_font_family_[ThreeCC("por")] = latin_default_font_family;  // Portuguese
    language_font_family_[ThreeCC("spa")] = latin_default_font_family;  // Spanish
}

void RendererImpl::SetStrokeWidth(float dots) {
    region_renderer_.SetStrokeWidth(dots);
    InvalidatePrevRenderedImages();
}

void RendererImpl::SetReplaceDRCS(bool replace) {
    region_renderer_.SetReplaceDRCS(replace);
    InvalidatePrevRenderedImages();
}

void RendererImpl::SetForceStrokeText(bool force_stroke) {
    region_renderer_.SetForceStrokeText(force_stroke);
    InvalidatePrevRenderedImages();
}

void RendererImpl::SetForceNoRuby(bool force_no_ruby) {
    force_no_ruby_ = force_no_ruby;
    InvalidatePrevRenderedImages();
}

void RendererImpl::SetForceNoBackground(bool force_no_background) {
    region_renderer_.SetForceNoBackground(force_no_background);
    InvalidatePrevRenderedImages();
}

void RendererImpl::SetMergeRegionImages(bool merge) {
    bool prev = merge_region_images_;
    merge_region_images_ = merge;
    if (prev != merge) {
        InvalidatePrevRenderedImages();
    }
}

void RendererImpl::SetBitmapFlashingEnabled(bool enabled) {
    if (bitmap_flashing_enabled_ != enabled) {
        bitmap_flashing_enabled_ = enabled;
        InvalidatePrevRenderedImages();
    }
}

bool RendererImpl::SetDefaultFontFamily(const std::vector<std::string>& font_family, bool force_default) {
    force_default_font_family_ = force_default;
    return SetLanguageSpecificFontFamily(0, font_family);
}

bool RendererImpl::SetLanguageSpecificFontFamily(uint32_t language_code, const std::vector<std::string>& font_family) {
    if (font_family.empty()) {
        return false;
    }

    language_font_family_[language_code] = font_family;

    InvalidatePrevRenderedImages();
    return true;
}

void RendererImpl::SetReplaceMSZHalfWidthGlyph(bool replace) {
    region_renderer_.SetReplaceMSZHalfWidthGlyph(replace);
    InvalidatePrevRenderedImages();
}

bool RendererImpl::SetFrameSize(int frame_width, int frame_height) {
    if (frame_width < 0 || frame_height < 0) {
        assert(frame_width >= 0 && frame_height >= 0 && "Frame width/height must >= 0");
        return false;
    }

    if (frame_width_ != frame_width || frame_height_ != frame_height) {
        InvalidatePrevRenderedImages();
    }

    frame_width_ = frame_width;
    frame_height_ = frame_height;
    frame_size_inited_ = true;

    SetMargins(margin_top_, margin_bottom_, margin_left_, margin_right_);

    return true;
}

bool RendererImpl::SetMargins(int top, int bottom, int left, int right) {
    if (!frame_size_inited_) {
        assert(frame_size_inited_ && "Frame size is not indicated, call SetFrameSize() first");
        return false;
    }

    int video_width = frame_width_ - left - right;
    int video_height = frame_height_ - top - bottom;

    if (video_width < 0 || video_height < 0) {
        log_->e("RendererImpl: Invalid margins, video area size attempts to be < 0");
        return false;
    }

    if (margin_top_ != top || margin_bottom_ != bottom || margin_left_ != left || margin_right_ != right) {
        InvalidatePrevRenderedImages();
    }

    video_area_width_ = video_width;
    video_area_height_ = video_height;
    video_area_start_x_ = left;
    video_area_start_y_ = top;
    video_area_size_inited_ = true;

    margin_top_ = top;
    margin_bottom_ = bottom;
    margin_left_ = left;
    margin_right_ = right;
    margins_inited_ = true;

    return true;
}

void RendererImpl::SetStoragePolicy(CaptionStoragePolicy policy, std::optional<size_t> upper_limit) {
    storage_policy_ = policy;

    if (policy == CaptionStoragePolicy::kUpperLimitCount) {
        assert(upper_limit.has_value());
        upper_limit_count_ = upper_limit.value();
    } else if (policy == CaptionStoragePolicy::kUpperLimitDuration) {
        assert(upper_limit.has_value());
        upper_limit_duration_ = upper_limit.value();
    }
}

bool RendererImpl::AppendCaption(const Caption& caption) {
    assert(caption.pts != PTS_NOPTS && "Caption without PTS is not supported");
    assert(caption.plane_width > 0 && caption.plane_height > 0);

    if (caption.pts == PTS_NOPTS || caption.plane_width <= 0 || caption.plane_height <= 0) {
        return false;
    }

    if (!ValidateCaptionPaint(caption)) {
        return false;
    }

    int64_t pts = caption.pts;

    bool cached_caption_affected = false;

    if (captions_.empty()) {
        captions_.emplace(pts, caption);
    } else {
        auto prev = captions_.lower_bound(pts - 1);
        if (prev == captions_.end() || (prev != captions_.begin() && prev->first > pts - 1)) {
            --prev;
        }

        // Correct previous caption's duration
        if (prev->first < pts && prev->second.wait_duration == DURATION_INDEFINITE) {
            Caption& prev_caption = prev->second;
            prev_caption.wait_duration = pts - prev_caption.pts;
            if (prev->first == prev_rendered_caption_pts_) {
                cached_caption_affected = true;
            }
        }

        captions_.insert_or_assign(std::next(prev), pts, caption);
    }

    // A later caption bounds the cached caption's duration / flashing phase interval
    if (has_prev_rendered_caption_ && (prev_rendered_has_flash_ || pts > prev_rendered_caption_pts_) &&
            pts > prev_rendered_caption_pts_) {
        cached_caption_affected = true;
    }

    if (cached_caption_affected || pts <= prev_rendered_caption_pts_) {
        InvalidatePrevRenderedImages();
    }

    CleanupCaptionsIfNecessary();
    return true;
}

bool RendererImpl::AppendCaption(Caption&& caption) {
    assert(caption.pts != PTS_NOPTS && "Caption without PTS is not supported");
    assert(caption.plane_width > 0 && caption.plane_height > 0);

    if (caption.pts == PTS_NOPTS || caption.plane_width <= 0 || caption.plane_height <= 0) {
        return false;
    }

    if (!ValidateCaptionPaint(caption)) {
        return false;
    }

    int64_t pts = caption.pts;

    bool cached_caption_affected = false;

    if (captions_.empty()) {
        captions_.emplace(pts, std::move(caption));
    } else {
        auto prev = captions_.lower_bound(pts - 1);
        if (prev == captions_.end() || (prev != captions_.begin() && prev->first > pts - 1)) {
            --prev;
        }

        // Correct previous caption's duration
        if (prev->first < pts && prev->second.wait_duration == DURATION_INDEFINITE) {
            Caption& prev_caption = prev->second;
            prev_caption.wait_duration = pts - prev_caption.pts;
            if (prev->first == prev_rendered_caption_pts_) {
                cached_caption_affected = true;
            }
        }

        captions_.insert_or_assign(std::next(prev), pts, std::move(caption));
    }

    if (has_prev_rendered_caption_ && prev_rendered_has_flash_ && pts > prev_rendered_caption_pts_) {
        cached_caption_affected = true;
    }

    if (cached_caption_affected || pts <= prev_rendered_caption_pts_) {
        InvalidatePrevRenderedImages();
    }

    CleanupCaptionsIfNecessary();
    return true;
}

bool RendererImpl::ValidateCaptionPaint(const Caption& caption) {
    if (caption.paint_order.empty()) {
        // Legacy captions paint regions in natural order; bitmaps are only valid with a paint order
        return caption.bitmaps.empty();
    }

    size_t non_empty_regions = 0;
    for (const CaptionRegion& region : caption.regions) {
        if (!region.chars.empty()) {
            non_empty_regions++;
        }
    }

    std::vector<bool> region_seen(caption.regions.size(), false);
    std::vector<bool> bitmap_seen(caption.bitmaps.size(), false);

    for (const CaptionPaintItem& item : caption.paint_order) {
        if (item.kind == CaptionPaintKind::kRegion) {
            if (item.index >= caption.regions.size()) {
                return false;
            }
            if (caption.regions[item.index].chars.empty()) {
                // Only non-empty regions may be listed
                return false;
            }
            if (region_seen[item.index]) {
                return false;
            }
            region_seen[item.index] = true;
        } else if (item.kind == CaptionPaintKind::kBitmap) {
            if (item.index >= caption.bitmaps.size()) {
                return false;
            }
            if (bitmap_seen[item.index]) {
                return false;
            }
            bitmap_seen[item.index] = true;
        } else {
            return false;
        }
    }

    for (bool seen : region_seen) {
        (void)seen;
    }

    // Every non-empty region and every bitmap must be listed exactly once
    for (size_t i = 0; i < caption.regions.size(); i++) {
        if (!caption.regions[i].chars.empty() && !region_seen[i]) {
            return false;
        }
    }
    for (size_t i = 0; i < caption.bitmaps.size(); i++) {
        if (!bitmap_seen[i]) {
            return false;
        }
    }

    // Bitmap metadata must be self-consistent and safe to read
    for (const CaptionBitmap& bitmap : caption.bitmaps) {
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
    }

    return non_empty_regions <= caption.paint_order.size();
}

void RendererImpl::CleanupCaptionsIfNecessary() {
    if (storage_policy_ == CaptionStoragePolicy::kUnlimited) {
        return;
    } else if (storage_policy_ == CaptionStoragePolicy::kMinimum) {
        if (prev_rendered_caption_pts_ == PTS_NOPTS) {
            return;
        }
        auto prev_rendered_caption_iter = captions_.find(prev_rendered_caption_pts_);
        if (prev_rendered_caption_iter != captions_.end()) {
            captions_.erase(captions_.begin(), prev_rendered_caption_iter);
        }
    } else if (storage_policy_ == CaptionStoragePolicy::kUpperLimitCount) {
        if (captions_.size() <= upper_limit_count_) {
            return;
        }
        auto erase_end = std::prev(captions_.end(), static_cast<ptrdiff_t>(upper_limit_count_));
        if (erase_end != captions_.begin()) {
            captions_.erase(captions_.begin(), erase_end);
        }
    } else if (storage_policy_ == CaptionStoragePolicy::kUpperLimitDuration) {
        if (captions_.empty()) {
            return;
        }
        int64_t last_caption_pts = captions_.rbegin()->first;
        int64_t erase_end_pts = last_caption_pts - static_cast<int64_t>(upper_limit_duration_);
        auto erase_end = captions_.lower_bound(erase_end_pts);
        if (erase_end != captions_.end() && erase_end != captions_.begin()) {
            captions_.erase(captions_.begin(), erase_end);
        }
    }
}

Caption* RendererImpl::QueryCaptionAt(int64_t pts) {
    if (captions_.empty()) {
        return nullptr;
    }

    auto iter = captions_.lower_bound(pts);
    if (iter == captions_.end() || (iter != captions_.begin() && iter->first > pts)) {
        --iter;
    }

    Caption& caption = iter->second;
    if (pts < caption.pts) {
        return nullptr;
    }
    if (caption.wait_duration != DURATION_INDEFINITE &&
            SafeSub(pts, caption.pts) >= caption.wait_duration) {
        // Timeout, no arithmetic on the PTS sentinel
        return nullptr;
    }
    return &caption;
}

bool RendererImpl::HasFlashingBitmaps(const Caption& caption) const {
    if (!bitmap_flashing_enabled_) {
        return false;
    }
    for (const CaptionBitmap& bitmap : caption.bitmaps) {
        if (!bitmap.flashing_indices.empty()) {
            return true;
        }
    }
    return false;
}

auto RendererImpl::ComputePhaseInterval(const Caption& caption, int64_t query_pts) -> PhaseInterval {
    PhaseInterval interval;
    int64_t elapsed = SafeSub(query_pts, caption.pts);
    interval.phase = elapsed / 500;
    if (elapsed < 0 && elapsed % 500 != 0) {
        interval.phase -= 1;
    }
    interval.start = SafeAdd(caption.pts, SafeMul(interval.phase, 500));
    interval.end = SafeAdd(caption.pts, SafeMul(SafeAdd(interval.phase, 1), 500));
    return interval;
}

int64_t RendererImpl::QueryNextCaptionPts(std::map<int64_t, Caption>::iterator iter) {
    auto next = std::next(iter);
    if (next == captions_.end()) {
        return DURATION_INDEFINITE;
    }
    return next->first;
}

RenderStatus RendererImpl::TryRender(int64_t pts) {
    if (!frame_size_inited_ || !margins_inited_) {
        return RenderStatus::kError;
    }

    Caption* caption = QueryCaptionAt(pts);
    if (!caption) {
        return RenderStatus::kNoImage;
    }

    bool has_bitmaps = !caption->bitmaps.empty();
    if (caption->regions.empty() && !has_bitmaps) {
        return RenderStatus::kNoImage;
    }

    bool has_flashing = HasFlashingBitmaps(*caption);
    int64_t phase = 0;
    if (has_flashing) {
        phase = ComputePhaseInterval(*caption, pts).phase;
    }

    size_t signature = ComputeContentSignature(*caption);

    if (has_prev_rendered_caption_ && prev_rendered_signature_ == signature &&
            prev_rendered_has_flash_ == has_flashing && prev_rendered_phase_ == phase) {
        if (!prev_rendered_images_.empty()) {
            return RenderStatus::kGotImageUnchanged;
        } else {
            return RenderStatus::kNoImage;
        }
    }

    if (!has_flashing && !has_bitmaps) {
        // Legacy caption without any bitmap: keep rendering unconditionally,
        // exactly like before bitmap support existed
        return RenderStatus::kGotImage;
    }

    // Bitmap-only captions may be entirely transparent at this phase. Use exactly the same
    // phase decision as Render() so that both report kNoImage for that interval.
    if (caption->regions.empty()) {
        AdjustCaptionArea(caption->plane_width, caption->plane_height);
        bool hide_flashing = has_flashing && (phase % 2 != 0);
        bool any_visible = false;
        for (const CaptionBitmap& bitmap : caption->bitmaps) {
            bool has_visible = false;
            if (!bitmap_renderer_.HasVisiblePixels(bitmap, hide_flashing, has_visible)) {
                return RenderStatus::kError;
            }
            any_visible = any_visible || has_visible;
        }
        if (!any_visible) {
            return RenderStatus::kNoImage;
        }
    }

    return RenderStatus::kGotImage;
}

RenderStatus RendererImpl::Render(int64_t pts, RenderResult& out_result) {
    if (!frame_size_inited_ || !margins_inited_) {
        assert(frame_size_inited_ && margins_inited_ && "Frame size / margins must be indicated first");
        return RenderStatus::kError;
    }

    out_result.pts = 0;
    out_result.duration = 0;
    out_result.images.clear();

    if (captions_.empty()) {
        InvalidatePrevRenderedImages();
        return RenderStatus::kNoImage;
    }

    auto iter = captions_.lower_bound(pts);
    if (iter == captions_.end() || (iter != captions_.begin() && iter->first > pts)) {
        --iter;
    }

    Caption& caption = iter->second;
    if (pts < caption.pts ||
            (caption.wait_duration != DURATION_INDEFINITE &&
             SafeSub(pts, caption.pts) >= caption.wait_duration)) {
        // Timeout
        InvalidatePrevRenderedImages();
        return RenderStatus::kNoImage;
    }
    if (caption.regions.empty() && caption.bitmaps.empty()) {
        InvalidatePrevRenderedImages();
        return RenderStatus::kNoImage;
    }

    return RenderCaption(caption, pts, out_result);
}

RenderStatus RendererImpl::RenderCaption(Caption& caption, int64_t query_pts, RenderResult& out_result) {
    bool has_flashing = HasFlashingBitmaps(caption);
    int64_t phase = 0;
    if (has_flashing) {
        phase = ComputePhaseInterval(caption, query_pts).phase;
    }

    size_t signature = ComputeContentSignature(caption);

    // Captions without any bitmap keep the pre-bitmap cache identity: same PTS means unchanged,
    // regardless of any later captions that bounded their duration.
    if (!has_flashing && caption.bitmaps.empty() && has_prev_rendered_caption_ &&
            prev_rendered_caption_pts_ == caption.pts) {
        if (!prev_rendered_images_.empty()) {
            out_result.pts = prev_rendered_caption_pts_;
            out_result.duration = prev_rendered_caption_duration_;
            out_result.images = prev_rendered_images_;
            return RenderStatus::kGotImageUnchanged;
        }
        // Legacy result with no images is still reported as unchanged
        out_result.pts = prev_rendered_caption_pts_;
        out_result.duration = prev_rendered_caption_duration_;
        out_result.images.clear();
        return RenderStatus::kGotImageUnchanged;
    }

    if (has_prev_rendered_caption_ && prev_rendered_signature_ == signature &&
            prev_rendered_has_flash_ == has_flashing && prev_rendered_phase_ == phase) {
        // Reuse previous rendered caption
        if (!prev_rendered_images_.empty()) {
            out_result.pts = has_flashing ? prev_rendered_result_pts_ : prev_rendered_caption_pts_;
            out_result.duration = has_flashing ? prev_rendered_result_duration_ : prev_rendered_caption_duration_;
            out_result.images = prev_rendered_images_;
            return RenderStatus::kGotImageUnchanged;
        }
        if (prev_rendered_legacy_empty_) {
            // Pre-bitmap behavior: a caption whose regions rendered to no images still
            // reports kGotImage with an empty image list
            out_result.pts = prev_rendered_caption_pts_;
            out_result.duration = prev_rendered_caption_duration_;
            out_result.images.clear();
            return RenderStatus::kGotImageUnchanged;
        }
        // No visible pixels for this phase: report NoImage consistently with the cache
        out_result.images.clear();
        return RenderStatus::kNoImage;
    }

    // Prepare for rendering

    // Set up Font Language
    region_renderer_.SetFontLanguage(caption.iso6392_language_code);

    // Set up Font Family
    uint32_t language_code = caption.iso6392_language_code;
    if (force_default_font_family_ || language_font_family_.find(language_code) == language_font_family_.end()) {
        language_code = 0;
    }
    region_renderer_.SetFontFamily(language_font_family_[language_code]);

    // Set up origin plane size / target caption area
    AdjustCaptionArea(caption.plane_width, caption.plane_height);

    std::vector<Image> images;

    if (caption.paint_order.empty()) {
        // Legacy caption: regions only, natural order (bitmaps validated as empty on AppendCaption)
        for (CaptionRegion& region : caption.regions) {
            if (region.is_ruby && force_no_ruby_) {
                continue;
            }
            Result<Image, RegionRenderError> result = region_renderer_.RenderCaptionRegion(region, caption.drcs_map);
            if (result.is_ok()) {
                images.push_back(std::move(result.value()));
            } else if (result.error() == RegionRenderError::kImageTooSmall) {
                continue;
            } else if (result.error() == RegionRenderError::kCodePointNotFound) {
                log_->w("RendererImpl: Skip region since none of its characters can be found in fonts");
                continue;
            } else {
                log_->e("RendererImpl: RenderCaptionRegion() failed with error: %d", static_cast<int>(result.error()));
                InvalidatePrevRenderedImages();
                return RenderStatus::kError;
            }
        }
    } else {
        bool hide_flashing = has_flashing && (phase % 2 != 0);
        for (const CaptionPaintItem& item : caption.paint_order) {
            if (item.kind == CaptionPaintKind::kRegion) {
                if (item.index >= caption.regions.size()) {
                    InvalidatePrevRenderedImages();
                    return RenderStatus::kError;
                }
                CaptionRegion& region = caption.regions[item.index];
                if (region.is_ruby && force_no_ruby_) {
                    continue;
                }
                Result<Image, RegionRenderError> result =
                    region_renderer_.RenderCaptionRegion(region, caption.drcs_map);
                if (result.is_ok()) {
                    images.push_back(std::move(result.value()));
                } else if (result.error() == RegionRenderError::kImageTooSmall) {
                    continue;
                } else if (result.error() == RegionRenderError::kCodePointNotFound) {
                    log_->w("RendererImpl: Skip region since none of its characters can be found in fonts");
                    continue;
                } else {
                    log_->e("RendererImpl: RenderCaptionRegion() failed with error: %d",
                            static_cast<int>(result.error()));
                    InvalidatePrevRenderedImages();
                    return RenderStatus::kError;
                }
            } else {
                if (item.index >= caption.bitmaps.size()) {
                    InvalidatePrevRenderedImages();
                    return RenderStatus::kError;
                }
                const CaptionBitmap& bitmap = caption.bitmaps[item.index];
                Image image;
                bool has_visible = false;
                if (!bitmap_renderer_.RenderCaptionBitmap(bitmap, hide_flashing, image, has_visible)) {
                    InvalidatePrevRenderedImages();
                    return RenderStatus::kError;
                }
                if (has_visible) {
                    images.push_back(std::move(image));
                }
            }
        }
    }

    if (images.empty()) {
        if (has_flashing) {
            // All content is fully transparent at this phase
            InvalidatePrevRenderedImages();
            out_result.images.clear();
            out_result.pts = 0;
            out_result.duration = 0;
            return RenderStatus::kNoImage;
        }
        // Legacy behavior: no bitmap involved, keep the old "rendered but empty" result
        if (caption.bitmaps.empty()) {
            has_prev_rendered_caption_ = true;
            prev_rendered_signature_ = signature;
            prev_rendered_has_flash_ = false;
            prev_rendered_phase_ = 0;
            prev_rendered_caption_pts_ = caption.pts;
            prev_rendered_caption_duration_ = caption.wait_duration;
            prev_rendered_result_pts_ = caption.pts;
            prev_rendered_result_duration_ = caption.wait_duration;
            prev_rendered_images_.clear();
            prev_rendered_legacy_empty_ = true;
            out_result.pts = caption.pts;
            out_result.duration = caption.wait_duration;
            out_result.images.clear();
            return RenderStatus::kGotImage;
        }
        InvalidatePrevRenderedImages();
        out_result.images.clear();
        out_result.pts = 0;
        out_result.duration = 0;
        return RenderStatus::kNoImage;
    }

    if (merge_region_images_ && images.size() > 1) {
        Image merged = MergeImages(images);
        images.clear();
        images.push_back(std::move(merged));
    }

    // Regions are rendered and merged with premultiplied alpha, but output images are straight alpha
    for (Image& image : images) {
        UnpremultiplyImage(image);
    }

    // Determine the result PTS / duration reported for this phase
    int64_t result_pts = caption.pts;
    int64_t result_duration = caption.wait_duration;

    if (has_flashing) {
        PhaseInterval interval = ComputePhaseInterval(caption, query_pts);
        int64_t start = std::max(interval.start, caption.pts);
        int64_t end = interval.end;

        if (caption.wait_duration != DURATION_INDEFINITE) {
            end = std::min(end, SafeAdd(caption.pts, caption.wait_duration));
        }
        int64_t next_pts = QueryNextCaptionPts(captions_.find(caption.pts));
        if (next_pts != DURATION_INDEFINITE) {
            end = std::min(end, next_pts);
        }

        result_pts = start;
        result_duration = end > start ? end - start : 0;
    }

    has_prev_rendered_caption_ = true;
    prev_rendered_signature_ = signature;
    prev_rendered_has_flash_ = has_flashing;
    prev_rendered_phase_ = phase;
    prev_rendered_caption_pts_ = caption.pts;
    prev_rendered_caption_duration_ = caption.wait_duration;
    prev_rendered_result_pts_ = result_pts;
    prev_rendered_result_duration_ = result_duration;
    prev_rendered_legacy_empty_ = false;
    prev_rendered_images_ = std::move(images);

    out_result.pts = result_pts;
    out_result.duration = result_duration;
    out_result.images = prev_rendered_images_;
    return RenderStatus::kGotImage;
}

Image RendererImpl::MergeImages(std::vector<Image>& images) {
    assert(!images.empty());

    Rect rect(images[0].dst_x, images[0].dst_y, images[0].dst_x, images[0].dst_y);

    for (auto& image : images) {
        rect.Include(image.dst_x, image.dst_y);  // top left corner
        rect.Include(image.dst_x + image.width - 1, image.dst_y + image.height - 1);  // bottom right corner
    }

    Bitmap bitmap(rect.width(), rect.height(), PixelFormat::kRGBA8888);
    Canvas canvas(bitmap);

    for (auto& image : images) {
        int x = image.dst_x - rect.left;
        int y = image.dst_y - rect.top;
        Bitmap bmp = Bitmap::FromImage(std::move(image));
        canvas.DrawPremultipliedBitmap(bmp, x, y);
    }

    Image merged = Bitmap::ToImage(std::move(bitmap));
    merged.dst_x = rect.left;
    merged.dst_y = rect.top;
    return merged;
}

void RendererImpl::UnpremultiplyImage(Image& image) {
    for (int y = 0; y < image.height; y++) {
        auto line = reinterpret_cast<ColorRGBA*>(image.bitmap.data() + static_cast<size_t>(y) * image.stride);
        alphablend::UnpremultiplyLine(line, static_cast<size_t>(image.width));
    }
}

void RendererImpl::AdjustCaptionArea(int origin_plane_width, int origin_plane_height) {
    float x_magnification = static_cast<float>(video_area_width_) / static_cast<float>(origin_plane_width);
    float y_magnification = static_cast<float>(video_area_height_) / static_cast<float>(origin_plane_height);
    float magnification = std::min(x_magnification, y_magnification);

    int caption_area_width = static_cast<int>(std::floor(static_cast<float>(origin_plane_width) * magnification));
    int caption_area_height = static_cast<int>(std::floor(static_cast<float>(origin_plane_height) * magnification));
    int caption_area_start_x = video_area_start_x_ + (video_area_width_ - caption_area_width) / 2;
    int caption_area_start_y = video_area_start_y_ + (video_area_height_ - caption_area_height) / 2;

    Rect caption_area(caption_area_start_x,
                      caption_area_start_y,
                      caption_area_start_x + caption_area_width,
                      caption_area_start_y + caption_area_height);

    region_renderer_.SetOriginalPlaneSize(origin_plane_width, origin_plane_height);
    region_renderer_.SetTargetCaptionAreaRect(caption_area);

    bitmap_renderer_.SetOriginalPlaneSize(origin_plane_width, origin_plane_height);
    bitmap_renderer_.SetTargetCaptionAreaRect(caption_area);
    bitmap_renderer_.SetVideoAreaRect(Rect(video_area_start_x_,
                                           video_area_start_y_,
                                           video_area_start_x_ + video_area_width_,
                                           video_area_start_y_ + video_area_height_));
}

void RendererImpl::Flush() {
    captions_.clear();
    InvalidatePrevRenderedImages();
}

void RendererImpl::InvalidatePrevRenderedImages() {
    has_prev_rendered_caption_ = false;
    prev_rendered_signature_ = 0;
    prev_rendered_has_flash_ = false;
    prev_rendered_phase_ = 0;
    prev_rendered_caption_pts_ = PTS_NOPTS;
    prev_rendered_caption_duration_ = 0;
    prev_rendered_result_pts_ = PTS_NOPTS;
    prev_rendered_result_duration_ = 0;
    prev_rendered_legacy_empty_ = false;
    prev_rendered_images_.clear();
}

size_t RendererImpl::ComputeContentSignature(const Caption& caption) {
    // FNV-1a over the content that affects painting: regions, bitmaps and paint order.
    // Captions in the map are never mutated behind our back, so hashing them is cheap and stable.
    size_t hash = static_cast<size_t>(1469598103934665603ULL);
    auto mix = [&hash](const void* data, size_t size) {
        const uint8_t* bytes = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; i++) {
            hash ^= bytes[i];
            hash *= static_cast<size_t>(1099511628211ULL);
        }
    };
    auto mix_value = [&mix](const auto& value) { mix(&value, sizeof(value)); };

    mix_value(caption.pts);
    mix_value(caption.wait_duration);

    for (const CaptionRegion& region : caption.regions) {
        mix_value(region.x);
        mix_value(region.y);
        mix_value(region.width);
        mix_value(region.height);
        mix_value(region.is_ruby);
        for (const CaptionChar& ch : region.chars) {
            mix_value(ch.type);
            mix_value(ch.codepoint);
            mix_value(ch.x);
            mix_value(ch.y);
            mix_value(ch.char_width);
            mix_value(ch.char_height);
            mix_value(ch.text_color.u32);
            mix_value(ch.back_color.u32);
            mix_value(ch.style);
            mix_value(ch.enclosure_style);
        }
    }

    for (const CaptionBitmap& bitmap : caption.bitmaps) {
        mix_value(bitmap.x);
        mix_value(bitmap.y);
        mix_value(bitmap.width);
        mix_value(bitmap.height);
        mix(bitmap.indices.data(), bitmap.indices.size());
        for (const ColorRGBA& color : bitmap.palette) {
            mix_value(color.u32);
        }
        mix(bitmap.flashing_indices.data(), bitmap.flashing_indices.size());
    }

    for (const CaptionPaintItem& item : caption.paint_order) {
        mix_value(item.kind);
        mix_value(item.index);
    }

    return hash;
}

}  // namespace aribcaption::internal
