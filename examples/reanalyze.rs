//! Re-analyze the same pair of recorded runs several times and print the
//! reported relative change for each pass.
//!
//! The timings are synthetic and fully deterministic (pre-generated samples are
//! written to disk and loaded with `--load-baseline`), so every pass feeds
//! byte-identical samples into the analysis.
//!
//! Usage: REANALYZE_PASSES=8 [REANALYZE_NRESAMPLES=400000] cargo run --release --example reanalyze

use criterion::Criterion;
use std::path::PathBuf;

struct SplitMix(u64);

impl SplitMix {
    fn next_u64(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(0x9E37_79B9_7F4A_7C15);
        let mut z = self.0;
        z = (z ^ (z >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
        z ^ (z >> 31)
    }
    fn unit(&mut self) -> f64 {
        ((self.next_u64() >> 11) as f64 + 0.5) / (1u64 << 53) as f64
    }
    fn normal(&mut self) -> f64 {
        let (u, v) = (self.unit(), self.unit());
        (-2.0 * u.ln()).sqrt() * (2.0 * std::f64::consts::PI * v).cos()
    }
}

/// One recorded run: `n` linear-mode samples, per-iteration cost `ns` with
/// multiplicative jitter and an occasional slow sample (interrupt, frequency dip).
fn recorded(ns: f64, n: usize, seed: u64) -> serde_json::Value {
    let mut r = SplitMix(seed);
    let mut iters = Vec::with_capacity(n);
    let mut times = Vec::with_capacity(n);
    for i in 1..=n {
        let it = (i * 1000) as f64;
        let mut per_iter = ns * (0.035 * r.normal()).exp();
        if r.unit() < 0.06 {
            per_iter *= 1.0 + 0.4 * r.unit();
        }
        iters.push(it);
        times.push((per_iter * it).round());
    }
    serde_json::json!({"sampling_mode": "Linear", "iters": iters, "times": times})
}

fn placeholder_estimates() -> serde_json::Value {
    let e = serde_json::json!({
        "confidence_interval": {"confidence_level": 0.95, "lower_bound": 0.0, "upper_bound": 0.0},
        "point_estimate": 0.0, "standard_error": 0.0});
    serde_json::json!({"mean": e, "median": e, "median_abs_dev": e, "slope": null, "std_dev": e})
}

fn read_change(dir: &PathBuf, id: &str) -> (f64, f64, f64) {
    let path = dir.join(id).join("change").join("estimates.json");
    let text = std::fs::read_to_string(&path).expect("change/estimates.json");
    let v: serde_json::Value = serde_json::from_str(&text).unwrap();
    let m = &v["mean"];
    (
        m["confidence_interval"]["lower_bound"].as_f64().unwrap(),
        m["point_estimate"].as_f64().unwrap(),
        m["confidence_interval"]["upper_bound"].as_f64().unwrap(),
    )
}

fn main() {
    let out: PathBuf = std::env::var_os("REANALYZE_DIR")
        .map(PathBuf::from)
        .unwrap_or_else(|| std::env::temp_dir().join("criterion-reanalyze"));
    let passes: usize = std::env::var("REANALYZE_PASSES")
        .ok()
        .and_then(|s| s.parse().ok())
        .unwrap_or(8);
    let ids: Vec<String> = (0..passes).map(|k| format!("pass-{k:02}")).collect();

    if std::env::var_os("REANALYZE_CHILD").is_some() {
        // Analysis only: samples come from disk (--load-baseline new --baseline before).
        let mut c = Criterion::default()
            .output_directory(&out)
            .without_plots()
            .configure_from_args();
        for id in &ids {
            c.bench_function(id, |b| b.iter(|| ()));
        }
        return;
    }

    let _ = std::fs::remove_dir_all(&out);
    let before = recorded(1000.0, 60, 0x5eed_0001);
    let after = recorded(1012.0, 60, 0x5eed_0002);
    for id in &ids {
        for (dir, sample) in [("before", &before), ("new", &after)] {
            let d = out.join(id).join(dir);
            std::fs::create_dir_all(&d).unwrap();
            std::fs::write(d.join("sample.json"), sample.to_string()).unwrap();
            std::fs::write(
                d.join("estimates.json"),
                placeholder_estimates().to_string(),
            )
            .unwrap();
        }
    }

    let mut args: Vec<String> = [
        "--bench",
        "--load-baseline",
        "new",
        "--baseline",
        "before",
        "--noplot",
    ]
    .iter()
    .map(|s| s.to_string())
    .collect();
    if let Ok(n) = std::env::var("REANALYZE_NRESAMPLES") {
        args.push("--nresamples".into());
        args.push(n);
    }
    let status = std::process::Command::new(std::env::current_exe().unwrap())
        .args(&args)
        .env("REANALYZE_CHILD", "1")
        .env("REANALYZE_DIR", &out)
        .env("REANALYZE_PASSES", passes.to_string())
        .status()
        .expect("spawn analysis");
    assert!(status.success());

    println!();
    println!("pass      lower      point      upper   (relative change of the mean, %)");
    let mut lows = Vec::new();
    let mut highs = Vec::new();
    for id in &ids {
        let (lo, pt, hi) = read_change(&out, id);
        println!(
            "{id}  {:+9.4}  {:+9.4}  {:+9.4}",
            lo * 100.0,
            pt * 100.0,
            hi * 100.0
        );
        lows.push(lo * 100.0);
        highs.push(hi * 100.0);
    }
    let spread = |v: &[f64]| {
        let max = v.iter().cloned().fold(f64::MIN, f64::max);
        let min = v.iter().cloned().fold(f64::MAX, f64::min);
        max - min
    };
    println!(
        "spread across passes: lower {:.4} pp, upper {:.4} pp",
        spread(&lows),
        spread(&highs)
    );
}
