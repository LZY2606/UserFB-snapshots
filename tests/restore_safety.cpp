/**
 * Regression tests for the checked robin-map restore entry point
 * (`tsl::restore::restore_checked` in <tsl/robin_restore.h>).
 *
 * The normal layouts are produced with the in-repository `serialize`
 * protocol through a raw byte codec (the same encoding as the repository
 * baseline smoke). The controlled malformed scenarios are served by
 * `FixedRecordSource`, a test-only sequential source that only provides a
 * fixed canned record sequence with injectable EOF / I/O / discontinuity
 * behaviour. Every malformed input is bounded by the library; no file that
 * could corrupt memory is generated.
 *
 * Registration follows task_support/README.md: `task_cases` and
 * `task_case_count` are defined here and the shared driver in
 * task_support/driver.c provides `main`.
 */
#include "task_support/check.h"

#include <tsl/robin_growth_policy.h>
#include <tsl/robin_map.h>
#include <tsl/robin_restore.h>

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using tsl::restore::RestoreBudget;
using tsl::restore::RestoreCode;
using tsl::restore::RestoreMode;
using tsl::restore::RestoreResult;
using tsl::restore::RestoreSource;
using tsl::restore::SourceStatus;
using tsl::restore::RecordReader;
using tsl::restore::DecodedValue;

constexpr std::size_t kHeaderSize = 8 + 2 + 8 + 8 + 4 + 4;  // 34 bytes
constexpr std::size_t kNoBucket = static_cast<std::size_t>(-1);

/* ------------------------------------------------------------------ */
/* Codec that produces the real serialize() wire layout in memory.     */
/* ------------------------------------------------------------------ */

struct NormalSerializer {
  std::string bytes;

  template <class T,
            typename std::enable_if<std::is_arithmetic<T>::value>::type* =
                nullptr>
  void operator()(const T& value) {
    bytes.append(reinterpret_cast<const char*>(&value), sizeof(T));
  }

  void operator()(const std::pair<int, int>& p) {
    (*this)(p.first);
    (*this)(p.second);
  }

  void operator()(const std::pair<std::string, int>& p) {
    const std::uint64_t length = static_cast<std::uint64_t>(p.first.size());
    (*this)(length);
    bytes.append(p.first);
    (*this)(p.second);
  }
};

template <class Map>
std::string serialize_normal(const Map& map) {
  NormalSerializer serializer;
  map.serialize(serializer);
  return serializer.bytes;
}

/* ------------------------------------------------------------------ */
/* Small native-endian byte builder for hand-crafted fixed records.    */
/* ------------------------------------------------------------------ */

struct ByteBuilder {
  std::vector<std::uint8_t> data;

  void append_raw(const void* pointer, std::size_t length) {
    const auto* bytes = static_cast<const std::uint8_t*>(pointer);
    data.insert(data.end(), bytes, bytes + length);
  }

  template <class T>
  void put(const T& value) {
    static_assert(std::is_trivially_copyable<T>::value, "");
    append_raw(std::addressof(value), sizeof(T));
  }

  void u64(std::uint64_t value) { put(value); }
  void i16(std::int16_t value) { put(value); }
  void u32(std::uint32_t value) { put(value); }
  void f32(float value) { put(value); }
  void pair_ii(int key, int mapped) {
    put(key);
    put(mapped);
  }

  std::vector<std::uint8_t> as_vector() const { return data; }
};

void put_header(ByteBuilder& builder, std::uint64_t version = 1,
                 std::int16_t hash_flag = 0, std::uint64_t nb_elements = 0,
                 std::uint64_t bucket_count = 0,
                 float min_load_factor = 0.0f,
                 float max_load_factor = 0.5f) {
  builder.u64(version);
  builder.i16(hash_flag);
  builder.u64(nb_elements);
  builder.u64(bucket_count);
  builder.f32(min_load_factor);
  builder.f32(max_load_factor);
}

/*
 * Fixed three-occupied-record layout over four buckets:
 *   header(34) | b0 occ dist=0 pair(101,1010) [10]
 *              | b1 empty marker [-1]          [2]
 *              | b2 occ dist=0 pair(202,2020) [10]
 *              | b3 occ dist=0 pair(303,3030) [10]
 * Total 66 bytes; record b2 starts at displacement 46, its value
 * payload starts at 48.
 */
std::vector<std::uint8_t> fixed_three_occupied_blob() {
  ByteBuilder builder;
  put_header(builder, 1, 0, 3, 4);
  builder.i16(0);
  builder.pair_ii(101, 1010);
  builder.i16(-1);
  builder.i16(0);
  builder.pair_ii(202, 2020);
  builder.i16(0);
  builder.pair_ii(303, 3030);
  return builder.as_vector();
}

/* Header claims three elements but only two occupied records exist. */
std::vector<std::uint8_t> count_mismatch_blob() {
  ByteBuilder builder;
  put_header(builder, 1, 0, 3, 4);
  builder.i16(0);
  builder.pair_ii(1, 10);
  builder.i16(-1);
  builder.i16(0);
  builder.pair_ii(2, 20);
  builder.i16(-1);
  return builder.as_vector();
}

