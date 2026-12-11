use std::borrow::Cow;
use std::io::{self, BufRead};

use ahash::{AHashMap, RandomState as AHashState};

use crate::collapse::common::{self, CollapsePrivate, Occurrences};
use crate::collapse::matcher::is_kernel;

const TIDY_GENERIC: bool = true;
const TIDY_JAVA: bool = true;

/// Size of each block in the [`FrameInterner`] string arena. Frames larger than
/// this get their own oversized block.
const INTERN_BLOCK_SIZE: usize = 32 * 1024;

/// Sentinel stored as the first element of an interned stack key when the
/// stack has no process-name frame (see [`Folder::after_event`]).
const NO_PNAME: u32 = u32::MAX;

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

/// Suffix applied to a base frame, in addition to whatever the frame already
/// contains.
#[derive(Clone, Copy, PartialEq)]
enum Annotation {
    None,
    Inline,
    Kernel,
    Jit,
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

/// Location of an interned frame inside the interner's string arena.
#[derive(Clone, Copy, Debug)]
struct FrameMeta {
    block: u32,
    offset: u32,
    len: u32,
}

/// Interns the fully formatted frame strings so that a frame that appears in
/// many samples is only ever allocated once.
///
/// Frame strings live in fixed-size arena blocks that are never moved once
/// allocated, so lookups can hand out borrowed `&str`s. A 64-bit hash gives
/// O(1) lookup; on the (astronomically unlikely, since the hasher is randomly
/// keyed) hash collision the full string is verified and collisions are kept
/// in a side table.
#[derive(Clone, Debug, Default)]
struct FrameInterner {
    hasher: AHashState,
    map: AHashMap<u64, u32>,
    collisions: Vec<(u64, u32)>,
    meta: Vec<FrameMeta>,
    blocks: Vec<Vec<u8>>,
}

impl FrameInterner {
    fn intern(&mut self, frame: &str) -> u32 {
        // Full-string hash: it reads the whole symbol but stays robust when
        // many long symbols share prefixes/suffixes/length and differ only in
        // their middle. Exact string comparison after lookup keeps results
        // correct regardless, and aHash collisions are astronomically rare.
        let hash = self.hasher.hash_one(frame);

        if let Some(&id) = self.map.get(&hash) {
            if self.str_of(id) == frame {
                return id;
            }
            // Kept for correctness on a genuine hash collision.
            if let Some((_, id)) = self
                .collisions
                .iter()
                .find(|(h, id)| *h == hash && self.str_of(*id) == frame)
                .copied()
            {
                return id;
            }
            let id = self.push_frame(frame);
            self.collisions.push((hash, id));
            return id;
        }

        let id = self.push_frame(frame);
        self.map.insert(hash, id);
        id
    }

    fn push_frame(&mut self, frame: &str) -> u32 {
        let bytes = frame.as_bytes();
        let (block, offset) = match self.blocks.last_mut() {
            Some(block) if block.len() + bytes.len() <= INTERN_BLOCK_SIZE => {
                let offset = block.len();
                block.extend_from_slice(bytes);
                (self.blocks.len() as u32 - 1, offset as u32)
            }
            _ => {
                // Either no block exists yet, the current block is full, or the
                // frame is larger than a whole block. Each case gets a fresh
                // block so that earlier blocks (and the references into them)
                // stay put.
                let mut block = Vec::with_capacity(bytes.len().max(INTERN_BLOCK_SIZE));
                block.extend_from_slice(bytes);
                self.blocks.push(block);
                (self.blocks.len() as u32 - 1, 0)
            }
        };
        let id = self.meta.len() as u32;
        self.meta.push(FrameMeta {
            block,
            offset,
            len: bytes.len() as u32,
        });
        id
    }

