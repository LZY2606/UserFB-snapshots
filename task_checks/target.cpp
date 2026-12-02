// Task target for the bounded size-prefixed frame verifier entry point.
//
// This file intentionally contains no main(): task_review/driver.c provides
// main() and drives the task_cases table below across the normal, boundary
// and compatibility groups. Assertions use the TASK_CHECK macro from
// task_review/check.h.

#include "check.h"

#include <cassert>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "flatbuffers/flatbuffers.h"
#include "flatbuffers/verifier.h"

// The checked-in generated schema exercises the real flatc-generated read and
// verification path in the compatibility group.
#include "monster_test_generated.h"

using namespace flatbuffers;

namespace {

// ---------------------------------------------------------------------------
// Generated-style fixture type. The shape mirrors what flatc emits for a
// table with a scalar, a string and an optional table reference, including the
// template Verify() that works with both VerifierTemplate<false> (Verifier)
// and VerifierTemplate<true> (SizeVerifier).
// ---------------------------------------------------------------------------
struct TaskFrame FLATBUFFERS_FINAL_CLASS : private Table {
  enum { VT_VALUE = 4, VT_NAME = 6, VT_PARENT = 8 };

  int32_t value() const { return GetField<int32_t>(VT_VALUE, 0); }
  const String* name() const {
    return GetPointer<const String*>(VT_NAME);
  }
  const TaskFrame* parent() const {
    return GetPointer<const TaskFrame*>(VT_PARENT);
  }

  template <bool B = false>
  bool Verify(VerifierTemplate<B>& v) const {
    return VerifyTableStart(v) &&
           VerifyField<int32_t>(v, VT_VALUE, 4) &&
           VerifyOffset(v, VT_NAME) &&
           v.VerifyString(name()) &&
           VerifyOffset(v, VT_PARENT) &&
           v.VerifyTable(parent()) &&
           v.EndTable();
  }
};

struct FrameFixture {
  // One complete physical 32-bit-prefixed frame: [u32 prefix][inner].
  std::vector<uint8_t> bytes;
  std::string id;
  int32_t root_value = 0;
  std::string root_name;
  int table_count = 1;

  size_t inner_length() const {
    return static_cast<size_t>(ReadScalar<uoffset_t>(bytes.data()));
  }
};

// Build a safe, valid size-prefixed TaskFrame. `chain` counts the number of
// nested tables linked through the parent field (root is the last built).
FrameFixture MakeFrame(const int32_t root_value, const std::string& name,
                       const char* id, const int chain = 1) {
  FlatBufferBuilder fbb(1024);
  Offset<TaskFrame> node;
  for (int i = chain - 1; i >= 0; --i) {
    const std::string node_name = name + "_" + std::to_string(i);
    const auto name_off = fbb.CreateString(node_name);
    const auto start = fbb.StartTable();
    fbb.AddElement<int32_t>(TaskFrame::VT_VALUE, root_value + i, 0);
    fbb.AddOffset(TaskFrame::VT_NAME, name_off);
    if (i < chain - 1) fbb.AddOffset(TaskFrame::VT_PARENT, node);
    node = Offset<TaskFrame>(fbb.EndTable(start));
  }
  fbb.FinishSizePrefixed(node, id);

  FrameFixture fixture;
  fixture.bytes.assign(fbb.GetBufferPointer(),
                       fbb.GetBufferPointer() + fbb.GetSize());
  fixture.id = id;
  fixture.root_value = root_value;  // root is iteration i == 0
  fixture.root_name = name + "_0";
  fixture.table_count = chain;
  return fixture;
}

std::vector<uint8_t> ConcatFrames(const std::vector<const FrameFixture*>& frames) {
  std::vector<uint8_t> recording;
  for (const FrameFixture* frame : frames) {
    recording.insert(recording.end(), frame->bytes.begin(), frame->bytes.end());
  }
  return recording;
}

// Re-frame a 32-bit-prefixed frame with an explicit 64-bit prefix, keeping the
// identical inner FlatBuffer bytes.
std::vector<uint8_t> ReframeWithPrefix64(const std::vector<uint8_t>& u32_frame) {
  const uoffset_t inner_len = ReadScalar<uoffset_t>(u32_frame.data());
  assert(static_cast<size_t>(inner_len) + sizeof(uoffset_t) ==
         u32_frame.size());
  std::vector<uint8_t> out;
  out.reserve(sizeof(uoffset64_t) + inner_len);
  const uoffset64_t prefix = static_cast<uoffset64_t>(inner_len);
  for (size_t i = 0; i < sizeof(uoffset64_t); ++i) {
    out.push_back(static_cast<uint8_t>(prefix >> (8 * i)));
  }
  out.insert(out.end(), u32_frame.begin() + sizeof(uoffset_t), u32_frame.end());
  return out;
}

// Flip one byte of a frame's root table vtable-offset field, producing a
// structurally invalid frame whose file identifier stays intact.
void CorruptRootVtableOffset(std::vector<uint8_t>& frame_or_stream,
                             const size_t frame_offset) {
  const uoffset_t root_rel =
      ReadScalar<uoffset_t>(frame_or_stream.data() + frame_offset +
                            sizeof(uoffset_t));
  const size_t root_abs =
      frame_offset + sizeof(uoffset_t) + static_cast<size_t>(root_rel);
  frame_or_stream[root_abs] ^= 0xFF;
}

}  // namespace