/* Header claims two elements but three occupied records exist. */
std::vector<std::uint8_t> count_mismatch_reverse_blob() {
  ByteBuilder builder;
  put_header(builder, 1, 0, 2, 4);
  builder.i16(0);
  builder.pair_ii(101, 1010);
  builder.i16(-1);
  builder.i16(0);
  builder.pair_ii(202, 2020);
  builder.i16(0);
  builder.pair_ii(303, 3030);
  return builder.as_vector();
}

/* Two records carrying the same logical key in different buckets. */
std::vector<std::uint8_t> duplicate_key_blob() {
  ByteBuilder builder;
  put_header(builder, 1, 0, 2, 2);
  builder.i16(0);
  builder.pair_ii(42, 420);  // bucket 0, record starts at 34
  builder.i16(0);
  builder.pair_ii(42, 421);  // bucket 1, record starts at 44
  return builder.as_vector();
}

/* An illegal negative distance marker (-2) in the first record. */
std::vector<std::uint8_t> bad_marker_blob() {
  ByteBuilder builder;
  put_header(builder, 1, 0, 1, 2);
  builder.i16(static_cast<std::int16_t>(-2));
  builder.i16(-1);
  return builder.as_vector();
}

/* Header only with an absurd declared bucket count (temp-budget control). */
std::vector<std::uint8_t> huge_bucket_count_blob() {
  ByteBuilder builder;
  put_header(builder, 1, 0, 0, std::uint64_t(1) << 40);
  return builder.as_vector();
}

/* ------------------------------------------------------------------ */
/* Test-only sequential source serving fixed records with faults.     */
/* ------------------------------------------------------------------ */

class FixedRecordSource : public RestoreSource {
 public:
  std::vector<std::uint8_t> data;
  std::size_t pos = 0;
  std::size_t io_error_at = kNoBucket;
  std::size_t discontinuous_at = kNoBucket;
  bool throw_io = false;

  explicit FixedRecordSource(std::vector<std::uint8_t> bytes = {})
      : data(std::move(bytes)) {}

  std::size_t range_size() const noexcept override { return data.size(); }

  std::size_t position() const noexcept override { return pos; }

  SourceStatus read(std::uint8_t* dst, std::size_t n) override {
    if (throw_io) {
      throw std::runtime_error("FixedRecordSource: simulated I/O failure");
    }
    if (pos >= io_error_at) {
      return SourceStatus::IoError;
    }
    if (pos >= discontinuous_at) {
      return SourceStatus::Discontinuous;
    }
    if (n > data.size() - pos) {
      return SourceStatus::End;
    }

    std::memcpy(dst, data.data() + pos, n);
    pos += n;
    return SourceStatus::Ok;
  }
};

/* ------------------------------------------------------------------ */
/* Decoders used by the cases.                                        */
/* ------------------------------------------------------------------ */

using IntPair = std::pair<int, int>;

struct RecordingIntDecoder {
  std::vector<std::size_t> payload_start_offsets;
  std::vector<std::size_t> consumed;
  std::vector<IntPair> values;

  tsl::restore::DecodedValue<IntPair> operator()(RecordReader& reader) {
    payload_start_offsets.push_back(reader.offset());
    IntPair value{};
    const bool first_ok = reader.read_trivial(value.first);
    const bool second_ok = reader.read_trivial(value.second);
    (void)first_ok;
    (void)second_ok;
    consumed.push_back(reader.bytes_read());
    values.push_back(value);
    return DecodedValue<IntPair>{std::move(value), reader.bytes_read()};
  }
};

struct ReportedConsumptionDecoder {
  std::size_t reported;

  explicit ReportedConsumptionDecoder(std::size_t reported_bytes)
      : reported(reported_bytes) {}

  tsl::restore::DecodedValue<IntPair> operator()(RecordReader& reader) {
    IntPair value{};
    reader.read_trivial(value.first);
    reader.read_trivial(value.second);
    return DecodedValue<IntPair>{std::move(value), reported};
  }
};

struct OverreadDecoder {
  bool called = false;

  tsl::restore::DecodedValue<IntPair> operator()(RecordReader& reader) {
    called = true;
    std::vector<std::uint8_t> oversized(4096);
    const bool read_ok = reader.read_bytes(oversized.data(), oversized.size());
    (void)read_ok;
    return DecodedValue<IntPair>{IntPair{0, 0}, reader.bytes_read()};
  }
};

struct StringPairDecoder {
  using Value = std::pair<std::string, int>;

  tsl::restore::DecodedValue<Value> operator()(RecordReader& reader) {
    std::uint64_t length = 0;
    if (!reader.read_trivial(length)) {
      return DecodedValue<Value>{Value{}, reader.bytes_read()};
    }

    std::string key(static_cast<std::size_t>(length), '\0');
    if (length != 0 &&
        !reader.read_bytes(reinterpret_cast<std::uint8_t*>(&key[0]),
                           static_cast<std::size_t>(length))) {
      return DecodedValue<Value>{Value{std::move(key), 0},
                                 reader.bytes_read()};
    }

    int mapped = 0;
    if (!reader.read_trivial(mapped)) {
      return DecodedValue<Value>{Value{std::move(key), 0},
                                 reader.bytes_read()};
    }

    return DecodedValue<Value>{Value{std::move(key), mapped},
                               reader.bytes_read()};
  }
};

using IntMap = tsl::robin_map<int, int>;
using StoredHashIntMap =
    tsl::robin_map<int, int, std::hash<int>, std::equal_to<int>,
                   std::allocator<std::pair<int, int>>, true>;
