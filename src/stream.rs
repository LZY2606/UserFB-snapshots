//! Partial JSON fed in pieces, as it arrives from a stream.
//!
//! LLM tool calls stream their arguments as a JSON document cut into arbitrary deltas. Callers
//! want to show (or validate) the arguments so far after every delta, which is what
//! [`PartialMode`] gives for a single buffer; [`PartialJson`] keeps that buffer for them.
//!
//! After every [`PartialJson::feed`] the result is exactly what
//! [`JsonValue::parse_with_config`] gives for all the bytes fed so far, with `allow_inf_nan`
//! off and the stream's [`PartialMode`]:
//!
//! * `Ok(value)` is returned as `Ok(Some(value))`;
//! * an error that only means more input is needed before there is any value at all (an empty
//!   or whitespace-only prefix, a top-level `tru`, `-`, ...) is returned as `Ok(None)`;
//! * any other error is returned as `Err`, with the same error type and index. The stream is
//!   then finished: every later `feed` returns the same error.
//!
//! How the bytes were cut into deltas must never make a difference, so rather than re-parsing
//! the whole buffer after every delta this is a single incremental parse: each feed resumes at
//! the byte the previous one stopped at, driving the same [`Parser`](crate::Parser) and string
//! and number decoders the one-piece parser uses. Every byte of the document is scanned once.
//!
//! Every value that completes is written straight into one live value tree. The open container
//! stack only records where in that tree parsing is, so updating it walks the nesting depth
//! (independent of document size) through [`Arc::make_mut`], and a snapshot is just a clone of
//! the root [`Arc`]: completed subtrees and strings are shared, never copied. The still-growing
//! tail leaf lives in an "active slot" of the innermost container and is updated in place.

use std::borrow::Cow;
use std::sync::Arc;

use crate::errors::{DEFAULT_RECURSION_LIMIT, JsonError, JsonErrorType};
use crate::number_decoder::{AbstractNumberDecoder, NumberAny, NumberInt};
use crate::parse::{Parser, Peek};
use crate::string_decoder::{IncrementalString, StringEvent};
use crate::value::JsonValue;
use crate::PartialMode;

#[derive(Clone, Copy, PartialEq, Eq)]
enum FrameKind {
    Array,
    Object,
}

/// One open container's position in the live value tree. The data itself lives in the tree; a
/// frame only remembers the grammar state needed to resume after an arbitrary cut.
struct Frame {
    kind: FrameKind,
    /// Whether this container's nesting depth has already been counted against the recursion
    /// limit. A container only counts once it actually has a first member, matching
    /// `take_value_recursive`: an empty or still-unopened container never recurses.
    depth_checked: bool,
    /// Object only: the decoded key waiting for its value, if the colon has been consumed.
    pending_key: Option<String>,
    /// Whether the innermost container currently holds an in-progress tail leaf in its last slot
    /// (an open trailing string, or a still-growing number). The slot is replaced as the leaf
    /// grows and removed if it stops being a value (e.g. `1` becoming the incomplete `1.`).
    active: bool,
    /// Array only: a comma was consumed and the next element is awaited, so a `]` now is a
    /// trailing comma rather than the close of an empty array.
    after_comma: bool,
}

#[derive(Clone, Copy)]
enum IdentKind {
    True,
    False,
    Null,
}

/// Where the incremental parse is between feeds. Each "waiting" state remembers the exact
/// grammar position, so a feed cut anywhere resumes exactly where a one-piece parse would be.
enum State {
    /// Positioned at the first byte of a value: the root, an array element, or an object
    /// member's value after its colon.
    Start,
    /// A value whose first byte was already classified, awaiting its body.
    Value(Peek),
    /// Inside an unterminated string, either a value or an object key.
    InString {
        string: IncrementalString,
        is_key: bool,
    },
    /// Inside a number token that has not met a terminating byte yet.
    InNumber {
        start: usize,
        first: u8,
        cached: Option<JsonValue<'static>>,
    },
    /// Inside a `true`/`false`/`null` identifier cut off by the end of the buffer.
    PendingIdent {
        start: usize,
        kind: IdentKind,
    },
    /// A completed leaf was written and its container step (comma/close) now needs to run.
    Step,
    /// A container's separator (comma) was already consumed and the next member value is
    /// awaited, or an array/object is open and its first member is awaited. Unlike [`State::Step`],
    /// the parser is positioned at the value itself, not at a comma or closing bracket.
    AwaitValue,
    /// An object consumed a comma and awaits its next key.
    AwaitKey,
    /// A key string closed but its colon has not been consumed yet.
    AwaitColon,
    /// The root value is complete; in partial mode everything after it is ignored.
    Done,
    /// A hard error was reported; the stream is finished.
    Errored,
}