// ---------------------------------------------------------------------------
// normal group: happy paths through the new bounded handle API.
// ---------------------------------------------------------------------------

static int CaseNormalFieldsAndInterval(void) {
  FrameFixture big = MakeFrame(101, "longer-payload-name", "LONG", 1);
  FrameFixture small = MakeFrame(7, "x", "SHRT", 1);
  TASK_CHECK(big.bytes.size() > small.bytes.size());
  TASK_CHECK(big.id != small.id);

  const std::vector<const FrameFixture*> frames = {&big, &small};
  std::vector<uint8_t> recording = ConcatFrames(frames);
  const size_t recording_size = recording.size();

  BorrowedFrame<TaskFrame> handle;
  size_t next_offset = 0;
  const FrameStatus status = VerifyBoundedFrame<TaskFrame>(
      recording.data(), recording.size(), 0, &handle, "LONG",
      FrameMode::Sequential, Verifier::Options{}, &next_offset);
  TASK_CHECK(status == FrameStatus::kOk);
  TASK_CHECK(handle.valid());
  TASK_CHECK(handle.start() == 0);
  TASK_CHECK(handle.offset() == 0);
  TASK_CHECK(handle.frame_data() == recording.data());
  TASK_CHECK(handle.recording() == recording.data());
  TASK_CHECK(handle.recording_size() == recording_size);
  TASK_CHECK(handle.prefix_size() == sizeof(uoffset_t));
  TASK_CHECK(handle.frame_length() == big.bytes.size());
  TASK_CHECK(handle.length() == big.bytes.size());
  TASK_CHECK(handle.size() == big.bytes.size());
  TASK_CHECK(handle.buffer_data() == recording.data() + sizeof(uoffset_t));
  TASK_CHECK(handle.buffer_length() == big.inner_length());
  TASK_CHECK(handle.next_offset() == big.bytes.size());
  TASK_CHECK(next_offset == big.bytes.size());
  // The reported physical interval is exactly the independent fixture frame.
  TASK_CHECK(std::memcmp(handle.frame_data(), big.bytes.data(),
                          big.bytes.size()) == 0);
  // It must not cover the following independent benign frame.
  TASK_CHECK(handle.frame_length() < recording_size);
  TASK_CHECK(handle.next_offset() < recording_size);

  // Read object fields directly through the verified borrowed handle.
  TASK_CHECK(handle.root() != nullptr);
  TASK_CHECK(handle->value() == 101);
  TASK_CHECK(handle.root()->name() != nullptr);
  TASK_CHECK(std::string(handle.root()->name()->c_str()) ==
            "longer-payload-name_0");
  TASK_CHECK(handle.root()->parent() == nullptr);

  // Cross-check the handle interval through the fixed generated read path.
  const TaskFrame* via_generated =
      GetSizePrefixedRoot<TaskFrame, uoffset_t>(recording.data() +
                                                 handle.start());
  TASK_CHECK(via_generated == handle.root());
  TASK_CHECK(via_generated->value() == 101);
  TASK_CHECK(std::string(via_generated->name()->c_str()) ==
             "longer-payload-name_0");

  // The handle's physical interval is itself a complete legacy frame slice.
  std::vector<uint8_t> slice(handle.frame_data(),
                             handle.frame_data() + handle.frame_length());
  Verifier legacy(slice.data(), slice.size());
  TASK_CHECK(legacy.VerifySizePrefixedBuffer<TaskFrame>("LONG"));
  const TaskFrame* legacy_root = GetSizePrefixedRoot<TaskFrame>(slice.data());
  TASK_CHECK(legacy_root->value() == 101);
  TASK_CHECK(std::string(legacy_root->name()->c_str()) ==
             "longer-payload-name_0");

  // The independent benign frame follows at the reported next offset.
  BorrowedFrame<TaskFrame> second;
  size_t second_next = 0;
  const FrameStatus second_status = VerifyBoundedFrame<TaskFrame>(
      recording.data(), recording.size(), next_offset, &second, "SHRT",
      FrameMode::Sequential, Verifier::Options{}, &second_next);
  TASK_CHECK(second_status == FrameStatus::kOk);
  TASK_CHECK(second.start() == big.bytes.size());
  TASK_CHECK(second.frame_data() == recording.data() + big.bytes.size());
  TASK_CHECK(second.frame_length() == small.bytes.size());
  TASK_CHECK(second.next_offset() == recording_size);
  TASK_CHECK(second_next == recording_size);
  TASK_CHECK(std::memcmp(second.frame_data(), small.bytes.data(),
                          small.bytes.size()) == 0);
  TASK_CHECK(second.root()->value() == 7);
  TASK_CHECK(std::string(second.root()->name()->c_str()) == "x_0");

  // The first handle remains valid and still describes the first frame.
  TASK_CHECK(handle.valid());
  TASK_CHECK(handle.root()->value() == 101);
  TASK_CHECK(handle.next_offset() == big.bytes.size());
  return 0;
}

