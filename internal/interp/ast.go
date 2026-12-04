package interp

// 本文件定义抽象语法树。每个语句在编译时获得一个在“整个程序”内
// 唯一的 StmtID：断点绑定的就是 (函数版本, StmtID)，而不是行号。
// 不同版本是独立编译的，ID 计数器全局递增，因此跨版本不会撞号。

// StmtID 是语句的全局唯一身份。
type StmtID int64

// Node 是所有 AST 节点的公共接口。
type Node interface {
	nodePos() Position
}

// Stmt 是语句节点。
type Stmt interface {
	Node
	stmtID() StmtID
}

// Program 是整个源文件：一系列顶层 let/fn。
type Program struct {
	Items []TopItem
}

// TopItem 是顶层声明或语句。
type TopItem interface {
	Node
	topItem()
}

// LetDecl 既可以出现在顶层，也可以出现在块内。
type LetDecl struct {
	ID   StmtID
	Pos  Position
	Name string
	Init Expr
}

// FnDecl 是函数声明。嵌套出现时同时是一条可停语句。
type FnDecl struct {
	ID     StmtID
	Pos    Position
	Name   string
	Params []Param
	Body   *Block
}

func (d *FnDecl) stmtID() StmtID { return d.ID }

type Param struct {
	Pos  Position
	Name string
}

// Block 是花括号包裹的语句序列。
type Block struct {
	Pos    Position
	EndPos Position
	Stmts  []Stmt
}

// BlockStmt 是作为语句出现的嵌套块，本身也是可停语句。
type BlockStmt struct {
	ID    StmtID
	Pos   Position
	Block *Block
}

// ExprStmt 是单独作为语句的表达式（典型为函数调用与 print）。
type ExprStmt struct {
	ID   StmtID
	Pos  Position
	Expr Expr
}

// ReturnStmt 是 return 语句；Expr 为 nil 表示无返回值。
type ReturnStmt struct {
	ID   StmtID
	Pos  Position
	Expr Expr
}

// IfStmt 是条件语句。条件不属于可断点语句，断点落在整条 if 上。
type IfStmt struct {
	ID   StmtID
	Pos  Position
	Cond Expr
	Then *Block
	Else Node // *Block 或 *IfStmt，nil 表示没有 else
}

// Expr 是表达式节点。
type Expr interface {
	Node
	exprNode()
}

// IntLit 是整数字面量。
type IntLit struct {
	Pos   Position
	Value int64
}

// IdentExpr 是变量引用。
type IdentExpr struct {
	Pos  Position
	Name string
}

// UnaryExpr 是一元运算，目前只有 - 和 !。
type UnaryExpr struct {
	Pos    Position
	Op     TokenKind
	OpText string
	Expr   Expr
}

// BinaryExpr 是二元运算。
type BinaryExpr struct {
	Pos    Position
	Op     TokenKind
	OpText string
	Left   Expr
	Right  Expr
}

// CallExpr 是函数调用。
type CallExpr struct {
	Pos    Position
	Callee Expr
	Args   []Expr
	// IsPrint 标记内置 print(...)，它不走用户函数分派。
	IsPrint bool
}

// 位置与 ID 访问方法。
func (p *Program) nodePos() Position {
	if len(p.Items) == 0 {
		return Position{Line: 1, Column: 1}
	}
	return p.Items[0].nodePos()
}

func (d *LetDecl) nodePos() Position    { return d.Pos }
func (d *LetDecl) stmtID() StmtID       { return d.ID }
func (d *LetDecl) topItem()             {}
func (d *FnDecl) nodePos() Position     { return d.Pos }
func (d *FnDecl) topItem()              {}
func (b *Block) nodePos() Position      { return b.Pos }
func (s *BlockStmt) nodePos() Position  { return s.Pos }
func (s *BlockStmt) stmtID() StmtID     { return s.ID }
func (s *ExprStmt) nodePos() Position   { return s.Pos }
func (s *ExprStmt) stmtID() StmtID      { return s.ID }
func (s *ExprStmt) topItem()            {}
func (s *ReturnStmt) nodePos() Position { return s.Pos }
func (s *ReturnStmt) stmtID() StmtID    { return s.ID }
func (s *IfStmt) nodePos() Position     { return s.Pos }
func (s *IfStmt) stmtID() StmtID        { return s.ID }

func (e *IntLit) nodePos() Position     { return e.Pos }
func (e *IdentExpr) nodePos() Position  { return e.Pos }
func (e *UnaryExpr) nodePos() Position  { return e.Pos }
func (e *BinaryExpr) nodePos() Position { return e.Pos }
func (e *CallExpr) nodePos() Position   { return e.Pos }

func (*IntLit) exprNode()     {}
func (*IdentExpr) exprNode()  {}
func (*UnaryExpr) exprNode()  {}
func (*BinaryExpr) exprNode() {}
func (*CallExpr) exprNode()   {}
