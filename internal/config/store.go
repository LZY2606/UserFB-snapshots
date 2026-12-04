// Package config 持久化手势仲裁配置（JSON 文件）。
// 配置只在手势会话创建时被前端快照；服务端保存/刷新不影响进行中的手势。
package config

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sync"
	"time"
)

// Config 是手势配置。Threshold 单位为逻辑像素（CSS px）。
type Config struct {
	Threshold            int       `json:"threshold"`
	PinchThreshold       int       `json:"pinchThreshold"`
	TieBreak             string    `json:"tieBreak"`
	AllowSecondBeforeWin bool      `json:"allowSecondBeforeWin"`
	UpdatedAt            time.Time `json:"updatedAt,omitempty"`
}

// Default 返回材料约定的默认配置：6 逻辑像素、相等竖向优先。
func Default() Config {
	return Config{
		Threshold:            6,
		PinchThreshold:       6,
		TieBreak:             "vertical",
		AllowSecondBeforeWin: true,
	}
}

// Validate 检查配置取值范围。
func (c Config) Validate() error {
	if c.Threshold < 1 || c.Threshold > 200 {
		return errors.New("threshold 必须在 1..200 之间（逻辑像素）")
	}
	if c.PinchThreshold < 1 || c.PinchThreshold > 200 {
		return errors.New("pinchThreshold 必须在 1..200 之间")
	}
	if c.TieBreak != "vertical" {
		return errors.New("tieBreak 目前仅支持 \"vertical\"（相等时竖向优先）")
	}
	return nil
}

// Store 负责 config.json 的读写，并发安全。
type Store struct {
	mu   sync.RWMutex
	path string
	cur  Config
}

// NewStore 打开（或初始化）数据目录中的 config.json。
func NewStore(dataDir string) (*Store, error) {
	if err := os.MkdirAll(dataDir, 0o755); err != nil {
		return nil, fmt.Errorf("创建数据目录: %w", err)
	}
	s := &Store{path: filepath.Join(dataDir, "config.json"), cur: Default()}
	raw, err := os.ReadFile(s.path)
	switch {
	case err == nil:
		var c Config
		if err := json.Unmarshal(raw, &c); err != nil {
			return nil, fmt.Errorf("解析 %s: %w", s.path, err)
		}
		// 旧文件缺字段时用默认值补齐。
		def := Default()
		if c.Threshold == 0 {
			c.Threshold = def.Threshold
		}
		if c.PinchThreshold == 0 {
			c.PinchThreshold = def.PinchThreshold
		}
		if c.TieBreak == "" {
			c.TieBreak = def.TieBreak
		}
		if err := c.Validate(); err != nil {
			return nil, fmt.Errorf("配置文件非法: %w", err)
		}
		s.cur = c
	case errors.Is(err, os.ErrNotExist):
		// 首次运行：写入默认配置，便于用户看到持久化文件。
		if err := s.persistLocked(s.cur); err != nil {
			return nil, err
		}
	default:
		return nil, fmt.Errorf("读取配置: %w", err)
	}
	return s, nil
}

// Get 返回当前配置的副本。
func (s *Store) Get() Config {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.cur
}

// Update 校验并保存新配置。
func (s *Store) Update(c Config) (Config, error) {
	if err := c.Validate(); err != nil {
		return Config{}, err
	}
	c.UpdatedAt = time.Now().UTC()
	s.mu.Lock()
	defer s.mu.Unlock()
	if err := s.persistLocked(c); err != nil {
		return Config{}, err
	}
	s.cur = c
	return c, nil
}

// persistLocked 以临时文件 + 重命名的方式原子写入（调用方持锁）。
func (s *Store) persistLocked(c Config) error {
	raw, err := json.MarshalIndent(c, "", "  ")
	if err != nil {
		return err
	}
	tmp := s.path + ".tmp"
	if err := os.WriteFile(tmp, append(raw, '\n'), 0o644); err != nil {
		return fmt.Errorf("写入配置: %w", err)
	}
	if err := os.Rename(tmp, s.path); err != nil {
		return fmt.Errorf("更新配置: %w", err)
	}
	return nil
}
