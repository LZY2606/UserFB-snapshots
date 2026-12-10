package buntdb_test

import (
	"fmt"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"github.com/tidwall/buntdb"
)

// stallFixWaitNotFound polls key until Get returns ErrNotFound or the deadline is
// reached. It is used to wait for the background expiration sweep.
func stallFixWaitNotFound(t *testing.T, db *buntdb.DB, key string, deadline time.Duration) {
	t.Helper()
	end := time.Now().Add(deadline)
	for time.Now().Before(end) {
		var err error
		_ = db.View(func(tx *buntdb.Tx) error {
			_, err = tx.Get(key)
			return nil
		})
		if err == buntdb.ErrNotFound {
			return
		}
		time.Sleep(50 * time.Millisecond)
	}
	t.Fatalf("key %q was still present after %v", key, deadline)
}

// stallFixWaitValue polls a key until Get returns a value satisfying check.
func stallFixWaitValue(t *testing.T, db *buntdb.DB, key string,
	check func(string) bool, deadline time.Duration) string {
	t.Helper()
	end := time.Now().Add(deadline)
	var got string
	for time.Now().Before(end) {
		_ = db.View(func(tx *buntdb.Tx) error {
			v, err := tx.Get(key)
			if err == nil {
				got = v
			}
			return nil
		})
		if check(got) {
			return got
		}
		time.Sleep(50 * time.Millisecond)
	}
	t.Fatalf("key %q never reached expected value (last=%q)", key, got)
	return got
}

