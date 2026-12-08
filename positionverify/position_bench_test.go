package positionverify_test

import (
	"bytes"
	"fmt"
	"testing"

	"github.com/orisano/gosax"
)

// buildSingleLineDoc builds a single-line document of roughly targetBytes
// with many start elements, each carrying attributes. It mirrors the
// supplier export shape from examples/posreplay/testdata/export.xml.
func buildSingleLineDoc(targetBytes int) []byte {
	var b bytes.Buffer
	b.WriteString(`<?xml version="1.0" encoding="UTF-8"?><feed src="erp">`)
	i := 0
	for b.Len() < targetBytes-len(`</feed>`) {
		fmt.Fprintf(&b, `<item id="%d" sku="SKU-%05d" status='ok'><name>Widget %d</name><price cur="USD">%d.%02d</price><tag k="new"/><stock/></item>`,
			i, i*7+3, i, i*13%900+10, i*37%100)
		i++
	}
	b.WriteString(`</feed>`)
	return b.Bytes()
}

// BenchmarkPositionPerStart measures a full parse of a ~128 KiB single-line
// document while asking for InputPos/InputOffset after every start element,
// which is the access pattern of the import service.
func BenchmarkPositionPerStart(b *testing.B) {
	doc := buildSingleLineDoc(128 * 1024)
	b.SetBytes(int64(len(doc)))
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		x := gosax.NewReader(bytes.NewReader(doc))
		x.EmitSelfClosingTag = true
		starts := 0
		for {
			e, err := x.Event()
			if err != nil {
				b.Fatal(err)
			}
			if e.Type() == gosax.EventEOF {
				break
			}
			if e.Type() == gosax.EventStart {
				_, _ = x.InputPos()
				_ = x.InputOffset()
				starts++
			}
		}
		if starts == 0 {
			b.Fatal("no start elements observed")
		}
	}
}

// BenchmarkParseOnly measures the same parse without any position queries.
func BenchmarkParseOnly(b *testing.B) {
	doc := buildSingleLineDoc(128 * 1024)
	b.SetBytes(int64(len(doc)))
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		x := gosax.NewReader(bytes.NewReader(doc))
		x.EmitSelfClosingTag = true
		for {
			e, err := x.Event()
			if err != nil {
				b.Fatal(err)
			}
			if e.Type() == gosax.EventEOF {
				break
			}
		}
	}
}
