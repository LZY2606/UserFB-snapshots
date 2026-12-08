//! Regression tests for the ingest-service hardening requirements.
//!
//! These mirror the `tools/replay` path: `serialize::read_message` with
//! traversal limit 1<<20 words and nesting limit 64, followed by a
//! schema-agnostic walk of the root struct's pointer fields.
//!
//! The streaming `read_message` API is alloc-only.
#![cfg(feature = "alloc")]

use capnp::message::{ReaderOptions, SegmentArray};
use capnp::private::layout::PointerReader;
use capnp::schema_capnp::node;
use capnp::traits::IntoInternalStructReader;
use capnp::{ErrorKind, Word, serialize};

fn opts() -> ReaderOptions {
    let mut o = ReaderOptions::new();
    o.traversal_limit_in_words(Some(1 << 20)).nesting_limit(64);
    o
}

const LIST_EIGHT: &[u8] = &[
    0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x0d, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
];

const ZERO_STRUCT_LIST: &[u8] = &[
    0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00,
];

const SEGTABLE_COUNT: &[u8] = &[
    0xf0, 0xff, 0xff, 0xff, 0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
];

const TRUNCATED: &[u8] = &[
    0x00, 0x00, 0x00, 0x00, 0x00, 0x35, 0x0c, 0x00, 0x00, 0x1f, 0x3e, 0x5d, 0x7c, 0x9b, 0xba, 0xd9,
    0xf8, 0x17, 0x36, 0x55, 0x74, 0x93, 0xb2, 0xd1, 0xf0, 0x0f, 0x2e, 0x4d, 0x6c, 0x8b, 0xaa, 0xc9,
    0xe8, 0x07, 0x26, 0x45, 0x64, 0x83, 0xa2, 0xc1, 0xe0, 0xff, 0x1e, 0x3d, 0x5c, 0x7b, 0x9a, 0xb9,
];

/// Builds a single-segment raw message containing a chain of `levels` structs.
///
/// Word 0 is the root pointer (struct, 1 data word, 1 pointer) targeting the
/// first struct body at word 1. Each struct occupies a data word (marker) and
/// a pointer word linking to the next struct; the last pointer is null unless
/// `cycle` is set, in which case it points back at the first struct body.
fn chain_segment(levels: usize, cycle: bool) -> Vec<Word> {
    fn w(b: [u8; 8]) -> Word {
        capnp::word(b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7])
    }
    fn struct_ptr_zero_offset(ds: u32, pc: u32) -> Word {
        // lo = 0 (kind Struct, offset field 0 -> target is next word);
        // hi = data words | pointer count << 16.
        w([
            0,
            0,
            0,
            0,
            (ds & 0xff) as u8,
            ((ds >> 8) & 0xff) as u8,
            (pc & 0xff) as u8,
            ((pc >> 8) & 0xff) as u8,
        ])
    }

    let total_words = 1 + 2 * levels;
    let mut words = vec![capnp::word(0, 0, 0, 0, 0, 0, 0, 0); total_words];
    // Root pointer at word 0: struct ds=1 pc=1, zero offset field -> target w1.
    words[0] = struct_ptr_zero_offset(1, 1);

    for k in 1..=levels {
        let base = 1 + 2 * (k - 1);
        words[base] = w((k as u64).to_le_bytes()); // data marker
        let pidx = base + 1;
        if k < levels {
            // Pointer at `pidx` targets `base + 2 == pidx + 1`, i.e. the very
            // next word: offset_in_words = 1 -> offset field 0.
            words[pidx] = struct_ptr_zero_offset(1, 1);
        } else if cycle {
            // Pointer word at index `pidx` must target word 1.
            // target = ptr_addr + 8 * offset_in_words, so
            // offset_in_words = 1 - pidx; encoded field = offset_in_words - 1.
            let oiw = 1i64 - pidx as i64;
            let field = (oiw - 1) as i32; // signed 30-bit field
            let lo = (field << 2) as u32; // kind Struct (low two bits zero)
            let hi = 0x0001_0001u32; // ds=1, pc=1
            let mut b = [0u8; 8];
            b[0..4].copy_from_slice(&lo.to_le_bytes());
            b[4..8].copy_from_slice(&hi.to_le_bytes());
            words[pidx] = w(b);
        } else {
            words[pidx] = capnp::word(0, 0, 0, 0, 0, 0, 0, 0); // null
        }
    }
    words
}

/// Follows the chain exactly like the replay walk's struct->field0 descent and
/// returns the number of structs successfully entered, or the error kind.
fn follow_chain(segment: &[Word]) -> Result<usize, ErrorKind> {
    let bytes = Word::words_to_bytes(segment);
    let segments = &[bytes];
    let message = capnp::message::Reader::new(SegmentArray::new(segments), opts());
    let root: node::Reader<'_> = message.get_root().unwrap();
    let mut s = root.into_internal_struct_reader();
    let mut count = 0usize;
    loop {
        count += 1;
        let p: PointerReader<'_> = s.get_pointer_field(0);
        if p.is_null() {
            return Ok(count);
        }
        s = match p.get_struct(None) {
            Ok(s) => s,
            Err(e) => return Err(e.kind),
        };
    }
}

#[test]
fn nesting_limit_allows_64_levels_and_rejects_65() {
    assert_eq!(follow_chain(&chain_segment(64, false)).unwrap(), 64);
    let err = follow_chain(&chain_segment(65, false)).unwrap_err();
    assert_eq!(err, ErrorKind::MessageIsTooDeeplyNestedOrContainsCycles);
    // A deeper chain trips the same limit instead of overflowing the stack.
    let err = follow_chain(&chain_segment(200, false)).unwrap_err();
    assert_eq!(err, ErrorKind::MessageIsTooDeeplyNestedOrContainsCycles);
}

