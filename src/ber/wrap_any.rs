use alloc::string::String;

use super::{BerObject, BerObjectContent, BitStringObject};
use crate::ber::parser::is_canonical_end_of_content;
use crate::ber::{
    ber_get_object_content, ber_read_element_header, ber_skip_object_content, MAX_OBJECT_SIZE,
    MAX_RECURSION,
};
use crate::error::{BerError, BerResult};
use alloc::vec::Vec;
use asn1_rs::*;
use nom::bytes::streaming::take;
use nom::Err;
use rusticata_macros::custom_check;

/// Read a BER header and scan its content, with class-aware End-Of-Content detection.
///
/// This is the equivalent of `asn1_rs::Any::from_ber`, but fixes the End-Of-Content detection
/// (asn1-rs only checks the tag number and length, so empty `[0]` fields would wrongly terminate
/// indefinite-length objects).
fn read_any_class_aware(i: &[u8]) -> BerResult<'_, Any<'_>> {
    let (i, hdr) = ber_read_element_header(i)?;
    let (rem, data) = ber_get_object_content(i, &hdr, MAX_RECURSION)?;
    Ok((rem, Any::new(hdr, data)))
}

/// Parse any BER object recursively, specifying the maximum recursion depth and expected tag
///
/// Raise an error if the maximum recursion depth was reached.
pub fn parse_ber_any_with_tag_r(i: &[u8], tag: Tag, max_depth: usize) -> BerResult<'_> {
    custom_check!(i, max_depth == 0, BerError::BerMaxDepth)?;
    let (rem, any) = read_any_class_aware(i)?;
    any.header.assert_tag(tag)?;
    let obj = try_berobject_from_any(any, max_depth)?;
    Ok((rem, obj))
}

/// Parse any BER object recursively, specifying the maximum recursion depth
///
/// Raise an error if the maximum recursion depth was reached.
pub fn parse_ber_any_r(i: &[u8], max_depth: usize) -> BerResult<'_> {
    custom_check!(i, max_depth == 0, BerError::BerMaxDepth)?;
    let (rem, any) = read_any_class_aware(i)?;
    let obj = try_berobject_from_any(any, max_depth)?;
    Ok((rem, obj))
}

/// Parse any BER object (not recursive)
pub fn parse_ber_any(i: &[u8]) -> BerResult<'_, Any<'_>> {
    read_any_class_aware(i)
}

macro_rules! from_obj {
    ($header:ident, $content:expr) => {
        BerObject::from_header_and_content($header, $content)
    };
    (STRING $ty:ident, $any:ident, $header:ident) => {
        from_obj!(STRING $ty, $ty, $any, $header)
    };
    // macro variant when enum variant is not the same as char type
    (STRING $ty:ident, $variant:ident, $any:ident, $header:ident) => {{
        custom_check!($any.data, $header.constructed(), BerError::Unsupported)?; // XXX valid in BER (8.21)
        <$ty>::test_valid_charset($any.data)?;
        let s = core::str::from_utf8($any.data)?;
        Ok(BerObject::from_header_and_content(
            $header,
            BerObjectContent::$variant(s),
        ))
    }};
}

