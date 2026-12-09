/*
 * SPDX-FileCopyrightText: © 2017-2025 Istari Digital, Inc.
 * SPDX-License-Identifier: Apache-2.0
 */

package badger

import (
	"bytes"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"testing"
	"time"

	"github.com/stretchr/testify/require"
)

// plainRecord describes one checksum-valid record found while scanning a
// plaintext (non-encrypted) log file directly from its mapped bytes.
type plainRecord struct {
	start int
	end   int
	e     *Entry
}

// scanPlainLog walks a plaintext log file's bytes and returns every record that
// decodes cleanly, stopping at the first damaged one. It uses an empty logFile
// because encryption is disabled, so no key registry is required.
func scanPlainLog(t *testing.T, data []byte) []plainRecord {
	t.Helper()
	lf := &logFile{}
	var out []plainRecord
	pos := vlogHeaderSize
	for pos < len(data) {
		e, recLen, err := lf.readRecord(data, uint32(pos))
		if err != nil {
			break
		}
		out = append(out, plainRecord{start: pos, end: pos + recLen, e: e})
		pos += recLen
	}
	return out
}

func memFiles(t *testing.T, dir string) []string {
	t.Helper()
	paths, err := filepath.Glob(filepath.Join(dir, "*"+memFileExt))
	require.NoError(t, err)
	sort.Strings(paths)
	return paths
}

func vlogFiles(t *testing.T, dir string) []string {
	t.Helper()
	paths, err := filepath.Glob(filepath.Join(dir, "*.vlog"))
	require.NoError(t, err)
	sort.Strings(paths)
	return paths
}

// crashWithoutClosing releases the directory locks and abandons the DB without
// flushing memtables or running the normal Close path, mimicking kill -9. The
// on-disk WAL and value log files are left exactly as they were at the crash
// point. The abandoned handle's mappings are released by the OS when the test
// process exits, matching the existing crash tests in the suite.
func crashWithoutClosing(t *testing.T, db *DB) {
	t.Helper()
	if db.dirLockGuard != nil {
		require.NoError(t, db.dirLockGuard.release())
		db.dirLockGuard = nil
	}
	if db.valueDirGuard != nil {
		require.NoError(t, db.valueDirGuard.release())
		db.valueDirGuard = nil
	}
}

func snapshotDir(t *testing.T, dir string) map[string][]byte {
	t.Helper()
	snap := make(map[string][]byte)
	err := filepath.WalkDir(dir, func(path string, d os.DirEntry, walkErr error) error {
		require.NoError(t, walkErr)
		if d.IsDir() {
			return nil
		}
		// LOCK only exists while a DB holds the directory lock and is removed on
		// release; never compare it.
		if d.Name() == lockFile {
			return nil
		}
		b, err := os.ReadFile(path)
		require.NoError(t, err)
		snap[path] = b
		return nil
	})
	require.NoError(t, err)
	return snap
}

func requireSameSnapshot(t *testing.T, before, after map[string][]byte) {
	t.Helper()
	require.Equal(t, len(before), len(after), "file set changed: before=%v after=%v",
		keysOf(before), keysOf(after))
	for path, want := range before {
		got, ok := after[path]
		require.True(t, ok, "file vanished: %s", path)
		require.True(t, bytes.Equal(want, got), "file content changed: %s", path)
	}
}

func keysOf(m map[string][]byte) []string {
	out := make([]string, 0, len(m))
	for k := range m {
		out = append(out, k)
	}
	sort.Strings(out)
	return out
}

func writeCommitted(t *testing.T, db *DB, key, val []byte) {
	t.Helper()
	require.NoError(t, db.Update(func(txn *Txn) error {
		return txn.Set(key, val)
	}))
}

func requireKeys(t *testing.T, db *DB, want map[string][]byte) {
	t.Helper()
	require.NoError(t, db.View(func(txn *Txn) error {
		for k, v := range want {
			item, err := txn.Get([]byte(k))
			require.NoError(t, err, "key %q missing", k)
			got, err := item.ValueCopy(nil)
			require.NoError(t, err)
			require.Equal(t, v, got, "value mismatch for key %q", k)
		}
		return nil
	}))
}

func requireAbsent(t *testing.T, db *DB, keys ...[]byte) {
	t.Helper()
	require.NoError(t, db.View(func(txn *Txn) error {
		for _, k := range keys {
			_, err := txn.Get(k)
			require.ErrorIs(t, err, ErrKeyNotFound, "key %q should not exist", k)
		}
		return nil
	}))
}

