use super::{
    packet::{Kind, UncheckedPacket},
    Error,
};

use std::{cmp, iter};

enum State {
    Type,         // % or $
    Data,         // packet-data#
    Escape,       // "}x" = 'x' | 0x20
    Repeat,       // "x*y" = "x" * ('y' - 29)
    Checksum(u8), // checksum
}

pub const CHECKSUM_LEN: u8 = 2;

/// The smallest capacity the data buffer is ever grown to. Starting
/// here instead of at zero keeps the number of re-allocations low
/// when a packet trickles in over a slow link, and growing
/// geometrically from this point keeps the total number of allocated
/// bytes close to the size of the largest packet seen so far.
const MIN_DATA_CAPACITY: usize = 1024;

pub struct Parser {
    state: State,
    kind: Kind,
    data: Vec<u8>,
    checksum: [u8; CHECKSUM_LEN as usize],
    wire_checksum: u8,
}
impl Default for Parser {
    fn default() -> Self {
        Self {
            state: State::Type,

            // placeholders:
            kind: Kind::Notification,
            data: Vec::new(),
            checksum: [0; CHECKSUM_LEN as usize],
            wire_checksum: 0,
        }
    }
}
impl Parser {
    /// Parse as much of `input` as possible into a packet. Returns
    /// the number of bytes read (the rest will need to be re-fed),
    /// and maybe a packet which will need handling.
    ///
    /// ```rust
    /// # use gdb_protocol::{Error, packet::{Kind, UncheckedPacket}, parser::Parser};
    /// # let mut parser = Parser::default();
    /// assert_eq!(
    ///     parser.feed(b"$hello#14").unwrap(),
    ///     (9, Some(UncheckedPacket {
    ///         kind: Kind::Packet,
    ///         data: b"hello".to_vec(),
    ///         checksum: *b"14",
    ///     }))
    /// );
    /// ```
    ///
    /// Apart from splitting the input up and expanding the data,
    /// nothing else is done. No checksums are compared, no data is
    /// handled. This is just the most basic building block used to
    /// supply data that can be further validated and interpreted.
    ///
    /// ```rust
    /// # use gdb_protocol::{Error, packet::{Kind, UncheckedPacket}, parser::Parser};
    /// # let mut parser = Parser::default();
    /// assert_eq!(
    ///     parser.feed(b"$in:valid}]}}Hello* }]*!CHECKS#UM").unwrap(),
    ///     (33, Some(UncheckedPacket {
    ///         kind: Kind::Packet,
    ///         data: b"in:valid}]Helloooo}}}}}CHECKS".to_vec(),
    ///         checksum: *b"UM",
    ///     }))
    /// );
    /// ```
    ///
    /// Note that although the GDB protocol mostly only uses 7 bits,
    /// this will *not* work without the 8th bit clear. This is to
    /// make the overhead of updating each element in the list
    /// optional. Although that's simple: *Every* element's 8th bit
    /// can be cleared so just do that before passing it to the
    /// parser.
    ///
    /// ```rust
    /// # use gdb_protocol::{Error, packet::{Kind, UncheckedPacket}, parser::Parser};
    /// # let mut parser = Parser::default();
    /// assert_eq!(
    ///     parser.feed(&[b'%', 1, 2, 99, 255, 128, 0, 200, b'#', 0, 0]).unwrap(),
    ///     (11, Some(UncheckedPacket {
    ///         kind: Kind::Notification,
    ///         data: vec![1, 2, 99, 255, 128, 0, 200],
    ///         checksum: [0, 0],
    ///     }))
    /// );
    /// ```
    ///
    /// This is a state machine: You may input half a packet now and
    /// half in a later invocation.
    ///
    /// ```rust
    /// # use gdb_protocol::{Error, parser::Parser};
    /// #
    /// # let full_input = b"$hello#14";
    /// # #[allow(non_snake_case)]
    /// # fn getRandomNumber() -> usize {
    /// #     return 4; // chosen by a fair dice roll.
    /// #               // guaranteed to be random.
    /// # }
    /// # let random_index = getRandomNumber();
    /// let mut parser1 = Parser::default();
    /// let (full_len, full_packet) = parser1.feed(full_input)?;
    ///
    /// let mut parser2 = Parser::default();
    /// let (start_input, end_input) = full_input.split_at(random_index);
    /// let (start_len, start_packet) = parser2.feed(start_input)?;
    /// let (end_len, end_packet) = parser2.feed(end_input)?;
    ///
    /// assert_eq!(start_len + end_len, full_len, "The total consumed lengths must be equal");
    /// assert_eq!(start_packet.or(end_packet), full_packet, "The end packets must be equal");
    /// # Ok::<(), Error>(())
    /// ```
    ///
    /// While parsing, the checksum of the packet *as it appears on
    /// the wire* (before unescaping and run-length expansion) is
    /// tracked. Once a packet is returned, use [`wire_checksum`] to
    /// compare it against the checksum the packet claims to have.
    ///
    /// [`wire_checksum`]: #method.wire_checksum
    pub fn feed(&mut self, input: &[u8]) -> Result<(usize, Option<UncheckedPacket>), Error> {
        let mut read = 0;
        loop {
            let (partial, packet) = self.feed_one(&input[read..])?;
            read += partial;
            debug_assert!(read <= input.len());

            if read == input.len() || packet.is_some() {
                return Ok((read, packet));
            }
        }
    }

