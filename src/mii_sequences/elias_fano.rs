//! Compressed monotone increasing sequence through Elias-Fano encoding.

pub mod iter;

use alloc::vec::Vec;
use core::ops::Range;

use crate::bit_vectors::{Access, BitVector, DArray, Select};
use crate::broadword;
use crate::io::{Read, Write};
use crate::serial::{Bytes, Shared, Source};
use crate::storage::Storage;
use crate::Result;
use crate::Serializable;
use crate::SucdsError;
use iter::Iter;

const LINEAR_SCAN_THRESHOLD: usize = 64;

/// Number of 64-bit words covered by each block of [`HighIndex::prefix`].
///
/// The prefix directory stores the number of set bits before every block of
/// this many words of the high bitmap. It makes `select0`/`select1` on the high
/// bits independent of long runs (dense flush buckets or offline gaps), which
/// otherwise make the DArray subblock word scan linear in the run length.
const HIGH_PREFIX_BLOCK_WORDS: usize = 8;

/// Number of selected/unset bits between consecutive direct hints in
/// [`HighIndex`].
const HIGH_HINT_STEP: usize = 1024;

/// Maximum number of words the anchored DArray select is allowed to scan before
/// the [`HighIndex`] directory takes over. The initial masked word already
/// resolves most queries; a small budget keeps the probe cheap on a long run.
const HIGH_SELECT_SCAN_BUDGET: usize = 2;

/// Compressed monotone increasing sequence through Elias-Fano encoding.
///
/// This implements an Elias-Fano representation for monotone increasing sequences.
/// When a sequence stores $`n`$ integers from $`[0, u-1]`$,
/// this representation takes $`n \lceil \log_2 \frac{u}{n} \rceil + 2n + o(n)`$ bits of space,
/// indicating that a sparse sequence can be stored in a very compressed space.
///
/// Another attraction of Elias-Fano is several search queries,
/// such as binary search, predecessor, and successor,
/// over the compressed representation.
///
/// # Example
///
/// ```
/// # fn main() -> sucds::Result<()> {
/// use sucds::mii_sequences::EliasFanoBuilder;
///
/// let mut efb = EliasFanoBuilder::new(8, 4)?;
/// efb.extend([1, 3, 3, 7])?;
/// let ef = efb.build();
///
/// assert_eq!(ef.len(), 4);
/// assert_eq!(ef.universe(), 8);
///
/// assert_eq!(ef.select(0), Some(1));
/// assert_eq!(ef.select(1), Some(3));
/// assert_eq!(ef.select(2), Some(3));
/// assert_eq!(ef.select(3), Some(7));
///
/// assert_eq!(ef.binsearch(7), Some(3));
/// assert_eq!(ef.binsearch(4), None);
///
/// // Builds an index to enable rank, predecessor, and successor.
/// let ef = ef.enable_rank();
///
/// assert_eq!(ef.rank(3), Some(1));
/// assert_eq!(ef.rank(4), Some(3));
/// assert_eq!(ef.predecessor(4), Some(3));
/// assert_eq!(ef.predecessor(3), Some(3));
/// assert_eq!(ef.successor(3), Some(3));
/// assert_eq!(ef.successor(4), Some(7));
/// # Ok(())
/// # }
/// ```
///
/// # Credits
///
/// This is a yet another Rust port of [succinct::elias_fano](https://github.com/ot/succinct/blob/master/elias_fano.hpp).
/// The implementation of binary search is based on that in
/// [tongrams::fast_ef_sequence](https://github.com/jermp/tongrams/blob/master/include/sequences/fast_ef_sequence.hpp).
///
/// # References
///
///  - P. Elias, "Efficient storage and retrieval by content and address of static files,"
///    Journal of the ACM, 1974.
///  - R. Fano, "On the number of bits required to implement an associative memory,"
///    Memorandum 61. Computer Structures Group, Project MAC, MIT, 1971.
///  - D. Okanohara, and K. Sadakane, "Practical Entropy-Compressed Rank/Select Dictionary,"
///    In ALENEX, 2007.
#[derive(Default, Debug, Clone, PartialEq, Eq)]
pub struct EliasFano {
    high_bits: DArray,
    low_bits: BitVector,
    /// Compact gap-robust select directory over the high bitmap.
    high_index: HighIndex,
    low_len: usize,
    universe: u64,
}

/// Compact select directory for the Elias-Fano high bitmap.
///
/// `prefix` stores the cumulative number of set bits before every block of
/// [`HIGH_PREFIX_BLOCK_WORDS`] words. The hint arrays map every
/// [`HIGH_HINT_STEP`]-th selected/unset bit to the block containing its
/// crossing, so a select query narrows the binary search to a tiny window and
/// then scans at most [`HIGH_PREFIX_BLOCK_WORDS`] words. Unlike the DArray
/// subblock scan, its cost does not grow with long runs of equal bits.
#[derive(Default, Debug, Clone, PartialEq, Eq)]
struct HighIndex {
    prefix: Storage<u64>,
    s1_hint: Storage<u32>,
    s0_hint: Storage<u32>,
}

