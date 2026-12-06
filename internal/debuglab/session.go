package debuglab

import (
	"fmt"
	"sort"
)

// 断点状态。
const (
	BPSActive   = "active"    // 已绑定到具体版本与语句身份，运行时可命中
	BPSuspended = "suspended" // 替换后无法唯一映射，等待用户确认/重绑/删除
)

// Breakpoint 绑定“函数版本 + 语句身份”。
// 悬置时保留旧绑定字段（VersionID/StmtUID 仍指向旧版本），但 VM 不命中；
// 用户在新版本上重新绑定后才更新为新身份。
type Breakpoint struct {
	ID            string `json:"id"`
	FnName        string `json:"fnName"` // "$main" 或顶层全局函数名
	VersionID     string `json:"versionId"`
	StmtUID       int    `json:"stmtUid"`
	Line          int    `json:"line"` // 在 Version.Source 中的 1-based 行
	Key           string `json:"key"`
	Shape         string `json:"shape"`
	Status        string `json:"status"`
	SuspendReason string `json:"suspendReason,omitempty"`
}

// MappingItem 描述单个断点在替换后的映射结果。
type MappingItem struct {
	BPID     string `json:"bpId"`
	FromLine int    `json:"fromLine"`
	ToLine   int    `json:"toLine,omitempty"`
	Strategy string `json:"strategy,omitempty"`
	Status   string `json:"status"` // mapped | suspended
	Reason   string `json:"reason,omitempty"`
}

// ReplaceReport 是一次函数替换的结果（语法错误时 OK=false 且状态不变）。
type ReplaceReport struct {
	OK        bool          `json:"ok"`
	Name      string        `json:"name"`
	VersionID string        `json:"versionId,omitempty"`
	Ordinal   int           `json:"ordinal,omitempty"`
	Error     string        `json:"error,omitempty"`
	Mappings  []MappingItem `json:"mappings"`
}

// Session 是一个可调试程序的完整状态：源码、不可变版本表、全局环境、
// 虚拟机、断点与输出。所有调试动作都作用于它。
type Session struct {
	Source    string
	Program   *Program
	MainVer   *Version
	Names     []string              // 顶层函数名的登记顺序
	Versions  map[string][]*Version // 每个全局名字的版本链（只追加）
	GlobalEnv *Env
	Mach      *Machine
	BPs       []*Breakpoint
	BPSeq     int
	Output    []string
	State     string // paused | finished | error
	Pause     *PauseInfo
	Err       *RunError
}

// NewSession 从源码创建会话并停在主程序第一条语句边界。
// 源码有语法/词法错误时返回错误，调用方不得用它替换当前会话。
func NewSession(source string) (*Session, error) {
	s := &Session{Versions: map[string][]*Version{}}
	if err := s.Load(source); err != nil {
		return nil, err
	}
	return s, nil
}

// Load （重新）载入整份源码，重置全部调试状态。
func (s *Session) Load(source string) error {
	prog, err := ParseProgram(source)
	if err != nil {
		return err
	}
	s.Source = source
	s.Program = prog
	s.Names = nil
	s.Versions = map[string][]*Version{}
	s.BPs = nil
	s.BPSeq = 0
	s.Output = nil
	s.GlobalEnv = NewEnv(nil)
	// 语言内置 print（由 VM 直接处理，不执行任何用户/宿主代码）。
	s.GlobalEnv.Define("print", &Builtin{Name: "print"})
	s.State = "paused"
	s.Pause = nil
	s.Err = nil

	// 主程序版本：源码即整份程序，行号与编辑器一致。
	mainMod := CompileProgram(prog)
	s.MainVer = &Version{
		Name: "$main", Ordinal: 1, ID: "$main#v1",
		Source: source, Program: prog, Mod: mainMod,
	}

	// 每个顶层 fn 切出精确源码片段，单独解析以得到“片段内相对行号”，
	// 并登记为该全局名字的 v1。
	for _, fn := range prog.TopFns {
		if fn.Name == "$main" {
			return fmt.Errorf("函数名不能使用保留名 $main")
		}
		slice := source[fn.Pos.Offset : fn.End.Offset+1]
		fn2, perr := ParseFnSource(slice)
		if perr != nil {
			return perr
		}
		ord := len(s.Versions[fn.Name]) + 1
		ver := &Version{
			Name: fn.Name, Ordinal: ord,
			ID:     fmt.Sprintf("%s#v%d", fn.Name, ord),
			Source: slice, RootFn: fn2, Mod: CompileFn(fn2),
		}
		if _, exists := s.Versions[fn.Name]; !exists {
			s.Names = append(s.Names, fn.Name)
			// 全局名字绑定为“版本引用”，调用时才解析当前版本。
			s.GlobalEnv.Define(fn.Name, &GlobalFn{Name: fn.Name})
		}
		s.Versions[fn.Name] = append(s.Versions[fn.Name], ver)
	}

	// 虚拟机与主帧。
	m := &Machine{Sess: s, Output: &s.Output}
	m.pushFrame(&Frame{
		DisplayName: "main",
		Version:     s.MainVer,
		Code:        s.MainVer.Mod.Root,
		Env:         s.GlobalEnv,
		IsMain:      true,
	})
	s.Mach = m
	// 用正常的语句边界循环停在第一条语句：此时 MARK 已被消费、PC 位于
	// 真实指令处，保证第一次“步入/步过”不会在同一条语句重复暂停。
	pi := m.Run(StepInto)
	if m.Done || pi == nil {
		s.State = "finished"
		s.Pause = nil
	} else {
		s.State = "paused"
		s.Pause = &PauseInfo{Reason: PauseStart, FrameID: pi.FrameID}
	}
	return nil
}

