//! Counts every file of a repository snapshot pack with the library API, the
//! way our statistics service does it: one `parse_from_slice` call per file,
//! from a single caller thread.
//!
//! Pack format: repeated `<byte length> <path>\n<bytes>` records.

use std::io::{Read, Write};
use std::path::Path;

use tokei::{CodeStats, Config, LanguageType};

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.len() < 2 {
        eprintln!("usage: snapshot_stats <snapshot.pack> [--doc-strings-as-comments]");
        std::process::exit(2);
    }
    let mut data = Vec::new();
    std::fs::File::open(&args[1])
        .and_then(|mut f| f.read_to_end(&mut data))
        .expect("cannot read snapshot");

    let mut config = Config::default();
    if args.iter().any(|a| a == "--doc-strings-as-comments") {
        config.treat_doc_strings_as_comments = Some(true);
    }

    let stdout = std::io::stdout();
    let mut out = std::io::BufWriter::new(stdout.lock());
    let mut total = CodeStats::new();
    let (mut files, mut skipped) = (0usize, 0usize);
    let mut pos = 0;
    while pos < data.len() {
        let nl = pos
            + data[pos..]
                .iter()
                .position(|&b| b == b'\n')
                .expect("truncated header");
        let header = std::str::from_utf8(&data[pos..nl]).expect("bad header");
        let (len, path) = header.split_once(' ').expect("bad header");
        let len: usize = len.parse().expect("bad length");
        let body = &data[nl + 1..nl + 1 + len];
        pos = nl + 1 + len;

        let language = Path::new(path).extension().and_then(|e| {
            LanguageType::from_file_extension(&e.to_string_lossy().to_lowercase())
        });
        let Some(language) = language else {
            skipped += 1;
            continue;
        };
        let stats = language.parse_from_slice(body, &config).summarise();
        writeln!(
            out,
            "{}\t{}\t{}\t{}\t{}",
            path, language, stats.code, stats.comments, stats.blanks
        )
        .unwrap();
        total += stats;
        files += 1;
    }
    out.flush().unwrap();
    eprintln!(
        "files {} (skipped {}) code {} comments {} blanks {}",
        files, skipped, total.code, total.comments, total.blanks
    );
}
