use std::borrow::Cow;
use std::io::{self, BufRead};

use ahash::AHashMap;

use crate::collapse::common::{self, CollapsePrivate, Occurrences};
use crate::collapse::matcher::is_kernel;

const TIDY_JAVA: bool = true;

/// Upper bound on the number of memoized frame transformations.
///
/// Real profiles repeat the same few thousand symbols while the per-sample `+0x...`
/// offsets differ, so caching by symbol collapses most of the work. The bound keeps peak
/// memory flat on adversarial input (e.g. outputs where every sample uses a new symbol).
const FRAME_CACHE_MAX: usize = 64 * 1024;

/// Number of stack lines to process before deciding whether the cache pays for itself.
///
/// If the hit rate is still poor by then (e.g. symbols really are all distinct), the
/// cache is turned off so that we don't pay hashing costs for nothing.
const FRAME_CACHE_WARMUP: u32 = 4096;

/// Cached transformation of one `perf script` stack-line symbol.
///
/// A symbol is everything on the line before the `+0x...` offset (which is stripped
/// before lookup). The frames are the results of splitting that symbol on `->` and
/// transforming each component; they are stored leaf-first, matching `split("->")`.
#[derive(Clone)]
struct CachedLine {
    /// The module the entry was built for (drives `[unknown]` fallback and annotations).
    module: Box<str>,
    /// Whether the entry was built while collapsing a Java process (`tidy_java`).
    is_java: bool,
    /// Concatenated frame texts for the symbol, in `split("->")` order.
    arena: Box<str>,
    /// Ranges of each frame within `arena`.
    frames: Box<[(u32, u32)]>,
}

impl CachedLine {
    fn matches(&self, module: &str, is_java: bool) -> bool {
        self.is_java == is_java && &*self.module == module
    }

    fn frame(&self, i: usize) -> &str {
        let (start, len) = self.frames[i];
        &self.arena[start as usize..(start + len) as usize]
    }
}

/// Per-symbol cache entry.
///
/// A symbol almost always appears with a single module, so the common case has one
/// variant and the scan is effectively free. The map is keyed by the borrowed symbol
/// text, so a cache hit allocates nothing.
#[derive(Default, Clone)]
struct LineEntry {
    variants: Vec<std::sync::Arc<CachedLine>>,
}

type FrameCache = AHashMap<Box<str>, LineEntry>;

/// Number of entries in the direct-mapped front cache; must be a power of two.
const SLOT_CACHE_SIZE: usize = 16384;

/// A small direct-mapped front cache for recently used symbols.
///
/// Symbols repeat very heavily, but hashing a long C++ template name on every line is
/// the single most expensive thing left in the hot loop. This cache hashes only a byte
/// sample of the symbol into a fixed bucket and verifies the full text on a hit, so a
/// hit costs a handful of loads plus a `memcmp` rather than a full hash.
struct SlotCache {
    slots: Vec<Option<SlotEntry>>,
}

struct SlotEntry {
    rawfunc: Box<str>,
    module: Box<str>,
    is_java: bool,
    cached: std::sync::Arc<CachedLine>,
}

impl SlotCache {
    fn new() -> Self {
        // Allocated lazily on the first `put`, so inputs that never populate the cache
        // (tiny inputs, or ones that disable it immediately) don't pay for the array.
        Self { slots: Vec::new() }
    }

    #[inline]
    fn bucket(rawfunc: &str) -> usize {
        // FNV-1a over a fixed sample of the first and last bytes plus the length. This
        // is only a bucket selector; correctness comes from the full comparison in `get`.
        let bytes = rawfunc.as_bytes();
        let n = bytes.len();
        let mut h = n as u64;
        for &b in bytes[..n.min(8)].iter().chain(&bytes[n.saturating_sub(8)..]) {
            h ^= b as u64;
            h = h.wrapping_mul(0x100000001b3);
        }
        (h as usize) & (SLOT_CACHE_SIZE - 1)
    }

    #[inline]
    fn get(&self, rawfunc: &str, module: &str, is_java: bool) -> Option<&std::sync::Arc<CachedLine>> {
        if self.slots.is_empty() {
            return None;
        }
        let slot = self.slots[Self::bucket(rawfunc)].as_ref()?;
        if slot.is_java == is_java && &*slot.rawfunc == rawfunc && &*slot.module == module {
            Some(&slot.cached)
        } else {
            None
        }
    }

    fn put(&mut self, rawfunc: &str, module: &str, is_java: bool, cached: std::sync::Arc<CachedLine>) {
        if self.slots.is_empty() {
            self.slots = std::iter::repeat_with(|| None)
                .take(SLOT_CACHE_SIZE)
                .collect();
        }
        self.slots[Self::bucket(rawfunc)] = Some(SlotEntry {
            rawfunc: rawfunc.into(),
            module: module.into(),
            is_java,
            cached,
        });
    }

    fn clear(&mut self) {
        // Drop the backing storage, not just the entries: once the cache is disabled on
        // an input that doesn't benefit, keeping the (possibly large) slot array around
        // would only inflate peak memory.
        self.slots = Vec::new();
    }
}

mod logging {
    use log::{info, warn};

    pub(super) fn filtering_for_events_of_type(ty: &str) {
        info!("Filtering for events of type: {}", ty);
    }

    pub(super) fn weird_event_line(line: &str) {
        warn!("Weird event line: {}", line);
    }

    pub(super) fn weird_stack_line(line: &str) {
        warn!("Weird stack line: {}", line);
    }
}

#[derive(PartialEq)]
enum StackFilter {
    Keep,
    Skip,
    SkipRemaining,
}

/// One frame in the stack of the event currently being processed.
///
/// Frames from a single input line share one `Arc<CachedLine>` (held once in
/// `Folder::stack_refs`), so a multi-frame line only bumps the refcount once.
#[derive(Clone, Copy)]
struct Frame {
    /// Index into `Folder::stack_refs`.
    line: u32,
    /// Index of this frame within that cached line.
    index: u32,
}

impl Frame {
    fn new(line: u32, index: usize) -> Self {
        Self {
            line,
            index: index as u32,
        }
    }
}

/// Whether `b` is ASCII whitespace (space, tab, or a line break).
#[inline]
fn is_ascii_whitespace(b: u8) -> bool {
    matches!(b, b' ' | b'\t' | b'\n' | b'\r' | 0x0b | 0x0c)
}