    fn str_of(&self, id: u32) -> &str {
        let meta = self.meta[id as usize];
        // SAFETY: only valid `&str` contents are ever interned, so the arena
        // slice is guaranteed to be valid UTF-8. This avoids re-validating on
        // every frame of every emitted stack.
        unsafe {
            std::str::from_utf8_unchecked(
                &self.blocks[meta.block as usize]
                    [meta.offset as usize..(meta.offset + meta.len) as usize],
            )
        }
    }
}

/// Interns whole frame-id sequences (one distinct folded stack) so that
/// aggregation can key on a single `u32` instead of an owned, heap-allocated
/// slice. Sequences are concatenated into one backing vector and addressed by
/// `(start, length)` ranges, which means emitting a stack needs no per-sample
/// allocation beyond the hash lookup.
#[derive(Clone, Debug, Default)]
struct StackInterner {
    hasher: AHashState,
    map: AHashMap<u64, u32>,
    collisions: Vec<(u64, u32)>,
    data: Vec<u32>,
    ranges: Vec<(u32, u32)>,
}

impl StackInterner {
    fn intern(&mut self, stack: &[u32]) -> u32 {
        let hash = self.hasher.hash_one(stack);
        if let Some(&id) = self.map.get(&hash) {
            if self.slice(id) == stack {
                return id;
            }
            if let Some((_, id)) = self
                .collisions
                .iter()
                .find(|(h, id)| *h == hash && self.slice(*id) == stack)
                .copied()
            {
                return id;
            }
            let id = self.push(stack);
            self.collisions.push((hash, id));
            return id;
        }
        let id = self.push(stack);
        self.map.insert(hash, id);
        id
    }

    fn push(&mut self, stack: &[u32]) -> u32 {
        let start = self.data.len() as u32;
        self.data.extend_from_slice(stack);
        let id = self.ranges.len() as u32;
        self.ranges.push((start, stack.len() as u32));
        id
    }

    fn slice(&self, id: u32) -> &[u32] {
        let (start, len) = self.ranges[id as usize];
        &self.data[start as usize..(start + len) as usize]
    }
}

/// A stack collapser for the output of `perf script`.
///
/// To construct one, either use `perf::Folder::default()` or create an [`Options`] and use
/// `perf::Folder::from(options)`.
pub struct Folder {
    // State...

    /// Arena of interned frame strings, shared across all samples processed by
    /// this folder. Frames are referenced through integer ids so that stacks
    /// themselves only need to store small integers.
    frames: FrameInterner,

    /// Arena for raw symbol segments and module names as they appear in the
    /// input (after offset stripping / partial Rust demangling). Integer ids
    /// into this arena are what the memo tables below key on, so repeated
    /// symbols never have to be re-scanned or re-copied.
    symbols: FrameInterner,

    /// Memo: (raw segment id, module id, pc id, addrs flag, java flag) -> the
    /// tidied base frame id (module fallback + generic/Java tidying, without
    /// the per-frame inline/kernel/jit annotation). Real perf traces consist
    /// overwhelmingly of a small set of repeated symbols, so this turns most
    /// frame processing into an integer map lookup.
    base_memo: AHashMap<[u32; 4], u32>,

    /// Memo: (base frame id, annotation) -> fully annotated frame id.
    annot_memo: AHashMap<[u32; 2], u32>,

    /// Interned ids of the `->`-split segments of each interned raw symbol, in
    /// leaf-first order. Indexed directly by raw-symbol id (these ids are
    /// dense), so steady-state frame parsing needs an array index rather than
    /// a hashmap lookup. A missing entry is computed on first sight.
    segment_table: Vec<Option<Box<[u32]>>>,

    /// Interner for whole frame-id sequences (distinct folded stacks).
    stack_interner: StackInterner,

    /// Aggregated sample counts keyed on interned stack ids, so the hot path
    /// only touches a `u32 -> u64` map after the first occurrence of a stack.
    counts: AHashMap<u32, u64>,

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

    /// Interned id of the current comm name, cached so [`Folder::after_event`]
    /// does not have to look it up for every sample.
    pname_id: Option<u32>,

    /// Whether to skip stack lines in this event.
    stack_filter: StackFilter,

    /// Function entries on the stack in this entry thus far, leaf first.
    stack: Vec<u32>,

    /// Frames produced by the stack line currently being parsed, in the order
    /// they are emitted by the `->` split (leaf first).
    line_frames: Vec<u32>,

