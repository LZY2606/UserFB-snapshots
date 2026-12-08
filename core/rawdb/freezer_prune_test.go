// Copyright 2026 The go-ethereum Authors
// This file is part of the go-ethereum library.
//
// The go-ethereum library is free software: you can redistribute it and/or modify
// it under the terms of the GNU Lesser General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.

package rawdb

import (
	"bufio"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"math/rand"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"testing"
	"time"

	"github.com/ethereum/go-ethereum/metrics"
)

func pruneEnv(k string, def int) int {
	if v, err := strconv.Atoi(os.Getenv(k)); err == nil {
		return v
	}
	return def
}

func pruneItem(i uint64) []byte {
	b := make([]byte, 12)
	binary.BigEndian.PutUint64(b, i)
	binary.BigEndian.PutUint32(b[8:], uint32(i*2654435761))
	return b
}

func pruneOpen(dir string, maxFile uint32) (*freezerTable, error) {
	return newTable(dir, "prune", metrics.NewInactiveMeter(), metrics.NewInactiveMeter(), metrics.NewGauge(), maxFile, freezerTableConfig{noSnappy: true}, false)
}

// TestPruneVictim is started as a separate process by TestPruneKill.
func TestPruneVictim(t *testing.T) {
	dir := os.Getenv("PRUNE_VICTIM_DIR")
	if dir == "" {
		t.Skip("only runs as a child of TestPruneKill")
	}
	tab, err := pruneOpen(dir, uint32(pruneEnv("PRUNE_MAXFILE", 0)))
	if err != nil {
		fmt.Println("open:", err)
		os.Exit(3)
	}
	fmt.Println("READY")
	start := time.Now()
	if err := tab.truncateTail(uint64(pruneEnv("PRUNE_TARGET", 0))); err != nil {
		fmt.Println("truncateTail:", err)
		os.Exit(4)
	}
	fmt.Println("DONE", time.Since(start).Nanoseconds())
	tab.Close()
	os.Exit(0)
}

// TestPruneKill fills a table spread over many data files, then repeatedly
// starts a process that prunes the tail and kills it with SIGKILL after a
// random delay. Whatever is left on disk must open and still serve every
// item at or above the requested tail.
func TestPruneKill(t *testing.T) {
	var (
		n       = pruneEnv("PRUNE_ITEMS", 300000)
		perFile = 1500
		maxFile = uint32(perFile * 12)
		rounds  = pruneEnv("PRUNE_ROUNDS", 8)
		rng     = rand.New(rand.NewSource(int64(pruneEnv("PRUNE_SEED", 1))))
	)
	tmpl := filepath.Join(t.TempDir(), "tmpl")
	tab, err := pruneOpen(tmpl, maxFile)
	if err != nil {
		t.Fatal(err)
	}
	for i := 0; i < n; {
		b := tab.newBatch()
		for k := 0; k < 5000 && i < n; k, i = k+1, i+1 {
			if err := b.AppendRaw(uint64(i), pruneItem(uint64(i))); err != nil {
				t.Fatal(err)
			}
		}
		if err := b.commit(); err != nil {
			t.Fatal(err)
		}
	}
	tab.Close()

	var window time.Duration
	broken := 0
	for r := 0; r <= rounds; r++ {
		target := n/4 + rng.Intn(n/2)
		dir := filepath.Join(t.TempDir(), "run")
		copyTree(t, tmpl, dir)

		cmd := exec.Command(os.Args[0], "-test.run", "^TestPruneVictim$", "-test.count=1")
		cmd.Env = append(os.Environ(), "PRUNE_VICTIM_DIR="+dir, fmt.Sprintf("PRUNE_TARGET=%d", target), fmt.Sprintf("PRUNE_MAXFILE=%d", maxFile))
		stdout, _ := cmd.StdoutPipe()
		if err := cmd.Start(); err != nil {
			t.Fatal(err)
		}
		rd := bufio.NewReader(stdout)
		rd.ReadString('\n')
		var delay time.Duration
		if r > 0 {
			delay = time.Duration(rng.Int63n(int64(window) + 1))
			time.Sleep(delay)
			cmd.Process.Signal(syscall.SIGKILL)
		}
		rest, _ := io.ReadAll(rd)
		cmd.Wait()
		if r == 0 {
			s := string(rest)
			i := strings.Index(s, "DONE ")
			if i < 0 {
				t.Fatalf("prune without kill failed: %s", s)
			}
			ns, _ := strconv.ParseInt(strings.Fields(s[i+5:])[0], 10, 64)
			window = time.Duration(ns)
			t.Logf("uninterrupted prune took %v", window)
		}
		if err := pruneVerify(dir, maxFile, uint64(n), uint64(target)); err != nil {
			broken++
			t.Errorf("round %d (target %d, killed after %v): %v", r, target, delay, err)
		}
	}
	t.Logf("%d of %d restarts broken", broken, rounds+1)
}