/// `s.trim_end()` for strings known to be ASCII, without UTF-8 decoding.
#[inline]
fn ascii_trim_end(s: &str) -> &str {
    let bytes = s.as_bytes();
    let mut end = bytes.len();
    while end > 0 && is_ascii_whitespace(bytes[end - 1]) {
        end -= 1;
    }
    &s[..end]
}

/// `s.trim()` for strings known to be ASCII, without UTF-8 decoding.
#[inline]
fn ascii_trim(s: &str) -> &str {
    let bytes = s.as_bytes();
    let mut start = 0;
    while start < bytes.len() && is_ascii_whitespace(bytes[start]) {
        start += 1;
    }
    let mut end = bytes.len();
    while end > start && is_ascii_whitespace(bytes[end - 1]) {
        end -= 1;
    }
    &s[start..end]
}

/// Strip a trailing `+0x<hex>` symbol offset, if present.
///
/// Equivalent to `rfind("+0x")` plus a hex check on the suffix, but scans backward from
/// the end, where the offset almost always is, instead of using the generic substring
/// search.
#[inline]
fn strip_symbol_offset(rawfunc: &str) -> &str {
    let bytes = rawfunc.as_bytes();
    let mut i = bytes.len();
    while i > 0 {
        i -= 1;
        if bytes[i] == b'+'
            && i + 3 <= bytes.len()
            && bytes[i + 1] == b'0'
            && bytes[i + 2] == b'x'
            && bytes[i + 3..].iter().all(|c| c.is_ascii_hexdigit())
        {
            return &rawfunc[..i];
        }
    }
    rawfunc
}

/// Decide the annotation suffix for a frame, if any.
fn annotation_suffix(
    module: &str,
    func: &str,
    annotate_kernel: bool,
    annotate_jit: bool,
    inlined: bool,
) -> Option<&'static str> {
    // detect inlined when we've already pushed frames from this stack line
    // detect kernel from the module name; eg, frames to parse include:
    //
    //     ffffffff8103ce3b native_safe_halt ([kernel.kallsyms])
    //     8c3453 tcp_sendmsg (/lib/modules/4.3.0-rc1-virtual/build/vmlinux)
    //     7d8 ipv4_conntrack_local+0x7f8f80b8 ([nf_conntrack_ipv4])
    //
    // detect jit from the module name; eg:
    //
    //     7f722d142778 Ljava/io/PrintStream;::print (/tmp/perf-19982.map)
    if inlined {
        if !func.contains("_[i]") {
            return Some("_[i]"); // inlined
        }
    } else if annotate_kernel && is_kernel(module) {
        return Some("_[k]"); // kernel
    } else if annotate_jit
        && ((module.starts_with("/tmp/perf-") && module.ends_with(".map"))
            || (module.contains("/jitted-") && module.ends_with(".so")))
        && !func.contains("_[j]")
    {
        return Some("_[j]"); // jitted
    }
    None
}

/// `perf` folder configuration options.
#[derive(Clone, Debug)]
#[non_exhaustive]
pub struct Options {
    /// Annotate JIT functions with a `_[j]` suffix.
    ///
    /// Default is `false`.
    pub annotate_jit: bool,

    /// Annotate kernel functions with a `_[k]` suffix.
    ///
    /// Default is `false`.
    pub annotate_kernel: bool,

    /// Only consider samples of the given event type (see `perf list`). If this option is
    /// set to `None`, it will be set to the first encountered event type.
    ///
    /// Default is `None`.
    pub event_filter: Option<String>,

    /// Include raw addresses (e.g., `0xbfff0836`) where symbols can't be found.
    ///
    /// Default is `false`.
    pub include_addrs: bool,

    /// Include PID in the root frame. If disabled, the root frame is given the name of the
    /// profiled process.
    ///
    /// Default is `false`.
    pub include_pid: bool,

    /// Include TID and PID in the root frame. Implies `include_pid`.
    ///
    /// Default is `false`.
    pub include_tid: bool,

    /// The number of threads to use.
    ///
    /// Default is the number of logical cores on your machine.
    pub nthreads: usize,

    /// If a stack function name is equal to any of the specified strings it will omit all the
    /// following stackframes for that event.
    /// In case no function is matched the whole stack is returned.
    /// Default is not omitting any.
    pub skip_after: Vec<String>,
}

impl Default for Options {
    fn default() -> Self {
        Self {
            annotate_jit: false,
            annotate_kernel: false,
            event_filter: None,
            include_addrs: false,
            include_pid: false,
            include_tid: false,
            nthreads: *common::DEFAULT_NTHREADS,
            skip_after: Vec::default(),
        }
    }
}

/// A stack collapser for the output of `perf script`.
///
/// To construct one, either use `perf::Folder::default()` or create an [`Options`] and use
/// `perf::Folder::from(options)`.
pub struct Folder {
    /// Reusable buffer for one line of input. Kept as raw bytes so that lines which are
    /// valid UTF-8 (the overwhelmingly common case) can be borrowed in place instead of
    /// being copied into a fresh `String` for every line.
    line_buffer: Vec<u8>,

    /// Reusable stack for the event currently being processed, in input order (leaf
    /// line first).
    stack: Vec<Frame>,

    /// Ranges into `stack` that correspond to the frames contributed by a single input
    /// stack line, stored as `(start, count)`. Keeping them separate lets `after_event`
    /// emit the stack in reverse line order without copying every frame on every line.
    stack_lines: Vec<(usize, usize)>,

    /// One `Arc<CachedLine>` per distinct line referenced by `stack`, in the order the
    /// lines were first seen in this event. Frames reference these by index, so a line
    /// with several frames only bumps the refcount once.
    stack_refs: Vec<std::sync::Arc<CachedLine>>,

    /// Pointer to the most recently referenced line, used to deduplicate `stack_refs`
    /// for consecutive frames of the same line without touching the refcount.
    last_ref: Option<usize>,

    /// Reusable buffer used to assemble the folded string for one event.
    stack_string: String,

    /// Memoized per-frame transformations.
    ///
    /// Profiling output repeats the same handful of function names over and over while
    /// the per-sample `+0x...` offsets differ (the synthetic service profile has ~1.1M
    /// frames but only ~1.4k distinct names). Tidying, Rust demangling, module fallback
    /// and annotations are all pure functions of a frame's function name, its module and
    /// a couple of flags, so caching them turns the per-frame work into a hash lookup.
    ///
    /// The cache is bounded; when it grows past `FRAME_CACHE_MAX` it is cleared, which
    /// keeps peak memory flat for inputs where symbols really are all distinct.
    frame_cache: FrameCache,

    /// Direct-mapped front cache checked before `frame_cache`.
    slot_cache: SlotCache,

