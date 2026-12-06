package debuglab

import (
	"fmt"
	"math/big"
	"sort"
	"strings"
)

// Op 是小型栈式字节码的操作码。
type Op byte

const (
	OpMark Op = iota // 语句边界标记，携带 StmtInfo；VM 在此处理暂停/断点
	OpPushInt
	OpPushBool
	OpLoad // 按名字沿环境链查找
	OpLet  // 弹出值并在当前环境定义
	OpPop
	OpNeg
	OpNot
	OpAdd
	OpSub
	OpMul
	OpDiv
	OpMod
	OpEq
	OpNe
	OpLt
	OpLe
	OpGt
	OpGe
	OpJump        // 无条件跳转，Addr 为目标指令下标
	OpJumpIfFalse // 弹出条件，为假则跳转
	OpCall        // Arg=参数个数
	OpMakeClosure // Arg=嵌套函数代码 ID
	OpEnterBlock  // 进入块作用域（新建子环境）
	OpLeaveBlock  // 离开块作用域（恢复父环境）
	OpRet
	OpHalt
)

// Instr 一条字节码指令。
type Instr struct {
	Op   Op
	Int  *big.Int
	Bool bool
	Name string
	Addr int
	Arg  int
	Mark *StmtInfo
}

// StmtInfo 是语句的稳定身份信息：
// UID 是本次解析内的唯一编号；Key 是相对版本根的结构路径；
// Shape 是忽略字面量取值的结构签名，用于替换后的断点唯一映射。
type StmtInfo struct {
	UID     int
	Key     string
	Shape   string
	Line    int
	EndLine int
	Stmt    Stmt
}

// Code 一个函数（或主程序）的字节码。
type Code struct {
	ID     int // FnDecl.UID；主程序为 0
	Name   string
	Params []string
	Instrs []Instr
}

// Module 一个函数版本编译出的全部代码：根代码 + 嵌套函数代码，
// 以及该版本内所有语句的身份目录。
type Module struct {
	Root  *Code
	Codes map[int]*Code
	Stmts map[int]*StmtInfo
	ByKey map[string]*StmtInfo
}

// Version 是某个全局函数（或主程序）的一个不可变代码版本快照。
// 栈帧一旦进入就持有具体 Version 指针，替换不会改变它。
type Version struct {
	Name    string   // 全局函数名；主程序为 "$main"
	Ordinal int      // 从 1 开始
	ID      string   // 例如 fact#v2
	Source  string   // 该版本对应的精确源码文本（函数切片或整份程序）
	RootFn  *FnDecl  // 函数版本的根声明；主程序为 nil
	Program *Program // 主程序版本的解析结果；函数版本为 nil
	Mod     *Module
}

type compiler struct {
	mod  *Module
	code *Code
}

// CompileProgram 编译主程序体（顶层 fn 已在 Session 中单独建版本）。
func CompileProgram(prog *Program) *Module {
	mod := &Module{
		Codes: map[int]*Code{},
		Stmts: map[int]*StmtInfo{},
		ByKey: map[string]*StmtInfo{},
	}
	root := &Code{ID: 0, Name: "$main"}
	c := &compiler{mod: mod, code: root}
	c.compileStmtList(prog.Body, "body")
	c.emit(Instr{Op: OpHalt})
	mod.Root = root
	return mod
}

// CompileFn 编译一个函数声明版本（含其嵌套函数）。
func CompileFn(fn *FnDecl) *Module {
	mod := &Module{
		Codes: map[int]*Code{},
		Stmts: map[int]*StmtInfo{},
		ByKey: map[string]*StmtInfo{},
	}
	root := &Code{ID: fn.UID, Name: fn.Name, Params: fn.Params}
	mod.Codes[fn.UID] = root
	c := &compiler{mod: mod, code: root}
	c.compileStmtList(fn.Body.Stmts, "body")
	// 隐式返回 0，保证每条代码路径都有返回值。
	c.emit(Instr{Op: OpPushInt, Int: bigNewInt(0)})
	c.emit(Instr{Op: OpRet})
	mod.Root = root
	return mod
}

func bigNewInt(n int64) *big.Int { return big.NewInt(n) }

func (c *compiler) emit(in Instr) int {
	c.code.Instrs = append(c.code.Instrs, in)
	return len(c.code.Instrs) - 1
}

// register 登记语句身份并发出 MARK。
func (c *compiler) register(st Stmt, key string) *StmtInfo {
	info := &StmtInfo{
		UID:     st.StmtUID(),
		Key:     key,
		Shape:   stmtShape(st),
		Line:    st.NodePos().Line,
		EndLine: st.EndPos().Line,
		Stmt:    st,
	}
	c.mod.Stmts[info.UID] = info
	c.mod.ByKey[key] = info
	c.emit(Instr{Op: OpMark, Mark: info})
	return info
}

