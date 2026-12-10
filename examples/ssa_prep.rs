//! SSA-construction prep over a synthetic corpus of control-flow graphs.
//!
//! For every function: compute dominators from the entry block, materialise
//! the dominator tree (children of every block), compute dominance frontiers
//! for join blocks and classify back edges (natural loops) by asking whether
//! the edge target dominates the edge source.
//!
//! Usage: cargo run --release --example ssa_prep -- [corpus-seed] [scale]
//!
//! The corpus is fully deterministic for a given seed/scale. Output: block and
//! edge counts, a checksum of every query result, the CPU time spent in the
//! dominator computation + queries, and the number of heap allocations made
//! during that part.

use std::alloc::{GlobalAlloc, Layout, System};
use std::sync::atomic::{AtomicU64, Ordering};

use petgraph::algo::dominators;
use petgraph::graph::{DiGraph, NodeIndex};
use petgraph::visit::EdgeRef;

struct Counting;
static ALLOCS: AtomicU64 = AtomicU64::new(0);

unsafe impl GlobalAlloc for Counting {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        ALLOCS.fetch_add(1, Ordering::Relaxed);
        System.alloc(l)
    }
    unsafe fn dealloc(&self, p: *mut u8, l: Layout) {
        System.dealloc(p, l)
    }
    unsafe fn realloc(&self, p: *mut u8, l: Layout, n: usize) -> *mut u8 {
        ALLOCS.fetch_add(1, Ordering::Relaxed);
        System.realloc(p, l, n)
    }
}
#[global_allocator]
static GLOBAL: Counting = Counting;

extern "C" {
    fn getrusage(who: i32, usage: *mut [i64; 18]) -> i32;
}
fn cpu_us() -> u64 {
    let mut u = [0i64; 18];
    unsafe { getrusage(0, &mut u) };
    let f = |s: i64, us: i64| (s as u64) * 1_000_000 + (us & 0xffff_ffff) as u64;
    f(u[0], u[1]) + f(u[2], u[3])
}

struct Rng(u64);
impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
    fn below(&mut self, n: u64) -> u64 {
        self.next() % n.max(1)
    }
}

type Cfg = DiGraph<(), ()>;

/// Builds a structured region with roughly `budget` blocks; returns (entry, exit).
fn region(g: &mut Cfg, r: &mut Rng, budget: usize, depth: u32) -> (NodeIndex, NodeIndex) {
    if budget <= 2 || depth > 40 {
        let a = g.add_node(());
        return (a, a);
    }
    match r.below(10) {
        0..=3 => {
            // sequence
            let parts = 2 + r.below(3) as usize;
            let mut first = None;
            let mut last: Option<NodeIndex> = None;
            for _ in 0..parts {
                let (e, x) = region(g, r, budget / parts, depth + 1);
                if let Some(l) = last {
                    g.add_edge(l, e, ());
                }
                first.get_or_insert(e);
                last = Some(x);
            }
            (first.unwrap(), last.unwrap())
        }
        4..=5 => {
            // if / else
            let c = g.add_node(());
            let j = g.add_node(());
            let (te, tx) = region(g, r, budget / 2, depth + 1);
            g.add_edge(c, te, ());
            g.add_edge(tx, j, ());
            if r.below(3) == 0 {
                g.add_edge(c, j, ());
            } else {
                let (ee, ex) = region(g, r, budget / 2, depth + 1);
                g.add_edge(c, ee, ());
                g.add_edge(ex, j, ());
            }
            (c, j)
        }
        6..=7 => {
            // loop with optional early exits
            let h = g.add_node(());
            let x = g.add_node(());
            let (be, bx) = region(g, r, budget - 2, depth + 1);
            g.add_edge(h, be, ());
            g.add_edge(bx, h, ());
            g.add_edge(h, x, ());
            if r.below(2) == 0 {
                g.add_edge(be, x, ());
            }
            (h, x)
        }
        _ => {
            // switch: many arms joining in one block
            let s = g.add_node(());
            let j = g.add_node(());
            let arms = 2 + r.below(((budget / 3).max(2) as u64).min(96)) as usize;
            let per = (budget / arms).max(1);
            for _ in 0..arms {
                let (ae, ax) = region(g, r, per, depth + 1);
                g.add_edge(s, ae, ());
                g.add_edge(ax, j, ());
            }
            (s, j)
        }
    }
}

/// A function body: structured code, some gotos, some dead blocks.
fn function(r: &mut Rng, blocks: usize) -> (Cfg, NodeIndex) {
    let mut g = Cfg::with_capacity(blocks + 8, blocks * 2);
    let entry = g.add_node(());
    let (e, x) = region(&mut g, r, blocks, 0);
    g.add_edge(entry, e, ());
    let ret = g.add_node(());
    g.add_edge(x, ret, ());
    let n = g.node_count() as u64;
    let gotos = n / 40;
    for _ in 0..gotos {
        let a = NodeIndex::new(1 + r.below(n - 1) as usize);
        let b = NodeIndex::new(1 + r.below(n - 1) as usize);
        g.add_edge(a, b, ());
    }
    for _ in 0..(n / 50) {
        let d = g.add_node(());
        let b = NodeIndex::new(r.below(n) as usize);
        g.add_edge(d, b, ());
    }
    (g, entry)
}

