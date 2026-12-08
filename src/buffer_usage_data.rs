use std::sync::{
    Arc,
    atomic::{AtomicU64, Ordering},
};

#[derive(Debug, Default)]
struct Category {
    events: AtomicU64,
    bytes: AtomicU64,
}

impl Category {
    fn increment(&self, count: u64, byte_size: u64) {
        self.events.fetch_add(count, Ordering::Relaxed);
        self.bytes.fetch_add(byte_size, Ordering::Relaxed);
    }

    fn get(&self) -> (u64, u64) {
        (
            self.events.load(Ordering::Relaxed),
            self.bytes.load(Ordering::Relaxed),
        )
    }
}

#[derive(Debug, Default)]
struct BufferUsageData {
    received: Category,
    sent: Category,
    dropped: Category,
    dropped_intentional: Category,
    max_bytes: AtomicU64,
}

/// Point-in-time view of buffer usage counters.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct BufferUsageCounters {
    pub received: (u64, u64),
    pub sent: (u64, u64),
    pub dropped: (u64, u64),
    pub dropped_intentional: (u64, u64),
    pub max_bytes: u64,
}

/// Handle to buffer usage counters for a buffer.
#[derive(Clone, Debug, Default)]
pub struct BufferUsageHandle {
    state: Arc<BufferUsageData>,
}

impl BufferUsageHandle {
    pub fn noop() -> Self {
        Self::default()
    }

    pub fn counters(&self) -> BufferUsageCounters {
        BufferUsageCounters {
            received: self.state.received.get(),
            sent: self.state.sent.get(),
            dropped: self.state.dropped.get(),
            dropped_intentional: self.state.dropped_intentional.get(),
            max_bytes: self.state.max_bytes.load(Ordering::Relaxed),
        }
    }

    pub fn set_buffer_limits(&self, max_bytes: Option<u64>, _max_events: Option<usize>) {
        self.state
            .max_bytes
            .store(max_bytes.unwrap_or(0), Ordering::Relaxed);
    }

    pub fn increment_received_event_count_and_byte_size(&self, count: u64, byte_size: u64) {
        self.state.received.increment(count, byte_size);
    }

    pub fn increment_sent_event_count_and_byte_size(&self, count: u64, byte_size: u64) {
        self.state.sent.increment(count, byte_size);
    }

    pub fn increment_dropped_event_count_and_byte_size(
        &self,
        count: u64,
        byte_size: u64,
        intentional: bool,
    ) {
        if intentional {
            self.state.dropped_intentional.increment(count, byte_size);
        } else {
            self.state.dropped.increment(count, byte_size);
        }
    }
}
