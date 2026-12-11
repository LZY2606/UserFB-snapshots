// Package lr implements canonical LR(1) construction, LALR(1) table
// construction by LR(0)-core merging, conflict classification and an
// LR table-driven parser. Everything is written from first principles:
// no parser generator is invoked.
package lr

import (
	"fmt"
	"sort"
)

// EOF is the system-reserved end-of-input marker. It must never appear
// in a declared production.
const EOF = "$"

// Rule is one production of the grammar. An empty Rhs means epsilon.
type Rule struct {
	ID  string   `json:"id"`
	LHS string   `json:"lhs"`
	Rhs []string `json:"rhs"`
}

// Grammar is the JSON input grammar: terminals and nonterminals are
// explicit and disjoint; Start must be a nonterminal.
type Grammar struct {
	Terminals    []string `json:"terminals"`
	Nonterminals []string `json:"nonterminals"`
	Start        string   `json:"start"`
	Rules        []Rule   `json:"rules"`
}

// prepared grammar with index structures.
type grammarIndex struct {
	g            *Grammar
	terminal     map[string]bool
	nonterminal  map[string]bool
	rulesByLHS   map[string][]int
	nullable     map[string]bool
	first        map[string]map[string]bool
	augStart     string // augmented start symbol S'
	augRuleIndex int    // index of S' -> Start
}

// Validate checks the structural invariants of the JSON grammar and
// returns a human readable error describing the first violation.
func (g *Grammar) Validate() error {
	if len(g.Terminals) == 0 {
		return fmt.Errorf("terminals must be a non-empty list")
	}
	if len(g.Nonterminals) == 0 {
		return fmt.Errorf("nonterminals must be a non-empty list")
	}
	seen := map[string]string{}
	check := func(syms []string, kind string) error {
		for _, s := range syms {
			if s == "" {
				return fmt.Errorf("%s contains an empty symbol id", kind)
			}
			if s == EOF {
				return fmt.Errorf("symbol %q is reserved for EOF and cannot be declared", EOF)
			}
			if prev, ok := seen[s]; ok {
				return fmt.Errorf("symbol %q declared by both %s and %s", s, prev, kind)
			}
			seen[s] = kind
		}
		return nil
	}
	if err := check(g.Terminals, "terminals"); err != nil {
		return err
	}
	if err := check(g.Nonterminals, "nonterminals"); err != nil {
		return err
	}
	if kind, ok := seen[g.start()]; !ok || kind != "nonterminals" {
		return fmt.Errorf("start %q must be a declared nonterminal", g.Start)
	}
	if len(g.Rules) == 0 {
		return fmt.Errorf("grammar has no rules")
	}
	ruleIDs := map[string]bool{}
	for i, r := range g.Rules {
		if r.ID == "" {
			return fmt.Errorf("rule at index %d has no id", i)
		}
		if ruleIDs[r.ID] {
			return fmt.Errorf("duplicate rule id %q", r.ID)
		}
		ruleIDs[r.ID] = true
		if kind, ok := seen[r.LHS]; !ok || kind != "nonterminals" {
			return fmt.Errorf("rule %q lhs %q must be a declared nonterminal", r.ID, r.LHS)
		}
		for _, sym := range r.Rhs {
			if sym == EOF {
				return fmt.Errorf("rule %q uses reserved EOF symbol %q; EOF is appended by the system and cannot be written into a production", r.ID, EOF)
			}
			if _, ok := seen[sym]; !ok {
				return fmt.Errorf("rule %q uses undeclared symbol %q", r.ID, sym)
			}
		}
	}
	reachable := map[string]bool{g.Start: true}
	queue := []string{g.Start}
	for len(queue) > 0 {
		sym := queue[0]
		queue = queue[1:]
		for _, r := range g.Rules {
			if r.LHS != sym {
				continue
			}
			for _, s := range r.Rhs {
				if seen[s] == "nonterminals" && !reachable[s] {
					reachable[s] = true
					queue = append(queue, s)
				}
			}
		}
	}
	for _, nt := range g.Nonterminals {
		if !reachable[nt] {
			return fmt.Errorf("nonterminal %q is not reachable from start %q", nt, g.Start)
		}
		hasRule := false
		for _, r := range g.Rules {
			if r.LHS == nt {
				hasRule = true
				break
			}
		}
		if !hasRule {
			return fmt.Errorf("nonterminal %q has no productions", nt)
		}
	}
	return nil
}