// TestRecoveryTornWALHalfRecord verifies that a WAL whose last record was only
// half written opens successfully: every fully committed transaction survives
// byte-for-byte and the unfinished transaction contributes no keys.
func TestRecoveryTornWALHalfRecord(t *testing.T) {
	dir, err := os.MkdirTemp("", "badger-test")
	require.NoError(t, err)
	defer removeDir(dir)
	opt := getTestOptions(dir)

	db, err := Open(opt)
	require.NoError(t, err)

	committed := map[string][]byte{}
	for i := 0; i < 5; i++ {
		k := []byte(fmt.Sprintf("keep-%d", i))
		v := []byte(fmt.Sprintf("value-keep-%05d", i))
		writeCommitted(t, db, k, v)
		committed[string(k)] = v
	}
	// A multi-key transaction; we will tear it so the finish marker is lost.
	dropKeys := [][]byte{[]byte("drop-0"), []byte("drop-1")}
	require.NoError(t, db.Update(func(txn *Txn) error {
		for _, k := range dropKeys {
			if err := txn.Set(k, []byte("partial")); err != nil {
				return err
			}
		}
		return nil
	}))

	crashWithoutClosing(t, db)

	walPath := memFiles(t, dir)[0]
	raw, err := os.ReadFile(walPath)
	require.NoError(t, err)
	recs := scanPlainLog(t, raw)
	require.NotEmpty(t, recs)

	// Locate the transaction finish marker and truncate before it, also cutting
	// into the preceding entry so the tail is genuinely a half record.
	var finishStart int = len(raw)
	for _, r := range recs {
		if r.e.meta&bitFinTxn > 0 {
			finishStart = r.start
		}
	}
	require.Less(t, finishStart, len(raw), "expected a finish marker in the WAL")
	tornLen := finishStart - 3 // leave the final txn entry partially written
	require.NoError(t, os.WriteFile(walPath, raw[:tornLen], 0666))

	reopened, err := Open(opt)
	require.NoError(t, err)
	requireKeys(t, reopened, committed)
	requireAbsent(t, reopened, dropKeys...)
	require.NoError(t, reopened.Close())
}

// TestRecoveryTornWALGarbageAndZeroes covers a half record followed by either
// random garbage or an all-zero region. Both are torn tails, so Open succeeds.
func TestRecoveryTornWALGarbageAndZeroes(t *testing.T) {
	for _, mode := range []string{"zeros", "garbage"} {
		t.Run(mode, func(t *testing.T) {
			dir, err := os.MkdirTemp("", "badger-test")
			require.NoError(t, err)
			defer removeDir(dir)
			opt := getTestOptions(dir)

			db, err := Open(opt)
			require.NoError(t, err)
			committed := map[string][]byte{}
			for i := 0; i < 4; i++ {
				k := []byte(fmt.Sprintf("k-%d", i))
				v := []byte(fmt.Sprintf("v-%05d", i))
				writeCommitted(t, db, k, v)
				committed[string(k)] = v
			}
			crashWithoutClosing(t, db)

			walPath := memFiles(t, dir)[0]
			raw, err := os.ReadFile(walPath)
			require.NoError(t, err)
			recs := scanPlainLog(t, raw)
			require.GreaterOrEqual(t, len(recs), 2)
			// Keep every complete record (including all finish markers), then
			// append a half-written record. This is a crash that began a new write
			// but never finished it; every previously committed transaction must
			// survive.
			validEnd := recs[len(recs)-1].end
			torn := append([]byte{}, raw[:validEnd]...)
			half := make([]byte, 17) // shorter than a full header+kv+crc record
			if mode == "garbage" {
				for i := range half {
					half[i] = byte(0xA1 ^ (i * 7))
				}
			} // zeros mode leaves the half record all-zero
			torn = append(torn, half...)
			require.NoError(t, os.WriteFile(walPath, torn, 0666))

			reopened, err := Open(opt)
			require.NoError(t, err)
			requireKeys(t, reopened, committed)
			require.NoError(t, reopened.Close())
		})
	}
}

