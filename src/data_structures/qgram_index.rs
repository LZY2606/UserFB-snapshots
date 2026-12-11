// Copyright 2014-2016 Johannes Köster.
// Licensed under the MIT license (http://opensource.org/licenses/MIT)
// This file may not be copied, modified, or distributed
// except according to those terms.

//! A classical, flexible, q-gram index implementation.
//!
//! # Example
//!
//! ```
//! use bio::alphabets;
//! use bio::data_structures::qgram_index;
//!
//! let text = b"ACGGCTGAGATGAT";
//! let alphabet = alphabets::dna::alphabet();
//! let q = 3;
//! let qgram_index = qgram_index::QGramIndex::new(q, text, &alphabet);
//!
//! let pattern = b"GCTG";
//! let matches = qgram_index.matches(pattern, 1);
//! assert_eq!(
//!     matches,
//!     [qgram_index::Match {
//!         pattern: qgram_index::Interval { start: 0, stop: 4 },
//!         text: qgram_index::Interval { start: 3, stop: 7 },
//!         count: 2
//!     }]
//! );
//! ```

use std::cell::RefCell;
use std::cmp;
use std::collections::hash_map::Entry;

use fxhash::FxHashMap;

use crate::alphabets::{Alphabet, RankTransform};

/// Maximum bit-packed q-gram code space for which an O(1) `u32` code
/// directory is materialized (4 Mi slots ≈ 16 MiB).
const DIRECT_CODE_SPACE_LIMIT: usize = 1 << 22;

// Reusable diagonal tables for `QGramIndex::exact_matches`. The direct table
// is sized by the reference length and reused across reads on the same thread;
// every slot touched by a query is reset to `EMPTY` before the call returns,
// so a reused table is indistinguishable from a fresh one.
thread_local! {
    static DIAG_TABLE_U32: RefCell<Vec<u32>> = RefCell::new(Vec::new());
    static DIAG_TABLE_U64: RefCell<Vec<u64>> = RefCell::new(Vec::new());
}

/// A classical, flexible, q-gram index implementation.
///
/// The index stores the q-gram codes produced by [`RankTransform::qgrams`]
/// (rank symbols packed into `ceil(log2(|A|))` bits per symbol). The distinct
/// codes are kept sorted together with a compact CSR directory into
/// [`QGramIndex::pos`], so the memory usage is linear in the number of
/// q-grams of the text rather than in `|A|^q` (or the full bit-packed code
/// space `2^(bits*q)`). This also makes alphabets whose size is not a power
/// of two (e.g. `ACGTNacgtn`) safe: a packed code can be larger than
/// `|A|^q` and must not index a table of that size.
#[derive(Default, Clone, Eq, PartialEq, Ord, PartialOrd, Hash, Debug, Serialize, Deserialize)]
pub struct QGramIndex {
    q: u32,
    // Number of q-grams in the indexed text (the enumeration index of a
    // q-gram is its start position, so all stored positions are `< qgram_count`).
    qgram_count: usize,
    // Sorted, deduplicated q-gram codes that survive max_count pruning.
    keys: Vec<usize>,
    // CSR offsets into `pos`: the positions of `keys[k]` are
    // `pos[address[k]..address[k + 1]]`.
    address: Vec<u32>,
    // Two-level lookup directory: `dir[p]..dir[p + 1]` is the range of `keys`
    // whose codes have prefix `code >> prefix_shift == p`. At most 2^10
    // prefixes, so this is a few KiB and shrinks every binary search.
    dir: Vec<u32>,
    prefix_shift: u32,
    // Optional O(1) code -> (key index + 1) table for small bit-packed code
    // spaces (`2^(bits*q) <= DIRECT_CODE_SPACE_LIMIT`); empty when the prefix
    // binary-search path is used instead (keeps large-alphabet/q indexes small).
    direct: Vec<u32>,
    // The positions in `text` where each q-gram occurs, grouped by q-gram
    // code and ascending within each group.
    pos: Vec<usize>,
    ranks: RankTransform,
}

/// Packed slot for the hash-free exact-match diagonal table: stores the
/// fragment's start and last q-gram index. `EMPTY` must not be a valid packing
/// for the index range the slot is used with.
trait ChainSlot: Copy + PartialEq {
    const EMPTY: Self;
    fn pack(start_i: usize, last_i: usize) -> Self;
    fn start(self) -> usize;
    fn last(self) -> usize;
}