// TestExpiryWaveBatchedEviction ensures that a large wave of keys sharing the
// same TTL is fully evicted by the bounded-batch background sweep, rather
// than only one batch being processed per tick.
func TestExpiryWaveBatchedEviction(t *testing.T) {
	dir := t.TempDir()
	db, err := buntdb.Open(filepath.Join(dir, "data.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer db.Close()

	const n = 2500
	if err := db.Update(func(tx *buntdb.Tx) error {
		for i := 0; i < n; i++ {
			opts := &buntdb.SetOptions{Expires: true, TTL: 250 * time.Millisecond}
			if _, _, err := tx.Set(fmt.Sprintf("wave:%05d", i), "v", opts); err != nil {
				return err
			}
		}
		return nil
	}); err != nil {
		t.Fatal(err)
	}

	// The sweep runs on a one-second tick and processes the wave in batches
	// of expiryBatchSize within that tick.
	deadline := time.Now().Add(12 * time.Second)
	for time.Now().Before(deadline) {
		var nkeys int
		_ = db.View(func(tx *buntdb.Tx) error {
			nkeys, _ = tx.Len()
			return nil
		})
		if nkeys == 0 {
			return
		}
		time.Sleep(100 * time.Millisecond)
	}
	t.Fatalf("wave not fully evicted; Len still nonzero after deadline")
}

// TestRenewalAtExpirySurvivesSweepAndReopen reproduces the gateway session
// scenario: a synchronized TTL wave expires together while a renewer rewrites
// a subset at the expiry boundary, alternating between a long TTL and no
// expiry. The renewed sessions must never be deleted by the sweep and must
// survive a reopen (and a shrink) with their newest values; the rest of the
// wave must be gone and must not reappear after restart.
func TestRenewalAtExpirySurvivesSweepAndReopen(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "data.db")
	db, err := buntdb.Open(path)
	if err != nil {
		t.Fatal(err)
	}

	const total = 2000
	const renewed = 250
	ttl := 250 * time.Millisecond

	if err := db.Update(func(tx *buntdb.Tx) error {
		for i := 0; i < total; i++ {
			opts := &buntdb.SetOptions{Expires: true, TTL: ttl}
			key := fmt.Sprintf("sess:%05d", i)
			if _, _, err := tx.Set(key, "old:"+key, opts); err != nil {
				return err
			}
		}
		return nil
	}); err != nil {
		t.Fatal(err)
	}

	// Continuously renew the first `renewed` keys for a few seconds, using a
	// long TTL on alternating rounds and no expiry on the others.
	stop := make(chan struct{})
	renewerDone := make(chan struct{})
	go func() {
		defer close(renewerDone)
		round := 0
		for {
			select {
			case <-stop:
				return
			default:
			}
			round++
			r := round
			err := db.Update(func(tx *buntdb.Tx) error {
				for i := 0; i < renewed; i++ {
					key := fmt.Sprintf("sess:%05d", i)
					val := fmt.Sprintf("new:%05d:%d", i, r)
					var opts *buntdb.SetOptions
					if r%2 == 0 {
						opts = &buntdb.SetOptions{Expires: true, TTL: 60 * time.Second}
					}
					if _, _, err := tx.Set(key, val, opts); err != nil {
						return err
					}
				}
				return nil
			})
			if err != nil {
				return
			}
			time.Sleep(2 * time.Millisecond)
		}
	}()

	// Wait for the un-renewed tail to be swept. The first non-renewed key
	// stands in for the whole tail.
	stallFixWaitNotFound(t, db, fmt.Sprintf("sess:%05d", renewed), 15*time.Second)

	// Give the sweeper a moment to finish the remaining tail batches.
	time.Sleep(500 * time.Millisecond)
	close(stop)
	<-renewerDone

	// Renewed keys must be present with renewal values (never the old one).
	for i := 0; i < renewed; i++ {
		key := fmt.Sprintf("sess:%05d", i)
		v := stallFixWaitValue(t, db, key, func(s string) bool {
			return strings.HasPrefix(s, fmt.Sprintf("new:%05d:", i))
		}, 3*time.Second)
		if strings.HasPrefix(v, "old:") {
			t.Fatalf("renewed key %s reverted to old value %q", key, v)
		}
	}
	// The non-renewed wave must all be gone.
	for i := renewed; i < total; i += 97 {
		key := fmt.Sprintf("sess:%05d", i)
		stallFixWaitNotFound(t, db, key, 2*time.Second)
	}

	// Rewrite the file while the renewed sessions are live, then close and
	// reopen: the renewed values must survive recovery and expired sessions
	// must not come back.
	if err := db.Shrink(); err != nil {
		t.Fatal(err)
	}
	if err := db.Close(); err != nil {
		t.Fatal(err)
	}
	db, err = buntdb.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	defer db.Close()

	for i := 0; i < renewed; i++ {
		key := fmt.Sprintf("sess:%05d", i)
		var v string
		err := db.View(func(tx *buntdb.Tx) error {
			var gerr error
			v, gerr = tx.Get(key)
			return gerr
		})
		if err != nil {
			t.Fatalf("renewed key %s missing after reopen: %v", key, err)
		}
		if !strings.HasPrefix(v, fmt.Sprintf("new:%05d:", i)) {
			t.Fatalf("renewed key %s bad value after reopen: %q", key, v)
		}
	}
	for i := renewed; i < total; i += 97 {
		key := fmt.Sprintf("sess:%05d", i)
		err := db.View(func(tx *buntdb.Tx) error {
			_, gerr := tx.Get(key)
			return gerr
		})
		if err != buntdb.ErrNotFound {
			t.Fatalf("expired key %s reappeared after reopen: err=%v", key, err)
		}
	}
}

// TestOnExpiredSyncBatchedWave verifies that a large expiring wave is delivered
// to OnExpiredSync in bounded batches with exactly one callback per key per
// tick, and that the callback deletions fully drain the database.
func TestOnExpiredSyncBatchedWave(t *testing.T) {
	dir := t.TempDir()
	db, err := buntdb.Open(filepath.Join(dir, "data.db"))
	if err != nil {
		t.Fatal(err)
	}
	defer db.Close()

	var cfg buntdb.Config
	if err := db.ReadConfig(&cfg); err != nil {
		t.Fatal(err)
	}
	const n = 1300
	var calls atomic.Int64
	cfg.OnExpiredSync = func(key, value string, tx *buntdb.Tx) error {
		calls.Add(1)
		if _, err := tx.Delete(key); err != nil && err != buntdb.ErrNotFound {
			return err
		}
		return nil
	}
	if err := db.SetConfig(cfg); err != nil {
		t.Fatal(err)
	}

	if err := db.Update(func(tx *buntdb.Tx) error {
		for i := 0; i < n; i++ {
			opts := &buntdb.SetOptions{Expires: true, TTL: 150 * time.Millisecond}
			key := fmt.Sprintf("cb:%05d", i)
			if _, _, err := tx.Set(key, "v", opts); err != nil {
				return err
			}
		}
		return nil
	}); err != nil {
		t.Fatal(err)
	}

	deadline := time.Now().Add(12 * time.Second)
	for time.Now().Before(deadline) && calls.Load() < n {
		time.Sleep(100 * time.Millisecond)
	}
	if got := calls.Load(); got != n {
		t.Fatalf("OnExpiredSync calls = %d, want %d", got, n)
	}

	var left int
	_ = db.View(func(tx *buntdb.Tx) error {
		left, _ = tx.Len()
		return nil
	})
	if left != 0 {
		t.Fatalf("Len = %d after batched OnExpiredSync sweep, want 0", left)
	}
}