/// All the parse state, kept apart from the byte buffer so a feed can borrow the buffer while
/// driving the state.
struct Engine {
    mode: PartialMode,
    /// Parser position in the buffer, carried across feeds.
    index: usize,
    /// The single live value tree. Completed values are written here once; the snapshot shares it.
    root: Option<JsonValue<'static>>,
    /// Open-container path into `root`, outermost first.
    frames: Vec<Frame>,
    state: State,
    error: Option<JsonError>,
    /// An error for the current feed only, returned without finishing the stream: an open
    /// trailing string's definite UTF-8 error, which a later feed's control character or escape
    /// may still supersede.
    soft_error: Option<JsonError>,
    /// The answer returned to callers: `root` shared by an `Arc`, with any tail leaf applied.
    snapshot: Option<JsonValue<'static>>,
    /// Length of the active trailing string already appended into the live tree's active slot,
    /// letting `sync_active_string` add only the new bytes.
    active_str_synced_len: usize,
}

impl Engine {
    fn new(mode: PartialMode) -> Self {
        Self {
            mode,
            index: 0,
            root: None,
            frames: Vec::new(),
            state: State::Start,
            error: None,
            soft_error: None,
            snapshot: None,
            active_str_synced_len: 0,
        }
    }

    /// Drive the state machine over every newly available byte. Returns whether nothing
    /// structural changed, i.e. the feed only extended the open tail string or number.
    fn drive(&mut self, data: &[u8]) -> Result<bool, JsonError> {
        let mut parser = Parser::new(data);
        parser.set_index(self.index);
        // Drop the previous snapshot so every Arc on the live tree is uniquely owned again and
        // in-place `make_mut` updates never copy. The snapshot is rebuilt before returning.
        self.snapshot = None;
        self.soft_error = None;
        let result = self.run(&mut parser);
        self.index = parser.index();
        result
    }

