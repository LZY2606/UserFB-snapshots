#ifndef SIMDJSON_DUPLICATE_KEY_PRECHECK_H
#define SIMDJSON_DUPLICATE_KEY_PRECHECK_H

/**
 * @file simdjson/duplicate_key_precheck.h
 *
 * Independent duplicate-key precheck for the simdjson C++ On-Demand front end.
 *
 * Two readers can disagree on a document that repeats an object member name:
 * a reader that keeps the first member and a reader that keeps the last member
 * may reach different conclusions from the same byte string. This entry point
 * scans one complete padded JSON document with a strict recursive-descent
 * grammar validator, decodes every object key to its UTF-8 bytes, and reports
 * the first pair of equal keys inside one object.
 *
 * The scan is deliberately independent of `simdjson::ondemand::parser`:
 * On-Demand iteration is lazy and a value that is never visited is never
 * syntax-checked, whereas this precheck validates every value of the document
 * even after a duplicate has been found. The original On-Demand key lookup
 * contract is unchanged by this header.
 *
 * All reported positions are plain byte offsets into the caller's buffer. The
 * result owns no pointer or string view into the input, so the offsets remain
 * usable after the input buffer or any parser has been destroyed or reused.
 *
 * The entry point lives in `namespace simdjson` as a standalone companion to
 * the On-Demand API, mirroring `simdjson::minify`. It is pulled in by
 * `simdjson/ondemand.h` and therefore by `simdjson.h`.
 */

#include "simdjson/padded_string.h"
#include "simdjson/padded_string-inl.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace simdjson {

/**
 * Conclusion of a duplicate-key precheck.
 */
enum class duplicate_precheck_status {
  /** The whole input reached its end, the grammar is valid and no object repeats a decoded key. */
  valid_unique = 0,
  /** The whole input reached its end and the grammar is valid, but at least one object repeats a key. */
  duplicate_key = 1,
  /** The input is not valid JSON. `duplicate_precheck_result::error_offset` marks the detected byte. */
  syntax_error = 2,
  /** A configured budget cap was reached before the scan could finish. */
  budget_exceeded = 3
};

/**
 * Which budget cap was exhausted, when the status is `budget_exceeded`.
 */
enum class duplicate_precheck_budget_limit {
  /** No budget cap was hit. */
  none = 0,
  /** The cap on simultaneously open objects was exceeded. */
  active_objects = 1,
  /** The cap on decoded key bytes held by open objects was exceeded. */
  decoded_key_bytes = 2
};

/**
 * A byte interval `[begin, end)` in the original input bytes.
 *
 * For a key interval the range starts at the opening double quote and ends one
 * byte after the closing double quote, so the quotes are included and the
 * whitespace before the colon is excluded.
 */
struct duplicate_key_span {
  /** Byte offset of the first byte of the interval. */
  std::size_t begin;
  /** Byte offset one past the last byte of the interval. */
  std::size_t end;
};

/**
 * The first pair of equal decoded keys found in one object.
 *
 * "First" is determined by the byte position of the second occurrence: among
 * all repeated pairs in the document, this is the pair whose second key starts
 * earliest. `first` is the interval of the earlier occurrence and `second` is
 * the interval of the later occurrence. Both intervals include their quotes.
 */
struct duplicate_key_pair {
  /** Interval of the first occurrence of the repeated key. */
  duplicate_key_span first;
  /** Interval of the second occurrence of the repeated key. */
  duplicate_key_span second;
  /** Byte offset of the opening `{` of the object that contains the pair. */
  std::size_t object_start;
};

/**
 * Resource budget for one precheck call.
 *
 * Both caps count live scan state and are released when an object ends: the
 * object slot and the decoded key bytes of that object's key table are given
 * back, so sequential sibling objects and arrays of objects do not accumulate
 * against the caps. A zero value means unlimited.
 */
struct duplicate_precheck_budget {
  /**
   * Maximum number of objects that may be open at the same time (the object
   * nesting depth, including the root object). Zero means unlimited.
   */
  std::size_t max_active_objects;
  /**
   * Maximum total number of decoded UTF-8 key bytes retained in the key
   * tables of all currently open objects. Only distinct decoded keys contribute
   * bytes; repeated occurrences of an already stored key add nothing. Zero
   * means unlimited.
   */
  std::size_t max_decoded_key_bytes;

