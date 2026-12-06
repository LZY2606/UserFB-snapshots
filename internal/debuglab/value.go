package debuglab

import (
	"fmt"
	"math/big"
	"strings"
)

// Value 是语言运行时的值：
//   - *big.Int  整数（运算后校验 int64 范围）
//   - bool      布尔
//   - *GlobalFn 全局函数名引用（调用时解析到当前最新版本）
//   - *Closure  早先创建的闭包，固定引用创建时的函数版本与捕获环境
//   - *Builtin  内置函数（print）
type Value any

// GlobalFn 是对全局名字的引用；它不绑定版本，
// 每次调用都由会话解析到该名字的当前最新 FunctionVersion。
type GlobalFn struct {
	Name string
}

// Builtin 是解释器提供的内置函数（只有 print）。
type Builtin struct {
	Name string
	Fn   func(args []Value) (Value, error)
}

// Closure 是词法闭包：CodeID 指向 Version.Module 中的某个函数代码，
// Version 是创建它时外层全局函数的不可变版本快照，Env 是创建时的环境链。
type Closure struct {
	CodeID  int
	Name    string
	Version *Version
	Env     *Env
}

// Env 是词法环境链；let/参数只定义在当前环境，查找沿 Parent 向上。
type Env struct {
	Parent *Env
	vars   map[string]Value
}

func NewEnv(parent *Env) *Env {
	return &Env{Parent: parent, vars: make(map[string]Value)}
}

func (e *Env) Define(name string, v Value) {
	e.vars[name] = v
}

func (e *Env) Get(name string) (Value, bool) {
	for cur := e; cur != nil; cur = cur.Parent {
		if v, ok := cur.vars[name]; ok {
			return v, true
		}
	}
	return nil, false
}

// OwnVars 返回当前环境自身的绑定（用于变量面板区分局部/捕获）。
func (e *Env) OwnVars() map[string]Value { return e.vars }

var (
	int64Min = big.NewInt(-9223372036854775808)
	int64Max = big.NewInt(9223372036854775807)
	bigZero  = big.NewInt(0)
	bigOne   = big.NewInt(1)
)

// checkInt64 校验结果是否落在有符号 64 位整数范围内。
func checkInt64(v *big.Int) error {
	if v.Cmp(int64Min) < 0 || v.Cmp(int64Max) > 0 {
		return fmt.Errorf("整数溢出：结果 %s 超出有符号 64 位范围", v.String())
	}
	return nil
}

func asInt(v Value) (*big.Int, error) {
	if i, ok := v.(*big.Int); ok {
		return i, nil
	}
	if b, ok := v.(bool); ok {
		return nil, fmt.Errorf("类型错误：布尔值 %t 不能参与整数运算", b)
	}
	return nil, fmt.Errorf("类型错误：需要整数，实际是 %s", describeType(v))
}

func truthy(v Value) (bool, error) {
	switch x := v.(type) {
	case *big.Int:
		return x.Sign() != 0, nil
	case bool:
		return x, nil
	default:
		return false, fmt.Errorf("条件必须是整数或布尔，实际是 %s", describeType(v))
	}
}

func describeType(v Value) string {
	switch v.(type) {
	case *big.Int:
		return "整数"
	case bool:
		return "布尔"
	case *GlobalFn:
		return "全局函数"
	case *Closure:
		return "闭包"
	case *Builtin:
		return "内置函数"
	case nil:
		return "空值"
	default:
		return fmt.Sprintf("%T", v)
	}
}

// formatValue 用于 print 输出与变量面板的纯文本值。
func formatValue(v Value) string {
	switch x := v.(type) {
	case *big.Int:
		return x.String()
	case bool:
		if x {
			return "true"
		}
		return "false"
	case *GlobalFn:
		return fmt.Sprintf("fn %s", x.Name)
	case *Closure:
		return fmt.Sprintf("fn %s@%s", x.Name, x.Version.ID)
	case *Builtin:
		return "builtin " + x.Name
	case nil:
		return "<nil>"
	default:
		return fmt.Sprintf("%v", v)
	}
}

// formatPrintArgs 把 print 的多个参数用空格连接（类似 Println 的可读输出）。
func formatPrintArgs(args []Value) string {
	parts := make([]string, len(args))
	for i, a := range args {
		parts[i] = formatValue(a)
	}
	return strings.Join(parts, " ")
}

// int64FromBig 把字面量/运算结果安全转为 int64（调用前应已 checkInt64）。
func int64FromBig(v *big.Int) int64 { return v.Int64() }
