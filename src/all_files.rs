use std::io::{self, Read, Seek};

use crate::{Cabinet, FileEntry, FolderEntry, folder::FolderReader};

/// A reader for one file yielded by [`AllFiles`].
///
/// The underlying [`FolderReader`] is positioned at the start of the file's
/// range within its folder's decompressed stream before this reader is
/// returned, and reads are limited to the file's declared size.
pub struct SingleFileReader<'a, 'b, R>
where
    R: Read + Seek + 'a,
{
    parent: &'b mut FileReaderState<'a, R>,
}

impl<'a, 'b, R> Read for SingleFileReader<'a, 'b, R>
where
    R: Read + Seek + 'a,
{
    fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
        // Errors encountered while opening/seeking the folder are deferred
        // until the entry's bytes are read, since `AllFiles::next_file`
        // returns `Option` and cannot itself report an `io::Error`.
        if let Some((kind, message)) = &self.parent.pending_error {
            return Err(io::Error::new(*kind, message.clone()));
        }
        let Some(folder_reader) = self.parent.folder_reader.as_mut() else {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "folder reader is unavailable",
            ));
        };
        let limlen = buf.len().min(self.parent.remain as usize);
        if limlen == 0 {
            return Ok(0);
        }
        let lim_buf = &mut buf[0..limlen];
        match folder_reader.read(lim_buf) {
            Ok(n) => {
                self.parent.remain -= n as u64;
                Ok(n)
            }
            Err(e) => Err(e),
        }
    }
}

/// The sequential extraction iterator returned by
/// [`Cabinet::all_files`](crate::Cabinet::all_files).
pub struct AllFiles<'a, R> {
    pub(crate) cabinet: &'a Cabinet<R>,
    pub(crate) folders: Vec<FolderEntry>,
    pub(crate) folder_index: usize,
    pub(crate) files_stack: Vec<FileEntry>,
    pub(crate) reader_state: Option<FileReaderState<'a, R>>,
}

pub(crate) struct FileReaderState<'a, R> {
    pub(crate) folder_reader: Option<FolderReader<'a, R>>,
    pub(crate) remain: u64,
    /// A sticky error from folder construction or seeking, reported by the
    /// [`SingleFileReader`] on its reads.
    pub(crate) pending_error: Option<(io::ErrorKind, String)>,
}

/// this is the struct created by [`Cabinet::all_files`]
impl<'a, R> AllFiles<'a, R>
where
    R: Read + Seek + 'a,
{
    pub fn next_file<'b>(
        &'b mut self,
    ) -> Option<(FileEntry, SingleFileReader<'a, 'b, R>)> {
        if self.files_stack.is_empty() {
            // Advance to the next folder that contains file entries.
            while self.folder_index < self.folders.len() {
                let folder = self.folders[self.folder_index].clone();
                self.folder_index += 1;
                if folder.files.is_empty() {
                    continue;
                }

                // Build the folder reader (which validates the block plan and
                // file ranges) before moving the file list out of `folder`.
                let cabinet_len = self.cabinet.inner.input_len;
                let data_reserve_size = self.cabinet.inner.data_reserve_size;
                let state = match FolderReader::new(
                    self.cabinet,
                    &folder,
                    data_reserve_size,
                    cabinet_len,
                ) {
                    Ok(folder_reader) => FileReaderState {
                        folder_reader: Some(folder_reader),
                        remain: 0,
                        pending_error: None,
                    },
                    Err(error) => FileReaderState {
                        folder_reader: None,
                        remain: 0,
                        pending_error: Some((error.kind(), error.to_string())),
                    },
                };
                self.reader_state = Some(state);

                // Pop from the end of a reversed, offset-sorted stack so that
                // entries are offered in increasing offset order.  Each entry
                // is then seeked to explicitly below, so this order is only a
                // convenience and correctness does not depend on it.
                let mut files_stack = folder.files;
                files_stack.sort_by_key(|f| f.uncompressed_offset);
                files_stack.reverse();
                self.files_stack = files_stack;
                break;
            }
            if self.files_stack.is_empty() {
                return None;
            }
        }

        let file_entry = self.files_stack.pop()?;
        let state = self.reader_state.as_mut()?;
        state.remain = file_entry.uncompressed_size() as u64;
        if state.pending_error.is_none()
            && let Some(folder_reader) = state.folder_reader.as_mut()
            && let Err(error) = folder_reader.seek_to_uncompressed_offset(
                file_entry.uncompressed_offset as u64,
            )
        {
            state.pending_error = Some((error.kind(), error.to_string()));
        }
        Some((file_entry, SingleFileReader { parent: state }))
    }
}
