package interp

import (
	"fmt"
)

// 运行期状态。
type VMStatus string

const (
	StatusPaused     VMStatus = "paused"
	StatusRunning    VMStatus = "running"
	StatusTerminated VMStatus = "terminated"
	StatusError      VMStatus = "error"
)

// RunError 是运行期错误（除零、溢出、未定义名字等）。
type RunError struct {
	Fn  string
	Pos Position
	Msg string
}

func (e *RunError) Error() string {
	if e.Fn == "" {
		return fmt.Sprintf("运行期错误 %s: %s", e.Pos, e.Msg)
	}
	return fmt.Sprintf("运行期错误 %s 中 %s: %s", e.Fn, e.Pos, e.Msg)
}

// Frame 是一个调用栈帧。它直接持有自己那一份函数版本指针与代码，
// 热替换只改全局环境里的名字绑定，不会改动任何在帧的 Comp/Code，
// 这就是“旧调用不会自动变成新代码”的机制所在。
type Frame struct {
	Comp     *Compilation
	Label    string
	FnName   string
	Code     []Instr
	IP       int
	scopes   []*Env
	stack    []Value
	LastStmt StmtID
	LastPos  Position
	CallPos  Position
	CallStmt StmtID
}

func (f *Frame) env() *Env { return f.scopes[len(f.scopes)-1] }

func (f *Frame) push(v Value) { f.stack = append(f.stack, v) }

func (f *Frame) pop() Value {
	n := len(f.stack)
	v := f.stack[n-1]
	f.stack = f.stack[:n-1]
	return v
}

// VM 是可暂停的解释器。
type VM struct {
	Cat        *Catalog
	globals    *Env
	mainCode   []Instr
	mainSource string
	frames     []*Frame
	status     VMStatus
	output     []string
	runErr     *RunError
	bps        map[int64]*Breakpoint
	bpList     []*Breakpoint
	nextBpID   int
	log        []Action
	nextSeq    int
	pauseWhy   string
}

// Breakpoint 绑定 (函数版本, 语句身份)。状态 active 才会命中；
// suspended 表示替换后无法唯一映射，等待用户确认，绝不错位到同行其它语句。
type Breakpoint struct {
	ID      int    `json:"id"`
	FnName  string `json:"fnName"`
	CompID  int    `json:"compId"`
	Version int    `json:"version"`
	Stmt    StmtID `json:"stmt"`
	Path    string `json:"path"`
	Line    int    `json:"line"`
	Kind    string `json:"kind"`
	State   string `json:"state"`
	Note    string `json:"note"`
	// TargetCompID 仅悬置时使用：替换后的新版本，确认后断点绑定到它。
	TargetCompID int       `json:"targetCompId,omitempty"`
	Candidate    []StmtRef `json:"candidates,omitempty"`
}

// StmtRef 是悬置断点可选择的候选语句。
type StmtRef struct {
	Stmt     StmtID `json:"stmt"`
	Path     string `json:"path"`
	Line     int    `json:"line"`
	Kind     string `json:"kind"`
	LineText string `json:"lineText"`
}

func bpKey(compID int, stmt StmtID) int64 {
	return int64(compID)<<40 | int64(stmt)
}

// NewVM 编译初始源码并建立暂停在第一条语句之前的虚拟机。
func NewVM(source string) (*VM, error) {
	cat := NewCatalog()
	prog, comps, err := cat.CompileInitial(source)
	if err != nil {
		return nil, err
	}
	vm := &VM{
		Cat:        cat,
		globals:    newEnv(nil),
		mainSource: source,
		status:     StatusPaused,
		bps:        map[int64]*Breakpoint{},
		nextBpID:   1,
		nextSeq:    1,
	}
	vm.mainCode = compileMain(cat, prog, comps)
	main := &Frame{
		Label:  "主程序",
		FnName: "",
		Code:   vm.mainCode,
		scopes: []*Env{vm.globals},
	}
	vm.frames = []*Frame{main}
	// 主程序首先建立函数闭包，使全局名字可用。
	vm.runBootstrap()
	return vm, nil
}

// runBootstrap 执行主帧里第一条 marker 之前的闭包建立指令。
func (vm *VM) runBootstrap() {
	f := vm.top()
	for f.IP < len(f.Code) && f.Code[f.IP].Op != opMarker {
		vm.exec(f, f.Code[f.IP])
	}
}

func (vm *VM) top() *Frame { return vm.frames[len(vm.frames)-1] }

func (vm *VM) Status() VMStatus { return vm.status }

func (vm *VM) Output() []string {
	out := make([]string, len(vm.output))
	copy(out, vm.output)
	return out
}

func (vm *VM) RuntimeError() *RunError { return vm.runErr }

// ---- 单步 ----

