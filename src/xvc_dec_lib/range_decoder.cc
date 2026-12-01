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

#include "xvc_dec_lib/range_decoder.h"

#include <algorithm>
#include <deque>
#include <limits>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

#include "xvc_common_lib/reference_list_sorter.h"
#include "xvc_common_lib/reference_picture_lists.h"
#include "xvc_common_lib/restrictions.h"
#include "xvc_common_lib/segment_header.h"
#include "xvc_common_lib/simd_functions.h"
#include "xvc_dec_lib/decoder.h"
#include "xvc_dec_lib/picture_decoder.h"
#include "xvc_dec_lib/range_test_hook.h"
#include "xvc_dec_lib/segment_header_reader.h"
#include "xvc_dec_lib/thread_decoder.h"

namespace xvc {

namespace {

thread_local RangeExecHook *g_range_exec_hook = nullptr;

}  // namespace

void SetRangeExecHook(RangeExecHook *hook) {
  g_range_exec_hook = hook;
}

// Friend bridge so the header-only planner and the range execution engine can
// advance the thread-local restriction state exactly like Decoder does.
void SetRangeDecoderRestrictions(const Restrictions &restrictions) {
  Restrictions::GetRW() = restrictions;
}

namespace {

// Header-only description of one picture NAL, in actual decode order.
struct PlanImage {
  size_t nal_index = 0;
  int64_t user_data = 0;
  PictureDecoder::PicNalHeader header;
  size_t header_offset = 0;  // Byte offset where CU syntax starts
  std::shared_ptr<SegmentHeader> segment;
  std::shared_ptr<SegmentHeader> prev_segment;
  std::vector<RangeReference> references;
  uint64_t display_index = 0;
  bool selected = false;
  bool required = false;
};

// Lightweight DPB slot used while building the plan. It carries exactly the
// header metadata that ReferenceListSorter reads (poc/soc/tid and identity)
// and no reconstructed pixels, so skipped images never allocate a YuvPicture
// or start CU decoding.
struct PlanSlot {
  size_t image_idx = 0;
  std::shared_ptr<PictureData> pic_data;
  mutable int ref_count = 0;
  OutputStatus output_status = OutputStatus::kHasBeenOutput;

  std::shared_ptr<const PictureData> GetPicData() const { return pic_data; }
  std::shared_ptr<const YuvPicture> GetRecPic() const {
    return std::shared_ptr<const YuvPicture>();
  }
  std::shared_ptr<const YuvPicture> GetOrigPic() const {
    return std::shared_ptr<const YuvPicture>();
  }
  std::shared_ptr<YuvPicture>
  GetAlternativeRecPic(const PictureFormat &, int, int) const {
    return std::shared_ptr<YuvPicture>();
  }
  bool IsReferenced() const { return ref_count > 0; }
  void AddReferenceCount(int value) const { ref_count += value; }
  void RemoveReferenceCount(int value) const { ref_count -= value; }
  OutputStatus GetOutputStatus() const { return output_status; }
  void SetOutputStatus(OutputStatus status) { output_status = status; }
};

// Replays the existing synchronous decoder's header/scheduling state machine
// (Decoder::DecodeNal / DecodeSegmentHeaderNal / DecodePictureNal /
// DecodeOneBufferedNal and the GetDecodedPicture output selection) using only
// segment and picture headers, and runs the real ReferenceListSorter against
// a metadata-only DPB that evolves exactly like the full synchronous decode.
class RangePlanner {
public:
  explicit RangePlanner(const std::vector<RangeNal> &input) : input_(input) {}

