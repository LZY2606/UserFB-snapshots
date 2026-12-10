use std::borrow::Borrow;
use std::borrow::Cow;
use std::collections::HashSet;
use std::num::NonZeroU64;
use std::thread;

use fancy_regex::Regex;
#[cfg(feature = "python")]
use pyo3::prelude::*;
use rustc_hash::FxHashMap as HashMap;

#[cfg(feature = "python")]
mod py;

pub type Rank = u32;

fn _byte_pair_merge_linear(ranks: &HashMap<Vec<u8>, Rank>, piece: &[u8]) -> Vec<(usize, Rank)> {
    // This is a vector of (start, rank).
    // The rank is of the pair starting at position start.
    let mut parts = Vec::with_capacity(piece.len() + 1);

    // Note that we hash bytes when indexing into `ranks`, not token pairs. As long as we train BPE
    // the way we currently do, this is equivalent. An easy way to break this would be to decouple
    // merge priority from token index or to prevent specific token merges.
    let mut min_rank: (Rank, usize) = (Rank::MAX, usize::MAX);
    for i in 0..piece.len() - 1 {
        let rank = *ranks.get(&piece[i..i + 2]).unwrap_or(&Rank::MAX);
        if rank < min_rank.0 {
            min_rank = (rank, i);
        }
        parts.push((i, rank));
    }
    parts.push((piece.len() - 1, Rank::MAX));
    parts.push((piece.len(), Rank::MAX));

    let get_rank = {
        #[inline(always)]
        |parts: &Vec<(usize, Rank)>, i: usize| {
            if (i + 3) < parts.len() {
                // Similar to `piece[i..i + 2]` above. The +3 is because we haven't yet deleted
                // parts[i + 1], see comment in the main loop.
                *ranks
                    .get(&piece[parts[i].0..parts[i + 3].0])
                    .unwrap_or(&Rank::MAX)
            } else {
                Rank::MAX
            }
        }
    };

    // If you have n parts and m merges, this does O(mn) work.
    // We could do something with a heap and do O(m log n) work.
    // n is often very small so considerations like cache-locality outweigh the algorithmic
    // complexity downsides of the `parts` vector.
    while min_rank.0 != Rank::MAX {
        let i = min_rank.1;
        // Update parts[i] and parts[i - 1] before removing parts[i + 1], since
        // `parts.remove(i + 1)` will thrash the cache.
        if i > 0 {
            parts[i - 1].1 = get_rank(&parts, i - 1);
        }
        parts[i].1 = get_rank(&parts, i);
        parts.remove(i + 1);

        min_rank = (Rank::MAX, usize::MAX);
        for (i, &(_, rank)) in parts[..parts.len() - 1].iter().enumerate() {
            if rank < min_rank.0 {
                min_rank = (rank, i);
            }
        }
    }
    parts
}

// Maximum piece size handled by the run-based merge (keeps positions and
// run indices comfortably within u32 and bounds the side array's memory).
const RUN_MERGE_MAX_PIECE: usize = 1 << 24;

const RUN_MERGE_NONE: u32 = u32::MAX;

#[derive(Clone, Copy)]
struct MergeRun {
    tok: Rank, // token id of one segment; Rank::MAX iff the segment bytes are not a token
    start: u32, // byte offset of the run's first segment
    len: u32,  // byte length of one segment
    count: u32,
    next: u32, // next run index or RUN_MERGE_NONE
    prev: u32, // previous run index or RUN_MERGE_NONE
}

impl MergeRun {
    #[inline(always)]
    fn last_start(&self) -> u32 {
        self.start + (self.count - 1) * self.len
    }
}

// Direct-mapped cache of pair ranks keyed by (tok1, tok2) token id pairs:
// the rank of a concatenation only depends on the two token ids, and for
// repetitive inputs the same pairs come up over and over again. Collisions
// just evict, which only costs a recomputation.
struct PairCache {
    keys: Vec<u64>,
    vals: Vec<Rank>,
    mask: usize,
}

impl PairCache {
    fn new(piece_len: usize) -> Self {
        let cap = (piece_len.next_power_of_two() / 2).clamp(1024, 1 << 20);
        PairCache {
            keys: vec![u64::MAX; cap],
            vals: vec![0; cap],
            mask: cap - 1,
        }
    }

    #[inline(always)]
    fn slot(&self, key: u64) -> usize {
        (key as usize ^ (key >> 32) as usize) & self.mask
    }

    #[inline(always)]
    fn get(&self, key: u64) -> Option<Rank> {
        let s = self.slot(key);
        if self.keys[s] == key {
            Some(self.vals[s])
        } else {
            None
        }
    }

    #[inline(always)]
    fn insert(&mut self, key: u64, val: Rank) {
        let s = self.slot(key);
        self.keys[s] = key;
        self.vals[s] = val;
    }
}

// Merge priority of the concatenation of two segments with token ids `tok1`
// and `tok2`; `start..end` must be the concatenation's bytes in `piece`
// (only used on a cache miss).
#[inline(always)]
fn run_pair_rank(
    ranks: &HashMap<Vec<u8>, Rank>,
    cache: &mut PairCache,
    piece: &[u8],
    tok1: Rank,
    tok2: Rank,
    start: usize,
    end: usize,
) -> Rank {
    if tok1 != Rank::MAX && tok2 != Rank::MAX {
        let key = ((tok1 as u64) << 32) | tok2 as u64;
        if let Some(r) = cache.get(key) {
            return r;
        }
        let r = ranks.get(&piece[start..end]).copied().unwrap_or(Rank::MAX);
        cache.insert(key, r);
        r
    } else {
        ranks.get(&piece[start..end]).copied().unwrap_or(Rank::MAX)
    }
}

// The pair currently associated with a byte position in `side` (see
// `_byte_pair_merge_runs_core`). Byte positions of pair-left-segments are
// unique, so a position identifies at most one pair.
#[derive(Clone, Copy)]
struct MergeSideEntry {
    rank: Rank, // Rank::MAX = no pair at this position
    run: u32,   // [run id:31][internal:1]
}

