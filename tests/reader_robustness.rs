//! End-to-end robustness tests for the WARC reading layer:
//! * byte-identical results regardless of chunk boundaries and transient read errors;
//! * fatal framing errors reported exactly once then iteration ends;
//! * per-record validation errors do not stop iteration;
//! * truncated bodies are errors, not short successes;
//! * WARC 1.0 header folding;
//! * bounded memory for small records, large bodies and unbounded header garbage;
//! * per-record gzip archives keep reading identically.

use std::alloc::{GlobalAlloc, Layout, System};
use std::collections::HashMap;
use std::io::{self, BufReader, Cursor, Read};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Mutex;

use warc::{BufferedBody, Error, Record, RecordType, WarcHeader, WarcReader, WarcWriter};

// --------------------------------------------------------------------------------------
// A global allocator that counts live/peak bytes and gross allocation volume.
// --------------------------------------------------------------------------------------

struct CountingAllocator {
    live: AtomicUsize,
    peak: AtomicUsize,
    allocations: AtomicUsize,
    allocated_bytes: AtomicUsize,
}

unsafe impl GlobalAlloc for CountingAllocator {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        let ptr = System.alloc(layout);
        if !ptr.is_null() {
            self.allocations.fetch_add(1, Ordering::Relaxed);
            self.allocated_bytes
                .fetch_add(layout.size(), Ordering::Relaxed);
            let now = self.live.fetch_add(layout.size(), Ordering::Relaxed) + layout.size();
            // Update the high-water mark without letting concurrent frees drive it backwards.
            loop {
                let peak = self.peak.load(Ordering::Relaxed);
                if now <= peak
                    || self
                        .peak
                        .compare_exchange(peak, now, Ordering::Relaxed, Ordering::Relaxed)
                        .is_ok()
                {
                    break;
                }
            }
        }
        ptr
    }

    unsafe fn dealloc(&self, ptr: *mut u8, layout: Layout) {
        // Saturating because counters are reset between independent, serialized measurements.
        let _ = self
            .live
            .try_update(Ordering::Relaxed, Ordering::Relaxed, |live| {
                Some(live.saturating_sub(layout.size()))
            });
        System.dealloc(ptr, layout)
    }
}

#[global_allocator]
static ALLOCATOR: CountingAllocator = CountingAllocator {
    live: AtomicUsize::new(0),
    peak: AtomicUsize::new(0),
    allocations: AtomicUsize::new(0),
    allocated_bytes: AtomicUsize::new(0),
};

/// All tests share one process-global allocator and counters. Serializing the whole file keeps
/// one test's allocations from being charged to another test's measurement.
static TEST_LOCK: Mutex<()> = Mutex::new(());

fn memory_test_guard() -> std::sync::MutexGuard<'static, ()> {
    TEST_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
}

fn reset_counters() {
    ALLOCATOR.live.store(0, Ordering::Relaxed);
    ALLOCATOR.peak.store(0, Ordering::Relaxed);
    ALLOCATOR.allocations.store(0, Ordering::Relaxed);
    ALLOCATOR.allocated_bytes.store(0, Ordering::Relaxed);
}

// --------------------------------------------------------------------------------------
// A source that behaves like a non-blocking pipe.
// --------------------------------------------------------------------------------------

struct FlakySource<'a> {
    data: &'a [u8],
    pos: usize,
    state: u64,
}

impl FlakySource<'_> {
    fn rand(&mut self) -> u64 {
        self.state ^= self.state << 13;
        self.state ^= self.state >> 7;
        self.state ^= self.state << 17;
        self.state
    }
}

impl Read for FlakySource<'_> {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        match self.rand() % 10 {
            0 => return Err(io::Error::new(io::ErrorKind::WouldBlock, "not ready")),
            1 => return Err(io::Error::new(io::ErrorKind::Interrupted, "signal")),
            _ => {}
        }
        let want = 1 + (self.rand() % 64) as usize;
        let n = want.min(buf.len()).min(self.data.len() - self.pos);
        buf[..n].copy_from_slice(&self.data[self.pos..self.pos + n]);
        self.pos += n;
        Ok(n)
    }
}

