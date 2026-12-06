// Package evaluate 把组件层级、加载状态与选择意图组合成界面可直接使用的
// 四态选择结果，并负责“只陈述已知范围”的导出。
//
// 四种状态：
//   - checked   ：本节点及所有已知子孙均被选中，且不存在未加载范围；
//   - unchecked ：本节点及所有已知子孙均未选中；
//   - partial   ：已知子孙中同时存在选中与未选中（确定性的混合）；
//   - unknown   ：本节点处于选中意图下，但仍有未加载子孙，无法声称全选。
//
// unknown 永远不会被折算成 checked：只要某个被包含的节点还挂着未加载
// 子树，它就保持 unknown，直到加载回复（且版本匹配）到达。
package evaluate

import (
	"sort"

	"component-tree/internal/load"
	"component-tree/internal/selection"
	"component-tree/internal/tree"
)

// State 是复选框四态。
type State string

const (
	Checked   State = "checked"
	Unchecked State = "unchecked"
	Partial   State = "partial"
	Unknown   State = "unknown"
)

// NodeView 是单个节点的界面视图。
type NodeView struct {
	Node       tree.Node `json:"node"`
	Depth      int       `json:"depth"`
	Effective  string    `json:"effective"` // include / exclude / unspecified
	State      State     `json:"state"`
	Loaded     bool      `json:"loaded"`
	HasPending bool      `json:"hasPending"` // 该节点存在被暂停的加载回复
}

// Engine 组合三个存储做只读求值。
type Engine struct {
	tree *tree.Store
	load *load.Loader
	sel  *selection.Store
}

// New 创建求值引擎。
func New(t *tree.Store, l *load.Loader, s *selection.Store) *Engine {
	return &Engine{tree: t, load: l, sel: s}
}

// ancestorChain 返回根在前、节点自身在末的祖先 ID 链。
func (e *Engine) ancestorChain(id string) []string {
	var chain []string
	for cur := id; cur != tree.RootParentID; {
		chain = append(chain, cur)
		n, ok := e.tree.Node(cur)
		if !ok {
			break
		}
		cur = n.ParentID
	}
	// 反转
	for i, j := 0, len(chain)-1; i < j; i, j = i+1, j-1 {
		chain[i], chain[j] = chain[j], chain[i]
	}
	return chain
}

// flags 汇总某节点已知子树内的选择证据。
type flags struct {
	anyChecked   bool // 已知节点中存在有效选中
	anyUnchecked bool // 已知节点中存在有效未选
	anyUnknown   bool // 子孙中存在“选中但未加载完”的未知范围
}

// stateOf 递归计算节点状态。
func (e *Engine) stateOf(id string, intents map[string]selection.Intent, depth int) (State, flags) {
	n, ok := e.tree.Node(id)
	if !ok {
		return Unchecked, flags{}
	}
	eff := selection.Effective(e.ancestorChain(id), intents)
	_, _, known := e.tree.Children(id)
	loaded := e.load.IsLoaded(id)
	unloadedScope := known && n.HasChild && !loaded

	var f flags
	// 只有已加载的父节点才把已知子孙纳入证据；未加载的子树保持未知，
	// 不向客户端揭示其成员，也不参与全选/未选判定。
	if loaded {
		children, _, _ := e.tree.Children(id)
		for _, ch := range children {
			cs, cf := e.stateOf(ch.ID, intents, depth+1)
			_ = cs
			f.anyChecked = f.anyChecked || cf.anyChecked
			f.anyUnchecked = f.anyUnchecked || cf.anyUnchecked
			f.anyUnknown = f.anyUnknown || cf.anyUnknown
		}
	}

	// 节点自身的有效意图也是证据的一部分。
	selfSelected := eff == selection.Include
	if selfSelected {
		f.anyChecked = true
	} else {
		f.anyUnchecked = true
	}
	if unloadedScope && selfSelected {
		f.anyUnknown = true
	}

	// 已知证据自相矛盾 => 确定性部分选。
	partial := f.anyChecked && f.anyUnchecked
	// 仍有未知范围，且目前没有证据证明它其实是混合态 => 未知，不能算全选。
	unknown := !partial && f.anyUnknown

	switch {
	case partial:
		return Partial, f
	case unknown:
		return Unknown, f
	case f.anyChecked && !f.anyUnchecked:
		return Checked, f
	default:
		return Unchecked, f
	}
}

// View 计算单节点视图。
func (e *Engine) View(id string) NodeView {
	intents := e.sel.Snapshot()
	n, _ := e.tree.Node(id)
	state, _ := e.stateOf(id, intents, 0)
	eff := selection.Effective(e.ancestorChain(id), intents)
	return NodeView{
		Node:       n,
		Effective:  eff.String(),
		State:      state,
		Loaded:     e.load.IsLoaded(id),
		HasPending: e.load.PendingFor(id) > 0,
	}
}

