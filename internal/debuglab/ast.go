package debuglab

import "math/big"

// Pos 是源码中的位置（行、列从 1 开始，Offset 为 0-based 字节偏移）。
type Pos struct {
	Line   int
	Col    int
	Offset int
}

// Node 是所有 AST 节点的标记接口。
type Node interface {
	NodePos() Pos
}

// Expr 是表达式节点。
type Expr interface {
	Node
	exprNode()
}

// Stmt 是语句节点；每个语句都有解析期分配的全局唯一 UID，
// 断点正是绑定到“函数版本 + 语句 UID/结构身份”。
type Stmt interface {
	Node
	stmtNode()
	StmtUID() int
	EndPos() Pos
}

// Ident 标识符。
type Ident struct {
	Pos  Pos
	Name string
}

func (e *Ident) NodePos() Pos { return e.Pos }
func (*Ident) exprNode()      {}

// IntLit 整数字面量（任意精度，运行时再校验 int64 范围）。
type IntLit struct {
	Pos Pos
	Val *big.Int
}

func (e *IntLit) NodePos() Pos { return e.Pos }
func (*IntLit) exprNode()      {}

// BoolLit 布尔字面量 true/false。
type BoolLit struct {
	Pos   Pos
	Value bool
}

func (e *BoolLit) NodePos() Pos { return e.Pos }
func (*BoolLit) exprNode()      {}

// UnaryExpr 一元运算（-、!）。
type UnaryExpr struct {
	Pos Pos
	Op  string
	X   Expr
}

func (e *UnaryExpr) NodePos() Pos { return e.Pos }
func (*UnaryExpr) exprNode()      {}

// BinaryExpr 二元运算（算术、比较、逻辑）。
type BinaryExpr struct {
	Pos  Pos
	Op   string
	L, R Expr
}

func (e *BinaryExpr) NodePos() Pos { return e.Pos }
func (*BinaryExpr) exprNode()      {}

// CallExpr 函数调用。
type CallExpr struct {
	Pos    Pos
	Callee Expr
	Args   []Expr
}

func (e *CallExpr) NodePos() Pos { return e.Pos }
func (*CallExpr) exprNode()      {}

// Block 语句块。
type Block struct {
	Pos   Pos
	End   Pos
	Stmts []Stmt
}

func (b *Block) NodePos() Pos { return b.Pos }

// FnDecl 函数声明（顶层或嵌套）。
type FnDecl struct {
	Pos    Pos
	End    Pos
	UID    int
	Name   string
	Params []string
	Body   *Block
}

func (f *FnDecl) NodePos() Pos { return f.Pos }

// LetStmt: let name = expr
type LetStmt struct {
	Pos  Pos
	End  Pos
	UID  int
	Name string
	Val  Expr
}

func (s *LetStmt) NodePos() Pos { return s.Pos }
func (*LetStmt) stmtNode()      {}
func (s *LetStmt) StmtUID() int { return s.UID }
func (s *LetStmt) EndPos() Pos  { return s.End }

// ReturnStmt: return [expr]
type ReturnStmt struct {
	Pos   Pos
	End   Pos
	UID   int
	Value Expr // 可为 nil（裸 return，按 0 处理）
}

func (s *ReturnStmt) NodePos() Pos { return s.Pos }
func (*ReturnStmt) stmtNode()      {}
func (s *ReturnStmt) StmtUID() int { return s.UID }
func (s *ReturnStmt) EndPos() Pos  { return s.End }

// IfStmt: if cond { then } [else { else }]
type IfStmt struct {
	Pos  Pos
	End  Pos
	UID  int
	Cond Expr
	Then *Block
	Else *Block // 可为 nil
}

func (s *IfStmt) NodePos() Pos { return s.Pos }
func (*IfStmt) stmtNode()      {}
func (s *IfStmt) StmtUID() int { return s.UID }
func (s *IfStmt) EndPos() Pos  { return s.End }

// ExprStmt 表达式语句（主要是 print(...) 与裸调用）。
type ExprStmt struct {
	Pos Pos
	End Pos
	UID int
	X   Expr
}

func (s *ExprStmt) NodePos() Pos { return s.Pos }
func (*ExprStmt) stmtNode()      {}
func (s *ExprStmt) StmtUID() int { return s.UID }
func (s *ExprStmt) EndPos() Pos  { return s.End }

// FnStmt 作为语句出现的 fn 声明（嵌套函数/闭包来源）。
type FnStmt struct {
	Pos Pos
	End Pos
	UID int
	Fn  *FnDecl
}

func (s *FnStmt) NodePos() Pos { return s.Pos }
func (*FnStmt) stmtNode()      {}
func (s *FnStmt) StmtUID() int { return s.UID }
func (s *FnStmt) EndPos() Pos  { return s.End }

// Program 是整个源码的解析结果：顶层 fn 单独收集，其余语句构成主程序体。
type Program struct {
	Source string
	TopFns []*FnDecl
	Body   []Stmt
}
