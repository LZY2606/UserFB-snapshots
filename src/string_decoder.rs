use std::ops::Range;
use std::str::{from_utf8, from_utf8_unchecked};

use crate::errors::{JsonError, JsonErrorType, JsonResult, json_err, json_error};
use crate::simd::decode_string_chunk;

pub type Tape = Vec<u8>;

/// `'t` is the lifetime of the tape (reusable buffer), `'j` is the lifetime of the JSON data itself
/// data must outlive tape, so if you return data with the lifetime of tape,
/// a slice of data the original JSON data is okay too
pub trait AbstractStringDecoder<'t, 'j>
where
    'j: 't,
{
    type Output: std::fmt::Debug;

    fn decode(
        data: &'j [u8],
        index: usize,
        tape: &'t mut Tape,
        allow_partial: bool,
    ) -> JsonResult<(Self::Output, usize)>;
}

pub struct StringDecoder;

#[derive(Debug)]
pub enum StringOutputType<'t, 'j>
where
    'j: 't,
{
    Tape(&'t str),
    Data(&'j str),
}

/// This submodule is used to create a safety boundary where the `ascii_only`
/// flag can be used to carry soundness information about the string.
mod string_output {
    use std::borrow::Cow;

    use super::StringOutputType;

    #[derive(Debug)]
    pub struct StringOutput<'t, 'j>
    where
        'j: 't,
    {
        pub(crate) data: StringOutputType<'t, 'j>,
        // SAFETY: this is used as an invariant to determine if the string is ascii only
        // so this should not be set except when known
        ascii_only: bool,
    }

    impl From<StringOutput<'_, '_>> for String {
        fn from(val: StringOutput) -> Self {
            match val.data {
                StringOutputType::Tape(s) | StringOutputType::Data(s) => s.to_owned(),
            }
        }
    }

    impl<'j> From<StringOutput<'_, 'j>> for Cow<'j, str> {
        fn from(val: StringOutput<'_, 'j>) -> Self {
            match val.data {
                StringOutputType::Tape(s) => s.to_owned().into(),
                StringOutputType::Data(s) => s.into(),
            }
        }
    }

    impl<'t, 'j> StringOutput<'t, 'j>
    where
        'j: 't,
    {
        /// # Safety
        ///
        /// `ascii_only` must only be set to true if the string is ASCII only
        pub unsafe fn tape(data: &'t str, ascii_only: bool) -> Self {
            StringOutput {
                data: StringOutputType::Tape(data),
                ascii_only,
            }
        }

        /// # Safety
        ///
        /// `ascii_only` must only be set to true if the string is ASCII only
        pub unsafe fn data(data: &'j str, ascii_only: bool) -> Self {
            StringOutput {
                data: StringOutputType::Data(data),
                ascii_only,
            }
        }

        pub fn as_str(&self) -> &'t str {
            match self.data {
                StringOutputType::Tape(s) | StringOutputType::Data(s) => s,
            }
        }

        pub fn ascii_only(&self) -> bool {
            self.ascii_only
        }
    }
}

pub use string_output::StringOutput;

impl<'t, 'j> AbstractStringDecoder<'t, 'j> for StringDecoder
where
    'j: 't,
{
    type Output = StringOutput<'t, 'j>;

    fn decode(
        data: &'j [u8],
        index: usize,
        tape: &'t mut Tape,
        allow_partial: bool,
    ) -> JsonResult<(Self::Output, usize)> {
        let start = index + 1;

        match decode_string_chunk(data, start, true, allow_partial)? {
            (StringChunk::StringEnd, ascii_only, index) => {
                let s = to_str(&data[start..index], ascii_only, start, allow_partial)?;
                // SAFETY: `ascii_only` tracks whether the decoded string contains only ASCII.
                Ok((unsafe { StringOutput::data(s, ascii_only) }, index + 1))
            }
            (StringChunk::Backslash, ascii_only, index) => {
                decode_to_tape(data, index, tape, start, ascii_only, allow_partial)
            }
        }
    }
}

/// Cap on the tape capacity reserved when a string turns out to contain escapes. The rest of the
/// input bounds the decoded length, so reserving it makes a short string a single allocation; the
/// cap stops a short string near the start of a large document reserving the whole document.
const MAX_TAPE_RESERVE: usize = 8192;

fn decode_to_tape<'t, 'j>(
    data: &'j [u8],
    mut index: usize,
    tape: &'t mut Tape,
    start: usize,
    mut ascii_only: bool,
    allow_partial: bool,
) -> JsonResult<(StringOutput<'t, 'j>, usize)> {
    tape.clear();
    tape.reserve((data.len() - start).min(MAX_TAPE_RESERVE));
    let mut chunk_start = start;
    loop {
        // on_backslash
        tape.extend_from_slice(&data[chunk_start..index]);
        index += 1;
        if let Some(next_inner) = data.get(index) {
            match next_inner {
                b'"' | b'\\' | b'/' => tape.push(*next_inner),
                b'b' => tape.push(b'\x08'),
                b'f' => tape.push(b'\x0C'),
                b'n' => tape.push(b'\n'),
                b'r' => tape.push(b'\r'),
                b't' => tape.push(b'\t'),
                b'u' => match parse_escape(data, index) {
                    Ok((c, new_index)) => {
                        ascii_only = false;
                        index = new_index;
                        tape.extend_from_slice(c.encode_utf8(&mut [0_u8; 4]).as_bytes());
                    }
                    Err(e) => {
                        if allow_partial && e.error_type == JsonErrorType::EofWhileParsingString {
                            let s = to_str(tape, ascii_only, start, allow_partial)?;
                            // SAFETY: `ascii_only` tracks whether the decoded string contains only ASCII.
                            return Ok((unsafe { StringOutput::tape(s, ascii_only) }, e.index));
                        }
                        return Err(e);
                    }
                },
                _ => return json_err!(InvalidEscape, index),
            }
            index += 1;
        } else {
            if allow_partial {
                let s = to_str(tape, ascii_only, start, allow_partial)?;
                // SAFETY: `ascii_only` tracks whether the decoded string contains only ASCII.
                return Ok((unsafe { StringOutput::tape(s, ascii_only) }, index));
            }
            return json_err!(EofWhileParsingString, index);
        }

        match decode_string_chunk(data, index, ascii_only, allow_partial)? {
            (StringChunk::StringEnd, ascii_only, new_index) => {
                tape.extend_from_slice(&data[index..new_index]);
                index = new_index + 1;
                let s = to_str(tape, ascii_only, start, allow_partial)?;
                // SAFETY: `ascii_only` tracks whether the decoded string contains only ASCII.
                return Ok((unsafe { StringOutput::tape(s, ascii_only) }, index));
            }
            (StringChunk::Backslash, ascii_only_new, index_new) => {
                ascii_only = ascii_only_new;
                chunk_start = index;
                index = index_new;
            }
        }
    }
}

pub(crate) enum StringChunk {
    StringEnd,
    Backslash,
}

fn to_str(bytes: &[u8], ascii_only: bool, start: usize, allow_partial: bool) -> JsonResult<&str> {
    if ascii_only {
        // safety: in this case we've already confirmed that all characters are ascii, we can safely
        // transmute from bytes to str
        Ok(unsafe { from_utf8_unchecked(bytes) })
    } else {
        match from_utf8(bytes) {
            Ok(s) => Ok(s),
            Err(e) if allow_partial && e.error_len().is_none() => {
                // In partial mode, we handle incomplete (not invalid) UTF-8 sequences
                // by truncating to the last valid UTF-8 boundary
                // (`error_len()` is `None` for incomplete sequences)
                let valid_up_to = e.valid_up_to();
                // SAFETY: `valid_up_to()` returns the byte index up to which the input is valid UTF-8
                Ok(unsafe { from_utf8_unchecked(&bytes[..valid_up_to]) })
            }
            Err(e) => Err(json_error!(InvalidUnicodeCodePoint, start + e.valid_up_to())),
        }
    }
}

/// Taken approximately from https://github.com/serde-rs/json/blob/v1.0.107/src/read.rs#L872-L945
fn parse_escape(data: &[u8], index: usize) -> JsonResult<(char, usize)> {
    let (n, index) = parse_u4(data, index)?;
    match n {
        0xDC00..=0xDFFF => json_err!(LoneLeadingSurrogateInHexEscape, index),
        0xD800..=0xDBFF => match data.get(index + 1..index + 3) {
            Some(slice) if slice == b"\\u" => {
                let (n2, index) = parse_u4(data, index + 2)?;
                if !(0xDC00..=0xDFFF).contains(&n2) {
                    return json_err!(LoneLeadingSurrogateInHexEscape, index);
                }
                let n2 = ((((n - 0xD800) as u32) << 10) | ((n2 - 0xDC00) as u32)) + 0x1_0000;

                match char::from_u32(n2) {
                    Some(c) => Ok((c, index)),
                    None => json_err!(EofWhileParsingString, index),
                }
            }
            Some(slice) if slice.starts_with(b"\\") => json_err!(UnexpectedEndOfHexEscape, index + 2),
            Some(_) => json_err!(UnexpectedEndOfHexEscape, index + 1),
            None => match data.get(index + 1) {
                Some(b'\\') | None => json_err!(EofWhileParsingString, data.len()),
                Some(_) => json_err!(UnexpectedEndOfHexEscape, index + 1),
            },
        },
        _ => match char::from_u32(n as u32) {
            Some(c) => Ok((c, index)),
            None => json_err!(InvalidEscape, index),
        },
    }
}

fn parse_u4(data: &[u8], mut index: usize) -> JsonResult<(u16, usize)> {
    let mut n = 0;
    let u4 = data
        .get(index + 1..index + 5)
        .ok_or_else(|| json_error!(EofWhileParsingString, data.len()))?;

    for c in u4 {
        index += 1;
        let hex = match c {
            b'0'..=b'9' => (c & 0x0f) as u16,
            b'a'..=b'f' => (c - b'a' + 10) as u16,
            b'A'..=b'F' => (c - b'A' + 10) as u16,
            _ => return json_err!(InvalidEscape, index),
        };
        n = (n << 4) + hex;
    }
    Ok((n, index))
}

/// What happened after an [`IncrementalString`] drove over the bytes available so far.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum StringEvent {
    /// The closing quote was reached; the string is complete.
    Closed,
    /// The buffer ended in the middle of the string; more bytes may finish it.
    Open,
}

