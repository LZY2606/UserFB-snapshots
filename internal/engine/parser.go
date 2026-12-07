package engine

// Formula parser: integer literals, absolute A1 references, unary minus,
// '+', '-', '*', parentheses, and SEQ(rows,cols,start) at the root only.

import (
	"fmt"
	"math"
	"strings"
)

// Expr is the parsed scalar expression tree.
type Expr interface{ exprNode() }

type Literal struct{ Value int64 }
type Ref struct{ At Coord }
type Neg struct{ X Expr }
type Bin struct {
	Op   byte // '+', '-', '*'
	L, R Expr
}

func (Literal) exprNode() {}
func (Ref) exprNode()     {}
func (Neg) exprNode()     {}
func (Bin) exprNode()     {}

// SeqSpec is SEQ(rows,cols,start).
type SeqSpec struct {
	Rows  int   `json:"rows"`
	Cols  int   `json:"cols"`
	Start int64 `json:"start"`
}

// Parsed holds either a scalar expression or an array spec, never both.
type Parsed struct {
	Scalar Expr
	Seq    *SeqSpec
}

// ParseFormula parses the text following '='.
func ParseFormula(src string) (Parsed, error) {
	src = strings.TrimSpace(src)
	if src == "" {
		return Parsed{}, fmt.Errorf("公式为空")
	}
	p := &parser{src: src}
	if id := p.peekIdent(); strings.EqualFold(id, "SEQ") {
		spec, err := p.parseSeq(id)
		if err != nil {
			return Parsed{}, err
		}
		return Parsed{Seq: spec}, nil
	}
	expr, err := p.sum()
	if err != nil {
		return Parsed{}, err
	}
	p.space()
	if !p.end() {
		return Parsed{}, p.errf("无法识别的公式片段")
	}
	return Parsed{Scalar: expr}, nil
}

type parser struct {
	src string
	pos int
}

func (p *parser) errf(format string, args ...any) error {
	return fmt.Errorf("第 %d 个字符处：%s", p.pos+1, fmt.Sprintf(format, args...))
}

func (p *parser) end() bool { return p.pos >= len(p.src) }

func (p *parser) space() {
	for !p.end() {
		switch p.src[p.pos] {
		case ' ', '\t', '\n', '\r':
			p.pos++
		default:
			return
		}
	}
}

func (p *parser) peek() byte {
	if p.end() {
		return 0
	}
	return p.src[p.pos]
}

func (p *parser) peekIdent() string {
	p.space()
	start := p.pos
	i := start
	for i < len(p.src) && (isLetter(p.src[i]) || isDigit(p.src[i]) || p.src[i] == '_') {
		i++
	}
	return p.src[start:i]
}

func (p *parser) parseSeq(id string) (*SeqSpec, error) {
	p.space()
	start := p.pos
	p.pos += 3
	if !p.end() && (isLetter(p.src[p.pos]) || isDigit(p.src[p.pos]) || p.src[p.pos] == '_') {
		p.pos = start
		return nil, p.errf("未知的名字")
	}
	if id != "SEQ" {
		return nil, fmt.Errorf("SEQ 函数名必须大写")
	}
	p.space()
	if p.peek() != '(' {
		return nil, p.errf("SEQ 后应跟 (rows,cols,start)")
	}
	p.pos++
	rows, err := p.unsigned("rows")
	if err != nil {
		return nil, err
	}
	if err := p.comma(); err != nil {
		return nil, err
	}
	cols, err := p.unsigned("cols")
	if err != nil {
		return nil, err
	}
	if err := p.comma(); err != nil {
		return nil, err
	}
	startVal, err := p.signed("start")
	if err != nil {
		return nil, err
	}
	p.space()
	if p.peek() != ')' {
		return nil, p.errf("SEQ 参数后缺少右括号")
	}
	p.pos++
	p.space()
	if !p.end() {
		return nil, p.errf("SEQ 只能出现在公式根部，不能参与运算")
	}
	if rows < 1 || rows > 32 {
		return nil, fmt.Errorf("SEQ 的 rows 必须在 1..32 之间")
	}
	if cols < 1 || cols > 32 {
		return nil, fmt.Errorf("SEQ 的 cols 必须在 1..32 之间")
	}
	if startVal < math.MinInt32 || startVal > math.MaxInt32 {
		return nil, fmt.Errorf("SEQ 的 start 必须是 32 位有符号整数")
	}
	return &SeqSpec{Rows: int(rows), Cols: int(cols), Start: startVal}, nil
}