    fn run(&mut self, parser: &mut Parser<'_>) -> Result<bool, JsonError> {
        let mut progressed = false;
        loop {
            match &mut self.state {
                // Positioned at the first byte of a value: the root (`Start`), or a container's
                // first/next member after its separator (`AwaitValue`).
                State::Start | State::AwaitValue => {
                    // An array's closing `]` while it is waiting for an element. Before any comma
                    // that ends an empty array; after a comma it is a trailing-comma error, with
                    // the index `array_step` would report.
                    if self.top_is(FrameKind::Array)
                        && parser.peek().is_ok_and(|peek| peek.into_inner() == b']')
                    {
                        let at = parser.index();
                        if self.frames.last().is_some_and(|f| f.after_comma) {
                            return self.fail(JsonError::new(JsonErrorType::TrailingComma, at));
                        }
                        parser.set_index(at + 1);
                        self.close_container();
                        // The closed container is itself a completed member: run its parent's step.
                        self.state = State::Step;
                        progressed = true;
                        continue;
                    }
                    match parser.peek() {
                        Ok(peek) => self.state = State::Value(peek),
                        Err(e) if e.allowed_if_partial() => return Ok(!progressed),
                        Err(e) => return self.fail(e),
                    }
                }
                State::Value(peek) => {
                    let peek = *peek;
                    self.begin_value(parser, peek)?;
                    progressed = true;
                }
                State::InString { string, is_key } => {
                    let is_key = *is_key;
                    let event = string.drive(parser.data());
                    match event {
                        Ok(StringEvent::Open) => {
                            // Only an unterminated value string in trailing-string mode exposes a
                            // recorded UTF-8 error as a (non-terminal) answer; other open strings
                            // just pause, with their EOF error mapping to `None`.
                            let soft = (!is_key && self.mode.allow_trailing_str())
                                .then(|| string.pending_utf8_error())
                                .flatten();
                            let prefix = string.valid_prefix().to_owned();
                            if !is_key && self.mode.allow_trailing_str() {
                                self.soft_error = soft;
                                self.sync_active_string(&prefix);
                            }
                            return Ok(!progressed);
                        }
                        Ok(StringEvent::Closed) => {
                            let next = string.next_index();
                            let value = JsonValue::Str(Cow::Owned(string.valid_prefix().to_owned()));
                            parser.set_index(next);
                            self.close_string(parser, is_key, value)?;
                            progressed = true;
                        }
                        // An unterminated string pauses in every mode: the EOF errors are
                        // "incomplete" signals whichever mode is on, and the snapshot decides
                        // whether an open string is a value (only trailing-string mode).
                        Err(e) if e.allowed_if_partial() => return Ok(!progressed),
                        Err(e) => return self.fail(e),
                    }
                }
                State::InNumber { start, first, cached } => {
                    let (start, first) = (*start, *first);
                    match NumberAny::decode(parser.data(), start, first, false) {
                        Ok((number, end)) if end < parser.data().len() => {
                            parser.set_index(end);
                            let value = number_into_value(number);
                            // A number that reaches a terminator is a finished leaf: turn any
                            // active slot into a permanent member, else write it now.
                            self.commit_active_or_write(value);
                            self.state = State::Step;
                            progressed = true;
                        }
                        Ok((number, _end)) => {
                            // The token runs to the end of the buffer: it may still grow.
                            let value = number_into_value(number);
                            *cached = Some(value.clone());
                            self.set_active_leaf(value);
                            return Ok(!progressed);
                        }
                        Err(e) if e.allowed_if_partial() => {
                            // The prefix is not itself a complete token (`-`, `1.`, `1e`, ...):
                            // a one-piece parse reports the same incomplete error and yields no
                            // leaf, so drop the value an earlier, shorter prefix used to have
                            // (e.g. the `1` that `1.` grew out of).
                            *cached = None;
                            self.clear_active_leaf();
                            return Ok(!progressed);
                        }
                        Err(e) => {
                            // `take_value` maps a non-number peek's number error to ExpectedSomeValue.
                            self.clear_active_leaf();
                            if Peek::new(first).is_num() {
                                return self.fail(e);
                            }
                            return self.fail(JsonError::new(JsonErrorType::ExpectedSomeValue, start));
                        }
                    }
                }
                State::PendingIdent { start, kind } => {
                    let (start, kind) = (*start, *kind);
                    parser.set_index(start);
                    let result = match kind {
                        IdentKind::True => parser.consume_true(),
                        IdentKind::False => parser.consume_false(),
                        IdentKind::Null => parser.consume_null(),
                    };
                    match result {
                        Ok(()) => {
                            let value = match kind {
                                IdentKind::True => JsonValue::Bool(true),
                                IdentKind::False => JsonValue::Bool(false),
                                IdentKind::Null => JsonValue::Null,
                            };
                            self.write_leaf(value);
                            self.state = State::Step;
                            progressed = true;
                        }
                        Err(e) if e.allowed_if_partial() => return Ok(!progressed),
                        Err(e) => return self.fail(e),
                    }
                }
                State::Step => {
                    if self.step(parser)? {
                        return Ok(!progressed);
                    }
                    progressed = true;
                }
                State::AwaitKey => {
                    if self.begin_key(parser)? {
                        return Ok(!progressed);
                    }
                }
                State::AwaitColon => match parser.expect_colon() {
                    Ok(()) => self.state = State::AwaitValue,
                    Err(e) if e.allowed_if_partial() => return Ok(!progressed),
                    Err(e) => return self.fail(e),
                },
                State::Done => {
                    if !self.mode.is_active()
                        && let Err(e) = parser.finish()
                    {
                        return self.fail(e);
                    }
                    return Ok(!progressed);
                }
                State::Errored => unreachable!("an errored stream returns before driving"),
            }
        }
    }

    fn top_is(&self, kind: FrameKind) -> bool {
        self.frames.last().is_some_and(|f| f.kind == kind)
    }

