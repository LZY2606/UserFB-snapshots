package macro

// Stmt 是一条顶层宏指令。
type Stmt interface{ stmtNode() }

// CallStmt 是四条限定指令之一：set / write / read / attach。
type CallStmt struct {
	Name string // set | write | read | attach
	Args []Expr
	Line int
	Col  int
}

func (*CallStmt) stmtNode() {}

// Expr 是指令参数中的表达式。
type Expr interface{ exprNode() }

// LitKind 标识字面量类型。
type LitKind int

const (
	LitString LitKind = iota
	LitNumber
	LitBool
	LitNull
)

// Literal 是字符串、数字、布尔或 null 字面量。
type Literal struct {
	Kind LitKind
	Str  string  // LitString 时的解码值
	Num  float64 // LitNumber
	Bool bool    // LitBool
	Line int
	Col  int
}

func (*Literal) exprNode() {}

// CallExpr 是表达式位置上的纯读取调用：read(field) 或 attach(id)。
// set/write 不允许出现在表达式位置。
type CallExpr struct {
	Name string // read | attach
	Arg  Expr
	Line int
	Col  int
}

func (*CallExpr) exprNode() {}

// ConcatExpr 是用 "+" 连接的若干表达式，求值时统一按文本拼接。
type ConcatExpr struct {
	Parts []Expr
	Line  int
}

func (*ConcatExpr) exprNode() {}

// 计划中冻结的执行操作。执行阶段只回放这些操作，不再接触宏源码。
type Op struct {
	Kind  string       `json:"kind"` // set-field | write-file
	Set   *SetFieldOp  `json:"set,omitempty"`
	Write *WriteFileOp `json:"write,omitempty"`
}

// SetFieldOp 把文档字段设置为具体值。
type SetFieldOp struct {
	Field string `json:"field"`
	Value any    `json:"value"`
}

// WriteFileOp 把具体字节写入工作区相对路径。
type WriteFileOp struct {
	RelPath string `json:"path"`
	Content []byte `json:"content"`
	SHA256  string `json:"sha256"`
}

// FieldRead 记录一次文档字段读取。
type FieldRead struct {
	Seq   int    `json:"seq"`
	Line  int    `json:"line"`
	Field string `json:"field"`
}

// FieldChange 记录一次 set 造成的字段变化（old 为该语句执行前的值）。
type FieldChange struct {
	Seq     int    `json:"seq"`
	Line    int    `json:"line"`
	Field   string `json:"field"`
	Old     any    `json:"old"`
	New     any    `json:"new"`
	OldText string `json:"oldText"`
	NewText string `json:"newText"`
}

// AttachRead 记录一次已授予附件的引用。
type AttachRead struct {
	Seq     int    `json:"seq"`
	Line    int    `json:"line"`
	ID      string `json:"id"`
	Name    string `json:"name"`
	RelPath string `json:"path"`
	SHA256  string `json:"sha256"`
	Size    int    `json:"size"`
}

// FileWrite 是一条 write 指令展开后的具体文件输出。
type FileWrite struct {
	Seq     int    `json:"seq"`
	Line    int    `json:"line"`
	RelPath string `json:"path"`
	Content []byte `json:"content"`
	Size    int    `json:"size"`
	SHA256  string `json:"sha256"`
	Preview string `json:"preview"`
}

// Effect 是一次宏解释得到的完整、具体、可回放的效果计划。
type Effect struct {
	StatementCount int           `json:"statementCount"`
	FieldReads     []FieldRead   `json:"fieldReads"`
	FieldChanges   []FieldChange `json:"fieldChanges"`
	AttachReads    []AttachRead  `json:"attachReads"`
	FileWrites     []FileWrite   `json:"fileWrites"`
	Ops            []Op          `json:"ops"`

	// FinalFields 是在文档字段副本上顺序执行后的最终字段表。
	FinalFields map[string]any `json:"-"`
}
