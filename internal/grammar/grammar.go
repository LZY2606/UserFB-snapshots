// Package grammar parses and validates JSON grammars.
//
// Symbol IDs are plain ASCII strings. Terminals and nonterminals are declared
// explicitly and must be disjoint. An empty rhs denotes an epsilon production.
// EOF ("$") is reserved by the system and must never appear in a production.
package grammar

import (
	"fmt"
	"sort"
)

// EOF is the reserved end-of-input terminal. It never appears in a production.
const EOF = "$"

// Rule is one production. An empty Rhs means epsilon.
type Rule struct {
	ID  string   `json:"id"`
	LHS string   `json:"lhs"`
	Rhs []string `json:"rhs"`
}

// Grammar is the validated input grammar plus its augmented start rule.
type Grammar struct {
	Terminals    []string `json:"terminals"`
	Nonterminals []string `json:"nonterminals"`
	Start        string   `json:"start"`
	Rules        []Rule   `json:"rules"`

	terminal    map[string]bool
	nonterminal map[string]bool
	rulesOf     map[string][]int
	nullable    map[string]bool
	first       map[string]map[string]bool
}

// Input mirrors the accepted JSON document.
type Input struct {
	Terminals    []string `json:"terminals"`
	Nonterminals []string `json:"nonterminals"`
	Start        string   `json:"start"`
	Rules        []Rule   `json:"rules"`
}

// Build validates the input and precomputes FIRST/nullable information.
func Build(in Input) (*Grammar, error) {
	g := &Grammar{
		Terminals:    in.Terminals,
		Nonterminals: in.Nonterminals,
		Start:        in.Start,
		Rules:        in.Rules,
		terminal:     map[string]bool{},
		nonterminal:  map[string]bool{},
		rulesOf:      map[string][]int{},
		nullable:     map[string]bool{},
		first:        map[string]map[string]bool{},
	}
	if len(g.Terminals) == 0 {
		return nil, fmt.Errorf("terminals must be a non-empty list")
	}
	if len(g.Nonterminals) == 0 {
		return nil, fmt.Errorf("nonterminals must be a non-empty list")
	}
	for _, t := range g.Terminals {
		if t == "" {
			return nil, fmt.Errorf("terminal symbol id must not be empty")
		}
		if t == EOF {
			return nil, fmt.Errorf("%q is the reserved EOF symbol and must not be declared or used in a production", EOF)
		}
		if g.terminal[t] {
			return nil, fmt.Errorf("terminal %q declared more than once", t)
		}
		g.terminal[t] = true
	}
	for _, nt := range g.Nonterminals {
		if nt == "" {
			return nil, fmt.Errorf("nonterminal symbol id must not be empty")
		}
		if nt == EOF {
			return nil, fmt.Errorf("%q is the reserved EOF symbol", EOF)
		}
		if g.terminal[nt] {
			return nil, fmt.Errorf("symbol %q is declared as both terminal and nonterminal", nt)
		}
		if g.nonterminal[nt] {
			return nil, fmt.Errorf("nonterminal %q declared more than once", nt)
		}
		g.nonterminal[nt] = true
	}
	if !g.nonterminal[g.Start] {
		return nil, fmt.Errorf("start symbol %q must be one of the declared nonterminals", g.Start)
	}
	if len(g.Rules) == 0 {
		return nil, fmt.Errorf("rules must be a non-empty list")
	}
	seenID := map[string]bool{}
	for i, r := range g.Rules {
		if r.ID == "" {
			return nil, fmt.Errorf("rule at index %d has an empty id", i)
		}
		if seenID[r.ID] {
			return nil, fmt.Errorf("duplicate rule id %q", r.ID)
		}
		seenID[r.ID] = true
		if !g.nonterminal[r.LHS] {
			return nil, fmt.Errorf("rule %q: lhs %q is not a declared nonterminal", r.ID, r.LHS)
		}
		for _, sym := range r.Rhs {
			if sym == EOF {
				return nil, fmt.Errorf("rule %q uses reserved EOF symbol %q", r.ID, EOF)
			}
			if !g.terminal[sym] && !g.nonterminal[sym] {
				return nil, fmt.Errorf("rule %q references undeclared symbol %q", r.ID, sym)
			}
		}
		if g.Rules[i].Rhs == nil {
			// Normalize an omitted rhs to an explicit epsilon production.
			g.Rules[i].Rhs = []string{}
		}
		g.rulesOf[r.LHS] = append(g.rulesOf[r.LHS], i)
	}
	if len(g.rulesOf[g.Start]) == 0 {
		return nil, fmt.Errorf("start symbol %q has no productions", g.Start)
	}
	g.computeNullable()
	g.computeFirst()
	return g, nil
}