    /// Start consuming the value `peek` points at.
    fn begin_value(&mut self, parser: &mut Parser<'_>, peek: Peek) -> Result<(), JsonError> {
        // A value that is a member makes the container on top of the stack count towards the
        // recursion depth; only containers that actually have a member are counted, and the root
        // container itself never is. This mirrors `take_value_recursive`.
        if !self.frames.is_empty() {
            self.enter_member(parser)?;
        }
        match peek {
            Peek::True | Peek::False | Peek::Null => {
                let kind = match peek {
                    Peek::True => IdentKind::True,
                    Peek::False => IdentKind::False,
                    _ => IdentKind::Null,
                };
                self.state = State::PendingIdent {
                    start: parser.index(),
                    kind,
                };
                Ok(())
            }
            Peek::String => {
                // `peek` positioned the parser on the opening quote; only trailing-string mode
                // turns an unterminated value string into a value.
                let string = IncrementalString::new(parser.index() + 1, self.mode.allow_trailing_str());
                self.state = State::InString {
                    string,
                    is_key: false,
                };
                Ok(())
            }
            Peek::Array => match parser.array_first() {
                Ok(None) => {
                    self.open_container(FrameKind::Array);
                    // An immediately empty array is a finished value.
                    self.close_container();
                    self.state = State::Step;
                    Ok(())
                }
                Ok(Some(next)) => {
                    self.open_container(FrameKind::Array);
                    self.state = State::Value(next);
                    Ok(())
                }
                // `[` followed by EOF: the one-piece partial parse returns an empty array, so
                // keep an open container; `parser` is already positioned past the bracket. The
                // frame only counts against the recursion limit once it has an element.
                Err(e) if e.allowed_if_partial() => {
                    self.open_container(FrameKind::Array);
                    self.state = State::AwaitValue;
                    Ok(())
                }
                Err(e) => self.fail(e),
            },
            Peek::Object => {
                // Open the object manually rather than via `Parser::object_first`, which reads
                // the key and colon atomically: a cut between them would lose the consumed key.
                parser.set_index(parser.index() + 1);
                self.open_container(FrameKind::Object);
                match parser.peek() {
                    // `{}` closes immediately.
                    Ok(peek) if peek.into_inner() == b'}' => {
                        parser.set_index(parser.index() + 1);
                        self.close_container();
                        self.state = State::Step;
                        Ok(())
                    }
                    Ok(Peek::String) => {
                        // Keys always decode strictly.
                        let string = IncrementalString::new(parser.index() + 1, false);
                        self.state = State::InString {
                            string,
                            is_key: true,
                        };
                        Ok(())
                    }
                    Ok(_) => self.fail(JsonError::new(JsonErrorType::KeyMustBeAString, parser.index())),
                    // EOF right after `{`: an empty object so far, key starts next feed.
                    Err(e) if e.allowed_if_partial() => {
                        self.state = State::AwaitKey;
                        Ok(())
                    }
                    Err(e) => self.fail(e),
                }
            }
            _ => {
                // Anything else is a number; `NumberAny` reproduces the one-piece classification
                // (int, big int, float) and every number error.
                self.state = State::InNumber {
                    start: parser.index(),
                    first: peek.into_inner(),
                    cached: None,
                };
                Ok(())
            }
        }
    }

    /// Enforce the recursion limit the same way `take_value_recursive`'s `push_recursion!` does:
    /// a container is pushed onto the recursion stack only when it starts parsing its *first*
    /// member, the root included, so the depth counted before that push is every open container
    /// except this one (`frames.len() - 1`).
    fn enter_member(&mut self, parser: &mut Parser<'_>) -> Result<(), JsonError> {
        let top = self.frames.len() - 1;
        // Any member that starts clears the "awaiting element after a comma" condition.
        self.frames[top].after_comma = false;
        if self.frames[top].depth_checked {
            return Ok(());
        }
        let ancestor_depth = self.frames.len() - 1;
        if ancestor_depth >= DEFAULT_RECURSION_LIMIT as usize {
            return self.fail(JsonError::new(
                JsonErrorType::RecursionLimitExceeded,
                parser.index(),
            ));
        }
        self.frames[top].depth_checked = true;
        Ok(())
    }

