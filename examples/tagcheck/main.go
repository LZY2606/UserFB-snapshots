// Command tagcheck parses every file listed in an expected.json and
// compares the frames id3v2 returns with what other players show for the
// same file. It is used to triage tag reports from users.
//
//	go run ./examples/tagcheck testdata/field
package main

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"sort"

	"github.com/bogem/id3v2/v2"
)

type entry struct {
	File   string                   `json:"file"`
	Frames []map[string]interface{} `json:"frames,omitempty"`
	Error  string                   `json:"error,omitempty"`
}

// chunkReader hands out data in small pieces, like a socket does.
type chunkReader struct {
	r io.Reader
	i int
}

func (c *chunkReader) Read(p []byte) (int, error) {
	c.i++
	n := 1 + c.i%7
	if len(p) > n {
		p = p[:n]
	}
	return c.r.Read(p)
}

func describe(tag *id3v2.Tag) []string {
	var out []string
	for id, fs := range tag.AllFrames() {
		for _, f := range fs {
			var m map[string]interface{}
			switch v := f.(type) {
			case id3v2.TextFrame:
				m = map[string]interface{}{"id": id, "kind": "text", "text": v.Text}
			case id3v2.PictureFrame:
				s := sha256.Sum256(v.Picture)
				m = map[string]interface{}{"id": id, "kind": "picture", "mime": v.MimeType, "ptype": float64(v.PictureType),
					"desc": v.Description, "sha256": hex.EncodeToString(s[:]), "len": float64(len(v.Picture))}
			case id3v2.UnknownFrame:
				s := sha256.Sum256(v.Body)
				m = map[string]interface{}{"id": id, "kind": "unknown", "sha256": hex.EncodeToString(s[:]), "len": float64(len(v.Body))}
			default:
				m = map[string]interface{}{"id": id, "kind": fmt.Sprintf("%T", f)}
			}
			b, _ := json.Marshal(m)
			out = append(out, string(b))
		}
	}
	sort.Strings(out)
	return out
}

func canon(fs []map[string]interface{}) []string {
	var out []string
	for _, m := range fs {
		b, _ := json.Marshal(m)
		out = append(out, string(b))
	}
	sort.Strings(out)
	return out
}

func diff(want, got []string) []string {
	w := map[string]int{}
	for _, s := range want {
		w[s]++
	}
	var lines []string
	for _, s := range got {
		if w[s] > 0 {
			w[s]--
			continue
		}
		lines = append(lines, "    got  "+short(s))
	}
	for _, s := range want {
		if w[s] > 0 {
			w[s]--
			lines = append(lines, "    want "+short(s))
		}
	}
	return lines
}

func short(s string) string {
	if len(s) > 150 {
		return s[:150] + "..."
	}
	return s
}

func wantErr(name string) error {
	switch name {
	case "io.ErrUnexpectedEOF":
		return io.ErrUnexpectedEOF
	case "id3v2.ErrInvalidSizeFormat":
		return id3v2.ErrInvalidSizeFormat
	case "id3v2.ErrBodyOverflow":
		return id3v2.ErrBodyOverflow
	}
	return nil
}

func main() {
	dir := "testdata/field"
	if len(os.Args) > 1 {
		dir = os.Args[1]
	}
	raw, err := os.ReadFile(filepath.Join(dir, "expected.json"))
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(2)
	}
	var entries []entry
	if err := json.Unmarshal(raw, &entries); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(2)
	}
	bad := 0
	for _, e := range entries {
		path := filepath.Join(dir, e.File)
		data, err := os.ReadFile(path)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(2)
		}
		for _, mode := range []string{"file", "stream"} {
			var tag *id3v2.Tag
			var perr error
			var alloc uint64
			if mode == "file" {
				var a, b runtime.MemStats
				runtime.GC()
				runtime.ReadMemStats(&a)
				tag, perr = id3v2.Open(path, id3v2.Options{Parse: true})
				runtime.ReadMemStats(&b)
				alloc = b.TotalAlloc - a.TotalAlloc
				if tag != nil {
					tag.Close()
				}
			} else {
				tag, perr = id3v2.ParseReader(&chunkReader{r: bytes.NewReader(data)}, id3v2.Options{Parse: true})
			}
			label := fmt.Sprintf("%-14s %-6s", e.File, mode)
			if e.Error != "" {
				if errors.Is(perr, wantErr(e.Error)) {
					fmt.Printf("ok    %s  error as expected (%v)\n", label, perr)
				} else {
					bad++
					fmt.Printf("FAIL  %s  want error %s, got %v\n", label, e.Error, perr)
				}
				continue
			}
			if perr != nil {
				bad++
				fmt.Printf("FAIL  %s  error: %v\n", label, perr)
				continue
			}
			d := diff(canon(e.Frames), describe(tag))
			if len(d) > 0 {
				bad++
				fmt.Printf("FAIL  %s  frames differ\n", label)
				for _, l := range d {
					fmt.Println(l)
				}
				continue
			}
			extra := ""
			if mode == "file" && len(data) >= 256*1024 {
				extra = fmt.Sprintf("  heap allocated %.2fx file size", float64(alloc)/float64(len(data)))
			}
			fmt.Printf("ok    %s%s\n", label, extra)
		}
	}
	fmt.Printf("\n%d problem(s)\n", bad)
	if bad > 0 {
		os.Exit(1)
	}
}
