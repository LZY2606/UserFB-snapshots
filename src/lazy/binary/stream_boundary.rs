//! Structural scanning of binary Ion 1.0 stream boundaries for the streaming reader.
//!
//! The streaming raw reader works by parsing whatever bytes are currently buffered with a
//! slice-based reader. When that reader reports an [`IonError::Incomplete`], the streaming reader
//! has to decide how many of the buffered bytes precede the incomplete item and can therefore be
//! released before refilling the buffer. The error's reported position is not always a safe
//! boundary: while parsing an annotations wrapper, for example, it may point *inside* the wrapper,
//! and discarding the wrapper's header would make the wrapped value reappear without its
//! annotations after the refill.
//!
//! This module walks the buffered bytes using only the binary framing rules (type descriptors,
//! length `VarUInt`s, NOP pads and annotation wrappers) without materializing any values. It
//! reports the offset of the first item that cannot yet be fully read. It also recognizes NOP pads
//! whose header is complete but whose body is still arriving: those bytes are padding and can be
//! drained as they arrive rather than buffered until the whole (potentially multi-megabyte) pad is
//! present.
//!
//! The framing rules intentionally mirror [`crate::lazy::binary::binary_buffer::BinaryBuffer`] so
//! the boundaries reported here agree with the items the raw reader produces.

use crate::binary::constants::v1_0::{length_codes, IVM};
use crate::result::IonFailure;
use crate::{IonError, IonResult};

/// Type code `0`: NOP padding, or the typed `null` when the length nibble is `15`.
const TYPE_CODE_NOP_OR_NULL: u8 = 0;
/// Type code `1`: booleans carry their value in the header and have no body length.
const TYPE_CODE_BOOL: u8 = 1;
/// Type code `4`: floats have a restricted set of legal length codes.
const TYPE_CODE_FLOAT: u8 = 4;
/// Type code `6`: timestamps must have a body of at least two bytes.
const TYPE_CODE_TIMESTAMP: u8 = 6;
/// Type code `13`: structs. A length nibble of `1` introduces an ordered struct whose actual
/// length is encoded as a `VarUInt`.
const TYPE_CODE_STRUCT: u8 = 13;
/// Type code `14`: an annotations wrapper, or the start of an IVM when the length nibble is `0`.
const TYPE_CODE_ANNOTATION_OR_IVM: u8 = 14;
/// Type code `15`: reserved and illegal in value position.
const TYPE_CODE_RESERVED: u8 = 15;

/// What the streaming reader should do about the first item that cannot yet be read in full.
#[derive(Debug, PartialEq, Eq)]
pub(crate) enum IncompleteAction {
    /// The item is a value (or an IVM, or an annotations wrapper) whose buffered bytes are all
    /// needed to re-parse it after the refill. Only the bytes preceding the item may be released.
    Retain,
    /// The item is a NOP pad whose length `VarUInt` is itself still arriving. Nothing can be
    /// released yet, but the boundary must be re-scanned after the refill so the pad switches to
    /// incremental draining as soon as its header is complete.
    NopPadHeaderIncomplete,
    /// The item is a NOP pad whose header is complete. The buffered pad bytes (header plus the
    /// arrived portion of its body) can be released immediately; `remaining` further body bytes
    /// must be skipped as they arrive.
    DrainableNopPad { buffered: usize, remaining: usize },
}

/// Description of the first item in a buffer that cannot yet be read in full.
#[derive(Debug, PartialEq, Eq)]
pub(crate) struct IncompleteItem {
    /// Offset of the item's first byte within the scanned buffer. Every byte before this offset
    /// belongs to complete items and may be released.
    item_offset: usize,
    action: IncompleteAction,
}

impl IncompleteItem {
    pub(crate) fn item_offset(&self) -> usize {
        self.item_offset
    }

    pub(crate) fn action(&self) -> &IncompleteAction {
        &self.action
    }
}

