// Package eval evaluates the tiny int/bool expression language used in
// variable assignments and jump guards. Grammar:
//
//	expr    := or
//	or      := and ("||" and)*
//	and     := eq ("&&" eq)*
//	eq      := rel (("==" | "!=") rel)*
//	rel     := add (("<" | "<=" | ">" | ">=") add)*
//	add     := mul (("+" | "-") mul)*
//	mul     := unary (("*" | "/" | "%") unary)*
//	unary   := ("!" | "-") unary | primary
//	primary := int | "true" | "false" | ident | "(" expr ")"
//
// Operands are 64-bit ints or bools; comparison/logical operators yield
// bools and arithmetic yields ints. Division or modulo by zero is an error.
package eval

import (
	"fmt"
	"strings"
	"unicode"

	"protocast/internal/model"
)

type tokenKind int

const (
	tEOF tokenKind = iota
	tInt
	tIdent
	tOp
	tLParen
	tRParen
)

type token struct {
	kind tokenKind
	text string
	pos  int
}

func lex(src string) ([]token, error) {
	var toks []token
	i := 0
	for i < len(src) {
		r := rune(src[i])
		if unicode.IsSpace(r) {
			i++
			continue
		}
		switch {
		case r == '(':
			toks = append(toks, token{tLParen, "(", i})
			i++
		case r == ')':
			toks = append(toks, token{tRParen, ")", i})
			i++
		case unicode.IsDigit(r):
			start := i
			for i < len(src) && unicode.IsDigit(rune(src[i])) {
				i++
			}
			toks = append(toks, token{tInt, src[start:i], start})
		case unicode.IsLetter(r) || r == '_':
			start := i
			for i < len(src) && (unicode.IsLetter(rune(src[i])) || unicode.IsDigit(rune(src[i])) || src[i] == '_') {
				i++
			}
			toks = append(toks, token{tIdent, src[start:i], start})
		default:
			two := ""
			if i+1 < len(src) {
				two = src[i : i+2]
			}
			switch two {
			case "==", "!=", "<=", ">=", "&&", "||":
				toks = append(toks, token{tOp, two, i})
				i += 2
			default:
				switch r {
				case '+', '-', '*', '/', '%', '<', '>', '!':
					toks = append(toks, token{tOp, string(r), i})
					i++
				default:
					return nil, fmt.Errorf("非法字符 %q (位置 %d)", r, i)
				}
			}
		}
	}
	toks = append(toks, token{tEOF, "", i})
	return toks, nil
}

type parser struct {
	toks []token
	pos  int
	vars map[string]model.Value
}

func (p *parser) peek() token { return p.toks[p.pos] }
func (p *parser) next() token {
	t := p.toks[p.pos]
	p.pos++
	return t
}

func (p *parser) parseExpr() (model.Value, error) { return p.parseOr() }

func (p *parser) parseOr() (model.Value, error) {
	left, err := p.parseAnd()
	if err != nil {
		return left, err
	}
	for p.peek().text == "||" {
		p.next()
		right, err := p.parseAnd()
		if err != nil {
			return left, err
		}
		if left.Type != model.Bool || right.Type != model.Bool {
			return left, fmt.Errorf("|| 要求布尔操作数")
		}
		left = model.BoolValue(left.Bool || right.Bool)
	}
	return left, nil
}

func (p *parser) parseAnd() (model.Value, error) {
	left, err := p.parseEq()
	if err != nil {
		return left, err
	}
	for p.peek().text == "&&" {
		p.next()
		right, err := p.parseEq()
		if err != nil {
			return left, err
		}
		if left.Type != model.Bool || right.Type != model.Bool {
			return left, fmt.Errorf("&& 要求布尔操作数")
		}
		left = model.BoolValue(left.Bool && right.Bool)
	}
	return left, nil
}

func (p *parser) parseEq() (model.Value, error) {
	left, err := p.parseRel()
	if err != nil {
		return left, err
	}
	for p.peek().text == "==" || p.peek().text == "!=" {
		op := p.next().text
		right, err := p.parseRel()
		if err != nil {
			return left, err
		}
		if left.Type != right.Type {
			return left, fmt.Errorf("不能比较 %s 与 %s", left.Type, right.Type)
		}
		eq := valuesEqual(left, right)
		if op == "!=" {
			eq = !eq
		}
		left = model.BoolValue(eq)
	}
	return left, nil
}

func valuesEqual(a, b model.Value) bool {
	if a.Type != b.Type {
		return false
	}
	if a.Type == model.Bool {
		return a.Bool == b.Bool
	}
	return a.Int == b.Int
}

