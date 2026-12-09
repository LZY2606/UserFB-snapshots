// Copyright 2018 Developers of the Rand project.
//
// Licensed under the Apache License, Version 2.0 <LICENSE-APACHE or
// https://www.apache.org/licenses/LICENSE-2.0> or the MIT license
// <LICENSE-MIT or https://opensource.org/licenses/MIT>, at your
// option. This file may not be copied, modified, or distributed
// except according to those terms.

use super::{Error, Weight};
use crate::Rng;
use crate::distr::Distribution;
use crate::distr::uniform::{SampleBorrow, SampleUniform, UniformSampler};

// Note that this whole module is only imported if feature="alloc" is enabled.
use alloc::vec;
use alloc::vec::Vec;
use core::fmt::{self, Debug};

#[cfg(feature = "serde")]
use serde::{Deserialize, Serialize};

/// A distribution using weighted sampling of discrete items.
///
/// Sampling a `WeightedIndex` distribution returns the index of a randomly
/// selected element from the iterator used when the `WeightedIndex` was
/// created. The chance of a given element being picked is proportional to the
/// weight of the element. The weights can use any type `X` for which an
/// implementation of [`Uniform<X>`] exists. The implementation guarantees that
/// elements with zero weight are never picked, even when the weights are
/// floating point numbers.
///
/// # Performance
///
/// Time complexity of sampling from `WeightedIndex` is `O(log N)` where
/// `N` is the number of weights.
///
/// For floating-point weight types (`f32`/`f64`), updating `k` weights through
/// [`WeightedIndex::update_weights`] costs `O(k log N)`; the internal structure
/// is rebuilt from the stored weights rather than adjusted incrementally, so
/// rounding errors cannot accumulate over a long update history (a huge
/// transient weight cannot corrupt the other slots when it is reset).
/// For integer weight types, an update still takes `O(N)` time.
/// See also [`rand_distr::weighted`] for alternative implementations supporting
/// potentially-faster sampling or a more easily modifiable tree structure.
///
/// A `WeightedIndex<X>` stores the weights of type `X` alongside its internal
/// sampling structure, so [`WeightedIndex::weights`] and
/// [`WeightedIndex::weight`] always report the last weight that was set.
///
/// Sampling from `WeightedIndex` will result in a single call to
/// `Uniform<X>::sample` (method of the [`Distribution`] trait), which typically
/// will request a single value from the underlying [`Rng`], though the
/// exact number depends on the implementation of `Uniform<X>::sample`.
///
/// # Example
///
/// ```
/// use rand::prelude::*;
/// use rand::distr::weighted::WeightedIndex;
///
/// let choices = ['a', 'b', 'c'];
/// let weights = [2,   1,   1];
/// let dist = WeightedIndex::new(&weights).unwrap();
/// let mut rng = rand::rng();
/// for _ in 0..100 {
///     // 50% chance to print 'a', 25% chance to print 'b', 25% chance to print 'c'
///     println!("{}", choices[dist.sample(&mut rng)]);
/// }
///
/// let items = [('a', 0.0), ('b', 3.0), ('c', 7.0)];
/// let dist2 = WeightedIndex::new(items.iter().map(|item| item.1)).unwrap();
/// for _ in 0..100 {
///     // 0% chance to print 'a', 30% chance to print 'b', 70% chance to print 'c'
///     println!("{}", items[dist2.sample(&mut rng)].0);
/// }
/// ```
///
/// [`Uniform<X>`]: crate::distr::Uniform
/// [`Rng`]: crate::Rng
/// [`rand_distr::weighted`]: https://docs.rs/rand_distr/latest/rand_distr/weighted/index.html
#[cfg_attr(
    feature = "serde",
    derive(Serialize, Deserialize),
    serde(bound(
        serialize = "X: Serialize, X::Sampler: Serialize",
        deserialize = "X: Deserialize<'de>, X::Sampler: Deserialize<'de>"
    ))
)]
pub struct WeightedIndex<X: SampleUniform + PartialOrd> {
    /// The weights last provided to `new` / `update_weights`, exactly as given.
    weights: Vec<X>,
    representation: Representation<X>,
}

// Manual trait implementations: the derived bounds would only constrain `X`,
// while the embedded `X::Sampler` needs to be constrained explicitly.
impl<X: SampleUniform + PartialOrd> Clone for WeightedIndex<X>
where
    X: Clone,
    X::Sampler: Clone,
{
    fn clone(&self) -> Self {
        WeightedIndex {
            weights: self.weights.clone(),
            representation: self.representation.clone(),
        }
    }
}

impl<X: SampleUniform + PartialOrd> Debug for WeightedIndex<X>
where
    X: Debug,
    X::Sampler: Debug,
{
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("WeightedIndex")
            .field("weights", &self.weights)
            .field("representation", &self.representation)
            .finish()
    }
}

impl<X: SampleUniform + PartialOrd> PartialEq for WeightedIndex<X>
where
    X: PartialEq,
    X::Sampler: PartialEq,
{
    fn eq(&self, other: &Self) -> bool {
        self.weights == other.weights && self.representation == other.representation
    }
}

#[cfg_attr(
    feature = "serde",
    derive(Serialize, Deserialize),
    serde(bound(
        serialize = "X: Serialize, X::Sampler: Serialize",
        deserialize = "X: Deserialize<'de>, X::Sampler: Deserialize<'de>"
    ))
)]
enum Representation<X: SampleUniform + PartialOrd> {
    /// Legacy representation for weights without a floating-point view
    /// (integer types and custom `Weight` implementations): cumulative
    /// weights plus a uniform sampler over `[0, total_weight)`. Keeping this
    /// layout bit-for-bit makes the sampling sequence identical to the
    /// historical implementation for every exact (e.g. integer) weight type.
    Exact {
        /// `cumulative_weights[i] = sum(weights[0..=i])`; has `N - 1` entries.
        cumulative_weights: Vec<X>,
        total_weight: X,
        weight_distribution: X::Sampler,
    },
    /// Numerically robust representation for floating-point weights: a binary
    /// segment tree of `f64` subtree sums. Internal nodes are rebuilt from
    /// their children, so the structure never accumulates floating-point
    /// error across updates.
    Float {
        tree: FloatTree,
        /// Number of leaves with a strictly positive weight.
        nonzero: usize,
        /// Draws the target weight in type `X` arithmetic, so the random
        /// number consumed per sample is the same as with the legacy layout.
        weight_distribution: X::Sampler,
    },
}