impl HighIndex {
    /// Builds the directory from a high bit vector.
    fn build(bv: &BitVector) -> Self {
        let words = bv.words();
        if words.is_empty() {
            return Self::default();
        }

        let mut prefix = Vec::with_capacity(words.len() / HIGH_PREFIX_BLOCK_WORDS + 2);
        let mut total = 0u64;
        prefix.push(0);
        for chunk in words.chunks(HIGH_PREFIX_BLOCK_WORDS) {
            for &word in chunk {
                total += broadword::popcount(word) as u64;
            }
            prefix.push(total);
        }
        prefix.shrink_to_fit();

        // Number of position blocks represented by `prefix` entries 1..=nb.
        let nb = prefix.len() - 1;
        let block_bits = (HIGH_PREFIX_BLOCK_WORDS * 64) as u64;
        let zeros_before = |b: usize| -> u64 { block_bits * b as u64 - prefix[b] };

        let mut s1_hint = Vec::new();
        let mut threshold = HIGH_HINT_STEP as u64;
        for b in 0..nb {
            if prefix[b + 1] > threshold {
                s1_hint.push(b as u32);
                threshold += HIGH_HINT_STEP as u64;
            }
        }
        s1_hint.push(nb as u32);
        s1_hint.shrink_to_fit();

        let mut s0_hint = Vec::new();
        threshold = HIGH_HINT_STEP as u64;
        for b in 0..nb {
            if zeros_before(b + 1) > threshold {
                s0_hint.push(b as u32);
                threshold += HIGH_HINT_STEP as u64;
            }
        }
        s0_hint.push(nb as u32);
        s0_hint.shrink_to_fit();

        Self {
            prefix: Storage::from(prefix),
            s1_hint: Storage::from(s1_hint),
            s0_hint: Storage::from(s0_hint),
        }
    }

    /// Locates the word-block containing the `k`-th bit of the requested
    /// polarity and returns `(block, rank_within_block)`.
    #[inline(always)]
    fn locate_block(&self, k: usize, ones: bool) -> Option<(usize, usize)> {
        let prefix = &self.prefix[..];
        let nb = prefix.len().checked_sub(1)?;
        let total = if ones {
            prefix[nb] as usize
        } else {
            (HIGH_PREFIX_BLOCK_WORDS * 64 * nb) - prefix[nb] as usize
        };
        if k >= total {
            return None;
        }

        let rank_at = |b: usize| -> usize {
            if ones {
                prefix[b] as usize
            } else {
                HIGH_PREFIX_BLOCK_WORDS * 64 * b - prefix[b] as usize
            }
        };

        let (mut lo, mut hi) = (0usize, nb);
        let hint = if ones { &self.s1_hint } else { &self.s0_hint };
        if !hint.is_empty() {
            let chunk = k / HIGH_HINT_STEP;
            if chunk != 0 {
                lo = hint[chunk - 1] as usize;
            }
            if chunk < hint.len() {
                hi = (hint[chunk] as usize + 1).min(nb);
            }
        }

        while hi - lo > 1 {
            let mid = (lo + hi) / 2;
            if rank_at(mid) <= k {
                lo = mid;
            } else {
                hi = mid;
            }
        }
        Some((lo, k - rank_at(lo)))
    }
}

impl Serializable for HighIndex {
    fn serialize_into<W: Write>(&self, mut writer: W) -> Result<usize> {
        let mut mem = 0;
        mem += self.prefix.serialize_into(&mut writer)?;
        mem += self.s1_hint.serialize_into(&mut writer)?;
        mem += self.s0_hint.serialize_into(&mut writer)?;
        Ok(mem)
    }

    fn deserialize_from<R: Read>(mut reader: R) -> Result<Self> {
        Ok(Self {
            prefix: Storage::<u64>::deserialize_from(&mut reader)?,
            s1_hint: Storage::<u32>::deserialize_from(&mut reader)?,
            s0_hint: Storage::<u32>::deserialize_from(&mut reader)?,
        })
    }

    fn deserialize_from_bytes(bytes: &mut Bytes) -> Result<Self> {
        Ok(Self {
            prefix: Storage::<u64>::deserialize_from_bytes(&mut *bytes)?,
            s1_hint: Storage::<u32>::deserialize_from_bytes(&mut *bytes)?,
            s0_hint: Storage::<u32>::deserialize_from_bytes(&mut *bytes)?,
        })
    }

    fn size_in_bytes(&self) -> usize {
        self.prefix.size_in_bytes() + self.s1_hint.size_in_bytes() + self.s0_hint.size_in_bytes()
    }
}

impl EliasFano {
    /// Creates a new sequence from a bit stream.
    ///
    /// # Arguments
    ///
    /// - `bits`: Bit stream.
    ///
    /// # Errors
    ///
    /// An error is returned if
    ///
    ///  - `bits` is an empty stream, or
    ///  - `bits` contains no set bit.
    pub fn from_bits<I>(bits: I) -> Result<Self>
    where
        I: IntoIterator<Item = bool>,
    {
        let bv = BitVector::from_bits(bits);
        if bv.is_empty() {
            return Err(SucdsError::invalid_argument("bits must not be empty."));
        }
        let num_bits = bv.len();
        let num_ones = bv.num_ones();
        if num_ones == 0 {
            return Err(SucdsError::invalid_argument(
                "bits must contains one set bit at least.",
            ));
        }
        let mut builder = EliasFanoBuilder::new(num_bits as u64, num_ones)?;
        for pos in 0..num_bits {
            if bv.access(pos).unwrap() {
                builder.push(pos as u64)?;
            }
        }
        Ok(builder.build())
    }

    /// Builds an index to enable operations [`Self::rank()`],
    /// [`Self::predecessor()`], and [`Self::successor()`].
    #[must_use]
    pub fn enable_rank(mut self) -> Self {
        self.high_bits = self.high_bits.enable_select0();
        self
    }

