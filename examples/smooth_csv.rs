//! Smooth a CSV series and print the fitted values at the data sites.
//!
//! Usage: cargo run --release --example smooth_csv -- data.csv [smooth|auto] [xi.txt]
//!
//! Columns: x, w, y1[, y2, ...]. Prints the smoothing parameter on the first
//! line, then one line per evaluation site (the data sites, or the values
//! listed one per line in xi.txt) with the fitted value of every channel.
use std::env;
use std::fs;

use csaps::CubicSmoothingSpline;
use ndarray::{Array1, Array2};

fn main() {
    let args: Vec<String> = env::args().collect();
    let text = fs::read_to_string(&args[1]).expect("cannot read input");
    let smooth: Option<f64> = args
        .get(2)
        .filter(|s| s.as_str() != "auto")
        .map(|s| s.parse().expect("bad smooth"));
    let mut x = Vec::new();
    let mut w = Vec::new();
    let mut ys: Vec<Vec<f64>> = Vec::new();
    for line in text.lines().skip(1) {
        if line.trim().is_empty() {
            continue;
        }
        let v: Vec<f64> = line.split(',').map(|s| s.trim().parse().unwrap()).collect();
        x.push(v[0]);
        w.push(v[1]);
        ys.push(v[2..].to_vec());
    }
    let n = x.len();
    let m = ys[0].len();
    let y = Array2::from_shape_fn((m, n), |(c, i)| ys[i][c]);
    let x = Array1::from(x);
    let w = Array1::from(w);
    let spline = CubicSmoothingSpline::new(&x, &y)
        .with_weights(&w)
        .with_optional_smooth(smooth)
        .make()
        .expect("make failed");
    let xi: Array1<f64> = match args.get(3) {
        Some(p) => fs::read_to_string(p)
            .expect("cannot read xi")
            .split_whitespace()
            .map(|s| s.parse().unwrap())
            .collect(),
        None => x.clone(),
    };
    let yi = spline.evaluate(&xi).expect("evaluate failed");
    println!("smooth {:.17e}", spline.smooth().unwrap());
    for i in 0..xi.len() {
        let row: Vec<String> = (0..m).map(|c| format!("{:.17e}", yi[[c, i]])).collect();
        println!("{}", row.join(","));
    }
}