/// A string decoded one feed at a time, the way [`crate::PartialJson`] receives its input.
///
/// It is an incremental restatement of [`StringDecoder`] plus `decode_to_tape`: plain runs are
/// copied raw through the same [`decode_string_chunk`] scan, escapes go through the same
/// [`parse_escape`], and UTF-8 is validated the same way [`to_str`] does, including truncating an
/// incomplete tail in trailing-string mode. Every error therefore has the same type and index
/// whichever way the bytes were cut.
pub(crate) struct IncrementalString {
    /// Decoded bytes so far: plain runs raw, escapes already resolved.
    out: Vec<u8>,
    /// Length up to which `out` is known valid UTF-8; the tail, if any, is an incomplete sequence.
    valid_len: usize,
    /// Index one byte past everything consumed in the document buffer.
    next: usize,
    /// The index just after the opening quote.
    start: usize,
    /// The last consumed byte was an unescaped backslash, so `next` points at the escape inner.
    escaped: bool,
    /// Whether an unterminated string is a value: true for trailing-string mode, false for
    /// object keys (which always decode strictly) and for [`crate::PartialMode::On`] values.
    trailing: bool,
    /// First definite (not merely incomplete) UTF-8 error's document index, if any. It is only
    /// raised when no higher-priority scan error (control character, bad escape) shows up, since
    /// the one-piece parser scans the whole string before its `to_str` UTF-8 check.
    utf8_error: Option<usize>,
}

