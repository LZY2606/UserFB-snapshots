package interp

// parser 是递归下降语法分析器。语句之间要求显式分号，
// 花括号块本身不加分号。语法错误一律返回 SourceError，
// 且不会产出部分可用的程序。
type parser struct {
	toks   []Token
	pos    int
	nextID StmtID
}

func parseProgram(src string, startID StmtID) (*Program, StmtID, error) {
	toks, err := lex(src)
	if err != nil {
		return nil, startID, err
	}
	p := &parser{toks: toks, nextID: startID}
	prog := &Program{}
	seen := map[string]bool{}
	for !p.at(TEOF) {
		item, err := p.parseTopItem()
		if err != nil {
			return nil, startID, err
		}
		if name := topDeclName(item); name != "" {
			if seen[name] {
				return nil, startID, errorAt(item.nodePos(), "名字 %q 在同一版本中重复声明", name)
			}
			seen[name] = true
		}
		prog.Items = append(prog.Items, item)
	}
	return prog, p.nextID, nil
}

// topDeclName 返回顶层声明的名字；表达式语句返回空串。
func topDeclName(item TopItem) string {
	switch d := item.(type) {
	case *LetDecl:
		return d.Name
	case *FnDecl:
		return d.Name
	}
	return ""
}

func (p *parser) newID() StmtID {
	id := p.nextID
	p.nextID++
	return id
}

func (p *parser) cur() Token          { return p.toks[p.pos] }
func (p *parser) at(k TokenKind) bool { return p.cur().Kind == k }
func (p *parser) atIdent(s string) bool {
	t := p.cur()
	return t.Kind == TIdent && t.Text == s
}

func (p *parser) advance() Token {
	t := p.cur()
	if p.pos < len(p.toks)-1 {
		p.pos++
	}
	return t
}

func (p *parser) expect(k TokenKind, what string) (Token, error) {
	if !p.at(k) {
		return Token{}, errorAt(p.cur().Pos, "期望 %s，实际遇到 %q", what, p.cur().Text)
	}
	return p.advance(), nil
}

func (p *parser) expectIdent() (Token, error) {
	if !p.at(TIdent) {
		return Token{}, errorAt(p.cur().Pos, "期望标识符，实际遇到 %q", p.cur().Text)
	}
	t := p.advance()
	if isKeyword(t.Text) {
		return Token{}, errorAt(t.Pos, "%q 是关键字，不能作为名字", t.Text)
	}
	return t, nil
}

func isKeyword(s string) bool {
	switch s {
	case "let", "fn", "if", "else", "return", "print":
		return true
	}
	return false
}

func (p *parser) parseTopItem() (TopItem, error) {
	switch {
	case p.atIdent("let"):
		return p.parseLet()
	case p.atIdent("fn"):
		return p.parseFn()
	default:
		// 顶层表达式语句，典型为 print(...) 或作为程序入口的调用。
		e, err := p.parseExpr()
		if err != nil {
			return nil, err
		}
		if _, err := p.expect(TSemicolon, "';'"); err != nil {
			return nil, err
		}
		return &ExprStmt{ID: p.newID(), Pos: e.nodePos(), Expr: e}, nil
	}
}

func (p *parser) parseLet() (*LetDecl, error) {
	letTok := p.advance()
	name, err := p.expectIdent()
	if err != nil {
		return nil, err
	}
	if _, err := p.expect(TAssign, "'='"); err != nil {
		return nil, err
	}
	init, err := p.parseExpr()
	if err != nil {
		return nil, err
	}
	if _, err := p.expect(TSemicolon, "';'"); err != nil {
		return nil, err
	}
	return &LetDecl{ID: p.newID(), Pos: letTok.Pos, Name: name.Text, Init: init}, nil
}

