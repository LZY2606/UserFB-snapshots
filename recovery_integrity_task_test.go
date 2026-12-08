/*
 * SPDX-FileCopyrightText: © 2017-2025 Istari Digital, Inc.
 * SPDX-License-Identifier: Apache-2.0
 */

package badger

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"math/rand"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"testing"

	"github.com/dgraph-io/badger/v4/y"
	"github.com/stretchr/testify/require"
)

// These tests exercise the open-time log recovery contract added for the
// ErrLogCorrupt check:
//
//   - a torn tail (half record, partial transaction, half record followed by
//     zeros/garbage, the integration -tear shape) opens successfully and only
//     fully committed transactions are visible with byte-identical values;
//   - a damaged record followed by intact records (byte flip, lost page, bad
//     length field) in either a WAL or the active value log makes Open return
//     an error that satisfies errors.Is(err, ErrLogCorrupt), without touching
//     any file in the directory;
//   - malformed scanner input never panics or hangs.
//
// Real crash scenes are produced by re-executing the test binary as a child
// that writes a batch and exits without Close (like kill -9); the parent then
// corrupts/tears the scene and calls Open in-process.

const (
	b01541RecChildEnv   = "BADGER_REC_CHILD"
	b01541RecDirEnv     = "BADGER_REC_DIR"
	b01541RecTxnsEnv    = "BADGER_REC_TXNS"
	b01541RecBigEnv     = "BADGER_REC_BIG"
	b01541RecTagEnv     = "BADGER_REC_TAG"
	b01541RecChildRunRe = "^TestB01541CrashChild$"
)

func b01541TestOptions(dir string) Options {
	return DefaultOptions(dir).
		WithLogger(nil).
		WithMemTableSize(2 << 20).
		WithValueLogFileSize(3 << 20).
		WithValueThreshold(1 << 10)
}

func b01541UserKey(tag string, i, j int) []byte {
	return []byte(fmt.Sprintf("%s%06d/%d", tag, i, j))
}

// b01541Value is deterministic so the parent can verify every byte after recovery.
// With big=true every value exceeds the 1 KiB threshold and lands in the vlog.
func b01541Value(tag string, i, j int, big bool) []byte {
	n := 64 + (i*31+j*17)%380 // 64..443 bytes, inline in the WAL
	if big {
		n = 1200 + (i*13+j*7)%1500 // 1200..2699 bytes -> value log
	} else if i%7 == 0 && j == 0 {
		n = 5000 // occasional large value like the crashrecovery script
	}
	v := make([]byte, n)
	seed := int(tag[0]) * 37
	for k := range v {
		v[k] = byte((seed + i*131 + j*67 + k*29) & 0xff)
	}
	return v
}

// TestB01541CrashChild is the re-executed crash writer. It is skipped unless
// BADGER_REC_CHILD=1. It opens the directory (creating it), writes txns
// transactions with 4 keys each and exits without closing the DB.
func TestB01541CrashChild(t *testing.T) {
	if os.Getenv(b01541RecChildEnv) != "1" {
		t.Skip("crash child only runs under re-exec")
	}
	dir := os.Getenv(b01541RecDirEnv)
	txns, _ := strconv.Atoi(os.Getenv(b01541RecTxnsEnv))
	tag := os.Getenv(b01541RecTagEnv)
	if tag == "" {
		tag = "A"
	}
	big := os.Getenv(b01541RecBigEnv) == "1"

	db, err := Open(b01541TestOptions(dir))
	if err != nil {
		fmt.Fprintf(os.Stderr, "child open failed: %v\n", err)
		os.Exit(2)
	}
	for i := 0; i < txns; i++ {
		txn := db.NewTransaction(true)
		for j := 0; j < 4; j++ {
			if err := txn.Set(b01541UserKey(tag, i, j), b01541Value(tag, i, j, big)); err != nil {
				fmt.Fprintf(os.Stderr, "child set failed: %v\n", err)
				os.Exit(3)
			}
		}
		if err := txn.Commit(); err != nil {
			fmt.Fprintf(os.Stderr, "child commit failed: %v\n", err)
			os.Exit(4)
		}
	}
	// Deliberately do not call db.Close: the process exit mimics kill -9.
	os.Exit(0)
}

