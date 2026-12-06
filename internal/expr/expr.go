// Package expr implements the tiny, safe expression language used by
// conditional jumps and integer assignment expressions.
//
// Grammar (no function calls, no arbitrary code):
//
//	or    := and ('||' and)*
//	and   := equality ('&&' equality)*
//	eq    := rel (('==' | '!=') rel)*
//	rel   := add (('>' | '>=' | '<' | '<=') add)*
//	add   := mul (('+' | '-') mul)*
//	mul   := unary (('*' | '/' | '%') unary)*
//	unary := ('!' | '-') unary | primary
//	primary := NUMBER | 'true' | 'false' | IDENT | '(' or ')'
package expr

import (
	"fmt"
	"strconv"
	"strings"
)

type node interface{}

type numberNode struct{ v int64 }
type boolNode struct{ v bool }
type varNode struct{ name string }
type unaryNode struct {
	op string
	x  node
}
type binaryNode struct {
	op   string
	l, r node
}

type tokenKind int

const (
	tkNumber tokenKind = iota
	tkIdent
	tkKeyword
	tkOp
	tkLParen
	tkRParen
)

type token struct {
	kind tokenKind
	text string
	num  int64
}

func tokenize(s string) ([]token, error) {
	var toks []token
	i := 0
	for i < len(s) {
		c := s[i]
		switch {
		case c == ' ' || c == '\t' || c == '\n' || c == '\r':
			i++
		case c == '(':
			toks = append(toks, token{kind: tkLParen, text: "("})
			i++
		case c == ')':
			toks = append(toks, token{kind: tkRParen, text: ")"})
			i++
		case c >= '0' && c <= '9':
			j := i
			for j < len(s) && s[j] >= '0' && s[j] <= '9' {
				j++
			}
			n, err := strconv.ParseInt(s[i:j], 10, 64)
			if err != nil {
				return nil, fmt.Errorf("整数 %q 超出范围", s[i:j])
			}
			toks = append(toks, token{kind: tkNumber, text: s[i:j], num: n})
			i = j
		case isIdentStart(c):
			j := i
			for j < len(s) && isIdentPart(s[j]) {
				j++
			}
			word := s[i:j]
			if word == "true" || word == "false" {
				toks = append(toks, token{kind: tkKeyword, text: word})
			} else {
				toks = append(toks, token{kind: tkIdent, text: word})
			}
			i = j
		case strings.ContainsRune("+-*/%!<>=&|", rune(c)):
			// Two-character operators first.
			if i+1 < len(s) {
				two := s[i : i+2]
				if two == "==" || two == "!=" || two == ">=" || two == "<=" || two == "&&" || two == "||" {
					toks = append(toks, token{kind: tkOp, text: two})
					i += 2
					continue
				}
			}
			toks = append(toks, token{kind: tkOp, text: string(c)})
			i++
		default:
			return nil, fmt.Errorf("表达式包含不支持的字符 %q", string(c))
		}
	}
	return toks, nil
}

func isIdentStart(c byte) bool {
	return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
}

func isIdentPart(c byte) bool {
	return isIdentStart(c) || (c >= '0' && c <= '9')
}

type parser struct {
	toks []token
	pos  int
}

// Parse parses an expression. An empty string yields a nil node (meaning
// "unconditional").
func Parse(s string) (node, error) {
	s = strings.TrimSpace(s)
	if s == "" {
		return nil, nil
	}
	toks, err := tokenize(s)
	if err != nil {
		return nil, err
	}
	p := &parser{toks: toks}
	n, err := p.parseOr()
	if err != nil {
		return nil, err
	}
	if p.pos != len(toks) {
		return nil, fmt.Errorf("表达式在 %q 附近有多余内容", toks[p.pos].text)
	}
	return n, nil
}

func (p *parser) peek() *token {
	if p.pos < len(p.toks) {
		return &p.toks[p.pos]
	}
	return nil
}

func (p *parser) next() *token {
	t := p.peek()
	if t != nil {
		p.pos++
	}
	return t
}

func (p *parser) acceptOp(op string) bool {
	t := p.peek()
	if t != nil && t.kind == tkOp && t.text == op {
		p.pos++
		return true
	}
	return false
}

func (p *parser) parseOr() (node, error) {
	l, err := p.parseAnd()
	if err != nil {
		return nil, err
	}
	for p.acceptOp("||") {
		r, err := p.parseAnd()
		if err != nil {
			return nil, err
		}
		l = &binaryNode{op: "||", l: l, r: r}
	}
	return l, nil
}

func (p *parser) parseAnd() (node, error) {
	l, err := p.parseEquality()
	if err != nil {
		return nil, err
	}
	for p.acceptOp("&&") {
		r, err := p.parseEquality()
		if err != nil {
			return nil, err
		}
		l = &binaryNode{op: "&&", l: l, r: r}
	}
	return l, nil
}