  /** Unlimited budget. */
  duplicate_precheck_budget() noexcept
      : max_active_objects(0), max_decoded_key_bytes(0) {}

  /**
   * @param max_active_objects_ See `max_active_objects`.
   * @param max_decoded_key_bytes_ See `max_decoded_key_bytes`.
   */
  duplicate_precheck_budget(std::size_t max_active_objects_,
                            std::size_t max_decoded_key_bytes_) noexcept
      : max_active_objects(max_active_objects_),
        max_decoded_key_bytes(max_decoded_key_bytes_) {}
};

/**
 * Result of one `precheck_duplicate_keys` call.
 *
 * The structure contains only value data (offsets and counters). It never
 * references the input buffer.
 */
struct duplicate_precheck_result {
  /** The distinguished conclusion. */
  duplicate_precheck_status status;
  /** The first repeated pair; valid when `status == duplicate_key`. */
  duplicate_key_pair duplicate;
  /** Byte offset where a syntax error or budget violation was detected. */
  std::size_t error_offset;
  /** Which budget cap was hit, for `status == budget_exceeded`. */
  duplicate_precheck_budget_limit budget_limit;
  /** Total number of objects entered during the scan. */
  std::size_t objects_opened;
  /** Number of objects still open when the scan terminated (zero on a complete scan). */
  std::size_t active_objects;
  /** Total decoded key bytes produced while decoding every key occurrence. */
  std::size_t decoded_key_bytes;
  /** Decoded key bytes retained by open objects when the scan terminated. */
  std::size_t live_decoded_key_bytes;
  /** Number of input bytes consumed when the scan terminated. */
  std::size_t bytes_scanned;

  /** A result initialized to the safe "not yet classified" state. */
  duplicate_precheck_result() noexcept
      : status(duplicate_precheck_status::syntax_error),
        duplicate(),
        error_offset(0),
        budget_limit(duplicate_precheck_budget_limit::none),
        objects_opened(0),
        active_objects(0),
        decoded_key_bytes(0),
        live_decoded_key_bytes(0),
        bytes_scanned(0) {}
};

namespace duplicate_precheck_detail {

/** Internal scan outcome. */
enum class scan_outcome {
  ok,
  syntax_error,
  budget_exceeded
};

/**
 * Strict single-document JSON scanner with per-object decoded-key tables.
 *
 * The scanner is a recursive descent over the raw bytes. Every value is fully
 * consumed and validated; duplicate discovery only records a pair and never
 * short-circuits the walk.
 */
class scanner {
public:
  scanner(const char *json, std::size_t length,
          const duplicate_precheck_budget &budget) noexcept
      : json_(json), length_(length), budget_(budget), pos_(0), live_key_bytes_(0),
        have_pair_(false) {}

  /** Run the complete scan and return the classified result. */
  duplicate_precheck_result run() {
    if (json_ == nullptr || length_ == 0) {
      return finish_syntax_error(0);
    }
    scan_outcome outcome = parse_value();
    if (outcome != scan_outcome::ok) {
      return finish_terminated();
    }
    skip_whitespace();
    if (pos_ != length_) {
      record_syntax_error(pos_);
      return finish_terminated();
    }
    result_.bytes_scanned = pos_;
    result_.active_objects = objects_.size();
    result_.live_decoded_key_bytes = live_key_bytes_;
    result_.status = have_pair_ ? duplicate_precheck_status::duplicate_key
                                : duplicate_precheck_status::valid_unique;
    return result_;
  }

private:
  struct first_occurrence {
    std::size_t begin;
    std::size_t end;
  };

  struct object_scope {
    explicit object_scope(std::size_t start) noexcept : start(start), decoded_bytes(0) {}
    std::size_t start;
    std::size_t decoded_bytes;
    std::unordered_map<std::string, first_occurrence> keys;
  };