// A straightforward 4-ary min-heap over u64 keys [rank:32][pos:32].
struct MergeHeap {
    buf: Vec<u64>,
}

impl MergeHeap {
    fn from_vec(buf: Vec<u64>) -> Self {
        let mut heap = MergeHeap { buf };
        let n = heap.buf.len();
        if n >= 2 {
            for i in (0..=(n - 2) / 4).rev() {
                heap.sift_down(i);
            }
        }
        heap
    }

    // A 4-ary heap: fewer levels than a binary heap, so cheaper sift-downs.
    #[inline(always)]
    fn sift_down(&mut self, mut i: usize) {
        let x = self.buf[i];
        let n = self.buf.len();
        loop {
            let c0 = 4 * i + 1;
            if c0 >= n {
                break;
            }
            let end = (c0 + 4).min(n);
            let mut m = c0;
            for c in c0 + 1..end {
                if self.buf[c] < self.buf[m] {
                    m = c;
                }
            }
            if self.buf[m] >= x {
                break;
            }
            self.buf[i] = self.buf[m];
            i = m;
        }
        self.buf[i] = x;
    }

    #[inline(always)]
    fn pop(&mut self) -> Option<u64> {
        let last = self.buf.pop()?;
        if self.buf.is_empty() {
            return Some(last);
        }
        let top = self.buf[0];
        self.buf[0] = last;
        self.sift_down(0);
        Some(top)
    }

    #[inline(always)]
    fn push(&mut self, key: u64) {
        let mut i = self.buf.len();
        self.buf.push(key);
        while i > 0 {
            let p = (i - 1) / 4;
            if self.buf[p] <= key {
                break;
            }
            self.buf[i] = self.buf[p];
            i = p;
        }
        self.buf[i] = key;
    }
}

