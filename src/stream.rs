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
//! How the bytes were cut into deltas must never make a difference.
//!
//! Rather than parsing the whole buffer again after every delta (quadratic on long streams),
//! the stream keeps the parser's state between deltas: the stack of open containers, the value
//! built so far, and where in the buffer parsing stopped. Every delta is then parsed once, and
//! the total work is linear. The state machine mirrors `take_value_recursive` step for step —
//! every scalar, string and error is produced by the same `Parser` methods the one-piece parse
//! uses, so the two can never disagree; anything an EOF could still change (an open container,
//! a truncated string, a number at the end of the buffer) is kept resumable instead of being
//! committed. Long strings advance a "clean point" (never inside an escape or a multi-byte
//! character) so only the bytes since the last delta are scanned.

use std::borrow::Cow;
use std::sync::Arc;

use crate::errors::{DEFAULT_RECURSION_LIMIT, JsonError, JsonResult, json_error};
use crate::number_decoder::{NumberAny, NumberInt};
use crate::parse::Parser;
use crate::simd::decode_string_chunk;
use crate::string_decoder::{StringChunk, Tape, decode_to_tape, to_str};
use crate::value::JsonValue;
use crate::PartialMode;

/// An open container of the document, as `take_value_recursive`'s recursion stack would hold it.
/// The contents live in the value tree; a frame only records what the tree cannot show.
enum Frame {
    Array,
    Object {
        /// The key whose value is being parsed, if any.
        pending_key: Option<Cow<'static, str>>,
        /// Whether the recursion-limit check for this container's first value is still due,
        /// mirroring `push_recursion` happening after the first value is peeked.
        fresh: bool,
    },
}

/// Where in the document a [`State::Value`] sits, mirroring how the one-piece parser got there.
#[derive(Clone, Copy, PartialEq, Eq)]
enum ValueKind {
    /// The top-level value.
    TopLevel,
    /// The first element of an array (`]` closes it), as after `array_first`.
    ArrayFirst,
    /// An element after a comma (`]` is a trailing comma), as after `array_peek`.
    ArrayNext,
    /// The value of an object member, after the colon.
    ObjectValue,
}

/// What a string in progress will become when it closes.
#[derive(Clone, Copy, PartialEq, Eq)]
enum StrPurpose {
    /// A value in `TrailingStrings` mode: the truncated string is a value already.
    Trailing,
    /// A value in `On` mode: it only becomes a value once the closing quote arrives.
    Strict,
    /// An object key: always parsed with `allow_partial` off, whatever the mode.
    Key,
}

/// The parser state the last `feed` stopped at, at the byte offset it stopped at. Every variant
/// is a point where the one-piece parse hit the end of the buffer; the next `feed` resumes
/// there, so bytes are only ever parsed once.
#[derive(Clone, Copy)]
enum State {
    /// Expecting a value at `cp`. `num_attached` is set when the value is a number that is
    /// already in the tree but could still grow (`1` may become `12`, or vanish into `1e`).
    Value { kind: ValueKind, cp: usize, num_attached: bool },
    /// A value just ended at `cp`; the innermost container expects `,` or its closer.
    AfterValue { cp: usize },
    /// An object expects a key at `cp`; `first` distinguishes `{` (a `}` closes it) from `,`
    /// (a `}` is a trailing comma).
    Key { first: bool, cp: usize },
    /// A key string is complete; the colon is due at `cp`.
    ExpectColon { cp: usize },
    /// Inside a string that started at `start` (its quote). `q` is the clean point: decoding of
    /// the string up to `q` is final, and `q` never splits an escape sequence, a surrogate pair
    /// or a multi-byte character. `baked` is the decoded length of everything up to `q`, kept in
    /// the tree's string leaf (`Trailing`) or in `scratch`; a `Trailing` leaf may also hold a
    /// tentative tail past `baked`, which is dropped and recomputed on the next feed.
    Str { start: usize, q: usize, purpose: StrPurpose, baked: usize },
    /// The top-level value is complete. Partial mode ignores anything after it.
    Done,
}

pub struct PartialJson {
    buf: Vec<u8>,
    mode: PartialMode,
    value: Option<JsonValue<'static>>,
    error: Option<JsonError>,
    frames: Vec<Frame>,
    state: State,
    tape: Tape,
    /// The decoded content of a `Strict` or `Key` string so far, up to its clean point.
    scratch: String,
}

