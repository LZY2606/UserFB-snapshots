// Symphonia
// Copyright (c) 2019-2026 The Project Symphonia Developers.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use std::collections::BTreeMap;
use std::io::{Seek, SeekFrom};

use symphonia_core::errors::{Error, Result, SeekErrorKind};
use symphonia_core::errors::{decode_error, seek_error, unsupported_error};
use symphonia_core::formats::prelude::*;
use symphonia_core::formats::probe::{ProbeFormatData, ProbeableFormat, Score, Scoreable};
use symphonia_core::formats::well_known::FORMAT_ID_OGG;
use symphonia_core::io::*;
use symphonia_core::meta::{Metadata, MetadataLog, MetadataSideData};
use symphonia_core::support_format;

use log::{debug, info, warn};

use super::common::SideData;
use super::logical::LogicalStream;
use super::mappings;
use super::page::*;
use super::physical;

const OGG_FORMAT_INFO: FormatInfo =
    FormatInfo { format: FORMAT_ID_OGG, short_name: "ogg", long_name: "Ogg" };

/// OGG demultiplexer.
///
/// `OggReader` implements a demuxer for Xiph's OGG container format.
pub struct OggReader<'s> {
    reader: MediaSourceStream<'s>,
    media_info: MediaInfo,
    tracks: Vec<Track>,
    chapters: Option<ChapterGroup>,
    metadata: MetadataLog,
    /// The page reader.
    pages: PageReader,
    /// `LogicalStream` for each serial.
    streams: BTreeMap<u32, LogicalStream>,
    /// The position of the first byte of the current physical stream.
    phys_byte_range_start: u64,
    /// The position of the first byte of the next physical stream, if available.
    phys_byte_range_end: Option<u64>,
    /// Set once the initial sequential packet drain has consumed the current physical stream to
    /// its end. When true, the page directory is complete for all intact pages and index-guided
    /// seeks are safe. A caller that seeks before draining (or drains after a seek) keeps using
    /// the classic bisection, for which the directory may only be partial.
    page_index_complete: bool,
    /// Whether [`OggReader::seek`] has been called at least once. The page directory is only
    /// marked complete by the pre-seek sequential drain.
    has_seeked: bool,
}

impl<'s> OggReader<'s> {
    pub fn try_new(mut mss: MediaSourceStream<'s>, opts: FormatOptions) -> Result<Self> {
        // A seekback buffer equal to the maximum OGG page size is required for this reader.
        mss.ensure_seekback_buffer(OGG_PAGE_MAX_SIZE);

        let pages = PageReader::try_new(&mut mss)?;

        if !pages.header().is_first_page {
            return unsupported_error("ogg: page is not marked as first");
        }

        let mut ogg = OggReader {
            reader: mss,
            media_info: Default::default(),
            tracks: Default::default(),
            chapters: opts.external_data.chapters,
            metadata: opts.external_data.metadata.unwrap_or_default(),
            streams: Default::default(),
            pages,
            phys_byte_range_start: 0,
            phys_byte_range_end: None,
            page_index_complete: false,
            has_seeked: false,
        };

        ogg.start_new_physical_stream()?;

        Ok(ogg)
    }

    /// Reads and dispatches the next physical page.
    ///
    /// Returns `Ok(true)` when a page was read and processed, or `Ok(false)` when no further
    /// valid page exists (end of the source, or only corrupt/truncated/trailing data remains).
    /// A page marked as the first page of a (chained) physical stream restarts the demuxer and
    /// returns [`Error::ResetRequired`], as before.
    fn read_page(&mut self) -> Result<bool> {
        // The page reader synchronizes past corrupt headers, bad CRCs, and spurious capture
        // patterns, so a single call advances to the next usable page.
        if !self.pages.next_valid_page(&mut self.reader)? {
            return Ok(false);
        }

        let page = self.pages.page();

        // If the page is marked as a first page, then try to start a new physical stream.
        if page.header.is_first_page {
            self.start_new_physical_stream()?;
            return Err(Error::ResetRequired);
        }

        if let Some(stream) = self.streams.get_mut(&page.header.serial) {
            // A logical stream's end-of-stream page has already been processed. Any further
            // page with the same serial is trailing padding/residue or a stray candidate;
            // ignore it so it cannot inject packets or move the end timestamp backwards.
            if stream.eos_latched() {
                debug!(
                    "ignoring page for serial={:#x} seq={} after end-of-stream",
                    page.header.serial, page.header.sequence
                );
                return Ok(true);
            }

            // TODO: Process side data.
            let _side_data = stream.read_page(&page)?;
        }
        else {
            // If there is no associated logical stream with this page, then this is a
            // completely random page within the physical stream. Discard it.
        }

        Ok(true)
    }