impl ChainSlot for u32 {
    // Indices in the `u32` path are `< 2^16`, so `u32::MAX` cannot be packed.
    const EMPTY: u32 = u32::MAX;

    #[inline]
    fn pack(start_i: usize, last_i: usize) -> u32 {
        (start_i as u32) | ((last_i as u32) << 16)
    }

    #[inline]
    fn start(self) -> usize {
        (self & 0xFFFF) as usize
    }

    #[inline]
    fn last(self) -> usize {
        (self >> 16) as usize
    }
}

impl ChainSlot for u64 {
    const EMPTY: u64 = u64::MAX;

    #[inline]
    fn pack(start_i: usize, last_i: usize) -> u64 {
        (start_i as u64) | ((last_i as u64) << 32)
    }

    #[inline]
    fn start(self) -> usize {
        self as u32 as usize
    }

    #[inline]
    fn last(self) -> usize {
        (self >> 32) as u32 as usize
    }
}

/// Running state for the shared-q-gram (`matches`) aggregation: one entry
/// per diagonal, spanning every contributing q-gram.
#[derive(Default, Copy, Clone)]
struct MatchChain {
    first_i: u32,
    first_p: u32,
    last_i: u32,
    last_p: u32,
    count: usize,
}

impl MatchChain {
    #[inline]
    fn new(i: usize, p: usize) -> Self {
        MatchChain {
            first_i: i as u32,
            first_p: p as u32,
            last_i: i as u32,
            last_p: p as u32,
            count: 1,
        }
    }

    #[inline]
    fn into_match(self, q: usize) -> Match {
        Match {
            pattern: Interval {
                start: self.first_i as usize,
                stop: self.last_i as usize + q,
            },
            text: Interval {
                start: self.first_p as usize,
                stop: self.last_p as usize + q,
            },
            count: self.count,
        }
    }
}

impl QGramIndex {
    /// Create a new q-gram index.
    /// The q has to be smaller than b / log2(|A|) with |A| being the alphabet size and b the number
    /// bits with the `usize` data type.
    pub fn new<'a, T, I>(q: u32, text: T, alphabet: &Alphabet) -> Self
    where
        I: Iterator<Item = &'a u8> + ExactSizeIterator + Clone,
        T: IntoIterator<Item = &'a u8, IntoIter = I> + Sized,
    {
        QGramIndex::with_max_count(q, text, alphabet, usize::MAX)
    }

