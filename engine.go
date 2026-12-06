package main

import (
	"encoding/json"
	"fmt"
	"sort"
	"strings"
)

// PinDesc 是一个已解析引脚的角色与归属信息。
type PinDesc struct {
	Ref      PinRef
	Role     string // PinSrc / PinSink
	NodeKind string // "port" / "gate" / "instance"
	Label    string
	Port     *Port    // 端口节点或实例所引用模块的端口
	BoundVer *Version // 实例绑定的具体版本
	BoundMod *Module  // 实例引用的模块
	Gate     *Gate
}

// resolvePin 在版本 v 的上下文中解析引脚引用。任何无法解析/角色不明的情况都返回 Issue。
func resolvePin(p *Project, v *Version, ref PinRef) (*PinDesc, *Issue) {
	// 1) 模块自身端口节点
	for i := range v.Ports {
		pt := &v.Ports[i]
		if pt.ID != ref.Node {
			continue
		}
		if pt.Dir == DirIn {
			if ref.Pin != "out" {
				return nil, ptrIssue(issuef("bad_pin",
					fmt.Sprintf("输入端口 %s 的驱动引脚必须是 out，收到 %q", pt.ID, ref.Pin)),
					ref.Node, ref.Pin)
			}
			return &PinDesc{Ref: ref, Role: PinSrc, NodeKind: "port", Label: portLabel(pt), Port: pt}, nil
		}
		if ref.Pin != "in" {
			return nil, ptrIssue(issuef("bad_pin",
				fmt.Sprintf("输出端口 %s 的消费引脚必须是 in，收到 %q", pt.ID, ref.Pin)),
				ref.Node, ref.Pin)
		}
		return &PinDesc{Ref: ref, Role: PinSink, NodeKind: "port", Label: portLabel(pt), Port: pt}, nil
	}

	// 2) 基本门
	for i := range v.Gates {
		g := &v.Gates[i]
		if g.ID != ref.Node {
			continue
		}
		if !validGateKind(g.Kind) {
			return nil, ptrIssue(issuef("bad_gate_kind",
				fmt.Sprintf("门 %s 的类型 %q 不合法（仅允许 AND/OR/NOT/XOR）", g.ID, g.Kind)),
				g.ID, "")
		}
		if ref.Pin == "out" {
			return &PinDesc{Ref: ref, Role: PinSrc, NodeKind: "gate", Label: g.Kind+" "+g.ID, Gate: g}, nil
		}
		for _, ip := range gateInputPins(g.Kind) {
			if ref.Pin == ip {
				return &PinDesc{Ref: ref, Role: PinSink, NodeKind: "gate", Label: g.Kind+" "+g.ID, Gate: g}, nil
			}
		}
		return nil, ptrIssue(issuef("bad_pin",
			fmt.Sprintf("门 %s(%s) 没有引脚 %q", g.ID, g.Kind, ref.Pin)), g.ID, ref.Pin)
	}

	// 3) 实例引脚 = 被绑定版本的端口
	for i := range v.Instances {
		inst := &v.Instances[i]
		if inst.ID != ref.Node {
			continue
		}
		mod := p.Modules[inst.ModuleID]
		if mod == nil {
			return nil, ptrIssue(issuef("missing_module",
				fmt.Sprintf("实例 %s 引用的模块 %q 不存在", inst.ID, inst.ModuleID)),
				inst.ID, ref.Pin)
		}
		if inst.VersionID == DraftID || inst.VersionID == "" {
			return nil, ptrIssue(issuef("missing_binding",
				fmt.Sprintf("实例 %s 没有绑定具体的已提交版本（不能绑定草稿）", inst.ID)),
				inst.ID, ref.Pin)
		}
		bv := mod.FindVersion(inst.VersionID)
		if bv == nil {
			return nil, ptrIssue(issuef("missing_binding",
				fmt.Sprintf("实例 %s 绑定的 %s@%s 不存在", inst.ID, inst.ModuleID, inst.VersionID)),
				inst.ID, ref.Pin)
		}
		for j := range bv.Ports {
			pt := &bv.Ports[j]
			if pt.ID != ref.Pin {
				continue
			}
			role := PinSink
			if pt.Dir == DirOut {
				role = PinSrc
			}
			return &PinDesc{
				Ref: ref, Role: role, NodeKind: "instance",
				Label:      fmt.Sprintf("%s.%s", instLabel(inst), portLabel(pt)),
				Port:       pt, BoundVer: bv, BoundMod: mod,
			}, nil
		}
		return nil, ptrIssue(issuef("port_deleted",
			fmt.Sprintf("实例 %s 绑定 %s@%s，但该版本已没有端口 %q（端口被删除）",
				inst.ID, inst.ModuleID, inst.VersionID, ref.Pin)),
			inst.ID, ref.Pin)
	}

	return nil, ptrIssue(issuef("unknown_node",
		fmt.Sprintf("连线引用了版本中不存在的节点 %q", ref.Node)), ref.Node, ref.Pin)
}