    fn peek_logical_packet(&self) -> Option<&Packet> {
        let page = self.pages.page();

        if let Some(stream) = self.streams.get(&page.header.serial) {
            stream.peek_packet()
        }
        else {
            None
        }
    }

    fn discard_logical_packet(&mut self) {
        let page = self.pages.page();

        // Consume a packet from the logical stream belonging to the current page.
        if let Some(stream) = self.streams.get_mut(&page.header.serial) {
            stream.consume_packet();
        }
    }

    fn next_logical_packet(&mut self) -> Result<Option<Packet>> {
        loop {
            let page = self.pages.page();

            // Read the next packet. Packets are only ever buffered in the logical stream of the
            // current page.
            if let Some(stream) = self.streams.get_mut(&page.header.serial) {
                if let Some(packet) = stream.next_packet() {
                    return Ok(Some(packet));
                }
            }

            // If every logical stream has processed its end-of-stream page and drained its
            // packet queue, the physical stream is complete. Do not scan trailing padding or
            // residue: doing so could surface spurious pages and a spurious unexpected EOF.
            if self.streams.values().all(|stream| stream.is_drained_at_end()) {
                if !self.has_seeked {
                    self.page_index_complete = true;
                }
                return Ok(None);
            }

            match self.read_page() {
                // Another page was read and dispatched.
                Ok(true) => (),
                // No further valid page is available. For interrupted uploads and truncated
                // recordings this is the normal end of the recoverable data; all intact pages
                // have already been delivered in order.
                Ok(false) => {
                    if !self.has_seeked {
                        self.page_index_complete = true;
                    }
                    return Ok(None);
                }
                Err(Error::ResetRequired) => return Err(Error::ResetRequired),
                Err(err) => return Err(err),
            }
        }
    }

