// Package service 把 tree/load/selection/evaluate 四个领域包组装成一个
// 与传输无关的应用服务，HTTP Handler 与 CLI（stdin JSON）共用同一实例，
// 保证浏览器、自动化检查与命令行走的是同一份真实实现。
package service

import (
	"encoding/json"
	"fmt"
	"sort"

	"component-tree/internal/evaluate"
	"component-tree/internal/load"
	"component-tree/internal/selection"
	"component-tree/internal/tree"
)

// Service 是组件树应用的应用服务。
type Service struct {
	store  *tree.Store
	loader *load.Loader
	sel    *selection.Store
	eng    *evaluate.Engine
}

// New 创建空服务。
func New() *Service {
	s := &Service{
		store: tree.NewStore(),
		sel:   selection.NewStore(),
	}
	s.loader = load.New(s.store)
	s.eng = evaluate.New(s.store, s.loader, s.sel)
	return s
}

// TreeReply 是 tree 操作的回复。
type TreeReply struct {
	ParentID  string              `json:"parentId"`
	ParentVer int64               `json:"parentVer"`
	HasChild  bool                `json:"hasChild"`
	Loaded    bool                `json:"loaded"`
	Pending   int                 `json:"pending"`
	Children  []evaluate.NodeView `json:"children"`
}

// Request 是统一的操作请求。
type Request struct {
	Op        string            `json:"op"`
	ParentID  string            `json:"parentId"`
	NodeID    string            `json:"nodeId"`
	Intent    string            `json:"intent"`
	NewParent string            `json:"newParentId"`
	Name      string            `json:"name"`
	Kind      string            `json:"kind"`
	HasChild  bool              `json:"hasChild"`
	Intents   map[string]string `json:"intents"`
	Nodes     []tree.Node       `json:"nodes"`
	Demo      bool              `json:"demo"`
	Raw       json.RawMessage   `json:"-"`
}

