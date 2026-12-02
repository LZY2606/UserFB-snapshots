/**
 * MIT License
 *
 * Copyright (c) 2017 Thibaut Goetghebuer-Planchon <tessil@gmx.com>
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */
#ifndef TSL_ROBIN_RESTORE_H
#define TSL_ROBIN_RESTORE_H

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "robin_map.h"

/**
 * Checked recovery entry point for the serialization protocol produced by
 * `tsl::robin_map::serialize`.
 *
 * Unlike the legacy `deserialize` path, the recovery engine keeps every
 * budget and every byte boundary in the library:
 *
 *  - The caller supplies a `tsl::restore::RestoreSource` that reads
 *    sequentially inside one approved half-open byte range `[0, range_size)`
 *    (offsets reported by the result are relative to the start of that
 *    range). The source has no seek operation.
 *  - The engine reads the protocol header in the original order (version,
 *    hash-storage flag, element count, bucket count, load factors) and then
 *    walks the declared bucket records in order.
 *  - For each occupied bucket the caller's decoder only receives a single
 *    `tsl::restore::RecordReader` bounded to that record's payload. It never
 *    sees the source, the whole file or any other record. The decoder
 *    reports the number of bytes it consumed; the engine verifies that this
 *    matches the bytes actually pulled through the bounded view.
 *  - Four independent quotas (`tsl::restore::RestoreBudget`) bound actual
 *    bytes read, consumed bucket records, decoded elements and the
 *    temporary bucket-table allocation. A step that would cross a quota is
 *    rejected before the read or allocation happens; the result carries the
 *    earliest rejected byte displacement and/or bucket ordinal.
 *  - Every failure is reported as a distinct `tsl::restore::RestoreCode`
 *    (range discontinuity, clean source end, I/O error, illegal header /
 *    record, layout mismatch, duplicate key, budget exhaustion, ...).
 *  - All decoding and validation happens in a temporary table / record
 *    state. The target map is replaced with the restored table only after
 *    the whole snapshot has passed every check; on failure the target is
 *    left untouched.
 *
 * Two modes are available:
 *
 *  - `RestoreMode::LayoutPreserving` (default): the declared bucket count
 *    must be valid for the current `GrowthPolicy`, the load factors must be
 *    legal, every declared probe distance and optional truncated hash is
 *    checked against the current `Hash`/`KeyEqual`/`GrowthPolicy`, and each
 *    key must resolve to its recorded bucket through the table's real lookup
 *    path. Logical key duplicates are always rejected.
 *  - `RestoreMode::Rebuild`: the old layout (probe distances and recorded
 *    positions) is not used to place keys; decoded elements are inserted
 *    with the current settings. Record framing, the legal header, record
 *    counts and duplicate keys are still checked.
 */