impl<X: SampleUniform + PartialOrd> Clone for Representation<X>
where
    X: Clone,
    X::Sampler: Clone,
{
    fn clone(&self) -> Self {
        match self {
            Representation::Exact {
                cumulative_weights,
                total_weight,
                weight_distribution,
            } => Representation::Exact {
                cumulative_weights: cumulative_weights.clone(),
                total_weight: total_weight.clone(),
                weight_distribution: weight_distribution.clone(),
            },
            Representation::Float {
                tree,
                nonzero,
                weight_distribution,
            } => Representation::Float {
                tree: tree.clone(),
                nonzero: *nonzero,
                weight_distribution: weight_distribution.clone(),
            },
        }
    }
}

impl<X: SampleUniform + PartialOrd> Debug for Representation<X>
where
    X: Debug,
    X::Sampler: Debug,
{
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Representation::Exact {
                cumulative_weights,
                total_weight,
                weight_distribution,
            } => f
                .debug_struct("Exact")
                .field("cumulative_weights", cumulative_weights)
                .field("total_weight", total_weight)
                .field("weight_distribution", weight_distribution)
                .finish(),
            Representation::Float {
                tree,
                nonzero,
                weight_distribution,
            } => f
                .debug_struct("Float")
                .field("tree", tree)
                .field("nonzero", nonzero)
                .field("weight_distribution", weight_distribution)
                .finish(),
        }
    }
}

impl<X: SampleUniform + PartialOrd> PartialEq for Representation<X>
where
    X: PartialEq,
    X::Sampler: PartialEq,
{
    fn eq(&self, other: &Self) -> bool {
        match (self, other) {
            (
                Representation::Exact {
                    cumulative_weights: cw1,
                    total_weight: tw1,
                    weight_distribution: wd1,
                },
                Representation::Exact {
                    cumulative_weights: cw2,
                    total_weight: tw2,
                    weight_distribution: wd2,
                },
            ) => cw1 == cw2 && tw1 == tw2 && wd1 == wd2,
            (
                Representation::Float {
                    tree: t1,
                    nonzero: n1,
                    weight_distribution: wd1,
                },
                Representation::Float {
                    tree: t2,
                    nonzero: n2,
                    weight_distribution: wd2,
                },
            ) => t1 == t2 && n1 == n2 && wd1 == wd2,
            _ => false,
        }
    }
}

/// A binary segment tree of subtree weight sums in Eytzinger layout.
///
/// `n` is the smallest power of two not smaller than the leaf count; the
/// vector holds `2 * n - 1` nodes with the root at index 0, the children of
/// node `k` at `2k + 1` / `2k + 2`, and leaf `i` at index `n - 1 + i`.
/// Padding leaves past the real leaf count stay zero and can never be drawn.
///
/// Compared with a 1-based heap layout, Eytzinger descent touches a compact
/// window of sibling nodes near the leaves (the last few levels fit in a few
/// cache lines), which keeps sampling close to a flat binary search in cost
/// while retaining `O(log N)` updates.
#[derive(Debug, Clone, PartialEq)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize))]
struct FloatTree {
    /// Number of real leaves; indices `leaf_count..n` are zero padding.
    leaf_count: usize,
    /// Smallest power of two `>= leaf_count`.
    n: usize,
    nodes: Vec<f64>,
}

impl FloatTree {
    fn from_leaves(leaves: &[f64]) -> Self {
        let leaf_count = leaves.len();
        let n = leaf_count.next_power_of_two().max(1);
        let mut nodes = vec![0.0f64; 2 * n - 1];
        nodes[n - 1..n - 1 + leaf_count].copy_from_slice(leaves);
        for i in (0..n - 1).rev() {
            nodes[i] = nodes[2 * i + 1] + nodes[2 * i + 2];
        }
        FloatTree { leaf_count, n, nodes }
    }

    #[inline]
    fn total(&self) -> f64 {
        self.nodes[0]
    }

    /// Number of edges from the root to a leaf (`log2(n)`).
    #[inline]
    fn depth(&self) -> usize {
        // `n` is a power of two.
        usize::BITS as usize - 1 - self.n.leading_zeros() as usize
    }

    /// Rebuild every internal node from the current leaf values in one
    /// sequential bottom-up pass. Leaves are written separately (see
    /// [`WeightedIndex::update_weights`]) so this never allocates.
    fn recompute_internals(&mut self) {
        for i in (0..self.n - 1).rev() {
            self.nodes[i] = self.nodes[2 * i + 1] + self.nodes[2 * i + 2];
        }
    }

    /// Overwrite the leaf for index `i` (used while streaming an update batch
    /// straight into the existing buffer, without an intermediate `Vec`).
    #[inline]
    fn set_leaf(&mut self, i: usize, value: f64) {
        self.nodes[self.n - 1 + i] = value;
    }

    /// Draw one index proportional to the leaf weights.
    ///
    /// `target` is a uniformly drawn point in `[0, total)` (produced by the
    /// caller in type `X` arithmetic). The tree is descended once; a child
    /// with zero mass can never be entered. The per-level comparison is
    /// branchless, keeping the whole descent a fixed dependency chain so the
    /// out-of-order engine can run the loads ahead.
    #[inline]
    fn pick(&self, mut target: f64) -> usize {
        let total = self.nodes[0];
        // A single root-level guard instead of a check per level. The total
        // is always positive and finite here, so decrementing its bit pattern
        // yields the largest `f64` strictly below it (avoids `f64::next_down`,
        // which is newer than this crate's MSRV).
        if target >= total {
            target = f64::from_bits(total.to_bits() - 1);
        }

        let mut node = 0usize;
        while node < self.n - 1 {
            let left = 2 * node + 1;
            let left_sum = self.nodes[left];
            let go_right = (target >= left_sum) as usize;
            target -= left_sum * go_right as f64;
            node = left + go_right;
        }
        let idx = node - (self.n - 1);
        // Rounding can only push a draw onto a zero padding leaf; fold those
        // back onto the last real leaf. Never taken for a power-of-two size.
        if idx >= self.leaf_count {
            self.leaf_count - 1
        } else {
            idx
        }
    }
}

impl<X: SampleUniform + PartialOrd> WeightedIndex<X> {
    /// Creates a new a `WeightedIndex` [`Distribution`] using the values
    /// in `weights`. The weights can use any type `X` for which an
    /// implementation of [`Uniform<X>`] exists.
    ///
    /// Error cases:
    /// -   [`Error::InvalidInput`] when the iterator `weights` is empty.
    /// -   [`Error::InvalidWeight`] when a weight is not-a-number or negative.
    /// -   [`Error::InsufficientNonZero`] when the sum of all weights is zero.
    /// -   [`Error::Overflow`] when the sum of all weights overflows.
    ///
    /// [`Uniform<X>`]: crate::distr::uniform::Uniform
    pub fn new<I>(weights: I) -> Result<WeightedIndex<X>, Error>
    where
        I: IntoIterator,
        I::Item: SampleBorrow<X>,
        X: Weight,
    {
        let zero = X::ZERO;
        let mut iter = weights.into_iter();

        // Validate the first weight separately so an empty iterator maps to
        // `InvalidInput`, as in the historical implementation.
        let first = iter.next().ok_or(Error::InvalidInput)?;
        if !(first.borrow() >= &zero) {
            return Err(Error::InvalidWeight);
        }

        let mut stored = Vec::<X>::with_capacity(iter.size_hint().0.saturating_add(1));
        stored.push(first.borrow().clone());
        for w in iter {
            // Note that `!(w >= x)` is not equivalent to `w < x` for partially
            // ordered types due to NaNs which are equal to nothing.
            if !(w.borrow() >= &zero) {
                return Err(Error::InvalidWeight);
            }
            stored.push(w.borrow().clone());
        }

        if stored[0].__weight_as_f64().is_some() {
            Self::new_float(stored, zero)
        } else {
            Self::new_exact(stored, zero)
        }
    }