    /// Checks if [`Self::enable_rank()`] is set.
    #[inline(always)]
    pub const fn has_rank(&self) -> bool {
        self.high_bits.has_select0()
    }

    /// Gets the difference between the `k-1`-th and `k`-th integers
    /// (i.e., `select(k) - select(k-1)`), returning [`None`] if out of bounds.
    ///
    /// # Complexity
    ///
    /// Constant
    ///
    /// # Examples
    ///
    /// ```
    /// # fn main() -> sucds::Result<()> {
    /// use sucds::mii_sequences::EliasFanoBuilder;
    ///
    /// let mut efb = EliasFanoBuilder::new(8, 4)?;
    /// efb.extend([1, 3, 3, 7])?;
    /// let ef = efb.build();
    ///
    /// assert_eq!(ef.delta(0), Some(1));
    /// assert_eq!(ef.delta(1), Some(2));
    /// assert_eq!(ef.delta(2), Some(0));
    /// assert_eq!(ef.delta(3), Some(4));
    /// assert_eq!(ef.delta(4), None);
    /// # Ok(())
    /// # }
    /// ```
    #[inline(always)]
    pub fn delta(&self, k: usize) -> Option<u64> {
        if self.len() <= k {
            return None;
        }
        let high_val = self.high_select1(k).unwrap();
        let low_val = self
            .low_bits
            .get_bits(k * self.low_len, self.low_len)
            .unwrap();
        let delta = if k != 0 {
            (((high_val
                - self
                    .high_bits
                    .bit_vector()
                    .predecessor1(high_val - 1)
                    .unwrap()
                - 1) as u64)
                << self.low_len)
                + low_val
                - self
                    .low_bits
                    .get_bits((k - 1) * self.low_len, self.low_len)
                    .unwrap()
        } else {
            (((high_val - k) as u64) << self.low_len) | low_val
        };
        Some(delta)
    }

    /// Finds the position `k` such that `select(k) == val`.
    ///
    /// Note that, if there are multiple values of `val`, one of them is returned.
    ///
    /// # Arguments
    ///
    /// - `val`: Integer to be searched.
    ///
    /// # Complexity
    ///
    /// $`O(\lg n)`$
    ///
    /// # Examples
    ///
    /// ```
    /// # fn main() -> sucds::Result<()> {
    /// use sucds::mii_sequences::EliasFanoBuilder;
    ///
    /// let mut efb = EliasFanoBuilder::new(11, 6)?;
    /// efb.extend([1, 3, 3, 6, 7, 10])?;
    /// let ef = efb.build();
    ///
    /// assert_eq!(ef.binsearch(6), Some(3));
    /// assert_eq!(ef.binsearch(10), Some(5));
    /// assert_eq!(ef.binsearch(9), None);
    /// # Ok(())
    /// # }
    /// ```
    #[inline(always)]
    pub fn binsearch(&self, val: u64) -> Option<usize> {
        // TODO(kampersanda): Implement Access.
        self.binsearch_range(0..self.len(), val)
    }

    /// Finds the position `k` such that `select(k) == val` and `k in range`.
    ///
    /// Note that, if there are multiple values of `val`, one of them is returned.
    ///
    /// # Arguments
    ///
    /// - `range`: Position range to be searched.
    /// - `val`: Integer to be searched.
    ///
    /// # Complexity
    ///
    /// $`O(\lg |R|)`$ for the range $`R`$.
    ///
    /// # Examples
    ///
    /// ```
    /// # fn main() -> sucds::Result<()> {
    /// use sucds::mii_sequences::EliasFanoBuilder;
    ///
    /// let mut efb = EliasFanoBuilder::new(11, 6)?;
    /// efb.extend([1, 3, 3, 6, 7, 10])?;
    /// let ef = efb.build();
    ///
    /// assert_eq!(ef.binsearch_range(1..4, 6), Some(3));
    /// assert_eq!(ef.binsearch_range(5..6, 10), Some(5));
    /// assert_eq!(ef.binsearch_range(1..3, 6), None);
    /// # Ok(())
    /// # }
    /// ```
    #[inline(always)]
    pub fn binsearch_range(&self, range: Range<usize>, val: u64) -> Option<usize> {
        // TODO(kampersanda): Bound check.
        if range.is_empty() {
            return None;
        }

        // Binary search
        let (mut lo, mut hi) = (range.start, range.end);
        while hi - lo > LINEAR_SCAN_THRESHOLD {
            let mi = (lo + hi) / 2;
            let x = self.select(mi).unwrap();
            if val == x {
                return Some(mi);
            }
            if val < x {
                hi = mi;
            } else {
                lo = mi + 1;
            }
        }

        // Linear scan
        let mut it = self.iter(lo);
        for i in lo..hi {
            let x = it.next().unwrap();
            if val == x {
                return Some(i);
            }
        }
        None
    }

