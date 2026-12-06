package debuglab

import (
	"math/big"
	"sort"
	"strings"
)

// VarView 是变量的可序列化视图。
type VarView struct {
	Name      string `json:"name"`
	Value     string `json:"value"`
	Kind      string `json:"kind"`
	VersionID string `json:"versionId,omitempty"`
}

// FrameView 是栈帧视图；Source 是该帧实际执行版本的精确源码，
// 前端只能用它绘制本帧行号与 PC，绝不能画到编辑器当前源码上。
type FrameView struct {
	ID          int       `json:"id"`
	DisplayName string    `json:"displayName"`
	IsMain      bool      `json:"isMain"`
	VersionID   string    `json:"versionId"`
	VersionName string    `json:"versionName"`
	Ordinal     int       `json:"ordinal"`
	Line        int       `json:"line"`
	StmtText    string    `json:"stmtText"`
	Key         string    `json:"key"`
	Source      string    `json:"source"`
	Args        []VarView `json:"args"`
	Locals      []VarView `json:"locals"`
	Captured    []VarView `json:"captured"`
}

// BPView 是断点视图。
type BPView struct {
	ID            string `json:"id"`
	FnName        string `json:"fnName"`
	VersionID     string `json:"versionId"`
	Ordinal       int    `json:"ordinal"`
	Line          int    `json:"line"`
	Key           string `json:"key"`
	Status        string `json:"status"`
	SuspendReason string `json:"suspendReason,omitempty"`
}

// VersionView 是一个不可变版本快照的视图。
type VersionView struct {
	ID      string `json:"id"`
	Ordinal int    `json:"ordinal"`
	Source  string `json:"source"`
}

// VersionGroupView 是某个全局名字的版本链。
type VersionGroupView struct {
	Name      string        `json:"name"`
	CurrentID string        `json:"currentId"`
	Versions  []VersionView `json:"versions"`
}

// ErrorView 是运行时错误视图。
type ErrorView struct {
	Message string `json:"message"`
	Line    int    `json:"line"`
}

// PauseView 暂停信息。
type PauseView struct {
	Reason  string `json:"reason"`
	BPID    string `json:"bpId,omitempty"`
	FrameID int    `json:"frameId"`
}

// SnapshotDTO 是一次调试状态的完整序列化快照。
type SnapshotDTO struct {
	State       string             `json:"state"`
	Source      string             `json:"source"`
	Pause       *PauseView         `json:"pause,omitempty"`
	Error       *ErrorView         `json:"error,omitempty"`
	Stack       []FrameView        `json:"stack"`
	Breakpoints []BPView           `json:"breakpoints"`
	Versions    []VersionGroupView `json:"versions"`
	Output      []string           `json:"output"`
	Globals     []VarView          `json:"globals"`
}

func (s *Session) describeValue(v Value) VarView {
	vv := VarView{Value: formatValue(v)}
	switch x := v.(type) {
	case *big.Int:
		vv.Kind = "int"
	case bool:
		vv.Kind = "bool"
	case *GlobalFn:
		vv.Kind = "global-fn"
		if ver := s.CurrentVersion(x.Name); ver != nil {
			vv.VersionID = ver.ID
		}
	case *Closure:
		vv.Kind = "closure"
		vv.VersionID = x.Version.ID
	case *Builtin:
		vv.Kind = "builtin"
	}
	return vv
}

func (s *Session) varsOfEnv(e *Env, includeGlobal bool) []VarView {
	if e == nil {
		return []VarView{}
	}
	names := make([]string, 0, len(e.vars))
	for n := range e.vars {
		names = append(names, n)
	}
	sort.Strings(names)
	out := make([]VarView, 0, len(names))
	for _, n := range names {
		vv := s.describeValue(e.vars[n])
		vv.Name = n
		out = append(out, vv)
	}
	return out
}

func sourceLine(source string, line int) string {
	if line <= 0 {
		return ""
	}
	lines := strings.Split(source, "\n")
	if line > len(lines) {
		return ""
	}
	return strings.TrimSpace(lines[line-1])
}