namespace tsl {
namespace restore {

/**
 * Wire protocol version written by `robin_hash::serialize_impl`. It mirrors
 * the private `SERIALIZATION_PROTOCOL_VERSION` constant of the hash table.
 */
constexpr std::uint64_t kProtocolVersion = 1;

/**
 * Marker stored in the on-disk `std::int16_t` distance field for an empty
 * bucket (`bucket_entry::EMPTY_MARKER_DIST_FROM_IDEAL_BUCKET`).
 */
constexpr std::int16_t kEmptyBucketMarker = -1;

/**
 * Maximum legal probe distance
 * (`bucket_entry::DIST_FROM_IDEAL_BUCKET_LIMIT`).
 */
constexpr std::int16_t kMaxProbeDistance = 8192;

/**
 * Accepted load-factor ranges, mirroring the public constants of
 * `tsl::detail_robin_hash::robin_hash`.
 */
constexpr float kMinLoadFactorMinimum = 0.0f;
constexpr float kMinLoadFactorMaximum = 0.15f;
constexpr float kMaxLoadFactorMinimum = 0.2f;
constexpr float kMaxLoadFactorMaximum = 0.95f;

constexpr std::size_t kNoBucket =
    (std::numeric_limits<std::size_t>::max)();

/**
 * Distinct recovery outcomes. The five outcomes called out by the recovery
 * contract (range discontinuity, source ended, I/O error, illegal record and
 * insufficient budget) each have their own code.
 */
enum class RestoreCode {
  Ok = 0,
  BudgetExceeded,       ///< One of the four quotas would be crossed.
  SourceEnded,          ///< The authorized range ended before a read completed.
  IoError,              ///< The source reported or threw an I/O failure.
  RangeDiscontinuous,   ///< The authorized byte range cannot be read contiguously.
  InvalidHeader,        ///< Version/flag/count/load-factor header is illegal.
  InvalidRecord,        ///< Record framing, consumption or decoding is illegal.
  LayoutMismatch,       ///< Layout-preserving checks failed under current settings.
  DuplicateKey,         ///< Two records carry logically equal keys.
  AllocationFailed,     ///< The temporary table allocation failed.
  BadRequest            ///< The entry was called with unusable arguments.
};

inline const char* restore_code_name(RestoreCode code) noexcept {
  switch (code) {
    case RestoreCode::Ok:
      return "Ok";
    case RestoreCode::BudgetExceeded:
      return "BudgetExceeded";
    case RestoreCode::SourceEnded:
      return "SourceEnded";
    case RestoreCode::IoError:
      return "IoError";
    case RestoreCode::RangeDiscontinuous:
      return "RangeDiscontinuous";
    case RestoreCode::InvalidHeader:
      return "InvalidHeader";
    case RestoreCode::InvalidRecord:
      return "InvalidRecord";
    case RestoreCode::LayoutMismatch:
      return "LayoutMismatch";
    case RestoreCode::DuplicateKey:
      return "DuplicateKey";
    case RestoreCode::AllocationFailed:
      return "AllocationFailed";
    case RestoreCode::BadRequest:
      return "BadRequest";
  }
  return "Unknown";
}

/**
 * Outcome of a checked restore. On failure `offset` is the earliest rejected
 * byte displacement relative to the start of the authorized range and
 * `bucket` is the earliest rejected bucket ordinal (`kNoBucket` when the
 * failure is not tied to a bucket). Counters report how far the engine got.
 */
struct RestoreResult {
  RestoreCode code = RestoreCode::Ok;
  std::size_t offset = 0;
  std::size_t bucket = kNoBucket;
  std::size_t bytes_read = 0;
  std::size_t buckets_seen = 0;
  std::size_t elements_decoded = 0;
  std::size_t temp_bytes_planned = 0;
  std::string message;

  explicit operator bool() const noexcept {
    return code == RestoreCode::Ok;
  }
};

/**
 * Resource quotas for one restore call. Each limit is checked before the
 * corresponding step (read / record consumption / element decode / temporary
 * allocation). `(std::numeric_limits<std::size_t>::max)()` means unlimited.
 */
struct RestoreBudget {
  /// Cap on the total number of source bytes actually read.
  std::size_t max_bytes = (std::numeric_limits<std::size_t>::max)();
  /// Cap on the number of per-bucket records consumed (empty or occupied).
  std::size_t max_bucket_records = (std::numeric_limits<std::size_t>::max)();
  /// Cap on the number of occupied elements decoded.
  std::size_t max_elements = (std::numeric_limits<std::size_t>::max)();
  /// Cap on the temporary bucket-array allocation, in bytes.
  std::size_t max_temp_bytes = (std::numeric_limits<std::size_t>::max)();

  static RestoreBudget unlimited() noexcept { return RestoreBudget{}; }
};

/**
 * Selects whether the recorded layout is trusted and verified in place or
 * rebuilt through normal insertion with the current settings.
 */
enum class RestoreMode {
  /// Validate the declared layout against the current settings and restore
  /// the validated bucket arrangement.
  LayoutPreserving,
  /// Ignore recorded probe positions; re-insert decoded elements.
  Rebuild
};

/**
 * Status returned by a `RestoreSource::read` implementation.
 */
enum class SourceStatus {
  Ok,             ///< Exactly `n` bytes were delivered.
  End,            ///< Clean end of the authorized range (truncated snapshot).
  IoError,        ///< Backing store I/O failure.
  Discontinuous   ///< The requested contiguous run crosses a gap/extent hole.
};

/**
 * Read-only sequential byte source over one caller-approved half-open byte
 * range. Implementations must not support seeking; the engine only calls
 * `read` with the exact number of bytes the protocol step needs.
 */
class RestoreSource {
 public:
  virtual ~RestoreSource() = default;