    /// Returns the number of integers less than `val`, or
    /// [`None`] if `self.universe() < val`.
    ///
    /// The high bits locate the bucket of integers sharing the high part of
    /// `val`. The standard Elias-Fano correction walks the tail of that bucket
    /// element by element, which is linear in the bucket size when many values
    /// share a high part (e.g. a buffered flush of near-equal timestamps).
    /// Here the bucket is bounded exactly by two `select0` queries and its
    /// sorted low parts are searched with a binary lower bound, giving the same
    /// result in logarithmic time regardless of bucket density.
    ///
    /// # Complexity
    ///
    /// $`O(\lg B)`$, where $`B`$ is the number of integers sharing the high
    /// part of `val` (and $`B = 0`$ for an empty bucket).
    ///
    /// # Panics
    ///
    /// It panics if the index is not built by [`Self::enable_rank()`].
    ///
    /// # Examples
    ///
    /// ```
    /// # fn main() -> sucds::Result<()> {
    /// use sucds::mii_sequences::EliasFanoBuilder;
    ///
    /// let mut efb = EliasFanoBuilder::new(8, 4)?;
    /// efb.extend([1, 3, 3, 7])?;
    /// let ef = efb.build().enable_rank();
    ///
    /// assert_eq!(ef.rank(3), Some(1));
    /// assert_eq!(ef.rank(4), Some(3));
    /// assert_eq!(ef.rank(8), Some(4));
    /// assert_eq!(ef.rank(9), None);
    /// # Ok(())
    /// # }
    /// ```
    #[inline(always)]
    pub fn rank(&self, val: u64) -> Option<usize> {
        if self.universe() < val {
            return None;
        }
        if self.universe() == val {
            return Some(self.len());
        }

        let high = (val >> self.low_len) as usize;
        let low_val = val & ((1 << self.low_len) - 1);

        // For the Elias-Fano high bitmap, `select0(h) = h + C_h`, where `C_h`
        // is the number of elements whose high part is at most `h`. Hence the
        // queried high bucket is exactly the index range `[C_{h-1}, C_h)`.
        // The prefix directory keeps these boundary lookups cheap even when
        // the bucket contains a long run of equal high parts.
        let bucket_end = self.high_select0(high).unwrap() - high;
        let bucket_start = if high == 0 {
            0
        } else {
            self.high_select0(high - 1).unwrap() - (high - 1)
        };

        // Low parts inside one high bucket are nondecreasing because the stored
        // sequence is monotone increasing. `rank(val)` is the first index whose
        // low part is >= `low_val` (all earlier buckets are strictly smaller).
        let lo = self.lower_bound_low(bucket_start, bucket_end, low_val);
        Some(lo)
    }

    /// Finds the first index `k` in `[start, end)` whose packed low part is at
    /// least `low_val`.
    #[inline(always)]
    fn lower_bound_low(&self, start: usize, end: usize, low_val: u64) -> usize {
        // Fast path for the common 16-bit low parts: the packed words hold four
        // contiguous little-endian `u16` chunks per word, so the bucket is a
        // plain sorted `&[u16]` and the standard binary search is tightly coded.
        if self.low_len == 16 && cfg!(target_endian = "little") {
            let lows = self.low_u16_slice();
            let slice = &lows[start..end];
            return start + slice.partition_point(|&x| x < low_val as u16);
        }

        let (mut lo, mut hi) = (start, end);
        while lo < hi {
            let mid = (lo + hi) / 2;
            if self.low_part(mid) >= low_val {
                hi = mid;
            } else {
                lo = mid + 1;
            }
        }
        lo
    }

    /// Views the packed 16-bit low parts as a slice of `u16`.
    ///
    /// Only valid on little-endian targets where the 16-bit chunks are packed
    /// contiguously four per `u64` word without crossing word boundaries.
    #[inline(always)]
    fn low_u16_slice(&self) -> &[u16] {
        let words = self.low_bits.words();
        // SAFETY: the storage is aligned for `u64` (hence for `u16`), its length
        // is a multiple of `size_of::<u64>()`, and on little-endian each packed
        // 16-bit chunk occupies the corresponding two bytes in order.
        unsafe {
            core::slice::from_raw_parts(
                words.as_ptr() as *const u16,
                words.len() * (core::mem::size_of::<u64>() / core::mem::size_of::<u16>()),
            )
        }
    }

    /// Reads the `k`-th packed low part.
    ///
    /// When `low_len` divides 64, chunks are word-aligned and never cross a
    /// 64-bit word, so this is a single masked load; otherwise it falls back to
    /// the general bit-extraction routine.
    #[inline(always)]
    fn low_part(&self, k: usize) -> u64 {
        let len = self.low_len;
        if len == 0 {
            return 0;
        }
        if 64 % len == 0 {
            let per_word = 64 / len;
            let word = self.low_bits.words()[k / per_word];
            let shift = (k % per_word) * len;
            let mask = if len == 64 {
                u64::MAX
            } else {
                (1u64 << len) - 1
            };
            (word >> shift) & mask
        } else {
            self.low_bits.get_bits(k * len, len).unwrap()
        }
    }

    /// Returns the position of the `k`-th smallest integer, or
    /// [`None`] if `self.len() <= k`.
    ///
    /// # Complexity
    ///
    /// Constant
    ///
    /// # Examples
    ///
    /// ```
    /// # fn main() -> sucds::Result<()> {
    /// use sucds::mii_sequences::EliasFanoBuilder;
    ///
    /// let mut efb = EliasFanoBuilder::new(8, 4)?;
    /// efb.extend([1, 3, 3, 7])?;
    /// let ef = efb.build();
    ///
    /// assert_eq!(ef.select(0), Some(1));
    /// assert_eq!(ef.select(1), Some(3));
    /// assert_eq!(ef.select(2), Some(3));
    /// assert_eq!(ef.select(3), Some(7));
    /// assert_eq!(ef.select(4), None);
    /// # Ok(())
    /// # }
    /// ```
    #[inline(always)]
    pub fn select(&self, k: usize) -> Option<u64> {
        if self.len() <= k {
            None
        } else {
            Some((((self.high_select1(k).unwrap() - k) as u64) << self.low_len) | self.low_part(k))
        }
    }

