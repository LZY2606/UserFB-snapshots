package debuglab

import (
	"fmt"
	"math/big"
)

// StepMode 单步模式。
type StepMode string

const (
	StepInto     StepMode = "into"
	StepOver     StepMode = "over"
	StepOut      StepMode = "out"
	StepContinue StepMode = "continue"
)

// PauseReason 暂停原因。
const (
	PauseStart      = "start"
	PauseStep       = "step"
	PauseBreakpoint = "breakpoint"
	PauseError      = "error"
)

// RunError 是被解释程序的运行时错误（如除零、整数溢出、调用非函数）。
type RunError struct {
	Msg  string
	Line int
}

func (e *RunError) Error() string {
	if e.Line > 0 {
		return fmt.Sprintf("运行时错误（第 %d 行）：%s", e.Line, e.Msg)
	}
	return "运行时错误：" + e.Msg
}

// Frame 是一个活动栈帧。Version 是进入该调用时解析到的不可变代码版本，
// 之后热替换不会影响本帧；Code 是该版本模块中的具体函数代码。
type Frame struct {
	ID          int
	DisplayName string // 源码中的函数名（主程序为 main）
	Version     *Version
	Code        *Code
	Env         *Env
	Stack       []Value
	PC          int
	Cur         *StmtInfo // 当前正在执行的语句边界
	IsMain      bool
	Params      []string
	Args        []Value
}

// StepCtl 描述本次运行的单步语义。
type StepCtl struct {
	Mode        StepMode
	OriginFrame int  // 发起单步时的帧
	AfterReturn bool // 发起帧已返回，等待调用者的下一个语句边界
}

// PauseInfo 一次暂停的定位信息。
type PauseInfo struct {
	Reason  string `json:"reason"`
	BPID    string `json:"bpId,omitempty"`
	FrameID int    `json:"frameId"`
}

// Machine 是字节码虚拟机；一个 Session 持有一台。
type Machine struct {
	Sess   *Session
	Frames []*Frame
	Output *[]string

	Step  *StepCtl
	Pause *PauseInfo
	Err   *RunError
	Done  bool

	nextFrameID int
}

func (m *Machine) top() *Frame {
	if len(m.Frames) == 0 {
		return nil
	}
	return m.Frames[len(m.Frames)-1]
}

func (m *Machine) pushFrame(f *Frame) {
	m.nextFrameID++
	f.ID = m.nextFrameID
	m.Frames = append(m.Frames, f)
}

// Run 从当前 PC 执行，直到语句边界暂停、断点命中、程序结束或运行时错误。
// mode 为空表示继续（只在断点处停）。
func (m *Machine) Run(mode StepMode) *PauseInfo {
	if mode != "" {
		origin := 0
		if f := m.top(); f != nil {
			origin = f.ID
		}
		m.Step = &StepCtl{Mode: mode, OriginFrame: origin}
	} else {
		m.Step = nil
	}
	m.Done = false
	m.Err = nil

	for {
		f := m.top()
		if f == nil {
			m.Done = true
			return nil
		}
		if f.PC >= len(f.Code.Instrs) {
			// 理论上每个代码都以 Ret/Halt 收尾；兜底返回 0。
			m.returnValue(f, bigNewInt(0))
			continue
		}
		ins := f.Code.Instrs[f.PC]
		f.PC++

		switch ins.Op {
		case OpMark:
			f.Cur = ins.Mark
			if pi := m.atMark(f, ins.Mark); pi != nil {
				m.Pause = pi
				return pi
			}

		case OpPushInt:
			f.Stack = append(f.Stack, new(big.Int).Set(ins.Int))
		case OpPushBool:
			f.Stack = append(f.Stack, ins.Bool)
		case OpLoad:
			v, ok := f.Env.Get(ins.Name)
			if !ok {
				m.failf(f, "未定义的名字 %q", ins.Name)
				return nil
			}
			f.Stack = append(f.Stack, v)
		case OpLet:
			v := m.pop(f)
			f.Env.Define(ins.Name, v)
		case OpPop:
			m.pop(f)

		case OpNeg:
			x := m.pop(f)
			i, err := asInt(x)
			if err != nil {
				m.fail(f, err)
				return nil
			}
			r := new(big.Int).Neg(i)
			if err := checkInt64(r); err != nil {
				m.fail(f, err)
				return nil
			}
			f.Stack = append(f.Stack, r)
		case OpNot:
			x := m.pop(f)
			b, err := truthy(x)
			if err != nil {
				m.fail(f, err)
				return nil
			}
			f.Stack = append(f.Stack, !b)

		case OpAdd, OpSub, OpMul, OpDiv, OpMod:
			if !m.execArith(f, ins.Op) {
				return nil
			}
		case OpEq, OpNe, OpLt, OpLe, OpGt, OpGe:
			if !m.execCompare(f, ins.Op) {
				return nil
			}

		case OpJump:
			f.PC = ins.Addr
		case OpJumpIfFalse:
			v := m.pop(f)
			b, err := truthy(v)
			if err != nil {
				m.fail(f, err)
				return nil
			}
			if !b {
				f.PC = ins.Addr
			}

		case OpEnterBlock:
			f.Env = NewEnv(f.Env)
		case OpLeaveBlock:
			if f.Env.Parent != nil {
				f.Env = f.Env.Parent
			}

		case OpMakeClosure:
			// 嵌套函数：闭包固定引用当前帧正在执行的版本快照与当前环境。
			code := f.Version.Mod.Codes[ins.Arg]
			if code == nil {
				m.failf(f, "内部错误：找不到嵌套函数代码 %d", ins.Arg)
				return nil
			}
			fnName := code.Name
			f.Stack = append(f.Stack, &Closure{
				CodeID:  ins.Arg,
				Name:    fnName,
				Version: f.Version,
				Env:     f.Env,
			})

		case OpCall:
			if !m.execCall(f, ins.Arg) {
				return nil
			}

		case OpRet:
			v := m.pop(f)
			m.returnValue(f, v)

		case OpHalt:
			m.Done = true
			return nil
		}
	}
}

