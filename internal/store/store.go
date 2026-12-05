// Package store persists editor documents: rule version, source text and
// manual disambiguation choices. Files are written atomically.
package store

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"time"
)

var ErrNotFound = errors.New("document not found")

type Choice struct {
	Cells      string   `json:"cells"`
	Source     string   `json:"source"`
	Candidates []string `json:"candidates,omitempty"`
	DecidedAt  string   `json:"decidedAt,omitempty"`
}

type Document struct {
	Schema       int             `json:"schema"`
	ID           string          `json:"id"`
	Name         string          `json:"name,omitempty"`
	Rules        json.RawMessage `json:"rules"`
	RulesVersion string          `json:"rulesVersion"`
	Text         string          `json:"text"`
	Choices      []Choice        `json:"choices"`
	Revision     int64           `json:"revision"`
	SavedAt      time.Time       `json:"savedAt"`
}

type Store struct {
	dir string
	mu  sync.Mutex
}

func New(dir string) (*Store, error) {
	if dir == "" {
		return nil, errors.New("store directory is empty")
	}
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return nil, fmt.Errorf("create store dir: %w", err)
	}
	return &Store{dir: dir}, nil
}

func (s *Store) path(id string) (string, error) {
	if !validID(id) {
		return "", fmt.Errorf("invalid document id %q", id)
	}
	return filepath.Join(s.dir, id+".json"), nil
}

func validID(id string) bool {
	if len(id) == 0 || len(id) > 64 {
		return false
	}
	for _, r := range id {
		if r >= 'a' && r <= 'z' || r >= 'A' && r <= 'Z' || r >= '0' && r <= '9' || r == '-' || r == '_' {
			continue
		}
		return false
	}
	return true
}

func (s *Store) Save(doc Document) (Document, error) {
	p, err := s.path(doc.ID)
	if err != nil {
		return Document{}, err
	}
	if doc.Schema == 0 {
		doc.Schema = 1
	}
	if doc.Choices == nil {
		doc.Choices = []Choice{}
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	doc.Revision++
	doc.SavedAt = time.Now().UTC().Truncate(time.Millisecond)
	return doc, writeAtomic(p, doc)
}

func (s *Store) Load(id string) (Document, error) {
	p, err := s.path(id)
	if err != nil {
		return Document{}, err
	}
	b, err := os.ReadFile(p)
	if errors.Is(err, os.ErrNotExist) {
		return Document{}, ErrNotFound
	}
	if err != nil {
		return Document{}, err
	}
	var doc Document
	if err := json.Unmarshal(b, &doc); err != nil {
		return Document{}, fmt.Errorf("parse document %q: %w", id, err)
	}
	if doc.Schema != 1 {
		return Document{}, fmt.Errorf("document %q has unsupported schema %d", id, doc.Schema)
	}
	if doc.Choices == nil {
		doc.Choices = []Choice{}
	}
	return doc, nil
}

func (s *Store) Delete(id string) error {
	p, err := s.path(id)
	if err != nil {
		return err
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	err = os.Remove(p)
	if errors.Is(err, os.ErrNotExist) {
		return ErrNotFound
	}
	return err
}

// List returns every document, most recently saved first.
func (s *Store) List() ([]Document, error) {
	entries, err := os.ReadDir(s.dir)
	if err != nil {
		return nil, err
	}
	var out []Document
	for _, e := range entries {
		if e.IsDir() || !strings.HasSuffix(e.Name(), ".json") {
			continue
		}
		id := strings.TrimSuffix(e.Name(), ".json")
		doc, err := s.Load(id)
		if err != nil {
			continue
		}
		out = append(out, doc)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].SavedAt.After(out[j].SavedAt) })
	if out == nil {
		out = []Document{}
	}
	return out, nil
}

func writeAtomic(path string, doc Document) error {
	b, err := json.MarshalIndent(doc, "", "  ")
	if err != nil {
		return err
	}
	b = append(b, '\n')
	tmp, err := os.CreateTemp(filepath.Dir(path), ".doc-*.json")
	if err != nil {
		return err
	}
	tmpName := tmp.Name()
	defer os.Remove(tmpName)
	if _, err := tmp.Write(b); err != nil {
		tmp.Close()
		return err
	}
	if err := tmp.Sync(); err != nil {
		tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	return os.Rename(tmpName, path)
}