/// Merge a piece using a run-length-encoded segment list plus a priority
/// queue, producing exactly the same splits as `_byte_pair_merge_linear`.
/// Returns the final run list and the head run index.
///
/// The linear merge repeatedly scans all remaining parts for the leftmost
/// lowest-rank pair, which is O(n) per merge and thus O(n^2) per piece. That
/// is fine for words, but log lines routinely contain single regex matches of
/// many kilobytes (serial numbers, base64 blobs, table separators, CJK text
/// without spaces), which made encoding them quadratic.
///
/// The key observations that make this version fast and exactly equivalent:
///
/// * Segments with identical bytes are kept as one "run" (token id + count).
///   A 16KB run of one byte is a single node instead of 16K list entries.
/// * The merge priority of a pair of segments only depends on the segments'
///   bytes, i.e. on their token ids, so pair ranks are cached by
///   (tok1, tok2) and long byte slices are hashed at most once per pair of
///   token ids. (A segment whose bytes are not a token at all -- only
///   possible for single bytes missing from the vocab -- falls back to a
///   direct lookup.)
/// * The priority queue is keyed by (rank, byte position), which pops exactly
///   the pair the linear scan would select: lowest rank, leftmost first.
///   A `side` array indexed by byte position holds the pair currently living
///   at each position, so stale heap entries are recognised by a single
///   rank comparison -- no version counters.
/// * When a whole run of identical segments can merge pairwise without any
///   neighbouring pair interfering (all pairs created at the boundary have
///   strictly higher rank), the run collapses arithmetically in O(1).
fn _byte_pair_merge_runs_core(
    ranks: &HashMap<Vec<u8>, Rank>,
    piece: &[u8],
) -> (Vec<MergeRun>, u32) {
    const NONE: u32 = RUN_MERGE_NONE;
    let n = piece.len();

    // Token id of each single byte occurring in `piece` (Rank::MAX when the
    // byte is not a token in the vocab).
    let mut byte_tok = [Rank::MAX; 256];
    let mut byte_tok_seen = [false; 256];

    // Initial runs: maximal runs of identical bytes (one segment per byte).
    let mut runs: Vec<MergeRun> = Vec::new();
    let mut i = 0;
    while i < n {
        let b = piece[i] as usize;
        if !byte_tok_seen[b] {
            if let Some(&r) = ranks.get([b as u8].as_slice()) {
                byte_tok[b] = r;
            }
            byte_tok_seen[b] = true;
        }
        let mut j = i + 1;
        while j < n && piece[j] as usize == b {
            j += 1;
        }
        let id = runs.len() as u32;
        runs.push(MergeRun {
            tok: byte_tok[b],
            start: i as u32,
            len: 1,
            count: (j - i) as u32,
            next: id + 1,
            prev: if id == 0 { NONE } else { id - 1 },
        });
        i = j;
    }
    runs.last_mut().unwrap().next = NONE;
    let mut head: u32 = 0;

    let mut cache = PairCache::new(n);
    // side[pos] = the pair whose left segment starts at byte position `pos`.
    let mut side: Vec<MergeSideEntry> =
        vec![MergeSideEntry { rank: Rank::MAX, run: 0 }; n];
    // Runs whose pairs changed during the current merge, with flags saying
    // which of their pairs need recomputing; drained afterwards.
    const FLAG_INT: u32 = 1 << 31;
    const FLAG_BND: u32 = 1 << 30;
    const RUN_MASK: u32 = !(FLAG_INT | FLAG_BND);
    let mut touched: Vec<u32> = Vec::with_capacity(16);

    // Remember that run `x` needs its pairs recomputed after the merge.
    macro_rules! dirty {
        ($x:expr, $flags:expr) => {{
            let xu = $x as u32;
            match touched.iter_mut().find(|e| **e & RUN_MASK == xu) {
                Some(e) => *e |= $flags,
                None => touched.push(xu | $flags),
            }
        }};
    }

    // Clear the side entries of the pairs owned by run `x`. Must be called
    // before mutating the run so the old positions are captured.
    macro_rules! clear_owned {
        ($x:expr) => {{
            let run = runs[$x as usize];
            side[run.start as usize].rank = Rank::MAX;
            side[run.last_start() as usize].rank = Rank::MAX;
        }};
    }

    // Mark run `x` as fully changed (both pairs need recomputing). Must be
    // called before mutating the run.
    macro_rules! touch_full {
        ($x:expr) => {{
            clear_owned!($x);
            dirty!($x, FLAG_INT | FLAG_BND);
        }};
    }

    // Remove run `x` from the linked list. The previous run (if any) gets a
    // new `next`, so its boundary pair is marked as changed. Runs with
    // count == 0 were already cleared by `touch_full!` before being emptied.
    macro_rules! unlink {
        ($x:expr) => {{
            let x = $x as usize;
            if runs[x].count > 0 {
                clear_owned!(x);
            }
            let p = runs[x].prev;
            let nx = runs[x].next;
            if p != NONE {
                runs[p as usize].next = nx;
                dirty!(p, FLAG_BND);
            } else {
                head = nx;
            }
            if nx != NONE {
                runs[nx as usize].prev = p;
            }
            runs[x].next = NONE;
        }};
    }

    // Recompute the internal pair of run `x` (its first two segments),
    // updating `side` and pushing the heap entry into `$sink`.
    macro_rules! update_internal {
        ($sink:expr, $x:expr) => {{
            let run = runs[$x as usize];
            if run.count >= 2 {
                let r = run_pair_rank(
                    ranks,
                    &mut cache,
                    piece,
                    run.tok,
                    run.tok,
                    run.start as usize,
                    run.start as usize + 2 * run.len as usize,
                );
                side[run.start as usize] =
                    MergeSideEntry { rank: r, run: (($x as u32) << 1) | 1 };
                if r != Rank::MAX {
                    $sink.push(((r as u64) << 32) | run.start as u64);
                }
            } else {
                side[run.start as usize].rank = Rank::MAX;
            }
        }};
    }

    // Recompute the boundary pair of run `x` with the next run, updating
    // `side` and pushing the heap entry into `$sink`.
    macro_rules! update_boundary {
        ($sink:expr, $x:expr) => {{
            let run = runs[$x as usize];
            if run.next != NONE {
                let y = runs[run.next as usize];
                let r = run_pair_rank(
                    ranks,
                    &mut cache,
                    piece,
                    run.tok,
                    y.tok,
                    run.last_start() as usize,
                    y.start as usize + y.len as usize,
                );
                side[run.last_start() as usize] =
                    MergeSideEntry { rank: r, run: ($x as u32) << 1 };
                if r != Rank::MAX {
                    $sink.push(((r as u64) << 32) | run.last_start() as u64);
                }
            } else {
                side[run.last_start() as usize].rank = Rank::MAX;
            }
        }};
    }

    let heap = {
        let mut entries = Vec::new();
        for x in 0..runs.len() as u32 {
            if runs[x as usize].count >= 2 {
                update_internal!(entries, x);
            }
            update_boundary!(entries, x);
        }
        MergeHeap::from_vec(entries)
    };
    let mut heap = heap;

    // Stale entries are dropped lazily on pop, but if they accumulate the
    // pops themselves get expensive, so rebuild the heap once too many have
    // piled up.
    let mut stale_pops = 0usize;
    while let Some(key) = heap.pop() {
        let rank = (key >> 32) as u32;
        let pos = (key & 0xffff_ffff) as usize;
        let se = side[pos];
        if se.rank != rank {
            // Stale entry: the pair at this position changed. Rebuilding is
            // cheaper than popping thousands of these one by one.
            stale_pops += 1;
            if stale_pops > heap.buf.len() / 2 && heap.buf.len() > 64 {
                heap.buf.retain(|&k| {
                    let p = (k & 0xffff_ffff) as usize;
                    side[p].rank == (k >> 32) as u32
                });
                heap = MergeHeap::from_vec(heap.buf);
                stale_pops = 0;
            }
            continue;
        }
        let x = (se.run >> 1) as usize;
        let internal = se.run & 1 == 1;

        if !internal {
            // Boundary merge: merge the last segment of run x with the first
            // segment of the next run y. The merged segment's token id is the
            // pair's rank.
            let y = runs[x].next as usize;
            let tm = rank;
            let x_len = runs[x].len;
            let y_len = runs[y].len;
            if runs[x].count == 1 && runs[y].count == 1 {
                // Fast path for the common case of two single-segment runs:
                // both die and the merged segment becomes a new run (or
                // coalesces into an identical neighbour).
                touch_full!(x);
                touch_full!(y);
                let m_start = runs[x].start;
                let m_len = x_len + y_len;
                let a = runs[x].prev;
                let b = runs[y].next;
                if a != NONE {
                    runs[a as usize].next = b;
                    dirty!(a, FLAG_BND);
                } else {
                    head = b;
                }
                if b != NONE {
                    runs[b as usize].prev = a;
                }
                runs[x].next = NONE;
                runs[y].next = NONE;
                if a != NONE && runs[a as usize].tok == tm {
                    touch_full!(a);
                    runs[a as usize].count += 1;
                    if b != NONE && runs[b as usize].tok == tm {
                        runs[a as usize].count += runs[b as usize].count;
                        unlink!(b);
                    }
                } else if b != NONE && runs[b as usize].tok == tm {
                    touch_full!(b);
                    runs[b as usize].count += 1;
                    runs[b as usize].start -= runs[b as usize].len;
                } else {
                    let id = runs.len();
                    runs.push(MergeRun {
                        tok: tm,
                        start: m_start,
                        len: m_len,
                        count: 1,
                        next: b,
                        prev: a,
                    });
                    if a != NONE {
                        runs[a as usize].next = id as u32;
                        dirty!(a, FLAG_BND);
                    }
                    if b != NONE {
                        runs[b as usize].prev = id as u32;
                    }
                    if a == NONE {
                        head = id as u32;
                    }
                    dirty!(id, FLAG_INT | FLAG_BND);
                }
            } else {
            touch_full!(x);
            touch_full!(y);
            runs[x].count -= 1;
            runs[y].count -= 1;
            runs[y].start += y_len;
            let m_start = runs[x].start + runs[x].count * x_len;
            let m_len = x_len + y_len;
            let x_alive = runs[x].count > 0;
            let y_alive = runs[y].count > 0;
            let a = runs[x].prev;
            let b = runs[y].next;
            if !x_alive {
                unlink!(x);
            }
            if !y_alive {
                unlink!(y);
            }
            let left = if x_alive {
                Some(x as u32)
            } else if a != NONE {
                Some(a)
            } else {
                None
            };
            let right = if y_alive {
                Some(y as u32)
            } else if b != NONE {
                Some(b)
            } else {
                None
            };

            // Place the merged segment, coalescing with neighbouring runs of
            // the same token where possible.
            let mut m_id: Option<usize> = None;
            if let Some(l) = left {
                if runs[l as usize].tok == tm {
                    touch_full!(l);
                    runs[l as usize].count += 1;
                    m_id = Some(l as usize);
                }
            }
            if m_id.is_none() {
                if let Some(r) = right {
                    if runs[r as usize].tok == tm {
                        touch_full!(r);
                        runs[r as usize].count += 1;
                        runs[r as usize].start -= runs[r as usize].len;
                        m_id = Some(r as usize);
                    }
                }
            } else if let Some(r) = right {
                // Absorbed into the left run; if the right neighbour has the
                // same token, the two runs are now adjacent: merge them.
                let l = m_id.unwrap();
                if runs[r as usize].tok == tm {
                    runs[l].count += runs[r as usize].count;
                    unlink!(r);
                }
            }
            if m_id.is_none() {
                let id = runs.len();
                runs.push(MergeRun {
                    tok: tm,
                    start: m_start,
                    len: m_len,
                    count: 1,
                    next: right.unwrap_or(NONE),
                    prev: left.unwrap_or(NONE),
                });
                if let Some(l) = left {
                    runs[l as usize].next = id as u32;
                    dirty!(l, FLAG_BND);
                }
                if let Some(r) = right {
                    runs[r as usize].prev = id as u32;
                }
                if left.is_none() {
                    head = id as u32;
                }
                dirty!(id, FLAG_INT | FLAG_BND);
            }
            }
        } else {
            // Internal merge: merge the first two segments of run x. The
            // merged segment's token id is the pair's rank.
            let tm = rank;
            let x_len = runs[x].len;
            let m_start = runs[x].start;
            let m_len = 2 * x_len;
            touch_full!(x);
            runs[x].count -= 2;
            runs[x].start += 2 * x_len;
            let x_alive = runs[x].count > 0;
            let a = runs[x].prev;
            let b = runs[x].next;
            if !x_alive {
                unlink!(x);
            }
            // The merged segment sits before x's remaining segments.
            let left = if a != NONE { Some(a) } else { None };
            let right = if x_alive {
                Some(x as u32)
            } else if b != NONE {
                Some(b)
            } else {
                None
            };
            let mut m_id: Option<usize> = None;
            if let Some(l) = left {
                if runs[l as usize].tok == tm {
                    touch_full!(l);
                    runs[l as usize].count += 1;
                    m_id = Some(l as usize);
                }
            }
            if m_id.is_none() {
                if let Some(r) = right {
                    if runs[r as usize].tok == tm {
                        touch_full!(r);
                        runs[r as usize].count += 1;
                        runs[r as usize].start -= runs[r as usize].len;
                        m_id = Some(r as usize);
                    }
                }
            } else if let Some(r) = right {
                let l = m_id.unwrap();
                if runs[r as usize].tok == tm {
                    runs[l].count += runs[r as usize].count;
                    unlink!(r);
                }
            }
            if m_id.is_none() {
                let id = runs.len();
                runs.push(MergeRun {
                    tok: tm,
                    start: m_start,
                    len: m_len,
                    count: 1,
                    next: right.unwrap_or(NONE),
                    prev: left.unwrap_or(NONE),
                });
                if let Some(l) = left {
                    runs[l as usize].next = id as u32;
                    dirty!(l, FLAG_BND);
                }
                if let Some(r) = right {
                    runs[r as usize].prev = id as u32;
                }
                if left.is_none() {
                    head = id as u32;
                }
                dirty!(id, FLAG_INT | FLAG_BND);
                m_id = Some(id);
            }

            // Sweep: if the run still has at least two segments, check
            // whether the rest of the run can collapse pairwise in one go.
            // That is valid iff every pair created along the way has strictly
            // higher rank than tm: the boundary pair to the left, the pair
            // between the merged run and x, and the merged run's own internal
            // pair. Pairs anywhere else are untouched, and equal-rank pairs
            // elsewhere commute with these merges, so the result is identical
            // to merging one pair at a time.
            if x_alive && runs[x].count >= 2 {
                let m = m_id.unwrap();
                let t = runs[x].tok;
                let r3 = run_pair_rank(
                    ranks,
                    &mut cache,
                    piece,
                    tm,
                    t,
                    runs[m].last_start() as usize,
                    runs[x].start as usize + runs[x].len as usize,
                );
                let mp = runs[m].prev;
                let rl_ok = mp == NONE || {
                    let p = runs[mp as usize];
                    run_pair_rank(
                        ranks,
                        &mut cache,
                        piece,
                        p.tok,
                        tm,
                        p.last_start() as usize,
                        runs[m].start as usize + runs[m].len as usize,
                    ) > tm
                };
                let r4_ok = {
                    let key = ((tm as u64) << 32) | tm as u64;
                    let r4 = if let Some(r) = cache.get(key) {
                        r
                    } else {
                        let s = runs[m].start as usize;
                        let l = runs[m].len as usize;
                        let mut bytes = Vec::with_capacity(2 * l);
                        bytes.extend_from_slice(&piece[s..s + l]);
                        bytes.extend_from_slice(&piece[s..s + l]);
                        let r = ranks.get(&bytes).copied().unwrap_or(Rank::MAX);
                        cache.insert(key, r);
                        r
                    };
                    r4 > tm
                };
                if r3 > tm && rl_ok && r4_ok {
                    let k = runs[x].count / 2;
                    touch_full!(m);
                    runs[m].count += k;
                    touch_full!(x);
                    runs[x].count -= 2 * k;
                    runs[x].start += 2 * k * x_len;
                    if runs[x].count == 0 {
                        let b2 = runs[x].next;
                        unlink!(x);
                        if b2 != NONE && runs[b2 as usize].tok == tm {
                            touch_full!(m);
                            runs[m].count += runs[b2 as usize].count;
                            unlink!(b2);
                        }
                    }
                }
            }
        }

        // Recompute the pairs of every run that changed.
        for e in touched.drain(..) {
            let x = (e & RUN_MASK) as usize;
            if runs[x].count == 0 {
                continue; // dead run; its side entries were cleared
            }
            if e & FLAG_INT != 0 {
                update_internal!(heap, x);
            }
            if e & FLAG_BND != 0 {
                update_boundary!(heap, x);
            }
        }
    }

    (runs, head)
}

