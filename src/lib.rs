//! Standalone copy of Vector's `disk_v2` buffer (from `lib/vector-buffers`), with the
//! event-finalization primitives it depends on.

#![allow(async_fn_in_trait)]
#![allow(dead_code)]

#[macro_use]
extern crate tracing;

pub mod buffer_usage_data;
pub mod encoding;
mod internal_events;
pub mod topology;
pub mod variants;
pub mod vcommon;

pub use buffer_usage_data::BufferUsageHandle;
pub use variants::disk_v2::DiskBufferUsageSnapshot;

use std::fmt::Debug;

use encoding::Encodable;
use vcommon::finalization::{AddBatchNotifier, Finalizable, GroupedFinalizable};

pub trait InMemoryBufferable:
    AddBatchNotifier + Finalizable + EventCount + Debug + Send + Sync + Unpin + Sized + 'static
{
}

impl<T> InMemoryBufferable for T where
    T: AddBatchNotifier + Finalizable + EventCount + Debug + Send + Sync + Unpin + Sized + 'static
{
}

pub trait Bufferable: InMemoryBufferable + Encodable + GroupedFinalizable {
    fn filter_unencodable(self) -> Option<Self> {
        if self.event_count() > 0 {
            Some(self)
        } else {
            None
        }
    }

    fn is_fully_encodable(&self) -> bool {
        true
    }
}

pub trait EventCount {
    fn event_count(&self) -> usize;
}

impl<T> EventCount for Vec<T>
where
    T: EventCount,
{
    fn event_count(&self) -> usize {
        self.iter().map(EventCount::event_count).sum()
    }
}

impl<T> EventCount for &T
where
    T: EventCount,
{
    fn event_count(&self) -> usize {
        (*self).event_count()
    }
}
