// Regression tests for BER indefinite-length parsing.
//
// Two classes of bugs are covered here:
// - empty context/application/private fields (e.g. `80 00`, `[0]` with zero length) were wrongly
//   treated as End-Of-Content markers, truncating indefinite-length objects (and silently
//   returning a partial object with trailing bytes);
// - parsing indefinite-length objects was quadratic (the content was scanned, then parsed again).

use der_parser::ber::*;
use der_parser::error::*;
use hex_literal::hex;
use nom::Err;

/// Build `n` nested indefinite-length sequences around `leaf`.
fn nested_indefinite(n: usize, leaf: &[u8]) -> Vec<u8> {
    let mut v = leaf.to_vec();
    for _ in 0..n {
        let mut w = vec![0x30, 0x80];
        w.extend_from_slice(&v);
        w.extend_from_slice(&[0x00, 0x00]);
        v = w;
    }
    v
}

#[test]
fn test_ber_empty_fields_in_indefinite_sequence() {
    // SEQUENCE (indefinite) { [0] (empty), [1] { 0 }, [0] (empty, constructed), TRUE }
    let data = hex!("30 80 80 00 81 01 00 a0 00 01 01 ff 00 00");
    let (rem, obj) = parse_ber(&data).expect("parsing failed");
    assert_eq!(rem, &b""[..]);
    let v = obj.as_sequence().expect("not a sequence");
    assert_eq!(v.len(), 4);
    assert!(v[0].is_contextspecific());
    assert_eq!(v[0].as_slice(), Ok(&b""[..]));
    assert_eq!(v[1].as_slice(), Ok(&[0][..]));
    assert_eq!(v[2].as_slice(), Ok(&b""[..]));
    assert_eq!(v[3].as_bool(), Ok(true));
}

#[test]
fn test_ber_empty_fields_all_classes() {
    // SEQUENCE (indefinite) { [0], APPLICATION [2], PRIVATE [3], NULL, INTEGER(1) }
    let data = hex!("30 80 80 00 42 00 c3 00 05 00 02 01 01 00 00");
    let (rem, obj) = parse_ber(&data).expect("parsing failed");
    assert_eq!(rem, &b""[..]);
    let v = obj.as_sequence().expect("not a sequence");
    assert_eq!(v.len(), 5);
    assert_eq!(v[2].class(), Class::Private);
}

#[test]
fn test_ber_indefinite_nested_empty_fields() {
    // SEQUENCE (indefinite) { SEQUENCE (indefinite) { [0] (empty) } }
    let data = hex!("30 80 30 80 80 00 00 00 00 00");
    let (rem, obj) = parse_ber(&data).expect("parsing failed");
    assert_eq!(rem, &b""[..]);
    let outer = obj.as_sequence().expect("not a sequence");
    let inner = outer[0].as_sequence().expect("not a sequence");
    assert_eq!(inner.len(), 1);
}

#[test]
fn test_ber_constructed_empty_field_indefinite() {
    // SEQUENCE (indefinite) { [0] (constructed, indefinite) { } }
    let data = hex!("30 80 a0 80 00 00 00 00");
    let (rem, obj) = parse_ber(&data).expect("parsing failed");
    assert_eq!(rem, &b""[..]);
    let v = obj.as_sequence().expect("not a sequence");
    assert_eq!(v.len(), 1);
    assert!(v[0].is_constructed());
}

#[test]
fn test_ber_indefinite_long_sequence_no_trailing() {
    // 40 nested indefinite-length sequences; all bytes must be consumed.
    let data = nested_indefinite(40, &hex!("02 01 01"));
    let (rem, obj) = parse_ber(&data).expect("parsing failed");
    assert_eq!(rem, &b""[..]);
    let mut o = &obj;
    let mut depth = 0;
    while let BerObjectContent::Sequence(ref v) = o.content {
        depth += 1;
        match v.first() {
            Some(next) => o = next,
            None => break,
        }
    }
    assert_eq!(depth, 40);
}

#[test]
fn test_ber_truncated_indefinite_fails() {
    // missing End-Of-Content: must raise an error, never succeed silently
    let data = hex!("30 80 02 01 01");
    let res = parse_ber(&data);
    assert!(res.is_err());

    // truncated in the middle of a nested object
    let data = hex!("30 80 30 80 02 01");
    assert!(parse_ber(&data).is_err());
}

#[test]
fn test_ber_indefinite_primitive_fails() {
    // X.690 8.1.3.2: indefinite length form shall not be used for primitive encodings
    let data = hex!("02 80 00 00");
    assert_eq!(
        parse_ber(&data),
        Err(Err::Error(BerError::ConstructExpected))
    );
}

#[test]
fn test_ber_deep_nesting_limit() {
    // `n` nested definite-length sequences around an INTEGER need `n + 1` levels of depth, so
    // `MAX_RECURSION` allows at most 49 nested sequences; one more must fail with BerMaxDepth.
    let build = |n: usize| {
        let mut v = hex!("02 01 01").to_vec();
        for _ in 0..n {
            let mut w = vec![0x30];
            if v.len() < 128 {
                w.push(v.len() as u8);
            } else {
                w.extend_from_slice(&[0x81, v.len() as u8]);
            }
            w.extend_from_slice(&v);
            v = w;
        }
        v
    };
    let data = build(MAX_RECURSION - 1);
    assert_eq!(parse_ber(&data).map(|(r, _)| r.len()), Ok(0));
    let data = build(MAX_RECURSION);
    assert_eq!(
        parse_ber(&data),
        Err(Err::Error(BerError::BerMaxDepth))
    );
}

#[test]
fn test_ber_empty_end_of_content_only() {
    // An indefinite-length sequence terminated right away is valid (and empty)
    let data = hex!("30 80 00 00");
    let (rem, obj) = parse_ber(&data).expect("parsing failed");
    assert_eq!(rem, &b""[..]);
    assert_eq!(obj.as_sequence(), Ok(&vec![]));
}

#[test]
fn test_ber_zero_length_field_not_eoc_at_top_level() {
    // A bare empty `[0]` object (definite length) must not be confused with an EOC
    let data = hex!("80 00");
    let (rem, obj) = parse_ber(&data).expect("parsing failed");
    assert_eq!(rem, &b""[..]);
    assert_eq!(obj.class(), Class::ContextSpecific);
    assert_eq!(obj.tag(), Tag(0));
    assert_eq!(obj.length(), Length::Definite(0));
}
