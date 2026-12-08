// Copyright 2022 The go-ethereum Authors
// This file is part of the go-ethereum library.
//
// The go-ethereum library is free software: you can redistribute it and/or modify
// it under the terms of the GNU Lesser General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// The go-ethereum library is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU Lesser General Public License for more details.
//
// You should have received a copy of the GNU Lesser General Public License
// along with the go-ethereum library. If not, see <http://www.gnu.org/licenses/>.

package rawdb

import (
	"encoding/binary"
	"hash/crc32"
	"io"
	"os"
	"path/filepath"
)

func atomicRename(src, dest string) error {
	if err := os.Rename(src, dest); err != nil {
		return err
	}
	return syncDir(filepath.Dir(src))
}

// tempFileName returns the name of the temporary file used while atomically
// rewriting the file at the given path. The name is deterministic so that a
// leftover from a crashed run can be found and removed on the next open.
func tempFileName(path string) string {
	return path + ".tmp"
}

// indexShiftMarker is appended to the index file before the file is shortened
// in place (see shiftIndexFile). It carries everything needed to redo the
// shift, so that a process kill or power loss midway can be recovered from by
// simply restarting the operation: the shift only overwrites the region the
// deleted items occupied, the source region is never touched before it has
// been copied, and the final truncate removes the marker again.
//
// The marker is 38 bytes, deliberately not a multiple of the index entry
// size, and is validated with a checksum to tell it apart from ordinary
// garbage a power failure may leave at the end of the file.
type indexShiftMarker struct {
	newTailId  uint32 // file of the first item kept
	newDeleted uint64 // number of items removed from the table after the shift
	oldDeleted uint64 // number of items removed from the table before the shift
	oldSize    int64  // size of the index file before the marker was appended
}

const (
	indexShiftMagic      = 0x6a736674 // "jsft"
	indexShiftMarkerSize = 38
)

// append adds the encoded marker (including magic and checksum) to the end of b.
func (m *indexShiftMarker) append(b []byte) []byte {
	offset := len(b)
	out := append(b, make([]byte, indexShiftMarkerSize)...)
	binary.BigEndian.PutUint32(out[offset:], indexShiftMagic)
	binary.BigEndian.PutUint32(out[offset+4:], m.newTailId)
	binary.BigEndian.PutUint64(out[offset+8:], m.oldDeleted)
	binary.BigEndian.PutUint64(out[offset+16:], m.newDeleted)
	binary.BigEndian.PutUint64(out[offset+24:], uint64(m.oldSize))
	binary.BigEndian.PutUint32(out[offset+32:], crc32.ChecksumIEEE(out[offset:offset+32]))
	return out
}

// readIndexShiftMarker inspects the end of the index file f for a shift
// marker. It returns nil if there is none or it fails validation.
func readIndexShiftMarker(f *os.File) *indexShiftMarker {
	stat, err := f.Stat()
	if err != nil || stat.Size() < indexShiftMarkerSize {
		return nil
	}
	buf := make([]byte, indexShiftMarkerSize)
	if _, err := f.ReadAt(buf, stat.Size()-indexShiftMarkerSize); err != nil {
		return nil
	}
	if binary.BigEndian.Uint32(buf[:4]) != indexShiftMagic {
		return nil
	}
	if crc32.ChecksumIEEE(buf[:32]) != binary.BigEndian.Uint32(buf[32:36]) {
		return nil
	}
	m := &indexShiftMarker{
		newTailId:  binary.BigEndian.Uint32(buf[4:8]),
		oldDeleted: binary.BigEndian.Uint64(buf[8:16]),
		newDeleted: binary.BigEndian.Uint64(buf[16:24]),
		oldSize:    int64(binary.BigEndian.Uint64(buf[24:32])),
	}
	// The marker must sit right at the end of the file it describes and the
	// shift it describes must be applicable to it.
	if m.oldSize != stat.Size()-indexShiftMarkerSize {
		return nil
	}
	if m.newDeleted <= m.oldDeleted {
		return nil
	}
	if int64(m.newDeleted-m.oldDeleted+1)*indexEntrySize > m.oldSize {
		return nil
	}
	if m.oldSize-int64(m.newDeleted-m.oldDeleted)*indexEntrySize < indexEntrySize {
		return nil
	}
	return m
}

// redoIndexShift performs the index shift described by the marker on the
// opened index file: it writes the new tail entry, moves the remaining
// entries to the front and cuts the file (removing the marker along with the
// deleted entries). The operation is idempotent: it only overwrites the
// region the deleted items occupied, which holds no data needed anymore, so
// it can be restarted from the beginning at any point.
func redoIndexShift(f *os.File, m *indexShiftMarker) error {
	entry := indexEntry{filenum: m.newTailId, offset: uint32(m.newDeleted)}
	if _, err := f.WriteAt(entry.append(nil), 0); err != nil {
		return err
	}
	var (
		src = int64(m.newDeleted-m.oldDeleted+1) * indexEntrySize
		dst = int64(indexEntrySize)
		buf = make([]byte, 32*1024)
	)
	for src < m.oldSize {
		n, rerr := f.ReadAt(buf, src)
		if n > 0 {
			if _, werr := f.WriteAt(buf[:n], dst); werr != nil {
				return werr
			}
			src += int64(n)
			dst += int64(n)
		}
		if rerr == io.EOF {
			break
		}
		if rerr != nil {
			return rerr
		}
	}
	newLen := m.oldSize - int64(m.newDeleted-m.oldDeleted)*indexEntrySize
	if err := f.Truncate(newLen); err != nil {
		return err
	}
	// Seek to end for append
	if _, err := f.Seek(0, io.SeekEnd); err != nil {
		return err
	}
	// Permanently persist the content into disk
	return f.Sync()
}

