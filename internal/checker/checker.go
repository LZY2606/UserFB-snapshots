// Package checker implements the tiny borrow-graph language described in
// materials/requirements.md.
//
// Design summary
//
//	A program is a flat instruction sequence plus optional `if` nodes whose
//	condition is a boolean expression over at most 8 read-only flags.
//	There are no loops, functions or native code execution.
//
//	Bindings live in one shared namespace:
//	  owner  – an independent allocation
//	  shared – a read-only reference (borrow) to an owner or another ref
//	  mut    – an exclusive reference to an owner or another ref
//
//	A binding is a node in a tree rooted at an owner. `end` removes a ref
//	from that tree; `move` renames an owner binding and transfers the
//	allocation to a fresh name.
//
//	Because flags are read-only constants, the checker verifies the program
//	for every distinct total flag assignment (2^n, n<=8). Each assignment is
//	executed independently, so two paths that cannot happen together are
//	never merged into one warning. A violation report is tied to a concrete
//	minimal condition witness, and an independent replay interpreter
//	(implemented without the analyzer's helpers) re-executes that witness.
package checker

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"regexp"
	"sort"
	"strings"
)

// Limits from the requirements.
const (
	MaxFlags        = 8
	MaxInstructions = 150
)

// ---------------------------------------------------------------------------
// Public data model
// ---------------------------------------------------------------------------

// RawProgram is the JSON shape accepted from the editor / CLI.
type RawProgram struct {
	Flags        []string      `json:"flags"`
	Program      []interface{} `json:"program"`
	Instructions []interface{} `json:"instructions,omitempty"`
}

func (r RawProgram) items() []interface{} {
	if len(r.Program) > 0 {
		return r.Program
	}
	return r.Instructions
}

// BoolExpr is a read-only boolean condition over flags.
type BoolExpr struct {
	Op   string     // "flag", "not", "and", "or"
	Flag string     // when Op == "flag"
	Args []BoolExpr // when Op is not/and/or
}

// Instruction is one parsed instruction.
type Instruction struct {
	Kind string // own|shared|mut|read|write|move|end|if
	Src  string // own name; shared/mut source; read/write/move/end target
	Dst  string // shared/mut destination; move destination
	Cond BoolExpr
	Then []Instruction
	Else []Instruction
	Line int // source-order id, used in diagnostics and traces
	Text string
}

// Program is a parsed program.
type Program struct {
	Flags []string
	Instr []Instruction
}

// ---------------------------------------------------------------------------
// Parsing
// ---------------------------------------------------------------------------

var identRE = regexp.MustCompile(`^[A-Za-z][A-Za-z0-9_]*$`)

func validName(s string) bool {
	return identRE.MatchString(s)
}

// Parse validates and parses a raw program.
func Parse(raw RawProgram) (*Program, error) {
	flags := make([]string, 0, len(raw.Flags))
	seen := map[string]bool{}
	for _, f := range raw.Flags {
		if !validName(f) {
			return nil, fmt.Errorf("flag %q is not a valid identifier", f)
		}
		if seen[f] {
			return nil, fmt.Errorf("duplicate flag %q", f)
		}
		seen[f] = true
		flags = append(flags, f)
	}
	if len(flags) > MaxFlags {
		return nil, fmt.Errorf("at most %d flags are allowed, got %d", MaxFlags, len(flags))
	}
	items := raw.items()
	if items == nil {
		return nil, fmt.Errorf(`program needs an "program" array`)
	}
	counter := 0
	instrs, err := parseItems(items, flags, 0, &counter)
	if err != nil {
		return nil, err
	}
	if counter > MaxInstructions {
		return nil, fmt.Errorf("at most %d instructions are allowed, got %d", MaxInstructions, counter)
	}
	return &Program{Flags: flags, Instr: instrs}, nil
}

func parseItems(items []interface{}, flags []string, depth int, counter *int) ([]Instruction, error) {
	if depth > 8 {
		return nil, fmt.Errorf("if nesting is too deep")
	}
	out := make([]Instruction, 0, len(items))
	for _, item := range items {
		in, err := parseItem(item, flags, depth, counter)
		if err != nil {
			return nil, err
		}
		out = append(out, in)
	}
	return out, nil
}

