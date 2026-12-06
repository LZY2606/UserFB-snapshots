// Package store persists layouts as canonical JSON files on disk. Saving is
// validate-then-write, and reopening returns the same bytes, so state ids and
// edge identities never change across save/reopen.
package store

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strings"
	"sync"

	"layoutlab/internal/layout"
)

var ErrInvalidID = errors.New("invalid layout id")

var idPattern = regexp.MustCompile(`^[a-z0-9][a-z0-9-]{0,63}$`)

// Store is a directory of layout JSON files, safe for concurrent requests.
type Store struct {
	Dir string
	mu  sync.Mutex
}

func New(dir string) *Store { return &Store{Dir: dir} }

func (s *Store) path(id string) string { return filepath.Join(s.Dir, id+".json") }

// Canonical serializes a layout in the stable on-disk form.
func Canonical(l *layout.Layout) ([]byte, error) {
	b, err := json.MarshalIndent(l, "", "  ")
	if err != nil {
		return nil, err
	}
	return append(b, '\n'), nil
}

// Save rejects invalid layouts and unknown/unsafe ids, then writes the layout.
func (s *Store) Save(l *layout.Layout) (layout.Validation, error) {
	if l == nil {
		return layout.Validation{OK: false}, errors.New("empty layout")
	}
	if !idPattern.MatchString(l.ID) {
		return layout.Validation{OK: false}, fmt.Errorf("%w: %q", ErrInvalidID, l.ID)
	}
	v := layout.Validate(l)
	if !v.OK {
		return v, nil
	}
	b, err := Canonical(l)
	if err != nil {
		return v, err
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if err := os.MkdirAll(s.Dir, 0o755); err != nil {
		return v, err
	}
	tmp := s.path(l.ID) + ".tmp"
	if err := os.WriteFile(tmp, b, 0o644); err != nil {
		return v, err
	}
	if err := os.Rename(tmp, s.path(l.ID)); err != nil {
		return v, err
	}
	return v, nil
}

// Load reads a saved layout. The returned layout keeps its state ids verbatim.
func (s *Store) Load(id string) (*layout.Layout, error) {
	if !idPattern.MatchString(id) {
		return nil, fmt.Errorf("%w: %q", ErrInvalidID, id)
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	b, err := os.ReadFile(s.path(id))
	if err != nil {
		return nil, err
	}
	var l layout.Layout
	if err := json.Unmarshal(b, &l); err != nil {
		return nil, err
	}
	return &l, nil
}

// List returns saved layout ids, newest name order.
func (s *Store) List() ([]string, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	entries, err := os.ReadDir(s.Dir)
	if err != nil {
		if os.IsNotExist(err) {
			return []string{}, nil
		}
		return nil, err
	}
	ids := []string{}
	for _, e := range entries {
		if e.IsDir() || !strings.HasSuffix(e.Name(), ".json") {
			continue
		}
		ids = append(ids, strings.TrimSuffix(e.Name(), ".json"))
	}
	sort.Strings(ids)
	return ids, nil
}

// Delete removes a saved layout.
func (s *Store) Delete(id string) error {
	if !idPattern.MatchString(id) {
		return fmt.Errorf("%w: %q", ErrInvalidID, id)
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	err := os.Remove(s.path(id))
	if os.IsNotExist(err) {
		return os.ErrNotExist
	}
	return err
}