/// Reads the `VarUInt` beginning at `data[start]`, returning its value and encoded size in bytes.
///
/// Mirrors [`crate::lazy::binary::binary_buffer::BinaryBuffer::read_var_uint`]: an unterminated
/// sequence is reported as incomplete, and a terminated sequence beyond the `usize` capacity as a
/// decoding error with the same message the raw reader produces.
fn read_var_uint(data: &[u8], start: usize) -> IonResult<(usize, usize)> {
    const MAX_ENCODED_SIZE_IN_BYTES: usize = std::mem::size_of::<usize>() * 8 / 7;
    let mut value: usize = 0;
    let mut size_in_bytes: usize = 0;
    for byte in data.get(start..).unwrap_or(&[]) {
        size_in_bytes += 1;
        value = (value << 7) | ((*byte & 0x7F) as usize);
        if byte & 0x80 != 0 {
            if size_in_bytes > MAX_ENCODED_SIZE_IN_BYTES {
                return IonResult::decoding_error(format!(
                    "found a VarUInt that was too large; size = {size_in_bytes}, max size = {MAX_ENCODED_SIZE_IN_BYTES}"
                ));
            }
            return Ok((value, size_in_bytes));
        }
    }
    IonResult::incomplete("a VarUInt", start + size_in_bytes)
}

/// Reads a value's body length and the number of bytes its length encoding occupies, applying the
/// same header-level type validation as
/// [`crate::lazy::binary::binary_buffer::BinaryBuffer::read_value_length`].
fn read_value_body_length(
    data: &[u8],
    type_code: u8,
    length_code: u8,
) -> IonResult<(usize, usize)> {
    // Nulls and booleans carry their complete value in the header and have no length field.
    if length_code == length_codes::NULL {
        return Ok((0, 0));
    }
    if type_code == TYPE_CODE_BOOL {
        return Ok((0, 0));
    }
    // Ordered structs encode their length in a trailing VarUInt even though the length nibble is 1.
    if length_code == length_codes::VAR_UINT || (type_code == TYPE_CODE_STRUCT && length_code == 1)
    {
        let (length, size_in_bytes) = read_var_uint(data, 1)?;
        if type_code == TYPE_CODE_STRUCT && length_code == 1 && length == 0 {
            return IonResult::decoding_error("found an empty ordered struct");
        }
        return Ok((length, size_in_bytes));
    }

    match type_code {
        TYPE_CODE_FLOAT if !matches!(length_code, 0 | 4 | 8) => {
            IonResult::decoding_error("found a float with an illegal length code")
        }
        TYPE_CODE_TIMESTAMP if length_code <= 1 => {
            IonResult::decoding_error("found a timestamp with length <= 1")
        }
        // The length nibble is the body length.
        _ => Ok((length_code as usize, 0)),
    }
}

/// Measures the total encoded length of the single non-NOP item (IVM, plain value, or annotated
/// value) at the beginning of `data`. Returns [`IonError::Incomplete`] if any of the item's bytes
/// are missing, or the same decoding errors the raw reader would raise for malformed framing.
fn measure_item(data: &[u8]) -> IonResult<usize> {
    let Some((&first_byte, _)) = data.first().map(|b| (b, ())) else {
        return IonResult::incomplete("a type descriptor", 0);
    };
    let type_code = first_byte >> 4;
    let length_code = first_byte & 0x0F;

    if type_code == TYPE_CODE_ANNOTATION_OR_IVM && length_code == 0 {
        // An IVM occupies exactly four bytes.
        if data.len() < IVM.len() {
            return IonResult::incomplete("an IVM", 0);
        }
        if data[..IVM.len()] != IVM {
            return IonResult::decoding_error(format!("invalid IVM: {:?}", &data[..IVM.len()]));
        }
        return Ok(IVM.len());
    }

    if type_code == TYPE_CODE_NOP_OR_NULL {
        if length_code != length_codes::NULL {
            // A NOP pad in value position is illegal. A 0x0F typed null is handled by the plain path.
            return IonResult::decoding_error("found a non-value in value position");
        }
    } else if type_code == TYPE_CODE_RESERVED {
        return IonResult::decoding_error("found a non-value in value position");
    }

    if type_code == TYPE_CODE_ANNOTATION_OR_IVM {
        return measure_annotated_item(data, length_code);
    }

    let (body_length, length_size) = read_value_body_length(data, type_code, length_code)?;
    let total_length = 1 + length_size + body_length;
    if data.len() < total_length {
        return IonResult::incomplete("the stream ended unexpectedly in the middle of a value", 0);
    }
    Ok(total_length)
}