using PrimeIntMap =
    tsl::robin_map<int, int, std::hash<int>, std::equal_to<int>,
                   std::allocator<std::pair<int, int>>, false,
                   tsl::rh::prime_growth_policy>;

const std::string& normal_int_blob() {
  static const std::string blob =
      serialize_normal(IntMap{{1, 2}, {3, 4}});
  return blob;
}

IntMap expected_normal_int_map() {
  return IntMap{{1, 2}, {3, 4}};
}

}  // namespace

/* ================================================================== */
/* Group: layout                                                      */
/* ================================================================== */

static int case_layout_normal_roundtrip(void) {
  IntMap source;
  for (int i = 0; i < 12; ++i) {
    source.insert({i * 7 + 1, i});
  }
  source.erase(3 * 7 + 1);  // remove key 22 to exercise backward shift
  source.insert({1000, 42});

  const std::string blob = serialize_normal(source);
  TASK_CHECK(blob.size() > kHeaderSize);

  tsl::restore::MemoryRestoreSource source_view(blob);
  tsl::restore::RawPairDecoder<int, int> decoder;
  IntMap target;
  const RestoreResult result =
      tsl::restore::restore_checked(target, source_view, decoder);

  TASK_CHECK(result.code == RestoreCode::Ok);
  TASK_CHECK(static_cast<bool>(result));
  TASK_CHECK(target.size() == source.size());
  TASK_CHECK(target.bucket_count() == source.bucket_count());
  TASK_CHECK(target == source);
  TASK_CHECK(result.bytes_read == blob.size());
  TASK_CHECK(result.buckets_seen == source.bucket_count());
  TASK_CHECK(result.elements_decoded == source.size());
  TASK_CHECK(target.find(22) == target.end());
  TASK_CHECK(target.at(1000) == 42);

  // An empty serialized map is a valid empty restore.
  IntMap empty_source;
  const std::string empty_blob = serialize_normal(empty_source);
  TASK_CHECK(empty_blob.size() == kHeaderSize);

  tsl::restore::MemoryRestoreSource empty_view(empty_blob);
  IntMap empty_target;
  const RestoreResult empty_result =
      tsl::restore::restore_checked(empty_target, empty_view, decoder);
  TASK_CHECK(empty_result.code == RestoreCode::Ok);
  TASK_CHECK(empty_target.empty());
  TASK_CHECK(empty_target.bucket_count() == 0);
  TASK_CHECK(empty_result.elements_decoded == 0);
  TASK_CHECK(empty_result.buckets_seen == 0);

  return 0;
}

static int case_layout_hash_validation(void) {
  // Explicit StoreHash=true layout: the on-disk records carry u32 hashes.
  StoredHashIntMap source{{10, 20}};
  const std::string blob = serialize_normal(source);
  TASK_CHECK(blob.size() == 50);  // 34 header + (2 dist + 4 hash + 8 pair) + 2 empty

  {
    tsl::restore::MemoryRestoreSource view(blob);
    tsl::restore::RawPairDecoder<int, int> decoder;
    StoredHashIntMap target;
    const RestoreResult result =
        tsl::restore::restore_checked(target, view, decoder);
    TASK_CHECK(result.code == RestoreCode::Ok);
    TASK_CHECK(target == source);
  }

  // Tamper the first stored truncated hash (bucket 0 hash at displacement 36).
  {
    std::vector<std::uint8_t> tampered(blob.data(), blob.data() + blob.size());
    tampered[36] = static_cast<std::uint8_t>(tampered[36] ^ 0xFF);

    tsl::restore::MemoryRestoreSource view(tampered.data(), tampered.size());
    tsl::restore::RawPairDecoder<int, int> decoder;
    StoredHashIntMap target;
    const RestoreResult result =
        tsl::restore::restore_checked(target, view, decoder);

    TASK_CHECK(result.code == RestoreCode::LayoutMismatch);
    TASK_CHECK(result.bucket == 0);
    TASK_CHECK(result.offset == 34);
    TASK_CHECK(target.empty());
  }

  // String keys use variable-length value encoding and the library's
  // auto-stored truncated hash (the two bucket-entry sizes coincide).
  {
    tsl::robin_map<std::string, int> string_source;
    string_source.insert({"alpha", 1});
    string_source.insert({"beta", 2});
    const std::string string_blob = serialize_normal(string_source);

    tsl::restore::MemoryRestoreSource view(string_blob);
    StringPairDecoder decoder;
    tsl::robin_map<std::string, int> target;
    const RestoreResult result =
        tsl::restore::restore_checked(target, view, decoder);
    TASK_CHECK(result.code == RestoreCode::Ok);
    TASK_CHECK(target.size() == 2);
    TASK_CHECK(target.at("alpha") == 1);
    TASK_CHECK(target.at("beta") == 2);
    TASK_CHECK(target == string_source);
  }

  // Tamper the auto-stored hash of the single "alpha" record (offset 36).
  {
    tsl::robin_map<std::string, int> string_source;
    string_source.insert({"alpha", 1});
    const std::string string_blob = serialize_normal(string_source);
    std::vector<std::uint8_t> tampered(string_blob.data(),
                                       string_blob.data() + string_blob.size());
    tampered[36] = static_cast<std::uint8_t>(tampered[36] ^ 0x01);

    tsl::restore::MemoryRestoreSource view(tampered.data(), tampered.size());
    StringPairDecoder decoder;
    tsl::robin_map<std::string, int> target;
    const RestoreResult result =
        tsl::restore::restore_checked(target, view, decoder);
    TASK_CHECK(result.code == RestoreCode::LayoutMismatch);
    TASK_CHECK(result.bucket == 0);
    TASK_CHECK(target.empty());
  }

  return 0;
}

