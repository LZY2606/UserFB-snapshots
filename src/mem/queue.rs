use std::collections::VecDeque;
use std::ops::{Bound, RangeBounds, RangeToInclusive};

use super::rolling_buffer::RollingBuffer;
use crate::error::AppendError;
use crate::mem::QueueSummary;
use crate::rolling::FileNumber;
use crate::Record;

#[derive(Clone)]
struct RecordMeta {
    // Absolute byte offset at which the record payload starts, in the stream of
    // payloads ever appended to this queue. It is never rewritten when the head of
    // the queue gets truncated.
    start_offset: usize,
    // in a vec of RecordMeta, this field should be set only on the last record
    // which relate to that File.
    file_number: Option<FileNumber>,
    position: u64,
}

#[derive(Default)]
pub(crate) struct MemQueue {
    // Concatenated records still present in the queue. Logical byte index 0 in this
    // buffer corresponds to absolute offset `head_abs_offset`.
    concatenated_records: RollingBuffer,
    // Absolute offset of the first live byte of `concatenated_records`.
    head_abs_offset: usize,
    start_position: u64,
    record_metas: VecDeque<RecordMeta>,
}

impl MemQueue {
    pub fn with_next_position(next_position: u64) -> Self {
        MemQueue {
            concatenated_records: RollingBuffer::new(),
            head_abs_offset: 0,
            start_position: next_position,
            record_metas: VecDeque::new(),
        }
    }

    pub fn summary(&self) -> QueueSummary {
        QueueSummary {
            start: self.start_position(),
            end: self.last_position(),
            file_number: self.first_file_number(),
        }
    }

    pub fn is_empty(&self) -> bool {
        self.record_metas.is_empty()
    }

    pub(crate) fn first_file_number(&self) -> Option<u64> {
        let file_number: &FileNumber = self
            .record_metas
            .iter()
            .filter_map(|record_meta| record_meta.file_number.as_ref())
            .next()?;
        Some(file_number.file_number())
    }

    pub(crate) fn start_position(&self) -> u64 {
        self.start_position
    }

    /// Returns the position of the last record appended to the queue.
    pub fn last_position(&self) -> Option<u64> {
        self.next_position().checked_sub(1)
    }

    /// Returns the last record stored in the queue.
    pub fn last_record(&self) -> Option<Record<'_>> {
        let record = self.record_metas.back()?;
        let start = record.start_offset - self.head_abs_offset;
        Some(Record {
            position: record.position,
            payload: self.concatenated_records.get_range(start..),
        })
    }

    /// Returns what the next position should be.
    pub fn next_position(&self) -> u64 {
        self.record_metas
            .back()
            .map(|record| record.position + 1)
            .unwrap_or(self.start_position)
    }

    /// Appends a new record at a given position.
    /// Returns an error if the record was not added.
    ///
    /// AppendError if the record was strangely in the past or is too much in the future.
    pub fn append_record(
        &mut self,
        file_number: &FileNumber,
        target_position: u64,
        payload: &[u8],
    ) -> Result<(), AppendError> {
        let next_position = self.next_position();
        if target_position < next_position {
            return Err(AppendError::Past);
        }

        if self.start_position == 0u64 && self.record_metas.is_empty() {
            self.start_position = target_position;
        }

        let file_number = if let Some(record_meta) = self.record_metas.back_mut() {
            if record_meta.file_number.as_ref() == Some(file_number) {
                record_meta.file_number.take().unwrap()
            } else {
                file_number.clone()
            }
        } else {
            file_number.clone()
        };

        let record_meta = RecordMeta {
            start_offset: self.head_abs_offset + self.concatenated_records.len(),
            file_number: Some(file_number),
            position: target_position,
        };
        self.record_metas.push_back(record_meta);
        self.concatenated_records.extend(payload);
        Ok(())
    }

    /// Get the position of the record.
    ///
    /// Returns Ok(_) if the record was found, or Err(idx) with idx being the index just after
    /// where that element would have been if it existed.
    fn position_to_idx(&self, position: u64) -> Result<usize, usize> {
        let mut lo = 0usize;
        let mut hi = self.record_metas.len();
        while lo < hi {
            let mid = lo + (hi - lo) / 2;
            match self.record_metas[mid].position.cmp(&position) {
                std::cmp::Ordering::Less => lo = mid + 1,
                std::cmp::Ordering::Greater => hi = mid,
                std::cmp::Ordering::Equal => return Ok(mid),
            }
        }
        Err(lo)
    }

    pub fn range<R>(&self, range: R) -> impl Iterator<Item = Record<'_>> + '_
    where R: RangeBounds<u64> + 'static {
        let start_idx: usize = match range.start_bound() {
            Bound::Included(&start_from) => {
                // if pos is included, we can use position_to_idx result directly
                self.position_to_idx(start_from)
                    .unwrap_or_else(std::convert::identity)
            }
            Bound::Excluded(&start_from) => {
                // if pos is excluded, an Err can be used directly, but an Ok must be incremented
                // by one to skip the element matching exactly.
                self.position_to_idx(start_from)
                    .map(|idx| idx + 1)
                    .unwrap_or_else(std::convert::identity)
            }
            Bound::Unbounded => 0,
        };
        (start_idx..self.record_metas.len())
            .take_while(move |idx| range.contains(&self.record_metas[*idx].position))
            .map(move |idx| {
                let record = &self.record_metas[idx];
                let position = record.position;
                let start_offset = record.start_offset - self.head_abs_offset;
                let payload = if let Some(next_record_meta) = self.record_metas.get(idx + 1) {
                    let end_offset = next_record_meta.start_offset - self.head_abs_offset;
                    self.concatenated_records
                        .get_range(start_offset..end_offset)
                } else {
                    self.concatenated_records.get_range(start_offset..)
                };
                Record { position, payload }
            })
    }

    /// Removes all records coming before position, and including the record at "position".
    ///
    /// If truncating to a future position, make the queue go forward to that position.
    /// Return the number of record removed.
    pub fn truncate_head(&mut self, truncate_range: RangeToInclusive<u64>) -> usize {
        let truncate_up_to_pos = truncate_range.end;
        if self.start_position > truncate_up_to_pos {
            return 0;
        }
        if truncate_up_to_pos + 1 >= self.next_position() {
            self.start_position = truncate_up_to_pos + 1;
            self.concatenated_records.clear();
            self.head_abs_offset = 0;
            let record_count = self.record_metas.len();
            self.record_metas.clear();
            return record_count;
        }
        let first_record_to_keep = self
            .position_to_idx(truncate_up_to_pos + 1)
            .unwrap_or_else(std::convert::identity);

        // Absolute offsets are immutable, so evicting the prefix only requires moving
        // the head forward: no per-record rewrite, and VecDeque makes the eviction O(1).
        let new_head_abs_offset = self.record_metas[first_record_to_keep].start_offset;
        let bytes_to_drop = new_head_abs_offset - self.head_abs_offset;
        self.record_metas.drain(..first_record_to_keep);
        self.concatenated_records.truncate_head(..bytes_to_drop);
        self.head_abs_offset = new_head_abs_offset;
        self.start_position = truncate_up_to_pos + 1;
        first_record_to_keep
    }

    pub fn size(&self) -> usize {
        self.concatenated_records.len()
            + self.record_metas.len() * std::mem::size_of::<RecordMeta>()
    }

    pub fn capacity(&self) -> usize {
        self.concatenated_records.capacity()
            + self.record_metas.capacity() * std::mem::size_of::<RecordMeta>()
    }
}