func b01541RunChild(t *testing.T, dir, tag string, txns int, big bool) {
	t.Helper()
	exe, err := os.Executable()
	require.NoError(t, err)
	cmd := exec.Command(exe, "-test.run="+b01541RecChildRunRe)
	cmd.Env = append(os.Environ(),
		b01541RecChildEnv+"=1",
		b01541RecDirEnv+"="+dir,
		b01541RecTxnsEnv+"="+strconv.Itoa(txns),
		b01541RecTagEnv+"="+tag,
	)
	if big {
		cmd.Env = append(cmd.Env, b01541RecBigEnv+"=1")
	}
	var out bytes.Buffer
	cmd.Stdout = &out
	cmd.Stderr = &out
	require.NoError(t, cmd.Run(), "crash child failed:\n%s", out.String())
}

type b01541DirSnapshot map[string]string

func b01541SnapshotDir(t *testing.T, dir string) b01541DirSnapshot {
	t.Helper()
	snap := b01541DirSnapshot{}
	err := filepath.WalkDir(dir, func(path string, d os.DirEntry, err error) error {
		if err != nil {
			return err
		}
		if d.IsDir() {
			return nil
		}
		b, err := os.ReadFile(path)
		if err != nil {
			return err
		}
		sum := sha256.Sum256(b)
		rel, err := filepath.Rel(dir, path)
		require.NoError(t, err)
		snap[filepath.ToSlash(rel)] = hex.EncodeToString(sum[:])
		return nil
	})
	require.NoError(t, err)
	return snap
}

func b01541RequireDirUnchanged(t *testing.T, want b01541DirSnapshot, dir string) {
	t.Helper()
	got := b01541SnapshotDir(t, dir)
	require.Equal(t, want, got, "data directory changed while rejecting corruption")
}

func b01541NewestLogFile(t *testing.T, dir, ext string) string {
	t.Helper()
	entries, err := os.ReadDir(dir)
	require.NoError(t, err)
	var names []string
	for _, e := range entries {
		if !e.IsDir() && strings.HasSuffix(e.Name(), ext) {
			names = append(names, e.Name())
		}
	}
	sort.Strings(names)
	require.NotEmpty(t, names, "no %s file in %s", ext, dir)
	return filepath.Join(dir, names[len(names)-1])
}

// b01541WalkValidFrames returns the start offsets of all checksum-valid records in a
// healthy log buffer.
func b01541WalkValidFrames(data []byte) []int {
	var starts []int
	pos := vlogHeaderSize
	for pos < len(data) {
		r, ok := inspectRecord(data, pos)
		if !ok || !r.crcOK(data) {
			break
		}
		starts = append(starts, pos)
		pos = r.pos + r.frameLen
	}
	return starts
}

// b01541FlipRecordPayload flips one byte inside the key/value payload of record
// recIdx (0-based) of path. The file must currently be a healthy frame stream.
func b01541FlipRecordPayload(t *testing.T, path string, recIdx, payloadOffset int) {
	t.Helper()
	data, err := os.ReadFile(path)
	require.NoError(t, err)
	starts := b01541WalkValidFrames(data)
	require.Greater(t, len(starts), recIdx+8, "need several intact records after the damaged one")
	pos := starts[recIdx]
	r, ok := inspectRecord(data, pos)
	require.True(t, ok)
	flipAt := r.pos + r.hlen + payloadOffset
	require.Less(t, flipAt, r.pos+r.frameLen-b01541Crc32Size)
	data[flipAt] ^= 0xFF
	require.NoError(t, os.WriteFile(path, data, 0o644))
}

const b01541Crc32Size = 4

// b01541CountAllKeys counts visible keys (without fetching values).
func b01541CountAllKeys(t *testing.T, db *DB) int {
	t.Helper()
	n := 0
	require.NoError(t, db.View(func(txn *Txn) error {
		opt := DefaultIteratorOptions
		opt.PrefetchValues = false
		it := txn.NewIterator(opt)
		defer it.Close()
		for it.Rewind(); it.Valid(); it.Next() {
			n++
		}
		return nil
	}))
	return n
}