    /// Whether the cache has proven useful for this input. Small or highly varied
    /// inputs would only pay hashing overhead, so we stop populating the cache if the
    /// hit rate is poor.
    cache_enabled: bool,
    cache_hits: u32,
    cache_misses: u32,

    /// Similar to, but different from, the `event_filter` field on `Options`
    ///
    /// * Field on `Options` represents user's provided configuration and will never change.
    /// * This field, on the other hand, although initially set to the user's provided
    ///   configuration, represents state that may change as data is processed. In particular, if
    ///   the user provided `None` for their initial configuration, this field **will** change to
    ///   `Some(<event type>)` when we encounter the first event during processing. Merging together
    ///   different event types, such as instructions and cycles, would produce misleading results.
    event_filter: Option<String>,

    /// All lines until the next empty line are stack lines.
    in_event: bool,

    /// The number of stacks per job to send to the threadpool.
    nstacks_per_job: usize,

    /// Current comm name.
    ///
    /// Called pname after original stackcollapse-perf source.
    pname: String,

    /// Whether `pname` starts with "java", which enables Java-specific tidying.
    ///
    /// Recomputed only when `pname` changes, rather than once per stack line.
    pname_is_java: bool,

    /// Whether to skip stack lines in this event.
    stack_filter: StackFilter,

    /// period of current event
    period: Option<u64>,

    // Options...
    opt: Options,
}

impl From<Options> for Folder {
    fn from(mut opt: Options) -> Self {
        if opt.nthreads == 0 {
            opt.nthreads = 1;
        }
        opt.include_pid = opt.include_pid || opt.include_tid;
        Self {
            line_buffer: Vec::new(),
            stack: Vec::new(),
            stack_lines: Vec::new(),
            stack_refs: Vec::new(),
            last_ref: None,
            stack_string: String::new(),
            frame_cache: FrameCache::default(),
            slot_cache: SlotCache::new(),
            cache_enabled: true,
            cache_hits: 0,
            cache_misses: 0,
            event_filter: opt.event_filter.clone(),
            in_event: false,
            nstacks_per_job: common::DEFAULT_NSTACKS_PER_JOB,
            pname: String::default(),
            pname_is_java: false,
            stack_filter: StackFilter::Keep,
            period: None,
            opt,
        }
    }
}

impl Default for Folder {
    fn default() -> Self {
        Options::default().into()
    }
}

impl CollapsePrivate for Folder {
    fn pre_process<R>(&mut self, reader: &mut R, occurrences: &mut Occurrences) -> io::Result<()>
    where
        R: io::BufRead,
    {
        // If user has provided an event filter, do nothing...
        if self.event_filter.is_some() {
            return Ok(());
        }

        // Otherwise, we don't know what the event filter should be; so process
        // the first stack to figure it out (the worker threads need this
        // information to get started). Only read one stack, however, as we would
        // like the remaining stacks to be processed on the worker threads.
        let eof = self.process_single_stack(reader, occurrences)?;

        if eof {
            // If we hit EOF, it may be that the input was completely empty.
            // In that case, we don't do the event_filter assertion below.
            return Ok(());
        }

        // If we didn't find an event filter, there is something wrong with
        // our processing code.
        assert!(self.event_filter.is_some());

        Ok(())
    }

    fn collapse_single_threaded<R>(
        &mut self,
        mut reader: R,
        occurrences: &mut Occurrences,
    ) -> io::Result<()>
    where
        R: io::BufRead,
    {
        // While there are still stacks left to process, process them...
        while !self.process_single_stack(&mut reader, occurrences)? {}

        // Reset state...
        self.in_event = false;
        self.stack_filter = StackFilter::Keep;
        self.reset_stack();
        Ok(())
    }

    fn is_applicable(&mut self, input: &str) -> Option<bool> {
        // Check if the input has an event line followed by a stack line.

        let mut last_line_was_event_line = false;
        let mut input = input.as_bytes();
        let mut line = String::new();
        loop {
            line.clear();
            if let Ok(n) = input.read_line(&mut line) {
                if n == 0 {
                    break;
                }
            } else {
                return Some(false);
            }

            let line = line.trim();
            // Skip comments
            if line.starts_with('#') {
                continue;
            }

            if line.is_empty() {
                last_line_was_event_line = false;
                continue;
            }

            if last_line_was_event_line {
                // If this is valid input this line should be a stack line.
                return Some(Self::stack_line_parts(line, line.is_ascii()).is_some());
            } else {
                if Self::event_line_parts(line).is_none() {
                    // The first line that's not empty or a comment should be an event line.
                    return Some(false);
                }
                last_line_was_event_line = true;
            }
        }
        None
    }

    fn would_end_stack(&mut self, line: &[u8]) -> bool {
        line.iter().all(|b| (*b as char).is_whitespace())
    }

    fn clone_and_reset_stack_context(&self) -> Self {
        Self {
            line_buffer: Vec::new(),
            event_filter: self.event_filter.clone(),
            in_event: false,
            nstacks_per_job: self.nstacks_per_job,
            pname: String::new(),
            pname_is_java: false,
            stack_filter: StackFilter::Keep,
            stack: Vec::new(),
            stack_lines: Vec::new(),
            stack_refs: Vec::new(),
            last_ref: None,
            stack_string: String::new(),
            frame_cache: self.frame_cache.clone(),
            slot_cache: SlotCache::new(),
            cache_enabled: self.cache_enabled,
            cache_hits: 0,
            cache_misses: 0,
            period: None,
            opt: self.opt.clone(),
        }
    }

    fn nstacks_per_job(&self) -> usize {
        self.nstacks_per_job
    }

    fn set_nstacks_per_job(&mut self, n: usize) {
        self.nstacks_per_job = n;
    }

    fn nthreads(&self) -> usize {
        self.opt.nthreads
    }

    fn set_nthreads(&mut self, n: usize) {
        self.opt.nthreads = n;
    }
}

impl Folder {
    /// Processes a stack. On success, returns `true` if at end of data; `false` otherwise.
    fn process_single_stack<R>(
        &mut self,
        reader: &mut R,
        occurrences: &mut Occurrences,
    ) -> io::Result<bool>
    where
        R: io::BufRead,
    {
        // Take the line buffer out of `self` for the duration of this call so that a
        // borrowed line can live across calls to `&mut self` methods. This also avoids
        // allocating a fresh buffer for every batch of work in multi-threaded mode.
        let mut line_buffer = std::mem::take(&mut self.line_buffer);
        let result = self.process_single_stack_inner(reader, &mut line_buffer, occurrences);
        self.line_buffer = line_buffer;
        result
    }