    /// Construction for integer and other exact-summation weight types.
    ///
    /// This reproduces the historical cumulative-weight layout exactly,
    /// including the order of summation, so sampling sequences are unchanged.
    fn new_exact(weights: Vec<X>, zero: X) -> Result<WeightedIndex<X>, Error>
    where
        X: Weight,
    {
        let mut total_weight: X = zero.clone();
        let mut cumulative_weights = Vec::<X>::with_capacity(weights.len().saturating_sub(1));
        for (i, weight) in weights.iter().enumerate() {
            if i > 0 {
                cumulative_weights.push(total_weight.clone());
            }
            if let Err(()) = total_weight.checked_add_assign(weight) {
                return Err(Error::Overflow);
            }
        }

        if total_weight == zero {
            return Err(Error::InsufficientNonZero);
        }
        let weight_distribution =
            X::Sampler::new(zero, total_weight.clone()).map_err(|_| Error::Overflow)?;

        Ok(WeightedIndex {
            weights,
            representation: Representation::Exact {
                cumulative_weights,
                total_weight,
                weight_distribution,
            },
        })
    }

    /// Construction for floating-point weight types (`f32`, `f64`).
    ///
    /// All weights are widened to `f64` and kept in a segment tree, which is
    /// what makes later updates numerically robust.
    fn new_float(weights: Vec<X>, zero: X) -> Result<WeightedIndex<X>, Error>
    where
        X: Weight,
    {
        let mut leaves = vec![0.0f64; weights.len()];
        let mut nonzero = 0usize;
        for (i, weight) in weights.iter().enumerate() {
            // `WeightedIndex::new` already rejected NaN and negative values.
            let value = weight.__weight_as_f64().unwrap();
            leaves[i] = value;
            if value > 0.0 {
                nonzero += 1;
            }
        }

        let tree = FloatTree::from_leaves(&leaves);
        let total = tree.total();
        if !total.is_finite() {
            return Err(Error::Overflow);
        }
        if nonzero == 0 {
            return Err(Error::InsufficientNonZero);
        }

        let total_weight = X::__weight_from_f64(total).unwrap();
        // A finite `f64` total may still be too large for the weight type
        // (e.g. two `f32::MAX` values); mirror the historical overflow error.
        if !total_weight.__weight_as_f64().unwrap().is_finite() {
            return Err(Error::Overflow);
        }
        let weight_distribution =
            X::Sampler::new(zero, total_weight).map_err(|_| Error::Overflow)?;

        Ok(WeightedIndex {
            weights,
            representation: Representation::Float {
                tree,
                nonzero,
                weight_distribution,
            },
        })
    }

    /// Update a subset of weights, without changing the number of weights.
    ///
    /// `new_weights` must be sorted by the index.
    ///
    /// Using this method instead of `new` might be more efficient if only a small number of
    /// weights is modified. No allocations are performed, unless the weight type `X` uses
    /// allocation internally.
    ///
    /// In case of error, `self` is not modified. Error cases:
    /// -   [`Error::InvalidInput`] when `new_weights` are not ordered by
    ///     index or an index is too large.
    /// -   [`Error::InvalidWeight`] when a weight is not-a-number or negative.
    /// -   [`Error::InsufficientNonZero`] when the sum of all weights is zero.
    /// -   [`Error::Overflow`] when the sum of all weights overflows.
    ///
    /// For floating-point weights each updated weight costs `O(log N)`;
    /// integer weights keep the historical `O(N)` update. If you need to
    /// frequently update integer weights, consider
    /// [`rand_distr::weighted_tree`](https://docs.rs/rand_distr/*/rand_distr/weighted_tree/index.html)
    /// as an alternative where an update is `O(log N)`.
    pub fn update_weights(&mut self, new_weights: &[(usize, &X)]) -> Result<(), Error>
    where
        X: for<'a> core::ops::AddAssign<&'a X>
            + for<'a> core::ops::SubAssign<&'a X>
            + Clone
            + Default
            + Weight,
    {
        if new_weights.is_empty() {
            return Ok(());
        }

        match &self.representation {
            Representation::Float { .. } => self.update_weights_float(new_weights),
            Representation::Exact { .. } => self.update_weights_exact(new_weights),
        }
    }