/// Build an object from a universal-class header and the (already delimited) content bytes.
///
/// Sequence and Set objects are *not* handled here: their children must be parsed
/// incrementally by the caller (see [`read_berobject_inner`]).
fn build_leaf_object<'a>(any: Any<'a>) -> Result<BerObject<'a>> {
    let obj_from = BerObject::from_header_and_content;
    let header = any.header.clone();
    match any.tag() {
        Tag::BitString => {
            if any.data.is_empty() {
                return Err(BerError::BerValueError);
            }
            custom_check!(any.data, header.constructed(), BerError::Unsupported)?; // XXX valid in BER (8.6.3)
            let ignored_bits = any.data[0];
            let data = &any.data[1..];
            Ok(obj_from(
                header,
                BerObjectContent::BitString(ignored_bits, BitStringObject { data }),
            ))
        }
        Tag::BmpString => {
            custom_check!(any.data, header.constructed(), BerError::Unsupported)?; // XXX valid in BER (8.6.3)
            if any.data.len() % 2 != 0 {
                return Err(BerError::Unsupported);
            }
            let v: Vec<u16> = any
                .data
                .chunks_exact(2)
                .map(|a| u16::from_be_bytes([a[0], a[1]]))
                .collect();
            let _s = String::from_utf16(&v)?;
            Ok(obj_from(header, BerObjectContent::BmpString(any.data)))
        }
        Tag::Boolean => {
            let b = any.bool()?;
            Ok(obj_from(header, BerObjectContent::Boolean(b)))
        }
        Tag::EndOfContent => Ok(obj_from(header, BerObjectContent::EndOfContent)),
        Tag::Enumerated => {
            let obj = any.enumerated()?;
            Ok(obj_from(header, BerObjectContent::Enum(obj.0 as u64)))
        }
        Tag::GeneralizedTime => {
            let time = any.generalizedtime()?;
            Ok(obj_from(header, BerObjectContent::GeneralizedTime(time.0)))
        }
        Tag::GeneralString => from_obj!(STRING GeneralString, any, header),
        Tag::GraphicString => from_obj!(STRING GraphicString, any, header),
        Tag::Ia5String => from_obj!(STRING Ia5String, IA5String, any, header),
        Tag::Integer => {
            let obj = obj_from(header, BerObjectContent::Integer(any.data));
            Ok(obj)
        }
        Tag::Null => Ok(obj_from(header, BerObjectContent::Null)),
        Tag::NumericString => from_obj!(STRING NumericString, any, header),
        Tag::ObjectDescriptor => from_obj!(STRING ObjectDescriptor, any, header),
        Tag::OctetString => Ok(obj_from(header, BerObjectContent::OctetString(any.data))),
        Tag::Oid => {
            let oid = any.oid()?;
            Ok(obj_from(header, BerObjectContent::OID(oid)))
        }
        Tag::PrintableString => from_obj!(STRING PrintableString, any, header),
        Tag::RelativeOid => {
            let oid = any.relative_oid()?;
            Ok(obj_from(header, BerObjectContent::RelativeOID(oid)))
        }
        Tag::TeletexString => from_obj!(STRING TeletexString, T61String, any, header),
        Tag::UtcTime => {
            let time = any.utctime()?;
            Ok(obj_from(header, BerObjectContent::UTCTime(time.0)))
        }
        Tag::UniversalString => {
            custom_check!(any.data, header.constructed(), BerError::Unsupported)?; // XXX valid in BER (8.21)

            // as detailed in asn1-rs, UniversalString allocates memory since the UCS-4 to UTF-8 conversion requires a memory allocation.
            // so, the charset is not checked here
            Ok(obj_from(
                header,
                BerObjectContent::UniversalString(any.data),
            ))
        }
        Tag::Utf8String => from_obj!(STRING Utf8String, UTF8String, any, header),
        Tag::VideotexString => from_obj!(STRING VideotexString, any, header),
        Tag::VisibleString => from_obj!(STRING VisibleString, any, header),
        Tag::Sequence | Tag::Set => {
            // handled by the caller, which parses children incrementally
            Err(BerError::BerTypeError)
        }
        _ => {
            // Note for: Tag::EmbeddedPdv | Tag::External | Tag::RealType
            // these types have no mapping in the BerObjectContent enum,
            // so we use the Unknown type
            Ok(obj_from(header, BerObjectContent::Unknown(any)))
        }
    }
}

/// Parse the children of a constructed object from an already-delimited content slice.
///
/// The slice must contain exactly the concatenation of the children: parsing stops when it is
/// empty. Every child is parsed independently, so it starts with a fresh indefinite-length scan
/// budget (this mirrors the historical parser, which parsed each child from its own `Any`).
fn parse_children_until_end<'a>(
    mut data: &'a [u8],
    child_depth: usize,
) -> Result<Vec<BerObject<'a>>> {
    let mut objects = Vec::new();
    while !data.is_empty() {
        let (rem, hdr) = ber_read_element_header(data)?;
        let (rem, obj) = read_berobject_inner(rem, &hdr, child_depth, MAX_RECURSION)?;
        objects.push(obj);
        data = rem;
    }
    Ok(objects)
}

