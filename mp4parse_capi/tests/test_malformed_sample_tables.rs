// Regression tests for malformed sample tables and hardware-encoder timing.
//
// These cover three classes of problem seen with files whose sample tables
// contradict one another (chunk offsets, samples-per-chunk, sample sizes,
// timing and key-frame tables):
//
//  * the parser must not abort or hang while opening a file or building a
//    track's index table, and must not report `Oom`;
//  * a tiny malformed file must not cause a disproportionate allocation;
//  * valid files whose `ctts`/`stts` contain zero-count entries must still
//    produce timestamps that match the reference (ffprobe) output.

#![allow(clippy::needless_range_loop)]

use mp4parse::unstable::Indice;
use mp4parse_capi::*;
use std::io::Read;

extern "C" fn buf_read(buf: *mut u8, size: usize, userdata: *mut std::os::raw::c_void) -> isize {
    let input: &mut std::fs::File = unsafe { &mut *(userdata as *mut _) };
    let buf = unsafe { std::slice::from_raw_parts_mut(buf, size) };
    match input.read(buf) {
        Ok(n) => n as isize,
        Err(_) => -1,
    }
}

/// Open `path` and build every track's index table, returning the statuses.
/// This mirrors what a player does from `mp4parse_new` through
/// `mp4parse_get_indice_table` and must never panic.
unsafe fn index_every_track(path: &str) -> (Mp4parseStatus, Vec<(u32, Mp4parseStatus)>) {
    let mut file = std::fs::File::open(path).expect("Unknown file");
    let io = Mp4parseIo {
        read: Some(buf_read),
        userdata: &mut file as *mut _ as *mut std::os::raw::c_void,
    };

    let mut parser = std::ptr::null_mut();
    let new_status = mp4parse_new(&io, &mut parser);
    let mut results = Vec::new();
    if new_status == Mp4parseStatus::Ok {
        let mut count = 0u32;
        assert_eq!(
            mp4parse_get_track_count(parser, &mut count),
            Mp4parseStatus::Ok
        );
        for i in 0..count {
            let mut info = Mp4parseTrackInfo::default();
            if mp4parse_get_track_info(parser, i, &mut info) != Mp4parseStatus::Ok {
                continue;
            }
            let mut indices = Mp4parseByteData::default();
            let status = mp4parse_get_indice_table(parser, info.track_id, &mut indices);
            results.push((info.track_id, status));
        }
        mp4parse_free(parser);
    }
    (new_status, results)
}

/// The provided malformed samples must be handled without aborting, hanging,
/// or reporting an out-of-memory error. A parse error is an acceptable
/// outcome; a crash or `Oom` is not.
#[test]
fn malformed_sample_tables_do_not_abort_or_oom() {
    for path in [
        "examples/malformed/chunk_offsets_count.mp4",
        "examples/malformed/keyframe_index_zero.mp4",
        "examples/malformed/sample_sizes_count.mp4",
    ] {
        let (new_status, tracks) = unsafe { index_every_track(path) };
        assert_ne!(new_status, Mp4parseStatus::Oom, "{path}: Oom on open");
        for (track_id, status) in tracks {
            assert_ne!(
                status,
                Mp4parseStatus::Oom,
                "{path}: Oom building index table for track {track_id}"
            );
        }
    }
}

/// A key-frame table that references sample 0 (1-based numbering means the
/// first valid sample is 1) must be rejected without underflowing.
#[test]
fn keyframe_index_zero_is_rejected_not_panicking() {
    let (new_status, tracks) =
        unsafe { index_every_track("examples/malformed/keyframe_index_zero.mp4") };
    assert_eq!(new_status, Mp4parseStatus::Ok);
    assert_eq!(tracks.len(), 1);
    assert_eq!(tracks[0].1, Mp4parseStatus::Invalid);
}

/// Compute the presentation and duration of each sample from a table.
fn times(indices: &[Indice]) -> Vec<(i64, i64)> {
    indices
        .iter()
        .map(|i| {
            (
                i.start_composition.0,
                i.end_composition.0 - i.start_composition.0,
            )
        })
        .collect()
}

/// Read the reference `pts,dts,duration` rows written by ffprobe.
fn read_ffprobe_csv(path: &str) -> Vec<(i64, i64, i64)> {
    let text = std::fs::read_to_string(path).expect("csv");
    let mut rows = Vec::new();
    for (n, line) in text.lines().enumerate() {
        if n == 0 {
            continue; // header
        }
        let cols: Vec<&str> = line.split(',').collect();
        if cols.len() < 3 || cols[0].is_empty() {
            continue;
        }
        rows.push((
            cols[0].parse().unwrap(),
            cols[1].parse().unwrap(),
            cols[2].parse().unwrap(),
        ));
    }
    rows
}

/// The hardware-encoder files have a zero-count `stts` entry in the middle.
/// The parser used to give the following sample a zero duration and shift all
/// later timestamps by one sample. Every sample's presentation time and
/// duration must now match ffprobe.
#[test]
fn hardware_encoder_timestamps_match_ffprobe() {
    for stem in ["camera_clip", "voice_memo"] {
        let video = format!("examples/timing/{stem}.mp4");
        let csv = format!("examples/timing/{stem}.ffprobe.csv");
        let expected = read_ffprobe_csv(&csv);

        let mut file = std::fs::File::open(&video).expect("Unknown file");
        let io = Mp4parseIo {
            read: Some(buf_read),
            userdata: &mut file as *mut _ as *mut std::os::raw::c_void,
        };

        unsafe {
            let mut parser = std::ptr::null_mut();
            assert_eq!(mp4parse_new(&io, &mut parser), Mp4parseStatus::Ok);

            // The reference CSV is for the first media track.
            let mut info = Mp4parseTrackInfo::default();
            assert_eq!(
                mp4parse_get_track_info(parser, 0, &mut info),
                Mp4parseStatus::Ok
            );

            let mut indices = Mp4parseByteData::default();
            assert_eq!(
                mp4parse_get_indice_table(parser, info.track_id, &mut indices),
                Mp4parseStatus::Ok
            );

            let table: Vec<Indice> = (0..indices.length)
                .map(|i| {
                    let x = &*indices.indices.add(i);
                    Indice {
                        start_offset: x.start_offset,
                        end_offset: x.end_offset,
                        start_composition: x.start_composition,
                        end_composition: x.end_composition,
                        start_decode: x.start_decode,
                        sync: x.sync,
                    }
                })
                .collect();
            let actual = times(&table);
            assert_eq!(actual.len(), expected.len(), "{video}: sample count");
            for (i, (exp, act)) in expected.iter().zip(actual.iter()).enumerate() {
                assert_eq!(
                    (exp.0, exp.2),
                    *act,
                    "{video}: sample {i} pts/duration mismatch"
                );
            }

            mp4parse_free(parser);
        }
    }
}
