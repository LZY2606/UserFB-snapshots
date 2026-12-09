//! Deterministic replay of a P2C + PeakEwma client against simulated backends.
//!
//! Everything runs on tokio's paused clock, so the output is identical on
//! every run and finishes in a couple of seconds of real time.
//!
//!     cargo run --release --example p2c_replay --features full -- [stall|partial|steady] [scale]
//!
//! `stall`: eight backends answering in ~10 ms; at t=20s `10.0.0.3:8080`
//! stops answering (requests are accepted but never complete).
//! `partial`: like `stall`, but from t=20s `10.0.0.3:8080` only stops
//! answering every other request; the rest are still answered in ~10 ms.
//! `steady`: four backends at ~5/10/20/40 ms, no failures.
//! `scale` multiplies every latency, the decay window and the clock
//! (and divides the request rate) by the same factor.

use std::alloc::{GlobalAlloc, Layout, System};
use std::cell::Cell;
use std::collections::hash_map::DefaultHasher;
use std::convert::Infallible;
use std::future::{poll_fn, Future};
use std::hash::BuildHasherDefault;
use std::pin::Pin;
use std::sync::{Arc, Mutex};
use std::task::{Context, Poll};
use std::time::Duration;
use tokio::time::{sleep, sleep_until, Instant, Sleep};
use tower::balance::p2c::Balance;
use tower::discover::Change;
use tower::load::{CompleteOnResponse, PeakEwma};
use tower::util::rng::HasherRng;
use tower::Service;

// Counts heap allocations made on the calling thread while `COUNTING` is set.
struct CountingAlloc;
thread_local! {
    static COUNTING: Cell<bool> = const { Cell::new(false) };
    static ALLOCS: Cell<u64> = const { Cell::new(0) };
}
unsafe impl GlobalAlloc for CountingAlloc {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        let _ = COUNTING.try_with(|c| {
            if c.get() {
                ALLOCS.with(|n| n.set(n.get() + 1))
            }
        });
        System.alloc(l)
    }
    unsafe fn dealloc(&self, p: *mut u8, l: Layout) {
        System.dealloc(p, l)
    }
}
#[global_allocator]
static GLOBAL: CountingAlloc = CountingAlloc;

fn counting(on: bool) -> bool {
    COUNTING.with(|c| c.replace(on))
}

struct Shared {
    latency: Vec<f64>, // seconds; f64::INFINITY = never answers
    partial: Option<usize>, // this backend leaves every other request unanswered
    hits: Vec<Vec<u64>>, // [window][backend]
    start: Instant,
    window: f64,
}

struct Backend {
    id: usize,
    seq: u64,
    shared: Arc<Mutex<Shared>>,
}

struct Reply {
    sleep: Option<Pin<Box<Sleep>>>,
}

