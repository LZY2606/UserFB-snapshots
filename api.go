package main

import (
	"embed"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"log"
	"net/http"
	"net/url"
	"path"
	"strconv"
	"strings"
	"time"

	"firmware-hex-trainer/internal/hexedit"
)

// App wires the session store and the embedded browser assets.
type App struct {
	store *hexedit.Store
	web   embed.FS
}

// Handler builds the routed, middleware-wrapped HTTP handler.
func (a *App) Handler() http.Handler {
	mux := http.NewServeMux()

	mux.HandleFunc("GET /api/health", a.handleHealth)
	mux.HandleFunc("POST /api/sessions", a.handleCreateRaw)
	mux.HandleFunc("POST /api/sessions/sample", a.handleCreateSample)
	mux.HandleFunc("GET /api/sessions/{id}", a.handleGetSession)
	mux.HandleFunc("DELETE /api/sessions/{id}", a.handleCloseSession)
	mux.HandleFunc("GET /api/sessions/{id}/rows", a.handleRows)
	mux.HandleFunc("GET /api/sessions/{id}/undo", a.handleUndoStatus)
	mux.HandleFunc("POST /api/sessions/{id}/byte", a.handleCommitByte)
	mux.HandleFunc("POST /api/sessions/{id}/delete", a.handleDelete)
	mux.HandleFunc("POST /api/sessions/{id}/undo", a.handleUndo)
	mux.HandleFunc("GET /api/sessions/{id}/download", a.handleDownload)

	webSub, err := fs.Sub(a.web, "web")
	if err != nil {
		log.Fatalf("embedded web assets: %v", err)
	}
	fileServer := http.FileServer(http.FS(webSub))
	mux.Handle("GET /", http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		// Guarantee the MIME types required by <script type="module"> even on
		// minimal systems whose mime database lacks .js.
		switch strings.ToLower(path.Ext(r.URL.Path)) {
		case ".js", ".mjs":
			w.Header().Set("Content-Type", "text/javascript; charset=utf-8")
		case ".css":
			w.Header().Set("Content-Type", "text/css; charset=utf-8")
		case ".html":
			w.Header().Set("Content-Type", "text/html; charset=utf-8")
		case ".svg":
			w.Header().Set("Content-Type", "image/svg+xml")
		}
		fileServer.ServeHTTP(w, r)
	}))

	var h http.Handler = mux
	h = a.withRecovery(h)
	h = withLogging(h)
	h = withSecurityHeaders(h)
	return h
}

type healthDTO struct {
	OK          bool   `json:"ok"`
	Service     string `json:"service"`
	MaxFileSize int    `json:"maxFileSize"`
	RowWidth    int    `json:"rowWidth"`
	DataDir     string `json:"dataDir"`
	Time        string `json:"time"`
}

func (a *App) handleHealth(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, healthDTO{
		OK:          true,
		Service:     "firmware-hex-trainer",
		MaxFileSize: hexedit.MaxFileSize,
		RowWidth:    hexedit.RowWidth,
		DataDir:     a.store.DataDir(),
		Time:        time.Now().UTC().Format(time.RFC3339),
	})
}

type sessionDTO struct {
	ID        string    `json:"id"`
	Name      string    `json:"name"`
	Size      int       `json:"size"`
	RowWidth  int       `json:"rowWidth"`
	UndoDepth int       `json:"undoDepth"`
	CreatedAt time.Time `json:"createdAt"`
}

func sessionToDTO(e *hexedit.Engine) sessionDTO {
	m := e.Meta()
	return sessionDTO{
		ID:        m.ID,
		Name:      m.Name,
		Size:      m.Size,
		RowWidth:  hexedit.RowWidth,
		UndoDepth: e.UndoDepth(),
		CreatedAt: m.CreatedAt,
	}
}