    /// Reusable buffer for building a frame string before interning it.
    frame_buf: String,

    /// Scratch copy of a symbol's segment-id list while its frames are built.
    seg_buf: Vec<u32>,

    /// Scratch buffer holding the frame ids of the stack currently being
    /// interned in [`Folder::after_event`].
    key_buf: Vec<u32>,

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
            frames: FrameInterner::default(),
            symbols: FrameInterner::default(),
            base_memo: AHashMap::default(),
            annot_memo: AHashMap::default(),
            segment_table: Vec::default(),
            stack_interner: StackInterner::default(),
            counts: AHashMap::default(),
            event_filter: opt.event_filter.clone(),
            in_event: false,
            nstacks_per_job: common::DEFAULT_NSTACKS_PER_JOB,
            pname: String::default(),
            pname_id: None,
            stack_filter: StackFilter::Keep,
            stack: Vec::default(),
            line_frames: Vec::default(),
            frame_buf: String::default(),
            seg_buf: Vec::default(),
            key_buf: Vec::default(),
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
        let mut line_buffer = Vec::new();
        let eof = self.process_single_stack(&mut line_buffer, reader, occurrences)?;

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
        let mut line_buffer = Vec::new();
        while !self.process_single_stack(&mut line_buffer, &mut reader, occurrences)? {}

        // Reset state...
        self.in_event = false;
        self.stack_filter = StackFilter::Keep;
        self.stack.clear();

        // Worker threads each own a private id space, so they merge into the
        // shared occurrences map as fully formatted strings. A single-threaded
        // folder keeps its id-keyed aggregation and materialises it in
        // `write_output`.
        if occurrences.is_concurrent() {
            self.merge_into_occurrences(occurrences)?;
        }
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
                return Some(Self::stack_line_parts(line).is_some());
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
            frames: self.frames.clone(),
            // Workers share the raw-symbol and frame arenas plus the memo
            // tables (read-mostly; each worker only adds misses), so memoised
            // symbols stay memoised across threads.
            symbols: self.symbols.clone(),
            base_memo: self.base_memo.clone(),
            annot_memo: self.annot_memo.clone(),
            segment_table: self.segment_table.clone(),
            // Workers start with an empty aggregation: any stack the main
            // folder processed during `pre_process` stays in its own interner
            // and is merged into the shared output exactly once at the end.
            stack_interner: StackInterner::default(),
            counts: AHashMap::default(),
            event_filter: self.event_filter.clone(),
            in_event: false,
            nstacks_per_job: self.nstacks_per_job,
            pname: String::new(),
            pname_id: None,
            stack_filter: StackFilter::Keep,
            stack: Vec::default(),
            line_frames: Vec::default(),
            frame_buf: String::default(),
            seg_buf: Vec::default(),
            key_buf: Vec::default(),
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

    fn write_output(
        &mut self,
        occurrences: &mut Occurrences,
        writer: &mut dyn io::Write,
    ) -> io::Result<()> {
        if occurrences.is_concurrent() {
            // Multi-threaded runs: workers merged everything into the shared
            // occurrences map (plus whatever the main folder parsed during
            // `pre_process`), which owns the sorted output path.
            self.merge_into_occurrences(occurrences)?;
            occurrences.write_and_clear(writer)
        } else {
            // Single-threaded runs keep their id-keyed aggregation locally;
            // materialise and sort directly instead of round-tripping through
            // a full-string HashMap.
            self.write_local_stacks(writer)
        }
    }
}

impl Folder {
    /// Processes a stack. On success, returns `true` if at end of data; `false` otherwise.
    fn process_single_stack<R>(
        &mut self,
        line_buffer: &mut Vec<u8>,
        reader: &mut R,
        occurrences: &mut Occurrences,
    ) -> io::Result<bool>
    where
        R: io::BufRead,
    {
        loop {
            line_buffer.clear();
            if reader.read_until(0x0A, line_buffer)? == 0 {
                if !self.stack.is_empty() {
                    self.after_event(occurrences);
                }
                return Ok(true);
            }
            if line_buffer.starts_with(b"#") {
                continue;
            }
            // Fast path: the overwhelming majority of perf output is valid
            // UTF-8, so validate once and work with borrowed `&str` slices
            // instead of allocating a lossy `String` for every line. Invalid
            // UTF-8 still goes through the lossy conversion so its replacement
            // characters end up in the output exactly as before.
            let done = match std::str::from_utf8(line_buffer) {
                Ok(line) => self.handle_line(line, occurrences),
                Err(_) => {
                    let line = String::from_utf8_lossy(line_buffer);
                    self.handle_line(&line, occurrences)
                }
            };
            if done {
                return Ok(false);
            }
        }
    }

