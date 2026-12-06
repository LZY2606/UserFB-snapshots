package main

import (
	"embed"
	"encoding/json"
	"io"
	"io/fs"
	"log"
	"net/http"
)

//go:embed web
var webFS embed.FS

// Server 组合静态资源与 JSON API。
type Server struct {
	store *Store
	mux   *http.ServeMux
}

func NewServer(store *Store) *Server {
	s := &Server{store: store, mux: http.NewServeMux()}
	s.routes()
	return s
}

func (s *Server) Handler() http.Handler { return s.mux }

func (s *Server) routes() {
	webSub, err := fs.Sub(webFS, "web")
	if err != nil {
		log.Fatalf("embed web: %v", err)
	}
	s.mux.Handle("GET /", http.FileServerFS(webSub))

	s.mux.HandleFunc("GET /api/seed", func(w http.ResponseWriter, r *http.Request) {
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "project": SeedProject()})
	})
	s.mux.HandleFunc("GET /api/project", func(w http.ResponseWriter, r *http.Request) {
		writeJSON(w, http.StatusOK, s.store.Get())
	})
	s.mux.HandleFunc("PUT /api/project", func(w http.ResponseWriter, r *http.Request) {
		p, err := decodeProject(r)
		if err != nil {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		if err := s.store.Save(p); err != nil {
			writeJSON(w, http.StatusInternalServerError, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"ok": true})
	})

	s.mux.HandleFunc("POST /api/validate", func(w http.ResponseWriter, r *http.Request) {
		req, err := decodeEnvelope(r)
		if err != nil {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		p := req.Project
		if p == nil {
			p = s.store.Get()
		}
		mid := req.ModuleID
		if mid == "" {
			mid = p.RootModuleID
		}
		mod := p.Modules[mid]
		if mod == nil {
			writeJSON(w, http.StatusOK, map[string]any{"ok": false, "issues": []Issue{issuef("unknown_module", "模块不存在: "+mid)}})
			return
		}
		issues := ValidateClosure(p, mid, DraftID, &mod.Draft)
		writeJSON(w, http.StatusOK, map[string]any{"ok": len(issues) == 0, "issues": issues})
	})

	s.mux.HandleFunc("POST /api/switch", func(w http.ResponseWriter, r *http.Request) {
		req, err := decodeEnvelope(r)
		if err != nil {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		if req.Project == nil {
			req.Project = s.store.Get()
		}
		out, issues := ApplySwitch(SwitchRequest{
			Project:    req.Project,
			ModuleID:   req.ModuleID,
			InstanceID: req.InstanceID,
			VersionID:  req.VersionID,
		})
		if len(issues) > 0 {
			writeJSON(w, http.StatusOK, map[string]any{"ok": false, "issues": issues})
			return
		}
		_ = s.store.Save(out) // 成功的换版同时持久化；失败不动存储
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "project": out})
	})

	s.mux.HandleFunc("POST /api/commit", func(w http.ResponseWriter, r *http.Request) {
		req, err := decodeEnvelope(r)
		if err != nil {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		if req.Project == nil {
			req.Project = s.store.Get()
		}
		out, issues := CommitDraft(req.Project, req.ModuleID, req.Note)
		if len(issues) > 0 {
			writeJSON(w, http.StatusOK, map[string]any{"ok": false, "issues": issues})
			return
		}
		_ = s.store.Save(out)
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "project": out})
	})

	s.mux.HandleFunc("POST /api/compare", func(w http.ResponseWriter, r *http.Request) {
		req, err := decodeEnvelope(r)
		if err != nil {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		if req.Project == nil {
			req.Project = s.store.Get()
		}
		res, issues := CompareVersions(req.Project, req.ModuleID, req.A, req.B)
		if len(issues) > 0 {
			writeJSON(w, http.StatusOK, map[string]any{"ok": false, "issues": issues})
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "result": res})
	})

	s.mux.HandleFunc("POST /api/evaluate", func(w http.ResponseWriter, r *http.Request) {
		req, err := decodeEnvelope(r)
		if err != nil {
			writeJSON(w, http.StatusBadRequest, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		if req.Project == nil {
			req.Project = s.store.Get()
		}
		ver := req.VersionID
		if ver == "" {
			ver = DraftID
		}
		out, err := Evaluate(req.Project, req.ModuleID, ver, req.Inputs)
		if err != nil {
			writeJSON(w, http.StatusOK, map[string]any{"ok": false, "error": err.Error()})
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "outputs": out.Outputs, "cones": out.Cones})
	})
}

type envelope struct {
	Project    *Project       `json:"project"`
	ModuleID   string         `json:"moduleId"`
	InstanceID string         `json:"instanceId"`
	VersionID  string         `json:"versionId"`
	A          string         `json:"a"`
	B          string         `json:"b"`
	Note       string         `json:"note"`
	Inputs     map[string]int `json:"inputs"`
}

func decodeEnvelope(r *http.Request) (*envelope, error) {
	dec := json.NewDecoder(io.LimitReader(r.Body, 16<<20))
	dec.DisallowUnknownFields()
	var e envelope
	if err := dec.Decode(&e); err != nil {
		return nil, err
	}
	return &e, nil
}

func decodeProject(r *http.Request) (*Project, error) {
	dec := json.NewDecoder(io.LimitReader(r.Body, 16<<20))
	var p Project
	if err := dec.Decode(&p); err != nil {
		return nil, err
	}
	return &p, nil
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	enc := json.NewEncoder(w)
	enc.SetEscapeHTML(false)
	_ = enc.Encode(v)
}
