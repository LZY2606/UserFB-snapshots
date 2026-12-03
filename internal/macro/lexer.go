package macro

import (
	"strconv"
	"strings"
	"unicode/utf8"
)

type tokKind int

const (
	tokEOF tokKind = iota
	tokIdent
	tokString
	tokNumber
	tokLParen
	tokRParen
	tokComma
	tokPlus
)

type token struct {
	kind tokKind
	val  string // ident 原文；string 为解码后的值；number 为原文
	line int
	col  int
}

type lexer struct {
	src  string
	pos  int
	line int
	col  int
	toks []token
}

// lex 把宏源码切成 token 流。换行与空白仅作为分隔；注释支持 "#" 与 "//"。
func lex(src string) ([]token, error) {
	l := &lexer{src: src, line: 1, col: 1}
	for l.pos < len(l.src) {
		r, size := utf8.DecodeRuneInString(l.src[l.pos:])
		switch {
		case r == '\n':
			l.advance(size)
			l.line++
			l.col = 1
		case r == ' ' || r == '\t' || r == '\r':
			l.advance(size)
		case r == '#' || (r == '/' && l.peekRune() == '/'):
			l.skipComment(r)
		case r == '"' || r == '`':
			if err := l.lexString(r); err != nil {
				return nil, err
			}
		case r >= '0' && r <= '9':
			l.lexNumber()
		case r == '-' && l.peekRune() >= '0' && l.peekRune() <= '9':
			l.lexNumber()
		case isIdentStart(r):
			l.lexIdent()
		case r == '(':
			l.emit(tokLParen, "(", l.line, l.col)
			l.advance(size)
		case r == ')':
			l.emit(tokRParen, ")", l.line, l.col)
			l.advance(size)
		case r == ',':
			l.emit(tokComma, ",", l.line, l.col)
			l.advance(size)
		case r == '+':
			l.emit(tokPlus, "+", l.line, l.col)
			l.advance(size)
		default:
			return nil, &ParseError{Line: l.line, Col: l.col, Msg: "不支持的字符 " + strconv.QuoteRune(r)}
		}
	}
	l.toks = append(l.toks, token{kind: tokEOF, line: l.line, col: l.col})
	return l.toks, nil
}

func (l *lexer) advance(size int) {
	l.pos += size
	l.col++
}

func (l *lexer) peekRune() rune {
	if l.pos+1 >= len(l.src) {
		return 0
	}
	r, _ := utf8.DecodeRuneInString(l.src[l.pos+1:])
	return r
}

func (l *lexer) emit(k tokKind, val string, line, col int) {
	l.toks = append(l.toks, token{kind: k, val: val, line: line, col: col})
}

func (l *lexer) skipComment(first rune) {
	if first == '#' {
		l.advance(1)
	} else {
		l.advance(1) // first '/'
		l.advance(1) // second '/'
	}
	for l.pos < len(l.src) && l.src[l.pos] != '\n' {
		l.advance(1)
	}
}

func (l *lexer) lexString(quote rune) error {
	line, col := l.line, l.col
	l.advance(1) // opening quote
	var raw strings.Builder
	raw.WriteRune(quote)
	closed := false
	for l.pos < len(l.src) {
		r, size := utf8.DecodeRuneInString(l.src[l.pos:])
		if r == '\n' {
			l.line++
			l.col = 1
		} else {
			l.col++
		}
		raw.WriteRune(r)
		l.pos += size
		if r == quote {
			closed = true
			break
		}
		if quote == '"' && r == '\\' && l.pos < len(l.src) {
			// 保留转义序列给 strconv.Unquote 处理
			r2, s2 := utf8.DecodeRuneInString(l.src[l.pos:])
			if r2 == '\n' {
				l.line++
				l.col = 1
			} else {
				l.col++
			}
			raw.WriteRune(r2)
			l.pos += s2
		}
	}
	if !closed {
		return &ParseError{Line: line, Col: col, Msg: "字符串没有闭合"}
	}
	quoted := raw.String()
	var value string
	if quote == '`' {
		value = quoted[1 : len(quoted)-1] // 原始字符串，不处理转义
	} else {
		unq, err := strconv.Unquote(quoted)
		if err != nil {
			return &ParseError{Line: line, Col: col, Msg: "字符串转义无效：" + err.Error()}
		}
		value = unq
	}
	l.toks = append(l.toks, token{kind: tokString, val: value, line: line, col: col})
	return nil
}

func (l *lexer) lexNumber() {
	line, col := l.line, l.col
	start := l.pos
	if l.src[l.pos] == '-' {
		l.advance(1)
	}
	for l.pos < len(l.src) && isDigit(l.src[l.pos]) {
		l.advance(1)
	}
	if l.pos < len(l.src) && l.src[l.pos] == '.' {
		l.advance(1)
		for l.pos < len(l.src) && isDigit(l.src[l.pos]) {
			l.advance(1)
		}
	}
	if l.pos < len(l.src) && (l.src[l.pos] == 'e' || l.src[l.pos] == 'E') {
		l.advance(1)
		if l.pos < len(l.src) && (l.src[l.pos] == '+' || l.src[l.pos] == '-') {
			l.advance(1)
		}
		for l.pos < len(l.src) && isDigit(l.src[l.pos]) {
			l.advance(1)
		}
	}
	l.toks = append(l.toks, token{kind: tokNumber, val: l.src[start:l.pos], line: line, col: col})
}

func (l *lexer) lexIdent() {
	line, col := l.line, l.col
	start := l.pos
	for l.pos < len(l.src) {
		r, size := utf8.DecodeRuneInString(l.src[l.pos:])
		if isIdentPart(r) {
			l.advance(size)
		} else {
			break
		}
	}
	l.toks = append(l.toks, token{kind: tokIdent, val: l.src[start:l.pos], line: line, col: col})
}

func isDigit(b byte) bool { return b >= '0' && b <= '9' }

func isIdentStart(r rune) bool {
	return r == '_' || (r >= 'A' && r <= 'Z') || (r >= 'a' && r <= 'z')
}

func isIdentPart(r rune) bool {
	return isIdentStart(r) || (r >= '0' && r <= '9') || r == '-'
}