func (m *Machine) atMark(f *Frame, info *StmtInfo) *PauseInfo {
	// 1) 断点优先：断点绑定“具体版本 + 语句 UID”，旧版本断点只在旧帧命中。
	if bp := m.Sess.findHitBP(f.Version.ID, info.UID); bp != nil {
		m.Step = nil
		return &PauseInfo{Reason: PauseBreakpoint, BPID: bp.ID, FrameID: f.ID}
	}
	// 2) 单步语义。
	c := m.Step
	if c == nil {
		return nil
	}
	switch c.Mode {
	case StepInto:
		return &PauseInfo{Reason: PauseStep, FrameID: f.ID}
	case StepOver:
		if c.AfterReturn || f.ID == c.OriginFrame {
			return &PauseInfo{Reason: PauseStep, FrameID: f.ID}
		}
	case StepOut:
		if c.AfterReturn {
			return &PauseInfo{Reason: PauseStep, FrameID: f.ID}
		}
	}
	return nil
}

func (m *Machine) pop(f *Frame) Value {
	n := len(f.Stack)
	v := f.Stack[n-1]
	f.Stack = f.Stack[:n-1]
	return v
}

func (m *Machine) fail(f *Frame, err error) {
	line := 0
	if f != nil && f.Cur != nil {
		line = f.Cur.Line
	}
	m.Err = &RunError{Msg: err.Error(), Line: line}
}

func (m *Machine) failf(f *Frame, format string, args ...any) {
	m.fail(f, fmt.Errorf(format, args...))
}

func (m *Machine) execArith(f *Frame, op Op) bool {
	rb := m.pop(f)
	lb := m.pop(f)
	r, err := asInt(rb)
	if err != nil {
		m.fail(f, err)
		return false
	}
	l, err := asInt(lb)
	if err != nil {
		m.fail(f, err)
		return false
	}
	var res *big.Int
	switch op {
	case OpAdd:
		res = new(big.Int).Add(l, r)
	case OpSub:
		res = new(big.Int).Sub(l, r)
	case OpMul:
		res = new(big.Int).Mul(l, r)
	case OpDiv:
		if r.Sign() == 0 {
			m.failf(f, "整数除以零")
			return false
		}
		// Go 语义：整数除法向零截断；MinInt64 / -1 溢出。
		if l.Cmp(int64Min) == 0 && r.Cmp(bigNewInt(-1)) == 0 {
			m.failf(f, "整数溢出：%s / -1 超出有符号 64 位范围", l.String())
			return false
		}
		res = new(big.Int).Quo(l, r)
	case OpMod:
		if r.Sign() == 0 {
			m.failf(f, "整数取模除以零")
			return false
		}
		res = new(big.Int).Rem(l, r) // 余数符号跟随被除数，与 Go % 一致
	}
	if err := checkInt64(res); err != nil {
		m.fail(f, err)
		return false
	}
	f.Stack = append(f.Stack, res)
	return true
}