func parseItem(item interface{}, flags []string, depth int, counter *int) (Instruction, error) {
	*counter++
	line := *counter - 1
	switch v := item.(type) {
	case string:
		return parseTextInstruction(v, line)
	case map[string]interface{}:
		condRaw, ok := v["if"]
		if !ok {
			return Instruction{}, fmt.Errorf("object instruction must have an \"if\" condition")
		}
		cond, err := parseCond(condRaw, flags)
		if err != nil {
			return Instruction{}, fmt.Errorf("if condition: %w", err)
		}
		thenItems, err := parseBody(v["then"], flags, depth+1, counter)
		if err != nil {
			return Instruction{}, fmt.Errorf("then branch: %w", err)
		}
		elseItems, err := parseBody(v["else"], flags, depth+1, counter)
		if err != nil {
			return Instruction{}, fmt.Errorf("else branch: %w", err)
		}
		text := "if " + cond.String()
		return Instruction{Kind: "if", Cond: cond, Then: thenItems, Else: elseItems, Line: line, Text: text}, nil
	default:
		return Instruction{}, fmt.Errorf("instruction must be a string or an if object, got %T", item)
	}
}

func parseBody(v interface{}, flags []string, depth int, counter *int) ([]Instruction, error) {
	if v == nil {
		return nil, nil
	}
	items, ok := v.([]interface{})
	if !ok {
		return nil, fmt.Errorf("branch body must be an array")
	}
	return parseItems(items, flags, depth, counter)
}

func parseTextInstruction(s string, line int) (Instruction, error) {
	s = strings.TrimSpace(s)
	toks := strings.Fields(s)
	if len(toks) == 0 {
		return Instruction{}, fmt.Errorf("empty instruction")
	}
	mk := func(kind, src, dst string) (Instruction, error) {
		if !validName(src) {
			return Instruction{}, fmt.Errorf("invalid name %q", src)
		}
		if dst != "" && !validName(dst) {
			return Instruction{}, fmt.Errorf("invalid name %q", dst)
		}
		return Instruction{Kind: kind, Src: src, Dst: dst, Line: line, Text: s}, nil
	}
	switch toks[0] {
	case "own":
		if len(toks) != 2 {
			return Instruction{}, fmt.Errorf("own expects 'own <name>'")
		}
		return mk("own", toks[1], "")
	case "shared", "mut":
		if len(toks) != 4 || toks[2] != "as" {
			return Instruction{}, fmt.Errorf("%s expects '%s <source> as <name>'", toks[0], toks[0])
		}
		return mk(toks[0], toks[1], toks[3])
	case "read", "write", "end":
		if len(toks) != 2 {
			return Instruction{}, fmt.Errorf("%s expects '%s <name>'", toks[0], toks[0])
		}
		return mk(toks[0], toks[1], "")
	case "move":
		if len(toks) != 4 || toks[2] != "as" {
			return Instruction{}, fmt.Errorf("move expects 'move <owner> as <new-name>'")
		}
		return mk("move", toks[1], toks[3])
	default:
		return Instruction{}, fmt.Errorf("unknown instruction %q", toks[0])
	}
}

func parseCond(v interface{}, flags []string) (BoolExpr, error) {
	expr, err := parseCondExpr(v, 0)
	if err != nil {
		return BoolExpr{}, err
	}
	if err := expr.checkFlags(flags); err != nil {
		return BoolExpr{}, err
	}
	return expr, nil
}

func parseCondExpr(v interface{}, depth int) (BoolExpr, error) {
	if depth > 8 {
		return BoolExpr{}, fmt.Errorf("condition nesting is too deep")
	}
	switch x := v.(type) {
	case string:
		if !validName(x) {
			return BoolExpr{}, fmt.Errorf("invalid flag %q", x)
		}
		return BoolExpr{Op: "flag", Flag: x}, nil
	case map[string]interface{}:
		if len(x) != 1 {
			return BoolExpr{}, fmt.Errorf("condition object must have exactly one operator")
		}
		for op, val := range x {
			switch op {
			case "not":
				inner, err := parseCondExpr(val, depth+1)
				if err != nil {
					return BoolExpr{}, err
				}
				return BoolExpr{Op: "not", Args: []BoolExpr{inner}}, nil
			case "and", "or":
				arr, ok := val.([]interface{})
				if !ok || len(arr) != 2 {
					return BoolExpr{}, fmt.Errorf("%s expects an array of two conditions", op)
				}
				a, err := parseCondExpr(arr[0], depth+1)
				if err != nil {
					return BoolExpr{}, err
				}
				b, err := parseCondExpr(arr[1], depth+1)
				if err != nil {
					return BoolExpr{}, err
				}
				return BoolExpr{Op: op, Args: []BoolExpr{a, b}}, nil
			default:
				return BoolExpr{}, fmt.Errorf("unknown condition operator %q", op)
			}
		}
	}
	return BoolExpr{}, fmt.Errorf("condition must be a flag name or a not/and/or object")
}