/// Parse the children of an indefinite-length constructed object, in a single pass, until the
/// End-Of-Content marker (which is consumed but not returned).
///
/// `scan_budget` is the remaining budget of the enclosing indefinite-length scan. Each child
/// consumes one level of it, as does the End-Of-Content marker itself; this reproduces the depth
/// limit of the historical pre-scan.
fn parse_children_until_eoc<'a>(
    mut i: &'a [u8],
    child_depth: usize,
    scan_budget: usize,
) -> BerResult<'a, Vec<BerObject<'a>>> {
    let mut objects = Vec::new();
    let child_scan = scan_budget - 1;
    loop {
        let (i2, hdr) = ber_read_element_header(i)?;
        let header_len = i.len() - i2.len();
        if is_canonical_end_of_content(&hdr, header_len) {
            // The marker itself is a child of the indefinite object for depth accounting.
            if child_scan == 0 {
                return Err(Err::Error(BerError::BerMaxDepth));
            }
            return Ok((i2, objects));
        }
        let (i3, obj) = read_berobject_inner(i2, &hdr, child_depth, child_scan)?;
        objects.push(obj);
        i = i3;
    }
}

/// Parse one BER object, given its header and the input following it.
///
/// `depth` is the remaining object-nesting budget (decremented for each constructed object).
/// `scan` is the remaining budget of the enclosing indefinite-length scan.
///
/// Both budgets are preserved from the historical (scan first, then rebuild) implementation:
/// - `scan` mirrors `ber_skip_object_content`: a value of 0 is an immediate `BerMaxDepth`, and each
///   child of an indefinite-length object (including the End-Of-Content marker) consumes one level;
/// - `depth` mirrors `try_berobject_from_any`: it is checked when the object is built, and
///   decremented for the children of constructed objects.
fn read_berobject_inner<'a>(
    i: &'a [u8],
    hdr: &Header<'a>,
    depth: usize,
    scan: usize,
) -> BerResult<'a, BerObject<'a>> {
    let obj_from = BerObject::from_header_and_content;
    let universal = hdr.class() == Class::Universal;
    if scan == 0 {
        return Err(Err::Error(BerError::BerMaxDepth));
    }
    match hdr.length() {
        Length::Definite(l) => {
            let (rest, data) = take(l)(i)?;
            if depth == 0 {
                return Err(Err::Error(BerError::BerMaxDepth));
            }
            let content = if universal {
                match hdr.tag() {
                    Tag::Sequence | Tag::Set => {
                        hdr.assert_constructed()?;
                        let objects = parse_children_until_end(data, depth - 1)?;
                        if hdr.tag() == Tag::Sequence {
                            BerObjectContent::Sequence(objects)
                        } else {
                            BerObjectContent::Set(objects)
                        }
                    }
                    _ => build_leaf_object(Any::new(hdr.clone(), data))?.content,
                }
            } else {
                BerObjectContent::Unknown(Any::new(hdr.clone(), data))
            };
            Ok((rest, obj_from(hdr.clone(), content)))
        }
        Length::Indefinite => {
            // X.690 8.1.3.2: indefinite length form is only allowed for constructed encodings
            if hdr.is_primitive() {
                return Err(Err::Error(BerError::ConstructExpected));
            }
            if universal && matches!(hdr.tag(), Tag::Sequence | Tag::Set) {
                if depth == 0 {
                    // Preserve error precedence: the historical parser scanned the whole content
                    // (which may fail with `Incomplete`) before reporting the depth error.
                    let _ = ber_skip_object_content(i, hdr, scan)?;
                    return Err(Err::Error(BerError::BerMaxDepth));
                }
                hdr.assert_constructed()?;
                let (rest, objects) = parse_children_until_eoc(i, depth - 1, scan)?;
                let content = if hdr.tag() == Tag::Sequence {
                    BerObjectContent::Sequence(objects)
                } else {
                    BerObjectContent::Set(objects)
                };
                Ok((rest, obj_from(hdr.clone(), content)))
            } else {
                // Not a sequence/set: the raw content is needed as-is.
                let (rest, data) = ber_get_object_content(i, hdr, scan)?;
                if depth == 0 {
                    return Err(Err::Error(BerError::BerMaxDepth));
                }
                let content = if universal {
                    build_leaf_object(Any::new(hdr.clone(), data))?.content
                } else {
                    BerObjectContent::Unknown(Any::new(hdr.clone(), data))
                };
                Ok((rest, obj_from(hdr.clone(), content)))
            }
        }
    }
}