func ptrIssue(is Issue, node, pin string) *Issue {
	is.Node = node
	if pin != "" {
		is.Pin = pin
	}
	return &is
}

func portLabel(pt *Port) string {
	if pt.Name != "" {
		return pt.Name + "(" + pt.ID + ")"
	}
	return pt.ID
}

func instLabel(inst *Instance) string {
	if inst.Label != "" {
		return inst.Label
	}
	return inst.ID
}

// sortedInputIDs / sortedOutputIDs 按端口 ID 字典序返回端口 ID（位序的唯一规范来源）。
func sortedPortIDs(ports []Port, dir string) []string {
	ids := make([]string, 0, len(ports))
	for _, pt := range ports {
		if pt.Dir == dir {
			ids = append(ids, pt.ID)
		}
	}
	sort.Strings(ids)
	return ids
}

func portNameMap(ports []Port) map[string]string {
	m := map[string]string{}
	for _, pt := range ports {
		m[pt.ID] = pt.Name
	}
	return m
}

// ValidateVersion 校验单个版本内部的连线与结构（不递归展开实例；依赖环由 CheckVersionDAG 负责）。
func ValidateVersion(p *Project, v *Version) []Issue {
	var issues []Issue

	// ID 唯一性（端口/门/实例各自命名空间内唯一；连线 ID 全局于版本内唯一）。
	portIDs := map[string]int{}
	for _, pt := range v.Ports {
		if pt.ID == "" {
			issues = append(issues, issuef("empty_id", "存在没有稳定 ID 的端口"))
			continue
		}
		portIDs[pt.ID]++
	}
	for id, n := range portIDs {
		if n > 1 {
			issues = append(issues, issuef("duplicate_id", fmt.Sprintf("端口 ID %q 重复 %d 次", id, n)))
		}
	}
	gateIDs := map[string]int{}
	for _, g := range v.Gates {
		gateIDs[g.ID]++
		if !validGateKind(g.Kind) {
			issues = append(issues, issuef("bad_gate_kind", fmt.Sprintf("门 %s 的类型 %q 非法", g.ID, g.Kind)))
		}
	}
	for id, n := range gateIDs {
		if n > 1 {
			issues = append(issues, issuef("duplicate_id", fmt.Sprintf("门 ID %q 重复 %d 次", id, n)))
		}
	}
	instIDs := map[string]int{}
	for _, inst := range v.Instances {
		instIDs[inst.ID]++
	}
	for id, n := range instIDs {
		if n > 1 {
			issues = append(issues, issuef("duplicate_id", fmt.Sprintf("实例 ID %q 重复 %d 次", id, n)))
		}
	}
	wireIDs := map[string]int{}
	for _, w := range v.Wires {
		wireIDs[w.ID]++
	}
	for id, n := range wireIDs {
		if n > 1 && id != "" {
			issues = append(issues, issuef("duplicate_id", fmt.Sprintf("连线 ID %q 重复 %d 次", id, n)))
		}
	}

	// 根输入位数限制（只约束根模块）。
	if p.RootModuleID != "" {
		if mod := p.Modules[p.RootModuleID]; mod != nil {
			if v.ID == DraftID || versionInModule(mod, v) {
				if n := len(sortedPortIDs(v.Ports, DirIn)); n > RootInputLimit {
					issues = append(issues, issuef("root_input_limit",
						fmt.Sprintf("根模块输入最多 %d 位，当前有 %d 个输入端口", RootInputLimit, n)))
				}
			}
		}
	}

	// 解析所有连线端点，建立 sink -> driver 映射。
	driver := map[string]PinRef{}
	for _, w := range v.Wires {
		if w.ID == "" {
			// 允许无 ID 连线（CLI 手工文档），不报错。
		}
		from, ie1 := resolvePin(p, v, w.From)
		to, ie2 := resolvePin(p, v, w.To)
		if ie1 != nil {
			is := *ie1
			is.WireID = w.ID
			issues = append(issues, is)
		}
		if ie2 != nil {
			is := *ie2
			is.WireID = w.ID
			issues = append(issues, is)
		}
		if ie1 != nil || ie2 != nil {
			continue
		}
		if from.Role != PinSrc {
			issues = append(issues, Issue{
				Code: "direction_mismatch", Severity: "error", WireID: w.ID,
				Node: w.From.Node, Pin: w.From.Pin,
				Message: fmt.Sprintf("连线 %s 的起点 %s 是消费端(sink)，不能作为驱动；方向不符", w.ID, pinKey(w.From)),
			})
		}
		if to.Role != PinSink {
			issues = append(issues, Issue{
				Code: "direction_mismatch", Severity: "error", WireID: w.ID,
				Node: w.To.Node, Pin: w.To.Pin,
				Message: fmt.Sprintf("连线 %s 的终点 %s 是驱动端(src)，不能作为输入；方向不符", w.ID, pinKey(w.To)),
			})
		}
		key := sinkKey(w.To)
		if prev, ok := driver[key]; ok {
			issues = append(issues, Issue{
				Code: "multiple_drivers", Severity: "error", WireID: w.ID,
				Node: w.To.Node, Pin: w.To.Pin,
				Message: fmt.Sprintf("输入引脚 %s 有多条驱动线：%s 与 %s（每个输入必须恰接一条线）",
					key, pinKey(prev), pinKey(w.From)),
			})
		} else {
			driver[key] = w.From
		}
	}

	// 枚举全部消费引脚，检查“恰接一条线”（悬空输入/未驱动输出）。
	checkSink := func(ref PinRef, where string) {
		if _, ok := driver[sinkKey(ref)]; !ok {
			issues = append(issues, Issue{
				Code: "dangling_input", Severity: "error",
				Node: ref.Node, Pin: ref.Pin,
				Message: fmt.Sprintf("%s 引脚 %s 没有接线（所有输入必须恰接一条线，不允许隐式常量）",
					where, pinKey(ref)),
			})
		}
	}
	for _, pt := range v.Ports {
		if pt.Dir == DirOut {
			checkSink(PinRef{Node: pt.ID, Pin: "in"}, "输出端口 "+portLabel(&pt))
		}
	}
	for _, g := range v.Gates {
		for _, pin := range gateInputPins(g.Kind) {
			checkSink(PinRef{Node: g.ID, Pin: pin}, "门 "+g.Kind+" "+g.ID)
		}
	}
	for _, inst := range v.Instances {
		mod := p.Modules[inst.ModuleID]
		bv := (*Version)(nil)
		if mod != nil {
			bv = mod.FindVersion(inst.VersionID)
		}
		if bv == nil {
			continue // 绑定问题已在连线解析或 DAG 检查中报告
		}
		for _, pt := range bv.Ports {
			if pt.Dir == DirIn {
				checkSink(PinRef{Node: inst.ID, Pin: pt.ID}, "实例 "+instLabel(&inst)+" 的输入端口 "+pt.ID)
			}
		}
	}

	// 版本内部组合环：节点依赖图（驱动节点 -> 消费节点）拓扑排序。
	issues = append(issues, detectInternalCycle(v)...)

	return issues
}

