// Throughput of the shapes our feature-projection service sends to
// sgemm/dgemm, compared with a square product of similar size.
//
// Prints GFLOP/s per case and the number of heap allocations per call.

extern crate matrixmultiply;

use std::alloc::{GlobalAlloc, Layout, System};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::time::Instant;

struct Counting;
static ALLOCS: AtomicUsize = AtomicUsize::new(0);

unsafe impl GlobalAlloc for Counting {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        ALLOCS.fetch_add(1, Ordering::Relaxed);
        System.alloc(l)
    }
    unsafe fn dealloc(&self, p: *mut u8, l: Layout) { System.dealloc(p, l) }
}

#[global_allocator]
static GLOBAL: Counting = Counting;

#[derive(Clone, Copy)]
enum L { Row, Col }

fn strides(l: L, rows: usize, cols: usize) -> (isize, isize) {
    match l {
        L::Row => (cols as isize, 1),
        L::Col => (1, rows as isize),
    }
}

fn fill(len: usize, seed: u64) -> Vec<f64> {
    let mut s = seed | 1;
    (0..len).map(|_| {
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;
        (s % 2001) as f64 / 1000.0 - 1.0
    }).collect()
}

fn case(name: &str, m: usize, k: usize, n: usize, la: L, lb: L, lc: L, f32_: bool) {
    let (rsa, csa) = strides(la, m, k);
    let (rsb, csb) = strides(lb, k, n);
    let (rsc, csc) = strides(lc, m, n);
    let a = fill(m * k, 11);
    let b = fill(k * n, 23);
    let flop = 2.0 * (m * k * n) as f64;
    let reps = ((4e8 / flop) as usize).max(3);
    let a32: Vec<f32> = a.iter().map(|&x| x as f32).collect();
    let b32: Vec<f32> = b.iter().map(|&x| x as f32).collect();
    let mut c = vec![0f64; m * n];
    let mut c32 = vec![0f32; m * n];
    let call = |c: &mut Vec<f64>, c32: &mut Vec<f32>| unsafe {
        if f32_ {
            matrixmultiply::sgemm(m, k, n, 1.0, a32.as_ptr(), rsa, csa, b32.as_ptr(), rsb, csb,
                                  0.0, c32.as_mut_ptr(), rsc, csc);
        } else {
            matrixmultiply::dgemm(m, k, n, 1.0, a.as_ptr(), rsa, csa, b.as_ptr(), rsb, csb,
                                  0.0, c.as_mut_ptr(), rsc, csc);
        }
    };
    call(&mut c, &mut c32);
    let before = ALLOCS.load(Ordering::Relaxed);
    let t = Instant::now();
    for _ in 0..reps {
        call(&mut c, &mut c32);
    }
    let dt = t.elapsed().as_secs_f64();
    let allocs = ALLOCS.load(Ordering::Relaxed) - before;
    println!("{:<22} {:>5}x{:<4}x{:>5} {} {:>7.2} GFLOP/s  {:>6.1} us/call  {:.2} allocs/call",
             name, m, k, n, if f32_ { "f32" } else { "f64" },
             flop * reps as f64 / dt / 1e9, dt / reps as f64 * 1e6,
             allocs as f64 / reps as f64);
}

fn main() {
    for &f32_ in &[false, true] {
        case("square", 512, 512, 512, L::Row, L::Row, L::Row, f32_);
        case("score one target", 3001, 256, 1, L::Row, L::Col, L::Col, f32_);
        case("score two targets", 3001, 256, 2, L::Row, L::Row, L::Row, f32_);
        case("score three targets", 2047, 160, 3, L::Col, L::Row, L::Col, f32_);
        case("single query row", 1, 300, 2500, L::Row, L::Row, L::Row, f32_);
        case("two query rows", 2, 192, 3001, L::Row, L::Col, L::Row, f32_);
        case("small block", 6, 9, 5, L::Row, L::Row, L::Row, f32_);
        case("small block", 13, 17, 11, L::Col, L::Row, L::Col, f32_);
    }
}
