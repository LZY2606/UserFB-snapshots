// Package parser runs table-driven LR(1)/LALR(1) parse traces.
//
// A trace never resolves a multi-candidate ACTION cell on its own: it stops
// at that cell and returns every candidate. An explicit resolution, keyed by
// item-set identity rather than state number, may select one candidate so
// the trace can continue. This keeps replay reproducible and makes grammar
// edits safe: a stale state number can never bind to a new state.
package parser

import (
	"fmt"
	"sort"

	"lralr/internal/grammar"
	"lralr/internal/lr"
)

// Frame is one stack entry: the state number and the symbol that entered it.
type Frame struct {
	State  int    `json:"state"`
	Symbol string `json:"symbol"`
}

// Step records one parser action with full before/after snapshots.
type Step struct {
	Index           int      `json:"index"`
	StackBefore     []Frame  `json:"stackBefore"`
	RemainingBefore []string `json:"remainingBefore"`
	Lookahead       string   `json:"lookahead"`
	// Cell holds every candidate of the consulted ACTION cell.
	Cell           []lr.Action `json:"cell"`
	Chosen         *lr.Action  `json:"chosen,omitempty"`
	Kind           string      `json:"kind"` // shift|reduce|accept|conflict|error
	RuleID         string      `json:"ruleId,omitempty"`
	RuleLHS        string      `json:"ruleLhs,omitempty"`
	RuleRhs        []string    `json:"ruleRhs,omitempty"`
	StackAfter     []Frame     `json:"stackAfter"`
	RemainingAfter []string    `json:"remainingAfter"`
	// ResolutionApplied marks a candidate chosen through an explicit resolution.
	ResolutionApplied bool   `json:"resolutionApplied,omitempty"`
	Note              string `json:"note,omitempty"`
}

// ConflictStop describes the cell at which an unresolved trace halts.
type ConflictStop struct {
	State         int         `json:"state"`
	StateIdentity string      `json:"stateIdentity"`
	Lookahead     string      `json:"lookahead"`
	Candidates    []lr.Action `json:"candidates"`
}

// Trace is the full replay up to accept, error or the first unresolved conflict.
type Trace struct {
	Table       string        `json:"table"`
	Status      string        `json:"status"` // accepted|conflict|error
	Steps       []Step        `json:"steps"`
	FinalStack  []Frame       `json:"finalStack"`
	Conflict    *ConflictStop `json:"conflict,omitempty"`
	Resolutions []Resolution  `json:"resolutions"`
}

// Resolution selects one candidate of a conflict cell. StateIdentity is the
// state's item-set identity (LR(1) signature or LALR core id) and
// TargetIdentity identifies a shift target independent of state numbers.
type Resolution struct {
	StateIdentity  string `json:"stateIdentity"`
	Lookahead      string `json:"lookahead"`
	Kind           string `json:"kind"`
	RuleID         string `json:"ruleId,omitempty"`
	TargetIdentity string `json:"targetIdentity,omitempty"`
}

// Engine parses against one selected table.
type Engine struct {
	table   *lr.Table
	rules   []lr.RuleInfo
	resKeys map[string]Resolution
}

// NewEngine builds a parser over table, where table is "lr1" or "lalr".
func NewEngine(an *lr.Analysis, table string) (*Engine, error) {
	var t *lr.Table
	switch table {
	case "lr1":
		t = an.Canonical
	case "lalr":
		t = an.LALR
	default:
		return nil, fmt.Errorf("unknown table %q (want lr1 or lalr)", table)
	}
	eng := &Engine{table: t, rules: an.Rules, resKeys: map[string]Resolution{}}
	return eng, nil
}

func resKey(identity, lookahead string) string { return identity + "\x00" + lookahead }

// SetResolutions registers explicit conflict choices for the next run.
func (e *Engine) SetResolutions(rs []Resolution) {
	e.resKeys = map[string]Resolution{}
	for _, r := range rs {
		e.resKeys[resKey(r.StateIdentity, r.Lookahead)] = r
	}
}

func cloneFrames(f []Frame) []Frame {
	out := make([]Frame, len(f))
	copy(out, f)
	return out
}

func cloneStrings(s []string) []string {
	out := make([]string, len(s))
	copy(out, s)
	return out
}

func (e *Engine) stateView(id int) *lr.StateView { return &e.table.States[id] }

func (e *Engine) stateIdentity(id int) string {
	if e.table.Kind == "lr1" {
		return e.table.States[id].Sig
	}
	return e.table.States[id].CoreID
}

// matchResolution checks whether a stored resolution names one candidate.
func (e *Engine) matchResolution(identity, lookahead string, acts []lr.Action) (lr.Action, bool) {
	r, ok := e.resKeys[resKey(identity, lookahead)]
	if !ok {
		return lr.Action{}, false
	}
	for _, a := range acts {
		if a.Kind != r.Kind {
			continue
		}
		if a.Kind == "reduce" && a.RuleID != r.RuleID {
			continue
		}
		if a.Kind == "shift" {
			if e.stateIdentity(a.State) != r.TargetIdentity {
				continue
			}
		}
		return a, true
	}
	return lr.Action{}, false
}

