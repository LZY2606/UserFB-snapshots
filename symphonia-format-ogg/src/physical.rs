// Symphonia
// Copyright (c) 2019-2026 The Project Symphonia Developers.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
use std::collections::{BTreeMap, BTreeSet};
use std::io::{Seek, SeekFrom};

use symphonia_core::errors::Result;
use symphonia_core::io::{MediaSourceStream, ReadBytes, ScopedStream, SeekBuffered};

use super::logical::{InspectState, LogicalStream};
use super::page::*;

use log::debug;

pub fn probe_stream_start(
    reader: &mut MediaSourceStream<'_>,
    pages: &mut PageReader,
    streams: &mut BTreeMap<u32, LogicalStream>,
    byte_range_start: u64,
) -> Result<()> {
    // Save the original reader position. This position is immediately after the end of the current
    // page. If the current page is not consumed and no additional pages are read, then the reader
    // needs to be repositioned here.
    let original_pos = reader.pos();

    // However, if the current page is consumed while probing and a new page is read, then we need
    // to be able to return to the start of the current page so that it may be re-read. This
    // position is indicated by `byte_range_start`. To be able to do this using the seekback buffer,
    // no more than OGG_PAGE_MAX_SIZE bytes should be read from `byte_range_start`. Do not probe if
    // that's not possible.
    if original_pos < byte_range_start || original_pos - byte_range_start > OGG_PAGE_MAX_SIZE as u64
    {
        return Ok(());
    }

    // Scope the reader the prevent overruning the seekback region.
    let mut scoped_reader =
        ScopedStream::new(reader, OGG_PAGE_MAX_SIZE as u64 - (original_pos - byte_range_start));

    let mut probed = BTreeSet::<u32>::new();
    let mut page_changed = false;

    // Examine the first bitstream page of each logical stream within the physical stream to
    // determine the number of leading samples, and start time. This function is called assuming
    // the page reader is on the first bitstream page within the physical stream.
    loop {
        let page = pages.page();

        // If the page does not belong to the current physical stream, break out.
        let stream = if let Some(stream) = streams.get_mut(&page.header.serial) {
            stream
        }
        else {
            break;
        };

        // If the stream hasn't been marked as probed.
        if !probed.contains(&page.header.serial) {
            // Probe the first page of the logical stream.
            stream.inspect_start_page(&page);
            // Mark the logical stream as probed.
            probed.insert(page.header.serial);
        }

        // If all logical streams were probed, break out immediately.
        if probed.len() >= streams.len() {
            break;
        }

        // Read the next valid page, skipping corrupt candidates.
        match pages.next_valid_page(&mut scoped_reader) {
            Ok(true) => {
                page_changed = true;
            }
            _ => break,
        };
    }

    let reader = scoped_reader.into_inner();

    if page_changed {
        // Restore the original page that was read when entering this probe function.
        reader.seek_buffered(byte_range_start);
        pages.next_valid_page(reader)?;
        Ok(())
    }
    else {
        // Just restore the original reader position, the page has not changed.
        reader.seek_buffered(original_pos);
        Ok(())
    }
}

/// Outcome of a forward scan over the tail of a physical stream.
enum EndScan {
    /// The scan reached the end of the scoped range or the source. `upper` is the position just
    /// after the last page belonging to the physical stream.
    EndOfData(Option<u64>),
    /// A page belonging to a serial outside the physical stream was encountered: a chained
    /// physical stream begins here.
    ForeignStream(Option<u64>),
}