    /// Read the next key of the object on top of the frame stack. Returns `true` when the key is
    /// waiting for more bytes and driving should pause.
    fn begin_key(&mut self, parser: &mut Parser<'_>) -> Result<bool, JsonError> {
        match parser.peek() {
            Ok(Peek::String) => {
                // Keys always decode strictly: an unfinished key string only "completes" via the
                // partial container handling, which simply omits the member.
                let string = IncrementalString::new(parser.index() + 1, false);
                self.state = State::InString {
                    string,
                    is_key: true,
                };
                Ok(false)
            }
            // A `}` right after `{` (no member yet) closes an empty object; after a comma it is a
            // trailing comma, exactly as `object_first`/`object_step` distinguish them.
            Ok(peek) if peek.into_inner() == b'}' => {
                let empty = self.frames.last().is_some_and(|f| f.kind == FrameKind::Object && !f.depth_checked);
                if empty {
                    parser.set_index(parser.index() + 1);
                    self.close_container();
                    self.state = State::Step;
                    Ok(false)
                } else {
                    self.fail(JsonError::new(JsonErrorType::TrailingComma, parser.index()))
                }
            }
            Ok(_) => self.fail(JsonError::new(JsonErrorType::KeyMustBeAString, parser.index())),
            Err(e) if e.allowed_if_partial() => Ok(true),
            Err(e) => self.fail(e),
        }
    }

    /// A string just closed: either park the key to await its colon, or write the value leaf.
    fn close_string(
        &mut self,
        _parser: &mut Parser<'_>,
        is_key: bool,
        value: JsonValue<'static>,
    ) -> Result<(), JsonError> {
        if is_key {
            let JsonValue::Str(key) = value else {
                unreachable!("a key string is always a Str");
            };
            let Some(frame) = self.frames.last_mut() else {
                unreachable!("a key string requires an open object");
            };
            frame.pending_key = Some(key.into_owned());
            self.state = State::AwaitColon;
        } else {
            // A finished string replaces any active slot it grew out of, else is a new member.
            self.commit_active_or_write(value);
            self.state = State::Step;
        }
        Ok(())
    }

    /// Drive the container step after a completed leaf already written into the tree. Returns
    /// `true` when the step is waiting for more bytes and driving should pause.
    fn step(&mut self, parser: &mut Parser<'_>) -> Result<bool, JsonError> {
        // No frame: the leaf was the root value.
        let Some(frame) = self.frames.last() else {
            self.state = State::Done;
            if !self.mode.is_active()
                && let Err(e) = parser.finish()
            {
                return self.fail(e);
            }
            return Ok(false);
        };
        let kind = frame.kind;
        match kind {
            FrameKind::Array => {
                // `array_step` consumes the comma (if any) itself; on a partial EOF it leaves the
                // parser positioned at the whitespace/end where the next element will appear, so
                // do not roll that back — just wait in `Start` for the next value.
                match parser.array_step() {
                    Ok(Some(next)) => {
                        if let Some(frame) = self.frames.last_mut() {
                            frame.after_comma = true;
                        }
                        self.state = State::Value(next);
                        Ok(false)
                    }
                    Ok(None) => {
                        self.close_container();
                        self.state = State::Step;
                        Ok(false)
                    }
                    Err(e) => {
                        if e.error_type == JsonErrorType::EofWhileParsingValue
                            || e.error_type == JsonErrorType::TrailingComma
                        {
                            // The comma was consumed and the next element is awaited. A `]` that
                            // arrives later is then a trailing-comma error.
                            if let Some(frame) = self.frames.last_mut() {
                                frame.after_comma = true;
                            }
                            if e.allowed_if_partial() {
                                self.state = State::AwaitValue;
                                return Ok(true);
                            }
                        }
                        if e.allowed_if_partial() {
                            // No separator was consumed yet (e.g. EOF before any comma): keep
                            // `Step` so the next feed retries `array_step` from the same position.
                            Ok(true)
                        } else {
                            self.fail(e)
                        }
                    }
                }
            }
            FrameKind::Object => {
                let save = parser.index();
                match parser.peek() {
                    Ok(peek) => match peek.into_inner() {
                        b'}' => {
                            parser.set_index(parser.index() + 1);
                            self.close_container();
                            self.state = State::Step;
                            Ok(false)
                        }
                        b',' => {
                            parser.set_index(parser.index() + 1);
                            // The member is already in the tree; clear its key and await the next.
                            if let Some(frame) = self.frames.last_mut() {
                                frame.pending_key = None;
                            }
                            self.state = State::AwaitKey;
                            Ok(false)
                        }
                        // Any other byte is `ExpectedObjectCommaOrEnd`, one of the errors the
                        // contract treats as "more input needed": pause, never a hard error.
                        _ => {
                            parser.set_index(save);
                            Ok(true)
                        }
                    },
                    Err(e) if e.allowed_if_partial() => {
                        parser.set_index(save);
                        Ok(true)
                    }
                    Err(e) => self.fail(e),
                }
            }
        }
    }

