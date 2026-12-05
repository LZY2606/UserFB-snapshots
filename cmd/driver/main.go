// Command driver exposes the real export service over a line-delimited JSON
// protocol for tests. It uses the same HTTP handler as `cmd/server` via
// httptest.NewRecorder: no network socket is required, so it runs in restricted
// sandboxes and still exercises routing, status codes and JSON encoding.
package main

import (
	"archive/zip"
	"bufio"
	"encoding/json"
	"fmt"
	"io"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"

	"offlineexport/internal/app"
)

type request struct {
	Op           string   `json:"op"`
	DocID        string   `json:"docId"`
	TaskID       string   `json:"taskId"`
	AttachmentID string   `json:"attachmentId"`
	Name         string   `json:"name"`
	PageID       string   `json:"pageId"`
	Title        string   `json:"title"`
	Body         string   `json:"body"`
	Content      string   `json:"content"`
	PauseAt      []string `json:"pauseAt"`
	Method       string   `json:"method"`
	Path         string   `json:"path"`
	Raw          string   `json:"raw"`
}

type response struct {
	OK      bool       `json:"ok"`
	Status  int        `json:"status,omitempty"`
	Error   string     `json:"error,omitempty"`
	Body    any        `json:"body,omitempty"`
	Entries []zipEntry `json:"entries,omitempty"`
	DataDir string     `json:"dataDir,omitempty"`
}

type zipEntry struct {
	Name    string `json:"name"`
	Content string `json:"content"`
	Size    int64  `json:"size"`
}

type driver struct {
	dataDir string
	srv     *app.Server
}

func main() {
	dir, err := os.MkdirTemp("", "offline-check-")
	if err != nil {
		fatal(err)
	}
	d := &driver{dataDir: dir}
	if err := d.boot(); err != nil {
		fatal(err)
	}
	defer os.RemoveAll(dir)
	in := bufio.NewScanner(os.Stdin)
	in.Buffer(make([]byte, 0, 64*1024), 4<<20)
	out := json.NewEncoder(os.Stdout)
	for in.Scan() {
		line := strings.TrimSpace(in.Text())
		if line == "" {
			continue
		}
		var req request
		if err := json.Unmarshal([]byte(line), &req); err != nil {
			_ = out.Encode(response{Error: err.Error()})
			continue
		}
		resp := d.handle(req)
		if err := out.Encode(resp); err != nil {
			fatal(err)
		}
		if req.Op == "shutdown" {
			return
		}
	}
}

func fatal(err error) {
	fmt.Fprintln(os.Stderr, err)
	os.Exit(1)
}

func (d *driver) boot() error {
	srv, err := app.NewServer(d.dataDir)
	if err != nil {
		return err
	}
	d.srv = srv
	return nil
}

func (d *driver) call(method, path, body string) response {
	var rdr io.Reader
	if body != "" {
		rdr = strings.NewReader(body)
	}
	req := httptest.NewRequest(method, path, rdr)
	if body != "" {
		req.Header.Set("Content-Type", "application/json")
	}
	rec := httptest.NewRecorder()
	d.srv.Handler().ServeHTTP(rec, req)
	res := response{Status: rec.Code}
	var parsed any
	if rec.Body.Len() > 0 {
		if err := json.Unmarshal(rec.Body.Bytes(), &parsed); err == nil {
			res.Body = parsed
		} else {
			res.Body = rec.Body.String()
		}
	}
	res.OK = rec.Code >= 200 && rec.Code < 300
	if !res.OK {
		if m, ok := parsed.(map[string]any); ok {
			if e, ok := m["error"].(string); ok {
				res.Error = e
			}
		}
		if res.Error == "" {
			res.Error = fmt.Sprintf("status %d", rec.Code)
		}
	}
	return res
}