// TestRecoveryMidWALCorruptionReturnsErrLogCorrupt flips a byte in a middle
// record while leaving later records intact. Open must fail with
// ErrLogCorrupt and leave the directory byte-for-byte untouched.
func TestRecoveryMidWALCorruptionReturnsErrLogCorrupt(t *testing.T) {
	dir, err := os.MkdirTemp("", "badger-test")
	require.NoError(t, err)
	defer removeDir(dir)
	opt := getTestOptions(dir)

	db, err := Open(opt)
	require.NoError(t, err)
	for i := 0; i < 6; i++ {
		writeCommitted(t, db, []byte(fmt.Sprintf("mid-%d", i)), []byte(fmt.Sprintf("val-%d", i)))
	}
	crashWithoutClosing(t, db)

	walPath := memFiles(t, dir)[0]
	raw, err := os.ReadFile(walPath)
	require.NoError(t, err)
	recs := scanPlainLog(t, raw)
	require.GreaterOrEqual(t, len(recs), 3)
	// Flip a byte inside a middle record, well clear of its header and CRC so the
	// record fails its checksum while the records after it stay intact.
	victim := recs[len(recs)/2]
	flipAt := victim.start + victim.e.hlen + 1
	raw[flipAt] ^= 0xFF
	require.NoError(t, os.WriteFile(walPath, raw, 0666))

	// Snapshot the already-damaged directory; the failed Open must not change it.
	before := snapshotDir(t, dir)

	reopened, openErr := Open(opt)
	if reopened != nil {
		_ = reopened.Close()
	}
	require.Error(t, openErr)
	require.True(t, errors.Is(openErr, ErrLogCorrupt),
		"expected ErrLogCorrupt, got: %v", openErr)
	requireSameSnapshot(t, before, snapshotDir(t, dir))
}

// TestRecoveryWALLostPageWithIntactTail zeroes a whole region in the middle of
// the WAL while keeping later records intact. This must be rejected as
// ErrLogCorrupt, not treated as a torn tail.
func TestRecoveryWALLostPageWithIntactTail(t *testing.T) {
	dir, err := os.MkdirTemp("", "badger-test")
	require.NoError(t, err)
	defer removeDir(dir)
	opt := getTestOptions(dir)

	db, err := Open(opt)
	require.NoError(t, err)
	for i := 0; i < 8; i++ {
		writeCommitted(t, db, []byte(fmt.Sprintf("p-%d", i)), []byte(fmt.Sprintf("pv-%d", i)))
	}
	crashWithoutClosing(t, db)

	walPath := memFiles(t, dir)[0]
	raw, err := os.ReadFile(walPath)
	require.NoError(t, err)
	recs := scanPlainLog(t, raw)
	require.GreaterOrEqual(t, len(recs), 4)

	// Zero from the start of record #2 to the start of record #4.
	from := recs[2].start
	to := recs[4].start
	for i := from; i < to; i++ {
		raw[i] = 0
	}
	require.NoError(t, os.WriteFile(walPath, raw, 0666))

	// Snapshot the already-damaged directory; the failed Open must not change it.
	before := snapshotDir(t, dir)

	reopened, openErr := Open(opt)
	if reopened != nil {
		_ = reopened.Close()
	}
	require.ErrorIs(t, openErr, ErrLogCorrupt)
	requireSameSnapshot(t, before, snapshotDir(t, dir))
}

// TestRecoveryBadLengthFieldNoPanic overwrites a length field with an oversized
// varint while an intact record follows. Recovery must fail gracefully with
// ErrLogCorrupt (never panic or OOM) and leave the directory untouched.
func TestRecoveryBadLengthFieldNoPanic(t *testing.T) {
	dir, err := os.MkdirTemp("", "badger-test")
	require.NoError(t, err)
	defer removeDir(dir)
	opt := getTestOptions(dir)

	db, err := Open(opt)
	require.NoError(t, err)
	for i := 0; i < 5; i++ {
		writeCommitted(t, db, []byte(fmt.Sprintf("len-%d", i)), []byte(fmt.Sprintf("lv-%d", i)))
	}
	crashWithoutClosing(t, db)

	walPath := memFiles(t, dir)[0]
	raw, err := os.ReadFile(walPath)
	require.NoError(t, err)
	recs := scanPlainLog(t, raw)
	require.GreaterOrEqual(t, len(recs), 3)

	// Clobber the varint region of a middle header with a maximum-length uvarint
	// (continuation bit set on every byte). The length cannot fit the file, so it
	// is rejected before any allocation; the intact record afterwards proves
	// mid-log corruption.
	victim := recs[1]
	for i := victim.start + 2; i < victim.start+maxHeaderSize && i < victim.end; i++ {
		raw[i] = 0xFF
	}
	require.NoError(t, os.WriteFile(walPath, raw, 0666))

	// Snapshot the already-damaged directory; the failed Open must not change it.
	before := snapshotDir(t, dir)

	var reopened *DB
	var openErr error
	require.NotPanics(t, func() {
		reopened, openErr = Open(opt)
	})
	if reopened != nil {
		_ = reopened.Close()
	}
	require.Error(t, openErr)
	require.True(t, errors.Is(openErr, ErrLogCorrupt),
		"expected ErrLogCorrupt, got: %v", openErr)
	requireSameSnapshot(t, before, snapshotDir(t, dir))
}