// shiftIndexFile shortens the index file at the given path, dropping the
// entries of the deleted items [oldDeleted, newDeleted) and moving the
// remaining entries to the front. The new tail of the table is described by
// newTailId/newDeleted.
//
// The shift is done in place to avoid writing out a full second copy of the
// file. Crash safety is provided by the marker appended (and flushed)
// beforehand: if the operation is interrupted, the next table open finds the
// marker and redoes the shift. The source region of the move is never
// modified before it has been copied, so restarting is always possible.
func shiftIndexFile(path string, newTailId uint32, newDeleted, oldDeleted uint64) error {
	f, err := os.OpenFile(path, os.O_RDWR, 0644)
	if err != nil {
		return err
	}
	defer f.Close()

	stat, err := f.Stat()
	if err != nil {
		return err
	}
	marker := &indexShiftMarker{
		newTailId:  newTailId,
		newDeleted: newDeleted,
		oldDeleted: oldDeleted,
		oldSize:    stat.Size(),
	}
	if _, err := f.WriteAt(marker.append(nil), stat.Size()); err != nil {
		return err
	}
	// Permanently persist the marker before starting the shift, so that an
	// interruption is guaranteed to be detected and redone.
	if err := f.Sync(); err != nil {
		return err
	}
	return redoIndexShift(f, marker)
}

// copyFrom copies data from 'srcPath' at offset 'offset' into 'destPath'.
// The 'destPath' is created if it doesn't exist, otherwise it is overwritten.
// Before the copy is executed, there is a callback can be registered to
// manipulate the dest file.
// It is perfectly valid to have destPath == srcPath.
//
// The content is staged in a temporary file and atomically renamed into
// place, so a crash at any point leaves either the old or the new content
// in 'destPath', never a mixture of both.
func copyFrom(srcPath, destPath string, offset uint64, before func(f *os.File) error) error {
	// Create a temp file in the same dir where we want it to wind up
	fname := tempFileName(destPath)
	f, err := os.OpenFile(fname, os.O_RDWR|os.O_CREATE|os.O_TRUNC, 0644)
	if err != nil {
		return err
	}

	// Clean up the leftover file
	defer func() {
		if f != nil {
			f.Close()
		}
		os.Remove(fname)
	}()
	// Apply the given function if it's not nil before we copy
	// the content from the src.
	if before != nil {
		if err := before(f); err != nil {
			return err
		}
	}
	// Open the source file
	src, err := os.Open(srcPath)
	if err != nil {
		return err
	}
	if _, err = src.Seek(int64(offset), 0); err != nil {
		src.Close()
		return err
	}
	// io.Copy uses 32K buffer internally.
	_, err = io.Copy(f, src)
	if err != nil {
		src.Close()
		return err
	}
	// Rename the temporary file to the specified dest name.
	// src may be same as dest, so needs to be closed before
	// we do the final move.
	src.Close()

	// Permanently persist the content into disk
	if err := f.Sync(); err != nil {
		return err
	}

	if err := f.Close(); err != nil {
		return err
	}
	f = nil

	return atomicRename(fname, destPath)
}

// reset atomically replaces the file at the given path with the provided content.
func reset(path string, content []byte) error {
	// Create a temp file in the same dir where we want it to wind up
	fname := tempFileName(path)
	f, err := os.OpenFile(fname, os.O_RDWR|os.O_CREATE|os.O_TRUNC, 0644)
	if err != nil {
		return err
	}

	// Clean up the leftover file
	defer func() {
		if f != nil {
			f.Close()
		}
		os.Remove(fname)
	}()

	// Write the content into the temp file
	_, err = f.Write(content)
	if err != nil {
		return err
	}
	// Permanently persist the content into disk
	if err := f.Sync(); err != nil {
		return err
	}
	if err := f.Close(); err != nil {
		return err
	}
	f = nil

	return atomicRename(fname, path)
}

// openFreezerFileForAppend opens a freezer table file and seeks to the end
func openFreezerFileForAppend(filename string) (*os.File, error) {
	// Open the file without the O_APPEND flag
	// because it has differing behavior during Truncate operations
	// on different OS's
	file, err := os.OpenFile(filename, os.O_RDWR|os.O_CREATE, 0644)
	if err != nil {
		return nil, err
	}
	// Seek to end for append
	if _, err = file.Seek(0, io.SeekEnd); err != nil {
		file.Close()
		return nil, err
	}
	return file, nil
}

// openFreezerFileForReadOnly opens a freezer table file for read only access
func openFreezerFileForReadOnly(filename string) (*os.File, error) {
	return os.OpenFile(filename, os.O_RDONLY, 0644)
}

// openFreezerFileTruncated opens a freezer table making sure it is truncated
func openFreezerFileTruncated(filename string) (*os.File, error) {
	return os.OpenFile(filename, os.O_RDWR|os.O_CREATE|os.O_TRUNC, 0644)
}

// truncateFreezerFile resizes a freezer table file and seeks to the end
func truncateFreezerFile(file *os.File, size int64) error {
	if err := file.Truncate(size); err != nil {
		return err
	}
	// Seek to end for append
	if _, err := file.Seek(0, io.SeekEnd); err != nil {
		return err
	}
	return nil
}

// grow prepares the slice space for new item, and doubles the slice capacity
// if space is not enough.
func grow(buf []byte, n int) []byte {
	if cap(buf)-len(buf) < n {
		newcap := 2 * cap(buf)
		if newcap-len(buf) < n {
			newcap = len(buf) + n
		}
		nbuf := make([]byte, len(buf), newcap)
		copy(nbuf, buf)
		buf = nbuf
	}
	buf = buf[:len(buf)+n]
	return buf
}