    /// Handles one decoded line. Returns `true` when the line terminated an
    /// event (so the caller has produced one complete stack), `false` when the
    /// reader should keep going.
    fn handle_line(&mut self, raw_line: &str, occurrences: &mut Occurrences) -> bool {
        let line = raw_line.trim_end();
        if line.is_empty() {
            self.after_event(occurrences);
            true
        } else if self.in_event {
            self.on_stack_line(line);
            false
        } else {
            assert!(self.stack.is_empty());
            self.on_event_line(line);
            if !self.stack.is_empty() {
                // we must have hit a combined event/stack line
                self.after_event(occurrences);
                true
            } else {
                // Either a normal event header (more lines follow) or a weird
                // event line that could not be parsed (the next event starts
                // on the following line).
                false
            }
        }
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

            // Re-use the existing pname allocation instead of replacing the String.
            self.pname.clear();
            for c in comm.chars() {
                if c == ' ' {
                    self.pname.push('_');
                } else {
                    self.pname.push(c);
                }
            }
            if self.opt.include_tid {
                self.pname.push('-');
                self.pname.push_str(pid);
                self.pname.push('/');
                self.pname.push_str(tid);
            } else if self.opt.include_pid {
                self.pname.push('-');
                self.pname.push_str(pid);
            }
            self.pname_id = Some(self.frames.intern(&self.pname));

            if let Some(stack_line) = single_stack {
                self.on_stack_line(stack_line);
                self.in_event = false;
            }
        } else {
            logging::weird_event_line(line);
            self.in_event = false;
        }
    }

