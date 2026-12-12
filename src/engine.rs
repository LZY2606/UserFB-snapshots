//! Shared framing logic for the WARC record iterators.
//!
//! Everything in this module is built on the [`BufRead`] trait so it works with any buffered
//! source. Reads that fail with [`ErrorKind::WouldBlock`] or [`ErrorKind::Interrupted`] are
//! retried in place: neither error consumes data, so from the caller's point of view data simply
//! arrives in whatever chunk sizes the source happens to provide.
//!
//! All working buffers are fixed-size and reused between records. No allocation made here ever
//! grows with the size of a record body or of an unbounded header block.

use std::cmp;
use std::io::{BufRead, ErrorKind};

use nom::error::ErrorKind as NomKind;

use crate::{Error, RawRecordHeader, WarcHeader};

/// Size of the reusable scratch buffer used to move body bytes.
pub(crate) const CHUNK_SIZE: usize = 8 * 1_024;

/// A WARC header block (including its terminating blank line) may be at most this large.
///
/// The WARC specifications recommend treating header blocks larger than 64 KiB as errors.
pub(crate) const MAX_HEADER_BLOCK: usize = 64 * 1_024;

/// The four bytes that separate one record from the next.
const RECORD_DELIMITER: &[u8; 4] = b"\r\n\r\n";

fn is_transient(kind: ErrorKind) -> bool {
    kind == ErrorKind::WouldBlock || kind == ErrorKind::Interrupted
}

/// Perform a [`Read::read`](std::io::Read::read), retrying transient failures.
fn read_retry<R: BufRead + ?Sized>(reader: &mut R, dst: &mut [u8]) -> std::io::Result<usize> {
    loop {
        match reader.read(dst) {
            Err(ref e) if is_transient(e.kind()) => continue,
            result => return result,
        }
    }
}

/// Fill `dst` completely, distinguishing a truncated stream from other read failures.
fn read_exact_retry<R: BufRead + ?Sized>(reader: &mut R, dst: &mut [u8]) -> std::io::Result<()> {
    let mut filled = 0;
    while filled < dst.len() {
        match read_retry(reader, &mut dst[filled..]) {
            Ok(0) => {
                return Err(std::io::Error::new(
                    ErrorKind::UnexpectedEof,
                    "WARC stream ended before the expected bytes were read",
                ))
            }
            Ok(n) => filled += n,
            Err(e) => return Err(e),
        }
    }
    Ok(())
}

fn framing_failure(kind: NomKind, input: Vec<u8>) -> Error {
    Error::ParseHeaders(nom::Err::Failure((input, kind)))
}

/// The outcome of attempting to read the next header block.
pub(crate) enum HeaderBlock {
    /// A complete header block (terminating blank line included) is in `buf`.
    Read,
    /// The stream ended cleanly before another record began.
    EndOfStream,
}

/// Read one complete header block into `buf`, reusing its existing allocation.
///
/// The block is capped at [`MAX_HEADER_BLOCK`]: a header that never terminates is reported as a
/// framing error instead of growing without bound.
pub(crate) fn read_header_block<R: BufRead>(
    reader: &mut R,
    buf: &mut Vec<u8>,
) -> Result<HeaderBlock, Error> {
    buf.clear();
    let mut started = false;
    // Index in `buf` where the logical line currently being assembled starts. A logical line can
    // span several fills, so blankness must be judged over the whole assembled line rather than
    // the fragment that happens to carry its terminating newline.
    let mut line_start = 0usize;

    loop {
        let (take, found_lf) = {
            let available = loop {
                match reader.fill_buf() {
                    Ok(buf) => break buf,
                    Err(ref e) if is_transient(e.kind()) => continue,
                    Err(e) => return Err(Error::ReadData(e)),
                }
            };
            if available.is_empty() {
                return if started {
                    // The stream ended in the middle of a header line.
                    Err(Error::UnexpectedEOB)
                } else {
                    Ok(HeaderBlock::EndOfStream)
                };
            }

            match available.iter().position(|&b| b == b'\n') {
                Some(idx) => {
                    let line = &available[..=idx];
                    if buf.len() + line.len() > MAX_HEADER_BLOCK {
                        return Err(framing_failure(NomKind::TooLarge, std::mem::take(buf)));
                    }
                    buf.extend_from_slice(line);
                    (line.len(), true)
                }
                None => {
                    if buf.len() + available.len() > MAX_HEADER_BLOCK {
                        return Err(framing_failure(NomKind::TooLarge, std::mem::take(buf)));
                    }
                    buf.extend_from_slice(available);
                    (available.len(), false)
                }
            }
        };

        reader.consume(take);
        started = true;

        if found_lf {
            // The complete logical line, including its terminator, is now in `buf`.
            let line = &buf[line_start..];
            let blank = line == b"\r\n" || line == b"\n";
            line_start = buf.len();
            if blank {
                return Ok(HeaderBlock::Read);
            }
        }
    }
}

