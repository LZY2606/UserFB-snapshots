use crate::decode::lzbuffer::{LzAccumBuffer, LzBuffer};
use crate::decode::lzma::{DecoderState, LzmaProperties};
use crate::error;
use byteorder::{BigEndian, ReadBytesExt};
use std::io;

/// Dictionary window enforced for raw LZMA2 streams.
///
/// The acceptance oracle for this crate is liblzma (Python's `lzma` module)
/// with the LZMA2 dictionary set to 64 MiB, so malformed streams that
/// reference distances beyond that window are rejected the same way.
pub(crate) const DEFAULT_LZMA2_DICT_SIZE: usize = 64 << 20;

#[derive(Debug)]
/// Raw decoder for LZMA2.
pub struct Lzma2Decoder {
    lzma_state: DecoderState,
    /// Maximum 1-based match distance accepted while decoding.
    dict_size: usize,
    /// The next LZMA chunk must carry a fresh lc/lp/pb properties byte.
    /// This is true initially and after a dictionary-reset control chunk
    /// (control byte `1` or `>= 0xE0`), matching liblzma's LZMA2 parser.
    need_properties: bool,
    /// The first chunk of the stream must reset the dictionary
    /// (control byte `1` or `>= 0xE0`), matching liblzma.
    need_dict_reset: bool,
    /// Reused scratch buffer for one chunk header payload.
    scratch: Vec<u8>,
}

impl Default for Lzma2Decoder {
    fn default() -> Self {
        Self::new()
    }
}

impl Lzma2Decoder {
    /// Creates a new object ready for decompressing data that it's given.
    pub fn new() -> Lzma2Decoder {
        Lzma2Decoder {
            lzma_state: DecoderState::new(
                LzmaProperties {
                    lc: 0,
                    lp: 0,
                    pb: 0,
                },
                None,
            ),
            dict_size: DEFAULT_LZMA2_DICT_SIZE,
            need_properties: true,
            need_dict_reset: true,
            scratch: Vec::new(),
        }
    }

    /// Override the dictionary window. Used by the XZ decoder, whose LZMA2
    /// filter properties byte encodes the dictionary size.
    pub(crate) fn set_dict_size(&mut self, dict_size: usize) {
        self.dict_size = dict_size.max(1);
    }

    /// Performs the equivalent of replacing this decompression state with a
    /// freshly allocated copy.
    ///
    /// This function may not allocate memory and will attempt to reuse any
    /// previously allocated resources.
    #[cfg(feature = "raw_decoder")]
    pub fn reset(&mut self) {
        self.lzma_state.reset_state(LzmaProperties {
            lc: 0,
            lp: 0,
            pb: 0,
        });
        self.dict_size = DEFAULT_LZMA2_DICT_SIZE;
        self.need_properties = true;
        self.need_dict_reset = true;
        self.scratch.clear();
    }

    /// Decompresses the input data into the output, consuming only as much
    /// input as needed and writing as much output as possible.
    pub fn decompress<W: io::Write, R: io::BufRead>(
        &mut self,
        input: &mut R,
        output: &mut W,
    ) -> error::Result<()> {
        let mut accum = LzAccumBuffer::from_stream(output, self.dict_size);

        loop {
            let status = input.read_u8().map_err(|e| {
                error::Error::LzmaError(format!("LZMA2 expected new status: {}", e))
            })?;

            lzma_info!("LZMA2 status: {}", status);

            if status == 0 {
                lzma_info!("LZMA2 end of input");
                break;
            } else if status == 1 || status == 2 {
                self.parse_uncompressed(&mut accum, input, status)?;
            } else if status < 0x80 {
                return Err(error::Error::LzmaError(format!(
                    "LZMA2 invalid status {}, must be 0, 1, 2 or >= 128",
                    status
                )));
            } else {
                self.parse_lzma(&mut accum, input, status)?;
            }
        }

        accum.finish()?;
        Ok(())
    }

