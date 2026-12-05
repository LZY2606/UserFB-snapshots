// Package lang defines the small borrow-graph instruction language used by the
// memory-safety course. It only parses and evaluates the material-defined
// mini language (own / shared / mut / read / write / end / move plus
// if/not/and/or over read-only boolean flags). It never parses C or Rust and
// never executes native code.
package lang

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"regexp"
	"sort"
	"strings"
)

// Program is the top-level input document, matching materials/cases.json and
// materials/borrow-program.json.
type Program struct {
	Flags   []string `json:"flags"`
	Program []Node   `json:"program"`
}

// Node is one entry of a program list: either a plain instruction string
// (Text != "") or an if node (If != "").
type Node struct {
	Text string `json:"-"`
	If   string `json:"if,omitempty"`
	Then []Node `json:"then,omitempty"`
	Else []Node `json:"else,omitempty"`

	// Prepared fields (not part of the wire format).
	Loc    int   `json:"-"` // DFS ordinal of a simple instruction, 0-based
	Simple *Inst `json:"-"`
	Cond   *Expr `json:"-"`
}

// UnmarshalJSON accepts both the string form and the {"if":...} object form.
func (n *Node) UnmarshalJSON(data []byte) error {
	var s string
	if err := json.Unmarshal(data, &s); err == nil {
		n.Text = strings.TrimSpace(s)
		return nil
	}
	var raw struct {
		If   string `json:"if"`
		Then []Node `json:"then"`
		Else []Node `json:"else"`
	}
	if err := json.Unmarshal(data, &raw); err != nil {
		return err
	}
	n.If = strings.TrimSpace(raw.If)
	n.Then = raw.Then
	n.Else = raw.Else
	return nil
}

// MarshalJSON re-serializes a node in the canonical material shape.
func (n Node) MarshalJSON() ([]byte, error) {
	if n.Text != "" {
		return json.Marshal(n.Text)
	}
	return json.Marshal(struct {
		If   string `json:"if"`
		Then []Node `json:"then"`
		Else []Node `json:"else"`
	}{If: n.If, Then: n.Then, Else: n.Else})
}

// Inst is a parsed simple instruction.
type Inst struct {
	Op  string // own | shared | mut | read | write | end | move
	A   string // primary name: new owner, source, or accessed/ended name
	B   string // second name: bound reference target (shared/mut) or move target
	Raw string
}

var nameRe = regexp.MustCompile(`^[A-Za-z_][A-Za-z0-9_]*$`)
var exprTokenRe = regexp.MustCompile(`[A-Za-z_][A-Za-z0-9_]*|[()]`)

// IsName reports whether s is a valid identifier.
func IsName(s string) bool { return nameRe.MatchString(s) }

func isKeyword(s string) bool {
	switch s {
	case "and", "or", "not", "if", "else", "then", "own", "shared", "mut",
		"read", "write", "end", "move", "as", "to":
		return true
	}
	return false
}

// ParseInst parses one instruction line.
func ParseInst(line string) (*Inst, error) {
	f := strings.Fields(line)
	if len(f) == 0 {
		return nil, errors.New("空指令")
	}
	badName := func(s string) error {
		return fmt.Errorf("非法名称 %q（需以字母或下划线开头，仅含字母数字下划线）", s)
	}
	switch f[0] {
	case "own":
		if len(f) != 2 {
			return nil, fmt.Errorf("own 语法应为: own <所有者名>")
		}
		if !IsName(f[1]) {
			return nil, badName(f[1])
		}
		return &Inst{Op: "own", A: f[1], Raw: strings.Join(f, " ")}, nil
	case "read", "write", "end":
		if len(f) != 2 {
			return nil, fmt.Errorf("%s 语法应为: %s <名称>", f[0], f[0])
		}
		if !IsName(f[1]) {
			return nil, badName(f[1])
		}
		return &Inst{Op: f[0], A: f[1], Raw: strings.Join(f, " ")}, nil
	case "shared", "mut":
		if len(f) != 4 || f[2] != "as" {
			return nil, fmt.Errorf("%s 语法应为: %s <源名称> as <新引用名>", f[0], f[0])
		}
		if !IsName(f[1]) {
			return nil, badName(f[1])
		}
		if !IsName(f[3]) {
			return nil, badName(f[3])
		}
		return &Inst{Op: f[0], A: f[1], B: f[3], Raw: strings.Join(f, " ")}, nil
	case "move":
		if len(f) != 4 || (f[2] != "as" && f[2] != "to") {
			return nil, errors.New("move 语法应为: move <源所有者名> as <目标名>")
		}
		if !IsName(f[1]) {
			return nil, badName(f[1])
		}
		if !IsName(f[3]) {
			return nil, badName(f[3])
		}
		return &Inst{Op: "move", A: f[1], B: f[3], Raw: strings.Join(f, " ")}, nil
	default:
		return nil, fmt.Errorf("未知指令 %q（支持 own/shared/mut/read/write/end/move，以及 if/not/and/or）", f[0])
	}
}