    /// Historical update implementation for the exact representation.
    /// Behavior is unchanged, including all error detection and the fact
    /// that `self` is not touched before every precondition has been checked.
    // The rebuild walks indices deliberately (it reads a slot, swaps with the
    // running accumulator and needs the previous index), so the range-loop
    // lint does not apply even though the cumulative slice is indexed by `i`.
    #[allow(clippy::needless_range_loop)]
    fn update_weights_exact(&mut self, new_weights: &[(usize, &X)]) -> Result<(), Error>
    where
        X: for<'a> core::ops::AddAssign<&'a X>
            + for<'a> core::ops::SubAssign<&'a X>
            + Clone
            + Default
            + Weight,
    {
        let zero = <X as Default>::default();

        let cumulative_len = match &self.representation {
            Representation::Exact {
                cumulative_weights,
                ..
            } => cumulative_weights.len(),
            Representation::Float { .. } => unreachable!(),
        };

        let mut total_weight = self.total_weight();

        // Check for errors first, so we don't modify `self` in case something
        // goes wrong.
        let mut prev_i = None;
        for &(i, w) in new_weights {
            if let Some(old_i) = prev_i {
                if old_i >= i {
                    return Err(Error::InvalidInput);
                }
            }
            if !(*w >= zero) {
                return Err(Error::InvalidWeight);
            }
            if i > cumulative_len {
                return Err(Error::InvalidInput);
            }

            // For the last slot (`i == cumulative_len`) this reads the stored
            // total weight rather than the running total being adjusted below.
            let mut old_w = self.cumulative_weight_at(i);
            if i > 0 {
                if let Representation::Exact {
                    cumulative_weights,
                    ..
                } = &self.representation
                {
                    old_w -= &cumulative_weights[i - 1];
                }
            }

            total_weight -= &old_w;
            if let Err(()) = total_weight.checked_add_assign(w) {
                return Err(Error::Overflow);
            }
            prev_i = Some(i);
        }
        if total_weight <= zero {
            return Err(Error::InsufficientNonZero);
        }
        let weight_distribution =
            X::Sampler::new(zero.clone(), total_weight.clone()).map_err(|_| Error::Overflow)?;

        // Rebuild the cumulative-weight tail in place. All preconditions were
        // checked above and the sampler built, so this cannot fail and `self`
        // is only now mutated (keeping the "no allocation on update" contract).
        let first_new_index = new_weights[0].0;
        let mut iter = new_weights.iter();
        let mut next_new_weight = iter.next();
        let mut prev_weight = zero.clone();
        let mut cumulative_weight = if first_new_index > 0 {
            if let Representation::Exact {
                cumulative_weights,
                ..
            } = &self.representation
            {
                cumulative_weights[first_new_index - 1].clone()
            } else {
                unreachable!()
            }
        } else {
            zero.clone()
        };

        if let Representation::Exact {
            cumulative_weights,
            ..
        } = &mut self.representation
        {
            for i in first_new_index..cumulative_len {
                match next_new_weight {
                    Some(&(j, w)) if i == j => {
                        cumulative_weight += w;
                        next_new_weight = iter.next();
                    }
                    _ => {
                        // Individual weight at slot `i`. After the previous
                        // swap, `prev_weight` holds the old cumulative value of
                        // slot i-1, so this recovers the old per-slot weight.
                        let mut tmp = cumulative_weights[i].clone();
                        tmp -= &prev_weight;
                        cumulative_weight += &tmp;
                    }
                }
                prev_weight = cumulative_weight.clone();
                core::mem::swap(&mut prev_weight, &mut cumulative_weights[i]);
            }
        }

        // Commit the user-provided weights and metadata.
        for &(i, w) in new_weights {
            self.weights[i] = w.clone();
        }
        if let Representation::Exact {
            total_weight: stored_total,
            weight_distribution: stored_distr,
            ..
        } = &mut self.representation
        {
            *stored_total = total_weight;
            *stored_distr = weight_distribution;
        }

        Ok(())
    }

    /// Read a cumulative-weight slot for the exact representation.
    fn cumulative_weight_at(&self, index: usize) -> X
    where
        X: Clone,
    {
        match &self.representation {
            Representation::Exact {
                cumulative_weights,
                total_weight,
                ..
            } => {
                if index < cumulative_weights.len() {
                    cumulative_weights[index].clone()
                } else {
                    total_weight.clone()
                }
            }
            Representation::Float { .. } => unreachable!(),
        }
    }

    /// Update implementation for the floating-point representation.
    ///
    /// Per-item preconditions are validated without touching `self`. The tree
    /// is then updated speculatively and the new total is read straight from
    /// the rebuilt root rather than derived by delta arithmetic, so a
    /// transient extreme weight cannot poison the table through catastrophic
    /// cancellation. The stored weights are only committed once the resulting
    /// table validates; on error the tree is rebuilt from the still-untouched
    /// stored weights, leaving `self` exactly as it was.
    ///
    /// Small batches walk the `O(log N)` root path of each updated leaf;
    /// large batches rebuild the whole tree in one cache-local pass, which is
    /// faster once the path walks would touch most of the nodes anyway.
    fn update_weights_float(&mut self, new_weights: &[(usize, &X)]) -> Result<(), Error>
    where
        X: Clone + Default + Weight,
    {
        let zero = <X as Default>::default();
        let weight_count = self.weights.len();

        let (snapshot_nonzero, tree_n, depth) = match &self.representation {
            Representation::Float { tree, nonzero, .. } => (*nonzero, tree.n, tree.depth()),
            Representation::Exact { .. } => unreachable!(),
        };

        // Validate every entry and count the resulting nonzero leaves in one
        // pass. `self.weights` still holds the previous table, so the old
        // value of each touched slot is read directly from it.
        let mut prev_i = None;
        let mut new_nonzero = snapshot_nonzero;
        for &(i, w) in new_weights {
            if let Some(old_i) = prev_i {
                if old_i >= i {
                    return Err(Error::InvalidInput);
                }
            }
            if !(*w >= zero) {
                return Err(Error::InvalidWeight);
            }
            if i >= weight_count {
                return Err(Error::InvalidInput);
            }
            let old_value = self.weights[i].__weight_as_f64().unwrap();
            let new_value = w.__weight_as_f64().unwrap();
            if old_value > 0.0 {
                new_nonzero -= 1;
            }
            if new_value > 0.0 {
                new_nonzero += 1;
            }
            prev_i = Some(i);
        }

        // Choose the update strategy without allocating. A full bottom-up
        // rebuild wins once the root-path walks would recompute a large
        // fraction of the internal nodes; the factor 2 switches earlier than
        // the naive `k * depth >= n` crossover, matching measured costs.
        let use_full_rebuild = new_weights
            .len()
            .saturating_mul(depth)
            .saturating_mul(2)
            >= tree_n;

        // Speculatively update the tree straight into its existing buffer.
        // `self.weights` is deliberately left untouched until validation
        // succeeds so an error can restore the tree from it allocation-free.
        if use_full_rebuild {
            if let Representation::Float { tree, .. } = &mut self.representation {
                for &(i, w) in new_weights {
                    tree.set_leaf(i, w.__weight_as_f64().unwrap());
                }
                tree.recompute_internals();
            }
        } else if let Representation::Float { tree, .. } = &mut self.representation {
            for &(i, w) in new_weights {
                let value = w.__weight_as_f64().unwrap();
                let mut node = tree.n - 1 + i;
                tree.nodes[node] = value;
                while node > 0 {
                    node = (node - 1) >> 1;
                    tree.nodes[node] = tree.nodes[2 * node + 1] + tree.nodes[2 * node + 2];
                }
            }
        }

        let new_total = match &self.representation {
            Representation::Float { tree, .. } => tree.total(),
            Representation::Exact { .. } => unreachable!(),
        };

        // On failure restore leaves from the still-untouched stored weights
        // and recompute, without allocating; `self` ends up exactly as before.
        let rollback = |slf: &mut Self| {
            if let Representation::Float { tree, nonzero, .. } = &mut slf.representation {
                for (i, w) in slf.weights.iter().enumerate() {
                    tree.set_leaf(i, w.__weight_as_f64().unwrap());
                }
                tree.recompute_internals();
                *nonzero = snapshot_nonzero;
            }
        };

        if !new_total.is_finite() {
            rollback(self);
            return Err(Error::Overflow);
        }
        if new_nonzero == 0 {
            rollback(self);
            return Err(Error::InsufficientNonZero);
        }
        let new_total_x = X::__weight_from_f64(new_total).unwrap();
        if !new_total_x.__weight_as_f64().unwrap().is_finite() {
            rollback(self);
            return Err(Error::Overflow);
        }
        let weight_distribution = match X::Sampler::new(zero, new_total_x) {
            Ok(distr) => distr,
            Err(_) => {
                rollback(self);
                return Err(Error::Overflow);
            }
        };

        // All checks passed: commit the user-provided weights and metadata.
        for &(i, w) in new_weights {
            self.weights[i] = w.clone();
        }
        if let Representation::Float {
            nonzero,
            weight_distribution: stored_distr,
            ..
        } = &mut self.representation
        {
            *nonzero = new_nonzero;
            *stored_distr = weight_distribution;
        }
        Ok(())
    }
}

