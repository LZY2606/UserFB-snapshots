package sheet

import (
	"fmt"
	"math"
	"strconv"
	"strings"
)

type tokenKind int

const (
	tokNum tokenKind = iota
	tokRef
	tokIdent
	tokPlus
	tokMinus
	tokStar
	tokLParen
	tokRParen
	tokComma
	tokEOF
)

type token struct {
	kind tokenKind
	text string
	num  int64
	ref  Coord
	pos  int
}

func lexFormula(s string) ([]token, string) {
	var out []token
	for i := 0; i < len(s); {
		ch := s[i]
		switch {
		case ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n':
			i++
		case ch == '+':
			out = append(out, token{kind: tokPlus, text: "+", pos: i})
			i++
		case ch == '-':
			out = append(out, token{kind: tokMinus, text: "-", pos: i})
			i++
		case ch == '*':
			out = append(out, token{kind: tokStar, text: "*", pos: i})
			i++
		case ch == '(':
			out = append(out, token{kind: tokLParen, text: "(", pos: i})
			i++
		case ch == ')':
			out = append(out, token{kind: tokRParen, text: ")", pos: i})
			i++
		case ch == ',':
			out = append(out, token{kind: tokComma, text: ",", pos: i})
			i++
		case ch >= '0' && ch <= '9':
			j := i
			for j < len(s) && s[j] >= '0' && s[j] <= '9' {
				j++
			}
			n, err := strconv.ParseInt(s[i:j], 10, 64)
			if err != nil {
				return nil, fmt.Sprintf("整数常量超出范围（第 %d 列）", i+1)
			}
			out = append(out, token{kind: tokNum, text: s[i:j], num: n, pos: i})
			i = j
		case isLetter(ch):
			j := i
			for j < len(s) && isLetter(s[j]) {
				j++
			}
			letters := strings.ToUpper(s[i:j])
			k := j
			for k < len(s) && s[k] >= '0' && s[k] <= '9' {
				k++
			}
			if k == j {
				out = append(out, token{kind: tokIdent, text: letters, pos: i})
				i = k
				continue
			}
			ref, err := ParseCoord(s[i:k])
			if err != nil {
				return nil, fmt.Sprintf("无效引用 %q（第 %d 列）", s[i:k], i+1)
			}
			out = append(out, token{kind: tokRef, text: ref.Address(), ref: ref, pos: i})
			i = k
		default:
			return nil, fmt.Sprintf("无法识别的字符 %q（第 %d 列）", string(ch), i+1)
		}
	}
	out = append(out, token{kind: tokEOF, pos: len(s)})
	return out, ""
}

func isLetter(b byte) bool {
	return b >= 'A' && b <= 'Z' || b >= 'a' && b <= 'z'
}

// formulaKind distinguishes the three supported source forms.
type formulaKind int

const (
	formulaScalar formulaKind = iota
	formulaSeq
	formulaError
)

// expr is a scalar arithmetic expression.
type expr interface{}

type litExpr struct{ value int64 }
type refExpr struct{ coord Coord }
type binExpr struct {
	op          byte
	left, right expr
}
type negExpr struct{ x expr }

// parsedFormula is a formula after parsing, independent of workbook state.
type parsedFormula struct {
	kind    formulaKind
	raw     string
	scalar  expr
	rows    int
	cols    int
	start   int64
	errText string
}

// parseFormula accepts either an "=..." formula or a bare expression. The
// caller decides whether bare text is a constant or a formula.
func parseFormula(source string) parsedFormula {
	raw := strings.TrimSpace(source)
	s := raw
	if strings.HasPrefix(s, "=") {
		s = strings.TrimSpace(s[1:])
	}
	if s == "" {
		return parsedFormula{kind: formulaError, raw: raw, errText: "#ERROR"}
	}
	toks, lexErr := lexFormula(s)
	if lexErr != "" {
		return parsedFormula{kind: formulaError, raw: raw, errText: lexErr}
	}
	if toks[0].kind == tokIdent && toks[0].text == "SEQ" {
		return parseSeqFormula(raw, toks)
	}
	for _, t := range toks {
		if t.kind == tokIdent && t.text == "SEQ" {
			return parsedFormula{kind: formulaError, raw: raw, errText: "SEQ 必须是整个公式"}
		}
		if t.kind == tokIdent {
			return parsedFormula{kind: formulaError, raw: raw, errText: fmt.Sprintf("未知名称 %q", t.text)}
		}
	}
	p := scalarParser{toks: toks}
	e, msg := p.parseExpr()
	if msg != "" {
		return parsedFormula{kind: formulaError, raw: raw, errText: msg}
	}
	if p.peek().kind != tokEOF {
		return parsedFormula{kind: formulaError, raw: raw, errText: "表达式后有多余内容"}
	}
	return parsedFormula{kind: formulaScalar, raw: raw, scalar: e}
}