    fn do_seek(&mut self, serial: u32, required_ts: Timestamp) -> Result<SeekedTo> {
        // The stream being seeked.
        let stream = match self.streams.get_mut(&serial) {
            Some(s) => s,
            None => return decode_error("ogg: serial not found in streams"),
        };

        // Subtract the maximum duration between random access points from the required timestamp.
        // This ensures any frames that need to be consumed or discarded by the decoder on reset
        // are dealt with before the required timestamp.
        let target_ts = required_ts.saturating_sub(stream.max_rap_period());

        // Any seek after this point means the page directory may no longer be backed by a
        // complete pre-seek sequential drain; the index fast path is gated on that drain.
        self.has_seeked = true;

        debug!("seek: target_ts={target_ts} (rap={})", required_ts.saturating_delta(target_ts));

        // If the reader is seekable, locate the page from which packet consumption must start.
        if self.reader.is_seekable() {
            // Prefer the page directory built by the initial sequential drain. It records every
            // CRC-valid page's offset and header, so seeking on a file with damaged regions
            // jumps directly to the right page instead of repeatedly scanning bad byte ranges.
            let index_offset = if self.page_index_complete {
                self.index_seek_page(serial, target_ts)
            }
            else {
                None
            };

            if let Some(page_offset) = index_offset {
                debug!(
                    "seek: index hit serial={serial:#x} target_ts={target_ts} offset={page_offset}"
                );

                self.reader.seek(SeekFrom::Start(page_offset))?;

                if !self.pages.next_valid_page(&mut self.reader)? {
                    return seek_error(SeekErrorKind::OutOfRange);
                }

                // Reset all logical bitstreams since the physical stream will be reading from a
                // new location now.
                for stream in self.streams.values_mut() {
                    stream.reset();
                }

                // Seed the seeked stream with the preceding page's granule position. Loading the
                // selected page directly after a reset otherwise derives its start timestamp from
                // its own packet durations; seeding reproduces the continuity-derived timestamp a
                // linear scan would assign, keeping seek results identical for intact files.
                if let Some((prev_seq, prev_end_ts)) = self.index_predecessor(serial, page_offset) {
                    if let Some(stream) = self.streams.get_mut(&serial) {
                        stream.seed_prev_page(prev_seq, prev_end_ts);
                    }
                }

                if let Some(stream) = self.streams.get_mut(&serial) {
                    stream.read_page(&self.pages.page())?;
                }
            }
            else {
                // No directory entry can answer the request (e.g. a seek before the first parsed
                // page): fall back to the classic bisection plus linear scan.
                self.seek_by_bisection(serial, target_ts)?;

                // Reset all logical bitstreams since the physical stream will be reading from a
                // new location now.
                for (&s, stream) in self.streams.iter_mut() {
                    stream.reset();

                    // Read in the current page since it contains our timestamp.
                    if s == serial {
                        stream.read_page(&self.pages.page())?;
                    }
                }
            }
        }

        // Consume packets until reaching the desired timestamp.
        let actual_ts = loop {
            match self.peek_logical_packet() {
                Some(packet) if packet.track_id == serial => {
                    match packet.pts.checked_add(packet.dur) {
                        Some(next_packet_ts) if next_packet_ts < target_ts => (),
                        // Packet exceeds the requested timestamp, or the representable range.
                        _ => break packet.pts,
                    };

                    self.discard_logical_packet();
                }
                // The packet does not belong to the stream being seeked. Discard it so that the
                // next packet, or page, may be examined. Peeking alone makes no progress.
                Some(_) => self.discard_logical_packet(),
                _ => match self.read_page() {
                    Ok(true) => (),
                    // No further recoverable page: the requested timestamp is beyond the data
                    // available after corruption/truncation.
                    Ok(false) => return seek_error(SeekErrorKind::OutOfRange),
                    Err(Error::ResetRequired) => return Err(Error::ResetRequired),
                    Err(err) => return Err(err),
                },
            }
        };

        debug!(
            "seeked track={:#x} to packet_ts={} (delta={})",
            serial,
            actual_ts,
            actual_ts.saturating_delta(required_ts),
        );

        Ok(SeekedTo { track_id: serial, actual_ts, required_ts })
    }

    /// Selects the byte offset of the page to load for a seek to `target_ts` using the page
    /// directory.
    ///
    /// The selected page has the smallest end timestamp (the absolute granule position mapped
    /// through the codec) that is not less than the target. The packet consumption rule then
    /// yields the first packet whose end reaches the target, exactly as the coarse bisection and
    /// linear drain do on an intact stream.
    fn index_seek_page(&self, serial: u32, target_ts: Timestamp) -> Option<u64> {
        let stream = self.streams.get(&serial)?;
        let first_seq = stream.first_bitstream_seq();

        let mut best_offset: Option<u64> = None;
        let mut best_end: Option<Timestamp> = None;

        for (&offset, header) in self.pages.page_index() {
            if header.serial != serial || header.is_first_page {
                continue;
            }

            // Skip the codec identification/comment pages that precede the first bitstream page.
            if let Some(first_seq) = first_seq {
                if header.sequence < first_seq {
                    continue;
                }
            }

            let end_ts = stream.absgp_to_ts(header.absgp);

            if end_ts < target_ts {
                continue;
            }

            if best_end.is_none_or(|best| end_ts < best) {
                best_end = Some(end_ts);
                best_offset = Some(offset);
            }
        }

        best_offset
    }

