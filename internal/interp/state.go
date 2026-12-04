package interp

// 状态快照：UI 只通过快照读取虚拟机，不直接触碰内部结构。
// 关键约束：每个栈帧自带所属函数版本的源码与行号，旧帧的行号
// 永远与旧版本源码一起返回，不会被画到新版本源码上。

type VarView struct {
	Name  string `json:"name"`
	Value string `json:"value"`
	Kind  string `json:"kind"`
}

type ScopeView struct {
	Kind string    `json:"kind"` // global / local
	Vars []VarView `json:"vars"`
}

type FrameView struct {
	Index    int         `json:"index"`
	Label    string      `json:"label"`
	FnName   string      `json:"fnName"`
	CompID   int         `json:"compId"`
	Version  int         `json:"version"`
	Source   string      `json:"source"`
	Lines    []string    `json:"lines"`
	Stmt     StmtID      `json:"stmt"`
	Line     int         `json:"line"`
	Col      int         `json:"col"`
	Path     string      `json:"path"`
	CallLine int         `json:"callLine"`
	Scopes   []ScopeView `json:"scopes"`
}

type CompilationView struct {
	ID      int       `json:"id"`
	FnName  string    `json:"fnName"`
	Version int       `json:"version"`
	Label   string    `json:"label"`
	Source  string    `json:"source"`
	Lines   []string  `json:"lines"`
	Arity   int       `json:"arity"`
	Current bool      `json:"current"`
	Stmts   []StmtRef `json:"stmts"`
	// SpanLines 是该函数在 Source 中占据的行区间（含），编辑器据此
	// 从整程序源码里取出单个 fn 的文本作为替换草稿。
	SpanLines [2]int `json:"spanLines"`
}

type Snapshot struct {
	Status       string            `json:"status"`
	PauseWhy     string            `json:"pauseWhy"`
	Output       []string          `json:"output"`
	Frames       []FrameView       `json:"frames"`
	Compilations []CompilationView `json:"compilations"`
	Breakpoints  []*Breakpoint     `json:"breakpoints"`
	RuntimeError *RunError         `json:"runtimeError"`
}

func (vm *VM) Snapshot() Snapshot {
	snap := Snapshot{
		Status:       string(vm.status),
		PauseWhy:     vm.pauseWhy,
		Output:       vm.Output(),
		RuntimeError: vm.runErr,
		Breakpoints:  vm.Breakpoints(),
	}
	for i, f := range vm.frames {
		snap.Frames = append(snap.Frames, vm.frameView(i, f))
	}
	for name := range vm.Cat.byName {
		current := vm.Cat.Current(name)
		for _, comp := range vm.Cat.Versions(name) {
			view := CompilationView{
				ID: comp.ID, FnName: comp.FnName, Version: comp.Version, Label: comp.Label,
				Source: comp.Source, Lines: comp.Lines, Arity: comp.Arity,
				Current:   current != nil && comp.ID == current.ID,
				SpanLines: [2]int{comp.Decl.Pos.Line, comp.Decl.Body.EndPos.Line},
			}
			for _, info := range comp.Stmts {
				view.Stmts = append(view.Stmts, StmtRef{
					Stmt: info.ID, Path: info.Path, Line: info.Pos.Line,
					Kind: info.Kind, LineText: info.LineText,
				})
			}
			snap.Compilations = append(snap.Compilations, view)
		}
	}
	return snap
}

func (vm *VM) frameView(index int, f *Frame) FrameView {
	v := FrameView{
		Index: index, Label: f.Label, FnName: f.FnName,
		Stmt: f.LastStmt, Line: f.LastPos.Line, Col: f.LastPos.Column,
		CallLine: f.CallPos.Line,
	}
	if f.Comp != nil {
		v.CompID = f.Comp.ID
		v.Version = f.Comp.Version
		// 帧显示的源码严格取自已持有的版本，而非当前最新版本。
		v.Source = f.Comp.Source
		v.Lines = f.Comp.Lines
		if info, ok := f.Comp.Stmts[f.LastStmt]; ok {
			v.Path = info.Path
		}
	} else {
		// 主程序帧使用初始整程序源码。
		v.Source = vm.mainSource
		v.Lines = splitLines(vm.mainSource)
	}
	for si, sc := range f.scopes {
		kind := "local"
		if sc == vm.globals {
			kind = "global"
		} else if si == 0 && f.Comp != nil {
			kind = "params/local"
		}
		sv := ScopeView{Kind: kind}
		for _, name := range sc.ownNames() {
			val, _ := sc.get(name)
			sv.Vars = append(sv.Vars, VarView{Name: name, Value: val.display(), Kind: valueKind(val)})
		}
		v.Scopes = append(v.Scopes, sv)
	}
	return v
}

func valueKind(v Value) string {
	if v.isClosure() {
		return "closure"
	}
	return "int"
}

// MainSource 返回初始整程序源码，供编辑器展示。
func (vm *VM) MainSource() string { return vm.mainSource }

// FunctionNames 返回当前全部函数名（按字母序）。
func (vm *VM) FunctionNames() []string {
	out := make([]string, 0, len(vm.Cat.byName))
	for name := range vm.Cat.byName {
		out = append(out, name)
	}
	sortStrings(out)
	return out
}
