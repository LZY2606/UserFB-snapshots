/*
 * Copyright 2021 Google Inc. All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef FLATBUFFERS_VERIFIER_H_
#define FLATBUFFERS_VERIFIER_H_

#include "flatbuffers/base.h"
#include "flatbuffers/vector.h"

namespace flatbuffers {

// Helper class to verify the integrity of a FlatBuffer
template <bool TrackVerifierBufferSize>
class VerifierTemplate FLATBUFFERS_FINAL_CLASS {
 public:
  struct Options {
    // The maximum nesting of tables and vectors before we call it invalid.
    uoffset_t max_depth = 64;
    // The maximum number of tables we will verify before we call it invalid.
    uoffset_t max_tables = 1000000;
    // If true, verify all data is aligned.
    bool check_alignment = true;
    // If true, run verifier on nested flatbuffers
    bool check_nested_flatbuffers = true;
    // The maximum size of a buffer.
    size_t max_size = FLATBUFFERS_MAX_BUFFER_SIZE;
    // Use assertions to check for errors.
    bool assert = false;
  };

  explicit VerifierTemplate(const uint8_t* const buf, const size_t buf_len,
                            const Options& opts)
      : buf_(buf), size_(buf_len), opts_(opts) {
    FLATBUFFERS_ASSERT(size_ < opts.max_size);
  }

  // Deprecated API, please construct with VerifierTemplate::Options.
  VerifierTemplate(const uint8_t* const buf, const size_t buf_len,
                   const uoffset_t max_depth = 64,
                   const uoffset_t max_tables = 1000000,
                   const bool check_alignment = true)
      : VerifierTemplate(buf, buf_len, [&] {
          Options opts;
          opts.max_depth = max_depth;
          opts.max_tables = max_tables;
          opts.check_alignment = check_alignment;
          return opts;
        }()) {}

  // Central location where any verification failures register.
  bool Check(const bool ok) const {
    // clang-format off
    #ifdef FLATBUFFERS_DEBUG_VERIFICATION_FAILURE
      if (opts_.assert) { FLATBUFFERS_ASSERT(ok); }
    #endif
    // clang-format on
    if (TrackVerifierBufferSize) {
      if (!ok) {
        upper_bound_ = 0;
      }
    }
    return ok;
  }

  // Verify any range within the buffer.
  bool Verify(const size_t elem, const size_t elem_len) const {
    if (TrackVerifierBufferSize) {
      auto upper_bound = elem + elem_len;
      if (upper_bound_ < upper_bound) {
        upper_bound_ = upper_bound;
      }
    }
    return Check(elem_len < size_ && elem <= size_ - elem_len);
  }

  bool VerifyAlignment(const size_t elem, const size_t align) const {
    return Check((elem & (align - 1)) == 0 || !opts_.check_alignment);
  }

  // Verify a range indicated by sizeof(T).
  template <typename T>
  bool Verify(const size_t elem) const {
    return VerifyAlignment(elem, sizeof(T)) && Verify(elem, sizeof(T));
  }

  bool VerifyFromPointer(const uint8_t* const p, const size_t len) {
    return Verify(static_cast<size_t>(p - buf_), len);
  }

  // Verify relative to a known-good base pointer.
  bool VerifyFieldStruct(const uint8_t* const base, const voffset_t elem_off,
                         const size_t elem_len, const size_t align) const {
    const auto f = static_cast<size_t>(base - buf_) + elem_off;
    return VerifyAlignment(f, align) && Verify(f, elem_len);
  }

  template <typename T>
  bool VerifyField(const uint8_t* const base, const voffset_t elem_off,
                   const size_t align) const {
    const auto f = static_cast<size_t>(base - buf_) + elem_off;
    return VerifyAlignment(f, align) && Verify(f, sizeof(T));
  }

  // Verify a pointer (may be NULL) of a table type.
  template <typename T>
  bool VerifyTable(const T* const table) {
    return !table || table->Verify(*this);
  }

  // Verify a pointer (may be NULL) of any vector type.
  template <int&..., typename T, typename LenT>
  bool VerifyVector(const Vector<T, LenT>* const vec) const {
    return !vec || VerifyVectorOrString<LenT>(
                       reinterpret_cast<const uint8_t*>(vec), sizeof(T));
  }

  // Verify a pointer (may be NULL) of a vector to struct.
  template <int&..., typename T, typename LenT>
  bool VerifyVector(const Vector<const T*, LenT>* const vec) const {
    return VerifyVector(reinterpret_cast<const Vector<T, LenT>*>(vec));
  }

  // Verify a pointer (may be NULL) to string.
  bool VerifyString(const String* const str) const {
    size_t end;
    return !str || (VerifyVectorOrString<uoffset_t>(
                        reinterpret_cast<const uint8_t*>(str), 1, &end) &&
                    Verify(end, 1) &&           // Must have terminator
                    Check(buf_[end] == '\0'));  // Terminating byte must be 0.
  }

  // Common code between vectors and strings.
  template <typename LenT = uoffset_t>
  bool VerifyVectorOrString(const uint8_t* const vec, const size_t elem_size,
                            size_t* const end = nullptr) const {
    const auto vec_offset = static_cast<size_t>(vec - buf_);
    // Check we can read the size field.
    if (!Verify<LenT>(vec_offset)) return false;
    // Check the whole array. If this is a string, the byte past the array must
    // be 0.
    const LenT size = ReadScalar<LenT>(vec);
    const auto max_elems = opts_.max_size / elem_size;
    if (!Check(size < max_elems))
      return false;  // Protect against byte_size overflowing.
    const auto byte_size = sizeof(LenT) + elem_size * size;
    if (end) *end = vec_offset + byte_size;
    return Verify(vec_offset, byte_size);
  }

  // Special case for string contents, after the above has been called.
  bool VerifyVectorOfStrings(const Vector<Offset<String>>* const vec) const {
    if (vec) {
      for (uoffset_t i = 0; i < vec->size(); i++) {
        if (!VerifyString(vec->Get(i))) return false;
      }
    }
    return true;
  }

  // Special case for table contents, after the above has been called.
  template <typename T>
  bool VerifyVectorOfTables(const Vector<Offset<T>>* const vec) {
    if (vec) {
      for (uoffset_t i = 0; i < vec->size(); i++) {
        if (!vec->Get(i)->Verify(*this)) return false;
      }
    }
    return true;
  }

  FLATBUFFERS_SUPPRESS_UBSAN("unsigned-integer-overflow")
  bool VerifyTableStart(const uint8_t* const table) {
    // Check the vtable offset.
    const auto tableo = static_cast<size_t>(table - buf_);
    if (!Verify<soffset_t>(tableo)) return false;
    // This offset may be signed, but doing the subtraction unsigned always
    // gives the result we want.
    const auto vtableo =
        tableo - static_cast<size_t>(ReadScalar<soffset_t>(table));
    // Check the vtable size field, then check vtable fits in its entirety.
    if (!(VerifyComplexity() && Verify<voffset_t>(vtableo) &&
          VerifyAlignment(ReadScalar<voffset_t>(buf_ + vtableo),
                          sizeof(voffset_t))))
      return false;
    const auto vsize = ReadScalar<voffset_t>(buf_ + vtableo);
    return Check((vsize & 1) == 0) && Verify(vtableo, vsize);
  }

  template <typename T>
  bool VerifyBufferFromStart(const char* const identifier, const size_t start) {
    // Buffers have to be of some size to be valid. The reason it is a runtime
    // check instead of static_assert, is that nested flatbuffers go through
    // this call and their size is determined at runtime.
    if (!Check(size_ >= FLATBUFFERS_MIN_BUFFER_SIZE)) return false;

    // If an identifier is provided, check that we have a buffer
    if (identifier && !Check((size_ >= 2 * sizeof(flatbuffers::uoffset_t) &&
                              BufferHasIdentifier(buf_ + start, identifier)))) {
      return false;
    }

    // Call T::Verify, which must be in the generated code for this type.
    const auto o = VerifyOffset<uoffset_t>(start);
    if (!Check(o != 0)) return false;
    if (!(reinterpret_cast<const T*>(buf_ + start + o)->Verify(*this))) {
      return false;
    }
    if (TrackVerifierBufferSize) {
      if (GetComputedSize() == 0) return false;
    }
    return true;
  }

  template <typename T, int&..., typename SizeT>
  bool VerifyNestedFlatBuffer(const Vector<uint8_t, SizeT>* const buf,
                              const char* const identifier) {
    // Caller opted out of this.
    if (!opts_.check_nested_flatbuffers) return true;

    // An empty buffer is OK as it indicates not present.
    if (!buf) return true;

    // If there is a nested buffer, it must be greater than the min size.
    if (!Check(buf->size() >= FLATBUFFERS_MIN_BUFFER_SIZE)) return false;

    VerifierTemplate<TrackVerifierBufferSize> nested_verifier(
        buf->data(), buf->size(), opts_);
    return nested_verifier.VerifyBuffer<T>(identifier);
  }

  // Verify this whole buffer, starting with root type T.
  template <typename T>
  bool VerifyBuffer() {
    return VerifyBuffer<T>(nullptr);
  }

  template <typename T>
  bool VerifyBuffer(const char* const identifier) {
    return VerifyBufferFromStart<T>(identifier, 0);
  }

  template <typename T, typename SizeT = uoffset_t>
  bool VerifySizePrefixedBuffer(const char* const identifier) {
    return Verify<SizeT>(0U) &&
           // Ensure the prefixed size is within the bounds of the provided
           // length.
           Check(ReadScalar<SizeT>(buf_) + sizeof(SizeT) <= size_) &&
           VerifyBufferFromStart<T>(identifier, sizeof(SizeT));
  }

  template <typename OffsetT = uoffset_t, typename SOffsetT = soffset_t>
  size_t VerifyOffset(const size_t start) const {
    if (!Verify<OffsetT>(start)) return 0;
    const auto o = ReadScalar<OffsetT>(buf_ + start);
    // May not point to itself.
    if (!Check(o != 0)) return 0;
    // Can't wrap around larger than the max size.
    if (!Check(static_cast<SOffsetT>(o) >= 0)) return 0;
    // Must be inside the buffer to create a pointer from it (pointer outside
    // buffer is UB).
    if (!Verify(start + o, 1)) return 0;
    return o;
  }

  template <typename OffsetT = uoffset_t>
  size_t VerifyOffset(const uint8_t* const base, const voffset_t start) const {
    return VerifyOffset<OffsetT>(static_cast<size_t>(base - buf_) + start);
  }

  // Called at the start of a table to increase counters measuring data
  // structure depth and amount, and possibly bails out with false if limits set
  // by the constructor have been hit. Needs to be balanced with EndTable().
  bool VerifyComplexity() {
    depth_++;
    num_tables_++;
    return Check(depth_ <= opts_.max_depth && num_tables_ <= opts_.max_tables);
  }

  // Called at the end of a table to pop the depth count.
  bool EndTable() {
    depth_--;
    return true;
  }

  // Returns the message size in bytes.
  //
  // This should only be called after first calling VerifyBuffer or
  // VerifySizePrefixedBuffer.
  //
  // This method should only be called for VerifierTemplate instances
  // where the TrackVerifierBufferSize template parameter is true,
  // i.e. for SizeVerifier.  For instances where TrackVerifierBufferSize
  // is false, this fails at runtime or returns zero.
  size_t GetComputedSize() const {
    if (TrackVerifierBufferSize) {
      uintptr_t size = upper_bound_;
      // Align the size to uoffset_t
      size = (size - 1 + sizeof(uoffset_t)) & ~(sizeof(uoffset_t) - 1);
      return (size > size_) ? 0 : size;
    }
    // Must use SizeVerifier, or (deprecated) turn on
    // FLATBUFFERS_TRACK_VERIFIER_BUFFER_SIZE, for this to work.
    (void)upper_bound_;
    FLATBUFFERS_ASSERT(false);
    return 0;
  }

  std::vector<uint8_t>* GetFlexReuseTracker() { return flex_reuse_tracker_; }

  void SetFlexReuseTracker(std::vector<uint8_t>* const rt) {
    flex_reuse_tracker_ = rt;
  }

 private:
  const uint8_t* buf_;
  const size_t size_;
  const Options opts_;

  mutable size_t upper_bound_ = 0;

  uoffset_t depth_ = 0;
  uoffset_t num_tables_ = 0;
  std::vector<uint8_t>* flex_reuse_tracker_ = nullptr;
};

// Specialization for 64-bit offsets.
template <>
template <>
inline size_t VerifierTemplate<false>::VerifyOffset<uoffset64_t>(
    const size_t start) const {
  return VerifyOffset<uoffset64_t, soffset64_t>(start);
}
template <>
template <>
inline size_t VerifierTemplate<true>::VerifyOffset<uoffset64_t>(
    const size_t start) const {
  return VerifyOffset<uoffset64_t, soffset64_t>(start);
}

// Instance of VerifierTemplate that supports GetComputedSize().
using SizeVerifier = VerifierTemplate</*TrackVerifierBufferSize = */ true>;