    /// Returns the sequence number and mapped end timestamp of the indexed page of `serial`
    /// immediately preceding `page_offset` in file order.
    fn index_predecessor(&self, serial: u32, page_offset: u64) -> Option<(u32, Timestamp)> {
        let stream = self.streams.get(&serial)?;

        let mut best: Option<(u64, u32, u64)> = None;

        for (&offset, header) in self.pages.page_index() {
            if offset >= page_offset || header.serial != serial || header.is_first_page {
                continue;
            }

            if best.is_none_or(|(best_offset, _, _)| offset > best_offset) {
                best = Some((offset, header.sequence, header.absgp));
            }
        }

        best.map(|(_, seq, absgp)| (seq, stream.absgp_to_ts(absgp)))
    }

    /// Coarsely locates the page containing `target_ts` by bisecting the physical byte range and
    /// linearly scanning the remaining small range. This is the original seek strategy, used when
    /// the page directory cannot answer directly (e.g. a seek before any page was parsed).
    fn seek_by_bisection(&mut self, serial: u32, target_ts: Timestamp) -> Result<()> {
        // Bisection method byte ranges. When these two values are equal, the bisection has
        // converged on the position of the correct page.
        let mut start_byte_pos = self.phys_byte_range_start;
        let mut end_byte_pos = match self.phys_byte_range_end {
            Some(v) => v,
            None => return decode_error("ogg: physical byte range end is unknown"),
        };

        // Bisect the stream while the byte range is large. For smaller ranges, a linear scan is
        // faster than having the binary search converge.
        while end_byte_pos - start_byte_pos > 2 * OGG_PAGE_MAX_SIZE as u64 {
            // Find the middle of the upper and lower byte search range.
            let mid_byte_pos = (start_byte_pos + end_byte_pos) / 2;

            // Seek to the middle of the byte range.
            self.reader.seek(SeekFrom::Start(mid_byte_pos))?;

            // Read the next valid page for the serial. Corrupt regions are skipped by the page
            // reader's resynchronization.
            match self.pages.next_valid_page_for_serial(&mut self.reader, serial) {
                Ok(true) => (),
                _ => {
                    // No page for the stream from the mid-point onwards.
                    debug!(
                        "seek: bisect step: byte_range=\
                        [{start_byte_pos}, {mid_byte_pos}, {end_byte_pos}]",
                    );

                    end_byte_pos = mid_byte_pos;
                    continue;
                }
            }

            // Probe the page to get the start and end timestamp.
            let page = self.pages.page();
            let (start_ts, end_ts) =
                self.streams.get_mut(&serial).expect("seek serial exists").inspect_page(&page);

            debug!(
                "seek: bisect step: page={{ start_ts={start_ts}, end_ts={end_ts} }} \
                byte_range=[{start_byte_pos}, {mid_byte_pos}, {end_byte_pos}]",
            );

            if target_ts < start_ts {
                // The required timestamp is less-than the timestamp of the first sample in the
                // page. Update the upper bound and bisect again.
                end_byte_pos = mid_byte_pos;
            }
            else if target_ts > end_ts {
                // The required timestamp is greater-than the timestamp of the final sample in
                // the page. Update the lower bound and bisect again.
                start_byte_pos = mid_byte_pos;
            }
            else {
                // The sample with the required timestamp is contained in the page. The bisection
                // has converged on the correct page so stop the bisection.
                start_byte_pos = mid_byte_pos;
                end_byte_pos = mid_byte_pos;
                break;
            }
        }

        // If the bisection did not converge, the linear search continues from the lower-bound
        // (start) position of what would've been the next iteration of bisection.
        if start_byte_pos != end_byte_pos {
            self.reader.seek(SeekFrom::Start(start_byte_pos))?;

            match self.pages.next_valid_page_for_serial(&mut self.reader, serial) {
                Ok(true) => (),
                _ => return seek_error(SeekErrorKind::OutOfRange),
            }
        }

        Ok(())
    }