/// A lazy-loading iterator over the weights of a `WeightedIndex` distribution.
/// This is returned by [`WeightedIndex::weights`].
pub struct WeightedIndexIter<'a, X: SampleUniform + PartialOrd> {
    weighted_index: &'a WeightedIndex<X>,
    index: usize,
}

impl<X> Debug for WeightedIndexIter<'_, X>
where
    X: SampleUniform + PartialOrd + Debug,
    X::Sampler: Debug,
{
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("WeightedIndexIter")
            .field("weighted_index", &self.weighted_index)
            .field("index", &self.index)
            .finish()
    }
}

impl<X> Clone for WeightedIndexIter<'_, X>
where
    X: SampleUniform + PartialOrd,
{
    fn clone(&self) -> Self {
        WeightedIndexIter {
            weighted_index: self.weighted_index,
            index: self.index,
        }
    }
}

impl<X> Iterator for WeightedIndexIter<'_, X>
where
    X: SampleUniform + PartialOrd + Clone,
{
    type Item = X;

    fn next(&mut self) -> Option<Self::Item> {
        match self.weighted_index.weight(self.index) {
            None => None,
            Some(weight) => {
                self.index += 1;
                Some(weight)
            }
        }
    }

    fn size_hint(&self) -> (usize, Option<usize>) {
        let remaining = self.weighted_index.weights.len() - self.index;
        (remaining, Some(remaining))
    }
}

impl<X> ExactSizeIterator for WeightedIndexIter<'_, X> where
    X: SampleUniform + PartialOrd + Clone
{
}

impl<X: SampleUniform + PartialOrd + Clone> WeightedIndex<X> {
    /// Returns the weight at the given index, if it exists.
    ///
    /// If the index is out of bounds, this will return `None`.
    ///
    /// # Example
    ///
    /// ```
    /// use rand::distr::weighted::WeightedIndex;
    ///
    /// let weights = [0, 1, 2];
    /// let dist = WeightedIndex::new(&weights).unwrap();
    /// assert_eq!(dist.weight(0), Some(0));
    /// assert_eq!(dist.weight(1), Some(1));
    /// assert_eq!(dist.weight(2), Some(2));
    /// assert_eq!(dist.weight(3), None);
    /// ```
    pub fn weight(&self, index: usize) -> Option<X> {
        self.weights.get(index).cloned()
    }

    /// Returns a lazy-loading iterator containing the current weights of this distribution.
    ///
    /// This reports the exact weights passed to [`WeightedIndex::new`] and
    /// [`WeightedIndex::update_weights`], even for floating-point weights.
    ///
    /// # Example
    ///
    /// ```
    /// use rand::distr::weighted::WeightedIndex;
    ///
    /// let weights = [1, 2, 3];
    /// let mut dist = WeightedIndex::new(&weights).unwrap();
    /// assert_eq!(dist.weights().collect::<Vec<_>>(), vec![1, 2, 3]);
    /// dist.update_weights(&[(0, &2)]).unwrap();
    /// assert_eq!(dist.weights().collect::<Vec<_>>(), vec![2, 2, 3]);
    /// ```
    pub fn weights(&self) -> WeightedIndexIter<'_, X> {
        WeightedIndexIter {
            weighted_index: self,
            index: 0,
        }
    }

    /// Returns the sum of all weights in this distribution.
    ///
    /// For floating-point weights the sum is computed in `f64` precision and
    /// then converted back to `X`; it does not drift with the update history.
    pub fn total_weight(&self) -> X
    where
        X: Weight,
    {
        match &self.representation {
            Representation::Exact { total_weight, .. } => total_weight.clone(),
            Representation::Float { tree, .. } => {
                X::__weight_from_f64(tree.total()).unwrap()
            }
        }
    }
}

impl<X> Distribution<usize> for WeightedIndex<X>
where
    X: SampleUniform + PartialOrd + Weight,
{
    fn sample<R: Rng + ?Sized>(&self, rng: &mut R) -> usize {
        match &self.representation {
            Representation::Exact {
                cumulative_weights,
                weight_distribution,
                ..
            } => {
                let chosen_weight = weight_distribution.sample(rng);
                // Find the first item which has a weight *higher* than the chosen weight.
                cumulative_weights.partition_point(|w| w <= &chosen_weight)
            }
            Representation::Float {
                tree,
                weight_distribution,
                ..
            } => {
                // The draw happens in type `X` arithmetic and consumes the
                // same random input as the historical uniform sampler; the
                // f64 tree only decides which interval the drawn point falls in.
                let chosen_weight = weight_distribution.sample(rng);
                let target = chosen_weight.__weight_as_f64().unwrap();
                tree.pick(target)
            }
        }
    }
}

#[cfg(test)]
mod test {
    use super::*;
    use crate::RngExt;

    #[cfg(feature = "serde")]
    #[test]
    fn test_weightedindex_serde() {
        let weighted_index = WeightedIndex::new([1, 2, 3, 4, 5, 6, 7, 8, 9, 10]).unwrap();

        let ser_weighted_index = postcard::to_allocvec(&weighted_index).unwrap();
        let de_weighted_index: WeightedIndex<i32> =
            postcard::from_bytes(&ser_weighted_index).unwrap();

        assert_eq!(de_weighted_index, weighted_index);
        assert_eq!(
            de_weighted_index.weights().collect::<Vec<_>>(),
            weighted_index.weights().collect::<Vec<_>>()
        );
        assert_eq!(
            de_weighted_index.total_weight(),
            weighted_index.total_weight()
        );
    }