/// Measures an annotations wrapper and its wrapped value.
fn measure_annotated_item(data: &[u8], wrapper_length_code: u8) -> IonResult<usize> {
    let (annotations_and_value_length, combined_length_size) =
        if wrapper_length_code == length_codes::VAR_UINT {
            read_var_uint(data, 1)?
        } else {
            (wrapper_length_code as usize, 0)
        };
    let combined_length_header_size = 1 + combined_length_size;

    let (annotations_length, annotations_length_size) =
        read_var_uint(data, combined_length_header_size)?;
    if annotations_length == 0 {
        return IonResult::decoding_error("found an annotations wrapper with no annotations");
    }

    // Mirror the raw reader's wrapper arithmetic, including its overflow checks.
    let expected_value_length = annotations_and_value_length
        .checked_sub(annotations_length_size)
        .and_then(|length| length.checked_sub(annotations_length))
        .ok_or_else(|| {
            IonError::decoding_error(
                "found an annotations sequence longer than its annotations wrapper",
            )
        })?;
    if expected_value_length == 0 {
        return IonResult::decoding_error("found an annotation wrapper with no value");
    }

    let annotations_sequence_start = combined_length_header_size + annotations_length_size;
    let wrapped_value_start = annotations_sequence_start + annotations_length;
    if data.len() <= wrapped_value_start {
        // The wrapped value's type descriptor (or part of the annotations sequence) is missing.
        return IonResult::incomplete("an annotations sequence", 0);
    }

    // Mirror the raw reader's checks on the byte that begins the wrapped value.
    let wrapped_descriptor = data[wrapped_value_start];
    let wrapped_type_code = wrapped_descriptor >> 4;
    let wrapped_length_code = wrapped_descriptor & 0x0F;
    if wrapped_type_code == TYPE_CODE_ANNOTATION_OR_IVM && wrapped_length_code != 0 {
        return IonResult::decoding_error(
            "found an annotations wrapper inside an annotations wrapper",
        );
    }
    if wrapped_type_code == TYPE_CODE_NOP_OR_NULL && wrapped_length_code != length_codes::NULL {
        return IonResult::decoding_error("found a NOP inside an annotations wrapper");
    }

    // Recurse to measure the wrapped value; an incomplete wrapped value means the whole wrapper
    // has to be retained, so the reported boundary remains the wrapper's first byte.
    let wrapped_value_length = measure_item(&data[wrapped_value_start..])?;
    if wrapped_value_length != expected_value_length {
        return IonResult::decoding_error(
            "value length did not match length declared by annotations wrapper",
        );
    }

    let total_length = wrapped_value_start + wrapped_value_length;
    if data.len() < total_length {
        return IonResult::incomplete("the stream ended unexpectedly in the middle of a value", 0);
    }
    Ok(total_length)
}