    /// Returns the position of the `k`-th set bit in the high bitmap.
    ///
    /// The DArray's anchored select is the fast path for ordinary distributions.
    /// When its subblock scan would cross a long run, the bounded probe bails
    /// out and the prefix directory resolves the query in logarithmic time
    /// without scanning the run.
    #[inline(always)]
    fn high_select1(&self, k: usize) -> Option<usize> {
        let da = &self.high_bits;
        if let Some(pos) = unsafe {
            da.s1_index()
                .select_bounded::<true>(da.bit_vector(), k, HIGH_SELECT_SCAN_BUDGET)
        } {
            return Some(pos);
        }
        self.prefix_select1(k)
    }

    /// Returns the position of the `k`-th unset bit in the high bitmap, with
    /// the same hybrid strategy as [`Self::high_select1`].
    #[inline(always)]
    fn high_select0(&self, k: usize) -> Option<usize> {
        let da = &self.high_bits;
        if let Some(s0) = da.s0_index() {
            if let Some(pos) =
                unsafe { s0.select_bounded::<false>(da.bit_vector(), k, HIGH_SELECT_SCAN_BUDGET) }
            {
                return Some(pos);
            }
        }
        self.prefix_select0(k)
    }

    /// Gap-robust `select1` over the high bitmap via [`HighIndex`].
    #[inline(always)]
    fn prefix_select1(&self, k: usize) -> Option<usize> {
        let words = self.high_bits.bit_vector().words();
        let (block, mut rem) = self.high_index.locate_block(k, true)?;
        let first_word = block * HIGH_PREFIX_BLOCK_WORDS;
        let last_word = (first_word + HIGH_PREFIX_BLOCK_WORDS).min(words.len());
        for w in first_word..last_word {
            let word = words[w];
            let cnt = broadword::popcount(word);
            if rem < cnt {
                return Some(w * 64 + broadword::select_in_word(word, rem).unwrap());
            }
            rem -= cnt;
        }
        None
    }

    /// Gap-robust `select0` over the high bitmap via [`HighIndex`].
    #[inline(always)]
    fn prefix_select0(&self, k: usize) -> Option<usize> {
        let bv = self.high_bits.bit_vector();
        let words = bv.words();
        let bit_len = bv.len();
        let (block, mut rem) = self.high_index.locate_block(k, false)?;
        let first_word = block * HIGH_PREFIX_BLOCK_WORDS;
        let last_word = (first_word + HIGH_PREFIX_BLOCK_WORDS).min(words.len());
        for w in first_word..last_word {
            let mut word = !words[w];
            if w + 1 == words.len() && bit_len % 64 != 0 {
                word &= (1u64 << (bit_len % 64)) - 1;
            }
            let cnt = broadword::popcount(word);
            if rem < cnt {
                let pos = w * 64 + broadword::select_in_word(word, rem).unwrap();
                return (pos < bit_len).then_some(pos);
            }
            rem -= cnt;
        }
        None
    }

    /// Gets the largest element `pred` such that `pred <= val`, or
    /// [`None`] if `self.universe() <= val`.
    ///
    /// # Arguments
    ///
    /// - `val`: Predecessor query.
    ///
    /// # Complexity
    ///
    /// $`O(\lg \frac{u}{n})`$
    ///
    /// # Examples
    ///
    /// ```
    /// # fn main() -> sucds::Result<()> {
    /// use sucds::mii_sequences::EliasFanoBuilder;
    ///
    /// let mut efb = EliasFanoBuilder::new(8, 4)?;
    /// efb.extend([1, 3, 3, 7])?;
    /// let ef = efb.build().enable_rank();
    ///
    /// assert_eq!(ef.predecessor(4), Some(3));
    /// assert_eq!(ef.predecessor(3), Some(3));
    /// assert_eq!(ef.predecessor(2), Some(1));
    /// assert_eq!(ef.predecessor(0), None);
    /// # Ok(())
    /// # }
    /// ```
    #[inline(always)]
    pub fn predecessor(&self, val: u64) -> Option<u64> {
        if self.universe() <= val {
            None
        } else {
            let i = self.rank(val + 1).unwrap();
            if i > 0 {
                self.select(i - 1)
            } else {
                None
            }
        }
    }

    /// Gets the smallest element `succ` such that `succ >= val`, or
    /// [`None`] if `self.universe() <= val`.
    ///
    /// # Arguments
    ///
    /// - `val`: Successor query.
    ///
    /// # Complexity
    ///
    /// $`O(\lg \frac{u}{n})`$
    ///
    /// # Examples
    ///
    /// ```
    /// # fn main() -> sucds::Result<()> {
    /// use sucds::mii_sequences::EliasFanoBuilder;
    ///
    /// let mut efb = EliasFanoBuilder::new(8, 4)?;
    /// efb.extend([1, 3, 3, 7])?;
    /// let ef = efb.build().enable_rank();
    ///
    /// assert_eq!(ef.successor(0), Some(1));
    /// assert_eq!(ef.successor(2), Some(3));
    /// assert_eq!(ef.successor(3), Some(3));
    /// assert_eq!(ef.successor(8), None);
    /// # Ok(())
    /// # }
    /// ```
    #[inline(always)]
    pub fn successor(&self, val: u64) -> Option<u64> {
        if self.universe() <= val {
            None
        } else {
            let i = self.rank(val).unwrap();
            if i < self.len() {
                self.select(i)
            } else {
                None
            }
        }
    }

