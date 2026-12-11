//! Small operator tool around `fastanvil::Region`.
//!
//!   region-check scan <file.mca>
//!       Read every chunk slot and print one line per present chunk.
//!
//!   region-check rewrite <file.mca> <x> <z> [<chunk.nbt>]
//!       Store a chunk at (x, z) -- the given uncompressed NBT file, or the
//!       chunk's own current contents -- save the region in place, then read
//!       the file again and report which other chunks changed.

use std::collections::BTreeMap;
use std::fs::{File, OpenOptions};
use std::io::Seek;
use std::path::Path;
use std::process::ExitCode;

use fastanvil::Region;

#[derive(Clone, PartialEq, Eq)]
enum Slot {
    Data(usize, u32),
    Error(String),
}

fn checksum(data: &[u8]) -> u32 {
    // FNV-1a, only used to tell chunks apart in the report.
    let mut h: u32 = 0x811c9dc5;
    for b in data {
        h ^= *b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

fn scan(path: &Path) -> Result<BTreeMap<(usize, usize), Slot>, String> {
    let file = File::open(path).map_err(|e| format!("open {}: {e}", path.display()))?;
    let mut region = Region::from_stream(file).map_err(|e| format!("load region: {e}"))?;
    let mut out = BTreeMap::new();
    for z in 0..32 {
        for x in 0..32 {
            match region.read_chunk(x, z) {
                Ok(Some(data)) => {
                    out.insert((x, z), Slot::Data(data.len(), checksum(&data)));
                }
                Ok(None) => {}
                Err(e) => {
                    out.insert((x, z), Slot::Error(e.to_string()));
                }
            }
        }
    }
    Ok(out)
}

fn print_scan(slots: &BTreeMap<(usize, usize), Slot>) {
    let mut ok = 0;
    let mut bad = 0;
    for ((x, z), s) in slots {
        match s {
            Slot::Data(len, sum) => {
                ok += 1;
                println!("{x:2},{z:2}  ok     {len:8} bytes  {sum:08x}");
            }
            Slot::Error(e) => {
                bad += 1;
                println!("{x:2},{z:2}  error  {e}");
            }
        }
    }
    println!("chunks: {ok} readable, {bad} with errors");
}

fn rewrite(path: &Path, x: usize, z: usize, nbt: Option<&Path>) -> Result<(), String> {
    let before = scan(path)?;
    let size_before = std::fs::metadata(path).map_err(|e| e.to_string())?.len();

    let payload = match nbt {
        Some(p) => std::fs::read(p).map_err(|e| format!("read {}: {e}", p.display()))?,
        None => {
            let file = File::open(path).map_err(|e| e.to_string())?;
            let mut region = Region::from_stream(file).map_err(|e| e.to_string())?;
            region
                .read_chunk(x, z)
                .map_err(|e| format!("read chunk {x},{z}: {e}"))?
                .ok_or_else(|| format!("chunk {x},{z} is empty; pass an NBT file to store"))?
        }
    };

    let file = OpenOptions::new()
        .read(true)
        .write(true)
        .open(path)
        .map_err(|e| e.to_string())?;
    let mut region = Region::from_stream(file).map_err(|e| format!("load region: {e}"))?;
    region
        .write_chunk(x, z, &payload)
        .map_err(|e| format!("write chunk {x},{z}: {e}"))?;
    let mut file = region.into_inner().map_err(|e| format!("finish region: {e}"))?;
    let len = file.stream_position().map_err(|e| e.to_string())?;
    file.set_len(len).map_err(|e| e.to_string())?;
    drop(file);

    let after = scan(path)?;
    let size_after = std::fs::metadata(path).map_err(|e| e.to_string())?.len();

    let mut changed = 0;
    for (key, old) in &before {
        if *key == (x, z) {
            continue;
        }
        let new = after.get(key);
        if new != Some(old) {
            changed += 1;
            let desc = match new {
                Some(Slot::Data(len, sum)) => format!("now {len} bytes {sum:08x}"),
                Some(Slot::Error(e)) => format!("now error: {e}"),
                None => "now missing".to_string(),
            };
            println!("{:2},{:2}  changed  {desc}", key.0, key.1);
        }
    }
    match after.get(&(x, z)) {
        Some(Slot::Data(len, sum)) if *len == payload.len() && *sum == checksum(&payload) => {
            println!("{x:2},{z:2}  stored   {len} bytes")
        }
        other => {
            changed += 1;
            let desc = match other {
                Some(Slot::Data(len, _)) => format!("reads back {len} bytes, not what was stored"),
                Some(Slot::Error(e)) => format!("reads back an error: {e}"),
                None => "reads back as missing".to_string(),
            };
            println!("{x:2},{z:2}  stored chunk {desc}");
        }
    }
    println!("file size: {size_before} -> {size_after} bytes");
    println!("other chunks changed: {changed}");
    Ok(())
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().collect();
    let usage = "usage: region-check scan <file.mca>\n       region-check rewrite <file.mca> <x> <z> [<chunk.nbt>]";
    let result = match args.get(1).map(String::as_str) {
        Some("scan") if args.len() == 3 => scan(Path::new(&args[2])).map(|s| print_scan(&s)),
        Some("rewrite") if args.len() == 5 || args.len() == 6 => {
            let x = args[3].parse::<usize>();
            let z = args[4].parse::<usize>();
            match (x, z) {
                (Ok(x), Ok(z)) => rewrite(
                    Path::new(&args[2]),
                    x,
                    z,
                    args.get(5).map(Path::new),
                ),
                _ => Err(usage.to_string()),
            }
        }
        _ => Err(usage.to_string()),
    };
    match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("{e}");
            ExitCode::FAILURE
        }
    }
}