// TestRecoveryTornVLogHalfRecord uses values large enough to land in the value
// log. Tearing the active vlog's last record must still open successfully and
// preserve every fully written value byte-for-byte.
func TestRecoveryTornVLogHalfRecord(t *testing.T) {
	dir, err := os.MkdirTemp("", "badger-test")
	require.NoError(t, err)
	defer removeDir(dir)
	opt := getTestOptions(dir)
	opt.ValueThreshold = 32
	opt.ValueLogFileSize = 16 << 20

	db, err := Open(opt)
	require.NoError(t, err)
	committed := map[string][]byte{}
	for i := 0; i < 5; i++ {
		k := []byte(fmt.Sprintf("vk-%d", i))
		v := bytes.Repeat([]byte{byte('A' + i)}, 256)
		writeCommitted(t, db, k, v)
		committed[string(k)] = v
	}
	crashWithoutClosing(t, db)

	vlogs := vlogFiles(t, dir)
	require.NotEmpty(t, vlogs)
	vlogPath := vlogs[len(vlogs)-1]
	raw, err := os.ReadFile(vlogPath)
	require.NoError(t, err)
	recs := scanPlainLog(t, raw)
	require.GreaterOrEqual(t, len(recs), 2)

	// Cut the last value-log record in half and pad with zeroes, as a crash
	// mid-write would leave it.
	last := recs[len(recs)-1]
	torn := append([]byte{}, raw[:last.start+4]...)
	torn = append(torn, make([]byte, 2048)...)
	require.NoError(t, os.WriteFile(vlogPath, torn, 0666))

	reopened, err := Open(opt)
	require.NoError(t, err)
	// Every record before the torn one must remain readable byte-for-byte.
	for i := 0; i < 4; i++ {
		k := []byte(fmt.Sprintf("vk-%d", i))
		requireKeys(t, reopened, map[string][]byte{string(k): committed[string(k)]})
	}
	require.NoError(t, reopened.Close())
}

// TestRecoveryMidVLogCorruptionReturnsErrLogCorrupt damages a middle value-log
// record while keeping a later one intact. Open must fail with ErrLogCorrupt
// and leave the directory untouched.
func TestRecoveryMidVLogCorruptionReturnsErrLogCorrupt(t *testing.T) {
	dir, err := os.MkdirTemp("", "badger-test")
	require.NoError(t, err)
	defer removeDir(dir)
	opt := getTestOptions(dir)
	opt.ValueThreshold = 32
	opt.ValueLogFileSize = 16 << 20

	db, err := Open(opt)
	require.NoError(t, err)
	for i := 0; i < 6; i++ {
		writeCommitted(t, db,
			[]byte(fmt.Sprintf("vc-%d", i)),
			bytes.Repeat([]byte{byte('a' + i)}, 256))
	}
	crashWithoutClosing(t, db)

	vlogs := vlogFiles(t, dir)
	require.NotEmpty(t, vlogs)
	vlogPath := vlogs[len(vlogs)-1]

	raw, err := os.ReadFile(vlogPath)
	require.NoError(t, err)
	recs := scanPlainLog(t, raw)
	require.GreaterOrEqual(t, len(recs), 3)
	victim := recs[len(recs)/2]
	raw[victim.start+victim.e.hlen] ^= 0x5A
	require.NoError(t, os.WriteFile(vlogPath, raw, 0666))

	// Snapshot the already-damaged directory; the failed Open must not change it.
	before := snapshotDir(t, dir)

	reopened, openErr := Open(opt)
	if reopened != nil {
		_ = reopened.Close()
	}
	require.ErrorIs(t, openErr, ErrLogCorrupt)
	requireSameSnapshot(t, before, snapshotDir(t, dir))
}

