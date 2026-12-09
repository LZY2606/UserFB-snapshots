//! Regression tests for the field-tampered Ogg/Vorbis samples shipped in
//! `samples/`. These mirror the properties enforced by the repository's
//! `examples/scan` regression tool:
//!
//! * `clip.ogg` and `clip_bigbook.ogg` are libvorbis-compatible files
//!   (the latter carries a ~1M-entry but unreferenced codebook) and must
//!   decode to the exact same interleaved i16 PCM as before the hardening;
//! * `clip_dim0.ogg` (zero-dimension codebook / 16 GiB table request) and
//!   `clip_emptybook.ogg` (all-zero-length referenced classification book)
//!   must be rejected while opening the stream with `VorbisError::BadHeader`,
//!   never panicking during header or audio decoding.

extern crate lewton;

use std::fs::File;
use std::io::BufReader;
use lewton::inside_ogg::OggStreamReader;
use lewton::VorbisError;

fn samples_dir() -> std::path::PathBuf {
	std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("samples")
}

fn fnv1a_i16(samples: &[i16]) -> u64 {
	let mut h = 0xcbf29ce484222325u64;
	for s in samples {
		for b in s.to_le_bytes().iter() {
			h ^= *b as u64;
			h = h.wrapping_mul(0x100000001b3);
		}
	}
	h
}

fn decode_all(path: &std::path::Path) -> Result<Vec<i16>, VorbisError> {
	let f = File::open(path).unwrap();
	let mut srr = OggStreamReader::new(BufReader::new(f))?;
	let mut out = Vec::new();
	loop {
		match srr.read_dec_packet_itl() {
			Ok(Some(p)) => out.extend_from_slice(&p),
			Ok(None) => return Ok(out),
			Err(e) => return Err(e),
		}
	}
}

#[test]
fn normal_clip_pcm_is_unchanged() {
	let pcm = decode_all(&samples_dir().join("clip.ogg")).expect("clip.ogg must decode");
	assert_eq!(pcm.len() as u64, 264_704, "interleaved i16 sample count");
	assert_eq!(fnv1a_i16(&pcm), 0xb868f9095b7fb8a7, "PCM hash must stay byte-identical");
}

#[test]
fn big_unreferenced_book_decodes_identically_and_cheaply() {
	let pcm = decode_all(&samples_dir().join("clip_bigbook.ogg"))
		.expect("clip_bigbook.ogg is a valid file and must keep decoding");
	assert_eq!(pcm.len() as u64, 264_704);
	assert_eq!(fnv1a_i16(&pcm), 0xb868f9095b7fb8a7);
}

#[test]
fn dim0_header_is_rejected_at_open_as_bad_header() {
	let f = File::open(samples_dir().join("clip_dim0.ogg")).unwrap();
	let err = match OggStreamReader::new(BufReader::new(f)) {
		Ok(_) => panic!("clip_dim0.ogg must be rejected at open"),
		Err(e) => e,
	};
	assert!(matches!(err, VorbisError::BadHeader(_)),
		"expected VorbisError::BadHeader at open, got {:?}", err);
}

#[test]
fn empty_book_header_is_rejected_at_open_as_bad_header() {
	let f = File::open(samples_dir().join("clip_emptybook.ogg")).unwrap();
	let err = match OggStreamReader::new(BufReader::new(f)) {
		Ok(_) => panic!("clip_emptybook.ogg must be rejected at open"),
		Err(e) => e,
	};
	assert!(matches!(err, VorbisError::BadHeader(_)),
		"expected VorbisError::BadHeader at open, got {:?}", err);
}