impl PartialJson {
    pub fn new(mode: PartialMode) -> Self {
        Self {
            buf: Vec::new(),
            mode,
            value: None,
            error: None,
            frames: Vec::new(),
            state: State::Value { kind: ValueKind::TopLevel, cp: 0, num_attached: false },
            tape: Vec::new(),
            scratch: String::new(),
        }
    }

    /// Append `chunk` to the stream and return the value of everything fed so far.
    pub fn feed(&mut self, chunk: &[u8]) -> Result<Option<&JsonValue<'static>>, JsonError> {
        if let Some(e) = &self.error {
            return Err(e.clone());
        }
        self.buf.extend_from_slice(chunk);
        if self.mode.is_active() {
            self.drive();
        } else {
            // `PartialMode::Off` has no partial semantics to resume; parse the whole buffer.
            self.reparse_off();
        }
        match &self.error {
            Some(e) => Err(e.clone()),
            None => Ok(self.value.as_ref()),
        }
    }

    /// The value of everything fed so far, as last returned by [`feed`](Self::feed).
    pub fn value(&self) -> Option<&JsonValue<'static>> {
        self.value.as_ref()
    }

    /// The bytes fed so far.
    pub fn bytes(&self) -> &[u8] {
        &self.buf
    }

    pub fn mode(&self) -> PartialMode {
        self.mode
    }

    fn reparse_off(&mut self) {
        match JsonValue::parse_with_config(&self.buf, false, PartialMode::Off) {
            Ok(v) => self.value = Some(v.into_static()),
            Err(e) if e.allowed_if_partial() => self.value = None,
            Err(e) => {
                self.value = None;
                self.error = Some(e);
            }
        }
    }

    /// Parse everything new since the last `feed`, updating the value and the resume state.
    fn drive(&mut self) {
        let Self { buf, mode, value, error, frames, state, tape, scratch } = self;
        let trailing = mode.allow_trailing_str();
        let mut parser = Parser::new(buf);

        /// The current value is complete: either the document is done, or the innermost
        /// container now expects a comma or its closer.
        macro_rules! value_done {
            () => {{
                if frames.is_empty() {
                    *state = State::Done;
                } else {
                    *state = State::AfterValue { cp: parser.index };
                }
                continue;
            }};
        }

        /// A real error: the one-piece parse of every longer prefix fails the same way.
        macro_rules! sticky {
            ($e:expr) => {{
                *value = None;
                *error = Some($e);
                return;
            }};
        }

        'drive: loop {
            match *state {
                State::Done => return,
                State::Value { kind, cp, num_attached } => {
                    parser.index = cp;
                    let peek = match parser.peek() {
                        Ok(peek) => peek,
                        Err(e) if e.allowed_if_partial() => {
                            *state = State::Value { kind, cp: parser.index, num_attached };
                            return;
                        }
                        Err(e) => sticky!(e),
                    };
                    let byte = peek.into_inner();
                    let vstart = parser.index;
                    if byte == b']' {
                        match kind {
                            ValueKind::ArrayFirst => {
                                parser.index += 1;
                                frames.pop();
                                value_done!();
                            }
                            ValueKind::ArrayNext => sticky!(json_error!(TrailingComma, vstart)),
                            _ => {}
                        }
                    }
                    // `push_recursion` checks the limit when a container's first value is
                    // peeked; the frames stack plays the recursion stack's role here.
                    match kind {
                        ValueKind::ArrayFirst => {
                            if frames.len() > DEFAULT_RECURSION_LIMIT as usize {
                                sticky!(json_error!(RecursionLimitExceeded, vstart));
                            }
                        }
                        ValueKind::ObjectValue => {
                            let over_limit = frames.len() > DEFAULT_RECURSION_LIMIT as usize;
                            if let Some(Frame::Object { fresh, .. }) = frames.last_mut()
                                && std::mem::replace(fresh, false)
                                && over_limit
                            {
                                sticky!(json_error!(RecursionLimitExceeded, vstart));
                            }
                        }
                        _ => {}
                    }
                    match byte {
                        b't' => match parser.consume_true() {
                            Ok(()) => {
                                attach(value, frames, JsonValue::Bool(true));
                                value_done!();
                            }
                            Err(e) if e.allowed_if_partial() => {
                                *state = State::Value { kind, cp: vstart, num_attached };
                                return;
                            }
                            Err(e) => sticky!(e),
                        },
                        b'f' => match parser.consume_false() {
                            Ok(()) => {
                                attach(value, frames, JsonValue::Bool(false));
                                value_done!();
                            }
                            Err(e) if e.allowed_if_partial() => {
                                *state = State::Value { kind, cp: vstart, num_attached };
                                return;
                            }
                            Err(e) => sticky!(e),
                        },
                        b'n' => match parser.consume_null() {
                            Ok(()) => {
                                attach(value, frames, JsonValue::Null);
                                value_done!();
                            }
                            Err(e) if e.allowed_if_partial() => {
                                *state = State::Value { kind, cp: vstart, num_attached };
                                return;
                            }
                            Err(e) => sticky!(e),
                        },
                        b'"' => {
                            let purpose = if trailing { StrPurpose::Trailing } else { StrPurpose::Strict };
                            if purpose == StrPurpose::Trailing {
                                attach(value, frames, JsonValue::Str(Cow::Owned(String::new())));
                            }
                            scratch.clear();
                            *state = State::Str { start: vstart, q: vstart + 1, purpose, baked: 0 };
                            continue 'drive;
                        }
                        b'[' => {
                            attach(value, frames, JsonValue::Array(Arc::new(Vec::new())));
                            frames.push(Frame::Array);
                            *state = State::Value { kind: ValueKind::ArrayFirst, cp: vstart + 1, num_attached: false };
                            continue 'drive;
                        }
                        b'{' => {
                            attach(value, frames, JsonValue::Object(Arc::new(Vec::new())));
                            frames.push(Frame::Object { pending_key: None, fresh: true });
                            *state = State::Key { first: true, cp: vstart + 1 };
                            continue 'drive;
                        }
                        _ => match parser.consume_number::<NumberAny>(byte, false) {
                            Ok(number) => {
                                let v = match number {
                                    NumberAny::Int(NumberInt::Int(int)) => JsonValue::Int(int),
                                    #[cfg(feature = "num-bigint")]
                                    NumberAny::Int(NumberInt::BigInt(big_int)) => JsonValue::BigInt(big_int),
                                    NumberAny::Float(float) => JsonValue::Float(float),
                                };
                                let end = parser.index;
                                if num_attached {
                                    replace_last(value, frames, v);
                                } else {
                                    attach(value, frames, v);
                                }
                                if end == buf.len() {
                                    // the number ends at the buffer's end and may still grow
                                    *state = State::Value { kind, cp: vstart, num_attached: true };
                                    return;
                                }
                                value_done!();
                            }
                            Err(e) => {
                                let e = if peek.is_num() { e } else { json_error!(ExpectedSomeValue, vstart) };
                                if e.allowed_if_partial() {
                                    // e.g. `1e` so far: the element is not a value yet
                                    if num_attached {
                                        detach_last(value, frames);
                                    }
                                    *state = State::Value { kind, cp: vstart, num_attached: false };
                                    return;
                                }
                                sticky!(e);
                            }
                        },
                    }
                }
                State::AfterValue { cp } => {
                    parser.index = cp;
                    let byte = match parser.peek() {
                        Ok(peek) => peek.into_inner(),
                        Err(e) if e.allowed_if_partial() => {
                            *state = State::AfterValue { cp: parser.index };
                            return;
                        }
                        Err(e) => sticky!(e),
                    };
                    match (frames.last(), byte) {
                        (Some(Frame::Array), b',') => {
                            parser.index += 1;
                            *state = State::Value { kind: ValueKind::ArrayNext, cp: parser.index, num_attached: false };
                            continue 'drive;
                        }
                        (Some(Frame::Array), b']') => {
                            parser.index += 1;
                            frames.pop();
                            value_done!();
                        }
                        (Some(Frame::Object { .. }), b',') => {
                            parser.index += 1;
                            *state = State::Key { first: false, cp: parser.index };
                            continue 'drive;
                        }
                        (Some(Frame::Object { .. }), b'}') => {
                            parser.index += 1;
                            frames.pop();
                            value_done!();
                        }
                        (Some(_), _) => {
                            // ExpectedListCommaOrEnd / ExpectedObjectCommaOrEnd: allowed in
                            // partial mode, so the one-piece parse swallows it and closes the
                            // container for good; the rest of the buffer is trailing garbage,
                            // which partial mode ignores.
                            frames.pop();
                            value_done!();
                        }
                        (None, _) => unreachable!("AfterValue with no open container"),
                    }
                }
                State::Key { first, cp } => {
                    parser.index = cp;
                    let byte = match parser.peek() {
                        Ok(peek) => peek.into_inner(),
                        Err(e) if e.allowed_if_partial() => {
                            *state = State::Key { first, cp: parser.index };
                            return;
                        }
                        Err(e) => sticky!(e),
                    };
                    let kstart = parser.index;
                    match byte {
                        b'}' if first => {
                            parser.index += 1;
                            frames.pop();
                            value_done!();
                        }
                        b'}' => sticky!(json_error!(TrailingComma, kstart)),
                        b'"' => {
                            scratch.clear();
                            *state = State::Str { start: kstart, q: kstart + 1, purpose: StrPurpose::Key, baked: 0 };
                            continue 'drive;
                        }
                        _ => sticky!(json_error!(KeyMustBeAString, kstart)),
                    }
                }
                State::ExpectColon { cp } => {
                    parser.index = cp;
                    let byte = match parser.peek() {
                        Ok(peek) => peek.into_inner(),
                        Err(e) if e.allowed_if_partial() => {
                            *state = State::ExpectColon { cp: parser.index };
                            return;
                        }
                        Err(e) => sticky!(e),
                    };
                    if byte == b':' {
                        parser.index += 1;
                        *state = State::Value { kind: ValueKind::ObjectValue, cp: parser.index, num_attached: false };
                        continue 'drive;
                    }
                    sticky!(json_error!(ExpectedColon, parser.index));
                }
                State::Str { start, q, purpose, baked } => {
                    let (mut q_new, quote) = scan_str(buf, q);
                    let mut baked = baked;
                    // drop the tentatively decoded tail, then decode what is newly clean
                    let into = if purpose == StrPurpose::Trailing {
                        let leaf = last_str_mut(value, frames.len());
                        leaf.truncate(baked);
                        leaf
                    } else {
                        &mut *scratch
                    };
                    if q_new > q {
                        match decode_str(&buf[q..q_new], 0, 0, tape, true) {
                            Ok((s, _)) => {
                                into.push_str(&s);
                                baked = into.len();
                            }
                            // a clean region never fails to decode; if it somehow does,
                            // leave `q` behind and let the decode below decide
                            Err(_) => q_new = q,
                        }
                    }
                    // the decode below starts at `q_new`; errors it reports carry the index
                    // they would have in a decode of the whole string, which counts decoded
                    // characters from the string's start, not raw bytes
                    let err_base = start + 1 + baked;
                    match decode_str(buf, q_new, err_base, tape, purpose == StrPurpose::Trailing) {
                        Ok((s, end)) if quote.is_some() => {
                            match purpose {
                                StrPurpose::Trailing => last_str_mut(value, frames.len()).push_str(&s),
                                StrPurpose::Strict => {
                                    scratch.push_str(&s);
                                    attach(value, frames, JsonValue::Str(Cow::Owned(std::mem::take(scratch))));
                                }
                                StrPurpose::Key => {
                                    scratch.push_str(&s);
                                    if let Some(Frame::Object { pending_key, .. }) = frames.last_mut() {
                                        *pending_key = Some(Cow::Owned(std::mem::take(scratch)));
                                    }
                                }
                            }
                            parser.index = end;
                            if purpose == StrPurpose::Key {
                                *state = State::ExpectColon { cp: end };
                                continue 'drive;
                            }
                            value_done!();
                        }
                        Ok((s, _)) => {
                            // the string is truncated by the end of the buffer
                            if purpose == StrPurpose::Trailing {
                                last_str_mut(value, frames.len()).push_str(&s);
                            }
                            *state = State::Str { start, q: q_new, purpose, baked };
                            return;
                        }
                        Err(e) if e.allowed_if_partial() => {
                            *state = State::Str { start, q: q_new, purpose, baked };
                            return;
                        }
                        Err(e) => sticky!(e),
                    }
                }
            }
        }
    }
}

