/*
 * SPDX-FileCopyrightText: © 2017-2025 Istari Digital, Inc.
 * SPDX-License-Identifier: Apache-2.0
 */

package badger

import (
	"encoding/binary"
	"fmt"
	"hash/crc32"
	"os"
	"path/filepath"
	"strconv"
	"strings"

	"github.com/dgraph-io/badger/v4/y"
	"github.com/dgraph-io/ristretto/v2/z"
)

const vlogFileExt = ".vlog"

// This file implements the open-time log integrity check.
//
// A log file (a memtable WAL, *.mem, or the currently writable value log,
// *.vlog) is an append-only stream of framed records:
//
//	header(meta, userMeta, klen varint, vlen varint, expiresAt varint)
//	key | value | crc32-Castagnoli(header+key+value)
//
// A crash (kill -9, torn write) can only leave the stream truncated at its
// tail: the last record may be half-written or followed by the preallocated
// zero fill. Recovery must accept that and discard the incomplete transaction.
//
// Actual media damage (a flipped byte, a lost page, a corrupted length field)
// can instead leave a damaged record in the MIDDLE of the stream with intact,
// checksum-valid records -- and for the WAL, complete later transactions --
// after it. Truncating such a file would drop already acknowledged data, so
// Open must reject the directory with ErrLogCorrupt and leave every file
// untouched for manual repair.
//
// The scanner below is deliberately bounds-checked and allocation-light: it
// never slices on attacker-controlled lengths without checking against the
// mapped file size, and it never performs a heavyweight decode at every byte
// of a multi-megabyte zero tail.

// logRec is a decoded record frame. The key/value slices alias the scanned
// byte buffer and are only valid for the duration of the scan.
type logRec struct {
	pos      int
	hlen     int
	frameLen int // hlen + len(key) + len(value) + crc32.Size
	meta     byte
	key      []byte
	val      []byte
}

// readUvarintBounded decodes a unsigned varint at data[pos:]. It returns the
// value, the number of bytes consumed and false if the varint runs past the
// buffer or overflows uint64.
func readUvarintBounded(data []byte, pos int) (uint64, int, bool) {
	var x uint64
	var shift uint
	for i := 0; i < binary.MaxVarintLen64; i++ {
		if pos+i >= len(data) {
			return 0, 0, false
		}
		c := data[pos+i]
		if c < 0x80 {
			// The 10th byte of a uint64 varint may only carry the single
			// remaining bit.
			if i == 9 && c > 1 {
				return 0, 0, false
			}
			return x | uint64(c)<<shift, i + 1, true
		}
		x |= uint64(c&0x7f) << shift
		shift += 7
	}
	return 0, 0, false
}

// inspectRecord parses the framing at data[pos] without verifying the
// checksum. It returns ok=false when the header is malformed, the key length
// is implausible, or the declared frame does not fit inside data. On success
// the returned logRec's key/value slices alias data.
func inspectRecord(data []byte, pos int) (logRec, bool) {
	if pos < 0 || pos+2 > len(data) {
		return logRec{}, false
	}
	r := logRec{pos: pos, meta: data[pos]}
	// userMeta is data[pos+1]; it is not needed for the integrity decision.
	p := pos + 2

	klen, n, ok := readUvarintBounded(data, p)
	if !ok {
		return r, false
	}
	p += n
	vlen, n, ok := readUvarintBounded(data, p)
	if !ok {
		return r, false
	}
	p += n
	if _, en, eok := readUvarintBounded(data, p); !eok { // expiresAt
		return r, false
	} else {
		p += en
	}

	r.hlen = p - pos
	// Key lengths are bounded to uint16 by the encoder/decoder contract (see
	// safeRead.Entry). Reject anything larger before doing length arithmetic.
	if klen > 1<<16 {
		return r, false
	}
	r.frameLen = r.hlen + int(klen) + int(vlen) + crc32.Size
	// Guard against integer overflow and frames running past the buffer.
	if r.frameLen < r.hlen || r.pos+r.frameLen > len(data) {
		return r, false
	}
	kvEnd := p + int(klen) + int(vlen)
	r.key = data[p : p+int(klen)]
	r.val = data[p+int(klen) : kvEnd]
	return r, true
}

// crcOK reports whether the record's stored CRC matches the frame contents.
func (r logRec) crcOK(data []byte) bool {
	crcStart := r.pos
	crcEnd := r.pos + r.frameLen - crc32.Size
	if crcEnd < crcStart || crcEnd+crc32.Size > len(data) {
		return false
	}
	want := binary.BigEndian.Uint32(data[crcEnd:])
	got := crc32.Update(0, y.CastagnoliCrcTable, data[crcStart:crcEnd])
	return got == want
}

