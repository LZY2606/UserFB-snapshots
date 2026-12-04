package interp

import (
	"sort"
	"strings"
)

// Compilation 是某个函数一次独立编译的产物，即一个“函数版本”
// （例如 f@1、f@2）。嵌套函数也各自拥有一个 Compilation（标签形如
// f@1/makeAdder），但只有顶层函数进入 byName、可被热替换。
// 旧栈帧持有的闭包永远指向旧的 Compilation，因此旧帧的行号只会
// 画在旧版本源码上。
type Compilation struct {
	ID        int                  `json:"id"`
	FnName    string               `json:"fnName"`
	Version   int                  `json:"version"`
	Label     string               `json:"label"`
	Source    string               `json:"source"`
	Lines     []string             `json:"lines"`
	Decl      *FnDecl              `json:"-"`
	Arity     int                  `json:"arity"`
	TopLevel  bool                 `json:"topLevel"`
	Stmts     map[StmtID]*StmtInfo `json:"-"`
	PathIndex map[string]*StmtInfo `json:"-"`
	LineIndex map[int][]*StmtInfo  `json:"-"`
	children  map[StmtID]*Compilation
	code      []Instr
}

// StmtInfo 是一条可断点语句的身份信息。
type StmtInfo struct {
	ID       StmtID   `json:"id"`
	Path     string   `json:"path"`
	Kind     string   `json:"kind"`
	Fn       string   `json:"fn"`
	Pos      Position `json:"pos"`
	LineText string   `json:"lineText"`
}

// Catalog 保存历次编译产生的全部函数版本，旧版本不会被删除。
type Catalog struct {
	all        map[int]*Compilation
	byName     map[string]map[int]*Compilation
	globalLets map[string]bool
	nextID     int
	nextStmt   StmtID
}

func NewCatalog() *Catalog {
	return &Catalog{
		all:        map[int]*Compilation{},
		byName:     map[string]map[int]*Compilation{},
		globalLets: map[string]bool{},
		nextID:     1,
		nextStmt:   1,
	}
}

func (cat *Catalog) Get(id int) (*Compilation, bool) {
	c, ok := cat.all[id]
	return c, ok
}

// Versions 返回某顶层函数名的全部已发布版本，按版本号升序。
func (cat *Catalog) Versions(name string) []*Compilation {
	var out []*Compilation
	for _, c := range cat.byName[name] {
		out = append(out, c)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Version < out[j].Version })
	return out
}

func (cat *Catalog) Current(name string) *Compilation {
	vs := cat.Versions(name)
	if len(vs) == 0 {
		return nil
	}
	return vs[len(vs)-1]
}

// FunctionSignatures 返回当前所有顶层函数名与参数个数。
func (cat *Catalog) FunctionSignatures() map[string]int {
	sig := map[string]int{}
	for name := range cat.byName {
		cur := cat.Current(name)
		if cur != nil {
			sig[name] = cur.Arity
		}
	}
	return sig
}

// CompileInitial 编译完整初始程序：每个顶层 fn 成为一个独立版本，
// 其内部嵌套 fn 各自成为附属 Compilation。
func (cat *Catalog) CompileInitial(source string) (*Program, []*Compilation, error) {
	prog, _, err := parseProgram(source, cat.nextStmt)
	if err != nil {
		return nil, nil, err
	}
	sig := map[string]int{}
	var tops []*FnDecl
	for _, item := range prog.Items {
		switch d := item.(type) {
		case *FnDecl:
			sig[d.Name] = len(d.Params)
			tops = append(tops, d)
		case *LetDecl:
			cat.globalLets[d.Name] = true
		}
	}
	if err := checkProgram(prog, sig); err != nil {
		return nil, nil, err
	}
	var roots []*Compilation
	for _, fn := range tops {
		version := len(cat.byName[fn.Name]) + 1
		root := cat.buildTree(fn, source, versionLabel(fn.Name, version), version, true)
		cat.registerTree(root)
		cat.compileTree(root)
		roots = append(roots, root)
	}
	return prog, roots, nil
}