func (p *parser) parseRel() (model.Value, error) {
	left, err := p.parseAdd()
	if err != nil {
		return left, err
	}
	for {
		op := p.peek().text
		if op != "<" && op != "<=" && op != ">" && op != ">=" {
			return left, nil
		}
		p.next()
		right, err := p.parseAdd()
		if err != nil {
			return left, err
		}
		if left.Type != model.Int || right.Type != model.Int {
			return left, fmt.Errorf("%s 要求整数操作数", op)
		}
		var r bool
		switch op {
		case "<":
			r = left.Int < right.Int
		case "<=":
			r = left.Int <= right.Int
		case ">":
			r = left.Int > right.Int
		case ">=":
			r = left.Int >= right.Int
		}
		left = model.BoolValue(r)
	}
}

func (p *parser) parseAdd() (model.Value, error) {
	left, err := p.parseMul()
	if err != nil {
		return left, err
	}
	for p.peek().text == "+" || p.peek().text == "-" {
		op := p.next().text
		right, err := p.parseMul()
		if err != nil {
			return left, err
		}
		if left.Type != model.Int || right.Type != model.Int {
			return left, fmt.Errorf("%s 要求整数操作数", op)
		}
		if op == "+" {
			left.Int += right.Int
		} else {
			left.Int -= right.Int
		}
	}
	return left, nil
}

func (p *parser) parseMul() (model.Value, error) {
	left, err := p.parseUnary()
	if err != nil {
		return left, err
	}
	for p.peek().text == "*" || p.peek().text == "/" || p.peek().text == "%" {
		op := p.next().text
		right, err := p.parseUnary()
		if err != nil {
			return left, err
		}
		if left.Type != model.Int || right.Type != model.Int {
			return left, fmt.Errorf("%s 要求整数操作数", op)
		}
		switch op {
		case "*":
			left.Int *= right.Int
		case "/":
			if right.Int == 0 {
				return left, fmt.Errorf("除以零")
			}
			left.Int /= right.Int
		case "%":
			if right.Int == 0 {
				return left, fmt.Errorf("对零取模")
			}
			left.Int %= right.Int
		}
	}
	return left, nil
}

func (p *parser) parseUnary() (model.Value, error) {
	t := p.peek()
	if t.text == "!" || t.text == "-" {
		p.next()
		v, err := p.parseUnary()
		if err != nil {
			return v, err
		}
		if t.text == "!" {
			if v.Type != model.Bool {
				return v, fmt.Errorf("! 要求布尔操作数")
			}
			return model.BoolValue(!v.Bool), nil
		}
		if v.Type != model.Int {
			return v, fmt.Errorf("负号要求整数操作数")
		}
		return model.IntValue(-v.Int), nil
	}
	return p.parsePrimary()
}

func (p *parser) parsePrimary() (model.Value, error) {
	t := p.next()
	switch t.kind {
	case tInt:
		var n int64
		for _, r := range t.text {
			n = n*10 + int64(r-'0')
		}
		return model.IntValue(n), nil
	case tIdent:
		switch t.text {
		case "true":
			return model.BoolValue(true), nil
		case "false":
			return model.BoolValue(false), nil
		default:
			v, ok := p.vars[t.text]
			if !ok {
				return v, fmt.Errorf("未知变量 %q", t.text)
			}
			return v, nil
		}
	case tLParen:
		v, err := p.parseExpr()
		if err != nil {
			return v, err
		}
		if p.next().kind != tRParen {
			return v, fmt.Errorf("缺少右括号")
		}
		return v, nil
	default:
		return model.Value{}, fmt.Errorf("意外的符号 %q", t.text)
	}
}

// Eval evaluates src against vars (the map is not mutated).
func Eval(src string, vars map[string]model.Value) (model.Value, error) {
	src = strings.TrimSpace(src)
	if src == "" {
		return model.Value{}, fmt.Errorf("空表达式")
	}
	toks, err := lex(src)
	if err != nil {
		return model.Value{}, err
	}
	p := &parser{toks: toks, vars: vars}
	v, err := p.parseExpr()
	if err != nil {
		return model.Value{}, err
	}
	if p.peek().kind != tEOF {
		return model.Value{}, fmt.Errorf("表达式在 %q 后还有多余内容", p.peek().text)
	}
	return v, nil
}

// EvalBool evaluates a guard expression and requires a bool result.
func EvalBool(src string, vars map[string]model.Value) (bool, error) {
	v, err := Eval(src, vars)
	if err != nil {
		return false, err
	}
	if v.Type != model.Bool {
		return false, fmt.Errorf("条件表达式必须为布尔值，得到 %s", v.Type)
	}
	return v.Bool, nil
}
