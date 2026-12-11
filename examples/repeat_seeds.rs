//! Seed lookup on a repeat-rich synthetic reference.
//!
//! Builds a q-gram index over a reference that contains an interspersed repeat
//! family and some tandem repeats, then collects exact seed matches for reads
//! drawn from unique sequence and from repeat-rich sequence.
//!
//! cargo run --release --example repeat_seeds

use bio::alphabets::{dna, Alphabet};
use bio::data_structures::qgram_index::QGramIndex;
use std::time::Instant;

struct Rng(u64);
impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
    fn below(&mut self, n: usize) -> usize {
        (self.next() % n as u64) as usize
    }
    fn base(&mut self) -> u8 {
        b"ACGT"[self.below(4)]
    }
}

fn mutate(rng: &mut Rng, s: &[u8], per_mille: usize) -> Vec<u8> {
    s.iter()
        .map(|&c| if rng.below(1000) < per_mille { rng.base() } else { c })
        .collect()
}

fn main() {
    let mut rng = Rng(0x9e3779b97f4a7c15);
    let unique_len = 1_000_000;
    let mut reference: Vec<u8> = (0..unique_len).map(|_| rng.base()).collect();
    // repeat-rich half: copies of one 300 bp element separated by short spacers
    let consensus: Vec<u8> = (0..300).map(|_| rng.base()).collect();
    let repeat_start = reference.len();
    for _ in 0..1500 {
        let copy = mutate(&mut rng, &consensus, 20);
        reference.extend_from_slice(&copy);
        for _ in 0..rng.below(400) {
            let b = rng.base();
            reference.push(b);
        }
    }
    let q = 11;
    let t = Instant::now();
    let index = QGramIndex::new(q, &reference, &Alphabet::new(b"ACGT"));
    println!("reference {} bp, index built in {:.1} ms", reference.len(), t.elapsed().as_secs_f64() * 1e3);

    for (label, lo, hi) in [("unique", 0, unique_len), ("repeat", repeat_start, reference.len())] {
        let reads: Vec<Vec<u8>> = (0..100)
            .map(|_| {
                let s = lo + rng.below(hi - lo - 2000);
                mutate(&mut rng, &reference[s..s + 2000], 10)
            })
            .collect();
        let t = Instant::now();
        let mut n = 0;
        for r in &reads {
            n += index.exact_matches(r).len();
        }
        let ms = t.elapsed().as_secs_f64() * 1e3;
        println!("{label:>7} reads: 100 x 2000 bp, {n} exact matches, {ms:.1} ms ({:.3} ms/read)", ms / 100.0);
    }

    // the same reference with the repeat copies soft-masked (lowercase), as
    // delivered by a repeat masker, indexed case-sensitively
    let mut masked = reference.clone();
    masked[repeat_start..].make_ascii_lowercase();
    let t = Instant::now();
    let soft = QGramIndex::new(8, &masked, &dna::alphabet());
    let read = masked[repeat_start + 5000..repeat_start + 7000].to_vec();
    let n = soft.exact_matches(&read).len();
    println!("soft-masked reference, q=8: index built in {:.1} ms, {n} exact matches for one masked read", t.elapsed().as_secs_f64() * 1e3);
}