  /// Number of bytes in the authorized half-open range.
  virtual std::size_t range_size() const noexcept = 0;

  /// Current read displacement relative to the start of the range.
  virtual std::size_t position() const noexcept = 0;

  /**
   * Read exactly `n` bytes into `dst` at the current position.
   * Return `SourceStatus::Ok` only when all `n` bytes have been written.
   * A source may also throw; the engine maps exceptions to `IoError`.
   */
  virtual SourceStatus read(std::uint8_t* dst, std::size_t n) = 0;
};

/**
 * Contiguous, non-owning `RestoreSource` over a byte container. The
 * authorized half-open range is `[begin, end)` inside the pointed-to buffer;
 * the caller must keep the buffer alive for the duration of the restore.
 */
class MemoryRestoreSource : public RestoreSource {
 public:
  MemoryRestoreSource(const std::uint8_t* data, std::size_t size,
                      std::size_t begin = 0,
                      std::size_t end = (std::numeric_limits<std::size_t>::max)())
      : m_data(data), m_begin(begin), m_end(end), m_pos(begin) {
    if (m_end == (std::numeric_limits<std::size_t>::max)()) {
      m_end = size;
    }

    if (data == nullptr || begin > m_end || m_end > size) {
      throw std::invalid_argument(
          "MemoryRestoreSource: invalid authorized half-open range");
    }
  }

  MemoryRestoreSource(const std::string& bytes, std::size_t begin = 0,
                      std::size_t end = (std::numeric_limits<std::size_t>::max)())
      : MemoryRestoreSource(
            reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size(),
            begin, end) {}

  MemoryRestoreSource(const std::vector<std::uint8_t>& bytes,
                      std::size_t begin = 0,
                      std::size_t end = (std::numeric_limits<std::size_t>::max)())
      : MemoryRestoreSource(bytes.data(), bytes.size(), begin, end) {}

  std::size_t range_size() const noexcept override { return m_end - m_begin; }

  std::size_t position() const noexcept override { return m_pos - m_begin; }

  SourceStatus read(std::uint8_t* dst, std::size_t n) override {
    if (n == 0) {
      return SourceStatus::Ok;
    }

    const std::size_t remaining = m_end - m_pos;
    if (n > remaining) {
      return SourceStatus::End;
    }

    std::memcpy(dst, m_data + m_pos, n);
    m_pos += n;
    return SourceStatus::Ok;
  }

 private:
  const std::uint8_t* m_data;
  std::size_t m_begin;
  std::size_t m_end;
  std::size_t m_pos;
};

/**
 * Internal read gate implemented by the recovery engine. The decoder only
 * ever sees a `RecordReader`, never this gate or the source.
 */
class RecordReadGate {
 public:
  virtual ~RecordReadGate() = default;

  virtual RestoreResult read_payload(std::uint8_t* dst, std::size_t n) = 0;
  virtual std::size_t gate_position() const noexcept = 0;
};

/**
 * The single bounded record view handed to a decoder for one occupied bucket
 * value. Reads are sequential only, counted, and pass through the library's
 * byte-budget and authorized-range checks.
 */
class RecordReader {
 public:
  /**
   * Read exactly `n` raw bytes. Returns false (and records the failure) when
   * the budget, the authorized range or the source cannot satisfy the read.
   */
  bool read_bytes(std::uint8_t* dst, std::size_t n) {
    if (m_failed) {
      return false;
    }
    if (n == 0) {
      return true;
    }

    RestoreResult result = m_gate->read_payload(dst, n);
    if (!result) {
      m_failed = true;
      m_error = std::move(result);
      return false;
    }

    m_bytes_read += n;
    return true;
  }

  /**
   * Read one trivially copyable value using the same raw byte encoding as
   * the serializer's arithmetic support.
   */
  template <class T>
  bool read_trivial(T& value) {
    static_assert(std::is_trivially_copyable<T>::value,
                  "RecordReader::read_trivial requires a trivially copyable "
                  "type; use read_bytes for variable-length encodings");
    return read_bytes(reinterpret_cast<std::uint8_t*>(std::addressof(value)),
                      sizeof(T));
  }