func parseSeqFormula(raw string, toks []token) parsedFormula {
	fail := func(msg string) parsedFormula {
		return parsedFormula{kind: formulaError, raw: raw, errText: msg}
	}
	i := 0
	if !(toks[i].kind == tokIdent && toks[i].text == "SEQ") {
		return fail("SEQ 必须是整个公式")
	}
	i++
	if toks[i].kind != tokLParen {
		return fail("SEQ 需要括号")
	}
	i++
	readInt := func() (int64, bool) {
		neg := false
		if toks[i].kind == tokMinus {
			neg = true
			i++
		} else if toks[i].kind == tokPlus {
			i++
		}
		if toks[i].kind != tokNum {
			return 0, false
		}
		n := toks[i].num
		if neg {
			if n == math.MinInt64 {
				return 0, false
			}
			n = -n
		}
		i++
		return n, true
	}
	rows, ok := readInt()
	if !ok {
		return fail("SEQ 的 rows 必须是整数字面量")
	}
	if toks[i].kind != tokComma {
		return fail("SEQ 需要三个参数")
	}
	i++
	cols, ok := readInt()
	if !ok {
		return fail("SEQ 的 cols 必须是整数字面量")
	}
	if toks[i].kind != tokComma {
		return fail("SEQ 需要三个参数")
	}
	i++
	start, ok := readInt()
	if !ok {
		return fail("SEQ 的 start 必须是整数字面量")
	}
	if toks[i].kind != tokRParen {
		return fail("SEQ 需要三个参数")
	}
	i++
	if toks[i].kind != tokEOF {
		return fail("SEQ 必须是整个公式")
	}
	if rows < 1 || rows > 32 || cols < 1 || cols > 32 {
		return fail("SEQ 的 rows 与 cols 必须在 1..32")
	}
	if start < math.MinInt32 || start > math.MaxInt32 {
		return fail("SEQ 的 start 必须是有符号 32 位整数")
	}
	return parsedFormula{kind: formulaSeq, raw: raw, rows: int(rows), cols: int(cols), start: start}
}

type scalarParser struct {
	toks []token
	i    int
}

func (p *scalarParser) peek() token { return p.toks[p.i] }
func (p *scalarParser) next() token {
	t := p.toks[p.i]
	if p.i < len(p.toks)-1 {
		p.i++
	}
	return t
}

func (p *scalarParser) parseExpr() (expr, string) {
	left, msg := p.parseTerm()
	if msg != "" {
		return nil, msg
	}
	for {
		t := p.peek()
		if t.kind != tokPlus && t.kind != tokMinus {
			return left, ""
		}
		p.next()
		right, msg := p.parseTerm()
		if msg != "" {
			return nil, msg
		}
		left = &binExpr{op: t.text[0], left: left, right: right}
	}
}

func (p *scalarParser) parseTerm() (expr, string) {
	left, msg := p.parseFactor()
	if msg != "" {
		return nil, msg
	}
	for {
		t := p.peek()
		if t.kind != tokStar {
			return left, ""
		}
		p.next()
		right, msg := p.parseFactor()
		if msg != "" {
			return nil, msg
		}
		left = &binExpr{op: '*', left: left, right: right}
	}
}

func (p *scalarParser) parseFactor() (expr, string) {
	t := p.next()
	switch t.kind {
	case tokNum:
		return &litExpr{value: t.num}, ""
	case tokRef:
		return &refExpr{coord: t.ref}, ""
	case tokLParen:
		e, msg := p.parseExpr()
		if msg != "" {
			return nil, msg
		}
		if p.next().kind != tokRParen {
			return nil, "缺少右括号"
		}
		return e, ""
	case tokMinus:
		e, msg := p.parseFactor()
		if msg != "" {
			return nil, msg
		}
		return &negExpr{x: e}, ""
	case tokPlus:
		return p.parseFactor()
	case tokEOF:
		return nil, "公式意外结束"
	default:
		return nil, fmt.Sprintf("意外的记号 %q", t.text)
	}
}
