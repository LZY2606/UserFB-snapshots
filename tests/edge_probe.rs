use gdb_protocol::{io::GdbServer, packet::{CheckedPacket, Kind}, parser::Parser};
use std::io::{self, BufRead, Read};

/// A reader that hands out at most `piece` bytes per `fill_buf`,
/// like a serial line or a busy socket would.
struct Trickle<'a> {
    data: &'a [u8],
    piece: usize,
}
impl Read for Trickle<'_> {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        let n = self.fill_buf()?.len().min(buf.len());
        buf[..n].copy_from_slice(&self.data[..n]);
        self.consume(n);
        Ok(n)
    }
}
impl BufRead for Trickle<'_> {
    fn fill_buf(&mut self) -> io::Result<&[u8]> {
        Ok(&self.data[..self.piece.min(self.data.len())])
    }
    fn consume(&mut self, n: usize) {
        self.data = &self.data[n..];
    }
}

fn collect<R: BufRead>(reader: R) -> (Vec<(Kind, Vec<u8>)>, Vec<u8>) {
    let mut server = GdbServer::new(reader, Vec::new());
    let mut got = Vec::new();
    while let Some(p) = server.next_packet().unwrap() {
        got.push((p.kind, p.data.clone()));
    }
    (got, server.writer)
}

#[test]
fn bad_packet_does_not_swallow_next() {
    // corrupt checksum, then a valid packet right behind it: the bad
    // one is nacked and the good one is still delivered
    let mut input: &[u8] = b"$bad#00$good#a9";
    let mut server = GdbServer::tester(&mut input);
    let packet = server.next_packet().unwrap().unwrap();
    assert_eq!(packet.data, b"good".to_vec());
    assert_eq!(server.response(), b"-+");
    assert!(server.next_packet().unwrap().is_none()); // EOF after

    // a run of bad packets doesn't stick to the good one either
    let mut input: &[u8] = b"$bad#00$worse#11$good#a9";
    let mut server = GdbServer::tester(&mut input);
    let packet = server.next_packet().unwrap().unwrap();
    assert_eq!(packet.data, b"good".to_vec());
    assert_eq!(server.response(), b"--+");
}

#[test]
fn bad_notification_does_not_end_session() {
    // corrupt notification is dropped without an ack and without
    // ending the session; the packet behind it is still delivered
    let mut input: &[u8] = b"%Stop#00$packet#78";
    let mut server = GdbServer::tester(&mut input);
    let packet = server.next_packet().unwrap().unwrap();
    assert_eq!((packet.kind, packet.data.clone()), (Kind::Packet, b"packet".to_vec()));
    assert_eq!(server.response(), b"+"); // notifications are not acked
}

#[test]
fn valid_notification_delivered_not_acked() {
    // %Stop#.. with correct wire checksum: sum("Stop") = 0x53+0x74+0x6f+0x70 = 422 % 256 = 166 = 0xa6
    let mut input: &[u8] = b"%Stop#a6";
    let mut server = GdbServer::tester(&mut input);
    let p = server.next_packet().unwrap().unwrap();
    assert_eq!(p.kind, Kind::Notification);
    assert_eq!(p.data, b"Stop".to_vec());
    assert_eq!(server.response(), b"");
}

#[test]
fn fragmentation_is_transparent() {
    // however the stream is chopped up, the same packets come out
    // and the same acks go back
    let stream: &[u8] = b"garbage$he* llo#5e%Stop#a6$qXfer:features:read#75$bad#00$}";
    let (want_packets, want_acks) = collect(stream);
    for piece in [1usize, 2, 3, 7, 64] {
        let (packets, acks) = collect(Trickle { data: stream, piece });
        assert_eq!(packets, want_packets, "{}-byte pieces", piece);
        assert_eq!(acks, want_acks, "{}-byte pieces", piece);
    }
}

#[test]
fn no_panic_on_odd_packets() {
    // '*' as the first data byte, fragmented checksum, escape at chunk edge
    let cases: &[&[u8]] = &[
        b"$*#2a",
        b"$**#4d",
        b"$abc*#de",
        b"$}#1f",
        b"$#00",
        b"$*x*y#00",
    ];
    for case in cases {
        for piece in 1..=case.len().max(1) {
            let mut parser = Parser::default();
            for chunk in case.chunks(piece) {
                let mut off = 0;
                while off < chunk.len() {
                    let (n, _) = parser.feed(&chunk[off..]).unwrap();
                    off += n;
                }
            }
        }
    }
}

#[test]
fn send_escapes_and_checksums_special_bytes() {
    let packet = CheckedPacket::from_data(Kind::Packet, b"a#b$c}d*e".to_vec());
    let mut encoded = Vec::new();
    packet.encode(&mut encoded).unwrap();
    // wire checksum must be the sum of the encoded bytes between $ and #
    let hash = encoded[1..encoded.len() - 3].iter().fold(0u8, |a, b| a.wrapping_add(*b));
    let claimed = u8::from_str_radix(std::str::from_utf8(&encoded[encoded.len() - 2..]).unwrap(), 16).unwrap();
    assert_eq!(hash, claimed);
    assert!(encoded.windows(2).all(|w| w != b"a#")); // '#' escaped
    assert_eq!(&encoded, b"$a}\x03b}\x04c}]d}\x0ae#".as_slice().iter().chain(format!("{:02X}", hash).as_bytes()).cloned().collect::<Vec<_>>().as_slice());
}