  bool Run(std::vector<PlanImage> *images,
           std::vector<size_t> *display_sequence) {
    images_ = images;
    display_sequence_ = display_sequence;
    for (size_t i = 0; i < input_.size(); ++i) {
      FeedNal(i);
      PlanGetPicture();  // The CLI driver polls one picture after each NAL.
    }
    FlushBuffered();
    if (!plan_ok_) {
      return false;
    }
    for (size_t rank = 0; rank < display_order_.size(); ++rank) {
      (*images_)[display_order_[rank]].display_index =
        static_cast<uint64_t>(rank);
    }
    *display_sequence_ = display_order_;
    return images_->size() == display_order_.size();
  }

private:
  void FeedNal(size_t nal_index) {
    const std::vector<uint8_t> &bytes = input_[nal_index].bytes;
    if (bytes.empty()) {
      return;
    }
    BitReader reader(bytes.data(), bytes.size());
    NalUnitType nal_unit_type;
    if (!Decoder::ParseNalUnitHeader(&reader, &nal_unit_type,
                                     accept_xvc_bit_zero_)) {
      return;
    }
    if (nal_unit_type == NalUnitType::kSegmentHeader) {
      DecodeSegmentHeader(&reader);
      return;
    }
    if (nal_unit_type >= NalUnitType::kIntraPicture &&
        nal_unit_type <= NalUnitType::kReservedPictureType10) {
      DecodePictureNal(nal_index, &reader);
    }
  }

  void DecodeSegmentHeader(BitReader *bit_reader) {
    // Old buffered NALs that are not tail pictures are discarded before the
    // new segment, mirroring Decoder::DecodeSegmentHeaderNal.
    if (nal_queue_.size() > static_cast<size_t>(num_tail_pics_)) {
      while (!nal_queue_.empty() &&
             num_pics_in_buffer_ < pic_buffering_num_) {
        size_t front = nal_queue_.front();
        nal_queue_.pop_front();
        DecodeOneBufferedNal(front);
      }
      num_pics_in_buffer_ -= static_cast<PicNum>(nal_queue_.size());
      nal_queue_.clear();
      num_tail_pics_ = 0;
    }
    prev_segment_ = curr_segment_;
    curr_segment_ = std::make_shared<SegmentHeader>();
    ++soc_;
    Decoder::State state = SegmentHeaderReader::Read(
      curr_segment_.get(), bit_reader, soc_, &accept_xvc_bit_zero_);
    if (doc_ == 0 && curr_segment_->leading_pictures > 0) {
      ++doc_;
    }
    if (state != Decoder::State::kSegmentHeaderDecoded) {
      plan_ok_ = false;
      return;
    }
    sub_gop_length_ = curr_segment_->max_sub_gop_length;
    if (sub_gop_length_ + 1 > sliding_window_length_) {
      sliding_window_length_ = additional_decoder_buffers_ +
        sub_gop_length_ + 1;
    }
    pic_buffering_num_ =
      sliding_window_length_ + curr_segment_->num_ref_pics;
    max_tid_ = SegmentHeader::GetFramerateMaxTid(
      decoder_ticks_, curr_segment_->bitstream_ticks, sub_gop_length_);
  }

  void DecodePictureNal(size_t nal_index, BitReader *bit_reader) {
    int buffer_flag = bit_reader->ReadBit();
    int tid = bit_reader->ReadBits(3);
    int new_desired_max_tid = SegmentHeader::GetFramerateMaxTid(
      decoder_ticks_, curr_segment_->bitstream_ticks,
      curr_segment_->max_sub_gop_length);
    if (new_desired_max_tid < max_tid_ || tid == 0) {
      max_tid_ = new_desired_max_tid;
    }
    if (tid > max_tid_) {
      return;  // Temporal layer filtered by the configured frame rate.
    }

    enforce_sliding_window_ = true;
    ++num_pics_in_buffer_;

    if (buffer_flag == 0 && num_tail_pics_ > 0) {
      nal_queue_.push_front(nal_index);
    } else {
      nal_queue_.push_back(nal_index);
    }
    if (buffer_flag) {
      ++num_tail_pics_;
      return;
    }
    while (!nal_queue_.empty() &&
           num_pics_in_buffer_ -
             static_cast<PicNum>(nal_queue_.size()) + 1 <
             pic_buffering_num_) {
      size_t front = nal_queue_.front();
      nal_queue_.pop_front();
      DecodeOneBufferedNal(front);
    }
  }

