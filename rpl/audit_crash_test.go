package rpl

import (
	"bytes"
	"fmt"
	"io/ioutil"
	"math/rand"
	"os"
	"path/filepath"
	"testing"
	"time"

	"github.com/ledisdb/ledisdb/config"
)

func auditCfg(maxSize int64) *config.Config {
	cfg := config.NewConfigDefault()
	cfg.Replication.UseMmap = false
	cfg.Replication.MaxLogFileSize = maxSize
	return cfg
}

func pbytes(id uint64) []byte {
	b := make([]byte, 12+int(id%40))
	for i := range b {
		b[i] = byte(id*31 + uint64(i))
	}
	return b
}

func put(s *FileStore, from, to uint64) error {
	for id := from; id <= to; id++ {
		l := Log{ID: id, CreateTime: uint32(1000 + id/100), Data: pbytes(id)}
		if err := s.StoreLog(&l); err != nil {
			return err
		}
	}
	return nil
}

func snapDir(t *testing.T, src string) string {
	dst, err := ioutil.TempDir("", "crash")
	if err != nil {
		t.Fatal(err)
	}
	fs, _ := ioutil.ReadDir(src)
	for _, f := range fs {
		bs, err := ioutil.ReadFile(filepath.Join(src, f.Name()))
		if err != nil {
			t.Fatal(err)
		}
		if err := ioutil.WriteFile(filepath.Join(dst, f.Name()), bs, 0644); err != nil {
			t.Fatal(err)
		}
	}
	return dst
}

func verifyRange(t *testing.T, s *FileStore, from, to uint64) {
	t.Helper()
	for id := from; id <= to; id++ {
		var l Log
		if err := s.GetLog(id, &l); err != nil {
			t.Fatalf("GetLog(%d): %v", id, err)
		}
		if l.ID != id || !bytes.Equal(l.Data, pbytes(id)) {
			t.Fatalf("log %d content mismatch", id)
		}
	}
}

func TestAuditTornTailEverywhere(t *testing.T) {
	dir, _ := ioutil.TempDir("", "src")
	defer os.RemoveAll(dir)
	s, _ := NewFileStore(dir, auditCfg(64<<10))
	put(s, 1, 3000)
	s.Sync()
	put(s, 3001, 3001)
	img := snapDir(t, dir)
	s.Close()

	// The last record lives in the newest (still active) table.
	names, _ := filepath.Glob(filepath.Join(img, "*.data"))
	idx := len(names) // indices start at 1
	if idx < 1 {
		t.Fatal("no data file")
	}
	data := fmtTableDataName(img, int64(idx))
	st, _ := os.Stat(data)
	full := st.Size()
	// The last record starts at size-5-len(record)
	rlen := int64(LogHeadSize + len(pbytes(3001)))
	start := full - rlen

	for cut := start; cut <= full; cut++ {
		t.Run(fmt.Sprintf("cut%d", cut), func(t *testing.T) {
			d := snapDir(t, img)
			defer os.RemoveAll(d)
			if err := os.Truncate(fmtTableDataName(d, int64(idx)), cut); err != nil {
				t.Fatal(err)
			}
			r, err := NewFileStore(d, auditCfg(64<<10))
			if err != nil {
				t.Fatal(err)
			}
			defer r.Close()
			last, _ := r.LastID()
			if last < 3000 || last > 3001 {
				t.Fatalf("cut %d LastID %d", cut, last)
			}
			verifyRange(t, r, 1, 3000)
			if last == 3001 {
				verifyRange(t, r, 3001, 3001)
			}
			// can keep writing
			if err := put(r, last+1, last+50); err != nil {
				t.Fatal(err)
			}
			r.Sync()
			verifyRange(t, r, 1, last+50)
		})
	}
}

func TestAuditGarbageAndPadding(t *testing.T) {
	dir, _ := ioutil.TempDir("", "src")
	defer os.RemoveAll(dir)
	s, _ := NewFileStore(dir, auditCfg(64<<10))
	put(s, 1, 3000)
	s.Sync()
	put(s, 3001, 3001)
	img := snapDir(t, dir)
	s.Close()

	names, _ := filepath.Glob(filepath.Join(img, "*.data"))
	idx := len(names)

	rnd := rand.New(rand.NewSource(1))
	cases := map[string][]byte{
		"zeros":   make([]byte, 64),
		"garbage": func() []byte { b := make([]byte, 200); rnd.Read(b); b[0] = 0; return b }(),
		"olddata": func() []byte {
			// Valid heads with non monotonic ids.
			b := make([]byte, 0)
			for id := uint64(10); id < 12; id++ {
				l := Log{ID: id, Data: pbytes(id)}
				bs, _ := l.Marshal()
				b = append(b, bs...)
			}
			return b
		}(),
		"magicish": append(append(pbytes(3001), magic...), pbytes(3002)...),
	}

	for name, extra := range cases {
		t.Run(name, func(t *testing.T) {
			d := snapDir(t, img)
			defer os.RemoveAll(d)
			f, _ := os.OpenFile(fmtTableDataName(d, int64(idx)), os.O_APPEND|os.O_RDWR, 0644)
			f.Write(extra)
			f.Close()

			r, err := NewFileStore(d, auditCfg(64<<10))
			if err != nil {
				t.Fatal(err)
			}
			defer r.Close()
			last, _ := r.LastID()
			if last < 3000 {
				t.Fatalf("LastID %d", last)
			}
			verifyRange(t, r, 1, 3000)
			if err := put(r, last+1, last+30); err != nil {
				t.Fatal(err)
			}
			r.Sync()
			verifyRange(t, r, 1, last+30)
		})
	}
}