  /// Number of payload bytes pulled through this view.
  std::size_t bytes_read() const noexcept { return m_bytes_read; }

  /// Current range-relative displacement inside the authorized range.
  std::size_t offset() const noexcept { return m_gate->gate_position(); }

  bool failed() const noexcept { return m_failed; }

  const RestoreResult& error() const noexcept { return m_error; }

  /**
   * Construct a view bound to the engine's read gate. The recovery engine
   * creates one reader per occupied record and passes it to the decoder;
   * callers of the entry point never construct readers themselves.
   */
  explicit RecordReader(RecordReadGate* gate) : m_gate(gate) {}

 private:
  RecordReadGate* m_gate;
  std::size_t m_bytes_read = 0;
  bool m_failed = false;
  RestoreResult m_error;
};

/**
 * Decoder result: the decoded value plus the number of bytes the decoder
 * reports having consumed from the record view. The engine verifies that
 * `consumed_bytes` equals `RecordReader::bytes_read()`.
 */
template <class Value>
struct DecodedValue {
  Value value;
  std::size_t consumed_bytes;
};

/**
 * Default decoder for `tsl::robin_map<Key, T>` whose `Key` and `T` use the
 * serializer's raw arithmetic encoding (the same encoding used by the
 * repository smoke baseline). It reads the pair as two native-width trivial
 * values and reports the exact number of bytes consumed.
 */
template <class Key, class T>
class RawPairDecoder {
 public:
  using value_type = std::pair<Key, T>;

  DecodedValue<value_type> operator()(RecordReader& reader) const {
    value_type value{};
    const bool ok_first = reader.read_trivial(value.first);
    const bool ok_second = reader.read_trivial(value.second);
    (void)ok_first;
    (void)ok_second;

    return DecodedValue<value_type>{std::move(value), reader.bytes_read()};
  }
};

namespace detail_restore {

template <class Policy>
std::size_t advance_bucket(std::size_t index, std::size_t bucket_count) {
  if constexpr (tsl::detail_robin_hash::is_power_of_two_policy<Policy>::value) {
    return (index + 1) & (bucket_count - 1);
  } else {
    ++index;
    return (index != bucket_count) ? index : 0;
  }
}

template <class Map>
bool adjust_policy_count(std::size_t requested, std::size_t& adjusted,
                         std::string& error) {
  try {
    adjusted = requested;
    typename Map::restore_growth_policy policy(adjusted);
    (void)policy;
    return true;
  } catch (const std::exception& e) {
    error = e.what();
    return false;
  }
}

inline bool valid_load_factor(float value, float minimum, float maximum) {
  return std::isfinite(value) && value >= minimum && value <= maximum;
}

}  // namespace detail_restore

/**
 * Internal engine implementing the checked restore protocol. Use the
 * `restore_checked` entry point below.
 */
template <class Map, class Decoder>
class RestoreEngine : public RecordReadGate {
 public:
  RestoreEngine(Map& target, RestoreSource& source, Decoder& decoder,
                const RestoreBudget& budget, RestoreMode mode)
      : m_target(target),
        m_source(source),
        m_decoder(decoder),
        m_budget(budget),
        m_mode(mode) {}

  RestoreResult run() {
    try {
      return run_impl();
    } catch (const std::bad_alloc& e) {
      return fail(RestoreCode::AllocationFailed, m_source.position(),
                  kNoBucket, std::string("temporary allocation failed: ") +
                                 e.what());
    } catch (const std::exception& e) {
      return fail(RestoreCode::InvalidRecord, m_source.position(), kNoBucket,
                  std::string("checked restore failed: ") + e.what());
    } catch (...) {
      return fail(RestoreCode::InvalidRecord, m_source.position(), kNoBucket,
                  "checked restore failed with an unknown exception");
    }
  }

  RestoreResult read_payload(std::uint8_t* dst, std::size_t n) override {
    return read_bytes(dst, n);
  }

  std::size_t gate_position() const noexcept override {
    return m_source.position();
  }