// findNextValidRecord scans forward for the first offset at which a complete,
// checksum-valid record starts. It is the resync path used after framing is
// lost (corrupted length field, zeroed/lost page). The preallocated zero tail
// of a log can be hundreds of megabytes, so all-zero runs are skipped a word
// at a time; full frame/CRC checks only run around nonzero clusters. A real
// record header always has a nonzero klen varint first byte at start+2, so
// testing the offsets within two bytes of each cluster's first nonzero byte
// cannot miss a valid record start.
func findNextValidRecord(data []byte, from int) int {
	q := from
	for q < len(data) {
		// Skip runs of zero bytes in 8-byte chunks.
		for q+8 <= len(data) && binary.LittleEndian.Uint64(data[q:q+8]) == 0 {
			q += 8
		}
		// Finish the zero run byte by byte.
		for q < len(data) && data[q] == 0 {
			q++
		}
		if q >= len(data) {
			return -1
		}
		// q is the first nonzero byte of the next nonzero cluster. The
		// earliest nonzero byte of a record header is its klen byte at
		// start+2, so a candidate start is q-2, q-1 or q.
		for _, c := range [3]int{q - 2, q - 1, q} {
			if c < from || c < 0 || c >= len(data) {
				continue
			}
			if r, ok := inspectRecord(data, c); ok && r.crcOK(data) {
				return c
			}
		}
		q++
	}
	return -1
}

// scanLogForCorruption walks a log's record stream and decides whether the
// file holds damage followed by intact records.
//
// For a value log (isWAL=false) every checksum-valid record after the first
// damaged point counts as an intact record: the active vlog is a flat stream
// of values (transaction markers are stripped before writing).
//
// For a WAL (isWAL=true) records are grouped into transactions by bitTxn
// entries followed by a bitFinTxn commit marker. Damage inside the final,
// still-open transaction is a torn tail: that transaction can never be
// replayed atomically and is discarded whole. Damage followed by a *later,
// fully committed* transaction proves the stream continued past the damage,
// which is the ErrLogCorrupt condition.
//
// It returns (true, detail) when Open must reject the directory. The scan is
// read-only and safe to run on a memory-mapped file or a byte slice.
func scanLogForCorruption(data []byte, isWAL bool) (bool, string) {
	pos := vlogHeaderSize

	var (
		damaged        bool
		badPos         int
		txnTs          uint64 // ts of the transaction group currently tracked
		damagedGroupTs uint64 // ts of the group containing the first bad WAL record
	)

	for pos < len(data) {
		r, ok := inspectRecord(data, pos)
		if ok && r.crcOK(data) {
			// A fully intact record.
			if damaged {
				if !isWAL {
					return true, fmt.Sprintf("intact value-log record at offset %d after damaged record at offset %d",
						r.pos, badPos)
				}

				switch {
				case r.meta&bitFinTxn != 0:
					finTs, ferr := strconv.ParseUint(string(r.val), 10, 64)
					switch {
					case ferr == nil && txnTs != 0 && finTs == txnTs &&
						damagedGroupTs != 0 && finTs == damagedGroupTs:
						// Commit marker of the very transaction that contains
						// the damaged member. This is the torn last transaction:
						// recovery drops it and truncates at the previous commit.
						damagedGroupTs = 0
						txnTs = 0
					case ferr == nil && txnTs != 0 && finTs == txnTs:
						// A complete transaction whose records resynced cleanly
						// after the damage: acknowledged data follows the damage.
						return true, fmt.Sprintf("intact committed transaction ts=%d at offset %d after damaged record at offset %d",
							finTs, r.pos, badPos)
					default:
						// A commit marker reachable after resync that does not
						// close the damaged group is itself intact later evidence.
						return true, fmt.Sprintf("intact transaction commit ts=%v at offset %d after damaged record at offset %d",
							r.val, r.pos, badPos)
					}
				case r.meta&bitTxn != 0:
					ts := y.ParseTs(r.key)
					if txnTs == 0 {
						txnTs = ts
					}
				default:
					// A non-transaction record in a WAL after damage is also
					// intact evidence that the stream continued.
					return true, fmt.Sprintf("intact WAL record at offset %d after damaged record at offset %d",
						r.pos, badPos)
				}
				pos = r.pos + r.frameLen
				continue
			}

			// Still inside the undamaged prefix: track WAL transaction groups so
			// the group owning the first damaged record is known.
			if isWAL {
				switch {
				case r.meta&bitFinTxn != 0:
					finTs, ferr := strconv.ParseUint(string(r.val), 10, 64)
					if ferr != nil || txnTs == 0 || finTs != txnTs {
						// Framing/transaction stream inconsistency: treat this
						// valid-checksum but semantically unexpected marker as
						// the damage point and resync from it.
						damaged = true
						badPos = r.pos
						damagedGroupTs = txnTs
					} else {
						txnTs = 0
					}
				case r.meta&bitTxn != 0:
					ts := y.ParseTs(r.key)
					if txnTs == 0 {
						txnTs = ts
					} else if txnTs != ts {
						// iterate() stops the replay on a txn-ts mismatch; the
						// bytes from here on are not a contiguous group.
						damaged = true
						badPos = r.pos
						damagedGroupTs = txnTs
					}
				}
			}
			pos = r.pos + r.frameLen
			continue
		}

		// The record at pos cannot be decoded/verified: the first damage point.
		if !damaged {
			damaged = true
			badPos = pos
			if isWAL {
				damagedGroupTs = txnTs
			}
		}

		// Fast resync: if the damaged header itself is well-formed and its
		// declared frame fits (the common byte/CRC flip, where the header and
		// lengths are untouched), the next record starts at pos+frameLen.
		next := -1
		if hr, hok := inspectRecord(data, pos); hok {
			if q := pos + hr.frameLen; q < len(data) {
				if qr, qok := inspectRecord(data, q); qok && qr.crcOK(data) {
					next = q
				}
			}
		}
		// Framing may be lost (corrupted length field, zeroed/lost page): scan
		// for the next checksum-valid frame.
		if next < 0 {
			next = findNextValidRecord(data, pos+1)
		}
		if next < 0 {
			// Nothing intact after the damage: this is a torn tail (half
			// record, partial transaction, or garbage/zero fill). Recovery can
			// safely truncate at the last committed boundary.
			return false, ""
		}
		pos = next
	}
	return false, ""
}

