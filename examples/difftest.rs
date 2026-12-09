//! Differential test harness. The SAME source is built against the original
//! library (git worktree of the initial commit) and against the modified
//! library. Outputs are compared with scripts/diffcheck.py, which enforces:
//!   - `enc` lines are byte-identical (encoding must not change)
//!   - original `ok`   -> modified `ok` with the same size and content hash
//!   - original `PANIC`-> modified `err` (or `ok` with same result, never a panic)
//!   - original `err`  -> modified `err`
//! Roundtrips and repeat-decode determinism are asserted in-program.

use density_rs::algorithms::chameleon::chameleon::Chameleon;
use density_rs::algorithms::cheetah::cheetah::Cheetah;
use density_rs::algorithms::lion::lion::Lion;
use density_rs::codec::codec::Codec;
use std::panic::{catch_unwind, AssertUnwindSafe};

fn hash(data: &[u8]) -> u64 {
    let mut h = 0xcbf29ce484222325u64;
    for &b in data {
        h = (h ^ b as u64).wrapping_mul(0x100000001b3);
    }
    h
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

#[derive(Debug, PartialEq, Eq, Clone, Copy)]
enum Outcome {
    Ok(usize, u64),
    Err,
    Panic,
}

fn decode(algo: usize, input: &[u8], out_len: usize) -> Outcome {
    let mut out = vec![0u8; out_len];
    let r = catch_unwind(AssertUnwindSafe(|| match algo {
        0 => Chameleon::decode(input, &mut out),
        1 => Cheetah::decode(input, &mut out),
        _ => Lion::decode(input, &mut out),
    }));
    match r {
        Ok(Ok(n)) => Outcome::Ok(n, hash(&out[..n])),
        Ok(Err(_)) => Outcome::Err,
        Err(_) => Outcome::Panic,
    }
}

fn report(tag: &str, algo: usize, case: usize, r: &Outcome) {
    match r {
        Outcome::Ok(n, h) => println!("{tag} a{algo} c{case} ok {n} {h:016x}"),
        Outcome::Err => println!("{tag} a{algo} c{case} err"),
        Outcome::Panic => println!("{tag} a{algo} c{case} PANIC"),
    }
}

fn records() -> Vec<Vec<u8>> {
    let mut records: Vec<Vec<u8>> = vec![];
    let mut x: u64 = 0x243F6A8885A308D3;
    let mut rnd = move || {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        x
    };
    let sizes = [
        0usize, 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32, 63, 64, 65, 85, 86, 127, 128, 129, 255, 256, 257, 511, 512, 963, 4095, 4096, 65536, 300_000,
    ];
    for &len in &sizes {
        let mut s = vec![];
        while s.len() < len {
            s.extend_from_slice(format!("msg-{} payload {}\n", rnd() % 1000, rnd() % 7).as_bytes());
        }
        s.truncate(len);
        records.push(s);
        records.push((0..len).map(|_| rnd() as u8).collect());
        records.push(vec![0u8; len]);
        records.push((0..len).map(|j| (j % 13) as u8).collect());
    }
    records
}

fn main() {
    let records = records();
    let mut case = 0usize;
    for algo in 0..3usize {
        for rec in &records {
            let enc = encode(algo, rec);
            println!("enc a{algo} c{case} {} {:016x}", enc.len(), hash(&enc));

            // roundtrip
            let r = decode(algo, &enc, rec.len());
            report("dec", algo, case, &r);
            match r {
                Outcome::Ok(n, h) => {
                    assert_eq!(n, rec.len(), "roundtrip size a{algo} c{case}");
                    assert_eq!(h, hash(rec), "roundtrip content a{algo} c{case}");
                }
                _ => panic!("roundtrip failed a{algo} c{case}"),
            }

            // truncated inputs
            let n = enc.len();
            for cut in [0usize, 1, 2, 3, n / 4, n / 2, n.saturating_sub(1)] {
                if cut < n {
                    let r = decode(algo, &enc[..cut], rec.len());
                    report("cut", algo, case * 16 + cut.min(15), &r);
                }
            }
            // flipped bytes
            for (i, pos) in [0usize, 1, n / 2, n - 1].iter().enumerate() {
                if n > 0 {
                    let mut bad = enc.clone();
                    bad[*pos] ^= 0x5A;
                    let r = decode(algo, &bad, rec.len());
                    report("flip", algo, case * 16 + i, &r);
                }
            }
            // short output buffer
            if rec.len() > 3 {
                let r = decode(algo, &enc, rec.len() - 3);
                report("short", algo, case, &r);
            }
            // trailing garbage
            let mut trail = enc.clone();
            trail.extend_from_slice(&[0xAA; 7]);
            let r = decode(algo, &trail, rec.len() + 64);
            report("trail", algo, case, &r);

            case += 1;
        }
    }

    // Consecutive mixed decodes on one thread: every record must decode
    // exactly as it does in isolation, regardless of what ran before.
    for algo in 0..3usize {
        let good: Vec<Vec<u8>> = records.iter().take(40).map(|r| encode(algo, r)).collect();
        let mut bad = good[3].clone();
        if !bad.is_empty() {
            bad[0] ^= 0xFF;
        }
        let isolated: Vec<Outcome> = good.iter().map(|e| decode(algo, e, 8192)).collect();
        let bad_once = decode(algo, &bad, 8192);
        for round in 0..3 {
            for (i, e) in good.iter().enumerate() {
                let r = decode(algo, e, 8192);
                assert_eq!(r, isolated[i], "decode leaked state: algo {algo} record {i} round {round}");
                let b = decode(algo, &bad, 8192);
                assert_eq!(b, bad_once, "bad record decode not repeatable: algo {algo} round {round}");
            }
        }
        println!("state a{algo} consistent");
    }

    // C entry points: bad input must return 0, good input the decoded size.
    let enc = encode(0, &records[5]);
    let mut bad = enc.clone();
    bad.truncate(bad.len() / 2);
    let mut out = vec![0u8; 8192];
    let n = unsafe { Chameleon::chameleon_decode(bad.as_ptr(), bad.len(), out.as_mut_ptr(), out.len()) };
    println!("capi chameleon bad -> {n}");
    let n = unsafe { Chameleon::chameleon_decode(enc.as_ptr(), enc.len(), out.as_mut_ptr(), out.len()) };
    println!("capi chameleon good -> {n} {:016x}", hash(&out[..n]));
}