// CompileReplacement 编译一次函数热替换草稿（不发布）。source 必须恰好
// 是一个与 name 同名的顶层 fn 声明；编译失败时返回错误且不改动 Catalog，
// 当前运行中的程序不受任何影响。
func (cat *Catalog) CompileReplacement(name, source string) (*Compilation, error) {
	prog, _, err := parseProgram(source, cat.nextStmt)
	if err != nil {
		return nil, err
	}
	if len(prog.Items) != 1 {
		return nil, errorAt(prog.nodePos(), "替换草稿必须且只能包含一个 fn 声明")
	}
	fn, ok := prog.Items[0].(*FnDecl)
	if !ok {
		return nil, errorAt(prog.Items[0].nodePos(), "替换草稿必须是 fn 声明，不能是顶层 let")
	}
	if fn.Name != name {
		return nil, errorAt(fn.Pos, "草稿函数名是 %q，与被替换函数 %q 不一致", fn.Name, name)
	}
	sig := cat.FunctionSignatures()
	sig[name] = len(fn.Params) // 允许新版本修改参数个数
	outer := newScope(nil)
	for n := range sig {
		outer.declare(n)
	}
	for n := range cat.globalLets {
		outer.declare(n)
	}
	if err := checkFunction(fn, sig, outer); err != nil {
		return nil, err
	}
	version := len(cat.byName[name]) + 1
	root := cat.buildTree(fn, source, versionLabel(name, version), version, true)
	return root, nil
}

// Commit 把通过编译的新版本树正式发布：分配最终 ID、登记并编译字节码。
func (cat *Catalog) Commit(root *Compilation) *Compilation {
	cat.registerTree(root)
	cat.compileTree(root)
	return root
}

// buildTree 为一个函数及其全部嵌套函数建立 Compilation 树，
// 此阶段只做语句索引，ID 与字节码在登记阶段完成。
func (cat *Catalog) buildTree(fn *FnDecl, source, label string, version int, top bool) *Compilation {
	comp := &Compilation{
		FnName:    fn.Name,
		Version:   version,
		Label:     label,
		Source:    source,
		Lines:     splitLines(source),
		Decl:      fn,
		Arity:     len(fn.Params),
		TopLevel:  top,
		Stmts:     map[StmtID]*StmtInfo{},
		PathIndex: map[string]*StmtInfo{},
		LineIndex: map[int][]*StmtInfo{},
	}
	indexStatements(comp, fn)
	cat.advanceStmtIDs(fn)
	for _, nested := range collectNested(fn) {
		nestedLabel := label + "/" + nested.Name
		child := cat.buildTree(nested, source, nestedLabel, version, false)
		comp = attachChild(comp, child)
	}
	return comp
}

// children 记录嵌套函数编译单元，键为 FnDecl 的语句 ID。
func attachChild(parent, child *Compilation) *Compilation {
	if parent.children == nil {
		parent.children = map[StmtID]*Compilation{}
	}
	parent.children[child.Decl.ID] = child
	return parent
}

func (cat *Catalog) registerTree(root *Compilation) {
	var walk func(c *Compilation)
	walk = func(c *Compilation) {
		c.ID = cat.nextID
		cat.nextID++
		cat.all[c.ID] = c
		if c.TopLevel {
			versions := cat.byName[c.FnName]
			if versions == nil {
				versions = map[int]*Compilation{}
				cat.byName[c.FnName] = versions
			}
			versions[c.Version] = c
		}
		for _, child := range c.children {
			walk(child)
		}
	}
	walk(root)
}

func (cat *Catalog) compileTree(root *Compilation) {
	var walk func(c *Compilation)
	walk = func(c *Compilation) {
		c.code = compileBody(cat, c.Decl, c.Label, c.children)
		for _, child := range c.children {
			walk(child)
		}
	}
	walk(root)
}

// advanceStmtIDs 让 Catalog 的语句 ID 计数器越过本函数占用的 ID，
// 保证跨版本 StmtID 全局唯一、永不撞号。
func (cat *Catalog) advanceStmtIDs(fn *FnDecl) {
	var maxID StmtID
	walkStmts(fn.Body, func(s Stmt) {
		if s.stmtID() > maxID {
			maxID = s.stmtID()
		}
	})
	if maxID >= cat.nextStmt {
		cat.nextStmt = maxID + 1
	}
}