func (p *parser) parseEquality() (node, error) {
	l, err := p.parseRel()
	if err != nil {
		return nil, err
	}
	for {
		if p.acceptOp("==") || p.acceptOp("!=") {
			op := p.toks[p.pos-1].text
			r, err := p.parseRel()
			if err != nil {
				return nil, err
			}
			l = &binaryNode{op: op, l: l, r: r}
			continue
		}
		break
	}
	return l, nil
}

func (p *parser) parseRel() (node, error) {
	l, err := p.parseAdd()
	if err != nil {
		return nil, err
	}
	for {
		t := p.peek()
		if t != nil && t.kind == tkOp && (t.text == ">" || t.text == ">=" || t.text == "<" || t.text == "<=") {
			op := t.text
			p.pos++
			r, err := p.parseAdd()
			if err != nil {
				return nil, err
			}
			l = &binaryNode{op: op, l: l, r: r}
			continue
		}
		break
	}
	return l, nil
}

func (p *parser) parseAdd() (node, error) {
	l, err := p.parseMul()
	if err != nil {
		return nil, err
	}
	for {
		if p.acceptOp("+") || p.acceptOp("-") {
			op := p.toks[p.pos-1].text
			r, err := p.parseMul()
			if err != nil {
				return nil, err
			}
			l = &binaryNode{op: op, l: l, r: r}
			continue
		}
		break
	}
	return l, nil
}

func (p *parser) parseMul() (node, error) {
	l, err := p.parseUnary()
	if err != nil {
		return nil, err
	}
	for {
		t := p.peek()
		if t != nil && t.kind == tkOp && (t.text == "*" || t.text == "/" || t.text == "%") {
			op := t.text
			p.pos++
			r, err := p.parseUnary()
			if err != nil {
				return nil, err
			}
			l = &binaryNode{op: op, l: l, r: r}
			continue
		}
		break
	}
	return l, nil
}

func (p *parser) parseUnary() (node, error) {
	t := p.peek()
	if t != nil && t.kind == tkOp && (t.text == "!" || t.text == "-") {
		op := t.text
		p.pos++
		x, err := p.parseUnary()
		if err != nil {
			return nil, err
		}
		return &unaryNode{op: op, x: x}, nil
	}
	return p.parsePrimary()
}

func (p *parser) parsePrimary() (node, error) {
	t := p.next()
	if t == nil {
		return nil, fmt.Errorf("表达式不完整")
	}
	switch t.kind {
	case tkNumber:
		return &numberNode{v: t.num}, nil
	case tkKeyword:
		return &boolNode{v: t.text == "true"}, nil
	case tkIdent:
		return &varNode{name: t.text}, nil
	case tkLParen:
		n, err := p.parseOr()
		if err != nil {
			return nil, err
		}
		rt := p.next()
		if rt == nil || rt.kind != tkRParen {
			return nil, fmt.Errorf("缺少右括号 )")
		}
		return n, nil
	default:
		return nil, fmt.Errorf("表达式在 %q 处无法解析", t.text)
	}
}

// Env maps variable ids to int64 or bool values.
type Env map[string]any

// Eval evaluates a parsed node.
func Eval(n node, env Env) (any, error) {
	switch e := n.(type) {
	case *numberNode:
		return e.v, nil
	case *boolNode:
		return e.v, nil
	case *varNode:
		v, ok := env[e.name]
		if !ok {
			return nil, fmt.Errorf("变量 %q 未定义", e.name)
		}
		return v, nil
	case *unaryNode:
		x, err := Eval(e.x, env)
		if err != nil {
			return nil, err
		}
		switch e.op {
		case "-":
			nv, ok := asInt(x)
			if !ok {
				return nil, fmt.Errorf("一元 - 只能用于整数")
			}
			return -nv, nil
		case "!":
			bv, ok := x.(bool)
			if !ok {
				return nil, fmt.Errorf("! 只能用于布尔值")
			}
			return !bv, nil
		}
		return nil, fmt.Errorf("不支持的一元运算符 %q", e.op)
	case *binaryNode:
		return evalBinary(e, env)
	}
	return nil, fmt.Errorf("内部错误：未知表达式节点")
}