    fn process_single_stack_inner<R>(
        &mut self,
        reader: &mut R,
        line_buffer: &mut Vec<u8>,
        occurrences: &mut Occurrences,
    ) -> io::Result<bool>
    where
        R: io::BufRead,
    {
        loop {
            line_buffer.clear();
            let n = reader.read_until(0x0A, line_buffer)?;
            if n == 0 {
                if !self.stack.is_empty() {
                    self.after_event(occurrences);
                }
                return Ok(true);
            }
            // Drop the trailing newline (already trimmed below, but this avoids handing
            // it to the parsers).
            if line_buffer.last() == Some(&b'\n') {
                line_buffer.pop();
            }
            if self.process_line(line_buffer, occurrences)? == LineOutcome::EndOfStack {
                return Ok(false);
            }
        }
    }

    /// Process one line of input (without its trailing newline).
    ///
    /// Returns [`LineOutcome::EndOfStack`] if the line ended a stack, which tells the
    /// caller to return to the top-level context (the same as reaching the end of the
    /// data for the purposes of the `CollapsePrivate` contract).
    fn process_line(
        &mut self,
        bytes: &[u8],
        occurrences: &mut Occurrences,
    ) -> io::Result<LineOutcome> {
        // Fast path: pure ASCII (the norm) skips UTF-8 validation entirely, since
        // ASCII is a subset of UTF-8. Non-ASCII lines pay for a validating decode.
        let ascii = bytes.is_ascii();
        let line = if ascii {
            // SAFETY: ASCII is a subset of UTF-8.
            unsafe { std::str::from_utf8_unchecked(bytes) }
        } else {
            match std::str::from_utf8(bytes) {
                Ok(line) => line,
                Err(_) => return self.process_lossy_line(bytes, occurrences),
            }
        };
        if line.starts_with('#') {
            return Ok(LineOutcome::Continue);
        }
        let line = line.trim_end();
        if line.is_empty() {
            self.after_event(occurrences);
            return Ok(LineOutcome::EndOfStack);
        }
        if self.in_event {
            self.on_stack_line(line, ascii);
        } else {
            assert!(self.stack.is_empty());
            self.on_event_line(line);
            if !self.stack.is_empty() {
                // we must have hit a combined event/stack line
                self.after_event(occurrences);
            }
        }
        Ok(LineOutcome::Continue)
    }

    /// Slow path for a line that is not valid UTF-8: convert it lossily and retry.
    fn process_lossy_line(
        &mut self,
        bytes: &[u8],
        occurrences: &mut Occurrences,
    ) -> io::Result<LineOutcome> {
        let line = String::from_utf8_lossy(bytes);
        if line.starts_with('#') {
            return Ok(LineOutcome::Continue);
        }
        let line = line.trim_end();
        if line.is_empty() {
            self.after_event(occurrences);
            return Ok(LineOutcome::EndOfStack);
        }
        if self.in_event {
            self.on_stack_line(line, false);
        } else {
            assert!(self.stack.is_empty());
            self.on_event_line(line);
            if !self.stack.is_empty() {
                // we must have hit a combined event/stack line
                self.after_event(occurrences);
            }
        }
        Ok(LineOutcome::Continue)
    }

    fn event_line_parts(line: &str) -> Option<(&str, &str, &str, usize)> {
        let mut word_start = 0;
        let mut all_digits = false;
        let mut last_was_space = false;
        let mut contains_slash_at = None;
        for (idx, c) in line.char_indices() {
            if c == ' ' {
                if all_digits && !last_was_space {
                    // found an all-digit word
                    let (pid, tid) = if let Some(slash) = contains_slash_at {
                        // found PID + TID
                        (&line[word_start..slash], &line[(slash + 1)..idx])
                    } else {
                        // found TID
                        ("?", &line[word_start..idx])
                    };
                    // also trim comm in case multiple spaces were used to separate
                    let comm = line[..(word_start - 1)].trim();
                    return Some((comm, pid, tid, idx + 1));
                }
                word_start = idx + 1;
                all_digits = true;
            } else if c == '/' {
                if all_digits {
                    contains_slash_at = Some(idx);
                }
            } else if c.is_ascii_digit() {
                // we're still all digits if we were all digits
            } else {
                all_digits = false;
                contains_slash_at = None;
            }
            last_was_space = c == ' ';
        }
        None
    }

    // we have an event line, like:
    //
    //     java 25607 4794564.109216: cycles:
    //     java 12688 [002] 6544038.708352: cpu-clock:
    //     V8 WorkerThread 25607 4794564.109216: cycles:
    //     java 24636/25607 [000] 4794564.109216: cycles:
    //     java 12688/12764 6544038.708352: cpu-clock:
    //     V8 WorkerThread 24636/25607 [000] 94564.109216: cycles:
    //     vote   913    72.176760:     257597 cycles:uppp:
    //     false 64414 20110.539270:      34467 cycles:u:  ffffffff9aa3c8de [unknown] ([unknown])
    fn on_event_line(&mut self, line: &str) {
        self.in_event = true;

        if let Some((comm, pid, tid, end)) = Self::event_line_parts(line) {
            let mut by_colons = line[end..].splitn(3, ':').skip(1);
            let event = by_colons.next().and_then(|period_and_event| {
                let mut it = period_and_event.rsplit(' ');
                let event_name = it.next();
                self.period = it.next().and_then(|s| s.parse::<u64>().ok());
                event_name
            });
            if let Some(event) = event {
                if let Some(ref event_filter) = self.event_filter {
                    if event != event_filter {
                        self.stack_filter = StackFilter::Skip;
                        return;
                    }
                } else {
                    // By default only show events of the first encountered event type.
                    // Merging together different types, such as instructions and cycles,
                    // produces misleading results.
                    logging::filtering_for_events_of_type(event);
                    self.event_filter = Some(event.to_string());
                }
            }

            // some event lines _include_ a stack line if the stack only has one frame.
            // in that case, the event will be followed by the stack.
            let single_stack = if let Some(post_event) = by_colons.next() {
                // we need to deal with a couple of cases here:
                //
                //     vote   913    72.176760:     257597 cycles:uppp:
                //     false 64414 20110.539270:      34467 cycles:u:  ffffffff9aa3c8de [unknown] ([unknown])
                //     false 64414 20110.539270:      34467 cycles:  ffffffff9aa3c8de [unknown] ([unknown])
                //
                // the first should not be handled as a stack, whereas the latter two both should
                // the trick is going to be to trim until we encounter a space or a :, whichever
                // comes first, and then evaluate from there.
                let post_event_start = post_event.find([':', ' ']).map(|i| i + 1).unwrap_or(0);
                let post_event = post_event[post_event_start..].trim();
                if !post_event.is_empty() {
                    // we have a stack!
                    Some(post_event)
                } else {
                    None
                }
            } else {
                None
            };

            // XXX: re-use existing memory in pname if possible
            self.pname = comm.replace(' ', "_");
            if self.opt.include_tid {
                self.pname.push('-');
                self.pname.push_str(pid);
                self.pname.push('/');
                self.pname.push_str(tid);
            } else if self.opt.include_pid {
                self.pname.push('-');
                self.pname.push_str(pid);
            }
            self.pname_is_java = TIDY_JAVA && self.pname.starts_with("java");

            if let Some(stack_line) = single_stack {
                self.on_stack_line(stack_line, stack_line.is_ascii());
                self.in_event = false;
            }
        } else {
            logging::weird_event_line(line);
            self.in_event = false;
        }
    }