func b01541RequireBatchVisible(t *testing.T, db *DB, tag string, txns, perTxn int, big bool) {
	t.Helper()
	for i := 0; i < txns; i++ {
		for j := 0; j < perTxn; j++ {
			key := b01541UserKey(tag, i, j)
			want := b01541Value(tag, i, j, big)
			var got []byte
			err := db.View(func(txn *Txn) error {
				item, gerr := txn.Get(key)
				if gerr != nil {
					return gerr
				}
				return item.Value(func(v []byte) error {
					got = append(got, v...)
					return nil
				})
			})
			require.NoError(t, err, "missing key %s", key)
			require.True(t, bytes.Equal(got, want),
				"value mismatch for %s: got %d bytes want %d", key, len(got), len(want))
		}
	}
}

// TestB01541WALMiddleCorruptRejected: a byte flipped in an early WAL
// record with hundreds of intact transactions after it must surface as
// ErrLogCorrupt and must not modify the directory.
func TestB01541WALMiddleCorruptRejected(t *testing.T) {
	dir := t.TempDir()
	b01541RunChild(t, dir, "A", 3000, false)

	wal := b01541NewestLogFile(t, dir, memFileExt)
	// Record index 3 is the last Set of the first transaction in this WAL;
	// hundreds of later transactions remain intact after it.
	b01541FlipRecordPayload(t, wal, 3, 5)

	before := b01541SnapshotDir(t, dir)
	db, err := Open(b01541TestOptions(dir))
	require.Error(t, err)
	require.Nil(t, db)
	require.True(t, errors.Is(err, ErrLogCorrupt), "expected ErrLogCorrupt, got %v", err)
	b01541RequireDirUnchanged(t, before, dir)
}

// TestB01541VLogMiddleCorruptRejected mirrors the WAL case for the active
// value log of a workload whose values all live in the vlog.
func TestB01541VLogMiddleCorruptRejected(t *testing.T) {
	dir := t.TempDir()
	b01541RunChild(t, dir, "A", 2000, true)

	vlog := b01541NewestLogFile(t, dir, vlogFileExt)
	b01541FlipRecordPayload(t, vlog, 10, 10)

	before := b01541SnapshotDir(t, dir)
	db, err := Open(b01541TestOptions(dir))
	require.Error(t, err)
	require.Nil(t, db)
	require.True(t, errors.Is(err, ErrLogCorrupt), "expected ErrLogCorrupt, got %v", err)
	b01541RequireDirUnchanged(t, before, dir)
}

// TestB01541CorruptLengthRejected corrupts the klen varint of a middle
// WAL record (framing lost) with intact records after it.
func TestB01541CorruptLengthRejected(t *testing.T) {
	dir := t.TempDir()
	b01541RunChild(t, dir, "A", 2000, false)

	wal := b01541NewestLogFile(t, dir, memFileExt)
	data, err := os.ReadFile(wal)
	require.NoError(t, err)
	starts := b01541WalkValidFrames(data)
	require.Greater(t, len(starts), 20)
	pos := starts[7]
	r, ok := inspectRecord(data, pos)
	require.True(t, ok)
	// The klen varint starts at pos+2. Replace its first byte with a
	// continuation+large value that changes framing.
	data[pos+2] = 0xff
	// Rewrite a following byte as the terminator so the header parse succeeds
	// with an absurd length; the frame then does not line up with the stream.
	_ = r
	require.NoError(t, os.WriteFile(wal, data, 0o644))

	before := b01541SnapshotDir(t, dir)
	_, err = Open(b01541TestOptions(dir))
	require.Error(t, err)
	require.True(t, errors.Is(err, ErrLogCorrupt), "expected ErrLogCorrupt, got %v", err)
	b01541RequireDirUnchanged(t, before, dir)
}