    fn stack_line_parts(line: &str) -> Option<(&str, &str, &str)> {
        // Keep the exact Unicode trimming of the original implementation, but
        // locate the ASCII delimiters with byte scans instead of allocating
        // split iterators.
        let trimmed = line.trim_start();
        let bytes = trimmed.as_bytes();

        let pc_end = bytes.iter().position(|b| *b == b' ')?;
        // The pc token ends at the first space, so it cannot carry trailing
        // spaces; `trim_end` in the original code was a no-op in practice.
        let pc = &trimmed[..pc_end];

        let after_pc = &trimmed[pc_end + 1..];
        let last_space = after_pc
            .as_bytes()
            .iter()
            .rposition(|b| *b == b' ')?;
        let module_tok = &after_pc[last_space + 1..];

        // Module should always be wrapped in (), so remove those if they exist.
        // We first check for their existence because it's possible this is being
        // called from `is_applicable` on a non-perf profile. This both prevents
        // a panic if `module.len() < 1` and helps detect whether or not we're
        // parsing a `perf` profile and not something else.
        if !module_tok.starts_with('(') || !module_tok.ends_with(')') {
            return None;
        }
        let module = &module_tok[1..module_tok.len() - 1];

        let rawfunc = match after_pc[..last_space].trim() {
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
    fn on_stack_line(&mut self, line: &str) {
        let should_omit = matches!(
            self.stack_filter,
            StackFilter::Skip | StackFilter::SkipRemaining
        );
        if should_omit {
            return;
        }

        if let Some((pc, mut rawfunc, module)) = Self::stack_line_parts(line) {
            // Strip off symbol offsets. This must happen before the '(' skip
            // check and the partial Rust demangling below, both of which look
            // at the end of the symbol.
            if let Some(stripped) = strip_symbol_offset(rawfunc) {
                rawfunc = stripped;
            }

            // skip process names?
            // see https://github.com/brendangregg/FlameGraph/blob/f857ebc94bfe2a9bfdc4f1536ebacfb7466f69ba/stackcollapse-perf.pl#L269
            if rawfunc.starts_with('(') {
                return;
            }

            // perf mostly demangles Rust symbols,
            // but this will fix the things it gets wrong
            let rawfunc = common::fix_partially_demangled_rust_symbol(rawfunc);

            let is_java = TIDY_JAVA && self.pname.starts_with("java");
            let is_kernel = self.opt.annotate_kernel && is_kernel(module);
            let is_jit = self.opt.annotate_jit
                && ((module.starts_with("/tmp/perf-") && module.ends_with(".map"))
                    || (module.contains("/jitted-") && module.ends_with(".so")));
            let addrs = self.opt.include_addrs;
            let module_id = self.symbols.intern(module);

            self.line_frames.clear();

            let sym_id = self.symbols.intern(&rawfunc);
            if sym_id as usize >= self.segment_table.len()
                || self.segment_table[sym_id as usize].is_none()
            {
                self.build_symbol_segments(sym_id, &rawfunc);
            }
            // Copy the small id list: the per-segment helpers need `&mut self`,
            // which cannot borrow against `self.segment_table`.
            self.seg_buf.clear();
            self.seg_buf
                .extend_from_slice(self.segment_table[sym_id as usize].as_ref().unwrap());
            let nsegments = self.seg_buf.len();
            for depth in 0..nsegments {
                let part_id = self.seg_buf[depth];
                // Support Java inlining by splitting on "->". After the first
                // func, the rest are annotated with "_[i]" to mark them as
                // inlined.
                // See https://github.com/brendangregg/FlameGraph/pull/89.
                let base_id = self.base_frame_id(part_id, module_id, addrs, is_java, pc);
                let ann = if depth == 0 {
                    if is_kernel {
                        Annotation::Kernel
                    } else if is_jit {
                        Annotation::Jit
                    } else {
                        Annotation::None
                    }
                } else {
                    Annotation::Inline
                };
                let frame_id = self.annotated_id(base_id, ann);
                self.line_frames.push(frame_id);
            }
            debug_assert_eq!(nsegments, self.seg_buf.len());

            // Newest stack line ends up closest to the front of the leaf-first
            // stack. Within a line the `->` chain keeps its order (the first
            // segment is the leaf), matching the push_front/pop dance of the
            // original implementation.
            let old_stack = std::mem::take(&mut self.stack);
            self.stack
                .reserve(self.line_frames.len() + old_stack.len());
            self.stack.extend(self.line_frames.iter().copied());
            self.stack.extend(old_stack);

            if self
                .opt
                .skip_after
                .iter()
                .any(|skip_after| rawfunc == *skip_after)
            {
                self.stack_filter = StackFilter::SkipRemaining;
            }
        } else {
            logging::weird_stack_line(line);
        }
    }

    /// Applies the module fallback and the generic/Java tidying to one symbol
    /// segment, returning the un-annotated frame content.
    fn tidy_one_symbol<'a>(
        &self,
        module: &'a str,
        symbol: &'a str,
        pc: &'a str,
    ) -> Cow<'a, str> {
        if !TIDY_GENERIC {
            return with_module_fallback(module, symbol, pc, self.opt.include_addrs);
        }
        // The fallback is only ever owned for the rare `[unknown]` case; keep
        // the common borrowed path zero-copy and re-own the rare one.
        match with_module_fallback(module, symbol, pc, self.opt.include_addrs) {
            Cow::Borrowed(s) => tidy_generic(s),
            Cow::Owned(s) => Cow::Owned(tidy_generic(&s).into_owned()),
        }
    }