// CurrentVersion 返回全局名字的当前最新版本；$main 返回主版本。
func (s *Session) CurrentVersion(name string) *Version {
	if name == "$main" || name == "" {
		return s.MainVer
	}
	vs := s.Versions[name]
	if len(vs) == 0 {
		return nil
	}
	return vs[len(vs)-1]
}

// FindVersion 按版本 ID 查找任意版本快照（包括旧版本）。
func (s *Session) FindVersion(id string) *Version {
	if id == s.MainVer.ID {
		return s.MainVer
	}
	for _, vs := range s.Versions {
		for _, v := range vs {
			if v.ID == id {
				return v
			}
		}
	}
	return nil
}

func (s *Session) findHitBP(versionID string, stmtUID int) *Breakpoint {
	for _, bp := range s.BPs {
		if bp.Status == BPSActive && bp.VersionID == versionID && bp.StmtUID == stmtUID {
			return bp
		}
	}
	return nil
}

// Step 执行一次单步/继续，返回最新快照。
func (s *Session) Step(mode string) *SnapshotDTO {
	if s.State == "finished" {
		return s.Snapshot()
	}
	if mode == "" {
		mode = string(StepContinue)
	}
	pi := s.Mach.Run(StepMode(mode))
	if s.Mach.Err != nil {
		s.State = "error"
		s.Err = s.Mach.Err
		topID := 0
		if f := s.Mach.top(); f != nil {
			topID = f.ID
		}
		s.Pause = &PauseInfo{Reason: PauseError, FrameID: topID}
	} else if s.Mach.Done {
		s.State = "finished"
		s.Pause = nil
	} else {
		s.State = "paused"
		s.Pause = pi
	}
	return s.Snapshot()
}

// ReplaceFunction 用新源码替换全局函数 name。
// 关键安全性质：先完整解析+编译新版本，全部成功后才追加版本并映射断点；
// 任何错误都不触碰版本表、断点与正在运行的栈帧。
func (s *Session) ReplaceFunction(name, src string) *ReplaceReport {
	rep := &ReplaceReport{OK: false, Name: name, Mappings: []MappingItem{}}
	old := s.CurrentVersion(name)
	if old == nil || name == "$main" {
		rep.Error = fmt.Sprintf("没有可替换的全局函数 %q", name)
		return rep
	}
	fn, err := ParseFnSource(src)
	if err != nil {
		rep.Error = err.Error()
		return rep
	}
	if fn.Name != name {
		rep.Error = fmt.Sprintf("函数名不匹配：要替换 %q，但新源码定义的是 %q", name, fn.Name)
		return rep
	}
	mod := CompileFn(fn) // 编译不会因用户语义失败；字面量范围已在解析期校验。
	ord := len(s.Versions[name]) + 1
	ver := &Version{
		Name: name, Ordinal: ord,
		ID:     fmt.Sprintf("%s#v%d", name, ord),
		Source: src, RootFn: fn, Mod: mod,
	}

	// —— 提交点：此后新版本才对“从全局名字发起的新调用”可见 ——
	s.Versions[name] = append(s.Versions[name], ver)
	rep.OK = true
	rep.VersionID = ver.ID
	rep.Ordinal = ord

	// 只迁移绑定在“被取代的当前版本”上的断点；绑定在更旧快照上的断点
	// 仍属于旧帧，保持原样继续生效。
	for _, bp := range s.BPs {
		if bp.FnName != name || bp.VersionID != old.ID || bp.Status == BPSuspended {
			continue
		}
		item := MappingItem{BPID: bp.ID, FromLine: bp.Line}
		target, strategy, reason := mapBreakpoint(bp, old, ver)
		if target != nil {
			bp.VersionID = ver.ID
			bp.StmtUID = target.UID
			bp.Line = target.Line
			bp.Key = target.Key
			bp.Shape = target.Shape
			bp.Status = BPSActive
			bp.SuspendReason = ""
			item.Status = BPSActive
			item.ToLine = target.Line
			item.Strategy = strategy
		} else {
			// 无法唯一映射：悬置，保留旧身份，绝不按相同行号硬挪。
			bp.Status = BPSuspended
			bp.SuspendReason = reason
			item.Status = BPSuspended
			item.Reason = reason
		}
		rep.Mappings = append(rep.Mappings, item)
	}
	// 稳定排序，方便回放与断言。
	sort.Slice(rep.Mappings, func(i, j int) bool { return rep.Mappings[i].BPID < rep.Mappings[j].BPID })
	return rep
}