    /// Create a new q-gram index, only considering q-grams that occur at most `max_count` times.
    /// The q has to be smaller than b / log2(|A|) with |A| being the alphabet size and b the number
    /// bits with the `usize` data type.
    pub fn with_max_count<'a, T, I>(q: u32, text: T, alphabet: &Alphabet, max_count: usize) -> Self
    where
        I: Iterator<Item = &'a u8> + ExactSizeIterator + Clone,
        T: IntoIterator<Item = &'a u8, IntoIter = I> + Sized,
    {
        let ranks = RankTransform::new(alphabet);

        // One code per q-gram occurrence, in text order. The enumeration index
        // of a q-gram equals its start position in the text.
        let codes: Vec<usize> = ranks.qgrams(q, text).collect();
        let n = codes.len();

        // Sort the text positions by (q-gram code, position). The explicit
        // position tie-break makes the unstable sort produce ascending
        // posting lists for equal codes.
        let mut pos: Vec<usize> = (0..n).collect();
        pos.sort_unstable_by(|&a, &b| codes[a].cmp(&codes[b]).then_with(|| a.cmp(&b)));

        // First pass over the sorted groups: count the groups that survive
        // max_count pruning so the directory vectors get exact capacity
        // (no power-of-two over-allocation for large code spaces).
        let mut kept_groups = 0usize;
        let mut group_start = 0usize;
        while group_start < n {
            let code = codes[pos[group_start]];
            let mut group_end = group_start + 1;
            while group_end < n && codes[pos[group_end]] == code {
                group_end += 1;
            }
            if group_end - group_start <= max_count {
                kept_groups += 1;
            }
            group_start = group_end;
        }

        // Second pass: build the sorted code directory and compact the
        // surviving groups in place at the front of `pos` (the write cursor
        // never passes the read cursor, so `copy_within` is overlap-safe).
        let mut keys: Vec<usize> = Vec::with_capacity(kept_groups);
        let mut address: Vec<u32> = Vec::with_capacity(kept_groups + 1);
        address.push(0);

        let mut write = 0usize;
        let mut group_start = 0usize;
        while group_start < n {
            let code = codes[pos[group_start]];
            let mut group_end = group_start + 1;
            while group_end < n && codes[pos[group_end]] == code {
                group_end += 1;
            }
            let count = group_end - group_start;

            if count <= max_count {
                if write != group_start {
                    pos.copy_within(group_start..group_end, write);
                }
                keys.push(code);
                write += count;
                address.push(write as u32);
            }

            group_start = group_end;
        }
        pos.truncate(write);

        // Build the small two-level prefix directory. `code_bits` is the
        // width of the bit-packed q-gram encoding (same formula as
        // `RankTransform::qgrams`); we index the high `top_bits` bits with
        // at most 2^10 prefixes.
        let bits = (alphabet.len() as f32).log2().ceil() as u32;
        let code_bits = bits.saturating_mul(q);
        let top_bits = code_bits.min(10);
        let prefix_shift = code_bits - top_bits;
        let top_count = 1usize << top_bits;
        let mut dir = vec![0u32; top_count + 1];
        for &code in &keys {
            let p = (code >> prefix_shift) as usize;
            dir[p + 1] += 1;
        }
        for i in 1..=top_count {
            dir[i] += dir[i - 1];
        }

        // For small code spaces, also build an O(1) code -> key-index table
        // (stored as `key_index + 1`, so 0 means absent/pruned). Large code
        // spaces keep the prefix directory + binary search path.
        let code_space = 1usize.checked_shl(code_bits).unwrap_or(usize::MAX);
        let direct = if code_space <= DIRECT_CODE_SPACE_LIMIT {
            let mut direct = vec![0u32; code_space + 1];
            for (k, &code) in keys.iter().enumerate() {
                direct[code] = (k + 1) as u32;
            }
            direct
        } else {
            Vec::new()
        };

        QGramIndex {
            q,
            qgram_count: n,
            keys,
            address,
            dir,
            prefix_shift,
            direct,
            pos,
            ranks,
        }
    }

    /// The used q.
    pub fn q(&self) -> u32 {
        self.q
    }

    /// Return text positions with matching q-gram. Complexity O(1) when the
    /// direct code directory is used, otherwise O(log B) with B the number of
    /// indexed q-grams sharing the high prefix; in both cases plus the length
    /// of the returned slice.
    #[inline]
    pub fn qgram_matches(&self, qgram: usize) -> &[usize] {
        if !self.direct.is_empty() {
            if qgram >= self.direct.len() {
                return &self.pos[0..0];
            }
            let tagged = self.direct[qgram];
            if tagged == 0 {
                return &self.pos[0..0];
            }
            let k = tagged as usize - 1;
            return &self.pos[self.address[k] as usize..self.address[k + 1] as usize];
        }

        let prefix_count = self.dir.len().saturating_sub(1);
        let p = qgram >> self.prefix_shift;
        if self.dir.is_empty() || p >= prefix_count {
            return &self.pos[0..0];
        }
        let lo = self.dir[p] as usize;
        let hi = self.dir[p + 1] as usize;
        match self.keys[lo..hi].binary_search(&qgram) {
            Ok(rel) => {
                let k = lo + rel;
                &self.pos[self.address[k] as usize..self.address[k + 1] as usize]
            }
            Err(_) => &self.pos[0..0],
        }
    }

    /// Return matches of the given pattern, matching in at least `min_count` q-grams.
    /// Complexity O(m + k) for pattern of length m and k being the number of matching q-grams.
    ///
    /// A match is a substring of `pattern` and a corresponding substring of the text that share at least `min_count` q-grams.
    pub fn matches(&self, pattern: &[u8], min_count: usize) -> Vec<Match> {
        let q = self.q as usize;
        // The original implementation keys diagonals by the wrapping
        // `p - i` difference of `usize` indices; `wrapping_sub` keeps the
        // same grouping in debug and release. The Fx hasher keeps the
        // per-read diagonal table fast on repetitive references.
        let mut diagonals: FxHashMap<usize, MatchChain> = FxHashMap::default();
        for (i, qgram) in self.ranks.qgrams(self.q, pattern).enumerate() {
            for &p in self.qgram_matches(qgram) {
                let diagonal = p.wrapping_sub(i);
                match diagonals.entry(diagonal) {
                    Entry::Vacant(v) => {
                        v.insert(MatchChain::new(i, p));
                    }
                    Entry::Occupied(mut o) => {
                        let m = o.get_mut();
                        m.last_i = i as u32;
                        m.last_p = p as u32;
                        m.count += 1;
                    }
                }
            }
        }
        diagonals
            .into_iter()
            .map(|(_, m)| m.into_match(q))
            .filter(|m| m.count >= min_count)
            .collect()
    }

