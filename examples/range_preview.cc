/******************************************************************************
* Copyright (C) 2018, Divideon.
*
* This library is free software; you can redistribute it and/or
* modify it under the terms of the GNU Lesser General Public
* License as published by the Free Software Foundation; either
* version 2.1 of the License, or (at your option) any later version.
*
* This library is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
* Lesser General Public License for more details.
*
* You should have received a copy of the GNU Lesser General Public
* License along with this library; if not, write to the Free Software
* Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*
* This library is also available under a commercial license.
* Please visit https://xvc.io/license/ for more information.
******************************************************************************/

// Offline range preview example.
//
// Generates and encodes a real 25-frame 64x48 8-bit 4:2:0 xvc 2.0 clip with
// sub_gop_length=4 (open GOP, key distance 8), writes the length-prefixed
// compressed stream, asks the range decoder for the display interval
// [9, 12) (three pictures), writes the compact I420 pixels to a .yuv file
// and verifies them pixel by pixel against a full synchronous decode.
//
// Usage: range_preview <output-directory>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "xvc_dec_lib/range_decoder.h"
#include "xvc_dec_lib/xvcdec.h"
#include "xvc_enc_lib/xvcenc.h"

namespace {

const int kWidth = 64;
const int kHeight = 48;
const int kFrames = 25;
const uint64_t kFirst = 9;
const uint64_t kLast = 12;
const size_t kFrameBytes =
  static_cast<size_t>(kWidth) * kHeight * 3 / 2;  // 4608 for 8-bit 4:2:0
const size_t kExpectedYuvBytes = 3 * kFrameBytes;  // 13824

// Deterministic non-constant moving pattern (same family as the task
// clip generator), one compact I420 frame per call.
static void MakeFrame(int frame, std::vector<uint8_t> *out) {
  out->assign(kFrameBytes, 0);
  uint8_t *planes[3] = {
    &(*out)[0],
    &(*out)[static_cast<size_t>(kWidth) * kHeight],
    &(*out)[static_cast<size_t>(kWidth) * kHeight +
            static_cast<size_t>(kWidth / 2) * (kHeight / 2)],
  };
  const int widths[3] = {kWidth, kWidth / 2, kWidth / 2};
  const int heights[3] = {kHeight, kHeight / 2, kHeight / 2};
  for (int p = 0; p < 3; ++p) {
    for (int y = 0; y < heights[p]; ++y) {
      for (int x = 0; x < widths[p]; ++x) {
        int v = (x * 7 + y * 11 + frame * 13 + p * 67 +
                 ((x + frame * 3) % widths[p] < 12 ? 61 : 0)) & 255;
        planes[p][static_cast<size_t>(y) * widths[p] + x] =
          static_cast<uint8_t>(v);
      }
    }
  }
}

static bool WriteFile(const std::string &path, const std::vector<uint8_t> &data) {
  std::ofstream f(path.c_str(), std::ios::binary | std::ios::trunc);
  if (!f) return false;
  f.write(reinterpret_cast<const char *>(data.data()),
          static_cast<std::streamsize>(data.size()));
  return static_cast<bool>(f);
}

// Encode the generated clip through the real encoder C API and return the
// raw NAL units (without the application 4-byte length prefix).
static bool EncodeClip(std::vector<xvc::RangeNal> *nals) {
  const xvc_encoder_api *ea = xvc_encoder_api_get();
  if (!ea) return false;
  xvc_encoder_parameters *p = ea->parameters_create();
  if (!p) return false;
  ea->parameters_set_default(p);
  p->width = kWidth;
  p->height = kHeight;
  p->chroma_format = XVC_ENC_CHROMA_FORMAT_420;
  p->color_matrix = XVC_ENC_COLOR_MATRIX_UNDEFINED;
  p->input_bitdepth = 8;
  p->internal_bitdepth = 8;
  p->framerate = 60.0;
  p->sub_gop_length = 4;
  p->max_keypic_distance = 8;
  p->closed_gop = 0;  // open GOP
  p->qp = 32;
  p->speed_mode = 2;  // fast
  p->threads = 0;
  p->simd_mask = static_cast<uint32_t>(-1);
  p->num_ref_pics = -1;
  if (ea->parameters_check(p) != XVC_ENC_OK) {
    ea->parameters_destroy(p);
    return false;
  }
  xvc_encoder *enc = ea->encoder_create(p);
  if (!enc) {
    ea->parameters_destroy(p);
    return false;
  }

  auto collect = [&](const xvc_enc_nal_unit *units, int count) {
    for (int i = 0; i < count; ++i) {
      xvc::RangeNal nal;
      nal.bytes.assign(units[i].bytes, units[i].bytes + units[i].size);
      nal.user_data = static_cast<int64_t>(nals->size());
      nals->push_back(std::move(nal));
    }
  };

  std::vector<uint8_t> frame;
  for (int f = 0; f < kFrames; ++f) {
    MakeFrame(f, &frame);
    xvc_enc_nal_unit *units = nullptr;
    int count = 0;
    if (ea->encoder_encode(enc, frame.data(), &units, &count, nullptr) !=
        XVC_ENC_OK) {
      ea->encoder_destroy(enc);
      ea->parameters_destroy(p);
      return false;
    }
    collect(units, count);
  }
  for (;;) {
    xvc_enc_nal_unit *units = nullptr;
    int count = 0;
    xvc_enc_return_code rc =
      ea->encoder_flush(enc, &units, &count, nullptr);
    collect(units, count);
    if (rc != XVC_ENC_OK) break;
  }
  ea->encoder_destroy(enc);
  ea->parameters_destroy(p);
  return !nals->empty();
}

// Frame the raw NALs with the CLI's per-NAL 4-byte little-endian length
// prefix and write the compressed stream.
static bool WriteFramedBitstream(const std::string &path,
                                  const std::vector<xvc::RangeNal> &nals) {
  std::vector<uint8_t> stream;
  for (const xvc::RangeNal &nal : nals) {
    uint32_t size = static_cast<uint32_t>(nal.bytes.size());
    stream.push_back(static_cast<uint8_t>(size & 0xFF));
    stream.push_back(static_cast<uint8_t>((size >> 8) & 0xFF));
    stream.push_back(static_cast<uint8_t>((size >> 16) & 0xFF));
    stream.push_back(static_cast<uint8_t>((size >> 24) & 0xFF));
    stream.insert(stream.end(), nal.bytes.begin(), nal.bytes.end());
  }
  return WriteFile(path, stream);
}

// Full synchronous decode of every NAL through the public C decoder API,
// returning compact display-order I420 frames.
static bool FullDecode(const std::vector<xvc::RangeNal> &nals,
                       std::vector<std::vector<uint8_t> > *frames) {
  const xvc_decoder_api *da = xvc_decoder_api_get();
  if (!da) return false;
  xvc_decoder_parameters *dp = da->parameters_create();
  if (!dp) return false;
  da->parameters_set_default(dp);
  dp->threads = 0;
  xvc_decoder *dec = da->decoder_create(dp);
  if (!dec) {
    da->parameters_destroy(dp);
    return false;
  }
  xvc_decoded_picture pic;
  for (size_t i = 0; i < nals.size(); ++i) {
    const std::vector<uint8_t> &b = nals[i].bytes;
    if (da->decoder_decode_nal(dec, b.data(), b.size(),
                                static_cast<int64_t>(i)) != XVC_DEC_OK) {
      da->decoder_destroy(dec);
      da->parameters_destroy(dp);
      return false;
    }
    if (da->decoder_get_picture(dec, &pic) == XVC_DEC_OK) {
      frames->emplace_back(pic.bytes, pic.bytes + pic.size);
    }
  }
  if (da->decoder_flush(dec) != XVC_DEC_OK) {
    da->decoder_destroy(dec);
    da->parameters_destroy(dp);
    return false;
  }
  while (da->decoder_get_picture(dec, &pic) == XVC_DEC_OK) {
    frames->emplace_back(pic.bytes, pic.bytes + pic.size);
  }
  int corrupted = 0;
  bool conforming =
    da->decoder_check_conformance(dec, &corrupted) == XVC_DEC_OK &&
    corrupted == 0;
  da->decoder_destroy(dec);
  da->parameters_destroy(dp);
  return conforming && frames->size() == static_cast<size_t>(kFrames);
}

}  // namespace