// checkLogFileIntegrity scans a single log file on disk in read-only mode and
// returns an ErrLogCorrupt-wrapped error if the file contains damage followed
// by intact records. The file is never opened for writing and never modified.
func checkLogFileIntegrity(path string, isWAL bool) error {
	mf, err := z.OpenMmapFile(path, os.O_RDONLY, 0)
	if err != nil {
		// Let the regular open path surface the failure; the preflight is only
		// responsible for the damage-followed-by-intact case.
		return nil
	}
	data := mf.Data
	corrupt := false
	detail := ""
	if len(data) >= vlogHeaderSize {
		corrupt, detail = scanLogForCorruption(data, isWAL)
	}
	_ = z.Munmap(data)
	_ = mf.Fd.Close()
	if corrupt {
		return fmt.Errorf("%w: %s: %s", ErrLogCorrupt, path, detail)
	}
	return nil
}

// scanLogDirectoryIntegrity checks every log file with the given extension in
// dir. A missing directory is not an error (Open creates it afterwards).
func scanLogDirectoryIntegrity(dir, ext string, isWAL bool) error {
	entries, err := os.ReadDir(dir)
	if err != nil {
		return nil
	}
	for _, entry := range entries {
		if entry.IsDir() || !strings.HasSuffix(entry.Name(), ext) {
			continue
		}
		if err := checkLogFileIntegrity(filepath.Join(dir, entry.Name()), isWAL); err != nil {
			return err
		}
	}
	return nil
}

// preflightLogIntegrity performs the read-only corruption check for all WAL
// files in Opt.Dir and all value-log files in Opt.ValueDir before Open takes
// any lock, creates files or replays/truncates anything. When the check finds
// damage followed by intact records, Open returns ErrLogCorrupt and the data
// directory is left byte-for-byte untouched.
func preflightLogIntegrity(opt Options) error {
	if opt.InMemory {
		return nil
	}
	if err := scanLogDirectoryIntegrity(opt.Dir, memFileExt, true); err != nil {
		return err
	}
	valueDir := opt.ValueDir
	if valueDir == "" {
		valueDir = opt.Dir
	}
	if err := scanLogDirectoryIntegrity(valueDir, vlogFileExt, false); err != nil {
		return err
	}
	return nil
}

// wrapf wraps err with msg while preserving the error chain (errors.Is and
// errors.As). y.Wrapf flattens the chain into a formatted string, which would
// make sentinel errors such as ErrLogCorrupt unrecognizable through Open.
func wrapf(err error, msg string) error {
	if err == nil {
		return nil
	}
	return fmt.Errorf("%s: %w", msg, err)
}
