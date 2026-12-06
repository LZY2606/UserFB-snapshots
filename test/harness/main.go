// Command harness is a test-only driver used by test/checks.mjs when the
// environment cannot bind a loopback TCP socket (for example a sandbox with
// local binding disabled). It drives the production server.Handler in-process
// through httptest and exchanges newline-delimited JSON over stdio.
//
// It is NOT part of the application and contains no re-implementation of the
// product semantics: every request goes through the real HTTP router,
// handlers, validation, store and engine packages.
package main

import (
	"bufio"
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"io/fs"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"

	"flowprototype/internal/server"
	"flowprototype/internal/store"
)

type requestMessage struct {
	ID     int             `json:"id"`
	Op     string          `json:"op"`
	Method string          `json:"method"`
	Path   string          `json:"path"`
	Body   json.RawMessage `json:"body"`
}

type responseMessage struct {
	ID        int    `json:"id"`
	Status    int    `json:"status,omitempty"`
	JSON      any    `json:"json,omitempty"`
	Text      string `json:"text,omitempty"`
	Error     string `json:"error,omitempty"`
	Restarted bool   `json:"restarted,omitempty"`
}

func main() {
	dir := os.Getenv("HARNESS_DATA_DIR")
	if dir == "" {
		d, err := os.MkdirTemp("", "flow-harness-data-")
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		dir = d
	}
	if err := os.MkdirAll(dir, 0o755); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}

	st, err := store.Open(dir)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	webDir := os.Getenv("HARNESS_WEB_DIR")
	if webDir == "" {
		if _, err := os.Stat(filepath.Join("web", "index.html")); err == nil {
			webDir = "web"
		}
	}
	var webFS fs.FS
	if webDir != "" {
		if _, err := os.Stat(filepath.Join(webDir, "index.html")); err == nil {
			webFS = os.DirFS(webDir)
		}
	}
	var handler http.Handler = server.New(st, webFS).Handler()

	scanner := bufio.NewScanner(os.Stdin)
	scanner.Buffer(make([]byte, 0, 64*1024), 4*1024*1024)
	writer := bufio.NewWriter(os.Stdout)

	reply := func(msg responseMessage) {
		b, _ := json.Marshal(msg)
		_, _ = writer.Write(b)
		_ = writer.WriteByte('\n')
		_ = writer.Flush()
	}

	for scanner.Scan() {
		line := bytes.TrimSpace(scanner.Bytes())
		if len(line) == 0 {
			continue
		}
		var req requestMessage
		if err := json.Unmarshal(line, &req); err != nil {
			reply(responseMessage{ID: 0, Error: "bad request message: " + err.Error()})
			continue
		}

		if req.Op == "restart" {
			st2, err := store.Open(dir)
			if err != nil {
				reply(responseMessage{ID: req.ID, Error: "reopen store failed: " + err.Error()})
				continue
			}
			st = st2
			handler = server.New(st, webFS).Handler()
			reply(responseMessage{ID: req.ID, Restarted: true})
			continue
		}

		var body io.Reader
		if len(req.Body) > 0 && string(req.Body) != "null" {
			body = bytes.NewReader(req.Body)
		}
		httpReq := httptest.NewRequest(req.Method, req.Path, body)
		if body != nil {
			httpReq.Header.Set("Content-Type", "application/json")
		}
		rec := httptest.NewRecorder()
		func() {
			defer func() {
				if r := recover(); r != nil {
					reply(responseMessage{ID: req.ID, Status: 500, Error: fmt.Sprintf("handler panic: %v", r)})
				}
			}()
			handler.ServeHTTP(rec, httpReq)
		}()

		if rec.Code == 0 {
			rec.Code = http.StatusOK
		}
		raw := rec.Body.Bytes()
		var parsed any
		if err := json.Unmarshal(raw, &parsed); err == nil {
			reply(responseMessage{ID: req.ID, Status: rec.Code, JSON: parsed})
		} else {
			reply(responseMessage{ID: req.ID, Status: rec.Code, Text: string(raw)})
		}
	}
	if err := scanner.Err(); err != nil {
		fmt.Fprintln(os.Stderr, "harness scan error:", err)
	}
}
