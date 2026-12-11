//! Index a soft-masked reference with N runs using the N-aware DNA alphabet.
//!
//! cargo run --release --example soft_masked

use bio::alphabets::dna;
use bio::data_structures::qgram_index::QGramIndex;

fn main() {
    let reference = b"ACGTNNNNNacgtnACGGTCAGTTTGACCATnnnnGGCATTACGT".to_vec();
    let index = QGramIndex::new(4, &reference, &dna::n_alphabet());
    let hits = index.exact_matches(b"GGTCAGTTTGA");
    println!("{} exact matches", hits.len());
}
