// rplcrash reproduces what operators see after the replication log host loses
// power: it writes logs through rpl.FileStore, copies the log directory without
// a clean Close (what is on disk after kill -9), damages the tail the way a
// half-finished write does, and reopens the copy.
//
//	go run -mod=vendor ./cmd/rplcrash
package main

import (
	"bytes"
	"flag"
	"fmt"
	"io"
	"io/ioutil"
	"os"
	"path/filepath"
	"sort"
	"sync"
	"sync/atomic"
	"time"

	"github.com/ledisdb/ledisdb/config"
	"github.com/ledisdb/ledisdb/rpl"
	slog "github.com/siddontang/go/log"
)

func payload(id uint64) []byte {
	b := make([]byte, 12+int(id%40))
	for i := range b {
		b[i] = byte(id*31 + uint64(i))
	}
	return b
}

func newCfg(maxSize int64) *config.Config {
	cfg := config.NewConfigDefault()
	cfg.Replication.UseMmap = false
	cfg.Replication.MaxLogFileSize = maxSize
	return cfg
}

func store(s *rpl.FileStore, from, to uint64) {
	for id := from; id <= to; id++ {
		l := rpl.Log{ID: id, CreateTime: uint32(time.Now().Unix()), Data: payload(id)}
		if err := s.StoreLog(&l); err != nil {
			fmt.Println("store:", err)
			os.Exit(1)
		}
	}
}

// snapshot copies the files as they are right now (no Close, no magic).
func snapshot(src, dst string) {
	os.MkdirAll(dst, 0755)
	fs, _ := ioutil.ReadDir(src)
	for _, f := range fs {
		in, _ := os.Open(filepath.Join(src, f.Name()))
		out, _ := os.Create(filepath.Join(dst, f.Name()))
		io.Copy(out, in)
		in.Close()
		out.Close()
	}
}

func newestData(dir string) string {
	m, _ := filepath.Glob(filepath.Join(dir, "*.data"))
	sort.Strings(m)
	return m[len(m)-1]
}

func reopen(dir string, maxSize int64) (*rpl.FileStore, time.Duration, error) {
	t0 := time.Now()
	s, err := rpl.NewFileStore(dir, newCfg(maxSize))
	return s, time.Since(t0), err
}

func tornTail(root string) {
	dir := filepath.Join(root, "torn")
	s, _ := rpl.NewFileStore(dir, newCfg(64<<10))
	store(s, 1, 3000)
	s.Sync()
	store(s, 3001, 3001) // the write that was in flight
	img := filepath.Join(root, "torn-img")
	snapshot(dir, img)
	s.Close()
	f := newestData(img)
	st, _ := os.Stat(f)
	os.Truncate(f, st.Size()-5) // last record only partly reached the disk

	r, _, err := reopen(img, 64<<10)
	if err != nil {
		fmt.Printf("[torn tail]       reopen failed: %v\n", err)
		return
	}
	defer r.Close()
	last, _ := r.LastID()
	var l rpl.Log
	msg := "ok"
	if err := r.GetLog(last, &l); err != nil {
		msg = "GetLog: " + err.Error()
	} else if !bytes.Equal(l.Data, payload(last)) {
		msg = fmt.Sprintf("log %d content differs from what was written", last)
	}
	fmt.Printf("[torn tail]       synced up to 3000, LastID after reopen = %d, %s\n", last, msg)
}

func afterRotate(root string) {
	dir := filepath.Join(root, "rot")
	s, _ := rpl.NewFileStore(dir, newCfg(4096))
	id := uint64(1)
	n0, _ := filepath.Glob(filepath.Join(dir, "*.data"))
	for {
		store(s, id, id)
		n, _ := filepath.Glob(filepath.Join(dir, "*.data"))
		if len(n) > len(n0) && len(n0) > 0 {
			break
		}
		n0 = n
		id++
	}
	s.Sync()
	img := filepath.Join(root, "rot-img")
	snapshot(dir, img)
	s.Close()
	os.Truncate(newestData(img), 9) // power went away while the first record of the new file was written

	r, _, err := reopen(img, 4096)
	if err != nil {
		fmt.Printf("[after rotation]  synced up to %d, reopen failed: %v\n", id-1, err)
		return
	}
	last, _ := r.LastID()
	r.Close()
	fmt.Printf("[after rotation]  synced up to %d, LastID after reopen = %d\n", id-1, last)
}

func bigTable(root string, n uint64) {
	dir := filepath.Join(root, "big")
	s, _ := rpl.NewFileStore(dir, newCfg(256<<20))
	store(s, 1, n)
	s.Sync()
	img := filepath.Join(root, "big-img")
	snapshot(dir, img)
	s.Close()
	r, d, err := reopen(img, 256<<20)
	if err != nil {
		fmt.Printf("[recovery time]   reopen failed: %v\n", err)
		return
	}
	last, _ := r.LastID()
	r.Close()
	fmt.Printf("[recovery time]   %d logs in the unclosed table, reopen took %v (LastID %d)\n", n, d.Round(time.Millisecond), last)
}

func follow(root string, d time.Duration) {
	dir := filepath.Join(root, "follow")
	s, _ := rpl.NewFileStore(dir, newCfg(2048))
	defer s.Close()
	var pub uint64
	var behind, missing int64
	stop := make(chan struct{})
	var wg sync.WaitGroup
	wg.Add(2)
	go func() {
		defer wg.Done()
		for id := uint64(1); ; id++ {
			select {
			case <-stop:
				return
			default:
			}
			store(s, id, id)
			atomic.StoreUint64(&pub, id)
		}
	}()
	go func() {
		defer wg.Done()
		var l rpl.Log
		for {
			select {
			case <-stop:
				return
			default:
			}
			p := atomic.LoadUint64(&pub)
			if p == 0 {
				continue
			}
			if last, _ := s.LastID(); last < p {
				atomic.AddInt64(&behind, 1)
			}
			if err := s.GetLog(p, &l); err != nil {
				atomic.AddInt64(&missing, 1)
			}
		}
	}()
	time.Sleep(d)
	close(stop)
	wg.Wait()
	fmt.Printf("[tail follow]     %d logs written; LastID behind a stored log %d times, GetLog of a stored log failed %d times\n",
		atomic.LoadUint64(&pub), behind, missing)
}

func main() {
	n := flag.Uint64("n", 100000, "logs in the unclosed table for the recovery-time check")
	flag.Parse()
	slog.SetLevel(slog.LevelFatal)
	root, _ := ioutil.TempDir("", "rplcrash")
	defer os.RemoveAll(root)
	tornTail(root)
	afterRotate(root)
	bigTable(root, *n)
	follow(root, 500*time.Millisecond)
}