func (m *Machine) execCompare(f *Frame, op Op) bool {
	rb := m.pop(f)
	lb := m.pop(f)
	// 相等比较允许任意同类型值（函数、布尔、整数）。
	if op == OpEq || op == OpNe {
		eq := valuesEqual(lb, rb)
		if op == OpNe {
			eq = !eq
		}
		f.Stack = append(f.Stack, eq)
		return true
	}
	l, err := asInt(lb)
	if err != nil {
		m.fail(f, err)
		return false
	}
	r, err := asInt(rb)
	if err != nil {
		m.fail(f, err)
		return false
	}
	cmp := l.Cmp(r)
	var b bool
	switch op {
	case OpLt:
		b = cmp < 0
	case OpLe:
		b = cmp <= 0
	case OpGt:
		b = cmp > 0
	case OpGe:
		b = cmp >= 0
	}
	f.Stack = append(f.Stack, b)
	return true
}

func valuesEqual(a, b Value) bool {
	switch x := a.(type) {
	case *big.Int:
		y, ok := b.(*big.Int)
		return ok && x.Cmp(y) == 0
	case bool:
		y, ok := b.(bool)
		return ok && x == y
	case *GlobalFn:
		y, ok := b.(*GlobalFn)
		return ok && x.Name == y.Name
	case *Closure:
		y, ok := b.(*Closure)
		return ok && x == y // 闭包按身份比较
	default:
		return fmt.Sprintf("%v", a) == fmt.Sprintf("%v", b)
	}
}

// execCall 完成调用约定：栈上自底向上为 callee、arg0..argN-1。
func (m *Machine) execCall(f *Frame, argc int) bool {
	args := make([]Value, argc)
	for i := argc - 1; i >= 0; i-- {
		args[i] = m.pop(f)
	}
	callee := m.pop(f)

	switch c := callee.(type) {
	case *GlobalFn:
		ver := m.Sess.CurrentVersion(c.Name)
		if ver == nil {
			m.failf(f, "调用了未定义的全局函数 %q", c.Name)
			return false
		}
		code := ver.Mod.Root
		nf := &Frame{
			DisplayName: c.Name,
			Version:     ver,
			Code:        code,
			Env:         NewEnv(m.Sess.GlobalEnv),
			Params:      code.Params,
			Args:        args,
		}
		m.bindParams(nf, args)
		m.pushFrame(nf)
		return true

	case *Closure:
		code := c.Version.Mod.Codes[c.CodeID]
		if code == nil {
			// 兜底：CodeID 可能等于根代码 ID。
			code = c.Version.Mod.Root
		}
		nf := &Frame{
			DisplayName: c.Name,
			Version:     c.Version, // 闭包固定使用创建时版本
			Code:        code,
			Env:         NewEnv(c.Env),
			Params:      code.Params,
			Args:        args,
		}
		m.bindParams(nf, args)
		m.pushFrame(nf)
		return true

	case *Builtin:
		if c.Name == "print" {
			line := formatPrintArgs(args)
			*m.Output = append(*m.Output, line)
			f.Stack = append(f.Stack, bigNewInt(0))
			return true
		}
		if c.Fn != nil {
			v, err := c.Fn(args)
			if err != nil {
				m.fail(f, err)
				return false
			}
			f.Stack = append(f.Stack, v)
			return true
		}
		m.failf(f, "未知内置函数 %q", c.Name)
		return false

	default:
		m.failf(f, "不能调用 %s", describeType(callee))
		return false
	}
}

func (m *Machine) bindParams(f *Frame, args []Value) {
	for i, p := range f.Params {
		var v Value = bigNewInt(0)
		if i < len(args) {
			v = args[i]
		}
		f.Env.Define(p, v)
	}
}

// returnValue 弹出当前帧并把返回值压回调用者栈；处理单步“步出/步过”的帧退出。
func (m *Machine) returnValue(f *Frame, v Value) {
	// f 必须是栈顶。
	if len(m.Frames) > 0 && m.Frames[len(m.Frames)-1] == f {
		m.Frames = m.Frames[:len(m.Frames)-1]
	}
	if f.IsMain || len(m.Frames) == 0 {
		m.Done = true
		return
	}
	caller := m.top()
	caller.Stack = append(caller.Stack, v)

	if c := m.Step; c != nil && !c.AfterReturn && f.ID == c.OriginFrame {
		// 发起步过/步出的帧已经退出：在下一个调用者语句边界暂停。
		c.AfterReturn = true
	}
}
