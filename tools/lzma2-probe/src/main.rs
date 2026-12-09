//! Small driver used by scripts/compare_liblzma.py.
//!
//! lzma2-probe check FILE...       decode each file (raw LZMA2, or .xz by extension)
//!                                 and print `name<TAB>OK<TAB>len<TAB>fnv64` or `name<TAB>ERR<TAB>msg`
//! lzma2-probe bench REPS FILE...  decode every file REPS times and print the total output size
use std::io::BufReader;

fn fnv(d: &[u8]) -> u64 {
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    for &b in d {
        h ^= b as u64;
        h = h.wrapping_mul(0x0100_0000_01b3);
    }
    h
}

fn decode(data: &[u8], xz: bool) -> Result<Vec<u8>, String> {
    let mut out = Vec::new();
    let mut input = BufReader::new(data);
    let res = if xz {
        lzma_rs::xz_decompress(&mut input, &mut out)
    } else {
        lzma_rs::lzma2_decompress(&mut input, &mut out)
    };
    res.map(|_| out).map_err(|e| e.to_string())
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    match args.get(1).map(|s| s.as_str()) {
        Some("check") => {
            for f in &args[2..] {
                let data = std::fs::read(f).expect("read input");
                match decode(&data, f.ends_with(".xz")) {
                    Ok(out) => println!("{}\tOK\t{}\t{:016x}", f, out.len(), fnv(&out)),
                    Err(e) => println!("{}\tERR\t{}", f, e.replace('\n', " ")),
                }
            }
        }
        Some("bench") => {
            let reps: usize = args[2].parse().expect("REPS");
            let inputs: Vec<(Vec<u8>, bool)> = args[3..]
                .iter()
                .map(|f| (std::fs::read(f).expect("read input"), f.ends_with(".xz")))
                .collect();
            let mut total = 0usize;
            for _ in 0..reps {
                for (data, xz) in &inputs {
                    total += decode(data, *xz).expect("decode").len();
                }
            }
            println!("{}", total);
        }
        _ => {
            eprintln!("usage: lzma2-probe check FILE... | lzma2-probe bench REPS FILE...");
            std::process::exit(2);
        }
    }
}
