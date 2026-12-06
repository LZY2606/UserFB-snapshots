// Independent witness replay.
//
// This file intentionally duplicates a small interpreter instead of calling
// Eval/execute from checker.go. The requirement is that a witness can be
// replayed without trusting the analyzer's internal propagation, so a bug in
// the analyzer cannot make its own witness "verified".
package checker

import "fmt"

// ReplayViolation is one illegal instruction found by the replay.
type ReplayViolation struct {
	Line    int      `json:"line"`
	Text    string   `json:"text"`
	Code    string   `json:"code"`
	Message string   `json:"message"`
	Chain   []string `json:"chain"`
}

// Replay replays a full concrete flag assignment against the raw program and
// returns every violation found, in execution order. Illegal instructions do
// not change the replayed state, exactly like the analyzer's rule; replay
// therefore continues past a violation.
//
// Execution below shares no code with checker.go's execute().
func Replay(raw RawProgram, values map[string]bool) ([]ReplayViolation, error) {
	p, err := Parse(raw)
	if err != nil {
		return nil, err
	}
	for _, f := range p.Flags {
		if _, ok := values[f]; !ok {
			return nil, fmt.Errorf("witness is missing flag %q", f)
		}
	}
	for f := range values {
		known := false
		for _, g := range p.Flags {
			if g == f {
				known = true
				break
			}
		}
		if !known {
			return nil, fmt.Errorf("witness contains unknown flag %q", f)
		}
	}
	r := &replayer{bind: map[string]*rpBinding{}}
	r.run(p.Instr, values)
	return r.violations, nil
}

type rpBinding struct {
	name     string
	kind     string
	parent   string
	children []string
}

type replayer struct {
	bind       map[string]*rpBinding
	violations []ReplayViolation
}

func (r *replayer) run(instrs []Instruction, values map[string]bool) {
	for _, in := range instrs {
		if in.Kind == "if" {
			body := in.Else
			if in.Cond.Eval(values) {
				body = in.Then
			}
			r.run(body, values)
			continue
		}
		if v := r.step(in); v != nil {
			r.violations = append(r.violations, *v)
		}
	}
}

func (r *replayer) get(name string) *rpBinding { return r.bind[name] }

func (r *replayer) kids(name string) []string {
	b := r.get(name)
	if b == nil {
		return nil
	}
	var out []string
	for _, c := range b.children {
		if r.get(c) != nil {
			out = append(out, c)
		}
	}
	return out
}

func (r *replayer) allDesc(name string) []string {
	var out []string
	var walk func(string)
	walk = func(n string) {
		for _, c := range r.kids(n) {
			out = append(out, c)
			walk(c)
		}
	}
	walk(name)
	return out
}

func (r *replayer) chain(name string) []string {
	var rev []string
	seen := map[string]bool{}
	for cur := name; cur != "" && !seen[cur]; cur = r.get(cur).parent {
		seen[cur] = true
		rev = append(rev, cur)
	}
	out := make([]string, len(rev))
	for i, n := range rev {
		out[len(rev)-1-i] = n
	}
	if out == nil {
		out = []string{}
	}
	return out
}

func (r *replayer) firstExclusiveRoot(owner string) string {
	ob := r.get(owner)
	if ob == nil || ob.kind != KindOwner {
		return ""
	}
	for _, d := range r.allDesc(owner) {
		db := r.get(d)
		if db == nil || db.kind != KindMut {
			continue
		}
		root := true
		for p := db.parent; p != "" && p != owner; {
			pb := r.get(p)
			if pb == nil {
				break
			}
			if pb.kind == KindMut {
				root = false
				break
			}
			p = pb.parent
		}
		if root {
			return d
		}
	}
	return ""
}