impl Default for PartialJson {
    fn default() -> Self {
        Self::new(PartialMode::TrailingStrings)
    }
}

/// `StringDecoder::decode` starting at `start` (which need not follow a quote), with owned
/// output. `err_base` stands in for the string's start in error indices: it must be the string
/// start plus the *decoded* length of everything before `start`, which is how the one-piece
/// decoder counts — escapes on the way decode to fewer bytes than they occupy.
fn decode_str(
    data: &[u8],
    start: usize,
    err_base: usize,
    tape: &mut Tape,
    allow_partial: bool,
) -> JsonResult<(String, usize)> {
    match decode_string_chunk(data, start, true, allow_partial)? {
        (StringChunk::StringEnd, ascii_only, index) => {
            let s = to_str(&data[start..index], ascii_only, err_base, allow_partial)?;
            Ok((s.to_owned(), index + 1))
        }
        (StringChunk::Backslash, ascii_only, index) => {
            let (output, index) = decode_to_tape(data, index, tape, start, err_base, ascii_only, allow_partial)?;
            Ok((output.as_str().to_owned(), index))
        }
    }
}

/// The furthest `data` can be decoded to from `from` without cutting a multi-byte character:
/// `from` itself if the rest does not start valid UTF-8, the end if it is all valid.
fn utf8_limit(data: &[u8], from: usize) -> usize {
    match std::str::from_utf8(&data[from..]) {
        Ok(_) => data.len(),
        Err(e) => from + e.valid_up_to(),
    }
}

