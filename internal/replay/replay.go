// Package replay is the independent witness replayer. It is a deliberately
// separate, concrete interpreter with its own state representation and step
// loop; it only reuses the syntax parser from internal/lang and must never call
// the analyzer's propagation or enumeration functions. The browser ships a
// second, fully standalone replayer in web/replay.mjs.
package replay

import (
	"fmt"
	"sort"
	"strings"

	"borrowcheck/internal/lang"
)

// WitnessInput is the witness carried by a diagnostic. ProgramHash binds it to
// one exact document version; a mismatch means the witness is stale after edit.
type WitnessInput struct {
	Assignment  map[string]bool `json:"assignment"`
	Condition   string          `json:"condition,omitempty"`
	Index       int             `json:"valuationIndex,omitempty"`
	ProgramHash string          `json:"programHash,omitempty"`
	LocPath     string          `json:"locPath,omitempty"`
	Code        string          `json:"code,omitempty"`
}

// Finding is one independently reproduced violation.
type Finding struct {
	Seq     int    `json:"seq"`
	Path    string `json:"path"`
	Text    string `json:"text"`
	Op      string `json:"op"`
	Code    string `json:"code"`
	Message string `json:"message"`
}

// Step is one replayed instruction.
type Step struct {
	No        int             `json:"no"`
	Seq       int             `json:"seq"`
	Path      string          `json:"path"`
	Text      string          `json:"text"`
	Op        string          `json:"op"`
	Ok        bool            `json:"ok"`
	Code      string          `json:"code,omitempty"`
	Message   string          `json:"message,omitempty"`
	Event     string          `json:"event,omitempty"`
	Cond      string          `json:"cond,omitempty"`
	CondValue *bool           `json:"condValue,omitempty"`
	Taken     string          `json:"taken,omitempty"`
	Bindings  []BindingSnap   `json:"bindings"`
}

// BindingSnap is the replayer's own snapshot shape.
type BindingSnap struct {
	ID         int      `json:"id"`
	Name       string   `json:"name"`
	Kind       string   `json:"kind"`
	Status     string   `json:"status"`
	Active     bool     `json:"active"`
	ParentID   int      `json:"parentId"`
	ChildNames []string `json:"childNames"`
	BornPath   string   `json:"bornPath"`
}

// Result is the independent replay outcome.
type Result struct {
	ProgramHash string    `json:"programHash"`
	Assignment  map[string]bool `json:"assignment"`
	Steps       []Step    `json:"steps"`
	Diagnostics []Finding `json:"diagnostics"`
	MatchedPath string    `json:"matchedPath,omitempty"`
	MatchedCode string    `json:"matchedCode,omitempty"`
	Verified    bool      `json:"verified"`
}

// StaleError marks a witness whose programHash no longer matches the document.
type StaleError struct {
	WitnessHash string
	CurrentHash string
}

func (e *StaleError) Error() string {
	return fmt.Sprintf("见证已失效：见证绑定的程序指纹 %s 与当前程序 %s 不一致（编辑后旧见证不能作用于新指令）", e.WitnessHash, e.CurrentHash)
}

// ReplayWitness verifies a witness against doc. It enforces the hash binding
// and then runs the independent interpreter. If expectPath is non-empty the
// result reports whether the target location reproduces the expected code.
func ReplayWitness(doc *lang.Doc, w *WitnessInput, expectPath, expectCode string) (*Result, error) {
	if err := lang.Validate(doc); err != nil {
		return nil, err
	}
	cur := lang.Fingerprint(doc)
	if w != nil && w.ProgramHash != "" && w.ProgramHash != cur {
		return nil, &StaleError{WitnessHash: w.ProgramHash, CurrentHash: cur}
	}
	assign := map[string]bool{}
	if w != nil {
		assign = w.Assignment
	}
	res, err := Run(doc, assign)
	if err != nil {
		return nil, err
	}
	res.MatchedPath = expectPath
	res.MatchedCode = expectCode
	if expectPath != "" {
		for _, f := range res.Diagnostics {
			if f.Path == expectPath && (expectCode == "" || f.Code == expectCode) {
				res.Verified = true
				res.MatchedCode = f.Code
				break
			}
		}
	}
	return res, nil
}