    /// Return exact matches (substrings) of the given pattern.
    /// Complexity O(m + k) for pattern of length m and k being the number of matching q-grams.
    ///
    /// An exact match is a substring of `pattern` occurring in the text of length at least `q`.
    pub fn exact_matches(&self, pattern: &[u8]) -> Vec<ExactMatch> {
        let q = self.q as usize;
        // Number of q-grams yielded by the pattern; q-gram indices are 0..m-1.
        let m = pattern.len().saturating_sub(q.saturating_sub(1));
        if m == 0 {
            return Vec::new();
        }
        // For read-length patterns the chain indices fit in 16 bits, so each
        // diagonal slot is a compact `u32` (two packed indices). Longer
        // patterns use the wider `u64` packing. The table buffer is reused
        // across queries on this thread.
        if m <= u16::MAX as usize {
            DIAG_TABLE_U32.with(|cell| {
                let mut table = cell.borrow_mut();
                self.exact_chain::<u32>(pattern, q, m, &mut table)
            })
        } else {
            DIAG_TABLE_U64.with(|cell| {
                let mut table = cell.borrow_mut();
                self.exact_chain::<u64>(pattern, q, m, &mut table)
            })
        }
    }

    /// Hash-free diagonal chaining backed by a direct table indexed by
    /// `d + m` (see [`QGramIndex::exact_matches`] for the index range).
    /// `chain` is a reusable buffer whose used slots are reset on return.
    #[inline]
    fn exact_chain<S: ChainSlot>(
        &self,
        pattern: &[u8],
        q: usize,
        m: usize,
        chain: &mut Vec<S>,
    ) -> Vec<ExactMatch> {
        let size = self.qgram_count + m;
        chain.resize(size, S::EMPTY);
        // Slots created for this query; draining these is O(D) instead of
        // scanning the whole diagonal range.
        let mut touched: Vec<usize> = Vec::new();
        let mut matches = Vec::new();

        for (i, qgram) in self.ranks.qgrams(self.q, pattern).enumerate() {
            for &p in self.qgram_matches(qgram) {
                let d = (p as i32).wrapping_sub(i as i32);
                let idx = (d as isize + m as isize) as usize;
                let slot = chain[idx];
                if slot == S::EMPTY {
                    chain[idx] = S::pack(i, i);
                    touched.push(idx);
                } else {
                    let start_i = slot.start();
                    let last_i = slot.last();
                    if last_i + 1 != i {
                        // Discontinue the previous run and emit its fragment.
                        let d64 = idx as isize - m as isize;
                        let start_p = (d64 + start_i as isize) as usize;
                        let last_p = (d64 + last_i as isize) as usize;
                        matches.push(ExactMatch {
                            pattern: Interval {
                                start: start_i,
                                stop: last_i + q,
                            },
                            text: Interval {
                                start: start_p,
                                stop: last_p + q,
                            },
                        });
                        // Start the new fragment at the current pair.
                        chain[idx] = S::pack(i, i);
                    } else {
                        // Extend the current run; the fragment start is unchanged.
                        chain[idx] = S::pack(start_i, i);
                    }
                }
            }
        }

        // Drain all surviving chain fragments in first-encounter order.
        for &idx in &touched {
            let slot = chain[idx];
            let start_i = slot.start();
            let last_i = slot.last();
            let d64 = idx as isize - m as isize;
            let start_p = (d64 + start_i as isize) as usize;
            let last_p = (d64 + last_i as isize) as usize;
            matches.push(ExactMatch {
                pattern: Interval {
                    start: start_i,
                    stop: last_i + q,
                },
                text: Interval {
                    start: start_p,
                    stop: last_p + q,
                },
            });
        }

        // Restore the reusable table to its empty state.
        for &idx in &touched {
            chain[idx] = S::EMPTY;
        }

        matches
    }
}

/// An interval, consisting of start and stop position (the latter exclusive).
#[derive(
    Default, Copy, Clone, Eq, PartialEq, Ord, PartialOrd, Hash, Debug, Serialize, Deserialize,
)]
pub struct Interval {
    pub start: usize,
    pub stop: usize,
}

