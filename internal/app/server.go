package app

import (
	"archive/zip"
	"embed"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"time"
)

//go:embed web/index.html web/app.js
var webAssets embed.FS

type Server struct {
	Manager *Manager
	Store   *Store
	DataDir string
}

func NewServer(dataDir string) (*Server, error) {
	st, err := NewStore(dataDir)
	if err != nil {
		return nil, err
	}
	mgr := NewManager(st, dataDir)
	if err := mgr.Recover(); err != nil {
		return nil, err
	}
	return &Server{Manager: mgr, Store: st, DataDir: dataDir}, nil
}

func (s *Server) Handler() http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("/app.js", s.handleScript)
	mux.HandleFunc("/", s.handleIndex)
	mux.HandleFunc("/api/documents", s.handleDocuments)
	mux.HandleFunc("/api/documents/", s.handleDocument)
	mux.HandleFunc("/api/tasks", s.handleTasks)
	mux.HandleFunc("/api/tasks/", s.handleTask)
	mux.HandleFunc("/downloads/", s.handleDownload)
	return logRequests(mux)
}

func logRequests(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		start := time.Now()
		next.ServeHTTP(w, r)
		_ = start
	})
}

func (s *Server) handleIndex(w http.ResponseWriter, r *http.Request) {
	if r.URL.Path != "/" && r.URL.Path != "/index.html" {
		http.NotFound(w, r)
		return
	}
	data, err := webAssets.ReadFile("web/index.html")
	if err != nil {
		http.Error(w, err.Error(), 500)
		return
	}
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	_, _ = w.Write(data)
}