/// Normalize WARC 1.0 header folding in place.
///
/// A continuation line begins with a space or tab. Per the WARC 1.0 specification it is joined
/// to the preceding header line with a single space, replacing both the preceding line break and
/// the continuation's leading fold whitespace.
pub(crate) fn unfold_header_block(buf: &mut Vec<u8>) {
    let total = buf.len();
    let mut read = 0usize;
    let mut write = 0usize;

    while read < total {
        let lf = match buf[read..].iter().position(|&b| b == b'\n') {
            Some(offset) => read + offset,
            // The block always ends in a blank line; stop defensively if it does not.
            None => break,
        };
        let content_end = if lf > read && buf[lf - 1] == b'\r' {
            lf - 1
        } else {
            lf
        };

        let is_continuation =
            write > 0 && matches!(buf.get(read), Some(&b' ') | Some(&b'\t')) && read < content_end;

        if is_continuation {
            // Drop the terminator of the previously written line; it is rejoined below.
            if write >= 2 && buf[write - 1] == b'\n' && buf[write - 2] == b'\r' {
                write -= 2;
            } else if write >= 1 && buf[write - 1] == b'\n' {
                write -= 1;
            }

            // One joining space, then the continuation content without its fold character.
            buf[write] = b' ';
            write += 1;
            buf.copy_within(read + 1..content_end, write);
            write += content_end - (read + 1);
            buf.copy_within(content_end..lf + 1, write);
            write += (lf + 1) - content_end;
        } else {
            buf.copy_within(read..lf + 1, write);
            write += (lf + 1) - read;
        }

        read = lf + 1;
    }

    buf.truncate(write);
}

/// Parse a complete header block into a raw header and its declared body length.
///
/// A failure here means the framing itself is broken: callers must not continue iterating.
pub(crate) fn parse_header_block(buf: &[u8]) -> Result<(RawRecordHeader, usize), Error> {
    let parsed = match crate::parser::headers(buf) {
        Ok((_, parsed)) => parsed,
        Err(nom::Err::Incomplete(_)) => {
            return Err(framing_failure(NomKind::Eof, buf.to_vec()));
        }
        Err(e) => {
            return Err(Error::ParseHeaders(
                e.map(|inner| (inner.input.to_owned(), inner.code)),
            ));
        }
    };

    let (version, headers, content_length) = parsed;
    let raw = RawRecordHeader {
        version: version.to_owned(),
        headers: headers
            .into_iter()
            .map(|(token, value)| (WarcHeader::from(token), value.to_owned()))
            .collect(),
    };
    Ok((raw, content_length))
}

/// Confirm the four-byte record delimiter at the current stream position.
fn verify_delimiter<R: BufRead + ?Sized>(reader: &mut R) -> Result<(), Error> {
    let mut delimiter = [0u8; 4];
    match read_exact_retry(reader, &mut delimiter) {
        Ok(()) => {}
        Err(e) if e.kind() == ErrorKind::UnexpectedEof => return Err(Error::UnexpectedEOB),
        Err(e) => return Err(Error::ReadData(e)),
    }

    if &delimiter == RECORD_DELIMITER {
        Ok(())
    } else {
        Err(framing_failure(NomKind::Tag, delimiter.to_vec()))
    }
}

/// Read exactly `length` body bytes into `body`, then verify the record delimiter.
///
/// A stream that ends before the declared body or delimiter is fully read reports
/// [`Error::UnexpectedEOB`] rather than a short, apparently complete body.
pub(crate) fn read_buffered_body<R: BufRead>(
    reader: &mut R,
    length: usize,
    scratch: &mut [u8],
    body: &mut Vec<u8>,
) -> Result<(), Error> {
    body.clear();
    body.reserve(length);

    let mut remaining = length;
    while remaining > 0 {
        let want = cmp::min(remaining, scratch.len());
        match read_retry(reader, &mut scratch[..want]) {
            Ok(0) => return Err(Error::UnexpectedEOB),
            Ok(n) => {
                body.extend_from_slice(&scratch[..n]);
                remaining -= n;
            }
            Err(e) => return Err(Error::ReadData(e)),
        }
    }

    verify_delimiter(reader)
}

/// Discard exactly `remaining` body bytes, then verify the record delimiter.
///
/// The scratch buffer bounds the memory used regardless of body size.
pub(crate) fn skip_body<R: BufRead>(
    reader: &mut R,
    mut remaining: u64,
    scratch: &mut [u8],
) -> Result<(), Error> {
    while remaining > 0 {
        let want = cmp::min(remaining, scratch.len() as u64) as usize;
        match read_retry(reader, &mut scratch[..want]) {
            Ok(0) => return Err(Error::UnexpectedEOB),
            Ok(n) => remaining -= n as u64,
            Err(e) => return Err(Error::ReadData(e)),
        }
    }

    verify_delimiter(reader)
}