func versionInModule(mod *Module, v *Version) bool {
	for i := range mod.Versions {
		if &mod.Versions[i] == v || mod.Versions[i].ID == v.ID {
			return true
		}
	}
	return false
}

// detectInternalCycle 在单个版本的节点级依赖图上找环。坐标/排列不参与。
func detectInternalCycle(v *Version) []Issue {
	nodeSet := map[string]bool{}
	for _, pt := range v.Ports {
		nodeSet[pt.ID] = true
	}
	for _, g := range v.Gates {
		nodeSet[g.ID] = true
	}
	for _, inst := range v.Instances {
		nodeSet[inst.ID] = true
	}
	adj := map[string]map[string]bool{}
	addEdge := func(a, b string) {
		if !nodeSet[a] || !nodeSet[b] {
			return
		}
		if adj[a] == nil {
			adj[a] = map[string]bool{}
		}
		adj[a][b] = true
	}
	for _, w := range v.Wires {
		addEdge(w.From.Node, w.To.Node)
	}

	indeg := map[string]int{}
	for n := range nodeSet {
		indeg[n] = 0
	}
	for a, bs := range adj {
		for b := range bs {
			indeg[b]++
		}
		_ = a
	}
	// 确定性 Kahn：按 ID 排序入队。
	queue := []string{}
	for n := range nodeSet {
		if indeg[n] == 0 {
			queue = append(queue, n)
		}
	}
	sort.Strings(queue)
	processed := 0
	for len(queue) > 0 {
		n := queue[0]
		queue = queue[1:]
		processed++
		next := make([]string, 0, len(adj[n]))
		for b := range adj[n] {
			next = append(next, b)
		}
		sort.Strings(next)
		for _, b := range next {
			indeg[b]--
			if indeg[b] == 0 {
				queue = append(queue, b)
				sort.Strings(queue)
			}
		}
	}
	if processed == len(nodeSet) {
		return nil
	}
	// 有环：在剩余节点中 DFS 提取一条环路径。
	remaining := map[string]bool{}
	for n := range nodeSet {
		if indeg[n] > 0 {
			remaining[n] = true
		}
	}
	cycle := findCyclePath(adj, remaining)
	msg := "检测到组合环（无环组合电路要求被破坏）"
	if len(cycle) > 0 {
		msg = "检测到组合环: " + strings.Join(cycle, " -> ")
	}
	return []Issue{issuef("cycle", msg)}
}