    /// The checksum of the most recently completed packet, summed
    /// over the packet data exactly as it appeared on the wire (still
    /// escaped and run-length encoded). This is the checksum GDB
    /// actually verifies; compare it with
    /// `UncheckedPacket::expected_checksum` to decide whether a
    /// received packet is valid.
    ///
    /// ```rust
    /// # use gdb_protocol::parser::Parser;
    /// let mut parser = Parser::default();
    /// // 'e' followed by "*!" repeats the 'e' 33 - 29 = 4 more times.
    /// let (_, packet) = parser.feed(b"$he*!lo#F3").unwrap();
    /// let packet = packet.unwrap();
    /// assert_eq!(packet.data, b"heeeeelo".to_vec());
    /// assert_eq!(packet.expected_checksum().unwrap(), parser.wire_checksum());
    /// ```
    pub fn wire_checksum(&self) -> u8 {
        self.wire_checksum
    }

    /// Make sure the data buffer can hold `additional` more bytes
    /// without re-allocating. Growth is geometric so the buffer is
    /// re-allocated at most O(log n) times per packet, and the buffer
    /// is reused between packets so steady-state packets don't
    /// allocate here at all.
    fn reserve_data(&mut self, additional: usize) {
        let needed = self.data.len() + additional;
        if needed > self.data.capacity() {
            let mut capacity = cmp::max(self.data.capacity(), MIN_DATA_CAPACITY);
            while capacity < needed {
                // Grow by a factor of 4: data tends to arrive in
                // small pieces (between escape sequences) on slow
                // links, and doubling would re-allocate once per
                // piece size class, allocating ~2x the final buffer
                // size in the process.
                capacity *= 4;
            }
            self.data.reserve_exact(capacity - self.data.len());
        }
    }
    /// Add bytes to the running checksum of the packet on the wire.
    fn add_to_checksum(&mut self, bytes: &[u8]) {
        for &b in bytes {
            self.wire_checksum = self.wire_checksum.wrapping_add(b);
        }
    }
    fn feed_one(&mut self, input: &[u8]) -> Result<(usize, Option<UncheckedPacket>), Error> {
        let first = match input.first() {
            Some(b) => *b,
            None => return Ok((0, None)),
        };

        match self.state {
            State::Type => {
                let start = memchr::memchr2(b'%', b'$', input);

                match start.map(|pos| input[pos]) {
                    Some(b'%') => self.kind = Kind::Notification,
                    Some(b'$') => self.kind = Kind::Packet,
                    Some(_) => unreachable!("did memchr just lie to me?!"),
                    None => (),
                }

                if start.is_some() {
                    self.state = State::Data;
                    self.wire_checksum = 0;
                }

                Ok((start.map(|n| n + 1).unwrap_or_else(|| input.len()), None))
            }
            State::Data => {
                let end = memchr::memchr3(b'#', b'}', b'*', input);

                let plain = &input[..end.unwrap_or_else(|| input.len())];
                self.add_to_checksum(plain);
                self.reserve_data(plain.len());
                self.data.extend_from_slice(plain);

                match end.map(|pos| input[pos]) {
                    Some(b'#') => self.state = State::Checksum(0),
                    Some(marker @ b'}') => {
                        self.add_to_checksum(&[marker]);
                        self.state = State::Escape;
                    }
                    // A '*' only starts a run-length sequence if
                    // there's actually a character to repeat;
                    // otherwise it's literal data.
                    Some(marker @ b'*') if !self.data.is_empty() => {
                        self.add_to_checksum(&[marker]);
                        self.state = State::Repeat;
                    }
                    Some(marker @ b'*') => {
                        self.add_to_checksum(&[marker]);
                        self.reserve_data(1);
                        self.data.push(marker);
                    }
                    Some(_) => unreachable!("did memchr just lie to me?!"),
                    None => (),
                }

                Ok((end.map(|n| n + 1).unwrap_or_else(|| input.len()), None))
            }
            State::Escape => {
                self.add_to_checksum(&[first]);
                self.reserve_data(1);
                self.data.push(first ^ 0x20);
                self.state = State::Data;
                Ok((1, None))
            }
            State::Repeat => {
                self.add_to_checksum(&[first]);
                let c = *self
                    .data
                    .last()
                    .expect("State::Repeat must only be used once data has been inserted");
                let count = first.saturating_sub(29);
                self.reserve_data(count as usize);
                self.data.extend(iter::repeat(c).take(count.into()));
                self.state = State::Data;
                Ok((1, None))
            }
            State::Checksum(mut i) => {
                let read = cmp::min((CHECKSUM_LEN - i) as usize, input.len());

                self.checksum[i as usize..i as usize + read].copy_from_slice(&input[..read]);
                i += read as u8; // read <= CHECKSUM_LEN

                if i < CHECKSUM_LEN {
                    self.state = State::Checksum(i);
                    Ok((read, None))
                } else {
                    self.state = State::Type;

                    // Hand out a right-sized copy of the data, but
                    // keep this parser's buffer (and its capacity)
                    // so the next packet doesn't have to grow a new
                    // one from scratch.
                    let data = self.data.clone();
                    self.data.clear();

                    Ok((
                        read,
                        Some(UncheckedPacket {
                            kind: self.kind,
                            data,
                            checksum: self.checksum,
                        }),
                    ))
                }
            }
        }
    }
}