// Views 返回某父节点下全部直接子节点的视图。
// 未加载的父节点返回空列表——其成员尚未向客户端揭示。
func (e *Engine) Views(parentID string) []NodeView {
	if parentID != tree.RootParentID && !e.load.IsLoaded(parentID) {
		return []NodeView{}
	}
	intents := e.sel.Snapshot()
	children, _, ok := e.tree.Children(parentID)
	if !ok {
		return nil
	}
	out := make([]NodeView, 0, len(children))
	depth := 0
	if parentID != tree.RootParentID {
		depth = len(e.ancestorChain(parentID))
	}
	for _, ch := range children {
		state, _ := e.stateOf(ch.ID, intents, depth+1)
		eff := selection.Effective(e.ancestorChain(ch.ID), intents)
		out = append(out, NodeView{
			Node:       ch,
			Depth:      depth + 1,
			Effective:  eff.String(),
			State:      state,
			Loaded:     e.load.IsLoaded(ch.ID),
			HasPending: e.load.PendingFor(ch.ID) > 0,
		})
	}
	return out
}

// ExportDocument 是导出格式：显式意图 + 已知成员 + 未加载范围声明。
type ExportDocument struct {
	Schema  int               `json:"schema"`
	Intents map[string]string `json:"intents"`
	// KnownNodes 仅包含已向客户端揭示过的节点（其父节点已加载），
	// 用于重新打开时重建已知层级；未加载子孙不在其中。
	KnownNodes     []tree.Node `json:"knownNodes"`
	KnownIncluded  []string    `json:"knownIncluded"`
	KnownExcluded  []string    `json:"knownExcluded"`
	UnloadedScopes []string    `json:"unloadedScopes"`
	// EnumeratedUnknown 恒为 false：文档不声称枚举了任何未加载子孙。
	EnumeratedUnknown bool `json:"enumeratedUnknown"`
}

// revealed 报告节点是否已向客户端揭示（其父节点已加载；虚拟根视为已加载）。
func (e *Engine) revealed(n tree.Node) bool {
	return n.ParentID == tree.RootParentID || e.load.IsLoaded(n.ParentID)
}

// Export 依据当前已知信息导出选择。
func (e *Engine) Export() ExportDocument {
	intents := e.sel.Snapshot()
	doc := ExportDocument{
		Schema:            1,
		Intents:           map[string]string{},
		KnownNodes:        []tree.Node{},
		KnownIncluded:     []string{},
		KnownExcluded:     []string{},
		UnloadedScopes:    []string{},
		EnumeratedUnknown: false,
	}
	for id, v := range intents {
		doc.Intents[id] = v.String()
	}

	// 已知成员只覆盖当前存储中实际存在且已揭示的节点；未加载子孙不在任何列表里。
	reachable := map[string]bool{}
	var walk func(parentID string)
	walk = func(parentID string) {
		// 未加载的子树不枚举成员，只登记未知范围；根与已加载父节点才下钻。
		if parentID != tree.RootParentID && !e.load.IsLoaded(parentID) {
			return
		}
		children, _, ok := e.tree.Children(parentID)
		if !ok {
			return
		}
		for _, ch := range children {
			// 能遍历到即说明父节点已加载、该节点已向客户端揭示。
			reachable[ch.ID] = true
			doc.KnownNodes = append(doc.KnownNodes, ch)
			eff := selection.Effective(e.ancestorChain(ch.ID), intents)
			if eff == selection.Include {
				doc.KnownIncluded = append(doc.KnownIncluded, ch.ID)
			} else if eff == selection.Exclude {
				doc.KnownExcluded = append(doc.KnownExcluded, ch.ID)
			}
			if ch.HasChild && !e.load.IsLoaded(ch.ID) && eff == selection.Include {
				doc.UnloadedScopes = append(doc.UnloadedScopes, ch.ID)
			}
			walk(ch.ID)
		}
	}
	walk(tree.RootParentID)

	// 兜底：节点若带显式意图，即使当前因父节点未加载而不可达（例如刚被
	// 移动到未展开的父组件），它仍是用户已知并表态过的成员，必须随导出保留。
	for _, n := range e.tree.AllNodes() {
		if reachable[n.ID] {
			continue
		}
		if _, explicit := intents[n.ID]; !explicit {
			continue
		}
		doc.KnownNodes = append(doc.KnownNodes, n)
		eff := selection.Effective(e.ancestorChain(n.ID), intents)
		if eff == selection.Include {
			doc.KnownIncluded = append(doc.KnownIncluded, n.ID)
		} else if eff == selection.Exclude {
			doc.KnownExcluded = append(doc.KnownExcluded, n.ID)
		}
	}

	sort.Slice(doc.KnownNodes, func(i, j int) bool { return doc.KnownNodes[i].ID < doc.KnownNodes[j].ID })
	sort.Strings(doc.KnownIncluded)
	sort.Strings(doc.KnownExcluded)
	sort.Strings(doc.UnloadedScopes)
	return doc
}
