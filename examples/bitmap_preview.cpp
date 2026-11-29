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
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES AND
 * FITNESS FOR A PARTICULAR PURPOSE.
 */

// Render a real 0x35 bitmap PES through the public Decoder + Renderer and write
// the resulting 960x540 P7 RGBA PAM at 1000ms.
//
// Usage: bitmap_preview <output.pam>
// Exits non-zero on any failure.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "aribcaption/aribcaption.hpp"

namespace {

// Hand-built 2x1 indexed PNG: both palette entries are opaque red, index 1 flashes.
// Layout mirrors task_support/bitmap_fixture.h.
const uint8_t kPng[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
    0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
    0x08, 0x03, 0x00, 0x00, 0x00, 0xc3, 0xfc, 0x8f, 0xb8,
    0x00, 0x00, 0x00, 0x06, 0x50, 0x4c, 0x54, 0x45, 0xff, 0x00, 0x00, 0xff,
    0x00, 0x00, 0xff, 0x3b, 0x26, 0xee,
    0x00, 0x00, 0x00, 0x0e, 0x49, 0x44, 0x41, 0x54, 0x78, 0x01, 0x01, 0x03,
    0x00, 0xfc, 0xff, 0x00, 0x00, 0x01, 0x00, 0x04, 0x00, 0x02, 0x0b, 0x21,
    0x8b, 0x71,
    0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82
};

// A statement PES whose data unit loop holds a single 0x35 bitmap unit at (10, 10)
// with FLC = {1}, placed in the middle of the loop.
std::vector<uint8_t> BuildPes() {
    std::vector<uint8_t> unit;
    unit.push_back(0x00);  // x = 10
    unit.push_back(0x0A);
    unit.push_back(0x00);  // y = 10
    unit.push_back(0x0A);
    unit.push_back(0x01);  // FLC count
    unit.push_back(0x01);  // FLC index 1
    unit.insert(unit.end(), std::begin(kPng), std::end(kPng));

    std::vector<uint8_t> body;
    body.push_back(0x00);  // TMD = 0b00
    body.push_back(static_cast<uint8_t>((unit.size() + 5) >> 16));
    body.push_back(static_cast<uint8_t>(((unit.size() + 5) >> 8) & 0xFF));
    body.push_back(static_cast<uint8_t>((unit.size() + 5) & 0xFF));

    body.push_back(0x1F);
    body.push_back(0x35);
    body.push_back(static_cast<uint8_t>((unit.size() >> 16) & 0xFF));
    body.push_back(static_cast<uint8_t>((unit.size() >> 8) & 0xFF));
    body.push_back(static_cast<uint8_t>(unit.size() & 0xFF));
    body.insert(body.end(), unit.begin(), unit.end());

    std::vector<uint8_t> pes;
    pes.push_back(0x80);
    pes.push_back(0xFF);
    pes.push_back(0xF0);
    pes.push_back(0x04);  // data_group_id: statement data, group 0
    pes.push_back(0x00);
    pes.push_back(0x00);
    pes.push_back(static_cast<uint8_t>((body.size() >> 8) & 0xFF));
    pes.push_back(static_cast<uint8_t>(body.size() & 0xFF));
    pes.insert(pes.end(), body.begin(), body.end());
    return pes;
}

bool WritePam(const char* path, int width, int height, const uint8_t* rgba) {
    FILE* fp = std::fopen(path, "wb");
    if (!fp) {
        return false;
    }
    bool ok = std::fprintf(fp,
                           "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n",
                           width, height) > 0;
    if (ok) {
        ok = std::fwrite(rgba, 1, static_cast<size_t>(width) * height * 4, fp) ==
             static_cast<size_t>(width) * height * 4;
    }
    if (std::fclose(fp) != 0) {
        ok = false;
    }
    return ok;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "Usage: %s <output.pam>\n", argv[0]);
        return 2;
    }
    const char* output_path = argv[1];

    aribcaption::Context context;
    aribcaption::Decoder decoder(context);
    if (!decoder.Initialize()) {
        std::fprintf(stderr, "Decoder::Initialize() failed\n");
        return 3;
    }

    std::vector<uint8_t> pes = BuildPes();
    aribcaption::DecodeResult decoded;
    if (decoder.Decode(pes.data(), pes.size(), 1000, decoded) != aribcaption::DecodeStatus::kGotCaption ||
            !decoded.caption) {
        std::fprintf(stderr, "Decoder::Decode() did not return a caption\n");
        return 4;
    }
    if (decoded.caption->bitmaps.size() != 1 || decoded.caption->paint_order.size() != 1 ||
            decoded.caption->paint_order[0].kind != aribcaption::CaptionPaintKind::kBitmap) {
        std::fprintf(stderr, "Decoded caption does not carry the expected bitmap\n");
        return 5;
    }

    aribcaption::Renderer renderer(context);
    if (!renderer.Initialize() || !renderer.SetFrameSize(960, 540) || !renderer.SetMargins(0, 0, 0, 0)) {
        std::fprintf(stderr, "Renderer initialization failed\n");
        return 6;
    }
    if (!renderer.AppendCaption(std::move(*decoded.caption))) {
        std::fprintf(stderr, "Renderer::AppendCaption() failed\n");
        return 7;
    }

    aribcaption::RenderResult rendered;
    if (renderer.Render(1000, rendered) != aribcaption::RenderStatus::kGotImage) {
        std::fprintf(stderr, "Renderer::Render() did not produce an image\n");
        return 8;
    }

    const int width = 960;
    const int height = 540;
    std::vector<uint8_t> frame(static_cast<size_t>(width) * height * 4, 0);

    // Composite the straight-alpha images over a transparent frame
    for (const aribcaption::Image& image : rendered.images) {
        for (int y = 0; y < image.height; y++) {
            int fy = image.dst_y + y;
            if (fy < 0 || fy >= height) {
                continue;
            }
            const uint8_t* src = image.bitmap.data() + static_cast<size_t>(y) * image.stride;
            for (int x = 0; x < image.width; x++) {
                int fx = image.dst_x + x;
                if (fx < 0 || fx >= width) {
                    continue;
                }
                const uint8_t* s = src + x * 4;
                uint8_t* d = frame.data() + (static_cast<size_t>(fy) * width + fx) * 4;
                if (s[3] == 255) {
                    d[0] = s[0];
                    d[1] = s[1];
                    d[2] = s[2];
                    d[3] = 255;
                } else if (s[3] != 0) {
                    // src over dst, straight alpha
                    int sa = s[3];
                    int da = d[3];
                    int out_a = sa + da * (255 - sa) / 255;
                    for (int c = 0; c < 3; c++) {
                        int value = (s[c] * sa + d[c] * da * (255 - sa) / 255) / (out_a ? out_a : 1);
                        d[c] = static_cast<uint8_t>(value);
                    }
                    d[3] = static_cast<uint8_t>(out_a);
                }
            }
        }
    }

    if (!WritePam(output_path, width, height, frame.data())) {
        std::fprintf(stderr, "Failed to write %s\n", output_path);
        return 9;
    }

    std::printf("BITMAP_PREVIEW_OK %s\n", output_path);
    return 0;
}
