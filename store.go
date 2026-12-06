package main

import (
	"encoding/json"
	"os"
	"path/filepath"
	"sync"
)

// Store 是服务器端的工程存储：内存中保存当前工程，并可选持久化到 data/project.json。
type Store struct {
	mu       sync.RWMutex
	path     string
	project  *Project
}

func NewStore(dataDir string) *Store {
	if dataDir == "" {
		dataDir = "data"
	}
	s := &Store{path: filepath.Join(dataDir, "project.json"), project: SeedProject()}
	if b, err := os.ReadFile(s.path); err == nil {
		var p Project
		if err := json.Unmarshal(b, &p); err == nil && p.Modules != nil && p.RootModuleID != "" {
			s.project = NormalizeProject(&p)
		}
	}
	return s
}

func (s *Store) Get() *Project {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return CloneProject(s.project)
}

// Save 替换内存工程并尽力写入磁盘；磁盘失败不影响内存服务。
func (s *Store) Save(p *Project) error {
	if p == nil {
		return nil
	}
	s.mu.Lock()
	s.project = CloneProject(p)
	s.mu.Unlock()

	if s.path == "" {
		return nil
	}
	if err := os.MkdirAll(filepath.Dir(s.path), 0o755); err != nil {
		return err
	}
	b, err := json.MarshalIndent(p, "", "  ")
	if err != nil {
		return err
	}
	tmp := s.path + ".tmp"
	if err := os.WriteFile(tmp, b, 0o644); err != nil {
		return err
	}
	return os.Rename(tmp, s.path)
}