// b01541TearWALLikeScript reproduces integration/crashrecovery -tear: locate the last
// WAL record carrying a value longer than 64 bytes and zero the second half
// of its frame in place (the header and first half stay intact, the CRC is
// zeroed). The tiny commit marker that follows it is left untouched.
func b01541TearWALLikeScript(t *testing.T, wal string) {
	t.Helper()
	data, err := os.ReadFile(wal)
	require.NoError(t, err)
	starts := b01541WalkValidFrames(data)
	var target int = -1
	var tr logRec
	for _, p := range starts {
		r, ok := inspectRecord(data, p)
		require.True(t, ok)
		if len(r.val) > 64 {
			target = p
			tr = r
		}
	}
	require.NotEqual(t, -1, target, "no large-value WAL record to tear")
	cut := target + tr.frameLen/2
	require.NoError(t, os.WriteFile(wal, b01541PatchZeros(data, cut, target+tr.frameLen), 0o644))
}

func b01541PatchZeros(data []byte, from, to int) []byte {
	out := append([]byte(nil), data...)
	for i := from; i < to; i++ {
		out[i] = 0
	}
	return out
}

func b01541TruncateWALHalf(t *testing.T, wal string, recSelector func(r logRec, idx int) bool) {
	t.Helper()
	data, err := os.ReadFile(wal)
	require.NoError(t, err)
	starts := b01541WalkValidFrames(data)
	for idx := len(starts) - 1; idx >= 0; idx-- {
		r, ok := inspectRecord(data, starts[idx])
		require.True(t, ok)
		if recSelector(r, idx) {
			cut := r.pos + r.frameLen/2
			require.NoError(t, os.Truncate(wal, int64(cut)))
			return
		}
	}
	t.Fatal("no matching record to truncate")
}

func b01541AppendBytes(t *testing.T, path string, b []byte) {
	t.Helper()
	f, err := os.OpenFile(path, os.O_RDWR|os.O_APPEND, 0o644)
	require.NoError(t, err)
	_, err = f.Write(b)
	require.NoError(t, err)
	require.NoError(t, f.Close())
}

// TestB01541TornWALTailsOpen covers every torn-tail shape from the spec on a
// real crash scene. Each variant must Open, expose exactly the fully committed
// transactions (all but the last one) with byte-identical values.
func TestB01541TornWALTailsOpen(t *testing.T) {
	const txns = 500
	cases := []struct {
		name string
		tear func(t *testing.T, wal string)
	}{
		{
			name: "in-place half record like -tear",
			tear: func(t *testing.T, wal string) { b01541TearWALLikeScript(t, wal) },
		},
		{
			name: "file truncated mid commit marker",
			tear: func(t *testing.T, wal string) {
				b01541TruncateWALHalf(t, wal, func(r logRec, idx int) bool {
					return r.meta&bitFinTxn != 0
				})
			},
		},
		{
			name: "file truncated mid last data record",
			tear: func(t *testing.T, wal string) {
				b01541TruncateWALHalf(t, wal, func(r logRec, idx int) bool {
					return r.meta&bitTxn != 0 && r.meta&bitFinTxn == 0
				})
			},
		},
		{
			name: "half record followed by zeros",
			tear: func(t *testing.T, wal string) {
				b01541TruncateWALHalf(t, wal, func(r logRec, idx int) bool {
					return r.meta&bitTxn != 0 && r.meta&bitFinTxn == 0
				})
				b01541AppendBytes(t, wal, make([]byte, 512))
			},
		},
		{
			name: "half record followed by garbage",
			tear: func(t *testing.T, wal string) {
				b01541TruncateWALHalf(t, wal, func(r logRec, idx int) bool {
					return r.meta&bitTxn != 0 && r.meta&bitFinTxn == 0
				})
				garbage := make([]byte, 512)
				for i := range garbage {
					garbage[i] = byte(0xA5 ^ (i * 73))
				}
				b01541AppendBytes(t, wal, garbage)
			},
		},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			dir := t.TempDir()
			b01541RunChild(t, dir, "A", txns, false)
			wal := b01541NewestLogFile(t, dir, memFileExt)
			tc.tear(t, wal)

			db, err := Open(b01541TestOptions(dir))
			require.NoError(t, err, "torn tail must open")
			// The last transaction (i=txns-1) is the incomplete one and must
			// contribute zero keys; every earlier transaction is fully present.
			require.Equal(t, (txns-1)*4, b01541CountAllKeys(t, db))
			b01541RequireBatchVisible(t, db, "A", txns-1, 4, false)
			require.NoError(t, db.Close())

			// Reopen after the recovery truncation: the directory must now be a
			// consistent, openable DB with the same committed data.
			db2, err := Open(b01541TestOptions(dir))
			require.NoError(t, err)
			require.Equal(t, (txns-1)*4, b01541CountAllKeys(t, db2))
			b01541RequireBatchVisible(t, db2, "A", txns-1, 4, false)
			require.NoError(t, db2.Close())
		})
	}
}