// Run executes the parse. tokens are declared terminals; EOF is implicit.
func (e *Engine) Run(tokens []string, validTerminals map[string]bool) *Trace {
	tr := &Trace{
		Table:       e.table.Kind,
		Status:      "error",
		Steps:       []Step{},
		Resolutions: []Resolution{},
	}
	remaining := append(cloneStrings(tokens), grammar.EOF)
	stack := []Frame{{State: 0, Symbol: ""}}

	for {
		top := stack[len(stack)-1].State
		sv := e.stateView(top)
		lookahead := remaining[0]
		step := Step{
			Index:           len(tr.Steps),
			StackBefore:     cloneFrames(stack),
			RemainingBefore: cloneStrings(remaining),
			Lookahead:       lookahead,
		}
		if lookahead != grammar.EOF && !validTerminals[lookahead] {
			step.Kind = "error"
			step.Note = fmt.Sprintf("token %q 未在 terminals 中声明", lookahead)
			step.StackAfter = cloneFrames(stack)
			step.RemainingAfter = cloneStrings(remaining)
			tr.Steps = append(tr.Steps, step)
			tr.FinalStack = cloneFrames(stack)
			return tr
		}
		cell := sv.Actions[lookahead]
		cellCopy := make([]lr.Action, len(cell))
		copy(cellCopy, cell)
		step.Cell = cellCopy
		switch {
		case len(cell) == 0:
			step.Kind = "error"
			step.Note = fmt.Sprintf("ACTION[%d, %s] 为空：该前缀在当前状态不合法", top, lookahead)
			step.StackAfter = cloneFrames(stack)
			step.RemainingAfter = cloneStrings(remaining)
			tr.Steps = append(tr.Steps, step)
			tr.FinalStack = cloneFrames(stack)
			return tr
		case len(cell) > 1:
			chosen, ok := e.matchResolution(e.stateIdentity(top), lookahead, cell)
			if !ok {
				// Stop at the concrete cell; never silently pick the first one.
				step.Kind = "conflict"
				step.Note = "该格存在多个候选动作且没有显式选择，解析在此停止"
				step.StackAfter = cloneFrames(stack)
				step.RemainingAfter = cloneStrings(remaining)
				tr.Steps = append(tr.Steps, step)
				tr.Status = "conflict"
				tr.Conflict = &ConflictStop{
					State: top, StateIdentity: e.stateIdentity(top),
					Lookahead: lookahead, Candidates: cellCopy,
				}
				tr.FinalStack = cloneFrames(stack)
				return tr
			}
			step.Chosen = &chosen
			step.ResolutionApplied = true
			if !e.applyAction(&step, &stack, &remaining, chosen) {
				tr.Steps = append(tr.Steps, step)
				tr.FinalStack = cloneFrames(stack)
				return tr
			}
		default:
			chosen := cell[0]
			step.Chosen = &chosen
			if !e.applyAction(&step, &stack, &remaining, chosen) {
				tr.Steps = append(tr.Steps, step)
				tr.FinalStack = cloneFrames(stack)
				return tr
			}
		}
		step.StackAfter = cloneFrames(stack)
		step.RemainingAfter = cloneStrings(remaining)
		tr.Steps = append(tr.Steps, step)
		if step.Kind == "accept" {
			tr.Status = "accepted"
			tr.FinalStack = cloneFrames(stack)
			return tr
		}
	}
}

// applyAction mutates stack/remaining and fills step metadata. It reports
// false when the table lacks the required GOTO entry (a table error).
func (e *Engine) applyAction(step *Step, stack *[]Frame, remaining *[]string, a lr.Action) bool {
	switch a.Kind {
	case "shift":
		token := (*remaining)[0]
		*stack = append(*stack, Frame{State: a.State, Symbol: token})
		*remaining = (*remaining)[1:]
		step.Kind = "shift"
		step.Note = fmt.Sprintf("移进 %s，进入状态 %d", token, a.State)
		return true
	case "reduce":
		r := e.rules[a.Rule]
		// Epsilon reductions pop zero frames; left recursion unwinds normally.
		if len(r.Rhs) > len(*stack) {
			step.Kind = "error"
			step.Note = fmt.Sprintf("按 %s 归约时栈深度不足", r.ID)
			return false
		}
		*stack = (*stack)[:len(*stack)-len(r.Rhs)]
		top := (*stack)[len(*stack)-1].State
		gotoState, ok := e.stateView(top).Gotos[r.LHS]
		if !ok {
			step.Kind = "error"
			step.Note = fmt.Sprintf("GOTO[%d, %s] 缺失，无法完成 %s 的归约", top, r.LHS, r.ID)
			return false
		}
		*stack = append(*stack, Frame{State: gotoState, Symbol: r.LHS})
		step.Kind = "reduce"
		step.RuleID = r.ID
		step.RuleLHS = r.LHS
		step.RuleRhs = append([]string(nil), r.Rhs...)
		step.Note = fmt.Sprintf("按 %s: %s -> %s 归约，GOTO 到状态 %d", r.ID, r.LHS, formatRhs(r.Rhs), gotoState)
		return true
	case "accept":
		step.Kind = "accept"
		step.Note = "接受：增强开始产生式归约完成"
		return true
	default:
		step.Kind = "error"
		step.Note = "未知动作类型 " + a.Kind
		return false
	}
}

func formatRhs(rhs []string) string {
	if len(rhs) == 0 {
		return "ε"
	}
	out := ""
	for i, s := range rhs {
		if i > 0 {
			out += " "
		}
		out += s
	}
	return out
}

// SortedResolutionKeys exposes stored resolutions deterministically (tests).
func (e *Engine) SortedResolutionKeys() []string {
	keys := make([]string, 0, len(e.resKeys))
	for k := range e.resKeys {
		keys = append(keys, k)
	}
	sort.Strings(keys)
	return keys
}