func pruneVerify(dir string, maxFile uint32, n, target uint64) error {
	tab, err := pruneOpen(dir, maxFile)
	if err != nil {
		return fmt.Errorf("reopen: %v", err)
	}
	defer tab.Close()
	if got := tab.items.Load(); got != n {
		return fmt.Errorf("reopened with %d items, want %d", got, n)
	}
	for _, i := range []uint64{target, (target + n) / 2, n - 1} {
		got, err := tab.Retrieve(i)
		if err != nil {
			return fmt.Errorf("item %d: %v", i, err)
		}
		if string(got) != string(pruneItem(i)) {
			return fmt.Errorf("item %d: wrong content", i)
		}
	}
	if _, err := tab.Retrieve(target - 1); err != nil && !errors.Is(err, errOutOfBounds) {
		return fmt.Errorf("item %d: %v", target-1, err)
	}
	return nil
}

func copyTree(t *testing.T, src, dst string) {
	t.Helper()
	if err := os.MkdirAll(dst, 0755); err != nil {
		t.Fatal(err)
	}
	ents, err := os.ReadDir(src)
	if err != nil {
		t.Fatal(err)
	}
	for _, e := range ents {
		b, err := os.ReadFile(filepath.Join(src, e.Name()))
		if err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(filepath.Join(dst, e.Name()), b, 0644); err != nil {
			t.Fatal(err)
		}
	}
}

// TestPruneWindow keeps the newest PRUNE_WINDOW items of a table that keeps
// growing: append a batch, move the tail forward, sync every 50 batches.
// Run it through scripts/write-bytes.py to see how many bytes the process
// wrote compared to what it appended.
func TestPruneWindow(t *testing.T) {
	var (
		total  = pruneEnv("PRUNE_TOTAL", 300000)
		window = uint64(pruneEnv("PRUNE_WINDOW", 75000))
		rng    = rand.New(rand.NewSource(5))
	)
	dir := filepath.Join(t.TempDir(), "window")
	tab, err := pruneOpen(dir, 96*1024)
	if err != nil {
		t.Fatal(err)
	}
	var appended int64
	start := time.Now()
	for i, round := 0, 0; i < total; round++ {
		b := tab.newBatch()
		for k := 0; k < 1000 && i < total; k, i = k+1, i+1 {
			it := pruneItem(uint64(i))[:4+rng.Intn(9)]
			appended += int64(len(it)) + indexEntrySize
			if err := b.AppendRaw(uint64(i), it); err != nil {
				t.Fatal(err)
			}
		}
		if err := b.commit(); err != nil {
			t.Fatal(err)
		}
		if uint64(i) > window {
			if err := tab.truncateTail(uint64(i) - window); err != nil {
				t.Fatal(err)
			}
		}
		if round%50 == 49 {
			if err := tab.Sync(); err != nil {
				t.Fatal(err)
			}
		}
	}
	if err := tab.Sync(); err != nil {
		t.Fatal(err)
	}
	elapsed := time.Since(start)
	tab.Close()
	var disk int64
	ents, _ := os.ReadDir(dir)
	for _, e := range ents {
		if fi, err := e.Info(); err == nil {
			disk += fi.Size()
		}
	}
	fmt.Printf("appended %d bytes (data+index) in %v, table directory now %d bytes\n", appended, elapsed, disk)
}
