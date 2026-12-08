/*
 * SPDX-FileCopyrightText: © 2017-2025 Istari Digital, Inc.
 * SPDX-License-Identifier: Apache-2.0
 */

// crashrecovery writes a batch of transactions in a child process that exits without closing
// the DB (like kill -9), then reopens the directory and reports how long Open took.
//
//	go run ./integration/crashrecovery                 # plain crash
//	go run ./integration/crashrecovery -tear           # last WAL entry only half written
package main

import (
	"flag"
	"fmt"
	"math/rand"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"time"

	badger "github.com/dgraph-io/badger/v4"
)

var (
	dir   = flag.String("dir", "", "database directory (default: a fresh temp dir)")
	n     = flag.Int("txns", 6000, "transactions to write before the crash")
	tear  = flag.Bool("tear", false, "cut the newest WAL file in the middle of its last entry")
	child = flag.Bool("child", false, "internal: write and exit without Close")
)

func options(d string) badger.Options {
	return badger.DefaultOptions(d).WithLogger(nil).
		WithMemTableSize(2 << 20).WithValueLogFileSize(3 << 20).WithValueThreshold(1 << 10)
}

func write(d string) {
	db, err := badger.Open(options(d))
	if err != nil {
		panic(err)
	}
	r := rand.New(rand.NewSource(1))
	for i := 0; i < *n; i++ {
		txn := db.NewTransaction(true)
		for j := 0; j < 4; j++ {
			v := make([]byte, 40+r.Intn(400))
			if j == 0 && i%6 == 0 {
				v = make([]byte, 5000)
			}
			r.Read(v)
			if err := txn.Set([]byte(fmt.Sprintf("txn%06d/%d", i, j)), v); err != nil {
				panic(err)
			}
		}
		if err := txn.Commit(); err != nil {
			panic(err)
		}
	}
	os.Exit(0)
}

// lastEntry walks the entries of a WAL file and returns the start and end of the last entry
// that carries a value (the commit marker that follows it is tiny).
func lastEntry(data []byte) (int, int) {
	pos, start, end := 20, -1, -1
	for pos+7 < len(data) {
		p := pos + 2
		var lens [3]uint64
		ok := true
		for k := range lens {
			v, m := uvarint(data[p:])
			if m <= 0 {
				ok = false
				break
			}
			lens[k], p = v, p+m
		}
		if !ok || lens[0] == 0 || p+int(lens[0]+lens[1])+4 > len(data) {
			break
		}
		if lens[1] > 64 {
			start, end = pos, p+int(lens[0]+lens[1])+4
		}
		pos = p + int(lens[0]+lens[1]) + 4
	}
	return start, end
}

func uvarint(b []byte) (uint64, int) {
	var x uint64
	var s uint
	for i, c := range b {
		if i == 10 {
			return 0, -1
		}
		if c < 0x80 {
			return x | uint64(c)<<s, i + 1
		}
		x |= uint64(c&0x7f) << s
		s += 7
	}
	return 0, 0
}

func main() {
	flag.Parse()
	if *child {
		write(*dir)
	}
	if *dir == "" {
		d, err := os.MkdirTemp("", "badger-crash-")
		if err != nil {
			panic(err)
		}
		*dir = d
		defer os.RemoveAll(d)
	}
	self, _ := os.Executable()
	cmd := exec.Command(self, "-child", "-dir", *dir, "-txns", fmt.Sprint(*n))
	cmd.Stdout, cmd.Stderr = os.Stdout, os.Stderr
	if err := cmd.Run(); err != nil {
		panic(err)
	}
	if *tear {
		wals, _ := filepath.Glob(filepath.Join(*dir, "*.mem"))
		sort.Strings(wals)
		wal := wals[len(wals)-1]
		data, err := os.ReadFile(wal)
		if err != nil {
			panic(err)
		}
		s, e := lastEntry(data)
		cut := s + (e-s)/2
		f, _ := os.OpenFile(wal, os.O_RDWR, 0)
		f.WriteAt(make([]byte, e-cut), int64(cut))
		f.Close()
		fmt.Printf("tore %s at offset %d (entry %d..%d)\n", filepath.Base(wal), cut, s, e)
	}
	start := time.Now()
	db, err := badger.Open(options(*dir))
	took := time.Since(start)
	if err != nil {
		fmt.Printf("open failed after %v: %v\n", took, err)
		os.Exit(1)
	}
	defer db.Close()
	keys := 0
	db.View(func(txn *badger.Txn) error {
		opt := badger.DefaultIteratorOptions
		opt.PrefetchValues = false
		it := txn.NewIterator(opt)
		defer it.Close()
		for it.Rewind(); it.Valid(); it.Next() {
			keys++
		}
		return nil
	})
	fmt.Printf("reopened after crash in %v, %d keys visible\n", took.Round(time.Millisecond), keys)
}