// IsTerminal reports whether sym is a declared terminal.
func (g *Grammar) IsTerminal(sym string) bool { return g.terminal[sym] }

// IsNonterminal reports whether sym is a declared nonterminal.
func (g *Grammar) IsNonterminal(sym string) bool { return g.nonterminal[sym] }

// RulesFor returns the rule indices whose lhs is nt, in declaration order.
func (g *Grammar) RulesFor(nt string) []int { return g.rulesOf[nt] }

// Nullable reports whether nt can derive epsilon (directly or indirectly).
func (g *Grammar) Nullable(nt string) bool { return g.nullable[nt] }

// FirstSet returns the terminals that can start a derivation of sym.
// Epsilon is never stored; callers use Nullable for that case.
func (g *Grammar) FirstSet(sym string) map[string]bool {
	if g.terminal[sym] {
		return map[string]bool{sym: true}
	}
	return g.first[sym]
}

// FirstOfSeq computes FIRST(beta) for a sequence of grammar symbols,
// appending each element of add when the whole sequence is nullable.
func (g *Grammar) FirstOfSeq(seq []string, add map[string]bool) map[string]bool {
	out := map[string]bool{}
	allNullable := true
	for _, sym := range seq {
		if g.terminal[sym] {
			out[sym] = true
			allNullable = false
			break
		}
		for t := range g.first[sym] {
			out[t] = true
		}
		if !g.nullable[sym] {
			allNullable = false
			break
		}
	}
	if allNullable {
		for t := range add {
			out[t] = true
		}
	}
	return out
}

func (g *Grammar) computeNullable() {
	// Fixed-point iteration so indirect nullability (A -> B, B -> epsilon)
	// and left recursion both converge instead of looping.
	changed := true
	for changed {
		changed = false
		for i := range g.Rules {
			r := &g.Rules[i]
			if g.nullable[r.LHS] {
				continue
			}
			nullable := true
			for _, sym := range r.Rhs {
				if g.terminal[sym] || !g.nullable[sym] {
					nullable = false
					break
				}
			}
			if nullable {
				g.nullable[r.LHS] = true
				changed = true
			}
		}
	}
}

func (g *Grammar) computeFirst() {
	for _, nt := range g.Nonterminals {
		g.first[nt] = map[string]bool{}
	}
	changed := true
	for changed {
		changed = false
		for i := range g.Rules {
			r := &g.Rules[i]
			set := g.first[r.LHS]
			// An epsilon production contributes nothing to FIRST.
			for _, sym := range r.Rhs {
				if g.terminal[sym] {
					if !set[sym] {
						set[sym] = true
						changed = true
					}
					break
				}
				for t := range g.first[sym] {
					if !set[t] {
						set[t] = true
						changed = true
					}
				}
				if !g.nullable[sym] {
					break
				}
			}
		}
	}
}

// SortedSymbols returns terminals then nonterminals, each sorted, with EOF
// appended last. It gives tables a stable column order.
func (g *Grammar) SortedSymbols() (terminals, nonterminals []string) {
	terminals = append(terminals, g.Terminals...)
	nonterminals = append(nonterminals, g.Nonterminals...)
	sort.Strings(terminals)
	sort.Strings(nonterminals)
	return terminals, nonterminals
}