static int case_layout_distance_and_position_tamper(void) {
  const std::string blob = normal_int_blob();
  TASK_CHECK(blob.size() == 58);

  // Bucket 1 holds key 1 with declared distance 0 at record offset 36.
  // Change the distance to 5: advancing 5 probe steps from the current
  // policy ideal bucket (1) lands on bucket 2, not bucket 1.
  {
    std::vector<std::uint8_t> tampered(blob.data(), blob.data() + blob.size());
    tampered[36] = 0x05;

    tsl::restore::MemoryRestoreSource view(tampered.data(), tampered.size());
    tsl::restore::RawPairDecoder<int, int> decoder;
    IntMap target;
    const RestoreResult result =
        tsl::restore::restore_checked(target, view, decoder);

    TASK_CHECK(result.code == RestoreCode::LayoutMismatch);
    TASK_CHECK(result.bucket == 1);
    TASK_CHECK(result.offset == 36);
    TASK_CHECK(target.empty());
  }

  // A distance above the protocol limit (8193) is an illegal record.
  {
    std::vector<std::uint8_t> tampered(blob.data(), blob.data() + blob.size());
    tampered[36] = 0x01;  // 8193 as little-endian int16: 0x2001
    tampered[37] = 0x20;

    tsl::restore::MemoryRestoreSource view(tampered.data(), tampered.size());
    tsl::restore::RawPairDecoder<int, int> decoder;
    IntMap target;
    const RestoreResult result =
        tsl::restore::restore_checked(target, view, decoder);

    TASK_CHECK(result.code == RestoreCode::InvalidRecord);
    TASK_CHECK(result.bucket == 1);
    TASK_CHECK(result.offset == 36);
    TASK_CHECK(target.empty());
  }

  // A bad protocol version is an illegal header at displacement 0.
  {
    std::vector<std::uint8_t> bad_version(blob.data(), blob.data() + blob.size());
    bad_version[0] = 2;

    tsl::restore::MemoryRestoreSource view(bad_version.data(),
                                           bad_version.size());
    tsl::restore::RawPairDecoder<int, int> decoder;
    IntMap target;
    const RestoreResult result =
        tsl::restore::restore_checked(target, view, decoder);
    TASK_CHECK(result.code == RestoreCode::InvalidHeader);
    TASK_CHECK(result.offset == 0);
    TASK_CHECK(target.empty());
  }

  return 0;
}

static int case_layout_policy_drift_and_duplicates(void) {
  const std::string blob = normal_int_blob();  // power-of-two policy, bc=4

  // Layout-preserving restore into a prime-growth-policy map must reject:
  // the prime policy rounds declared count 4 up to 5.
  {
    tsl::restore::MemoryRestoreSource view(blob);
    tsl::restore::RawPairDecoder<int, int> decoder;
    PrimeIntMap target;
    const RestoreResult result = tsl::restore::restore_checked(
        target, view, decoder, RestoreBudget::unlimited(),
        RestoreMode::LayoutPreserving);

    TASK_CHECK(result.code == RestoreCode::LayoutMismatch);
    TASK_CHECK(result.offset == 18);  // offset of the bucket_count field
    TASK_CHECK(target.empty());
  }

  // Explicit rebuild ignores the old layout and recovers every key with the
  // current prime policy.
  {
    tsl::restore::MemoryRestoreSource view(blob);
    tsl::restore::RawPairDecoder<int, int> decoder;
    PrimeIntMap target;
    const RestoreResult result = tsl::restore::restore_checked(
        target, view, decoder, RestoreBudget{}, RestoreMode::Rebuild);

    TASK_CHECK(result.code == RestoreCode::Ok);
    TASK_CHECK(target.size() == 2);
    TASK_CHECK(target.at(1) == 2);
    TASK_CHECK(target.at(3) == 4);
    TASK_CHECK(target.bucket_count() == 5);  // prime policy adjusted count
  }

  // Logical key duplicates are always rejected, in both modes, with the
  // earliest rejected bucket ordinal reported.
  const std::vector<std::uint8_t> dup_blob = duplicate_key_blob();
  for (int mode_index = 0; mode_index < 2; ++mode_index) {
    const RestoreMode mode = (mode_index == 0)
                                 ? RestoreMode::LayoutPreserving
                                 : RestoreMode::Rebuild;
    FixedRecordSource source(dup_blob);
    tsl::restore::RawPairDecoder<int, int> decoder;
    IntMap target;
    const RestoreResult result = tsl::restore::restore_checked(
        target, source, decoder, RestoreBudget::unlimited(), mode);

    TASK_CHECK(result.code == RestoreCode::DuplicateKey);
    TASK_CHECK(result.bucket == 1);
    TASK_CHECK(result.offset == 44);
    TASK_CHECK(target.empty());
  }

  return 0;
}

/* ================================================================== */
/* Group: bounded_reader                                               */
/* ================================================================== */

