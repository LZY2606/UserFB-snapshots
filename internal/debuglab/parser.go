package debuglab

import (
	"fmt"
	"math/big"
)

// ParseError 带源码位置的解析错误。
type ParseError struct {
	Line int
	Col  int
	Msg  string
}

func (e *ParseError) Error() string {
	return fmt.Sprintf("语法错误（第 %d 行第 %d 列）：%s", e.Line, e.Col, e.Msg)
}

type parser struct {
	toks []Token
	i    int
	uid  int
}

// ParseProgram 解析完整程序。顶层 fn 收入 Program.TopFns，
// 其余顶层语句收入 Program.Body。
func ParseProgram(src string) (*Program, error) {
	toks, err := Lex(src)
	if err != nil {
		return nil, err
	}
	p := &parser{toks: toks}
	prog := &Program{Source: src}
	p.skipSeparators()
	for !p.at(TokEOF) {
		t := p.cur()
		if t.Kind == TokKeyword && t.Text == "fn" {
			fn, perr := p.parseFnDecl()
			if perr != nil {
				return nil, perr
			}
			prog.TopFns = append(prog.TopFns, fn)
		} else {
			st, perr := p.parseStmt()
			if perr != nil {
				return nil, perr
			}
			if st != nil {
				prog.Body = append(prog.Body, st)
			}
		}
		p.skipSeparators()
	}
	return prog, nil
}

// ParseFnSource 解析一段单独的函数源码（热替换入口）。
// 必须恰好是一个 fn 声明，允许尾部换行/分号。
func ParseFnSource(src string) (*FnDecl, error) {
	toks, err := Lex(src)
	if err != nil {
		return nil, err
	}
	p := &parser{toks: toks}
	p.skipSeparators()
	fn, perr := p.parseFnDecl()
	if perr != nil {
		return nil, perr
	}
	p.skipSeparators()
	if !p.at(TokEOF) {
		t := p.cur()
		return nil, &ParseError{Line: t.Line, Col: t.Col, Msg: "函数源码末尾有多余内容（替换只接受单个 fn 声明）"}
	}
	return fn, nil
}

func (p *parser) newUID() int {
	p.uid++
	return p.uid
}

func (p *parser) cur() Token { return p.toks[p.i] }

func (p *parser) at(k TokenKind) bool { return p.cur().Kind == k }

func (p *parser) atText(text string) bool {
	t := p.cur()
	return (t.Kind == TokIdent || t.Kind == TokKeyword || t.Kind == TokOp || t.Kind == TokPunct) && t.Text == text
}

func (p *parser) advance() Token {
	t := p.toks[p.i]
	if p.i < len(p.toks)-1 {
		p.i++
	}
	return t
}

func (p *parser) errf(t Token, format string, args ...any) error {
	return &ParseError{Line: t.Line, Col: t.Col, Msg: fmt.Sprintf(format, args...)}
}

func (p *parser) expectPunct(text string) (Token, error) {
	t := p.cur()
	if t.Kind != TokPunct || t.Text != text {
		return t, p.errf(t, "期望 %q，实际遇到 %s", text, tokenDesc(t))
	}
	return p.advance(), nil
}

func (p *parser) expectOp(text string) (Token, error) {
	t := p.cur()
	if t.Kind != TokOp || t.Text != text {
		return t, p.errf(t, "期望运算符 %q，实际遇到 %s", text, tokenDesc(t))
	}
	return p.advance(), nil
}

func (p *parser) expectIdent(what string) (string, Pos, error) {
	t := p.cur()
	if t.Kind != TokIdent {
		return "", Pos{}, p.errf(t, "期望 %s 名字，实际遇到 %s", what, tokenDesc(t))
	}
	p.advance()
	return t.Text, Pos{Line: t.Line, Col: t.Col, Offset: t.Offset}, nil
}

// skipSeparators 消费连续的换行与分号。
func (p *parser) skipSeparators() {
	for p.at(TokNL) || (p.at(TokPunct) && p.cur().Text == ";") || (p.at(TokSemi)) {
		p.advance()
	}
}

func tokenDesc(t Token) string {
	if t.Kind == TokEOF {
		return "文件结束"
	}
	if t.Text == "\n" {
		return "换行"
	}
	return fmt.Sprintf("%q", t.Text)
}