// The FLATBUFFERS_TRACK_VERIFIER_BUFFER_SIZE build configuration macro is
// deprecated, and should not be defined, since it is easy to misuse in ways
// that result in ODR violations. Rather than using Verifier and defining
// FLATBUFFERS_TRACK_VERIFIER_BUFFER_SIZE, please use SizeVerifier instead.
#ifdef FLATBUFFERS_TRACK_VERIFIER_BUFFER_SIZE  // Deprecated, see above.
using Verifier = SizeVerifier;
#else
// Instance of VerifierTemplate that is slightly faster, but does not
// support GetComputedSize().
using Verifier = VerifierTemplate</*TrackVerifierBufferSize = */ false>;
#endif

// ---------------------------------------------------------------------------
// Bounded size-prefixed frame entry points for recording streams
//
// A recording stream is a contiguous, read-only view of concatenated
// size-prefixed FlatBuffers ("frames"):
//
//   [ PrefixT size ][ inner FlatBuffer, PrefixT::value bytes ][ next frame ]
//
// The legacy VerifySizePrefixedBuffer() entry verifies a buffer using the
// whole supplied range as its bounds. When the supplied range is the entire
// recording and the frame starts at a nonzero offset, or when the range
// covers several frames, verification can reach bytes that belong to adjacent
// frames. VerifyBoundedFrame() instead derives the physical frame range from
// the wire prefix using only the vetted remainder of the view, classifies
// every framing failure before constructing a verifier, and then builds the
// real Verifier over exactly the frame's inner range. All verification bounds
// are therefore confined to the single frame.
//
// BorrowedFrame is a non-owning borrowed view. The caller MUST keep the
// recording memory referenced by the handle (and by any root pointer obtained
// from it) alive and immutable for the handle's whole lifetime.
enum class FrameMode {
  // The frame at the given offset must be the only physical frame in the
  // view: its physical end must coincide with the end of the view. Any
  // trailing byte (including another well-formed frame) is rejected.
  StrictSingle,
  // Verify only the frame at the given offset. Bytes after the frame's
  // physical end, including further frames, are left untouched and the
  // returned next_offset allows the caller to continue iteration. This
  // verification never reads past the current frame.
  Sequential,
};