static int case_bounded_reader_view_accounting(void) {
  const std::string blob = normal_int_blob();

  tsl::restore::MemoryRestoreSource source_view(blob);
  RecordingIntDecoder decoder;
  IntMap target;
  const RestoreResult result =
      tsl::restore::restore_checked(target, source_view, decoder);

  TASK_CHECK(result.code == RestoreCode::Ok);
  TASK_CHECK(decoder.consumed.size() == 2);
  TASK_CHECK(decoder.consumed[0] == 8);  // sizeof(pair<int,int>)
  TASK_CHECK(decoder.consumed[1] == 8);
  TASK_CHECK(decoder.payload_start_offsets.size() == 2);
  TASK_CHECK(decoder.payload_start_offsets[0] == 38);  // bucket 1 payload
  TASK_CHECK(decoder.payload_start_offsets[1] == 50);  // bucket 3 payload
  TASK_CHECK(decoder.values.size() == 2);
  TASK_CHECK(decoder.values[0].first == 1);
  TASK_CHECK(decoder.values[0].second == 2);
  TASK_CHECK(decoder.values[1].first == 3);
  TASK_CHECK(decoder.values[1].second == 4);
  TASK_CHECK(result.bytes_read == 58);
  TASK_CHECK(target == expected_normal_int_map());

  return 0;
}

static int case_bounded_reader_overread_and_consumption_report(void) {
  const std::string blob = normal_int_blob();
  const std::vector<std::uint8_t> blob_bytes(blob.data(), blob.data() + blob.size());

  // A decoder request far larger than the remaining byte quota is rejected
  // before the source read; the diagnostic points at the payload displacement
  // and the bucket that would be decoded.
  {
    RestoreBudget budget;
    budget.max_bytes = 40;  // header 34 + empty bucket dist 2 + bucket1 dist 2
    tsl::restore::MemoryRestoreSource source_view(blob_bytes.data(),
                                                  blob_bytes.size());
    OverreadDecoder decoder;
    IntMap target;
    const RestoreResult result =
        tsl::restore::restore_checked(target, source_view, decoder, budget);

    TASK_CHECK(decoder.called);
    TASK_CHECK(result.code == RestoreCode::BudgetExceeded);
    TASK_CHECK(result.offset == 38);
    TASK_CHECK(result.bucket == 1);
    TASK_CHECK(target.empty());
  }

  // A decoder that reports more consumed bytes than the bounded view served
  // is an illegal record consumption report.
  {
    tsl::restore::MemoryRestoreSource source_view(blob_bytes.data(),
                                                  blob_bytes.size());
    ReportedConsumptionDecoder decoder(9);  // actual is 8
    IntMap target;
    const RestoreResult result =
        tsl::restore::restore_checked(target, source_view, decoder);
    TASK_CHECK(result.code == RestoreCode::InvalidRecord);
    TASK_CHECK(result.bucket == 1);
    TASK_CHECK(result.offset == 36);
    TASK_CHECK(target.empty());
  }

  // Under-reporting the consumption is rejected as well.
  {
    tsl::restore::MemoryRestoreSource source_view(blob_bytes.data(),
                                                  blob_bytes.size());
    ReportedConsumptionDecoder decoder(0);
    IntMap target;
    const RestoreResult result =
        tsl::restore::restore_checked(target, source_view, decoder);
    TASK_CHECK(result.code == RestoreCode::InvalidRecord);
    TASK_CHECK(result.bucket == 1);
    TASK_CHECK(target.empty());
  }

  return 0;
}

static int case_source_eof_io_and_discontinuous_distinct(void) {
  const std::vector<std::uint8_t> fixed = fixed_three_occupied_blob();

  // Early EOF inside the first value payload: keep the minimum marker
  // framing feasible (4 buckets need 8 marker bytes after the header) but
  // cut the 4-byte mapped value read that starts at displacement 40.
  {
    std::vector<std::uint8_t> truncated = fixed;
    truncated.resize(42);
    FixedRecordSource source(truncated);
    tsl::restore::RawPairDecoder<int, int> decoder;
    IntMap target;
    const RestoreResult result = tsl::restore::restore_checked(
        target, source, decoder, RestoreBudget::unlimited(),
        RestoreMode::Rebuild);

    TASK_CHECK(result.code == RestoreCode::SourceEnded);
    TASK_CHECK(result.offset == 40);
    TASK_CHECK(result.bucket == 0);
    TASK_CHECK(target.empty());
  }

  // Early EOF inside the header (bucket_count field at displacement 18).
  {
    std::vector<std::uint8_t> truncated = fixed;
    truncated.resize(18);
    FixedRecordSource source(truncated);
    tsl::restore::RawPairDecoder<int, int> decoder;
    IntMap target;
    const RestoreResult result = tsl::restore::restore_checked(
        target, source, decoder, RestoreBudget::unlimited(),
        RestoreMode::Rebuild);

    TASK_CHECK(result.code == RestoreCode::SourceEnded);
    TASK_CHECK(result.offset == 18);
    TASK_CHECK(target.empty());
  }

  // I/O exception thrown by the source is a distinct result.
  {
    FixedRecordSource source(fixed);
    source.throw_io = true;
    tsl::restore::RawPairDecoder<int, int> decoder;
    IntMap target;
    const RestoreResult result = tsl::restore::restore_checked(
        target, source, decoder, RestoreBudget::unlimited(),
        RestoreMode::Rebuild);
    TASK_CHECK(result.code == RestoreCode::IoError);
    TASK_CHECK(result.offset == 0);
    TASK_CHECK(target.empty());
  }

  // A source reporting an I/O status is mapped to IoError too.
  {
    FixedRecordSource source(fixed);
    source.io_error_at = 0;
    tsl::restore::RawPairDecoder<int, int> decoder;
    IntMap target;
    const RestoreResult result = tsl::restore::restore_checked(
        target, source, decoder, RestoreBudget::unlimited(),
        RestoreMode::Rebuild);
    TASK_CHECK(result.code == RestoreCode::IoError);
    TASK_CHECK(result.offset == 0);
    TASK_CHECK(target.empty());
  }

  // A non-contiguous authorized range is its own result at the first record.
  {
    FixedRecordSource source(fixed);
    source.discontinuous_at = kHeaderSize;  // offset 34
    tsl::restore::RawPairDecoder<int, int> decoder;
    IntMap target;
    const RestoreResult result = tsl::restore::restore_checked(
        target, source, decoder, RestoreBudget::unlimited(),
        RestoreMode::Rebuild);
    TASK_CHECK(result.code == RestoreCode::RangeDiscontinuous);
    TASK_CHECK(result.offset == 34);
    TASK_CHECK(result.bucket == 0);
    TASK_CHECK(target.empty());
  }

  // The five mandated outcomes are pairwise distinct codes.
  TASK_CHECK(RestoreCode::SourceEnded != RestoreCode::IoError);
  TASK_CHECK(RestoreCode::IoError != RestoreCode::RangeDiscontinuous);
  TASK_CHECK(RestoreCode::RangeDiscontinuous != RestoreCode::InvalidRecord);
  TASK_CHECK(RestoreCode::InvalidRecord != RestoreCode::BudgetExceeded);

  return 0;
}

