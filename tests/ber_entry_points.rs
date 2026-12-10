// Ensure all BER parsing entry points produce the same object tree for valid BER.

use der_parser::ber::*;
use der_parser::error::*;
use hex_literal::hex;

fn count(o: &BerObject) -> usize {
    1 + match &o.content {
        BerObjectContent::Sequence(v) | BerObjectContent::Set(v) => v.iter().map(count).sum(),
        _ => 0,
    }
}

/// Compare the tree produced by every entry point that builds a full `BerObject` tree.
fn assert_entry_points_agree(data: &[u8]) {
    let (rem_all, from_parse_ber) = parse_ber(data).expect("parse_ber failed");
    assert_eq!(rem_all, &b""[..], "parse_ber left trailing bytes");

    let (rem, from_any_r) = parse_ber_any_r(data, MAX_RECURSION).expect("parse_ber_any_r failed");
    assert_eq!(rem, &b""[..]);
    assert_eq!(from_any_r, from_parse_ber);

    let (rem, from_recursive) =
        parse_ber_recursive(data, MAX_RECURSION).expect("parse_ber_recursive failed");
    assert_eq!(rem, &b""[..]);
    assert_eq!(from_recursive, from_parse_ber);

    // `TryFrom<Any>` decodes by tag (implicit tagging support), so it is only compared for
    // universal-class objects. The `Any` is obtained from the crate's own `parse_ber_any`, which
    // delimits indefinite-length content correctly.
    if from_parse_ber.is_universal() {
        use core::convert::TryFrom;
        let (_, any) = parse_ber_any(data).expect("parse_ber_any failed");
        let obj = BerObject::try_from(any).expect("BerObject::try_from(Any) failed");
        assert_eq!(obj, from_parse_ber);
        let (_, any) = parse_ber_any(data).expect("parse_ber_any failed");
        let obj = BerObject::try_from(&any).expect("BerObject::try_from(&Any) failed");
        assert_eq!(obj, from_parse_ber);
    }

    // parse_ber_container must delimit the same content.
    let (rem, content_len) = parse_ber_container::<_, _, BerError>(|i, _| Ok((i, i.len())))(data)
        .expect("parse_ber_container failed");
    assert_eq!(rem, &b""[..]);
    assert!(content_len <= data.len());
}

#[test]
fn entry_points_agree_indefinite_with_empty_fields() {
    // SEQUENCE (indefinite) with empty [0], [1] and application/private fields
    let data = hex!("30 80 80 00 81 01 00 a0 00 42 00 c3 00 01 01 ff 00 00");
    assert_entry_points_agree(&data);
    let (_, obj) = parse_ber(&data).unwrap();
    assert_eq!(count(&obj), 7);
}

#[test]
fn entry_points_agree_nested_indefinite() {
    let data = hex!("30 80 31 80 30 80 80 00 00 00 00 00 05 00 00 00");
    assert_entry_points_agree(&data);
}

#[test]
fn entry_points_agree_definite() {
    let data = hex!("30 0a 02 03 01 00 01 04 03 62 61 64");
    assert_entry_points_agree(&data);
}

#[test]
fn entry_points_agree_deep_indefinite() {
    let mut data = hex!("02 01 01").to_vec();
    for _ in 0..40 {
        let mut w = vec![0x30, 0x80];
        w.extend_from_slice(&data);
        w.extend_from_slice(&[0x00, 0x00]);
        data = w;
    }
    assert_entry_points_agree(&data);
    let (_, obj) = parse_ber(&data).unwrap();
    assert_eq!(count(&obj), 41);
}
