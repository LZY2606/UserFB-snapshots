package bbolt

import (
	"bytes"
	"fmt"
	"hash/fnv"
	"math/rand"
	"os"
	"path/filepath"
	"sync"
	"testing"
)

func openTestDB(t *testing.T, path string, opts *Options) *DB {
	t.Helper()
	if opts == nil {
		opts = &Options{NoSync: true, InitialMmapSize: 1 << 30}
	}
	db, err := Open(path, 0o600, opts)
	if err != nil {
		t.Fatalf("open: %v", err)
	}
	return db
}

// snapshotAll reads every key in the root bucket through tx and returns a
// stable digest plus the count.
func snapshotAll(t *testing.T, tx *Tx, name []byte) (uint64, int) {
	t.Helper()
	b := tx.Bucket(name)
	if b == nil {
		t.Fatal("bucket missing")
	}
	c := b.Cursor()
	h := fnv.New64a()
	n := 0
	for k, v := c.First(); k != nil; k, v = c.Next() {
		h.Write(k)
		h.Write([]byte{0})
		h.Write(v)
		h.Write([]byte{1})
		n++
	}
	return h.Sum64(), n
}

// TestLongReaderReuseNoFreelistSync exercises recycling with the freelist
// reconstructed by scanning on open, including a reopen + Check.
func TestLongReaderReuseNoFreelistSync(t *testing.T) {
	for _, ft := range []FreelistType{FreelistArrayType, FreelistMapType} {
		t.Run(string(ft), func(t *testing.T) {
			dir, _ := os.MkdirTemp("", "nfl")
			defer os.RemoveAll(dir)
			path := filepath.Join(dir, "t.db")
			db := openTestDB(t, path, &Options{
				NoSync: true, NoFreelistSync: true,
				FreelistType: ft, InitialMmapSize: 1 << 30,
			})
			rng := rand.New(rand.NewSource(7))
			bk := []byte("kv")
			for lo := 0; lo < 2000; lo += 500 {
				if err := db.Update(func(tx *Tx) error {
					b, _ := tx.CreateBucketIfNotExists(bk)
					for i := lo; i < lo+500; i++ {
						if err := b.Put([]byte(fmt.Sprintf("k%05d", i)), []byte("v")); err != nil {
							return err
						}
					}
					return nil
				}); err != nil {
					t.Fatal(err)
				}
			}
			backup, err := db.Begin(false)
			if err != nil {
				t.Fatal(err)
			}
			want, _ := snapshotAll(t, backup, bk)
			for c := 0; c < 1500; c++ {
				if err := db.Update(func(tx *Tx) error {
					b := tx.Bucket(bk)
					for j := 0; j < 3; j++ {
						k := []byte(fmt.Sprintf("k%05d", rng.Intn(2000)))
						if err := b.Put(k, []byte(fmt.Sprintf("val%d", c))); err != nil {
							return err
						}
					}
					return nil
				}); err != nil {
					t.Fatal(err)
				}
				if got, _ := snapshotAll(t, backup, bk); got != want {
					t.Fatalf("commit %d: backup snapshot changed", c)
				}
			}
			backup.Rollback()
			if err := db.Close(); err != nil {
				t.Fatal(err)
			}

			db2 := openTestDB(t, path, &Options{NoSync: true, NoFreelistSync: true, FreelistType: ft})
			defer db2.Close()
			if err := db2.View(func(tx *Tx) error {
				for e := range tx.Check() {
					return e
				}
				return nil
			}); err != nil {
				t.Fatalf("check after reopen: %v", err)
			}
		})
	}
}