static int CaseNormalSequentialThreeFrames(void) {
  FrameFixture f0 = MakeFrame(11, "a", "F001", 1);
  FrameFixture f1 = MakeFrame(222, "medium-name", "F002", 1);
  FrameFixture f2 = MakeFrame(
      3333, "a-much-longer-name-for-size-variation", "F003", 2);
  const std::vector<const FrameFixture*> frames = {&f0, &f1, &f2};
  std::vector<uint8_t> recording = ConcatFrames(frames);

  size_t offset = 0;
  BorrowedFrame<TaskFrame> handle;
  for (size_t i = 0; i < frames.size(); ++i) {
    size_t next_offset = 0xDEADBEEFUL;
    const FrameStatus status = VerifyBoundedFrame<TaskFrame>(
        recording.data(), recording.size(), offset, &handle,
        frames[i]->id.c_str(), FrameMode::Sequential, Verifier::Options{},
        &next_offset);
    TASK_CHECK(status == FrameStatus::kOk);
    TASK_CHECK(handle.start() == offset);
    TASK_CHECK(handle.frame_length() == frames[i]->bytes.size());
    TASK_CHECK(handle.next_offset() == next_offset);
    TASK_CHECK(next_offset == offset + frames[i]->bytes.size());
    TASK_CHECK(std::memcmp(handle.frame_data(), frames[i]->bytes.data(),
                            frames[i]->bytes.size()) == 0);
    TASK_CHECK(handle.root()->value() == frames[i]->root_value);
    TASK_CHECK(std::string(handle.root()->name()->c_str()) ==
               frames[i]->root_name);
    const TaskFrame* generated =
        GetSizePrefixedRoot<TaskFrame>(recording.data() + offset);
    TASK_CHECK(generated == handle.root());
    TASK_CHECK(generated->value() == frames[i]->root_value);
    offset = next_offset;
  }
  TASK_CHECK(offset == recording.size());

  // Continuing past the last frame is a clean exhaustion: the out offset and
  // the previous handle are preserved.
  const BorrowedFrame<TaskFrame> old_handle = handle;
  size_t sentinel = 12345;
  const FrameStatus end_status = VerifyBoundedFrame<TaskFrame>(
      recording.data(), recording.size(), offset, &handle, "F001",
      FrameMode::Sequential, Verifier::Options{}, &sentinel);
  TASK_CHECK(end_status == FrameStatus::kExhausted);
  TASK_CHECK(sentinel == 12345);
  TASK_CHECK(old_handle.valid());
  TASK_CHECK(old_handle.root()->value() == 3333);
  TASK_CHECK(handle.valid());  // failed call did not overwrite the old handle
  TASK_CHECK(handle.root()->value() == 3333);
  TASK_CHECK(handle.start() == f0.bytes.size() + f1.bytes.size());
  return 0;
}

static int CaseNormalStrictAcceptsShorterView(void) {
  FrameFixture short_frame = MakeFrame(-5, "s", "SHRT", 1);
  FrameFixture big_frame = MakeFrame(999, "a-really-quite-long-name", "LONG", 3);
  TASK_CHECK(short_frame.bytes.size() < big_frame.bytes.size());

  // A view containing only the one shorter legal frame must pass strict mode.
  BorrowedFrame<TaskFrame> handle;
  const FrameStatus status = VerifyBoundedFrame<TaskFrame>(
      short_frame.bytes.data(), short_frame.bytes.size(), 0, &handle, "SHRT",
      FrameMode::StrictSingle);
  TASK_CHECK(status == FrameStatus::kOk);
  TASK_CHECK(handle.valid());
  TASK_CHECK(handle.start() == 0);
  TASK_CHECK(handle.frame_length() == short_frame.bytes.size());
  TASK_CHECK(handle.next_offset() == short_frame.bytes.size());
  TASK_CHECK(handle.root()->value() == -5);
  TASK_CHECK(std::string(handle.root()->name()->c_str()) == "s_0");
  return 0;
}