fn mix(h: &mut u64, v: u64) {
    *h = (*h ^ v).wrapping_mul(0x100_0000_01b3).rotate_left(5);
}

struct Scratch {
    kids: Vec<usize>,
    df: Vec<Vec<usize>>,
}

fn process(g: &Cfg, entry: NodeIndex, s: &mut Scratch, allocs: &mut u64) -> u64 {
    let mut h = 0xcbf2_9ce4_8422_2325u64;
    let a0 = ALLOCS.load(Ordering::Relaxed);
    let doms = dominators::simple_fast(g, entry);
    let mut lib_allocs = ALLOCS.load(Ordering::Relaxed) - a0;

    let n = g.node_count();
    for d in s.df.iter_mut().take(n) {
        d.clear();
    }
    if s.df.len() < n {
        s.df.resize_with(n, || Vec::with_capacity(64));
    }

    for v in g.node_indices() {
        // dominator tree children
        s.kids.clear();
        let a0 = ALLOCS.load(Ordering::Relaxed);
        for c in doms.immediately_dominated_by(v) {
            s.kids.push(c.index());
        }
        let idom = doms.immediate_dominator(v);
        lib_allocs += ALLOCS.load(Ordering::Relaxed) - a0;
        s.kids.sort_unstable();
        mix(&mut h, v.index() as u64 ^ ((s.kids.len() as u64) << 32));
        for &k in &s.kids {
            mix(&mut h, k as u64);
        }
        mix(&mut h, idom.map_or(u64::MAX, |i| i.index() as u64));
    }

    // dominance frontiers of join blocks
    for v in g.node_indices() {
        let Some(idom) = doms.immediate_dominator(v) else { continue };
        let mut preds = 0;
        for e in g.edges_directed(v, petgraph::Incoming) {
            let _ = e;
            preds += 1;
        }
        if preds < 2 {
            continue;
        }
        for e in g.edges_directed(v, petgraph::Incoming) {
            let mut runner = e.source();
            if runner != entry && doms.immediate_dominator(runner).is_none() {
                continue; // unreachable predecessor
            }
            while runner != idom {
                let df = &mut s.df[runner.index()];
                if df.last() != Some(&v.index()) {
                    df.push(v.index());
                }
                match doms.immediate_dominator(runner) {
                    Some(r) => runner = r,
                    None => break,
                }
            }
        }
    }
    for (i, d) in s.df.iter_mut().take(n).enumerate() {
        d.sort_unstable();
        d.dedup();
        mix(&mut h, i as u64 ^ ((d.len() as u64) << 40));
        for &x in d.iter() {
            mix(&mut h, x as u64);
        }
    }

    // natural loops: back edge u -> v where v dominates u
    let mut back = 0u64;
    for e in g.edge_references() {
        let (u, v) = (e.source(), e.target());
        if let Some(mut it) = doms.dominators(u) {
            if it.any(|d| d == v) {
                back += 1;
                mix(&mut h, (u.index() as u64) << 20 ^ v.index() as u64);
            }
        }
    }
    mix(&mut h, back);
    *allocs += lib_allocs;
    h
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).and_then(|s| s.parse().ok()).unwrap_or(2024);
    let scale: usize = args.get(2).and_then(|s| s.parse().ok()).unwrap_or(1);

    let mut r = Rng(seed.wrapping_mul(0x9e37_79b9_7f4a_7c15) | 1);
    let mut corpus = Vec::new();
    // ordinary functions
    for _ in 0..1500 * scale {
        let b = 8 + r.below(120) as usize;
        corpus.push(function(&mut r, b));
    }
    // a few generated monsters (parser tables, unrolled state machines)
    for i in 0..3 * scale {
        let b = [6000, 14000, 24000][i % 3];
        corpus.push(function(&mut r, b));
    }
    let blocks: usize = corpus.iter().map(|(g, _)| g.node_count()).sum();
    let edges: usize = corpus.iter().map(|(g, _)| g.edge_count()).sum();
    let largest = corpus.iter().map(|(g, _)| g.node_count()).max().unwrap_or(0);

    let mut s = Scratch { kids: Vec::with_capacity(1 << 16), df: Vec::new() };
    s.df.resize_with(largest, || Vec::with_capacity(64));

    let mut allocs = 0u64;
    let mut sum = 0u64;
    let t0 = cpu_us();
    for (g, entry) in &corpus {
        sum = sum.wrapping_add(process(g, *entry, &mut s, &mut allocs));
    }
    let t1 = cpu_us();

    println!("functions={} blocks={} edges={} largest={}", corpus.len(), blocks, edges, largest);
    println!("checksum={:016x}", sum);
    println!("cpu_ms={:.1}", (t1 - t0) as f64 / 1000.0);
    println!("allocs={}", allocs);
}
