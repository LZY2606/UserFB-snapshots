//! Robustness and compatibility tests for the one-shot decode API and the C
//! entry points: corrupt input must produce `DecodeError` / 0 (never a panic
//! or an abort), valid records must decode byte-identically, and repeated
//! mixed decoding on one thread must not leak state between records.

use density_rs::algorithms::chameleon::chameleon::Chameleon;
use density_rs::algorithms::cheetah::cheetah::Cheetah;
use density_rs::algorithms::lion::lion::Lion;
use density_rs::codec::codec::Codec;
use density_rs::errors::decode_error::DecodeError;

const SAMPLES_DIR: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/samples");

fn one_shot(algo: usize, input: &[u8], output: &mut [u8]) -> Result<usize, DecodeError> {
    match algo {
        0 => Chameleon::decode(input, output),
        1 => Cheetah::decode(input, output),
        _ => Lion::decode(input, output),
    }
}

fn encode(algo: usize, input: &[u8]) -> Vec<u8> {
    let mut out = vec![0u8; Lion::safe_encode_buffer_size(input.len()) + Chameleon::safe_encode_buffer_size(input.len()) + 64];
    let n = match algo {
        0 => Chameleon::encode(input, &mut out).unwrap(),
        1 => Cheetah::encode(input, &mut out).unwrap(),
        _ => Lion::encode(input, &mut out).unwrap(),
    };
    out.truncate(n);
    out
}

fn c_decode(algo: usize, input: &[u8], out_len: usize) -> (usize, Vec<u8>) {
    let mut out = vec![0u8; out_len];
    let n = match algo {
        0 => unsafe { Chameleon::chameleon_decode(input.as_ptr(), input.len(), out.as_mut_ptr(), out.len()) },
        1 => unsafe { Cheetah::cheetah_decode(input.as_ptr(), input.len(), out.as_mut_ptr(), out.len()) },
        _ => unsafe { Lion::lion_decode(input.as_ptr(), input.len(), out.as_mut_ptr(), out.len()) },
    };
    (n, out)
}

fn sample(name: &str) -> Vec<u8> {
    std::fs::read(format!("{SAMPLES_DIR}/{name}")).unwrap()
}

#[test]
fn stored_good_samples_decode() {
    // (file, algo, recorded output size, expected decoded size)
    for (file, algo, cap, expect) in [
        ("order_ok.chameleon", 0usize, 900usize, 900usize),
        ("session_ok.cheetah", 1, 1500, 1500),
        ("half_record.cheetah", 1, 800, 327),
    ] {
        let data = sample(file);
        let mut out = vec![0u8; cap];
        let n = one_shot(algo, &data, &mut out).unwrap();
        assert_eq!(n, expect, "{file}");
    }
}

#[test]
fn stored_bad_samples_error_not_panic() {
    for (file, algo, cap) in [
        ("cut_at_signature.chameleon", 0usize, 700usize),
        ("short_target.cheetah", 1, 1997),
        ("trailing_bytes.lion", 2, 1200),
        ("flipped_header.lion", 2, 333),
    ] {
        let data = sample(file);
        let mut out = vec![0u8; cap];
        assert!(one_shot(algo, &data, &mut out).is_err(), "{file} must return DecodeError");
        let (n, _) = c_decode(algo, &data, cap);
        assert_eq!(n, 0, "{file} C entry must return 0");
    }
}

#[test]
fn c_entry_points_roundtrip() {
    let data: Vec<u8> = (0..5000).map(|i| (i * 7 % 251) as u8).collect();
    for algo in 0..3 {
        let enc = encode(algo, &data);
        let (n, out) = c_decode(algo, &enc, data.len());
        assert_eq!(n, data.len());
        assert_eq!(&out[..n], &data[..]);
    }
}

