use std::borrow::Cow;
use std::ops::{Bound, RangeBounds, RangeTo};

/// Contiguous append-only byte buffer that can drop a prefix from the front.
///
/// Recovery rebuilds every retained record in order, so the payloads are stored
/// contiguously. Appends are therefore a single `memcpy`. Head truncation only
/// advances a logical `head` offset (O(1)); the freed prefix is reclaimed with a
/// compaction once it is at least as large as the live suffix, which makes the
/// total compaction work linear over the buffer's lifetime. Because the live bytes
/// always stay contiguous, `get_range` can always borrow instead of copying.
#[derive(Default)]
pub struct RollingBuffer {
    buffer: Vec<u8>,
    // Physical index, in `buffer`, of the first live byte.
    head: usize,
}

impl RollingBuffer {
    pub fn new() -> Self {
        RollingBuffer {
            buffer: Vec::new(),
            head: 0,
        }
    }

    /// Number of live bytes (logical length, excluding the truncated prefix).
    pub fn len(&self) -> usize {
        self.buffer.len() - self.head
    }

    pub fn capacity(&self) -> usize {
        // The whole allocation, including the not-yet-reclaimed prefix.
        self.buffer.capacity()
    }

    pub fn clear(&mut self) {
        self.buffer.clear();
        self.head = 0;
        self.buffer.shrink_to(0);
    }

    // Removes all of the data up to pos byte excluded (meaning pos is kept).
    pub fn truncate_head(&mut self, first_pos_to_keep: RangeTo<usize>) {
        let pos = first_pos_to_keep.end;
        debug_assert!(pos <= self.len());
        self.head += pos;
        if self.head == self.buffer.len() {
            // Everything was truncated: release the allocation outright.
            self.clear();
            return;
        }
        // Reclaim the prefix once the wasted space is at least as large as the
        // live suffix. Between two compactions the allocation never exceeds twice
        // the live size, and each moved byte is paid for by a previously truncated
        // byte, so the overall compaction cost is linear.
        if self.head >= self.len() {
            self.buffer.drain(..self.head);
            self.head = 0;
            // Only release grossly over-sized allocations, and with headroom, so a
            // steady-state queue does not oscillate between shrinking and regrowing.
            if self.buffer.capacity() > self.buffer.len() * 2 {
                self.buffer.shrink_to(self.buffer.len() * 3 / 2 + 1);
            }
        }
    }

    pub fn extend(&mut self, slice: &[u8]) {
        self.buffer.extend_from_slice(slice);
    }

    pub fn get_range(&self, bounds: impl RangeBounds<usize>) -> Cow<'_, [u8]> {
        let start = match bounds.start_bound() {
            Bound::Included(pos) => *pos,
            Bound::Excluded(pos) => pos + 1,
            Bound::Unbounded => 0,
        };

        let end = match bounds.end_bound() {
            Bound::Included(pos) => pos + 1,
            Bound::Excluded(pos) => *pos,
            Bound::Unbounded => self.len(),
        };

        debug_assert!(end <= self.len());
        Cow::Borrowed(&self.buffer[self.head + start..self.head + end])
    }
}
