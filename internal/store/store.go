// Package store persists prototypes, playback sessions and collected device
// requests to a single JSON document. Everything stays local on disk; there
// is no external service or workflow engine.
package store

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sync"

	"protocast/internal/model"
)

var ErrNotFound = errors.New("记录不存在")

// Document is the on-disk representation.
type Document struct {
	Prototypes map[string]*model.Prototype     `json:"prototypes"`
	Sessions   map[string]*model.Session       `json:"sessions"`
	Requests   map[string]*model.RequestRecord `json:"requests"`
}

type Store struct {
	mu   sync.Mutex
	path string
	doc  *Document
}

// Open loads the document at dir/data.json, creating an empty one if absent.
func Open(dir string) (*Store, error) {
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return nil, fmt.Errorf("创建数据目录: %w", err)
	}
	path := filepath.Join(dir, "data.json")
	doc := &Document{
		Prototypes: map[string]*model.Prototype{},
		Sessions:   map[string]*model.Session{},
		Requests:   map[string]*model.RequestRecord{},
	}
	if bytes, err := os.ReadFile(path); err == nil {
		if err := json.Unmarshal(bytes, doc); err != nil {
			return nil, fmt.Errorf("解析数据文件: %w", err)
		}
		if doc.Prototypes == nil {
			doc.Prototypes = map[string]*model.Prototype{}
		}
		if doc.Sessions == nil {
			doc.Sessions = map[string]*model.Session{}
		}
		if doc.Requests == nil {
			doc.Requests = map[string]*model.RequestRecord{}
		}
	} else if !errors.Is(err, os.ErrNotExist) {
		return nil, fmt.Errorf("读取数据文件: %w", err)
	}
	return &Store{path: path, doc: doc}, nil
}

func (s *Store) lock()   { s.mu.Lock() }
func (s *Store) unlock() { s.mu.Unlock() }

// persist writes the document atomically (temp file + rename). Callers hold mu.
func (s *Store) persist() error {
	bytes, err := json.MarshalIndent(s.doc, "", "  ")
	if err != nil {
		return err
	}
	tmp := s.path + ".tmp"
	if err := os.WriteFile(tmp, bytes, 0o644); err != nil {
		return err
	}
	return os.Rename(tmp, s.path)
}

// ---------- prototypes ----------

func (s *Store) ListPrototypes() []*model.Prototype {
	s.lock()
	defer s.unlock()
	out := make([]*model.Prototype, 0, len(s.doc.Prototypes))
	for _, p := range s.doc.Prototypes {
		out = append(out, clone(p))
	}
	return out
}

func (s *Store) GetPrototype(id string) (*model.Prototype, error) {
	s.lock()
	defer s.unlock()
	p, ok := s.doc.Prototypes[id]
	if !ok {
		return nil, fmt.Errorf("%w: 原型 %q", ErrNotFound, id)
	}
	return clone(p), nil
}

// PutPrototype inserts or replaces a prototype.
func (s *Store) PutPrototype(p *model.Prototype) error {
	s.lock()
	defer s.unlock()
	s.doc.Prototypes[p.ID] = clone(p)
	return s.persist()
}

func (s *Store) DeletePrototype(id string) error {
	s.lock()
	defer s.unlock()
	if _, ok := s.doc.Prototypes[id]; !ok {
		return fmt.Errorf("%w: 原型 %q", ErrNotFound, id)
	}
	delete(s.doc.Prototypes, id)
	return s.persist()
}

// ---------- sessions ----------

func (s *Store) ListSessions() []*model.Session {
	s.lock()
	defer s.unlock()
	out := make([]*model.Session, 0, len(s.doc.Sessions))
	for _, sess := range s.doc.Sessions {
		out = append(out, clone(sess))
	}
	return out
}

func (s *Store) GetSession(id string) (*model.Session, error) {
	s.lock()
	defer s.unlock()
	sess, ok := s.doc.Sessions[id]
	if !ok {
		return nil, fmt.Errorf("%w: 播放 %q", ErrNotFound, id)
	}
	return clone(sess), nil
}

func (s *Store) PutSession(sess *model.Session) error {
	s.lock()
	defer s.unlock()
	s.doc.Sessions[sess.ID] = clone(sess)
	return s.persist()
}

// ---------- requests ----------

func (s *Store) ListRequests() []*model.RequestRecord {
	s.lock()
	defer s.unlock()
	out := make([]*model.RequestRecord, 0, len(s.doc.Requests))
	for _, r := range s.doc.Requests {
		out = append(out, clone(r))
	}
	return out
}

func (s *Store) GetRequest(id string) (*model.RequestRecord, error) {
	s.lock()
	defer s.unlock()
	r, ok := s.doc.Requests[id]
	if !ok {
		return nil, fmt.Errorf("%w: 请求 %q", ErrNotFound, id)
	}
	return clone(r), nil
}

// PutRequest inserts a new request record. It refuses to overwrite an
// existing ID: unique request IDs must never be re-emitted.
func (s *Store) PutRequest(r *model.RequestRecord) error {
	s.lock()
	defer s.unlock()
	if _, exists := s.doc.Requests[r.ID]; exists {
		return fmt.Errorf("请求 ID 已存在: %q", r.ID)
	}
	s.doc.Requests[r.ID] = clone(r)
	return s.persist()
}

// ConfirmRequest marks a request confirmed. Unknown IDs are an error.
func (s *Store) ConfirmRequest(id, at string) (*model.RequestRecord, error) {
	s.lock()
	defer s.unlock()
	r, ok := s.doc.Requests[id]
	if !ok {
		return nil, fmt.Errorf("%w: 请求 %q", ErrNotFound, id)
	}
	r.Confirmed = true
	r.ConfirmedAt = at
	if err := s.persist(); err != nil {
		return nil, err
	}
	return clone(r), nil
}

func clone[T any](v *T) *T {
	bytes, err := json.Marshal(v)
	if err != nil {
		panic(err)
	}
	var out T
	if err := json.Unmarshal(bytes, &out); err != nil {
		panic(err)
	}
	return &out
}