    fn parse_lzma<R, W>(
        &mut self,
        accum: &mut LzAccumBuffer<W>,
        input: &mut R,
        status: u8,
    ) -> error::Result<()>
    where
        R: io::BufRead,
        W: io::Write,
    {
        // Bits 6-5 select the reset behaviour:
        //   0: no reset (state and dictionary persist)
        //   1: reset LZMA probability state, keep properties and dictionary
        //   2: reset state and properties (one properties byte follows)
        //   3: reset dictionary, state and properties
        let reset_mode = (status >> 5) & 0x3;
        let reset_dict = reset_mode == 3;
        let reset_state = reset_mode != 0;
        let reset_props = reset_mode == 2 || reset_mode == 3;

        let unpacked_size = input
            .read_u16::<BigEndian>()
            .map_err(|e| error::Error::LzmaError(format!("LZMA2 expected unpacked size: {}", e)))?;
        let unpacked_size = ((((status & 0x1F) as u64) << 16) | (unpacked_size as u64)) + 1;

        let packed_size = input
            .read_u16::<BigEndian>()
            .map_err(|e| error::Error::LzmaError(format!("LZMA2 expected packed size: {}", e)))?;
        let packed_size = (packed_size as usize) + 1;

        lzma_info!(
            "LZMA2 compressed block {{ unpacked_size: {}, packed_size: {}, reset_mode: {} }}",
            unpacked_size,
            packed_size,
            reset_mode
        );

        if reset_dict {
            // A dictionary reset forces the next LZMA chunk to provide
            // properties again.
            self.need_properties = true;
            self.need_dict_reset = false;
            accum.reset()?;
        } else if self.need_dict_reset {
            return Err(error::Error::LzmaError(
                "LZMA2 stream must begin with a dictionary-reset chunk \
                 (control byte 1 or 0xE0..=0xFF)"
                    .to_string(),
            ));
        }

        let new_props = if reset_props {
            let props = input.read_u8().map_err(|e| {
                error::Error::LzmaError(format!("LZMA2 expected new properties: {}", e))
            })?;

            let mut pb = props as u32;
            if pb >= 225 {
                return Err(error::Error::LzmaError(format!(
                    "LZMA2 invalid properties: {} must be < 225",
                    pb
                )));
            }

            let lc = pb % 9;
            pb /= 9;
            let lp = pb % 5;
            pb /= 5;

            if lc + lp > 4 {
                return Err(error::Error::LzmaError(format!(
                    "LZMA2 invalid properties: lc + lp ({} + {}) must be <= 4",
                    lc, lp
                )));
            }

            lzma_info!("Properties {{ lc: {}, lp: {}, pb: {} }}", lc, lp, pb);
            self.need_properties = false;
            Some(LzmaProperties { lc, lp, pb })
        } else {
            if self.need_properties {
                return Err(error::Error::LzmaError(
                    "LZMA2 LZMA chunk uses old properties after a dictionary reset, \
                     but no properties byte is present"
                        .to_string(),
                ));
            }
            None
        };

        if reset_state {
            let props = new_props.unwrap_or(self.lzma_state.lzma_props);
            self.lzma_state.reset_state(props);
        }

        // Read the complete chunk payload (the range-coder header and all
        // normalization bytes) into a contiguous buffer so the symbol decoder
        // can run on a slice and the exact consumption can be checked.
        self.scratch.clear();
        self.scratch.resize(packed_size, 0);
        input
            .read_exact(self.scratch.as_mut_slice())
            .map_err(|e| {
                error::Error::LzmaError(format!(
                    "LZMA2 expected {} packed bytes: {}",
                    packed_size, e
                ))
            })?;

        let target_len = accum.len() as u64 + unpacked_size;
        let consumed = self.lzma_state.process_lzma2_chunk(
            accum,
            self.scratch.as_slice(),
            target_len,
            self.dict_size,
        )?;

        if consumed != packed_size {
            return Err(error::Error::LzmaError(format!(
                "LZMA2 compressed chunk size mismatch: decoder consumed {} of {} declared bytes",
                consumed, packed_size
            )));
        }

        Ok(())
    }

