// Copyright 2024 The LevelDB-Go and Pebble Authors. All rights reserved. Use
// of this source code is governed by a BSD-style license that can be found in
// the LICENSE file.

// walsoak drives the WAL manager through rotation, log recycling and simulated
// crashes, then replays what is left on disk.
//
//	go run ./cmd/walsoak                     # both phases, default schedule
//	go run ./cmd/walsoak -phase amp -logs 40
//	go run ./cmd/walsoak -phase crash -seed 7 -cycles 200
package main

import (
	"bytes"
	"encoding/binary"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"math/rand/v2"
	"os"
	"sync"

	"github.com/cockroachdb/pebble/wal"
)

var errCrashed = errors.New("walsoak: simulated crash")

// countingFS wraps wal.Default, counts bytes handed to the OS and can
// simulate a crash: from the crash point on, writes are lost (the first lost
// write may be torn) and syncs fail.
type countingFS struct {
	inner wal.FS

	mu       sync.Mutex
	bytes    int64
	writes   int64
	crashAt  int64 // index of the first lost write; -1 disables
	tear     float64
	crashed  bool
	reuses   int
	creates  int
	shrunken int
	reused   map[string]int64 // name -> size before reuse
}

func newCountingFS() *countingFS {
	return &countingFS{inner: wal.Default, crashAt: -1, reused: map[string]int64{}}
}

type countingFile struct {
	fs   *countingFS
	name string
	f    wal.File
}

func (fs *countingFS) Create(name string) (wal.File, error) {
	f, err := fs.inner.Create(name)
	if err != nil {
		return nil, err
	}
	fs.mu.Lock()
	fs.creates++
	fs.mu.Unlock()
	return &countingFile{fs: fs, name: name, f: f}, nil
}

func (fs *countingFS) ReuseForWrite(oldname, newname string) (wal.File, error) {
	var before int64
	if fi, err := fs.inner.Stat(oldname); err == nil {
		before = fi.Size()
	}
	f, err := fs.inner.ReuseForWrite(oldname, newname)
	if err != nil {
		return nil, err
	}
	fs.mu.Lock()
	fs.reuses++
	fs.reused[newname] = before
	fs.mu.Unlock()
	return &countingFile{fs: fs, name: newname, f: f}, nil
}

func (fs *countingFS) Open(name string) (io.ReadCloser, error) { return fs.inner.Open(name) }
func (fs *countingFS) Remove(name string) error                { return fs.inner.Remove(name) }
func (fs *countingFS) List(dir string) ([]string, error)       { return fs.inner.List(dir) }
func (fs *countingFS) Stat(name string) (os.FileInfo, error)   { return fs.inner.Stat(name) }

// admit decides how many bytes of a write of length n reach the file.
func (fs *countingFS) admit(n int) (int, bool) {
	fs.mu.Lock()
	defer fs.mu.Unlock()
	if fs.crashed {
		return 0, false
	}
	idx := fs.writes
	fs.writes++
	if fs.crashAt >= 0 && idx >= fs.crashAt {
		fs.crashed = true
		k := int(fs.tear * float64(n))
		fs.bytes += int64(k)
		return k, false
	}
	fs.bytes += int64(n)
	return n, true
}

func (f *countingFile) Write(p []byte) (int, error) {
	k, ok := f.fs.admit(len(p))
	if k > 0 {
		if _, err := f.f.Write(p[:k]); err != nil {
			return 0, err
		}
	}
	if !ok {
		return k, errCrashed
	}
	return len(p), nil
}

func (f *countingFile) WriteAt(p []byte, off int64) (int, error) {
	k, ok := f.fs.admit(len(p))
	if k > 0 {
		if _, err := f.f.WriteAt(p[:k], off); err != nil {
			return 0, err
		}
	}
	if !ok {
		return k, errCrashed
	}
	return len(p), nil
}

func (f *countingFile) Sync() error {
	f.fs.mu.Lock()
	crashed := f.fs.crashed
	f.fs.mu.Unlock()
	if crashed {
		return errCrashed
	}
	// Durability is modelled by the crash point, not by the OS.
	return nil
}

func (f *countingFile) Stat() (os.FileInfo, error) { return f.f.Stat() }

func (f *countingFile) Close() error {
	fi, err := f.f.Stat()
	f.fs.mu.Lock()
	if before, ok := f.fs.reused[f.name]; ok && err == nil && fi.Size() < before {
		f.fs.shrunken++
	}
	delete(f.fs.reused, f.name)
	f.fs.mu.Unlock()
	return f.f.Close()
}

type sizeDist struct {
	SmallMin, SmallMax int     // small records
	LargeMin, LargeMax int     // records spanning blocks
	LargeFrac          float64 // fraction of large records
}