// Snapshot 构造当前状态快照；栈按栈顶在前排列。
func (s *Session) Snapshot() *SnapshotDTO {
	dto := &SnapshotDTO{
		State:       s.State,
		Source:      s.Source,
		Stack:       []FrameView{},
		Breakpoints: []BPView{},
		Versions:    []VersionGroupView{},
		Output:      append([]string{}, s.Output...),
		Globals:     s.varsOfEnv(s.GlobalEnv, true),
	}
	if s.Pause != nil {
		dto.Pause = &PauseView{Reason: s.Pause.Reason, BPID: s.Pause.BPID, FrameID: s.Pause.FrameID}
	}
	if s.Err != nil {
		dto.Error = &ErrorView{Message: s.Err.Msg, Line: s.Err.Line}
	}

	// 版本链（含主程序）。
	dto.Versions = append(dto.Versions, VersionGroupView{
		Name:      "$main",
		CurrentID: s.MainVer.ID,
		Versions:  []VersionView{{ID: s.MainVer.ID, Ordinal: 1, Source: s.MainVer.Source}},
	})
	for _, name := range s.Names {
		grp := VersionGroupView{Name: name}
		for _, v := range s.Versions[name] {
			grp.Versions = append(grp.Versions, VersionView{ID: v.ID, Ordinal: v.Ordinal, Source: v.Source})
		}
		grp.CurrentID = s.CurrentVersion(name).ID
		dto.Versions = append(dto.Versions, grp)
	}

	// 断点。
	for _, bp := range s.BPs {
		ord := 0
		if v := s.FindVersion(bp.VersionID); v != nil {
			ord = v.Ordinal
		}
		dto.Breakpoints = append(dto.Breakpoints, BPView{
			ID: bp.ID, FnName: bp.FnName, VersionID: bp.VersionID, Ordinal: ord,
			Line: bp.Line, Key: bp.Key, Status: bp.Status, SuspendReason: bp.SuspendReason,
		})
	}

	// 栈帧（栈顶在前）。
	for i := len(s.Mach.Frames) - 1; i >= 0; i-- {
		f := s.Mach.Frames[i]
		fv := FrameView{
			ID:          f.ID,
			DisplayName: f.DisplayName,
			IsMain:      f.IsMain,
			VersionID:   f.Version.ID,
			VersionName: f.Version.Name,
			Ordinal:     f.Version.Ordinal,
			Line:        0,
			Source:      f.Version.Source,
			Args:        []VarView{},
			Locals:      []VarView{},
			Captured:    []VarView{},
		}
		if f.Cur != nil {
			fv.Line = f.Cur.Line
			fv.Key = f.Cur.Key
			fv.StmtText = sourceLine(f.Version.Source, f.Cur.Line)
		}
		// 参数（按形参顺序）。
		for idx, p := range f.Params {
			var v Value
			if idx < len(f.Args) {
				v = f.Args[idx]
			} else if got, ok := f.Env.Get(p); ok {
				v = got
			}
			vv := s.describeValue(v)
			vv.Name = p
			fv.Args = append(fv.Args, vv)
		}
		// 本环境自有绑定（去掉已作为参数展示的名字）。
		paramSet := map[string]bool{}
		for _, p := range f.Params {
			paramSet[p] = true
		}
		for _, vv := range s.varsOfEnv(f.Env, false) {
			if paramSet[vv.Name] {
				continue
			}
			fv.Locals = append(fv.Locals, vv)
		}
		// 捕获环境：调用帧环境的父链（闭包创建时的环境），排除全局环境。
		if !f.IsMain && f.Env.Parent != nil {
			for cur := f.Env.Parent; cur != nil && cur != s.GlobalEnv; cur = cur.Parent {
				for _, vv := range s.varsOfEnv(cur, false) {
					fv.Captured = append(fv.Captured, vv)
				}
			}
		}
		dto.Stack = append(dto.Stack, fv)
	}
	return dto
}