  std::shared_ptr<PlanSlot> GetFreePlanSlot(const SegmentHeader &segment) {
    if (slots_.size() < static_cast<size_t>(pic_buffering_num_)) {
      auto slot = std::make_shared<PlanSlot>();
      slot->pic_data = std::make_shared<PictureData>(
        segment.chroma_format, segment.GetInternalWidth(),
        segment.GetInternalHeight(), segment.internal_bitdepth);
      slots_.push_back(slot);
      return slot;
    }
    PicNum best_poc = std::numeric_limits<PicNum>::max();
    auto best_it = slots_.end();
    for (auto it = slots_.begin(); it != slots_.end(); ++it) {
      if ((*it)->IsReferenced() ||
          (*it)->GetOutputStatus() != OutputStatus::kHasBeenOutput) {
        continue;
      }
      PicNum poc = (*it)->pic_data->GetPoc();
      if (poc < best_poc) {
        best_poc = poc;
        best_it = it;
      }
    }
    if (best_it == slots_.end()) {
      return std::shared_ptr<PlanSlot>();
    }
    return *best_it;
  }

  void DecodeOneBufferedNal(size_t nal_index) {
    const RangeNal &nal = input_[nal_index];
    BitReader pic_reader(nal.bytes.data(), nal.bytes.size());
    int header = pic_reader.ReadByte();
    int xvc_bit_one = (header >> 7) & 1;
    if (xvc_bit_one == 0 && !accept_xvc_bit_zero_) {
      pic_reader.ReadBits(16);
    }
    int buffer_flag = pic_reader.ReadBits(1);
    pic_reader.Rewind(9);

    std::shared_ptr<SegmentHeader> segment_header = curr_segment_;
    std::shared_ptr<SegmentHeader> prev_segment_header = prev_segment_;
    if (buffer_flag) {
      // Tail pictures of an incomplete sub-GOP belong to the previous segment.
      segment_header = prev_segment_;
      --num_tail_pics_;
    }

    PictureDecoder::PicNalHeader pic_header =
      PictureDecoder::DecodeHeader(
        *segment_header, &pic_reader, &sub_gop_end_poc_,
        &sub_gop_start_poc_, &sub_gop_length_,
        prev_segment_header->max_sub_gop_length, doc_, soc_,
        num_tail_pics_);
    doc_ = pic_header.doc + 1;

    if (loaded_restrictions_soc_ != segment_header->soc) {
      SetRangeDecoderRestrictions(segment_header->restrictions);
      loaded_restrictions_soc_ = segment_header->soc;
    }
    size_t header_offset = pic_reader.GetPosition();

    PlanImage image;
    image.nal_index = nal_index;
    image.user_data = nal.user_data;
    image.header = pic_header;
    image.header_offset = header_offset;
    image.segment = segment_header;
    image.prev_segment = prev_segment_header;

    const bool is_intra_nal =
      pic_header.nal_unit_type == NalUnitType::kIntraPicture ||
      pic_header.nal_unit_type == NalUnitType::kIntraAccessPicture;
    ReferenceListSorter<PlanSlot> ref_list_sorter(
      *segment_header, prev_segment_header->open_gop);
    ReferencePictureLists ref_pic_list;
    std::vector<std::shared_ptr<const PlanSlot>> dependencies =
      ref_list_sorter.Prepare(pic_header.poc, pic_header.tid, is_intra_nal,
                              slots_, &ref_pic_list,
                              segment_header->leading_pictures);

    // Record the original L0/L1 slot identities before any DPB change.
    for (int list = 0; list < static_cast<int>(RefPicList::kTotalNumber);
         ++list) {
      RefPicList ref_list = static_cast<RefPicList>(list);
      int num_refs = ref_pic_list.GetNumRefPics(ref_list);
      for (int slot = 0; slot < num_refs; ++slot) {
        RangeReference reference;
        reference.list = list;
        reference.slot = slot;
        const std::shared_ptr<const PictureData> &ref_data =
          ref_pic_list.GetRefPicData(ref_list, slot);
        size_t ref_image_idx = 0;
        bool found = false;
        for (const auto &slot_entry : slots_) {
          if (slot_entry->pic_data.get() == ref_data.get()) {
            ref_image_idx = slot_entry->image_idx;
            found = true;
            break;
          }
        }
        if (!found || ref_image_idx >= images_->size()) {
          plan_ok_ = false;
          return;
        }
        reference.nal_index = (*images_)[ref_image_idx].nal_index;
        image.references.push_back(reference);
      }
    }

    for (const auto &dep : dependencies) {
      dep->AddReferenceCount(1);
    }

    std::shared_ptr<PlanSlot> slot = GetFreePlanSlot(*segment_header);
    if (!slot) {
      plan_ok_ = false;
      return;
    }
    size_t image_idx = images_->size();
    slot->image_idx = image_idx;
    slot->pic_data->SetNalType(pic_header.nal_unit_type);
    slot->pic_data->SetSoc(pic_header.soc);
    slot->pic_data->SetPoc(pic_header.poc);
    slot->pic_data->SetDoc(pic_header.doc);
    slot->pic_data->SetTid(pic_header.tid);
    slot->ref_count = 0;
    slot->SetOutputStatus(OutputStatus::kProcessing);

    if (pic_header.tid == 0) {
      // Mirror the extra lowest-layer hold in Decoder::DecodeOneBufferedNal.
      slot->AddReferenceCount(1);
      zero_tid_pics_.push_back(slot);
      while (static_cast<int>(zero_tid_pics_.size()) >
             segment_header->num_ref_pics + 1) {
        zero_tid_pics_.front()->RemoveReferenceCount(1);
        zero_tid_pics_.pop_front();
      }
    }

    // The metadata-only event completes immediately: release dependency
    // holds exactly like the synchronous OnPictureDecoded callback.
    slot->SetOutputStatus(OutputStatus::kHasNotBeenOutput);
    for (const auto &dep : dependencies) {
      dep->RemoveReferenceCount(1);
    }

    images_->push_back(std::move(image));
  }

