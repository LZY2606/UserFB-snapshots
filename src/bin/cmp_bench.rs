//! Temporary benchmark: count Ord::cmp / PartialEq::eq calls for KS tests.
//! Runs the library implementation and an inlined copy of the original
//! algorithm so old and new costs can be compared across revisions.

extern crate kolmogorov_smirnov as ks;

use std::cmp::Ordering;
use std::cell::Cell;
use std::env;

thread_local!(static CMP_COUNT: Cell<u64> = Cell::new(0));
thread_local!(static EQ_COUNT: Cell<u64> = Cell::new(0));

#[derive(Clone, Debug)]
struct Key(u64);

impl PartialEq for Key {
    fn eq(&self, other: &Key) -> bool {
        EQ_COUNT.with(|c| c.set(c.get() + 1));
        self.0 == other.0
    }
}

impl Eq for Key {}

impl PartialOrd for Key {
    fn partial_cmp(&self, other: &Key) -> Option<Ordering> {
        Some(self.cmp(other))
    }
}

impl Ord for Key {
    fn cmp(&self, other: &Key) -> Ordering {
        CMP_COUNT.with(|c| c.set(c.get() + 1));
        self.0.cmp(&other.0)
    }
}

fn counts<R, F: FnOnce() -> R>(f: F) -> (R, u64, u64) {
    CMP_COUNT.with(|c| c.set(0));
    EQ_COUNT.with(|c| c.set(0));
    let r = f();
    let cmps = CMP_COUNT.with(|c| c.get());
    let eqs = EQ_COUNT.with(|c| c.get());
    (r, cmps, eqs)
}

/// Inlined copy of the ORIGINAL (pre-fix) statistic implementation, for
/// measuring the old comparison cost on the current toolchain.
mod old {
    struct Ecdf<T: Ord> {
        samples: Vec<T>,
        length: usize,
    }

    impl<T: Ord + Clone> Ecdf<T> {
        fn new(samples: &[T]) -> Ecdf<T> {
            let length = samples.len();
            let mut sorted = samples.to_vec();
            sorted.sort();
            Ecdf { samples: sorted, length: length }
        }
        fn value(&self, t: T) -> f64 {
            let num = match self.samples.binary_search(&t) {
                Ok(mut index) => {
                    while index + 1 < self.length && self.samples[index + 1] == t {
                        index += 1;
                    }
                    index + 1
                }
                Err(index) => index,
            };
            num as f64 / self.length as f64
        }
    }

    pub fn statistic<T: Ord + Clone>(xs: &[T], ys: &[T]) -> f64 {
        let n = xs.len();
        let m = ys.len();
        let ex = Ecdf::new(xs);
        let ey = Ecdf::new(ys);
        let mut stat = 0.0;
        for (k, x) in ex.samples.iter().enumerate() {
            let diff = ((k + 1) as f64 / n as f64 - ey.value(x.clone())).abs();
            if diff > stat { stat = diff; }
        }
        for (k, y) in ey.samples.iter().enumerate() {
            let diff = (ex.value(y.clone()) - (k + 1) as f64 / m as f64).abs();
            if diff > stat { stat = diff; }
        }
        stat
    }
}

fn main() {
    let args: Vec<String> = env::args().collect();
    let per: usize = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(1_000_000);
    let distinct: u64 = args.get(2).map(|s| s.parse().unwrap()).unwrap_or(100);

    // deterministic pseudo-random generation, same recipe for both sides
    let make = |seed: u64| -> Vec<Key> {
        let mut state = seed;
        (0..per)
            .map(|_| {
                // xorshift64
                state ^= state << 13;
                state ^= state >> 7;
                state ^= state << 17;
                Key(state % distinct)
            })
            .collect()
    };
    let xs = make(0x1234_5678_9abc_def0);
    let ys = make(0x0fed_cba9_8765_4321);

    let ((old_stat, old_cmp, old_eq), elapsed_old) = {
        let t = std::time::Instant::now();
        let out = counts(|| old::statistic(&xs, &ys));
        (out, t.elapsed())
    };

    let ((new_res, new_cmp, new_eq), elapsed_new) = {
        let t = std::time::Instant::now();
        let out = counts(|| ks::test(&xs, &ys, 0.95));
        (out, t.elapsed())
    };

    println!("per side = {}, distinct values = {}", per, distinct);
    println!("OLD: stat={:.17} cmp={} eq={} total={} time={:?}",
             old_stat, old_cmp, old_eq, old_cmp + old_eq, elapsed_old);
    println!("NEW: stat={:.17} cmp={} eq={} total={} time={:?}",
             new_res.statistic, new_cmp, new_eq, new_cmp + new_eq, elapsed_new);
    println!("cmp ratio  (new/old) = {:.4}", new_cmp as f64 / old_cmp as f64);
    println!("total ratio(new/old) = {:.4}",
             (new_cmp + new_eq) as f64 / (old_cmp + old_eq) as f64);
}