// Distinct, reportable outcomes of VerifyBoundedFrame(). The ordering groups
// the cheap framing checks that run before the real verifier is constructed.
enum class FrameStatus {
  kOk = 0,
  // offset points exactly at the end of the view: no frame is present.
  kExhausted,
  // A null view with a nonzero length, or an offset beyond the view.
  kInvalidArgument,
  kInvalidOffset,
  // Fewer bytes remain than the width of the size prefix.
  kPrefixTooShort,
  // The prefix value cannot be converted to a representable frame length
  // (overflow of the prefix plus its own width, or of size_t).
  kPrefixOverflow,
  // The prefix declares a physical frame longer than the remaining view.
  kFrameTruncated,
  // The physical frame exceeds Options::max_size budget.
  kSizeBudgetExceeded,
  // StrictSingle mode: the verified frame does not consume the whole view.
  kTrailingData,
  // The optional file identifier did not match the frame's identifier.
  kIdentifierMismatch,
  // The root offset, identifier-independent structure, alignment, nesting or
  // generated T::Verify() rejected the frame.
  kVerificationFailed,
  kNotRun,
};

inline const char* FrameStatusName(const FrameStatus status) {
  switch (status) {
    case FrameStatus::kOk: return "ok";
    case FrameStatus::kExhausted: return "exhausted";
    case FrameStatus::kInvalidArgument: return "invalid argument";
    case FrameStatus::kInvalidOffset: return "offset out of range";
    case FrameStatus::kPrefixTooShort: return "size prefix truncated";
    case FrameStatus::kPrefixOverflow: return "size prefix length out of range";
    case FrameStatus::kFrameTruncated: return "frame exceeds available input";
    case FrameStatus::kSizeBudgetExceeded:
      return "frame exceeds configured size budget";
    case FrameStatus::kTrailingData:
      return "strict single-frame mode rejects trailing bytes";
    case FrameStatus::kIdentifierMismatch: return "file identifier mismatch";
    case FrameStatus::kVerificationFailed: return "flatbuffer verification failed";
    case FrameStatus::kNotRun: return "not run";
  }
  return "unknown frame status";
}