/// Scan a string from its clean point `q`: how far decoding is final (the new clean point),
/// and where the next unescaped quote is, if it is in the buffer. The clean point never splits
/// an escape sequence, a surrogate pair or a multi-byte character; the quote is reported
/// however it sits — a multi-byte character cut by the closing quote is for the decoder to
/// truncate, exactly as the one-piece parse does. This only ever *underestimates* the clean
/// point; the decode from it is what actually interprets the bytes.
fn scan_str(data: &[u8], q: usize) -> (usize, Option<usize>) {
    // how far escape sequences are complete; a quote or an error ends the scan
    let mut esc_clean = q;
    let mut i = q;
    let quote = loop {
        match decode_string_chunk(data, i, true, true) {
            // a quote, or the end of the buffer
            Ok((StringChunk::StringEnd, _, end)) => break (end < data.len()).then_some(end),
            Ok((StringChunk::Backslash, _, bs)) => match escape_extent(data, bs, data.len()) {
                Some(extent) => {
                    i = bs + extent;
                    esc_clean = i;
                }
                None => {
                    esc_clean = bs;
                    break None;
                }
            },
            // a control character; the decode from before it reports it
            Err(e) => {
                esc_clean = e.index;
                break None;
            }
        }
    };
    // the clean point also never crosses a byte that is not valid UTF-8; escape bytes are
    // ASCII, so this cannot land inside an escape either
    (esc_clean.min(utf8_limit(data, q)), quote)
}