func (d *driver) handle(req request) response {
	switch req.Op {
	case "dataDir":
		return response{OK: true, DataDir: d.dataDir}
	case "reset":
		if err := d.newDataDir(); err != nil {
			return response{Error: err.Error()}
		}
		return response{OK: true, DataDir: d.dataDir}
	case "restart":
		// Simulate a service restart: abandon the running pipelines without
		// writing terminal states, keep the data directory, then build a fresh
		// Server whose Recover() applies the startup rules.
		d.srv.Manager.Close()
		if err := d.boot(); err != nil {
			return response{Error: err.Error()}
		}
		return response{OK: true, DataDir: d.dataDir}
	case "shutdown":
		d.srv.Manager.Close()
		return response{OK: true}
	case "create_document":
		body := mustJSON(map[string]any{"name": req.Name})
		return d.call("POST", "/api/documents", body)
	case "list_documents":
		return d.call("GET", "/api/documents", "")
	case "get_document":
		return d.call("GET", "/api/documents/"+req.DocID, "")
	case "rename_document":
		return d.call("PATCH", "/api/documents/"+req.DocID, mustJSON(map[string]any{"rename": req.Name}))
	case "delete_document":
		return d.call("DELETE", "/api/documents/"+req.DocID, "")
	case "update_page":
		payload := map[string]any{"pageId": req.PageID, "title": req.Title, "body": req.Body}
		return d.call("PATCH", "/api/documents/"+req.DocID, mustJSON(payload))
	case "delete_page":
		return d.call("PATCH", "/api/documents/"+req.DocID, mustJSON(map[string]any{"deletePage": req.PageID}))
	case "add_page":
		return d.call("PATCH", "/api/documents/"+req.DocID, mustJSON(map[string]any{
			"addPage": map[string]any{"title": req.Title, "body": req.Body, "refs": []string{}, "attachments": []string{}},
		}))
	case "add_attachment":
		att, err := d.srv.Store.AddAttachment(req.DocID, req.Name, strings.NewReader(req.Content))
		if err != nil {
			return response{Error: err.Error()}
		}
		return response{OK: true, Body: att}
	case "delete_attachment":
		return d.call("DELETE", "/api/documents/"+req.DocID+"/attachments", mustJSON(map[string]any{"attachmentId": req.AttachmentID}))
	case "submit":
		return d.call("POST", "/api/tasks", mustJSON(map[string]any{
			"documentId": req.DocID, "name": req.Name, "pauseAt": req.PauseAt,
		}))
	case "tasks":
		return d.call("GET", "/api/tasks", "")
	case "task":
		return d.call("GET", "/api/tasks/"+req.TaskID, "")
	case "resume":
		return d.call("POST", "/api/tasks/"+req.TaskID+"/resume", "{}")
	case "cancel":
		return d.call("POST", "/api/tasks/"+req.TaskID+"/cancel", "{}")
	case "download":
		return d.download("/downloads/" + req.TaskID + ".zip")
	case "download_path":
		return d.download(req.Path)
	case "http":
		rec := httptest.NewRecorder()
		var body io.Reader
		if req.Raw != "" {
			body = strings.NewReader(req.Raw)
		}
		d.srv.Handler().ServeHTTP(rec, httptest.NewRequest(req.Method, req.Path, body))
		out := response{OK: rec.Code >= 200 && rec.Code < 300, Status: rec.Code, Body: rec.Body.String()}
		if !out.OK {
			out.Error = fmt.Sprintf("status %d", rec.Code)
		}
		return out
	case "path_exists":
		_, err := os.Stat(filepath.Join(d.dataDir, req.Path))
		return response{OK: err == nil}
	case "path_list":
		list, err := os.ReadDir(filepath.Join(d.dataDir, req.Path))
		if err != nil {
			if os.IsNotExist(err) {
				return response{OK: true, Entries: nil}
			}
			return response{Error: err.Error()}
		}
		out := make([]string, 0, len(list))
		for _, e := range list {
			out = append(out, e.Name())
		}
		return response{OK: true, Body: out}
	default:
		return response{Error: "unknown op " + req.Op}
	}
}

func (d *driver) download(path string) response {
	rec := httptest.NewRecorder()
	d.srv.Handler().ServeHTTP(rec, httptest.NewRequest("GET", path, nil))
	if rec.Code != 200 {
		return response{Status: rec.Code, Error: fmt.Sprintf("status %d", rec.Code)}
	}
	entries, err := readZipBytes(rec.Body.Bytes())
	if err != nil {
		return response{Error: err.Error()}
	}
	return response{OK: true, Status: rec.Code, Entries: entries}
}

func (d *driver) newDataDir() error {
	d.srv.Manager.Close()
	if err := os.RemoveAll(d.dataDir); err != nil {
		return err
	}
	dir, err := os.MkdirTemp("", "offline-check-")
	if err != nil {
		return err
	}
	d.dataDir = dir
	return d.boot()
}

func readZipBytes(data []byte) ([]zipEntry, error) {
	zr, err := zip.NewReader(strings.NewReader(string(data)), int64(len(data)))
	if err != nil {
		return nil, err
	}
	var out []zipEntry
	for _, f := range zr.File {
		rc, err := f.Open()
		if err != nil {
			return nil, err
		}
		b, err := io.ReadAll(io.LimitReader(rc, 4<<20))
		rc.Close()
		if err != nil {
			return nil, err
		}
		out = append(out, zipEntry{Name: f.Name, Content: string(b), Size: int64(f.UncompressedSize64)})
	}
	return out, nil
}

func mustJSON(v any) string {
	b, _ := json.Marshal(v)
	return string(b)
}