 private:
  struct Header {
    std::uint64_t version = 0;
    bool hash_stored = false;
    std::size_t nb_elements = 0;
    std::size_t bucket_count = 0;
    float min_load_factor = 0.0f;
    float max_load_factor = 0.0f;
    std::size_t off_version = 0;
    std::size_t off_flag = 0;
    std::size_t off_nb = 0;
    std::size_t off_bc = 0;
    std::size_t off_min_lf = 0;
    std::size_t off_max_lf = 0;
  };

  struct RestoredRecord {
    std::size_t bucket;
    std::size_t offset;
    std::int16_t dist;
    std::uint32_t hash;
    typename Map::value_type value;
  };

  RestoreResult fail(RestoreCode code, std::size_t offset,
                     std::size_t bucket, std::string message) const {
    RestoreResult result;
    result.code = code;
    result.offset = offset;
    result.bucket = bucket;
    result.bytes_read = m_bytes_read;
    result.buckets_seen = m_buckets_consumed;
    result.elements_decoded = m_elements_decoded;
    result.temp_bytes_planned = m_temp_bytes_planned;
    result.message = std::move(message);
    return result;
  }

  RestoreResult success() const {
    RestoreResult result;
    result.code = RestoreCode::Ok;
    result.offset = m_source.position();
    result.bucket = kNoBucket;
    result.bytes_read = m_bytes_read;
    result.buckets_seen = m_buckets_consumed;
    result.elements_decoded = m_elements_decoded;
    result.temp_bytes_planned = m_temp_bytes_planned;
    return result;
  }

  /**
   * Single read chokepoint: byte quota and authorized-range containment are
   * checked before the source is touched.
   */
  RestoreResult read_bytes(std::uint8_t* dst, std::size_t n) {
    const std::size_t at = m_source.position();

    if (n > m_budget.max_bytes - m_bytes_read) {
      return fail(RestoreCode::BudgetExceeded, at, kNoBucket,
                  "a read would cross the actual-bytes-read budget");
    }

    if (n > m_source.range_size() - at) {
      return fail(RestoreCode::SourceEnded, at, kNoBucket,
                  "the authorized byte range ended before the read completed");
    }

    SourceStatus status;
    try {
      status = m_source.read(dst, n);
    } catch (const std::exception& e) {
      return fail(RestoreCode::IoError, at, kNoBucket,
                  std::string("source read threw: ") + e.what());
    } catch (...) {
      return fail(RestoreCode::IoError, at, kNoBucket,
                  "source read threw an unknown exception");
    }

    switch (status) {
      case SourceStatus::Ok:
        m_bytes_read += n;
        return RestoreResult{};
      case SourceStatus::End:
        return fail(RestoreCode::SourceEnded, at, kNoBucket,
                    "the source reported the end of the authorized range");
      case SourceStatus::IoError:
        return fail(RestoreCode::IoError, at, kNoBucket,
                    "the source reported an I/O error");
      case SourceStatus::Discontinuous:
        return fail(RestoreCode::RangeDiscontinuous, at, kNoBucket,
                    "the authorized byte range is discontinuous");
    }

    return fail(RestoreCode::IoError, at, kNoBucket,
                "the source returned an unknown read status");
  }

  template <class T>
  RestoreResult read_trivial(T& value) {
    static_assert(std::is_trivially_copyable<T>::value,
                  "read_trivial requires a trivially copyable type");
    return read_bytes(reinterpret_cast<std::uint8_t*>(std::addressof(value)),
                      sizeof(T));
  }

