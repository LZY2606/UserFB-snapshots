// Package expr implements the deliberately small integer expression language
// used by the notebook. It supports signed 32-bit integer literals, unit ID
// references, +, -, *, parentheses and unary signs. There is no way to run
// arbitrary code.
package expr

import (
	"fmt"
	"math"
	"sort"
	"strconv"
	"strings"
)

// Program is a parsed expression plus the deduplicated, ordered list of unit
// IDs it references.
type Program struct {
	Root Node
	Refs []string
	Text string
}

// Node is an expression AST node.
type Node interface{ node() }

type IntLit struct {
	Value int64
	Pos   int
}

type Ref struct {
	ID  string
	Pos int
}

type Unary struct {
	Op  byte
	X   Node
	Pos int
}

type Binary struct {
	Op   byte
	X, Y Node
	Pos  int
}

func (*IntLit) node() {}
func (*Ref) node()    {}
func (*Unary) node()  {}
func (*Binary) node() {}

// ParseError reports a zero-based byte offset and a readable message.
type ParseError struct {
	Pos int
	Msg string
}

func (e *ParseError) Error() string {
	return fmt.Sprintf("expression error at %d: %s", e.Pos, e.Msg)
}

// EvalError is a runtime failure (overflow).
type EvalError struct{ Msg string }

func (e *EvalError) Error() string { return e.Msg }

var errOverflow = &EvalError{Msg: "integer overflow (signed 32-bit)"}

const (
	minInt32 = math.MinInt32
	maxInt32 = math.MaxInt32
)

type tokenKind int

const (
	tokEOF tokenKind = iota
	tokInt
	tokID
	tokOp
)

type token struct {
	kind tokenKind
	text string
	pos  int
}

type lexer struct {
	src string
	i   int
}

