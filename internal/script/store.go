// Package script 保存可重放的合成输入脚本：内置脚本来自 web/scripts
// （go:embed，与前端同源），用户脚本持久化到 <dataDir>/scripts/*.json。
package script

import (
	"embed"
	"encoding/json"
	"errors"
	"fmt"
	"io/fs"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strings"
	"sync"
	"time"

	"gesturelab/internal/gesture"
)

// Summary 是脚本列表项（不含完整 steps）。
type Summary struct {
	ID          string    `json:"id"`
	Name        string    `json:"name"`
	Description string    `json:"description,omitempty"`
	CaseRef     string    `json:"caseRef,omitempty"`
	StepsCount  int       `json:"stepsCount"`
	Builtin     bool      `json:"builtin"`
	UpdatedAt   time.Time `json:"updatedAt,omitempty"`
}

// Store 管理脚本库。
type Store struct {
	mu       sync.RWMutex
	dir      string
	builtin  map[string]gesture.Script
	builtins []Summary
}

var safeID = regexp.MustCompile(`[^a-z0-9-_]+`)

// NewStore 创建脚本存储，并从嵌入的 webFS 读取内置脚本（scripts/*.json，
// 跳过 index.json 清单）。
func NewStore(dataDir string, webFS embed.FS) (*Store, error) {
	dir := filepath.Join(dataDir, "scripts")
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return nil, fmt.Errorf("创建脚本目录: %w", err)
	}
	s := &Store{dir: dir, builtin: map[string]gesture.Script{}}

	entries, err := fs.ReadDir(webFS, "scripts")
	if err != nil {
		return nil, fmt.Errorf("读取内嵌脚本目录: %w", err)
	}
	for _, ent := range entries {
		if ent.IsDir() || !strings.HasSuffix(ent.Name(), ".json") || ent.Name() == "index.json" {
			continue
		}
		raw, err := fs.ReadFile(webFS, filepath.Join("scripts", ent.Name()))
		if err != nil {
			return nil, err
		}
		var sc gesture.Script
		if err := json.Unmarshal(raw, &sc); err != nil {
			return nil, fmt.Errorf("内置脚本 %s 解析失败: %w", ent.Name(), err)
		}
		if sc.ID == "" {
			sc.ID = strings.TrimSuffix(ent.Name(), ".json")
		}
		if err := Validate(sc); err != nil {
			return nil, fmt.Errorf("内置脚本 %s 非法: %w", ent.Name(), err)
		}
		s.builtin[sc.ID] = sc
		s.builtins = append(s.builtins, Summary{
			ID: sc.ID, Name: sc.Name, Description: sc.Description,
			CaseRef: sc.CaseRef, StepsCount: len(sc.Steps), Builtin: true,
		})
	}
	sort.Slice(s.builtins, func(i, j int) bool { return s.builtins[i].ID < s.builtins[j].ID })
	return s, nil
}

// Validate 做与前端 validateScript 对齐的结构校验。
func Validate(sc gesture.Script) error {
	if len(sc.Steps) == 0 {
		return errors.New("steps 必须是非空数组")
	}
	validType := map[string]bool{
		"pointerdown": true, "pointermove": true, "pointerup": true,
		"pointercancel": true, "abort": true,
	}
	for i, st := range sc.Steps {
		if !validType[st.Type] {
			return fmt.Errorf("steps[%d].type 非法: %q", i, st.Type)
		}
		if st.PointerID == 0 && st.Type != "abort" {
			return fmt.Errorf("steps[%d].pointerId 必须非零", i)
		}
	}
	if sc.Steps[0].Type != "pointerdown" && sc.Steps[0].Type != "abort" {
		return errors.New("第一个步骤应为 pointerdown")
	}
	if sc.Config != nil {
		if sc.Config.Threshold < 0 || sc.Config.PinchThreshold < 0 {
			return errors.New("config 阈值不能为负")
		}
		if sc.Config.TieBreak != "" && sc.Config.TieBreak != "vertical" {
			return errors.New("tieBreak 仅支持 vertical")
		}
	}
	return nil
}

// List 返回内置 + 用户脚本的摘要（内置在前，按 ID 排序）。
func (s *Store) List() []Summary {
	s.mu.RLock()
	defer s.mu.RUnlock()
	out := make([]Summary, 0, len(s.builtins)+16)
	out = append(out, s.builtins...)
	userEntries, _ := os.ReadDir(s.dir)
	for _, ent := range userEntries {
		if ent.IsDir() || !strings.HasSuffix(ent.Name(), ".json") {
			continue
		}
		sc, err := s.readFile(filepath.Join(s.dir, ent.Name()))
		if err != nil {
			continue
		}
		out = append(out, Summary{
			ID: sc.ID, Name: sc.Name, Description: sc.Description, CaseRef: sc.CaseRef,
			StepsCount: len(sc.Steps), Builtin: false, UpdatedAt: fileModTime(filepath.Join(s.dir, ent.Name())),
		})
	}
	sort.SliceStable(out, func(i, j int) bool {
		if out[i].Builtin != out[j].Builtin {
			return out[i].Builtin // 内置排前
		}
		return out[i].ID < out[j].ID
	})
	return out
}

// Get 按 ID 取脚本：先用户目录，再内置。
func (s *Store) Get(id string) (gesture.Script, bool) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	if sc, ok := s.builtin[id]; ok {
		return sc, true
	}
	name := sanitizeID(id) + ".json"
	sc, err := s.readFile(filepath.Join(s.dir, name))
	if err != nil {
		return gesture.Script{}, false
	}
	return sc, true
}

// Save 校验并持久化用户脚本；ID 为空时生成。返回保存后的脚本。
func (s *Store) Save(sc gesture.Script) (gesture.Script, error) {
	if err := Validate(sc); err != nil {
		return gesture.Script{}, err
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	_, isBuiltin := s.builtin[sc.ID]
	if sc.ID == "" || isBuiltin {
		base := sanitizeID(sc.Name)
		if base == "" {
			base = "script"
		}
		sc.ID = fmt.Sprintf("u-%s-%d", base, time.Now().UnixMilli())
	} else {
		sc.ID = sanitizeID(sc.ID)
	}
	// 不允许覆盖内置 ID（上面已处理），文件名与 ID 一致。
	raw, err := json.MarshalIndent(sc, "", "  ")
	if err != nil {
		return gesture.Script{}, err
	}
	path := filepath.Join(s.dir, sc.ID+".json")
	tmp := path + ".tmp"
	if err := os.WriteFile(tmp, append(raw, '\n'), 0o644); err != nil {
		return gesture.Script{}, fmt.Errorf("写入脚本: %w", err)
	}
	if err := os.Rename(tmp, path); err != nil {
		return gesture.Script{}, fmt.Errorf("保存脚本: %w", err)
	}
	return sc, nil
}

func (s *Store) readFile(path string) (gesture.Script, error) {
	raw, err := os.ReadFile(path)
	if err != nil {
		return gesture.Script{}, err
	}
	var sc gesture.Script
	if err := json.Unmarshal(raw, &sc); err != nil {
		return gesture.Script{}, err
	}
	return sc, nil
}

func sanitizeID(id string) string {
	id = strings.ToLower(strings.TrimSpace(id))
	id = safeID.ReplaceAllString(id, "-")
	id = strings.Trim(id, "-")
	if len(id) > 60 {
		id = id[:60]
	}
	return id
}

func fileModTime(path string) time.Time {
	if st, err := os.Stat(path); err == nil {
		return st.ModTime().UTC()
	}
	return time.Time{}
}