// Run executes doc under one total (or partial) assignment with the standalone
// replayer semantics.
func Run(doc *lang.Doc, assignment map[string]bool) (*Result, error) {
	if err := lang.Validate(doc); err != nil {
		return nil, err
	}
	lang.AssignLocations(doc)
	flags, err := lang.EffectiveFlags(doc)
	if err != nil {
		return nil, err
	}
	a := map[string]bool{}
	for _, f := range flags {
		a[f] = assignment[f]
	}
	r := &runner{doc: doc, a: a}
	r.walk(doc.Program)
	res := &Result{ProgramHash: lang.Fingerprint(doc), Assignment: a, Steps: r.steps, Diagnostics: r.findings}
	if res.Steps == nil {
		res.Steps = []Step{}
	}
	if res.Diagnostics == nil {
		res.Diagnostics = []Finding{}
	}
	return res, nil
}

type rb struct {
	id       int
	name     string
	kind     string // owner/shared/mut
	active   bool
	reason   string
	parent   int
	children []int
	born     lang.Loc
}

type runner struct {
	doc      *lang.Doc
	a        map[string]bool
	bindings map[int]*rb
	order    []int
	names    map[string]int
	nextID   int
	steps    []Step
	findings []Finding
	no       int
}

func (r *runner) ensure() {
	if r.bindings == nil {
		r.bindings = map[int]*rb{}
		r.names = map[string]int{}
	}
}

func (r *runner) get(name string) *rb {
	r.ensure()
	if id, ok := r.names[name]; ok {
		return r.bindings[id]
	}
	return nil
}

func (r *runner) kids(b *rb) []*rb {
	var out []*rb
	for _, cid := range b.children {
		if c := r.bindings[cid]; c != nil && c.active {
			out = append(out, c)
		}
	}
	return out
}

func (r *runner) frozen(b *rb) bool {
	return b.kind == "mut" && len(r.kids(b)) > 0
}

func (r *runner) snap() []BindingSnap {
	out := []BindingSnap{}
	for _, id := range r.order {
		b := r.bindings[id]
		status := b.kind
		if !b.active {
			if b.reason == "moved" {
				status = "moved"
			} else {
				status = "ended"
			}
		} else if r.frozen(b) {
			status = "frozen"
		}
		sn := BindingSnap{ID: b.id, Name: b.name, Kind: b.kind, Status: status, Active: b.active, ParentID: b.parent, BornPath: b.born.Path}
		for _, cid := range b.children {
			if c := r.bindings[cid]; c != nil {
				sn.ChildNames = append(sn.ChildNames, c.name)
			}
		}
		out = append(out, sn)
	}
	return out
}

func (r *runner) step(loc lang.Loc, op string, ok bool, code, msg string, extra func(*Step)) {
	r.no++
	st := Step{No: r.no, Seq: loc.Seq, Path: loc.Path, Text: lang.CollapseWS(loc.Text), Op: op, Ok: ok,
		Code: code, Message: msg, Bindings: r.snap()}
	if extra != nil {
		extra(&st)
	}
	r.steps = append(r.steps, st)
	if !ok {
		r.findings = append(r.findings, Finding{Seq: loc.Seq, Path: loc.Path, Text: st.Text, Op: op, Code: code, Message: msg})
	}
}

func (r *runner) walk(nodes []lang.Node) {
	for i := range nodes {
		n := &nodes[i]
		if n.IsIf {
			r.ifNode(n)
			continue
		}
		r.leaf(n)
	}
}

func (r *runner) ifNode(n *lang.Node) {
	c, err := lang.ParseCond(n.If)
	if err != nil {
		r.step(lang.Loc{Path: n.Path, Text: "if " + n.If}, "if", false, "DOC_PARSE", err.Error(), func(st *Step) { st.Cond = n.If })
		return
	}
	v := c.Expr.Eval(r.a)
	taken := "then"
	branch := n.Then
	if !v {
		taken = "else"
		branch = n.Else
	}
	cv := v
	r.no++
	r.steps = append(r.steps, Step{
		No: r.no, Path: n.Path, Text: "if " + lang.CollapseWS(n.If), Op: "if", Ok: true, Event: "BRANCH",
		Cond: n.If, CondValue: &cv, Taken: taken, Bindings: r.snap(),
	})
	r.walk(branch)
}