    #[cfg(feature = "serde")]
    #[test]
    fn test_weightedindex_serde_float() {
        // The floating-point (segment tree) representation must round-trip too.
        let weighted_index = WeightedIndex::new([
            0.7f32, 0.1, 1e-7, 3.5, 0.0, 9.25, 2.0, 0.0, 1.1, 4.4, 0.3, 7.7,
        ])
        .unwrap();

        let bytes = postcard::to_allocvec(&weighted_index).unwrap();
        let restored: WeightedIndex<f32> = postcard::from_bytes(&bytes).unwrap();

        assert_eq!(restored, weighted_index);
        assert_eq!(
            restored.weights().collect::<Vec<_>>(),
            weighted_index.weights().collect::<Vec<_>>()
        );
        assert_eq!(restored.total_weight(), weighted_index.total_weight());

        // It still samples after deserialization and never hits zero slots.
        let mut rng = crate::test::rng(310);
        for _ in 0..10_000 {
            let i = restored.sample(&mut rng);
            assert_ne!(weighted_index.weight(i), Some(0.0));
        }
    }

    #[test]
    fn test_accepting_nan() {
        assert_eq!(
            WeightedIndex::new([f32::NAN, 0.5]).unwrap_err(),
            Error::InvalidWeight,
        );
        assert_eq!(
            WeightedIndex::new([f32::NAN]).unwrap_err(),
            Error::InvalidWeight,
        );
        assert_eq!(
            WeightedIndex::new([0.5, f32::NAN]).unwrap_err(),
            Error::InvalidWeight,
        );

        assert_eq!(
            WeightedIndex::new([0.5, 7.0])
                .unwrap()
                .update_weights(&[(0, &f32::NAN)])
                .unwrap_err(),
            Error::InvalidWeight,
        )
    }

    #[test]
    #[cfg_attr(miri, ignore)] // Miri is too slow
    fn test_weightedindex() {
        let mut r = crate::test::rng(700);
        const N_REPS: u32 = 5000;
        let weights = [1u32, 2, 3, 0, 5, 6, 7, 1, 2, 3, 4, 5, 6, 7];
        let total_weight = weights.iter().sum::<u32>() as f32;

        let verify = |result: [i32; 14]| {
            for (i, count) in result.iter().enumerate() {
                let exp = (weights[i] * N_REPS) as f32 / total_weight;
                let mut err = (*count as f32 - exp).abs();
                if err != 0.0 {
                    err /= exp;
                }
                assert!(err <= 0.25);
            }
        };

        // WeightedIndex from vec
        let mut chosen = [0i32; 14];
        let distr = WeightedIndex::new(weights.to_vec()).unwrap();
        for _ in 0..N_REPS {
            chosen[distr.sample(&mut r)] += 1;
        }
        verify(chosen);

        // WeightedIndex from slice
        chosen = [0i32; 14];
        let distr = WeightedIndex::new(&weights[..]).unwrap();
        for _ in 0..N_REPS {
            chosen[distr.sample(&mut r)] += 1;
        }
        verify(chosen);

        // WeightedIndex from iterator
        chosen = [0i32; 14];
        let distr = WeightedIndex::new(weights.iter()).unwrap();
        for _ in 0..N_REPS {
            chosen[distr.sample(&mut r)] += 1;
        }
        verify(chosen);

        for _ in 0..5 {
            assert_eq!(WeightedIndex::new([0, 1]).unwrap().sample(&mut r), 1);
            assert_eq!(WeightedIndex::new([1, 0]).unwrap().sample(&mut r), 0);
            assert_eq!(
                WeightedIndex::new([0, 0, 0, 0, 10, 0])
                    .unwrap()
                    .sample(&mut r),
                4
            );
        }
    }

    #[test]
    fn weighted_index_new_errors() {
        assert_eq!(
            WeightedIndex::new(&[10][0..0]).unwrap_err(),
            Error::InvalidInput
        );
        assert_eq!(
            WeightedIndex::new([0]).unwrap_err(),
            Error::InsufficientNonZero
        );
        assert_eq!(
            WeightedIndex::new([10, 20, -1, 30]).unwrap_err(),
            Error::InvalidWeight
        );
        assert_eq!(
            WeightedIndex::new([-10, 20, 1, 30]).unwrap_err(),
            Error::InvalidWeight
        );
        assert_eq!(WeightedIndex::new([-10]).unwrap_err(), Error::InvalidWeight);
        assert_eq!(
            WeightedIndex::new([f64::INFINITY]).unwrap_err(),
            Error::Overflow
        );
    }

    #[test]
    fn test_update_weights() {
        let data = [
            (
                &[10u32, 2, 3, 4][..],
                &[(1, &100), (2, &4)][..], // positive change
                &[10, 100, 4, 4][..],
            ),
            (
                &[1u32, 2, 3, 0, 5, 6, 7, 1, 2, 3, 4, 5, 6, 7][..],
                &[(2, &1), (5, &1), (13, &100)][..], // negative change and last element
                &[1u32, 2, 1, 0, 5, 1, 7, 1, 2, 3, 4, 5, 6, 100][..],
            ),
        ];

        for (weights, update, expected_weights) in data.iter() {
            let total_weight = weights.iter().sum::<u32>();
            let mut distr = WeightedIndex::new(weights.to_vec()).unwrap();
            assert_eq!(distr.total_weight(), total_weight);

            distr.update_weights(update).unwrap();
            let expected_total_weight = expected_weights.iter().sum::<u32>();
            let expected_distr = WeightedIndex::new(expected_weights.to_vec()).unwrap();
            assert_eq!(distr.total_weight(), expected_total_weight);
            assert_eq!(distr.total_weight(), expected_distr.total_weight());
            assert_eq!(
                distr.weights().collect::<Vec<_>>(),
                expected_distr.weights().collect::<Vec<_>>()
            );
        }
    }

    #[test]
    fn weighted_index_update_errors() {
        let mut distr = WeightedIndex::new([1.0, 10.0]).unwrap();
        assert_eq!(
            distr.update_weights(&[(0, &f32::INFINITY)]).unwrap_err(),
            Error::Overflow
        );
    }

    #[test]
    fn test_update_weights_errors() {
        let data = [
            (
                &[1i32, 0, 0][..],
                &[(0, &0)][..],
                Error::InsufficientNonZero,
            ),
            (
                &[10, 10, 10, 10][..],
                &[(1, &-11)][..],
                Error::InvalidWeight, // A weight is negative
            ),
            (
                &[1, 2, 3, 4, 5][..],
                &[(1, &5), (0, &5)][..], // Wrong order
                Error::InvalidInput,
            ),
            (
                &[1][..],
                &[(1, &1)][..], // Index too large
                Error::InvalidInput,
            ),
        ];

        for (weights, update, err) in data.iter() {
            let total_weight = weights.iter().sum::<i32>();
            let mut distr = WeightedIndex::new(weights.to_vec()).unwrap();
            assert_eq!(distr.total_weight(), total_weight);
            match distr.update_weights(update) {
                Ok(_) => panic!("Expected update_weights to fail, but it succeeded"),
                Err(e) => assert_eq!(e, *err),
            }
        }
    }