// A verified, borrowed handle to one size-prefixed frame inside a caller-owned
// recording view. The handle exposes the frame's start offset, its physical
// length (prefix included), the prefix width, the next frame offset, and a
// directly usable generated root object view. It does not own or copy the
// recording. The prefix width is carried as data so the same handle type
// works for 32- and 64-bit-prefixed frames.
template <typename T>
class BorrowedFrame FLATBUFFERS_FINAL_CLASS {
 public:
  BorrowedFrame() = default;

  // Internal construction used by VerifyBoundedFrame(); all arguments describe
  // a frame that has already passed framing and verification.
  BorrowedFrame(const uint8_t* recording, const size_t recording_size,
                const size_t start_offset, const uint8_t* frame_data,
                const size_t frame_length, const size_t prefix_size,
                const uint8_t* buffer_data, const size_t buffer_length,
                const size_t computed_size)
      : recording_(recording),
        recording_size_(recording_size),
        start_offset_(start_offset),
        frame_data_(frame_data),
        frame_length_(frame_length),
        prefix_size_(prefix_size),
        buffer_data_(buffer_data),
        buffer_length_(buffer_length),
        computed_size_(computed_size),
        valid_(true) {}

  // True only for a handle produced by a successful VerifyBoundedFrame().
  bool valid() const { return valid_; }