func (r *runner) leaf(n *lang.Node) {
	in, err := lang.ParseInstr(n.Text)
	loc := lang.Loc{Seq: n.Seq, Path: n.Path, Text: lang.CollapseWS(n.Text), Op: inOp(in)}
	if err != nil {
		r.step(loc, "unknown", false, "DOC_PARSE", err.Error(), nil)
		return
	}
	switch in.Op {
	case "own":
		r.own(loc, in.Args[0])
	case "shared":
		r.borrow(loc, "shared", in.Args[0], in.Args[2])
	case "mut":
		r.borrow(loc, "mut", in.Args[0], in.Args[2])
	case "read":
		r.access(loc, in.Args[0], "read")
	case "write":
		r.access(loc, in.Args[0], "write")
	case "end":
		r.end(loc, in.Args[0])
	case "move":
		r.move(loc, in.Args[0], in.Args[2])
	}
}

func inOp(in *lang.Instr) string {
	if in == nil {
		return ""
	}
	return in.Op
}

func (r *runner) newBinding(name, kind string, parent *rb, loc lang.Loc) *rb {
	r.ensure()
	r.nextID++
	b := &rb{id: r.nextID, name: name, kind: kind, active: true, born: loc}
	if parent != nil {
		b.parent = parent.id
		parent.children = append(parent.children, b.id)
	}
	r.bindings[b.id] = b
	r.order = append(r.order, b.id)
	r.names[name] = b.id
	return b
}

func (r *runner) own(loc lang.Loc, name string) {
	if b := r.get(name); b != nil && b.active {
		r.step(loc, "own", false, "NAME_ALREADY_BOUND", fmt.Sprintf("名称「%s」已是活跃绑定，不能覆盖", name), nil)
		return
	}
	r.newBinding(name, "owner", nil, loc)
	r.step(loc, "own", true, "", "", func(st *Step) { st.Event = "OWNED" })
}

func (r *runner) borrow(loc lang.Loc, mode, srcName, dstName string) {
	if d := r.get(dstName); d != nil && d.active {
		r.step(loc, mode, false, "NAME_ALREADY_BOUND", fmt.Sprintf("新名称「%s」与活跃绑定同名", dstName), nil)
		return
	}
	src := r.get(srcName)
	if src == nil || !src.active {
		r.step(loc, mode, false, "NAME_NOT_BOUND", fmt.Sprintf("源「%s」未建立或已结束", srcName), nil)
		return
	}
	if src.kind == "owner" {
		roots := r.kids(src)
		if mode == "shared" {
			for _, x := range roots {
				if x.kind == "mut" {
					r.step(loc, mode, false, "EXCLUSIVE_ROOT_CONFLICT_SHARED", fmt.Sprintf("所有者「%s」已有独占根借用「%s」", srcName, x.name), nil)
					return
				}
			}
		} else if len(roots) > 0 {
			names := rbNames(roots)
			r.step(loc, mode, false, "EXCLUSIVE_ROOT_CONFLICT_OTHER", fmt.Sprintf("资源「%s」已有根借用 %s，独占引用排斥其他根借用", srcName, names), nil)
			return
		}
	} else if src.kind == "shared" && mode == "mut" {
		r.step(loc, mode, false, "MUT_FROM_SHARED", fmt.Sprintf("不能从共享引用「%s」派生独占引用", srcName), nil)
		return
	}
	r.newBinding(dstName, mode, src, loc)
	r.step(loc, mode, true, "", "", func(st *Step) {
		if mode == "mut" {
			st.Event = "BORROW_MUT"
		} else {
			st.Event = "BORROW_SHARED"
		}
	})
}