    /// Creates an iterator of [`Iter`] to enumerate integers from the `k`-th one.
    ///
    /// # Arguments
    ///
    /// - `k`: Position to start enumeration.
    ///
    /// # Examples
    ///
    /// ```
    /// # fn main() -> sucds::Result<()> {
    /// use sucds::mii_sequences::EliasFanoBuilder;
    ///
    /// let mut efb = EliasFanoBuilder::new(8, 4)?;
    /// efb.extend([1, 3, 3, 7])?;
    /// let ef = efb.build();
    ///
    /// let mut it = ef.iter(1);
    /// assert_eq!(it.next(), Some(3));
    /// assert_eq!(it.next(), Some(3));
    /// assert_eq!(it.next(), Some(7));
    /// assert_eq!(it.next(), None);
    /// # Ok(())
    /// # }
    /// ```
    pub fn iter(&self, k: usize) -> Iter<'_> {
        Iter::new(self, k)
    }

    /// Gets the number of integers.
    #[inline(always)]
    pub const fn len(&self) -> usize {
        self.high_bits.num_ones()
    }

    /// Checks if the sequence is empty.
    #[inline(always)]
    pub const fn is_empty(&self) -> bool {
        self.len() == 0
    }

    /// Returns the universe, i.e., the (exclusive) upper bound of possible integers.
    #[inline(always)]
    pub const fn universe(&self) -> u64 {
        self.universe
    }
}

impl EliasFano {
    /// Deserializes the sequence and checks the consistency of its fields.
    fn deserialize_with<Src: Source>(src: &mut Src, checked: bool) -> Result<Self> {
        let high_bits: DArray = src.read(checked)?;
        let low_bits: BitVector = src.read(checked)?;
        let high_index: HighIndex = src.read(checked)?;
        let low_len: usize = src.read(checked)?;
        let universe: u64 = src.read(checked)?;
        if low_len >= 64 {
            return Err(SucdsError::invalid_data(format!(
                "low_len must be less than 64, but got {low_len}."
            )));
        }
        let len = high_bits.num_ones();
        if len.checked_mul(low_len) != Some(low_bits.len()) {
            return Err(SucdsError::invalid_data(format!(
                "The number of low bits must be len*low_len={len}*{low_len}, but got {}.",
                low_bits.len()
            )));
        }
        if checked && high_index != HighIndex::build(high_bits.bit_vector()) {
            return Err(SucdsError::invalid_data(format!(
                "The high-bit select directory does not match the high bit vector."
            )));
        }
        // rank(val) for val < universe needs the unset bit for the high part of val.
        if let Some(max_val) = universe.checked_sub(1) {
            if (high_bits.len() - len) as u64 <= max_val >> low_len {
                return Err(SucdsError::invalid_data(format!(
                    "The high bits must have more than {} unset bits, but got {}.",
                    max_val >> low_len,
                    high_bits.len() - len
                )));
            }
        }
        let ef = Self {
            high_bits,
            low_bits,
            high_index,
            low_len,
            universe,
        };
        // High parts never decrease, so the largest value is in the last high bucket,
        // whose low parts can be in any order.
        if let Some(last) = len.checked_sub(1) {
            let high = |k| ef.high_bits.select1(k).unwrap() - k;
            let last_high = high(last);
            // Checking the high part first keeps `select` from wrapping around in the shift.
            let mut last_bucket = (0..len).rev().take_while(|&k| high(k) == last_high);
            if last_high as u64 > universe >> low_len
                || last_bucket.any(|k| ef.select(k).unwrap() >= universe)
            {
                return Err(SucdsError::invalid_data(format!(
                    "Values must be less than universe={universe}."
                )));
            }
        }
        Ok(ef)
    }
}

impl Serializable for EliasFano {
    fn serialize_into<W: Write>(&self, mut writer: W) -> Result<usize> {
        let mut mem = 0;
        mem += self.high_bits.serialize_into(&mut writer)?;
        mem += self.low_bits.serialize_into(&mut writer)?;
        mem += self.high_index.serialize_into(&mut writer)?;
        mem += self.low_len.serialize_into(&mut writer)?;
        mem += self.universe.serialize_into(&mut writer)?;
        Ok(mem)
    }

    /// Deserializes the sequence and checks its consistency.
    ///
    /// # Complexity
    ///
    /// $`O(n + n\ell)`$, where $`n`$ is the number of integers and $`\ell`$ is the number of low bits per integer.
    /// It includes rebuilding the indexes of the high bits, which have $`O(n)`$ bits,
    /// and checking the integers in the last high bucket.
    fn deserialize_from<R: Read>(mut reader: R) -> Result<Self> {
        Self::deserialize_with(&mut reader, true)
    }

    /// Deserializes the sequence without checking the indexes of the high bits.
    ///
    /// # Complexity
    ///
    /// $`O(n + n\ell)`$, where $`n`$ is the number of integers and $`\ell`$ is the number of low bits per integer.
    /// It skips rebuilding the indexes of the high bits, but still checks the integers in the last high bucket.
    fn deserialize_from_unchecked<R: Read>(mut reader: R) -> Result<Self> {
        Self::deserialize_with(&mut reader, false)
    }

