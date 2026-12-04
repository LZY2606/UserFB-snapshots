package interp

// 字节码编译：每个函数版本编译成一段微指令。表达式求值也是微指令，
// 但“暂停/热替换”只发生在语句边界标记 opMarker 上——一条表达式
// 一旦开始就原子执行完，符合“不在表达式执行中途改代码”的约定。

type Op int

const (
	opPushInt Op = iota
	opPushClosure
	opPushNestedClosure
	opLoad
	opDeclareLet
	opUnary
	opBinary
	opPrint
	opCall
	opReturnVal
	opReturnNone
	opJump
	opJumpIfFalse
	opEnterScope
	opExitScope
	opPop
	opMarker
)

// Instr 是一条微指令。Stmt 为所属语句的身份（0 表示不属于任何语句），
// Pos 用于运行期错误定位。
type Instr struct {
	Op     Op
	Stmt   StmtID
	Pos    Position
	Int    int64
	Name   string
	Target int
	Arity  int
	Kind   TokenKind
}

type compiler struct {
	code     []Instr
	cat      *Catalog
	label    string
	children map[StmtID]*Compilation
}

// CompileBody 编译一个函数版本的函数体。
func compileBody(cat *Catalog, fn *FnDecl, label string, children map[StmtID]*Compilation) []Instr {
	c := &compiler{cat: cat, label: label, children: children}
	c.compileBlock(fn.Body)
	c.emit(Instr{Op: opReturnNone, Pos: fn.Body.EndPos})
	return c.code
}

// CompileMain 编译启动帧：先建立全部函数闭包（fn 声明提升），
// 再按源码顺序执行顶层 let 与表达式语句。
func compileMain(cat *Catalog, prog *Program, comps []*Compilation) []Instr {
	c := &compiler{cat: cat}
	for _, comp := range comps {
		c.emit(Instr{Op: opPushClosure, Pos: comp.Decl.Pos, Int: int64(comp.ID)})
		c.emit(Instr{Op: opDeclareLet, Pos: comp.Decl.Pos, Name: comp.FnName})
	}
	for _, item := range prog.Items {
		if let, ok := item.(*LetDecl); ok {
			c.emit(Instr{Op: opMarker, Stmt: let.ID, Pos: let.Pos})
			c.compileExpr(let.Init)
			c.emit(Instr{Op: opDeclareLet, Pos: let.Pos, Name: let.Name})
		}
	}
	for _, item := range prog.Items {
		if es, ok := item.(*ExprStmt); ok {
			c.emit(Instr{Op: opMarker, Stmt: es.ID, Pos: es.Pos})
			c.compileExpr(es.Expr)
			c.emit(Instr{Op: opPop, Pos: es.Pos})
		}
	}
	return c.code
}

func (c *compiler) emit(i Instr) {
	c.code = append(c.code, i)
}

func (c *compiler) here() int { return len(c.code) }

func (c *compiler) compileBlock(b *Block) {
	for _, s := range b.Stmts {
		c.compileStmt(s)
	}
}

func (c *compiler) compileStmt(s Stmt) {
	switch t := s.(type) {
	case *FnDecl:
		// 嵌套函数：在当前环境中建立闭包，捕获当前词法环境。
		c.emit(Instr{Op: opMarker, Stmt: t.ID, Pos: t.Pos})
		child := c.children[t.ID]
		c.emit(Instr{Op: opPushNestedClosure, Pos: t.Pos, Int: int64(child.ID)})
		c.emit(Instr{Op: opDeclareLet, Pos: t.Pos, Name: t.Name})
	case *LetDecl:
		c.emit(Instr{Op: opMarker, Stmt: t.ID, Pos: t.Pos})
		c.compileExpr(t.Init)
		c.emit(Instr{Op: opDeclareLet, Pos: t.Pos, Name: t.Name})
	case *ExprStmt:
		c.emit(Instr{Op: opMarker, Stmt: t.ID, Pos: t.Pos})
		c.compileExpr(t.Expr)
		c.emit(Instr{Op: opPop, Pos: t.Pos})
	case *ReturnStmt:
		c.emit(Instr{Op: opMarker, Stmt: t.ID, Pos: t.Pos})
		if t.Expr == nil {
			c.emit(Instr{Op: opReturnNone, Pos: t.Pos})
		} else {
			c.compileExpr(t.Expr)
			c.emit(Instr{Op: opReturnVal, Pos: t.Pos})
		}
	case *IfStmt:
		c.emit(Instr{Op: opMarker, Stmt: t.ID, Pos: t.Pos})
		c.compileExpr(t.Cond)
		jumpFalse := c.emitPlaceholder(opJumpIfFalse, t.Pos)
		c.compileBlock(t.Then)
		jumpEnd := c.emitPlaceholder(opJump, t.Pos)
		falseTarget := c.here()
		switch e := t.Else.(type) {
		case *Block:
			c.compileBlock(e)
		case *IfStmt:
			c.compileStmt(e)
		}
		endTarget := c.here()
		c.patch(jumpFalse, falseTarget)
		c.patch(jumpEnd, endTarget)
	case *BlockStmt:
		c.emit(Instr{Op: opMarker, Stmt: t.ID, Pos: t.Pos})
		c.emit(Instr{Op: opEnterScope, Pos: t.Pos})
		c.compileBlock(t.Block)
		c.emit(Instr{Op: opExitScope, Pos: t.Block.EndPos})
	}
}

func (c *compiler) emitPlaceholder(op Op, pos Position) int {
	idx := c.here()
	c.emit(Instr{Op: op, Pos: pos, Target: -1})
	return idx
}

func (c *compiler) patch(idx, target int) {
	c.code[idx].Target = target
}

func (c *compiler) compileExpr(e Expr) {
	switch t := e.(type) {
	case *IntLit:
		c.emit(Instr{Op: opPushInt, Pos: t.Pos, Int: t.Value})
	case *IdentExpr:
		c.emit(Instr{Op: opLoad, Pos: t.Pos, Name: t.Name})
	case *UnaryExpr:
		c.compileExpr(t.Expr)
		c.emit(Instr{Op: opUnary, Pos: t.Pos, Kind: t.Op})
	case *BinaryExpr:
		c.compileExpr(t.Left)
		c.compileExpr(t.Right)
		c.emit(Instr{Op: opBinary, Pos: t.Pos, Kind: t.Op})
	case *CallExpr:
		if t.IsPrint {
			for _, a := range t.Args {
				c.compileExpr(a)
			}
			c.emit(Instr{Op: opPrint, Pos: t.Pos, Arity: len(t.Args)})
			return
		}
		c.compileExpr(t.Callee)
		for _, a := range t.Args {
			c.compileExpr(a)
		}
		c.emit(Instr{Op: opCall, Pos: t.Pos, Arity: len(t.Args)})
	}
}