static int case_memory_source_authorized_half_open_range(void) {
  const std::string blob = normal_int_blob();

  // Embed the snapshot inside a larger caller-owned container and authorize
  // only the half-open sub-range [16, 16 + blob.size()).
  std::vector<std::uint8_t> container(80, 0xAA);
  std::memcpy(container.data() + 16, blob.data(), blob.size());

  tsl::restore::MemoryRestoreSource source(container.data(), container.size(),
                                            16, 16 + blob.size());
  TASK_CHECK(source.range_size() == blob.size());
  TASK_CHECK(source.position() == 0);

  tsl::restore::RawPairDecoder<int, int> decoder;
  IntMap target;
  const RestoreResult result =
      tsl::restore::restore_checked(target, source, decoder);

  TASK_CHECK(result.code == RestoreCode::Ok);
  TASK_CHECK(result.bytes_read == blob.size());
  TASK_CHECK(source.position() == blob.size());
  TASK_CHECK(target == expected_normal_int_map());

  // Guard bytes outside the authorized range are never part of the parse.
  TASK_CHECK(container[0] == 0xAA);
  TASK_CHECK(container[15] == 0xAA);
  TASK_CHECK(container[16 + blob.size()] == 0xAA);
  TASK_CHECK(container[79] == 0xAA);

  // An inverted/out-of-bounds half-open range is rejected at construction.
  bool threw = false;
  try {
    tsl::restore::MemoryRestoreSource bad(container.data(), container.size(),
                                           100, 50);
    (void)bad;
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  TASK_CHECK(threw);

  return 0;
}

/* ================================================================== */
/* Group: restoration                                                  */
/* ================================================================== */

static int case_restore_replaces_target_only_after_full_pass(void) {
  const std::string blob = normal_int_blob();

  // A successful restore replaces an existing target contents.
  {
    IntMap target;
    target.insert({777, 7770});
    target.insert({888, 8880});

    tsl::restore::MemoryRestoreSource source(blob);
    tsl::restore::RawPairDecoder<int, int> decoder;
    const RestoreResult result =
        tsl::restore::restore_checked(target, source, decoder);

    TASK_CHECK(result.code == RestoreCode::Ok);
    TASK_CHECK(target.size() == 2);
    TASK_CHECK(target.bucket_count() == 4);
    TASK_CHECK(target.find(777) == target.end());
    TASK_CHECK(target.find(888) == target.end());
    TASK_CHECK(target.at(1) == 2);
    TASK_CHECK(target.at(3) == 4);
  }

  // A count-mismatch failure leaves a pre-filled target exactly as it was.
  {
    IntMap target;
    target.insert({5, 50});
    const std::vector<std::uint8_t> bad_blob = count_mismatch_blob();
    FixedRecordSource source(bad_blob);
    tsl::restore::RawPairDecoder<int, int> decoder;
    const RestoreResult result = tsl::restore::restore_checked(
        target, source, decoder, RestoreBudget::unlimited(),
        RestoreMode::Rebuild);

    TASK_CHECK(result.code != RestoreCode::Ok);
    TASK_CHECK(target.size() == 1);
    TASK_CHECK(target.at(5) == 50);
  }

  // A budget failure likewise must not touch the target.
  {
    IntMap target;
    target.insert({9, 90});
    RestoreBudget budget;
    budget.max_bytes = 10;
    tsl::restore::MemoryRestoreSource source(blob);
    tsl::restore::RawPairDecoder<int, int> decoder;
    const RestoreResult result =
        tsl::restore::restore_checked(target, source, decoder, budget);

    TASK_CHECK(result.code == RestoreCode::BudgetExceeded);
    TASK_CHECK(target.size() == 1);
    TASK_CHECK(target.at(9) == 90);
  }

  return 0;
}

static int case_budget_quotas_reject_at_boundaries(void) {
  const std::string blob = normal_int_blob();
  const std::vector<std::uint8_t> fixed = fixed_three_occupied_blob();

  // Byte quota exactly covering the 34-byte header rejects the first bucket
  // record read at displacement 34.
  {
    RestoreBudget budget;
    budget.max_bytes = kHeaderSize;
    tsl::restore::MemoryRestoreSource source(blob);
    tsl::restore::RawPairDecoder<int, int> decoder;
    IntMap target;
    const RestoreResult result =
        tsl::restore::restore_checked(target, source, decoder, budget);
    TASK_CHECK(result.code == RestoreCode::BudgetExceeded);
    TASK_CHECK(result.offset == 34);
    TASK_CHECK(result.bucket == 0);
    TASK_CHECK(target.empty());
  }

  // A byte quota of 33 rejects the final header read (max_load_factor at 30).
  {
    RestoreBudget budget;
    budget.max_bytes = 33;
    tsl::restore::MemoryRestoreSource source(blob);
    tsl::restore::RawPairDecoder<int, int> decoder;
    IntMap target;
    const RestoreResult result =
        tsl::restore::restore_checked(target, source, decoder, budget);
    TASK_CHECK(result.code == RestoreCode::BudgetExceeded);
    TASK_CHECK(result.offset == 30);
    TASK_CHECK(target.empty());
  }

  // Bucket-record quota of 2 rejects bucket ordinal 2 at its record start 46.
  {
    RestoreBudget budget;
    budget.max_bucket_records = 2;
    FixedRecordSource source(fixed);
    tsl::restore::RawPairDecoder<int, int> decoder;
    IntMap target;
    const RestoreResult result = tsl::restore::restore_checked(
        target, source, decoder, budget, RestoreMode::Rebuild);
    TASK_CHECK(result.code == RestoreCode::BudgetExceeded);
    TASK_CHECK(result.bucket == 2);
    TASK_CHECK(result.offset == 46);
    TASK_CHECK(result.buckets_seen == 2);
    TASK_CHECK(target.empty());
  }

  // Element quota of 1 rejects the second occupied element at bucket 2 once
  // its 2-byte marker framing has been read (payload displacement 48).
  {
    RestoreBudget budget;
    budget.max_elements = 1;
    FixedRecordSource source(fixed);
    tsl::restore::RawPairDecoder<int, int> decoder;
    IntMap target;
    const RestoreResult result = tsl::restore::restore_checked(
        target, source, decoder, budget, RestoreMode::Rebuild);
    TASK_CHECK(result.code == RestoreCode::BudgetExceeded);
    TASK_CHECK(result.bucket == 2);
    TASK_CHECK(result.offset == 48);
    TASK_CHECK(result.elements_decoded == 1);
    TASK_CHECK(target.empty());
  }

  return 0;
}

static int case_budget_temp_allocation_boundary(void) {
  const std::string blob = normal_int_blob();
  const std::size_t temp_bytes = IntMap::restore_bucket_array_bytes(4);
  TASK_CHECK(temp_bytes > 0);

  // One byte below the planned temporary allocation: reject before allocating.
  {
    RestoreBudget budget;
    budget.max_temp_bytes = temp_bytes - 1;
    tsl::restore::MemoryRestoreSource source(blob);
    tsl::restore::RawPairDecoder<int, int> decoder;
    IntMap target;
    const RestoreResult result =
        tsl::restore::restore_checked(target, source, decoder, budget);
    TASK_CHECK(result.code == RestoreCode::BudgetExceeded);
    TASK_CHECK(result.temp_bytes_planned == temp_bytes);
    TASK_CHECK(result.offset == kHeaderSize);
    TASK_CHECK(target.empty());
  }

  // Exactly the planned size is allowed and the restore completes.
  {
    RestoreBudget budget;
    budget.max_temp_bytes = temp_bytes;
    tsl::restore::MemoryRestoreSource source(blob);
    tsl::restore::RawPairDecoder<int, int> decoder;
    IntMap target;
    const RestoreResult result =
        tsl::restore::restore_checked(target, source, decoder, budget);
    TASK_CHECK(result.code == RestoreCode::Ok);
    TASK_CHECK(result.temp_bytes_planned == temp_bytes);
    TASK_CHECK(target == expected_normal_int_map());
  }

  // An absurd declared count in a header-only source is rejected by the
  // count-vs-range feasibility check before any temporary allocation is
  // attempted, even with a generous temp budget.
  {
    const std::vector<std::uint8_t> huge = huge_bucket_count_blob();
    RestoreBudget budget;
    budget.max_temp_bytes = 1024;
    FixedRecordSource source(huge);
    tsl::restore::RawPairDecoder<int, int> decoder;
    IntMap target;
    const RestoreResult result = tsl::restore::restore_checked(
        target, source, decoder, budget, RestoreMode::LayoutPreserving);
    TASK_CHECK(result.code == RestoreCode::InvalidHeader);
    TASK_CHECK(result.offset == 18);  // bucket_count field displacement
    TASK_CHECK(result.temp_bytes_planned == 0);
    TASK_CHECK(target.empty());
  }

  // A large-but-range-feasible declared count crosses the temp-byte quota
  // at the allocation pre-check (rebuild mode skips the policy-count match).
  {
    ByteBuilder builder;
    put_header(builder, 1, 0, 1, 1000);  // 1000 buckets need >= 2000 record bytes
    builder.data.resize(kHeaderSize + 2 * 1000, 0);
    const std::vector<std::uint8_t> padded = builder.as_vector();
    RestoreBudget budget;
    budget.max_temp_bytes = 1024;  // adjusted power-of-two count is 1024
    FixedRecordSource source(padded);
    tsl::restore::RawPairDecoder<int, int> decoder;
    IntMap target;
    const RestoreResult result = tsl::restore::restore_checked(
        target, source, decoder, budget, RestoreMode::Rebuild);
    TASK_CHECK(result.code == RestoreCode::BudgetExceeded);
    TASK_CHECK(result.temp_bytes_planned ==
               IntMap::restore_bucket_array_bytes(1024));
    TASK_CHECK(target.empty());
  }

  return 0;
}

static int case_count_mismatch_controls(void) {
  // Declared 3 elements, 2 occupied records.
  {
    const std::vector<std::uint8_t> bad = count_mismatch_blob();
    for (int mode_index = 0; mode_index < 2; ++mode_index) {
      const RestoreMode mode = (mode_index == 0)
                                   ? RestoreMode::LayoutPreserving
                                   : RestoreMode::Rebuild;
      FixedRecordSource source(bad);
      tsl::restore::RawPairDecoder<int, int> decoder;
      IntMap target;
      const RestoreResult result = tsl::restore::restore_checked(
          target, source, decoder, RestoreBudget::unlimited(), mode);

      TASK_CHECK(result.code == RestoreCode::InvalidRecord);
      TASK_CHECK(result.elements_decoded == 2);
      TASK_CHECK(result.buckets_seen == 4);
      TASK_CHECK(target.empty());
    }
  }

  // Declared 2 elements, 3 occupied records.
  {
    const std::vector<std::uint8_t> bad = count_mismatch_reverse_blob();
    FixedRecordSource source(bad);
    tsl::restore::RawPairDecoder<int, int> decoder;
    IntMap target;
    const RestoreResult result = tsl::restore::restore_checked(
        target, source, decoder, RestoreBudget::unlimited(),
        RestoreMode::Rebuild);
    TASK_CHECK(result.code == RestoreCode::InvalidRecord);
    TASK_CHECK(result.elements_decoded == 3);
    TASK_CHECK(target.empty());
  }

  return 0;
}

static int case_rebuild_still_checks_boundaries(void) {
  // Rebuild recovers a policy-drifted snapshot (also covered in the layout
  // group) and still rejects an illegal record marker.
  const std::string blob = normal_int_blob();
  {
    PrimeIntMap target;
    tsl::restore::MemoryRestoreSource source(blob);
    tsl::restore::RawPairDecoder<int, int> decoder;
    const RestoreResult result = tsl::restore::restore_checked(
        target, source, decoder, RestoreBudget{}, RestoreMode::Rebuild);
    TASK_CHECK(result.code == RestoreCode::Ok);
    TASK_CHECK(target.size() == 2);
    TASK_CHECK(target.at(1) == 2);
    TASK_CHECK(target.at(3) == 4);
  }

  {
    const std::vector<std::uint8_t> bad = bad_marker_blob();
    FixedRecordSource source(bad);
    tsl::restore::RawPairDecoder<int, int> decoder;
    IntMap target;
    const RestoreResult result = tsl::restore::restore_checked(
        target, source, decoder, RestoreBudget::unlimited(),
        RestoreMode::Rebuild);
    TASK_CHECK(result.code == RestoreCode::InvalidRecord);
    TASK_CHECK(result.bucket == 0);
    TASK_CHECK(result.offset == kHeaderSize);
    TASK_CHECK(target.empty());
  }

  return 0;
}

/* ------------------------------------------------------------------ */
/* Registration consumed by task_support/driver.c                     */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    {"layout", "normal_serialize_roundtrip_preserves_layout",
     case_layout_normal_roundtrip},
    {"layout", "validates_truncated_hashes_and_tamper",
     case_layout_hash_validation},
    {"layout", "rejects_distance_position_and_header_tamper",
     case_layout_distance_and_position_tamper},
    {"layout", "policy_drift_rebuild_and_duplicate_keys",
     case_layout_policy_drift_and_duplicates},

    {"bounded_reader", "decoder_view_accounting",
     case_bounded_reader_view_accounting},
    {"bounded_reader", "blocks_overread_and_consumption_lies",
     case_bounded_reader_overread_and_consumption_report},
    {"bounded_reader", "eof_io_discontinuous_are_distinct",
     case_source_eof_io_and_discontinuous_distinct},
    {"bounded_reader", "authorized_half_open_range",
     case_memory_source_authorized_half_open_range},

    {"restoration", "replaces_target_only_after_full_pass",
     case_restore_replaces_target_only_after_full_pass},
    {"restoration", "budget_quotas_reject_at_boundaries",
     case_budget_quotas_reject_at_boundaries},
    {"restoration", "temp_allocation_budget_boundary",
     case_budget_temp_allocation_boundary},
    {"restoration", "inconsistent_counts_are_rejected",
     case_count_mismatch_controls},
    {"restoration", "rebuild_checks_boundaries_and_recovers_drift",
     case_rebuild_still_checks_boundaries},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