func (b BoolExpr) checkFlags(flags []string) error {
	switch b.Op {
	case "flag":
		for _, f := range flags {
			if f == b.Flag {
				return nil
			}
		}
		return fmt.Errorf("undeclared flag %q", b.Flag)
	default:
		for _, a := range b.Args {
			if err := a.checkFlags(flags); err != nil {
				return err
			}
		}
	}
	return nil
}

// String renders a boolean expression in the surface syntax.
func (b BoolExpr) String() string {
	switch b.Op {
	case "flag":
		return b.Flag
	case "not":
		return "not " + b.Args[0].String()
	default:
		return b.Op + "(" + b.Args[0].String() + ", " + b.Args[1].String() + ")"
	}
}

// Eval evaluates the expression for a concrete flag assignment; unknown flags
// evaluate to false (Parse already rejects unknown flags).
func (b BoolExpr) Eval(values map[string]bool) bool {
	switch b.Op {
	case "flag":
		return values[b.Flag]
	case "not":
		return !b.Args[0].Eval(values)
	case "and":
		return b.Args[0].Eval(values) && b.Args[1].Eval(values)
	case "or":
		return b.Args[0].Eval(values) || b.Args[1].Eval(values)
	}
	return false
}

// ---------------------------------------------------------------------------
// Concrete execution
// ---------------------------------------------------------------------------

// violation codes (stable identifiers used by diagnostics, replay and tests).
const (
	CodeNameBusy     = "NAME-BUSY"
	CodeUnbound      = "UNBOUND"
	CodeSharedWrite  = "SHARED-WRITE"
	CodeSharedBorrow = "SHARED-IMMUTABLE"
	CodeExclusive    = "EXCLUSIVE-ACTIVE"
	CodeBorrowed     = "BORROWED"
	CodeFrozen       = "FROZEN"
	CodeFrozenBorrow = "FROZEN-BORROW"
	CodeEndChildren  = "END-CHILDREN"
	CodeEndOwner     = "END-OWNER"
	CodeMoveRef      = "MOVE-NONOWNER"
	CodeBadInstr     = "BAD-INSTRUCTION"
)

// Binding kinds.
const (
	KindOwner  = "owner"
	KindShared = "shared"
	KindMut    = "mut"
)

type binding struct {
	name     string
	kind     string
	parent   string
	children []string // live children in creation order
}

func (s *evalState) live(name string) *binding {
	b, ok := s.bindings[name]
	if !ok {
		return nil
	}
	return b
}

type evalState struct {
	bindings map[string]*binding
}

func newEvalState() *evalState { return &evalState{bindings: map[string]*binding{}} }

func (s *evalState) clone() *evalState {
	out := &evalState{bindings: make(map[string]*binding, len(s.bindings))}
	for k, b := range s.bindings {
		cp := *b
		cp.children = append([]string(nil), b.children...)
		out.bindings[k] = &cp
	}
	return out
}

func (s *evalState) isBound(name string) bool { return s.live(name) != nil }

// chain returns the borrow chain owner -> ... -> name.
func (s *evalState) chain(name string) []string {
	var rev []string
	cur := name
	seen := map[string]bool{}
	for cur != "" && !seen[cur] {
		seen[cur] = true
		b := s.live(cur)
		if b == nil {
			break
		}
		rev = append(rev, cur)
		cur = b.parent
	}
	out := make([]string, len(rev))
	for i, n := range rev {
		out[len(rev)-1-i] = n
	}
	return out
}

// descendants returns live descendants in creation order.
func (s *evalState) descendants(name string) []string {
	var out []string
	var walk func(n string)
	walk = func(n string) {
		b := s.live(n)
		if b == nil {
			return
		}
		for _, c := range b.children {
			out = append(out, c)
			walk(c)
		}
	}
	walk(name)
	if out == nil {
		out = []string{}
	}
	return out
}

func (s *evalState) liveChildren(name string) []string {
	b := s.live(name)
	if b == nil {
		return nil
	}
	out := make([]string, 0, len(b.children))
	for _, c := range b.children {
		if s.live(c) != nil {
			out = append(out, c)
		}
	}
	return out
}

func (s *evalState) frozen(name string) bool {
	return len(s.liveChildren(name)) > 0
}