  // Mirror Decoder::GetDecodedPicture output selection for the driving poll.
  bool PlanGetPicture() {
    if (enforce_sliding_window_ &&
        num_pics_in_buffer_ < sliding_window_length_) {
      return false;
    }
    std::shared_ptr<PlanSlot> best;
    PicNum lowest_poc = std::numeric_limits<PicNum>::max();
    for (const auto &slot : slots_) {
      if (slot->GetOutputStatus() != OutputStatus::kHasBeenOutput &&
          slot->pic_data->GetPoc() < lowest_poc) {
        lowest_poc = slot->pic_data->GetPoc();
        best = slot;
      }
    }
    if (!best) {
      return false;
    }
    best->SetOutputStatus(OutputStatus::kHasBeenOutput);
    display_order_.push_back(best->image_idx);
    --num_pics_in_buffer_;
    return true;
  }

  void FlushBuffered() {
    enforce_sliding_window_ = false;
    ++soc_;
    prev_segment_ = curr_segment_;
    if (!nal_queue_.empty()) {
      if (curr_segment_->open_gop && curr_segment_->num_ref_pics > 0) {
        // Same end-of-stream rule as Decoder::FlushBufferedNalUnits.
        num_pics_in_buffer_ -= static_cast<PicNum>(nal_queue_.size());
        nal_queue_.clear();
      } else {
        if (curr_segment_->num_ref_pics == 0) {
          --soc_;
        } else if (sub_gop_length_ > 1) {
          ++doc_;
          sub_gop_start_poc_ = sub_gop_end_poc_;
          sub_gop_end_poc_ += sub_gop_length_;
        }
        while (!nal_queue_.empty()) {
          size_t front = nal_queue_.front();
          nal_queue_.pop_front();
          DecodeOneBufferedNal(front);
        }
      }
    }
    while (PlanGetPicture()) {
    }
  }