    /// Splits a newly seen raw symbol on its `->` separators once, caching the
    /// separator positions and the interned segment ids for later occurrences.
    fn build_symbol_segments(&mut self, sym_id: u32, rawfunc: &str) {
        let bytes = rawfunc.as_bytes();
        let mut positions = Vec::new();
        let mut i = 1;
        while i + 1 < bytes.len() {
            if bytes[i] == b'-' && bytes[i + 1] == b'>' {
                positions.push(i as u32);
                i += 2;
            } else {
                i += 1;
            }
        }

        let mut segment_ids = Vec::with_capacity(positions.len() + 1);
        let mut start = 0usize;
        for &arrow in &positions {
            let arrow = arrow as usize;
            let seg = &rawfunc[start..arrow];
            segment_ids.push(self.symbols.intern(seg));
            start = arrow + 2;
        }
        let tail = &rawfunc[start..];
        segment_ids.push(self.symbols.intern(tail));

        if self.segment_table.len() <= sym_id as usize {
            self.segment_table
                .resize_with(sym_id as usize + 1, || None);
        }
        self.segment_table[sym_id as usize] = Some(segment_ids.into_boxed_slice());
    }

    /// Returns the id of the tidied but un-annotated frame for one raw symbol
    /// segment, memoised on `(symbol, module, options[, pc])` so repeated
    /// symbols skip all scanning and allocation after their first appearance.
    /// The sampled pc only affects output for `[unknown]` frames with
    /// `include_addrs`, so it is excluded from the key everywhere else even
    /// though it differs on nearly every input line.
    fn base_frame_id(
        &mut self,
        sym_id: u32,
        module_id: u32,
        addrs: bool,
        is_java: bool,
        pc: &str,
    ) -> u32 {
        // Compute the pc-dependent key parts before taking any borrow on the
        // symbol arena, since interning the pc needs `&mut self.symbols`.
        let pc_matters = addrs && self.symbols.str_of(sym_id) == "[unknown]";
        let pc_id = if pc_matters {
            self.symbols.intern(pc)
        } else {
            0
        };
        let has_pc_bit = if pc_matters { 1u32 << 2 } else { 0 };
        let flags = (addrs as u32) | ((is_java as u32) << 1) | has_pc_bit;
        let key = [sym_id, module_id, pc_id, flags];
        if let Some(&id) = self.base_memo.get(&key) {
            return id;
        }

        // Memo miss: do the full tidy pipeline once for this symbol.
        let symbol = self.symbols.str_of(sym_id);
        let module = self.symbols.str_of(module_id);
        let base_string = {
            let tidied = self.tidy_one_symbol(module, symbol, pc);
            if is_java {
                tidy_java(&tidied).to_owned()
            } else {
                tidied.into_owned()
            }
        };
        let id = self.frames.intern(&base_string);
        self.base_memo.insert(key, id);
        id
    }

    /// Returns the id of a base frame with the given annotation applied,
    /// memoised so the suffix string is only ever built once per
    /// `(base, annotation)` pair.
    fn annotated_id(&mut self, base_id: u32, ann: Annotation) -> u32 {
        if ann == Annotation::None {
            return base_id;
        }
        let key = [base_id, ann as u32];
        if let Some(&id) = self.annot_memo.get(&key) {
            return id;
        }

        let annotated = {
            let base = self.frames.str_of(base_id);
            self.frame_buf.clear();
            self.frame_buf.push_str(base);
            match ann {
                Annotation::Inline => {
                    if !base.contains("_[i]") {
                        self.frame_buf.push_str("_[i]"); // inlined
                    }
                }
                Annotation::Kernel => {
                    self.frame_buf.push_str("_[k]"); // kernel
                }
                Annotation::Jit => {
                    if !base.contains("_[j]") {
                        self.frame_buf.push_str("_[j]"); // jitted
                    }
                }
                Annotation::None => unreachable!(),
            }
            self.frame_buf.clone()
        };
        let id = self.frames.intern(&annotated);
        self.annot_memo.insert(key, id);
        id
    }