/// The byte length of the escape sequence starting at the backslash `bs`, if it is complete
/// and valid within `limit` and does not split a surrogate pair. Anything else is left for the
/// real decoder, which either completes it with more input or reports the right error.
fn escape_extent(data: &[u8], bs: usize, limit: usize) -> Option<usize> {
    if bs + 1 >= limit {
        return None;
    }
    match data[bs + 1] {
        b'"' | b'\\' | b'/' | b'b' | b'f' | b'n' | b'r' | b't' => Some(2),
        b'u' => {
            if bs + 6 > limit {
                return None;
            }
            match hex4(&data[bs + 2..bs + 6])? {
                // a lone low surrogate is an error the real decoder must produce
                0xDC00..=0xDFFF => None,
                0xD800..=0xDBFF => {
                    // a high surrogate is only clean together with its low surrogate
                    if bs + 12 > limit || data[bs + 6] != b'\\' || data[bs + 7] != b'u' {
                        return None;
                    }
                    if !(0xDC00..=0xDFFF).contains(&hex4(&data[bs + 8..bs + 12])?) {
                        return None;
                    }
                    Some(12)
                }
                _ => Some(6),
            }
        }
        _ => None,
    }
}

/// Four hexadecimal digits as a number, or `None` if any of them is not one.
fn hex4(data: &[u8]) -> Option<u16> {
    let mut n = 0u16;
    for &c in data {
        let h = match c {
            b'0'..=b'9' => u16::from(c & 0x0f),
            b'a'..=b'f' => u16::from(c - b'a') + 10,
            b'A'..=b'F' => u16::from(c - b'A') + 10,
            _ => return None,
        };
        n = (n << 4) + h;
    }
    Some(n)
}