pub fn probe_stream_end(
    reader: &mut MediaSourceStream<'_>,
    pages: &mut PageReader,
    streams: &mut BTreeMap<u32, LogicalStream>,
    byte_range_start: u64,
    byte_range_end: u64,
) -> Result<Option<u64>> {
    // Number of bytes to linearly scan. We assume the OGG maximum page size for each logical
    // stream.
    let linear_scan_len = (streams.len() * OGG_PAGE_MAX_SIZE) as u64;

    // Optimization: Try a linear scan of the last few pages first. This will cover all
    // non-chained physical streams, which is the majority of cases.
    if byte_range_end >= linear_scan_len && byte_range_start <= byte_range_end - linear_scan_len {
        reader.seek(SeekFrom::Start(byte_range_end - linear_scan_len))?;
    }
    else {
        reader.seek(SeekFrom::Start(byte_range_start))?;
    }

    // Load the first page in the tail window. If the window lands in trailing padding or garbage
    // there may be no valid page; the fallback forward scan below handles that.
    let tail_loaded = pages.next_valid_page(reader)?;

    let scan = if tail_loaded {
        scan_stream_end(reader, pages, streams, byte_range_end, false)
    }
    else {
        EndScan::EndOfData(None)
    };

    let mut result = match scan {
        EndScan::EndOfData(upper) => upper,
        EndScan::ForeignStream(upper) => {
            // One or more physical streams are chained. Use a bisection method to find the end of
            // the current physical stream.
            debug!("media source stream is chained, bisecting end of physical stream");
            bisect_chained_end(
                reader,
                pages,
                streams,
                byte_range_start,
                byte_range_end,
                linear_scan_len,
                upper,
            )?
        }
    };

    // The tail scan may have found pages without reaching every logical stream's end-of-stream
    // page. This happens when the tail window only covers trailing padding/residue (e.g. a
    // recording interrupted and then filled with zeros or residual data). Re-scan the physical
    // stream from its start and stop as soon as every stream has an end bound. This never reads
    // the trailing padding because the last real EOS page terminates the scan.
    let all_end_bounds_known =
        !streams.is_empty() && streams.values().all(|stream| stream.end_bound_known());

    if result.is_none() || !all_end_bounds_known {
        debug!("tail end probe incomplete, scanning physical stream from start");

        reader.seek(SeekFrom::Start(byte_range_start))?;

        if pages.next_valid_page(reader)? {
            let scan = scan_stream_end(reader, pages, streams, byte_range_end, true);

            result = match scan {
                EndScan::EndOfData(upper) | EndScan::ForeignStream(upper) => upper,
            };
        }
    }

    // Restore the original page at the start of the physical stream so the demuxer can continue
    // from the first bitstream page.
    reader.seek(SeekFrom::Start(byte_range_start))?;
    pages.next_valid_page(reader)?;

    Ok(result)
}

/// Bisection to find the end of the current physical stream when a foreign serial is encountered
/// in the tail window.
fn bisect_chained_end(
    reader: &mut MediaSourceStream<'_>,
    pages: &mut PageReader,
    streams: &mut BTreeMap<u32, LogicalStream>,
    byte_range_start: u64,
    byte_range_end: u64,
    linear_scan_len: u64,
    initial_upper: Option<u64>,
) -> Result<Option<u64>> {
    // The foreign page already bounds the current stream's extent from above.
    let mut start = byte_range_start;
    let mut end = initial_upper.unwrap_or(byte_range_end);

    loop {
        let mid = (end + start) / 2;
        reader.seek(SeekFrom::Start(mid))?;

        match pages.next_valid_page(reader) {
            Ok(true) => (),
            _ => break,
        }

        let header = pages.header();

        if streams.contains_key(&header.serial) {
            start = mid;
        }
        else {
            end = mid;
        }

        if end - start < linear_scan_len {
            break;
        }
    }

    // Scan the last few pages of the physical stream.
    reader.seek(SeekFrom::Start(start))?;

    if !pages.next_valid_page(reader)? {
        return Ok(initial_upper);
    }

    match scan_stream_end(reader, pages, streams, end, false) {
        EndScan::EndOfData(upper) | EndScan::ForeignStream(upper) => Ok(upper),
    }
}

fn scan_stream_end(
    reader: &mut MediaSourceStream<'_>,
    pages: &mut PageReader,
    streams: &mut BTreeMap<u32, LogicalStream>,
    byte_range_end: u64,
    stop_when_all_ended: bool,
) -> EndScan {
    let scoped_len = byte_range_end.saturating_sub(reader.pos());

    let mut scoped_reader = ScopedStream::new(reader, scoped_len);

    let mut upper_pos = None;

    // One inspection state is required per logical stream.
    let mut states: BTreeMap<u32, InspectState> = Default::default();

    // Read pages until the provided end position, a new physical stream starts, or (for the
    // fallback scan) every logical stream has found its end page.
    loop {
        let page = pages.page();

        // If the page does not belong to the current physical stream, then exit. The extent of
        // the physical stream has been found.
        let Some(stream) = streams.get_mut(&page.header.serial)
        else {
            return EndScan::ForeignStream(upper_pos);
        };

        // Inspect the end page.
        stream.inspect_end_page(states.entry(page.header.serial).or_default(), &page);

        // The new end of the physical stream is the position after this page.
        upper_pos = Some(scoped_reader.pos());

        if stop_when_all_ended && streams.values().all(|stream| stream.end_bound_known()) {
            return EndScan::EndOfData(upper_pos);
        }

        // Read to the next valid page. Exit at end of data.
        if !pages.next_valid_page(&mut scoped_reader).unwrap_or(false) {
            break;
        }
    }

    EndScan::EndOfData(upper_pos)
}