  const std::vector<RangeNal> &input_;
  std::vector<PlanImage> *images_ = nullptr;
  std::vector<size_t> *display_sequence_ = nullptr;
  std::vector<size_t> display_order_;
  std::deque<size_t> nal_queue_;
  std::vector<std::shared_ptr<PlanSlot>> slots_;
  std::deque<std::shared_ptr<PlanSlot>> zero_tid_pics_;

  PicNum sub_gop_end_poc_ = 0;
  PicNum sub_gop_start_poc_ = 0;
  PicNum sub_gop_length_ = 0;
  PicNum doc_ = 0;
  SegmentNum soc_ = static_cast<SegmentNum>(-1);
  std::shared_ptr<SegmentHeader> curr_segment_ =
    std::make_shared<SegmentHeader>();
  std::shared_ptr<SegmentHeader> prev_segment_ =
    std::make_shared<SegmentHeader>();
  PicNum num_pics_in_buffer_ = 0;
  PicNum sliding_window_length_ = 0;
  PicNum pic_buffering_num_ = 0;
  PicNum additional_decoder_buffers_ = 0;
  int max_tid_ = 0;
  int decoder_ticks_ = 0;  // Internal Decoder default: no temporal filtering
  int num_tail_pics_ = 0;
  bool enforce_sliding_window_ = true;
  bool accept_xvc_bit_zero_ = true;
  SegmentNum loaded_restrictions_soc_ = static_cast<SegmentNum>(-1);
  bool plan_ok_ = true;
};

struct RangeEngineResult {
  std::vector<RangePicture> pictures;
  size_t reconstructed_pictures = 0;
  size_t peak_reconstruction_slots = 0;
  bool ok = false;
};

// Executes exactly the closure set in plan (decode) order, reusing the real
// PictureDecoder reconstruction/post-processing and ThreadDecoder. The
// reference lists are bound to the exact plan slot identities; the sorter is
// never re-run against a reduced DPB.
class RangeEngine {
public:
  RangeEngine(const std::vector<RangeNal> &input,
              const std::vector<PlanImage> &plan,
              const std::vector<char> &required,
              const std::vector<size_t> &display_sequence,
              int threads, RangeExecHook *hook)
    : input_(input), plan_(plan), required_(required),
      display_sequence_(display_sequence), threads_(threads), hook_(hook),
      simd_(SimdCpu::GetRuntimeCapabilities()) {
    const SegmentHeader &first_segment = *plan_[0].segment;
    output_format_ = PictureFormat(
      first_segment.GetOutputWidth(), first_segment.GetOutputHeight(),
      first_segment.internal_bitdepth, first_segment.chroma_format,
      first_segment.color_matrix, true);
    capacity_ = ComputeSlotCapacity(plan, threads);
    if (threads_ == 2) {
      thread_decoder_.reset(new ThreadDecoder(2));
    }
    delivered_.resize(plan.size());
    delivered_flag_.assign(plan.size(), 0);
    for (size_t i = 0; i < plan.size(); ++i) {
      nal_to_plan_[plan[i].nal_index] = i;
    }
    last_consumer_.assign(plan.size(), 0);
    for (size_t i = 0; i < plan.size(); ++i) {
      if (!required_[i]) {
        continue;
      }
      for (const RangeReference &reference : plan_[i].references) {
        size_t ref_idx = nal_to_plan_[reference.nal_index];
        if (i > last_consumer_[ref_idx]) {
          last_consumer_[ref_idx] = i;
        }
      }
    }
  }

  RangeEngineResult Run() {
    RangeEngineResult result;
    size_t expected_decodes = 0;
    for (char required : required_) {
      expected_decodes += required ? 1 : 0;
    }
    for (size_t i = 0; i < plan_.size(); ++i) {
      if (!required_[i]) {
        continue;
      }
      Schedule(i);
      if (!ok_) {
        return result;
      }
    }
    if (thread_decoder_) {
      thread_decoder_->WaitAll(
        [this](std::shared_ptr<PictureDecoder> pic_dec, bool success,
               const PicDecList &dependencies) {
          OnPictureCompleted(pic_dec, success, dependencies);
        });
    }
    if (decode_calls_.load() != expected_decodes) {
      return result;
    }
    for (size_t rank = 0; rank < display_sequence_.size(); ++rank) {
      size_t image_idx = display_sequence_[rank];
      if (plan_[image_idx].selected && delivered_flag_[image_idx]) {
        result.pictures.push_back(std::move(delivered_[image_idx]));
      }
    }
    result.reconstructed_pictures = decode_calls_.load();
    result.peak_reconstruction_slots = peak_slots_;
    result.ok = ok_;
    return result;
  }

private:
  using PicDecList = std::vector<std::shared_ptr<const PictureDecoder>>;