int main(int argc, char **argv) {
  std::string dir = argc > 1 ? argv[1] : ".";
  std::string xvc_path = dir + "/range-preview.xvc";
  std::string yuv_path = dir + "/range-preview.yuv";

  std::vector<xvc::RangeNal> nals;
  if (!EncodeClip(&nals)) {
    std::cerr << "RANGE_PREVIEW FAIL: encoding failed\n";
    return 1;
  }
  std::cout << "[INFO] encoded " << kFrames << " frames in " << nals.size()
            << " NAL units\n";

  if (!WriteFramedBitstream(xvc_path, nals)) {
    std::cerr << "RANGE_PREVIEW FAIL: cannot write " << xvc_path << "\n";
    return 1;
  }

  xvc::RangeResult range;
  if (!xvc::DecodeRange(nals, kFirst, kLast, 0, &range)) {
    std::cerr << "RANGE_PREVIEW FAIL: DecodeRange rejected [" << kFirst << ","
              << kLast << ")\n";
    return 1;
  }
  if (range.pictures.size() != 3) {
    std::cerr << "RANGE_PREVIEW FAIL: expected 3 pictures, got "
              << range.pictures.size() << "\n";
    return 1;
  }

  std::vector<uint8_t> yuv;
  yuv.reserve(kExpectedYuvBytes);
  for (size_t i = 0; i < range.pictures.size(); ++i) {
    const xvc::RangePicture &p = range.pictures[i];
    if (p.display_index != kFirst + i || p.width != kWidth ||
        p.height != kHeight || p.bitdepth != 8 ||
        p.samples.size() != kFrameBytes) {
      std::cerr << "RANGE_PREVIEW FAIL: picture " << i
                << " has unexpected geometry/order\n";
      return 1;
    }
    yuv.insert(yuv.end(), p.samples.begin(), p.samples.end());
  }
  if (yuv.size() != kExpectedYuvBytes) {
    std::cerr << "RANGE_PREVIEW FAIL: yuv size " << yuv.size()
              << " != " << kExpectedYuvBytes << "\n";
    return 1;
  }
  if (!WriteFile(yuv_path, yuv)) {
    std::cerr << "RANGE_PREVIEW FAIL: cannot write " << yuv_path << "\n";
    return 1;
  }

  // Pixel-by-pixel comparison against the full synchronous reconstruction.
  std::vector<std::vector<uint8_t> > full;
  if (!FullDecode(nals, &full)) {
    std::cerr << "RANGE_PREVIEW FAIL: full reference decode failed\n";
    return 1;
  }
  for (size_t i = 0; i < range.pictures.size(); ++i) {
    size_t rank = static_cast<size_t>(kFirst) + i;
    if (rank >= full.size() || full[rank].size() != kFrameBytes ||
        std::memcmp(range.pictures[i].samples.data(), full[rank].data(),
                    kFrameBytes) != 0) {
      std::cerr << "RANGE_PREVIEW FAIL: pixel mismatch at display rank "
                << rank << "\n";
      return 1;
    }
  }

  std::cout << "[INFO] plan images=" << range.plan.size()
            << " reconstructed=" << range.reconstructed_pictures
            << " peak_slots=" << range.peak_reconstruction_slots
            << " wrote " << xvc_path << " and " << yuv_path
            << " (" << yuv.size() << " bytes)\n";
  std::cout << "RANGE_PREVIEW frames=3 PASS\n";
  return 0;
}