fn flaky_reader(data: &[u8], seed: u64) -> BufReader<FlakySource<'_>> {
    BufReader::with_capacity(
        8 * 1024,
        FlakySource {
            data,
            pos: 0,
            state: seed.wrapping_mul(0x9E37_79B9_7F4A_7C15) | 1,
        },
    )
}

// --------------------------------------------------------------------------------------
// Sample archive construction.
// --------------------------------------------------------------------------------------

struct Expected {
    id: String,
    rec_type: RecordType,
    date: String,
    target: Option<String>,
    body: Vec<u8>,
}

trait TapType {
    fn tap_type(self, t: RecordType) -> Self;
}
impl TapType for Record<BufferedBody> {
    fn tap_type(mut self, t: RecordType) -> Self {
        self.set_warc_type(t);
        self
    }
}

fn build_archive(count: usize, body_step: usize) -> Vec<u8> {
    let mut writer = WarcWriter::new(io::BufWriter::new(Vec::new()));
    for i in 0..count {
        let body: Vec<u8> = (0..(i * 53) % body_step)
            .map(|k| {
                if k % 61 == 60 {
                    b'\n'
                } else {
                    b'a' + (k % 26) as u8
                }
            })
            .collect();
        let mut record = Record::<BufferedBody>::with_body(body).tap_type(if i % 3 == 0 {
            RecordType::Response
        } else {
            RecordType::Resource
        });
        record
            .set_header(WarcHeader::TargetURI, format!("https://example.test/{i}"))
            .unwrap();
        writer.write(&record).expect("write to memory");
    }
    writer.into_inner().expect("flush")
}

fn expected_records(data: &[u8]) -> Vec<Expected> {
    WarcReader::new(BufReader::new(Cursor::new(data)))
        .iter_records()
        .map(|item| {
            let record = item.expect("direct read succeeds");
            Expected {
                id: record.warc_id().to_owned(),
                rec_type: record.warc_type().clone(),
                date: record
                    .date()
                    .to_rfc3339_opts(chrono::SecondsFormat::Secs, true),
                target: record
                    .header(WarcHeader::TargetURI)
                    .map(|cow| cow.into_owned()),
                body: record.body().to_vec(),
            }
        })
        .collect()
}

macro_rules! assert_metadata {
    ($record:expr, $want:expr) => {{
        let record = &$record;
        let want = &$want;
        assert_eq!(record.warc_version(), "1.0");
        assert_eq!(record.warc_id(), want.id);
        assert_eq!(record.warc_type(), &want.rec_type);
        assert_eq!(
            record
                .date()
                .to_rfc3339_opts(chrono::SecondsFormat::Secs, true),
            want.date
        );
        assert_eq!(
            record.header(WarcHeader::TargetURI).map(|c| c.into_owned()),
            want.target
        );
        assert_eq!(record.content_length() as usize, want.body.len());
    }};
}

// How the caller chooses to consume each streamed body.
#[derive(Clone, Copy, Debug)]
enum BodyMode {
    ReadAll,
    Skip,
    ReadHalfThenSkip,
    OneByteAtATime,
}

fn run_streaming(data: &[u8], seed: u64, mode: BodyMode) -> Vec<(String, Vec<u8>)> {
    let expected = expected_records(data);
    let mut reader = WarcReader::new(flaky_reader(data, seed));
    let mut stream = reader.stream_records();
    let mut got = Vec::new();
    let mut reuse = Vec::new();

    while let Some(item) = stream.next_item() {
        let index = got.len();
        let want = &expected[index];
        let mut record = item.expect("header read succeeds");
        assert_metadata!(record, want);

        reuse.clear();
        match mode {
            BodyMode::ReadAll | BodyMode::OneByteAtATime => {
                let mut buf = [0u8; 1];
                loop {
                    match record.read(&mut buf) {
                        Ok(0) => break,
                        Ok(n) => reuse.extend_from_slice(&buf[..n]),
                        Err(ref e)
                            if e.kind() == io::ErrorKind::WouldBlock
                                || e.kind() == io::ErrorKind::Interrupted =>
                        {
                            continue
                        }
                        Err(e) => panic!("unexpected body error: {:?}", e),
                    }
                }
                assert_eq!(&reuse, &want.body);
            }
            BodyMode::Skip => {
                // Do not touch the body at all; the next next_item call must drain it.
            }
            BodyMode::ReadHalfThenSkip => {
                let half = want.body.len() / 2;
                let mut buf = [0u8; 7];
                while reuse.len() < half {
                    let n = loop {
                        match record.read(&mut buf) {
                            Ok(n) => break n,
                            Err(ref e)
                                if e.kind() == io::ErrorKind::WouldBlock
                                    || e.kind() == io::ErrorKind::Interrupted =>
                            {
                                continue
                            }
                            Err(e) => panic!("unexpected body error: {:?}", e),
                        }
                    };
                    if n == 0 {
                        break;
                    }
                    reuse.extend_from_slice(&buf[..n]);
                }
                assert_eq!(&reuse[..], &want.body[..reuse.len()]);
                // Leave the remainder unread; the next next_item call skips it.
            }
        }
        got.push((want.id.clone(), want.body.clone()));
    }

    assert_eq!(got.len(), expected.len(), "all records surfaced in order");
    got
}

