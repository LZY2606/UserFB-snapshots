package lang

import (
	"fmt"
	"strings"
	"unicode"
)

// CondExpr is a evaluated boolean expression over read-only flags.
type CondExpr interface {
	Eval(vals map[string]bool) bool
	refs() []string
}

type litExpr struct{ V bool }

func (e litExpr) Eval(map[string]bool) bool { return e.V }
func (e litExpr) refs() []string            { return nil }

type flagExpr struct{ Name string }

func (e flagExpr) Eval(v map[string]bool) bool { return v[e.Name] }
func (e flagExpr) refs() []string              { return []string{e.Name} }

type notExpr struct{ E CondExpr }

func (e notExpr) Eval(v map[string]bool) bool { return !e.E.Eval(v) }
func (e notExpr) refs() []string              { return e.E.refs() }

type binExpr struct {
	Op      string // "and" | "or"
	L, R    CondExpr
}

func (e binExpr) Eval(v map[string]bool) bool {
	if e.Op == "and" {
		return e.L.Eval(v) && e.R.Eval(v)
	}
	return e.L.Eval(v) || e.R.Eval(v)
}
func (e binExpr) refs() []string {
	return append(append([]string{}, e.L.refs()...), e.R.refs()...)
}

// Cond is a parsed condition with its source text and referenced flags.
type Cond struct {
	Raw  string
	Expr CondExpr
	Refs []string
}

// ParseCond parses the small condition grammar:
//
//	cond   := or
//	or     := and ("or" and)*
//	and    := not ("and" not)*
//	not    := "not" not | primary
//	primary:= "(" cond ")" | ident | true | false
func ParseCond(raw string) (*Cond, error) {
	p := &condParser{src: strings.TrimSpace(raw)}
	if p.src == "" {
		return nil, fmt.Errorf("条件为空")
	}
	expr, err := p.parseOr()
	if err != nil {
		return nil, err
	}
	p.skipWS()
	if p.pos < len(p.src) {
		return nil, fmt.Errorf("条件「%s」在位置 %d 附近有多余内容", raw, p.pos+1)
	}
	refs := uniqueSortedRefs(expr.refs())
	return &Cond{Raw: raw, Expr: expr, Refs: refs}, nil
}

type condParser struct {
	src string
	pos int
}

func (p *condParser) skipWS() {
	for p.pos < len(p.src) && unicode.IsSpace(rune(p.src[p.pos])) {
		p.pos++
	}
}

func (p *condParser) parseOr() (CondExpr, error) {
	left, err := p.parseAnd()
	if err != nil {
		return nil, err
	}
	for {
		p.skipWS()
		start := p.pos
		kw, ok := p.readKeyword()
		if !ok || kw != "or" {
			p.pos = start
			return left, nil
		}
		right, err := p.parseAnd()
		if err != nil {
			return nil, err
		}
		left = binExpr{Op: "or", L: left, R: right}
	}
}

func (p *condParser) parseAnd() (CondExpr, error) {
	left, err := p.parseNot()
	if err != nil {
		return nil, err
	}
	for {
		p.skipWS()
		start := p.pos
		kw, ok := p.readKeyword()
		if !ok || kw != "and" {
			p.pos = start
			return left, nil
		}
		right, err := p.parseNot()
		if err != nil {
			return nil, err
		}
		left = binExpr{Op: "and", L: left, R: right}
	}
}

func (p *condParser) parseNot() (CondExpr, error) {
	p.skipWS()
	start := p.pos
	if kw, ok := p.readKeyword(); ok && kw == "not" {
		e, err := p.parseNot()
		if err != nil {
			return nil, err
		}
		return notExpr{E: e}, nil
	}
	p.pos = start
	return p.parsePrimary()
}

func (p *condParser) parsePrimary() (CondExpr, error) {
	p.skipWS()
	if p.pos >= len(p.src) {
		return nil, fmt.Errorf("条件表达式不完整")
	}
	if p.src[p.pos] == '(' {
		p.pos++
		e, err := p.parseOr()
		if err != nil {
			return nil, err
		}
		p.skipWS()
		if p.pos >= len(p.src) || p.src[p.pos] != ')' {
			return nil, fmt.Errorf("条件缺少右括号 )")
		}
		p.pos++
		return e, nil
	}
	if r := p.src[p.pos]; r == ')' {
		return nil, fmt.Errorf("条件出现多余的右括号 )")
	}
	name, ok := p.readIdent()
	if !ok {
		return nil, fmt.Errorf("条件在位置 %d 附近需要 flag 名或括号", p.pos+1)
	}
	switch strings.ToLower(name) {
	case "true":
		return litExpr{V: true}, nil
	case "false":
		return litExpr{V: false}, nil
	default:
		return flagExpr{Name: name}, nil
	}
}

// readKeyword reads an identifier token and returns its lower-cased form when
// it is one of the condition keywords.
func (p *condParser) readKeyword() (string, bool) {
	start := p.pos
	name, ok := p.readIdent()
	if !ok {
		p.pos = start
		return "", false
	}
	low := strings.ToLower(name)
	switch low {
	case "and", "or", "not", "true", "false":
		return low, true
	default:
		p.pos = start
		return "", false
	}
}

func (p *condParser) readIdent() (string, bool) {
	p.skipWS()
	start := p.pos
	if p.pos >= len(p.src) {
		return "", false
	}
	r := rune(p.src[p.pos])
	if !(r == '_' || unicode.IsLetter(r)) {
		return "", false
	}
	p.pos++
	for p.pos < len(p.src) {
		r := rune(p.src[p.pos])
		if r == '_' || unicode.IsLetter(r) || unicode.IsDigit(r) {
			p.pos++
			continue
		}
		break
	}
	return p.src[start:p.pos], true
}

func uniqueSortedRefs(refs []string) []string {
	seen := map[string]bool{}
	for _, r := range refs {
		seen[r] = true
	}
	out := make([]string, 0, len(seen))
	for r := range seen {
		out = append(out, r)
	}
	sortStrings(out)
	return out
}

func sortStrings(s []string) {
	for i := 1; i < len(s); i++ {
		for j := i; j > 0 && s[j-1] > s[j]; j-- {
			s[j-1], s[j] = s[j], s[j-1]
		}
	}
}