  const char *json_;
  std::size_t length_;
  duplicate_precheck_budget budget_;
  std::size_t pos_;
  duplicate_precheck_result result_;
  std::vector<object_scope> objects_;
  std::size_t live_key_bytes_;
  bool have_pair_;
  duplicate_key_pair best_pair_;

  static int hex_digit_value(unsigned char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  }

  static bool is_decimal_digit(char c) noexcept { return c >= '0' && c <= '9'; }

  static void append_utf8(std::string &out, std::uint32_t codepoint) {
    if (codepoint < 0x80U) {
      out.push_back(static_cast<char>(codepoint));
    } else if (codepoint < 0x800U) {
      out.push_back(static_cast<char>(0xC0U | (codepoint >> 6)));
      out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    } else if (codepoint < 0x10000U) {
      out.push_back(static_cast<char>(0xE0U | (codepoint >> 12)));
      out.push_back(static_cast<char>(0x80U | ((codepoint >> 6) & 0x3FU)));
      out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    } else {
      out.push_back(static_cast<char>(0xF0U | (codepoint >> 18)));
      out.push_back(static_cast<char>(0x80U | ((codepoint >> 12) & 0x3FU)));
      out.push_back(static_cast<char>(0x80U | ((codepoint >> 6) & 0x3FU)));
      out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    }
  }

  /** Parse four hex digits at `start`; requires `start + 4 <= length_`. */
  bool parse_hex4(std::size_t start, std::uint32_t &value) const {
    if (start + 4 > length_) return false;
    std::uint32_t parsed = 0;
    for (std::size_t i = 0; i < 4; ++i) {
      int digit = hex_digit_value(static_cast<unsigned char>(json_[start + i]));
      if (digit < 0) return false;
      parsed = (parsed << 4) | static_cast<std::uint32_t>(digit);
    }
    value = parsed;
    return true;
  }

  /**
   * Validate the raw UTF-8 sequence beginning at `start`.
   * @return the sequence length in bytes, or zero when the sequence is invalid.
   */
  std::size_t utf8_sequence_length(std::size_t start) const {
    const unsigned char *bytes = reinterpret_cast<const unsigned char *>(json_);
    std::size_t remaining = length_ - start;
    unsigned char lead = bytes[start];
    std::size_t expected = 0;
    std::uint32_t codepoint = 0;
    if ((lead & 0xE0U) == 0xC0U) {
      if (lead < 0xC2U) return 0; // Reject C0/C1 overlong leads.
      expected = 2;
      codepoint = lead & 0x1FU;
    } else if ((lead & 0xF0U) == 0xE0U) {
      expected = 3;
      codepoint = lead & 0x0FU;
    } else if ((lead & 0xF8U) == 0xF0U) {
      expected = 4;
      codepoint = lead & 0x07U;
    } else {
      return 0; // Continuation byte or unsupported lead.
    }
    if (remaining < expected) return 0;
    for (std::size_t k = 1; k < expected; ++k) {
      unsigned char continuation = bytes[start + k];
      if ((continuation & 0xC0U) != 0x80U) return 0;
      codepoint = (codepoint << 6) | (continuation & 0x3FU);
    }
    if (expected == 2 && codepoint < 0x80U) return 0;
    if (expected == 3 && codepoint < 0x800U) return 0;
    if (expected == 4 && codepoint < 0x10000U) return 0;
    if (codepoint >= 0xD800U && codepoint <= 0xDFFFU) return 0; // Encoded surrogate.
    if (codepoint > 0x10FFFFU) return 0;
    return expected;
  }

