package interp

import (
	"encoding/json"
	"fmt"
)

// Action 是一条可重放的调试动作。会话期间顺序记录，
// 保存为 JSON 后可用 Replay 在全新虚拟机上原样重演。
type Action struct {
	Seq    int    `json:"seq"`
	Type   string `json:"type"`
	Mode   string `json:"mode,omitempty"`
	Name   string `json:"name,omitempty"`
	Source string `json:"source,omitempty"`
	CompID int    `json:"compId,omitempty"`
	Stmt   StmtID `json:"stmt,omitempty"`
	BpID   int    `json:"bpId,omitempty"`
}

// ReplacementReport 描述一次热替换的结果，特别是断点迁移情况。
type ReplacementReport struct {
	Name         string   `json:"name"`
	OldCompID    int      `json:"oldCompId"`
	NewCompID    int      `json:"newCompId"`
	OldLabel     string   `json:"oldLabel"`
	NewLabel     string   `json:"newLabel"`
	Migrated     []int    `json:"migrated"`
	Suspended    []int    `json:"suspended"`
	ActiveFrames []string `json:"activeFrames"`
}

// PrepareResult 是替换草稿的预检结果（尚未发布）。
type PrepareResult struct {
	Comp         *Compilation `json:"comp"`
	WouldSuspend []int        `json:"wouldSuspend"`
}

// CheckReplacement 只编译不发布，用于编辑器实时反馈语法错误。
func (vm *VM) CheckReplacement(name, source string) (*Compilation, error) {
	return vm.Cat.CompileReplacement(name, source)
}

// ApplyReplacement 在语句边界暂停点发布一个函数新版本。
// 语义保证：
//  1. 草稿编译失败（词法/语法/语义错误）时整体拒绝，虚拟机状态不变；
//  2. 已在栈上的帧持有旧 Compilation 指针，继续跑旧代码；
//  3. 全局名字重新绑定到新版本，此后从全局名字发起的新调用进入新版本；
//  4. 旧闭包对象不被触碰，保留创建时的函数体与捕获环境；
//  5. 断点按语句身份迁移，无法唯一映射的一律悬置等待人工确认。
func (vm *VM) ApplyReplacement(name, source string) (*ReplacementReport, error) {
	if vm.status != StatusPaused {
		return nil, fmt.Errorf("只能在语句边界暂停时替换函数，当前状态为 %s", vm.status)
	}
	old := vm.Cat.Current(name)
	if old == nil {
		return nil, fmt.Errorf("没有名为 %q 的函数", name)
	}
	comp, err := vm.Cat.CompileReplacement(name, source)
	if err != nil {
		vm.record(Action{Type: "replaceRejected", Name: name, Source: source})
		return nil, err
	}
	published := vm.Cat.Commit(comp)

	// 重新绑定全局名字。旧栈帧与旧闭包仍指向旧 Compilation。
	vm.globals.declare(name, closureVal(&Closure{Comp: published, Env: vm.globals}))

	report := &ReplacementReport{
		Name:      name,
		OldCompID: old.ID,
		NewCompID: published.ID,
		OldLabel:  old.Label,
		NewLabel:  published.Label,
	}
	for _, f := range vm.frames {
		if f.Comp != nil && f.Comp.FnName == name {
			report.ActiveFrames = append(report.ActiveFrames, f.Label)
		}
	}
	vm.migrateBreakpoints(old, published, report)
	vm.record(Action{Type: "replace", Name: name, Source: source})
	return report, nil
}

// migrateBreakpoints 按“语句身份”迁移被替换函数上的断点。
// 结构路径（语句在 AST 中的位置）唯一命中则自动迁移；
// 否则悬置并给出新版本同一条源码行上的候选，绝不自动挪到同行。
func (vm *VM) migrateBreakpoints(old, next *Compilation, report *ReplacementReport) {
	for _, bp := range vm.bpList {
		if bp.FnName != old.FnName || bp.CompID != old.ID {
			continue
		}
		oldInfo, ok := old.Stmts[bp.Stmt]
		if !ok {
			vm.suspend(bp, next, nil, "旧版本中找不到原语句身份")
			report.Suspended = append(report.Suspended, bp.ID)
			continue
		}
		if newInfo, ok := next.PathIndex[oldInfo.Path]; ok {
			// 结构路径唯一对应：语句身份可以确定地延续。
			vm.rebind(bp, next, newInfo, "path")
			report.Migrated = append(report.Migrated, bp.ID)
			continue
		}
		// 不能唯一映射：悬置。优先给同一源码行的候选；该行在新版本
		// 中已不存在语句时，列出新版本全部语句供人工选择。无论哪种
		// 情况都不会自动挪过去。
		candidates := vm.lineCandidates(next, oldInfo.Pos.Line)
		note := "结构路径在新版本中不存在，需要人工确认映射到哪条语句"
		if len(candidates) == 0 {
			candidates = vm.allCandidates(next)
			note = "结构路径与原行号在新版本中都找不到语句，需要人工确认"
		}
		vm.suspend(bp, next, candidates, note)
		report.Suspended = append(report.Suspended, bp.ID)
	}
}