// Expr is a boolean expression over read-only flags.
type Expr struct {
	Kind string // id | not | and | or
	Name string
	L, R *Expr
}

// Eval evaluates the expression under a complete flag assignment.
func (e *Expr) Eval(m map[string]bool) bool {
	switch e.Kind {
	case "id":
		return m[e.Name]
	case "not":
		return !e.L.Eval(m)
	case "and":
		return e.L.Eval(m) && e.R.Eval(m)
	case "or":
		return e.L.Eval(m) || e.R.Eval(m)
	}
	return false
}

// Idents returns the flag identifiers referenced by the expression, in
// first-seen order.
func (e *Expr) Idents() []string {
	var out []string
	var walk func(*Expr)
	walk = func(x *Expr) {
		if x == nil {
			return
		}
		switch x.Kind {
		case "id":
			out = append(out, x.Name)
		case "not":
			walk(x.L)
		case "and", "or":
			walk(x.L)
			walk(x.R)
		}
	}
	walk(e)
	return out
}

// String renders a deterministic parenthesized form used for canonical hashing.
func (e *Expr) String() string {
	switch e.Kind {
	case "id":
		return e.Name
	case "not":
		return "(not " + e.L.String() + ")"
	case "and":
		return "(" + e.L.String() + " and " + e.R.String() + ")"
	case "or":
		return "(" + e.L.String() + " or " + e.R.String() + ")"
	}
	return ""
}

type exprParser struct {
	toks []string
	pos  int
}

// ParseExpr parses a condition such as "b", "not b", "b and c",
// "(b or c) and not d".
func ParseExpr(s string) (*Expr, error) {
	toks := exprTokenRe.FindAllString(s, -1)
	if len(toks) == 0 {
		return nil, errors.New("空条件表达式")
	}
	p := &exprParser{toks: toks}
	e, err := p.parseOr()
	if err != nil {
		return nil, err
	}
	if p.pos != len(p.toks) {
		return nil, fmt.Errorf("条件在 %q 附近有无法解析的内容", p.toks[p.pos])
	}
	return e, nil
}

func (p *exprParser) peek() string {
	if p.pos >= len(p.toks) {
		return ""
	}
	return p.toks[p.pos]
}

func (p *exprParser) next() string {
	t := p.peek()
	p.pos++
	return t
}

func (p *exprParser) parseOr() (*Expr, error) {
	l, err := p.parseAnd()
	if err != nil {
		return nil, err
	}
	for p.peek() == "or" {
		p.next()
		r, err := p.parseAnd()
		if err != nil {
			return nil, err
		}
		l = &Expr{Kind: "or", L: l, R: r}
	}
	return l, nil
}

func (p *exprParser) parseAnd() (*Expr, error) {
	l, err := p.parseNot()
	if err != nil {
		return nil, err
	}
	for p.peek() == "and" {
		p.next()
		r, err := p.parseNot()
		if err != nil {
			return nil, err
		}
		l = &Expr{Kind: "and", L: l, R: r}
	}
	return l, nil
}

func (p *exprParser) parseNot() (*Expr, error) {
	if p.peek() == "not" {
		p.next()
		e, err := p.parseNot()
		if err != nil {
			return nil, err
		}
		return &Expr{Kind: "not", L: e}, nil
	}
	return p.parseAtom()
}

func (p *exprParser) parseAtom() (*Expr, error) {
	t := p.next()
	if t == "" {
		return nil, errors.New("条件表达式不完整")
	}
	if t == "(" {
		e, err := p.parseOr()
		if err != nil {
			return nil, err
		}
		if p.next() != ")" {
			return nil, errors.New("条件缺少右括号 )")
		}
		return e, nil
	}
	if t == ")" {
		return nil, errors.New("条件出现多余的右括号 )")
	}
	if isKeyword(t) {
		return nil, fmt.Errorf("条件中意外的保留字 %q", t)
	}
	if !IsName(t) {
		return nil, fmt.Errorf("条件中非法标识符 %q", t)
	}
	return &Expr{Kind: "id", Name: t}, nil
}