#[test]
fn flaky_stream_matches_local_file_for_every_body_mode() {
    let _guard = memory_test_guard();
    let data = build_archive(40, 700);
    let baseline: Vec<_> = expected_records(&data)
        .into_iter()
        .map(|e| (e.id, e.body))
        .collect();

    for seed in 1..=40 {
        for mode in [
            BodyMode::ReadAll,
            BodyMode::Skip,
            BodyMode::ReadHalfThenSkip,
            BodyMode::OneByteAtATime,
        ] {
            let got = run_streaming(&data, seed, mode);
            assert_eq!(got, baseline, "seed {seed}, mode {mode:?} mismatch");
        }
    }
}

#[test]
fn flaky_buffered_iterators_match_local_file() {
    let _guard = memory_test_guard();
    let data = build_archive(40, 700);
    let baseline = expected_records(&data);

    for seed in 1..=40 {
        let raw: Vec<_> = WarcReader::new(flaky_reader(&data, seed))
            .iter_raw_records()
            .map(|item| item.expect("raw record ok"))
            .collect();
        assert_eq!(raw.len(), baseline.len());

        let records: Vec<_> = WarcReader::new(flaky_reader(&data, seed))
            .iter_records()
            .map(|item| item.expect("record ok"))
            .collect();
        assert_eq!(records.len(), baseline.len());
        for (record, want) in records.iter().zip(baseline.iter()) {
            assert_metadata!(record, want);
            assert_eq!(record.body(), want.body.as_slice());
        }
    }
}

// A source that hands out exactly one byte per read, so every line ending is split across
// reads. This deterministically reproduces the blank-line misclassification that random
// chunking only triggers occasionally.
struct OneByteAtATime<'a> {
    data: &'a [u8],
    pos: usize,
}

impl Read for OneByteAtATime<'_> {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        if self.pos >= self.data.len() || buf.is_empty() {
            return Ok(0);
        }
        buf[0] = self.data[self.pos];
        self.pos += 1;
        Ok(1)
    }
}

#[test]
fn one_byte_at_a_time_read_matches_local_file() {
    let _guard = memory_test_guard();
    let data = build_archive(40, 700);
    let baseline = expected_records(&data);

    let source = OneByteAtATime {
        data: &data,
        pos: 0,
    };
    let records: Vec<_> = WarcReader::new(BufReader::with_capacity(8 * 1024, source))
        .iter_records()
        .map(|item| item.expect("record ok"))
        .collect();
    assert_eq!(records.len(), baseline.len());
    for (record, want) in records.iter().zip(baseline.iter()) {
        assert_metadata!(record, want);
        assert_eq!(record.body(), want.body.as_slice());
    }

    // The streaming path must stay aligned across every split line ending too.
    let source = OneByteAtATime {
        data: &data,
        pos: 0,
    };
    let mut reader = WarcReader::new(BufReader::with_capacity(8 * 1024, source));
    let mut stream = reader.stream_records();
    let mut seen = 0;
    while let Some(item) = stream.next_item() {
        let mut record = item.expect("streamed record ok");
        let mut body = Vec::new();
        record.read_to_end(&mut body).expect("streamed body ok");
        assert_eq!(body, baseline[seen].body);
        seen += 1;
    }
    assert_eq!(seen, baseline.len());
}

