// Command pairdoc 启动本地双文档对照应用：
// 用 Go 标准库提供两份本地培训手册文档、人工给定的块对应表（含校验/更新接口）
// 以及原生浏览器前端（web/ 目录，使用原生 ES Module，无第三方依赖）。
//
// 启动：go run . [-addr 127.0.0.1:8080]
// 然后浏览器打开 http://127.0.0.1:8080/
package main

import (
	"embed"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"io/fs"
	"log"
	"net/http"
	"os"
	"strings"
	"sync"
)

//go:embed all:web
var webFS embed.FS

//go:embed all:data
var dataFS embed.FS

// Block 是文档中的稳定块。ID 在同一文档内唯一，对应表只引用 ID。
type Block struct {
	ID       string   `json:"id"`
	Type     string   `json:"type"` // h2 | p | list | note
	Text     string   `json:"text,omitempty"`
	Items    []string `json:"items,omitempty"`
	Foldable bool     `json:"foldable,omitempty"`
}

// Document 是一份本地文档（原文或改写版）。
type Document struct {
	ID       string  `json:"id"`
	Title    string  `json:"title"`
	Subtitle string  `json:"subtitle,omitempty"`
	Lang     string  `json:"lang,omitempty"`
	Blocks   []Block `json:"blocks"`
}

// Group 是人工给定的一组对应块。Left/Right 分别引用 original/rewrite 的块 ID，
// 任一侧可为空（空侧视为无对照），但不得同时为空；块不跨组共享，顺序不得交叉。
type Group struct {
	ID    string   `json:"id"`
	Left  []string `json:"left"`
	Right []string `json:"right"`
	Note  string   `json:"note,omitempty"`
}

// Mapping 是人工块对应表。
type Mapping struct {
	Version   string  `json:"version"`
	Title     string  `json:"title"`
	UpdatedAt string  `json:"updatedAt,omitempty"`
	Note      string  `json:"note,omitempty"`
	Groups    []Group `json:"groups"`
}

type mappingVersion struct {
	ID    string  `json:"id"`
	Label string  `json:"label"`
	File  string  `json:"file"`
	Table Mapping `json:"-"`
}

// Server 持有嵌入的文档与对应表，以及运行时通过 POST 更新的当前对应表。
type Server struct {
	docs     map[string]Document
	versions map[string]mappingVersion
	mu       sync.Mutex
	current  *Mapping // 非 nil 时覆盖默认 v1
	currentID string
}

func loadEmbeddedJSON[T any](name string) (T, error) {
	var v T
	b, err := dataFS.ReadFile(name)
	if err != nil {
		return v, fmt.Errorf("读取嵌入文件 %s: %w", name, err)
	}
	if err := json.Unmarshal(b, &v); err != nil {
		return v, fmt.Errorf("解析 %s: %w", name, err)
	}
	return v, nil
}

func newServer() (*Server, error) {
	orig, err := loadEmbeddedJSON[Document]("data/original.json")
	if err != nil {
		return nil, err
	}
	rewrite, err := loadEmbeddedJSON[Document]("data/rewrite.json")
	if err != nil {
		return nil, err
	}
	v1, err := loadEmbeddedJSON[Mapping]("data/mapping.json")
	if err != nil {
		return nil, err
	}
	v2, err := loadEmbeddedJSON[Mapping]("data/mapping-alt.json")
	if err != nil {
		return nil, err
	}
	s := &Server{
		docs: map[string]Document{orig.ID: orig, rewrite.ID: rewrite},
		versions: map[string]mappingVersion{
			"v1":  {ID: "v1", Label: v1.Title, File: "data/mapping.json", Table: v1},
			"alt": {ID: "alt", Label: v2.Title, File: "data/mapping-alt.json", Table: v2},
		},
		currentID: "v1",
	}
	if errs := validateMapping(s.docs, v1); len(errs) > 0 {
		return nil, fmt.Errorf("内置对应表 mapping.json 校验失败:\n  - %s", strings.Join(errs, "\n  - "))
	}
	if errs := validateMapping(s.docs, v2); len(errs) > 0 {
		return nil, fmt.Errorf("内置对应表 mapping-alt.json 校验失败:\n  - %s", strings.Join(errs, "\n  - "))
	}
	if errs := validateDocuments(orig, rewrite); len(errs) > 0 {
		return nil, fmt.Errorf("内置文档校验失败:\n  - %s", strings.Join(errs, "\n  - "))
	}
	return s, nil
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func writeError(w http.ResponseWriter, status int, msg string) {
	writeJSON(w, status, map[string]any{"ok": false, "error": msg})
}

func (s *Server) handleHealth(w http.ResponseWriter, _ *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "service": "pairdoc", "docs": len(s.docs)})
}