func (r *runner) access(loc lang.Loc, name, acc string) {
	b := r.get(name)
	if b == nil || !b.active {
		r.step(loc, acc, false, "NAME_NOT_BOUND", fmt.Sprintf("「%s」未建立或已结束，引用不可用", name), nil)
		return
	}
	if b.kind == "shared" && acc == "write" {
		r.step(loc, acc, false, "SHARED_READONLY", fmt.Sprintf("共享引用「%s」只读，不能 write", name), nil)
		return
	}
	if b.kind == "mut" && r.frozen(b) {
		kids := r.kids(b)
		r.step(loc, acc, false, "FROZEN_BY_CHILD", fmt.Sprintf("独占引用「%s」被活跃子引用 %s 冻结，禁止 %s", name, rbNames(kids), acc), nil)
		return
	}
	if b.kind == "owner" {
		roots := r.kids(b)
		if acc == "read" {
			var muts []*rb
			for _, x := range roots {
				if x.kind == "mut" {
					muts = append(muts, x)
				}
			}
			if len(muts) > 0 {
				r.step(loc, acc, false, "OWNER_READ_EXCLUSIVE_ROOT", fmt.Sprintf("所有者「%s」存在活跃独占根借用 %s", name, rbNames(muts)), nil)
				return
			}
		} else if len(roots) > 0 {
			r.step(loc, acc, false, "OWNER_WRITE_HAS_BORROWS", fmt.Sprintf("所有者「%s」存在活跃借用 %s，write 要求无借用", name, rbNames(roots)), nil)
			return
		}
	}
	r.step(loc, acc, true, "", "", func(st *Step) {
		if acc == "write" {
			st.Event = "ACCESS_WRITE"
		} else {
			st.Event = "ACCESS_READ"
		}
	})
}

func (r *runner) end(loc lang.Loc, name string) {
	b := r.get(name)
	if b == nil || !b.active {
		r.step(loc, "end", false, "NAME_NOT_BOUND", fmt.Sprintf("「%s」未建立或已结束，不能 end", name), nil)
		return
	}
	if b.kind == "owner" {
		r.step(loc, "end", false, "END_OWNER_NOT_REF", fmt.Sprintf("end 不能结束所有者「%s」", name), nil)
		return
	}
	if kids := r.kids(b); len(kids) > 0 {
		r.step(loc, "end", false, "END_HAS_ACTIVE_CHILDREN", fmt.Sprintf("父引用「%s」仍有活跃子引用 %s", name, rbNames(kids)), nil)
		return
	}
	b.active = false
	b.reason = "ended"
	delete(r.names, b.name)
	r.step(loc, "end", true, "", "", func(st *Step) { st.Event = "ENDED" })
}

func (r *runner) move(loc lang.Loc, srcName, dstName string) {
	src := r.get(srcName)
	if src == nil || !src.active {
		r.step(loc, "move", false, "NAME_NOT_BOUND", fmt.Sprintf("移动源「%s」未建立或已结束", srcName), nil)
		return
	}
	if src.kind != "owner" {
		r.step(loc, "move", false, "MOVE_SOURCE_NOT_OWNER", fmt.Sprintf("move 源「%s」是引用而非所有者", srcName), nil)
		return
	}
	if d := r.get(dstName); d != nil && d.active {
		r.step(loc, "move", false, "MOVE_TARGET_BOUND", fmt.Sprintf("移动目标名「%s」当前已绑定", dstName), nil)
		return
	}
	if roots := r.kids(src); len(roots) > 0 {
		r.step(loc, "move", false, "MOVE_HAS_BORROWS", fmt.Sprintf("所有者「%s」存在借用 %s，不能转移所有权", srcName, rbNames(roots)), nil)
		return
	}
	src.active = false
	src.reason = "moved"
	delete(r.names, src.name)
	r.newBinding(dstName, "owner", nil, loc)
	r.step(loc, "move", true, "", "", func(st *Step) { st.Event = "MOVED" })
}

func rbNames(bs []*rb) string {
	names := make([]string, 0, len(bs))
	for _, b := range bs {
		names = append(names, "「"+b.name+"」")
	}
	sort.Strings(names)
	return strings.Join(names, "、")
}