    /// Deserializes the data structure from the shared bytes in the same manner as
    /// [`Self::deserialize_from()`], sharing its arrays with `bytes`.
    ///
    /// # Complexity
    ///
    /// That of [`Self::deserialize_from()`], except that the arrays are shared in constant time.
    fn deserialize_from_bytes(bytes: &mut Bytes) -> Result<Self> {
        Self::deserialize_with(&mut Shared(bytes), true)
    }

    /// Deserializes the data structure from the shared bytes in the same manner as
    /// [`Self::deserialize_from_unchecked()`], sharing its arrays with `bytes`.
    ///
    /// # Complexity
    ///
    /// That of [`Self::deserialize_from_unchecked()`], except that the arrays are shared in constant time.
    fn deserialize_from_bytes_unchecked(bytes: &mut Bytes) -> Result<Self> {
        Self::deserialize_with(&mut Shared(bytes), false)
    }

    fn size_in_bytes(&self) -> usize {
        self.high_bits.size_in_bytes()
            + self.low_bits.size_in_bytes()
            + self.high_index.size_in_bytes()
            + usize::size_of().unwrap() * 2
    }
}

/// Builder for [`EliasFano`].
///
/// # Examples
///
/// ```
/// # fn main() -> sucds::Result<()> {
/// use sucds::mii_sequences::EliasFanoBuilder;
///
/// let mut efb = EliasFanoBuilder::new(8, 5)?;
///
/// assert_eq!(efb.universe(), 8);
/// assert_eq!(efb.num_vals(), 5);
///
/// efb.push(1)?;
/// efb.push(3)?;
/// efb.extend([3, 5, 7])?;
///
/// let ef = efb.build();
/// assert_eq!(ef.len(), 5);
/// assert_eq!(ef.universe(), 8);
/// # Ok(())
/// # }
/// ```
pub struct EliasFanoBuilder {
    high_bits: BitVector,
    low_bits: BitVector,
    universe: u64,
    num_vals: usize,
    num_pushed: usize,
    last: u64,
    low_len: usize,
}

impl EliasFanoBuilder {
    /// Creates a new builder.
    ///
    /// # Arguments
    ///
    /// - `universe`: The (exclusive) upper bound of integers to be stored, i.e., an integer in `[0..universe - 1]`.
    /// - `num_vals`: The number of integers that will be pushed (> 0).
    ///
    /// # Errors
    ///
    /// An error is returned if `num_vals == 0`.
    pub fn new(universe: u64, num_vals: usize) -> Result<Self> {
        if num_vals == 0 {
            return Err(SucdsError::invalid_argument("num_vals must not be zero."));
        }
        let low_len = broadword::msb(universe / num_vals as u64).unwrap_or(0);
        Ok(Self {
            high_bits: BitVector::from_bit(
                false,
                (num_vals + 1) + (universe >> low_len) as usize + 1,
            ),
            low_bits: BitVector::new(),
            universe,
            num_vals,
            num_pushed: 0,
            last: 0,
            low_len,
        })
    }

    /// Pushes integer `val` at the end.
    ///
    /// # Arguments
    ///
    /// - `val`: Pushed integer that must be no less than the last one.
    ///
    /// # Errors
    ///
    /// An error is returned if
    ///
    /// - `val` is less than the last one,
    /// - `val` is no less than [`Self::universe()`], or
    /// - the number of stored integers becomes no less than [`Self::num_vals()`].
    pub fn push(&mut self, val: u64) -> Result<()> {
        if val < self.last {
            return Err(SucdsError::invalid_argument(format!(
                "val must be no less than the last one {}, but got {val}.",
                self.last
            )));
        }
        if self.universe <= val {
            return Err(SucdsError::invalid_argument(format!(
                "val must be less than self.universe()={}, but got {val}.",
                self.universe
            )));
        }
        if self.num_vals <= self.num_pushed {
            return Err(SucdsError::invalid_state(format!(
                "The number of pushed integers must not exceed self.num_vals()={}.",
                self.num_vals
            )));
        }

        self.last = val;
        let low_mask = (1 << self.low_len) - 1;
        if self.low_len != 0 {
            self.low_bits
                .push_bits(val & low_mask, self.low_len)
                .unwrap();
        }
        self.high_bits
            .set_bit((val >> self.low_len) as usize + self.num_pushed, true)
            .unwrap();
        self.num_pushed += 1;

        Ok(())
    }

    /// Appends integers at the end.
    ///
    /// # Arguments
    ///
    /// - `vals`: Pushed integers that are monotone increasing.
    ///
    /// # Errors
    ///
    /// An error is returned if
    ///
    /// - `vals` is not monotone increasing (also compared to the current last value),
    /// - values in `vals` is no less than [`Self::universe()`], or
    /// - the number of stored integers becomes no less than [`Self::num_vals()`].
    pub fn extend<I>(&mut self, vals: I) -> Result<()>
    where
        I: IntoIterator<Item = u64>,
    {
        for val in vals {
            self.push(val)?;
        }
        Ok(())
    }

    /// Builds [`EliasFano`] from the pushed integers.
    pub fn build(self) -> EliasFano {
        let high_index = HighIndex::build(&self.high_bits);
        EliasFano {
            high_bits: DArray::from_bits(self.high_bits.iter()),
            low_bits: self.low_bits,
            high_index,
            low_len: self.low_len,
            universe: self.universe,
        }
    }

    /// Returns the universe, i.e., the (exclusive) upper bound of possible integers.
    #[inline(always)]
    pub const fn universe(&self) -> u64 {
        self.universe
    }

