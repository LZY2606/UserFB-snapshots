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

#ifndef ARIBCAPTION_RENDERER_IMPL_HPP
#define ARIBCAPTION_RENDERER_IMPL_HPP

#include <cstdint>
#include <memory>
#include <vector>
#include <map>
#include "aribcaption/caption.hpp"
#include "aribcaption/renderer.hpp"
#include "base/logger.hpp"
#include "renderer/bitmap_renderer.hpp"
#include "renderer/region_renderer.hpp"

namespace aribcaption::internal {

class RendererImpl {
public:
    explicit RendererImpl(Context& context);
    ~RendererImpl();
public:
    bool Initialize(CaptionType caption_type = CaptionType::kCaption,
                    FontProviderType font_provider_type = FontProviderType::kAuto,
                    TextRendererType text_renderer_type = TextRendererType::kAuto);

    void SetStrokeWidth(float dots);
    void SetReplaceDRCS(bool replace);
    void SetForceStrokeText(bool force_stroke);
    void SetForceNoRuby(bool force_no_ruby);
    void SetForceNoBackground(bool force_no_background);
    void SetMergeRegionImages(bool merge);
    void SetBitmapFlashingEnabled(bool enabled);

    bool SetDefaultFontFamily(const std::vector<std::string>& font_family, bool force_default);
    bool SetLanguageSpecificFontFamily(uint32_t language_code, const std::vector<std::string>& font_family);
    void SetReplaceMSZHalfWidthGlyph(bool replace);
    bool SetFrameSize(int frame_width, int frame_height);
    bool SetMargins(int top, int bottom, int left, int right);

    void SetStoragePolicy(CaptionStoragePolicy policy, std::optional<size_t> upper_limit = std::nullopt);

    bool AppendCaption(const Caption& caption);
    bool AppendCaption(Caption&& caption);

    RenderStatus TryRender(int64_t pts);
    RenderStatus Render(int64_t pts, RenderResult& out_result);
    void Flush();
private:
    void LoadDefaultFontFamilies();
    void CleanupCaptionsIfNecessary();
    void AdjustCaptionArea(int origin_plane_width, int origin_plane_height);
    void InvalidatePrevRenderedImages();
private:
    static Image MergeImages(std::vector<Image>& images);
    static void UnpremultiplyImage(Image& image);

    // Returns the caption active at @p pts, or nullptr. Does not modify state.
    Caption* QueryCaptionAt(int64_t pts);
    // Stable identity of the content of @p caption (regions, bitmaps and paint order).
    static size_t ComputeContentSignature(const Caption& caption);
    // Validate paint order / bitmap metadata of an appended caption.
    static bool ValidateCaptionPaint(const Caption& caption);
    // Number of captions that follow the caption at @p iter (their PTS bound its phase).
    int64_t QueryNextCaptionPts(std::map<int64_t, Caption>::iterator iter);
    struct PhaseInterval {
        int64_t phase = 0;
        int64_t start = 0;
        int64_t end = 0;
    };
    PhaseInterval ComputePhaseInterval(const Caption& caption, int64_t query_pts);
    bool HasFlashingBitmaps(const Caption& caption) const;
    RenderStatus RenderCaption(Caption& caption, int64_t query_pts, RenderResult& out_result);
public:
    RendererImpl(const RendererImpl&) = delete;
    RendererImpl& operator=(const RendererImpl&) = delete;
private:
    Context& context_;
    std::shared_ptr<Logger> log_;

    CaptionType expected_caption_type_ = CaptionType::kDefault;

    // iso639_language_code => FontFamily
    // language code 0 as default FontFamily
    std::unordered_map<uint32_t, std::vector<std::string>> language_font_family_;

    bool force_no_ruby_ = false;
    bool force_default_font_family_ = false;

    bool frame_size_inited_ = false;
    int frame_width_ = 0;
    int frame_height_ = 0;

    bool video_area_size_inited_ = false;
    int video_area_width_ = 0;
    int video_area_height_ = 0;
    int video_area_start_x_ = 0;
    int video_area_start_y_ = 0;

    bool margins_inited_ = false;
    int margin_top_ = 0;
    int margin_bottom_ = 0;
    int margin_left_ = 0;
    int margin_right_ = 0;

    CaptionStoragePolicy storage_policy_ = CaptionStoragePolicy::kMinimum;
    size_t upper_limit_count_ = 0;
    size_t upper_limit_duration_ = 0;

    bool merge_region_images_ = false;
    bool bitmap_flashing_enabled_ = true;

    // PTS => Caption
    // Sorted by PTS incrementally
    std::map<int64_t, Caption> captions_;

    RegionRenderer region_renderer_;
    BitmapRenderer bitmap_renderer_;

    bool has_prev_rendered_caption_ = false;
    // Content signature of the caption whose images are cached
    size_t prev_rendered_signature_ = 0;
    bool prev_rendered_has_flash_ = false;
    int64_t prev_rendered_phase_ = 0;
    int64_t prev_rendered_caption_pts_ = PTS_NOPTS;
    int64_t prev_rendered_caption_duration_ = 0;
    // PTS / duration actually reported for the cached image (phase interval for flashing captions)
    int64_t prev_rendered_result_pts_ = PTS_NOPTS;
    int64_t prev_rendered_result_duration_ = 0;
    // Cached caption rendered to zero images (pre-bitmap behavior, reports kGotImageUnchanged)
    bool prev_rendered_legacy_empty_ = false;
    std::vector<Image> prev_rendered_images_;
};

}  // namespace aribcaption::internal

#endif  // ARIBCAPTION_RENDERER_IMPL_HPP
