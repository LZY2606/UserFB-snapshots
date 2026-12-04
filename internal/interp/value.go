package interp

import "fmt"

// Value 是运行时值：要么是 64 位整数，要么是闭包。
// 闭包持有创建时的函数版本指针与捕获环境，之后全局替换函数
// 不会影响已经存在的闭包。
type Value struct {
	Int     int64
	Closure *Closure
}

func intVal(i int64) Value { return Value{Int: i} }

func closureVal(c *Closure) Value { return Value{Closure: c} }

func (v Value) isClosure() bool { return v.Closure != nil }

func (v Value) display() string {
	if v.Closure != nil {
		return fmt.Sprintf("<闭包 %s>", v.Closure.Comp.Label)
	}
	return fmt.Sprintf("%d", v.Int)
}

// Closure 把函数版本和定义时刻的词法环境绑定在一起。
type Closure struct {
	Comp *Compilation
	Env  *Env
}