type StepMode string

const (
	StepInto StepMode = "into"
	StepOver StepMode = "over"
	StepOut  StepMode = "out"
	StepRun  StepMode = "run"
)

// Step 从当前暂停点执行，直到下一个语句边界（或断点、程序结束）。
func (vm *VM) Step(mode StepMode) error {
	if vm.status != StatusPaused {
		return fmt.Errorf("虚拟机当前状态 %s 不能单步", vm.status)
	}
	vm.record(Action{Type: "step", Mode: string(mode)})
	vm.status = StatusRunning
	vm.pauseWhy = ""
	startDepth := len(vm.frames)
	returned := false
	for vm.status == StatusRunning {
		f := vm.top()
		if f.IP >= len(f.Code) {
			// 代码末尾：主帧结束程序，函数帧缺省返回 0。
			vm.doReturn(f, intVal(0))
			if vm.status != StatusRunning {
				return nil
			}
			continue
		}
		in := f.Code[f.IP]
		if in.Op == opMarker {
			f.IP++
			if bp := vm.bps[bpKey(vm.frameCompID(f), in.Stmt)]; bp != nil && bp.State == "active" {
				vm.pause(f, in, "breakpoint:"+itoa(bp.ID))
				return nil
			}
			pause := false
			switch mode {
			case StepInto:
				pause = true
			case StepOver:
				pause = len(vm.frames) <= startDepth
			case StepOut:
				pause = returned
			case StepRun:
				pause = false
			}
			if pause {
				vm.pause(f, in, "step:"+string(mode))
				return nil
			}
			continue
		}
		if err := vm.exec(f, in); err != nil {
			vm.status = StatusError
			vm.runErr = err.(*RunError)
			return err
		}
		if len(vm.frames) < startDepth {
			returned = true
			startDepth = len(vm.frames)
		}
	}
	return nil
}

func (vm *VM) pause(f *Frame, in Instr, why string) {
	f.LastStmt = in.Stmt
	f.LastPos = in.Pos
	vm.status = StatusPaused
	vm.pauseWhy = why
}

func (vm *VM) frameCompID(f *Frame) int {
	if f.Comp != nil {
		return f.Comp.ID
	}
	return 0
}

// ---- 指令执行 ----

func (vm *VM) exec(f *Frame, in Instr) error {
	f.IP++
	switch in.Op {
	case opPushInt:
		f.push(intVal(in.Int))
	case opPushClosure:
		comp, ok := vm.Cat.Get(int(in.Int))
		if !ok {
			return vm.fail(f, in, "内部错误：找不到函数版本 %d", in.Int)
		}
		f.push(closureVal(&Closure{Comp: comp, Env: vm.globals}))
	case opPushNestedClosure:
		comp, ok := vm.Cat.Get(int(in.Int))
		if !ok {
			return vm.fail(f, in, "内部错误：找不到嵌套函数版本 %d", in.Int)
		}
		// 捕获当前词法环境，而非全局环境或调用者环境。
		f.push(closureVal(&Closure{Comp: comp, Env: f.env()}))
	case opLoad:
		v, ok := f.env().get(in.Name)
		if !ok {
			return vm.fail(f, in, "未定义的名字 %q", in.Name)
		}
		f.push(v)
	case opDeclareLet:
		v := f.pop()
		f.env().declare(in.Name, v)
	case opEnterScope:
		f.scopes = append(f.scopes, newEnv(f.env()))
	case opExitScope:
		f.scopes = f.scopes[:len(f.scopes)-1]
	case opPop:
		f.pop()
	case opUnary:
		v := f.pop()
		if v.isClosure() {
			return vm.fail(f, in, "一元运算不能作用于闭包")
		}
		switch in.Kind {
		case TMinus:
			if v.Int == minInt64 {
				return vm.fail(f, in, "整数取负溢出有符号 64 位")
			}
			f.push(intVal(-v.Int))
		case TBang:
			if v.Int == 0 {
				f.push(intVal(1))
			} else {
				f.push(intVal(0))
			}
		}
	case opBinary:
		r := f.pop()
		l := f.pop()
		if l.isClosure() || r.isClosure() {
			return vm.failArith(f, in, l, r)
		}
		return vm.execBinary(f, in, l.Int, r.Int)
	case opPrint:
		args := make([]Value, in.Arity)
		for i := in.Arity - 1; i >= 0; i-- {
			args[i] = f.pop()
		}
		text := ""
		for i, a := range args {
			if i > 0 {
				text += " "
			}
			text += a.display()
		}
		vm.output = append(vm.output, text)
		f.push(intVal(0))
	case opCall:
		return vm.execCall(f, in)
	case opReturnVal:
		v := f.pop()
		vm.doReturn(f, v)
	case opReturnNone:
		vm.doReturn(f, intVal(0))
	case opJump:
		f.IP = in.Target
	case opJumpIfFalse:
		v := f.pop()
		if v.isClosure() {
			return vm.fail(f, in, "if 条件必须是整数，不能是闭包")
		}
		if v.Int == 0 {
			f.IP = in.Target
		}
	}
	return nil
}

