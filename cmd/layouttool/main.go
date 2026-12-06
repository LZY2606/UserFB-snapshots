// Command layouttool is a small offline harness over internal/layout. It lets
// the same validation and simulation code be driven from the shell (and from
// test/checks.mjs) without starting the HTTP service.
//
// Usage:
//
//	layouttool demo <id>            print a bundled layout as JSON
//	layouttool demo <id> <file>     write a bundled layout to <file>
//	layouttool validate <file>      print the validation report
//	layouttool simulate <file> <ops.json>
//	layouttool stateids <file>      print sorted state ids
//	layouttool stdio                JSON-lines stdin/stdout server
//
// Ops file is either {"ops":[{...}]} or a bare array of ops.
package main

import (
	"encoding/json"
	"fmt"
	"os"

	"layoutlab/internal/demos"
	"layoutlab/internal/layout"
)

func usage() {
	fmt.Fprintln(os.Stderr, `usage:
  layouttool demo <id> [file]
  layouttool validate <file>
  layouttool simulate <file> <ops.json>
  layouttool stateids <file>`)
}

func must(err error) {
	if err != nil {
		fmt.Fprintln(os.Stderr, "error:", err)
		os.Exit(2)
	}
}

func readLayout(path string) *layout.Layout {
	b, err := os.ReadFile(path)
	must(err)
	var l layout.Layout
	must(json.Unmarshal(b, &l))
	return &l
}

func main() {
	if len(os.Args) < 2 {
		usage()
		os.Exit(64)
	}
	switch os.Args[1] {
	case "demo":
		if len(os.Args) < 3 {
			usage()
			os.Exit(64)
		}
		d, ok := demos.All()[os.Args[2]]
		if !ok {
			fmt.Fprintln(os.Stderr, "unknown demo id:", os.Args[2])
			os.Exit(66)
		}
		text := demos.JSON(d)
		if len(os.Args) >= 4 {
			must(os.WriteFile(os.Args[3], []byte(text), 0o644))
			return
		}
		fmt.Print(text)

	case "validate":
		if len(os.Args) < 3 {
			usage()
			os.Exit(64)
		}
		v := layout.Validate(readLayout(os.Args[2]))
		out, err := json.MarshalIndent(v, "", "  ")
		must(err)
		fmt.Println(string(out))
		if !v.OK {
			os.Exit(1)
		}

	case "simulate":
		if len(os.Args) < 4 {
			usage()
			os.Exit(64)
		}
		l := readLayout(os.Args[2])
		b, err := os.ReadFile(os.Args[3])
		must(err)
		var wrapped struct {
			Session layout.Session `json:"session"`
			Ops     []layout.Op    `json:"ops"`
		}
		if err := json.Unmarshal(b, &wrapped); err != nil {
			var ops []layout.Op
			must(json.Unmarshal(b, &ops))
			wrapped.Ops = ops
		}
		s := wrapped.Session
		if s.Layer == "" {
			s = layout.NewSession()
		}
		final, steps, err := layout.RunOps(l, s, wrapped.Ops)
		must(err)
		out, err := json.MarshalIndent(map[string]any{
			"final": final,
			"steps": steps,
		}, "", "  ")
		must(err)
		fmt.Println(string(out))

	case "stateids":
		if len(os.Args) < 3 {
			usage()
			os.Exit(64)
		}
		out, err := json.Marshal(layout.StateIdentities(readLayout(os.Args[2])))
		must(err)
		fmt.Println(string(out))

	case "stdio":
		if err := serveStdio(os.Stdin, os.Stdout); err != nil {
			fmt.Fprintln(os.Stderr, "stdio:", err)
			os.Exit(2)
		}

	default:
		usage()
		os.Exit(64)
	}
}