// parseOptionalType 容忍 Go 风格的类型标注（如 `a int`、`) int`），
// 本调试器的语言语义不使用类型。
func (p *parser) parseOptionalType() {
	t := p.cur()
	if t.Kind == TokIdent && t.Text != "true" && t.Text != "false" {
		// 只有在后面跟着分隔符/括号闭合时才把它当类型；
		// 调用方在明确位置调用，这里直接消费一个类型名（可含 . 与 * 的简单形式略过）。
		p.advance()
	}
}

func (p *parser) parseFnDecl() (*FnDecl, error) {
	fnTok := p.cur()
	if !(fnTok.Kind == TokKeyword && fnTok.Text == "fn") {
		return nil, p.errf(fnTok, "函数声明必须以 fn 开始")
	}
	p.advance()
	name, _, err := p.expectIdent("函数")
	if err != nil {
		return nil, err
	}
	if _, err := p.expectPunct("("); err != nil {
		return nil, err
	}
	var params []string
	p.skipSeparators()
	if !(p.at(TokPunct) && p.cur().Text == ")") {
		for {
			pname, _, perr := p.expectIdent("参数")
			if perr != nil {
				return nil, perr
			}
			params = append(params, pname)
			// 可选类型标注：`a int`
			if p.cur().Kind == TokIdent {
				p.parseOptionalType()
			}
			if p.at(TokPunct) && p.cur().Text == "," {
				p.advance()
				p.skipSeparators()
				continue
			}
			break
		}
	}
	if _, err := p.expectPunct(")"); err != nil {
		return nil, err
	}
	// 可选返回类型：`) int {`
	if p.cur().Kind == TokIdent {
		p.parseOptionalType()
	}
	body, err := p.parseBlock()
	if err != nil {
		return nil, err
	}
	end := body.End
	return &FnDecl{
		Pos:    Pos{Line: fnTok.Line, Col: fnTok.Col, Offset: fnTok.Offset},
		End:    end,
		UID:    p.newUID(),
		Name:   name,
		Params: params,
		Body:   body,
	}, nil
}

func (p *parser) parseBlock() (*Block, error) {
	open, err := p.expectPunct("{")
	if err != nil {
		return nil, err
	}
	b := &Block{Pos: Pos{Line: open.Line, Col: open.Col, Offset: open.Offset}}
	p.skipSeparators()
	for !(p.at(TokPunct) && p.cur().Text == "}") {
		if p.at(TokEOF) {
			return nil, p.errf(p.cur(), "块缺少闭合的 }")
		}
		st, err := p.parseStmt()
		if err != nil {
			return nil, err
		}
		if st != nil {
			b.Stmts = append(b.Stmts, st)
		}
		p.skipSeparators()
	}
	closeTok := p.advance() // consume '}'
	b.End = Pos{Line: closeTok.Line, Col: closeTok.Col, Offset: closeTok.Offset}
	return b, nil
}

func (p *parser) parseStmt() (Stmt, error) {
	t := p.cur()
	if t.Kind == TokKeyword {
		switch t.Text {
		case "let":
			return p.parseLet()
		case "return":
			return p.parseReturn()
		case "if":
			return p.parseIf()
		case "fn":
			fn, err := p.parseFnDecl()
			if err != nil {
				return nil, err
			}
			return &FnStmt{
				Pos: fn.Pos, End: fn.End, UID: p.newUID(), Fn: fn,
			}, nil
		case "else":
			return nil, p.errf(t, "else 只能跟在 if 之后")
		}
	}
	// 表达式语句
	x, err := p.parseExpr()
	if err != nil {
		return nil, err
	}
	// 明确拒绝赋值，保持语言子集语义清晰。
	if p.atText("=") || p.atText(":=") {
		return nil, p.errf(p.cur(), "本语言只支持 let 声明变量，不支持赋值；请使用 let")
	}
	end := p.lastEndPos(x)
	return &ExprStmt{Pos: x.NodePos(), End: end, UID: p.newUID(), X: x}, nil
}

func (p *parser) lastEndPos(n Node) Pos {
	// 表达式节点目前只记录起点；语句结束行用当前 token 的前一个有意义位置近似，
	// 行号信息对调试足够（断点按语句起始行绑定）。
	return n.NodePos()
}