fn _byte_pair_merge_runs(ranks: &HashMap<Vec<u8>, Rank>, piece: &[u8]) -> Vec<(usize, Rank)> {
    let (runs, mut r) = _byte_pair_merge_runs_core(ranks, piece);
    // Expand the runs back into (start, rank) parts.
    let mut parts = Vec::new();
    while r != RUN_MERGE_NONE {
        let run = runs[r as usize];
        let mut s = run.start;
        for _ in 0..run.count {
            parts.push((s as usize, Rank::MAX));
            s += run.len;
        }
        r = run.next;
    }
    parts.push((piece.len(), Rank::MAX));
    parts
}

fn _byte_pair_encode_runs(ranks: &HashMap<Vec<u8>, Rank>, piece: &[u8]) -> Vec<Rank> {
    let (runs, mut r) = _byte_pair_merge_runs_core(ranks, piece);
    // Expand the runs directly into token ids.
    let mut tokens = Vec::new();
    while r != RUN_MERGE_NONE {
        let run = runs[r as usize];
        if run.tok != Rank::MAX {
            tokens.resize(tokens.len() + run.count as usize, run.tok);
        } else {
            // Single bytes missing from the vocab: look them up one by one,
            // which panics exactly like the linear merge's final lookup.
            let mut s = run.start as usize;
            for _ in 0..run.count {
                tokens.push(ranks[&piece[s..s + run.len as usize]]);
                s += run.len as usize;
            }
        }
        r = run.next;
    }
    tokens
}