  RestoreResult parse_header(Header& header) {
    header.off_version = m_source.position();
    std::uint64_t version = 0;
    RestoreResult result = read_trivial(version);
    if (!result) {
      return result;
    }
    header.version = version;
    if (version != kProtocolVersion) {
      return fail(RestoreCode::InvalidHeader, header.off_version, kNoBucket,
                  "unsupported serialization protocol version");
    }

    header.off_flag = m_source.position();
    std::int16_t hash_flag = 0;
    result = read_trivial(hash_flag);
    if (!result) {
      return result;
    }
    if (hash_flag != 0 && hash_flag != 1) {
      return fail(RestoreCode::InvalidHeader, header.off_flag, kNoBucket,
                  "hash-storage flag must be 0 or 1");
    }
    header.hash_stored = (hash_flag == 1);

    header.off_nb = m_source.position();
    std::uint64_t nb_elements = 0;
    result = read_trivial(nb_elements);
    if (!result) {
      return result;
    }
    if (nb_elements >
        static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
      return fail(RestoreCode::InvalidHeader, header.off_nb, kNoBucket,
                  "declared element count is too large for this platform");
    }
    header.nb_elements = static_cast<std::size_t>(nb_elements);

    header.off_bc = m_source.position();
    std::uint64_t bucket_count = 0;
    result = read_trivial(bucket_count);
    if (!result) {
      return result;
    }
    if (bucket_count >
        static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
      return fail(RestoreCode::InvalidHeader, header.off_bc, kNoBucket,
                  "declared bucket count is too large for this platform");
    }
    header.bucket_count = static_cast<std::size_t>(bucket_count);

    header.off_min_lf = m_source.position();
    float min_load_factor = 0.0f;
    result = read_trivial(min_load_factor);
    if (!result) {
      return result;
    }
    if (!detail_restore::valid_load_factor(
            min_load_factor, kMinLoadFactorMinimum, kMinLoadFactorMaximum)) {
      return fail(RestoreCode::InvalidHeader, header.off_min_lf, kNoBucket,
                  "invalid min_load_factor");
    }
    header.min_load_factor = min_load_factor;

    header.off_max_lf = m_source.position();
    float max_load_factor = 0.0f;
    result = read_trivial(max_load_factor);
    if (!result) {
      return result;
    }
    if (!detail_restore::valid_load_factor(
            max_load_factor, kMaxLoadFactorMinimum, kMaxLoadFactorMaximum)) {
      return fail(RestoreCode::InvalidHeader, header.off_max_lf, kNoBucket,
                  "invalid max_load_factor");
    }
    header.max_load_factor = max_load_factor;

    if (header.nb_elements > header.bucket_count) {
      return fail(RestoreCode::InvalidHeader, header.off_nb, kNoBucket,
                  "declared element count exceeds declared bucket count");
    }

    return RestoreResult{};
  }