impl IncrementalString {
    /// Start just after the opening quote, which sits at `start - 1`. `trailing` mirrors the
    /// `allow_partial` argument [`StringDecoder`] is given: object keys always pass false.
    pub(crate) fn new(start: usize, trailing: bool) -> Self {
        Self {
            out: Vec::new(),
            valid_len: 0,
            next: start,
            start,
            escaped: false,
            trailing,
            utf8_error: None,
        }
    }

    pub(crate) fn next_index(&self) -> usize {
        self.next
    }

    /// The decoded prefix that is valid UTF-8, i.e. what a partial parse would return.
    pub(crate) fn valid_prefix(&self) -> &str {
        // SAFETY: `valid_len` is only advanced past slices that checked out as UTF-8.
        unsafe { from_utf8_unchecked(&self.out[..self.valid_len]) }
    }

    /// A definite UTF-8 error recorded while the string is still open. In trailing-string mode a
    /// one-piece parse reports it at an end-of-input pause, yet it can still be superseded by a
    /// later scan-level error (control character, bad escape), so the caller must not treat it as
    /// the stream's final error.
    pub(crate) fn pending_utf8_error(&self) -> Option<JsonError> {
        self.utf8_error.map(|index| json_error!(InvalidUnicodeCodePoint, index))
    }

