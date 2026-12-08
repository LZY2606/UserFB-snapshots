//! Event finalization primitives (from `vector-common`).

pub mod finalization;
pub mod finalizer;

/// Spawns a task inside the current tracing span.
pub fn spawn_in_current_span<T>(
    task: impl std::future::Future<Output = T> + Send + 'static,
) -> tokio::task::JoinHandle<T>
where
    T: Send + 'static,
{
    use tracing::Instrument as _;
    tokio::spawn(task.in_current_span())
}
