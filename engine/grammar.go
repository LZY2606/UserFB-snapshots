// Package engine implements canonical LR(1) item-set construction,
// LALR merging by LR(0) kernel core, conflict-pair classification and
// a deterministic parser session. It uses only the Go standard library.
package engine

import (
	"encoding/json"
	"fmt"
	"sort"
	"strings"
)

// EOF is the system-reserved end-of-input symbol. User grammars must not
// declare or use it; it is appended internally to lookahead sets.
const EOF = "$"

// AugID is the stable production id of the augmented start production.
const AugID = "$augmented-start"

// RawRule is the JSON production shape accepted from the page/materials:
// empty (or omitted) RHS denotes an epsilon production.
type RawRule struct {
	ID  string   `json:"id"`
	LHS string   `json:"lhs"`
	RHS []string `json:"rhs"`
}

// RuleInput accepts either a structured production object or a DSL string
// such as "S->a A d" (the shape used by materials/cases.json).
type RuleInput struct {
	DSL string  `json:"-"`
	Raw RawRule `json:"-"`
}

func (r *RuleInput) UnmarshalJSON(b []byte) error {
	var s string
	if err := json.Unmarshal(b, &s); err == nil {
		r.DSL = strings.TrimSpace(s)
		return nil
	}
	var raw RawRule
	if err := json.Unmarshal(b, &raw); err != nil {
		return err
	}
	r.Raw = raw
	return nil
}

// GrammarInput is the JSON grammar envelope. Both the declared
// terminals/nonterminals form (materials/grammar.json) and the flat
// string-rules form (materials/cases.json) are accepted.
type GrammarInput struct {
	Terminals    []string    `json:"terminals"`
	Nonterminals []string    `json:"nonterminals"`
	Start        string      `json:"start"`
	Rules        []RuleInput `json:"rules"`
	Productions  []RuleInput `json:"productions"`
}

// Prod is one normalized production. Index is its position in Grammar.All
// (user productions keep their slice index; the augmented production is last).
type Prod struct {
	Index   int      `json:"-"`
	ID      string   `json:"id"`
	LHS     string   `json:"lhs"`
	RHS     []string `json:"rhs"`
	Epsilon bool     `json:"epsilon"`
	DSL     string   `json:"dsl,omitempty"`
}

// Display renders the production with ε for an empty right-hand side.
func (p *Prod) Display() string {
	rhs := strings.Join(p.RHS, " ")
	if p.Epsilon {
		rhs = "ε"
	}
	return p.LHS + " → " + rhs
}

// Grammar is the normalized, validated grammar plus derived sets.
type Grammar struct {
	Start        string             `json:"start"`
	AugLHS       string             `json:"augmentedStart"`
	Terminals    []string           `json:"terminals"`
	Nonterminals []string           `json:"nonterminals"`
	Prods        []*Prod            `json:"productions"`
	Aug          *Prod              `json:"-"`
	All          []*Prod            `json:"-"`
	ProdsOfNT    map[string][]*Prod `json:"-"`

	TerminalSet map[string]bool            `json:"-"`
	NTSet       map[string]bool            `json:"-"`
	Nullable    map[string]bool            `json:"-"`
	First       map[string]map[string]bool `json:"-"`
	Notes       []string                   `json:"notes"`
}

// ValidSymbol reports whether s is a non-empty ASCII printable token id
// without whitespace. EOF ("$") is rejected separately by the caller.
func ValidSymbol(s string) bool {
	if s == "" {
		return false
	}
	for _, r := range s {
		if r < 33 || r > 126 { // ASCII printable, excluding space
			return false
		}
	}
	return true
}

// ParseDSL parses a string rule like "E->E + E" or "A→epsilon".
// A sole RHS token of epsilon/ε/eps means an empty (ε) right-hand side.
func ParseDSL(text string) (lhs string, rhs []string, err error) {
	s := strings.TrimSpace(text)
	if s == "" {
		return "", nil, fmt.Errorf("空规则")
	}
	arrow := -1
	arrowLen := 0
	for _, a := range []string{"->", "→", "=>"} {
		if i := strings.Index(s, a); i >= 0 && (arrow == -1 || i < arrow) {
			arrow = i
			arrowLen = len(a)
		}
	}
	if arrow < 0 {
		return "", nil, fmt.Errorf("规则 %q 缺少箭头（支持 -> 或 →）", text)
	}
	lhs = strings.TrimSpace(s[:arrow])
	right := strings.TrimSpace(s[arrow+arrowLen:])
	if !ValidSymbol(lhs) {
		return "", nil, fmt.Errorf("规则 %q 的左部符号非法（需要 ASCII 非空符号）", text)
	}
	if right == "" {
		return lhs, []string{}, nil
	}
	fields := strings.Fields(right)
	if len(fields) == 1 {
		switch fields[0] {
		case "epsilon", "ε", "eps", "εpsilon":
			return lhs, []string{}, nil
		}
	}
	rhs = make([]string, 0, len(fields))
	for _, f := range fields {
		if !ValidSymbol(f) {
			return "", nil, fmt.Errorf("规则 %q 中的符号 %q 不是 ASCII 符号 ID", text, f)
		}
		if f == EOF {
			return "", nil, fmt.Errorf("EOF 标记 %q 由系统保留，不能写进产生式", EOF)
		}
		rhs = append(rhs, f)
	}
	return lhs, rhs, nil
}