// --------------------------------------------------------------------------------------
// WARC 1.0 header folding.
// --------------------------------------------------------------------------------------

#[test]
fn folded_headers_are_joined_with_one_space() {
    let _guard = memory_test_guard();
    // Built byte-by-byte because Rust's `\` line continuation would strip the leading
    // tab/space that marks a folded continuation line.
    let mut raw = Vec::new();
    raw.extend_from_slice(b"WARC/1.0\r\n");
    raw.extend_from_slice(b"WARC-Type: resource\r\n");
    raw.extend_from_slice(b"WARC-Record-ID: <urn:test:fold>\r\n");
    raw.extend_from_slice(b"WARC-Date: 2020-07-08T02:52:55Z\r\n");
    raw.extend_from_slice(b"X-Folded: part-one\r\n");
    raw.extend_from_slice(b"\tpart-two\r\n");
    raw.extend_from_slice(b"X-Multi: a\r\n");
    raw.extend_from_slice(b" b\r\n");
    raw.extend_from_slice(b"\tc\r\n");
    raw.extend_from_slice(b"Content-Length: 5\r\n");
    raw.extend_from_slice(b"\r\n");
    raw.extend_from_slice(b"12345\r\n\r\n");

    for seed in 1..=20 {
        let (headers, body) = WarcReader::new(flaky_reader(&raw, seed))
            .iter_raw_records()
            .next()
            .expect("one record")
            .expect("folded headers parse");

        assert_eq!(body, b"12345");
        assert_eq!(
            headers
                .as_ref()
                .get(&WarcHeader::Unknown("x-folded".to_owned()))
                .expect("folded header present"),
            b"part-one part-two"
        );
        assert_eq!(
            headers
                .as_ref()
                .get(&WarcHeader::Unknown("x-multi".to_owned()))
                .expect("multi-fold header present"),
            b"a b c"
        );
        // The header after the folded block is still parsed, so framing stays aligned.
        assert_eq!(
            headers.as_ref().get(&WarcHeader::ContentLength).unwrap(),
            b"5"
        );
    }
}

// --------------------------------------------------------------------------------------
// Fatal framing errors: one error, then the iterator permanently ends.
// --------------------------------------------------------------------------------------

fn assert_one_error_then_none<T: std::fmt::Debug>(
    iter: &mut impl Iterator<Item = Result<T, Error>>,
) {
    let first = iter.next().expect("an item is produced");
    assert!(first.is_err(), "framing failure reported as error");
    // A broken frame must never be retried into an endless error stream.
    for _ in 0..5 {
        assert!(iter.next().is_none(), "iterator ends after the one error");
    }
}

#[test]
fn non_numeric_content_length_is_fatal() {
    let _guard = memory_test_guard();
    let raw = b"\
        WARC/1.0\r\n\
        WARC-Type: resource\r\n\
        Content-Length: abc\r\n\
        \r\n\
        12345\r\n\
        \r\n\
    ";
    assert_one_error_then_none(
        &mut WarcReader::new(BufReader::new(Cursor::new(raw))).iter_raw_records(),
    );
    assert_one_error_then_none(
        &mut WarcReader::new(BufReader::new(Cursor::new(raw))).iter_records(),
    );
}

#[test]
fn bad_record_delimiter_is_fatal() {
    let _guard = memory_test_guard();
    let raw = b"\
        WARC/1.0\r\n\
        WARC-Type: resource\r\n\
        WARC-Record-ID: <urn:test:delim>\r\n\
        WARC-Date: 2020-07-08T02:52:55Z\r\n\
        Content-Length: 5\r\n\
        \r\n\
        12345XXXXNEXT-RECORD-SHOULD-NOT-BE-REACHED";
    assert_one_error_then_none(
        &mut WarcReader::new(BufReader::new(Cursor::new(raw))).iter_records(),
    );
}