func (s *Server) handleDocuments(w http.ResponseWriter, _ *http.Request) {
	out := make([]map[string]any, 0, len(s.docs))
	for _, id := range []string{"original", "rewrite"} {
		d := s.docs[id]
		out = append(out, map[string]any{
			"id": d.ID, "title": d.Title, "subtitle": d.Subtitle,
			"blockCount": len(d.Blocks),
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{"documents": out})
}

func (s *Server) handleDocument(w http.ResponseWriter, r *http.Request) {
	id := r.PathValue("id")
	d, ok := s.docs[id]
	if !ok {
		writeError(w, http.StatusNotFound, fmt.Sprintf("未知文档 %q（可用：original、rewrite）", id))
		return
	}
	writeJSON(w, http.StatusOK, d)
}

// currentMapping 返回当前生效对应表及其版本 id/来源。
func (s *Server) currentMapping() (Mapping, string, string) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.current != nil {
		return *s.current, "custom", "POST /api/mapping（浏览器编辑）"
	}
	v := s.versions[s.currentID]
	return v.Table, v.ID, v.File
}

func (s *Server) handleMappingGet(w http.ResponseWriter, r *http.Request) {
	if v := r.URL.Query().Get("version"); v != "" {
		mv, ok := s.versions[v]
		if !ok {
			writeError(w, http.StatusBadRequest, fmt.Sprintf("未知对应表版本 %q（可用：v1、alt）", v))
			return
		}
		errs := validateMapping(s.docs, mv.Table)
		writeJSON(w, http.StatusOK, map[string]any{
			"ok": len(errs) == 0, "versionId": mv.ID, "source": mv.File,
			"mapping": mv.Table, "errors": errs,
		})
		return
	}
	m, vid, src := s.currentMapping()
	errs := validateMapping(s.docs, m)
	writeJSON(w, http.StatusOK, map[string]any{
		"ok": len(errs) == 0, "versionId": vid, "source": src,
		"mapping": m, "errors": errs,
	})
}

func (s *Server) handleMappingVersions(w http.ResponseWriter, _ *http.Request) {
	out := make([]map[string]any, 0, len(s.versions))
	for _, id := range []string{"v1", "alt"} {
		v := s.versions[id]
		out = append(out, map[string]any{
			"id": v.ID, "label": v.Label, "file": v.File, "groupCount": len(v.Table.Groups),
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{"versions": out})
}

// parseMappingBody 接受两种请求体：直接是 Mapping，或 {"mapping": {...}}。
func parseMappingBody(r *http.Request) (Mapping, error) {
	raw, err := readLimited(r)
	if err != nil {
		return Mapping{}, err
	}
	var wrapped struct {
		Mapping json.RawMessage `json:"mapping"`
	}
	if err := json.Unmarshal(raw, &wrapped); err == nil && len(wrapped.Mapping) > 0 {
		var m Mapping
		if err := json.Unmarshal(wrapped.Mapping, &m); err != nil {
			return Mapping{}, fmt.Errorf("mapping 字段不是合法 JSON: %w", err)
		}
		return m, nil
	}
	var m Mapping
	if err := json.Unmarshal(raw, &m); err != nil {
		return Mapping{}, fmt.Errorf("请求体不是合法对应表 JSON: %w", err)
	}
	return m, nil
}

func readLimited(r *http.Request) ([]byte, error) {
	defer r.Body.Close()
	b := make([]byte, 0, 1<<20)
	buf := make([]byte, 4096)
	total := 0
	for {
		n, err := r.Body.Read(buf)
		total += n
		if total > 2<<20 {
			return nil, fmt.Errorf("请求体超过 2MiB 限制")
		}
		b = append(b, buf[:n]...)
		if err != nil {
			if errors.Is(err, io.EOF) || err == io.ErrUnexpectedEOF {
				return b, nil
			}
			return nil, err
		}
	}
}

func (s *Server) handleMappingValidate(w http.ResponseWriter, r *http.Request) {
	m, err := parseMappingBody(r)
	if err != nil {
		writeError(w, http.StatusBadRequest, err.Error())
		return
	}
	errs := validateMapping(s.docs, m)
	writeJSON(w, http.StatusOK, map[string]any{
		"ok": len(errs) == 0, "errors": errs,
		"groupCount": len(m.Groups),
	})
}

func (s *Server) handleMappingSet(w http.ResponseWriter, r *http.Request) {
	m, err := parseMappingBody(r)
	if err != nil {
		writeError(w, http.StatusBadRequest, err.Error())
		return
	}
	errs := validateMapping(s.docs, m)
	if len(errs) > 0 {
		writeJSON(w, http.StatusUnprocessableEntity, map[string]any{"ok": false, "errors": errs})
		return
	}
	s.mu.Lock()
	mCopy := m
	s.current = &mCopy
	s.currentID = "custom"
	s.mu.Unlock()
	log.Printf("对应表已更新为自定义版本：%s（%d 组）", m.Version, len(m.Groups))
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "versionId": "custom", "mapping": m})
}

func (s *Server) handleMappingReset(w http.ResponseWriter, _ *http.Request) {
	s.mu.Lock()
	s.current = nil
	s.currentID = "v1"
	s.mu.Unlock()
	m, vid, src := s.currentMapping()
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "versionId": vid, "source": src, "mapping": m})
}