    fn after_event(&mut self, _occurrences: &mut Occurrences) {
        // end of stack, so emit stack entry
        if !self.stack.is_empty() {
            // If we skip remaining frames we want to skip pname as well.
            let with_pname = self.stack_filter != StackFilter::SkipRemaining;
            self.key_buf.clear();
            self.key_buf.push(if with_pname {
                self.pname_id.unwrap_or(NO_PNAME)
            } else {
                NO_PNAME
            });
            self.key_buf.extend_from_slice(&self.stack);
            let stack_id = self.stack_interner.intern(&self.key_buf);
            *self.counts.entry(stack_id).or_insert(0) += self.period.unwrap_or(1);
        }

        // reset for the next event
        self.in_event = false;
        self.stack_filter = StackFilter::Keep;
        self.stack.clear();
        self.period = None;
    }

    /// Materialises this folder's id-keyed stacks into the shared occurrences
    /// map. Used by worker threads and by `write_output` for any stacks the
    /// main folder aggregated during pre-processing.
    fn merge_into_occurrences(&mut self, occurrences: &mut Occurrences) -> io::Result<()> {
        let drained: Vec<(u32, u64)> = self.counts.drain().collect();
        let mut stack_str = String::new();
        for (stack_id, count) in drained {
            stack_str.clear();
            let key = self.stack_interner.slice(stack_id);
            self.reserve_key_string(key, &mut stack_str);
            Self::materialize_key(&self.frames, key, &mut stack_str);
            occurrences.insert_or_add(std::mem::take(&mut stack_str), count);
        }
        Ok(())
    }

    /// Writes the single-threaded aggregation. Strings are only built once per
    /// distinct stack and sorting happens on the materialised lines, yielding
    /// exactly the previous output ordering.
    fn write_local_stacks(&mut self, writer: &mut dyn io::Write) -> io::Result<()> {
        let drained: Vec<(u32, u64)> = self.counts.drain().collect();
        let mut contents = Vec::with_capacity(drained.len());
        let mut stack_str = String::new();
        for (stack_id, count) in drained {
            stack_str.clear();
            let key = self.stack_interner.slice(stack_id);
            self.reserve_key_string(key, &mut stack_str);
            Self::materialize_key(&self.frames, key, &mut stack_str);
            contents.push((std::mem::take(&mut stack_str), count));
        }
        // Every materialised stack string is unique (identical stacks were
        // merged during aggregation), so an unstable sort yields exactly the
        // same ordering as a stable one while avoiding its extra bookkeeping.
        contents.sort_unstable();
        let mut buf = Vec::new();
        use std::io::Write as _;
        for (key, value) in contents {
            buf.clear();
            writeln!(buf, "{} {}", key, value)?;
            writer.write_all(&buf)?;
        }
        writer.flush()
    }

    /// Grows `out` so it can hold the materialised form of `key` without
    /// reallocating while frames are appended.
    fn reserve_key_string(&self, key: &[u32], out: &mut String) {
        let mut needed = 0usize;
        for (i, &id) in key.iter().enumerate() {
            if i == 0 && id == NO_PNAME {
                continue;
            }
            needed += self.frames.str_of(id).len() + 1;
        }
        if out.capacity() < needed {
            out.reserve(needed - out.len());
        }
    }

    fn materialize_key(frames: &FrameInterner, key: &[u32], out: &mut String) {
        let mut first = true;
        for &id in key {
            if first {
                first = false;
                if id != NO_PNAME {
                    out.push_str(frames.str_of(id));
                    out.push(';');
                }
            } else {
                out.push_str(frames.str_of(id));
                out.push(';');
            }
        }
        // Keys always contain at least one stack frame, so the string ends
        // with the trailing ';' added after the last frame.
        out.pop();
    }
}

/// Strips a trailing `+0x..` symbol offset when the suffix is entirely made of
/// hex digits. Returns the shortened symbol, or `None` when there is no valid
/// offset to strip.
///
/// The offset always sits at the very end of the symbol, so only the trailing
/// bytes are inspected instead of scanning the whole (often very long) name.
fn strip_symbol_offset(symbol: &str) -> Option<&str> {
    let bytes = symbol.as_bytes();
    if bytes.len() < 4 {
        return None;
    }
    let mut end = bytes.len();
    while end > 0 && bytes[end - 1].is_ascii_hexdigit() {
        end -= 1;
    }
    // The original accepts an empty hex suffix (`.all()` on an empty iterator
    // is true), so a bare trailing "+0x" is stripped as well.
    if end >= 3 && &bytes[end - 3..end] == b"+0x" {
        Some(&symbol[..end - 3])
    } else {
        None
    }
}

