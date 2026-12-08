// Copyright 2015 The etcd Authors
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

package wal

import (
	"bytes"
	"errors"
	"io"
	"os"
	"path/filepath"

	"etcdwal/internal/zap"

	"etcdwal/fileutil"
	"etcdwal/wal/walpb"
)

// Repair tries to repair ErrUnexpectedEOF in the
// last wal file by truncating.
func Repair(lg *zap.Logger, dirpath string) bool {
	if lg == nil {
		lg = zap.NewNop()
	}
	f, err := openLast(lg, dirpath)
	if err != nil {
		return false
	}
	defer f.Close()

	lg.Info("repairing", zap.String("path", f.Name()))

	rec := &walpb.Record{}
	decoder := NewDecoder(fileutil.NewFileReader(f.File))
	for {
		lastOffset := decoder.LastOffset()
		err := decoder.Decode(rec)
		switch {
		case err == nil:
			// update crc of the decoder when necessary
			if rec.GetType() == CrcType {
				crc := decoder.LastCRC()
				// current crc of decoder must match the crc of the record.
				// do no need to match 0 crc, since the decoder is a new one at this case.
				if crc != 0 && rec.Validate(crc) != nil {
					return false
				}
				decoder.UpdateCRC(rec.GetCrc())
			}
			continue

		case errors.Is(err, io.EOF):
			lg.Info("repaired", zap.String("path", f.Name()), zap.Error(io.EOF))
			return true

		case errors.Is(err, io.ErrUnexpectedEOF):
			brokenName := f.Name() + ".broken"
			if berr := backupFile(brokenName, f); berr != nil {
				lg.Warn("failed to backup file", zap.String("from", f.Name()), zap.String("to", brokenName), zap.Error(berr))
				return false
			}

			if err = f.Truncate(lastOffset); err != nil {
				lg.Warn("failed to truncate", zap.String("path", f.Name()), zap.Error(err))
				return false
			}

			// The truncation does not need to be synced here: any later
			// Save syncs the file before its entries are acknowledged, and
			// if power is lost before that, the torn tail simply reappears
			// and gets repaired again on the next boot. No acknowledged
			// data can be lost either way.
			lg.Info("repaired", zap.String("path", f.Name()), zap.Error(io.ErrUnexpectedEOF))
			return true

		default:
			lg.Warn("failed to repair", zap.String("path", f.Name()), zap.Error(err))
			return false
		}
	}
}

// openLast opens the last wal file for read and write.
func openLast(lg *zap.Logger, dirpath string) (*fileutil.LockedFile, error) {
	names, err := readWALNames(lg, dirpath)
	if err != nil {
		return nil, err
	}
	last := filepath.Join(dirpath, names[len(names)-1])
	return fileutil.LockFile(last, os.O_RDWR, fileutil.PrivateFileMode)
}

// backupFile saves a copy of f at brokenName before f gets truncated during
// repair. It prefers a copy-on-write clone, which is instant regardless of
// the file size, and falls back to copying the non-zero blocks into a sparse
// file. Either way every non-zero byte of f can be found at the same offset
// in brokenName.
func backupFile(brokenName string, f *fileutil.LockedFile) error {
	if err := cloneFile(f.Name(), brokenName); err == nil {
		return nil
	}
	bf, err := createNewWALFile[*os.File](brokenName, true)
	if err != nil {
		return err
	}
	defer bf.Close()
	return backupNonZero(bf, f.File)
}

// backupBlockSize is the granularity at which backupNonZero detects and
// writes non-zero data.
const backupBlockSize = 32 * 1024

// backupNonZero copies src into dst as a sparse file: only blocks containing
// non-zero bytes are written, each at its original offset, and dst is
// truncated to the source size. Every non-zero byte of src can therefore be
// found at the same offset in dst, while the zero-filled preallocated tail
// of a WAL segment costs no IO.
func backupNonZero(dst, src *os.File) error {
	fi, err := src.Stat()
	if err != nil {
		return err
	}
	size := fi.Size()

	buf := make([]byte, 1<<20)
	zero := make([]byte, backupBlockSize)
	off := int64(0)
	for off < size {
		n, rerr := src.ReadAt(buf, off)
		chunk := buf[:n]
		for len(chunk) > 0 {
			b := chunk
			if len(b) > backupBlockSize {
				b = b[:backupBlockSize]
			}
			if !bytes.Equal(b, zero[:len(b)]) {
				if _, werr := dst.WriteAt(b, off); werr != nil {
					return werr
				}
			}
			off += int64(len(b))
			chunk = chunk[len(b):]
		}
		if rerr != nil {
			if errors.Is(rerr, io.EOF) {
				break
			}
			return rerr
		}
	}
	return dst.Truncate(size)
}