func TestAuditMetaDamaged(t *testing.T) {
	dir, _ := ioutil.TempDir("", "src")
	defer os.RemoveAll(dir)
	s, _ := NewFileStore(dir, auditCfg(64<<10))
	put(s, 1, 200)
	s.Sync()
	put(s, 201, 201)
	img := snapDir(t, dir)
	s.Close()

	for _, kind := range []string{"missing", "long", "short", "partial"} {
		t.Run(kind, func(t *testing.T) {
			d := snapDir(t, img)
			defer os.RemoveAll(d)
			m := fmtTableMetaName(d, 1)
			switch kind {
			case "missing":
				os.Remove(m)
			case "long":
				f, _ := os.OpenFile(m, os.O_APPEND|os.O_RDWR, 0644)
				f.Write([]byte{0xde, 0xad, 0xbe, 0xef})
				f.Close()
			case "short":
				st, _ := os.Stat(m)
				os.Truncate(m, st.Size()-4)
			case "partial":
				st, _ := os.Stat(m)
				os.Truncate(m, st.Size()-2)
			}
			r, err := NewFileStore(d, auditCfg(64<<10))
			if err != nil {
				t.Fatal(err)
			}
			defer r.Close()
			last, _ := r.LastID()
			if last < 200 {
				t.Fatalf("LastID %d", last)
			}
			verifyRange(t, r, 1, 200)
			if err := put(r, last+1, last+20); err != nil {
				t.Fatal(err)
			}
			verifyRange(t, r, 1, last+20)
		})
	}
}

func TestAuditRotateFirstRecordTorn(t *testing.T) {
	dir, _ := ioutil.TempDir("", "src")
	defer os.RemoveAll(dir)
	s, _ := NewFileStore(dir, auditCfg(4096))
	idx := int64(1)
	var n0 int
	for {
		if err := put(s, uint64(idx), uint64(idx)); err != nil {
			t.Fatal(err)
		}
		es, _ := ioutil.ReadDir(dir)
		if len(es) > n0 && n0 > 0 {
			break
		}
		n0 = len(es)
		idx++
	}
	s.Sync()
	newIndex := int64((n0 + 1) / 2)
	img := snapDir(t, dir)
	s.Close()

	for cut := int64(0); cut < 40; cut++ {
		d := snapDir(t, img)
		os.Truncate(fmtTableDataName(d, newIndex), cut)
		r, err := NewFileStore(d, auditCfg(4096))
		if err != nil {
			t.Fatalf("cut %d: %v", cut, err)
		}
		last, _ := r.LastID()
		if last < uint64(idx-1) {
			t.Fatalf("cut %d LastID %d < %d", cut, last, idx-1)
		}
		// write continues in the reopened (possibly empty) table
		next := last + 1
		if err := put(r, next, next+100); err != nil {
			t.Fatalf("cut %d write: %v", cut, err)
		}
		r.Sync()
		r.Close()
		r2, err := NewFileStore(d, auditCfg(4096))
		if err != nil {
			t.Fatalf("cut %d reopen2: %v", cut, err)
		}
		l2, _ := r2.LastID()
		if l2 < last {
			t.Fatalf("cut %d LastID moved back %d -> %d", cut, last, l2)
		}
		verifyRange(t, r2, next, next+100)
		r2.Close()
		os.RemoveAll(d)
	}
}

func TestAuditConcurrency(t *testing.T) {
	dir, _ := ioutil.TempDir("", "src")
	defer os.RemoveAll(dir)
	s, err := NewFileStore(dir, auditCfg(1024))
	if err != nil {
		t.Fatal(err)
	}
	done := make(chan struct{})
	var worst uint64
	go func() {
		for id := uint64(1); id <= 20000; id++ {
			l := Log{ID: id, CreateTime: uint32(time.Now().Unix()), Data: pbytes(id)}
			if err := s.StoreLog(&l); err != nil {
				t.Error(err)
				break
			}
		}
		close(done)
	}()
	go func() {
		for {
			select {
			case <-done:
				return
			default:
			}
			id, _ := s.LastID()
			if id < worst {
				t.Errorf("LastID went back %d -> %d", worst, id)
			}
			worst = id
		}
	}()
	go func() {
		for {
			select {
			case <-done:
				return
			default:
			}
			s.PurgeExpired(1)
		}
	}()
	<-done
	s.Close()
}