func findCyclePath(adj map[string]map[string]bool, remaining map[string]bool) []string {
	const (
		white = 0
		gray  = 1
		black = 2
	)
	color := map[string]int{}
	var stack []string
	var cycle []string
	var dfs func(n string) bool
	dfs = func(n string) bool {
		color[n] = gray
		stack = append(stack, n)
		next := make([]string, 0, len(adj[n]))
		for b := range adj[n] {
			if remaining[b] {
				next = append(next, b)
			}
		}
		sort.Strings(next)
		for _, b := range next {
			if color[b] == white {
				if dfs(b) {
					return true
				}
			} else if color[b] == gray {
				// 找到回边 b -> ... -> n -> b；截取栈中 b 之后的部分。
				start := 0
				for i, x := range stack {
					if x == b {
						start = i
						break
					}
				}
				cycle = append(append([]string{}, stack[start:]...), b)
				return true
			}
		}
		stack = stack[:len(stack)-1]
		color[n] = black
		return false
	}
	nodes := make([]string, 0, len(remaining))
	for n := range remaining {
		nodes = append(nodes, n)
	}
	sort.Strings(nodes)
	for _, n := range nodes {
		if color[n] == white && dfs(n) {
			return cycle
		}
	}
	return nil
}

// VersionRef 标识一个具体版本上下文。
type VersionRef struct {
	ModuleID string
	Version  string // vN 或 draft
}

func (r VersionRef) key() string { return r.ModuleID + "@" + r.Version }

// VersionDAG 描述模块版本依赖图并做无环检查。
type VersionDAG struct {
	Edges map[string][]string // key -> 被实例化的版本 key
}

