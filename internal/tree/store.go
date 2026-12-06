// Package tree 维护组件导航树的领域模型。
//
// 节点 ID 在节点整个生命周期内稳定，节点移动后 ID 不变，因此选择意图
// （以节点 ID 为键）可以跨移动保留。每个父节点维护一个单调递增的
// “父子关系版本”，只要其子节点集合发生变化（增、删、移动出入）版本号
// 就会递增；懒加载回复必须携带回复发起时的版本，供调用方识别过期回复。
package tree

import (
	"errors"
	"fmt"
	"sync"
)

// Node 是组件节点的快照。JSON 标签即前后端约定的线缆格式。
type Node struct {
	ID       string `json:"id"`
	Name     string `json:"name"`
	Kind     string `json:"kind"`
	ParentID string `json:"parentId"`
	HasChild bool   `json:"hasChild"`
}

// RootParentID 是虚拟根（森林）的父 ID。
const RootParentID = ""

// Store 是线程安全的组件层级存储。
type Store struct {
	mu sync.RWMutex
	// nodes 按稳定 ID 索引节点。
	nodes map[string]*Node
	// children 保存每个父节点下有序的子节点 ID；"" 表示虚拟根。
	children map[string][]string
	// parentVer 是每个父节点的父子关系版本。
	parentVer map[string]int64
}

// NewStore 创建空存储。
func NewStore() *Store {
	return &Store{
		nodes:     map[string]*Node{},
		children:  map[string][]string{},
		parentVer: map[string]int64{},
	}
}

// AddNode 把节点放入存储并登记到父节点的子列表末尾。
// 父节点关系版本随之递增。
func (s *Store) AddNode(n Node) error {
	if n.ID == "" {
		return errors.New("node id must not be empty")
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if _, exists := s.nodes[n.ID]; exists {
		return fmt.Errorf("duplicate node id %q", n.ID)
	}
	cp := n
	s.nodes[n.ID] = &cp
	s.children[n.ParentID] = append(s.children[n.ParentID], n.ID)
	if n.HasChild {
		// 预留子表，保证 HasChild 与加载状态分离。
		if _, ok := s.children[n.ID]; !ok {
			s.children[n.ID] = nil
		}
	}
	s.parentVer[n.ParentID]++
	return nil
}

// Node 返回节点快照；不存在时 ok 为 false。
func (s *Store) Node(id string) (Node, bool) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	n, ok := s.nodes[id]
	if !ok {
		return Node{}, false
	}
	return *n, true
}

// ParentVersion 返回某父节点当前的父子关系版本（虚拟根传 ""）。
func (s *Store) ParentVersion(parentID string) int64 {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.parentVer[parentID]
}

// Children 返回某父节点当前的子节点快照与关系版本。
// 布尔返回值表示该父节点是否已知（未知父节点返回 false）。
func (s *Store) Children(parentID string) ([]Node, int64, bool) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	if parentID != RootParentID {
		if _, ok := s.nodes[parentID]; !ok {
			return nil, 0, false
		}
	}
	ids := s.children[parentID]
	out := make([]Node, 0, len(ids))
	for _, id := range ids {
		out = append(out, *s.nodes[id])
	}
	return out, s.parentVer[parentID], true
}

// Move 把 nodeID 移动到 newParentID 之下。
//
// 移动后节点 ID 与节点自身的显式选择意图都不变，只是父边改变；
// 新旧两个父节点的关系版本都会递增，从而让挂起的旧回复失效。
// 禁止把节点移动到自己的子孙下（防止环）。
func (s *Store) Move(nodeID, newParentID string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	n, ok := s.nodes[nodeID]
	if !ok {
		return fmt.Errorf("move: unknown node %q", nodeID)
	}
	if newParentID != RootParentID {
		if _, ok := s.nodes[newParentID]; !ok {
			return fmt.Errorf("move: unknown new parent %q", newParentID)
		}
		if newParentID == nodeID {
			return errors.New("move: cannot move node onto itself")
		}
		// 沿新父链向上走，若遇到 nodeID 说明会形成环。
		cur := newParentID
		for cur != RootParentID {
			if cur == nodeID {
				return fmt.Errorf("move: moving %q under %q would create a cycle", nodeID, newParentID)
			}
			cur = s.nodes[cur].ParentID
		}
	}
	oldParent := n.ParentID
	if oldParent == newParentID {
		return nil
	}
	s.children[oldParent] = removeID(s.children[oldParent], nodeID)
	n.ParentID = newParentID
	s.children[newParentID] = append(s.children[newParentID], nodeID)
	// 新父节点现在确定有子节点。
	if newParentID != RootParentID {
		s.nodes[newParentID].HasChild = true
	}
	// 两个父节点的关系都发生了变化，各自递增版本。
	s.parentVer[oldParent]++
	s.parentVer[newParentID]++
	return nil
}

func removeID(ids []string, target string) []string {
	out := ids[:0]
	for _, id := range ids {
		if id != target {
			out = append(out, id)
		}
	}
	return out
}

// AllNodes 返回存储中全部节点的快照（顺序不保证，调用方自行排序）。
func (s *Store) AllNodes() []Node {
	s.mu.RLock()
	defer s.mu.RUnlock()
	out := make([]Node, 0, len(s.nodes))
	for _, n := range s.nodes {
		out = append(out, *n)
	}
	return out
}

// ReplaceAll 用给定节点集合重建整棵树（重新打开工程时使用）。
//
// 节点顺序按输入切片保留为同级顺序；关系版本全部归零——持久化文档
// 描述的是一个一致的新基线，历史挂起回复在新进程里本就不存在。
func (s *Store) ReplaceAll(nodes []Node) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	newNodes := make(map[string]*Node, len(nodes))
	newChildren := map[string][]string{}
	for i := range nodes {
		n := nodes[i]
		if n.ID == "" {
			return errors.New("replace: node with empty id")
		}
		if _, dup := newNodes[n.ID]; dup {
			return fmt.Errorf("replace: duplicate node id %q", n.ID)
		}
		cp := n
		newNodes[n.ID] = &cp
		newChildren[n.ParentID] = append(newChildren[n.ParentID], n.ID)
	}
	// 校验所有父边都指向存在的节点（虚拟根除外），且不存在祖先环。
	for id, n := range newNodes {
		seen := map[string]bool{}
		cur := n.ParentID
		for cur != RootParentID {
			if seen[cur] {
				return fmt.Errorf("replace: ancestor cycle at %q via %q", id, cur)
			}
			seen[cur] = true
			p, ok := newNodes[cur]
			if !ok {
				return fmt.Errorf("replace: node %q references missing parent %q", id, cur)
			}
			cur = p.ParentID
		}
	}
	s.nodes = newNodes
	s.children = newChildren
	s.parentVer = map[string]int64{}
	return nil
}
