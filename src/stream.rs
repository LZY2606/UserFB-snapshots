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

use crate::errors::JsonError;
use crate::value::JsonValue;
use crate::PartialMode;

/// What the end of the buffer is in the middle of, as far as the last parse could tell.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Tail {
    /// Nothing that can be extended without parsing again.
    Other,
    /// The buffer ends inside a string that is the last leaf of the current value.
    Str,
    /// The buffer ends inside an integer that is the last leaf of the current value.
    Int,
}

pub struct PartialJson {
    buf: Vec<u8>,
    mode: PartialMode,
    value: Option<JsonValue<'static>>,
    error: Option<JsonError>,
    tail: Tail,
}

impl PartialJson {
    pub fn new(mode: PartialMode) -> Self {
        Self {
            buf: Vec::new(),
            mode,
            value: None,
            error: None,
            tail: Tail::Other,
        }
    }

    /// Append `chunk` to the stream and return the value of everything fed so far.
    pub fn feed(&mut self, chunk: &[u8]) -> Result<Option<&JsonValue<'static>>, JsonError> {
        if let Some(e) = &self.error {
            return Err(e.clone());
        }
        self.buf.extend_from_slice(chunk);
        if chunk.is_empty() || self.extend_tail(chunk) {
            return Ok(self.value.as_ref());
        }
        self.reparse()?;
        Ok(self.value.as_ref())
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

    fn reparse(&mut self) -> Result<(), JsonError> {
        match JsonValue::parse_with_config(&self.buf, false, self.mode) {
            Ok(v) => {
                self.value = Some(v.into_static());
                self.tail = self.classify_tail();
                Ok(())
            }
            Err(e) if e.allowed_if_partial() => {
                self.value = None;
                self.tail = Tail::Other;
                Ok(())
            }
            Err(e) => {
                self.value = None;
                self.tail = Tail::Other;
                self.error = Some(e.clone());
                Err(e)
            }
        }
    }

    /// Most deltas only add characters to a string or digits to a number that is already the
    /// last leaf of the value; those are applied directly instead of parsing everything again.
    fn extend_tail(&mut self, chunk: &[u8]) -> bool {
        match self.tail {
            Tail::Str => {
                if chunk.iter().any(|&b| b == b'"' || b == b'\\' || b < 0x20) {
                    return false;
                }
                let Ok(s) = std::str::from_utf8(chunk) else {
                    return false;
                };
                match self.value.as_mut().and_then(last_leaf) {
                    Some(JsonValue::Str(cow)) => {
                        cow.to_mut().push_str(s);
                        true
                    }
                    _ => false,
                }
            }
            Tail::Int => {
                if !chunk.iter().all(u8::is_ascii_digit) {
                    return false;
                }
                let Some(JsonValue::Int(n)) = self.value.as_mut().and_then(last_leaf) else {
                    return false;
                };
                let mut next = *n;
                for &d in chunk {
                    let d = i64::from(d - b'0');
                    let step = next.checked_mul(10).and_then(|v| {
                        if *n < 0 { v.checked_sub(d) } else { v.checked_add(d) }
                    });
                    match step {
                        Some(v) => next = v,
                        None => return false,
                    }
                }
                *n = next;
                true
            }
            Tail::Other => false,
        }
    }

    /// Work out what the end of the buffer is in the middle of: a string value (not a key),
    /// an integer, or anything else.
    fn classify_tail(&self) -> Tail {
        let Some(value) = &self.value else {
            return Tail::Other;
        };
        let mut scan = TailScan::default();
        for &b in &self.buf {
            scan.push(b);
        }
        match last_leaf_ref(value) {
            Some(JsonValue::Str(_)) if scan.in_str && !scan.in_key => {
                if self.mode.allow_trailing_str() { Tail::Str } else { Tail::Other }
            }
            Some(JsonValue::Int(_)) if !scan.in_str && scan.last.is_ascii_digit() => {
                if matches!(scan.prev_non_digit, b'.' | b'e' | b'E') { Tail::Other } else { Tail::Int }
            }
            _ => Tail::Other,
        }
    }
}

/// Just enough of the JSON grammar to tell whether a buffer ends inside a string, and if so
/// whether that string is an object key.
#[derive(Default)]
struct TailScan {
    stack: Vec<u8>,
    in_str: bool,
    in_key: bool,
    escaped: bool,
    expect_key: bool,
    last: u8,
    prev_non_digit: u8,
}

impl TailScan {
    fn push(&mut self, b: u8) {
        if self.in_str {
            if self.escaped {
                self.escaped = false;
            } else if b == b'\\' {
                self.escaped = true;
            } else if b == b'"' {
                self.in_str = false;
                self.in_key = false;
            }
        } else {
            match b {
                b'"' => {
                    self.in_str = true;
                    self.in_key = self.expect_key;
                    self.expect_key = false;
                }
                b'{' => {
                    self.stack.push(b);
                    self.expect_key = true;
                }
                b'[' => {
                    self.stack.push(b);
                    self.expect_key = false;
                }
                b']' | b'}' => {
                    self.stack.pop();
                    self.expect_key = false;
                }
                b',' => self.expect_key = self.stack.last() == Some(&b'{'),
                b':' => self.expect_key = false,
                _ => {}
            }
        }
        if !b.is_ascii_digit() {
            self.prev_non_digit = b;
        }
        self.last = b;
    }
}

/// The last scalar of `value`: itself if it is a scalar, otherwise the last scalar of its last
/// element or member, if it has any.
fn last_leaf<'a>(value: &'a mut JsonValue<'static>) -> Option<&'a mut JsonValue<'static>> {
    let mut cur = value;
    loop {
        cur = match cur {
            JsonValue::Array(a) => std::sync::Arc::make_mut(a).last_mut()?,
            JsonValue::Object(o) => &mut std::sync::Arc::make_mut(o).last_mut()?.1,
            _ => return Some(cur),
        };
    }
}

fn last_leaf_ref<'a>(value: &'a JsonValue<'static>) -> Option<&'a JsonValue<'static>> {
    let mut cur = value;
    loop {
        cur = match cur {
            JsonValue::Array(a) => a.last()?,
            JsonValue::Object(o) => &o.last()?.1,
            _ => return Some(cur),
        };
    }
}

impl Default for PartialJson {
    fn default() -> Self {
        Self::new(PartialMode::TrailingStrings)
    }
}