func (p *parser) parseLet() (Stmt, error) {
	kw := p.advance() // let
	nameTok := p.cur()
	if nameTok.Kind != TokIdent {
		return nil, p.errf(nameTok, "let 后需要变量名")
	}
	p.advance()
	name := nameTok.Text
	// 可选类型：`let x int = ...`
	if p.cur().Kind == TokIdent && !p.atText("=") && !p.atText(":=") {
		p.parseOptionalType()
	}
	if !p.atText("=") && !p.atText(":=") {
		return nil, p.errf(p.cur(), "let 声明需要 = 初始化表达式")
	}
	p.advance() // = 或 :=
	val, err := p.parseExpr()
	if err != nil {
		return nil, err
	}
	return &LetStmt{
		Pos: Pos{Line: kw.Line, Col: kw.Col, Offset: kw.Offset},
		End: val.NodePos(), UID: p.newUID(), Name: name, Val: val,
	}, nil
}

func (p *parser) parseReturn() (Stmt, error) {
	kw := p.advance()
	var val Expr
	if p.exprStartsHere() {
		v, err := p.parseExpr()
		if err != nil {
			return nil, err
		}
		val = v
	}
	end := Pos{Line: kw.Line, Col: kw.Col, Offset: kw.Offset}
	if val != nil {
		end = val.NodePos()
	}
	return &ReturnStmt{
		Pos: Pos{Line: kw.Line, Col: kw.Col, Offset: kw.Offset},
		End: end, UID: p.newUID(), Value: val,
	}, nil
}

func (p *parser) exprStartsHere() bool {
	t := p.cur()
	switch {
	case t.Kind == TokNumber || t.Kind == TokIdent:
		return true
	case t.Kind == TokKeyword && (t.Text == "true" || t.Text == "false"):
		return true
	case t.Kind == TokOp && (t.Text == "-" || t.Text == "!"):
		return true
	case t.Kind == TokPunct && t.Text == "(":
		return true
	}
	return false
}

func (p *parser) parseIf() (Stmt, error) {
	kw := p.advance() // if
	if _, err := p.expectPunct("("); err != nil {
		return nil, err
	}
	cond, err := p.parseExpr()
	if err != nil {
		return nil, err
	}
	if _, err := p.expectPunct(")"); err != nil {
		return nil, err
	}
	then, err := p.parseBlock()
	if err != nil {
		return nil, err
	}
	stmt := &IfStmt{
		Pos: Pos{Line: kw.Line, Col: kw.Col, Offset: kw.Offset},
		UID: p.newUID(), Cond: cond, Then: then,
		End: then.End,
	}
	p.skipSeparators()
	if p.atKeyword("else") {
		elseTok := p.advance()
		p.skipSeparators()
		if p.atKeyword("if") {
			// else if 等价于 else { if ... }
			inner, err := p.parseIf()
			if err != nil {
				return nil, err
			}
			stmt.Else = &Block{
				Pos:   Pos{Line: elseTok.Line, Col: elseTok.Col, Offset: elseTok.Offset},
				End:   inner.EndPos(),
				Stmts: []Stmt{inner},
			}
		} else {
			els, err := p.parseBlock()
			if err != nil {
				return nil, err
			}
			stmt.Else = els
			stmt.End = els.End
		}
	}
	return stmt, nil
}

func (p *parser) atKeyword(text string) bool {
	return p.cur().Kind == TokKeyword && p.cur().Text == text
}

// ---------- 表达式（优先级爬升） ----------

func (p *parser) parseExpr() (Expr, error) { return p.parseOr() }

func (p *parser) parseOr() (Expr, error) {
	l, err := p.parseAnd()
	if err != nil {
		return nil, err
	}
	for p.atOp("||") {
		op := p.advance()
		r, err := p.parseAnd()
		if err != nil {
			return nil, err
		}
		l = &BinaryExpr{Pos: l.NodePos(), Op: "||", L: l, R: r}
		_ = op
	}
	return l, nil
}

func (p *parser) parseAnd() (Expr, error) {
	l, err := p.parseEquality()
	if err != nil {
		return nil, err
	}
	for p.atOp("&&") {
		p.advance()
		r, err := p.parseEquality()
		if err != nil {
			return nil, err
		}
		l = &BinaryExpr{Pos: l.NodePos(), Op: "&&", L: l, R: r}
	}
	return l, nil
}

func (p *parser) parseEquality() (Expr, error) {
	l, err := p.parseRel()
	if err != nil {
		return nil, err
	}
	for p.atOp("==") || p.atOp("!=") {
		op := p.advance().Text
		r, err := p.parseRel()
		if err != nil {
			return nil, err
		}
		l = &BinaryExpr{Pos: l.NodePos(), Op: op, L: l, R: r}
	}
	return l, nil
}

