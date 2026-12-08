use crate::blocks::PcapBlock;
use crate::error::PcapError;
use crate::linktype::Linktype;
use crate::pcap::parse_pcap_header;
use crate::pcapng::parse_sectionheaderblock;
use crate::traits::PcapReaderIterator;
use crate::{LegacyPcapReader, PcapNGReader};
use circular::Buffer;
use nom::Needed;
use std::io::Read;

/// Generic interface for PCAP or PCAPNG file access
pub trait Capture {
    fn get_datalink(&self) -> Linktype;

    fn get_snaplen(&self) -> u32;

    fn iter<'a>(&'a self) -> Box<dyn Iterator<Item = PcapBlock<'a>> + 'a>;
}

/// Get a generic `PcapReaderIterator`, given a `Read` input. The input is probed for pcap-ng first,
/// then pcap.
///
/// ```rust
/// # use pcap_parser::*;
/// # use std::fs::File;
/// #
/// # let path = "assets/ntp.pcap";
/// let file = File::open(path).expect("File open failed");
/// let mut reader = create_reader(65536, file).expect("LegacyPcapReader");
/// let _ = reader.next();
/// ```
pub fn create_reader<'b, R>(
    capacity: usize,
    mut reader: R,
) -> Result<Box<dyn PcapReaderIterator + Send + 'b>, PcapError<&'static [u8]>>
where
    R: Read + Send + 'b,
{
    let mut buffer = Buffer::with_capacity(capacity);
    // Probe the format, accumulating reads: a source such as a Unix socket or a
    // fine-grained chunk reader may return only a few bytes on the first read,
    // which is not enough to parse either header. Keep reading until the first
    // header is recognized, the source ends, or the buffer cannot grow further.
    loop {
        let data = buffer.data();
        match parse_sectionheaderblock(data) {
            Ok(_) => {
                return PcapNGReader::from_buffer(buffer, reader)
                    .map(|r| Box::new(r) as Box<dyn PcapReaderIterator + Send>);
            }
            Err(nom::Err::Error(_)) | Err(nom::Err::Failure(_)) => {
                // The pcap-ng header is definitively invalid (for example a bad
                // Byte-Order Magic): try the legacy pcap header next. A legacy
                // pcap prefix makes the SHB probe fail once its 12th byte is
                // present (the `thiszone` field is not a valid BOM).
                match parse_pcap_header(data) {
                    Ok(_) => {
                        return LegacyPcapReader::from_buffer(buffer, reader)
                            .map(|r| Box::new(r) as Box<dyn PcapReaderIterator + Send>);
                    }
                    Err(nom::Err::Incomplete(_)) => {
                        // The legacy header needs more bytes; read and retry.
                    }
                    Err(_) => return Err(PcapError::HeaderNotRecognized),
                }
            }
            Err(nom::Err::Incomplete(_)) => {
                // The SHB is not decidable yet. A legacy pcap header is only
                // 24 bytes and may already be complete; its first bytes are not
                // a valid SHB magic/BOM, so the SHB probe stays incomplete
                // until it has enough bytes to reject the BOM.
                if parse_pcap_header(data).is_ok() {
                    return LegacyPcapReader::from_buffer(buffer, reader)
                        .map(|r| Box::new(r) as Box<dyn PcapReaderIterator + Send>);
                }
            }
        }
        buffer.shift();
        let space = buffer.space();
        if space.is_empty() {
            // Neither header fits in the requested capacity.
            return Err(PcapError::BufferTooSmall);
        }
        let sz = reader.read(space).or(Err(PcapError::ReadError))?;
        if sz == 0 {
            if buffer.available_data() == 0 {
                return Err(PcapError::Eof);
            }
            // EOF with a partial header: preserve the historical incomplete
            // result (including the nom-needed hint) instead of misreporting.
            return match parse_pcap_header(buffer.data()) {
                Err(nom::Err::Incomplete(Needed::Size(n))) => {
                    Err(PcapError::Incomplete(n.into()))
                }
                Err(nom::Err::Incomplete(Needed::Unknown)) => Err(PcapError::Incomplete(0)),
                _ => Err(PcapError::HeaderNotRecognized),
            };
        }
        buffer.fill(sz);
    }
}
