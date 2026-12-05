// Package store persists the workspace document on disk (managed by the Go
// server). Writes are atomic: the new file is written to a temporary sibling
// and renamed over the old one, so a crash never leaves a half-written
// workspace.
package store

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sync"

	"workspacelayout/internal/model"
)

// Store owns one workspace file.
type Store struct {
	mu   sync.Mutex
	path string
}

// New returns a store rooted at path. The file need not exist yet.
func New(path string) *Store {
	return &Store{path: filepath.Clean(path)}
}

// Path returns the workspace file path.
func (s *Store) Path() string { return s.path }

// Load reads the document. A missing file yields the empty seed produced by
// seed(). A corrupt file is an error and is not silently overwritten.
func (s *Store) Load() (model.Doc, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.loadLocked()
}

func (s *Store) loadLocked() (model.Doc, error) {
	b, err := os.ReadFile(s.path)
	if err != nil {
		if errors.Is(err, os.ErrNotExist) {
			return model.Doc{Schema: 1}, nil
		}
		return model.Doc{}, err
	}
	var doc model.Doc
	if err := json.Unmarshal(b, &doc); err != nil {
		return model.Doc{}, fmt.Errorf("workspace file %s is corrupt: %w", s.path, err)
	}
	if doc.Schema == 0 {
		doc.Schema = 1
	}
	if doc.Schema != 1 {
		return model.Doc{}, fmt.Errorf("unsupported workspace schema %d", doc.Schema)
	}
	return doc, nil
}

// Save writes the document atomically.
func (s *Store) Save(doc model.Doc) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.saveLocked(doc)
}

func (s *Store) saveLocked(doc model.Doc) error {
	if err := os.MkdirAll(filepath.Dir(s.path), 0o755); err != nil {
		return err
	}
	b, err := doc.Marshal()
	if err != nil {
		return err
	}
	tmp, err := os.CreateTemp(filepath.Dir(s.path), ".workspace-*.tmp")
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
	return os.Rename(tmpName, s.path)
}

// Update atomically loads, mutates and saves a document. The mutation works
// on a copy; if it fails nothing is written.
func (s *Store) Update(mutate func(*model.Doc) error) (model.Doc, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	doc, err := s.loadLocked()
	if err != nil {
		return model.Doc{}, err
	}
	if err := mutate(&doc); err != nil {
		return model.Doc{}, err
	}
	if err := s.saveLocked(doc); err != nil {
		return model.Doc{}, err
	}
	return doc, nil
}