  void skip_whitespace() noexcept {
    while (pos_ < length_) {
      char c = json_[pos_];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  void record_syntax_error(std::size_t offset) {
    result_.status = duplicate_precheck_status::syntax_error;
    result_.error_offset = offset;
  }

  duplicate_precheck_result finish_syntax_error(std::size_t offset) {
    record_syntax_error(offset);
    result_.active_objects = objects_.size();
    result_.live_decoded_key_bytes = live_key_bytes_;
    result_.bytes_scanned = pos_;
    return result_;
  }

  duplicate_precheck_result finish_terminated() {
    result_.active_objects = objects_.size();
    result_.live_decoded_key_bytes = live_key_bytes_;
    result_.bytes_scanned = pos_;
    return result_;
  }

  scan_outcome syntax_failure(std::size_t offset) {
    record_syntax_error(offset);
    return scan_outcome::syntax_error;
  }

  scan_outcome budget_failure(duplicate_precheck_budget_limit limit,
                              std::size_t offset) {
    result_.status = duplicate_precheck_status::budget_exceeded;
    result_.budget_limit = limit;
    result_.error_offset = offset;
    return scan_outcome::budget_exceeded;
  }

  /**
   * Parse a JSON string token at `pos_`, which must point at the opening quote.
   * On success `token_begin` is the opening quote offset and `token_end` is one
   * past the closing quote. When `decoded` is non-null it receives the decoded
   * UTF-8 bytes (escapes resolved, raw UTF-8 copied through).
   */
  scan_outcome parse_string(std::size_t &token_begin, std::size_t &token_end,
                            std::string *decoded) {
    token_begin = pos_;
    if (pos_ >= length_ || json_[pos_] != '"') {
      return syntax_failure(pos_);
    }
    ++pos_; // Consume the opening quote.
    const unsigned char *bytes = reinterpret_cast<const unsigned char *>(json_);
    while (pos_ < length_) {
      unsigned char c = bytes[pos_];
      if (c == '"') {
        token_end = pos_ + 1;
        ++pos_; // Consume the closing quote.
        return scan_outcome::ok;
      }
      if (c == '\\') {
        if (pos_ + 1 >= length_) return syntax_failure(pos_);
        unsigned char escape = bytes[pos_ + 1];
        switch (escape) {
          case '"':
            if (decoded != nullptr) decoded->push_back('"');
            pos_ += 2;
            break;
          case '\\':
            if (decoded != nullptr) decoded->push_back('\\');
            pos_ += 2;
            break;
          case '/':
            if (decoded != nullptr) decoded->push_back('/');
            pos_ += 2;
            break;
          case 'b':
            if (decoded != nullptr) decoded->push_back('\b');
            pos_ += 2;
            break;
          case 'f':
            if (decoded != nullptr) decoded->push_back('\f');
            pos_ += 2;
            break;
          case 'n':
            if (decoded != nullptr) decoded->push_back('\n');
            pos_ += 2;
            break;
          case 'r':
            if (decoded != nullptr) decoded->push_back('\r');
            pos_ += 2;
            break;
          case 't':
            if (decoded != nullptr) decoded->push_back('\t');
            pos_ += 2;
            break;
          case 'u': {
            std::uint32_t codepoint = 0;
            if (!parse_hex4(pos_ + 2, codepoint)) return syntax_failure(pos_ + 2);
            if (codepoint >= 0xD800U && codepoint <= 0xDBFFU) {
              // A high surrogate must be immediately followed by a low surrogate escape.
              if (pos_ + 12 > length_ || bytes[pos_ + 6] != '\\' ||
                  bytes[pos_ + 7] != 'u') {
                return syntax_failure(pos_ + 6);
              }
              std::uint32_t low = 0;
              if (!parse_hex4(pos_ + 8, low)) return syntax_failure(pos_ + 8);
              if (low < 0xDC00U || low > 0xDFFFU) return syntax_failure(pos_ + 8);
              codepoint = 0x10000U + ((codepoint - 0xD800U) << 10) + (low - 0xDC00U);
              if (decoded != nullptr) append_utf8(*decoded, codepoint);
              pos_ += 12;
            } else if (codepoint >= 0xDC00U && codepoint <= 0xDFFFU) {
              return syntax_failure(pos_ + 2); // Lone low surrogate.
            } else {
              if (decoded != nullptr) append_utf8(*decoded, codepoint);
              pos_ += 6;
            }
            break;
          }
          default:
            return syntax_failure(pos_ + 1); // Unknown escape.
        }
        continue;
      }
      if (c < 0x20U) return syntax_failure(pos_); // Unescaped control character.
      if (c < 0x80U) {
        if (decoded != nullptr) decoded->push_back(static_cast<char>(c));
        ++pos_;
      } else {
        std::size_t sequence_length = utf8_sequence_length(pos_);
        if (sequence_length == 0) return syntax_failure(pos_);
        if (decoded != nullptr) decoded->append(json_ + pos_, sequence_length);
        pos_ += sequence_length;
      }
    }
    return syntax_failure(length_); // Unterminated string.
  }

  scan_outcome parse_literal(const char *literal) {
    std::size_t literal_length = std::strlen(literal);
    if (pos_ + literal_length > length_ ||
        std::memcmp(json_ + pos_, literal, literal_length) != 0) {
      return syntax_failure(pos_);
    }
    pos_ += literal_length;
    return scan_outcome::ok;
  }

  scan_outcome parse_number() {
    std::size_t start = pos_;
    if (json_[pos_] == '-') ++pos_;
    if (pos_ >= length_) return syntax_failure(pos_);
    if (json_[pos_] == '0') {
      ++pos_;
    } else if (json_[pos_] >= '1' && json_[pos_] <= '9') {
      while (pos_ < length_ && is_decimal_digit(json_[pos_])) ++pos_;
    } else {
      return syntax_failure(start);
    }
    if (pos_ < length_ && json_[pos_] == '.') {
      ++pos_;
      std::size_t fraction_digits = 0;
      while (pos_ < length_ && is_decimal_digit(json_[pos_])) {
        ++pos_;
        ++fraction_digits;
      }
      if (fraction_digits == 0) return syntax_failure(pos_);
    }
    if (pos_ < length_ && (json_[pos_] == 'e' || json_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < length_ && (json_[pos_] == '+' || json_[pos_] == '-')) ++pos_;
      std::size_t exponent_digits = 0;
      while (pos_ < length_ && is_decimal_digit(json_[pos_])) {
        ++pos_;
        ++exponent_digits;
      }
      if (exponent_digits == 0) return syntax_failure(pos_);
    }
    return scan_outcome::ok;
  }

  scan_outcome parse_value() {
    skip_whitespace();
    if (pos_ >= length_) return syntax_failure(length_);
    char c = json_[pos_];
    switch (c) {
      case '{':
        return parse_object();
      case '[':
        return parse_array();
      case '"': {
        std::size_t token_begin = 0;
        std::size_t token_end = 0;
        return parse_string(token_begin, token_end, nullptr);
      }
      case 't':
        return parse_literal("true");
      case 'f':
        return parse_literal("false");
      case 'n':
        return parse_literal("null");
      case '-':
      case '0':
      case '1':
      case '2':
      case '3':
      case '4':
      case '5':
      case '6':
      case '7':
      case '8':
      case '9':
        return parse_number();
      default:
        return syntax_failure(pos_);
    }
  }

  scan_outcome parse_array() {
    ++pos_; // Consume '['.
    skip_whitespace();
    if (pos_ >= length_) return syntax_failure(length_);
    if (json_[pos_] == ']') {
      ++pos_;
      return scan_outcome::ok;
    }
    while (true) {
      scan_outcome value_status = parse_value();
      if (value_status != scan_outcome::ok) return value_status;
      skip_whitespace();
      if (pos_ >= length_) return syntax_failure(length_);
      if (json_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (json_[pos_] == ']') {
        ++pos_;
        return scan_outcome::ok;
      }
      return syntax_failure(pos_);
    }
  }

  scan_outcome parse_object() {
    const std::size_t object_start = pos_;
    ++pos_; // Consume '{'.
    if (budget_.max_active_objects != 0 &&
        objects_.size() + 1 > budget_.max_active_objects) {
      return budget_failure(duplicate_precheck_budget_limit::active_objects,
                            object_start);
    }
    result_.objects_opened += 1;
    objects_.push_back(object_scope(object_start));

    skip_whitespace();
    if (pos_ >= length_) return syntax_failure(length_);
    if (json_[pos_] == '}') {
      ++pos_;
      objects_.pop_back(); // Empty object: its key table holds no bytes.
      return scan_outcome::ok;
    }

    while (true) {
      skip_whitespace();
      if (pos_ >= length_) return syntax_failure(length_);
      if (json_[pos_] != '"') return syntax_failure(pos_);

      std::size_t key_begin = 0;
      std::size_t key_end = 0;
      std::string decoded_key;
      scan_outcome key_status = parse_string(key_begin, key_end, &decoded_key);
      if (key_status != scan_outcome::ok) return key_status;
      result_.decoded_key_bytes += decoded_key.size();

      // The current object is always the back scope while its own key is being
      // handled; nested values have not been parsed yet in this iteration.
      object_scope &scope = objects_.back();
      std::unordered_map<std::string, first_occurrence>::iterator existing =
          scope.keys.find(decoded_key);
      if (existing == scope.keys.end()) {
        const std::size_t key_bytes = decoded_key.size();
        if (budget_.max_decoded_key_bytes != 0 &&
            live_key_bytes_ + key_bytes > budget_.max_decoded_key_bytes) {
          return budget_failure(duplicate_precheck_budget_limit::decoded_key_bytes,
                                 key_begin);
        }
        scope.keys.emplace(decoded_key, first_occurrence{key_begin, key_end});
        scope.decoded_bytes += key_bytes;
        live_key_bytes_ += key_bytes;
      } else {
        // A repeated decoded key inside this object. Selection by the second
        // occurrence offset keeps the earliest pair even if later pairs exist.
        if (!have_pair_ || key_begin < best_pair_.second.begin) {
          best_pair_.first.begin = existing->second.begin;
          best_pair_.first.end = existing->second.end;
          best_pair_.second.begin = key_begin;
          best_pair_.second.end = key_end;
          best_pair_.object_start = object_start;
          have_pair_ = true;
          result_.duplicate = best_pair_;
        }
      }

      skip_whitespace();
      if (pos_ >= length_ || json_[pos_] != ':') return syntax_failure(pos_);
      ++pos_; // Consume ':'.

      // The value is always fully parsed and validated, including when this
      // object already contains a duplicate key. Nested objects push and pop
      // their own scopes, so the current object is back again afterwards.
      scan_outcome value_status = parse_value();
      if (value_status != scan_outcome::ok) return value_status;

      skip_whitespace();
      if (pos_ >= length_) return syntax_failure(length_);
      if (json_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (json_[pos_] == '}') {
        ++pos_;
        // Release this object's slot and its live decoded-key budget.
        const std::size_t released_key_bytes = objects_.back().decoded_bytes;
        objects_.pop_back();
        live_key_bytes_ -= released_key_bytes;
        return scan_outcome::ok;
      }
      return syntax_failure(pos_);
    }
  }
};

} // namespace duplicate_precheck_detail

/**
 * Precheck one complete JSON document supplied as a byte buffer.
 *
 * The buffer must contain the complete JSON text of length `length`; no
 * padding is required by this scanner because every access is bounds checked.
 *
 * @param json Pointer to the complete JSON bytes. May be null only when length is zero.
 * @param length Number of JSON bytes (excluding any padding).
 * @param budget Object and decoded-key-byte caps; defaults to unlimited.
 * @return The classified `duplicate_precheck_result`.
 */
inline duplicate_precheck_result precheck_duplicate_keys(
    const char *json, std::size_t length,
    const duplicate_precheck_budget &budget = duplicate_precheck_budget()) {
  duplicate_precheck_detail::scanner scanner(json, length, budget);
  return scanner.run();
}

/**
 * Precheck one complete padded JSON document.
 *
 * @param json A complete `simdjson::padded_string` holding the JSON text.
 * @param budget Object and decoded-key-byte caps; defaults to unlimited.
 * @return The classified `duplicate_precheck_result`.
 */
inline duplicate_precheck_result precheck_duplicate_keys(
    const simdjson::padded_string &json,
    const duplicate_precheck_budget &budget = duplicate_precheck_budget()) {
  return precheck_duplicate_keys(json.data(), json.size(), budget);
}

} // namespace simdjson

#endif // SIMDJSON_DUPLICATE_KEY_PRECHECK_H
