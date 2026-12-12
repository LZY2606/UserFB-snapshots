package replication

import (
	"bytes"
	"os"
	"path/filepath"
	"runtime"
	"testing"

	"github.com/stretchr/testify/require"
)

// samplesDir holds the incident binlog files shipped under
// tools/binlogcheck/samples. go test runs with the package directory as its
// working directory, so the path is relative to replication/.
const samplesDir = "../tools/binlogcheck/samples"

func readSampleFile(t *testing.T, name string) []byte {
	t.Helper()
	data, err := os.ReadFile(filepath.Join(samplesDir, name))
	require.NoError(t, err)
	require.Greater(t, len(data), len(BinLogFileHeader))
	require.Equal(t, BinLogFileHeader, data[:len(BinLogFileHeader)])
	return data
}

// parseSampleFile runs a sample through ParseReader exactly like the
// binlogcheck tool and returns every event delivered to the callback.
func parseSampleFile(t *testing.T, data []byte) (events []*BinlogEvent, err error) {
	t.Helper()
	p := NewBinlogParser()
	require.NotPanics(t, func() {
		err = p.ParseReader(bytes.NewReader(data[len(BinLogFileHeader):]), func(e *BinlogEvent) error {
			events = append(events, e)
			return nil
		})
	})
	return events, err
}

func rowsEvents(events []*BinlogEvent) []*RowsEvent {
	var out []*RowsEvent
	for _, e := range events {
		if re, ok := e.Event.(*RowsEvent); ok {
			out = append(out, re)
		}
	}
	return out
}

// TestBinlogCheckSamples locks the four bottom-line guarantees against the
// exact incident fixtures: the legal stream keeps its full golden shape, and
// every corrupted sample is rejected with an error instead of panicking or
// returning phantom/garbled rows.
func TestAgentBinlogCheckSamples(t *testing.T) {
	t.Run("ok_orders golden", func(t *testing.T) {
		data := readSampleFile(t, "ok_orders.binlog")
		events, err := parseSampleFile(t, data)
		require.NoError(t, err)
		require.Len(t, events, 7) // FDE + 3 TABLE_MAP + 3 ROWS

		rows := rowsEvents(events)
		require.Len(t, rows, 3)
		require.Equal(t, WRITE_ROWS_EVENTv2, rows[0].eventType)
		require.Equal(t, UPDATE_ROWS_EVENTv2, rows[1].eventType)
		require.Equal(t, DELETE_ROWS_EVENTv2, rows[2].eventType)
		require.Equal(t, 20, len(rows[0].Rows))
		require.Equal(t, 16, len(rows[1].Rows))
		require.Equal(t, 5, len(rows[2].Rows))

		for _, re := range rows {
			require.NotNil(t, re.Table)
			require.Equal(t, "shop", string(re.Table.Schema))
			require.Equal(t, "orders", string(re.Table.Table))
			require.Equal(t, uint64(6), re.Table.ColumnCount)
			require.Len(t, re.Table.ColumnType, 6)
			require.Equal(t, uint64(6), re.ColumnCount)
			require.Len(t, re.ColumnBitmap1, bitmapByteSize(6))
			require.Equal(t, []byte{0x3f}, re.ColumnBitmap1)
			require.Len(t, re.SkippedColumns, len(re.Rows))
			for _, skips := range re.SkippedColumns {
				require.Empty(t, skips)
			}
			require.Zero(t, re.PartitionId)
			require.Zero(t, re.SourcePartitionId)
		}
		// UPDATE carries both before and after images and the second bitmap.
		require.Equal(t, []byte{0x3f}, rows[1].ColumnBitmap2)

		// Exact values of the last WRITE row (id=3019, qty=36, ..., JSON).
		last := rows[0].Rows[len(rows[0].Rows)-1]
		require.Len(t, last, 6)
		require.Equal(t, int64(3019), last[0])
		require.Equal(t, uint32(36), last[1])
		require.Equal(t, "order-3-19", last[2])
		require.Equal(t, 26.75, last[3])
		require.Equal(t, []byte{0x13, 0x03, 0xab}, last[4])
		require.Equal(t, `{"n":16}`, last[5])
	})

	for _, tc := range []struct {
		name          string
		wantErrSubstr string
		delivered     int // events delivered before the failure
		rowsDelivered int
	}{
		{
			name:          "rows_column_count_cut.binlog",
			wantErrSubstr: "truncated column count",
			delivered:     2, // FORMAT_DESCRIPTION + TABLE_MAP
		},
		{
			name:          "rows_extra_len_zero.binlog",
			wantErrSubstr: "invalid extra data length 0",
			delivered:     2,
		},
		{
			name:          "partition_info_short.binlog",
			wantErrSubstr: "truncated UPDATE partition info",
			delivered:     2,
		},
		{
			name:          "rows_last_value_cut.binlog",
			wantErrSubstr: "JSON value length",
			delivered:     2,
		},
		{
			name:          "phantom_columns.binlog",
			wantErrSubstr: "exceeds table",
			delivered:     3, // FDE + TABLE_MAP + the valid 6-column WRITE group
			rowsDelivered: 1,
		},
	} {
		t.Run(tc.name, func(t *testing.T) {
			data := readSampleFile(t, tc.name)
			events, err := parseSampleFile(t, data)
			require.Error(t, err)
			require.Contains(t, err.Error(), tc.wantErrSubstr)
			require.Len(t, events, tc.delivered)
			require.Len(t, rowsEvents(events), tc.rowsDelivered)

			// The corrupted event must never surface as a successful row event
			// with phantom columns or garbage partition/JSON values.
			for _, re := range rowsEvents(events) {
				require.LessOrEqual(t, re.ColumnCount, re.Table.ColumnCount)
			}
		})
	}
}