#[test]
fn roundtrip_various_shapes_and_sizes() {
    let mut x: u64 = 0x9E3779B97F4A7C15;
    let mut rnd = move || {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        x
    };
    let mut shapes: Vec<Vec<u8>> = vec![];
    for len in [0usize, 1, 2, 3, 4, 5, 7, 8, 9, 16, 17, 63, 64, 65, 85, 128, 255, 256, 963, 4096, 65536, 300_000] {
        let mut text = vec![];
        while text.len() < len {
            text.extend_from_slice(format!("{{\"id\":{},\"v\":{}}}", rnd() % 1000, rnd() % 900).as_bytes());
        }
        text.truncate(len);
        shapes.push(text);
        shapes.push((0..len).map(|_| rnd() as u8).collect());
        shapes.push(vec![0u8; len]);
        shapes.push((0..len).map(|j| (j % 13) as u8).collect());
    }
    for algo in 0..3 {
        for data in &shapes {
            let enc = encode(algo, data);
            let mut out = vec![0u8; data.len()];
            let n = one_shot(algo, &enc, &mut out).unwrap();
            assert_eq!(n, data.len(), "algo {algo} len {}", data.len());
            assert_eq!(&out[..n], &data[..], "algo {algo} len {}", data.len());
        }
    }
}

#[test]
fn corrupt_inputs_error_not_panic() {
    let mut x: u64 = 0x2545F4914F6CDD1D;
    let mut rnd = move || {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        x
    };
    let base: Vec<u8> = (0..2048).map(|i| ((i / 7) % 23) as u8).collect();
    for algo in 0..3 {
        let enc = encode(algo, &base);
        // every truncation length
        for cut in 0..enc.len() {
            let mut out = vec![0u8; base.len()];
            let _ = one_shot(algo, &enc[..cut], &mut out); // must not panic
        }
        // single-byte corruptions at sampled positions
        for _ in 0..300 {
            let mut bad = enc.clone();
            let pos = (rnd() % bad.len() as u64) as usize;
            bad[pos] ^= rnd() as u8;
            let mut out = vec![0u8; base.len()];
            let _ = one_shot(algo, &bad, &mut out); // must not panic
        }
        // output buffers of every smaller size
        for short in 0..base.len() {
            let mut out = vec![0u8; short];
            let _ = one_shot(algo, &enc, &mut out); // must not panic
        }
    }
}

#[test]
fn consecutive_decodes_do_not_leak_state() {
    let records: Vec<Vec<u8>> = (0..30)
        .map(|i| {
            let mut s = String::new();
            while s.len() < 300 + i * 37 {
                s.push_str(&format!("record-{i} payload {}\n", i * 31 % 7));
            }
            s.into_bytes()
        })
        .collect();
    for algo in 0..3 {
        let encs: Vec<Vec<u8>> = records.iter().map(|r| encode(algo, r)).collect();
        let mut bad = encs[3].clone();
        bad[0] ^= 0xFF;
        let isolated: Vec<Vec<u8>> = encs
            .iter()
            .map(|e| {
                let mut out = vec![0u8; 8192];
                let n = one_shot(algo, e, &mut out).unwrap();
                out.truncate(n);
                out
            })
            .collect();
        // good and bad records interleaved, repeatedly
        for _ in 0..3 {
            for (e, expect) in encs.iter().zip(&isolated) {
                let mut out = vec![0u8; 8192];
                let n = one_shot(algo, e, &mut out).unwrap();
                assert_eq!(&out[..n], &expect[..], "decode leaked state");
                let mut bad_out = vec![0u8; 8192];
                let _ = one_shot(algo, &bad, &mut bad_out); // corrupt record in between
            }
        }
    }
}

#[test]
fn decode_after_error_still_works() {
    let data = b"some valid payload, some valid payload, some valid payload".repeat(20);
    for algo in 0..3 {
        let enc = encode(algo, &data);
        let mut out = vec![0u8; data.len()];
        // truncated input errors out
        assert!(one_shot(algo, &enc[..enc.len() / 2], &mut out).is_err());
        // the very next decode on the same thread is unaffected
        let n = one_shot(algo, &enc, &mut out).unwrap();
        assert_eq!(&out[..n], &data[..]);
    }
}
