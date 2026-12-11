// Command pkltool loads pickle files, prints what was decoded and writes the
// result back out again, reporting how large the re-encoded pickle is.
//
//	go run ./cmd/pkltool [-proto N] [-pydict] [-depth D] file.pkl...
package main

import (
	"bytes"
	"errors"
	"flag"
	"fmt"
	"os"
	"reflect"
	"runtime/debug"
	"sort"
	"strings"

	ogórek "github.com/kisielk/og-rek"
)

var errTooBig = errors.New("output limit reached")

// limitWriter counts bytes and refuses to grow past max.
type limitWriter struct {
	n, max int64
}

func (w *limitWriter) Write(p []byte) (int, error) {
	if w.n+int64(len(p)) > w.max {
		w.n = w.max
		return 0, errTooBig
	}
	w.n += int64(len(p))
	return len(p), nil
}

func main() {
	proto := flag.Int("proto", 2, "pickle protocol used when writing back")
	pydict := flag.Bool("pydict", false, "decode dicts as ogórek.Dict")
	depth := flag.Int("depth", 4, "max nesting depth to print")
	limit := flag.Int64("limit", 64<<20, "max bytes allowed for the re-encoded pickle")
	flag.Parse()
	debug.SetMaxStack(64 << 20)

	rc := 0
	for _, path := range flag.Args() {
		data, err := os.ReadFile(path)
		if err != nil {
			fmt.Fprintf(os.Stderr, "%s: %v\n", path, err)
			rc = 1
			continue
		}
		dec := ogórek.NewDecoderWithConfig(bytes.NewReader(data), &ogórek.DecoderConfig{PyDict: *pydict})
		obj, err := dec.Decode()
		if err != nil {
			fmt.Printf("%-28s decode error: %v\n", path, err)
			rc = 1
			continue
		}
		fmt.Printf("%-28s %d bytes -> %s\n", path, len(data), show(obj, *depth))

		w := &limitWriter{max: *limit}
		enc := ogórek.NewEncoderWithConfig(w, &ogórek.EncoderConfig{Protocol: *proto})
		if err := enc.Encode(obj); err != nil {
			fmt.Printf("%-28s re-encode (protocol %d) failed after %d bytes: %v\n", "", *proto, w.n, err)
			rc = 1
			continue
		}
		fmt.Printf("%-28s re-encoded (protocol %d): %d bytes\n", "", *proto, w.n)
	}
	os.Exit(rc)
}

// show renders v up to the given depth; deeper levels are elided.
func show(v any, depth int) string {
	var b strings.Builder
	render(&b, v, depth)
	return b.String()
}

func render(b *strings.Builder, v any, depth int) {
	switch x := v.(type) {
	case []any:
		if depth <= 0 {
			fmt.Fprintf(b, "[…%d]", len(x))
			return
		}
		b.WriteString("[")
		for i, e := range x {
			if i > 0 {
				b.WriteString(", ")
			}
			render(b, e, depth-1)
		}
		b.WriteString("]")
	case ogórek.Tuple:
		if depth <= 0 {
			fmt.Fprintf(b, "(…%d)", len(x))
			return
		}
		b.WriteString("(")
		for i, e := range x {
			if i > 0 {
				b.WriteString(", ")
			}
			render(b, e, depth-1)
		}
		b.WriteString(")")
	case map[any]any:
		if depth <= 0 {
			fmt.Fprintf(b, "{…%d}", len(x))
			return
		}
		keys := make([]string, 0, len(x))
		byKey := map[string]any{}
		for k, e := range x {
			ks := fmt.Sprintf("%#v", k)
			keys = append(keys, ks)
			byKey[ks] = e
		}
		sort.Strings(keys)
		b.WriteString("{")
		for i, ks := range keys {
			if i > 0 {
				b.WriteString(", ")
			}
			b.WriteString(ks + ": ")
			render(b, byKey[ks], depth-1)
		}
		b.WriteString("}")
	case ogórek.Dict:
		if depth <= 0 {
			fmt.Fprintf(b, "Dict{…%d}", x.Len())
			return
		}
		var parts []string
		x.Iter()(func(k, e any) bool {
			var eb strings.Builder
			render(&eb, e, depth-1)
			parts = append(parts, fmt.Sprintf("%#v: %s", k, eb.String()))
			return true
		})
		sort.Strings(parts)
		b.WriteString("Dict{" + strings.Join(parts, ", ") + "}")
	default:
		if v == nil {
			b.WriteString("None")
			return
		}
		rv := reflect.ValueOf(v)
		if rv.Kind() == reflect.Ptr || rv.Kind() == reflect.Struct {
			fmt.Fprintf(b, "%T", v)
			return
		}
		fmt.Fprintf(b, "%#v", v)
	}
}