/// Read element content as Universal object, or Unknown
// TODO implement the function for BerObjectContent (to replace ber_read_element_content_as)
// note: we cannot implement TryFrom because of the `max_depth` argument
pub(crate) fn try_read_berobjectcontent_as(
    i: &[u8],
    tag: Tag,
    length: Length,
    constructed: bool,
    max_depth: usize,
) -> BerResult<'_, BerObjectContent<'_>> {
    if let Length::Definite(l) = length {
        custom_check!(i, l > MAX_OBJECT_SIZE, BerError::InvalidLength)?;
        if i.len() < l {
            return Err(Err::Incomplete(Needed::new(l)));
        }
    }
    let header = Header::new(Class::Universal, constructed, tag, length);
    // The historical implementation scanned the content with `max_depth` (not `MAX_RECURSION`)
    // before rebuilding the object, so use the same budget for the scan here.
    let (rem, object) = read_berobject_inner(i, &header, max_depth, max_depth)?;
    Ok((rem, object.content))
}

/// Build a `BerObject` from an `Any` object.
///
/// Objects that are not in the universal class are returned as `Unknown`, preserving the
/// historical behaviour of the `parse_ber_any_*` entry points.
///
/// This follows the asn1-rs convention: `any.data` is the object content, with the
/// End-Of-Content marker of indefinite-length objects already removed. The content is therefore
/// considered delimited: a constructed object's children are parsed until `any.data` is exhausted.
pub(crate) fn try_berobject_from_any<'a>(any: Any<'a>, max_depth: usize) -> Result<BerObject<'a>> {
    custom_check!(any.data, max_depth == 0, BerError::BerMaxDepth)?;
    let header = any.header.clone();
    if header.class() != Class::Universal {
        return Ok(BerObject::from_header_and_content(
            header,
            BerObjectContent::Unknown(any),
        ));
    }
    let decode = header.clone();
    build_object_from_content(header, decode, any.data, max_depth)
}

/// Build a `BerObject` from an `Any` object, decoding the content according to the tag.
///
/// This follows the historical `TryFrom<Any>` semantics: the object class is *not* checked, so
/// implicitly tagged objects are decoded by their (implicit) tag. Content is decoded as if the
/// object were universal, but the returned object keeps the original header.
pub(crate) fn try_berobject_from_any_ignore_class<'a>(
    any: Any<'a>,
    max_depth: usize,
) -> Result<BerObject<'a>> {
    custom_check!(any.data, max_depth == 0, BerError::BerMaxDepth)?;
    let outer = any.header.clone();
    let decode = Header::new(Class::Universal, outer.constructed(), outer.tag(), outer.length());
    build_object_from_content(outer, decode, any.data, max_depth)
}

/// Build an object from a header and its (already delimited) content bytes.
///
/// `content` must exclude the End-Of-Content marker for indefinite-length objects. `decode` is the
/// header used to interpret the content (its class is used for `Unknown` objects); `outer` is the
/// header of the returned object.
fn build_object_from_content<'a>(
    outer: Header<'a>,
    decode: Header<'a>,
    content: &'a [u8],
    max_depth: usize,
) -> Result<BerObject<'a>> {
    let data = match outer.length() {
        Length::Definite(l) => {
            if content.len() < l {
                return Err(BerError::Incomplete(Needed::new(l)));
            }
            &content[..l]
        }
        Length::Indefinite => content,
    };
    let obj_content = match outer.tag() {
        Tag::Sequence | Tag::Set => {
            decode.assert_constructed()?;
            let objects = parse_children_until_end(data, max_depth - 1)?;
            if outer.tag() == Tag::Sequence {
                BerObjectContent::Sequence(objects)
            } else {
                BerObjectContent::Set(objects)
            }
        }
        _ => build_leaf_object(Any::new(decode, data))?.content,
    };
    Ok(BerObject::from_header_and_content(outer, obj_content))
}

