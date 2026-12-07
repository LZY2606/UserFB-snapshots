// Command lralr runs the local LR(1)/LALR(1) service or its CLI entry point.
//
//	lralr serve [-addr 127.0.0.1:8080]
//	lralr analyze < grammar.json
//	lralr parse   < request.json   # {grammar, tokens, table, resolutions}
//
// The CLI shares every code path with the HTTP handlers, so automated checks
// exercise the real construction engine without needing a network port.
package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"net/http"
	"os"

	"lralr/internal/web"
)

func main() {
	if len(os.Args) < 2 {
		usage()
		os.Exit(2)
	}
	switch os.Args[1] {
	case "serve":
		cmdServe(os.Args[2:])
	case "analyze":
		cmdAnalyze()
	case "parse":
		cmdParse()
	case "-h", "--help", "help":
		usage()
	default:
		fmt.Fprintf(os.Stderr, "unknown subcommand %q\n", os.Args[1])
		usage()
		os.Exit(2)
	}
}

func usage() {
	fmt.Fprintln(os.Stderr, `usage:
  lralr serve [-addr 127.0.0.1:8080]   start the local HTTP service and web page
  lralr analyze < grammar.json         print LR(1) and LALR tables as JSON
  lralr parse   < request.json         print tables plus a parse trace as JSON`)
}

func cmdServe(args []string) {
	fs := flag.NewFlagSet("serve", flag.ExitOnError)
	addr := fs.String("addr", "127.0.0.1:8080", "listen address")
	_ = fs.Parse(args)
	mux := web.NewMux()
	fmt.Fprintf(os.Stderr, "LR/LALR 服务已启动: http://%s/  (Ctrl-C 退出)\n", *addr)
	if err := http.ListenAndServe(*addr, mux); err != nil {
		fmt.Fprintln(os.Stderr, "server error:", err)
		os.Exit(1)
	}
}

func cmdAnalyze() {
	var in web.ParseRequest
	if err := json.NewDecoder(os.Stdin).Decode(&in.Grammar); err != nil {
		fatal(err)
	}
	an, err := web.Analyze(in.Grammar)
	if err != nil {
		fatal(err)
	}
	enc := json.NewEncoder(os.Stdout)
	enc.SetIndent("", "  ")
	if err := enc.Encode(an); err != nil {
		fatal(err)
	}
}

func cmdParse() {
	var req web.ParseRequest
	if err := json.NewDecoder(os.Stdin).Decode(&req); err != nil {
		fatal(err)
	}
	if req.Table == "" {
		req.Table = "lr1"
	}
	resp, err := web.Parse(req)
	if err != nil {
		fatal(err)
	}
	enc := json.NewEncoder(os.Stdout)
	enc.SetIndent("", "  ")
	if err := enc.Encode(resp); err != nil {
		fatal(err)
	}
}

func fatal(err error) {
	fmt.Fprintln(os.Stderr, "error:", err)
	os.Exit(1)
}
