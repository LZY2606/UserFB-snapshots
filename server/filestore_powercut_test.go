// Copyright 2025 The NATS Authors
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

package server

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"math/rand"
	"os"
	"path/filepath"
	"strconv"
	"testing"
	"time"
)

// Power-cut replay used by the ops team.
//
// Each round: write a batch and delete some of it, stop cleanly (everything
// up to here has been synced), reopen and keep writing, then copy the store
// directory as it is on disk and tear the tail of the newest block the way an
// unsynced page does on power loss. The torn copy is reopened, written to
// again and reopened once more.
//
//	POWERCUT_SEED   rng seed (default 1)
//	POWERCUT_ROUNDS number of rounds (default 12)
func TestFileStorePowerCut(t *testing.T) {
	seed := envInt("POWERCUT_SEED", 1)
	rounds := envInt("POWERCUT_ROUNDS", 12)
	bad := 0
	for r := 0; r < rounds; r++ {
		rng := rand.New(rand.NewSource(int64(seed*1000 + r)))
		res, err := powerCutRound(t.TempDir(), rng)
		if err != nil {
			t.Fatalf("round %d: %v", r, err)
		}
		status := "ok"
		if res.problems() > 0 {
			status, bad = "MISMATCH", bad+1
		}
		fmt.Printf("round=%d cut=%s resurrected=%d lost=%d corrupt=%d state_off=%d %s\n",
			r, res.cut, res.resurrected, res.lost, res.corrupt, res.stateOff, status)
	}
	fmt.Printf("powercut rounds=%d bad=%d\n", rounds, bad)
	if bad > 0 {
		t.Fatalf("%d of %d rounds lost or resurrected messages", bad, rounds)
	}
}

// Rough write rate of the default stream configuration.
//
//	WRITE_RATE_MSGS number of messages (default 500)
func TestFileStoreWriteRate(t *testing.T) {
	n := envInt("WRITE_RATE_MSGS", 500)
	rate, err := measureWriteRate(t.TempDir(), n)
	if err != nil {
		t.Fatal(err)
	}
	fmt.Printf("store_rate=%.0f msgs/s (%d msgs, 128B payload)\n", rate, n)
}

func envInt(name string, def int) int {
	if v, err := strconv.Atoi(os.Getenv(name)); err == nil {
		return v
	}
	return def
}

type powerCutResult struct {
	cut                                   string
	resurrected, lost, corrupt, stateOff int
}

func (r powerCutResult) problems() int { return r.resurrected + r.lost + r.corrupt + r.stateOff }

func powerCutConfig(dir string) (FileStoreConfig, StreamConfig) {
	return FileStoreConfig{StoreDir: dir, BlockSize: 8 * 1024},
		StreamConfig{Name: "ORDERS", Subjects: []string{"orders.*"}, Storage: FileStorage}
}

func powerCutPayload(rng *rand.Rand) []byte {
	b := make([]byte, 24+rng.Intn(120))
	rng.Read(b)
	return b
}

func measureWriteRate(dir string, n int) (float64, error) {
	fcfg, scfg := powerCutConfig(dir)
	fcfg.BlockSize = defaultLargeBlockSize
	fs, err := newFileStore(fcfg, scfg)
	if err != nil {
		return 0, err
	}
	defer fs.Stop()
	msg := bytes.Repeat([]byte("z"), 128)
	start := time.Now()
	for i := 0; i < n; i++ {
		if _, _, err := fs.StoreMsg(fmt.Sprintf("orders.%d", i%16), nil, msg); err != nil {
			return 0, err
		}
	}
	return float64(n) / time.Since(start).Seconds(), nil
}