    /// Resume decoding against the whole document buffer (previous feeds plus the newly appended
    /// bytes). Whether an unterminated string is kept as a value was fixed at construction and
    /// mirrors the `allow_partial` argument [`StringDecoder`] gets.
    pub(crate) fn drive(&mut self, data: &[u8]) -> JsonResult<StringEvent> {
        let mut index = self.next;
        loop {
            if self.escaped {
                // Retried on every feed until the escape is complete, so a partial `\u` sequence
                // is re-decoded from its `u` once the rest of it has arrived.
                let Some(&inner) = data.get(index) else {
                    self.next = index;
                    if self.trailing {
                        return Ok(StringEvent::Open);
                    }
                    return json_err!(EofWhileParsingString, data.len());
                };
                match inner {
                    b'"' | b'\\' | b'/' => {
                        self.out.push(inner);
                        self.valid_len = self.out.len();
                        index += 1;
                        self.escaped = false;
                    }
                    b'b' => {
                        self.out.push(0x08);
                        self.valid_len = self.out.len();
                        index += 1;
                        self.escaped = false;
                    }
                    b'f' => {
                        self.out.push(0x0C);
                        self.valid_len = self.out.len();
                        index += 1;
                        self.escaped = false;
                    }
                    b'n' => {
                        self.out.push(b'\n');
                        self.valid_len = self.out.len();
                        index += 1;
                        self.escaped = false;
                    }
                    b'r' => {
                        self.out.push(b'\r');
                        self.valid_len = self.out.len();
                        index += 1;
                        self.escaped = false;
                    }
                    b't' => {
                        self.out.push(b'\t');
                        self.valid_len = self.out.len();
                        index += 1;
                        self.escaped = false;
                    }
                    b'u' => match parse_escape(data, index) {
                        Ok((c, new_index)) => {
                            self.out.extend_from_slice(c.encode_utf8(&mut [0_u8; 4]).as_bytes());
                            self.valid_len = self.out.len();
                            // `parse_escape` stops on the last hex digit; the escape occupies one
                            // more byte, matching `decode_to_tape`'s `index = new_index; index += 1`.
                            index = new_index + 1;
                            self.escaped = false;
                        }
                        Err(e) if e.error_type == JsonErrorType::EofWhileParsingString => {
                            if !self.trailing {
                                return Err(e);
                            }
                            self.next = index;
                            return Ok(StringEvent::Open);
                        }
                        Err(e) => return Err(e),
                    },
                    _ => return json_err!(InvalidEscape, index),
                }
            }

            // Always scan leniently: the mode-specific EOF and UTF-8 handling lives in this
            // struct, while control characters still come back as hard errors from here.
            match decode_string_chunk(data, index, true, true)? {
                (StringChunk::StringEnd, _, at) => {
                    self.append_run(data, index, at);
                    self.next = at;
                    if at == data.len() {
                        if self.trailing {
                            // A definite UTF-8 error is reported at an end-of-input pause, but it
                            // is not final: a control character or bad escape arriving in a later
                            // feed must be able to supersede it, since a one-piece parse scans
                            // the whole string before its UTF-8 check. Leave the string open and
                            // let the caller surface `utf8_error` as a non-terminal error.
                            return Ok(StringEvent::Open);
                        }
                        // Strict strings never run `to_str` on an unfinished string: an open
                        // string ending here is always an EOF error, whatever its UTF-8 state.
                        return json_err!(EofWhileParsingString, at);
                    }
                    // The closing quote was reached, so no scan error remains: a recorded UTF-8
                    // error is now the strongest thing `to_str` could report, in either mode.
                    if let Some(err_index) = self.utf8_error {
                        return json_err!(InvalidUnicodeCodePoint, err_index);
                    }
                    if self.trailing {
                        // An incomplete sequence at the quote is truncated, like `to_str` does.
                        if let Err(e) = from_utf8(&self.out) {
                            self.valid_len = e.valid_up_to();
                        }
                    } else if let Err(e) = from_utf8(&self.out) {
                        // Strict strings validate the whole content only once the quote is found;
                        // here an incomplete tail errors just like an invalid one.
                        return json_err!(InvalidUnicodeCodePoint, self.start + e.valid_up_to());
                    } else {
                        self.valid_len = self.out.len();
                    }
                    self.next = at + 1;
                    return Ok(StringEvent::Closed);
                }
                (StringChunk::Backslash, _, at) => {
                    self.append_run(data, index, at);
                    self.escaped = true;
                    index = at + 1;
                    self.next = index;
                }
            }
        }
    }