  RestoreResult run_impl() {
    using CurrentPolicy = typename Map::restore_growth_policy;

    if (m_source.range_size() == 0) {
      return fail(RestoreCode::SourceEnded, 0, kNoBucket,
                  "authorized byte range is empty");
    }

    Header header;
    RestoreResult result = parse_header(header);
    if (!result) {
      return result;
    }

    // Structural feasibility check before any allocation: every bucket
    // record occupies at least the 2-byte distance marker, so the declared
    // bucket count cannot exceed the bytes left in the authorized range.
    // This rejects a corrupted/inflated count early, without touching the
    // temporary table or the decoder.
    const std::size_t bytes_after_header =
        m_source.range_size() - m_source.position();
    if (header.bucket_count > bytes_after_header / sizeof(std::int16_t)) {
      return fail(RestoreCode::InvalidHeader, header.off_bc, kNoBucket,
                  "declared bucket count cannot fit the authorized byte "
                  "range");
    }

    // Plan the temporary bucket count through the current GrowthPolicy. The
    // policy constructor rounds/adjusts the count in place. In layout mode
    // the declared count must already be a valid policy count.
    std::size_t planned_bucket_count = header.bucket_count;
    std::string policy_error;
    if (!detail_restore::adjust_policy_count<Map>(
            header.bucket_count, planned_bucket_count, policy_error)) {
      return fail(RestoreCode::LayoutMismatch, header.off_bc, kNoBucket,
                  "the current GrowthPolicy rejected the declared bucket "
                  "count: " +
                      policy_error);
    }

    if (m_mode == RestoreMode::LayoutPreserving &&
        planned_bucket_count != header.bucket_count) {
      return fail(RestoreCode::LayoutMismatch, header.off_bc, kNoBucket,
                  "declared bucket count is incompatible with the current "
                  "GrowthPolicy");
    }

    // The temporary table allocation quota is checked before allocating.
    m_temp_bytes_planned =
        Map::restore_bucket_array_bytes(planned_bucket_count);
    if (m_temp_bytes_planned > m_budget.max_temp_bytes) {
      return fail(RestoreCode::BudgetExceeded, m_bytes_read, 0,
                  "the temporary bucket-table allocation would cross the "
                  "temp-byte budget");
    }

    // Temporary state only; the target is not touched until the final swap.
    Map temp(planned_bucket_count, m_target.hash_function(),
             m_target.key_eq(), m_target.get_allocator());
    temp.min_load_factor(header.min_load_factor);
    temp.max_load_factor(header.max_load_factor);

    std::vector<RestoredRecord> records;

    for (std::size_t i = 0; i < header.bucket_count; ++i) {
      // Bucket-record quota: reject the next record before reading it.
      if (m_buckets_consumed >= m_budget.max_bucket_records) {
        return fail(RestoreCode::BudgetExceeded, m_source.position(), i,
                    "consumed bucket-record budget exhausted");
      }

      const std::size_t record_offset = m_source.position();

      std::int16_t dist_from_ideal = 0;
      result = read_trivial(dist_from_ideal);
      if (!result) {
        result.bucket = i;
        return result;
      }
      ++m_buckets_consumed;

      if (dist_from_ideal == kEmptyBucketMarker) {
        continue;
      }

      if (dist_from_ideal < 0 || dist_from_ideal > kMaxProbeDistance) {
        return fail(RestoreCode::InvalidRecord, record_offset, i,
                    "illegal per-bucket probe distance");
      }

      std::uint32_t truncated_hash = 0;
      if (header.hash_stored) {
        result = read_trivial(truncated_hash);
        if (!result) {
          result.bucket = i;
          return result;
        }
      }

      // Element quota: reject before decoding (and thus before constructing
      // the decoded value) the next element.
      if (m_elements_decoded >= m_budget.max_elements) {
        return fail(RestoreCode::BudgetExceeded, m_source.position(), i,
                    "decoded-element budget exhausted");
      }

      RecordReader reader(this);
      DecodedValue<typename Map::value_type> decoded{
          typename Map::value_type{}, 0};
      try {
        decoded = m_decoder(reader);
      } catch (const std::exception& e) {
        return fail(RestoreCode::InvalidRecord, record_offset, i,
                    std::string("record decoder threw: ") + e.what());
      } catch (...) {
        return fail(RestoreCode::InvalidRecord, record_offset, i,
                    "record decoder threw an unknown exception");
      }

      if (reader.failed()) {
        RestoreResult reader_result = reader.error();
        reader_result.bucket = i;
        reader_result.bytes_read = m_bytes_read;
        reader_result.buckets_seen = m_buckets_consumed;
        reader_result.elements_decoded = m_elements_decoded;
        reader_result.temp_bytes_planned = m_temp_bytes_planned;
        return reader_result;
      }

      if (decoded.consumed_bytes != reader.bytes_read()) {
        return fail(RestoreCode::InvalidRecord, record_offset, i,
                    "decoder-reported consumed bytes do not match the bytes "
                    "read through the bounded record view");
      }

      ++m_elements_decoded;
      records.push_back(RestoredRecord{
          i, record_offset, dist_from_ideal, truncated_hash,
          std::move(decoded.value)});
    }

    // Declared counts must agree with the records actually present.
    if (m_elements_decoded != header.nb_elements) {
      return fail(RestoreCode::InvalidRecord, m_source.position(),
                  header.bucket_count,
                  "declared element count does not match the number of "
                  "occupied bucket records");
    }

    // The authorized range must contain exactly the framed object.
    if (m_source.position() != m_source.range_size()) {
      return fail(RestoreCode::InvalidRecord, m_source.position(),
                  header.bucket_count,
                  "unconsumed bytes remain after the last bucket record");
    }

    // Logical key duplicates are rejected in every mode, using the target's
    // current KeyEqual rather than raw operator==.
    const typename Map::key_equal key_equal = m_target.key_eq();
    for (std::size_t a = 0; a < records.size(); ++a) {
      for (std::size_t b = a + 1; b < records.size(); ++b) {
        if (key_equal(records[a].value.first, records[b].value.first)) {
          return fail(RestoreCode::DuplicateKey, records[b].offset,
                      records[b].bucket,
                      "duplicate logical key in the restored snapshot");
        }
      }
    }

    if (m_mode == RestoreMode::LayoutPreserving) {
      if (header.hash_stored != Map::restore_stores_hash()) {
        return fail(RestoreCode::LayoutMismatch, header.off_flag, kNoBucket,
                    "the serialized hash-storage flag does not match the "
                    "current map's StoreHash setting");
      }

      std::size_t validation_count = header.bucket_count;
      CurrentPolicy validation_policy(validation_count);
      const typename Map::hasher hasher = m_target.hash_function();

      for (const RestoredRecord& record : records) {
        const typename Map::key_type& key = record.value.first;
        const std::size_t hash = hasher(key);

        if (header.hash_stored) {
          const std::uint32_t current_truncated =
              static_cast<std::uint32_t>(hash);
          if (current_truncated != record.hash) {
            return fail(RestoreCode::LayoutMismatch, record.offset,
                        record.bucket,
                        "the stored truncated hash does not match the current "
                        "Hash");
          }
        }

        const std::size_t ideal_bucket =
            validation_policy.bucket_for_hash(hash);
        std::size_t expected_bucket = ideal_bucket;
        for (std::int16_t step = 0; step < record.dist; ++step) {
          expected_bucket = detail_restore::advance_bucket<CurrentPolicy>(
              expected_bucket, header.bucket_count);
        }

        if (expected_bucket != record.bucket) {
          return fail(RestoreCode::LayoutMismatch, record.offset,
                      record.bucket,
                      "the declared probe distance does not place the key at "
                      "its recorded bucket under the current Hash and "
                      "GrowthPolicy");
        }
      }

      // Materialize the exact validated arrangement in the temporary table.
      for (RestoredRecord& record : records) {
        temp.restore_place_record(record.bucket, record.dist, record.hash,
                                  std::move(record.value));
      }

      const std::size_t failing_bucket =
          temp.restore_verify_installed_layout();
      if (failing_bucket != kNoBucket) {
        std::size_t failing_offset = m_source.position();
        for (const RestoredRecord& record : records) {
          if (record.bucket == failing_bucket) {
            failing_offset = record.offset;
            break;
          }
        }
        return fail(RestoreCode::LayoutMismatch, failing_offset,
                    failing_bucket,
                    "the installed layout is not resolvable by the current "
                    "lookup path");
      }
    } else {
      // Rebuild mode: old distances/positions are ignored; insert decoded
      // values with the current Hash/KeyEqual/GrowthPolicy.
      for (RestoredRecord& record : records) {
        auto insertion = temp.insert(std::move(record.value));
        if (!insertion.second) {
          return fail(RestoreCode::DuplicateKey, record.offset, record.bucket,
                      "duplicate logical key detected while rebuilding the "
                      "temporary table");
        }
      }
    }

    // Whole snapshot passed: replace the target exactly once. The previous
    // target state is destroyed together with `temp` after the swap.
    m_target.swap(temp);
    return success();
  }