func evalBinary(e *binaryNode, env Env) (any, error) {
	if e.op == "&&" || e.op == "||" {
		lv, err := Eval(e.l, env)
		if err != nil {
			return nil, err
		}
		lb, ok := lv.(bool)
		if !ok {
			return nil, fmt.Errorf("逻辑运算需要布尔操作数")
		}
		if e.op == "&&" {
			if !lb {
				return false, nil // short-circuit
			}
			rv, err := Eval(e.r, env)
			if err != nil {
				return nil, err
			}
			rb, ok := rv.(bool)
			if !ok {
				return nil, fmt.Errorf("逻辑运算需要布尔操作数")
			}
			return rb, nil
		}
		if lb {
			return true, nil
		}
		rv, err := Eval(e.r, env)
		if err != nil {
			return nil, err
		}
		rb, ok := rv.(bool)
		if !ok {
			return nil, fmt.Errorf("逻辑运算需要布尔操作数")
		}
		return rb, nil
	}

	lv, err := Eval(e.l, env)
	if err != nil {
		return nil, err
	}
	rv, err := Eval(e.r, env)
	if err != nil {
		return nil, err
	}

	// Equality supports int/int and bool/bool.
	if e.op == "==" || e.op == "!=" {
		if li, lok := asInt(lv); lok {
			ri, rok := asInt(rv)
			if !rok {
				return nil, fmt.Errorf("%s 两侧类型不一致（整数与非整数）", e.op)
			}
			eq := li == ri
			if e.op == "!=" {
				eq = !eq
			}
			return eq, nil
		}
		if lb, ok := lv.(bool); ok {
			rb, ok := rv.(bool)
			if !ok {
				return nil, fmt.Errorf("%s 两侧类型不一致（布尔与非布尔）", e.op)
			}
			eq := lb == rb
			if e.op == "!=" {
				eq = !eq
			}
			return eq, nil
		}
		return nil, fmt.Errorf("%s 只能比较整数或布尔值", e.op)
	}

	li, lok := asInt(lv)
	ri, rok := asInt(rv)
	if !lok || !rok {
		return nil, fmt.Errorf("运算符 %q 只能用于整数", e.op)
	}
	switch e.op {
	case "+":
		return li + ri, nil
	case "-":
		return li - ri, nil
	case "*":
		return li * ri, nil
	case "/":
		if ri == 0 {
			return nil, fmt.Errorf("整数除零")
		}
		return li / ri, nil
	case "%":
		if ri == 0 {
			return nil, fmt.Errorf("整数取模零")
		}
		return li % ri, nil
	case ">":
		return li > ri, nil
	case ">=":
		return li >= ri, nil
	case "<":
		return li < ri, nil
	case "<=":
		return li <= ri, nil
	}
	return nil, fmt.Errorf("不支持的运算符 %q", e.op)
}

func asInt(v any) (int64, bool) {
	switch n := v.(type) {
	case int64:
		return n, true
	case int:
		return int64(n), true
	case float64:
		if n == mathTrunc(n) {
			return int64(n), true
		}
		return 0, false
	case float32:
		return asInt(float64(n))
	case jsonNumber:
		i, err := n.Int64()
		if err == nil {
			return i, true
		}
	}
	return 0, false
}

// jsonNumber is an alias-like interface to avoid importing encoding/json in
// the type switch above; encoding/json.Number satisfies it.
type jsonNumber interface {
	Int64() (int64, error)
}

func mathTrunc(f float64) float64 {
	if f >= 0 {
		return float64(int64(f))
	}
	return float64(int64(f)) // truncation toward zero matches int64 conversion
}

// EvalBool parses and evaluates a condition string against env.
func EvalBool(condition string, env Env) (bool, error) {
	n, err := Parse(condition)
	if err != nil {
		return false, err
	}
	if n == nil {
		return true, nil // empty condition is unconditional
	}
	v, err := Eval(n, env)
	if err != nil {
		return false, err
	}
	b, ok := v.(bool)
	if !ok {
		return false, fmt.Errorf("条件 %q 没有求值为布尔值", condition)
	}
	return b, nil
}

// EvalInt parses and evaluates an integer expression.
func EvalInt(expr string, env Env) (int64, error) {
	n, err := Parse(expr)
	if err != nil {
		return 0, err
	}
	if n == nil {
		return 0, fmt.Errorf("赋值表达式为空")
	}
	v, err := Eval(n, env)
	if err != nil {
		return 0, err
	}
	i, ok := asInt(v)
	if !ok {
		return 0, fmt.Errorf("表达式 %q 没有求值为整数", expr)
	}
	return i, nil
}

// EvalAny evaluates an expression for a boolean-typed assignment.
func EvalAny(expr string, env Env) (any, error) {
	n, err := Parse(expr)
	if err != nil {
		return nil, err
	}
	if n == nil {
		return nil, fmt.Errorf("赋值表达式为空")
	}
	return Eval(n, env)
}

// CheckSyntax validates that a condition/expression parses and only refers
// to known variable ids. It does not evaluate types deeply.
func CheckSyntax(expr string, knownVars map[string]bool) error {
	n, err := Parse(expr)
	if err != nil {
		return err
	}
	if n == nil {
		return nil
	}
	var walk func(node) error
	walk = func(n node) error {
		switch e := n.(type) {
		case *varNode:
			if knownVars != nil && !knownVars[e.name] {
				return fmt.Errorf("表达式引用了未定义变量 %q", e.name)
			}
		case *unaryNode:
			return walk(e.x)
		case *binaryNode:
			if err := walk(e.l); err != nil {
				return err
			}
			return walk(e.r)
		}
		return nil
	}
	return walk(n)
}