/// The container `frames` open onto, found by following the tree's rightmost path.
fn innermost_mut<'a>(value: &'a mut JsonValue<'static>, frames_len: usize) -> &'a mut JsonValue<'static> {
    let mut cur = value;
    for _ in 1..frames_len {
        cur = match cur {
            JsonValue::Array(a) => Arc::make_mut(a).last_mut().expect("frame invariant"),
            JsonValue::Object(o) => &mut Arc::make_mut(o).last_mut().expect("frame invariant").1,
            _ => unreachable!("frame invariant"),
        };
    }
    cur
}

/// Add `v` to the tree: as the root, as the innermost array's next element, or as the value of
/// the innermost object's pending key.
fn attach(value: &mut Option<JsonValue<'static>>, frames: &mut [Frame], v: JsonValue<'static>) {
    let frames_len = frames.len();
    match frames.last_mut() {
        None => *value = Some(v),
        Some(Frame::Array) => match innermost_mut(value.as_mut().expect("attached root"), frames_len) {
            JsonValue::Array(a) => Arc::make_mut(a).push(v),
            _ => unreachable!("frame invariant"),
        },
        Some(Frame::Object { pending_key, .. }) => {
            let key = pending_key.take().expect("object value with pending key");
            match innermost_mut(value.as_mut().expect("attached root"), frames_len) {
                JsonValue::Object(o) => Arc::make_mut(o).push((key, v)),
                _ => unreachable!("frame invariant"),
            }
        }
    }
}

/// Remove the last leaf of the tree: a number at the end of the buffer that turned out not to
/// be one (`[1e` has no element yet). An object member's key becomes pending again.
fn detach_last(value: &mut Option<JsonValue<'static>>, frames: &mut [Frame]) {
    let frames_len = frames.len();
    match frames.last_mut() {
        None => *value = None,
        Some(Frame::Array) => match innermost_mut(value.as_mut().expect("attached root"), frames_len) {
            JsonValue::Array(a) => {
                Arc::make_mut(a).pop();
            }
            _ => unreachable!("frame invariant"),
        },
        Some(Frame::Object { pending_key, .. }) => match innermost_mut(value.as_mut().expect("attached root"), frames_len) {
            JsonValue::Object(o) => {
                let (key, _) = Arc::make_mut(o).pop().expect("attached member");
                *pending_key = Some(key);
            }
            _ => unreachable!("frame invariant"),
        },
    }
}

/// Replace the last leaf of the tree: a number at the end of the buffer that grew.
fn replace_last(value: &mut Option<JsonValue<'static>>, frames: &[Frame], v: JsonValue<'static>) {
    match frames.last() {
        None => *value = Some(v),
        Some(_) => match innermost_mut(value.as_mut().expect("attached root"), frames.len()) {
            JsonValue::Array(a) => *Arc::make_mut(a).last_mut().expect("attached element") = v,
            JsonValue::Object(o) => Arc::make_mut(o).last_mut().expect("attached member").1 = v,
            _ => unreachable!("frame invariant"),
        },
    }
}

/// The string being built: the tree's rightmost leaf, which a `Trailing` string always is.
fn last_str_mut<'a>(value: &'a mut Option<JsonValue<'static>>, frames_len: usize) -> &'a mut String {
    let leaf = if frames_len == 0 {
        value.as_mut().expect("attached root")
    } else {
        match innermost_mut(value.as_mut().expect("attached root"), frames_len) {
            JsonValue::Array(a) => Arc::make_mut(a).last_mut().expect("attached element"),
            JsonValue::Object(o) => &mut Arc::make_mut(o).last_mut().expect("attached member").1,
            _ => unreachable!("frame invariant"),
        }
    };
    match leaf {
        JsonValue::Str(s) => s.to_mut(),
        _ => unreachable!("string leaf invariant"),
    }
}