func dedupeOrdered(in []string) []string {
	seen := map[string]bool{}
	out := make([]string, 0, len(in))
	for _, s := range in {
		if !seen[s] {
			seen[s] = true
			out = append(out, s)
		}
	}
	return out
}

// Normalize validates the input and computes nullability and FIRST sets.
func Normalize(in *GrammarInput) (*Grammar, error) {
	if in == nil {
		return nil, fmt.Errorf("缺少文法输入")
	}
	rawRules := append([]RuleInput{}, in.Rules...)
	rawRules = append(rawRules, in.Productions...)
	if len(rawRules) == 0 {
		return nil, fmt.Errorf("至少需要一条产生式")
	}

	type parsed struct {
		id  string
		lhs string
		rhs []string
		dsl string
	}
	parsedRules := make([]parsed, 0, len(rawRules))
	idSeen := map[string]bool{}
	for i, ri := range rawRules {
		var id, lhs string
		var rhs []string
		var dsl string
		if ri.DSL != "" {
			dsl = ri.DSL
			l, r, err := ParseDSL(ri.DSL)
			if err != nil {
				return nil, err
			}
			lhs, rhs = l, r
			id = fmt.Sprintf("r%d", i)
		} else {
			rr := ri.Raw
			id = strings.TrimSpace(rr.ID)
			lhs = strings.TrimSpace(rr.LHS)
			rhs = append([]string{}, rr.RHS...)
			if id == "" {
				id = fmt.Sprintf("r%d", i)
			}
			if !ValidSymbol(lhs) {
				return nil, fmt.Errorf("第 %d 条产生式的 lhs %q 非法", i+1, rr.LHS)
			}
			for _, s := range rhs {
				if !ValidSymbol(s) {
					return nil, fmt.Errorf("产生式 %s 的 rhs 符号 %q 非法（需要 ASCII 符号 ID；ε 请用空 rhs 表示）", id, s)
				}
				if s == EOF {
					return nil, fmt.Errorf("EOF 标记 %q 由系统独立保留，不能写进产生式", EOF)
				}
			}
		}
		if idSeen[id] {
			return nil, fmt.Errorf("产生式 ID 重复：%q（ID 必须唯一，项目身份依赖它）", id)
		}
		idSeen[id] = true
		parsedRules = append(parsedRules, parsed{id: id, lhs: lhs, rhs: rhs, dsl: dsl})
	}

	declT := dedupeOrdered(append([]string{}, in.Terminals...))
	declNT := dedupeOrdered(append([]string{}, in.Nonterminals...))
	for _, s := range declT {
		if !ValidSymbol(s) || s == EOF {
			return nil, fmt.Errorf("显式声明的终结符 %q 非法或使用了保留 EOF", s)
		}
	}
	for _, s := range declNT {
		if !ValidSymbol(s) || s == EOF {
			return nil, fmt.Errorf("显式声明的非终结符 %q 非法或使用了保留 EOF", s)
		}
	}
	declTSet := map[string]bool{}
	for _, s := range declT {
		declTSet[s] = true
	}
	declNTSet := map[string]bool{}
	for _, s := range declNT {
		declNTSet[s] = true
	}
	for _, t := range declT {
		if declNTSet[t] {
			return nil, fmt.Errorf("terminals 与 nonterminals 互斥，但 %q 同时出现在两者中", t)
		}
	}

	// Nonterminals: explicit declaration wins; otherwise infer from LHS order.
	var nts []string
	ntSet := map[string]bool{}
	if len(declNT) > 0 {
		nts = append([]string{}, declNT...)
		for _, s := range nts {
			ntSet[s] = true
		}
	} else {
		for _, pr := range parsedRules {
			if !ntSet[pr.lhs] {
				ntSet[pr.lhs] = true
				nts = append(nts, pr.lhs)
			}
		}
	}
	for _, pr := range parsedRules {
		if !ntSet[pr.lhs] {
			return nil, fmt.Errorf("产生式 %s 的左部 %q 未在 nonterminals 中声明", pr.id, pr.lhs)
		}
		if declTSet[pr.lhs] {
			return nil, fmt.Errorf("左部 %q 同时被声明为终结符", pr.lhs)
		}
	}

	// Terminals: explicit declaration wins; otherwise infer from RHS symbols
	// that are not nonterminals, in first-appearance order.
	var terms []string
	tSet := map[string]bool{}
	if len(declT) > 0 {
		terms = append([]string{}, declT...)
		for _, s := range terms {
			tSet[s] = true
		}
	} else {
		for _, pr := range parsedRules {
			for _, s := range pr.rhs {
				if !ntSet[s] && !tSet[s] {
					tSet[s] = true
					terms = append(terms, s)
				}
			}
		}
	}
	if len(declT) > 0 {
		for _, pr := range parsedRules {
			for _, s := range pr.rhs {
				if !tSet[s] && !ntSet[s] {
					return nil, fmt.Errorf("产生式 %s 使用了未声明符号 %q（请加入 terminals/nonterminals）", pr.id, s)
				}
			}
		}
	}
	for _, s := range declT {
		if ntSet[s] {
			return nil, fmt.Errorf("终结符 %q 与非终结符集合冲突", s)
		}
	}

	start := strings.TrimSpace(in.Start)
	if start == "" {
		start = parsedRules[0].lhs
	}
	if !ntSet[start] {
		return nil, fmt.Errorf("start=%q 不是已声明的非终结符", start)
	}

	g := &Grammar{
		Start:        start,
		AugLHS:       start + "′",
		Terminals:    terms,
		Nonterminals: nts,
		TerminalSet:  tSet,
		NTSet:        ntSet,
		Nullable:     map[string]bool{},
		First:        map[string]map[string]bool{},
		ProdsOfNT:    map[string][]*Prod{},
	}

	for i, pr := range parsedRules {
		p := &Prod{
			Index:   i,
			ID:      pr.id,
			LHS:     pr.lhs,
			RHS:     append([]string{}, pr.rhs...),
			Epsilon: len(pr.rhs) == 0,
			DSL:     pr.dsl,
		}
		g.Prods = append(g.Prods, p)
		g.ProdsOfNT[p.LHS] = append(g.ProdsOfNT[p.LHS], p)
	}
	g.Aug = &Prod{
		Index: len(g.Prods),
		ID:    AugID,
		LHS:   g.AugLHS,
		RHS:   []string{start},
	}
	g.All = append(append([]*Prod{}, g.Prods...), g.Aug)

	if len(in.Terminals) == 0 || len(in.Nonterminals) == 0 {
		g.Notes = append(g.Notes, "未显式声明 terminals/nonterminals，已按产生式自动推断分类")
	}
	if len(g.Notes) == 0 {
		g.Notes = append(g.Notes, "符号集合由输入显式声明，terminals 与 nonterminals 互斥")
	}

	g.computeNullable()
	g.computeFirst()
	return g, nil
}