// BuildVersionDAG 收集工程中所有版本上下文（含各模块草稿）的实例依赖边。
// candidate 非 nil 时，用它替换 moduleID 的草稿（换版候选文档场景）。
func BuildVersionDAG(p *Project, candidateModuleID string, candidate *Version) *VersionDAG {
	dag := &VersionDAG{Edges: map[string][]string{}}
	addCtx := func(key string, v *Version) {
		seen := map[string]bool{}
		for _, inst := range v.Instances {
			target := VersionRef{ModuleID: inst.ModuleID, Version: inst.VersionID}.key()
			if !seen[target] {
				seen[target] = true
				dag.Edges[key] = append(dag.Edges[key], target)
			}
		}
		sort.Strings(dag.Edges[key])
	}
	for mid, mod := range p.Modules {
		draftKey := VersionRef{mid, DraftID}.key()
		if candidate != nil && mid == candidateModuleID {
			addCtx(draftKey, candidate)
		} else {
			addCtx(draftKey, &mod.Draft)
		}
		for i := range mod.Versions {
			addCtx(VersionRef{mid, mod.Versions[i].ID}.key(), &mod.Versions[i])
		}
	}
	return dag
}

// CheckAcyclic 对版本依赖图做 Kahn 检查；有环时返回 cycle 问题（在展开实例之前调用）。
func (d *VersionDAG) CheckAcyclic() []Issue {
	indeg := map[string]int{}
	nodes := map[string]bool{}
	for k, es := range d.Edges {
		nodes[k] = true
		for _, e := range es {
			nodes[e] = true
		}
	}
	for k := range nodes {
		indeg[k] = 0
	}
	adj := map[string]map[string]bool{}
	for k, es := range d.Edges {
		for _, e := range es {
			if adj[k] == nil {
				adj[k] = map[string]bool{}
			}
			if !adj[k][e] {
				adj[k][e] = true
				indeg[e]++
			}
		}
	}
	queue := []string{}
	for n := range nodes {
		if indeg[n] == 0 {
			queue = append(queue, n)
		}
	}
	sort.Strings(queue)
	processed := 0
	for len(queue) > 0 {
		n := queue[0]
		queue = queue[1:]
		processed++
		next := make([]string, 0, len(adj[n]))
		for b := range adj[n] {
			next = append(next, b)
		}
		sort.Strings(next)
		for _, b := range next {
			indeg[b]--
			if indeg[b] == 0 {
				queue = append(queue, b)
				sort.Strings(queue)
			}
		}
	}
	if processed == len(nodes) {
		return nil
	}
	remaining := map[string]bool{}
	for n := range nodes {
		if indeg[n] > 0 {
			remaining[n] = true
		}
	}
	cycle := findCyclePath(adj, remaining)
	msg := "模块版本依赖图存在环（层级组合电路不允许递归环）"
	if len(cycle) > 0 {
		msg = "模块版本依赖环: " + strings.Join(cycle, " -> ")
	}
	return []Issue{issuef("cycle", msg)}
}

// ValidateClosure 先检查版本依赖图无环，再从 root 上下文出发递归校验所有被引用版本。
// 任何一步失败都返回问题列表；评估器只在本函数通过后才展开实例。
func ValidateClosure(p *Project, rootModuleID string, rootVersionID string, candidate *Version) []Issue {
	dag := BuildVersionDAG(p, rootModuleID, candidate)
	if issues := dag.CheckAcyclic(); len(issues) > 0 {
		return issues
	}
	var issues []Issue
	visited := map[string]bool{}
	var walk func(mid, vid string, v *Version)
	walk = func(mid, vid string, v *Version) {
		key := VersionRef{mid, vid}.key()
		if visited[key] {
			return
		}
		visited[key] = true
		issues = append(issues, ValidateVersion(p, v)...)
		for _, inst := range v.Instances {
			mod := p.Modules[inst.ModuleID]
			if mod == nil {
				continue
			}
			bv := mod.FindVersion(inst.VersionID)
			if bv == nil {
				continue // 已在 ValidateVersion 报告
			}
			walk(inst.ModuleID, inst.VersionID, bv)
		}
	}
	if candidate != nil && rootVersionID == DraftID {
		walk(rootModuleID, DraftID, candidate)
	} else {
		mod := p.Modules[rootModuleID]
		if mod == nil {
			return []Issue{issuef("unknown_module", fmt.Sprintf("模块 %q 不存在", rootModuleID))}
		}
		v := mod.FindVersion(rootVersionID)
		if v == nil {
			return []Issue{issuef("version_not_found", fmt.Sprintf("模块 %s 没有版本 %s", rootModuleID, rootVersionID))}
		}
		walk(rootModuleID, rootVersionID, v)
	}
	return dedupeIssues(issues)
}