    fn stack_line_parts(line: &str, ascii: bool) -> Option<(&str, &str, &str)> {
        // Byte-level equivalent of:
        //     trim_start().splitn(2, ' ') -> pc.trim_end(), rest
        //     rest.rsplitn(2, ' ')        -> rawfunc.trim() (or " " if empty), module
        // without the iterator machinery, which otherwise dominates this hot path.
        //
        // When `ascii` is set (the caller already validated the line), pure ASCII byte
        // operations are used; otherwise we fall back to the `str` methods so that any
        // Unicode whitespace is treated exactly as before.
        let line = if ascii {
            let bytes = line.as_bytes();
            let start = bytes
                .iter()
                .position(|b| !is_ascii_whitespace(*b))
                .unwrap_or(bytes.len());
            &line[start..]
        } else {
            line.trim_start()
        };

        let space = line.find(' ')?;
        let pc = if ascii {
            ascii_trim_end(&line[..space])
        } else {
            line[..space].trim_end()
        };
        let rest = &line[(space + 1)..];

        let last_space = rest.rfind(' ')?;
        let mut module = &rest[(last_space + 1)..];

        // Module should always be wrapped in (), so remove those if they exist.
        // We first check for their existence because it's possible this is being
        // called from `is_applicable` on a non-perf profile. This both prevents
        // a panic if `module.len() < 1` and helps detect whether or not we're
        // parsing a `perf` profile and not something else.
        if !module.starts_with('(') || !module.ends_with(')') {
            return None;
        }
        module = &module[1..(module.len() - 1)];

        let raw = &rest[..last_space];
        let raw = if ascii { ascii_trim(raw) } else { raw.trim() };
        let rawfunc = match raw {
            // Sometimes there are two spaces between the pc and the (, like:
            //     7f1e2215d058  (/lib/x86_64-linux-gnu/libc-2.15.so)
            // In order to match the perl version, the rawfunc should be " ", and not "".
            "" => " ",
            s => s,
        };
        Some((pc, rawfunc, module))
    }

    // we have a stack line that shows one stack entry from the preceding event, like:
    //
    //     ffffffff8103ce3b native_safe_halt ([kernel.kallsyms])
    //     ffffffff8101c6a3 default_idle ([kernel.kallsyms])
    //     ffffffff81013236 cpu_idle ([kernel.kallsyms])
    //     ffffffff815bf03e rest_init ([kernel.kallsyms])
    //     ffffffff81aebbfe start_kernel ([kernel.kallsyms].init.text)
    //     7f533952bc77 _dl_check_map_versions+0x597 (/usr/lib/ld-2.28.so)
    //     7f53389994d0 [unknown] ([unknown])
    //                0 [unknown] ([unknown])
    fn on_stack_line(&mut self, line: &str, ascii: bool) {
        if matches!(
            self.stack_filter,
            StackFilter::Skip | StackFilter::SkipRemaining
        ) {
            return;
        }

        let Some((pc, mut rawfunc, module)) = Self::stack_line_parts(line, ascii) else {
            logging::weird_stack_line(line);
            return;
        };

        // Strip off symbol offsets (e.g. `foo+0x1f`), leaving `foo`.
        rawfunc = strip_symbol_offset(rawfunc);

        // skip process names?
        // see https://github.com/brendangregg/FlameGraph/blob/f857ebc94bfe2a9bfdc4f1536ebacfb7466f69ba/stackcollapse-perf.pl#L269
        if rawfunc.starts_with('(') {
            return;
        }

        let is_java = self.pname_is_java;
        let line_start = self.stack.len();

        // Support Java inlining by splitting on "->". After the first func, the
        // rest are annotated with "_[i]" to mark them as inlined.
        // See https://github.com/brendangregg/FlameGraph/pull/89.
        //
        // The whole symbol (everything before the stripped `+0x...` offset) is memoized
        // together with its module, so a repeated symbol costs one hash lookup and a few
        // `Arc` clones instead of re-parsing and re-tidying every component.
        //
        // `--addrs` embeds the per-sample `pc` into `[unknown]` frames, so those entries
        // would never repeat; disable the cache in that mode.
        let cacheable = self.cache_enabled && !self.opt.include_addrs;

        // The slot cache is only used once the full cache has proven worthwhile (i.e.
        // after the warmup window, when its hit rate is good). Populating it earlier
        // would allocate its (larger) array on inputs where the cache is about to be
        // disabled anyway, inflating peak memory for no benefit.
        let slot_ready = self.cache_hits + self.cache_misses >= FRAME_CACHE_WARMUP
            && self.cache_hits * 4 >= self.cache_misses;
        let slot_hit = if cacheable && slot_ready {
            self.slot_cache.get(rawfunc, module, is_java)
        } else {
            None
        };

        if let Some(cached) = slot_hit {
            // Already in `slot_cache`, and `push_line_frames` only clones when the
            // previous line was a different one.
            self.cache_hits += 1;
            let cached = cached.clone();
            self.push_line_frames(&cached);
        } else if cacheable {
            let cached = match self
                .frame_cache
                .get(rawfunc)
                .and_then(|entry| entry.variants.iter().find(|v| v.matches(module, is_java)))
                .cloned()
            {
                Some(cached) => {
                    self.cache_hits += 1;
                    if slot_ready {
                        self.slot_cache.put(rawfunc, module, is_java, cached.clone());
                    }
                    cached
                }
                None => {
                    self.cache_misses += 1;
                    let cached = std::sync::Arc::new(self.build_line(rawfunc, module, pc, is_java));
                    if self.cache_hits + self.cache_misses >= FRAME_CACHE_WARMUP
                        && self.cache_hits * 4 < self.cache_misses
                    {
                        // The cache isn't paying for itself on this input; stop
                        // populating it so we don't pay hashing costs for nothing.
                        // Free the memory too so that such inputs don't regress peak
                        // RSS versus the uncached code path.
                        self.cache_enabled = false;
                        self.frame_cache = FrameCache::default();
                        self.slot_cache.clear();
                    } else {
                        if self.frame_cache.len() >= FRAME_CACHE_MAX {
                            self.frame_cache = FrameCache::default();
                            self.slot_cache.clear();
                        }
                        match self.frame_cache.get_mut(rawfunc) {
                            Some(entry) => entry.variants.push(cached.clone()),
                            None => {
                                let mut entry = LineEntry::default();
                                entry.variants.push(cached.clone());
                                self.frame_cache.insert(rawfunc.into(), entry);
                            }
                        }
                        if slot_ready {
                            self.slot_cache.put(rawfunc, module, is_java, cached.clone());
                        }
                    }
                    cached
                }
            };
            self.push_line_frames(&cached);
        } else {
            let cached = std::sync::Arc::new(self.build_line(rawfunc, module, pc, is_java));
            self.push_line_frames(&cached);
        }

        if self.stack.len() > line_start {
            self.stack_lines.push((line_start, self.stack.len() - line_start));
        }

        if !self.opt.skip_after.is_empty()
            && self
                .opt
                .skip_after
                .iter()
                .any(|skip_after| rawfunc == *skip_after)
        {
            self.stack_filter = StackFilter::SkipRemaining;
        }
    }