func (s *evalState) exclusiveRoot(name string) (string, bool) {
	owner := s.live(name)
	if owner == nil || owner.kind != KindOwner {
		return "", false
	}
	for _, d := range s.descendants(name) {
		db := s.live(d)
		if db == nil || db.kind != KindMut {
			continue
		}
		isRoot := true
		for p := db.parent; p != "" && p != name; {
			pb := s.live(p)
			if pb == nil {
				break
			}
			if pb.kind == KindMut {
				isRoot = false
				break
			}
			p = pb.parent
		}
		if isRoot {
			return d, true
		}
	}
	return "", false
}

// Snapshot is the UI-facing state after a step.
type Snapshot struct {
	Bindings []BindingView `json:"bindings"`
}

// BindingView is one binding in a snapshot.
type BindingView struct {
	Name     string   `json:"name"`
	Kind     string   `json:"kind"`
	Parent   string   `json:"parent,omitempty"`
	Children []string `json:"children,omitempty"`
	Frozen   bool     `json:"frozen"`
}

// Step is one instruction execution in a concrete trace.
type Step struct {
	Line     int      `json:"line"`
	Text     string   `json:"text"`
	Action   string   `json:"action"` // ok | violation | branch
	Code     string   `json:"code,omitempty"`
	Message  string   `json:"message,omitempty"`
	Cond     string   `json:"cond,omitempty"`
	TakeThen *bool    `json:"takeThen,omitempty"`
	State    Snapshot `json:"state"`
}

// Violation is one illegal instruction in a concrete execution.
type Violation struct {
	Line    int      `json:"line"`
	Text    string   `json:"text"`
	Code    string   `json:"code"`
	Message string   `json:"message"`
	Chain   []string `json:"chain"`
}

// Trace is a concrete execution of one complete flag assignment.
type Trace struct {
	Legal      bool        `json:"legal"`
	Steps      []Step      `json:"steps"`
	Violations []Violation `json:"violations"`
}

// MarshalJSON always emits [] for steps and violations.
func (t *Trace) MarshalJSON() ([]byte, error) {
	type plain Trace
	copy := (*plain)(t)
	if copy.Steps == nil {
		copy.Steps = []Step{}
	}
	if copy.Violations == nil {
		copy.Violations = []Violation{}
	}
	return json.Marshal(copy)
}

func (s *evalState) snapshot() Snapshot {
	names := make([]string, 0, len(s.bindings))
	for n := range s.bindings {
		names = append(names, n)
	}
	sort.Strings(names)
	views := make([]BindingView, 0, len(names))
	for _, n := range names {
		b := s.bindings[n]
		frozen := false
		if b.kind == KindMut {
			frozen = s.frozen(n)
		}
		views = append(views, BindingView{
			Name: b.name, Kind: b.kind, Parent: b.parent,
			Children: append([]string(nil), b.children...), Frozen: frozen,
		})
	}
	return Snapshot{Bindings: views}
}

// Eval executes the program for one concrete flag assignment.
func Eval(p *Program, values map[string]bool) *Trace {
	tr := &Trace{Legal: true, Violations: []Violation{}}
	st := newEvalState()
	execInstructions(st, p.Instr, values, tr, 0)
	return tr
}

func execInstructions(st *evalState, instrs []Instruction, values map[string]bool, tr *Trace, depth int) {
	for _, in := range instrs {
		if in.Kind == "if" {
			condTrue := in.Cond.Eval(values)
			tr.Steps = append(tr.Steps, Step{
				Line: in.Line, Text: in.Text, Action: "branch", Cond: in.Cond.String(),
				TakeThen: boolPtr(condTrue), State: st.snapshot(),
			})
			if condTrue {
				execInstructions(st, in.Then, values, tr, depth+1)
			} else {
				execInstructions(st, in.Else, values, tr, depth+1)
			}
			continue
		}
		before := st.snapshot()
		v, ok := execute(st, in)
		action := "ok"
		if !ok {
			action = "violation"
			tr.Legal = false
			tr.Violations = append(tr.Violations, v)
			st = revertTo(st, before) // rule: a violation does not change state
		}
		tr.Steps = append(tr.Steps, Step{
			Line: in.Line, Text: in.Text, Action: action,
			Code: v.Code, Message: v.Message, State: st.snapshot(),
		})
	}
}

func boolPtr(v bool) *bool { return &v }

