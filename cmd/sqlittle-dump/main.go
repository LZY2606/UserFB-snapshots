// Command sqlittle-dump reads every table and index of a SQLite file with the
// low level db package and prints how many rows it saw, how long it took and
// how much memory was allocated.
//
//	go run ./cmd/sqlittle-dump [-timeout 10s] file.sqlite...
package main

import (
	"flag"
	"fmt"
	"os"
	"runtime"
	"sort"
	"time"

	"github.com/alicebob/sqlittle/db"
)

var (
	timeout = flag.Duration("timeout", 10*time.Second, "give up on a file after this long")
	maxHeap = flag.Int("max-heap", 1024, "give up on a file when the heap grows past this many MiB")
)

func main() {
	flag.Parse()
	for _, f := range flag.Args() {
		dump(f)
	}
}

func dump(file string) {
	start := time.Now()
	var before runtime.MemStats
	runtime.ReadMemStats(&before)
	done := make(chan struct{})
	go func() {
		t := time.NewTicker(50 * time.Millisecond)
		defer t.Stop()
		for {
			select {
			case <-done:
				return
			case <-t.C:
				var ms runtime.MemStats
				runtime.ReadMemStats(&ms)
				if time.Since(start) > *timeout || ms.HeapAlloc > uint64(*maxHeap)<<20 {
					fmt.Printf("%s: gave up after %s, heap %d MiB\n", file, time.Since(start).Round(time.Millisecond), ms.HeapAlloc>>20)
					os.Exit(2)
				}
			}
		}
	}()
	defer close(done)

	d, err := db.OpenFile(file)
	if err != nil {
		fmt.Printf("%s: open: %v\n", file, err)
		return
	}
	defer d.Close()

	tables, err := d.Tables()
	if err != nil {
		fmt.Printf("%s: tables: %v\n", file, err)
		return
	}
	sort.Strings(tables)
	for _, name := range tables {
		t, err := d.Table(name)
		if err != nil {
			fmt.Printf("%s: table %s: %v\n", file, name, err)
			continue
		}
		def, err := t.Def()
		if err != nil {
			fmt.Printf("%s: table %s: %v\n", file, name, err)
			continue
		}
		n := 0
		if def.WithoutRowid {
			var ix *db.Index
			if ix, err = d.NonRowidTable(name); err == nil {
				err = ix.Scan(func(db.Record) bool { n++; return false })
			}
		} else {
			err = t.Scan(func(int64, db.Record) bool { n++; return false })
		}
		fmt.Printf("%s: table %s: %d rows, err=%v\n", file, name, n, err)
	}

	indexes, err := d.Indexes()
	if err != nil {
		fmt.Printf("%s: indexes: %v\n", file, err)
		return
	}
	sort.Strings(indexes)
	for _, name := range indexes {
		ix, err := d.Index(name)
		if err != nil {
			fmt.Printf("%s: index %s: %v\n", file, name, err)
			continue
		}
		n := 0
		err = ix.Scan(func(db.Record) bool { n++; return false })
		fmt.Printf("%s: index %s: %d entries, err=%v\n", file, name, n, err)
	}

	var after runtime.MemStats
	runtime.ReadMemStats(&after)
	fmt.Printf("%s: done in %s, allocated %d KiB\n", file, time.Since(start).Round(time.Millisecond), (after.TotalAlloc-before.TotalAlloc)>>10)
}