    /// Push all frames of a resolved line onto the current event's stack.
    fn push_line_frames(&mut self, cached: &std::sync::Arc<CachedLine>) {
        let ptr = std::sync::Arc::as_ptr(cached) as usize;
        let line = if self.last_ref == Some(ptr) {
            (self.stack_refs.len() - 1) as u32
        } else {
            let index = self.stack_refs.len() as u32;
            self.stack_refs.push(cached.clone());
            self.last_ref = Some(ptr);
            index
        };
        for index in 0..cached.frames.len() {
            self.stack.push(Frame::new(line, index));
        }
    }

    /// Transform one stack-line symbol into a cache entry holding all of its frames.
    fn build_line(&self, rawfunc: &str, module: &str, pc: &str, is_java: bool) -> CachedLine {
        let mut arena = String::new();
        let mut frames = Vec::new();
        let mut inlined = false;
        for func in rawfunc.split("->") {
            let text = self.build_frame_text(func, module, pc, is_java, inlined);
            let start = arena.len();
            arena.push_str(&text);
            frames.push((start as u32, text.len() as u32));
            inlined = true;
        }
        CachedLine {
            module: module.into(),
            is_java,
            arena: arena.into_boxed_str(),
            frames: frames.into_boxed_slice(),
        }
    }

    /// Transform one function into its frame text, applying Rust demangling, module
    /// fallback, tidying and annotations.
    fn build_frame_text(
        &self,
        func: &str,
        module: &str,
        pc: &str,
        is_java: bool,
        inlined: bool,
    ) -> String {
        // perf mostly demangles Rust symbols,
        // but this will fix the things it gets wrong
        let func = common::fix_partially_demangled_rust_symbol(func);
        let func = with_module_fallback(module, &func, pc, self.opt.include_addrs);
        let func = tidy_generic(&func);
        let func = if is_java { tidy_java(func) } else { func };

        // Annotations
        //
        // detect inlined when we've already pushed frames from this stack line
        // detect kernel from the module name; eg, frames to parse include:
        //
        //     ffffffff8103ce3b native_safe_halt ([kernel.kallsyms])
        //     8c3453 tcp_sendmsg (/lib/modules/4.3.0-rc1-virtual/build/vmlinux)
        //     7d8 ipv4_conntrack_local+0x7f8f80b8 ([nf_conntrack_ipv4])
        //
        // detect jit from the module name; eg:
        //
        //     7f722d142778 Ljava/io/PrintStream;::print (/tmp/perf-19982.map)
        let suffix = annotation_suffix(
            module,
            &func,
            self.opt.annotate_kernel,
            self.opt.annotate_jit,
            inlined,
        );

        match suffix {
            Some(suffix) => {
                let mut text = String::with_capacity(func.len() + suffix.len());
                text.push_str(&func);
                text.push_str(suffix);
                text
            }
            None => match func {
                Cow::Borrowed(_) => func.into_owned(),
                Cow::Owned(s) => s,
            },
        }
    }

    /// Drop all frames accumulated for the current event, retaining allocations.
    fn reset_stack(&mut self) {
        self.stack.clear();
        self.stack_lines.clear();
        self.stack_refs.clear();
        self.last_ref = None;
    }

    fn after_event(&mut self, occurrences: &mut Occurrences) {
        // end of stack, so emit stack entry
        if !self.stack.is_empty() {
            // Reuse our own buffer instead of allocating a fresh `String` for each
            // event; repeated stacks avoid both the allocation and the copy.
            let mut stack_str = std::mem::take(&mut self.stack_string);
            stack_str.clear();
            let mut length = self.pname.len() + 1;
            for frame in &self.stack {
                let line = &self.stack_refs[frame.line as usize];
                length += line.frame(frame.index as usize).len() + 1;
            }
            stack_str.reserve(length);

            // If we skip remaining frames we want to skip pname as well.
            if self.stack_filter != StackFilter::SkipRemaining {
                // add the comm name
                stack_str.push_str(&self.pname);
                stack_str.push(';');
            }

            // Stack lines arrive leaf-first; emit them root-first.
            for &(start, count) in self.stack_lines.iter().rev() {
                for frame in &self.stack[start..start + count] {
                    let line = &self.stack_refs[frame.line as usize];
                    stack_str.push_str(line.frame(frame.index as usize));
                    stack_str.push(';');
                }
            }

            // self.stack is not empty, therefore stack_str has at least one frame followed by ';'
            stack_str.pop();

            // count it!
            occurrences.insert_or_add_str(&stack_str, self.period.unwrap_or(1));
            self.stack_string = stack_str;
        }

        // reset for the next event
        self.in_event = false;
        self.stack_filter = StackFilter::Keep;
        self.reset_stack();
        self.period = None;
    }
}

/// What processing a single line did to the collapser's stack context.
#[derive(Clone, Copy, PartialEq, Eq)]
enum LineOutcome {
    /// Keep reading lines in the current stack context.
    Continue,
    /// The line ended the current stack; return to the top-level context.
    EndOfStack,
}


