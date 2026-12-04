// Package macro 实现文档宏的受限解释器。
//
// 宏是逐行的调用式指令，白名单只有四个：
//
//	read(field)              读取当前文档字段（在文档副本上顺序求值）
//	set(field, value)        设置文档字段
//	write(relativePath, bytes)  在工作区内创建一个新文件
//	attach(id)               引用文档清单中已授予的附件
//
// 字符串支持 "..." 与 \n \r \t \\ \" \' \uXXXX 转义；
// 字符串之间用 + 拼接；裸标识符按字面量名称处理（如 read(title) 等价 read("title")）。
// 解释器不提供任何系统命令、网络、文件系统遍历或反射入口；
// 所有路径与附件的授权校验由 workbench 层在计划阶段完成。
package macro

import (
	"fmt"
	"strings"
	"unicode/utf8"
)

// 指令名常量。
const (
	NameRead   = "read"
	NameSet    = "set"
	NameWrite  = "write"
	NameAttach = "attach"
)

// Error 是带行号的解释器错误，消息面向最终用户（中文）。
type Error struct {
	Line int    `json:"line"`
	Col  int    `json:"col"`
	Msg  string `json:"message"`
}

func (e *Error) Error() string {
	if e.Line > 0 {
		return fmt.Sprintf("宏第 %d 行：%s", e.Line, e.Msg)
	}
	return e.Msg
}

func macroError(line, col int, format string, args ...any) *Error {
	return &Error{Line: line, Col: col, Msg: fmt.Sprintf(format, args...)}
}

// ---------- 词法 ----------

type tokenKind int

const (
	tokEOF tokenKind = iota
	tokIdent
	tokString
	tokLParen
	tokRParen
	tokComma
	tokPlus
)

type token struct {
	kind tokenKind
	lit  string
	line int
	col  int
}

type lexer struct {
	src  string
	line int
	pos  int // byte offset
	col  int // 1-based column (rune-ish; inputs are mostly ASCII syntax)
}

func lexLine(line string, lineNo int) ([]token, *Error) {
	l := &lexer{src: line, line: lineNo, col: 1}
	var toks []token
	for l.pos < len(l.src) {
		ch := l.src[l.pos]
		switch {
		case ch == ' ' || ch == '\t':
			l.advance()
		case ch == '(':
			toks = append(toks, token{tokLParen, "(", lineNo, l.col})
			l.advance()
		case ch == ')':
			toks = append(toks, token{tokRParen, ")", lineNo, l.col})
			l.advance()
		case ch == ',':
			toks = append(toks, token{tokComma, ",", lineNo, l.col})
			l.advance()
		case ch == '+':
			toks = append(toks, token{tokPlus, "+", lineNo, l.col})
			l.advance()
		case ch == '"':
			tok, err := l.lexString()
			if err != nil {
				return nil, err
			}
			toks = append(toks, tok)
		case isIdentStart(ch):
			toks = append(toks, l.lexIdent())
		default:
			return nil, macroError(lineNo, l.col, "无法识别的字符 %q；宏只允许字母、数字、引号、( ) , +", string(ch))
		}
	}
	toks = append(toks, token{tokEOF, "", lineNo, l.col})
	return toks, nil
}

func (l *lexer) advance() byte {
	ch := l.src[l.pos]
	l.pos++
	if ch >= utf8.RuneSelf {
		_, size := utf8.DecodeRuneInString(l.src[l.pos-1:])
		l.col += size
	} else {
		l.col++
	}
	return ch
}

func isIdentStart(ch byte) bool {
	return ch == '_' || ch == '-' || ch == '.' || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')
}

func isIdentPart(ch byte) bool {
	return isIdentStart(ch) || (ch >= '0' && ch <= '9')
}

func (l *lexer) lexIdent() token {
	startCol := l.col
	start := l.pos
	for l.pos < len(l.src) && isIdentPart(l.src[l.pos]) {
		l.advance()
	}
	return token{tokIdent, l.src[start:l.pos], l.line, startCol}
}