// Prepare validates the program, assigns DFS locations to simple instructions,
// parses every instruction and condition, and sorts the flag ids so that the
// witness ordering (flagID order, false < true) is deterministic.
func Prepare(p *Program) error {
	if len(p.Flags) > 8 {
		return fmt.Errorf("最多支持 8 个只读布尔 flag，当前声明了 %d 个", len(p.Flags))
	}
	if p.Flags == nil {
		p.Flags = []string{} // wire contract: JSON encodes [] rather than null
	}
	seen := map[string]bool{}
	for _, f := range p.Flags {
		if !IsName(f) {
			return fmt.Errorf("非法 flag 标识 %q", f)
		}
		if isKeyword(f) {
			return fmt.Errorf("flag 名不能使用保留字 %q", f)
		}
		if seen[f] {
			return fmt.Errorf("flag 重复声明: %q", f)
		}
		seen[f] = true
	}
	sort.Strings(p.Flags)

	loc := 0
	nodeCount := 0
	var walk func(nodes []Node) error
	walk = func(nodes []Node) error {
		for i := range nodes {
			n := &nodes[i]
			nodeCount++
			switch {
			case n.Text != "":
				inst, err := ParseInst(n.Text)
				if err != nil {
					return fmt.Errorf("第 %d 条指令 %q: %w", loc+1, n.Text, err)
				}
				n.Simple = inst
				n.Loc = loc
				loc++
			case n.If != "":
				cond, err := ParseExpr(n.If)
				if err != nil {
					return fmt.Errorf("if 条件 %q: %w", n.If, err)
				}
				n.Cond = cond
				for _, id := range cond.Idents() {
					if !seen[id] {
						return fmt.Errorf("if 条件引用了未声明的只读开关 %q（条件: %s）", id, n.If)
					}
				}
				if err := walk(n.Then); err != nil {
					return err
				}
				if err := walk(n.Else); err != nil {
					return err
				}
			default:
				return errors.New("程序节点必须是指令字符串或 {\"if\": \"...\", \"then\": [...], \"else\": [...]} 对象")
			}
		}
		return nil
	}
	if err := walk(p.Program); err != nil {
		return err
	}
	if loc > 150 {
		return fmt.Errorf("简单指令最多 150 条，当前 %d 条", loc)
	}
	if nodeCount > 150 {
		return fmt.Errorf("程序节点总数最多 150，当前 %d 个", nodeCount)
	}
	return nil
}

// CountSimple returns the number of simple instruction nodes (the Loc space).
func CountSimple(p *Program) int {
	n := 0
	var walk func([]Node)
	walk = func(nodes []Node) {
		for _, nd := range nodes {
			if nd.Text != "" {
				n++
			} else {
				walk(nd.Then)
				walk(nd.Else)
			}
		}
	}
	walk(p.Program)
	return n
}

// AssignmentAtRank returns the lex-order assignment for rank 0..2^n-1.
// Flags are ordered by flagID (callers pass the sorted list); rank enumerates
// assignments with false < true and the first flag as the most significant bit,
// i.e. rank 0 is all-false and the order is the required minimality order.
func AssignmentAtRank(flags []string, rank int) map[string]bool {
	m := map[string]bool{}
	n := len(flags)
	for i, f := range flags {
		m[f] = ((rank >> (n - 1 - i)) & 1) == 1
	}
	return m
}

// RankOfAssignment is the inverse of AssignmentAtRank.
func RankOfAssignment(flags []string, a map[string]bool) int {
	rank := 0
	n := len(flags)
	for i, f := range flags {
		if a[f] {
			rank |= 1 << (n - 1 - i)
		}
	}
	return rank
}

type canonProgram struct {
	Flags   []string    `json:"flags"`
	Program []canonNode `json:"program"`
}

type canonNode struct {
	Inst string      `json:"inst,omitempty"`
	If   string      `json:"if,omitempty"`
	Then []canonNode `json:"then,omitempty"`
	Else []canonNode `json:"else,omitempty"`
}

func canonNodeFrom(n Node) canonNode {
	if n.Text != "" {
		return canonNode{Inst: strings.Join(strings.Fields(n.Text), " ")}
	}
	c := canonNode{If: n.Cond.String()}
	for _, t := range n.Then {
		c.Then = append(c.Then, canonNodeFrom(t))
	}
	for _, t := range n.Else {
		c.Else = append(c.Else, canonNodeFrom(t))
	}
	return c
}

// CanonicalJSON renders the prepared program in a stable, whitespace- and
// key-order-independent form used for witness version hashing.
func CanonicalJSON(p *Program) ([]byte, error) {
	cp := canonProgram{Flags: append([]string(nil), p.Flags...)}
	for _, n := range p.Program {
		cp.Program = append(cp.Program, canonNodeFrom(n))
	}
	return json.Marshal(cp)
}

// Hash returns the sha256 hex digest of the canonical program.
func Hash(p *Program) string {
	b, err := CanonicalJSON(p)
	if err != nil {
		return ""
	}
	sum := sha256.Sum256(b)
	return hex.EncodeToString(sum[:])
}