    /// Push a fresh empty container onto the live tree and the frame stack.
    fn open_container(&mut self, kind: FrameKind) {
        let empty = match kind {
            FrameKind::Array => JsonValue::Array(Arc::new(Vec::new())),
            FrameKind::Object => JsonValue::Object(Arc::new(Vec::new())),
        };
        // A nested container is itself a member of its parent; the parent's active leaf (if any)
        // has already been committed, so this goes in as an ordinary member.
        self.write_leaf(empty);
        self.frames.push(Frame {
            kind,
            depth_checked: false,
            pending_key: None,
            active: false,
            after_comma: false,
        });
    }

    /// Pop the innermost frame. Its container stays in the live tree, now a finished subtree.
    fn close_container(&mut self) {
        let frame = self.frames.pop().expect("close_container requires an open frame");
        debug_assert!(!frame.active);
    }

    /// Mutable access to the innermost open container itself, walking the frame path through
    /// uniquely-owned Arcs. Outer frames are reached via their container's last member, which is
    /// exactly the next inner container; the innermost frame is the container to mutate. The walk
    /// costs the nesting depth, not the document size.
    fn deepest_container(&mut self) -> &mut JsonValue<'static> {
        let len = self.frames.len();
        let mut node: &mut JsonValue<'static> = self.root.as_mut().expect("a frame requires a root tree");
        // Descend through every container except the innermost one. With a single frame, node is
        // already that container and this loop does not run.
        for i in 0..len.saturating_sub(1) {
            node = match (node, self.frames[i].kind) {
                (JsonValue::Array(items), FrameKind::Array) => {
                    Arc::make_mut(items).last_mut().expect("nested container is the last element")
                }
                (JsonValue::Object(members), FrameKind::Object) => {
                    &mut Arc::make_mut(members)
                        .last_mut()
                        .expect("nested container is the last member")
                        .1
                }
                _ => unreachable!("frame path disagrees with the tree"),
            };
        }
        node
    }

    /// Mutable access to the innermost open container's member vector.
    fn deepest_array(&mut self) -> &mut Vec<JsonValue<'static>> {
        match self.deepest_container() {
            JsonValue::Array(items) => Arc::make_mut(items),
            _ => unreachable!("innermost frame is an array"),
        }
    }

    /// Mutable access to the innermost open container's member vector.
    fn deepest_object(&mut self) -> &mut Vec<(Cow<'static, str>, JsonValue<'static>)> {
        match self.deepest_container() {
            JsonValue::Object(members) => Arc::make_mut(members),
            _ => unreachable!("innermost frame is an object"),
        }
    }

    /// Write a completed leaf into the tree: as the root, or as the next member of the innermost
    /// container. An object member pairs it with the frame's pending key.
    fn write_leaf(&mut self, value: JsonValue<'static>) {
        if self.frames.is_empty() {
            self.root = Some(value);
            return;
        }
        let kind = self.frames.last().map(|f| f.kind).unwrap();
        let key = self.frames.last().and_then(|f| f.pending_key.clone());
        match kind {
            FrameKind::Array => {
                self.deepest_array().push(value);
            }
            FrameKind::Object => {
                let key = key.expect("an object value requires a pending key");
                self.deepest_object().push((Cow::Owned(key), value));
            }
        }
        if let Some(frame) = self.frames.last_mut() {
            frame.active = false;
        }
    }

    /// Put a value in the innermost container's active tail slot, replacing the previous tail
    /// leaf if there already is one (a growing number or open trailing string).
    fn set_active_leaf(&mut self, value: JsonValue<'static>) {
        // A wholesale replacement is never an incremental string append; the string sync path
        // re-establishes its own length afterwards.
        self.active_str_synced_len = 0;
        if self.frames.is_empty() {
            // A tail leaf at the root simply replaces the root value.
            self.root = Some(value);
            return;
        }
        let kind = self.frames.last().map(|f| f.kind).unwrap();
        let already_active = self.frames.last().is_some_and(|f| f.active);
        let key = self.frames.last().and_then(|f| f.pending_key.clone());
        match kind {
            FrameKind::Array => {
                let items = self.deepest_array();
                if already_active {
                    *items.last_mut().expect("active slot present") = value;
                } else {
                    items.push(value);
                }
            }
            FrameKind::Object => {
                let key = key.expect("an object tail leaf requires a pending key");
                let members = self.deepest_object();
                if already_active {
                    members.last_mut().expect("active slot present").1 = value;
                } else {
                    members.push((Cow::Owned(key), value));
                }
            }
        }
        if let Some(frame) = self.frames.last_mut() {
            frame.active = true;
        }
    }

    /// Remove an active tail leaf that stopped being a value (a number prefix turning incomplete).
    fn clear_active_leaf(&mut self) {
        if self.frames.is_empty() {
            // A root number that becomes incomplete yields no root value yet.
            self.root = None;
            return;
        }
        let Some(frame) = self.frames.last() else {
            return;
        };
        if !frame.active {
            return;
        }
        let kind = frame.kind;
        match kind {
            FrameKind::Array => {
                self.deepest_array().pop();
            }
            FrameKind::Object => {
                self.deepest_object().pop();
            }
        }
        if let Some(frame) = self.frames.last_mut() {
            frame.active = false;
        }
    }

    /// A tail leaf reached a terminator: keep its slot but mark it a permanent member.
    fn commit_active_or_write(&mut self, value: JsonValue<'static>) {
        let was_active = self.frames.last().is_some_and(|f| f.active);
        if was_active {
            self.set_active_leaf(value);
            if let Some(frame) = self.frames.last_mut() {
                frame.active = false;
            }
        } else {
            self.write_leaf(value);
        }
    }

    /// Refresh the active trailing string slot with the latest decoded valid prefix. The slot is
    /// updated by appending only the newly decoded bytes so a long string streamed one byte at a
    /// time stays amortized O(1) per feed instead of rebuilding the whole string each time.
    fn sync_active_string(&mut self, prefix: &str) {
        if !self.mode.allow_trailing_str() {
            return;
        }
        // First sync for this string (no active slot yet): establish it, even with an empty
        // prefix, since an opening quote already yields `Str("")` in trailing-string mode.
        let slot_exists = self.frames.last().is_some_and(|f| f.active);
        if self.frames.is_empty() {
            // A root-level string: grow the root value in place.
            let cur_len = self.root.as_ref().map(|v| match v {
                JsonValue::Str(cow) => cow.len(),
                _ => usize::MAX,
            });
            match cur_len {
                Some(len) if len != usize::MAX && prefix.len() >= len => {
                    if let Some(JsonValue::Str(cow)) = &mut self.root {
                        let added = prefix[len..].to_owned();
                        cow.to_mut().push_str(&added);
                    }
                }
                _ => self.root = Some(JsonValue::Str(Cow::Owned(prefix.to_owned()))),
            }
            self.active_str_synced_len = prefix.len();
            return;
        }
        if !slot_exists {
            self.set_active_leaf(JsonValue::Str(Cow::Owned(prefix.to_owned())));
            self.active_str_synced_len = prefix.len();
            return;
        }
        let synced = self.active_str_synced_len;
        if prefix.len() < synced {
            // A UTF-8 boundary moved (an incomplete sequence got more bytes): replace wholesale,
            // which only happens at multibyte boundaries rather than on every byte.
            self.set_active_leaf(JsonValue::Str(Cow::Owned(prefix.to_owned())));
            self.active_str_synced_len = prefix.len();
            return;
        }
        if prefix.len() == synced {
            return;
        }
        let kind = self.frames.last().map(|f| f.kind).unwrap();
        let added = prefix[synced..].to_owned();
        match kind {
            FrameKind::Array => {
                if let Some(JsonValue::Str(cow)) = self.deepest_array().last_mut() {
                    cow.to_mut().push_str(&added);
                }
            }
            FrameKind::Object => {
                if let Some((_, JsonValue::Str(cow))) = self.deepest_object().last_mut() {
                    cow.to_mut().push_str(&added);
                }
            }
        }
        if let Some(frame) = self.frames.last_mut() {
            frame.active = true;
        }
        self.active_str_synced_len = prefix.len();
    }

    /// Record a hard error; every later feed reports the same one.
    fn fail<T>(&mut self, error: JsonError) -> Result<T, JsonError> {
        self.state = State::Errored;
        self.snapshot = None;
        self.error = Some(error.clone());
        Err(error)
    }

    /// Build the answer from the live tree. With partial parsing off an unfinished document (any
    /// open frame) has no value: the one-piece parse's EOF error maps to `None`, while the tree is
    /// kept so later feeds can finish it. The live tree already contains every completed member
    /// and the active tail leaf, so the snapshot is a clone of the root value: an Arc bump for
    /// containers, identity for scalars.
    fn rebuild_snapshot(&mut self) {
        if matches!(self.state, State::Done) {
            self.snapshot = self.root.clone();
            return;
        }
        if !self.mode.is_active() && !self.frames.is_empty() {
            self.snapshot = None;
            return;
        }
        self.snapshot = self.root.clone();
    }

    /// The result a fresh one-piece parse of the current buffer gives, used when nothing new was
    /// appended: the snapshot normally, or a still-pending non-terminal UTF-8 error.
    fn current_answer(&self) -> Result<Option<&JsonValue<'static>>, JsonError> {
        if let Some(soft) = &self.soft_error {
            return Err(soft.clone());
        }
        Ok(self.snapshot.as_ref())
    }
}