// execute applies one instruction. It returns (violation, false) when the
// instruction is illegal and leaves the state untouched in that case.
func execute(st *evalState, in Instruction) (Violation, bool) {
	bad := func(code, msg string, chain []string) (Violation, bool) {
		if chain == nil {
			chain = []string{}
		}
		return Violation{Line: in.Line, Text: in.Text, Code: code, Message: msg, Chain: chain}, false
	}
	switch in.Kind {
	case "own":
		if st.isBound(in.Src) {
			return bad(CodeNameBusy, fmt.Sprintf("名称 %q 已绑定，own 不能覆盖活跃绑定", in.Src), nil)
		}
		st.bindings[in.Src] = &binding{name: in.Src, kind: KindOwner}
		return Violation{}, true

	case "shared", "mut":
		src := st.live(in.Src)
		if src == nil {
			return bad(CodeUnbound, fmt.Sprintf("来源 %q 不是活跃绑定", in.Src), nil)
		}
		if st.isBound(in.Dst) {
			return bad(CodeNameBusy, fmt.Sprintf("名称 %q 已绑定，引用不能覆盖活跃绑定", in.Dst), nil)
		}
		// Source rules from the requirements:
		//   - shared/mut may take their source from an owner or a ref;
		//   - an exclusive root borrow excludes every other root borrow,
		//     so a shared root borrow cannot be taken while one is active;
		//   - an exclusive root borrow needs an unborrowed owner;
		//   - shared refs are read-only, so they cannot be the source of
		//     an exclusive borrow;
		//   - a ref with live children is frozen for its *own* read/write,
		//     which concerns access instructions, not the creation of a
		//     further child ref.
		if in.Kind == KindShared {
			switch src.kind {
			case KindOwner:
				if root, ok := st.exclusiveRoot(in.Src); ok {
					return bad(CodeExclusive, fmt.Sprintf("所有者 %q 有活跃独占根借用 %q，不能再取得共享根借用", in.Src, root), st.chain(root))
				}
			case KindShared, KindMut:
				// reborrow from a reference is allowed; a shared ref is
				// never frozen by its children.
			}
		} else { // mut
			switch src.kind {
			case KindOwner:
				if desc := st.descendants(in.Src); len(desc) > 0 {
					return bad(CodeBorrowed, fmt.Sprintf("所有者 %q 存在借用，不能取得独占根借用", in.Src), st.chain(desc[0]))
				}
			case KindShared:
				return bad(CodeSharedBorrow, fmt.Sprintf("共享引用 %q 只读，不能取得独占借用", in.Src), st.chain(in.Src))
			case KindMut:
				// reborrow of an exclusive ref is allowed; it freezes the
				// parent for read/write until the children end.
			}
		}
		st.bindings[in.Dst] = &binding{name: in.Dst, kind: in.Kind, parent: in.Src}
		st.bindings[in.Src].children = append(st.bindings[in.Src].children, in.Dst)
		return Violation{}, true

	case "read":
		b := st.live(in.Src)
		if b == nil {
			return bad(CodeUnbound, fmt.Sprintf("%q 不是活跃绑定，不能 read", in.Src), nil)
		}
		switch b.kind {
		case KindOwner:
			if root, ok := st.exclusiveRoot(in.Src); ok {
				return bad(CodeExclusive, fmt.Sprintf("所有者 %q 有活跃独占借用 %q，不能 read", in.Src, root), st.chain(root))
			}
			return Violation{}, true
		case KindShared:
			return Violation{}, true
		case KindMut:
			if st.frozen(in.Src) {
				return bad(CodeFrozen, fmt.Sprintf("独占引用 %q 被活跃子引用冻结，不能 read", in.Src), chainWithFirstChild(st, in.Src))
			}
			return Violation{}, true
		}
		return bad(CodeUnbound, "内部错误：未知绑定种类", nil)

	case "write":
		b := st.live(in.Src)
		if b == nil {
			return bad(CodeUnbound, fmt.Sprintf("%q 不是活跃绑定，不能 write", in.Src), nil)
		}
		switch b.kind {
		case KindOwner:
			if desc := st.descendants(in.Src); len(desc) > 0 {
				return bad(CodeBorrowed, fmt.Sprintf("所有者 %q 存在借用，不能 write", in.Src), st.chain(desc[0]))
			}
			return Violation{}, true
		case KindShared:
			return bad(CodeSharedWrite, fmt.Sprintf("共享引用 %q 只读，不能 write", in.Src), st.chain(in.Src))
		case KindMut:
			if st.frozen(in.Src) {
				return bad(CodeFrozen, fmt.Sprintf("独占引用 %q 被活跃子引用冻结，不能 write", in.Src), chainWithFirstChild(st, in.Src))
			}
			return Violation{}, true
		}
		return bad(CodeUnbound, "内部错误：未知绑定种类", nil)

	case "move":
		b := st.live(in.Src)
		if b == nil {
			return bad(CodeUnbound, fmt.Sprintf("%q 不是活跃绑定，不能 move", in.Src), nil)
		}
		if b.kind != KindOwner {
			return bad(CodeMoveRef, fmt.Sprintf("%q 是 %s 引用，只有所有者可以转移所有权", in.Src, b.kind), st.chain(in.Src))
		}
		if desc := st.descendants(in.Src); len(desc) > 0 {
			return bad(CodeBorrowed, fmt.Sprintf("所有者 %q 存在借用，不能转移所有权", in.Src), st.chain(desc[0]))
		}
		if st.isBound(in.Dst) {
			return bad(CodeNameBusy, fmt.Sprintf("目标名称 %q 已绑定，移动目标必须是未绑定名称", in.Dst), nil)
		}
		delete(st.bindings, in.Src)
		b.name = in.Dst
		st.bindings[in.Dst] = b
		return Violation{}, true

	case "end":
		b := st.live(in.Src)
		if b == nil {
			return bad(CodeUnbound, fmt.Sprintf("%q 不是活跃绑定，不能 end", in.Src), nil)
		}
		if b.kind == KindOwner {
			return bad(CodeEndOwner, fmt.Sprintf("%q 是所有者，不能 end；所有权只能 move", in.Src), nil)
		}
		if kids := st.liveChildren(in.Src); len(kids) > 0 {
			return bad(CodeEndChildren, fmt.Sprintf("引用 %q 仍有活跃子引用，不能 end", in.Src), st.chain(kids[0]))
		}
		delete(st.bindings, in.Src)
		if parent := st.live(b.parent); parent != nil {
			parent.children = removeName(parent.children, in.Src)
		}
		return Violation{}, true
	}
	return bad(CodeBadInstr, fmt.Sprintf("无法执行指令 %q", in.Kind), nil)
}