#[test]
fn nesting_cycle_is_rejected_not_stack_overflow() {
    let err = follow_chain(&chain_segment(16, true)).unwrap_err();
    assert_eq!(err, ErrorKind::MessageIsTooDeeplyNestedOrContainsCycles);
}

#[test]
fn zero_sized_struct_list_elements_count_toward_traversal_limit() {
    let message = serialize::read_message(&mut &ZERO_STRUCT_LIST[..], opts()).unwrap();
    let root: node::Reader<'_> = message.get_root().unwrap();
    let s = root.into_internal_struct_reader();
    let p = s.get_pointer_field(0);
    let list =
        capnp::any_pointer::Reader::new(p).get_as::<capnp::struct_list::Reader<node::Owned>>();
    let err = match list {
        Ok(_) => panic!("expected traversal limit error"),
        Err(e) => e,
    };
    assert_eq!(err.kind, ErrorKind::ReadLimitExceeded);
}

#[test]
fn huge_list_count_overflow_is_rejected_as_out_of_bounds() {
    let message = serialize::read_message(&mut &LIST_EIGHT[..], opts()).unwrap();
    let root: node::Reader<'_> = message.get_root().unwrap();
    let s = root.into_internal_struct_reader();
    let p = s.get_pointer_field(0);
    let list =
        capnp::any_pointer::Reader::new(p).get_as::<capnp::struct_list::Reader<node::Owned>>();
    let err = match list {
        Ok(_) => panic!("expected out-of-bounds error"),
        Err(e) => e,
    };
    assert_eq!(err.kind, ErrorKind::MessageContainsOutOfBoundsPointer);
}

#[test]
fn segment_count_limit_is_enforced_by_alloc_and_no_alloc_apis() {
    let kind = serialize::read_message(&mut &SEGTABLE_COUNT[..], opts())
        .err()
        .unwrap()
        .kind;
    assert!(matches!(kind, ErrorKind::InvalidNumberOfSegments(_)));

    let mut slice = SEGTABLE_COUNT;
    let kind = serialize::read_message_from_flat_slice_no_alloc(&mut slice, opts())
        .err()
        .unwrap()
        .kind;
    assert!(matches!(kind, ErrorKind::InvalidNumberOfSegments(_)));
}

#[test]
fn truncated_stream_keeps_failed_to_fill_category() {
    let kind = serialize::read_message(&mut &TRUNCATED[..], opts())
        .err()
        .unwrap()
        .kind;
    assert_eq!(kind, ErrorKind::FailedToFillTheWholeBuffer);

    // The zero-copy slice API independently rejects the same bytes.
    let mut slice = TRUNCATED;
    let kind = serialize::read_message_from_flat_slice(&mut slice, opts())
        .err()
        .unwrap()
        .kind;
    assert!(matches!(
        kind,
        ErrorKind::MessageEndsPrematurely(800_000, 5)
    ));
}

#[test]
fn good_samples_keep_their_traversal_digests() {
    for (file, digest, visits) in [
        ("good_far.bin", 0x7283d1a76059229du64, 2u64),
        ("good_nested.bin", 0xa1b21124040f7e58u64, 20u64),
    ] {
        let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../tools/replay/samples")
            .join(file);
        if !path.exists() {
            eprintln!(
                "skipping {file}: sample file not found at {}",
                path.display()
            );
            continue;
        }
        let bytes = std::fs::read(path).unwrap();
        let message = serialize::read_message(&mut &bytes[..], opts()).unwrap();
        let root: node::Reader<'_> = message.get_root().unwrap();
        let mut walk = ReplayWalk {
            visits: 0,
            digest: 0xcbf29ce484222325,
        };
        walk.walk_struct(root.into_internal_struct_reader())
            .unwrap();
        assert_eq!(walk.visits, visits, "{file} visits");
        assert_eq!(walk.digest, digest, "{file} digest");
    }
}

/// Minimal replica of `tools/replay`'s schema-agnostic walk, used to pin the
/// traversal result for the two good samples.
struct ReplayWalk {
    visits: u64,
    digest: u64,
}

impl ReplayWalk {
    fn mix(&mut self, x: u64) {
        self.digest ^= x.wrapping_add(0x9e3779b97f4a7c15);
        self.digest = self.digest.wrapping_mul(0x100000001b3).rotate_left(23);
    }

    fn walk_struct(&mut self, s: capnp::private::layout::StructReader<'_>) -> capnp::Result<()> {
        self.visits += 1;
        self.mix(s.get_data_field::<u64>(0));
        self.mix(s.get_data_field::<u64>(1));
        self.mix(s.get_data_field::<u8>(0) as u64);
        for i in 0..4usize {
            self.walk_ptr(s.get_pointer_field(i))?;
        }
        Ok(())
    }

    fn walk_ptr(&mut self, p: PointerReader<'_>) -> capnp::Result<()> {
        if p.is_null() {
            self.mix(7);
            return Ok(());
        }
        match p.reborrow().get_struct(None) {
            Ok(s) => {
                self.mix(1);
                self.walk_struct(s)
            }
            Err(e)
                if matches!(
                    e.kind,
                    ErrorKind::MessageContainsNonStructPointerWhereStructPointerWasExpected
                ) =>
            {
                let l: capnp::struct_list::Reader<node::Owned> =
                    capnp::any_pointer::Reader::new(p).get_as()?;
                self.mix(1_000_000 + l.len() as u64);
                for i in 0..l.len() {
                    self.walk_struct(l.get(i).into_internal_struct_reader())?;
                }
                Ok(())
            }
            Err(e) => Err(e),
        }
    }
}