// TestRecoveryRepeatedCrashConsistency writes, crashes, recovers, writes again,
// crashes again, and reopens. Data committed before each crash must survive
// across every cycle, and torn transactions must never appear.
func TestRecoveryRepeatedCrashConsistency(t *testing.T) {
	dir, err := os.MkdirTemp("", "badger-test")
	require.NoError(t, err)
	defer removeDir(dir)
	opt := getTestOptions(dir)

	all := map[string][]byte{}

	db, err := Open(opt)
	require.NoError(t, err)
	for i := 0; i < 4; i++ {
		k := []byte(fmt.Sprintf("cycle0-%d", i))
		v := []byte(fmt.Sprintf("c0-%05d", i))
		writeCommitted(t, db, k, v)
		all[string(k)] = v
	}
	crashWithoutClosing(t, db)

	db, err = Open(opt)
	require.NoError(t, err)
	requireKeys(t, db, all)
	for i := 0; i < 4; i++ {
		k := []byte(fmt.Sprintf("cycle1-%d", i))
		v := []byte(fmt.Sprintf("c1-%05d", i))
		writeCommitted(t, db, k, v)
		all[string(k)] = v
	}
	crashWithoutClosing(t, db)

	db, err = Open(opt)
	require.NoError(t, err)
	requireKeys(t, db, all)

	// One more committed key, then a third crash. It lands in the active
	// (highest-fid) WAL because the data volume is far below the memtable size,
	// so nothing has been flushed.
	extraKey := []byte("cycle2-0")
	writeCommitted(t, db, extraKey, []byte("c2-00000"))
	crashWithoutClosing(t, db)

	// Tear the active WAL's final record (the transaction finish marker),
	// leaving a half record. The final transaction must be dropped, while every
	// earlier commit survives byte-for-byte.
	mems := memFiles(t, dir)
	require.NotEmpty(t, mems)
	activePath := mems[len(mems)-1]
	raw, err := os.ReadFile(activePath)
	require.NoError(t, err)
	recs := scanPlainLog(t, raw)
	require.NotEmpty(t, recs)
	last := recs[len(recs)-1]
	require.NoError(t, os.WriteFile(activePath, raw[:last.start+1], 0666))

	db2, err := Open(opt)
	require.NoError(t, err)
	requireKeys(t, db2, all)
	requireAbsent(t, db2, extraKey)
	require.NoError(t, db2.Close())
}

// TestRecoveryCorruptDirectoriesNeverPanic throws a battery of destructive
// mutations at a valid WAL and value log. Every variant must produce a clean
// error or a successful open, never a panic or hang.
func TestRecoveryCorruptDirectoriesNeverPanic(t *testing.T) {
	variants := []struct {
		name string
		mut  func(data []byte) []byte
	}{
		{"truncated-to-header", func(data []byte) []byte {
			return data[:vlogHeaderSize]
		}},
		{"truncated-mid", func(data []byte) []byte {
			return data[:len(data)/2]
		}},
		{"zero-header", func(data []byte) []byte {
			for i := vlogHeaderSize; i < vlogHeaderSize+maxHeaderSize && i < len(data); i++ {
				data[i] = 0
			}
			return data
		}},
		{"all-garbage", func(data []byte) []byte {
			out := make([]byte, len(data))
			copy(out, data[:vlogHeaderSize])
			for i := vlogHeaderSize; i < len(out); i++ {
				out[i] = byte((i * 31) >> 1)
			}
			return out
		}},
		{"all-zero-tail", func(data []byte) []byte {
			for i := vlogHeaderSize; i < len(data); i++ {
				data[i] = 0
			}
			return data
		}},
		{"huge-vlen", func(data []byte) []byte {
			if len(data) <= vlogHeaderSize+maxHeaderSize {
				return data
			}
			for i := vlogHeaderSize + 2; i < vlogHeaderSize+maxHeaderSize; i++ {
				data[i] = 0xFF
			}
			return data
		}},
	}

	for _, v := range variants {
		t.Run(v.name, func(t *testing.T) {
			dir, err := os.MkdirTemp("", "badger-test")
			require.NoError(t, err)
			defer removeDir(dir)
			opt := getTestOptions(dir)
			// Keep the mapping small so the worst-case (all nonzero) resync scan
			// stays quick, especially under the race detector. ValueThreshold
			// must stay below the resulting max batch size.
			opt.MemTableSize = 1 << 20
			opt.ValueThreshold = 1 << 10

			db, err := Open(opt)
			require.NoError(t, err)
			for i := 0; i < 5; i++ {
				writeCommitted(t, db, []byte(fmt.Sprintf("z-%d", i)), []byte(fmt.Sprintf("zv-%d", i)))
			}
			crashWithoutClosing(t, db)

			for _, path := range memFiles(t, dir) {
				raw, err := os.ReadFile(path)
				require.NoError(t, err)
				require.NoError(t, os.WriteFile(path, v.mut(raw), 0666))
			}

			done := make(chan struct{})
			var reopened *DB
			var openErr error
			go func() {
				defer close(done)
				require.NotPanics(t, func() {
					reopened, openErr = Open(opt)
				})
			}()
			select {
			case <-done:
			case <-time.After(30 * time.Second):
				t.Fatal("Open hung on a corrupted directory")
			}
			if reopened != nil {
				require.NoError(t, reopened.Close())
			}
			// Any outcome is acceptable here except a panic/hang; a damaged tail
			// opens, mid-log damage returns an error.
			_ = openErr
		})
	}
}