// TestDeletesDoNotResurrect makes sure freed/reused pages never bring back
// deleted keys and that deletes survive a reopen while a long reader is open.
func TestDeletesDoNotResurrect(t *testing.T) {
	for _, ft := range []FreelistType{FreelistArrayType, FreelistMapType} {
		t.Run(string(ft), func(t *testing.T) {
			dir, _ := os.MkdirTemp("", "del")
			defer os.RemoveAll(dir)
			path := filepath.Join(dir, "t.db")
			db := openTestDB(t, path, &Options{NoSync: true, FreelistType: ft, InitialMmapSize: 1 << 30})
			bk := []byte("kv")
			if err := db.Update(func(tx *Tx) error {
				b, _ := tx.CreateBucket(bk)
				for i := 0; i < 3000; i++ {
					if err := b.Put([]byte(fmt.Sprintf("k%05d", i)), []byte("v")); err != nil {
						return err
					}
				}
				return nil
			}); err != nil {
				t.Fatal(err)
			}
			backup, _ := db.Begin(false)
			wantSum, wantN := snapshotAll(t, backup, bk)

			deleted := map[string]bool{}
			rng := rand.New(rand.NewSource(11))
			for c := 0; c < 1200; c++ {
				if err := db.Update(func(tx *Tx) error {
					b := tx.Bucket(bk)
					for j := 0; j < 4; j++ {
						k := []byte(fmt.Sprintf("k%05d", rng.Intn(3000)))
						if rng.Intn(3) == 0 {
							if err := b.Delete(k); err != nil {
								return err
							}
							deleted[string(k)] = true
						} else {
							if err := b.Put(k, []byte(fmt.Sprintf("u%d", c))); err != nil {
								return err
							}
							delete(deleted, string(k))
						}
					}
					return nil
				}); err != nil {
					t.Fatal(err)
				}
				if got, n := snapshotAll(t, backup, bk); got != wantSum || n != wantN {
					t.Fatalf("commit %d: backup snapshot changed (got n=%d want %d)", c, n, wantN)
				}
			}
			backup.Rollback()
			if err := db.Close(); err != nil {
				t.Fatal(err)
			}
			db2 := openTestDB(t, path, &Options{NoSync: true, FreelistType: ft})
			defer db2.Close()
			if err := db2.View(func(tx *Tx) error {
				for e := range tx.Check() {
					return e
				}
				b := tx.Bucket(bk)
				for k := range deleted {
					if v := b.Get([]byte(k)); v != nil {
						return fmt.Errorf("deleted key %q resurrected with %q", k, v)
					}
				}
				return nil
			}); err != nil {
				t.Fatal(err)
			}
		})
	}
}

// TestSameTxidReaders verifies reference-counted pinning when several readers
// share one txid: closing one must not release pages the others still need.
func TestSameTxidReaders(t *testing.T) {
	for _, ft := range []FreelistType{FreelistArrayType, FreelistMapType} {
		t.Run(string(ft), func(t *testing.T) {
			dir, _ := os.MkdirTemp("", "same")
			defer os.RemoveAll(dir)
			db := openTestDB(t, filepath.Join(dir, "t.db"),
				&Options{NoSync: true, FreelistType: ft, InitialMmapSize: 1 << 30})
			defer db.Close()
			bk := []byte("kv")
			put := func() {
				if err := db.Update(func(tx *Tx) error {
					b, _ := tx.CreateBucketIfNotExists(bk)
					return b.Put([]byte("a"), bytes.Repeat([]byte("x"), 200))
				}); err != nil {
					t.Fatal(err)
				}
			}
			put()
			r1, _ := db.Begin(false)
			r2, _ := db.Begin(false) // same txid as r1
			if r1.ID() != r2.ID() {
				t.Fatalf("expected same txid, got %d vs %d", r1.ID(), r2.ID())
			}
			// Many rewrites recycle pages; r1 and r2 both pin the snapshot.
			for c := 0; c < 500; c++ {
				if err := db.Update(func(tx *Tx) error {
					return tx.Bucket(bk).Put([]byte("a"), bytes.Repeat([]byte{byte(c)}, 200))
				}); err != nil {
					t.Fatal(err)
				}
			}
			r1.Rollback() // r2 still open, snapshot must stay intact
			for c := 0; c < 500; c++ {
				if err := db.Update(func(tx *Tx) error {
					return tx.Bucket(bk).Put([]byte("a"), bytes.Repeat([]byte{byte(255 - c%26)}, 200))
				}); err != nil {
					t.Fatal(err)
				}
			}
			if v := r2.Bucket(bk).Get([]byte("a")); !bytes.Equal(v, bytes.Repeat([]byte("x"), 200)) {
				t.Fatalf("r2 snapshot changed after r1 close: len=%d", len(v))
			}
			r2.Rollback()
		})
	}
}

