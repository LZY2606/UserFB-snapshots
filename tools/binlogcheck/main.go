// Command binlogcheck runs binlog files through replication.BinlogParser and
// prints, for each file, whether it parsed, how many events and rows came
// out, what the rows events carried, and how much memory the parse allocated.
//
//	go run ./tools/binlogcheck tools/binlogcheck/samples/*.binlog
package main

import (
	"bytes"
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"strings"

	"github.com/go-mysql-org/go-mysql/replication"
)

func main() {
	if len(os.Args) < 2 {
		fmt.Fprintln(os.Stderr, "usage: binlogcheck <file.binlog>...")
		os.Exit(2)
	}
	for _, path := range os.Args[1:] {
		data, err := os.ReadFile(path)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		check(filepath.Base(path), data)
	}
}

func parse(data []byte) (evs []*replication.BinlogEvent, err error, pnc any) {
	defer func() { pnc = recover() }()
	if len(data) < 4 || !bytes.Equal(data[:4], replication.BinLogFileHeader) {
		return nil, fmt.Errorf("not a binlog file"), nil
	}
	p := replication.NewBinlogParser()
	err = p.ParseReader(bytes.NewReader(data[4:]), func(e *replication.BinlogEvent) error {
		evs = append(evs, e)
		return nil
	})
	return evs, err, nil
}

func check(name string, data []byte) {
	var before, after runtime.MemStats
	runtime.GC()
	runtime.GC()
	runtime.ReadMemStats(&before)
	evs, err, pnc := parse(data)
	runtime.ReadMemStats(&after)
	alloc := float64(after.TotalAlloc-before.TotalAlloc) / (1 << 20)

	status := "ok"
	switch {
	case pnc != nil:
		status = "PANIC  " + fmt.Sprint(pnc)
	case err != nil:
		msg := err.Error()
		if i := strings.Index(msg, "Err: "); i >= 0 {
			msg = msg[i+5:]
		}
		if len(msg) > 90 {
			msg = msg[:90] + "..."
		}
		status = "error  " + msg
	}
	nrows, widest := 0, 0
	for _, be := range evs {
		if re, ok := be.Event.(*replication.RowsEvent); ok {
			nrows += len(re.Rows)
			for _, r := range re.Rows {
				widest = max(widest, len(r))
			}
		}
	}
	fmt.Printf("%-28s %7d B  %s  (%d events, %d rows, widest row %d values, alloc %.2f MiB)\n",
		name, len(data), status, len(evs), nrows, widest, alloc)
	for _, be := range evs {
		re, ok := be.Event.(*replication.RowsEvent)
		if !ok || re.Table == nil {
			continue
		}
		fmt.Printf("    %s %s.%s table columns=%d event columns=%d partition=%d/%d rows=%d",
			be.Header.EventType, re.Table.Schema, re.Table.Table, re.Table.ColumnCount, re.ColumnCount,
			re.PartitionId, re.SourcePartitionId, len(re.Rows))
		if len(re.Rows) > 0 {
			last := re.Rows[len(re.Rows)-1]
			s := fmt.Sprintf("%v", last[:min(len(last), 6)])
			fmt.Printf(" last=%s", s)
		}
		fmt.Println()
	}
}
