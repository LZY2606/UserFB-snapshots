package macro

import (
	"strconv"
)

// Parse 解析宏源码为顶层指令列表。语法是闭合的函数调用序列：
//
//	指令 := "set" "(" 表达式 "," 表达式 ")"
//	      | "write" "(" 表达式 "," 表达式 ")"
//	      | "read" "(" 表达式 ")"
//	      | "attach" "(" 表达式 ")"
//	表达式 := 拼接项 ("+" 拼接项)*
//	拼接项 := 字面量 | "read" "(" 表达式 ")" | "attach" "(" 表达式 ")" | "(" 表达式 ")"
func Parse(src string) ([]*CallStmt, error) {
	toks, err := lex(src)
	if err != nil {
		return nil, err
	}
	p := &parser{toks: toks}
	var stmts []*CallStmt
	for p.peek().kind != tokEOF {
		t := p.peek()
		if t.kind != tokIdent {
			return nil, &ParseError{Line: t.line, Col: t.col, Msg: "期望一条宏指令（set/write/read/attach）"}
		}
		name := t.val
		if !isDirective(name) {
			return nil, &ParseError{Line: t.line, Col: t.col, Msg: "未知指令 " + strconv.Quote(name) + "；仅允许 set/write/read/attach"}
		}
		p.next() // 消费指令名
		if err := p.expect(tokLParen); err != nil {
			return nil, err
		}
		args, err := p.parseArgs()
		if err != nil {
			return nil, err
		}
		if err := p.expect(tokRParen); err != nil {
			return nil, err
		}
		wantArgs := 1
		if name == "set" || name == "write" {
			wantArgs = 2
		}
		if len(args) != wantArgs {
			return nil, &ParseError{Line: t.line, Col: t.col, Msg: "指令 " + name + " 需要 " + strconv.Itoa(wantArgs) + " 个参数，实际 " + strconv.Itoa(len(args))}
		}
		stmts = append(stmts, &CallStmt{Name: name, Args: args, Line: t.line, Col: t.col})
	}
	if len(stmts) == 0 {
		return nil, &ParseError{Line: 1, Col: 1, Msg: "宏为空：至少需要一条指令"}
	}
	return stmts, nil
}

func isDirective(name string) bool {
	switch name {
	case "set", "write", "read", "attach":
		return true
	}
	return false
}

type parser struct {
	toks []token
	pos  int
}

func (p *parser) peek() token {
	if p.pos >= len(p.toks) {
		return token{kind: tokEOF}
	}
	return p.toks[p.pos]
}

func (p *parser) next() token {
	t := p.peek()
	if p.pos < len(p.toks) {
		p.pos++
	}
	return t
}

func (p *parser) expect(k tokKind) error {
	t := p.peek()
	if t.kind != k {
		want := map[tokKind]string{tokLParen: "(", tokRParen: ")", tokComma: ","}[k]
		if want == "" {
			want = "token"
		}
		return &ParseError{Line: t.line, Col: t.col, Msg: "期望 " + want + "，实际遇到 " + tokenDesc(t)}
	}
	p.next()
	return nil
}

func tokenDesc(t token) string {
	switch t.kind {
	case tokEOF:
		return "源码结尾"
	case tokIdent:
		return "标识符 " + strconv.Quote(t.val)
	case tokString:
		return "字符串"
	case tokNumber:
		return "数字 " + t.val
	default:
		return strconv.Quote(t.val)
	}
}

// parseArgs 解析逗号分隔的参数列表（允许为空，arity 由调用方校验）。
func (p *parser) parseArgs() ([]Expr, error) {
	var args []Expr
	if p.peek().kind == tokRParen {
		return args, nil
	}
	for {
		e, err := p.parseExpr()
		if err != nil {
			return nil, err
		}
		args = append(args, e)
		if p.peek().kind != tokComma {
			break
		}
		p.next() // 消费逗号
		if p.peek().kind == tokRParen {
			return nil, &ParseError{Line: p.peek().line, Col: p.peek().col, Msg: "参数列表末尾多了一个逗号"}
		}
	}
	return args, nil
}

func (p *parser) parseExpr() (Expr, error) {
	first, err := p.parsePrimary()
	if err != nil {
		return nil, err
	}
	parts := []Expr{first}
	line := exprLine(first)
	for p.peek().kind == tokPlus {
		p.next()
		e, err := p.parsePrimary()
		if err != nil {
			return nil, err
		}
		parts = append(parts, e)
	}
	if len(parts) == 1 {
		return first, nil
	}
	return &ConcatExpr{Parts: parts, Line: line}, nil
}

func (p *parser) parsePrimary() (Expr, error) {
	t := p.peek()
	switch t.kind {
	case tokString:
		p.next()
		return &Literal{Kind: LitString, Str: t.val, Line: t.line, Col: t.col}, nil
	case tokNumber:
		p.next()
		n, err := strconv.ParseFloat(t.val, 64)
		if err != nil {
			return nil, &ParseError{Line: t.line, Col: t.col, Msg: "数字无法解析：" + t.val}
		}
		return &Literal{Kind: LitNumber, Num: n, Line: t.line, Col: t.col}, nil
	case tokIdent:
		switch t.val {
		case "true":
			p.next()
			return &Literal{Kind: LitBool, Bool: true, Line: t.line, Col: t.col}, nil
		case "false":
			p.next()
			return &Literal{Kind: LitBool, Bool: false, Line: t.line, Col: t.col}, nil
		case "null":
			p.next()
			return &Literal{Kind: LitNull, Line: t.line, Col: t.col}, nil
		case "read", "attach":
			return p.parseReadCall(t.val, t.line, t.col)
		case "set", "write":
			return nil, &ParseError{Line: t.line, Col: t.col, Msg: t.val + " 是顶层指令，不能作为表达式调用"}
		default:
			return nil, &ParseError{Line: t.line, Col: t.col, Msg: "无法识别的标识符 " + strconv.Quote(t.val) + "；表达式中只允许 read/attach 调用与字面量"}
		}
	case tokLParen:
		p.next()
		e, err := p.parseExpr()
		if err != nil {
			return nil, err
		}
		if err := p.expect(tokRParen); err != nil {
			return nil, err
		}
		return e, nil
	case tokEOF:
		return nil, &ParseError{Line: t.line, Col: t.col, Msg: "表达式意外结束"}
	default:
		return nil, &ParseError{Line: t.line, Col: t.col, Msg: "此处不允许 " + tokenDesc(t)}
	}
}

func (p *parser) parseReadCall(name string, line, col int) (Expr, error) {
	p.next() // 消费 read/attach
	if err := p.expect(tokLParen); err != nil {
		return nil, err
	}
	arg, err := p.parseExpr()
	if err != nil {
		return nil, err
	}
	if err := p.expect(tokRParen); err != nil {
		return nil, err
	}
	return &CallExpr{Name: name, Arg: arg, Line: line, Col: col}, nil
}

func exprLine(e Expr) int {
	switch v := e.(type) {
	case *Literal:
		return v.Line
	case *CallExpr:
		return v.Line
	case *ConcatExpr:
		return v.Line
	}
	return 1
}
