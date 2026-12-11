package lr

import (
	"fmt"
)

// ParseDecision selects one candidate action at a conflict cell.
// ActionIdentity values are produced by the DTO layer and are based on
// item-set/production identity rather than state numbers, so a choice
// survives grammar edits that renumber states.
type ParseDecision struct {
	StateFingerprint string `json:"stateFingerprint"`
	Symbol           string `json:"symbol"`
	ActionIdentity   string `json:"actionIdentity"`
}

type parseStep struct {
	stateStack  []int
	symbolStack []string
	remaining   []string
	lookahead   string
	candidates  []*tableAction
	chosen      *tableAction
	status      string // "ok" | "conflict" | "error" | "accept"
	message     string
}

// parseResult is the engine-level outcome of a table-driven parse.
type parseResult struct {
	steps         []parseStep
	status        string // "accepted" | "conflict" | "error"
	conflictAt    int
	usedDecisions []ParseDecision
}

const maxParseSteps = 100_000

// runParse drives ACTION/GOTO. On a multi-candidate cell it stops
// unless the caller supplied a matching decision; it never picks the
// first candidate automatically.
func (gi *grammarIndex) runParse(t *lrTable, fingerprints map[int]string, tokens []string, decisions []ParseDecision) (*parseResult, error) {
	for _, tk := range tokens {
		if !gi.terminal[tk] {
			return nil, fmt.Errorf("token %q is not a declared terminal", tk)
		}
	}
	input := append(append([]string{}, tokens...), EOF)
	res := &parseResult{status: "accepted"}
	stateStack := []int{0}
	var symbolStack []string

	for {
		if len(res.steps) >= maxParseSteps {
			res.status = "error"
			return res, fmt.Errorf("parse exceeded %d steps (possible epsilon cycle); aborting", maxParseSteps)
		}
		top := stateStack[len(stateStack)-1]
		la := input[0]
		step := parseStep{
			stateStack:  append([]int(nil), stateStack...),
			symbolStack: append([]string(nil), symbolStack...),
			remaining:   append([]string(nil), input...),
			lookahead:   la,
			status:      "ok",
		}
		var cell *tableCell
		if row, ok := t.actionCells[top]; ok {
			cell = row[la]
		}
		if cell == nil || len(cell.actions) == 0 {
			step.status = "error"
			step.message = fmt.Sprintf("no ACTION entry for state %d on lookahead %q", top, la)
			res.steps = append(res.steps, step)
			res.status = "error"
			return res, nil
		}
		var acts []*tableAction
		for _, k := range sortedStringKeys(cell.actions) {
			acts = append(acts, cell.actions[k])
		}
		step.candidates = acts

		var chosen *tableAction
		if len(acts) == 1 {
			chosen = acts[0]
		} else {
			// Conflict cell: consult identity-based decisions only.
			// The whole decision list is scanned each time, so the same
			// conflict cell reached again (left-recursive loops) still
			// resolves; nothing ever picks a candidate by position.
			for _, dec := range decisions {
				if dec.StateFingerprint != fingerprints[top] || dec.Symbol != la {
					continue
				}
				for _, a := range acts {
					if gi.actionIdentity(a, fingerprints) == dec.ActionIdentity {
						chosen = a
						res.usedDecisions = append(res.usedDecisions, ParseDecision{
							StateFingerprint: fingerprints[top],
							Symbol:           la,
							ActionIdentity:   gi.actionIdentity(a, fingerprints),
						})
						break
					}
				}
				if chosen != nil {
					break
				}
			}
			if chosen == nil {
				step.status = "conflict"
				step.message = fmt.Sprintf("conflict in state %d on lookahead %q: %d candidates; parse stops for an explicit choice", top, la, len(acts))
				res.steps = append(res.steps, step)
				res.status = "conflict"
				res.conflictAt = len(res.steps) - 1
				return res, nil
			}
		}
		step.chosen = chosen

		switch chosen.kind {
		case actAccept:
			step.status = "accept"
			res.steps = append(res.steps, step)
			res.status = "accepted"
			return res, nil
		case actShift:
			stateStack = append(stateStack, chosen.target)
			symbolStack = append(symbolStack, la)
			input = input[1:]
		case actReduce:
			r := gi.g.Rules[chosen.ruleIdx]
			for range r.Rhs {
				stateStack = stateStack[:len(stateStack)-1]
			}
			symbolStack = trimSymbols(symbolStack, len(r.Rhs))
			symbolStack = append(symbolStack, r.LHS)
			gotoRow := t.gotoTable[stateStack[len(stateStack)-1]]
			next, ok := gotoRow[r.LHS]
			if !ok {
				step.status = "error"
				step.message = fmt.Sprintf("no GOTO entry for %s after reducing rule %s", r.LHS, r.ID)
				res.steps = append(res.steps, step)
				res.status = "error"
				return res, nil
			}
			stateStack = append(stateStack, next)
		}
		res.steps = append(res.steps, step)
	}
}

func trimSymbols(stack []string, n int) []string {
	if n == 0 {
		return stack
	}
	return append([]string(nil), stack[:len(stack)-n]...)
}

// actionIdentity is the numbering-independent identity of a candidate,
// used for conflict-choice persistence across grammar edits.
func (gi *grammarIndex) actionIdentity(a *tableAction, fingerprints map[int]string) string {
	switch a.kind {
	case actShift:
		return "shift:" + fingerprints[a.target]
	case actReduce:
		return "reduce:" + gi.g.Rules[a.ruleIdx].ID
	default:
		return "accept"
	}
}