fn _byte_pair_merge(ranks: &HashMap<Vec<u8>, Rank>, piece: &[u8]) -> Vec<(usize, Rank)> {
    // The simple merge is fastest for small pieces; the run-based merge wins
    // once pieces get large (long unseparated strings). Both produce exactly
    // the same splits.
    if piece.len() <= 128 || piece.len() > RUN_MERGE_MAX_PIECE {
        _byte_pair_merge_linear(ranks, piece)
    } else {
        _byte_pair_merge_runs(ranks, piece)
    }
}

pub fn byte_pair_encode(piece: &[u8], ranks: &HashMap<Vec<u8>, Rank>) -> Vec<Rank> {
    if piece.len() == 1 {
        return vec![ranks[piece]];
    }
    if piece.len() <= 128 || piece.len() > RUN_MERGE_MAX_PIECE {
        _byte_pair_merge_linear(ranks, piece)
            .windows(2)
            .map(|part| ranks[&piece[part[0].0..part[1].0]])
            .collect()
    } else {
        _byte_pair_encode_runs(ranks, piece)
    }
}

pub fn byte_pair_split<'a>(piece: &'a [u8], ranks: &HashMap<Vec<u8>, Rank>) -> Vec<&'a [u8]> {
    assert!(piece.len() > 1);
    _byte_pair_merge(ranks, piece)
        .windows(2)
        .map(|part| &piece[part[0].0..part[1].0])
        .collect()
}

// Various performance notes:
//
// Regex
// =====
// Most of the time is spent in regex. The easiest way to speed this up is by using less fancy
// regex features. For instance, using a regex parse-able by `regex` crate is 3x faster than
// the usual regex we use.
//
// However, given that we're using a regex parse-able by `regex`, there isn't much difference
// between using the `regex` crate and using the `fancy_regex` crate.
//
// There is an important interaction between threading, `regex` and `fancy_regex`.
// When using `fancy_regex`, we hit `regex.find_at`. It turns out that this causes contention on
// some mutable scratch space inside of `regex`. This absolutely kills performance. When using plain
// old `regex`, we don't hit this, because `find_iter` has a different code path.
// Related: https://github.com/rust-lang/regex/blob/master/PERFORMANCE.md
// Anyway, the way we get around this is with having a (mostly) thread local clone of the regex for
// each thread.
//
// Threading
// =========
// I tried using `rayon`. It wasn't really faster than using Python threads and releasing the GIL.
// So goodbye `rayon`! Let thread count etc be in control of our Python users.
//
// Caching
// =======
// The reference tokeniser has an lru cache over the equivalent of `byte_pair_encode`.
// Originally, we had one too! Without it, we were only vaguely faster than Python.
// I used an RWLock to protect the cache. This didn't seem to hurt single threaded performance
// noticeably, but it did affect multi-threaded performance. Weirdly, it seemed to affect
// multi-threaded performance even when I only had readers (maybed I messed something up?).
// Anyway, I realised that we could get rid of the cache, if we treat the set of tokens as a cache!
// These are exactly the set or merges that are likely to be hot. And now we don't have to think
// about interior mutability, memory use, or cloning.
//
// Hashing
// =======
// We use FxHashMap instead of the standard HashMap. This is maybe like a 5-10% win?
// The current implementation ends up doing a lot of hashing of bytes. In theory, this could be made
// to be hashing of two-tuples of ints, which looks like it may also be a couple percent faster.

struct FakeThreadId(NonZeroU64);