// handleCreateRaw accepts the selected file as a raw octet-stream body. The
// browser sends the File object directly; nothing is read from the device.
func (a *App) handleCreateRaw(w http.ResponseWriter, r *http.Request) {
	name := r.URL.Query().Get("name")
	if name == "" {
		name = r.Header.Get("X-File-Name")
	}
	data, err := io.ReadAll(io.LimitReader(r.Body, hexedit.MaxFileSize+1))
	if err != nil {
		writeError(w, http.StatusBadRequest, "read upload: "+err.Error())
		return
	}
	if len(data) > hexedit.MaxFileSize {
		writeError(w, http.StatusRequestEntityTooLarge,
			fmt.Sprintf("文件超过 16 MiB 上限（%d 字节）", len(data)))
		return
	}
	eng, err := a.store.CreateFromBytes(name, data)
	if err != nil {
		writeError(w, http.StatusInternalServerError, err.Error())
		return
	}
	writeJSON(w, http.StatusCreated, sessionToDTO(eng))
}

type sampleRequest struct {
	Kind string `json:"kind"`
}

func (a *App) handleCreateSample(w http.ResponseWriter, r *http.Request) {
	var req sampleRequest
	// Body is optional; an empty body means the firmware demo sample.
	if r.Body != nil {
		body, _ := io.ReadAll(io.LimitReader(r.Body, 1<<16))
		if len(strings.TrimSpace(string(body))) > 0 {
			if err := json.Unmarshal(body, &req); err != nil {
				writeError(w, http.StatusBadRequest, "invalid JSON body")
				return
			}
		}
	}
	data, name, ok := hexedit.SampleKind(req.Kind)
	if !ok {
		writeError(w, http.StatusBadRequest, "unknown sample kind: "+req.Kind)
		return
	}
	eng, err := a.store.CreateFromBytes(name, data)
	if err != nil {
		writeError(w, http.StatusInternalServerError, err.Error())
		return
	}
	writeJSON(w, http.StatusCreated, sessionToDTO(eng))
}

func (a *App) sessionFromRequest(w http.ResponseWriter, r *http.Request) (*hexedit.Engine, bool) {
	id := r.PathValue("id")
	eng, err := a.store.Get(id)
	if err != nil {
		writeError(w, http.StatusNotFound, "会话不存在或已关闭: "+id)
		return nil, false
	}
	return eng, true
}

func (a *App) handleGetSession(w http.ResponseWriter, r *http.Request) {
	eng, ok := a.sessionFromRequest(w, r)
	if !ok {
		return
	}
	writeJSON(w, http.StatusOK, sessionToDTO(eng))
}

func (a *App) handleCloseSession(w http.ResponseWriter, r *http.Request) {
	id := r.PathValue("id")
	if err := a.store.Close(id); err != nil {
		writeError(w, http.StatusNotFound, "会话不存在或已关闭")
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "id": id})
}

type rowDTO struct {
	Index  int   `json:"index"`
	Offset int   `json:"offset"`
	Bytes  []int `json:"bytes"`
}

type rowsResponse struct {
	Size      int      `json:"size"`
	RowWidth  int      `json:"rowWidth"`
	TotalRows int      `json:"totalRows"`
	Start     int      `json:"start"`
	Count     int      `json:"count"`
	Rows      []rowDTO `json:"rows"`
}

func (a *App) handleRows(w http.ResponseWriter, r *http.Request) {
	eng, ok := a.sessionFromRequest(w, r)
	if !ok {
		return
	}
	start := parseIntQuery(r, "start", 0)
	count := parseIntQuery(r, "count", 32)
	rows, total := eng.Rows(start, count)
	out := rowsResponse{
		Size:      eng.Size(),
		RowWidth:  hexedit.RowWidth,
		TotalRows: total,
		Start:     start,
		Count:     len(rows),
		Rows:      make([]rowDTO, 0, len(rows)),
	}
	for _, row := range rows {
		dto := rowDTO{Index: row.Index, Offset: row.Offset, Bytes: make([]int, len(row.Bytes))}
		for i, b := range row.Bytes {
			dto.Bytes[i] = int(b)
		}
		out.Rows = append(out.Rows, dto)
	}
	writeJSON(w, http.StatusOK, out)
}

type byteRequest struct {
	Offset    int               `json:"offset"`
	Value     int               `json:"value"`
	Mode      string            `json:"mode"`
	SelBefore hexedit.Selection `json:"selBefore"`
}

type mutationResponse struct {
	Size int         `json:"size"`
	Op   *hexedit.Op `json:"op"`
}