// massage function name to be nicer
// NOTE: ignoring https://github.com/jvm-profiling-tools/perf-map-agent/pull/35
fn with_module_fallback<'a>(
    module: &str,
    func: &'a str,
    pc: &str,
    include_addrs: bool,
) -> Cow<'a, str> {
    if func != "[unknown]" {
        return Cow::Borrowed(func);
    }

    // try to use part of module name as function if unknown
    let func = match (module, include_addrs) {
        ("[unknown]", true) => "unknown",
        ("[unknown]", false) => {
            // no need to process this further
            return Cow::Borrowed(func);
        }
        (module, _) => {
            // use everything following last / of module as function name
            &module[module.rfind('/').map(|i| i + 1).unwrap_or(0)..]
        }
    };

    // output string is a bit longer than rawfunc but not much
    let mut res = String::with_capacity(func.len() + 12);

    res.push('[');
    res.push_str(func);
    if include_addrs {
        res.push_str(" <");
        res.push_str(pc);
        res.push_str(">]");
    } else {
        res.push(']');
    }

    Cow::Owned(res)
}

/// Remove argument lists and turn `;` into `:`.
///
/// Borrows the input when no change is required, which is the common case.
fn tidy_generic(func: &str) -> Cow<'_, str> {
    // remove argument list from function name, but _don't_ remove:
    //
    //  - Go method names like "net/http.(*Client).Do".
    //    see https://github.com/brendangregg/FlameGraph/pull/72
    //  - C++ anonymous namespace annotations.
    //    see https://github.com/brendangregg/FlameGraph/pull/93
    let bytes = func.as_bytes();
    let mut length_without_parameters = bytes.len();

    // All bytes that matter here are ASCII, so a byte scan is equivalent to the
    // character scan and skips UTF-8 decoding overhead. Multi-byte characters are all
    // >= 0x80 and so never match any of the cases below.
    let mut bracket_depth: i32 = 0;
    let mut last_dot_index = Option::<usize>::None;
    let mut has_semicolon = false;
    for (idx, &b) in bytes.iter().enumerate() {
        match b {
            b'<' | b'{' | b'[' => {
                bracket_depth += 1;
            }
            b'>' | b'}' | b']' | b')' => {
                bracket_depth -= 1;
            }
            b'(' => {
                // ignore parentheses inside Rust/C++ templates, or C++ lambda stacks {lambda(...)#1}
                // by only considering top-level parentheses
                if bracket_depth == 0 {
                    // Don't remove go functions starting with .(
                    let is_go_function = last_dot_index == Some(idx);
                    // Don't remove C++ anonymous namespaces
                    let is_anonymous_namespace = bytes[idx..].starts_with(b"(anonymous namespace)");
                    if !is_go_function && !is_anonymous_namespace {
                        // found start of parameter list
                        length_without_parameters = idx;
                        break;
                    }
                }
                bracket_depth += 1;
            }
            b'.' => {
                // insert index + 1 so we can associate it with the opening parentheses for Golang
                last_dot_index = Some(idx + 1);
            }
            b';' => has_semicolon = true,
            _ => (),
        }
    }

    // Note: `;` cannot appear in the truncated-away argument list in a way that changes
    // the outcome, because truncation happens first in the original implementation too.
    if length_without_parameters == bytes.len() && !has_semicolon {
        return Cow::Borrowed(func);
    }

    let mut replaced = func[..length_without_parameters].to_owned();
    if has_semicolon {
        // `;` is ASCII and cannot appear inside a multi-byte character, so a plain
        // replacement is safe and keeps the byte length unchanged.
        replaced = replaced.replace(';', ":");
    }

    // The perl version here strips ' and "; we don't do that.
    // see https://github.com/brendangregg/FlameGraph/commit/817c6ea3b92417349605e5715fe6a7cb8cbc9776
    Cow::Owned(replaced)
}

