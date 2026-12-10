//! End-to-end checks for `HotFlows`: heavy flows mixed with a port-scan-like
//! flood of single-packet flows.

use count_min_sketch::hotflows::HotFlows;
use std::alloc::{GlobalAlloc, Layout, System};
use std::collections::{HashMap, HashSet};
use std::sync::atomic::{AtomicUsize, Ordering};

static ALLOCED: AtomicUsize = AtomicUsize::new(0);

struct CountingAlloc;

unsafe impl GlobalAlloc for CountingAlloc {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        ALLOCED.fetch_add(layout.size(), Ordering::Relaxed);
        System.alloc(layout)
    }
    unsafe fn dealloc(&self, ptr: *mut u8, layout: Layout) {
        System.dealloc(ptr, layout)
    }
}

#[global_allocator]
static ALLOCATOR: CountingAlloc = CountingAlloc;

struct XorShift(u64);

impl XorShift {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
}

const HEAVY_FLOWS: u64 = 100;
const SCAN_FLOWS: u64 = 200_000;
const K: usize = 50;

fn heavy_name(i: u64) -> String {
    format!("tcp 10.1.{}.{}:443 -> 172.16.0.1:443", i >> 8, i & 255)
}

fn scan_name(i: u64) -> String {
    format!(
        "tcp 192.{}.{}.{}:7 -> 172.16.0.1:443",
        i >> 16,
        (i >> 8) & 255,
        i & 255
    )
}

/// Bytes per packet for heavy flow `i`; totals are 2 MB, 1.98 MB, ... 20 KB.
fn heavy_packet_bytes(_i: u64) -> u32 {
    500
}

fn heavy_packets(i: u64) -> u64 {
    (HEAVY_FLOWS - i) * 40
}

/// One shuffled pass over the traffic mix; returns (flow, bytes) events.
fn trace(seed: u64) -> Vec<(String, u32)> {
    let mut events: Vec<(String, u32)> = Vec::new();
    for i in 0..HEAVY_FLOWS {
        for _ in 0..heavy_packets(i) {
            events.push((heavy_name(i), heavy_packet_bytes(i)));
        }
    }
    for s in 0..SCAN_FLOWS {
        events.push((scan_name(s), 60));
    }
    let mut rng = XorShift(seed);
    for i in (1..events.len()).rev() {
        let j = (rng.next() % (i as u64 + 1)) as usize;
        events.swap(i, j);
    }
    events
}

fn check_never_underestimates(hf: &HotFlows<String>, exact: &HashMap<String, u64>) {
    for (key, total) in exact {
        let est = hf.estimate(key) as u64;
        assert!(
            est >= *total,
            "flow {}: estimate {} below true {}",
            key,
            est,
            total
        );
    }
}

fn check_top_list(hf: &HotFlows<String>, exact: &HashMap<String, u64>) {
    let top = hf.top();
    assert_eq!(top.len(), K);
    let listed: HashSet<&String> = top.iter().map(|(k, _)| k).collect();
    // No single-packet scan flow may appear.
    for (key, reported) in &top {
        assert!(
            key.starts_with("tcp 10.1."),
            "scan flow {} in hot list with {} bytes",
            key,
            reported
        );
    }
    // Every genuinely hot flow must be present: heavy flow sizes are 20 KB
    // apart, far above the sketch's error, so the true top-k is unambiguous.
    let mut truth: Vec<&u64> = exact.values().collect();
    truth.sort_by(|a, b| b.cmp(a));
    let bar = *truth[K - 1];
    for (key, total) in exact {
        if *total >= bar {
            assert!(
                listed.contains(key),
                "hot flow {} missing from hot list",
                key
            );
        }
    }
}

#[test]
fn test_hot_flows_with_scan_flood() {
    let mut hf = HotFlows::<String>::new(2_000_000, 0.995, 1000.0, K).unwrap();
    let mut exact: HashMap<String, u64> = HashMap::new();

    let events = trace(0x9e3779b97f4a7c15);
    let n = events.len();

    ALLOCED.store(0, Ordering::Relaxed);
    for (key, bytes) in &events {
        hf.record(key, *bytes);
    }
    let alloced = ALLOCED.load(Ordering::Relaxed);
    assert!(
        alloced <= 2 * n,
        "record() allocated {} bytes for {} packets (budget 2 B/packet)",
        alloced,
        n
    );

    for (key, bytes) in &events {
        *exact.entry(key.clone()).or_insert(0) += *bytes as u64;
    }

    check_never_underestimates(&hf, &exact);
    check_top_list(&hf, &exact);

    // Single-packet flows must not be lifted anywhere near heavy-flow
    // magnitudes (the smallest hot flow here is 1 MB).
    let mut max_scan_est = 0u32;
    for s in 0..SCAN_FLOWS {
        max_scan_est = max_scan_est.max(hf.estimate(&scan_name(s)));
    }
    assert!(
        max_scan_est < 100_000,
        "single-packet flow estimated at {} bytes",
        max_scan_est
    );

    // Decay must preserve the never-underestimate invariant against the
    // halved totals, and the hot list must stay clean afterwards.
    hf.decay();
    for total in exact.values_mut() {
        *total /= 2;
    }
    check_never_underestimates(&hf, &exact);

    let events2 = trace(0x2545f4914f6cdd1d);
    for (key, bytes) in &events2 {
        hf.record(key, *bytes);
        *exact.get_mut(key).unwrap() += *bytes as u64;
    }
    check_never_underestimates(&hf, &exact);
    check_top_list(&hf, &exact);
}