static int CaseNormalComputedSizeAndDepthOptions(void) {
  // Three differently sized frames verified with a tracking SizeVerifier:
  // each frame gets an independent computed-size count.
  FrameFixture a = MakeFrame(1, "aa", "SIZ1", 1);
  FrameFixture b = MakeFrame(2, "bbbbbbbbbb", "SIZ2", 2);
  FrameFixture c = MakeFrame(3, "cccccccccccccccccccc", "SIZ3", 4);
  const FrameFixture* fixtures[3] = {&a, &b, &c};
  size_t computed_sizes[3] = {0, 0, 0};
  for (int i = 0; i < 3; ++i) {
    BorrowedFrame<TaskFrame> handle;
    SizeVerifier::Options sized_options;
    size_t next_offset = 0;
    const FrameStatus status =
        VerifyBoundedFrame<TaskFrame, uoffset_t, /*TrackComputedSize=*/true>(
            fixtures[i]->bytes.data(), fixtures[i]->bytes.size(), 0, &handle,
            fixtures[i]->id.c_str(), FrameMode::StrictSingle, sized_options,
            &next_offset);
    TASK_CHECK(status == FrameStatus::kOk);
    TASK_CHECK(handle.computed_size() > 0);
    // The reported access high-water mark lands on the frame's inner length
    // for these tightly packed fixtures; it is reporting only.
    TASK_CHECK(handle.computed_size() == handle.buffer_length());
    TASK_CHECK(handle.computed_size() == fixtures[i]->inner_length());
    TASK_CHECK(handle.frame_length() == fixtures[i]->bytes.size());
    TASK_CHECK(next_offset == fixtures[i]->bytes.size());
    computed_sizes[i] = handle.computed_size();
  }
  TASK_CHECK(computed_sizes[0] < computed_sizes[1]);
  TASK_CHECK(computed_sizes[1] < computed_sizes[2]);

  // Depth limit: a 5-table chain exceeds max_depth=2.
  FrameFixture deep = MakeFrame(42, "deep", "DEEP", 5);
  BorrowedFrame<TaskFrame> handle;
  Verifier::Options tight_depth;
  tight_depth.max_depth = 2;
  FrameStatus status = VerifyBoundedFrame<TaskFrame>(
      deep.bytes.data(), deep.bytes.size(), 0, &handle, "DEEP",
      FrameMode::StrictSingle, tight_depth);
  TASK_CHECK(status == FrameStatus::kVerificationFailed);
  TASK_CHECK(!handle.valid());  // failure commits no handle

  // A fresh single-table frame under the same tight depth still verifies:
  // depth/table counters are per-frame (a new verifier per entry).
  FrameFixture shallow = MakeFrame(7, "sh", "SHAL", 1);
  status = VerifyBoundedFrame<TaskFrame>(
      shallow.bytes.data(), shallow.bytes.size(), 0, &handle, "SHAL",
      FrameMode::StrictSingle, tight_depth);
  TASK_CHECK(status == FrameStatus::kOk);
  TASK_CHECK(handle.root()->value() == 7);

  // Generous depth accepts the deep chain and every linked table is readable.
  Verifier::Options deep_options;
  deep_options.max_depth = 64;
  status = VerifyBoundedFrame<TaskFrame>(
      deep.bytes.data(), deep.bytes.size(), 0, &handle, "DEEP",
      FrameMode::StrictSingle, deep_options);
  TASK_CHECK(status == FrameStatus::kOk);
  int tables_seen = 0;
  for (const TaskFrame* node = handle.root(); node != nullptr;
       node = node->parent()) {
    ++tables_seen;
  }
  TASK_CHECK(tables_seen == 5);

  // Table-count budget is enforced independently as well.
  Verifier::Options few_tables;
  few_tables.max_tables = 2;
  status = VerifyBoundedFrame<TaskFrame>(
      deep.bytes.data(), deep.bytes.size(), 0, &handle, "DEEP",
      FrameMode::StrictSingle, few_tables);
  TASK_CHECK(status == FrameStatus::kVerificationFailed);
  // A later single-table frame under the same budget verifies: per-frame
  // counters do not carry over between entries.
  status = VerifyBoundedFrame<TaskFrame>(
      shallow.bytes.data(), shallow.bytes.size(), 0, &handle, "SHAL",
      FrameMode::StrictSingle, few_tables);
  TASK_CHECK(status == FrameStatus::kOk);
  TASK_CHECK(handle.root()->value() == 7);

  // Alignment and nested-buffer switches are explicit options and do not
  // break verification of an ordinary aligned frame when disabled.
  Verifier::Options no_alignment;
  no_alignment.check_alignment = false;
  status = VerifyBoundedFrame<TaskFrame>(
      shallow.bytes.data(), shallow.bytes.size(), 0, &handle, "SHAL",
      FrameMode::StrictSingle, no_alignment);
  TASK_CHECK(status == FrameStatus::kOk);
  return 0;
}

// ---------------------------------------------------------------------------
// boundary group: error classification, mode rejection and failure atomicity.
// ---------------------------------------------------------------------------