  // The read-only recording view this frame was borrowed from. The caller
  // owns this memory and must keep it alive and immutable while the handle
  // (and any root pointer from root()) is in use.
  const uint8_t* recording() const { return recording_; }
  size_t recording_size() const { return recording_size_; }

  // Offset of the frame's size prefix within the recording view.
  size_t start() const { return start_offset_; }
  size_t offset() const { return start_offset_; }

  // Pointer to the first byte of the physical frame (the size prefix).
  const uint8_t* frame_data() const { return frame_data_; }

  // Physical frame length in bytes, including the size prefix:
  // prefix_size() + the prefix-declared inner length. This wire-derived
  // length is the only length used for physical framing/iteration; the
  // verifier's access upper bound is reporting only (see computed_size()).
  size_t frame_length() const { return frame_length_; }
  size_t length() const { return frame_length_; }
  size_t size() const { return frame_length_; }
  // Width of the frame's size prefix in bytes (4 for uoffset_t, 8 for
  // uoffset64_t).
  size_t prefix_size() const { return prefix_size_; }

  // Pointer and length of the verified inner FlatBuffer, i.e. the bytes after
  // the size prefix. This is exactly the range the verifier was bounded to.
  const uint8_t* buffer_data() const { return buffer_data_; }
  size_t buffer_length() const { return buffer_length_; }

  // Offset immediately after this physical frame. Use it as the `offset`
  // argument of the next VerifyBoundedFrame() call in Sequential mode.
  size_t next_offset() const { return start_offset_ + frame_length_; }

  // Create the generated typed root object access view directly over this
  // frame's verified inner buffer. The returned pointer is valid for as long
  // as the caller keeps the recording alive and immutable.
  const T* root() const { return flatbuffers::GetRoot<T>(buffer_data_); }
  const T* operator->() const { return root(); }

  // High-water mark reported by a tracking SizeVerifier run (i.e.
  // VerifyBoundedFrame<T, PrefixT, /*TrackComputedSize=*/true>). It is 0 for
  // entries run with the non-tracking Verifier. Reporting only; it never
  // replaces the wire-derived physical frame length.
  size_t computed_size() const { return computed_size_; }