// TestB01541TornVLogTailCrafted builds a value log with two valid records
// followed by a half-written third record and zero fill, in a real DB
// directory, and asserts Open succeeds.
func TestB01541TornVLogTailCrafted(t *testing.T) {
	dir := t.TempDir()
	// Small workload: values are inline, so the vlog is essentially a header
	// plus zero fill; we replace the newest vlog with crafted frames.
	b01541RunChild(t, dir, "A", 100, false)
	vlogPath := b01541NewestLogFile(t, dir, vlogFileExt)

	orig, err := os.ReadFile(vlogPath)
	require.NoError(t, err)
	header := append([]byte(nil), orig[:vlogHeaderSize]...)

	lf := &logFile{}
	var crafted bytes.Buffer
	crafted.Write(header)
	mkEntry := func(key, val string) *Entry {
		return &Entry{Key: []byte(key), Value: []byte(val)}
	}
	off := uint32(vlogHeaderSize)
	for _, e := range []*Entry{
		mkEntry("vlog-key-0001", "value-one-aaaaaaaaaaaaaaaa"),
		mkEntry("vlog-key-0002", "value-two-bbbbbbbbbbbbbbbb"),
	} {
		n, derr := lf.encodeEntry(&crafted, e, off)
		require.NoError(t, derr)
		off += uint32(n)
	}
	// Half of a third record (header + part of key/value, no CRC).
	third := mkEntry("vlog-key-0003", "value-three-cccccccccccccccccccc")
	var full bytes.Buffer
	n, err := lf.encodeEntry(&full, third, off)
	require.NoError(t, err)
	half := n / 2
	crafted.Write(full.Bytes()[:half])
	crafted.Write(make([]byte, 4096)) // preallocated zero tail
	require.NoError(t, os.WriteFile(vlogPath, crafted.Bytes(), 0o644))

	db, err := Open(b01541TestOptions(dir))
	require.NoError(t, err, "crafted torn vlog tail must open")
	require.NoError(t, db.Close())

	// And a crafted vlog with a damaged middle record plus a valid record
	// after it must be rejected with ErrLogCorrupt.
	bad := append([]byte(nil), crafted.Bytes()...)
	// Rebuild without the half tail ambiguity: flip a byte inside record 1's
	// payload while record 2 remains intact after it.
	recs := b01541WalkValidFrames(bad)
	require.Greater(t, len(recs), 1)
	p := recs[0]
	r, ok := inspectRecord(bad, p)
	require.True(t, ok)
	bad[p+r.hlen+3] ^= 0xFF
	require.NoError(t, os.WriteFile(vlogPath, bad, 0o644))
	_, err = Open(b01541TestOptions(dir))
	require.Error(t, err)
	require.True(t, errors.Is(err, ErrLogCorrupt), "got %v", err)
}