func (l *lexer) lexString() (token, *Error) {
	startCol := l.col
	l.advance() // 消耗开引号
	var sb strings.Builder
	for l.pos < len(l.src) {
		ch := l.src[l.pos]
		if ch == '"' {
			l.advance()
			return token{tokString, sb.String(), l.line, startCol}, nil
		}
		if ch == '\\' {
			l.advance()
			if l.pos >= len(l.src) {
				return token{}, macroError(l.line, l.col, "字符串转义未完成")
			}
			esc := l.src[l.pos]
			l.advance()
			switch esc {
			case 'n':
				sb.WriteByte('\n')
			case 'r':
				sb.WriteByte('\r')
			case 't':
				sb.WriteByte('\t')
			case '\\':
				sb.WriteByte('\\')
			case '"':
				sb.WriteByte('"')
			case '\'':
				sb.WriteByte('\'')
			case 'u':
				if l.pos+4 > len(l.src) {
					return token{}, macroError(l.line, l.col, `\u 转义后需要 4 位十六进制数`)
				}
				hex := l.src[l.pos : l.pos+4]
				r, err := parseHex4(hex)
				if err != nil {
					return token{}, macroError(l.line, l.col, `无效的 \u 转义 %q`, hex)
				}
				l.pos += 4
				l.col += 4
				sb.WriteRune(r)
			default:
				return token{}, macroError(l.line, l.col, "不支持的字符串转义 \\%c", esc)
			}
			continue
		}
		// 普通字符（含 UTF-8 多字节）
		_, size := utf8.DecodeRuneInString(l.src[l.pos:])
		sb.WriteString(l.src[l.pos : l.pos+size])
		l.pos += size
		l.col += size
	}
	return token{}, macroError(l.line, startCol, "字符串缺少结束引号")
}

func parseHex4(s string) (rune, error) {
	var r rune
	for _, ch := range s {
		r <<= 4
		switch {
		case ch >= '0' && ch <= '9':
			r += rune(ch - '0')
		case ch >= 'a' && ch <= 'f':
			r += rune(ch-'a') + 10
		case ch >= 'A' && ch <= 'F':
			r += rune(ch-'A') + 10
		default:
			return 0, fmt.Errorf("bad hex")
		}
	}
	return r, nil
}

// ---------- 语法 ----------

// Expr 是表达式节点。
type Expr interface{ exprNode() }

// StringLit 字符串字面量。
type StringLit struct {
	Value string
	Line  int
	Col   int
}

func (*StringLit) exprNode() {}

// IdentExpr 裸标识符；在本语言中按字面名称处理（字段名 / 附件 id / 路径片段）。
type IdentExpr struct {
	Name string
	Line int
	Col  int
}

func (*IdentExpr) exprNode() {}

// ConcatExpr 由 + 连接的若干表达式。
type ConcatExpr struct {
	Parts []Expr
	Line  int
}

func (*ConcatExpr) exprNode() {}

// CallExpr 调用，如 read("title")、write("p", "b")。
type CallExpr struct {
	Name     string
	NameLine int
	NameCol  int
	Args     []Expr
	Line     int
}

func (*CallExpr) exprNode() {}

// Stmt 是一条顶层指令语句（仅 set / write）。
type Stmt struct {
	Name string // set | write
	Call *CallExpr
	Line int
}

type parser struct {
	toks []token
	idx  int
}

func (p *parser) peek() token { return p.toks[p.idx] }
func (p *parser) next() token {
	t := p.toks[p.idx]
	if p.idx < len(p.toks)-1 {
		p.idx++
	}
	return t
}