const minInt64 = -1 << 63

func (vm *VM) execBinary(f *Frame, in Instr, l, r int64) error {
	switch in.Kind {
	case TPlus:
		// 有符号加法：两正相加变负、两负相加变非负即溢出。
		sum := l + r
		if (l > 0 && r > 0 && sum < 0) || (l < 0 && r < 0 && sum >= 0) {
			return vm.fail(f, in, "加法溢出有符号 64 位")
		}
		f.push(intVal(sum))
	case TMinus:
		// 有符号减法：正数减负数变负、负数减正数变非负即溢出。
		diff := l - r
		if (l >= 0 && r < 0 && diff < 0) || (l < 0 && r >= 0 && diff >= 0) {
			return vm.fail(f, in, "减法溢出有符号 64 位")
		}
		f.push(intVal(diff))
	case TStar:
		// 有符号乘法溢出：minInt64 * -1 必然溢出；其余情况先乘再用
		// 除法回算验证（Go 的 int64 乘法只回绕，不抛异常）。
		if l == 0 || r == 0 {
			f.push(intVal(0))
			break
		}
		if (l == minInt64 && r == -1) || (r == minInt64 && l == -1) {
			return vm.fail(f, in, "乘法溢出有符号 64 位")
		}
		prod := l * r
		if prod/r != l {
			return vm.fail(f, in, "乘法溢出有符号 64 位")
		}
		f.push(intVal(prod))
	case TSlash:
		if r == 0 {
			return vm.fail(f, in, "除数为零")
		}
		if l == minInt64 && r == -1 {
			return vm.fail(f, in, "除法溢出有符号 64 位")
		}
		f.push(intVal(l / r))
	case TPercent:
		if r == 0 {
			return vm.fail(f, in, "对零取模")
		}
		if l == minInt64 && r == -1 {
			return vm.fail(f, in, "取模溢出有符号 64 位")
		}
		f.push(intVal(l % r))
	case TLt, TGt, TLe, TGe, TEq, TNe:
		var b bool
		switch in.Kind {
		case TLt:
			b = l < r
		case TGt:
			b = l > r
		case TLe:
			b = l <= r
		case TGe:
			b = l >= r
		case TEq:
			b = l == r
		case TNe:
			b = l != r
		}
		if b {
			f.push(intVal(1))
		} else {
			f.push(intVal(0))
		}
	default:
		return vm.fail(f, in, "未知二元运算")
	}
	return nil
}

func (vm *VM) failArith(f *Frame, in Instr, l, r Value) error {
	if l.isClosure() || r.isClosure() {
		return vm.fail(f, in, "算术/比较运算不能作用于闭包")
	}
	return nil
}

func (vm *VM) execCall(f *Frame, in Instr) error {
	args := make([]Value, in.Arity)
	for i := in.Arity - 1; i >= 0; i-- {
		args[i] = f.pop()
	}
	callee := f.pop()
	if !callee.isClosure() {
		return vm.fail(f, in, "被调用的值不是函数")
	}
	cl := callee.Closure
	if in.Arity != cl.Comp.Arity {
		return vm.fail(f, in, "函数 %s 需要 %d 个参数，实际给了 %d 个", cl.Comp.Label, cl.Comp.Arity, in.Arity)
	}
	// 词法作用域：新环境的父链是闭包捕获的定义环境，不是调用者环境。
	env := newEnv(cl.Env)
	for i, pm := range cl.Comp.Decl.Params {
		env.declare(pm.Name, args[i])
	}
	nf := &Frame{
		Comp:     cl.Comp,
		Label:    cl.Comp.Label,
		FnName:   cl.Comp.FnName,
		Code:     cl.Comp.code,
		scopes:   []*Env{env},
		CallPos:  in.Pos,
		CallStmt: in.Stmt,
	}
	vm.frames = append(vm.frames, nf)
	return nil
}

func (vm *VM) doReturn(f *Frame, v Value) {
	vm.frames = vm.frames[:len(vm.frames)-1]
	if len(vm.frames) == 0 {
		vm.status = StatusTerminated
		return
	}
	vm.top().push(v)
}

func (vm *VM) fail(f *Frame, in Instr, format string, args ...any) *RunError {
	name := f.FnName
	if name == "" {
		name = "主程序"
	}
	return &RunError{Fn: name, Pos: in.Pos, Msg: fmt.Sprintf(format, args...)}
}