  static size_t ComputeSlotCapacity(const std::vector<PlanImage> &plan,
                                    int threads) {
    PicNum sliding_window = 0;
    int num_ref_pics = 0;
    for (const PlanImage &image : plan) {
      const SegmentHeader &segment = *image.segment;
      PicNum needed = segment.max_sub_gop_length + 1 +
        (threads == 2 ? 1 : 0);
      if (needed > sliding_window) {
        sliding_window = needed;
      }
      num_ref_pics = std::max(num_ref_pics, segment.num_ref_pics);
    }
    return static_cast<size_t>(sliding_window) +
      static_cast<size_t>(num_ref_pics);
  }

  std::shared_ptr<PictureDecoder> AcquireSlot(size_t image_idx) {
    while (true) {
      int chosen = -1;
      PicNum best_poc = std::numeric_limits<PicNum>::max();
      if (slots_.size() < capacity_) {
        const SegmentHeader &segment = *plan_[image_idx].segment;
        auto pic_dec = std::make_shared<PictureDecoder>(
          simd_, segment.GetInternalPicFormat(), segment.GetCropWidth(),
          segment.GetCropHeight());
        pic_dec->SetDecodeObserver([this]() {
          decode_calls_.fetch_add(1, std::memory_order_relaxed);
          if (hook_) {
            hook_->OnPictureDecoderDecode();
          }
        });
        slots_.push_back(pic_dec);
        occupant_.push_back(-1);
        if (hook_) {
          hook_->OnProductionSlotCreated();
        }
        if (slots_.size() > peak_slots_) {
          peak_slots_ = slots_.size();
        }
        if (hook_) {
          hook_->OnResidentSlots(slots_.size());
        }
        chosen = static_cast<int>(slots_.size()) - 1;
      } else {
        for (int s = 0; s < static_cast<int>(slots_.size()); ++s) {
          const std::shared_ptr<PictureDecoder> &pic_dec = slots_[s];
          size_t occupant_idx = static_cast<size_t>(occupant_[s]);
          bool has_future_consumer =
            occupant_[s] >= 0 && last_consumer_[occupant_idx] >= image_idx;
          if (pic_dec->IsReferenced() ||
              pic_dec->GetOutputStatus() != OutputStatus::kHasBeenOutput ||
              has_future_consumer) {
            continue;
          }
          PicNum poc = pic_dec->GetPicData()->GetPoc();
          if (poc < best_poc) {
            best_poc = poc;
            chosen = s;
          }
        }
        if (chosen < 0) {
          if (!thread_decoder_) {
            ok_ = false;
            return std::shared_ptr<PictureDecoder>();
          }
          thread_decoder_->WaitOne(
            [this](std::shared_ptr<PictureDecoder> pic_dec, bool success,
                   const PicDecList &dependencies) {
              OnPictureCompleted(pic_dec, success, dependencies);
            });
          continue;
        }
      }

      int slot = chosen;
      if (occupant_[slot] >= 0) {
        plan_to_slot_.erase(static_cast<size_t>(occupant_[slot]));
      }
      occupant_[slot] = static_cast<int>(image_idx);
      plan_to_slot_[image_idx] = slot;
      return slots_[slot];
    }
  }

