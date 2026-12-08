//! Replays captured Cap'n Proto stream messages through the same read path our ingest
//! service uses: `serialize::read_message` followed by a schema-agnostic walk of every
//! struct, list element and pointer reachable from the root.
//!
//!     cargo run --release -- samples/            # every file, each in its own process
//!     cargo run --release -- one samples/x.bin   # a single file in-process
use capnp::message::ReaderOptions;
use capnp::private::layout::{PointerReader, StructReader};
use capnp::schema_capnp::node;
use capnp::traits::IntoInternalStructReader;
use std::time::{Duration, Instant};

/// Options used by the ingest service.
fn options() -> ReaderOptions {
    let mut o = ReaderOptions::new();
    o.traversal_limit_in_words(Some(1 << 20)).nesting_limit(64);
    o
}

struct Walk {
    visits: u64,
    digest: u64,
}

impl Walk {
    fn mix(&mut self, x: u64) {
        self.digest ^= x.wrapping_add(0x9e3779b97f4a7c15);
        self.digest = self.digest.wrapping_mul(0x100000001b3).rotate_left(23);
    }

    fn walk_struct(&mut self, s: StructReader) -> capnp::Result<()> {
        self.visits += 1;
        self.mix(s.get_data_field::<u64>(0));
        self.mix(s.get_data_field::<u64>(1));
        self.mix(s.get_data_field::<u8>(0) as u64);
        for i in 0..4usize {
            self.walk_ptr(s.get_pointer_field(i))?;
        }
        Ok(())
    }

    fn walk_ptr(&mut self, p: PointerReader) -> capnp::Result<()> {
        if p.is_null() {
            self.mix(7);
            return Ok(());
        }
        match p.reborrow().get_struct(None) {
            Ok(s) => {
                self.mix(1);
                self.walk_struct(s)
            }
            Err(e)
                if matches!(
                    e.kind,
                    capnp::ErrorKind::MessageContainsNonStructPointerWhereStructPointerWasExpected
                ) =>
            {
                let l: capnp::struct_list::Reader<node::Owned> =
                    capnp::any_pointer::Reader::new(p).get_as()?;
                self.mix(1_000_000 + l.len() as u64);
                for i in 0..l.len() {
                    self.walk_struct(l.get(i).into_internal_struct_reader())?;
                }
                Ok(())
            }
            Err(e) => Err(e),
        }
    }
}

#[repr(C)]
struct RUsage {
    utime: [i64; 2],
    stime: [i64; 2],
    maxrss: i64,
    rest: [i64; 13],
}
unsafe extern "C" {
    fn getrusage(who: i32, usage: *mut RUsage) -> i32;
}
fn max_rss_kib() -> i64 {
    let mut u = RUsage { utime: [0; 2], stime: [0; 2], maxrss: 0, rest: [0; 13] };
    unsafe { getrusage(0, &mut u) };
    if cfg!(target_os = "macos") { u.maxrss / 1024 } else { u.maxrss }
}

fn one(path: &str) {
    let bytes = std::fs::read(path).expect("read sample");
    let t = Instant::now();
    let result = capnp::serialize::read_message(&mut &bytes[..], options()).and_then(|m| {
        let mut w = Walk { visits: 0, digest: 0xcbf29ce484222325 };
        let root: node::Reader = m.get_root()?;
        let r = w.walk_struct(root.into_internal_struct_reader());
        Ok((r, w.visits, w.digest))
    });
    let ms = t.elapsed().as_millis();
    match result {
        Ok((Ok(()), visits, digest)) => println!(
            "ok      digest={digest:016x} visits={visits} {ms}ms maxrss={}KiB",
            max_rss_kib()
        ),
        Ok((Err(e), visits, _)) => println!(
            "error   {:?} visits={visits} {ms}ms maxrss={}KiB",
            e.kind,
            max_rss_kib()
        ),
        Err(e) => println!("error   {:?} {ms}ms maxrss={}KiB", e.kind, max_rss_kib()),
    }
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.len() == 3 && args[1] == "one" {
        one(&args[2]);
        return;
    }
    let dir = args.get(1).map(String::as_str).unwrap_or("samples");
    let mut files: Vec<_> = std::fs::read_dir(dir)
        .expect("sample dir")
        .filter_map(|e| e.ok().map(|e| e.path()))
        .filter(|p| p.is_file())
        .collect();
    files.sort();
    let me = std::env::current_exe().unwrap();
    for f in files {
        let mut child = std::process::Command::new(&me)
            .arg("one")
            .arg(&f)
            .stdout(std::process::Stdio::piped())
            .stderr(std::process::Stdio::null())
            .spawn()
            .unwrap();
        let start = Instant::now();
        let status = loop {
            if let Some(s) = child.try_wait().unwrap() {
                break Some(s);
            }
            if start.elapsed() > Duration::from_secs(20) {
                let _ = child.kill();
                let _ = child.wait();
                break None;
            }
            std::thread::sleep(Duration::from_millis(5));
        };
        let out = child.wait_with_output().map(|o| o.stdout).unwrap_or_default();
        let line = String::from_utf8_lossy(&out).trim().to_string();
        let name = f.file_name().unwrap().to_string_lossy();
        match status {
            None => println!("{name:<24} TIMEOUT"),
            Some(s) if s.success() => println!("{name:<24} {line}"),
            Some(s) => println!("{name:<24} CRASH ({s})"),
        }
    }
}