func chainWithFirstChild(st *evalState, name string) []string {
	kids := st.liveChildren(name)
	if len(kids) == 0 {
		return st.chain(name)
	}
	return st.chain(kids[0])
}

func removeName(in []string, name string) []string {
	out := in[:0]
	for _, x := range in {
		if x != name {
			out = append(out, x)
		}
	}
	return out
}

// revertTo restores bindings after an illegal instruction. Because execute
// validates before mutating, this is only a defensive deep restore.
func revertTo(st *evalState, before Snapshot) *evalState {
	// Rebuild from the snapshot. Snapshot only contains live bindings; for
	// our language that is exactly the legal state.
	out := newEvalState()
	for _, v := range before.Bindings {
		out.bindings[v.Name] = &binding{
			name: v.Name, kind: v.Kind, parent: v.Parent,
			children: append([]string(nil), v.Children...),
		}
	}
	return out
}

// ---------------------------------------------------------------------------
// Analysis and witnesses
// ---------------------------------------------------------------------------

// Witness is a minimal flag condition under which a violation occurs.
type Witness struct {
	// Order is the flag order used for minimality: flag IDs ascending.
	Order []string `json:"order"`
	// Condition holds only the flags that are required; absent flags are
	// don't-care but replay as false.
	Condition map[string]bool `json:"condition"`
	// Values is a full assignment (all flags, don't-care = false) that
	// reproduces the violation.
	Values map[string]bool `json:"values"`
	// Display is the human-readable condition; unconstrained flags are
	// omitted, so "任意" means every completion violates.
	Display string `json:"display"`
	// Assignment is the index (in sorted assignment order) of Values.
	Assignment int `json:"assignment"`
}

// Diagnostic is one violation position and code, with its minimal witness.
type Diagnostic struct {
	Line        int      `json:"line"`
	Text        string   `json:"text"`
	Code        string   `json:"code"`
	Message     string   `json:"message"`
	Chain       []string `json:"chain"`
	Witness     Witness  `json:"witness"`
	Occurrences int      `json:"occurrences"`
	Verified    bool     `json:"verified"`
	VerifyNote  string   `json:"verifyNote,omitempty"`
}

// AssignmentSummary describes one concrete path in the UI path selector.
type AssignmentSummary struct {
	Index      int             `json:"index"`
	Values     map[string]bool `json:"values"`
	Display    string          `json:"display"`
	Legal      bool            `json:"legal"`
	Violations []int           `json:"violations"`
}