// referenceQuadraticCheckTail mimics the pre-fix checkTail, which attempted to
// decode a record at EVERY byte offset after the damage. It is O(n^2) in the
// size of the torn region and is kept only as the comparison baseline.
func referenceQuadraticCheckTail(lf *logFile, data []byte, from int) {
	for pos := from; pos < len(data); pos++ {
		_, _, _ = lf.readRecord(data, uint32(pos))
	}
}

// TestRecoveryTornTailScanIsLinear pins the recovery performance fix. The old
// code re-decoded at every byte offset (O(n^2)): on a production-sized torn
// tail that is the multi-minute reopen reported after kill -9. The replacement
// bulk-skips the zeroed region a real crash leaves behind, scanning the tail
// linearly. The scan is exercised directly (not the unrelated mmap cost inside
// Open) on in-memory buffers, so it is deterministic.
func TestRecoveryTornTailScanIsLinear(t *testing.T) {
	if testing.Short() {
		t.Skip("skipping timing test in -short mode")
	}
	lf := &logFile{}

	// Realistic kill -9 shape: a short damaged/garbage region followed by a large
	// all-zero tail (the WAL and value log are sparse and zeroNextEntry() zeroes
	// unused space). The old code probed every offset; the new one memclr-skips
	// the zero run in a single pass.
	const tailSize = 4 << 20
	data := make([]byte, vlogHeaderSize+tailSize)
	for i := vlogHeaderSize; i < vlogHeaderSize+64; i++ {
		data[i] = 0xA1 // damaged first record, then zeroes to EOF
	}

	quadStart := time.Now()
	referenceQuadraticCheckTail(lf, data, vlogHeaderSize)
	quad := time.Since(quadStart)

	linStart := time.Now()
	require.NoError(t, lf.checkTail(data, vlogHeaderSize))
	lin := time.Since(linStart)

	require.Less(t, lin*3, quad,
		"linear scan %v not at least 3x faster than quadratic baseline %v", lin, quad)

	// A 16 MiB all-zero torn tail must clear in well under a second even under
	// the race detector.
	const big = 16 << 20
	zeroTail := make([]byte, vlogHeaderSize+big)
	for i := vlogHeaderSize; i < vlogHeaderSize+maxHeaderSize; i++ {
		zeroTail[i] = 0xA1
	}
	start := time.Now()
	require.NoError(t, lf.checkTail(zeroTail, vlogHeaderSize))
	require.Less(t, time.Since(start), time.Second,
		"linear scan of a 16MiB torn tail was unexpectedly slow")
}