 private:
  const uint8_t* recording_ = nullptr;
  size_t recording_size_ = 0;
  size_t start_offset_ = 0;
  const uint8_t* frame_data_ = nullptr;
  size_t frame_length_ = 0;
  size_t prefix_size_ = 0;
  const uint8_t* buffer_data_ = nullptr;
  size_t buffer_length_ = 0;
  size_t computed_size_ = 0;
  bool valid_ = false;
};

// Bounded entry point for verifying one size-prefixed frame of a recording
// stream against the generated type T.
//
//   recording/recording_size : read-only recording view (whole stream).
//   offset                   : offset of the frame's size prefix in the view.
//   out_frame                : receives the verified borrowed handle on
//                              success only; left untouched on failure.
//   identifier               : optional 4-byte file identifier (nullptr to
//                              skip the identifier check).
//   mode                     : FrameMode::Sequential (default) or
//                              FrameMode::StrictSingle.
//   options                  : verifier options (depth, table count,
//                              alignment, nested buffers, size budget).
//   out_next_offset          : receives start + physical length on success
//                              only; left untouched on failure.
//
// Returns FrameStatus::kOk and commits the outputs only when the frame is
// fully verified (and, in StrictSingle mode, consumes the whole view). On any
// failure the function returns a distinct FrameStatus and does not modify
// *out_frame or *out_next_offset, so a previously returned handle and output
// offset keep describing their original frame.
//
// PrefixT selects the wire prefix width: uoffset_t (32-bit prefix, the
// FlatBufferBuilder default) or uoffset64_t (64-bit prefix). The same
// VerifierTemplate machinery backs both widths; only the prefix read and
// length conversion differ. TrackComputedSize selects SizeVerifier so the
// per-frame computed size is reported in the handle.
template <typename T, typename PrefixT = uoffset_t,
          bool TrackComputedSize = false>
FrameStatus VerifyBoundedFrame(
    const uint8_t* recording, const size_t recording_size,
    const size_t offset, BorrowedFrame<T>* const out_frame,
    const char* identifier = nullptr,
    const FrameMode mode = FrameMode::Sequential,
    const typename VerifierTemplate<TrackComputedSize>::Options& options =
        typename VerifierTemplate<TrackComputedSize>::Options(),
    size_t* const out_next_offset = nullptr) {
  static_assert(std::is_same<PrefixT, uoffset_t>::value ||
                    std::is_same<PrefixT, uoffset64_t>::value,
                "VerifyBoundedFrame supports only 32-bit (uoffset_t) and "
                "64-bit (uoffset64_t) size prefixes");
  if (out_frame == nullptr) return FrameStatus::kInvalidArgument;
  if (recording == nullptr && recording_size != 0)
    return FrameStatus::kInvalidArgument;
  if (offset > recording_size) return FrameStatus::kInvalidOffset;

  // Work only from the vetted remaining range; never assume the frame reaches
  // the end of the recording.
  const size_t remaining = recording_size - offset;
  if (remaining == 0) return FrameStatus::kExhausted;

  constexpr size_t kPrefixWidth = sizeof(PrefixT);
  if (remaining < kPrefixWidth) return FrameStatus::kPrefixTooShort;

  const uint8_t* const frame = recording + offset;
  const PrefixT raw_prefix = ReadScalar<PrefixT>(frame);

  // Explicit, overflow-checked conversion of the wire prefix to size_t. The
  // prefix value is the inner FlatBuffer length; the physical frame length is
  // the prefix width plus that value.
  const uint64_t prefix_value = static_cast<uint64_t>(raw_prefix);
  const uint64_t prefix_width64 = static_cast<uint64_t>(kPrefixWidth);
  if (prefix_value > std::numeric_limits<uint64_t>::max() - prefix_width64)
    return FrameStatus::kPrefixOverflow;
  const uint64_t physical_length64 = prefix_value + prefix_width64;
  if (physical_length64 >
      static_cast<uint64_t>(std::numeric_limits<size_t>::max()))
    return FrameStatus::kPrefixOverflow;
  const size_t inner_length = static_cast<size_t>(prefix_value);
  const size_t frame_length = static_cast<size_t>(physical_length64);

  // The declared physical frame must fit inside the remaining input.
  if (frame_length > remaining) return FrameStatus::kFrameTruncated;

  // Explicit size-budget classification before constructing the verifier
  // (the Verifier constructor asserts that its buffer is below max_size).
  if (frame_length > options.max_size)
    return FrameStatus::kSizeBudgetExceeded;

  const uint8_t* const inner = frame + kPrefixWidth;

  // Construct the real verifier over exactly the frame's inner range. Every
  // offset it checks is relative to `inner`/`inner_length`, so it cannot read
  // into adjacent frames. Depth, table-count, alignment and nested-buffer
  // options are carried verbatim from `options`. A fresh verifier per call
  // makes each frame's depth, table count and computed-size counters
  // independent.
  VerifierTemplate<TrackComputedSize> verifier(inner, inner_length, options);
  const bool verified =
      verifier.template VerifyBufferFromStart<T>(identifier, /*start=*/0);

  size_t computed_size = 0;
  if (TrackComputedSize) {
    // Reporting high-water mark only; physical framing remains prefix-based.
    computed_size = verifier.GetComputedSize();
  }

  if (!verified) {
    // Classify identifier failures separately from structural/inner errors,
    // using only bounded reads inside this frame.
    if (identifier != nullptr &&
        inner_length >= sizeof(uoffset_t) + kFileIdentifierLength &&
        !BufferHasIdentifier(inner, identifier)) {
      return FrameStatus::kIdentifierMismatch;
    }
    return FrameStatus::kVerificationFailed;
  }

  // Strict single-frame mode requires the frame to end exactly at the view
  // end; any extra tail (padding or a following benign frame) is rejected.
  // In Sequential mode the remainder is deliberately left for the caller.
  if (mode == FrameMode::StrictSingle && offset + frame_length != recording_size)
    return FrameStatus::kTrailingData;

  // Commit outputs only after success; failed calls leave caller-owned
  // handles and offsets unchanged.
  *out_frame = BorrowedFrame<T>(recording, recording_size, offset, frame,
                                frame_length, kPrefixWidth, inner,
                                inner_length, computed_size);
  if (out_next_offset != nullptr) *out_next_offset = offset + frame_length;
  return FrameStatus::kOk;
}