func (c *compiler) compileStmtList(stmts []Stmt, prefix string) {
	for i, st := range stmts {
		key := fmt.Sprintf("%s[%d]", prefix, i)
		c.compileStmt(st, key)
	}
}

func (c *compiler) compileStmt(st Stmt, key string) {
	switch s := st.(type) {
	case *LetStmt:
		c.register(s, key)
		c.compileExpr(s.Val)
		c.emit(Instr{Op: OpLet, Name: s.Name})

	case *ReturnStmt:
		c.register(s, key)
		if s.Value != nil {
			c.compileExpr(s.Value)
		} else {
			c.emit(Instr{Op: OpPushInt, Int: bigNewInt(0)})
		}
		c.emit(Instr{Op: OpRet})

	case *ExprStmt:
		c.register(s, key)
		c.compileExpr(s.X)
		c.emit(Instr{Op: OpPop})

	case *FnStmt:
		c.register(s, key)
		fn := s.Fn
		child := &Code{ID: fn.UID, Name: fn.Name, Params: fn.Params}
		c.mod.Codes[fn.UID] = child
		cc := &compiler{mod: c.mod, code: child}
		cc.compileStmtList(fn.Body.Stmts, key+".body")
		child.Instrs = append(child.Instrs,
			Instr{Op: OpPushInt, Int: bigNewInt(0)},
			Instr{Op: OpRet},
		)
		c.emit(Instr{Op: OpMakeClosure, Arg: fn.UID})
		c.emit(Instr{Op: OpLet, Name: fn.Name})

	case *IfStmt:
		c.register(s, key)
		c.compileExpr(s.Cond)
		jumpElse := c.emit(Instr{Op: OpJumpIfFalse, Addr: -1})
		// then 块：进入块作用域
		c.emit(Instr{Op: OpEnterBlock})
		c.compileStmtList(s.Then.Stmts, key+".then")
		c.emit(Instr{Op: OpLeaveBlock})
		jumpEnd := c.emit(Instr{Op: OpJump, Addr: -1})
		elseIdx := len(c.code.Instrs)
		c.code.Instrs[jumpElse].Addr = elseIdx
		if s.Else != nil {
			c.emit(Instr{Op: OpEnterBlock})
			c.compileStmtList(s.Else.Stmts, key+".else")
			c.emit(Instr{Op: OpLeaveBlock})
		}
		endIdx := len(c.code.Instrs)
		c.code.Instrs[jumpEnd].Addr = endIdx

	default:
		// 未知语句类型：发出一个标记但不生成代码，避免编译器崩溃。
		c.register(st, key)
	}
}

func (c *compiler) compileExpr(e Expr) {
	switch x := e.(type) {
	case *IntLit:
		c.emit(Instr{Op: OpPushInt, Int: new(big.Int).Set(x.Val)})
	case *BoolLit:
		c.emit(Instr{Op: OpPushBool, Bool: x.Value})
	case *Ident:
		c.emit(Instr{Op: OpLoad, Name: x.Name})
	case *UnaryExpr:
		c.compileExpr(x.X)
		if x.Op == "-" {
			c.emit(Instr{Op: OpNeg})
		} else {
			c.emit(Instr{Op: OpNot})
		}
	case *BinaryExpr:
		switch x.Op {
		case "&&":
			// compile L; JUMP_IF_FALSE 会弹出 L 并在假时跳到 false 分支
			c.compileExpr(x.L)
			jf := c.emit(Instr{Op: OpJumpIfFalse, Addr: -1})
			c.compileExpr(x.R) // 左真：结果即右值
			jend := c.emit(Instr{Op: OpJump, Addr: -1})
			falseIdx := len(c.code.Instrs)
			c.code.Instrs[jf].Addr = falseIdx
			c.emit(Instr{Op: OpPushBool, Bool: false})
			endIdx := len(c.code.Instrs)
			c.code.Instrs[jend].Addr = endIdx
		case "||":
			// compile L; 左假时跳到右值；左真时压入 true
			c.compileExpr(x.L)
			jf := c.emit(Instr{Op: OpJumpIfFalse, Addr: -1})
			c.emit(Instr{Op: OpPushBool, Bool: true})
			jend := c.emit(Instr{Op: OpJump, Addr: -1})
			nextIdx := len(c.code.Instrs)
			c.code.Instrs[jf].Addr = nextIdx
			c.compileExpr(x.R)
			endIdx := len(c.code.Instrs)
			c.code.Instrs[jend].Addr = endIdx
		default:
			c.compileExpr(x.L)
			c.compileExpr(x.R)
			switch x.Op {
			case "+":
				c.emit(Instr{Op: OpAdd})
			case "-":
				c.emit(Instr{Op: OpSub})
			case "*":
				c.emit(Instr{Op: OpMul})
			case "/":
				c.emit(Instr{Op: OpDiv})
			case "%":
				c.emit(Instr{Op: OpMod})
			case "==":
				c.emit(Instr{Op: OpEq})
			case "!=":
				c.emit(Instr{Op: OpNe})
			case "<":
				c.emit(Instr{Op: OpLt})
			case "<=":
				c.emit(Instr{Op: OpLe})
			case ">":
				c.emit(Instr{Op: OpGt})
			case ">=":
				c.emit(Instr{Op: OpGe})
			}
		}
	case *CallExpr:
		c.compileExpr(x.Callee)
		for _, a := range x.Args {
			c.compileExpr(a)
		}
		c.emit(Instr{Op: OpCall, Arg: len(x.Args)})
	}
}

