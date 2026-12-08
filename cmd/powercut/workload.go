package main

import (
	"bytes"
	"fmt"
	"hash/fnv"
	"math/rand"
	"sort"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"

	"github.com/syndtr/goleveldb/leveldb"
	"github.com/syndtr/goleveldb/leveldb/opt"
	"github.com/syndtr/goleveldb/leveldb/util"
)

const slots = 96

// Trial is one run: concurrent writers and snapshot readers on a fresh
// disk, a power cut, a restart, and a clean restart after a few more writes.
type Trial struct {
	Seed    int64  `json:"seed"`
	Cut     string `json:"cut"`
	Writers int    `json:"writers"`
	Batches int    `json:"batches"`
	Readers int    `json:"readers"`
	SyncPct int    `json:"sync_pct"`
	BigPct  int    `json:"big_pct"` // per-mille of writer 0 batches that exceed the write buffer
	BufKB   int    `json:"write_buffer_kb,omitempty"`
}

type Report struct {
	Trial       Trial    `json:"trial"`
	Cut         bool     `json:"cut_fired"`
	Ops         int64    `json:"ops"`
	Acked       int      `json:"acked"`
	AckedSync   int      `json:"acked_sync"`
	OpenFailed  int      `json:"open_failed"`
	LostAcked   int      `json:"lost_acked"`
	Holes       int      `json:"holes"`
	SnapErrors  int      `json:"snapshot_anomalies"`
	CleanErrors int      `json:"clean_restart"`
	Notes       []string `json:"notes,omitempty"`
}

func (r *Report) Bad() bool {
	return r.OpenFailed+r.LostAcked+r.Holes+r.SnapErrors+r.CleanErrors > 0
}

func (r *Report) note(format string, args ...interface{}) {
	if len(r.Notes) < 8 {
		r.Notes = append(r.Notes, fmt.Sprintf(format, args...))
	}
}

func trialOptions(t Trial) *opt.Options {
	o := dbOptions()
	if t.BufKB > 0 {
		o.WriteBuffer = t.BufKB << 10
	}
	return o
}

func dbOptions() *opt.Options {
	return &opt.Options{
		WriteBuffer:            32 << 10,
		CompactionTableSize:    32 << 10,
		CompactionL0Trigger:    2,
		CompactionTotalSize:    256 << 10,
		BlockCacheCapacity:     512 << 10,
		OpenFilesCacheCapacity: 128,
	}
}

func headKey(w int) []byte    { return []byte(fmt.Sprintf("w%02d/h", w)) }
func tailKey(w int) []byte    { return []byte(fmt.Sprintf("w%02d/t", w)) }
func slotKey(w, s int) []byte { return []byte(fmt.Sprintf("w%02d/s%03d", w, s)) }
func slotPrefix(w int) []byte { return []byte(fmt.Sprintf("w%02d/s", w)) }
func mix(a, b, c int64) int64 { return a*1000003 + b*7919 + c*104729 + 17 }
func valueOf(r *rand.Rand, w, i, s, n int) []byte {
	b := []byte(fmt.Sprintf("w%02d-i%06d-s%03d-", w, i, s))
	for len(b) < n {
		b = append(b, byte('a'+r.Intn(26)))
	}
	return b
}

type slotOp struct {
	slot  int
	value []byte // nil means delete
}

// batchOps is the deterministic content of batch i of writer w.
func batchOps(seed int64, w, i int, big bool) []slotOp {
	r := rand.New(rand.NewSource(mix(seed, int64(w), int64(i))))
	var ops []slotOp
	if big {
		for s := 0; s < slots; s++ {
			ops = append(ops, slotOp{s, valueOf(r, w, i, s, 420)})
		}
		return ops
	}
	n := 1 + r.Intn(3)
	for k := 0; k < n; k++ {
		s := r.Intn(slots)
		if r.Intn(10) < 7 {
			ops = append(ops, slotOp{s, valueOf(r, w, i, s, 40+r.Intn(360))})
		} else {
			ops = append(ops, slotOp{s, nil})
		}
	}
	return ops
}

func isBig(t Trial, w, i int) bool {
	if w != 0 || t.BigPct <= 0 {
		return false
	}
	r := rand.New(rand.NewSource(mix(t.Seed, 991, int64(i))))
	return r.Intn(1000) < t.BigPct
}

func isSync(t Trial, w, i int) bool {
	r := rand.New(rand.NewSource(mix(t.Seed, int64(w)+500, int64(i))))
	return r.Intn(100) < t.SyncPct
}

func stateHash(state map[int][]byte) uint64 {
	keys := make([]int, 0, len(state))
	for s := range state {
		keys = append(keys, s)
	}
	sort.Ints(keys)
	h := fnv.New64a()
	for _, s := range keys {
		fmt.Fprintf(h, "%d=%d:", s, len(state[s]))
		h.Write(state[s])
	}
	return h.Sum64()
}