func (vm *VM) lineCandidates(comp *Compilation, line int) []StmtRef {
	var refs []StmtRef
	for _, info := range comp.LineIndex[line] {
		refs = append(refs, StmtRef{
			Stmt: info.ID, Path: info.Path, Line: info.Pos.Line,
			Kind: info.Kind, LineText: info.LineText,
		})
	}
	return refs
}

// allCandidates 列出版本内全部可断点语句，按行号排序。
func (vm *VM) allCandidates(comp *Compilation) []StmtRef {
	var refs []StmtRef
	for _, info := range comp.Stmts {
		refs = append(refs, StmtRef{
			Stmt: info.ID, Path: info.Path, Line: info.Pos.Line,
			Kind: info.Kind, LineText: info.LineText,
		})
	}
	for i := 1; i < len(refs); i++ {
		for j := i; j > 0 && refs[j-1].Line > refs[j].Line; j-- {
			refs[j-1], refs[j] = refs[j], refs[j-1]
		}
	}
	return refs
}

func (vm *VM) rebind(bp *Breakpoint, comp *Compilation, info *StmtInfo, _ string) {
	delete(vm.bps, bpKey(bp.CompID, bp.Stmt))
	bp.CompID = comp.ID
	bp.TargetCompID = 0
	bp.Version = comp.Version
	bp.Stmt = info.ID
	bp.Path = info.Path
	bp.Line = info.Pos.Line
	bp.Kind = info.Kind
	bp.State = "active"
	bp.Note = ""
	bp.Candidate = nil
	vm.bps[bpKey(comp.ID, info.ID)] = bp
}

func (vm *VM) suspend(bp *Breakpoint, comp *Compilation, candidates []StmtRef, note string) {
	delete(vm.bps, bpKey(bp.CompID, bp.Stmt))
	bp.State = "suspended"
	bp.Note = note
	bp.Candidate = candidates
	// 旧 CompID/Stmt 保留为溯源；目标新版本单独记录，确认时绑定到它。
	bp.TargetCompID = comp.ID
	bp.Version = comp.Version
}

// ConfirmBreakpoint 处理悬置断点：stmt 为 0 表示删除，否则绑定到所选语句。
func (vm *VM) ConfirmBreakpoint(bpID int, stmt StmtID) error {
	var bp *Breakpoint
	for _, b := range vm.bpList {
		if b.ID == bpID {
			bp = b
		}
	}
	if bp == nil {
		return fmt.Errorf("断点 #%d 不存在", bpID)
	}
	vm.record(Action{Type: "confirmBreakpoint", BpID: bpID, Stmt: stmt})
	if stmt == 0 {
		delete(vm.bps, bpKey(bp.CompID, bp.Stmt))
		vm.removeFromList(bpID)
		return nil
	}
	targetID := bp.CompID
	if bp.State == "suspended" {
		if bp.TargetCompID == 0 {
			return fmt.Errorf("断点 #%d 缺少可确认的目标版本", bpID)
		}
		targetID = bp.TargetCompID
	}
	comp, ok := vm.Cat.Get(targetID)
	if !ok {
		return fmt.Errorf("断点 #%d 指向的函数版本已不存在", bpID)
	}
	info, ok := comp.Stmts[stmt]
	if !ok {
		return fmt.Errorf("语句 %d 不属于版本 %s", stmt, comp.Label)
	}
	vm.rebind(bp, comp, info, "manual")
	return nil
}

func (vm *VM) removeFromList(id int) {
	out := vm.bpList[:0]
	for _, b := range vm.bpList {
		if b.ID != id {
			out = append(out, b)
		}
	}
	vm.bpList = out
}

// SetBreakpoint 在指定函数版本的语句身份上设断点。
func (vm *VM) SetBreakpoint(compID int, stmt StmtID) (*Breakpoint, error) {
	comp, ok := vm.Cat.Get(compID)
	if !ok {
		return nil, fmt.Errorf("函数版本 #%d 不存在", compID)
	}
	info, ok := comp.Stmts[stmt]
	if !ok {
		return nil, fmt.Errorf("语句 %d 不属于版本 %s", stmt, comp.Label)
	}
	if existing := vm.bps[bpKey(compID, stmt)]; existing != nil {
		return existing, nil
	}
	bp := &Breakpoint{
		ID: vm.nextBpID, FnName: comp.FnName, CompID: compID, Version: comp.Version,
		Stmt: stmt, Path: info.Path, Line: info.Pos.Line, Kind: info.Kind, State: "active",
	}
	vm.nextBpID++
	vm.bps[bpKey(compID, stmt)] = bp
	vm.bpList = append(vm.bpList, bp)
	vm.record(Action{Type: "setBreakpoint", CompID: compID, Stmt: stmt})
	return bp, nil
}