pub struct PartialJson {
    buf: Vec<u8>,
    engine: Engine,
}

impl PartialJson {
    pub fn new(mode: PartialMode) -> Self {
        Self {
            buf: Vec::new(),
            engine: Engine::new(mode),
        }
    }

    /// Append `chunk` to the stream and return the value of everything fed so far.
    pub fn feed(&mut self, chunk: &[u8]) -> Result<Option<&JsonValue<'static>>, JsonError> {
        if let Some(e) = &self.engine.error {
            return Err(e.clone());
        }
        self.buf.extend_from_slice(chunk);
        if chunk.is_empty() {
            // An empty delta must still equal a one-piece parse of the same prefix, including a
            // UTF-8 error that stays pending on the open trailing string.
            return self.engine.current_answer();
        }
        let _tail_only = self.engine.drive(&self.buf)?;
        if let Some(soft) = &self.engine.soft_error {
            // A non-terminal error for exactly this feed (open trailing string's UTF-8 error):
            // the stream stays open, so a later feed may return a different answer. It is kept for
            // empty feeds and reset on the next non-empty drive.
            return Err(soft.clone());
        }
        // The live tree is updated in place whether the feed changed structure or only grew the
        // tail leaf, so the snapshot is always rebuilt from it the same way.
        self.engine.rebuild_snapshot();
        Ok(self.engine.snapshot.as_ref())
    }

    /// The value of everything fed so far, as last returned by [`feed`](Self::feed).
    pub fn value(&self) -> Option<&JsonValue<'static>> {
        self.engine.snapshot.as_ref()
    }

    /// The bytes fed so far.
    pub fn bytes(&self) -> &[u8] {
        &self.buf
    }

    pub fn mode(&self) -> PartialMode {
        self.engine.mode
    }
}

fn number_into_value(number: NumberAny) -> JsonValue<'static> {
    match number {
        NumberAny::Int(NumberInt::Int(i)) => JsonValue::Int(i),
        #[cfg(feature = "num-bigint")]
        NumberAny::Int(NumberInt::BigInt(big)) => JsonValue::BigInt(big),
        NumberAny::Float(f) => JsonValue::Float(f),
    }
}

impl Default for PartialJson {
    fn default() -> Self {
        Self::new(PartialMode::TrailingStrings)
    }
}