// writer is the model of one client: its batches are applied in order.
type writer struct {
	id      int
	state   map[int][]byte
	hashes  []uint64 // hashes[i] = state hash after batch i
	issue   []int64  // ticket taken right before Write
	ack     []int64  // ticket taken right after Write returned nil (0 = not acked)
	durable []bool   // acked as durable (Sync or oversized batch)
}

func newWriter(id, n int) *writer {
	w := &writer{id: id, state: map[int][]byte{}, hashes: make([]uint64, n+1),
		issue: make([]int64, n+1), ack: make([]int64, n+1), durable: make([]bool, n+1)}
	w.hashes[0] = stateHash(w.state)
	return w
}

func (w *writer) apply(ops []slotOp) {
	for _, o := range ops {
		if o.value == nil {
			delete(w.state, o.slot)
		} else {
			w.state[o.slot] = o.value
		}
	}
}

func buildBatch(w, i int, ops []slotOp, hash uint64) *leveldb.Batch {
	b := new(leveldb.Batch)
	for _, o := range ops {
		if o.value == nil {
			b.Delete(slotKey(w, o.slot))
		} else {
			b.Put(slotKey(w, o.slot), o.value)
		}
	}
	b.Put(headKey(w), []byte(fmt.Sprintf("%d:%016x", i, hash)))
	b.Put(tailKey(w), []byte(strconv.Itoa(i)))
	return b
}

type view struct {
	get  func([]byte) ([]byte, error)
	iter func(*util.Range) (func() bool, func() ([]byte, []byte), func(), func() error)
}

func dbView(db *leveldb.DB) view {
	return view{
		get: func(k []byte) ([]byte, error) { return db.Get(k, nil) },
		iter: func(r *util.Range) (func() bool, func() ([]byte, []byte), func(), func() error) {
			it := db.NewIterator(r, nil)
			return it.Next, func() ([]byte, []byte) { return it.Key(), it.Value() }, it.Release, it.Error
		},
	}
}

func snapView(s *leveldb.Snapshot) view {
	return view{
		get: func(k []byte) ([]byte, error) { return s.Get(k, nil) },
		iter: func(r *util.Range) (func() bool, func() ([]byte, []byte), func(), func() error) {
			it := s.NewIterator(r, nil)
			return it.Next, func() ([]byte, []byte) { return it.Key(), it.Value() }, it.Release, it.Error
		},
	}
}

// observe reads writer w's keys from v and returns (batch index, consistent?).
func observe(v view, w int) (int, bool, error) {
	head, err := v.get(headKey(w))
	if err == leveldb.ErrNotFound {
		head = nil
	} else if err != nil {
		return 0, false, err
	}
	tail, err := v.get(tailKey(w))
	if err == leveldb.ErrNotFound {
		tail = nil
	} else if err != nil {
		return 0, false, err
	}
	next, kv, release, ierr := v.iter(util.BytesPrefix(slotPrefix(w)))
	state := map[int][]byte{}
	for next() {
		k, val := kv()
		s, perr := strconv.Atoi(string(bytes.TrimPrefix(k, slotPrefix(w))))
		if perr != nil {
			release()
			return 0, false, nil
		}
		state[s] = append([]byte(nil), val...)
	}
	release()
	if err := ierr(); err != nil {
		return 0, false, err
	}
	if head == nil {
		return 0, tail == nil && len(state) == 0, nil
	}
	parts := strings.SplitN(string(head), ":", 2)
	if len(parts) != 2 {
		return 0, false, nil
	}
	i, err1 := strconv.Atoi(parts[0])
	h, err2 := strconv.ParseUint(parts[1], 16, 64)
	if err1 != nil || err2 != nil || string(tail) != parts[0] {
		return i, false, nil
	}
	return i, h == stateHash(state), nil
}