#[test]
fn truncated_header_block_is_fatal() {
    let _guard = memory_test_guard();
    let raw = b"WARC/1.0\r\nWARC-Type: resource\r\nContent-Length: 5";
    assert_one_error_then_none(
        &mut WarcReader::new(BufReader::new(Cursor::new(raw))).iter_records(),
    );
}

#[test]
fn header_garbage_without_blank_line_is_fatal_and_bounded() {
    let _guard = memory_test_guard();
    // 16 MiB of header-ish bytes that never produce a blank line.
    let garbage = vec![b'x'; 16 * 1024 * 1024];
    reset_counters();
    let mut iter =
        WarcReader::new(BufReader::with_capacity(8 * 1024, Cursor::new(garbage))).iter_records();

    let item = iter.next().expect("an item");
    assert!(matches!(item, Err(Error::ParseHeaders(_))));
    assert!(iter.next().is_none());

    let peak = ALLOCATOR.peak.load(Ordering::Relaxed);
    assert!(
        peak < 1024 * 1024,
        "header garbage peak allocation was {} bytes",
        peak
    );
}

// --------------------------------------------------------------------------------------
// A single invalid record is reported once but later records still arrive.
// --------------------------------------------------------------------------------------

#[test]
fn missing_warc_type_does_not_stop_iteration() {
    let _guard = memory_test_guard();
    let raw = b"\
        WARC/1.0\r\n\
        WARC-Record-ID: <urn:test:bad-record>\r\n\
        WARC-Date: 2020-07-08T02:52:55Z\r\n\
        Content-Length: 3\r\n\
        \r\n\
        bad\r\n\
        \r\n\
        WARC/1.0\r\n\
        WARC-Type: resource\r\n\
        WARC-Record-ID: <urn:test:good-record>\r\n\
        WARC-Date: 2020-07-08T02:52:56Z\r\n\
        Content-Length: 4\r\n\
        \r\n\
        good\r\n\
        \r\n\
    ";

    let mut iter = WarcReader::new(BufReader::new(Cursor::new(raw))).iter_records();
    let first = iter.next().unwrap();
    assert!(matches!(
        first,
        Err(Error::MissingHeader(WarcHeader::WarcType))
    ));
    let second = iter.next().unwrap().expect("second record still readable");
    assert_eq!(second.warc_id(), "<urn:test:good-record>");
    assert_eq!(second.body(), b"good");
    assert!(iter.next().is_none());

    // Same behaviour through the streaming API; the bad record's body is drained automatically.
    let mut reader = WarcReader::new(BufReader::new(Cursor::new(raw)));
    let mut stream = reader.stream_records();
    let first = stream.next_item().unwrap();
    assert!(matches!(
        first,
        Err(Error::MissingHeader(WarcHeader::WarcType))
    ));
    let second = stream
        .next_item()
        .unwrap()
        .expect("streaming continues after a bad record")
        .into_buffered()
        .unwrap();
    assert_eq!(second.warc_id(), "<urn:test:good-record>");
    assert_eq!(second.body(), b"good");
    assert!(stream.next_item().is_none());
}

// --------------------------------------------------------------------------------------
// Truncated bodies are errors, never a quietly short success.
// --------------------------------------------------------------------------------------

#[test]
fn truncated_buffered_body_is_an_error() {
    let _guard = memory_test_guard();
    let mut warc = b"\
        WARC/1.0\r\n\
        WARC-Type: resource\r\n\
        WARC-Record-ID: <urn:test:trunc>\r\n\
        WARC-Date: 2020-07-08T02:52:55Z\r\n\
        Content-Length: 1000\r\n\
        \r\n\
        "
    .to_vec();
    warc.extend(std::iter::repeat_n(b'a', 404));

    for seed in 1..=20 {
        let mut iter = WarcReader::new(flaky_reader(&warc, seed)).iter_records();
        let item = iter.next().expect("an item");
        assert!(
            matches!(item, Err(Error::UnexpectedEOB)),
            "truncated body reported, got {:?}",
            item
        );
        assert!(iter.next().is_none(), "iteration ends after truncation");
    }
}