impl Future for Reply {
    type Output = Result<(), Infallible>;
    fn poll(mut self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<Self::Output> {
        match self.sleep.as_mut() {
            None => Poll::Pending,
            Some(s) => s.as_mut().poll(cx).map(Ok),
        }
    }
}

impl Service<u64> for Backend {
    type Response = ();
    type Error = Infallible;
    type Future = Reply;
    fn poll_ready(&mut self, _: &mut Context<'_>) -> Poll<Result<(), Infallible>> {
        Poll::Ready(Ok(()))
    }
    fn call(&mut self, _req: u64) -> Reply {
        // The simulated backend's own bookkeeping is not part of the client.
        let was = counting(false);
        self.seq += 1;
        let mut sh = self.shared.lock().unwrap();
        let w = ((Instant::now() - sh.start).as_secs_f64() / sh.window) as usize;
        if w < sh.hits.len() {
            sh.hits[w][self.id] += 1;
        }
        let mut base = sh.latency[self.id];
        if sh.partial == Some(self.id) && self.seq % 2 == 0 {
            base = f64::INFINITY;
        }
        drop(sh);
        // deterministic jitter in [0.5, 1.5)
        let h = (self.seq.wrapping_mul(0x9E37_79B9_7F4A_7C15) ^ (self.id as u64).wrapping_mul(0xD1B5_4A32_D192_ED03)) >> 11;
        let f = 0.5 + h as f64 / (1u64 << 53) as f64;
        let sleep = if base.is_finite() {
            Some(Box::pin(sleep(Duration::from_secs_f64(base * f))))
        } else {
            None
        };
        counting(was);
        Reply { sleep }
    }
}

#[tokio::main(flavor = "current_thread", start_paused = true)]
async fn main() {
    let args: Vec<String> = std::env::args().collect();
    let scenario = args.get(1).map(String::as_str).unwrap_or("stall").to_string();
    let scale: f64 = args.get(2).and_then(|s| s.parse().ok()).unwrap_or(1.0);

    let (latency, stall_at, stall_id) = match scenario.as_str() {
        "steady" => (vec![0.005, 0.010, 0.020, 0.040], f64::INFINITY, usize::MAX),
        _ => (vec![0.010; 8], 20.0, 3),
    };
    let n = latency.len();
    let rate = 1000.0 / scale; // requests per second
    let total = 120.0 * scale; // seconds
    let window = 10.0 * scale;
    let decay = Duration::from_secs_f64(10.0 * scale);
    let default_rtt = Duration::from_secs_f64(0.1 * scale);

    let start = Instant::now();
    let shared = Arc::new(Mutex::new(Shared {
        latency: latency.iter().map(|l| l * scale).collect(),
        partial: None,
        hits: vec![vec![0; n]; (total / window).ceil() as usize],
        start,
        window,
    }));
    let endpoints: Vec<Result<Change<String, _>, Infallible>> = (0..n)
        .map(|id| {
            let svc = Backend { id, seq: 0, shared: shared.clone() };
            let svc = PeakEwma::new(svc, default_rtt, decay.as_nanos() as f64, CompleteOnResponse::default());
            Ok(Change::Insert(format!("10.0.0.{id}:8080"), svc))
        })
        .collect();
    let rng = HasherRng::with_hasher(BuildHasherDefault::<DefaultHasher>::default());
    let mut balance: Balance<_, u64> = Balance::from_rng(futures::stream::iter(endpoints), rng);

    let mut allocs = 0u64;
    let mut sent = 0u64;
    let mut stalled = false;
    loop {
        let t = sent as f64 / rate;
        if t >= total {
            break;
        }
        if !stalled && t >= stall_at * scale {
            let mut sh = shared.lock().unwrap();
            if scenario == "partial" {
                sh.partial = Some(stall_id);
            } else {
                sh.latency[stall_id] = f64::INFINITY;
            }
            stalled = true;
        }
        sleep_until(start + Duration::from_secs_f64(t)).await;
        ALLOCS.with(|a| a.set(0));
        counting(true);
        poll_fn(|cx| balance.poll_ready(cx)).await.unwrap();
        let rsp = balance.call(sent);
        counting(false);
        allocs += ALLOCS.with(|a| a.get());
        tokio::spawn(rsp);
        sent += 1;
    }

    let sh = shared.lock().unwrap();
    println!("scenario={scenario} scale={scale} requests={sent}");
    print!("{:>8}", "window");
    for id in 0..n {
        print!("{:>9}", format!("be{id}"));
    }
    println!();
    for (w, row) in sh.hits.iter().enumerate() {
        print!("{:>7.0}s", w as f64 * window);
        for c in row {
            print!("{c:>9}");
        }
        println!();
    }
    if stall_id < n {
        let lost: u64 = sh.hits.iter().map(|r| r[stall_id]).skip((stall_at / 10.0) as usize).sum();
        if scenario == "partial" {
            println!("requests sent to be{stall_id} after it started hanging: {lost} (about half never answered)");
        } else {
            println!("requests sent to be{stall_id} after it stopped answering: {lost}");
        }
    }
    println!("client heap allocations per request: {:.3}", allocs as f64 / sent as f64);
}
