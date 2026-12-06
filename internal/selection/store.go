// Package selection 实现组件树的选择意图模型。
//
// 意图只保存“显式”记录，键为稳定节点 ID，因此节点移动后记录天然保留：
//   - Include：该节点及其当前与未来的全部子孙都属于选择范围；
//   - Exclude：明确排除该节点（用于在被包含的祖先下挖洞）。
//
// 没有显式记录的节点通过祖先链继承最近的显式意图；整条链都没有记录
// 时视为未指定（界面上等同未选）。节点移动到新父组件后，下一次求值
// 沿新祖先链计算继承，而节点自身的显式记录不变。
package selection

import (
	"encoding/json"
	"errors"
	"fmt"
	"sync"
)

// Intent 是单个节点的显式选择意图。
type Intent int8

const (
	Unspecified Intent = 0
	Include     Intent = 1
	Exclude     Intent = -1
)

// String 返回调试/日志用名称。
func (i Intent) String() string {
	switch i {
	case Include:
		return "include"
	case Exclude:
		return "exclude"
	default:
		return "unspecified"
	}
}

// MarshalText 让线缆格式使用稳定的字符串而不是魔法数字。
func (i Intent) MarshalText() ([]byte, error) {
	return []byte(i.String()), nil
}

// UnmarshalText 兼容字符串与历史数字两种写法。
func (i *Intent) UnmarshalText(data []byte) error {
	switch string(data) {
	case "include", "1":
		*i = Include
	case "exclude", "-1":
		*i = Exclude
	case "unspecified", "0", "":
		*i = Unspecified
	default:
		return fmt.Errorf("unknown intent %q", string(data))
	}
	return nil
}

// Store 是线程安全的显式意图存储。
type Store struct {
	mu      sync.Mutex
	intents map[string]Intent
}

// NewStore 创建空存储。
func NewStore() *Store {
	return &Store{intents: map[string]Intent{}}
}

// Set 写入（或覆盖）节点的显式意图。
func (s *Store) Set(nodeID string, intent Intent) error {
	if nodeID == "" {
		return errors.New("selection: empty node id")
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if intent == Unspecified {
		delete(s.intents, nodeID)
		return nil
	}
	s.intents[nodeID] = intent
	return nil
}

// Clear 删除节点的显式记录，使其恢复为纯继承状态。
func (s *Store) Clear(nodeID string) {
	s.mu.Lock()
	defer s.mu.Unlock()
	delete(s.intents, nodeID)
}

// Explicit 返回节点的显式意图（可能为 Unspecified）。
func (s *Store) Explicit(nodeID string) Intent {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.intents[nodeID]
}

// Snapshot 返回显式意图的深拷贝，用于导出与持久化。
func (s *Store) Snapshot() map[string]Intent {
	s.mu.Lock()
	defer s.mu.Unlock()
	out := make(map[string]Intent, len(s.intents))
	for k, v := range s.intents {
		out[k] = v
	}
	return out
}

// Restore 用快照替换全部显式意图（重新打开工程时使用）。
func (s *Store) Restore(intents map[string]Intent) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.intents = make(map[string]Intent, len(intents))
	for k, v := range intents {
		if v != Unspecified {
			s.intents[k] = v
		}
	}
}

// Effective 沿祖先链（根在前、节点自身在末）求有效意图。
// 链上每个显式记录都会覆盖继承值，最后的胜出者即节点当前的有效意图。
// 纯函数，便于在服务端、测试与导出场景复用同一套规则。
func Effective(chain []string, intents map[string]Intent) Intent {
	effective := Unspecified
	for _, id := range chain {
		if v, ok := intents[id]; ok {
			effective = v
		}
	}
	return effective
}

// persistedDocument 是导出/重新打开时的 JSON 文档格式。
type persistedDocument struct {
	Schema  int            `json:"schema"`
	Intents map[string]int `json:"intents"` // 节点 ID -> 1/-1
}

// MarshalJSON 让 Store 直接以文档格式序列化。
func (s *Store) MarshalJSON() ([]byte, error) {
	snap := s.Snapshot()
	doc := persistedDocument{Schema: 1, Intents: make(map[string]int, len(snap))}
	for k, v := range snap {
		doc.Intents[k] = int(v)
	}
	return json.Marshal(doc)
}

// UnmarshalJSON 从文档恢复显式意图。
func (s *Store) UnmarshalJSON(data []byte) error {
	var doc persistedDocument
	if err := json.Unmarshal(data, &doc); err != nil {
		return err
	}
	if doc.Schema != 1 {
		return fmt.Errorf("selection: unsupported schema %d", doc.Schema)
	}
	restored := make(map[string]Intent, len(doc.Intents))
	for k, v := range doc.Intents {
		switch Intent(v) {
		case Include, Exclude:
			restored[k] = Intent(v)
		default:
			return fmt.Errorf("selection: invalid intent %d for %q", v, k)
		}
	}
	s.Restore(restored)
	return nil
}