impl Interval {
    /// Get the text within the given interval.
    pub fn get<'a>(&self, text: &'a [u8]) -> &'a [u8] {
        &text[self.start..self.stop]
    }
}

/// A match between the pattern and the text.
#[derive(Default, Copy, Clone, Eq, PartialEq, Hash, Debug, Serialize, Deserialize)]
pub struct Match {
    pub pattern: Interval,
    pub text: Interval,
    pub count: usize,
}

impl cmp::Ord for Match {
    fn cmp(&self, other: &Self) -> cmp::Ordering {
        self.count.cmp(&other.count)
    }
}

impl cmp::PartialOrd for Match {
    fn partial_cmp(&self, other: &Self) -> Option<cmp::Ordering> {
        Some(self.cmp(other))
    }
}

/// An exact match between the pattern and the text.
#[derive(
    Default, Copy, Clone, Eq, PartialEq, Ord, PartialOrd, Hash, Debug, Serialize, Deserialize,
)]
pub struct ExactMatch {
    pub pattern: Interval,
    pub text: Interval,
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::alphabets;

    fn setup() -> (&'static [u8], alphabets::Alphabet) {
        let text = b"ACGGCTGAGATGAT";
        let alphabet = alphabets::dna::alphabet();

        (text, alphabet)
    }

    #[test]
    fn test_qgram_matches() {
        let (text, alphabet) = setup();
        let q = 3;
        let qgram_index = QGramIndex::new(q, text, &alphabet);

        let ranks = alphabets::RankTransform::new(&alphabet);

        let qgram = ranks.qgrams(q, b"TGA").next().unwrap();

        let matches = qgram_index.qgram_matches(qgram);
        assert_eq!(matches, [5, 10]);
    }

    #[test]
    fn test_qgram_with_max_count() {
        let (text, alphabet) = setup();
        let q = 3;
        let qgram_index = QGramIndex::with_max_count(q, text, &alphabet, 1);

        let ranks = alphabets::RankTransform::new(&alphabet);

        let qgram = ranks.qgrams(q, b"TGA").next().unwrap();

        // Should be pruned because the count of 2 is larger than the max_count of 1.
        let matches = qgram_index.qgram_matches(qgram);
        assert_eq!(matches, []);
    }

    #[test]
    fn test_qgram_with_max_count_index_0() {
        let (_, alphabet) = setup();
        let text = b"AAAAA";
        let q = 3;
        let qgram_index = QGramIndex::with_max_count(q, text, &alphabet, 1);

        let ranks = alphabets::RankTransform::new(&alphabet);

        let qgram = ranks.qgrams(q, b"AAA").next().unwrap();

        // Should be pruned because the count of 3 is larger than the max_count of 1.
        let matches = qgram_index.qgram_matches(qgram);
        assert_eq!(matches, []);
    }

    #[test]
    fn test_qgram_sizeof_pos() {
        let (_, alphabet) = setup();
        let text = b"AAAAA";
        let q = 3;
        let qgram_index = QGramIndex::new(q, text, &alphabet);

        let ranks = alphabets::RankTransform::new(&alphabet);

        let qgram = ranks.qgrams(q, b"AAA").next().unwrap();

        // Should be pruned because the count of 3 is larger than the max_count of 1.
        let matches = qgram_index.qgram_matches(qgram);
        assert_eq!(matches, [0, 1, 2]);
    }

    #[test]
    fn test_matches() {
        let (text, alphabet) = setup();
        let q = 3;
        let qgram_index = QGramIndex::new(q, text, &alphabet);

        // A fully matching pattern.
        let pattern = b"GCTG";
        let matches = qgram_index.matches(pattern, 1);
        assert_eq!(
            matches,
            [Match {
                pattern: Interval { start: 0, stop: 4 },
                text: Interval { start: 3, stop: 7 },
                count: 2,
            }]
        );

        // A pattern that matches in one position on two disjoint q-grams.
        let pattern = b"GCTAAGA";
        let matches = qgram_index.matches(pattern, 2);
        assert_eq!(
            matches,
            [Match {
                pattern: Interval { start: 0, stop: 7 },
                text: Interval { start: 3, stop: 10 },
                count: 2,
            }]
        );
    }