    fn start_new_physical_stream(&mut self) -> Result<()> {
        // The new mapper set.
        let mut streams = BTreeMap::<u32, LogicalStream>::new();

        // The start of page position.
        let mut byte_range_start = self.reader.pos();

        // Pre-condition: This function is only called when the current page is marked as a
        // first page.
        assert!(self.pages.header().is_first_page);

        // A new physical stream starts here; the previous stream's page directory no longer
        // applies to the byte range being parsed.
        self.pages.clear_page_index();
        self.page_index_complete = false;

        info!("starting new physical stream");

        // The first page of each logical stream, marked with the first page flag, must contain the
        // identification packet for the encapsulated codec bitstream. The first page for each
        // logical stream from the current logical stream group must appear before any other pages.
        // That is to say, if there are N logical streams, then the first N pages must contain the
        // identification packets for each respective logical stream.
        loop {
            let header = self.pages.header();

            if !header.is_first_page {
                break;
            }

            byte_range_start = self.reader.pos();

            // There should only be a single packet, the identification packet, in the first page.
            if let Some(pkt) = self.pages.first_packet() {
                // If a stream mapper has been detected, create a logical stream with it.
                if let Some(mapper) = mappings::detect(header.serial, pkt)? {
                    info!(
                        "selected {} mapper for stream with serial={:#x}",
                        mapper.name(),
                        header.serial
                    );

                    streams.insert(header.serial, LogicalStream::new(mapper));
                }
            }

            // Read the next page, synchronizing past any corrupt candidate.
            if !self.pages.next_valid_page(&mut self.reader)? {
                break;
            }
        }

        // Each logical stream may contain additional header packets after the identification packet
        // that contains format-relevant information such as setup and metadata. These packets,
        // for all logical streams, should be grouped together after the identification packets.
        // Reading pages consumes these headers and returns any relevant data as side data. Read
        // pages until all headers are consumed and the first bitstream packets are buffered.
        loop {
            let page = self.pages.page();

            if let Some(stream) = streams.get_mut(&page.header.serial) {
                let side_data = stream.read_page_init(&page, true)?;

                // Consume each piece of side data.
                for data in side_data {
                    match data {
                        SideData::Metadata { rev, side_data } => {
                            self.metadata.push(rev);

                            // Process side data.
                            for data in side_data {
                                if let MetadataSideData::Chapters(chapters) = data {
                                    self.chapters = Some(chapters);
                                }
                            }
                        }
                    }
                }

                if stream.has_packets() {
                    break;
                }
            }

            // The current page has been consumed and we're committed to reading a new one. Record
            // the end of the current page.
            byte_range_start = self.reader.pos();

            if !self.pages.next_valid_page(&mut self.reader)? {
                break;
            }
        }

        // Probe the logical streams for their start and end pages.
        physical::probe_stream_start(
            &mut self.reader,
            &mut self.pages,
            &mut streams,
            byte_range_start,
        )?;

        let mut byte_range_end = Default::default();

        // If the media source stream is seekable, then try to determine the duration of each
        // logical stream, and the length in bytes of the physical stream.
        if self.reader.is_seekable() {
            if let Some(total_len) = self.reader.byte_len() {
                byte_range_end = physical::probe_stream_end(
                    &mut self.reader,
                    &mut self.pages,
                    &mut streams,
                    byte_range_start,
                    total_len,
                )?;
            }
        }

        // At this point it can safely be assumed that a new physical stream is starting.

        // Clear the existing track listing.
        self.tracks.clear();

        // Add a track for each logical stream.
        for (&serial, stream) in streams.iter() {
            // Warn if the track is not ready. This should not happen if the physical stream was
            // muxed properly.
            if !stream.is_ready() {
                warn!("track for serial={serial:#x} may not be ready");
            }

            self.tracks.push(stream.track().clone());
        }

        // Update media information.
        self.media_info = MediaInfo::from_tracks(&self.tracks);

        // Replace all logical streams with the new set.
        self.streams = streams;

        // Store the lower and upper byte boundaries of the physical stream for seeking.
        self.phys_byte_range_start = byte_range_start;
        self.phys_byte_range_end = byte_range_end;

        Ok(())
    }
}

impl Scoreable for OggReader<'_> {
    fn score(_src: ScopedStream<&mut MediaSourceStream<'_>>) -> Result<Score> {
        Ok(Score::Supported(255))
    }
}

