// Command uploadcheck replays MaxMind DB files the way the upload service
// does: open the file, run Verify, then walk every network and decode it.
// With no arguments it replays the files in samples/ and then measures
// Verify on a synthetic database with one record per network.
//
//	go run ./internal/uploadcheck [-records-log2 17] [file.mmdb ...]
package main

import (
	"errors"
	"flag"
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"runtime/debug"
	"sort"
	"time"

	maxminddb "github.com/oschwald/maxminddb-golang/v2"
)

func replay(path string) (status string) {
	defer func() {
		if r := recover(); r != nil {
			status = fmt.Sprintf("PANIC     %v", r)
		}
	}()
	buf, err := os.ReadFile(path)
	if err != nil {
		return "ERROR     " + err.Error()
	}
	reader, err := maxminddb.OpenBytes(buf)
	if err != nil {
		return "REJECTED  open: " + describe(err)
	}
	if err := reader.Verify(); err != nil {
		return "REJECTED  verify: " + describe(err)
	}
	var networks, failed int
	var first error
	for result := range reader.Networks() {
		networks++
		var v any
		err := result.Err()
		if err == nil {
			err = result.Decode(&v)
		}
		if err != nil {
			failed++
			if first == nil {
				first = err
			}
		}
	}
	if failed > 0 {
		return fmt.Sprintf("ACCEPTED  verify ok, but %d of %d networks fail to decode: %v", failed, networks, first)
	}
	return fmt.Sprintf("ACCEPTED  verify ok, %d networks decoded", networks)
}

func describe(err error) string {
	var invalid maxminddb.InvalidDatabaseError
	if errors.As(err, &invalid) {
		return "InvalidDatabaseError: " + err.Error()
	}
	return fmt.Sprintf("%T: %v", err, err)
}

// synthesize builds an IPv6 database with 2^depth networks, each pointing to
// its own small record that shares strings with the first record.
func synthesize(depth, recordSize int) []byte {
	var e Enc
	const dictSize = 16
	dict := make([]uint32, dictSize)
	leaves := 1 << depth
	leafData := make([]int64, leaves)
	var keyID, keyCC uint32
	for j := 0; j < leaves; j++ {
		leafData[j] = int64(e.Off())
		if j == 0 {
			e.Map(3)
			keyID = e.Off()
			e.Str("id")
			e.U32(0)
			keyCC = e.Off()
			e.Str("cc")
			e.Str("AA")
			e.Str("dict")
			e.Arr(dictSize)
			for i := range dict {
				dict[i] = e.Off()
				e.Str(fmt.Sprintf("tag-%02d", i))
			}
			continue
		}
		e.Map(2)
		e.Ptr(keyID)
		e.U32(uint32(j))
		e.Ptr(keyCC)
		e.Ptr(dict[j%dictSize])
	}
	tree, nodeCount := Tree(depth, recordSize, leafData)
	meta := Meta{IPVersion: 6, RecordSize: recordSize, NodeCount: nodeCount, DBType: "Synthetic-Upload"}
	return Assemble(tree, e.B, meta.Encode())
}

func measureVerify(depth int) {
	buf := synthesize(depth, 24)
	reader, err := maxminddb.OpenBytes(buf)
	if err != nil {
		fmt.Println("synthetic database does not open:", err)
		return
	}
	debug.SetGCPercent(-1)
	defer debug.SetGCPercent(100)
	if err := reader.Verify(); err != nil {
		fmt.Println("synthetic database does not verify:", err)
		return
	}
	var bytes, allocs []uint64
	var elapsed []time.Duration
	for range 5 {
		runtime.GC()
		var before, after runtime.MemStats
		runtime.ReadMemStats(&before)
		start := time.Now()
		if err := reader.Verify(); err != nil {
			fmt.Println("verify:", err)
			return
		}
		elapsed = append(elapsed, time.Since(start))
		runtime.ReadMemStats(&after)
		bytes = append(bytes, after.TotalAlloc-before.TotalAlloc)
		allocs = append(allocs, after.Mallocs-before.Mallocs)
	}
	sort.Slice(bytes, func(i, j int) bool { return bytes[i] < bytes[j] })
	sort.Slice(allocs, func(i, j int) bool { return allocs[i] < allocs[j] })
	sort.Slice(elapsed, func(i, j int) bool { return elapsed[i] < elapsed[j] })
	fmt.Printf("\nsynthetic database: %d networks, %d bytes\n", 1<<depth, len(buf))
	fmt.Printf("Verify (median of 5): %d bytes allocated, %d allocations, %v\n",
		bytes[2], allocs[2], elapsed[2].Round(time.Microsecond))
}

func main() {
	depth := flag.Int("records-log2", 17, "log2 of the number of networks in the synthetic database (0 skips it)")
	flag.Parse()
	files := flag.Args()
	if len(files) == 0 {
		dir := "internal/uploadcheck/samples"
		if _, err := os.Stat(dir); err != nil {
			dir = "samples"
		}
		files, _ = filepath.Glob(filepath.Join(dir, "*.mmdb"))
	}
	for _, f := range files {
		fmt.Printf("%-22s %s\n", filepath.Base(f), replay(f))
	}
	if *depth > 0 {
		measureVerify(*depth)
	}
}