static int CaseBoundaryStatusClassification(void) {
  FrameFixture good = MakeFrame(42, "ok", "GOOD", 1);
  BorrowedFrame<TaskFrame> handle;
  size_t output_offset = 7;

  // Exhaustion at the exact end of the view.
  FrameStatus status = VerifyBoundedFrame<TaskFrame>(
      good.bytes.data(), good.bytes.size(), good.bytes.size(), &handle, "GOOD",
      FrameMode::Sequential, Verifier::Options{}, &output_offset);
  TASK_CHECK(status == FrameStatus::kExhausted);
  TASK_CHECK(output_offset == 7);
  TASK_CHECK(!handle.valid());

  // Offset beyond the view.
  status = VerifyBoundedFrame<TaskFrame>(
      good.bytes.data(), good.bytes.size(), good.bytes.size() + 1, &handle,
      "GOOD");
  TASK_CHECK(status == FrameStatus::kInvalidOffset);

  // Null view handling.
  status = VerifyBoundedFrame<TaskFrame>(nullptr, 0, 0, &handle);
  TASK_CHECK(status == FrameStatus::kExhausted);
  status = VerifyBoundedFrame<TaskFrame>(nullptr, 4, 0, &handle);
  TASK_CHECK(status == FrameStatus::kInvalidArgument);

  // Not enough bytes for a 32-bit prefix.
  const uint8_t tiny32[3] = {0x28, 0x00, 0x00};
  status = VerifyBoundedFrame<TaskFrame>(tiny32, sizeof(tiny32), 0, &handle,
                                         "GOOD");
  TASK_CHECK(status == FrameStatus::kPrefixTooShort);

  // Not enough bytes for a 64-bit prefix.
  const uint8_t tiny64[7] = {0};
  status = VerifyBoundedFrame<TaskFrame, uoffset64_t>(
      tiny64, sizeof(tiny64), 0, &handle, "GOOD");
  TASK_CHECK(status == FrameStatus::kPrefixTooShort);

  // 32-bit prefix declares a frame larger than the remaining input.
  std::vector<uint8_t> truncated32 = {0x00, 0x04, 0x00, 0x00,
                                       0xAA, 0xBB, 0xCC, 0xDD};  // prefix 1024
  status = VerifyBoundedFrame<TaskFrame>(truncated32.data(),
                                         truncated32.size(), 0, &handle, "GOOD");
  TASK_CHECK(status == FrameStatus::kFrameTruncated);

  // 64-bit prefix declares a frame larger than the remaining input.
  std::vector<uint8_t> truncated64(12, 0);
  WriteScalar<uoffset64_t>(truncated64.data(), static_cast<uoffset64_t>(1024));
  status = VerifyBoundedFrame<TaskFrame, uoffset64_t>(
      truncated64.data(), truncated64.size(), 0, &handle, "GOOD");
  TASK_CHECK(status == FrameStatus::kFrameTruncated);

  // 64-bit prefix that overflows the physical-length conversion.
  std::vector<uint8_t> overflow64(16, 0);
  WriteScalar<uoffset64_t>(overflow64.data(),
                            std::numeric_limits<uoffset64_t>::max());
  status = VerifyBoundedFrame<TaskFrame, uoffset64_t>(
      overflow64.data(), overflow64.size(), 0, &handle);
  TASK_CHECK(status == FrameStatus::kPrefixOverflow);

  // Size budget exceeded is classified before constructing the verifier, for
  // both tracking and non-tracking verifier templates.
  Verifier::Options budget;
  budget.max_size = 16;
  status = VerifyBoundedFrame<TaskFrame>(
      good.bytes.data(), good.bytes.size(), 0, &handle, "GOOD",
      FrameMode::Sequential, budget);
  TASK_CHECK(status == FrameStatus::kSizeBudgetExceeded);
  SizeVerifier::Options sized_budget;
  sized_budget.max_size = 16;
  status = VerifyBoundedFrame<TaskFrame, uoffset_t, true>(
      good.bytes.data(), good.bytes.size(), 0, &handle, "GOOD",
      FrameMode::Sequential, sized_budget);
  TASK_CHECK(status == FrameStatus::kSizeBudgetExceeded);

  // Identifier mismatch against an otherwise valid frame.
  FrameFixture other_id = MakeFrame(42, "ok", "DIFF", 1);
  status = VerifyBoundedFrame<TaskFrame>(other_id.bytes.data(),
                                        other_id.bytes.size(), 0, &handle,
                                        "GOOD");
  TASK_CHECK(status == FrameStatus::kIdentifierMismatch);
  status = VerifyBoundedFrame<TaskFrame>(other_id.bytes.data(),
                                        other_id.bytes.size(), 0, &handle,
                                        "DIFF");
  TASK_CHECK(status == FrameStatus::kOk);
  TASK_CHECK(handle.root()->value() == 42);

  // Corrupt an inner structural byte (root vtable offset); identifier still
  // matches so the failure is an inner verification error.
  std::vector<uint8_t> corrupted = good.bytes;
  CorruptRootVtableOffset(corrupted, 0);
  status = VerifyBoundedFrame<TaskFrame>(corrupted.data(), corrupted.size(), 0,
                                        &handle, "GOOD");
  TASK_CHECK(status == FrameStatus::kVerificationFailed);

  // Corrupting the prefix changes the declared framing and is reported as a
  // framing error rather than an inner verification error.
  std::vector<uint8_t> bad_prefix = good.bytes;
  bad_prefix[0] ^= 0xFF;
  status = VerifyBoundedFrame<TaskFrame>(bad_prefix.data(), bad_prefix.size(), 0,
                                        &handle, "GOOD");
  TASK_CHECK(status == FrameStatus::kFrameTruncated ||
             status == FrameStatus::kPrefixOverflow);

  // Status naming is available for reporting/diagnostics.
  TASK_CHECK(std::string(FrameStatusName(FrameStatus::kOk)) == "ok");
  TASK_CHECK(std::string(FrameStatusName(FrameStatus::kFrameTruncated)) ==
             "frame exceeds available input");
  return 0;
}

