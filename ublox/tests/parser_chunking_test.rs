#![cfg(feature = "alloc")]

//! Regression tests for parsing a mixed UBX/RTCM3 stream that arrives in
//! arbitrary chunks, as the base-station relay sees it from a serial port or
//! TCP socket.

use ublox::{proto23::Proto23, AnyPacketRef, Parser};

/// Deterministic mixed stream: valid UBX frames and valid RTCM3 frames, with a
/// few bytes of garbage/line noise in between and a deliberately corrupt UBX
/// frame.
fn make_stream() -> Vec<u8> {
    fn ubx(class: u8, id: u8, payload: &[u8]) -> Vec<u8> {
        let mut v = vec![0xb5, 0x62, class, id];
        v.extend_from_slice(&(payload.len() as u16).to_le_bytes());
        v.extend_from_slice(payload);
        let (mut a, mut b) = (0u8, 0u8);
        for &x in &v[2..] {
            a = a.wrapping_add(x);
            b = b.wrapping_add(a);
        }
        v.push(a);
        v.push(b);
        v
    }
    fn rtcm(payload: &[u8]) -> Vec<u8> {
        let mut v = vec![0xd3];
        let len = payload.len() as u16;
        v.extend_from_slice(&(len & 0x03ff).to_be_bytes());
        v.extend_from_slice(payload);
        v
    }

    let mut s = Vec::new();
    s.extend_from_slice(&[0x00, 0x11]); // line noise
    s.extend_from_slice(&ubx(0x05, 0x01, &[0x04, 0x05])); // ACK-ACK (10 bytes)
    s.extend_from_slice(&rtcm(&[0xaa; 300]));
    s.extend_from_slice(&ubx(0x01, 0x07, &[0x11; 92])); // NAV-PVT sized payload
    s.extend_from_slice(&[0xff]);
    s.extend_from_slice(&rtcm(&[0x55; 20]));
    // Corrupt checksum on an otherwise well-formed frame.
    let mut bad = ubx(0x05, 0x00, &[0x01, 0x02]);
    let n = bad.len();
    bad[n - 1] ^= 0xff;
    s.extend_from_slice(&bad);
    s.extend_from_slice(&ubx(0x05, 0x01, &[0x06, 0x01])); // ACK-ACK
    s.extend_from_slice(&rtcm(&[0x33; 900]));
    s.extend_from_slice(&ubx(0x10, 0x03, &[0x22; 200]));
    s
}

#[derive(Debug, PartialEq, Eq, Clone)]
enum Item {
    Ubx(u8, u8),
    Rtcm(usize),
    Err(String),
}

fn parse_all(data: &[u8], chunk: usize) -> Vec<Item> {
    let mut parser = Parser::<Vec<u8>, Proto23>::default();
    let mut out = Vec::new();
    for c in data.chunks(chunk.max(1)) {
        let mut it = parser.consume_ubx_rtcm(c);
        while let Some(item) = it.next() {
            match item {
                Ok(AnyPacketRef::Ubx(ublox::UbxPacket::Proto23(p))) => {
                    let (class, id) = p.class_and_msg_id();
                    out.push(Item::Ubx(class, id));
                },
                Ok(AnyPacketRef::Rtcm(r)) => out.push(Item::Rtcm(r.data.len())),
                Ok(AnyPacketRef::Nmea(_)) => {},
                Ok(AnyPacketRef::Ubx(_)) => {},
                Err(e) => out.push(Item::Err(format!("{e:?}"))),
            }
        }
    }
    out
}

#[test]
fn chunked_parsing_matches_single_shot() {
    let stream = make_stream();
    let reference = parse_all(&stream, stream.len());
    assert!(
        reference.iter().any(|i| matches!(i, Item::Err(_))),
        "stream should contain the deliberately corrupt frame"
    );
    for chunk in [1, 2, 3, 4, 5, 7, 13, 64, 512, 4096] {
        assert_eq!(
            parse_all(&stream, chunk),
            reference,
            "chunk size {chunk} diverged from a single read"
        );
    }
}

#[test]
fn checksum_across_chunk_boundary_is_valid() {
    // A packet whose payload/checksum straddles a chunk boundary must not be
    // reported as a checksum error.
    let mut frame = Vec::new();
    frame.extend_from_slice(&[0xb5, 0x62, 0x01, 0x07]);
    frame.extend_from_slice(&92u16.to_le_bytes());
    frame.extend_from_slice(&[0x42; 92]);
    let (mut a, mut b) = (0u8, 0u8);
    for &x in &frame[2..] {
        a = a.wrapping_add(x);
        b = b.wrapping_add(a);
    }
    frame.push(a);
    frame.push(b);

    // Feed the first 6 bytes alone, then the rest, so the checksum input spans
    // both the stored and freshly-arrived buffer.
    let mut parser = Parser::<Vec<u8>, Proto23>::default();
    {
        let mut it = parser.consume_ubx(&frame[..6]);
        assert!(it.next().is_none());
    }
    {
        let mut it = parser.consume_ubx(&frame[6..]);
        let item = it.next();
        assert!(
            matches!(item, Some(Ok(_))),
            "expected a valid packet, got {item:?}"
        );
        assert!(it.next().is_none());
    }
    assert!(parser.is_buffer_empty());
}

#[test]
fn corrupt_frame_reports_invalid_checksum_consistently() {
    // The same garbage must yield the same error regardless of how it is fed.
    let bad = vec![0xb5, 0x62, 0x05, 0x00, 0x02, 0x00, 0x01, 0x02];
    let bad = [bad, vec![0x00, 0x00]].concat(); // wrong checksum
    let one_shot_error = {
        let mut parser = Parser::<Vec<u8>, Proto23>::default();
        let mut it = parser.consume_ubx(&bad);
        match it.next() {
            Some(Err(e)) => format!("{e:?}"),
            other => panic!("expected a checksum error, got {other:?}"),
        }
    };
    for chunk in [1usize, 3, 7] {
        let mut parser = Parser::<Vec<u8>, Proto23>::default();
        let mut last = None;
        for c in bad.chunks(chunk) {
            let mut it = parser.consume_ubx(c);
            while let Some(x) = it.next() {
                last = Some(match x {
                    Err(e) => format!("{e:?}"),
                    Ok(_) => "ok".to_string(),
                });
            }
        }
        match last {
            Some(ref e) if e.starts_with("InvalidChecksum") => {
                assert_eq!(e, &one_shot_error, "chunk {chunk}");
            },
            other => panic!("chunk {chunk}: expected a checksum error, got {other:?}"),
        }
    }
}