/// Scans `data` for the first item that is not fully present.
///
/// A return value of `None` means every buffered byte belongs to a complete item (in practice, a
/// run of NOP padding when the raw reader has reached end-of-stream). Otherwise the returned
/// [`IncompleteItem`] identifies the safe release boundary and, for a partially arrived NOP pad,
/// the bytes that can be drained immediately and skipped later.
pub(crate) fn first_incomplete_item(data: &[u8]) -> IonResult<Option<IncompleteItem>> {
    let mut offset = 0;
    while offset < data.len() {
        let first_byte = data[offset];
        let type_code = first_byte >> 4;
        let length_code = first_byte & 0x0F;

        if type_code == TYPE_CODE_NOP_OR_NULL && length_code != length_codes::NULL {
            // A NOP pad. Its body has no structure and never produces a value, so a pad whose
            // header is complete can be drained as its bytes arrive.
            let (body_length, length_size) = if length_code == length_codes::VAR_UINT {
                match read_var_uint(data, offset + 1) {
                    Ok((length, size)) => (length, size),
                    // The pad's own length VarUInt is still arriving: keep the buffered bytes and
                    // re-scan once more of the header has been read.
                    Err(IonError::Incomplete(_)) => {
                        return Ok(Some(IncompleteItem {
                            item_offset: offset,
                            action: IncompleteAction::NopPadHeaderIncomplete,
                        }))
                    }
                    Err(error) => return Err(error),
                }
            } else {
                (length_code as usize, 0)
            };
            let total_pad_size = 1 + length_size + body_length;
            let available = data.len() - offset;
            if available < total_pad_size {
                return Ok(Some(IncompleteItem {
                    item_offset: offset,
                    action: IncompleteAction::DrainableNopPad {
                        // The complete header and the buffered padding interior can all be released.
                        buffered: available,
                        remaining: total_pad_size - available,
                    },
                }));
            }
            offset += total_pad_size;
            continue;
        }

        match measure_item(&data[offset..]) {
            Ok(item_length) => offset += item_length,
            // A non-NOP item needs every one of its buffered bytes for the next parse.
            Err(IonError::Incomplete(_)) => {
                return Ok(Some(IncompleteItem {
                    item_offset: offset,
                    action: IncompleteAction::Retain,
                }))
            }
            Err(error) => return Err(error),
        }
    }
    Ok(None)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::IonError;

    fn var_uint(mut n: usize) -> Vec<u8> {
        let mut out = vec![(n & 0x7F) as u8 | 0x80];
        n >>= 7;
        while n > 0 {
            out.push((n & 0x7F) as u8);
            n >>= 7;
        }
        out.reverse();
        out
    }

    fn typed(type_code: u8, body: &[u8]) -> Vec<u8> {
        let mut out = vec![type_code << 4 | body.len() as u8];
        out.extend_from_slice(body);
        out
    }

    fn annotated(sids: &[usize], value: &[u8]) -> Vec<u8> {
        let sequence: Vec<u8> = sids.iter().flat_map(|sid| var_uint(*sid)).collect();
        let mut body = var_uint(sequence.len());
        body.extend(sequence);
        body.extend_from_slice(value);
        let mut out = vec![0xE0 | 0x0E]; // type code 14, length nibble 14 (VarUInt follows)
        out.extend(var_uint(body.len()));
        out.extend(body);
        out
    }

    fn nop_pad(total: usize) -> Vec<u8> {
        if total <= 14 {
            let mut out = vec![(total - 1) as u8];
            out.resize(total, 0);
            return out;
        }
        for header in 2..8 {
            let body = total - header;
            if body >= 14 && var_uint(body).len() == header - 1 {
                let mut out = vec![0x0E];
                out.extend(var_uint(body));
                out.resize(total, 0);
                return out;
            }
        }
        let mut out = vec![0x00];
        out.extend(nop_pad(total - 1));
        out
    }

    #[test]
    fn empty_buffer_has_no_incomplete_item() {
        assert_eq!(first_incomplete_item(&[]).unwrap(), None);
    }

    #[test]
    fn complete_items_and_pads_have_no_incomplete_item() {
        let mut data = IVM.to_vec();
        data.extend(typed(8, b"hello"));
        data.extend(nop_pad(7));
        data.extend(annotated(&[4], &typed(2, &[1])[..]));
        assert_eq!(first_incomplete_item(&data).unwrap(), None);
    }

    #[test]
    fn truncated_value_is_retained_from_its_start() {
        let mut data = IVM.to_vec();
        let complete = typed(8, b"foo");
        data.extend(complete);
        let split_at = data.len();
        data.extend([0x8A, b'a', b'b']); // length-10 string with three body bytes
        let item = first_incomplete_item(&data).unwrap().unwrap();
        assert_eq!(item.item_offset(), split_at);
        assert_eq!(item.action(), &IncompleteAction::Retain);
    }

    #[test]
    fn truncated_annotation_wrapper_keeps_the_whole_wrapper() {
        let value = typed(8, b"hello world");
        let wrapper = annotated(&[4, 5], &value);
        for cut in 1..wrapper.len() {
            let mut data = IVM.to_vec();
            let prefix_end = data.len();
            data.extend_from_slice(&wrapper[..cut]);
            let item = first_incomplete_item(&data).unwrap().unwrap();
            // The boundary must never land inside the wrapper.
            assert_eq!(item.item_offset(), prefix_end, "cut at {cut}");
            assert_eq!(item.action(), &IncompleteAction::Retain);
        }
    }

    #[test]
    fn partially_arrived_nop_pad_is_drainable() {
        let pad = nop_pad(100_000);
        let mut data = IVM.to_vec();
        let pad_start = data.len();
        data.extend_from_slice(&pad[..500]); // header plus part of the body
        let item = first_incomplete_item(&data).unwrap().unwrap();
        assert_eq!(item.item_offset(), pad_start);
        assert_eq!(
            item.action(),
            &IncompleteAction::DrainableNopPad {
                buffered: 500,
                remaining: pad.len() - 500,
            }
        );
    }

    #[test]
    fn nop_pad_with_split_length_varuint_is_retained() {
        // A long pad: 0x0E followed by a multi-byte length. Cut in the middle of the length.
        let pad = nop_pad(100_000);
        let mut data = IVM.to_vec();
        let pad_start = data.len();
        data.extend_from_slice(&pad[..2]); // descriptor plus one length byte, no terminator
        let item = first_incomplete_item(&data).unwrap().unwrap();
        assert_eq!(item.item_offset(), pad_start);
        assert_eq!(item.action(), &IncompleteAction::NopPadHeaderIncomplete);
    }

    #[test]
    fn complete_prefix_preceding_a_truncated_item_is_releasable() {
        let mut data = IVM.to_vec();
        data.extend(typed(2, &[7]));
        data.extend(nop_pad(5));
        let split_at = data.len();
        data.extend([0x85, b'a']); // length-5 string with one body byte
        let item = first_incomplete_item(&data).unwrap().unwrap();
        assert_eq!(item.item_offset(), split_at);
    }

    #[test]
    fn malformed_wrapper_lengths_are_decoding_errors() {
        // Wrapper declares more annotation bytes than the wrapper contains.
        let bad = vec![0xEE, 0x85, 0x84, 0x21, 0x01];
        assert!(matches!(
            first_incomplete_item(&bad),
            Err(IonError::Decoding(_))
        ));
    }

    #[test]
    fn reserved_type_code_is_a_decoding_error() {
        let bad = vec![0xFF];
        assert!(matches!(
            first_incomplete_item(&bad),
            Err(IonError::Decoding(_))
        ));
    }

    #[test]
    fn unterminated_var_uint_is_incomplete() {
        // A string with a split length VarUInt. Incompleteness becomes a boundary at the item's
        // start; decoding errors propagate.
        let bad = vec![0x8E, 0x01, 0x02];
        let item = first_incomplete_item(&bad).unwrap().unwrap();
        assert_eq!(item.item_offset(), 0);
        assert_eq!(item.action(), &IncompleteAction::Retain);
    }

    #[test]
    fn typed_null_and_boolean_are_complete_one_byte_values() {
        // 0x0F null, 0x10 false, 0x11 true.
        let data = vec![0x0F, 0x10, 0x11];
        assert_eq!(first_incomplete_item(&data).unwrap(), None);
    }

    #[test]
    fn illegal_float_and_timestamp_lengths_are_decoding_errors() {
        assert!(matches!(
            first_incomplete_item(&[0x43, 0, 0, 0]), // float with length 3
            Err(IonError::Decoding(_))
        ));
        assert!(matches!(
            first_incomplete_item(&[0x61, 0x00]), // timestamp with length 1
            Err(IonError::Decoding(_))
        ));
    }

    #[test]
    fn annotation_wrapper_with_nop_value_is_a_decoding_error() {
        // Wrapper around a 2-byte NOP pad: E4 81 81 01 00 -> wrapper length 4, seq length 1,
        // wrapped value descriptor 0x01 (a NOP).
        let bad = vec![0xE4, 0x81, 0x81, 0x01, 0x00];
        assert!(matches!(
            first_incomplete_item(&bad),
            Err(IonError::Decoding(_))
        ));
    }

    #[test]
    fn nested_annotation_wrappers_are_a_decoding_error() {
        // Outer wrapper whose wrapped value descriptor is itself an annotation wrapper (0xE1).
        let bad = vec![0xE5, 0x81, 0x81, 0xE1, 0x21];
        assert!(matches!(
            first_incomplete_item(&bad),
            Err(IonError::Decoding(_))
        ));
    }

    #[test]
    fn empty_annotation_wrapper_is_a_decoding_error() {
        // Wrapper with a zero-length annotations sequence.
        let bad = vec![0xE2, 0x81, 0x80];
        assert!(matches!(
            first_incomplete_item(&bad),
            Err(IonError::Decoding(_))
        ));
    }
}
