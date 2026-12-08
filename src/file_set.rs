use log::{info, trace, warn};
use std::{
    fs, io,
    mem::{replace, swap},
    path::PathBuf,
};

use super::{index::*, segment::*, LogOptions, Offset};
use crate::recovery;
use std::collections::BTreeMap;

pub struct FileSet {
    active: (Index, Segment),
    closed: BTreeMap<u64, (Index, Segment)>,
    opts: LogOptions,
}

impl FileSet {
    pub fn load_log(opts: LogOptions) -> io::Result<FileSet> {
        fs::create_dir_all(&opts.log_dir).unwrap_or(());

        // Enumerate segment and index files keyed by their base offset.
        let mut seg_paths: BTreeMap<u64, PathBuf> = BTreeMap::new();
        let mut idx_paths: BTreeMap<u64, PathBuf> = BTreeMap::new();

        let files = fs::read_dir(&opts.log_dir)?
            // ignore Err results
            .filter_map(|e| e.ok())
            // ignore directories
            .filter(|e| e.metadata().map(|m| m.is_file()).unwrap_or(false));

        for f in files {
            let path = f.path();
            let stem = match path.file_stem().and_then(|s| s.to_str()) {
                Some(s) => s,
                None => continue,
            };
            let base = match stem
                .get(0..SEGMENT_FILE_NAME_LEN)
                .and_then(|s| s.parse::<u64>().ok())
            {
                Some(b) => b,
                None => continue,
            };

            match path.extension().and_then(|e| e.to_str()) {
                Some(ext) if SEGMENT_FILE_NAME_EXTENSION.eq(ext) => {
                    seg_paths.insert(base, path);
                }
                Some(ext) if INDEX_FILE_NAME_EXTENSION.eq(ext) => {
                    idx_paths.insert(base, path);
                }
                _ => {}
            }
        }

        // A brand new directory: create the initial pair at offset 0.
        if seg_paths.is_empty() {
            info!("Starting new index and segment at offset 0");
            let ind = Index::new(&opts.log_dir, 0, opts.index_max_bytes)?;
            let seg = Segment::new(&opts.log_dir, 0, opts.log_max_bytes)?;
            return Ok(FileSet {
                active: (ind, seg),
                closed: BTreeMap::new(),
                opts,
            });
        }

        // Scan every segment to find its longest valid (complete, CRC-checked,
        // offset-contiguous) prefix. The segment is the source of truth when
        // the index is missing, partial or ahead of the data.
        let mut scans: BTreeMap<u64, recovery::ScannedSegment> = BTreeMap::new();
        for (base, path) in &seg_paths {
            let scan = recovery::scan_segment(path, *base)?;
            if scan.messages.is_empty() {
                warn!(
                    "Segment {:020}.{} has no recoverable messages (magic_ok={}, len={})",
                    base,
                    SEGMENT_FILE_NAME_EXTENSION,
                    scan.magic_ok,
                    scan.file_len
                );
            } else if scan.valid_end < scan.file_len {
                warn!(
                    "Segment {:020}.{} truncated at recovery: valid prefix {} of {} bytes",
                    base, SEGMENT_FILE_NAME_EXTENSION, scan.valid_end, scan.file_len
                );
            }
            scans.insert(*base, scan);
        }

        // The active pair is the highest-base segment that actually contains
        // messages. A higher, empty pair is residue from a segment roll that
        // crashed before the first write (empty file, header-only segment or
        // a pair missing its index); remove it and promote the previous pair.
        let active_base = scans
            .iter()
            .rev()
            .find(|(_, s)| !s.messages.is_empty())
            .map(|(b, _)| *b)
            .unwrap_or_else(|| *scans.keys().next_back().expect("scans non-empty"));

        let residue: Vec<u64> = scans
            .keys()
            .filter(|b| **b > active_base)
            .copied()
            .collect();
        for base in residue {
            info!("Removing roll-residue segment pair starting at {}", base);
            if let Some(p) = seg_paths.remove(&base) {
                if let Err(e) = fs::remove_file(&p) {
                    if e.kind() != io::ErrorKind::NotFound {
                        warn!("Unable to remove residue segment {:?}: {}", p, e);
                    }
                }
            }
            if let Some(p) = idx_paths.remove(&base) {
                if let Err(e) = fs::remove_file(&p) {
                    if e.kind() != io::ErrorKind::NotFound {
                        warn!("Unable to remove residue index {:?}: {}", p, e);
                    }
                }
            }
            scans.remove(&base);
        }

        // Repair segment files: truncate torn tails/zero padding and restore
        // the magic header. This must happen before indexes are reconciled so
        // index positions refer to the final file layout.
        for scan in scans.values() {
            recovery::repair_segment(scan)?;
        }

        // Reconcile each index with its recovered segment prefix and open the
        // pairs. The active index is always read-write and positioned at the
        // recovered end; closed indexes are finalized read-only.
        let mut active: Option<(Index, Segment)> = None;
        let mut closed = BTreeMap::new();

        for (base, scan) in &scans {
            let seg_path = &seg_paths[base];
            let idx_path = idx_paths.get(base);
            let messages = &scan.messages;

            let index = if *base == active_base {
                match idx_path {
                    Some(p) if recovery::active_index_intact(p, *base, messages) => {
                        Index::open_recovered(p, messages.len())?
                    }
                    other => {
                        if other.is_some() {
                            warn!(
                                "Active index {:020}.{} does not match recovered segment; rebuilding",
                                base, INDEX_FILE_NAME_EXTENSION
                            );
                        } else {
                            warn!(
                                "Missing index for segment {:020}.{}; rebuilding from segment",
                                base, SEGMENT_FILE_NAME_EXTENSION
                            );
                        }
                        recovery::rebuild_index(
                            &opts.log_dir,
                            *base,
                            messages,
                            opts.index_max_bytes,
                            false,
                        )?
                    }
                }
            } else {
                match idx_path {
                    Some(p) if recovery::closed_index_intact(p, *base, messages) => {
                        Index::open(p)?
                    }
                    _ => recovery::rebuild_index(
                        &opts.log_dir,
                        *base,
                        messages,
                        messages.len() * INDEX_ENTRY_BYTES,
                        true,
                    )?,
                }
            };

            let segment = Segment::open(seg_path, opts.log_max_bytes)?;

            if *base == active_base {
                active = Some((index, segment));
            } else {
                closed.insert(*base, (index, segment));
            }
        }

        recovery::sync_dir(&opts.log_dir);

        let (ind, seg) = active.expect("active segment pair exists after recovery");

        // mark all closed indexes as readonly (indexes are not opened as readonly)
        for &mut (ref mut ind, _) in closed.values_mut() {
            ind.set_readonly()?;
        }

        Ok(FileSet {
            active: (ind, seg),
            closed,
            opts,
        })
    }