static int CaseBoundaryStrictTailAndFailedCommit(void) {
  FrameFixture frame0 = MakeFrame(100, "first-frame", "FR00", 1);
  FrameFixture frame1 = MakeFrame(200, "second-benign", "FR01", 1);
  std::vector<uint8_t> stream;
  stream.insert(stream.end(), frame0.bytes.begin(), frame0.bytes.end());
  stream.insert(stream.end(), frame1.bytes.begin(), frame1.bytes.end());

  // Strict mode rejects an extra trailing independent frame.
  BorrowedFrame<TaskFrame> handle;
  FrameStatus status = VerifyBoundedFrame<TaskFrame>(
      stream.data(), stream.size(), 0, &handle, "FR00",
      FrameMode::StrictSingle);
  TASK_CHECK(status == FrameStatus::kTrailingData);
  TASK_CHECK(!handle.valid());

  // Strict mode accepts the exact single-frame view.
  status = VerifyBoundedFrame<TaskFrame>(frame0.bytes.data(),
                                         frame0.bytes.size(), 0, &handle,
                                         "FR00", FrameMode::StrictSingle);
  TASK_CHECK(status == FrameStatus::kOk);
  TASK_CHECK(handle.root()->value() == 100);

  // Sequential mode commits frame0 and reports the next offset.
  size_t cursor = 0;
  size_t next_offset = 0;
  status = VerifyBoundedFrame<TaskFrame>(
      stream.data(), stream.size(), cursor, &handle, "FR00",
      FrameMode::Sequential, Verifier::Options{}, &next_offset);
  TASK_CHECK(status == FrameStatus::kOk);
  TASK_CHECK(next_offset == frame0.bytes.size());
  cursor = next_offset;
  const size_t old_start = handle.start();
  const size_t old_length = handle.frame_length();
  const int32_t old_value = handle.root()->value();

  // Corrupt frame1 in a separate copy; frame0's bytes are untouched.
  std::vector<uint8_t> bad_stream = stream;
  CorruptRootVtableOffset(bad_stream, cursor);

  // The corruption lives entirely inside frame1: sequential verification of
  // frame0 on the same recording view must still succeed and read frame0,
  // proving the bounded verifier never reads into the following frame.
  BorrowedFrame<TaskFrame> isolated;
  size_t isolated_next = 0;
  status = VerifyBoundedFrame<TaskFrame>(
      bad_stream.data(), bad_stream.size(), 0, &isolated, "FR00",
      FrameMode::Sequential, Verifier::Options{}, &isolated_next);
  TASK_CHECK(status == FrameStatus::kOk);
  TASK_CHECK(isolated.root()->value() == 100);
  TASK_CHECK(isolated.next_offset() == frame0.bytes.size());
  TASK_CHECK(isolated_next == frame0.bytes.size());

  // Reuse the SAME old handle and output offset for the failing attempt.
  const BorrowedFrame<TaskFrame> old_handle_copy = handle;
  const size_t saved_next = next_offset;
  status = VerifyBoundedFrame<TaskFrame>(
      bad_stream.data(), bad_stream.size(), cursor, &handle, "FR01",
      FrameMode::Sequential, Verifier::Options{}, &next_offset);
  TASK_CHECK(status == FrameStatus::kVerificationFailed);
  // Output offset is unchanged.
  TASK_CHECK(next_offset == saved_next);
  // The old handle was not overwritten and still corresponds to frame0.
  TASK_CHECK(handle.valid());
  TASK_CHECK(handle.start() == old_start);
  TASK_CHECK(handle.frame_length() == old_length);
  TASK_CHECK(handle.next_offset() == old_start + old_length);
  TASK_CHECK(handle.root()->value() == old_value);
  TASK_CHECK(std::string(handle.root()->name()->c_str()) == "first-frame_0");
  TASK_CHECK(handle.frame_data() == stream.data());
  TASK_CHECK(old_handle_copy.valid());
  TASK_CHECK(old_handle_copy.root()->value() == 100);
  TASK_CHECK(old_handle_copy.frame_length() == frame0.bytes.size());

  // The stateful cursor gives the same atomic commit guarantee. A recording
  // of same-identifier frames is walked, then a corrupted second frame fails
  // without advancing the cursor or replacing the last good handle.
  FrameFixture cur0 = MakeFrame(111, "cursor-zero", "CUR1", 1);
  FrameFixture cur1 = MakeFrame(222, "cursor-one", "CUR1", 1);
  std::vector<uint8_t> cursor_stream;
  cursor_stream.insert(cursor_stream.end(), cur0.bytes.begin(),
                      cur0.bytes.end());
  cursor_stream.insert(cursor_stream.end(), cur1.bytes.begin(),
                      cur1.bytes.end());
  std::vector<uint8_t> bad_cursor_stream = cursor_stream;
  CorruptRootVtableOffset(bad_cursor_stream, cur0.bytes.size());

  FrameCursor<TaskFrame> good_cursor(cursor_stream.data(),
                                     cursor_stream.size(), "CUR1");
  TASK_CHECK(good_cursor.Next() == FrameStatus::kOk);
  TASK_CHECK(good_cursor.offset() == cur0.bytes.size());
  TASK_CHECK(good_cursor.frame().root()->value() == 111);

  FrameCursor<TaskFrame> bad_cursor(bad_cursor_stream.data(),
                                    bad_cursor_stream.size(), "CUR1");
  TASK_CHECK(bad_cursor.Next() == FrameStatus::kOk);
  TASK_CHECK(bad_cursor.offset() == cur0.bytes.size());
  TASK_CHECK(bad_cursor.frame().root()->value() == 111);
  TASK_CHECK(bad_cursor.Next() == FrameStatus::kVerificationFailed);
  TASK_CHECK(bad_cursor.last_status() == FrameStatus::kVerificationFailed);
  TASK_CHECK(bad_cursor.offset() == cur0.bytes.size());
  TASK_CHECK(bad_cursor.frame().valid());
  TASK_CHECK(bad_cursor.frame().start() == 0);
  TASK_CHECK(bad_cursor.frame().frame_length() == cur0.bytes.size());
  TASK_CHECK(bad_cursor.frame().root()->value() == 111);

  // The intact stream can still be walked to the end.
  FrameCursor<TaskFrame> walking(cursor_stream.data(), cursor_stream.size(),
                                 "CUR1");
  TASK_CHECK(walking.Next() == FrameStatus::kOk);
  TASK_CHECK(walking.frame().root()->value() == 111);
  TASK_CHECK(walking.Next() == FrameStatus::kOk);
  TASK_CHECK(walking.frame().root()->value() == 222);
  TASK_CHECK(walking.offset() == cursor_stream.size());
  TASK_CHECK(walking.Next() == FrameStatus::kExhausted);
  TASK_CHECK(walking.at_end());
  return 0;
}