// Result is the complete analysis response.
type Result struct {
	Flags       []string            `json:"flags"`
	Legal       bool                `json:"legal"`
	Diagnostics []Diagnostic        `json:"diagnostics"`
	Assignments []AssignmentSummary `json:"assignments"`
	Checked     int                 `json:"checkedAssignments"`
	ProgramHash string              `json:"programHash"`
}

// MarshalJSON always emits [] for collections so callers never have to
// null-check diagnostics or assignments.
func (r *Result) MarshalJSON() ([]byte, error) {
	type plain Result
	copy := (*plain)(r)
	if copy.Diagnostics == nil {
		copy.Diagnostics = []Diagnostic{}
	}
	if copy.Assignments == nil {
		copy.Assignments = []AssignmentSummary{}
	}
	if copy.Flags == nil {
		copy.Flags = []string{}
	}
	return json.Marshal(copy)
}

// MarshalJSON always emits [] for violations.
func (d Diagnostic) MarshalJSON() ([]byte, error) {
	type plain Diagnostic
	copy := plain(d)
	if copy.Chain == nil {
		copy.Chain = []string{}
	}
	return json.Marshal(copy)
} // SortedFlags returns the flag IDs in ascending order, which is the order
// used for the false<true minimality rule.
func SortedFlags(flags []string) []string {
	out := append([]string{}, flags...)
	sort.Strings(out)
	if out == nil {
		out = []string{}
	}
	return out
}

// Assignments returns all total flag assignments in minimality order:
// lexicographic over sorted flags with false < true.
func Assignments(flags []string) []map[string]bool {
	sf := SortedFlags(flags)
	n := len(sf)
	total := 1 << n
	out := make([]map[string]bool, 0, total)
	for mask := 0; mask < total; mask++ {
		m := map[string]bool{}
		for i, f := range sf {
			m[f] = mask&(1<<(n-1-i)) != 0
		}
		out = append(out, m)
	}
	return out
}

func assignmentDisplay(flags []string, values map[string]bool) string {
	sf := SortedFlags(flags)
	if len(sf) == 0 {
		return "无 flag"
	}
	parts := make([]string, 0, len(sf))
	for _, f := range sf {
		parts = append(parts, fmt.Sprintf("%s=%t", f, values[f]))
	}
	return strings.Join(parts, ", ")
}

// ProgramHash returns a stable hash of the normalized input. The UI uses it
// to invalidate stale witnesses after an edit.
func ProgramHash(raw RawProgram) string {
	type normalized struct {
		Flags   []string      `json:"flags"`
		Program []interface{} `json:"program"`
	}
	items := raw.items()
	if items == nil {
		items = []interface{}{}
	}
	f := raw.Flags
	if f == nil {
		f = []string{}
	}
	b, _ := json.Marshal(normalized{Flags: f, Program: items})
	sum := sha256.Sum256(b)
	return hex.EncodeToString(sum[:])
}

// Analyze checks every total flag assignment and produces minimal-witness
// diagnostics.
func Analyze(raw RawProgram) (*Result, error) {
	p, err := Parse(raw)
	if err != nil {
		return nil, err
	}
	return analyzeParsed(p, raw), nil
}

func analyzeParsed(p *Program, raw RawProgram) *Result {
	res := &Result{Flags: p.Flags, Legal: true, ProgramHash: ProgramHash(raw)}
	assignments := Assignments(p.Flags)
	res.Checked = len(assignments)
	type key struct {
		line int
		code string
	}
	violators := map[key][]int{}
	// analyzerByAssignment keeps the analyzer's full violation list for each
	// assignment so the replay check can compare the whole sequence.
	analyzerByAssignment := make([][]ExpectedViolation, len(assignments))
	type sample struct{ v Violation }
	samples := map[key]Violation{}
	for idx, vals := range assignments {
		tr := Eval(p, vals)
		sum := AssignmentSummary{Index: idx, Values: vals, Display: assignmentDisplay(p.Flags, vals), Legal: tr.Legal, Violations: []int{}}
		for _, v := range tr.Violations {
			k := key{v.Line, v.Code}
			violators[k] = append(violators[k], idx)
			if _, ok := samples[k]; !ok {
				samples[k] = v
			}
			sum.Violations = append(sum.Violations, v.Line)
			analyzerByAssignment[idx] = append(analyzerByAssignment[idx], ExpectedViolation{Line: v.Line, Code: v.Code})
		}
		res.Assignments = append(res.Assignments, sum)
	}
	keys := make([]key, 0, len(violators))
	for k := range violators {
		keys = append(keys, k)
	}
	sort.Slice(keys, func(i, j int) bool {
		if keys[i].line != keys[j].line {
			return keys[i].line < keys[j].line
		}
		return keys[i].code < keys[j].code
	})
	for _, k := range keys {
		ids := violators[k]
		w := minimalWitness(p.Flags, ids)
		v := samples[k]
		chain := v.Chain
		if chain == nil {
			chain = []string{}
		}
		diag := Diagnostic{
			Line: k.line, Text: v.Text, Code: v.Code, Message: v.Message, Chain: chain,
			Witness: w, Occurrences: len(ids),
		}
		// Independent verification: the replay interpreter is implemented
		// in replay.go without calling Eval/execute or any analysis helper.
		// We compare the complete violation sequence for the witness
		// assignment, not just the single reported diagnostic.
		idx := w.Assignment
		okReplay, note := VerifyWitness(raw, w.Values, analyzerByAssignment[idx])
		diag.Verified = okReplay
		if !okReplay {
			diag.VerifyNote = note
		}
		res.Diagnostics = append(res.Diagnostics, diag)
		res.Legal = false
	}
	return res
}