#[cfg(test)]
mod tests {
    use crate::ber::{BerObject, BerObjectContent, MAX_RECURSION};
    use crate::error::BerError;
    use hex_literal::hex;
    use test_case::test_case;

    use super::parse_ber_any_r;

    #[test_case(&hex!("01 01 00") => matches Ok(BerObject{header:_, content:BerObjectContent::Boolean(false)}) ; "val false")]
    #[test_case(&hex!("01 01 ff") => matches Ok(BerObject{header:_, content:BerObjectContent::Boolean(true)}) ; "val true")]
    #[test_case(&hex!("01 01 7f") => matches Ok(BerObject{header:_, content:BerObjectContent::Boolean(true)}) ; "true not ff")]
    #[test_case(&hex!("02 02 00 ff") => matches Ok(BerObject{header:_, content:BerObjectContent::Integer(_)}) ; "u32-255")]
    #[test_case(&hex!("02 02 01 23") => matches Ok(BerObject{header:_, content:BerObjectContent::Integer(_)}) ; "u32-0x123")]
    #[test_case(&hex!("02 04 ff ff ff ff") => matches Ok(BerObject{header:_, content:BerObjectContent::Integer(_)}) ; "u32-long-neg")]
    #[test_case(&hex!("0c 04 31 32 33 34") => matches Ok(BerObject{header:_, content:BerObjectContent::UTF8String("1234")}) ; "utf8: numeric")]
    #[test_case(&hex!("0d 04 c2 7b 03 02") => matches Ok(BerObject{header:_, content:BerObjectContent::RelativeOID(_)}) ; "relative OID")]
    #[test_case(&hex!("12 04 31 32 33 34") => matches Ok(BerObject{header:_, content:BerObjectContent::NumericString("1234")}) ; "numeric string")]
    #[test_case(&hex!("12 04 01 02 03 04") => matches Err(BerError::StringInvalidCharset) ; "numeric string err")]
    #[test_case(&hex!("13 04 31 32 33 34") => matches Ok(BerObject{header:_, content:BerObjectContent::PrintableString("1234")}) ; "printable string")]
    #[test_case(&hex!("13 04 01 02 03 04") => matches Err(BerError::StringInvalidCharset) ; "printable string err")]
    #[test_case(&hex!("16 04 31 32 33 34") => matches Ok(BerObject{header:_, content:BerObjectContent::IA5String("1234")}) ; "ia5: numeric")]
    #[test_case(&hex!("1a 04 31 32 33 34") => matches Ok(BerObject{header:_, content:BerObjectContent::VisibleString("1234")}) ; "visible: numeric")]
    #[test_case(&hex!("1e 08 00 55 00 73 00 65 00 72") => matches Ok(BerObject{header:_, content:BerObjectContent::BmpString(b"\x00U\x00s\x00e\x00r")}) ; "bmp")]
    #[test_case(&hex!("30 80 04 03 56 78 90 00 00") => matches Ok(BerObject{header:_, content:BerObjectContent::Sequence(_)}) ; "indefinite length")]
    #[test_case(&hex!("c0 03 01 00 01") => matches Ok(BerObject{header:_, content:BerObjectContent::Unknown(_)}) ; "private")]
    fn ber_from_any(i: &[u8]) -> Result<BerObject<'_>, BerError> {
        let (rem, res) = parse_ber_any_r(i, MAX_RECURSION)?;
        assert!(rem.is_empty());
        // dbg!(&res);
        Ok(res)
    }
}