// ---------------------------------------------------------------------------
// compatibility group: real generated types, prefix widths and the unchanged
// legacy entry point.
// ---------------------------------------------------------------------------

static int CaseCompatibilityMonsterGenerated(void) {
  using MyGame::Example::Monster;
  const char* monster_id = MyGame::Example::MonsterIdentifier();
  TASK_CHECK(std::string(monster_id) == "MONS");

  // A valid non-prefixed nested monster buffer.
  FlatBufferBuilder nested_builder;
  const auto nested_name = nested_builder.CreateString("Nested");
  MyGame::Example::MonsterBuilder nested_mb(nested_builder);
  nested_mb.add_name(nested_name);
  nested_mb.add_hp(9);
  const auto nested_root = nested_mb.Finish();
  FinishMonsterBuffer(nested_builder, nested_root);
  std::vector<uint8_t> nested_bytes(
      nested_builder.GetBufferPointer(),
      nested_builder.GetBufferPointer() + nested_builder.GetSize());

  FlatBufferBuilder builder;
  const auto name = builder.CreateString("CompatMonster");
  const auto nested_offset =
      builder.CreateVector(nested_bytes.data(), nested_bytes.size());
  MyGame::Example::MonsterBuilder mb(builder);
  mb.add_name(name);
  mb.add_hp(1234);
  mb.add_testnestedflatbuffer(nested_offset);
  const auto root = mb.Finish();
  builder.FinishSizePrefixed(root, monster_id);
  std::vector<uint8_t> frame(builder.GetBufferPointer(),
                             builder.GetBufferPointer() + builder.GetSize());

  // New bounded entry with the real generated type.
  BorrowedFrame<Monster> handle;
  FrameStatus status = VerifyBoundedFrame<Monster>(
      frame.data(), frame.size(), 0, &handle, monster_id,
      FrameMode::StrictSingle);
  TASK_CHECK(status == FrameStatus::kOk);
  TASK_CHECK(handle.valid());
  TASK_CHECK(handle.frame_length() == frame.size());
  TASK_CHECK(handle.root() != nullptr);
  TASK_CHECK(handle.root()->hp() == 1234);
  TASK_CHECK(handle.root()->name() != nullptr);
  TASK_CHECK(std::string(handle.root()->name()->c_str()) == "CompatMonster");

  // Fixed generated read path yields the same typed view.
  const Monster* generated = GetSizePrefixedRoot<Monster>(frame.data());
  TASK_CHECK(generated == handle.root());
  TASK_CHECK(generated->hp() == 1234);
  TASK_CHECK(std::string(generated->name()->c_str()) == "CompatMonster");

  // The old VerifySizePrefixedBuffer entry is unchanged and still accepts the
  // same frame through both the verifier method and the generated helper.
  Verifier legacy(frame.data(), frame.size());
  TASK_CHECK(legacy.VerifySizePrefixedBuffer<Monster>(monster_id));
  TASK_CHECK(MyGame::Example::VerifySizePrefixedMonsterBuffer(legacy));

  // An outer monster carrying an invalid nested buffer fails by default
  // (nested verification enabled), but passes when nested verification is
  // explicitly opted out via the options handed to the bounded entry.
  std::vector<uint8_t> bad_nested(16, 0);  // root offset zero -> invalid
  FlatBufferBuilder bad_builder;
  const auto bad_name = bad_builder.CreateString("BadNested");
  const auto bad_nested_offset =
      bad_builder.CreateVector(bad_nested.data(), bad_nested.size());
  MyGame::Example::MonsterBuilder bad_mb(bad_builder);
  bad_mb.add_name(bad_name);
  bad_mb.add_hp(1);
  bad_mb.add_testnestedflatbuffer(bad_nested_offset);
  const auto bad_root = bad_mb.Finish();
  bad_builder.FinishSizePrefixed(bad_root, monster_id);
  std::vector<uint8_t> bad_frame(
      bad_builder.GetBufferPointer(),
      bad_builder.GetBufferPointer() + bad_builder.GetSize());

  BorrowedFrame<Monster> bad_handle;
  Verifier::Options nested_enabled;  // check_nested_flatbuffers defaults true
  status = VerifyBoundedFrame<Monster>(
      bad_frame.data(), bad_frame.size(), 0, &bad_handle, monster_id,
      FrameMode::StrictSingle, nested_enabled);
  TASK_CHECK(status == FrameStatus::kVerificationFailed);

  Verifier::Options nested_disabled;
  nested_disabled.check_nested_flatbuffers = false;
  status = VerifyBoundedFrame<Monster>(
      bad_frame.data(), bad_frame.size(), 0, &bad_handle, monster_id,
      FrameMode::StrictSingle, nested_disabled);
  TASK_CHECK(status == FrameStatus::kOk);
  TASK_CHECK(bad_handle.root()->hp() == 1);
  TASK_CHECK(std::string(bad_handle.root()->name()->c_str()) == "BadNested");
  return 0;
}