fn hash_current_thread() -> usize {
    // It's easier to use unsafe than to use nightly. Rust has this nice u64 thread id counter
    // that works great for our use case of avoiding collisions in our array. Unfortunately,
    // it's private. However, there are only so many ways you can layout a u64, so just transmute
    // https://github.com/rust-lang/rust/issues/67939
    const _: [u8; 8] = [0; std::mem::size_of::<std::thread::ThreadId>()];
    const _: [u8; 8] = [0; std::mem::size_of::<FakeThreadId>()];
    let x = unsafe {
        std::mem::transmute::<std::thread::ThreadId, FakeThreadId>(thread::current().id()).0
    };
    u64::from(x) as usize
}

#[derive(Debug, Clone)]
pub struct DecodeKeyError {
    pub token: Rank,
}

impl std::fmt::Display for DecodeKeyError {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        write!(f, "Invalid token for decoding: {}", self.token)
    }
}

impl std::error::Error for DecodeKeyError {}

#[derive(Debug, Clone)]
pub struct DecodeError {
    pub message: String,
}

impl std::fmt::Display for DecodeError {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        write!(f, "Could not decode tokens: {}", self.message)
    }
}

impl std::error::Error for DecodeError {}

#[derive(Debug, Clone)]
pub struct EncodeError {
    pub message: String,
}

impl std::fmt::Display for EncodeError {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        write!(f, "Could not encode string: {}", self.message)
    }
}

impl std::error::Error for EncodeError {}

const MAX_NUM_THREADS: usize = 128;

#[cfg_attr(feature = "python", pyclass(frozen))]
#[derive(Clone)]
pub struct CoreBPE {
    encoder: HashMap<Vec<u8>, Rank>,
    special_tokens_encoder: HashMap<String, Rank>,
    decoder: HashMap<Rank, Vec<u8>>,
    special_tokens_decoder: HashMap<Rank, Vec<u8>>,
    regex_tls: Vec<Regex>,
    special_regex_tls: Vec<Regex>,
    sorted_token_bytes: Vec<Vec<u8>>,
}

impl CoreBPE {
    fn _get_tl_regex(&self) -> &Regex {
        // See performance notes above for what this is about
        // It's also a little janky, please make a better version of it!
        // However, it's nice that this doesn't leak memory to short-lived threads
        &self.regex_tls[hash_current_thread() % MAX_NUM_THREADS]
    }

    fn _get_tl_special_regex(&self) -> &Regex {
        &self.special_regex_tls[hash_current_thread() % MAX_NUM_THREADS]
    }

    /// Decodes tokens into a list of bytes.
    ///
    /// The bytes are not gauranteed to be a valid utf-8 string.
    fn decode_bytes(&self, tokens: &[Rank]) -> Result<Vec<u8>, DecodeKeyError> {
        let mut ret = Vec::with_capacity(tokens.len() * 2);
        for &token in tokens {
            let token_bytes = match self.decoder.get(&token) {
                Some(bytes) => bytes,
                None => self
                    .special_tokens_decoder
                    .get(&token)
                    .ok_or(DecodeKeyError { token })?,
            };
            ret.extend(token_bytes);
        }
        Ok(ret)
    }

    pub fn encode_ordinary(&self, text: &str) -> Vec<Rank> {
        // This is the core of the encoding logic; the other functions in here
        // just make things complicated :-)
        let regex = self._get_tl_regex();
        let mut ret = vec![];
        for mat in regex.find_iter(text) {
            let piece = mat.unwrap().as_str().as_bytes();
            match self.encoder.get(piece) {
                Some(token) => ret.push(*token),
                None => ret.extend(&byte_pair_encode(piece, &self.encoder)),
            }
        }
        ret
    }

    pub fn encode(
        &self,
        text: &str,
        allowed_special: &HashSet<&str>,
    ) -> Result<(Vec<Rank>, usize), EncodeError> {
        let special_regex = self._get_tl_special_regex();
        let regex = self._get_tl_regex();
        let mut ret = vec![];

        let mut start = 0;
        let mut last_piece_token_len = 0;
        loop {
            let mut next_special;
            let mut start_find = start;
            loop {
                // Find the next allowed special token, if any
                next_special = special_regex.find_from_pos(text, start_find).unwrap();
                match next_special {
                    Some(m) => {
                        if allowed_special.contains(&text[m.start()..m.end()]) {
                            break;
                        }
                        start_find = m.start() + 1;
                    }
                    None => break,
                }
            }
            let end = next_special.map_or(text.len(), |m| m.start());

            // Okay, here we go, compare this logic to encode_ordinary
            for mat_res in regex.find_iter(&text[start..end]) {
                let mat = match mat_res {
                    Ok(m) => m,
                    Err(e) => {
                        return Err(EncodeError {
                            message: format!("Regex error while tokenizing: {e}"),
                        });
                    }
                };

                let piece = mat.as_str().as_bytes();
                if let Some(token) = self.encoder.get(piece) {
                    last_piece_token_len = 1;
                    ret.push(*token);
                    continue;
                }
                let tokens = byte_pair_encode(piece, &self.encoder);
                last_piece_token_len = tokens.len();
                ret.extend(&tokens);
            }

            match next_special {
                // And here we push the special token
                Some(m) => {
                    let piece = m.as_str();
                    let token = self.special_tokens_encoder[piece];
                    ret.push(token);
                    start = m.end();
                    last_piece_token_len = 0;
                }
                None => break,
            }
        }

        // last_piece_token_len is how many tokens came from the last regex split. This is used
        // for determining unstable tokens, since you can't merge across (stable) regex splits
        Ok((ret, last_piece_token_len))
    }

    fn _increase_last_piece_token_len(
        &self,
        tokens: Vec<Rank>,
        mut last_piece_token_len: usize,
    ) -> (Vec<Rank>, usize) {
        // Unfortunately, the locations where our regex splits can be unstable.
        // For the purposes of determining unstable tokens, unstable regex splitting
        // is only a problem if a split that was present disappears, since this can
        // lead to merging of tokens otherwise thought to be stable.
        // cl100k_base makes our life hard by including the \s*[\r\n]+
        // pattern. This can e.g. cause "\n" + " " to become "\n \n".
        // Here is a quick and dirty fix:
        {
            let token_is_all_space = |token| {
                self.decoder
                    .get(token)
                    .map(|token_bytes| {
                        token_bytes
                            .iter()
                            .rev()
                            .all(|&b| [b' ', b'\n', b'\t'].contains(&b))
                    })
                    .unwrap_or(false)
            };
            if last_piece_token_len > 0
                && token_is_all_space(&tokens[tokens.len() - last_piece_token_len])
            {
                while (last_piece_token_len < tokens.len())
                    && token_is_all_space(&tokens[tokens.len() - last_piece_token_len - 1])
                {
                    last_piece_token_len += 1;
                }
            }
        }
        debug_assert!(last_piece_token_len <= tokens.len());

        (tokens, last_piece_token_len)
    }