// computeNullable fixed-point: a nonterminal is nullable when one of its
// productions has an all-nullable right-hand side (empty RHS qualifies).
// This converges for indirect chains (A->B, B->ε) and cyclic left recursion.
func (g *Grammar) computeNullable() {
	changed := true
	for changed {
		changed = false
		for _, p := range g.Prods {
			if g.Nullable[p.LHS] {
				continue
			}
			ok := true
			for _, s := range p.RHS {
				if !g.Nullable[s] { // terminals are never nullable
					ok = false
					break
				}
			}
			if ok {
				g.Nullable[p.LHS] = true
				changed = true
			}
		}
	}
}

// computeFirst computes FIRST(symbol) for terminals and nonterminals via a
// fixed point so left-recursive rules (E->E+E) converge without recursion.
func (g *Grammar) computeFirst() {
	for _, t := range g.Terminals {
		g.First[t] = map[string]bool{t: true}
	}
	for _, nt := range g.Nonterminals {
		g.First[nt] = map[string]bool{}
	}
	changed := true
	for changed {
		changed = false
		for _, p := range g.Prods {
			dst := g.First[p.LHS]
			for _, s := range p.RHS {
				fs := g.First[s]
				for t := range fs {
					if !dst[t] {
						dst[t] = true
						changed = true
					}
				}
				if !g.Nullable[s] {
					break
				}
			}
		}
	}
}

// FirstSequence returns the terminals that can begin the string syms,
// followed by the extra lookahead symbols when every symbol in syms is
// nullable. extra normally contains one LR(1) lookahead (often EOF).
func (g *Grammar) FirstSequence(syms []string, extra ...string) map[string]bool {
	out := map[string]bool{}
	allNullable := true
	for _, s := range syms {
		if g.TerminalSet[s] {
			out[s] = true
			allNullable = false
			break
		}
		for t := range g.First[s] {
			out[t] = true
		}
		if !g.Nullable[s] {
			allNullable = false
			break
		}
	}
	if allNullable {
		for _, e := range extra {
			out[e] = true
		}
	}
	return out
}

// ValidateTokens checks the token sequence against declared terminals.
func (g *Grammar) ValidateTokens(tokens []string) error {
	var unknown []string
	for _, t := range tokens {
		if t == EOF {
			return fmt.Errorf("token 序列不能包含保留 EOF 标记 %q", EOF)
		}
		if !g.TerminalSet[t] {
			unknown = append(unknown, t)
		}
	}
	if len(unknown) > 0 {
		return fmt.Errorf("token 包含未声明的终结符：%s", strings.Join(unknown, ", "))
	}
	return nil
}

// SortedStrings returns sorted unique strings.
func SortedStrings(set map[string]bool) []string {
	out := make([]string, 0, len(set))
	for s := range set {
		out = append(out, s)
	}
	sort.Strings(out)
	return out
}

// SortedKeys returns sorted map keys.
func SortedKeys[V any](m map[string]V) []string {
	out := make([]string, 0, len(m))
	for k := range m {
		out = append(out, k)
	}
	sort.Strings(out)
	return out
}