    pub fn active_segment_mut(&mut self) -> &mut Segment {
        &mut self.active.1
    }

    pub fn active_index_mut(&mut self) -> &mut Index {
        &mut self.active.0
    }

    pub fn active_index(&self) -> &Index {
        &self.active.0
    }

    pub fn find(&self, offset: u64) -> &(Index, Segment) {
        let active_seg_start_off = self.active.0.starting_offset();
        if offset < active_seg_start_off {
            trace!(
                "Index is contained in the active index for offset {}",
                offset
            );
            if let Some(entry) = self.closed.range(..=offset).next_back().map(|p| p.1) {
                return entry;
            }
        }
        &self.active
    }

    pub fn roll_segment(&mut self) -> io::Result<()> {
        self.active.0.set_readonly()?;
        self.active.1.flush_sync()?;

        let next_offset = self.active.0.next_offset();

        info!("Starting new segment and index at offset {}", next_offset);

        // set the segment and index to the new active index/seg
        let mut p = {
            let seg = Segment::new(&self.opts.log_dir, next_offset, self.opts.log_max_bytes)?;
            let ind = Index::new(&self.opts.log_dir, next_offset, self.opts.index_max_bytes)?;
            (ind, seg)
        };
        swap(&mut p, &mut self.active);
        self.closed.insert(p.1.starting_offset(), p);
        Ok(())
    }

    pub fn remove_after(&mut self, offset: u64) -> Vec<(Index, Segment)> {
        if offset >= self.active.0.starting_offset() {
            return vec![];
        }

        // find the midpoint
        //
        // E.g:
        //    offset = 6
        //    [0 5 10 15] => split key 5
        //
        // midpoint  is then used as the active index/segment pair
        let split_key = match self
            .closed
            .range(..=offset)
            .next_back()
            .map(|p| p.0)
            .cloned()
        {
            Some(key) => {
                trace!("File set split key for truncation {}", key);
                key
            }
            None => {
                warn!("Split key before offset {} found", offset);
                return vec![];
            }
        };

        // split off the range of close segment/index pairs including
        // the midpoint (which will become the new active index/segment)
        let mut after = self.closed.split_off(&split_key);

        let mut active = after.remove(&split_key).unwrap();
        trace!(
            "Setting active to segment starting {}",
            active.0.starting_offset()
        );
        assert!(active.0.starting_offset() <= offset);

        swap(&mut active, &mut self.active);

        let mut pairs = after.into_iter().map(|p| p.1).collect::<Vec<_>>();
        pairs.push(active);
        pairs
    }

    pub fn remove_before(&mut self, offset: u64) -> Vec<(Index, Segment)> {
        // split such that self.closed contains [..offset), suffix=[offset,...]
        let split_point = {
            match self
                .closed
                .range(..=offset)
                .next_back()
                .map(|e| e.0)
                .cloned()
            {
                Some(off) => off,
                None => return vec![],
            }
        };

        let suffix = self.closed.split_off(&split_point);

        // put the suffix back into the closed segments
        let prefix = replace(&mut self.closed, suffix);
        prefix.into_values().collect()
    }

    pub fn log_options(&self) -> &LogOptions {
        &self.opts
    }

    /// First offset written. This may not be 0 due to removal of the start of
    /// the log
    pub fn min_offset(&self) -> Option<Offset> {
        if let Some(v) = self.closed.keys().next() {
            Some(*v)
        } else if !self.active.0.is_empty() {
            Some(self.active.0.starting_offset())
        } else {
            None
        }
    }
}