  void Schedule(size_t image_idx) {
    const PlanImage &image = plan_[image_idx];

    ReferencePictureLists ref_pic_list;
    // Match ReferenceListSorter::Prepare's RPL initialization so that
    // derived picture state (e.g. force bipred L1 MVD zero) sees the same
    // current POC and back-reference flag as the full synchronous decode.
    ref_pic_list.Reset(static_cast<PicNum>(image.header.poc));
    PicDecList dependencies;
    for (const RangeReference &reference : image.references) {
      auto nal_it = nal_to_plan_.find(reference.nal_index);
      if (nal_it == nal_to_plan_.end()) {
        ok_ = false;
        return;
      }
      size_t ref_idx = nal_it->second;
      auto slot_it = plan_to_slot_.find(ref_idx);
      if (slot_it == plan_to_slot_.end() ||
          occupant_[slot_it->second] != static_cast<int>(ref_idx)) {
        // The reference slot must still hold its original image at schedule.
        ok_ = false;
        return;
      }
      std::shared_ptr<PictureDecoder> ref_pic_dec =
        slots_[slot_it->second];
      ref_pic_list.SetRefPic(
        static_cast<RefPicList>(reference.list), reference.slot,
        ref_pic_dec->GetPicData()->GetPoc(),
        ref_pic_dec->GetPicData(), ref_pic_dec->GetRecPic(),
        ref_pic_dec->GetOrigPic());
      dependencies.push_back(ref_pic_dec);
    }

    for (const auto &dep : dependencies) {
      dep->AddReferenceCount(1);
    }

    std::shared_ptr<PictureDecoder> pic_dec = AcquireSlot(image_idx);
    if (!pic_dec) {
      return;
    }
    SetRangeDecoderRestrictions(image.segment->restrictions);
    pic_dec->Init(*image.segment, image.header, std::move(ref_pic_list),
                  output_format_, image.user_data);

    if (thread_decoder_) {
      std::unique_ptr<std::vector<uint8_t>> nal_copy(
        new std::vector<uint8_t>(input_[image.nal_index].bytes));
      thread_decoder_->DecodeAsync(
        std::shared_ptr<SegmentHeader>(image.segment),
        std::shared_ptr<SegmentHeader>(image.prev_segment),
        std::move(pic_dec), std::move(dependencies), std::move(nal_copy),
        image.header_offset);
    } else {
      BitReader bit_reader(input_[image.nal_index].bytes.data() +
                             image.header_offset,
                           input_[image.nal_index].bytes.size() -
                             image.header_offset);
      bool success = pic_dec->Decode(*image.segment, *image.prev_segment,
                                     &bit_reader, true);
      OnPictureCompleted(pic_dec, success, dependencies);
    }
  }

  void OnPictureCompleted(std::shared_ptr<PictureDecoder> pic_dec,
                           bool success, const PicDecList &dependencies) {
    pic_dec->SetOutputStatus(OutputStatus::kHasNotBeenOutput);
    pic_dec->SetIsConforming(success);
    for (const auto &dep : dependencies) {
      dep->RemoveReferenceCount(1);
    }

    int slot = -1;
    for (int s = 0; s < static_cast<int>(slots_.size()); ++s) {
      if (slots_[s].get() == pic_dec.get()) {
        slot = s;
        break;
      }
    }
    if (slot >= 0 && occupant_[slot] >= 0) {
      size_t image_idx = static_cast<size_t>(occupant_[slot]);
      if (plan_[image_idx].selected && success) {
        RangePicture picture;
        picture.display_index = plan_[image_idx].display_index;
        picture.soc = static_cast<uint32_t>(plan_[image_idx].header.soc);
        picture.poc = static_cast<int32_t>(plan_[image_idx].header.poc);
        picture.user_data = plan_[image_idx].user_data;
        picture.width = output_format_.width;
        picture.height = output_format_.height;
        picture.bitdepth = output_format_.bitdepth;
        const std::vector<uint8_t> &output_bytes =
          pic_dec->GetOutputPictureBytes();
        picture.samples.assign(output_bytes.begin(), output_bytes.end());
        delivered_[image_idx] = std::move(picture);
        delivered_flag_[image_idx] = 1;
      }
    }
    pic_dec->SetOutputStatus(OutputStatus::kHasBeenOutput);
    if (!success) {
      ok_ = false;
    }
  }