// ---------- 结构签名：断点跨版本映射的依据 ----------

func exprShape(e Expr) string {
	switch x := e.(type) {
	case *IntLit:
		return "int"
	case *BoolLit:
		return "bool"
	case *Ident:
		return "id:" + x.Name
	case *UnaryExpr:
		return "unary(" + x.Op + "," + exprShape(x.X) + ")"
	case *BinaryExpr:
		return "bin(" + x.Op + "," + exprShape(x.L) + "," + exprShape(x.R) + ")"
	case *CallExpr:
		parts := make([]string, 0, len(x.Args))
		for _, a := range x.Args {
			parts = append(parts, exprShape(a))
		}
		return "call(" + exprShape(x.Callee) + ",[" + strings.Join(parts, ";") + "])"
	}
	return "?"
}

func stmtShape(s Stmt) string {
	switch x := s.(type) {
	case *LetStmt:
		return "let(" + x.Name + "," + exprShape(x.Val) + ")"
	case *ReturnStmt:
		if x.Value == nil {
			return "return()"
		}
		return "return(" + exprShape(x.Value) + ")"
	case *IfStmt:
		return "if(" + exprShape(x.Cond) + ",then" + itoa(len(x.Then.Stmts)) +
			",else" + itoa(elseLen(x.Else)) + ")"
	case *ExprStmt:
		return "expr(" + exprShape(x.X) + ")"
	case *FnStmt:
		return "fn(" + x.Fn.Name + ",params[" + strings.Join(x.Fn.Params, ",") + "])"
	}
	return "stmt"
}

func elseLen(b *Block) int {
	if b == nil {
		return 0
	}
	return len(b.Stmts)
}

func itoa(n int) string { return fmt.Sprintf("%d", n) }

// findStmtAtLine 在版本语句目录中找到点击行对应的语句。
// 优先起始行精确匹配；否则取行区间包含点击行的最深语句。
func findStmtAtLine(v *Version, line int) *StmtInfo {
	var exact []*StmtInfo
	var containing []*StmtInfo
	for _, info := range v.Mod.Stmts {
		if info.Line == line {
			exact = append(exact, info)
		}
		if line >= info.Line && line <= info.EndLine {
			containing = append(containing, info)
		}
	}
	pickDeepest := func(list []*StmtInfo) *StmtInfo {
		if len(list) == 0 {
			return nil
		}
		sort.Slice(list, func(i, j int) bool {
			di := strings.Count(list[i].Key, "[")
			dj := strings.Count(list[j].Key, "[")
			if di != dj {
				return di > dj
			}
			return list[i].UID > list[j].UID
		})
		return list[0]
	}
	if p := pickDeepest(exact); p != nil {
		return p
	}
	return pickDeepest(containing)
}

// mapBreakpoint 尝试把旧版本上的断点身份映射到新版本。
// 返回 (新语句信息, 策略)；无法唯一映射时返回 nil 与原因。
func mapBreakpoint(bp *Breakpoint, oldV, newV *Version) (*StmtInfo, string, string) {
	oldInfo := oldV.Mod.Stmts[bp.StmtUID]
	if oldInfo == nil {
		// 旧身份在旧目录中都找不到（不应发生），退化为形状匹配。
		oldInfo = &StmtInfo{Key: bp.Key, Shape: bp.Shape, Line: bp.Line}
	}
	// 第一级：结构路径与签名都相同 —— 路径在版本内唯一，必然唯一。
	if target := newV.Mod.ByKey[oldInfo.Key]; target != nil && target.Shape == oldInfo.Shape {
		return target, "path-shape", ""
	}
	// 第二级：全版本中签名相同的语句恰好只有一个。
	var sameShape []*StmtInfo
	for _, info := range newV.Mod.Stmts {
		if info.Shape == oldInfo.Shape {
			sameShape = append(sameShape, info)
		}
	}
	if len(sameShape) == 1 {
		return sameShape[0], "shape-unique", ""
	}
	if len(sameShape) == 0 {
		return nil, "", "new-version 中找不到相同结构的语句（语句已删除或结构改变）"
	}
	return nil, "", fmt.Sprintf("新源码中有 %d 条同结构语句，无法唯一映射", len(sameShape))
}
