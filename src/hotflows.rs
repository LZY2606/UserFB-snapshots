//! Per-flow byte accounting with a bounded "hot flows" list.
//!
//! Every packet (or log line) is fed through [`HotFlows::record`] with the
//! number of bytes it carried. Byte totals for any flow can be queried with
//! [`HotFlows::estimate`]; the `k` flows with the most bytes are kept in a
//! small table and reported by [`HotFlows::top`].

use std::collections::HashMap;
use std::hash::Hash;

use crate::CountMinSketch32;

pub struct HotFlows<K> {
    sketch: CountMinSketch32<K>,
    // Independent second sketch (own hash key, fewer rows) used only to
    // vet candidates for the hot list. A cold flow can inherit a heavy
    // flow's count in one sketch when their truncated hashes collide on
    // every row; the odds of that happening in two independent sketches
    // at once are negligible, so single-packet flows stay out of the list
    // while genuine heavy flows (both estimates >= their true count) are
    // never blocked.
    verifier: CountMinSketch32<K>,
    top: HashMap<K, u32>,
    // Lower bound on the smallest value in `top`; used to reject candidates
    // without scanning the table. Refreshed to the exact minimum whenever a
    // candidate gets past it.
    top_min: u32,
    k: usize,
}

impl<K> HotFlows<K>
where
    K: Hash + Eq + Clone,
{
    /// `capacity`, `probability` and `tolerance` size the underlying sketch
    /// (see [`CountMinSketch32::new`]); `k` is the number of hot flows kept.
    pub fn new(
        capacity: usize,
        probability: f64,
        tolerance: f64,
        k: usize,
    ) -> Result<Self, &'static str> {
        if k == 0 {
            return Err("k must be at least 1");
        }
        Ok(HotFlows {
            sketch: CountMinSketch32::new(capacity, probability, tolerance)?,
            // 3 rows (probability 0.875) are plenty for a vetting sketch.
            verifier: CountMinSketch32::new(capacity, 0.875, tolerance)?,
            top: HashMap::with_capacity(k + 1),
            top_min: 0,
            k,
        })
    }

    /// Accounts `bytes` to the flow `key`.
    pub fn record(&mut self, key: &K, bytes: u32) {
        // Both sketches upper-bound the true count, so their minimum is a
        // tighter bound that still never drops below it.
        let est = self
            .sketch
            .add_and_estimate(key, bytes)
            .min(self.verifier.add_and_estimate(key, bytes));
        if let Some(v) = self.top.get_mut(key) {
            // Estimates never decrease between decays, but stay on the safe
            // side and keep `top_min` a valid lower bound either way.
            *v = est;
            if est < self.top_min {
                self.top_min = est;
            }
            return;
        }
        if self.top.len() < self.k {
            if self.top.is_empty() || est < self.top_min {
                self.top_min = est;
            }
            self.top.insert(key.clone(), est);
            return;
        }
        if est <= self.top_min {
            return;
        }
        let min_val = self.top.values().copied().min().unwrap_or(0);
        self.top_min = min_val;
        if est > min_val {
            let min_key = self
                .top
                .iter()
                .find(|(_, &v)| v == min_val)
                .map(|(k, _)| k.clone())
                .unwrap();
            self.top.remove(&min_key);
            self.top.insert(key.clone(), est);
            self.top_min = self.top.values().copied().min().unwrap_or(0);
        }
    }

    /// Estimated number of bytes seen for `key`.
    pub fn estimate(&self, key: &K) -> u32 {
        self.sketch.estimate(key).min(self.verifier.estimate(key))
    }

    /// The hot flows, largest first.
    pub fn top(&self) -> Vec<(K, u32)> {
        let mut v: Vec<(K, u32)> = self.top.iter().map(|(k, c)| (k.clone(), *c)).collect();
        v.sort_by(|a, b| b.1.cmp(&a.1));
        v
    }

    /// Halves every count, so that old traffic gradually fades out.
    pub fn decay(&mut self) {
        self.sketch.reset();
        self.verifier.reset();
        for v in self.top.values_mut() {
            *v /= 2;
        }
        self.top_min /= 2;
    }

    pub fn clear(&mut self) {
        self.sketch.clear();
        self.verifier.clear();
        self.top.clear();
        self.top_min = 0;
    }
}