  const std::vector<RangeNal> &input_;
  const std::vector<PlanImage> &plan_;
  const std::vector<char> &required_;
  const std::vector<size_t> &display_sequence_;
  int threads_;
  RangeExecHook *hook_;
  SimdFunctions simd_;
  PictureFormat output_format_;
  size_t capacity_ = 0;
  std::unique_ptr<ThreadDecoder> thread_decoder_;

  std::vector<std::shared_ptr<PictureDecoder>> slots_;
  std::vector<int> occupant_;
  std::unordered_map<size_t, int> plan_to_slot_;
  std::unordered_map<size_t, size_t> nal_to_plan_;
  std::vector<size_t> last_consumer_;
  std::vector<RangePicture> delivered_;
  std::vector<char> delivered_flag_;

  std::atomic<size_t> decode_calls_{0};
  size_t peak_slots_ = 0;
  bool ok_ = true;
};

}  // namespace

bool DecodeRange(const std::vector<RangeNal> &input, uint64_t first,
                 uint64_t last, int threads, RangeResult *result) {
  if (result == nullptr) {
    return false;
  }
  if (threads != 0 && threads != 2) {
    return false;
  }

  RangePlanner planner(input);
  std::vector<PlanImage> plan;
  std::vector<size_t> display_sequence;
  if (!planner.Run(&plan, &display_sequence)) {
    return false;
  }

  const uint64_t display_count = static_cast<uint64_t>(display_sequence.size());
  if (first > last || last > display_count) {
    return false;
  }

  for (uint64_t rank = first; rank < last; ++rank) {
    plan[display_sequence[static_cast<size_t>(rank)]].selected = true;
  }

  std::unordered_map<size_t, size_t> nal_to_plan;
  nal_to_plan.reserve(plan.size() * 2 + 1);
  for (size_t i = 0; i < plan.size(); ++i) {
    nal_to_plan[plan[i].nal_index] = i;
  }

  // Transitive closure rooted at the selected display images.
  std::vector<char> required(plan.size(), 0);
  std::deque<size_t> stack;
  for (uint64_t rank = first; rank < last; ++rank) {
    size_t image_idx = display_sequence[static_cast<size_t>(rank)];
    if (!required[image_idx]) {
      required[image_idx] = 1;
      stack.push_back(image_idx);
    }
  }
  while (!stack.empty()) {
    size_t image_idx = stack.back();
    stack.pop_back();
    for (const RangeReference &reference : plan[image_idx].references) {
      auto it = nal_to_plan.find(reference.nal_index);
      if (it == nal_to_plan.end()) {
        return false;
      }
      size_t ref_idx = it->second;
      if (!required[ref_idx]) {
        required[ref_idx] = 1;
        stack.push_back(ref_idx);
      }
    }
  }

  RangeResult output;
  output.plan.reserve(plan.size());
  for (size_t i = 0; i < plan.size(); ++i) {
    RangeEntry entry;
    entry.nal_index = plan[i].nal_index;
    entry.display_index = plan[i].display_index;
    entry.soc = static_cast<uint32_t>(plan[i].header.soc);
    entry.poc = static_cast<int32_t>(plan[i].header.poc);
    entry.selected = plan[i].selected;
    entry.required = required[i] != 0;
    entry.references = plan[i].references;
    output.plan.push_back(std::move(entry));
  }
  output.reconstructed_pictures = 0;
  output.peak_reconstruction_slots = 0;

  if (first < last) {
    RangeEngine engine(input, plan, required, display_sequence, threads,
                        g_range_exec_hook);
    RangeEngineResult engine_result = engine.Run();
    if (!engine_result.ok) {
      return false;
    }
    output.pictures = std::move(engine_result.pictures);
    output.reconstructed_pictures =
      engine_result.reconstructed_pictures;
    output.peak_reconstruction_slots =
      engine_result.peak_reconstruction_slots;
  }

  *result = std::move(output);
  return true;
}

}  // namespace xvc
