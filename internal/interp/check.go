package interp

// 语义检查：词法作用域解析、未定义名字、重复声明、调用参数个数、
// return 位置等。检查失败与语法失败一样，整份草稿被拒绝，不留半成品。

type scope struct {
	parent *scope
	names  map[string]bool
}

func newScope(parent *scope) *scope {
	return &scope{parent: parent, names: map[string]bool{}}
}

func (s *scope) declare(name string) bool {
	if s.names[name] {
		return false
	}
	s.names[name] = true
	return true
}

func (s *scope) lookup(name string) bool {
	for cur := s; cur != nil; cur = cur.parent {
		if cur.names[name] {
			return true
		}
	}
	return false
}

// checkProgram 检查初始整程序。globals 是顶层 let/fn 名字集合，
// sig 是全部函数名到参数个数的映射。
func checkProgram(prog *Program, sig map[string]int) error {
	global := newScope(nil)
	for _, item := range prog.Items {
		if name := topDeclName(item); name != "" {
			if !global.declare(name) {
				return errorAt(item.nodePos(), "名字 %q 重复声明", name)
			}
		}
	}
	for _, item := range prog.Items {
		switch d := item.(type) {
		case *LetDecl:
			if err := checkExpr(d.Init, global, sig); err != nil {
				return err
			}
		case *FnDecl:
			if err := checkFunction(d, sig, global); err != nil {
				return err
			}
		case *ExprStmt:
			if err := checkExpr(d.Expr, global, sig); err != nil {
				return err
			}
		}
	}
	return nil
}

// checkFunction 检查（可能嵌套的）函数声明。outer 是函数体可见的外层作用域。
func checkFunction(fn *FnDecl, sig map[string]int, outer *scope) error {
	return checkFunctionIn(fn, sig, outer)
}

func checkFunctionIn(fn *FnDecl, sig map[string]int, outer *scope) error {
	body := newScope(outer)
	for _, pm := range fn.Params {
		if !body.declare(pm.Name) {
			return errorAt(pm.Pos, "参数 %q 重复", pm.Name)
		}
	}
	return checkBlock(fn.Body, body, sig)
}

func checkBlock(b *Block, sc *scope, sig map[string]int) error {
	local := newScope(sc)
	for _, s := range b.Stmts {
		if err := checkStmt(s, local, sig); err != nil {
			return err
		}
	}
	return nil
}

func checkStmt(s Stmt, sc *scope, sig map[string]int) error {
	switch t := s.(type) {
	case *LetDecl:
		if err := checkExpr(t.Init, sc, sig); err != nil {
			return err
		}
		if !sc.declare(t.Name) {
			return errorAt(t.Pos, "名字 %q 在同一作用域重复声明", t.Name)
		}
		return nil
	case *FnDecl:
		// 嵌套函数：名字进入当前作用域，函数体可访问外层名字（捕获环境）。
		if !sc.declare(t.Name) {
			return errorAt(t.Pos, "名字 %q 在同一作用域重复声明", t.Name)
		}
		nestedSig := map[string]int{}
		for k, v := range sig {
			nestedSig[k] = v
		}
		nestedSig[t.Name] = len(t.Params)
		return checkFunctionIn(t, nestedSig, sc)
	case *ExprStmt:
		return checkExpr(t.Expr, sc, sig)
	case *ReturnStmt:
		if t.Expr != nil {
			return checkExpr(t.Expr, sc, sig)
		}
		return nil
	case *IfStmt:
		if err := checkExpr(t.Cond, sc, sig); err != nil {
			return err
		}
		if err := checkBlock(t.Then, sc, sig); err != nil {
			return err
		}
		switch e := t.Else.(type) {
		case *Block:
			return checkBlock(e, sc, sig)
		case *IfStmt:
			return checkStmt(e, sc, sig)
		}
		return nil
	case *BlockStmt:
		return checkBlock(t.Block, sc, sig)
	}
	return errorAt(s.nodePos(), "未知语句类型")
}

func checkExpr(e Expr, sc *scope, sig map[string]int) error {
	return checkExprInner(e, sc, sig, false)
}

// inCallCallee 保留参数以便将来扩展；当前所有表达式一视同仁。
func checkExprInner(e Expr, sc *scope, sig map[string]int, inCallCallee bool) error {
	switch t := e.(type) {
	case *IntLit:
		return nil
	case *IdentExpr:
		if !sc.lookup(t.Name) {
			return errorAt(t.Pos, "未定义的名字 %q", t.Name)
		}
		return nil
	case *UnaryExpr:
		return checkExprInner(t.Expr, sc, sig, false)
	case *BinaryExpr:
		if err := checkExprInner(t.Left, sc, sig, false); err != nil {
			return err
		}
		return checkExprInner(t.Right, sc, sig, false)
	case *CallExpr:
		if t.IsPrint {
			for _, a := range t.Args {
				if err := checkExprInner(a, sc, sig, false); err != nil {
					return err
				}
			}
			return nil
		}
		if err := checkExprInner(t.Callee, sc, sig, true); err != nil {
			return err
		}
		for _, a := range t.Args {
			if err := checkExprInner(a, sc, sig, false); err != nil {
				return err
			}
		}
		// 直接以函数名发起的调用可以在编译期核对参数个数；
		// 间接调用（闭包值）留到运行期核对。
		if id, ok := t.Callee.(*IdentExpr); ok {
			if arity, known := sig[id.Name]; known {
				if len(t.Args) != arity {
					return errorAt(t.Pos, "函数 %q 需要 %d 个参数，实际给了 %d 个", id.Name, arity, len(t.Args))
				}
			}
		}
		return nil
	}
	return errorAt(e.nodePos(), "未知表达式类型")
}