func (d sizeDist) next(rng *rand.Rand) int {
	if rng.Float64() < d.LargeFrac {
		return d.LargeMin + rng.IntN(d.LargeMax-d.LargeMin+1)
	}
	return d.SmallMin + rng.IntN(d.SmallMax-d.SmallMin+1)
}

func makePayload(rng *rand.Rand, wn wal.NumWAL, idx, size int) []byte {
	p := make([]byte, max(size, 16))
	binary.LittleEndian.PutUint64(p[0:8], uint64(wn))
	binary.LittleEndian.PutUint64(p[8:16], uint64(idx))
	for i := 16; i < len(p); i++ {
		p[i] = byte(rng.Uint32())
	}
	return p
}

// syncRecord appends p and waits until it is durable.
func syncRecord(w *wal.Writer, p []byte) error {
	var wg sync.WaitGroup
	var err error
	wg.Add(1)
	if _, e := w.SyncRecord(p, &wg, &err); e != nil {
		wg.Done()
		return e
	}
	wg.Wait()
	return err
}

type ampResult struct {
	Payload  int64   `json:"payload_bytes"`
	Written  int64   `json:"written_bytes"`
	WriteAmp float64 `json:"write_amp"`
	Logs     int     `json:"logs"`
	Reused   int     `json:"reused_logs"`
	Shrunken int     `json:"shrunken_logs"`
	Replayed bool    `json:"replay_ok"`
}

// runAmp writes logs back to back, rotating at logSize and retiring each log
// as soon as the next one exists.
func runAmp(dir string, seed uint64, logs int, logSize int64, d sizeDist) (ampResult, error) {
	fs := newCountingFS()
	m, err := wal.Open(wal.Options{Dirname: dir, FS: fs, MaxNumRecyclableLogs: 4})
	if err != nil {
		return ampResult{}, err
	}
	rng := rand.New(rand.NewPCG(seed, seed^0x9e3779b97f4a7c15))
	var res ampResult
	var last [][]byte
	for i := 0; i < logs; i++ {
		wn := wal.NumWAL(i + 1)
		w, err := m.Create(wn)
		if err != nil {
			return res, err
		}
		last = last[:0]
		for idx := 0; w.Size() < logSize; idx++ {
			p := makePayload(rng, wn, idx, d.next(rng))
			if err := syncRecord(w, p); err != nil {
				return res, err
			}
			res.Payload += int64(len(p))
			last = append(last, p)
		}
		if err := w.Close(); err != nil {
			return res, err
		}
		if err := m.Obsolete(wn); err != nil {
			return res, err
		}
	}
	// The newest log must replay exactly.
	wn := wal.NumWAL(logs)
	f, err := m.OpenForRead(wn)
	if err != nil {
		return res, err
	}
	var got [][]byte
	err = wal.ReadAll(f, wn, func(rec []byte) error { got = append(got, rec); return nil })
	f.Close()
	if err != nil {
		return res, err
	}
	res.Replayed = len(got) == len(last)
	for i := 0; res.Replayed && i < len(got); i++ {
		res.Replayed = bytes.Equal(got[i], last[i])
	}
	res.Written = fs.bytes
	res.WriteAmp = float64(fs.bytes) / float64(res.Payload)
	res.Logs = logs
	res.Reused = fs.reuses
	res.Shrunken = fs.shrunken
	return res, nil
}

type written struct {
	data  []byte
	acked bool
}

type crashResult struct {
	Cycles       int      `json:"cycles"`
	Crashes      int      `json:"crashes"`
	AckedRecords int      `json:"acked_records"`
	Lost         int      `json:"lost_acked"`
	Phantom      int      `json:"phantom_records"`
	Mismatched   int      `json:"mismatched_records"`
	Reused       int      `json:"reused_logs"`
	Shrunken     int      `json:"shrunken_logs"`
	Examples     []string `json:"examples,omitempty"`
}

func (r *crashResult) note(format string, args ...any) {
	if len(r.Examples) < 8 {
		r.Examples = append(r.Examples, fmt.Sprintf(format, args...))
	}
}