// handleScript serves the page's script as a separate same-origin resource so
// browsers with a no-inline-script policy can still run the editor.
func (s *Server) handleScript(w http.ResponseWriter, r *http.Request) {
	data, err := webAssets.ReadFile("web/app.js")
	if err != nil {
		http.NotFound(w, r)
		return
	}
	w.Header().Set("Content-Type", "text/javascript; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	_, _ = w.Write(data)
}

func writeJSON(w http.ResponseWriter, code int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(code)
	_ = json.NewEncoder(w).Encode(v)
}

func writeErr(w http.ResponseWriter, code int, err error) {
	writeJSON(w, code, map[string]any{"error": err.Error()})
}

// ---- documents ----

func (s *Server) handleDocuments(w http.ResponseWriter, r *http.Request) {
	switch r.Method {
	case http.MethodGet:
		writeJSON(w, 200, map[string]any{"documents": s.Store.ListDocuments()})
	case http.MethodPost:
		var body struct {
			Name string `json:"name"`
		}
		_ = json.NewDecoder(io.LimitReader(r.Body, 1<<20)).Decode(&body)
		d, err := s.Store.CreateDocument(body.Name)
		if err != nil {
			writeErr(w, 500, err)
			return
		}
		writeJSON(w, 201, d)
	default:
		writeErr(w, 405, errors.New("method not allowed"))
	}
}

func (s *Server) handleDocument(w http.ResponseWriter, r *http.Request) {
	rest := strings.TrimPrefix(r.URL.Path, "/api/documents/")
	parts := strings.Split(rest, "/")
	id := parts[0]
	if !validID(id) {
		writeErr(w, 404, ErrNotFound)
		return
	}
	sub := ""
	if len(parts) > 1 {
		sub = parts[1]
	}
	switch {
	case sub == "" && r.Method == http.MethodGet:
		d, err := s.Store.GetDocument(id)
		if err != nil {
			writeErr(w, 404, err)
			return
		}
		writeJSON(w, 200, d)
	case sub == "" && r.Method == http.MethodDelete:
		if err := s.Store.RemoveDocument(id); err != nil {
			writeErr(w, 404, err)
			return
		}
		writeJSON(w, 200, map[string]any{"deleted": id})
	case sub == "" && r.Method == http.MethodPatch:
		_, err := s.updateDocument(id, r)
		if err != nil {
			writeErr(w, 400, err)
			return
		}
		d, _ := s.Store.GetDocument(id)
		writeJSON(w, 200, d)
	case sub == "attachments" && r.Method == http.MethodPost:
		s.uploadAttachment(w, r, id)
	case sub == "attachments" && r.Method == http.MethodDelete:
		s.removeAttachment(w, r, id)
	default:
		writeErr(w, 405, errors.New("method not allowed"))
	}
}

type updatePayload struct {
	Rename   *string   `json:"rename"`
	Title    *string   `json:"title"`
	PageID   *string   `json:"pageId"`
	Body     *string   `json:"body"`
	AddPage  *Page     `json:"addPage"`
	DeleteID *string   `json:"deletePage"`
	Refs     *[]string `json:"refs"`
}

func (s *Server) updateDocument(id string, r *http.Request) (Document, error) {
	var p updatePayload
	if err := json.NewDecoder(io.LimitReader(r.Body, 4<<20)).Decode(&p); err != nil {
		return Document{}, err
	}
	return s.Store.UpdateDocument(id, func(d *Document) error {
		if p.Rename != nil {
			if name := strings.TrimSpace(*p.Rename); name != "" {
				d.Name = name
			}
		}
		if p.AddPage != nil {
			np := p.AddPage
			if np.ID == "" {
				np.ID = fmt.Sprintf("page-%d", len(d.Pages)+1)
			}
			np.ID = sanitizeFilename(np.ID)
			if np.ID == "" {
				np.ID = fmt.Sprintf("page-%d", len(d.Pages)+1)
			}
			np.Title = strings.TrimSpace(np.Title)
			if np.Title == "" {
				np.Title = np.ID
			}
			d.Pages = append(d.Pages, *np)
			return nil
		}
		if p.DeleteID != nil {
			pid := *p.DeleteID
			kept := d.Pages[:0]
			for _, pg := range d.Pages {
				if pg.ID != pid {
					kept = append(kept, pg)
				}
			}
			d.Pages = kept
			for i := range d.Pages {
				refs := d.Pages[i].Refs[:0]
				for _, ref := range d.Pages[i].Refs {
					if ref != pid {
						refs = append(refs, ref)
					}
				}
				d.Pages[i].Refs = refs
			}
			return nil
		}
		pid := ""
		if p.PageID != nil {
			pid = *p.PageID
		}
		if pid == "" && len(d.Pages) > 0 {
			pid = d.Pages[0].ID
		}
		idx := -1
		for i := range d.Pages {
			if d.Pages[i].ID == pid {
				idx = i
				break
			}
		}
		if idx < 0 {
			return errors.New("page not found: " + pid)
		}
		if p.Title != nil {
			d.Pages[idx].Title = *p.Title
		}
		if p.Body != nil {
			d.Pages[idx].Body = *p.Body
		}
		if p.Refs != nil {
			d.Pages[idx].Refs = append([]string(nil), (*p.Refs)...)
		}
		return nil
	})
}

func (s *Server) uploadAttachment(w http.ResponseWriter, r *http.Request, docID string) {
	if err := r.ParseMultipartForm(32 << 20); err != nil {
		writeErr(w, 400, err)
		return
	}
	file, header, err := r.FormFile("file")
	if err != nil {
		writeErr(w, 400, err)
		return
	}
	defer file.Close()
	att, err := s.Store.AddAttachment(docID, header.Filename, file)
	if err != nil {
		writeErr(w, errCode(err), err)
		return
	}
	writeJSON(w, 201, att)
}

func (s *Server) removeAttachment(w http.ResponseWriter, r *http.Request, docID string) {
	var body struct {
		AttachmentID string `json:"attachmentId"`
	}
	if err := json.NewDecoder(io.LimitReader(r.Body, 1<<20)).Decode(&body); err != nil {
		writeErr(w, 400, err)
		return
	}
	_, err := s.Store.UpdateDocument(docID, func(d *Document) error {
		out := d.Attachments[:0]
		for _, a := range d.Attachments {
			if a.ID != body.AttachmentID {
				out = append(out, a)
			}
		}
		if len(out) == len(d.Attachments) {
			return errors.New("attachment not found")
		}
		d.Attachments = out
		for i := range d.Pages {
			outRefs := d.Pages[i].Attachments[:0]
			for _, ref := range d.Pages[i].Attachments {
				if ref != body.AttachmentID {
					outRefs = append(outRefs, ref)
				}
			}
			d.Pages[i].Attachments = outRefs
		}
		return nil
	})
	if err != nil {
		writeErr(w, errCode(err), err)
		return
	}
	writeJSON(w, 200, map[string]any{"deleted": body.AttachmentID})
}

func errCode(err error) int {
	if errors.Is(err, ErrNotFound) {
		return 404
	}
	if errors.Is(err, ErrConflict) {
		return 409
	}
	return 400
}

// ---- tasks ----

func (s *Server) handleTasks(w http.ResponseWriter, r *http.Request) {
	switch r.Method {
	case http.MethodGet:
		writeJSON(w, 200, map[string]any{"tasks": s.Manager.ListTasks()})
	case http.MethodPost:
		var req CreateTaskRequest
		if err := json.NewDecoder(io.LimitReader(r.Body, 1<<20)).Decode(&req); err != nil {
			writeErr(w, 400, err)
			return
		}
		v, err := s.Manager.CreateTask(req)
		if err != nil {
			writeErr(w, errCode(err), err)
			return
		}
		writeJSON(w, 201, v)
	default:
		writeErr(w, 405, errors.New("method not allowed"))
	}
}

func (s *Server) handleTask(w http.ResponseWriter, r *http.Request) {
	rest := strings.TrimPrefix(r.URL.Path, "/api/tasks/")
	parts := strings.Split(rest, "/")
	id := parts[0]
	if !validID(id) {
		writeErr(w, 404, ErrNotFound)
		return
	}
	action := ""
	if len(parts) > 1 {
		action = parts[1]
	}
	if r.Method == http.MethodGet && action == "" {
		v, err := s.Manager.GetTask(id)
		if err != nil {
			writeErr(w, 404, err)
			return
		}
		writeJSON(w, 200, v)
		return
	}
	if r.Method != http.MethodPost || action == "" {
		writeErr(w, 405, errors.New("method not allowed"))
		return
	}
	var (
		v   TaskView
		err error
	)
	switch action {
	case "resume":
		v, err = s.Manager.Resume(id)
	case "cancel":
		v, err = s.Manager.Cancel(id)
	default:
		writeErr(w, 404, errors.New("unknown task action"))
		return
	}
	if err != nil {
		writeErr(w, errCode(err), err)
		return
	}
	writeJSON(w, 200, v)
}

// ---- downloads ----

// contentDisposition builds an RFC 6266 header with an ASCII fallback and a
// percent-encoded UTF-8 filename* parameter (document names may be Chinese).
func contentDisposition(name string) string {
	fallback := make([]byte, 0, len(name))
	for _, r := range name {
		if r >= 0x20 && r < 0x7f && r != '"' && r != '\\' {
			fallback = append(fallback, byte(r))
		} else {
			fallback = append(fallback, '_')
		}
	}
	return fmt.Sprintf("attachment; filename=%q; filename*=UTF-8''%s", fallback, url.PathEscape(name))
}

func (s *Server) handleDownload(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet && r.Method != http.MethodHead {
		writeErr(w, 405, errors.New("method not allowed"))
		return
	}
	name := strings.TrimPrefix(r.URL.Path, "/downloads/")
	if !strings.HasSuffix(name, ".zip") {
		writeErr(w, 404, ErrNotFound)
		return
	}
	id := strings.TrimSuffix(name, ".zip")
	if !validID(id) {
		writeErr(w, 404, ErrNotFound)
		return
	}
	path := s.Store.ReservedPath("downloads", id+".zip")
	f, err := os.Open(path)
	if err != nil {
		writeErr(w, 404, ErrNotFound)
		return
	}
	defer f.Close()
	st, err := f.Stat()
	if err != nil || st.IsDir() {
		writeErr(w, 404, ErrNotFound)
		return
	}
	download := id + ".zip"
	if t, err := s.Store.GetTask(id); err == nil && t.Committed {
		download = downloadName(t)
	}
	// Download URLs are immutable: the body is the committed file only.
	w.Header().Set("Content-Type", "application/zip")
	w.Header().Set("X-Content-Type-Options", "nosniff")
	w.Header().Set("Content-Disposition", contentDisposition(download))
	w.Header().Set("Cache-Control", "no-store")
	http.ServeContent(w, r, download, st.ModTime(), f)
}

// ValidateZip is used by tests: it confirms the whole archive is a standard ZIP
// whose central directory is readable.
func ValidateZip(path string) error {
	zr, err := zip.OpenReader(path)
	if err != nil {
		return err
	}
	defer zr.Close()
	if len(zr.File) == 0 {
		return errors.New("empty zip")
	}
	for _, f := range zr.File {
		if strings.HasPrefix(f.Name, "/") || strings.Contains(f.Name, "\\") {
			return fmt.Errorf("unsafe zip entry %q", f.Name)
		}
	}
	return nil
}

// ServeStatic is a small helper used by tests and CLI to expose the embedded
// page from a sub filesystem.
func StaticFS() fs.FS { return webAssets }

var _ = filepath.Separator