  Map& m_target;
  RestoreSource& m_source;
  Decoder& m_decoder;
  const RestoreBudget& m_budget;
  RestoreMode m_mode;

  std::size_t m_bytes_read = 0;
  std::size_t m_buckets_consumed = 0;
  std::size_t m_elements_decoded = 0;
  std::size_t m_temp_bytes_planned = 0;
};

/**
 * Checked recovery entry for `tsl::robin_map`'s serialize protocol.
 *
 * `target` is the map to replace on success (it is left unchanged on any
 * failure). `source` is the sequential read-only source over the approved
 * half-open byte range. `decoder` is a callable with signature
 * `DecodedValue<Map::value_type> operator()(RecordReader&)`; the library
 * gives it one bounded record view at a time. `budget` sets the four
 * quotas and `mode` selects layout-preserving verification or rebuild.
 */
template <class Map, class Decoder>
RestoreResult restore_checked(
    Map& target, RestoreSource& source, Decoder& decoder,
    const RestoreBudget& budget = RestoreBudget::unlimited(),
    RestoreMode mode = RestoreMode::LayoutPreserving) {
  RestoreEngine<Map, Decoder> engine(target, source, decoder, budget, mode);
  return engine.run();
}

}  // namespace restore
}  // namespace tsl

#endif  // TSL_ROBIN_RESTORE_H
