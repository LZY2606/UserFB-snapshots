// Command cli exposes the checker without a network listener, which makes
// it easy to exercise from test/checks.mjs and from the shell.
//
// Usage:
//
//	go run ./cmd/cli check   < program.json
//	go run ./cmd/cli trace   < program-with-values.json
//	go run ./cmd/cli replay  < program-with-values-and-line.json
//	go run ./cmd/cli hash    < program.json
package main

import (
	"encoding/json"
	"fmt"
	"io"
	"os"

	"borrowgraph/internal/checker"
)

type input struct {
	checker.RawProgram
	Values        map[string]bool `json:"values"`
	ExpectLine    int             `json:"expectLine"`
	ProgramHash   string          `json:"programHash"`
	SkipHashCheck bool            `json:"skipHashCheck"`
}

func fatal(format string, args ...interface{}) {
	fmt.Fprintf(os.Stderr, format+"\n", args...)
	os.Exit(2)
}

func emit(v interface{}) {
	enc := json.NewEncoder(os.Stdout)
	enc.SetEscapeHTML(false)
	if err := enc.Encode(v); err != nil {
		fatal("encode: %v", err)
	}
}

func main() {
	if len(os.Args) != 2 {
		fatal("usage: cli <check|trace|replay|hash>")
	}
	data, err := io.ReadAll(io.LimitReader(os.Stdin, 8<<20))
	if err != nil {
		fatal("read stdin: %v", err)
	}
	var in input
	if err := json.Unmarshal(data, &in); err != nil {
		fatal("invalid JSON input: %v", err)
	}
	raw := in.RawProgram
	switch os.Args[1] {
	case "hash":
		emit(map[string]string{"programHash": checker.ProgramHash(raw)})
	case "check":
		res, err := checker.Analyze(raw)
		if err != nil {
			fatal("%v", err)
		}
		emit(res)
	case "trace":
		if in.ProgramHash != "" && !in.SkipHashCheck && checker.ProgramHash(raw) != in.ProgramHash {
			emit(map[string]interface{}{"stale": true, "error": "stale witness: program changed"})
			return
		}
		tr, err := checker.TraceFor(raw, in.Values)
		if err != nil {
			fatal("%v", err)
		}
		emit(tr)
	case "replay":
		if in.ProgramHash != "" && !in.SkipHashCheck && checker.ProgramHash(raw) != in.ProgramHash {
			emit(map[string]interface{}{"stale": true, "error": "stale witness: program changed"})
			return
		}
		v, err := checker.Replay(raw, in.Values)
		if err != nil {
			fatal("%v", err)
		}
		first := v
		var violation interface{}
		if len(first) > 0 {
			violation = first[0]
		}
		matches := false
		for _, x := range first {
			if in.ExpectLine >= 0 && x.Line == in.ExpectLine {
				matches = true
			}
		}
		emit(map[string]interface{}{
			"violations":      v,
			"violation":       violation,
			"matchesExpected": matches,
		})
	default:
		fatal("unknown subcommand %q", os.Args[1])
	}
}