    /// Copy a plain (unescaped) run and track the valid UTF-8 boundary. Hard errors are not raised
    /// here: a control character later in the same feed must take precedence, so definite
    /// invalidity is recorded and reported by [`drive`](Self::drive) at the next pause or quote.
    fn append_run(&mut self, data: &[u8], start: usize, end: usize) {
        self.out.extend_from_slice(&data[start..end]);
        if self.valid_len == self.out.len() {
            return;
        }
        match from_utf8(&self.out[self.valid_len..]) {
            // a previously incomplete tail just became valid together with the new bytes
            Ok(_) => self.valid_len = self.out.len(),
            Err(e) if e.error_len().is_none() && self.trailing => {
                // incomplete sequence at the end: keep its bytes, expose only the valid prefix
                self.valid_len += e.valid_up_to();
            }
            Err(e) if e.error_len().is_some() && self.utf8_error.is_none() => {
                // definite invalidity: remember the first one; keep all bytes for later scans.
                // An incomplete tail is deliberately not recorded: it is truncated in trailing
                // mode, or becomes an error only if a closing quote arrives before completion.
                self.utf8_error = Some(self.start + self.valid_len + e.valid_up_to());
            }
            Err(_) => {}
        }
    }
}

/// A string decoder that returns the range of the string.
///
/// *WARNING:* For performance reasons, this decoder does not check that the string would be valid UTF-8.
pub struct StringDecoderRange;

impl<'t, 'j> AbstractStringDecoder<'t, 'j> for StringDecoderRange
where
    'j: 't,
{
    type Output = Range<usize>;

    fn decode(
        data: &'j [u8],
        mut index: usize,
        _tape: &'t mut Tape,
        allow_partial: bool,
    ) -> JsonResult<(Self::Output, usize)> {
        index += 1;
        let start = index;

        loop {
            index = match decode_string_chunk(data, index, true, allow_partial)? {
                (StringChunk::StringEnd, _, index) => {
                    let r = start..index;
                    return Ok((r, index + 1));
                }
                (StringChunk::Backslash, _, index) => index,
            };
            index += 1;
            if let Some(next_inner) = data.get(index) {
                match next_inner {
                    // these escapes are easy to validate
                    b'"' | b'\\' | b'/' | b'b' | b'f' | b'n' | b'r' | b't' => (),
                    b'u' => {
                        let (_, new_index) = parse_escape(data, index)?;
                        index = new_index;
                    }
                    _ => return json_err!(InvalidEscape, index),
                }
                index += 1;
            } else {
                return json_err!(EofWhileParsingString, index);
            }
        }
    }
}
