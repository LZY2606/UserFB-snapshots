package parquet

import (
	"bytes"
	"fmt"
	"testing"

	"github.com/parquet-go/parquet-go/encoding/thrift"
	"github.com/parquet-go/parquet-go/format"
)

func errPanic(r any) error {
	return fmt.Errorf("panic: %v", r)
}

func formatDataPageV2(numValues, numNulls, numRows int32, defLen, repLen int32) *format.DataPageHeaderV2 {
	return &format.DataPageHeaderV2{
		NumValues:                  numValues,
		NumNulls:                   numNulls,
		NumRows:                    numRows,
		DefinitionLevelsByteLength: defLen,
		RepetitionLevelsByteLength: repLen,
		IsCompressed:               thrift.Null[bool]{V: true, Valid: true},
	}
}

type fuzzRow struct {
	ID    int64
	Name  string
	Tags  []string
	Score *float64
	Flag  bool
}

func writeFuzzRows(n int) []fuzzRow {
	rows := make([]fuzzRow, n)
	for i := range rows {
		rows[i] = fuzzRow{
			ID:   int64(i),
			Name: []string{"alpha", "beta", "gamma", "delta"}[i%4],
			Tags: []string{"x", "y", "z"}[:(i%3)+1],
			Flag: i%2 == 0,
		}
		if i%4 != 0 {
			s := float64(i) * 1.5
			rows[i].Score = &s
		}
	}
	return rows
}

func writeFuzzFile(t *testing.T, v1 bool) []byte {
	t.Helper()
	rows := writeFuzzRows(400)
	var buf bytes.Buffer
	version := 2
	if v1 {
		version = 1
	}
	w := NewGenericWriter[fuzzRow](&buf, DataPageVersion(version))
	if _, err := w.Write(rows); err != nil {
		t.Fatal(err)
	}
	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	return buf.Bytes()
}