func versionLabel(name string, version int) string {
	return name + "@" + itoa(version)
}

func itoa(n int) string {
	if n == 0 {
		return "0"
	}
	var b []byte
	for n > 0 {
		b = append([]byte{byte('0' + n%10)}, b...)
		n /= 10
	}
	return string(b)
}

func splitLines(s string) []string {
	s = strings.ReplaceAll(s, "\r\n", "\n")
	s = strings.ReplaceAll(s, "\r", "\n")
	return strings.Split(s, "\n")
}

func lineText(lines []string, line int) string {
	if line < 1 || line > len(lines) {
		return ""
	}
	return strings.TrimSpace(lines[line-1])
}

// collectNested 收集函数体中直接或嵌套出现的全部嵌套函数声明，
// 顺序保持源码稳定。
func collectNested(fn *FnDecl) []*FnDecl {
	var out []*FnDecl
	var walkBlock func(b *Block)
	var walkStmt func(s Stmt)
	walkBlock = func(b *Block) {
		for _, s := range b.Stmts {
			walkStmt(s)
		}
	}
	walkStmt = func(s Stmt) {
		switch t := s.(type) {
		case *FnDecl:
			out = append(out, t)
			for _, nested := range collectNested(t) {
				out = append(out, nested)
			}
		case *BlockStmt:
			walkBlock(t.Block)
		case *IfStmt:
			walkBlock(t.Then)
			switch e := t.Else.(type) {
			case *Block:
				walkBlock(e)
			case *IfStmt:
				walkStmt(e)
			}
		}
	}
	walkBlock(fn.Body)
	return out
}

// indexStatements 遍历函数体，为每条语句建立身份索引。
// 嵌套函数体不进入本编译单元的索引（它们有自己的 Compilation）。
func indexStatements(comp *Compilation, fn *FnDecl) {
	var walk func(s Stmt, path string)
	walkBlock := func(b *Block, prefix string) {
		for i, s := range b.Stmts {
			walk(s, prefix+itoa(i))
		}
	}
	walk = func(s Stmt, path string) {
		info := &StmtInfo{
			ID:       s.stmtID(),
			Path:     path,
			Kind:     stmtKind(s),
			Fn:       fn.Name,
			Pos:      s.nodePos(),
			LineText: lineText(comp.Lines, s.nodePos().Line),
		}
		comp.Stmts[info.ID] = info
		comp.PathIndex[path] = info
		comp.LineIndex[info.Pos.Line] = append(comp.LineIndex[info.Pos.Line], info)
		switch t := s.(type) {
		case *BlockStmt:
			walkBlock(t.Block, path+"/b/")
		case *IfStmt:
			walkBlock(t.Then, path+"/then/")
			switch e := t.Else.(type) {
			case *Block:
				walkBlock(e, path+"/else/")
			case *IfStmt:
				walk(e, path+"/else/0")
			}
		}
	}
	walkBlock(fn.Body, "")
}

func stmtKind(s Stmt) string {
	switch s.(type) {
	case *LetDecl:
		return "let"
	case *FnDecl:
		return "fn"
	case *ExprStmt:
		return "expr"
	case *ReturnStmt:
		return "return"
	case *IfStmt:
		return "if"
	case *BlockStmt:
		return "block"
	}
	return "unknown"
}

func walkStmts(b *Block, f func(Stmt)) {
	for _, s := range b.Stmts {
		f(s)
		switch t := s.(type) {
		case *BlockStmt:
			walkStmts(t.Block, f)
		case *IfStmt:
			walkStmts(t.Then, f)
			switch e := t.Else.(type) {
			case *Block:
				walkStmts(e, f)
			case *IfStmt:
				walkBlockOne(e, f)
			}
		}
	}
}

func walkBlockOne(s *IfStmt, f func(Stmt)) {
	f(s)
	walkStmts(s.Then, f)
	switch e := s.Else.(type) {
	case *Block:
		walkStmts(e, f)
	case *IfStmt:
		walkBlockOne(e, f)
	}
}