func (a *App) handleCommitByte(w http.ResponseWriter, r *http.Request) {
	eng, ok := a.sessionFromRequest(w, r)
	if !ok {
		return
	}
	var req byteRequest
	if err := decodeJSON(w, r, &req); err != nil {
		writeError(w, http.StatusBadRequest, err.Error())
		return
	}
	if req.Value < 0 || req.Value > 255 {
		writeError(w, http.StatusBadRequest, fmt.Sprintf("byte value must be 0..255, got %d", req.Value))
		return
	}
	mode := req.Mode
	if mode == "" {
		mode = "overwrite"
	}
	op, err := eng.CommitByte(req.Offset, byte(req.Value), mode, req.SelBefore)
	if err != nil {
		writeError(w, http.StatusBadRequest, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, mutationResponse{Size: eng.Size(), Op: op})
}

type deleteRequest struct {
	Start     int               `json:"start"`
	End       int               `json:"end"`
	SelBefore hexedit.Selection `json:"selBefore"`
}

func (a *App) handleDelete(w http.ResponseWriter, r *http.Request) {
	eng, ok := a.sessionFromRequest(w, r)
	if !ok {
		return
	}
	var req deleteRequest
	if err := decodeJSON(w, r, &req); err != nil {
		writeError(w, http.StatusBadRequest, err.Error())
		return
	}
	selBefore := req.SelBefore
	if selBefore.Start == 0 && selBefore.End == 0 {
		selBefore = hexedit.Selection{Start: req.Start, End: req.End}
	}
	op, err := eng.DeleteRange(req.Start, req.End, selBefore)
	if err != nil {
		writeError(w, http.StatusBadRequest, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, mutationResponse{Size: eng.Size(), Op: op})
}

func (a *App) handleUndo(w http.ResponseWriter, r *http.Request) {
	eng, ok := a.sessionFromRequest(w, r)
	if !ok {
		return
	}
	op, size, err := eng.Undo()
	if err != nil {
		writeError(w, http.StatusInternalServerError, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, mutationResponse{Size: size, Op: op})
}

func (a *App) handleUndoStatus(w http.ResponseWriter, r *http.Request) {
	eng, ok := a.sessionFromRequest(w, r)
	if !ok {
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"depth": eng.UndoDepth()})
}

func (a *App) handleDownload(w http.ResponseWriter, r *http.Request) {
	eng, ok := a.sessionFromRequest(w, r)
	if !ok {
		return
	}
	data := eng.WorkBytes()
	name := eng.Name()
	w.Header().Set("Content-Type", "application/octet-stream")
	w.Header().Set("Content-Length", strconv.Itoa(len(data)))
	w.Header().Set("Content-Disposition", contentDisposition(name))
	w.Header().Set("X-Work-Copy", "go-hexedit")
	w.WriteHeader(http.StatusOK)
	_, _ = w.Write(data)
}

// contentDisposition builds an RFC 6266 header that also supports UTF-8 names.
func contentDisposition(name string) string {
	ascii := strings.Map(func(r rune) rune {
		if r < 0x20 || r == 0x7f || r > 0x7e {
			return '-'
		}
		return r
	}, path.Base(name))
	if ascii == "" || ascii == "-" {
		ascii = "firmware.bin"
	}
	return `attachment; filename="` + strings.ReplaceAll(ascii, `"`, "_") +
		`"; filename*=UTF-8''` + url.PathEscape(name)
}

// --- helpers ---

func parseIntQuery(r *http.Request, key string, def int) int {
	v := r.URL.Query().Get(key)
	if v == "" {
		return def
	}
	n, err := strconv.Atoi(v)
	if err != nil {
		return def
	}
	return n
}

func decodeJSON(w http.ResponseWriter, r *http.Request, dst any) error {
	dec := json.NewDecoder(io.LimitReader(r.Body, 1<<20))
	dec.DisallowUnknownFields()
	if err := dec.Decode(dst); err != nil {
		return errors.New("invalid JSON body: " + err.Error())
	}
	return nil
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func writeError(w http.ResponseWriter, status int, msg string) {
	writeJSON(w, status, map[string]any{"error": msg})
}
