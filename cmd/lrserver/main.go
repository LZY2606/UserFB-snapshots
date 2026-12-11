// Command lrserver is a local-only HTTP service that builds canonical
// LR(1) and LALR(1) tables from JSON grammars and replays parses. It
// serves a dependency-free native JavaScript page.
//
// In addition to the HTTP mode it exposes stdio subcommands that run
// the exact same handler logic, so automated checks can exercise the
// real implementation even in sandboxes where TCP loopback binding is
// disabled:
//
//	lrserver build   # grammar JSON on stdin  -> BuildResult JSON
//	lrserver parse   # ParseRequest JSON on stdin -> ParseResponse JSON
//	lrserver asset <name>   # print an embedded static asset
//	lrserver health  # print service status JSON
package main

import (
	"encoding/json"
	"flag"
	"io"
	"io/fs"
	"log"
	"net/http"
	"os"

	"lrtool/internal/lr"
	"lrtool/internal/webassets"
)

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	enc := json.NewEncoder(w)
	enc.SetIndent("", "  ")
	if err := enc.Encode(v); err != nil {
		log.Printf("write response: %v", err)
	}
}

func writeErr(w http.ResponseWriter, status int, msg string) {
	writeJSON(w, status, map[string]any{"ok": false, "error": msg})
}

func main() {
	if len(os.Args) > 1 && os.Args[1][0] != '-' {
		runStdio(os.Args[1], os.Args[2:])
		return
	}

	fs := flag.NewFlagSet("lrserver", flag.ExitOnError)
	addr := fs.String("addr", "127.0.0.1:8765", "local listen address")
	_ = fs.Parse(os.Args[1:])

	mux := http.NewServeMux()
	mux.HandleFunc("/api/build", handleBuild)
	mux.HandleFunc("/api/parse", handleParse)
	mux.HandleFunc("/api/health", func(w http.ResponseWriter, r *http.Request) {
		writeJSON(w, http.StatusOK, map[string]string{"status": "ok"})
	})

	static, err := fsSub()
	if err != nil {
		log.Fatal(err)
	}
	mux.Handle("/", http.FileServer(http.FS(static)))

	log.Printf("LR table service listening on http://%s (local only)", *addr)
	srv := &http.Server{Addr: *addr, Handler: mux}
	if err := srv.ListenAndServe(); err != nil {
		log.Fatal(err)
	}
}

func fsSub() (fs.FS, error) {
	return fs.Sub(webassets.FS, "static")
}

// runStdio executes a subcommand against the same core functions the
// HTTP handlers use, reading JSON from stdin and writing JSON to stdout.
func runStdio(cmd string, args []string) {
	switch cmd {
	case "build":
		var g lr.Grammar
		if err := decodeStdin(&g); err != nil {
			stdioErr(err)
			return
		}
		res, err := lr.Build(&g)
		if err != nil {
			stdioErr(err)
			return
		}
		emit(res)
	case "parse":
		var req lr.ParseRequest
		if err := decodeStdin(&req); err != nil {
			stdioErr(err)
			return
		}
		if req.WhichTable == "" {
			req.WhichTable = "canonical"
		}
		if req.WhichTable != "canonical" && req.WhichTable != "lalr" {
			emit(map[string]any{"ok": false, "error": `whichTable must be "canonical" or "lalr"`})
			return
		}
		res, err := lr.Parse(&req)
		if err != nil {
			stdioErr(err)
			return
		}
		emit(res)
	case "health":
		emit(map[string]string{"status": "ok", "mode": "stdio"})
	case "asset":
		if len(args) != 1 {
			stdioErr(io.EOF)
			return
		}
		static, err := fsSub()
		if err != nil {
			stdioErr(err)
			return
		}
		f, err := static.Open(args[0])
		if err != nil {
			stdioErr(err)
			return
		}
		defer f.Close()
		if _, err := io.Copy(os.Stdout, f); err != nil {
			log.Fatal(err)
		}
	default:
		log.Fatalf("unknown subcommand %q (use build|parse|health|asset)", cmd)
	}
}

func decodeStdin(v any) error {
	dec := json.NewDecoder(os.Stdin)
	if err := dec.Decode(v); err != nil {
		return err
	}
	return nil
}

func emit(v any) {
	enc := json.NewEncoder(os.Stdout)
	enc.SetIndent("", "  ")
	if err := enc.Encode(v); err != nil {
		log.Fatal(err)
	}
}

func stdioErr(err error) {
	emit(map[string]any{"ok": false, "error": err.Error()})
}

func handleBuild(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeErr(w, http.StatusMethodNotAllowed, "POST required")
		return
	}
	var g lr.Grammar
	if err := json.NewDecoder(r.Body).Decode(&g); err != nil {
		writeErr(w, http.StatusBadRequest, "invalid JSON: "+err.Error())
		return
	}
	res, err := lr.Build(&g)
	if err != nil {
		writeErr(w, http.StatusInternalServerError, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func handleParse(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeErr(w, http.StatusMethodNotAllowed, "POST required")
		return
	}
	var req lr.ParseRequest
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		writeErr(w, http.StatusBadRequest, "invalid JSON: "+err.Error())
		return
	}
	if req.WhichTable == "" {
		req.WhichTable = "canonical"
	}
	if req.WhichTable != "canonical" && req.WhichTable != "lalr" {
		writeErr(w, http.StatusBadRequest, `whichTable must be "canonical" or "lalr"`)
		return
	}
	res, err := lr.Parse(&req)
	if err != nil {
		writeErr(w, http.StatusInternalServerError, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}