// TestNestedBucketsRecycle covers freelist interaction with sub-buckets.
func TestNestedBucketsRecycle(t *testing.T) {
	for _, ft := range []FreelistType{FreelistArrayType, FreelistMapType} {
		t.Run(string(ft), func(t *testing.T) {
			dir, _ := os.MkdirTemp("", "nested")
			defer os.RemoveAll(dir)
			db := openTestDB(t, filepath.Join(dir, "t.db"),
				&Options{NoSync: true, FreelistType: ft, InitialMmapSize: 1 << 30})
			defer db.Close()
			root := []byte("root")
			if err := db.Update(func(tx *Tx) error {
				b, _ := tx.CreateBucket(root)
				sub, err := b.CreateBucket([]byte("sub"))
				if err != nil {
					return err
				}
				for i := 0; i < 1000; i++ {
					if err := sub.Put([]byte(fmt.Sprintf("k%05d", i)), []byte("v")); err != nil {
						return err
					}
				}
				return nil
			}); err != nil {
				t.Fatal(err)
			}
			backup, _ := db.Begin(false)
			rng := rand.New(rand.NewSource(3))
			for c := 0; c < 800; c++ {
				if err := db.Update(func(tx *Tx) error {
					sub := tx.Bucket(root).Bucket([]byte("sub"))
					for j := 0; j < 3; j++ {
						if err := sub.Put([]byte(fmt.Sprintf("k%05d", rng.Intn(1000))), []byte(fmt.Sprintf("u%d", c))); err != nil {
							return err
						}
					}
					return nil
				}); err != nil {
					t.Fatal(err)
				}
				if err := backup.Bucket(root).Bucket([]byte("sub")).ForEach(func(k, v []byte) error {
					if !bytes.Equal(v, []byte("v")) {
						return fmt.Errorf("backup nested value changed")
					}
					return nil
				}); err != nil {
					t.Fatalf("commit %d: %v", c, err)
				}
			}
			backup.Rollback()
			if err := db.View(func(tx *Tx) error {
				for e := range tx.Check() {
					return e
				}
				return nil
			}); err != nil {
				t.Fatalf("check: %v", err)
			}
		})
	}
}

// TestRollbackCleanup ensures a rolled back write leaves no dangling pending
// entries and subsequent commits recycle correctly.
func TestRollbackCleanup(t *testing.T) {
	for _, ft := range []FreelistType{FreelistArrayType, FreelistMapType} {
		t.Run(string(ft), func(t *testing.T) {
			dir, _ := os.MkdirTemp("", "rb")
			defer os.RemoveAll(dir)
			db := openTestDB(t, filepath.Join(dir, "t.db"),
				&Options{NoSync: true, FreelistType: ft, InitialMmapSize: 1 << 30})
			defer db.Close()
			bk := []byte("kv")
			if err := db.Update(func(tx *Tx) error {
				b, _ := tx.CreateBucket(bk)
				for i := 0; i < 2000; i++ {
					if err := b.Put([]byte(fmt.Sprintf("k%05d", i)), []byte("v")); err != nil {
						return err
					}
				}
				return nil
			}); err != nil {
				t.Fatal(err)
			}
			backup, _ := db.Begin(false)
			rng := rand.New(rand.NewSource(5))
			for c := 0; c < 1000; c++ {
				// Rollback every 11th transaction.
				rollback := c%11 == 10
				err := db.Update(func(tx *Tx) error {
					b := tx.Bucket(bk)
					for j := 0; j < 3; j++ {
						if e := b.Put([]byte(fmt.Sprintf("k%05d", rng.Intn(2000))), []byte("z")); e != nil {
							return e
						}
					}
					if rollback {
						return errSentinel
					}
					return nil
				})
				if rollback {
					if err != errSentinel {
						t.Fatalf("expected sentinel, got %v", err)
					}
				} else if err != nil {
					t.Fatal(err)
				}
			}
			backup.Rollback()
			if err := db.View(func(tx *Tx) error {
				for e := range tx.Check() {
					return e
				}
				return nil
			}); err != nil {
				t.Fatalf("check: %v", err)
			}
		})
	}
}