// SetBreakpointAtLine 处理编辑器行号点击：一行有多条语句时不擅自选择，
// 返回候选让用户明确指定。
func (vm *VM) SetBreakpointAtLine(compID, line int) (*Breakpoint, []StmtRef, error) {
	comp, ok := vm.Cat.Get(compID)
	if !ok {
		return nil, nil, fmt.Errorf("函数版本 #%d 不存在", compID)
	}
	infos := comp.LineIndex[line]
	if len(infos) == 0 {
		return nil, nil, fmt.Errorf("%s 第 %d 行没有可断点的语句", comp.Label, line)
	}
	if len(infos) > 1 {
		refs := make([]StmtRef, len(infos))
		for i, info := range infos {
			refs[i] = StmtRef{Stmt: info.ID, Path: info.Path, Line: line, Kind: info.Kind, LineText: info.LineText}
		}
		return nil, refs, fmt.Errorf("第 %d 行有多条语句，请明确选择一条", line)
	}
	bp, err := vm.SetBreakpoint(compID, infos[0].ID)
	return bp, nil, err
}

func (vm *VM) RemoveBreakpoint(bpID int) error {
	for _, bp := range vm.bpList {
		if bp.ID == bpID {
			delete(vm.bps, bpKey(bp.CompID, bp.Stmt))
			vm.removeFromList(bpID)
			vm.record(Action{Type: "removeBreakpoint", BpID: bpID})
			return nil
		}
	}
	return fmt.Errorf("断点 #%d 不存在", bpID)
}

func (vm *VM) Breakpoints() []*Breakpoint {
	out := make([]*Breakpoint, len(vm.bpList))
	copy(out, vm.bpList)
	return out
}

func (vm *VM) SuspendedBreakpoints() []*Breakpoint {
	var out []*Breakpoint
	for _, bp := range vm.bpList {
		if bp.State == "suspended" {
			out = append(out, bp)
		}
	}
	return out
}

// ---- 动作记录与重放 ----

func (vm *VM) record(a Action) {
	a.Seq = vm.nextSeq
	vm.nextSeq++
	vm.log = append(vm.log, a)
}

func (vm *VM) Actions() []Action {
	out := make([]Action, len(vm.log))
	copy(out, vm.log)
	return out
}

// ReplayScript 是可保存的重放脚本。
type ReplayScript struct {
	Schema  int      `json:"schema"`
	Initial string   `json:"initial"`
	Actions []Action `json:"actions"`
}

func (vm *VM) Script() ReplayScript {
	return ReplayScript{Schema: 1, Initial: vm.mainSource, Actions: vm.Actions()}
}

func (vm *VM) SaveJSON() ([]byte, error) {
	return json.MarshalIndent(vm.Script(), "", "  ")
}

// Replay 在全新虚拟机上重演脚本，返回重演结束时的虚拟机。
// replaceRejected 也在动作流中，重演时同样会被拒绝并继续，
// 因此重演轨迹与原会话逐动作一致。
func Replay(script ReplayScript) (*VM, error) {
	vm, err := NewVM(script.Initial)
	if err != nil {
		return nil, err
	}
	for _, a := range script.Actions {
		if err := vm.applyAction(a); err != nil {
			return nil, fmt.Errorf("重放动作 #%d(%s) 失败: %w", a.Seq, a.Type, err)
		}
	}
	return vm, nil
}

func (vm *VM) applyAction(a Action) error {
	switch a.Type {
	case "step":
		return vm.Step(StepMode(a.Mode))
	case "setBreakpoint":
		_, err := vm.SetBreakpoint(a.CompID, a.Stmt)
		return err
	case "removeBreakpoint":
		return vm.RemoveBreakpoint(a.BpID)
	case "confirmBreakpoint":
		return vm.ConfirmBreakpoint(a.BpID, a.Stmt)
	case "replace":
		_, err := vm.ApplyReplacement(a.Name, a.Source)
		return err
	case "replaceRejected":
		_, err := vm.ApplyReplacement(a.Name, a.Source)
		if err == nil {
			return fmt.Errorf("预期被拒绝的替换竟然成功了")
		}
		return nil
	default:
		return fmt.Errorf("未知动作类型 %q", a.Type)
	}
}
