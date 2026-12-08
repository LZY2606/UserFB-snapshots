// parsereplay replays recorded raw model output through a builtin parser the
// same way the server does: the text arrives in small pieces and a final call
// with empty content and done=true closes the stream.
package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"math/rand"
	"os"
	"path/filepath"
	"time"
	"unicode/utf8"

	"github.com/ollama/ollama/api"
	"github.com/ollama/ollama/model/parsers"
)

type result struct {
	Thinking string   `json:"thinking"`
	Content  string   `json:"content"`
	Calls    []string `json:"calls"`
	Err      string   `json:"error,omitempty"`
}

func replayTools() []api.Tool {
	var tools []api.Tool
	add := func(name string, props map[string]string) {
		t := api.Tool{Type: "function"}
		t.Function.Name = name
		t.Function.Parameters.Type = "object"
		t.Function.Parameters.Properties = api.NewToolPropertiesMap()
		for k, v := range props {
			t.Function.Parameters.Properties.Set(k, api.ToolProperty{Type: api.PropertyType{v}})
		}
		tools = append(tools, t)
	}
	add("get_weather", map[string]string{"city": "string", "days": "integer"})
	add("write_file", map[string]string{"path": "string", "content": "string"})
	add("run_shell", map[string]string{"command": "string", "timeout": "number"})
	return tools
}

// pieces splits s into rune-aligned pieces of minLen..maxLen bytes.
func pieces(s string, minLen, maxLen int, rng *rand.Rand) []string {
	var out []string
	for len(s) > 0 {
		n := minLen + rng.Intn(maxLen-minLen+1)
		if n > len(s) {
			n = len(s)
		}
		for n < len(s) && !utf8.RuneStart(s[n]) {
			n++
		}
		out = append(out, s[:n])
		s = s[n:]
	}
	return out
}

func run(name string, chunks []string, serverStyle bool) result {
	p := parsers.ParserForName(name)
	p.Init(replayTools(), nil, nil)
	var r result
	feed := func(s string, done bool) bool {
		c, t, calls, err := p.Add(s, done)
		if err != nil {
			r.Err = err.Error()
			return false
		}
		r.Content += c
		r.Thinking += t
		for _, call := range calls {
			b, _ := json.Marshal(call.Function)
			r.Calls = append(r.Calls, string(b))
		}
		return true
	}
	for i, c := range chunks {
		last := i == len(chunks)-1
		if !feed(c, last && !serverStyle) {
			return r
		}
	}
	if serverStyle {
		feed("", true)
	}
	return r
}

func same(a, b result) bool {
	ja, _ := json.Marshal(a)
	jb, _ := json.Marshal(b)
	return string(ja) == string(jb)
}

func main() {
	parser := flag.String("parser", "qwen3.5", "builtin parser name")
	minLen := flag.Int("min", 1, "smallest piece in bytes")
	maxLen := flag.Int("max", 6, "largest piece in bytes")
	trials := flag.Int("trials", 20, "random re-chunkings per file")
	seed := flag.Int64("seed", 1, "random seed")
	verbose := flag.Bool("v", false, "print whole-input result and first mismatch")
	flag.Parse()
	files := flag.Args()
	if len(files) == 0 {
		files, _ = filepath.Glob("testdata/replay/*.txt")
	}
	rng := rand.New(rand.NewSource(*seed))
	for _, f := range files {
		raw, err := os.ReadFile(f)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		text := string(raw)
		whole := run(*parser, []string{text}, false)
		bad := 0
		var firstBad result
		var elapsed time.Duration
		var calls int
		for i := 0; i < *trials; i++ {
			chunks := pieces(text, *minLen, *maxLen, rng)
			calls += len(chunks) + 1
			start := time.Now()
			got := run(*parser, chunks, true)
			elapsed += time.Since(start)
			if !same(got, whole) {
				if bad == 0 {
					firstBad = got
				}
				bad++
			}
		}
		mbps := float64(len(text)*(*trials)) / (1 << 20) / elapsed.Seconds()
		status := "match"
		if bad > 0 {
			status = fmt.Sprintf("MISMATCH %d/%d", bad, *trials)
		}
		fmt.Printf("%-28s %8d bytes  thinking=%-6d content=%-6d calls=%d  streamed %-16s %8.2f MB/s\n",
			filepath.Base(f), len(text), len(whole.Thinking), len(whole.Content), len(whole.Calls), status, mbps)
		if *verbose {
			w, _ := json.MarshalIndent(whole, "  ", "  ")
			fmt.Printf("  whole:    %s\n", w)
			if bad > 0 {
				g, _ := json.MarshalIndent(firstBad, "  ", "  ")
				fmt.Printf("  streamed: %s\n", g)
			}
		}
	}
}
