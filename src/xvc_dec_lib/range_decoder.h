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

#ifndef XVC_DEC_LIB_RANGE_DECODER_H_
#define XVC_DEC_LIB_RANGE_DECODER_H_

#include <cstddef>
#include <cstdint>
#include <vector>

namespace xvc {

// One application layer NAL unit with the 4 byte length prefix removed.
// The bytes can be handed directly to the original decoder_decode_nal entry.
struct RangeNal {
  std::vector<uint8_t> bytes;
  int64_t user_data = 0;
};

// Identity of one entry in an original L0/L1 reference list slot.
// nal_index refers to the RangeNal array index of the referenced picture.
struct RangeReference {
  int list;       // 0 = L0, 1 = L1
  int slot;       // Slot index within the list, starting at 0
  size_t nal_index;
};

// One picture of the complete input stream, listed in actual decode order
// (the order in which PictureDecoder::Decode would be scheduled). Segment
// header NAL units are not listed.
struct RangeEntry {
  size_t nal_index;
  uint64_t display_index;  // Position in full-stream display order, from 0
  uint32_t soc;            // Segment identifier used by the picture
  int32_t poc;
  bool selected;           // Inside the requested half-open display range
  bool required;           // Member of the transitive dependency closure
  std::vector<RangeReference> references;  // Original L0/L1 slot identities
};

// One selected output picture with compact Y/U/V samples.
// For 8 bit streams every sample is one byte; for 10 bit streams every
// sample is a little endian uint16 with the low 10 bits valid. Planes are
// concatenated as Y then U then V with compact rows at the valid image size
// (4:2:0 chroma dimensions are derived from the upstream legal size).
struct RangePicture {
  uint64_t display_index;
  uint32_t soc;
  int32_t poc;
  int64_t user_data;
  int width;
  int height;
  int bitdepth;
  std::vector<uint8_t> samples;
};

struct RangeResult {
  std::vector<RangeEntry> plan;
  std::vector<RangePicture> pictures;
  size_t reconstructed_pictures;  // Actual PictureDecoder::Decode call count
  size_t peak_reconstruction_slots;  // Peak live production reconstruction slots
};

// Decode the display-order half-open range [first, last) of a complete,
// legal single xvc 2.0 video stream. Only the selected pictures and their
// transitive reference closure are entropy decoded and reconstructed; the
// plan is built from segment/picture headers alone and records the exact
// original reference list slot identities of the full synchronous decode.
//
// threads must be 0 (synchronous) or 2 (two worker threads). The plan and
// output are identical for both values. Each call is an independent stream
// lifecycle. Returns false (and leaves *result untouched) for a null result
// pointer, an unsupported thread value or an illegal range.
bool DecodeRange(const std::vector<RangeNal>& input,
                 uint64_t first, uint64_t last, int threads,
                 RangeResult* result);

}  // namespace xvc

#endif  // XVC_DEC_LIB_RANGE_DECODER_H_