    #[test]
    fn test_weight_at() {
        let data = [
            &[1][..],
            &[10, 2, 3, 4][..],
            &[1, 2, 3, 0, 5, 6, 7, 1, 2, 3, 4, 5, 6, 7][..],
            &[u32::MAX][..],
        ];

        for weights in data.iter() {
            let distr = WeightedIndex::new(weights.to_vec()).unwrap();
            for (i, weight) in weights.iter().enumerate() {
                assert_eq!(distr.weight(i), Some(*weight));
            }
            assert_eq!(distr.weight(weights.len()), None);
            assert_eq!(distr.weight(usize::MAX), None);
        }
    }

    #[test]
    fn test_weights() {
        let data = [
            &[1][..],
            &[10, 2, 3, 4][..],
            &[1, 2, 3, 0, 5, 6, 7, 1, 2, 3, 4, 5, 6, 7][..],
            &[u32::MAX][..],
        ];

        for weights in data.iter() {
            let distr = WeightedIndex::new(weights.to_vec()).unwrap();
            assert_eq!(distr.weights().collect::<Vec<_>>(), weights.to_vec());

            let mut iter = distr.weights();
            for (index, expected) in weights.iter().enumerate() {
                let remaining = weights.len() - index;
                assert_eq!(iter.size_hint(), (remaining, Some(remaining)));
                assert_eq!(iter.len(), remaining);
                assert_eq!(iter.clone().collect::<Vec<_>>(), weights[index..]);
                assert_eq!(iter.next(), Some(*expected));
            }
            for _ in 0..2 {
                assert_eq!(iter.size_hint(), (0, Some(0)));
                assert_eq!(iter.len(), 0);
                assert_eq!(iter.next(), None);
            }
        }
    }

    #[test]
    fn value_stability() {
        fn test_samples<X: Weight + SampleUniform + PartialOrd, I>(
            weights: I,
            buf: &mut [usize],
            expected: &[usize],
        ) where
            I: IntoIterator,
            I::Item: SampleBorrow<X>,
        {
            assert_eq!(buf.len(), expected.len());
            let distr = WeightedIndex::new(weights).unwrap();
            let mut rng = crate::test::rng(701);
            for r in buf.iter_mut() {
                *r = rng.sample(&distr);
            }
            assert_eq!(buf, expected);
        }

        let mut buf = [0; 10];
        // Integer weights keep their historical sampling sequence exactly.
        test_samples(
            [1i32, 1, 1, 1, 1, 1, 1, 1, 1],
            &mut buf,
            &[0, 6, 2, 6, 3, 4, 7, 8, 2, 5],
        );
        // Floating-point weights use the numerically robust segment-tree
        // representation, so their sampled sequences are regenerated here;
        // the integer sequence above is the compatibility anchor.
        test_samples(
            [0.7f32, 0.1, 0.1, 0.1],
            &mut buf,
            &[0, 0, 0, 1, 0, 0, 2, 3, 0, 0],
        );
        test_samples(
            [1.0f64, 0.999, 0.998, 0.997],
            &mut buf,
            &[2, 2, 1, 3, 2, 1, 3, 3, 2, 1],
        );
    }

    #[test]
    fn weighted_index_distributions_can_be_compared() {
        assert_eq!(WeightedIndex::new([1, 2]), WeightedIndex::new([1, 2]));
    }

    #[test]
    fn overflow() {
        assert_eq!(WeightedIndex::new([2, usize::MAX]), Err(Error::Overflow));
    }

    #[test]
    fn update_weights_overflow() {
        let mut distr = WeightedIndex::new([200u8, 50]).unwrap();
        assert_eq!(distr.update_weights(&[(1, &100)]), Err(Error::Overflow));
        assert_eq!(distr, WeightedIndex::new([200u8, 50]).unwrap());

        // An intermediate sum that overflows is an error too.
        assert_eq!(
            distr.update_weights(&[(0, &255), (1, &0)]),
            Err(Error::Overflow)
        );
        assert_eq!(distr, WeightedIndex::new([200u8, 50]).unwrap());
    }

    #[test]
    fn overflow_float() {
        assert_eq!(
            WeightedIndex::new([f64::MAX, f64::MAX]),
            Err(Error::Overflow)
        );
        assert_eq!(
            WeightedIndex::new([f32::MAX, f32::MAX]),
            Err(Error::Overflow)
        );
        assert_eq!(WeightedIndex::new([f64::INFINITY]), Err(Error::Overflow));

        // In case of error, self is not modified.
        let mut distr = WeightedIndex::new([1.0f64, 2.0]).unwrap();
        assert_eq!(
            distr.update_weights(&[(0, &f64::MAX), (1, &f64::MAX)]),
            Err(Error::Overflow)
        );
        assert_eq!(distr, WeightedIndex::new([1.0f64, 2.0]).unwrap());
    }

    #[test]
    fn float_weights_read_back_exactly() {
        // The original bug: small weights came back as 0 because they were
        // lost in the running cumulative sum.
        let n = 1 << 14;
        let mut rng = crate::test::rng(301);
        let weights: Vec<f32> = (0..n)
            .map(|_| {
                let u: f64 = rng.random_range(1e-12..1.0);
                (1.5 * (-2.0 * u.ln()).sqrt()).exp() as f32
            })
            .collect();
        let dist = WeightedIndex::new(weights.clone()).unwrap();
        for (i, &w) in weights.iter().enumerate() {
            // Stored weights are returned as last set, bit for bit.
            assert_eq!(dist.weight(i), Some(w), "slot {i}");
        }
        assert_eq!(dist.weights().collect::<Vec<_>>(), weights);

        // Explicit small-tail slot next to a large total.
        let tiny = 3.2035e-3_f32;
        let tiny_idx = n / 2;
        let weights: Vec<f32> = (0..n)
            .map(|i| if i == tiny_idx { tiny } else { 1.0 })
            .collect();
        let dist = WeightedIndex::new(weights).unwrap();
        assert_eq!(dist.weight(tiny_idx), Some(tiny));
    }

    #[test]
    fn float_total_weight_matches_true_sum() {
        let weights = [1.0f32, 1e-3, 2.5, 0.0, 7.25, 1e-6];
        let dist = WeightedIndex::new(weights).unwrap();
        let true_sum: f64 = weights.iter().map(|&w| w as f64).sum();
        let rel = (dist.total_weight() as f64 - true_sum).abs() / true_sum;
        assert!(rel <= 1e-5, "rel error {rel}");
    }