// TestSampleTruncationNoPanic sweeps every prefix of every shipped sample:
// a stream cut mid-event must produce an error (or a clean end at an event
// boundary), never a panic.
func TestAgentSampleTruncationNoPanic(t *testing.T) {
	names := []string{
		"ok_orders.binlog",
		"partition_info_short.binlog",
		"phantom_columns.binlog",
		"rows_column_count_cut.binlog",
		"rows_extra_len_zero.binlog",
		"rows_last_value_cut.binlog",
	}
	for _, name := range names {
		data := readSampleFile(t, name)
		for cut := 0; cut <= len(data)-len(BinLogFileHeader); cut++ {
			prefix := data[:len(data)-cut]
			if !bytes.Equal(prefix[:len(BinLogFileHeader)], BinLogFileHeader) {
				continue
			}
			require.NotPanics(t, func() {
				p := NewBinlogParser()
				_ = p.ParseReader(bytes.NewReader(prefix[len(BinLogFileHeader):]),
					func(e *BinlogEvent) error { return nil })
			}, "%s cut=%d", name, cut)
		}
	}
}

// TestSampleParseMemoryBudget checks the requirement that parsing a bad
// sample allocates at most 10x its bytes plus a 4 KiB fixed allowance. The
// measurement is averaged over several parses to smooth runtime accounting
// noise; the parser is freshly built per iteration and the package buffer
// pool is warm after the first iteration.
func TestAgentSampleParseMemoryBudget(t *testing.T) {
	bad := []string{
		"partition_info_short.binlog",
		"phantom_columns.binlog",
		"rows_column_count_cut.binlog",
		"rows_extra_len_zero.binlog",
		"rows_last_value_cut.binlog",
	}
	const iterations = 25
	for _, name := range bad {
		t.Run(name, func(t *testing.T) {
			data := readSampleFile(t, name)
			parseOnce := func() {
				p := NewBinlogParser()
				_ = p.ParseReader(bytes.NewReader(data[len(BinLogFileHeader):]),
					func(e *BinlogEvent) error { return nil })
			}
			parseOnce() // warm pooled buffers and caches

			runtime.GC()
			var before runtime.MemStats
			runtime.ReadMemStats(&before)
			for i := 0; i < iterations; i++ {
				parseOnce()
			}
			var after runtime.MemStats
			runtime.ReadMemStats(&after)

			avgBytes := float64(after.TotalAlloc-before.TotalAlloc) / iterations
			limit := 10*float64(len(data)) + 4096
			t.Logf("%s: avg %.0f B alloc vs budget %.0f B", name, avgBytes, limit)
			require.LessOrEqual(t, avgBytes, limit)
		})
	}
}