// Handle 执行一个操作并返回可 JSON 序列化的结果。
func (s *Service) Handle(req Request) (any, error) {
	switch req.Op {
	case "seed-demo":
		s.seedDemo()
		return s.statusReply(tree.RootParentID), nil
	case "reset":
		s.store = tree.NewStore()
		s.sel = selection.NewStore()
		s.loader = load.New(s.store)
		s.eng = evaluate.New(s.store, s.loader, s.sel)
		return map[string]any{"reset": true}, nil
	case "pause":
		s.loader.Pause()
		return map[string]any{"paused": true, "pending": s.loader.PendingCount()}, nil
	case "resume":
		replies := s.loader.Resume()
		return map[string]any{"paused": false, "replies": replies}, nil
	case "load":
		if req.ParentID == "" {
			return nil, fmt.Errorf("load: parentId required")
		}
		if s.loader.IsPaused() {
			// 暂停：只登记挂起请求，不返回任何成员快照。
			ver := s.loader.Enqueue(req.ParentID)
			return map[string]any{
				"pending":   true,
				"parentId":  req.ParentID,
				"parentVer": ver,
				"tree":      s.statusReply(req.ParentID),
			}, nil
		}
		reply := s.loader.Request(req.ParentID)
		return map[string]any{"pending": false, "reply": reply, "tree": s.statusReply(req.ParentID)}, nil
	case "tree":
		return s.statusReply(req.ParentID), nil
	case "intent":
		if req.NodeID == "" {
			return nil, fmt.Errorf("intent: nodeId required")
		}
		var iv selection.Intent
		switch req.Intent {
		case "include":
			iv = selection.Include
		case "exclude":
			iv = selection.Exclude
		case "unspecified", "clear", "":
			iv = selection.Unspecified
		default:
			return nil, fmt.Errorf("intent: unknown value %q", req.Intent)
		}
		if err := s.sel.Set(req.NodeID, iv); err != nil {
			return nil, err
		}
		return s.nodeAndSiblings(req.NodeID), nil
	case "move":
		if req.NodeID == "" {
			return nil, fmt.Errorf("move: nodeId required")
		}
		if err := s.store.Move(req.NodeID, req.NewParent); err != nil {
			return nil, err
		}
		return map[string]any{
			"moved":       req.NodeID,
			"newParentId": req.NewParent,
			"oldParent":   s.nodeAndSiblings(req.NodeID),
		}, nil
	case "add-node":
		if req.NodeID == "" || req.ParentID == "" {
			return nil, fmt.Errorf("add-node: nodeId and parentId required")
		}
		kind := req.Kind
		if kind == "" {
			kind = "component"
		}
		if err := s.store.AddNode(tree.Node{
			ID:       req.NodeID,
			Name:     req.Name,
			Kind:     kind,
			ParentID: req.ParentID,
			HasChild: req.HasChild,
		}); err != nil {
			return nil, err
		}
		// 新节点进入一个尚未加载的父节点时，客户端无从感知，这正是
		// “未来子孙”语义；若父节点已加载，则返回最新视图。
		return s.statusReply(req.ParentID), nil
	case "export":
		return s.eng.Export(), nil
	case "restore-intents":
		// 重新打开工程：只恢复显式意图；节点仍按懒加载边界重新展开，
		// 展开后由同一份意图规则重新求值。
		if err := s.applyIntents(req.Intents); err != nil {
			return nil, err
		}
		return s.statusReply(tree.RootParentID), nil
	case "restore-snapshot":
		// 完整重开：后端组件数据仍完整存在，客户端只“知道”快照里的层级
		// （含移动后的父边与新增节点）。因此在当前存储之上合并快照：
		// 快照内节点以快照为准（覆盖父边/名称），快照外的未揭示节点保留，
		// 但不会被标记为已加载，继续作为未知范围存在。
		merged := s.mergeSnapshot(req.Nodes)
		if err := s.store.ReplaceAll(merged); err != nil {
			return nil, err
		}
		s.loader = load.New(s.store)
		loadedParents := map[string]bool{tree.RootParentID: true}
		for _, n := range req.Nodes {
			loadedParents[n.ParentID] = true
		}
		for pid := range loadedParents {
			s.loader.MarkLoaded(pid)
		}
		if err := s.applyIntents(req.Intents); err != nil {
			return nil, err
		}
		s.eng = evaluate.New(s.store, s.loader, s.sel)
		return s.statusReply(tree.RootParentID), nil
	case "view":
		if req.NodeID == "" {
			return nil, fmt.Errorf("view: nodeId required")
		}
		return s.eng.View(req.NodeID), nil
	default:
		return nil, fmt.Errorf("unknown op %q", req.Op)
	}
}

// mergeSnapshot 在当前存储（种子基线）之上合并客户端导出的已知节点快照。
// 快照中的节点以快照为准（保留移动后的父边与运行期新增节点）；快照之外
// 的节点保留后端数据，但在加载边界恢复后仍处于未揭示状态。
func (s *Service) mergeSnapshot(snapshot []tree.Node) []tree.Node {
	base := s.store.AllNodes()
	byID := make(map[string]tree.Node, len(base)+len(snapshot))
	order := make([]string, 0, len(base)+len(snapshot))
	for _, n := range base {
		byID[n.ID] = n
		order = append(order, n.ID)
	}
	snapIDs := map[string]bool{}
	snapChildren := map[string][]tree.Node{}
	for _, n := range snapshot {
		snapIDs[n.ID] = true
		snapChildren[n.ParentID] = append(snapChildren[n.ParentID], n)
		if _, exists := byID[n.ID]; !exists {
			order = append(order, n.ID) // 运行期新增的节点
		}
		byID[n.ID] = n
	}
	// 每个父节点下：先按快照顺序放已知子节点，再追加未揭示的后端节点。
	kidsByParent := map[string][]tree.Node{}
	placed := map[string]bool{}
	for pid, kids := range snapChildren {
		kidsByParent[pid] = append(kidsByParent[pid], kids...)
		for _, k := range kids {
			placed[k.ID] = true
		}
	}
	for _, n := range base {
		if snapIDs[n.ID] || placed[n.ID] {
			continue // 快照节点已按快照父边归位
		}
		kidsByParent[n.ParentID] = append(kidsByParent[n.ParentID], n)
		placed[n.ID] = true
	}
	merged := make([]tree.Node, 0, len(byID))
	seen := map[string]bool{}
	// 按父分组输出，顺序本身在 ReplaceAll 中按切片保留；用稳定遍历保证可重复。
	parents := make([]string, 0, len(kidsByParent))
	for pid := range kidsByParent {
		parents = append(parents, pid)
	}
	sort.Strings(parents)
	for _, pid := range parents {
		for _, n := range kidsByParent[pid] {
			if seen[n.ID] {
				continue
			}
			seen[n.ID] = true
			merged = append(merged, byID[n.ID])
		}
	}
	// 兜底：任何未挂出的节点（理论上不该出现）按原顺序补上。
	for _, id := range order {
		if !seen[id] {
			merged = append(merged, byID[id])
		}
	}
	return merged
}