func (r *replayer) step(in Instruction) *ReplayViolation {
	fail := func(code, msg string, chain []string) *ReplayViolation {
		if chain == nil {
			chain = []string{}
		}
		return &ReplayViolation{Line: in.Line, Text: in.Text, Code: code, Message: msg, Chain: chain}
	}
	switch in.Kind {
	case "own":
		if r.get(in.Src) != nil {
			return fail(CodeNameBusy, "name already bound", nil)
		}
		r.bind[in.Src] = &rpBinding{name: in.Src, kind: KindOwner}
	case "shared", "mut":
		src := r.get(in.Src)
		if src == nil {
			return fail(CodeUnbound, "source is not a live binding", nil)
		}
		if r.get(in.Dst) != nil {
			return fail(CodeNameBusy, "destination name already bound", nil)
		}
		if in.Kind == KindShared {
			if src.kind == KindOwner && r.firstExclusiveRoot(in.Src) != "" {
				return fail(CodeExclusive, "owner already has an active exclusive root borrow", r.chain(r.firstExclusiveRoot(in.Src)))
			}
		} else {
			if src.kind == KindOwner && len(r.allDesc(in.Src)) > 0 {
				desc := r.allDesc(in.Src)
				return fail(CodeBorrowed, "owner has borrows", r.chain(desc[0]))
			}
			if src.kind == KindShared {
				return fail(CodeSharedBorrow, "shared ref is read-only", r.chain(in.Src))
			}
		}
		r.bind[in.Dst] = &rpBinding{name: in.Dst, kind: in.Kind, parent: in.Src}
		r.bind[in.Src].children = append(r.bind[in.Src].children, in.Dst)
	case "read":
		b := r.get(in.Src)
		if b == nil {
			return fail(CodeUnbound, "not a live binding", nil)
		}
		switch b.kind {
		case KindOwner:
			if root := r.firstExclusiveRoot(in.Src); root != "" {
				return fail(CodeExclusive, "owner has an active exclusive root borrow", r.chain(root))
			}
		case KindMut:
			if len(r.kids(in.Src)) > 0 {
				return fail(CodeFrozen, "exclusive ref is frozen by child borrows", r.chain(r.kids(in.Src)[0]))
			}
		}
	case "write":
		b := r.get(in.Src)
		if b == nil {
			return fail(CodeUnbound, "not a live binding", nil)
		}
		switch b.kind {
		case KindOwner:
			if len(r.allDesc(in.Src)) > 0 {
				desc := r.allDesc(in.Src)
				return fail(CodeBorrowed, "owner has borrows", r.chain(desc[0]))
			}
		case KindShared:
			return fail(CodeSharedWrite, "shared ref is read-only", r.chain(in.Src))
		case KindMut:
			if len(r.kids(in.Src)) > 0 {
				return fail(CodeFrozen, "exclusive ref is frozen by child borrows", r.chain(r.kids(in.Src)[0]))
			}
		}
	case "move":
		b := r.get(in.Src)
		if b == nil {
			return fail(CodeUnbound, "not a live binding", nil)
		}
		if b.kind != KindOwner {
			return fail(CodeMoveRef, "only owners can be moved", r.chain(in.Src))
		}
		if len(r.allDesc(in.Src)) > 0 {
			desc := r.allDesc(in.Src)
			return fail(CodeBorrowed, "owner has borrows", r.chain(desc[0]))
		}
		if r.get(in.Dst) != nil {
			return fail(CodeNameBusy, "move destination already bound", nil)
		}
		delete(r.bind, in.Src)
		b.name = in.Dst
		r.bind[in.Dst] = b
	case "end":
		b := r.get(in.Src)
		if b == nil {
			return fail(CodeUnbound, "not a live binding", nil)
		}
		if b.kind == KindOwner {
			return fail(CodeEndOwner, "owners cannot be ended", nil)
		}
		if len(r.kids(in.Src)) > 0 {
			return fail(CodeEndChildren, "ref still has live child refs", r.chain(r.kids(in.Src)[0]))
		}
		delete(r.bind, in.Src)
		if p := r.get(b.parent); p != nil {
			kept := p.children[:0]
			for _, c := range p.children {
				if c != in.Src {
					kept = append(kept, c)
				}
			}
			p.children = kept
		}
	default:
		return fail(CodeBadInstr, "unsupported instruction", nil)
	}
	return nil
}

// ExpectedViolation is one analyzer-side violation the replay must match.
type ExpectedViolation struct {
	Line int
	Code string
}

// VerifyWitness replays values and compares the complete violation sequence
// with the analyzer's expectation for the same assignment. Comparing every
// line and code (not just the reported diagnostic) catches divergence
// anywhere on the witness path.
func VerifyWitness(raw RawProgram, values map[string]bool, expected []ExpectedViolation) (bool, string) {
	vs, err := Replay(raw, values)
	if err != nil {
		return false, fmt.Sprintf("replay error: %v", err)
	}
	if len(vs) != len(expected) {
		return false, fmt.Sprintf("replay found %d violations, analyzer expected %d", len(vs), len(expected))
	}
	for i, v := range vs {
		if v.Line != expected[i].Line || v.Code != expected[i].Code {
			return false, fmt.Sprintf("replay violation %d is (%d,%s), expected (%d,%s)",
				i, v.Line, v.Code, expected[i].Line, expected[i].Code)
		}
	}
	return true, ""
}