    #[test]
    fn test_exact_matches() {
        let (text, alphabet) = setup();
        let q = 3;
        let qgram_index = QGramIndex::new(q, text, &alphabet);

        let pattern = b"GCTGA";
        let exact_matches = qgram_index.exact_matches(pattern);
        assert!(exact_matches.len() == 2);
        for m in exact_matches {
            assert_eq!(m.pattern.get(pattern), m.text.get(text));
        }

        // A pattern that matches in one position on two disjoint q-grams.
        let pattern = b"GCTAAGA";
        let matches = qgram_index.exact_matches(pattern);
        assert_eq!(
            matches,
            [
                ExactMatch {
                    pattern: Interval { start: 0, stop: 3 },
                    text: Interval { start: 3, stop: 6 }
                },
                ExactMatch {
                    pattern: Interval { start: 4, stop: 7 },
                    text: Interval { start: 7, stop: 10 }
                }
            ]
        );
    }

    #[test]
    fn test_exact_matches_self() {
        let (text, alphabet) = setup();
        let q = 3;
        let qgram_index = QGramIndex::new(q, text, &alphabet);

        let exact_matches = qgram_index.exact_matches(text);
        assert!(!exact_matches.is_empty());
    }

    #[test]
    fn test_iterator() {
        let (text, alphabet) = setup();
        let q = 3;
        let qgram_index = QGramIndex::new(q, text.iter(), &alphabet);

        let exact_matches = qgram_index.exact_matches(text);
        assert!(!exact_matches.is_empty());
    }

    #[test]
    fn test_serde() {
        use serde::{Deserialize, Serialize};
        fn impls_serde_traits<S: Serialize + for<'de> Deserialize<'de>>() {}

        impls_serde_traits::<QGramIndex>();
    }

    // ---- regression tests for the compact, overflow-safe directory ----

    #[test]
    fn test_n_alphabet_q4_does_not_panic() {
        let reference = b"ACGTNNNNNacgtnACGGTCAGTTTGACCATnnnnGGCATTACGT";
        let alphabet = alphabets::dna::n_alphabet();
        let index = QGramIndex::new(4, reference, &alphabet);

        let ranks = alphabets::RankTransform::new(&alphabet);
        for code in ranks.qgrams(4, reference) {
            let positions = index.qgram_matches(code);
            assert!(positions.windows(2).all(|w| w[0] < w[1]));
        }

        let hits = index.exact_matches(b"GGTCAGTTTGA");
        assert!(!hits.is_empty());
        for m in &hits {
            assert_eq!(
                b"GGTCAGTTTGA"[m.pattern.start..m.pattern.stop],
                reference[m.text.start..m.text.stop]
            );
        }
    }

    #[test]
    fn test_non_power_of_two_alphabet_codes_beyond_alphabet_pow_q() {
        // With 10 symbols and q=4 the bit-packed code space is 2^16 while
        // |A|^q is only 10^4; codes such as 17203 must be indexable.
        let alphabet = alphabets::Alphabet::new(b"ACGTNacgtn");
        let ranks = alphabets::RankTransform::new(&alphabet);
        assert_eq!(ranks.qgrams(4, b"acgt").next().unwrap(), 22137usize);
        let text = b"acgtacgt";
        let index = QGramIndex::new(4, text, &alphabet);
        let code = ranks.qgrams(4, text).next().unwrap();
        assert_eq!(index.qgram_matches(code), [0, 4]);
    }

    #[test]
    fn test_short_text_shorter_than_q() {
        let alphabet = alphabets::dna::alphabet();
        let index = QGramIndex::new(8, b"ACG", &alphabet);
        assert!(index.qgram_matches(0).is_empty());
        assert!(index.exact_matches(b"ACG").is_empty());
        assert!(index.matches(b"ACG", 1).is_empty());
    }

    #[test]
    fn test_qgram_positions_are_ascending_for_repeats() {
        let alphabet = alphabets::Alphabet::new(b"ACGT");
        let text = b"ACGTACGTACGTACGTACGT";
        let index = QGramIndex::new(3, text, &alphabet);
        let ranks = alphabets::RankTransform::new(&alphabet);
        for code in ranks.qgrams(3, text) {
            let p = index.qgram_matches(code);
            assert!(p.windows(2).all(|w| w[0] < w[1]));
        }
    }