func (p *parser) parseFn() (*FnDecl, error) {
	fnTok := p.advance()
	name, err := p.expectIdent()
	if err != nil {
		return nil, err
	}
	if _, err := p.expect(TLParen, "'('"); err != nil {
		return nil, err
	}
	var params []Param
	if !p.at(TRParen) {
		for {
			ptok, err := p.expectIdent()
			if err != nil {
				return nil, err
			}
			params = append(params, Param{Pos: ptok.Pos, Name: ptok.Text})
			if p.at(TComma) {
				p.advance()
				continue
			}
			break
		}
	}
	if _, err := p.expect(TRParen, "')'"); err != nil {
		return nil, err
	}
	body, err := p.parseBlock()
	if err != nil {
		return nil, err
	}
	dup := map[string]bool{}
	for _, pm := range params {
		if dup[pm.Name] {
			return nil, errorAt(pm.Pos, "参数 %q 重复", pm.Name)
		}
		dup[pm.Name] = true
	}
	return &FnDecl{ID: p.newID(), Pos: fnTok.Pos, Name: name.Text, Params: params, Body: body}, nil
}

func (p *parser) parseBlock() (*Block, error) {
	lb, err := p.expect(TLBrace, "'{'")
	if err != nil {
		return nil, err
	}
	b := &Block{Pos: lb.Pos}
	for !p.at(TRBrace) && !p.at(TEOF) {
		s, err := p.parseStmt()
		if err != nil {
			return nil, err
		}
		b.Stmts = append(b.Stmts, s)
	}
	rb, err := p.expect(TRBrace, "'}'")
	if err != nil {
		return nil, err
	}
	b.EndPos = rb.Pos
	return b, nil
}

func (p *parser) parseStmt() (Stmt, error) {
	switch {
	case p.atIdent("let"):
		return p.parseLet()
	case p.atIdent("fn"):
		// 嵌套函数声明：名字进入当前作用域，闭包捕获当前环境。
		return p.parseFn()
	case p.atIdent("return"):
		return p.parseReturn()
	case p.atIdent("if"):
		return p.parseIf()
	case p.at(TLBrace):
		// 块语句包成 ExprStmt 不合适，给它一个 ID 作为可停语句。
		blk, err := p.parseBlock()
		if err != nil {
			return nil, err
		}
		return &BlockStmt{ID: p.newID(), Pos: blk.Pos, Block: blk}, nil
	default:
		e, err := p.parseExpr()
		if err != nil {
			return nil, err
		}
		if _, err := p.expect(TSemicolon, "';'"); err != nil {
			return nil, err
		}
		return &ExprStmt{ID: p.newID(), Pos: e.nodePos(), Expr: e}, nil
	}
}

func (p *parser) parseReturn() (*ReturnStmt, error) {
	rTok := p.advance()
	var e Expr
	var err error
	if !p.at(TSemicolon) {
		e, err = p.parseExpr()
		if err != nil {
			return nil, err
		}
	}
	if _, err := p.expect(TSemicolon, "';'"); err != nil {
		return nil, err
	}
	return &ReturnStmt{ID: p.newID(), Pos: rTok.Pos, Expr: e}, nil
}

func (p *parser) parseIf() (*IfStmt, error) {
	iTok := p.advance()
	if _, err := p.expect(TLParen, "'('"); err != nil {
		return nil, err
	}
	cond, err := p.parseExpr()
	if err != nil {
		return nil, err
	}
	if _, err := p.expect(TRParen, "')'"); err != nil {
		return nil, err
	}
	then, err := p.parseBlock()
	if err != nil {
		return nil, err
	}
	var els Node
	if p.atIdent("else") {
		p.advance()
		switch {
		case p.atIdent("if"):
			els, err = p.parseIf()
			if err != nil {
				return nil, err
			}
		case p.at(TLBrace):
			els, err = p.parseBlock()
			if err != nil {
				return nil, err
			}
		default:
			return nil, errorAt(p.cur().Pos, "else 后必须是块或另一个 if")
		}
	}
	return &IfStmt{ID: p.newID(), Pos: iTok.Pos, Cond: cond, Then: then, Else: els}, nil
}

// 表达式分层：比较 < 加减 < 乘除模 < 一元 < 初等。
func (p *parser) parseExpr() (Expr, error) { return p.parseComparison() }