// runCrash alternates between writing logs until a simulated crash and
// reopening the directory to replay and retire whatever survived.
func runCrash(dir string, seed uint64, cycles int, logSize int64, maxWrites int, d sizeDist) (crashResult, error) {
	rng := rand.New(rand.NewPCG(seed, seed^0x2545f4914f6cdd1d))
	expected := map[wal.NumWAL][]written{}
	next := wal.NumWAL(1)
	// minLive plays the role of the MANIFEST's minimum unflushed log number:
	// logs below it are obsolete and never replayed.
	minLive := wal.NumWAL(1)
	var res crashResult
	res.Cycles = cycles
	for c := 0; c <= cycles; c++ {
		fs := newCountingFS()
		m, err := wal.Open(wal.Options{Dirname: dir, FS: fs, MaxNumRecyclableLogs: 4})
		if err != nil {
			return res, err
		}
		if err := m.Obsolete(minLive); err != nil {
			return res, err
		}
		// Replay.
		for _, wn := range m.List() {
			f, err := m.OpenForRead(wn)
			if err != nil {
				return res, err
			}
			exp := expected[wn]
			i := 0
			err = wal.ReadAll(f, wn, func(rec []byte) error {
				switch {
				case i >= len(exp):
					res.Phantom++
					res.note("log %s: record %d recovered but never written (%d bytes)", wn, i, len(rec))
				case !bytes.Equal(rec, exp[i].data):
					res.Mismatched++
					res.note("log %s: record %d recovered with %d bytes, written with %d", wn, i, len(rec), len(exp[i].data))
				}
				i++
				return nil
			})
			f.Close()
			if err != nil {
				return res, fmt.Errorf("replay %s: %w", wn, err)
			}
			acked := 0
			for acked < len(exp) && exp[acked].acked {
				acked++
			}
			res.AckedRecords += acked
			if i < acked {
				res.Lost += acked - i
				res.note("log %s: %d acknowledged records, %d recovered", wn, acked, i)
			}
			delete(expected, wn)
		}
		minLive = next
		if err := m.Obsolete(minLive); err != nil {
			return res, err
		}
		if c == cycles {
			res.Reused += fs.reuses
			break
		}
		// Write until crash.
		fs.mu.Lock()
		fs.crashAt = fs.writes + 1 + int64(rng.IntN(maxWrites))
		if rng.IntN(4) != 0 {
			fs.tear = 0
		} else {
			fs.tear = rng.Float64()
		}
		fs.mu.Unlock()
		crashed := false
		for !crashed {
			wn := next
			next++
			w, err := m.Create(wn)
			if err != nil {
				if errors.Is(err, errCrashed) {
					crashed = true
					break
				}
				return res, err
			}
			for idx := 0; w.Size() < logSize; idx++ {
				p := makePayload(rng, wn, idx, d.next(rng))
				expected[wn] = append(expected[wn], written{data: p})
				if err := syncRecord(w, p); err != nil {
					crashed = true
					break
				}
				expected[wn][idx].acked = true
			}
			_ = w.Close()
			if !crashed {
				minLive = wn
				_ = m.Obsolete(minLive)
			}
		}
		res.Crashes++
		res.Reused += fs.reuses
		res.Shrunken += fs.shrunken
	}
	return res, nil
}

func main() {
	phase := flag.String("phase", "all", "amp, crash or all")
	seed := flag.Uint64("seed", 1, "random seed")
	logs := flag.Int("logs", 24, "logs to write in the amp phase")
	cycles := flag.Int("cycles", 60, "crash cycles")
	logSize := flag.Int64("log-size", 256<<10, "rotate a log once it reaches this size")
	maxWrites := flag.Int("max-writes", 40, "crash within this many file writes")
	asJSON := flag.Bool("json", false, "print JSON")
	flag.Parse()

	d := sizeDist{SmallMin: 32, SmallMax: 2048, LargeMin: 24 << 10, LargeMax: 72 << 10, LargeFrac: 0.15}
	out := map[string]any{}
	if *phase == "amp" || *phase == "all" {
		dir, err := os.MkdirTemp("", "walsoak-amp-")
		check(err)
		r, err := runAmp(dir, *seed, *logs, *logSize, d)
		os.RemoveAll(dir)
		check(err)
		out["amp"] = r
		if !*asJSON {
			fmt.Printf("amp:   payload=%d written=%d write_amp=%.3f reused=%d/%d replay_ok=%v\n",
				r.Payload, r.Written, r.WriteAmp, r.Reused, r.Logs, r.Replayed)
		}
	}
	if *phase == "crash" || *phase == "all" {
		dir, err := os.MkdirTemp("", "walsoak-crash-")
		check(err)
		r, err := runCrash(dir, *seed, *cycles, *logSize, *maxWrites, d)
		os.RemoveAll(dir)
		check(err)
		out["crash"] = r
		if !*asJSON {
			fmt.Printf("crash: cycles=%d acked=%d lost=%d phantom=%d mismatched=%d reused=%d\n",
				r.Cycles, r.AckedRecords, r.Lost, r.Phantom, r.Mismatched, r.Reused)
			for _, e := range r.Examples {
				fmt.Println("  ", e)
			}
		}
	}
	if *asJSON {
		check(json.NewEncoder(os.Stdout).Encode(out))
	}
}

func check(err error) {
	if err != nil {
		fmt.Fprintln(os.Stderr, "walsoak:", err)
		os.Exit(1)
	}
}