static int CaseCompatibilityPrefixWidthsAndLegacy(void) {
  FrameFixture frame = MakeFrame(-321, "prefix-width-check", "PFX3", 2);

  // 32-bit prefix through the new entry.
  BorrowedFrame<TaskFrame> handle;
  FrameStatus status = VerifyBoundedFrame<TaskFrame, uoffset_t>(
      frame.bytes.data(), frame.bytes.size(), 0, &handle, "PFX3",
      FrameMode::StrictSingle);
  TASK_CHECK(status == FrameStatus::kOk);
  TASK_CHECK(handle.prefix_size() == sizeof(uoffset_t));
  TASK_CHECK(handle.frame_length() == frame.bytes.size());
  TASK_CHECK(handle.root()->value() == frame.root_value);
  TASK_CHECK(std::string(handle.root()->name()->c_str()) == frame.root_name);

  // Legacy 32-bit entry unchanged.
  Verifier legacy32(frame.bytes.data(), frame.bytes.size());
  TASK_CHECK(legacy32.VerifySizePrefixedBuffer<TaskFrame>("PFX3"));

  // Equivalent frame with a 64-bit prefix.
  std::vector<uint8_t> frame64 = ReframeWithPrefix64(frame.bytes);
  TASK_CHECK(frame64.size() == frame.inner_length() + sizeof(uoffset64_t));
  BorrowedFrame<TaskFrame> handle64;
  status = VerifyBoundedFrame<TaskFrame, uoffset64_t>(
      frame64.data(), frame64.size(), 0, &handle64, "PFX3",
      FrameMode::StrictSingle);
  TASK_CHECK(status == FrameStatus::kOk);
  TASK_CHECK(handle64.prefix_size() == sizeof(uoffset64_t));
  TASK_CHECK(handle64.start() == 0);
  TASK_CHECK(handle64.frame_length() == frame64.size());
  TASK_CHECK(handle64.next_offset() == frame64.size());
  TASK_CHECK(handle64.buffer_length() == frame.inner_length());
  TASK_CHECK(handle64.root()->value() == frame.root_value);
  TASK_CHECK(std::string(handle64.root()->name()->c_str()) == frame.root_name);

  // Fixed generated read path with the explicit 64-bit prefix width.
  const TaskFrame* generated64 =
      GetSizePrefixedRoot<TaskFrame, uoffset64_t>(frame64.data());
  TASK_CHECK(generated64 == handle64.root());
  TASK_CHECK(generated64->value() == frame.root_value);
  TASK_CHECK(generated64->parent() != nullptr);  // chain of two tables

  // Legacy entry also keeps accepting the 64-bit prefix template argument.
  Verifier legacy64(frame64.data(), frame64.size());
  const bool legacy64_ok =
      legacy64.VerifySizePrefixedBuffer<TaskFrame, uoffset64_t>("PFX3");
  TASK_CHECK(legacy64_ok);

  // A 64-bit-prefixed frame located after a 32-bit-prefixed frame in one
  // recording is reached via the reported offset without cross-frame reads.
  FrameFixture preceding = MakeFrame(1, "pre", "PRE1", 1);
  std::vector<uint8_t> recording;
  recording.insert(recording.end(), preceding.bytes.begin(),
                   preceding.bytes.end());
  const size_t frame64_offset = recording.size();
  recording.insert(recording.end(), frame64.begin(), frame64.end());

  BorrowedFrame<TaskFrame> first;
  status = VerifyBoundedFrame<TaskFrame>(
      recording.data(), recording.size(), 0, &first, "PRE1",
      FrameMode::Sequential);
  TASK_CHECK(status == FrameStatus::kOk);
  TASK_CHECK(first.frame_length() == preceding.bytes.size());
  TASK_CHECK(first.next_offset() == frame64_offset);

  BorrowedFrame<TaskFrame> second64;
  size_t next_offset = 0;
  status = VerifyBoundedFrame<TaskFrame, uoffset64_t>(
      recording.data(), recording.size(), frame64_offset, &second64, "PFX3",
      FrameMode::Sequential, Verifier::Options{}, &next_offset);
  TASK_CHECK(status == FrameStatus::kOk);
  TASK_CHECK(second64.start() == frame64_offset);
  TASK_CHECK(second64.frame_data() == recording.data() + frame64_offset);
  TASK_CHECK(second64.frame_length() == frame64.size());
  TASK_CHECK(second64.next_offset() == recording.size());
  TASK_CHECK(next_offset == recording.size());
  TASK_CHECK(second64.root()->value() == frame.root_value);
  TASK_CHECK(std::memcmp(second64.frame_data(), frame64.data(),
                          frame64.size()) == 0);
  return 0;
}

// ---------------------------------------------------------------------------
// Case registration consumed by task_review/driver.c.
// ---------------------------------------------------------------------------
const struct task_case task_cases[] = {
    {"normal", "bounded_frame_fields_and_physical_interval",
     CaseNormalFieldsAndInterval},
    {"normal", "sequential_three_frames", CaseNormalSequentialThreeFrames},
    {"normal", "strict_mode_accepts_shorter_single_frame_view",
     CaseNormalStrictAcceptsShorterView},
    {"normal", "computed_size_and_depth_table_options",
     CaseNormalComputedSizeAndDepthOptions},
    {"boundary", "status_classification_exhaustion_truncation_budget",
     CaseBoundaryStatusClassification},
    {"boundary", "strict_tail_rejection_and_failed_commit_preserves_handle",
     CaseBoundaryStrictTailAndFailedCommit},
    {"compatibility", "real_generated_monster_and_nested_options",
     CaseCompatibilityMonsterGenerated},
    {"compatibility", "32_and_64_bit_prefixes_and_legacy_api",
     CaseCompatibilityPrefixWidthsAndLegacy},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
