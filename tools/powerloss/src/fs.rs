//! A file system that remembers which bytes have been made durable, so that a
//! power loss can be simulated afterwards by cutting every file back to its
//! last synced length.

use std::collections::HashMap;
use std::io::{Read, Result, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use raft_engine::env::{DefaultFileSystem, FileSystem, Handle, Permission, WriteExt};

type Inner = DefaultFileSystem;
type InnerHandle = <DefaultFileSystem as FileSystem>::Handle;
type InnerFile = <DefaultFileSystem as FileSystem>::Writer;

#[derive(Default)]
pub struct FileState {
    written: usize,
    synced: usize,
}

pub struct PowerLossFs {
    inner: Inner,
    files: Mutex<HashMap<PathBuf, Arc<Mutex<FileState>>>>,
    sync_latency: Duration,
}

impl PowerLossFs {
    pub fn new(sync_latency: Duration) -> Self {
        PowerLossFs {
            inner: DefaultFileSystem,
            files: Mutex::new(HashMap::new()),
            sync_latency,
        }
    }

    /// Durable length of every file this file system has touched.
    pub fn durable_lengths(&self) -> Vec<(PathBuf, usize)> {
        let files = self.files.lock().unwrap();
        let mut v: Vec<_> = files
            .iter()
            .map(|(p, s)| (p.clone(), s.lock().unwrap().synced))
            .collect();
        v.sort();
        v
    }

    fn state(&self, path: &Path, existing: bool) -> Arc<Mutex<FileState>> {
        let mut files = self.files.lock().unwrap();
        let len = if existing {
            std::fs::metadata(path).map(|m| m.len() as usize).unwrap_or(0)
        } else {
            0
        };
        files
            .entry(path.to_path_buf())
            .or_insert_with(|| {
                Arc::new(Mutex::new(FileState {
                    written: len,
                    synced: len,
                }))
            })
            .clone()
    }
}

/// Cuts every file back to its durable length.
pub fn power_loss(lengths: &[(PathBuf, usize)]) {
    for (p, len) in lengths {
        if let Ok(m) = std::fs::metadata(p) {
            if m.len() as usize > *len {
                let f = std::fs::OpenOptions::new().write(true).open(p).unwrap();
                f.set_len(*len as u64).unwrap();
                f.sync_all().unwrap();
            }
        }
    }
}

pub struct PlHandle {
    fd: Arc<InnerHandle>,
    st: Arc<Mutex<FileState>>,
    fs_syncs: Arc<AtomicU64>,
    latency: Duration,
}

impl Handle for PlHandle {
    fn truncate(&self, offset: usize) -> Result<()> {
        self.fd.truncate(offset)?;
        let mut st = self.st.lock().unwrap();
        st.written = st.written.min(offset);
        st.synced = st.synced.min(offset);
        Ok(())
    }

    fn file_size(&self) -> Result<usize> {
        self.fd.file_size()
    }

    fn sync(&self) -> Result<()> {
        let written = self.st.lock().unwrap().written;
        if !self.latency.is_zero() {
            std::thread::sleep(self.latency);
        }
        self.fd.sync()?;
        self.fs_syncs.fetch_add(1, Ordering::SeqCst);
        let mut st = self.st.lock().unwrap();
        st.synced = st.synced.max(written);
        Ok(())
    }
}

pub struct PlFile {
    inner: InnerFile,
    st: Arc<Mutex<FileState>>,
}

impl Write for PlFile {
    fn write(&mut self, buf: &[u8]) -> Result<usize> {
        let n = self.inner.write(buf)?;
        let pos = self.inner.stream_position()? as usize;
        let mut st = self.st.lock().unwrap();
        st.written = st.written.max(pos);
        Ok(n)
    }
    fn flush(&mut self) -> Result<()> {
        self.inner.flush()
    }
}

impl Read for PlFile {
    fn read(&mut self, buf: &mut [u8]) -> Result<usize> {
        self.inner.read(buf)
    }
}

impl Seek for PlFile {
    fn seek(&mut self, pos: SeekFrom) -> Result<u64> {
        self.inner.seek(pos)
    }
}

impl WriteExt for PlFile {
    fn truncate(&mut self, offset: usize) -> Result<()> {
        self.inner.truncate(offset)?;
        let mut st = self.st.lock().unwrap();
        st.written = st.written.min(offset);
        st.synced = st.synced.min(offset);
        Ok(())
    }
    fn allocate(&mut self, offset: usize, size: usize) -> Result<()> {
        self.inner.allocate(offset, size)
    }
}

pub struct SharedFs {
    pub fs: Arc<PowerLossFs>,
    syncs: Arc<AtomicU64>,
}

impl SharedFs {
    pub fn new(latency: Duration) -> Self {
        SharedFs {
            fs: Arc::new(PowerLossFs::new(latency)),
            syncs: Arc::new(AtomicU64::new(0)),
        }
    }
    pub fn sync_count(&self) -> u64 {
        self.syncs.load(Ordering::SeqCst)
    }
}

impl FileSystem for SharedFs {
    type Handle = PlHandle;
    type Reader = PlFile;
    type Writer = PlFile;

    fn create<P: AsRef<Path>>(&self, path: P) -> Result<Self::Handle> {
        let fd = self.fs.inner.create(path.as_ref())?;
        {
            let mut files = self.fs.files.lock().unwrap();
            files.insert(path.as_ref().to_path_buf(), Arc::new(Mutex::new(FileState::default())));
        }
        Ok(PlHandle {
            fd: Arc::new(fd),
            st: self.fs.state(path.as_ref(), false),
            fs_syncs: self.syncs.clone(),
            latency: self.fs.sync_latency,
        })
    }

    fn open<P: AsRef<Path>>(&self, path: P, perm: Permission) -> Result<Self::Handle> {
        let fd = self.fs.inner.open(path.as_ref(), perm)?;
        Ok(PlHandle {
            fd: Arc::new(fd),
            st: self.fs.state(path.as_ref(), true),
            fs_syncs: self.syncs.clone(),
            latency: self.fs.sync_latency,
        })
    }

    fn delete<P: AsRef<Path>>(&self, path: P) -> Result<()> {
        self.fs.files.lock().unwrap().remove(path.as_ref());
        self.fs.inner.delete(path)
    }

    fn rename<P: AsRef<Path>>(&self, src: P, dst: P) -> Result<()> {
        self.fs.inner.rename(src.as_ref(), dst.as_ref())?;
        let mut files = self.fs.files.lock().unwrap();
        if let Some(s) = files.remove(src.as_ref()) {
            files.insert(dst.as_ref().to_path_buf(), s);
        }
        Ok(())
    }

    fn new_reader(&self, h: Arc<Self::Handle>) -> Result<Self::Reader> {
        Ok(PlFile {
            inner: self.fs.inner.new_reader(h.fd.clone())?,
            st: h.st.clone(),
        })
    }

    fn new_writer(&self, h: Arc<Self::Handle>) -> Result<Self::Writer> {
        Ok(PlFile {
            inner: self.fs.inner.new_writer(h.fd.clone())?,
            st: h.st.clone(),
        })
    }
}
