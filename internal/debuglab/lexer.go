package debuglab

import (
	"fmt"
	"math/big"
	"unicode"
	"unicode/utf8"
)

// TokenKind 是受限语言词法单元的类别。
type TokenKind int

const (
	TokEOF TokenKind = iota
	TokNL
	TokSemi
	TokIdent
	TokNumber
	TokKeyword
	TokOp
	TokPunct
)

// Token 保留源码位置，错误定位与断点语句映射都依赖它。
type Token struct {
	Kind   TokenKind
	Text   string
	Line   int // 1-based
	Col    int // 1-based（rune 列）
	Offset int // 0-based 字节偏移
	Int    *big.Int
}

// LexError 表示词法错误。
type LexError struct {
	Line int
	Col  int
	Msg  string
}

func (e *LexError) Error() string {
	return fmt.Sprintf("词法错误（第 %d 行第 %d 列）：%s", e.Line, e.Col, e.Msg)
}

type lexer struct {
	src  string
	pos  int // 字节偏移
	line int
	col  int
}

// Lex 把源码切分为 token 流；遇到非法字符立即返回错误。
func Lex(src string) ([]Token, error) {
	l := &lexer{src: src, line: 1, col: 1}
	var toks []Token
	for {
		t, err := l.next()
		if err != nil {
			return nil, err
		}
		toks = append(toks, t)
		if t.Kind == TokEOF {
			return toks, nil
		}
	}
}

func (l *lexer) next() (Token, error) {
	for l.pos < len(l.src) {
		ch, size := utf8.DecodeRuneInString(l.src[l.pos:])
		switch {
		case ch == '\n':
			t := l.token(TokNL, "\n")
			l.advance(size)
			l.line++
			l.col = 1
			return t, nil
		case ch == '\r':
			l.advance(size)
			continue
		case ch == ' ' || ch == '\t':
			l.advance(size)
			continue
		case ch == '/':
			if l.pos+1 < len(l.src) && l.src[l.pos+1] == '/' {
				l.skipLineComment()
				continue
			}
			if l.pos+1 < len(l.src) && l.src[l.pos+1] == '*' {
				if err := l.skipBlockComment(); err != nil {
					return Token{}, err
				}
				continue
			}
			return l.operator(), nil
		case ch >= '0' && ch <= '9':
			return l.number(), nil
		case isIdentStart(ch):
			return l.ident(), nil
		case isPunct(ch):
			t := l.token(TokPunct, string(ch))
			l.advance(size)
			return t, nil
		case isOpStart(ch):
			return l.operator(), nil
		default:
			return Token{}, &LexError{Line: l.line, Col: l.col, Msg: fmt.Sprintf("非法字符 %q", ch)}
		}
	}
	return l.token(TokEOF, ""), nil
}

func (l *lexer) token(kind TokenKind, text string) Token {
	return Token{Kind: kind, Text: text, Line: l.line, Col: l.col, Offset: l.pos}
}

// advance 消费 n 个字节，并按 rune 计列。
func (l *lexer) advance(n int) {
	l.pos += n
	l.col++
}

func (l *lexer) skipLineComment() {
	for l.pos < len(l.src) {
		ch, size := utf8.DecodeRuneInString(l.src[l.pos:])
		if ch == '\n' {
			return
		}
		l.advance(size)
	}
}

func (l *lexer) skipBlockComment() error {
	startLine, startCol := l.line, l.col
	l.advance(2) // '/' '*'
	for l.pos < len(l.src) {
		if l.src[l.pos] == '*' && l.pos+1 < len(l.src) && l.src[l.pos+1] == '/' {
			l.advance(2)
			return nil
		}
		ch, size := utf8.DecodeRuneInString(l.src[l.pos:])
		if ch == '\n' {
			l.pos += size
			l.line++
			l.col = 1
		} else {
			l.advance(size)
		}
	}
	return &LexError{Line: startLine, Col: startCol, Msg: "块注释没有闭合"}
}

func (l *lexer) number() Token {
	start := l.pos
	startLine, startCol := l.line, l.col
	isHex := false
	if l.src[l.pos] == '0' && l.pos+1 < len(l.src) && (l.src[l.pos+1] == 'x' || l.src[l.pos+1] == 'X') {
		isHex = true
		l.advance(2)
	}
	digitsStart := l.pos
	for l.pos < len(l.src) {
		ch, size := utf8.DecodeRuneInString(l.src[l.pos:])
		if isHex {
			if !((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F')) {
				break
			}
		} else if ch < '0' || ch > '9' {
			break
		}
		l.advance(size)
	}
	text := l.src[digitsStart:l.pos]
	raw := l.src[start:l.pos]
	t := Token{Kind: TokNumber, Text: raw, Line: startLine, Col: startCol, Offset: start}
	v := new(big.Int)
	if isHex {
		v.SetString(text, 16)
	} else {
		v.SetString(text, 10)
	}
	t.Int = v
	return t
}

func (l *lexer) ident() Token {
	start := l.pos
	startLine, startCol := l.line, l.col
	for l.pos < len(l.src) {
		ch, size := utf8.DecodeRuneInString(l.src[l.pos:])
		if !isIdentPart(ch) {
			break
		}
		l.advance(size)
	}
	text := l.src[start:l.pos]
	kind := TokIdent
	if isKeyword(text) {
		kind = TokKeyword
	}
	return Token{Kind: kind, Text: text, Line: startLine, Col: startCol, Offset: start}
}

func (l *lexer) operator() Token {
	start := l.pos
	startLine, startCol := l.line, l.col
	if l.pos+1 < len(l.src) {
		two := l.src[l.pos : l.pos+2]
		switch two {
		case "==", "!=", "<=", ">=", "&&", "||", ":=":
			l.advance(2)
			return Token{Kind: TokOp, Text: two, Line: startLine, Col: startCol, Offset: start}
		}
	}
	_, size := utf8.DecodeRuneInString(l.src[l.pos:])
	ch := l.src[l.pos : l.pos+size]
	l.advance(size)
	return Token{Kind: TokOp, Text: ch, Line: startLine, Col: startCol, Offset: start}
}

func isIdentStart(ch rune) bool {
	return ch == '_' || unicode.IsLetter(ch)
}

func isIdentPart(ch rune) bool {
	return isIdentStart(ch) || unicode.IsDigit(ch)
}

func isPunct(ch rune) bool {
	switch ch {
	case '(', ')', '{', '}', ',', ';':
		return true
	}
	return false
}

func isOpStart(ch rune) bool {
	switch ch {
	case '+', '-', '*', '/', '%', '<', '>', '=', '!', '&', '|', ':':
		return true
	}
	return false
}

func isKeyword(s string) bool {
	switch s {
	case "let", "fn", "if", "else", "return", "true", "false":
		return true
	}
	return false
}