func (p *parser) parseComparison() (Expr, error) {
	left, err := p.parseAdditive()
	if err != nil {
		return nil, err
	}
	for {
		t := p.cur()
		switch t.Kind {
		case TLt, TGt, TLe, TGe, TEq, TNe:
			p.advance()
			right, err := p.parseAdditive()
			if err != nil {
				return nil, err
			}
			left = &BinaryExpr{Pos: t.Pos, Op: t.Kind, OpText: t.Text, Left: left, Right: right}
		default:
			return left, nil
		}
	}
}

func (p *parser) parseAdditive() (Expr, error) {
	left, err := p.parseMul()
	if err != nil {
		return nil, err
	}
	for {
		t := p.cur()
		if t.Kind != TPlus && t.Kind != TMinus {
			return left, nil
		}
		p.advance()
		right, err := p.parseMul()
		if err != nil {
			return nil, err
		}
		left = &BinaryExpr{Pos: t.Pos, Op: t.Kind, OpText: t.Text, Left: left, Right: right}
	}
}

func (p *parser) parseMul() (Expr, error) {
	left, err := p.parseUnary()
	if err != nil {
		return nil, err
	}
	for {
		t := p.cur()
		if t.Kind != TStar && t.Kind != TSlash && t.Kind != TPercent {
			return left, nil
		}
		p.advance()
		right, err := p.parseUnary()
		if err != nil {
			return nil, err
		}
		left = &BinaryExpr{Pos: t.Pos, Op: t.Kind, OpText: t.Text, Left: left, Right: right}
	}
}

func (p *parser) parseUnary() (Expr, error) {
	t := p.cur()
	if t.Kind == TMinus || t.Kind == TBang {
		p.advance()
		inner, err := p.parseUnary()
		if err != nil {
			return nil, err
		}
		return &UnaryExpr{Pos: t.Pos, Op: t.Kind, OpText: t.Text, Expr: inner}, nil
	}
	return p.parsePrimary()
}

func (p *parser) parsePrimary() (Expr, error) {
	t := p.cur()
	switch t.Kind {
	case TInt:
		p.advance()
		var v int64
		// 十进制无符号整数；ParseInt 位宽 64 负责溢出报错。
		for _, ch := range t.Text {
			d := int64(ch - '0')
			if v > (1<<63-1-d)/10 {
				return nil, errorAt(t.Pos, "整数字面量超出有符号 64 位范围")
			}
			v = v*10 + d
		}
		return &IntLit{Pos: t.Pos, Value: v}, nil
	case TLParen:
		p.advance()
		e, err := p.parseExpr()
		if err != nil {
			return nil, err
		}
		if _, err := p.expect(TRParen, "')'"); err != nil {
			return nil, err
		}
		return e, nil
	case TIdent:
		p.advance()
		if t.Text == "print" {
			args, err := p.parseCallArgs(t.Pos)
			if err != nil {
				return nil, err
			}
			return &CallExpr{Pos: t.Pos, IsPrint: true, Args: args}, nil
		}
		if isKeyword(t.Text) {
			return nil, errorAt(t.Pos, "%q 是关键字，不能作为表达式", t.Text)
		}
		e := Expr(&IdentExpr{Pos: t.Pos, Name: t.Text})
		if p.at(TLParen) {
			args, err := p.parseCallArgs(t.Pos)
			if err != nil {
				return nil, err
			}
			e = &CallExpr{Pos: t.Pos, Callee: e, Args: args}
		}
		return e, nil
	default:
		return nil, errorAt(t.Pos, "期望表达式，实际遇到 %q", t.Text)
	}
}

func (p *parser) parseCallArgs(pos Position) ([]Expr, error) {
	if _, err := p.expect(TLParen, "'('"); err != nil {
		return nil, err
	}
	var args []Expr
	if !p.at(TRParen) {
		for {
			e, err := p.parseExpr()
			if err != nil {
				return nil, err
			}
			args = append(args, e)
			if p.at(TComma) {
				p.advance()
				continue
			}
			break
		}
	}
	if _, err := p.expect(TRParen, "')'"); err != nil {
		return nil, err
	}
	return args, nil
}