// AddBreakpoint 在指定版本（或某函数当前最新版本）的某一行绑定语句断点。
// 若同一身份的活动断点已存在，则直接返回它（幂等）。
func (s *Session) AddBreakpoint(id, fnName, versionID string, line int) (*Breakpoint, error) {
	if fnName == "" {
		fnName = "$main"
	}
	var ver *Version
	if versionID != "" {
		ver = s.FindVersion(versionID)
		if ver == nil {
			return nil, fmt.Errorf("找不到代码版本 %s", versionID)
		}
		if fnName == "" || fnName == "$main" {
			fnName = ver.Name
		}
	} else {
		ver = s.CurrentVersion(fnName)
		if ver == nil {
			return nil, fmt.Errorf("找不到函数 %q", fnName)
		}
	}
	info := findStmtAtLine(ver, line)
	if info == nil {
		return nil, fmt.Errorf("第 %d 行没有可绑定的语句（请点击语句所在行，而不是括号或空行）", line)
	}
	for _, bp := range s.BPs {
		if bp.Status == BPSActive && bp.VersionID == ver.ID && bp.StmtUID == info.UID {
			return bp, nil
		}
	}
	if id == "" {
		s.BPSeq++
		id = fmt.Sprintf("bp-%d", s.BPSeq)
	} else {
		// 记录外部给定 ID 的序号，避免自动 ID 冲突。
		s.bumpBPSeq(id)
	}
	bp := &Breakpoint{
		ID: id, FnName: ver.Name, VersionID: ver.ID, StmtUID: info.UID,
		Line: info.Line, Key: info.Key, Shape: info.Shape, Status: BPSActive,
	}
	s.BPs = append(s.BPs, bp)
	return bp, nil
}

func (s *Session) bumpBPSeq(id string) {
	var n int
	if _, err := fmt.Sscanf(id, "bp-%d", &n); err == nil && n > s.BPSeq {
		s.BPSeq = n
	}
}

// RemoveBreakpoint 删除断点。
func (s *Session) RemoveBreakpoint(id string) {
	out := s.BPs[:0]
	for _, bp := range s.BPs {
		if bp.ID != id {
			out = append(out, bp)
		}
	}
	s.BPs = out
}

// RebindBreakpoint 是悬置断点的“用户确认”：在指定版本/当前最新版本的
// 某一行重新选择语句身份，恢复为活动断点。
func (s *Session) RebindBreakpoint(id, fnName, versionID string, line int) (*Breakpoint, error) {
	var bp *Breakpoint
	for _, b := range s.BPs {
		if b.ID == id {
			bp = b
			break
		}
	}
	if bp == nil {
		return nil, fmt.Errorf("找不到断点 %s", id)
	}
	if fnName == "" {
		fnName = bp.FnName
	}
	var ver *Version
	if versionID != "" {
		ver = s.FindVersion(versionID)
	} else {
		ver = s.CurrentVersion(fnName)
	}
	if ver == nil {
		return nil, fmt.Errorf("找不到函数 %q 的代码版本", fnName)
	}
	info := findStmtAtLine(ver, line)
	if info == nil {
		return nil, fmt.Errorf("第 %d 行没有可绑定的语句", line)
	}
	bp.FnName = ver.Name
	bp.VersionID = ver.ID
	bp.StmtUID = info.UID
	bp.Line = info.Line
	bp.Key = info.Key
	bp.Shape = info.Shape
	bp.Status = BPSActive
	bp.SuspendReason = ""
	return bp, nil
}
