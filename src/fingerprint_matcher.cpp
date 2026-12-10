// Copyright (C) 2016  Lukas Lalinsky
// Distributed under the MIT license, see the LICENSE file for details.

#include <algorithm>
#include <numeric>
#include <array>
#include <cstdint>
#include <iostream>
#include <vector>
#include "fingerprint_matcher.h"
#include "fingerprinter_configuration.h"
#include "utils.h"
#include "utils/gaussian_filter.h"
#include "utils/gradient.h"
#include "debug.h"

namespace chromaprint {

namespace {

/* The coarse hash uses the top ALIGN_BITS (see the #define below) bits. */
constexpr size_t kAlignBits = 12;
constexpr size_t kAlignBucketCount = 1u << kAlignBits;

/*
 * A bucket with at most this many fp1/fp2 position pairs is counted by
 * enumerating every pair directly (the same increments the original
 * sorted-offset scan produced).
 */
constexpr size_t kNaivePairLimit = 1u << 18;

/*
 * Add the lag-histogram contribution of one pair of contiguous position
 * runs to `slope_diff`, the range-add difference array of the first
 * difference of the lag histogram.
 *
 * Run A covers fp1 positions [a0, a0 + la) and run B covers fp2 positions
 * [b0, b0 + lb). For a lag d = i - j the histogram bin is k = d + fp2_size.
 * The number of pairs (i, j) landing in bin k is the overlap of two
 * intervals, i.e. a discrete trapezoid. Its first difference is a +1 ramp
 * (rising edge) followed by a -1 ramp (falling edge); each ramp is added
 * to S[k] = C[k] - C[k-1] through four endpoint updates total. Reconstructing
 * S and then C with two prefix sums yields exactly the per-bin pair counts,
 * identical to incrementing the histogram once per (i, j) pair.
 */
inline void AddRunPairTrapezoid(
	std::vector<int64_t> &slope_diff,
	size_t fp2_size,
	uint32_t a0, size_t la,
	uint32_t b0, size_t lb)
{
	const size_t k0 = fp2_size + static_cast<size_t>(a0) - static_cast<size_t>(b0);

	// +1 ramp of S over the rising edge, bins [up_lo, up_hi].
	const size_t up_lo = k0 - lb + 1;
	const size_t up_t_hi = (la <= lb) ? (la - lb) : 0;
	const size_t up_hi = k0 + up_t_hi;

	// -1 ramp of S over the falling edge, bins [dn_lo, dn_hi].
	const size_t dn_t_lo = (la <= lb) ? 0 : (la - lb);
	const size_t dn_lo = k0 + dn_t_lo + 1;
	const size_t dn_hi = k0 + la;

	// Range-add +1 on [up_lo, up_hi].
	slope_diff[up_lo] += 1;
	slope_diff[up_hi + 1] -= 1;

	// Range-add -1 on [dn_lo, dn_hi].
	slope_diff[dn_lo] -= 1;
	slope_diff[dn_hi + 1] += 1;
}

/* Collect maximal runs of consecutive positions in a sorted position list. */
inline void CollectPositionRuns(
	const uint32_t *positions, size_t count,
	std::vector<std::pair<uint32_t, uint32_t>> &runs)
{
	size_t start = 0;
	for (size_t i = 1; i <= count; i++) {
		if (i == count || positions[i] != positions[i - 1] + 1) {
			runs.emplace_back(positions[start], positions[i - 1] + 1);
			start = i;
		}
	}
}

} // namespace

/* fingerprint matcher settings */
#define ACOUSTID_MAX_BIT_ERROR 2
#define ACOUSTID_MAX_ALIGN_OFFSET 120
#define ACOUSTID_QUERY_START 80
#define ACOUSTID_QUERY_LENGTH 120
#define ACOUSTID_QUERY_BITS 28
#define ACOUSTID_QUERY_MASK (((1<<ACOUSTID_QUERY_BITS)-1)<<(32-ACOUSTID_QUERY_BITS))
#define ACOUSTID_QUERY_STRIP(x) ((x) & ACOUSTID_QUERY_MASK)

#define ALIGN_BITS 12
#define ALIGN_MASK ((1 << ALIGN_BITS) - 1)
#define ALIGN_STRIP(x) ((uint32_t)(x) >> (32 - ALIGN_BITS))

#define UNIQ_BITS 16
#define UNIQ_MASK ((1 << MATCH_BITS) - 1)
#define UNIQ_STRIP(x) ((uint32_t)(x) >> (32 - MATCH_BITS))

FingerprintMatcher::FingerprintMatcher(FingerprinterConfiguration *config)
	: m_config(config)
{
}

double FingerprintMatcher::GetHashTime(size_t i) const {
	return m_config->item_duration_in_seconds() * i;
}

double FingerprintMatcher::GetHashDuration(size_t i) const {
	return GetHashTime(i) + m_config->delay_in_seconds();
}

bool FingerprintMatcher::Match(const std::vector<uint32_t> &fp1, const std::vector<uint32_t> &fp2)
{
	return Match(fp1.data(), fp1.size(), fp2.data(), fp2.size());
}

bool FingerprintMatcher::Match(const uint32_t fp1_data[], size_t fp1_size, const uint32_t fp2_data[], size_t fp2_size)
{
	const uint32_t offset_mask = (1u << (32 - ALIGN_BITS - 1)) - 1;

	if (fp1_size + 1 >= offset_mask) {
		DEBUG("chromaprint::FingerprintMatcher::Match() -- Fingerprint 1 too long.");
		return false;
	}
	if (fp2_size + 1 >= offset_mask) {
		DEBUG("chromaprint::FingerprintMatcher::Match() -- Fingerprint 2 too long.");
		return false;
	}

	const size_t histogram_size = fp1_size + fp2_size;
	m_histogram.assign(histogram_size, 0);

	// Group fingerprint positions by their top-kAlignBits hash prefix.
	// The previous implementation packed (prefix, position, source) into
	// one integer per item, sorted them and enumerated every cross-source
	// pair sharing a prefix. That enumeration is O(sum n1[h] * n2[h]) and
	// blows up when a prefix repeats over long silence / test-tone runs
	// (hundreds of millions or billions of pairs). The histogram itself is
	// unchanged: for every prefix h, each (fp1 position i, fp2 position j)
	// with ALIGN_STRIP(fp1[i]) == ALIGN_STRIP(fp2[j]) adds one to
	// m_histogram[i + fp2_size - j].
	std::array<size_t, kAlignBucketCount> bucket_count1{};
	std::array<size_t, kAlignBucketCount> bucket_count2{};
	for (size_t i = 0; i < fp1_size; i++) {
		bucket_count1[ALIGN_STRIP(fp1_data[i])]++;
	}
	for (size_t i = 0; i < fp2_size; i++) {
		bucket_count2[ALIGN_STRIP(fp2_data[i])]++;
	}

	std::array<size_t, kAlignBucketCount + 1> bucket_start1{};
	std::array<size_t, kAlignBucketCount + 1> bucket_start2{};
	for (size_t h = 0; h < kAlignBucketCount; h++) {
		bucket_start1[h + 1] = bucket_start1[h] + bucket_count1[h];
		bucket_start2[h + 1] = bucket_start2[h] + bucket_count2[h];
	}

	// Flat per-bucket position lists; positions are filled in increasing
	// order, so each bucket's list is already sorted.
	std::vector<uint32_t> bucket_pos1(fp1_size);
	std::vector<uint32_t> bucket_pos2(fp2_size);
	std::array<size_t, kAlignBucketCount> cursor1;
	std::array<size_t, kAlignBucketCount> cursor2;
	for (size_t h = 0; h < kAlignBucketCount; h++) {
		cursor1[h] = bucket_start1[h];
		cursor2[h] = bucket_start2[h];
	}
	for (size_t i = 0; i < fp1_size; i++) {
		const uint32_t h = ALIGN_STRIP(fp1_data[i]);
		bucket_pos1[cursor1[h]++] = static_cast<uint32_t>(i);
	}
	for (size_t i = 0; i < fp2_size; i++) {
		const uint32_t h = ALIGN_STRIP(fp2_data[i]);
		bucket_pos2[cursor2[h]++] = static_cast<uint32_t>(i);
	}

	// Accumulator for the run-trapezoid fast path (reconstructed below).
	std::vector<int64_t> slope_diff;
	bool used_trapezoid = false;
	std::vector<std::pair<uint32_t, uint32_t>> runs1;
	std::vector<std::pair<uint32_t, uint32_t>> runs2;

	for (uint32_t h = 0; h < kAlignBucketCount; h++) {
		const size_t n1 = bucket_count1[h];
		const size_t n2 = bucket_count2[h];
		if (n1 == 0 || n2 == 0) {
			continue;
		}
		const uint32_t *positions1 = bucket_pos1.data() + bucket_start1[h];
		const uint32_t *positions2 = bucket_pos2.data() + bucket_start2[h];
		const size_t pair_count = n1 * n2;

		if (pair_count <= kNaivePairLimit) {
			// Small bucket: enumerate every cross pair exactly like the
			// original sorted-offset scan did.
			for (size_t i = 0; i < n1; i++) {
				const size_t offset1 = positions1[i];
				for (size_t j = 0; j < n2; j++) {
					const size_t offset2 = positions2[j];
					m_histogram[offset1 + fp2_size - offset2] += 1;
				}
			}
			continue;
		}

		// Dense bucket: a repeated prefix usually forms a few long
		// consecutive runs. Aggregate each run pair's trapezoidal lag
		// distribution in O(1) endpoint updates instead of enumerating
		// every position pair. Fall back to direct enumeration when the
		// runs are too fragmented for that to pay off.
		runs1.clear();
		runs2.clear();
		CollectPositionRuns(positions1, n1, runs1);
		CollectPositionRuns(positions2, n2, runs2);
		const size_t run_pair_count = runs1.size() * runs2.size();

		if (run_pair_count * 8 < pair_count) {
			if (slope_diff.empty()) {
				slope_diff.assign(histogram_size + 2, 0);
			}
			for (const auto &run1 : runs1) {
				const uint32_t a0 = run1.first;
				const size_t la = static_cast<size_t>(run1.second - run1.first);
				for (const auto &run2 : runs2) {
					const uint32_t b0 = run2.first;
					const size_t lb = static_cast<size_t>(run2.second - run2.first);
					AddRunPairTrapezoid(slope_diff, fp2_size, a0, la, b0, lb);
				}
			}
			used_trapezoid = true;
		} else {
			for (size_t i = 0; i < n1; i++) {
				const size_t offset1 = positions1[i];
				for (size_t j = 0; j < n2; j++) {
					const size_t offset2 = positions2[j];
					m_histogram[offset1 + fp2_size - offset2] += 1;
				}
			}
		}
	}

	if (used_trapezoid) {
		// Two prefix sums turn the slope difference array into the
		// trapezoid pair counts; add them to the directly counted bins.
		int64_t slope = 0;
		int64_t trapezoid_count = 0;
		for (size_t i = 0; i < histogram_size; i++) {
			slope += slope_diff[i];
			trapezoid_count += slope;
			m_histogram[i] += static_cast<uint32_t>(trapezoid_count);
		}
	}

	m_best_alignments.clear();
	for (size_t i = 0; i < histogram_size; i++) {
		const uint32_t count = m_histogram[i];
		if (m_histogram[i] > 1) {
			const bool is_peak_left = (i > 0) ? m_histogram[i - 1] <= count : true;
			const bool is_peak_right = (i < histogram_size - 1) ? m_histogram[i + 1] <= count : true;
			if (is_peak_left && is_peak_right) {
				m_best_alignments.push_back(std::make_pair(count, i));
			}
		}
	}
	// Only the highest-ranked peak is consumed: the loop below processes
	// the first item and then breaks. The original code sorted every peak
	// with reverse iterators, which on the forward vector leaves the
	// lexicographically largest (count, histogram index) pair at index 0.
	// Pick that pair directly instead of sorting tens of thousands of
	// mostly-noise peaks (the peak list can hold ~25k entries for a normal
	// one-hour program pair).
	if (!m_best_alignments.empty()) {
		const auto best_it = std::max_element(m_best_alignments.begin(), m_best_alignments.end());
		if (best_it != m_best_alignments.begin()) {
			std::swap(m_best_alignments.front(), *best_it);
		}
	}

	m_segments.clear();

	for (const auto &item : m_best_alignments) {
		const int offset_diff = int(item.second - fp2_size);

		const size_t offset1 = offset_diff > 0 ? offset_diff : 0;
		const size_t offset2 = offset_diff < 0 ? -offset_diff : 0;

		auto it1 = fp1_data + offset1;
		auto it2 = fp2_data + offset2;

		const auto size = std::min(fp1_size - offset1, fp2_size - offset2);
		std::vector<float> bit_counts(size);
		for (size_t i = 0; i < size; i++) {
			bit_counts[i] = HammingDistance(*it1++, *it2++) + rand() * (0.001f / RAND_MAX);
		}

		std::vector<float> orig_bit_counts = bit_counts;
		std::vector<float> smoothed_bit_counts;
		GaussianFilter(bit_counts, smoothed_bit_counts, 8.0, 3);

		std::vector<float> gradient(size);
		Gradient(smoothed_bit_counts.begin(), smoothed_bit_counts.end(), gradient.begin());

		for (size_t i = 0; i < size; i++) {
			gradient[i] = std::abs(gradient[i]);
		}

		std::vector<size_t> gradient_peaks;
		for (size_t i = 0; i < size; i++) {
			const auto gi = gradient[i];
			if (i > 0 && i < size - 1 && gi > 0.15 && gi >= gradient[i - 1] && gi >= gradient[i + 1]) {
				if (gradient_peaks.empty() || gradient_peaks.back() + 1 < i) {
					gradient_peaks.push_back(i);
				}
			}
		}
		gradient_peaks.push_back(size);

		size_t begin = 0;
		for (size_t end : gradient_peaks) {
			const auto duration = end - begin;
			const auto score = std::accumulate(orig_bit_counts.begin() + begin, orig_bit_counts.begin() + end, 0.0) / duration;
			if (score < m_match_threshold) {
				bool added = false;
				if (!m_segments.empty()) {
					auto &s1 = m_segments.back();
					if (std::abs(s1.score - score) < 0.7) {
						s1 = s1.merged(Segment(offset1 + begin, offset2 + begin, duration, score));
						added = true;
					}
				}
				if (!added) {
					m_segments.emplace_back(offset1 + begin, offset2 + begin, duration, score);
				}
			}
			begin = end;
		}

		// TODO try to merge segments from multiple offsets

		break;
	}
	
	return true;
}

}; // namespace chromaprint