    pub fn _encode_unstable_native(
        &self,
        text: &str,
        allowed_special: &HashSet<&str>,
    ) -> (Vec<Rank>, HashSet<Vec<Rank>>) {
        let (tokens, last_piece_token_len) = self.encode(text, allowed_special).unwrap();
        if last_piece_token_len == 0 {
            // If last_piece_token_len is zero, the last token was a special token and we have
            // no unstable bytes
            return (tokens, HashSet::new());
        }
        let (mut tokens, last_piece_token_len) =
            self._increase_last_piece_token_len(tokens, last_piece_token_len);

        let unstable_bytes = self
            .decode_bytes(&tokens[tokens.len() - last_piece_token_len..])
            .unwrap();
        tokens.truncate(tokens.len() - last_piece_token_len);

        // TODO: we should try harder to find additional stable tokens
        // This would reduce the amount of retokenising when determining completions
        // Refer to the logic in an older version of this file

        let mut completions = HashSet::new();
        if unstable_bytes.is_empty() {
            return (tokens, completions);
        }

        // This is the easy bit. Just find all single tokens that start with unstable_bytes
        // (including tokens that exactly match unstable_bytes)
        // Separating this from the loop below helps with performance in a common case.
        let mut point = self
            .sorted_token_bytes
            .partition_point(|x| x.as_slice() < unstable_bytes.as_slice());
        while point < self.sorted_token_bytes.len()
            && self.sorted_token_bytes[point].starts_with(&unstable_bytes)
        {
            completions.insert(vec![
                self.encoder[self.sorted_token_bytes[point].as_slice()],
            ]);
            point += 1;
        }

        // Now apply even more brute force. At every (other) possible position for the straddling
        // token, concatenate additional bytes from that token (if any) to unstable_bytes,
        // and retokenise the whole thing and see what we get.
        for i in 1..unstable_bytes.len() {
            let prefix = &unstable_bytes[..i];
            let suffix = &unstable_bytes[i..];
            let mut point = self
                .sorted_token_bytes
                .partition_point(|x| x.as_slice() < suffix);
            // TODO: Perf optimisation if suffix starts with " "?
            while point < self.sorted_token_bytes.len()
                && self.sorted_token_bytes[point].starts_with(suffix)
            {
                let possibility = [prefix, self.sorted_token_bytes[point].as_slice()].concat();
                let encoded = match std::str::from_utf8(&possibility) {
                    // Morally, this is byte_pair_encode(&possibility, &self.encoder)
                    // But we might have introduced a regex split which would prevent merges.
                    // (particularly possible in the presence of unstable regex splits)
                    // So convert to UTF-8 and do regex splitting.
                    // E.g. with cl100k_base "  !" gets split to " " + " !",
                    // but byte_pair_encode("  !") != byte_pair_encode(" ")
                    Ok(s) => self.encode_ordinary(s),

                    // Technically, whether or not this arm is correct depends on whether there
                    // would be a regex split before the UTF-8 truncation point.
                    // Probably niche enough that no one will ever notice (after all, people didn't
                    // notice all the big holes in the previous unstable token implementation)
                    Err(_) => byte_pair_encode(&possibility, &self.encoder),
                    // Something like the following is intriguing but incorrect:
                    // Err(e) => self.encode_ordinary(unsafe {
                    //     std::str::from_utf8_unchecked(&possibility[..e.valid_up_to()])
                    // }),
                };
                let mut seq = Vec::new();
                let mut seq_len = 0;
                for token in encoded {
                    seq.push(token);
                    seq_len += self.decoder[&token].len();
                    if seq_len >= unstable_bytes.len() {
                        break;
                    }
                }
                completions.insert(seq);
                point += 1;
            }
        }

        // This is also not straightforward. While we generally assume that regex splits are stable,
        // unfortunately, they are not. That is, if adding bytes were to make a split appear in
        // unstable_bytes, this could make tokens possible which our logic would otherwise think
        // would be merged.
        // For example, with gpt2, the use of \s+(?!\S) means that "\n\n" could
        // develop a split, e.g. "\n\n0" splits into "\n"+"\n"+"0", making "\n" a possible token.
        // Here is a quick and dirty fix:
        // This isn't right if we ever remove \s+(?!\S)
        if unstable_bytes.len() > 1 {
            let last_decoded = bstr::decode_last_utf8(unstable_bytes.as_slice());
            if unstable_bytes.len() - last_decoded.1 > 0
                && last_decoded.0.is_some_and(|c| c.is_whitespace())
            {
                let mut reencoded = byte_pair_encode(
                    &unstable_bytes[..unstable_bytes.len() - last_decoded.1],
                    &self.encoder,
                );
                reencoded.extend(byte_pair_encode(
                    &unstable_bytes[unstable_bytes.len() - last_decoded.1..],
                    &self.encoder,
                ));
                completions.insert(reencoded);
            }
        }

        (tokens, completions)
    }

    pub fn new<E, SE, NSE>(
        encoder: E,
        special_tokens_encoder: SE,
        pattern: &str,
    ) -> Result<Self, Box<dyn std::error::Error + Send + Sync>>
    where
        E: IntoIterator<Item = (Vec<u8>, Rank)>,
        SE: IntoIterator<Item = (String, Rank)>,
        NSE: IntoIterator<Item = (String, (Rank, Rank))>,
    {
        Self::new_internal(
            HashMap::from_iter(encoder),
            HashMap::from_iter(special_tokens_encoder),
            pattern,
        )
    }