    #[test]
    fn float_long_update_history_stays_accurate() {
        let n = 4096usize;
        let mut rng = crate::test::rng(302);
        let mut intended: Vec<f32> = (0..n).map(|_| 1.0 + rng.random::<f32>()).collect();
        let mut dist = WeightedIndex::new(intended.clone()).unwrap();

        for _ in 0..2000 {
            let mut idx: Vec<usize> = (0..64).map(|_| rng.random_range(0..n)).collect();
            idx.sort_unstable();
            idx.dedup();
            let fresh: Vec<f32> = idx.iter().map(|_| 1.0 + rng.random::<f32>()).collect();
            let pairs: Vec<(usize, &f32)> = idx.iter().copied().zip(fresh.iter()).collect();
            dist.update_weights(&pairs).unwrap();
            for (&i, &w) in idx.iter().zip(fresh.iter()) {
                intended[i] = w;
            }
        }

        for (i, &w) in intended.iter().enumerate() {
            assert_eq!(dist.weight(i), Some(w), "slot {i} drifted");
        }
        let true_sum: f64 = intended.iter().map(|&w| w as f64).sum();
        let rel = (dist.total_weight() as f64 - true_sum).abs() / true_sum;
        assert!(rel <= 1e-5, "total rel error {rel}");
    }

    #[test]
    fn transient_huge_weight_does_not_corrupt_table() {
        for &huge in &[1e17_f64, 1e30] {
            let mut dist = WeightedIndex::new(vec![1.0f64; 1000]).unwrap();
            dist.update_weights(&[(0, &huge)]).unwrap();
            dist.update_weights(&[(0, &1.0)]).unwrap();

            for i in 0..1000 {
                assert_eq!(dist.weight(i), Some(1.0), "slot {i} corrupted");
            }
            assert!((dist.total_weight() - 1000.0).abs() <= 1000.0 * 1e-10);
        }

        // Same scenario for f32 (the replay buffer's weight type).
        let mut dist32 = WeightedIndex::new(vec![1.0f32; 1000]).unwrap();
        dist32.update_weights(&[(0, &1e17_f32)]).unwrap();
        dist32.update_weights(&[(0, &1.0_f32)]).unwrap();
        for i in 0..1000 {
            assert_eq!(dist32.weight(i), Some(1.0f32));
        }
        assert!((dist32.total_weight() as f64 - 1000.0).abs() <= 1e-3);
    }

    #[test]
    fn zero_weights_are_never_sampled() {
        let mut rng = crate::test::rng(303);
        let weights = [0.0f32, 5.0, 0.0, 3.0, 0.0, 7.0];
        let dist = WeightedIndex::new(weights).unwrap();
        for _ in 0..100_000 {
            let i = dist.sample(&mut rng);
            assert_ne!(weights[i], 0.0, "zero-weight slot {i} was drawn");
            assert!(matches!(i, 1 | 3 | 5));
        }

        // A table whose only nonzero weight is at the last slot.
        let weights: Vec<f32> = (0..100).map(|i| if i == 99 { 1.0 } else { 0.0 }).collect();
        let dist = WeightedIndex::new(weights).unwrap();
        for _ in 0..1000 {
            assert_eq!(dist.sample(&mut rng), 99);
        }
    }

    #[test]
    fn small_nonzero_tail_is_still_reachable() {
        // The small item keeps its exact weight and remains drawable.
        let mut rng = crate::test::rng(304);
        let dist = WeightedIndex::new([100_000.0f32, 1.0]).unwrap();
        assert_eq!(dist.weight(1), Some(1.0));
        let mut hits = 0u32;
        for _ in 0..2_000_000 {
            if dist.sample(&mut rng) == 1 {
                hits += 1;
            }
        }
        // Expect roughly 20 hits; the bound is deliberately loose but fails
        // decisively if the small slot had become unreachable.
        assert!(hits >= 2, "small tail never sampled, hits={hits}");
    }

    #[test]
    fn non_power_of_two_table_samples_every_real_slot() {
        // Padding leaves (1000..1024) must never be returned.
        let mut rng = crate::test::rng(305);
        let dist = WeightedIndex::new(vec![1.0f64; 1000]).unwrap();
        for _ in 0..200_000 {
            let i = dist.sample(&mut rng);
            assert!(i < 1000, "padding leaf {i} returned");
        }

        // A three-item table (padded to 4 leaves).
        let dist = WeightedIndex::new([1.0f32, 2.0, 3.0]).unwrap();
        let mut seen = [false; 3];
        for _ in 0..100_000 {
            seen[dist.sample(&mut rng)] = true;
        }
        assert!(seen.iter().all(|&s| s));
    }

    #[test]
    fn float_failed_update_leaves_self_untouched() {
        let original = [1.0f32, 10.0, 0.5, 4.0];
        let snapshot = || WeightedIndex::new(original).unwrap();

        // All-zero result.
        let mut dist = snapshot();
        assert_eq!(
            dist.update_weights(&[(0, &0.0), (1, &0.0), (2, &0.0), (3, &0.0)]),
            Err(Error::InsufficientNonZero)
        );
        assert_eq!(dist, snapshot());

        // Negative weight, even after valid entries earlier in the batch.
        let mut dist = snapshot();
        assert_eq!(
            dist.update_weights(&[(0, &2.0), (2, &-1.0)]),
            Err(Error::InvalidWeight)
        );
        assert_eq!(dist, snapshot());

        // NaN weight.
        let mut dist = snapshot();
        assert_eq!(
            dist.update_weights(&[(1, &f32::NAN)]),
            Err(Error::InvalidWeight)
        );
        assert_eq!(dist, snapshot());

        // Unordered indices.
        let mut dist = snapshot();
        assert_eq!(
            dist.update_weights(&[(2, &1.0), (0, &1.0)]),
            Err(Error::InvalidInput)
        );
        assert_eq!(dist, snapshot());

        // Index out of bounds.
        let mut dist = snapshot();
        assert_eq!(
            dist.update_weights(&[(4, &1.0)]),
            Err(Error::InvalidInput)
        );
        assert_eq!(dist, snapshot());

        // Overflow, including a transient extreme that must not survive.
        let mut dist = snapshot();
        assert_eq!(
            dist.update_weights(&[(0, &f32::INFINITY)]),
            Err(Error::Overflow)
        );
        assert_eq!(dist, snapshot());
        assert_eq!(dist.weights().collect::<Vec<_>>(), original.to_vec());
        assert_eq!(dist.total_weight(), snapshot().total_weight());
    }

    #[test]
    fn float_and_integer_tables_agree_on_proportions() {
        let mut rng = crate::test::rng(306);
        let weights = [1.0f64, 2.0, 3.0, 0.0, 4.0, 1.5];
        let dist = WeightedIndex::new(weights).unwrap();
        let total: f64 = weights.iter().sum();
        let n = 600_000u32;
        let mut counts = [0u32; 6];
        for _ in 0..n {
            counts[dist.sample(&mut rng)] += 1;
        }
        for (i, &w) in weights.iter().enumerate() {
            let expected = n as f64 * w / total;
            let err = (counts[i] as f64 - expected).abs() / expected.max(1.0);
            assert!(err <= 0.05, "slot {i} off by {err}");
        }
    }
}