// Parse 解析整份宏源码。注释行（# 或 // 开头）与空行被忽略。
func Parse(source string) ([]*Stmt, *Error) {
	lines := strings.Split(source, "\n")
	var stmts []*Stmt
	for i, raw := range lines {
		lineNo := i + 1
		trimmed := strings.TrimLeft(raw, " \t\r")
		if trimmed == "" || strings.HasPrefix(trimmed, "#") || strings.HasPrefix(trimmed, "//") {
			continue
		}
		// 去掉行尾 \r（Windows 换行）。
		line := strings.TrimRight(raw, "\r")
		toks, err := lexLine(line, lineNo)
		if err != nil {
			return nil, err
		}
		p := &parser{toks: toks}
		expr, perr := p.parseConcat()
		if perr != nil {
			return nil, perr
		}
		if t := p.peek(); t.kind != tokEOF {
			return nil, macroError(lineNo, t.col, "语句末尾有无法解析的多余内容 %q", t.lit)
		}
		call, ok := expr.(*CallExpr)
		if !ok {
			return nil, macroError(lineNo, 1, "每条指令必须是 set(...) 或 write(...) 调用；read/attach 只能用在参数表达式中")
		}
		switch call.Name {
		case NameSet:
			if len(call.Args) != 2 {
				return nil, macroError(lineNo, call.NameCol, "set 指令需要恰好 2 个参数：set(字段名, 值)，当前为 %d 个", len(call.Args))
			}
			stmts = append(stmts, &Stmt{Name: NameSet, Call: call, Line: lineNo})
		case NameWrite:
			if len(call.Args) != 2 {
				return nil, macroError(lineNo, call.NameCol, "write 指令需要恰好 2 个参数：write(工作区相对路径, 内容)，当前为 %d 个", len(call.Args))
			}
			stmts = append(stmts, &Stmt{Name: NameWrite, Call: call, Line: lineNo})
		case NameRead, NameAttach:
			return nil, macroError(lineNo, call.NameCol, "%s 是读取表达式，不能单独作为语句；请在 set/write 的参数中调用", call.Name)
		default:
			return nil, macroError(lineNo, call.NameCol,
				"未知指令 %q：本工作台只允许 read(field)、set(field,value)、write(relativePath,bytes)、attach(id)，不存在系统命令或网络指令",
				call.Name)
		}
	}
	return stmts, nil
}

func (p *parser) parseConcat() (Expr, *Error) {
	first, err := p.parsePrimary()
	if err != nil {
		return nil, err
	}
	parts := []Expr{first}
	line := firstLine(first)
	for p.peek().kind == tokPlus {
		p.next()
		part, err := p.parsePrimary()
		if err != nil {
			return nil, err
		}
		parts = append(parts, part)
	}
	if len(parts) == 1 {
		return first, nil
	}
	return &ConcatExpr{Parts: parts, Line: line}, nil
}

func firstLine(e Expr) int {
	switch v := e.(type) {
	case *StringLit:
		return v.Line
	case *IdentExpr:
		return v.Line
	case *CallExpr:
		return v.Line
	case *ConcatExpr:
		return v.Line
	}
	return 0
}

func (p *parser) parsePrimary() (Expr, *Error) {
	t := p.peek()
	switch t.kind {
	case tokString:
		p.next()
		return &StringLit{Value: t.lit, Line: t.line, Col: t.col}, nil
	case tokIdent:
		// 前瞻：标识符后紧跟 ( 则为调用。
		if p.idx+1 < len(p.toks) && p.toks[p.idx+1].kind == tokLParen {
			return p.parseCall(t)
		}
		p.next()
		return &IdentExpr{Name: t.lit, Line: t.line, Col: t.col}, nil
	case tokLParen:
		p.next()
		e, err := p.parseConcat()
		if err != nil {
			return nil, err
		}
		if rt := p.peek(); rt.kind != tokRParen {
			return nil, macroError(t.line, t.col, "括号缺少右 )")
		}
		p.next()
		return e, nil
	case tokRParen:
		return nil, macroError(t.line, t.col, "出现多余的右括号 )")
	case tokComma:
		return nil, macroError(t.line, t.col, "参数位置出现多余的逗号 ,")
	case tokPlus:
		return nil, macroError(t.line, t.col, "加号 + 前缺少表达式")
	case tokEOF:
		return nil, macroError(t.line, t.col, "表达式不完整，意外结束")
	default:
		return nil, macroError(t.line, t.col, "意外的记号 %q", t.lit)
	}
}

func (p *parser) parseCall(nameTok token) (Expr, *Error) {
	p.next() // 消耗标识符
	p.next() // 消耗 (
	call := &CallExpr{Name: nameTok.lit, NameLine: nameTok.line, NameCol: nameTok.col, Line: nameTok.line}
	if p.peek().kind == tokRParen {
		p.next()
		return call, nil
	}
	for {
		arg, err := p.parseConcat()
		if err != nil {
			return nil, err
		}
		call.Args = append(call.Args, arg)
		t := p.peek()
		if t.kind == tokComma {
			p.next()
			if p.peek().kind == tokRParen {
				return nil, macroError(t.line, t.col, "调用 %s 的参数列表末尾有多余逗号", call.Name)
			}
			continue
		}
		if t.kind == tokRParen {
			p.next()
			return call, nil
		}
		return nil, macroError(t.line, t.col, "调用 %s 的参数之间需要逗号，遇到 %q", call.Name, t.lit)
	}
}
