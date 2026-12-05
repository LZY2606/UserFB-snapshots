// Command borrowcheck runs the borrow-graph check service.
//
// Usage:
//
//	borrowcheck serve [-addr 127.0.0.1:8765] [-web web]
//	borrowcheck check   < program.json          -> analysis report JSON
//	borrowcheck trace  < trace-request.json     -> step trace JSON
//	borrowcheck replay < replay-request.json    -> independent verdict JSON
//
// The default action (no subcommand) is serve.
package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"os"

	"borrowcheck/internal/analyze"
	"borrowcheck/internal/lang"
	"borrowcheck/internal/replay"
	"borrowcheck/internal/server"
)

func main() {
	log.SetOutput(os.Stderr)
	log.SetFlags(0)
	args := os.Args[1:]
	if len(args) > 0 {
		switch args[0] {
		case "check":
			runCheckCLI()
			return
		case "trace":
			runTraceCLI()
			return
		case "replay":
			runReplayCLI()
			return
		case "serve", "-h", "--help", "help":
			args = args[1:]
		}
	}
	runServe(args)
}

func envOr(key, def string) string {
	if v := os.Getenv(key); v != "" {
		return v
	}
	return def
}

func runServe(args []string) {
	fs := flag.NewFlagSet("borrowcheck serve", flag.ExitOnError)
	addr := fs.String("addr", envOr("BORROWCHECK_ADDR", "127.0.0.1:8765"), "listen address")
	webDir := fs.String("web", envOr("BORROWCHECK_WEB", "web"), "directory of the native browser editor")
	if err := fs.Parse(args); err != nil {
		os.Exit(2)
	}
	ln, err := net.Listen("tcp", *addr)
	if err != nil {
		fmt.Fprintf(os.Stderr, "borrowcheck: cannot listen on %s: %v\n", *addr, err)
		fmt.Fprintln(os.Stderr, "If local port binding is blocked by the sandbox, allow sandbox.network.allowLocalBinding; the CLI modes (check/trace/replay) still work.")
		os.Exit(1)
	}
	srv := &http.Server{
		Addr:              ln.Addr().String(),
		Handler:           server.New(*webDir).Handler(),
		ReadHeaderTimeout: 0,
	}
	// Machine-readable ready line consumed by test/checks.mjs.
	fmt.Printf("BORROWCHECK_READY addr=%s web=%s\n", ln.Addr().String(), *webDir)
	if err := srv.Serve(ln); err != nil && err != http.ErrServerClosed {
		fmt.Fprintf(os.Stderr, "borrowcheck: server error: %v\n", err)
		os.Exit(1)
	}
}

func readStdin() []byte {
	b, err := io.ReadAll(io.LimitReader(os.Stdin, 4<<20))
	if err != nil {
		fatalCLI(err)
	}
	return b
}

func fatalCLI(err error) {
	_ = json.NewEncoder(os.Stderr).Encode(map[string]any{"error": map[string]string{"code": "cli", "message": err.Error()}})
	os.Exit(1)
}

func writeCLIV(v any) {
	enc := json.NewEncoder(os.Stdout)
	enc.SetIndent("", "  ")
	if err := enc.Encode(v); err != nil {
		fatalCLI(err)
	}
}

func runCheckCLI() {
	var p lang.Program
	if err := json.Unmarshal(readStdin(), &p); err != nil {
		fatalCLI(err)
	}
	if err := lang.Prepare(&p); err != nil {
		fatalCLI(err)
	}
	writeCLIV(analyze.Analyze(&p))
}

func runTraceCLI() {
	var req struct {
		Program    lang.Program    `json:"program"`
		Assignment map[string]bool `json:"assignment"`
	}
	if err := json.Unmarshal(readStdin(), &req); err != nil {
		fatalCLI(err)
	}
	if err := lang.Prepare(&req.Program); err != nil {
		fatalCLI(err)
	}
	tr := analyze.Run(&req.Program, req.Assignment)
	writeCLIV(map[string]any{
		"programHash": lang.Hash(&req.Program),
		"flags":       req.Program.Flags,
		"rank":        lang.RankOfAssignment(req.Program.Flags, req.Assignment),
		"trace":       tr,
	})
}

func runReplayCLI() {
	var req struct {
		Program json.RawMessage `json:"program"`
		Loc     int             `json:"loc"`
		Witness struct {
			ProgramHash string          `json:"programHash"`
			Assignment  map[string]bool `json:"assignment"`
		} `json:"witness"`
	}
	if err := json.Unmarshal(readStdin(), &req); err != nil {
		fatalCLI(err)
	}
	var p lang.Program
	if err := json.Unmarshal(req.Program, &p); err != nil {
		fatalCLI(err)
	}
	if err := lang.Prepare(&p); err != nil {
		fatalCLI(err)
	}
	hash := lang.Hash(&p)
	if req.Witness.ProgramHash != "" && req.Witness.ProgramHash != hash {
		writeCLIV(replay.Verdict{
			Stale: true, Reproduces: false, Loc: req.Loc,
			Note: "见证的 programHash 与当前程序不一致：旧见证不能再作用于编辑后的新指令。",
		})
		return
	}
	v, err := replay.Replay(req.Program, req.Witness.Assignment, req.Loc)
	if err != nil {
		fatalCLI(err)
	}
	writeCLIV(v)
}