func (g *Grammar) start() string { return g.Start }

// prepare augments the grammar with S' -> Start and computes the
// nullable relation and FIRST sets (fixed point, so epsilon productions
// and indirectly nullable symbols converge correctly).
func (g *Grammar) prepare() (*grammarIndex, error) {
	if err := g.Validate(); err != nil {
		return nil, err
	}
	aug := fmt.Sprintf("%s'", g.Start)
	declared := map[string]bool{}
	for _, s := range append(append([]string{}, g.Terminals...), g.Nonterminals...) {
		declared[s] = true
	}
	for declared[aug] {
		aug = aug + "'"
	}
	gi := &grammarIndex{
		g:           g,
		terminal:    map[string]bool{},
		nonterminal: map[string]bool{},
		rulesByLHS:  map[string][]int{},
		nullable:    map[string]bool{},
		first:       map[string]map[string]bool{},
		augStart:    aug,
	}
	for _, t := range g.Terminals {
		gi.terminal[t] = true
	}
	for _, nt := range g.Nonterminals {
		gi.nonterminal[nt] = true
		gi.first[nt] = map[string]bool{}
	}
	augRule := Rule{ID: "__augment__", LHS: aug, Rhs: []string{g.Start}}
	allRules := make([]Rule, 0, len(g.Rules)+1)
	allRules = append(allRules, g.Rules...)
	allRules = append(allRules, augRule)
	gi.augRuleIndex = len(allRules) - 1
	gi.g = &Grammar{
		Terminals:    g.Terminals,
		Nonterminals: append(append([]string{}, g.Nonterminals...), aug),
		Start:        g.Start,
		Rules:        allRules,
	}
	gi.nonterminal[aug] = true
	gi.first[aug] = map[string]bool{}
	for i, r := range gi.g.Rules {
		gi.rulesByLHS[r.LHS] = append(gi.rulesByLHS[r.LHS], i)
	}

	// Nullable fixed point: X is nullable if some production X -> eps
	// or every symbol of some production is nullable.
	changed := true
	for changed {
		changed = false
		for _, r := range gi.g.Rules {
			if gi.nullable[r.LHS] {
				continue
			}
			allNull := true
			for _, s := range r.Rhs {
				if gi.terminal[s] || !gi.nullable[s] {
					allNull = false
					break
				}
			}
			if allNull {
				gi.nullable[r.LHS] = true
				changed = true
			}
		}
	}

	// FIRST fixed point over nonterminals.
	changed = true
	for changed {
		changed = false
		for _, r := range gi.g.Rules {
			set := gi.first[r.LHS]
			for _, s := range r.Rhs {
				if gi.terminal[s] {
					if !set[s] {
						set[s] = true
						changed = true
					}
					break
				}
				for t := range gi.first[s] {
					if !set[t] {
						set[t] = true
						changed = true
					}
				}
				if !gi.nullable[s] {
					break
				}
			}
		}
	}
	return gi, nil
}

// firstOfWord returns FIRST(beta) plus lookaheads from `extra` when
// every symbol of beta is nullable. The result is a sorted, deduplicated
// terminal list.
func (gi *grammarIndex) firstOfWord(beta []string, extra map[string]bool) map[string]bool {
	out := map[string]bool{}
	allNullable := true
	for _, s := range beta {
		if gi.terminal[s] {
			out[s] = true
			allNullable = false
			break
		}
		for t := range gi.first[s] {
			out[t] = true
		}
		if !gi.nullable[s] {
			allNullable = false
			break
		}
	}
	if allNullable {
		for t := range extra {
			out[t] = true
		}
	}
	return out
}

func sortedStrings(m map[string]bool) []string {
	out := make([]string, 0, len(m))
	for s := range m {
		out = append(out, s)
	}
	sort.Strings(out)
	return out
}
