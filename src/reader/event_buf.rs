//! Persistent storage used when reading from a streaming source (any
//! [`BufRead`](std::io::BufRead) or its asynchronous counterpart).
//!
//! When an event is assembled from the windows returned by a buffered reader,
//! it can span several windows. The bytes of the event that is currently being
//! assembled are stored in the user-provided buffer, while the bytes of
//! windows that were consumed before the end of the event was found are stored
//! here.
//!
//! Keeping that storage in the [`Reader`](super::Reader) instead of in a local
//! variable has two consequences:
//! - the allocation is reused between events, so a stream that arrives in
//!   small pieces does not allocate a new staging buffer for every event;
//! - the buffer is always empty between two events, because each event is
//!   fully assembled before the next read call starts. This is the invariant
//!   that streaming and slice readers rely on to produce identical events.

/// Staging buffer for bytes of an event that span more than one window of the
/// underlying buffered reader.
#[derive(Clone, Debug, Default)]
pub(crate) struct EventBuf {
    /// Bytes of the not-yet-finished event, consumed from previous windows.
    pending: Vec<u8>,
}

impl EventBuf {
    /// Appends a full window to the staging buffer while the end of the event
    /// has not been found yet.
    #[inline]
    pub(super) fn push(&mut self, window: &[u8]) {
        self.pending.extend_from_slice(window);
    }

    /// Moves all staged bytes into `event`, retaining the staging capacity.
    #[inline]
    pub(super) fn drain_into(&mut self, event: &mut Vec<u8>) {
        event.extend_from_slice(&self.pending);
        self.pending.clear();
    }

    /// Returns the staged bytes, used when a parser needs the history of the
    /// current event to recognize sequences split across windows.
    #[inline]
    pub(super) fn pending(&self) -> &[u8] {
        &self.pending
    }

    /// Drops all staged bytes. Used when reading an event ends with an error,
    /// so the next read starts from an empty staging buffer.
    #[inline]
    pub(super) fn clear(&mut self) {
        self.pending.clear();
    }
}