var errSentinel = fmt.Errorf("sentinel rollback")

// TestConcurrentReadersAndWriter stresses AddReadonlyTXID/RemoveReadonlyTXID
// and ReleasePendingPages under concurrent reader churn with the race detector.
func TestConcurrentReadersAndWriter(t *testing.T) {
	for _, ft := range []FreelistType{FreelistArrayType, FreelistMapType} {
		t.Run(string(ft), func(t *testing.T) {
			dir, _ := os.MkdirTemp("", "race")
			defer os.RemoveAll(dir)
			db := openTestDB(t, filepath.Join(dir, "t.db"),
				&Options{NoSync: true, FreelistType: ft, InitialMmapSize: 1 << 30})
			defer db.Close()
			bk := []byte("kv")
			if err := db.Update(func(tx *Tx) error {
				b, _ := tx.CreateBucket(bk)
				for i := 0; i < 2000; i++ {
					if err := b.Put([]byte(fmt.Sprintf("k%05d", i)), []byte("v")); err != nil {
						return err
					}
				}
				return nil
			}); err != nil {
				t.Fatal(err)
			}

			// A long backup reader stays open for the whole test.
			backup, err := db.Begin(false)
			if err != nil {
				t.Fatal(err)
			}
			wantSum, wantN := snapshotAll(t, backup, bk)

			var wg sync.WaitGroup
			stop := make(chan struct{})

			// Several goroutines continuously open/close short readers.
			for g := 0; g < 4; g++ {
				wg.Add(1)
				go func() {
					defer wg.Done()
					for {
						select {
						case <-stop:
							return
						default:
						}
						rtx, err := db.Begin(false)
						if err != nil {
							t.Errorf("begin reader: %v", err)
							return
						}
						// Touch a few pages so the snapshot is genuinely used.
						_ = rtx.Bucket(bk).Get([]byte("k00001"))
						_ = rtx.Bucket(bk).Get([]byte("k00099"))
						rtx.Rollback()
					}
				}()
			}

			// One writer doing small updates and occasional deletes.
			rng := rand.New(rand.NewSource(99))
			for c := 0; c < 1500; c++ {
				if err := db.Update(func(tx *Tx) error {
					b := tx.Bucket(bk)
					for j := 0; j < 3; j++ {
						k := []byte(fmt.Sprintf("k%05d", rng.Intn(2000)))
						if rng.Intn(8) == 0 {
							if err := b.Delete(k); err != nil {
								return err
							}
						} else {
							if err := b.Put(k, []byte(fmt.Sprintf("u%dx", c))); err != nil {
								return err
							}
						}
					}
					return nil
				}); err != nil {
					t.Fatal(err)
				}
				if c%100 == 0 {
					if got, n := snapshotAll(t, backup, bk); got != wantSum || n != wantN {
						t.Fatalf("backup snapshot changed at commit %d (n=%d)", c, n)
					}
				}
			}
			close(stop)
			wg.Wait()
			if got, n := snapshotAll(t, backup, bk); got != wantSum || n != wantN {
				t.Fatalf("backup snapshot changed at end (n=%d)", n)
			}
			backup.Rollback()
			if err := db.View(func(tx *Tx) error {
				for e := range tx.Check() {
					return e
				}
				return nil
			}); err != nil {
				t.Fatalf("check: %v", err)
			}
		})
	}
}
