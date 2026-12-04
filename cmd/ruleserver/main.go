// Command ruleserver runs the local rule-review application.
//
//	ruleserver serve -addr 127.0.0.1:8080 -table materials/table.json -static web
//	ruleserver analyze -table materials/table.json
//	ruleserver enumerate -table web/examples/small.json
//
// Everything is local: the table comes from packaged JSON files and the
// analysis runs in-process; no online service or external solver is used.
package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"log"
	"net/http"
	"os"

	"ruleserver/internal/engine"
	"ruleserver/internal/enumerate"
	"ruleserver/internal/httpapi"
	"ruleserver/internal/spec"
)

func main() {
	if len(os.Args) < 2 {
		usage()
		os.Exit(2)
	}
	var err error
	switch os.Args[1] {
	case "serve":
		err = serveCmd(os.Args[2:])
	case "analyze":
		err = analyzeCmd(os.Args[2:])
	case "enumerate":
		err = enumerateCmd(os.Args[2:])
	case "-h", "--help", "help":
		usage()
	default:
		usage()
		os.Exit(2)
	}
	if err != nil {
		log.Fatalf("ruleserver: %v", err)
	}
}

func usage() {
	fmt.Fprint(os.Stderr, `ruleserver - local decision-table review

usage:
  ruleserver serve     [-addr 127.0.0.1:8080] [-table materials/table.json] [-static web]
  ruleserver analyze   -table materials/table.json
  ruleserver enumerate -table web/examples/small.json
`)
}

func serveCmd(args []string) error {
	fs := flag.NewFlagSet("serve", flag.ContinueOnError)
	addr := fs.String("addr", "127.0.0.1:8080", "listen address")
	table := fs.String("table", "materials/table.json", "packaged table JSON")
	static := fs.String("static", "web", "directory of browser assets")
	if err := fs.Parse(args); err != nil {
		return err
	}
	published, err := httpapi.LoadPublished(*table)
	if err != nil {
		return err
	}
	if _, err := engine.Build(published); err != nil {
		return fmt.Errorf("published table is invalid: %w", err)
	}
	handler := httpapi.NewHandler(published, *static)
	log.Printf("rule review server listening on http://%s (table=%s)", *addr, *table)
	return http.ListenAndServe(*addr, handler)
}

func analyzeCmd(args []string) error {
	fs := flag.NewFlagSet("analyze", flag.ContinueOnError)
	table := fs.String("table", "materials/table.json", "packaged table JSON")
	if err := fs.Parse(args); err != nil {
		return err
	}
	raw, err := spec.LoadFile(*table)
	if err != nil {
		return err
	}
	s, err := engine.Build(raw)
	if err != nil {
		return err
	}
	out := s.Analyze()
	enc := json.NewEncoder(os.Stdout)
	enc.SetIndent("", "  ")
	return enc.Encode(out)
}

func enumerateCmd(args []string) error {
	fs := flag.NewFlagSet("enumerate", flag.ContinueOnError)
	table := fs.String("table", "web/examples/small.json", "small-domain table JSON")
	if err := fs.Parse(args); err != nil {
		return err
	}
	raw, err := spec.LoadFile(*table)
	if err != nil {
		return err
	}
	out, err := enumerate.Check(raw)
	if err != nil {
		return err
	}
	enc := json.NewEncoder(os.Stdout)
	enc.SetIndent("", "  ")
	return enc.Encode(out)
}