// TestB01541WriteCrashCycle verifies the full lifecycle: recover a
// torn crash scene, continue writing through the recovered DB, close, crash a
// second time from a child, and reopen with all batches consistent.
func TestB01541WriteCrashCycle(t *testing.T) {
	const nA, nB, nC = 400, 200, 300
	dir := t.TempDir()

	// Cycle 1: crash scene A with a WAL tear.
	b01541RunChild(t, dir, "A", nA, false)
	wal := b01541NewestLogFile(t, dir, memFileExt)
	b01541TearWALLikeScript(t, wal)

	db, err := Open(b01541TestOptions(dir))
	require.NoError(t, err)
	require.Equal(t, (nA-1)*4, b01541CountAllKeys(t, db))
	b01541RequireBatchVisible(t, db, "A", nA-1, 4, false)

	// Continue writing batch B through the recovered DB.
	for i := 0; i < nB; i++ {
		err := db.Update(func(txn *Txn) error {
			return txn.Set(b01541UserKey("B", i, 0), b01541Value("B", i, 0, false))
		})
		require.NoError(t, err)
	}
	require.NoError(t, db.Close())

	// Cycle 2: a fresh crash child opens the recovered directory and writes C.
	b01541RunChild(t, dir, "C", nC, false)

	db2, err := Open(b01541TestOptions(dir))
	require.NoError(t, err)
	// A: all but the torn last txn; B: all; C: all (plain crash).
	b01541RequireBatchVisible(t, db2, "A", nA-1, 4, false)
	for i := 0; i < nB; i++ {
		key := b01541UserKey("B", i, 0)
		want := b01541Value("B", i, 0, false)
		var got []byte
		require.NoError(t, db2.View(func(txn *Txn) error {
			item, gerr := txn.Get(key)
			if gerr != nil {
				return gerr
			}
			return item.Value(func(v []byte) error { got = append(got, v...); return nil })
		}))
		require.True(t, bytes.Equal(got, want))
	}
	b01541RequireBatchVisible(t, db2, "C", nC, 4, false)
	require.NoError(t, db2.Close())
}

// TestB01541ScannerMalformedInputs ensures the scanner never panics on
// arbitrary corrupt bytes, including extreme length varints.
func TestB01541ScannerMalformedInputs(t *testing.T) {
	inputs := [][]byte{
		nil,
		{},
		{0},
		bytes.Repeat([]byte{0}, 64),
		bytes.Repeat([]byte{0xff}, 64),
		bytes.Repeat([]byte{0}, vlogHeaderSize),
		bytes.Repeat([]byte{0xff}, vlogHeaderSize+128),
		{0x40, 0x00, 0xff, 0xff, 0xff, 0xff, 0x0f, 0x00, 0x00},
		{0x80, 0x00, 0x80, 0x80, 0x80, 0x80, 0x01},
	}
	rng := rand.New(rand.NewSource(1234))
	for n := 0; n < 200; n++ {
		b := make([]byte, rng.Intn(4096))
		_, _ = rng.Read(b)
		inputs = append(inputs, b)
	}
	for _, in := range inputs {
		// Both modes must terminate and return a boolean verdict.
		_, _ = scanLogForCorruption(in, true)
		_, _ = scanLogForCorruption(in, false)
	}
}