    #[test]
    fn test_long_pattern_takes_wide_slot_path() {
        // Pattern m = 66000 - 3 + 1 = 65998 > u16::MAX, exercising the u64
        // slot packing (indices above 65535). The reference stays tiny so the
        // test remains fast and memory-light.
        let text = b"ACGTACGT";
        let pattern = b"ACGT".repeat(16_500); // 66_000 bp
        let alphabet = alphabets::Alphabet::new(b"ACGT");
        let index = QGramIndex::new(3, text, &alphabet);
        let matches = index.exact_matches(&pattern);
        assert!(!matches.is_empty());
        for m in &matches {
            assert_eq!(
                pattern[m.pattern.start..m.pattern.stop],
                text[m.text.start..m.text.stop]
            );
        }
        // A shorter pattern stays on the compact u32 path and still works.
        let short = b"ACGTACGTACGTACGT";
        let matches = index.exact_matches(short);
        assert!(!matches.is_empty());
        for m in &matches {
            assert_eq!(
                short[m.pattern.start..m.pattern.stop],
                text[m.text.start..m.text.stop]
            );
        }
    }

    /// Independent brute-force version of the original exact-match chaining
    /// semantics, used to cross-check the compact index on small cases.
    fn oracle_exact_keys(
        text: &[u8],
        pattern: &[u8],
        q: u32,
        alphabet: &alphabets::Alphabet,
    ) -> std::collections::BTreeSet<(usize, usize, usize, usize)> {
        let ranks = alphabets::RankTransform::new(alphabet);
        let mut postings: std::collections::HashMap<usize, Vec<usize>> =
            std::collections::HashMap::new();
        for (i, code) in ranks.qgrams(q, text).enumerate() {
            postings.entry(code).or_default().push(i);
        }
        let qq = q as usize;
        let mut diagonals: std::collections::HashMap<i32, (usize, usize, usize, usize)> =
            std::collections::HashMap::new();
        let mut out = std::collections::BTreeSet::new();
        for (i, code) in ranks.qgrams(q, pattern).enumerate() {
            if let Some(ps) = postings.get(&code) {
                for &p in ps {
                    let d = p as i32 - i as i32;
                    match diagonals.entry(d) {
                        std::collections::hash_map::Entry::Vacant(v) => {
                            v.insert((i, i + qq, p, p + qq));
                        }
                        std::collections::hash_map::Entry::Occupied(mut o) => {
                            let m = o.get_mut();
                            if m.1 - qq + 1 != i {
                                out.insert(*m);
                                *m = (i, i + qq, p, p + qq);
                            }
                            m.1 = i + qq;
                            m.3 = p + qq;
                        }
                    }
                }
            }
        }
        for m in diagonals.into_values() {
            out.insert(m);
        }
        out
    }

    #[test]
    fn test_exact_matches_match_brute_force_oracle() {
        let cases: &[(&[u8], &[u8], u32, &alphabets::Alphabet)] = &[
            (
                b"ACGGCTGAGATGAT",
                b"GCTAAGA",
                3,
                &alphabets::dna::alphabet(),
            ),
            (
                b"ACGTNNNNNacgtnACGGTCAGTTTGACCATnnnnGGCATTACGT",
                b"GGTCAGTTTGA",
                4,
                &alphabets::dna::n_alphabet(),
            ),
            (
                b"ACGTACGTacgtACGTNN",
                b"GTAC",
                2,
                &alphabets::dna::n_alphabet(),
            ),
            (
                b"AAAAACCCCCGGGGGTTTTT",
                b"ACGT",
                2,
                &alphabets::Alphabet::new(b"ACGT"),
            ),
            (b"ACGACGACG", b"ACGAC", 3, &alphabets::Alphabet::new(b"ACG")),
        ];
        for (text, pattern, q, alphabet) in cases {
            let index = QGramIndex::new(*q, *text, alphabet);
            let got: std::collections::BTreeSet<_> = index
                .exact_matches(pattern)
                .iter()
                .map(|m| (m.pattern.start, m.pattern.stop, m.text.start, m.text.stop))
                .collect();
            let expected = oracle_exact_keys(text, pattern, *q, alphabet);
            assert_eq!(
                got,
                expected,
                "oracle mismatch for q={q} pat={:?}",
                std::str::from_utf8(pattern).unwrap_or("?")
            );
        }
    }

    #[test]
    fn test_default_index_qgram_matches_is_empty() {
        let index = QGramIndex::default();
        assert!(index.qgram_matches(0).is_empty());
        assert!(index.qgram_matches(usize::MAX).is_empty());
    }
}