// TestHeaderDecodeCheckBounded makes sure the bounds-safe header decoder
// rejects truncated buffers and malformed varints without panicking, while still
// decoding a well-formed header.
func TestHeaderDecodeCheckBounded(t *testing.T) {
	var enc [maxHeaderSize]byte
	good := header{klen: 7, vlen: 9, expiresAt: 12345, meta: 3, userMeta: 4}
	n := good.Encode(enc[:])

	var got header
	gn, err := got.DecodeCheck(enc[:n])
	require.NoError(t, err)
	require.Equal(t, n, gn)
	require.Equal(t, good.klen, got.klen)
	require.Equal(t, good.vlen, got.vlen)
	require.Equal(t, good.expiresAt, got.expiresAt)
	require.Equal(t, good.meta, got.meta)
	require.Equal(t, good.userMeta, got.userMeta)

	for _, sz := range []int{0, 1, n - 1} {
		var h header
		_, err := h.DecodeCheck(enc[:sz])
		require.Error(t, err, "size %d must be rejected", sz)
	}

	// A buffer that ends in a continuation byte holds no complete varint.
	var h header
	_, err = h.DecodeCheck(append([]byte{1, 2}, 0x80, 0x80))
	require.Error(t, err)

	// The legacy Decode still round-trips a valid header.
	var h2 header
	require.Equal(t, n, h2.Decode(enc[:n]))
}

// TestRecoveryEncryptedTornTailOpens exercises the decryption branch inside
// readRecord: an encrypted WAL with a zeroed torn tail appended after complete
// records must open and keep every committed transaction.
func TestRecoveryEncryptedTornTailOpens(t *testing.T) {
	dir, err := os.MkdirTemp("", "badger-test")
	require.NoError(t, err)
	defer removeDir(dir)
	opt := getTestOptions(dir).WithEncryptionKey([]byte("badgerkey16bytes")).
		WithIndexCacheSize(1 << 20)

	db, err := Open(opt)
	require.NoError(t, err)
	committed := map[string][]byte{}
	for i := 0; i < 5; i++ {
		k := []byte(fmt.Sprintf("enc-%d", i))
		v := []byte(fmt.Sprintf("enc-val-%05d", i))
		writeCommitted(t, db, k, v)
		committed[string(k)] = v
	}
	crashWithoutClosing(t, db)

	// Append an all-zero region after the valid encrypted records: a crash that
	// started extending the WAL but wrote nothing meaningful.
	walPath := memFiles(t, dir)[0]
	raw, err := os.ReadFile(walPath)
	require.NoError(t, err)
	raw = append(raw, make([]byte, 8192)...)
	require.NoError(t, os.WriteFile(walPath, raw, 0666))

	reopened, err := Open(opt)
	require.NoError(t, err)
	requireKeys(t, reopened, committed)
	require.NoError(t, reopened.Close())
}

// TestRecoveryEncryptedMidCorruptionReturnsErrLogCorrupt flips a byte in the
// middle of an encrypted WAL while later records stay intact. Decryption/CRC
// must fail at that record, and the intact tail must force ErrLogCorrupt with
// the directory untouched.
func TestRecoveryEncryptedMidCorruptionReturnsErrLogCorrupt(t *testing.T) {
	dir, err := os.MkdirTemp("", "badger-test")
	require.NoError(t, err)
	defer removeDir(dir)
	opt := getTestOptions(dir).WithEncryptionKey([]byte("badgerkey16bytes")).
		WithIndexCacheSize(1 << 20)

	db, err := Open(opt)
	require.NoError(t, err)
	for i := 0; i < 8; i++ {
		writeCommitted(t, db, []byte(fmt.Sprintf("ec-%d", i)), []byte(fmt.Sprintf("ecv-%d", i)))
	}
	crashWithoutClosing(t, db)

	// Find real record boundaries through the still-mapped encrypted WAL rather
	// than guessing an offset into the large sparse (zeroed) mapping.
	wal := db.mt.wal
	var starts []uint32
	pos := uint32(vlogHeaderSize)
	for {
		_, n, rerr := wal.readRecord(wal.Data, pos)
		if rerr != nil {
			break
		}
		starts = append(starts, pos)
		pos += uint32(n)
	}
	require.GreaterOrEqual(t, len(starts), 3)

	walPath := db.mt.wal.path
	raw, err := os.ReadFile(walPath)
	require.NoError(t, err)
	// Corrupt the first length varint of a middle record so its CRC fails while
	// every record after it remains intact.
	victim := starts[len(starts)/2]
	raw[victim+2] ^= 0xFF
	require.NoError(t, os.WriteFile(walPath, raw, 0666))

	before := snapshotDir(t, dir)
	reopened, openErr := Open(opt)
	if reopened != nil {
		_ = reopened.Close()
	}
	require.ErrorIs(t, openErr, ErrLogCorrupt)
	requireSameSnapshot(t, before, snapshotDir(t, dir))
}