func (p *parser) parseRel() (Expr, error) {
	l, err := p.parseAdd()
	if err != nil {
		return nil, err
	}
	for _, op := range []string{"<", "<=", ">", ">="} {
		if p.atOp(op) {
			p.advance()
			r, err := p.parseAdd()
			if err != nil {
				return nil, err
			}
			l = &BinaryExpr{Pos: l.NodePos(), Op: op, L: l, R: r}
			break
		}
	}
	return l, nil
}

func (p *parser) parseAdd() (Expr, error) {
	l, err := p.parseMul()
	if err != nil {
		return nil, err
	}
	for p.atOp("+") || p.atOp("-") {
		op := p.advance().Text
		r, err := p.parseMul()
		if err != nil {
			return nil, err
		}
		l = &BinaryExpr{Pos: l.NodePos(), Op: op, L: l, R: r}
	}
	return l, nil
}

func (p *parser) parseMul() (Expr, error) {
	l, err := p.parseUnary()
	if err != nil {
		return nil, err
	}
	for p.atOp("*") || p.atOp("/") || p.atOp("%") {
		op := p.advance().Text
		r, err := p.parseUnary()
		if err != nil {
			return nil, err
		}
		l = &BinaryExpr{Pos: l.NodePos(), Op: op, L: l, R: r}
	}
	return l, nil
}

func (p *parser) parseUnary() (Expr, error) {
	if p.atOp("!") || p.atOp("-") {
		op := p.advance()
		x, err := p.parseUnary()
		if err != nil {
			return nil, err
		}
		return &UnaryExpr{Pos: Pos{Line: op.Line, Col: op.Col, Offset: op.Offset}, Op: op.Text, X: x}, nil
	}
	return p.parsePrimary()
}

func (p *parser) parsePrimary() (Expr, error) {
	t := p.cur()
	var e Expr
	switch {
	case t.Kind == TokNumber:
		p.advance()
		if t.Int != nil && !inInt64(t.Int) {
			return nil, p.errf(t, "整数字面量 %s 超出有符号 64 位范围", t.Text)
		}
		e = &IntLit{Pos: Pos{Line: t.Line, Col: t.Col, Offset: t.Offset}, Val: new(big.Int).Set(t.Int)}
	case t.Kind == TokKeyword && t.Text == "true":
		p.advance()
		e = &BoolLit{Pos: Pos{Line: t.Line, Col: t.Col, Offset: t.Offset}, Value: true}
	case t.Kind == TokKeyword && t.Text == "false":
		p.advance()
		e = &BoolLit{Pos: Pos{Line: t.Line, Col: t.Col, Offset: t.Offset}, Value: false}
	case t.Kind == TokIdent:
		p.advance()
		e = &Ident{Pos: Pos{Line: t.Line, Col: t.Col, Offset: t.Offset}, Name: t.Text}
	case t.Kind == TokPunct && t.Text == "(":
		p.advance()
		inner, err := p.parseExpr()
		if err != nil {
			return nil, err
		}
		if _, err := p.expectPunct(")"); err != nil {
			return nil, err
		}
		e = inner
	default:
		return nil, p.errf(t, "这里需要表达式，实际遇到 %s", tokenDesc(t))
	}
	// 调用尾缀
	for p.at(TokPunct) && p.cur().Text == "(" {
		call, err := p.parseCallTail(e)
		if err != nil {
			return nil, err
		}
		e = call
	}
	return e, nil
}

func (p *parser) parseCallTail(callee Expr) (Expr, error) {
	open := p.advance() // '('
	var args []Expr
	p.skipSeparators()
	if !(p.at(TokPunct) && p.cur().Text == ")") {
		for {
			arg, err := p.parseExpr()
			if err != nil {
				return nil, err
			}
			args = append(args, arg)
			if p.at(TokPunct) && p.cur().Text == "," {
				p.advance()
				p.skipSeparators()
				continue
			}
			break
		}
	}
	if _, err := p.expectPunct(")"); err != nil {
		return nil, err
	}
	return &CallExpr{Pos: Pos{Line: open.Line, Col: open.Col, Offset: open.Offset}, Callee: callee, Args: args}, nil
}

func (p *parser) atOp(text string) bool {
	return p.cur().Kind == TokOp && p.cur().Text == text
}

func inInt64(v *big.Int) bool {
	return v.IsInt64()
}