// Convenience stateful iterator over a recording stream. Next() verifies the
// frame at the cursor and commits the handle and cursor offset only on
// success; a failed Next() leaves the previous successful handle and offset
// untouched, so callers can inspect or retry without losing the old frame.
template <typename T, typename PrefixT = uoffset_t,
          bool TrackComputedSize = false>
class FrameCursor FLATBUFFERS_FINAL_CLASS {
 public:
  FrameCursor(
      const uint8_t* recording, const size_t recording_size,
      const char* identifier = nullptr,
      const FrameMode mode = FrameMode::Sequential,
      const typename VerifierTemplate<TrackComputedSize>::Options& options =
          typename VerifierTemplate<TrackComputedSize>::Options())
      : recording_(recording),
        recording_size_(recording_size),
        identifier_(identifier),
        mode_(mode),
        options_(options) {}

  FrameStatus Next() {
    BorrowedFrame<T> candidate;
    size_t next_offset = offset_;
    const FrameStatus status =
        VerifyBoundedFrame<T, PrefixT, TrackComputedSize>(
            recording_, recording_size_, offset_, &candidate, identifier_,
            mode_, options_, &next_offset);
    if (status == FrameStatus::kOk) {
      frame_ = candidate;
      offset_ = next_offset;
    }
    last_status_ = status;
    return status;
  }

  const BorrowedFrame<T>& frame() const { return frame_; }
  size_t offset() const { return offset_; }
  FrameStatus last_status() const { return last_status_; }
  bool at_end() const { return last_status_ == FrameStatus::kExhausted; }

 private:
  const uint8_t* recording_;
  size_t recording_size_;
  size_t offset_ = 0;
  const char* identifier_;
  FrameMode mode_;
  typename VerifierTemplate<TrackComputedSize>::Options options_;
  BorrowedFrame<T> frame_;
  FrameStatus last_status_ = FrameStatus::kNotRun;
};

}  // namespace flatbuffers

#endif  // FLATBUFFERS_VERIFIER_H_
