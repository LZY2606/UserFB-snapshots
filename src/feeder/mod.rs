mod bufreader;
mod push;
mod slice;

pub use bufreader::BufReaderJsonFeeder;
pub use push::{PushError, PushJsonFeeder};
pub use slice::SliceJsonFeeder;

use std::fmt;

#[derive(Debug)]
pub enum FillError {
    Io(std::io::Error),
}

impl fmt::Display for FillError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Io(e) => write!(f, "{e}"),
        }
    }
}

impl std::error::Error for FillError {}

impl From<std::io::Error> for FillError {
    fn from(e: std::io::Error) -> Self {
        Self::Io(e)
    }
}

/// A feeder can be used to provide more input data to the
/// [`JsonParser`](crate::JsonParser).
pub trait JsonFeeder {
    /// Determine if the feeder has input data that can be parsed
    fn has_input(&self) -> bool;

    /// Check if the end of the JSON text has been reached
    fn is_done(&self) -> bool;

    /// Decode and return the next character to be parsed
    fn next_input(&mut self) -> Option<u8>;

    /// Return the input bytes that are currently buffered and can be parsed
    /// without asking for more data. The default implementation returns an
    /// empty slice, which makes the parser fall back to [`Self::next_input()`].
    fn peek(&self) -> &[u8] {
        &[]
    }

    /// Mark the first `n` bytes returned by [`Self::peek()`] as consumed
    fn consume(&mut self, n: usize) {
        for _ in 0..n {
            self.next_input();
        }
    }
}
