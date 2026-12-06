// store.go 状态持久化：JSON 文件写入（临时文件 + 重命名），可模拟失败。
package main

import (
	"encoding/json"
	"errors"
	"os"
	"sync"
)

// FileStore 把 State 以 JSON 落盘；fail 开关用于教学演示持久化失败。
type FileStore struct {
	Path string

	mu   sync.Mutex
	fail bool
}

func NewFileStore(path string) *FileStore { return &FileStore{Path: path} }

func (f *FileStore) SetFail(on bool) {
	f.mu.Lock()
	defer f.mu.Unlock()
	f.fail = on
}

func (f *FileStore) Failing() bool {
	f.mu.Lock()
	defer f.mu.Unlock()
	return f.fail
}

func (f *FileStore) Save(s *State) error {
	if f.Failing() {
		return errors.New("模拟持久化失败")
	}
	data, err := json.Marshal(s)
	if err != nil {
		return err
	}
	tmp := f.Path + ".tmp"
	if err := os.WriteFile(tmp, data, 0o600); err != nil {
		return err
	}
	return os.Rename(tmp, f.Path)
}

// Load 读取已持久化状态；文件不存在时返回 (nil, nil)。
func (f *FileStore) Load() (*State, error) {
	data, err := os.ReadFile(f.Path)
	if errors.Is(err, os.ErrNotExist) {
		return nil, nil
	}
	if err != nil {
		return nil, err
	}
	var s State
	if err := json.Unmarshal(data, &s); err != nil {
		return nil, err
	}
	if s.Skipped == nil {
		s.Skipped = map[string][]byte{}
	}
	if s.Sent == nil {
		s.Sent = map[string]*SentRecord{}
	}
	return &s, nil
}