// applyIntents 把线缆格式的意图映射写入意图存储。
func (s *Service) applyIntents(raw map[string]string) error {
	restored := make(map[string]selection.Intent, len(raw))
	for id, v := range raw {
		var iv selection.Intent
		switch v {
		case "include", "1":
			iv = selection.Include
		case "exclude", "-1":
			iv = selection.Exclude
		default:
			return fmt.Errorf("restore: unknown intent %q for %q", v, id)
		}
		restored[id] = iv
	}
	s.sel.Restore(restored)
	return nil
}

func (s *Service) statusReply(parentID string) TreeReply {
	_, ver, _ := s.store.Children(parentID)
	n, known := s.store.Node(parentID)
	hasChild := false
	if parentID == tree.RootParentID {
		hasChild = true
	} else if known {
		hasChild = n.HasChild
	}
	return TreeReply{
		ParentID:  parentID,
		ParentVer: ver,
		HasChild:  hasChild,
		Loaded:    s.loader.IsLoaded(parentID),
		Pending:   s.loader.PendingFor(parentID),
		Children:  s.eng.Views(parentID),
	}
}

func (s *Service) nodeAndSiblings(nodeID string) map[string]any {
	n, ok := s.store.Node(nodeID)
	if !ok {
		return map[string]any{"view": nil}
	}
	return map[string]any{
		"view":   s.eng.View(nodeID),
		"parent": s.statusReply(n.ParentID),
	}
}

// seedDemo 装入一个组件层级（应用开发工具里的组件，不是文件）。
// 深层节点在存储中已存在，但默认未加载，用于演示懒加载与未知范围。
func (s *Service) seedDemo() {
	add := func(id, name, kind, parent string, hasChild bool) {
		_ = s.store.AddNode(tree.Node{ID: id, Name: name, Kind: kind, ParentID: parent, HasChild: hasChild})
	}
	// 第一层：直接可见的根级组件。
	add("app", "应用根组件 App", "component", tree.RootParentID, true)
	add("home", "首页 HomePage", "page", "app", true)
	add("settings", "设置页 SettingsPage", "page", "app", true)
	add("shared", "共享组件库 SharedKit", "library", "app", true)
	// home 的子节点：未加载。
	add("nav", "导航栏 NavBar", "component", "home", false)
	add("menu", "菜单列表 MenuList", "component", "home", false)
	add("search", "搜索框 SearchBox", "component", "home", false)
	// settings 的子节点。
	add("profile", "资料表单 ProfileForm", "form", "settings", true)
	add("toggle", "深色模式开关 DarkToggle", "component", "settings", false)
	// profile 的孙节点（更深一层未加载）。
	add("input-name", "姓名输入框 NameInput", "input", "profile", false)
	add("input-email", "邮箱输入框 EmailInput", "input", "profile", false)
	// shared 的子节点。
	add("button", "主按钮 PrimaryButton", "component", "shared", false)
	add("modal", "弹窗 ModalDialog", "component", "shared", false)
	// 根层级在服务启动即视为已加载。
	s.loader.MarkLoaded(tree.RootParentID)
	s.loader.MarkLoaded("app")
}