// logging 记录每个请求，便于演示时在终端看到 API 调用。
func logging(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		next.ServeHTTP(w, r)
		log.Printf("%s %s", r.Method, r.URL.RequestURI())
	})
}

// assetMIME 显式设置前端资源的 MIME：浏览器对 <script type="module"> 做严格
// JavaScript MIME 检查，部分系统的 mime 库不识别 .mjs，这里兜底。
func assetMIME(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch {
		case strings.HasSuffix(r.URL.Path, ".mjs"), strings.HasSuffix(r.URL.Path, ".js"):
			w.Header().Set("Content-Type", "text/javascript; charset=utf-8")
		case strings.HasSuffix(r.URL.Path, ".css"):
			w.Header().Set("Content-Type", "text/css; charset=utf-8")
		case strings.HasSuffix(r.URL.Path, ".html"), r.URL.Path == "/":
			w.Header().Set("Content-Type", "text/html; charset=utf-8")
		case strings.HasSuffix(r.URL.Path, ".json"):
			w.Header().Set("Content-Type", "application/json; charset=utf-8")
		}
		next.ServeHTTP(w, r)
	})
}

func (s *Server) routes() http.Handler {
	mux := http.NewServeMux()

	mux.HandleFunc("GET /api/health", s.handleHealth)
	mux.HandleFunc("GET /api/documents", s.handleDocuments)
	mux.HandleFunc("GET /api/documents/{id}", s.handleDocument)
	mux.HandleFunc("GET /api/mapping/versions", s.handleMappingVersions)
	mux.HandleFunc("GET /api/mapping", s.handleMappingGet)
	mux.HandleFunc("POST /api/mapping/validate", s.handleMappingValidate)
	mux.HandleFunc("POST /api/mapping/reset", s.handleMappingReset)
	mux.HandleFunc("POST /api/mapping", s.handleMappingSet)

	webSub, err := fs.Sub(webFS, "web")
	if err != nil {
		log.Fatalf("嵌入前端资源失败: %v", err)
	}
	mux.Handle("GET /", http.FileServerFS(webSub))

	return logging(assetMIME(mux))
}

func main() {
	addr := flag.String("addr", os.Getenv("ADDR"), "监听地址（默认 127.0.0.1:8080，可用 ADDR 环境变量）")
	flag.Parse()
	if *addr == "" {
		*addr = "127.0.0.1:8080"
	}

	srv, err := newServer()
	if err != nil {
		log.Fatalf("初始化失败: %v", err)
	}
	httpSrv := &http.Server{Addr: *addr, Handler: srv.routes()}
	log.Printf("双文档对照应用已启动：http://%s/ （Ctrl+C 停止）", *addr)
	log.Printf("API：GET /api/documents、GET /api/mapping、POST /api/mapping/validate")
	if err := httpSrv.ListenAndServe(); err != nil && err != http.ErrServerClosed {
		log.Fatalf("服务启动失败: %v", err)
	}
}