func isLetter(c byte) bool { return c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' }
func isDigit(c byte) bool  { return c >= '0' && c <= '9' }
func isIDPart(c byte) bool { return isLetter(c) || isDigit(c) || c == '_' }

func (l *lexer) next() (token, error) {
	for l.i < len(l.src) && (l.src[l.i] == ' ' || l.src[l.i] == '\t' || l.src[l.i] == '\n' || l.src[l.i] == '\r') {
		l.i++
	}
	if l.i >= len(l.src) {
		return token{kind: tokEOF, pos: len(l.src)}, nil
	}
	start := l.i
	c := l.src[l.i]
	switch {
	case isDigit(c):
		l.i++
		for l.i < len(l.src) && isDigit(l.src[l.i]) {
			l.i++
		}
		// A digit run immediately followed by an identifier is a malformed
		// token (e.g. "2a"), not an integer followed by a reference.
		if l.i < len(l.src) && isIDPart(l.src[l.i]) {
			return token{}, &ParseError{Pos: start, Msg: "malformed token starting with a digit"}
		}
		return token{kind: tokInt, text: l.src[start:l.i], pos: start}, nil
	case isLetter(c):
		l.i++
		for l.i < len(l.src) && isIDPart(l.src[l.i]) {
			l.i++
		}
		return token{kind: tokID, text: l.src[start:l.i], pos: start}, nil
	case c == '+' || c == '-' || c == '*' || c == '(' || c == ')':
		l.i++
		return token{kind: tokOp, text: string(c), pos: start}, nil
	}
	return token{}, &ParseError{Pos: start, Msg: fmt.Sprintf("unexpected character %q", string(c))}
}

// Parse parses src. IDs are ASCII-letter-started alphanumeric/underscore.
func Parse(src string) (*Program, error) {
	l := &lexer{src: src}
	tok, err := l.next()
	if err != nil {
		return nil, err
	}
	if tok.kind == tokEOF {
		return nil, &ParseError{Pos: 0, Msg: "empty expression"}
	}
	root, trailing, err := parseExpr(l, tok)
	if err != nil {
		return nil, err
	}
	if trailing.kind != tokEOF {
		return nil, &ParseError{Pos: trailing.pos, Msg: fmt.Sprintf("unexpected token %q", trailing.text)}
	}
	refs := collectRefs(root)
	return &Program{Root: root, Refs: refs, Text: src}, nil
}

type parser struct {
	l   *lexer
	tok token
}

func nextToken(p *parser) error {
	t, err := p.l.next()
	if err != nil {
		return err
	}
	p.tok = t
	return nil
}

func parseExpr(l *lexer, first token) (Node, token, error) {
	p := &parser{l: l, tok: first}
	n, err := parseSum(p)
	if err != nil {
		return nil, token{}, err
	}
	return n, p.tok, nil
}

func parseSum(p *parser) (Node, error) {
	left, err := parseProduct(p)
	if err != nil {
		return nil, err
	}
	for p.tok.kind == tokOp && (p.tok.text == "+" || p.tok.text == "-") {
		op := p.tok
		if err := nextToken(p); err != nil {
			return nil, err
		}
		right, err := parseProduct(p)
		if err != nil {
			return nil, err
		}
		left = &Binary{Op: op.text[0], X: left, Y: right, Pos: op.pos}
	}
	return left, nil
}

func parseProduct(p *parser) (Node, error) {
	left, err := parseUnary(p)
	if err != nil {
		return nil, err
	}
	for p.tok.kind == tokOp && p.tok.text == "*" {
		op := p.tok
		if err := nextToken(p); err != nil {
			return nil, err
		}
		right, err := parseUnary(p)
		if err != nil {
			return nil, err
		}
		left = &Binary{Op: '*', X: left, Y: right, Pos: op.pos}
	}
	return left, nil
}

func parseUnary(p *parser) (Node, error) {
	if p.tok.kind == tokOp && (p.tok.text == "+" || p.tok.text == "-") {
		op := p.tok
		if err := nextToken(p); err != nil {
			return nil, err
		}
		x, err := parseUnary(p)
		if err != nil {
			return nil, err
		}
		// Fold "-2147483648": the positive literal is out of range, but the
		// negated value is exactly minInt32.
		if lit, ok := x.(*IntLit); ok && op.text == "-" && lit.Value == maxInt32+1 {
			return &IntLit{Value: minInt32, Pos: op.pos}, nil
		}
		return &Unary{Op: op.text[0], X: x, Pos: op.pos}, nil
	}
	return parsePrimary(p)
}

func parsePrimary(p *parser) (Node, error) {
	switch {
	case p.tok.kind == tokInt:
		v, err := strconv.ParseInt(p.tok.text, 10, 64)
		if err != nil {
			return nil, &ParseError{Pos: p.tok.pos, Msg: "integer literal out of range"}
		}
		// 2147483648 is accepted by the lexer only so that the most negative
		// signed 32-bit literal "-2147483648" can be written; used positively
		// it is rejected during evaluation.
		if v > maxInt32+1 {
			return nil, &ParseError{Pos: p.tok.pos, Msg: "integer literal out of signed 32-bit range"}
		}
		n := &IntLit{Value: v, Pos: p.tok.pos}
		return n, nextToken(p)
	case p.tok.kind == tokID:
		n := &Ref{ID: p.tok.text, Pos: p.tok.pos}
		return n, nextToken(p)
	case p.tok.kind == tokOp && p.tok.text == "(":
		if err := nextToken(p); err != nil {
			return nil, err
		}
		n, err := parseSum(p)
		if err != nil {
			return nil, err
		}
		if p.tok.kind != tokOp || p.tok.text != ")" {
			return nil, &ParseError{Pos: p.tok.pos, Msg: "expected ')'"}
		}
		return n, nextToken(p)
	case p.tok.kind == tokEOF:
		return nil, &ParseError{Pos: p.tok.pos, Msg: "unexpected end of expression"}
	default:
		return nil, &ParseError{Pos: p.tok.pos, Msg: fmt.Sprintf("unexpected token %q", p.tok.text)}
	}
}

func collectRefs(n Node) []string {
	set := map[string]bool{}
	var walk func(Node)
	walk = func(n Node) {
		switch x := n.(type) {
		case *IntLit:
		case *Ref:
			set[x.ID] = true
		case *Unary:
			walk(x.X)
		case *Binary:
			walk(x.X)
			walk(x.Y)
		}
	}
	walk(n)
	out := make([]string, 0, len(set))
	for id := range set {
		out = append(out, id)
	}
	sort.Strings(out)
	return out
}

func addNode(n Node) string {
	switch x := n.(type) {
	case *IntLit:
		return strconv.FormatInt(x.Value, 10)
	case *Ref:
		return x.ID
	case *Unary:
		return string(x.Op) + "(" + addNode(x.X) + ")"
	case *Binary:
		return "(" + addNode(x.X) + " " + string(x.Op) + " " + addNode(x.Y) + ")"
	}
	return ""
}

// AddNode renders n with explicit parentheses for the "add node" UI action.
func (p *Program) AddNode() string { return addNode(p.Root) }

// Normalize returns a canonical form used by the structure hash.
func Normalize(src string) (string, error) {
	p, err := Parse(src)
	if err != nil {
		return "", err
	}
	return p.AddNode(), nil
}

// Eval evaluates the program, resolving unit references through lookup.
// All arithmetic is done in int64 then checked against signed 32-bit range,
// so intermediate overflow is also a failure rather than a wrap-around.
func (p *Program) Eval(lookup func(id string) (int64, error)) (int64, error) {
	return evalNode(p.Root, lookup)
}

func evalNode(n Node, lookup func(string) (int64, error)) (int64, error) {
	switch x := n.(type) {
	case *IntLit:
		if x.Value < minInt32 || x.Value > maxInt32 {
			return 0, errOverflow
		}
		return x.Value, nil
	case *Ref:
		return lookup(x.ID)
	case *Unary:
		v, err := evalNode(x.X, lookup)
		if err != nil {
			return 0, err
		}
		if x.Op == '-' {
			if v == minInt32 {
				return 0, errOverflow
			}
			v = -v
		}
		return v, nil
	case *Binary:
		a, err := evalNode(x.X, lookup)
		if err != nil {
			return 0, err
		}
		b, err := evalNode(x.Y, lookup)
		if err != nil {
			return 0, err
		}
		var r int64
		switch x.Op {
		case '+':
			r = a + b
		case '-':
			r = a - b
		case '*':
			r = a * b
		}
		if r < minInt32 || r > maxInt32 {
			return 0, errOverflow
		}
		return r, nil
	}
	return 0, &EvalError{Msg: "invalid expression node"}
}

// MustParse is a convenience for tests; it panics on bad input.
func MustParse(src string) *Program {
	p, err := Parse(src)
	if err != nil {
		panic(err)
	}
	return p
}

// Trim is exposed for small helpers and keeps whitespace handling consistent.
func Trim(s string) string { return strings.TrimSpace(s) }