impl ProbeableFormat<'_> for OggReader<'_> {
    fn try_probe_new(
        mss: MediaSourceStream<'_>,
        opts: FormatOptions,
    ) -> Result<Box<dyn FormatReader + '_>> {
        Ok(Box::new(OggReader::try_new(mss, opts)?))
    }

    fn probe_data() -> &'static [ProbeFormatData] {
        &[support_format!(
            OGG_FORMAT_INFO,
            &["ogg", "ogv", "oga", "ogx", "ogm", "spx", "opus"],
            &["video/ogg", "audio/ogg", "application/ogg"],
            &[b"OggS"]
        )]
    }
}

impl FormatReader for OggReader<'_> {
    fn format_info(&self) -> &FormatInfo {
        &OGG_FORMAT_INFO
    }

    fn media_info(&self) -> &MediaInfo {
        &self.media_info
    }

    fn next_packet(&mut self) -> Result<Option<Packet>> {
        self.next_logical_packet()
    }

    fn metadata(&mut self) -> Metadata<'_> {
        self.metadata.metadata()
    }

    fn chapters(&self) -> Option<&ChapterGroup> {
        self.chapters.as_ref()
    }

    fn tracks(&self) -> &[Track] {
        &self.tracks
    }

    fn seek(&mut self, _mode: SeekMode, to: SeekTo) -> Result<SeekedTo> {
        // Get the timestamp of the desired audio frame.
        let (required_ts, serial) = match to {
            // Frame timestamp given.
            SeekTo::Timestamp { ts, track_id } => {
                // Check if the user provided an invalid track ID.
                if let Some(stream) = self.streams.get(&track_id) {
                    let track = stream.track();

                    // Timestamp lower-bound out-of-range.
                    if ts < track.start_ts {
                        return seek_error(SeekErrorKind::OutOfRange);
                    }

                    // Timestamp upper-bound out-of-range.
                    if let Some(num_frames) = track.num_frames {
                        let max_ts = track
                            .start_ts
                            .checked_add(Duration::from(num_frames))
                            .ok_or(Error::SeekError(SeekErrorKind::Unseekable))?;

                        if ts > max_ts {
                            return seek_error(SeekErrorKind::OutOfRange);
                        }
                    }
                }
                else {
                    return seek_error(SeekErrorKind::InvalidTrack);
                }

                (ts, track_id)
            }
            // Time value given, calculate frame timestamp from sample rate.
            SeekTo::Time { time, track_id } => {
                // Get the track serial.
                let serial = if let Some(serial) = track_id {
                    serial
                }
                else if let Some(first_track) = self.tracks.first() {
                    first_track.id
                }
                else {
                    // No tracks.
                    return seek_error(SeekErrorKind::Unseekable);
                };

                // Convert the time to a timestamp.
                let ts = if let Some(stream) = self.streams.get(&serial) {
                    let track = stream.track();

                    // The timebase is required to calculate the timestamp.
                    let tb = track.time_base.ok_or(Error::SeekError(SeekErrorKind::Unseekable))?;

                    // If the timestamp overflows, the seek if out-of-range.
                    let ts = tb
                        .calc_timestamp(time)
                        .ok_or(Error::SeekError(SeekErrorKind::OutOfRange))?;

                    // Timestamp lower-bound out-of-range.
                    if ts < track.start_ts {
                        return seek_error(SeekErrorKind::OutOfRange);
                    }

                    // Timestamp upper-bound out-of-range.
                    if let Some(num_frames) = track.num_frames {
                        let max_ts = track
                            .start_ts
                            .checked_add(Duration::from(num_frames))
                            .ok_or(Error::SeekError(SeekErrorKind::Unseekable))?;

                        if ts > max_ts {
                            return seek_error(SeekErrorKind::OutOfRange);
                        }
                    }

                    ts
                }
                else {
                    // No mapper for track. The user provided a bad track ID.
                    return seek_error(SeekErrorKind::InvalidTrack);
                };

                (ts, serial)
            }
        };

        debug!("seeking track={serial:#x} to frame_ts={required_ts}");

        // Do the actual seek.
        self.do_seek(serial, required_ts)
    }

    fn into_inner<'s>(self: Box<Self>) -> MediaSourceStream<'s>
    where
        Self: 's,
    {
        self.reader
    }
}