// TestB01541ScannerClassification is a precise table test over buffers built
// with the real encoder.
func TestB01541ScannerClassification(t *testing.T) {
	build := func(records []*Entry, zeros int) []byte {
		var buf bytes.Buffer
		buf.Write(make([]byte, vlogHeaderSize))
		lf := &logFile{}
		off := uint32(vlogHeaderSize)
		for _, e := range records {
			n, err := lf.encodeEntry(&buf, e, off)
			require.NoError(t, err)
			off += uint32(n)
		}
		buf.Write(make([]byte, zeros))
		return buf.Bytes()
	}
	walTxn := func(ts uint64, j int, val string) *Entry {
		key := y.KeyWithTs([]byte(fmt.Sprintf("txn-%d-%d", ts, j)), ts)
		return &Entry{
			Key:   key,
			Value: []byte(val),
			meta:  bitTxn,
		}
	}
	fin := func(ts uint64) *Entry {
		return &Entry{
			Key:   y.KeyWithTs(txnKey, ts),
			Value: []byte(strconv.FormatUint(ts, 10)),
			meta:  bitFinTxn,
		}
	}

	// Healthy WAL: three complete transactions plus zero tail -> not corrupt.
	healthy := build([]*Entry{
		walTxn(1, 0, "aaaa"), walTxn(1, 1, "bbbb"), walTxn(1, 2, "cccc"), walTxn(1, 3, "dddd"), fin(1),
		walTxn(2, 0, "eeee"), walTxn(2, 1, "ffff"), walTxn(2, 2, "gggg"), walTxn(2, 3, "hhhh"), fin(2),
		walTxn(3, 0, "iiii"), walTxn(3, 1, "jjjj"), walTxn(3, 2, "kkkk"), walTxn(3, 3, "llll"), fin(3),
	}, 4096)
	corrupt, _ := scanLogForCorruption(healthy, true)
	require.False(t, corrupt)

	// Flip a payload byte in txn 1's first entry; txns 2 and 3 remain intact
	// -> corruption followed by intact committed transactions.
	mid := append([]byte(nil), healthy...)
	starts := b01541WalkValidFrames(mid)
	r, ok := inspectRecord(mid, starts[0])
	require.True(t, ok)
	mid[starts[0]+r.hlen+1] ^= 0xFF
	corrupt, detail := scanLogForCorruption(mid, true)
	require.True(t, corrupt, "expected corruption: %s", detail)

	// Script-tear shape: damage the last data entry of the last transaction but
	// leave its fin and the zero tail -> torn last transaction, recoverable.
	tear := append([]byte(nil), healthy...)
	lastData := starts[len(starts)-2] // last bitTxn entry (fin is last frame)
	tr, ok := inspectRecord(tear, lastData)
	require.True(t, ok)
	cut := lastData + tr.frameLen/2
	for i := cut; i < lastData+tr.frameLen; i++ {
		tear[i] = 0
	}
	corrupt, _ = scanLogForCorruption(tear, true)
	require.False(t, corrupt, "script-style tear of the final txn must be recoverable")

	// Flat vlog stream: valid records, one damaged middle record, valid after.
	vlogBuf := build([]*Entry{
		{Key: []byte("k1"), Value: bytes.Repeat([]byte("a"), 100)},
		{Key: []byte("k2"), Value: bytes.Repeat([]byte("b"), 100)},
		{Key: []byte("k3"), Value: bytes.Repeat([]byte("c"), 100)},
		{Key: []byte("k4"), Value: bytes.Repeat([]byte("d"), 100)},
	}, 4096)
	vbad := append([]byte(nil), vlogBuf...)
	vs := b01541WalkValidFrames(vbad)
	vr, _ := inspectRecord(vbad, vs[1])
	vbad[vs[1]+vr.hlen+2] ^= 0xFF
	corrupt, _ = scanLogForCorruption(vbad, false)
	require.True(t, corrupt)

	// Flat vlog: last record half-written then zeros -> torn tail, OK.
	vtorn := append([]byte(nil), vlogBuf...)
	last := vs[len(vs)-1]
	lr, _ := inspectRecord(vtorn, last)
	half := last + lr.frameLen/2
	vtorn = vtorn[:half]
	vtorn = append(vtorn, make([]byte, 256)...)
	corrupt, _ = scanLogForCorruption(vtorn, false)
	require.False(t, corrupt)

	// WAL with a whole 4 KiB page zeroed in the middle, with many intact
	// transactions after it -> middle damage, must be rejected.
	var many []*Entry
	for ts := uint64(1); ts <= 40; ts++ {
		for j := 0; j < 4; j++ {
			many = append(many, walTxn(ts, j, strings.Repeat("x", 200)))
		}
		many = append(many, fin(ts))
	}
	pageBuf := build(many, 0)
	pageStarts := b01541WalkValidFrames(pageBuf)
	require.Greater(t, len(pageStarts), 60)
	// Zero a 4 KiB window around the middle of the written stream.
	winStart := pageStarts[len(pageStarts)/2]
	winEnd := winStart + 4096
	require.Less(t, winEnd, len(pageBuf))
	for i := winStart; i < winEnd; i++ {
		pageBuf[i] = 0
	}
	corrupt, detail = scanLogForCorruption(pageBuf, true)
	require.True(t, corrupt, "zeroed middle page must be detected as corruption: %s", detail)

	// The same zeroed page at the very tail (covering the last transaction and
	// nothing intact after it) is a torn tail and must be recoverable.
	tailBuf := build(many, 0)
	for i := len(tailBuf) - 4096; i < len(tailBuf); i++ {
		tailBuf[i] = 0
	}
	corrupt, _ = scanLogForCorruption(tailBuf, true)
	require.False(t, corrupt, "zeroed tail page is a torn tail")
}