    fn new_internal(
        encoder: HashMap<Vec<u8>, Rank>,
        special_tokens_encoder: HashMap<String, Rank>,
        pattern: &str,
    ) -> Result<Self, Box<dyn std::error::Error + Send + Sync>> {
        let regex = Regex::new(pattern)?;

        let special_regex = {
            let parts = special_tokens_encoder
                .keys()
                .map(|s| fancy_regex::escape(s))
                .collect::<Vec<_>>();
            Regex::new(&parts.join("|"))?
        };

        let decoder: HashMap<Rank, Vec<u8>> =
            encoder.iter().map(|(k, v)| (*v, k.clone())).collect();

        assert!(
            encoder.len() == decoder.len(),
            "Encoder and decoder must be of equal length. Encoder length: {}, decoder length: {}.\nMaybe you had duplicate token indices in your encoder?",
            encoder.len(),
            decoder.len()
        );

        let special_tokens_decoder: HashMap<Rank, Vec<u8>> = special_tokens_encoder
            .iter()
            .map(|(k, v)| (*v, k.as_bytes().to_vec()))
            .collect();

        // Clone because I don't know how to tell Rust I'm not going to change the map
        let mut sorted_token_bytes: Vec<Vec<u8>> = encoder.keys().cloned().collect();
        sorted_token_bytes.sort();

        Ok(Self {
            encoder,
            special_tokens_encoder,
            decoder,
            special_tokens_decoder,
            regex_tls: (0..MAX_NUM_THREADS).map(|_| regex.clone()).collect(),
            special_regex_tls: (0..MAX_NUM_THREADS)
                .map(|_| special_regex.clone())
                .collect(),
            sorted_token_bytes,
        })
    }

    pub fn special_tokens(&self) -> HashSet<&str> {
        self.special_tokens_encoder
            .keys()
            .map(|s| s.as_str())
            .collect()
    }

    pub fn encode_with_special_tokens(&self, text: &str) -> Vec<Rank> {
        let allowed_special = self.special_tokens();
        self.encode(text, &allowed_special).unwrap().0
    }
}

#[cfg(test)]
mod tests {
    use fancy_regex::Regex;
    use rustc_hash::FxHashMap as HashMap;

    use crate::{Rank, byte_pair_split};

    fn setup_ranks() -> HashMap<Vec<u8>, Rank> {
        HashMap::from_iter([(b"ab".to_vec(), 0), (b"cd".to_vec(), 1)])
    }

    #[test]
    fn test_simple_characters() {
        let ranks = setup_ranks();
        let res = byte_pair_split(b"abcd", &ranks);
        assert_eq!(res, vec![b"ab", b"cd"]);
    }

    #[test]
    fn test_repeated_characters() {
        let ranks = setup_ranks();
        let res = byte_pair_split(b"abab", &ranks);
        assert_eq!(res, vec![b"ab", b"ab"]);
    }

    // Simple deterministic PRNG (no extra dev-dependencies).
    struct XorShift(u64);
    impl XorShift {
        fn next(&mut self) -> u64 {
            let mut x = self.0;
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            self.0 = x;
            x
        }
    }

    // The run-based merge must produce exactly the same splits as the linear
    // merge, for any vocab (including renumbered ranks and missing single
    // bytes) and any piece.
    #[test]
    fn test_runs_merge_matches_linear() {
        for case in 0..20000u64 {
            let mut rng = XorShift(0x9e3779b97f4a7c15u64.wrapping_add(case));
            let alpha = 1 + (rng.next() % 6) as u8; // 1..=6 distinct bytes
            let ntok = 1 + rng.next() % 120;
            // Ranks in shuffled (non-training) order.
            let mut order: Vec<Rank> = (0..ntok as Rank).collect();
            for i in (1..order.len()).rev() {
                let j = (rng.next() % (i as u64 + 1)) as usize;
                order.swap(i, j);
            }
            let mut vocab: HashMap<Vec<u8>, Rank> = HashMap::default();
            for t in 0..ntok {
                let len = 1 + rng.next() % 5;
                let s: Vec<u8> = (0..len)
                    .map(|_| b'a' + (rng.next() % alpha as u64) as u8)
                    .collect();
                vocab.entry(s).or_insert(order[t as usize]);
            }
            let plen = (2 + rng.next() % 600) as usize;
            let piece: Vec<u8> = match case % 4 {
                0 => (0..plen)
                    .map(|_| b'a' + (rng.next() % alpha as u64) as u8)
                    .collect(),
                1 => vec![b'a' + (rng.next() % alpha as u64) as u8; plen],
                2 => {
                    let patlen = 1 + (rng.next() % 7) as usize;
                    let pat: Vec<u8> = (0..patlen)
                        .map(|_| b'a' + (rng.next() % alpha as u64) as u8)
                        .collect();
                    (0..plen).map(|i| pat[i % pat.len()]).collect()
                }
                _ => {
                    // runs of random lengths
                    let mut v = Vec::new();
                    while v.len() < plen {
                        let b = b'a' + (rng.next() % alpha as u64) as u8;
                        let run = 1 + (rng.next() % 8) as usize;
                        v.extend(std::iter::repeat(b).take(run));
                    }
                    v.truncate(plen);
                    v
                }
            };
            let a = crate::_byte_pair_merge_linear(&vocab, &piece);
            let b = crate::_byte_pair_merge_runs(&vocab, &piece);
            let sa: Vec<usize> = a.iter().map(|p| p.0).collect();
            let sb: Vec<usize> = b.iter().map(|p| p.0).collect();
            assert_eq!(sa, sb, "case {case}: piece {piece:?} vocab {vocab:?}");
            // Token ids must match as well (when they exist in the vocab).
            let encode = |parts: &[(usize, Rank)]| -> Vec<Option<Rank>> {
                parts
                    .windows(2)
                    .map(|w| vocab.get(&piece[w[0].0..w[1].0]).copied())
                    .collect()
            };
            assert_eq!(encode(&a), encode(&b), "case {case}: tokens");
        }
    }
}