#[test]
fn truncated_streaming_body_errors_on_read_and_ends_iteration() {
    let _guard = memory_test_guard();
    let mut warc = b"\
        WARC/1.0\r\n\
        WARC-Type: resource\r\n\
        WARC-Record-ID: <urn:test:trunc-stream>\r\n\
        WARC-Date: 2020-07-08T02:52:55Z\r\n\
        Content-Length: 1000\r\n\
        \r\n\
        "
    .to_vec();
    warc.extend(std::iter::repeat_n(b'a', 404));

    for seed in 1..=20 {
        let mut reader = WarcReader::new(flaky_reader(&warc, seed));
        let mut stream = reader.stream_records();
        let mut record = stream.next_item().unwrap().expect("header is complete");
        assert_eq!(record.content_length(), 1000);

        let mut got = Vec::new();
        let err = record
            .read_to_end(&mut got)
            .expect_err("short body must error");
        assert_eq!(err.kind(), io::ErrorKind::UnexpectedEof);
        assert_eq!(got.len(), 404, "the available bytes were still delivered");

        let next = stream.next_item().expect("an item");
        assert!(matches!(next, Err(Error::UnexpectedEOB)));
        assert!(stream.next_item().is_none());
    }
}

// --------------------------------------------------------------------------------------
// Memory bounds.
// --------------------------------------------------------------------------------------

#[test]
fn small_records_stay_under_eight_kib_per_record() {
    let _guard = memory_test_guard();
    let data = build_archive(2_000, 700);

    reset_counters();
    let mut reader = WarcReader::new(BufReader::with_capacity(
        8 * 1024,
        Cursor::new(data.as_slice()),
    ));
    let mut stream = reader.stream_records();
    let mut count = 0;
    let mut reuse = Vec::new();
    while let Some(item) = stream.next_item() {
        let mut record = item.expect("record ok");
        reuse.clear();
        record.read_to_end(&mut reuse).expect("body ok");
        count += 1;
    }
    assert_eq!(count, 2_000);

    let gross = ALLOCATOR.allocated_bytes.load(Ordering::Relaxed);
    let per_record = gross / count;
    assert!(
        per_record <= 8 * 1024,
        "average allocation per small record was {} bytes",
        per_record
    );
}

#[test]
fn large_body_streaming_and_skipping_peak_under_one_mib() {
    let _guard = memory_test_guard();
    let big_body = vec![b'z'; 16 * 1024 * 1024];
    let data = {
        let mut writer = WarcWriter::new(io::BufWriter::new(Vec::new()));
        let record = Record::<BufferedBody>::with_body(big_body.clone());
        writer.write(&record).unwrap();
        writer.into_inner().unwrap()
    };

    // Streaming the body through a small reused buffer never materializes the whole body.
    reset_counters();
    let streaming_total = {
        let mut reader = WarcReader::new(BufReader::with_capacity(
            8 * 1024,
            Cursor::new(data.as_slice()),
        ));
        let mut stream = reader.stream_records();
        let mut record = stream.next_item().unwrap().unwrap();
        let mut chunk = [0u8; 4 * 1024];
        let mut total = 0usize;
        loop {
            match record.read(&mut chunk) {
                Ok(0) => break,
                Ok(n) => total += n,
                Err(ref e)
                    if e.kind() == io::ErrorKind::WouldBlock
                        || e.kind() == io::ErrorKind::Interrupted =>
                {
                    continue
                }
                Err(e) => panic!("{:?}", e),
            }
        }
        // Drain the delimiter.
        assert!(stream.next_item().is_none());
        total
    };
    assert_eq!(streaming_total, big_body.len());
    let streaming_peak = ALLOCATOR.peak.load(Ordering::Relaxed);
    assert!(
        streaming_peak < 1024 * 1024,
        "streaming peak was {} bytes",
        streaming_peak
    );

    // Skipping the body outright has the same bound.
    reset_counters();
    {
        let mut reader = WarcReader::new(BufReader::with_capacity(
            8 * 1024,
            Cursor::new(data.as_slice()),
        ));
        let mut stream = reader.stream_records();
        let _skipped = stream.next_item().unwrap().unwrap();
        assert!(stream.next_item().is_none());
    }
    let skip_peak = ALLOCATOR.peak.load(Ordering::Relaxed);
    assert!(skip_peak < 1024 * 1024, "skip peak was {} bytes", skip_peak);
}