func dedupeIssues(in []Issue) []Issue {
	seen := map[string]bool{}
	out := make([]Issue, 0, len(in))
	for _, is := range in {
		k := is.Code + "|" + is.Node + "|" + is.Pin + "|" + is.Message
		if seen[k] {
			continue
		}
		seen[k] = true
		out = append(out, is)
	}
	sort.SliceStable(out, func(i, j int) bool {
		if out[i].Code != out[j].Code {
			return out[i].Code < out[j].Code
		}
		if out[i].Node != out[j].Node {
			return out[i].Node < out[j].Node
		}
		return out[i].Pin < out[j].Pin
	})
	return out
}

// SwitchRequest 是“给选定实例换版”的事务输入。
type SwitchRequest struct {
	Project    *Project `json:"project"`
	ModuleID   string   `json:"moduleId"`   // 容器模块（编辑其草稿）
	InstanceID string   `json:"instanceId"` // 容器中的选定实例
	VersionID  string   `json:"versionId"`   // 目标版本（同一被引用模块的已提交版本）
}

// ApplySwitch 以全有或全无的方式执行换版：
//  1. 深拷贝工程，输入文档永不被修改；
//  2. 先做端口稳定性/方向兼容性检查；
//  3. 改写候选文档中仅该实例的绑定；
//  4. 对候选做完整闭包校验（连线、悬空、依赖环）；
//  5. 任何问题都返回原始 p 与问题列表，提交不发生。
//
// 成功时返回新工程。
func ApplySwitch(req SwitchRequest) (*Project, []Issue) {
	if req.Project == nil {
		return nil, []Issue{issuef("bad_request", "缺少工程文档 project")}
	}
	p := CloneProject(req.Project)
	mod := p.Modules[req.ModuleID]
	if mod == nil {
		return req.Project, []Issue{issuef("unknown_module", fmt.Sprintf("容器模块 %q 不存在", req.ModuleID))}
	}
	var inst *Instance
	for i := range mod.Draft.Instances {
		if mod.Draft.Instances[i].ID == req.InstanceID {
			inst = &mod.Draft.Instances[i]
			break
		}
	}
	if inst == nil {
		return req.Project, []Issue{issuef("instance_not_found",
			fmt.Sprintf("模块 %s 的草稿中找不到实例 %q", req.ModuleID, req.InstanceID))}
	}
	targetMod := p.Modules[inst.ModuleID]
	if targetMod == nil {
		return req.Project, []Issue{issuef("missing_module",
			fmt.Sprintf("实例引用的模块 %q 不存在", inst.ModuleID))}
	}
	target := targetMod.FindVersion(req.VersionID)
	if target == nil || req.VersionID == DraftID {
		return req.Project, []Issue{issuef("version_not_found",
			fmt.Sprintf("模块 %s 没有可绑定的已提交版本 %q", inst.ModuleID, req.VersionID))}
	}
	old := targetMod.FindVersion(inst.VersionID)
	if old == nil {
		return req.Project, []Issue{issuef("missing_binding",
			fmt.Sprintf("实例当前绑定 %s@%s 已不存在，无法做兼容性检查", inst.ModuleID, inst.VersionID))}
	}

	var compat []Issue
	oldPorts := map[string]Port{}
	for _, pt := range old.Ports {
		oldPorts[pt.ID] = pt
	}
	newPorts := map[string]Port{}
	for _, pt := range target.Ports {
		newPorts[pt.ID] = pt
	}
	// 接口兼容性先于任何提交：稳定端口 ID 被删除或方向改变都阻止整次换版。
	for _, opt := range old.Ports {
		npt, ok := newPorts[opt.ID]
		if !ok {
			attached := attachedWires(mod.Draft, inst.ID, opt.ID)
			msg := fmt.Sprintf("目标版本 %s@%s 删除了稳定端口 %q（%s）",
				inst.ModuleID, req.VersionID, opt.ID, portLabel(&opt))
			if len(attached) > 0 {
				ids := make([]string, 0, len(attached))
				for _, w := range attached {
					ids = append(ids, w.ID)
				}
				msg += "；全局连线中仍有接线: " + strings.Join(ids, ", ")
			}
			compat = append(compat, Issue{Code: "port_deleted", Severity: "error",
				Node: inst.ID, Pin: opt.ID, Path: []string{req.ModuleID, inst.ID}, Message: msg})
			continue
		}
		if npt.Dir != opt.Dir {
			compat = append(compat, Issue{Code: "direction_mismatch", Severity: "error",
				Node: inst.ID, Pin: opt.ID, Path: []string{req.ModuleID, inst.ID},
				Details: map[string]string{"oldDir": opt.Dir, "newDir": npt.Dir},
				Message: fmt.Sprintf("端口 %q 在旧版方向为 %s，在目标版 %s 中变为 %s；现有连线方向不符",
					opt.ID, dirCN(opt.Dir), req.VersionID, dirCN(npt.Dir))})
		}
	}
	for _, npt := range target.Ports {
		if _, ok := oldPorts[npt.ID]; !ok && npt.Dir == DirIn {
			compat = append(compat, Issue{Code: "dangling_input", Severity: "error",
				Node: inst.ID, Pin: npt.ID, Path: []string{req.ModuleID, inst.ID},
				Message: fmt.Sprintf("目标版本新增输入端口 %q（%s），当前全局连线没有驱动它，换版后将悬空",
					npt.ID, portLabel(&npt))})
		}
	}
	if len(compat) > 0 {
		// 兼容性检查未过：不修改任何绑定，直接拒绝整次提交。
		return req.Project, dedupeIssues(compat)
	}

	// 兼容性通过后，在候选文档上提交这一处绑定，再做完整全局检查。
	oldVersion := inst.VersionID
	inst.VersionID = req.VersionID
	issues := ValidateClosure(p, req.ModuleID, DraftID, &mod.Draft)
	if len(issues) > 0 {
		// 回滚候选（p 本就是深拷贝；返回原始文档）。
		_ = oldVersion
		return req.Project, issues
	}
	return p, nil
}