    /// Returns the number of integers that can be stored.
    #[inline(always)]
    pub const fn num_vals(&self) -> usize {
        self.num_vals
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_from_bits_empty() {
        let e = EliasFano::from_bits([]);
        assert!(matches!(e, Err(SucdsError::InvalidArgument(_))));
    }

    #[test]
    fn test_from_bits_unset() {
        let e = EliasFano::from_bits([false, false, false]);
        assert!(matches!(e, Err(SucdsError::InvalidArgument(_))));
    }

    #[test]
    fn test_serialize() {
        let mut bytes = vec![];
        let ef = EliasFano::from_bits([false, true, true, true, false, true])
            .unwrap()
            .enable_rank();
        let size = ef.serialize_into(&mut bytes).unwrap();
        let other = EliasFano::deserialize_from(&bytes[..]).unwrap();
        assert_eq!(ef, other);
        assert_eq!(size, bytes.len());
        assert_eq!(size, ef.size_in_bytes());
    }

    fn serialized_example() -> alloc::vec::Vec<u8> {
        let mut b = EliasFanoBuilder::new(65, 4).unwrap();
        b.extend([0, 2, 4, 64]).unwrap();
        let mut bytes = vec![];
        b.build().serialize_into(&mut bytes).unwrap();
        bytes
    }

    #[test]
    fn test_deserialize_unchecked() {
        let mut b = EliasFanoBuilder::new(10_000, 1000).unwrap();
        b.extend((0..1000).map(|i| i * 7)).unwrap();
        let efs = vec![b.build().enable_rank()];
        let mut bytes = vec![];
        efs.serialize_into(&mut bytes).unwrap();
        let other = alloc::vec::Vec::<EliasFano>::deserialize_from_unchecked(&bytes[..]).unwrap();
        assert_eq!(efs, other);
    }

    #[test]
    fn test_deserialize_huge_len() {
        let mut bytes = serialized_example();
        bytes[0..8].copy_from_slice(&(1u64 << 43).to_le_bytes());
        let e = EliasFano::deserialize_from(&bytes[..]);
        assert!(e.is_err());
    }

    #[test]
    fn test_deserialize_inconsistent_low_len() {
        let mut bytes = serialized_example();
        let n = bytes.len();
        bytes[n - 16..n - 8].copy_from_slice(&40u64.to_le_bytes());
        let e = EliasFano::deserialize_from(&bytes[..]);
        assert!(matches!(e, Err(SucdsError::InvalidData(_))));
    }

    #[test]
    fn test_deserialize_inconsistent_universe() {
        let mut bytes = serialized_example();
        let n = bytes.len();
        bytes[n - 8..].copy_from_slice(&u64::MAX.to_le_bytes());
        let e = EliasFano::deserialize_from(&bytes[..]);
        assert!(matches!(e, Err(SucdsError::InvalidData(_))));
    }

    fn serialize_raw(
        high_bits: &[bool],
        low_bits: &[bool],
        low_len: usize,
        universe: u64,
    ) -> alloc::vec::Vec<u8> {
        let high_bits = DArray::from_bits(high_bits.iter().copied());
        let high_index = HighIndex::build(high_bits.bit_vector());
        let ef = EliasFano {
            high_bits,
            low_bits: BitVector::from_bits(low_bits.iter().copied()),
            high_index,
            low_len,
            universe,
        };
        let mut bytes = vec![];
        ef.serialize_into(&mut bytes).unwrap();
        bytes
    }

    #[test]
    fn test_deserialize_high_part_beyond_universe() {
        // select(0) would be 3 >= universe = 2.
        let bytes = serialize_raw(&[false, false, false, true, false], &[], 0, 2);
        let e = EliasFano::deserialize_from(&bytes[..]);
        assert!(matches!(e, Err(SucdsError::InvalidData(_))));
    }

    #[test]
    fn test_deserialize_low_part_beyond_universe() {
        // Values are [4, 5], both in the last high bucket, and 5 >= universe = 5.
        let bytes = serialize_raw(
            &[false, false, true, true, false, false, false],
            &[false, true],
            1,
            5,
        );
        let e = EliasFano::deserialize_from(&bytes[..]);
        assert!(matches!(e, Err(SucdsError::InvalidData(_))));
    }

    #[test]
    fn test_deserialize_wrapping_value() {
        // The value is 2^64, which wraps to 0 when decoded.
        let bytes = serialize_raw(&[false, false, true], &[false; 63], 63, 1);
        let e = EliasFano::deserialize_from(&bytes[..]);
        assert!(matches!(e, Err(SucdsError::InvalidData(_))));
    }

    #[test]
    fn test_builder_new_zero_size() {
        let e = EliasFanoBuilder::new(3, 0);
        assert!(matches!(e, Err(SucdsError::InvalidArgument(_))));
    }

    #[test]
    fn test_builder_push_decrease() {
        let mut b = EliasFanoBuilder::new(3, 2).unwrap();
        b.push(2).unwrap();
        let e = b.push(1);
        assert!(matches!(e, Err(SucdsError::InvalidArgument(_))));
    }

    #[test]
    fn test_builder_overflow_universe() {
        let mut b = EliasFanoBuilder::new(3, 2).unwrap();
        let e = b.push(3);
        assert!(matches!(e, Err(SucdsError::InvalidArgument(_))));
    }

    #[test]
    fn test_builder_overflow_num_vals() {
        let mut b = EliasFanoBuilder::new(3, 1).unwrap();
        b.push(1).unwrap();
        let e = b.push(2);
        assert!(matches!(e, Err(SucdsError::InvalidState(_))));
    }
}