    fn parse_uncompressed<R, W>(
        &mut self,
        accum: &mut LzAccumBuffer<W>,
        input: &mut R,
        status: u8,
    ) -> error::Result<()>
    where
        R: io::BufRead,
        W: io::Write,
    {
        let reset_dict = status == 1;
        let unpacked_size = input
            .read_u16::<BigEndian>()
            .map_err(|e| error::Error::LzmaError(format!("LZMA2 expected unpacked size: {}", e)))?;
        let unpacked_size = (unpacked_size as usize) + 1;

        lzma_info!(
            "LZMA2 uncompressed block {{ unpacked_size: {}, reset_dict: {} }}",
            unpacked_size,
            reset_dict
        );

        if reset_dict {
            self.need_properties = true;
            self.need_dict_reset = false;
            accum.reset()?;
        } else if self.need_dict_reset {
            return Err(error::Error::LzmaError(
                "LZMA2 stream must begin with a dictionary-reset chunk \
                 (control byte 1 or 0xE0..=0xFF)"
                    .to_string(),
            ));
        }

        self.scratch.clear();
        self.scratch.resize(unpacked_size, 0);
        input
            .read_exact(self.scratch.as_mut_slice())
            .map_err(|e| {
                error::Error::LzmaError(format!(
                    "LZMA2 expected {} uncompressed bytes: {}",
                    unpacked_size, e
                ))
            })?;
        accum.append_bytes(self.scratch.as_slice());

        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn decode_raw(data: &[u8]) -> error::Result<Vec<u8>> {
        let mut out = Vec::new();
        let mut input = std::io::Cursor::new(data);
        Lzma2Decoder::new().decompress(&mut input, &mut out)?;
        Ok(out)
    }

    #[test]
    fn empty_stream_is_ok() {
        assert_eq!(decode_raw(&[0x00]).unwrap(), b"");
    }

    #[test]
    fn uncompressed_reset_chunk_round_trips() {
        // control=1 (uncompressed, dictionary reset), size field = 3-1,
        // three payload bytes, then the end marker.
        let stream = [0x01, 0x00, 0x02, b'h', b'i', b'!', 0x00];
        assert_eq!(decode_raw(&stream).unwrap(), b"hi!");
    }

    #[test]
    fn trailing_bytes_after_end_marker_are_ignored() {
        let mut stream = vec![0x01, 0x00, 0x02, b'h', b'i', b'!', 0x00];
        stream.extend_from_slice(b"trailing garbage");
        assert_eq!(decode_raw(&stream).unwrap(), b"hi!");
    }

    #[test]
    fn invalid_control_bytes_are_rejected() {
        assert!(decode_raw(&[0x03]).is_err());
        assert!(decode_raw(&[0x7F, 0x00, 0x00, 0x00, 0x00]).is_err());
    }

    #[test]
    fn first_chunk_must_reset_dictionary() {
        // control=2 is an uncompressed chunk without dictionary reset;
        // an LZMA2 stream must start with control 1 or >= 0xE0.
        let stream = [0x02, 0x00, 0x02, b'h', b'i', 0x00];
        assert!(decode_raw(&stream).is_err());

        // control=0x80 is an LZMA chunk without dict reset/properties.
        let stream = [0x80, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00];
        assert!(decode_raw(&stream).is_err());
    }

    #[test]
    fn range_coder_initial_zero_byte_is_validated() {
        // control=0xE0 (LZMA, reset dict/state/props), unpacked size = 1,
        // packed size = 5, properties = 0x5D (lc=3, lp=0, pb=2), and the
        // first payload byte is non-zero: liblzma rejects this too.
        let stream = [
            0xE0, 0x00, 0x00, // control + unpacked size low bits
            0x00, 0x04, // packed size field (5 bytes)
            0x5D, // lc/lp/pb properties
            0x01, 0x00, 0x00, 0x00, 0x00, // payload with bad init byte
        ];
        assert!(decode_raw(&stream).is_err());
    }

    #[test]
    fn invalid_properties_are_rejected() {
        // props byte 225 is out of range; 0xFF decodes to lc=8, lp=4, pb=4
        // with lc+lp=12 > 4.
        for props in [225u8, 0xFF, 0xFE, 0xFD] {
            let stream = [
                0xE0, 0x00, 0x00, 0x00, 0x05, props, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            ];
            assert!(decode_raw(&stream).is_err(), "props={}", props);
        }
    }
}