#[test]
fn maximal_legal_header_block_is_accepted() {
    let _guard = memory_test_guard();
    // Build a header block (terminating blank line included) of exactly 64 KiB.
    let prefix = b"WARC/1.0\r\nX-Pad: ";
    let head_end = b"\r\nContent-Length: 0\r\nWARC-Type: resource\r\nWARC-Record-ID: <urn:test:big>\r\nWARC-Date: 2020-07-08T02:52:55Z\r\n\r\n";
    let pad_len = 64 * 1024 - prefix.len() - head_end.len();
    let mut block = Vec::new();
    block.extend_from_slice(prefix);
    block.extend(std::iter::repeat_n(b'p', pad_len));
    block.extend_from_slice(head_end);
    assert_eq!(block.len(), 64 * 1024);

    // The header block is followed by the four-byte record delimiter.
    let mut warc = block.clone();
    warc.extend_from_slice(b"\r\n\r\n");

    let (headers, body) = WarcReader::new(BufReader::new(Cursor::new(warc)))
        .iter_raw_records()
        .next()
        .expect("one record")
        .expect("a 64 KiB header block is accepted");
    assert!(body.is_empty());
    let pad_value = headers
        .as_ref()
        .get(&WarcHeader::Unknown("x-pad".to_owned()))
        .expect("padded header parsed");
    assert_eq!(pad_value.len(), pad_len);

    // One byte over the limit is a fatal framing error.
    let mut oversized = Vec::new();
    oversized.extend_from_slice(prefix);
    oversized.extend(std::iter::repeat_n(b'p', pad_len + 1));
    oversized.extend_from_slice(head_end);
    oversized.extend_from_slice(b"\r\n\r\n");
    let mut iter = WarcReader::new(BufReader::new(Cursor::new(oversized))).iter_raw_records();
    assert!(iter.next().unwrap().is_err());
    assert!(iter.next().is_none());
}

// --------------------------------------------------------------------------------------
// Per-record gzip archives keep working, including concatenated members.
// --------------------------------------------------------------------------------------

#[cfg(feature = "gzip")]
#[test]
fn per_record_gzip_members_read_identically() {
    let _guard = memory_test_guard();
    use libflate::gzip::Encoder;

    let path = std::env::temp_dir().join(format!("warc-test-{}.warc.gz", std::process::id()));

    let record = |id: &str, body: &[u8]| {
        let headers = warc::RawRecordHeader {
            version: "1.0".to_owned(),
            headers: HashMap::from([
                (WarcHeader::WarcType, b"resource".to_vec()),
                (
                    WarcHeader::ContentLength,
                    body.len().to_string().into_bytes(),
                ),
                (WarcHeader::RecordID, id.as_bytes().to_vec()),
                (WarcHeader::Date, b"2020-07-08T02:52:55Z".to_vec()),
            ]),
        };
        let mut writer = WarcWriter::new(io::BufWriter::new(Vec::new()));
        let owned_body = body.to_vec();
        writer.write_raw(headers, &owned_body).unwrap();
        writer.into_inner().unwrap()
    };

    let mut file = std::fs::File::create(&path).unwrap();
    for (id, body) in [
        ("<urn:test:gz-0>", &b"first"[..]),
        ("<urn:test:gz-1>", &b"second-body"[..]),
    ] {
        let raw = record(id, body);
        let mut encoder = Encoder::new(Vec::new()).unwrap();
        io::Write::write_all(&mut encoder, &raw).unwrap();
        let member = encoder.finish().into_result().unwrap();
        io::Write::write_all(&mut file, &member).unwrap();
    }
    drop(file);

    let reader = WarcReader::from_path_gzip(&path).expect("open gzip");
    let records: Vec<_> = reader
        .iter_records()
        .map(|item| item.expect("gzip record ok"))
        .collect();
    std::fs::remove_file(&path).ok();

    assert_eq!(records.len(), 2);
    assert_eq!(records[0].warc_id(), "<urn:test:gz-0>");
    assert_eq!(records[0].body(), b"first");
    assert_eq!(records[1].warc_id(), "<urn:test:gz-1>");
    assert_eq!(records[1].body(), b"second-body");
}