fn tidy_java(func: Cow<'_, str>) -> Cow<'_, str> {
    // along with tidy_generic converts the following:
    //     Lorg/mozilla/javascript/ContextFactory;.call(Lorg/mozilla/javascript/ContextAction;)Ljava/lang/Object;
    //     Lorg/mozilla/javascript/ContextFactory;.call(Lorg/mozilla/javascript/C
    //     Lorg/mozilla/javascript/MemberBox;.<init>(Ljava/lang/reflect/Method;)V
    // into:
    //     org/mozilla/javascript/ContextFactory:.call
    //     org/mozilla/javascript/ContextFactory:.call
    //     org/mozilla/javascript/MemberBox:.init
    if func.starts_with('L') && func.contains('/') {
        match func {
            Cow::Borrowed(s) => Cow::Borrowed(&s[1..]),
            Cow::Owned(mut s) => {
                s.remove(0);
                Cow::Owned(s)
            }
        }
    } else {
        func
    }
}

#[cfg(test)]
mod tests {
    use std::fs;
    use std::io::Read;
    use std::path::PathBuf;

    use once_cell::sync::Lazy;
    use pretty_assertions::assert_eq;
    use rand::prelude::*;

    use super::*;
    use crate::collapse::common;
    use crate::collapse::Collapse;
    use rand::rng;

    // Test some interesting edge cased for tidy_generic
    #[test]
    fn test_tidy_generic() {
        let test_expectations = [
            (
                "go/build.(*importReader).readByte",
                "go/build.(*importReader).readByte",
            ),
            ("foo<Vec::<usize>>(Vec<usize>)", "foo<Vec::<usize>>"),
            (".run()V", ".run"),
            ("base(BasicType) const", "base"),
            (
                "std::function<void (int, int)>::operator(int, int)",
                "std::function<void (int, int)>::operator",
            ),
            (
                "{lambda(int, int)#2}::operator()",
                "{lambda(int, int)#2}::operator",
            ),
            (
                "(anonymous namespace)::myBar()",
                "(anonymous namespace)::myBar",
            ),
            // Didn't see this anywhere, but it seems like some language may have [] brackets containing parentheses
            ("[(foo)]::bar()", "[(foo)]::bar"),
        ];

        for (input, expected) in test_expectations.iter() {
            assert_eq!(&tidy_generic(input), expected);
        }
    }

    static INPUT: Lazy<Vec<PathBuf>> = Lazy::new(|| {
        common::testing::check_flamegraph_git_submodule_initialised();
        [
            "./flamegraph/example-perf-stacks.txt.gz",
            "./flamegraph/test/perf-cycles-instructions-01.txt",
            "./flamegraph/test/perf-dd-stacks-01.txt",
            "./flamegraph/test/perf-funcab-cmd-01.txt",
            "./flamegraph/test/perf-funcab-pid-01.txt",
            "./flamegraph/test/perf-iperf-stacks-pidtid-01.txt",
            "./flamegraph/test/perf-java-faults-01.txt",
            "./flamegraph/test/perf-java-stacks-01.txt",
            "./flamegraph/test/perf-java-stacks-02.txt",
            "./flamegraph/test/perf-js-stacks-01.txt",
            "./flamegraph/test/perf-mirageos-stacks-01.txt",
            "./flamegraph/test/perf-numa-stacks-01.txt",
            "./flamegraph/test/perf-rust-Yamakaky-dcpu.txt",
            "./flamegraph/test/perf-vertx-stacks-01.txt",
            "./tests/data/collapse-perf/empty-line.txt",
            "./tests/data/collapse-perf/go-stacks.txt",
            "./tests/data/collapse-perf/java-inline.txt",
            "./tests/data/collapse-perf/weird-stack-line.txt",
            "./tests/data/collapse-perf/cpp-stacks-std-function.txt",
        ]
        .iter()
        .map(PathBuf::from)
        .collect::<Vec<_>>()
    });

    #[test]
    fn test_collapse_multi_perf() -> io::Result<()> {
        let mut folder = Folder::default();
        common::testing::test_collapse_multi(&mut folder, &INPUT)
    }

    #[test]
    fn test_collapse_multi_perf_simple() -> io::Result<()> {
        common::testing::check_flamegraph_git_submodule_initialised();
        let path = "./flamegraph/test/perf-cycles-instructions-01.txt";
        let mut file = fs::File::open(path)?;
        let mut bytes = Vec::new();
        file.read_to_end(&mut bytes)?;
        let mut folder = Folder::default();
        <Folder as Collapse>::collapse(&mut folder, &bytes[..], io::sink())
    }

    #[test]
    fn test_one_skip_after() -> io::Result<()> {
        let path = "./tests/data/collapse-perf/go-stacks.txt";
        let mut file = fs::File::open(path)?;
        let mut bytes = Vec::new();
        file.read_to_end(&mut bytes)?;
        let mut folder = {
            let options = Options {
                skip_after: vec!["main.init".to_string()],
                ..Default::default()
            };
            Folder::from(options)
        };
        let mut buf_actual = Vec::new();
        <Folder as Collapse>::collapse(&mut folder, &bytes[..], &mut buf_actual)?;
        let lines = std::str::from_utf8(&buf_actual[..]).unwrap().lines();

        // without `skip_after` some collapsed lines would look like:
        // go;[unknown];x_cgo_notify_runtime_init_done;runtime.main;main.init;...
        for line in lines {
            if line.contains("main.init") {
                assert!(line.starts_with("main.init;")); // we removed the frames above "main.init"
            }
        }
        Ok(())
    }

    #[test]
    fn test_multiple_skip_after() -> io::Result<()> {
        let path = "./tests/data/collapse-perf/go-stacks.txt";
        let mut file = fs::File::open(path)?;
        let mut bytes = Vec::new();
        file.read_to_end(&mut bytes)?;
        let mut folder = {
            let options = Options {
                skip_after: vec!["main.init".to_string(), "regexp.compile".to_string()],
                ..Default::default()
            };
            Folder::from(options)
        };
        let mut buf_actual = Vec::new();
        <Folder as Collapse>::collapse(&mut folder, &bytes[..], &mut buf_actual)?;
        let lines = std::str::from_utf8(&buf_actual[..]).unwrap().lines();

        for line in lines {
            if line.contains("regexp.compile") {
                // Collapse some other lines too, just to make sure it works.
                assert!(line.starts_with("regexp.compile;")); // we removed the frames above "regexp.compile"
            } else if line.contains("main.init") {
                // without `skip_after` some collapsed lines would look like:
                // go;[unknown];x_cgo_notify_runtime_init_done;runtime.main;main.init;...
                assert!(line.starts_with("main.init;")); // we removed the frames above "main.init"
            }
        }
        Ok(())
    }

    /// Varies the nstacks_per_job parameter and outputs the 10 fastests configurations by file.
    ///
    /// Command: `cargo test bench_nstacks_perf --release -- --ignored --nocapture`
    #[test]
    #[ignore]
    fn bench_nstacks_perf() -> io::Result<()> {
        let mut folder = Folder::default();
        common::testing::bench_nstacks(&mut folder, &INPUT)
    }

    #[test]
    #[ignore]
    /// Fuzz test the multithreaded collapser.
    ///
    /// Command: `cargo test fuzz_collapse_perf --release -- --ignored --nocapture`
    fn fuzz_collapse_perf() -> io::Result<()> {
        let seed = rng().random::<u64>();
        println!("Random seed: {}", seed);
        let mut rng = SmallRng::seed_from_u64(seed);

        let mut buf_actual = Vec::new();
        let mut buf_expected = Vec::new();
        let mut count = 0;

        let inputs = common::testing::read_inputs(&INPUT)?;

        loop {
            let nstacks_per_job = rng.random_range(1..=500);
            let options = Options {
                annotate_jit: rng.random(),
                annotate_kernel: rng.random(),
                event_filter: None,
                include_addrs: rng.random(),
                include_pid: rng.random(),
                include_tid: rng.random(),
                nthreads: rng.random_range(2..=32),
                skip_after: Vec::default(),
            };

            for (path, input) in inputs.iter() {
                buf_actual.clear();
                buf_expected.clear();

                let mut folder = {
                    let mut options = options.clone();
                    options.nthreads = 1;
                    Folder::from(options)
                };
                folder.nstacks_per_job = nstacks_per_job;
                <Folder as Collapse>::collapse(&mut folder, &input[..], &mut buf_expected)?;
                let expected = std::str::from_utf8(&buf_expected[..]).unwrap();

                let mut folder = Folder::from(options.clone());
                folder.nstacks_per_job = nstacks_per_job;
                <Folder as Collapse>::collapse(&mut folder, &input[..], &mut buf_actual)?;
                let actual = std::str::from_utf8(&buf_actual[..]).unwrap();

                if actual != expected {
                    eprintln!(
                        "Failed on file: {}\noptions: {:#?}\n",
                        path.display(),
                        options
                    );
                    assert_eq!(actual, expected);
                }
            }

            count += 1;
            if count % 10 == 0 {
                println!("Successfully ran {} fuzz tests.", count);
            }
        }
    }
}