func (p *parser) comma() error {
	p.space()
	if p.peek() != ',' {
		return p.errf("SEQ 需要三个参数，用逗号分隔")
	}
	p.pos++
	return nil
}

func (p *parser) unsigned(what string) (int64, error) {
	p.space()
	start := p.pos
	for !p.end() && isDigit(p.src[p.pos]) {
		p.pos++
	}
	if start == p.pos {
		return 0, p.errf("SEQ 的 %s 必须是整数字面量", what)
	}
	if !p.end() && (isLetter(p.src[p.pos]) || p.src[p.pos] == '.') {
		return 0, p.errf("SEQ 的参数必须是整数字面量")
	}
	n, err := parseUintDigits(p.src[start:p.pos])
	if err != nil {
		return 0, p.errf("整数字面量过大")
	}
	return n, nil
}

func (p *parser) signed(what string) (int64, error) {
	p.space()
	neg := false
	if p.peek() == '-' || p.peek() == '+' {
		neg = p.peek() == '-'
		p.pos++
		p.space()
	}
	n, err := p.unsigned(what)
	if err != nil {
		return 0, err
	}
	if neg {
		n = -n
	}
	return n, nil
}

func parseUintDigits(s string) (int64, error) {
	var n int64
	for i := 0; i < len(s); i++ {
		d := int64(s[i] - '0')
		if n > (math.MaxInt64-d)/10 {
			return 0, fmt.Errorf("overflow")
		}
		n = n*10 + d
	}
	return n, nil
}

func (p *parser) sum() (Expr, error) {
	left, err := p.product()
	if err != nil {
		return nil, err
	}
	for {
		p.space()
		op := p.peek()
		if op != '+' && op != '-' {
			return left, nil
		}
		p.pos++
		right, err := p.product()
		if err != nil {
			return nil, err
		}
		left = Bin{Op: op, L: left, R: right}
	}
}

func (p *parser) product() (Expr, error) {
	left, err := p.unary()
	if err != nil {
		return nil, err
	}
	for {
		p.space()
		if p.peek() != '*' {
			return left, nil
		}
		p.pos++
		right, err := p.unary()
		if err != nil {
			return nil, err
		}
		left = Bin{Op: '*', L: left, R: right}
	}
}

func (p *parser) unary() (Expr, error) {
	p.space()
	if p.peek() == '-' {
		p.pos++
		inner, err := p.unary()
		if err != nil {
			return nil, err
		}
		return Neg{X: inner}, nil
	}
	return p.primary()
}

func (p *parser) primary() (Expr, error) {
	p.space()
	if p.end() {
		return nil, p.errf("公式不完整")
	}
	switch ch := p.peek(); {
	case ch == '(':
		p.pos++
		inner, err := p.sum()
		if err != nil {
			return nil, err
		}
		p.space()
		if p.peek() != ')' {
			return nil, p.errf("缺少右括号")
		}
		p.pos++
		return inner, nil
	case isDigit(ch):
		return p.number()
	case isLetter(ch):
		start := p.pos
		for !p.end() && isLetter(p.src[p.pos]) {
			p.pos++
		}
		if strings.EqualFold(p.src[start:p.pos], "SEQ") {
			return nil, p.errf("SEQ 只能出现在公式根部")
		}
		return p.refFrom(start)
	default:
		return nil, p.errf("无法识别的字符：%q", string(ch))
	}
}

func (p *parser) number() (Expr, error) {
	start := p.pos
	for !p.end() && isDigit(p.src[p.pos]) {
		p.pos++
	}
	if !p.end() && (isLetter(p.src[p.pos]) || p.src[p.pos] == '.') {
		return nil, p.errf("只支持整数常量")
	}
	n, err := parseUintDigits(p.src[start:p.pos])
	if err != nil {
		return nil, p.errf("整数字面量过大")
	}
	return Literal{Value: n}, nil
}

func (p *parser) refFrom(start int) (Expr, error) {
	for !p.end() && isDigit(p.src[p.pos]) {
		p.pos++
	}
	addr := p.src[start:p.pos]
	c, err := ParseCoord(addr)
	if err != nil {
		return nil, p.errf("无效的单元格地址：%s（地址须在 A1..AF40 范围内）", addr)
	}
	return Ref{At: c}, nil
}
