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
    top: HashMap<K, u32>,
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
            top: HashMap::with_capacity(k + 1),
            k,
        })
    }

    /// Accounts `bytes` to the flow `key`.
    pub fn record(&mut self, key: &K, bytes: u32) {
        self.sketch.add(key, bytes);
        let est = self.sketch.estimate(key);
        if self.top.contains_key(key) || self.top.len() < self.k {
            self.top.insert(key.clone(), est);
            return;
        }
        let (min_key, min_val) = self
            .top
            .iter()
            .min_by_key(|(_, v)| **v)
            .map(|(k, v)| (k.clone(), *v))
            .unwrap();
        if est > min_val {
            self.top.remove(&min_key);
            self.top.insert(key.clone(), est);
        }
    }

    /// Estimated number of bytes seen for `key`.
    pub fn estimate(&self, key: &K) -> u32 {
        self.sketch.estimate(key)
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
        for v in self.top.values_mut() {
            *v /= 2;
        }
    }

    pub fn clear(&mut self) {
        self.sketch.clear();
        self.top.clear();
    }
}
