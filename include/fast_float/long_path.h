#ifndef FASTFLOAT_LONG_PATH_H
#define FASTFLOAT_LONG_PATH_H

// Cold extraction for very long decimal inputs (>19 significant digits) on
// the measured char / '.' / little-endian / decimal formats. The hot range
// parser has already validated the input and flagged too_many_digits; this
// helper rebuilds the parsed_number_string_t that the store_spans=true
// re-parse would produce -- the truncated 19-digit mantissa/exponent and the
// integer/fraction spans -- in one SWAR-accelerated scan, avoiding the slow
// path's second full tokenization. The caller then runs the usual
// from_chars_advanced(pns, value) resolution (Eisel-Lemire filter and the
// exact digit comparison).
//
// Unsupported shapes return false and the caller uses the proven
// parse_number_string_impl reparse. Everything here is cold; the short-number
// hot path in parse_number.h is untouched.

#include "ascii_number.h"
#include "float_common.h"

namespace fast_float {

namespace long_path_detail {

// Advance p over a maximal run of ASCII digits [p, end), using 8-byte SWAR
// classification. Returns the first position that is not a digit (or end).
fastfloat_really_inline char const *
skip_digit_run(char const *p, char const *end) noexcept {
  while (end - p >= 8) {
    uint64_t v;
    std::memcpy(&v, p, sizeof(uint64_t));
    if (is_made_of_eight_digits_fast(v)) {
      p += 8;
      continue;
    }
    uint64_t const non_digit =
        ((v + 0x4646464646464646ULL) | (v - 0x3030303030303030ULL)) &
        0x8080808080808080ULL;
    unsigned const first = unsigned(countr_zero_64(non_digit)) >> 3;
    p += first;
    break;
  }
  while (p != end && *p >= '0' && *p <= '9') {
    ++p;
  }
  return p;
}

} // namespace long_path_detail

// Fills out_pns with the same fields as a store_spans=true long re-parse for
// the supported shape. Returns false when the general parser should be used.
template <typename UC>
fastfloat_never_inline bool
fast_long_extract(UC const *first, UC const *last,
                  parse_options_t<UC> options,
                  parsed_number_string_t<UC> &out_pns) noexcept {
  if (!std::is_same<UC, char>::value || options.decimal_point != UC('.') ||
      FASTFLOAT_IS_BIG_ENDIAN == 1 ||
      (uint64_t(options.format) &
       uint64_t(detail::basic_fortran_fmt | detail::basic_javascript_fmt |
                chars_format::hex)) != 0) {
    return false;
  }
  char const *p = reinterpret_cast<char const *>(first);
  char const *const end = reinterpret_cast<char const *>(last);
  if (p == end) {
    return false;
  }

  bool const negative = (*p == '-');
  if (*p == '-') {
    ++p;
  } else if (*p == '+') {
    return false;
  }
  char const *const digit_start = p;

  char const *const int_start = p;
  char const *int_end = long_path_detail::skip_digit_run(p, end);
  p = int_end;
  char const *frac_start = nullptr;
  char const *frac_end = nullptr;
  if (p != end && *p == '.') {
    ++p;
    frac_start = p;
    frac_end = long_path_detail::skip_digit_run(p, end);
    p = frac_end;
  }
  if (int_end == int_start &&
      (frac_start == nullptr || frac_end == frac_start)) {
    return false;
  }

  int64_t exp_number = 0;
  char const *match_end = p;
  if (p != end && (*p == 'e' || *p == 'E')) {
    char const *ep = p + 1;
    bool neg_exp = false;
    if (ep != end && (*ep == '-' || *ep == '+')) {
      neg_exp = (*ep == '-');
      ++ep;
    }
    char const *const exp_digits = ep;
    while (ep != end && *ep >= '0' && *ep <= '9') {
      if (exp_number < (int64_t(1) << 59)) {
        exp_number = exp_number * 10 + int64_t(*ep - '0');
      }
      ++ep;
    }
    if (ep == exp_digits) {
      return false;
    }
    exp_number = neg_exp ? -exp_number : exp_number;
    match_end = ep;
  }

  // Truncated first-19-digit mantissa and exponent, exactly as
  // parse_number_string_impl's long-digit recompute.
  constexpr uint64_t min_19 = 1000000000000000000ULL;
  uint64_t m19 = 0;
  char const *cursor = digit_start;
  while (m19 < min_19 && cursor != int_end) {
    m19 = m19 * 10 + uint64_t(*cursor - '0');
    ++cursor;
  }
  int64_t q;
  if (m19 >= min_19) {
    q = int_end - cursor + exp_number;
  } else {
    if (frac_start == nullptr) {
      return false;
    }
    cursor = frac_start;
    while (m19 < min_19 && cursor != frac_end) {
      m19 = m19 * 10 + uint64_t(*cursor - '0');
      ++cursor;
    }
    q = frac_start - cursor + exp_number;
  }

  out_pns = parsed_number_string_t<UC>{};
  out_pns.valid = true;
  out_pns.error = parse_error::no_error;
  out_pns.negative = negative;
  out_pns.too_many_digits = true;
  out_pns.mantissa = m19;
  out_pns.exponent = q;
  out_pns.lastmatch = reinterpret_cast<UC const *>(match_end);
  out_pns.integer = span<UC const>(reinterpret_cast<UC const *>(int_start),
                                   size_t(int_end - int_start));
  if (frac_start != nullptr) {
    out_pns.fraction = span<UC const>(reinterpret_cast<UC const *>(frac_start),
                                     size_t(frac_end - frac_start));
  }
  return true;
}

} // namespace fast_float

#endif