func attachedWires(v Version, instID, portID string) []Wire {
	var out []Wire
	for _, w := range v.Wires {
		if (w.From.Node == instID && w.From.Pin == portID) ||
			(w.To.Node == instID && w.To.Pin == portID) {
			out = append(out, w)
		}
	}
	return out
}

func dirCN(d string) string {
	if d == DirIn {
		return "输入"
	}
	return "输出"
}

// CommitDraft 把模块草稿校验通过后固化为新的不可变版本；失败则原工程不变。
func CommitDraft(p *Project, moduleID, note string) (*Project, []Issue) {
	if p == nil {
		return nil, []Issue{issuef("bad_request", "缺少工程文档 project")}
	}
	mod := p.Modules[moduleID]
	if mod == nil {
		return p, []Issue{issuef("unknown_module", fmt.Sprintf("模块 %q 不存在", moduleID))}
	}
	issues := ValidateClosure(p, moduleID, DraftID, &mod.Draft)
	if len(issues) > 0 {
		return p, issues
	}
	q := CloneProject(p)
	m := q.Modules[moduleID]
	m.Seq++
	newID := fmt.Sprintf("v%d", m.Seq)
	for _, v := range m.Versions {
		if v.ID == newID {
			newID = fmt.Sprintf("v%d-%d", m.Seq, len(m.Versions)+1)
		}
	}
	snap := m.Draft
	snap.ID = newID
	if note != "" {
		snap.Note = note
	}
	if snap.Label == "" {
		snap.Label = newID
	}
	m.Versions = append(m.Versions, snap)
	// 草稿重置为新快照的可编辑副本，内容保持不变。
	draftCopy := CloneVersion(&snap)
	draftCopy.ID = DraftID
	draftCopy.Label = ""
	m.Draft = *draftCopy
	return q, nil
}

// CloneVersion 深拷贝一个版本快照。
func CloneVersion(v *Version) *Version {
	b, err := json.Marshal(v)
	if err != nil {
		panic(err)
	}
	q := &Version{}
	if err := json.Unmarshal(b, q); err != nil {
		panic(err)
	}
	return q
}
