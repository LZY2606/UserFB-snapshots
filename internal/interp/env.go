package interp

// Env 是词法环境链。变量解析沿父链向上查找；闭包捕获的是 Env 指针，
// 因此闭包永远读得到定义时刻的绑定，且 let 绑定不可变，无需共享可变状态。
type Env struct {
	parent *Env
	vars   map[string]Value
}

func newEnv(parent *Env) *Env {
	return &Env{parent: parent, vars: map[string]Value{}}
}

func (e *Env) declare(name string, v Value) {
	e.vars[name] = v
}

func (e *Env) get(name string) (Value, bool) {
	for cur := e; cur != nil; cur = cur.parent {
		if v, ok := cur.vars[name]; ok {
			return v, true
		}
	}
	return Value{}, false
}

// ownNames 返回本层（不含父链）声明的变量名，按名字排序便于稳定展示。
func (e *Env) ownNames() []string {
	out := make([]string, 0, len(e.vars))
	for name := range e.vars {
		out = append(out, name)
	}
	sortStrings(out)
	return out
}

func sortStrings(s []string) {
	for i := 1; i < len(s); i++ {
		for j := i; j > 0 && s[j-1] > s[j]; j-- {
			s[j-1], s[j] = s[j], s[j-1]
		}
	}
}