// RunTrial executes one trial and reports every violated guarantee. It is
// meant to run in its own process: after the cut the old database is simply
// abandoned with its goroutines frozen on the dead device.
func RunTrial(t Trial) *Report {
	rep := &Report{Trial: t}
	plan, err := ParseCut(t.Cut)
	if err != nil {
		rep.note("bad cut: %v", err)
		rep.OpenFailed++
		return rep
	}
	disk := NewDisk(plan)
	live, err := leveldb.Open(disk, trialOptions(t))
	if err != nil {
		rep.note("initial open: %v", err)
		rep.OpenFailed++
		return rep
	}
	disk.Arm()

	var clock int64
	writers := make([]*writer, t.Writers)
	for w := range writers {
		writers[w] = newWriter(w, t.Batches)
	}
	done := make(chan struct{})
	var wg sync.WaitGroup
	for w := range writers {
		wg.Add(1)
		go func(wr *writer) {
			defer wg.Done()
			for i := 1; i <= t.Batches; i++ {
				big := isBig(t, wr.id, i)
				ops := batchOps(t.Seed, wr.id, i, big)
				wr.apply(ops)
				b := buildBatch(wr.id, i, ops, stateHash(wr.state))
				sync := isSync(t, wr.id, i)
				atomic.StoreInt64(&wr.issue[i], atomic.AddInt64(&clock, 1))
				if err := live.Write(b, &opt.WriteOptions{Sync: sync}); err != nil {
					return
				}
				wr.durable[i] = sync || big
				atomic.StoreInt64(&wr.ack[i], atomic.AddInt64(&clock, 1))
			}
		}(writers[w])
	}
	go func() {
		wg.Wait()
		close(done)
	}()
	stop := make(chan struct{})
	var snapBad int64
	for r := 0; r < t.Readers; r++ {
		go func() {
			for {
				select {
				case <-stop:
					return
				default:
				}
				snap, err := live.GetSnapshot()
				if err != nil {
					return
				}
				for w := 0; w < t.Writers; w++ {
					_, ok, err := observe(snapView(snap), w)
					if err != nil {
						break
					}
					if !ok {
						atomic.AddInt64(&snapBad, 1)
					}
				}
				snap.Release()
			}
		}()
	}
	select {
	case <-done:
	case <-disk.PowerLost():
		rep.Cut = true
	}
	disk.Cut()
	close(stop)
	rep.Ops = disk.Ops()
	if n := atomic.LoadInt64(&snapBad); n > 0 {
		rep.SnapErrors += int(n)
		rep.note("%d snapshot reads saw a partially applied batch", n)
	}
	acked := make([][]int64, len(writers))
	issued := make([][]int64, len(writers))
	for w, wr := range writers {
		acked[w] = make([]int64, t.Batches+1)
		issued[w] = make([]int64, t.Batches+1)
		for i := 1; i <= t.Batches; i++ {
			issued[w][i] = atomic.LoadInt64(&wr.issue[i])
			acked[w][i] = atomic.LoadInt64(&wr.ack[i])
			if acked[w][i] != 0 {
				rep.Acked++
				if wr.durable[i] {
					rep.AckedSync++
				}
			}
		}
	}

	// Restart on what the medium kept.
	after := disk.AfterPowerLoss(rand.New(rand.NewSource(t.Seed ^ 0x5eed)))
	db, err := leveldb.Open(after, trialOptions(t))
	if err != nil {
		rep.OpenFailed++
		rep.note("open after power loss: %v", err)
		return rep
	}
	got := make([]int, t.Writers)
	for w, wr := range writers {
		i, ok, err := observe(dbView(db), w)
		if err != nil {
			rep.OpenFailed++
			rep.note("read after restart: %v", err)
			db.Close()
			return rep
		}
		if !ok || i < 0 || i > t.Batches || (i > 0 && issued[w][i] == 0) {
			rep.Holes++
			rep.note("writer %d: recovered keys are not the state after any prefix of its batches (head=%d)", w, i)
			got[w] = -1
			continue
		}
		got[w] = i
		last := 0
		for k := 1; k <= t.Batches; k++ {
			if acked[w][k] != 0 && wr.durable[k] {
				last = k
			}
		}
		if i < last {
			rep.LostAcked++
			rep.note("writer %d: batch %d was acknowledged as durable, restart shows %d", w, last, i)
		}
	}
	// A batch acknowledged before another batch was issued must survive if
	// that later batch did.
	for w := range writers {
		if got[w] <= 0 {
			continue
		}
		cutoff := issued[w][got[w]]
		for v := range writers {
			if v == w || got[v] < 0 {
				continue
			}
			need := 0
			for k := 1; k <= t.Batches; k++ {
				if acked[v][k] != 0 && acked[v][k] < cutoff {
					need = k
				}
			}
			if got[v] < need {
				rep.Holes++
				rep.note("writer %d batch %d survived but writer %d batch %d (acknowledged earlier) did not", w, got[w], v, need)
			}
		}
	}
	if rep.Bad() {
		db.Close()
		return rep
	}

	// Keep going on the recovered database, then restart cleanly. The old
	// writer goroutines may still be alive (frozen), so use fresh models.
	for w := range writers {
		model := newWriter(w, 0)
		for k := 1; k <= got[w]; k++ {
			model.apply(batchOps(t.Seed, w, k, isBig(t, w, k)))
		}
		for k := 1; k <= 12; k++ {
			i := t.Batches + k
			ops := batchOps(t.Seed+1, w, i, false)
			model.apply(ops)
			if err := db.Write(buildBatch(w, i, ops, stateHash(model.state)), &opt.WriteOptions{Sync: k%5 == 0}); err != nil {
				rep.CleanErrors++
				rep.note("write after restart: %v", err)
				db.Close()
				return rep
			}
		}
	}
	if err := db.Close(); err != nil {
		rep.CleanErrors++
		rep.note("close: %v", err)
		return rep
	}
	db, err = leveldb.Open(after, trialOptions(t))
	if err != nil {
		rep.CleanErrors++
		rep.note("clean reopen: %v", err)
		return rep
	}
	defer db.Close()
	for w := range writers {
		i, ok, err := observe(dbView(db), w)
		if err != nil || !ok || i != t.Batches+12 {
			rep.CleanErrors++
			rep.note("writer %d after clean restart: head=%d consistent=%v err=%v", w, i, ok, err)
		}
	}
	return rep
}