// minimalWitness implements the ordering rule: flags sorted by ID, false <
// true. Among all assignments that violate, pick the lexicographically
// smallest one; then drop any flag whose value is not required (every
// completion of the remaining condition still violates).
func minimalWitness(flags []string, assignmentIDs []int) Witness {
	sf := SortedFlags(flags)
	all := Assignments(flags)
	smallest := assignmentIDs[0]
	for _, id := range assignmentIDs {
		if id < smallest {
			smallest = id
		}
	}
	selected := map[int]bool{}
	for _, id := range assignmentIDs {
		selected[id] = true
	}
	cond := map[string]bool{}
	assignment := map[string]bool{}
	for _, f := range sf {
		cond[f] = all[smallest][f]
		assignment[f] = all[smallest][f]
	}
	// Try to relax flags. A flag can be dropped iff every completion of the
	// relaxed condition is in `selected` (i.e. the violation is guaranteed).
	changed := true
	for changed {
		changed = false
		for _, f := range sf {
			if _, constrained := cond[f]; !constrained {
				continue
			}
			trial := map[string]bool{}
			for k, v := range cond {
				if k != f {
					trial[k] = v
				}
			}
			if conditionCovers(all, trial, sf, selected) {
				cond = trial
				changed = true
			}
		}
	}
	// Replay values: constrained values plus false for don't-cares.
	values := map[string]bool{}
	for _, f := range sf {
		values[f] = false
	}
	for f, v := range cond {
		values[f] = v
	}
	display := "任意取值"
	if len(cond) > 0 {
		parts := make([]string, 0, len(cond))
		for _, f := range sf {
			if v, ok := cond[f]; ok {
				parts = append(parts, fmt.Sprintf("%s=%t", f, v))
			}
		}
		display = strings.Join(parts, ", ")
	}
	idx := 0
	for i, a := range all {
		matches := true
		for f, v := range values {
			if a[f] != v {
				matches = false
				break
			}
		}
		if matches {
			idx = i
			break
		}
	}
	return Witness{Order: sf, Condition: cond, Values: values, Display: display, Assignment: idx}
}

// conditionCovers reports whether every total assignment matching the
// partial condition is in selected. Extra entries in `order` are ignored;
// the parameter is kept for readability at call sites.
func conditionCovers(all []map[string]bool, cond map[string]bool, order []string, selected map[int]bool) bool {
	for i, a := range all {
		ok := true
		for f, v := range cond {
			if a[f] != v {
				ok = false
				break
			}
		}
		if ok && !selected[i] {
			return false
		}
	}
	return true
}

// TraceFor returns the concrete trace for one flag assignment.
func TraceFor(raw RawProgram, values map[string]bool) (*Trace, error) {
	p, err := Parse(raw)
	if err != nil {
		return nil, err
	}
	if len(values) == 0 && len(p.Flags) > 0 {
		return nil, fmt.Errorf("missing flag values")
	}
	for f := range values {
		found := false
		for _, g := range p.Flags {
			if g == f {
				found = true
			}
		}
		if !found {
			return nil, fmt.Errorf("unknown flag %q in assignment", f)
		}
	}
	full := map[string]bool{}
	for _, f := range p.Flags {
		full[f] = values[f] // absent defaults to false
	}
	return Eval(p, full), nil
}