// massage function name to be nicer
// NOTE: ignoring https://github.com/jvm-profiling-tools/perf-map-agent/pull/35
fn with_module_fallback<'a>(
    module: &'a str,
    func: &'a str,
    pc: &'a str,
    include_addrs: bool,
) -> Cow<'a, str> {
    if func != "[unknown]" {
        return Cow::Borrowed(func);
    }

    // try to use part of module name as function if unknown
    let (func, with_addr) = match (module, include_addrs) {
        ("[unknown]", true) => ("unknown", true),
        ("[unknown]", false) => {
            // no need to process this further
            return Cow::Borrowed(func);
        }
        (module, include_addrs) => {
            // use everything following last / of module as function name
            (
                &module[module
                    .as_bytes()
                    .iter()
                    .rposition(|b| *b == b'/')
                    .map(|i| i + 1)
                    .unwrap_or(0)..],
                include_addrs,
            )
        }
    };

    if !with_addr {
        let mut res = String::with_capacity(func.len() + 2);
        res.push('[');
        res.push_str(func);
        res.push(']');
        Cow::Owned(res)
    } else {
        // output string is a bit longer than rawfunc but not much
        let mut res = String::with_capacity(func.len() + pc.len() + 5);
        res.push('[');
        res.push_str(func);
        res.push_str(" <");
        res.push_str(pc);
        res.push_str(">]");
        Cow::Owned(res)
    }
}

fn tidy_generic(func: &str) -> Cow<'_, str> {
    // remove argument list from function name, but _don't_ remove:
    //
    //  - Go method names like "net/http.(*Client).Do".
    //    see https://github.com/brendangregg/FlameGraph/pull/72
    //  - C++ anonymous namespace annotations.
    //    see https://github.com/brendangregg/FlameGraph/pull/93
    //
    // Every character that affects the bracket state machine is ASCII, so
    // scanning bytes gives the same indices as scanning chars while avoiding
    // UTF-8 decoding of the (often very long) template arguments. The same
    // pass also tracks any ';' that needs to become a ':', so a typical symbol
    // is only walked once.
    let bytes = func.as_bytes();
    let mut bracket_depth = 0isize;
    let mut last_dot_index = Option::<usize>::None;
    let mut length_without_parameters = func.len();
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
                    let is_anonymous_namespace = func[idx..].starts_with("(anonymous namespace)");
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
            b';' => {
                has_semicolon = true;
            }
            _ => (),
        };
    }

    let truncated = &func[..length_without_parameters];

    // The perl version here strips ' and "; we don't do that.
    // see https://github.com/brendangregg/FlameGraph/commit/817c6ea3b92417349605e5715fe6a7cb8cbc9776
    if !has_semicolon {
        Cow::Borrowed(truncated)
    } else {
        // ';' only ever occurs as a standalone ASCII character, so the result
        // has the same length as the input.
        let mut res = String::with_capacity(truncated.len());
        for b in truncated.bytes() {
            if b == b';' {
                res.push(':');
            } else {
                res.push(b as char);
            }
        }
        Cow::Owned(res)
    }
}

fn tidy_java(func: &str) -> &str {
    // along with tidy_generic converts the following:
    //     Lorg/mozilla/javascript/ContextFactory;.call(Lorg/mozilla/javascript/ContextAction;)Ljava/lang/Object;
    //     Lorg/mozilla/javascript/ContextFactory;.call(Lorg/mozilla/javascript/C
    //     Lorg/mozilla/javascript/MemberBox;.<init>(Ljava/lang/reflect/Method;)V
    // into:
    //     org/mozilla/javascript/ContextFactory:.call
    //     org/mozilla/javascript/ContextFactory:.call
    //     org/mozilla/javascript/MemberBox:.init
    if func.starts_with('L') && func.contains('/') {
        &func[1..]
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
            assert_eq!(&tidy_generic(input).as_ref(), expected);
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