func powerCutRound(base string, rng *rand.Rand) (res powerCutResult, err error) {
	live := filepath.Join(base, "live")
	fcfg, scfg := powerCutConfig(live)

	// Phase 1: writes and deletes, then a clean stop.
	fs, err := newFileStore(fcfg, scfg)
	if err != nil {
		return res, err
	}
	want := map[uint64][]byte{}
	deleted := map[uint64]bool{}
	n1 := 80 + rng.Intn(120)
	var last uint64
	for i := 0; i < n1; i++ {
		p := powerCutPayload(rng)
		seq, _, err := fs.StoreMsg(fmt.Sprintf("orders.%d", rng.Intn(6)), nil, p)
		if err != nil {
			return res, err
		}
		want[seq], last = p, seq
		// Consumers ack and delete as we go.
		if rng.Intn(100) < 20 {
			victim := 1 + uint64(rng.Int63n(int64(last)))
			if _, ok := want[victim]; ok {
				if _, err := fs.RemoveMsg(victim); err != nil {
					return res, err
				}
				delete(want, victim)
				deleted[victim] = true
			}
		}
	}
	if err := fs.Stop(); err != nil {
		return res, err
	}

	// Phase 2: reopen and keep writing, nothing synced after this point.
	fs, err = newFileStore(fcfg, scfg)
	if err != nil {
		return res, err
	}
	lastBlk, syncedSize := newestBlock(live)
	pending := map[uint64][]byte{}
	n2 := 2 + rng.Intn(10)
	for i := 0; i < n2; i++ {
		p := powerCutPayload(rng)
		seq, _, err := fs.StoreMsg(fmt.Sprintf("orders.%d", rng.Intn(6)), nil, p)
		if err != nil {
			return res, err
		}
		pending[seq] = p
	}

	// Copy what is on disk now and tear the copy.
	torn := filepath.Join(base, "torn")
	if err := copyDir(live, torn); err != nil {
		return res, err
	}
	fs.Stop()
	blk, size := newestBlock(torn)
	if blk == "" || filepath.Base(blk) != filepath.Base(lastBlk) || size <= syncedSize {
		res.cut = "none"
	} else {
		at := syncedSize + 1 + rng.Int63n(size-syncedSize-1)
		if err := os.Truncate(blk, at); err != nil {
			return res, err
		}
		res.cut = fmt.Sprintf("%d/%d", at, size)
		if rng.Intn(2) == 0 {
			// Unwritten page tail reads back as zeros.
			pad := 4096 - at%4096
			f, err := os.OpenFile(blk, os.O_WRONLY|os.O_APPEND, 0640)
			if err != nil {
				return res, err
			}
			f.Write(make([]byte, pad))
			f.Close()
			res.cut += "+z"
		}
	}

	tcfg, _ := powerCutConfig(torn)
	check := func(fs *fileStore, extra map[uint64][]byte) {
		var sm StoreMsg
		for seq, p := range want {
			m, err := fs.LoadMsg(seq, &sm)
			if err != nil {
				res.lost++
			} else if !bytes.Equal(m.msg, p) {
				res.corrupt++
			}
		}
		for seq := range deleted {
			if _, err := fs.LoadMsg(seq, &sm); err == nil {
				res.resurrected++
			}
		}
		for seq, p := range extra {
			if m, err := fs.LoadMsg(seq, &sm); err == nil && !bytes.Equal(m.msg, p) {
				res.corrupt++
			}
		}
		st := fs.State()
		var live uint64
		for seq := st.FirstSeq; seq <= st.LastSeq && seq > 0; seq++ {
			if _, err := fs.LoadMsg(seq, &sm); err == nil {
				live++
			}
		}
		if live != st.Msgs {
			res.stateOff++
		}
	}

	// First open of the torn copy.
	fs, err = newFileStore(tcfg, scfg)
	if err != nil {
		return res, err
	}
	check(fs, pending)
	var sm StoreMsg
	for seq, p := range pending {
		if m, err := fs.LoadMsg(seq, &sm); err == nil && bytes.Equal(m.msg, p) {
			want[seq] = p
		}
	}
	// Phase 3: write after recovery, clean stop, reopen.
	for i := 0; i < 5+rng.Intn(10); i++ {
		p := powerCutPayload(rng)
		seq, _, err := fs.StoreMsg(fmt.Sprintf("orders.%d", rng.Intn(6)), nil, p)
		if err != nil {
			return res, err
		}
		want[seq] = p
	}
	if err := fs.Stop(); err != nil {
		return res, err
	}
	fs, err = newFileStore(tcfg, scfg)
	if err != nil {
		return res, err
	}
	check(fs, nil)
	fs.Stop()
	return res, nil
}

func newestBlock(dir string) (string, int64) {
	ents, _ := os.ReadDir(filepath.Join(dir, msgDir))
	best, bestIdx := "", -1
	for _, e := range ents {
		var idx int
		if n, err := fmt.Sscanf(e.Name(), blkScan, &idx); err == nil && n == 1 && filepath.Ext(e.Name()) == ".blk" && idx > bestIdx {
			best, bestIdx = filepath.Join(dir, msgDir, e.Name()), idx
		}
	}
	if best == "" {
		return "", 0
	}
	fi, err := os.Stat(best)
	if err != nil {
		return "", 0
	}
	return best, fi.Size()
}

func copyDir(src, dst string) error {
	return filepath.Walk(src, func(p string, fi os.FileInfo, err error) error {
		if err != nil {
			return err
		}
		rel, _ := filepath.Rel(src, p)
		out := filepath.Join(dst, rel)
		if fi.IsDir() {
			return os.MkdirAll(out, 0750)
		}
		in, err := os.Open(p)
		if err != nil {
			if errors.Is(err, os.ErrNotExist) {
				return nil
			}
			return err
		}
		defer in.Close()
		o, err := os.Create(out)
		if err != nil {
			return err
		}
		defer o.Close()
		_, err = io.Copy(o, in)
		return err
	})
}
