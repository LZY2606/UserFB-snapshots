// Package analyze implements the path-sensitive checker for the borrowing-graph
// language. It enumerates every read-only flag valuation in the canonical
// false-before-true / flag-ID-sorted order and executes one concrete path per
// valuation. States from different valuations are never merged, so two paths
// that cannot happen together can never be combined into a warning.
package analyze

import (
	"fmt"
	"sort"
	"strings"

	"borrowcheck/internal/lang"
)

// Codes are stable identifiers consumed by the UI, the JS independent replayer
// cross-check and tests.
const (
	CodeNameAlreadyBound      = "NAME_ALREADY_BOUND"
	CodeNameNotBound          = "NAME_NOT_BOUND"
	CodeEndOwnerNotRef        = "END_OWNER_NOT_REF"
	CodeEndHasChildren       = "END_HAS_ACTIVE_CHILDREN"
	CodeSharedReadonly        = "SHARED_READONLY"
	CodeFrozenByChild         = "FROZEN_BY_CHILD"
	CodeOwnerReadExclusive    = "OWNER_READ_EXCLUSIVE_ROOT"
	CodeOwnerWriteBorrows     = "OWNER_WRITE_HAS_BORROWS"
	CodeMoveHasBorrows        = "MOVE_HAS_BORROWS"
	CodeMoveSourceNotOwner    = "MOVE_SOURCE_NOT_OWNER"
	CodeMoveTargetBound       = "MOVE_TARGET_BOUND"
	CodeExclusiveSharedConflict = "EXCLUSIVE_ROOT_CONFLICT_SHARED"
	CodeExclusiveMutConflict   = "EXCLUSIVE_ROOT_CONFLICT_OTHER"
	CodeMutFromShared         = "MUT_FROM_SHARED"
)

// Analysis is the full result of checking a document over all valuations.
type Analysis struct {
	ProgramHash string      `json:"programHash"`
	Flags       []string    `json:"flags"`
	Valuations  int         `json:"valuations"`
	Diagnostics []Diagnostic `json:"diagnostics"`
	Paths       []PathSummary `json:"paths"`
	Summary     Summary     `json:"summary"`
}

// Summary counts.
type Summary struct {
	DiagnosticCount int `json:"diagnosticCount"`
	ValuationsClean int `json:"valuationsClean"`
	ValuationsDirty int `json:"valuationsDirty"`
}

// PathSummary describes one flag valuation.
type PathSummary struct {
	Index       int            `json:"valuationIndex"`
	Assignment  map[string]bool `json:"assignment"`
	Diagnostics int            `json:"diagnostics"`
}

// Diagnostic aggregates every valuation that violates one location.
type Diagnostic struct {
	ID       string      `json:"id"`
	Loc      lang.Loc    `json:"loc"`
	Code     string      `json:"code"`
	Severity string      `json:"severity"`
	Message  string      `json:"message"`
	Witness  Witness     `json:"witness"`
	Chain    []ChainNode `json:"chain"`
	Hits     []Hit       `json:"hits"`
}

// Witness is the minimal replayable condition for a diagnostic location.
type Witness struct {
	Assignment  map[string]bool `json:"assignment"`
	Condition   string          `json:"condition"`
	Index       int             `json:"valuationIndex"`
	ProgramHash string          `json:"programHash"`
}

// Hit records one valuation that triggered the diagnostic.
type Hit struct {
	ValuationIndex int             `json:"valuationIndex"`
	Assignment     map[string]bool `json:"assignment"`
	Code           string          `json:"code"`
	Message        string          `json:"message"`
}

// ChainNode is one node of a borrow chain rendered by the UI.
type ChainNode struct {
	Name     string `json:"name"`
	Kind     string `json:"kind"`     // owner | shared | mut
	Status   string `json:"status"`   // owner | shared | mut | frozen | ended | moved
	Role     string `json:"role"`
	Parent   string `json:"parent,omitempty"`
	BornPath string `json:"bornPath,omitempty"`
	BornSeq  int    `json:"bornSeq,omitempty"`
	Op       string `json:"op,omitempty"`
	Note     string `json:"note,omitempty"`
}

// Step is one executed instruction (or if control node) on a traced path.
type Step struct {
	No        int            `json:"no"`
	Seq       int            `json:"seq"`
	Path      string         `json:"path"`
	Text      string         `json:"text"`
	Op        string         `json:"op"`
	Depth     int            `json:"depth"`
	Ok        bool           `json:"ok"`
	Code      string         `json:"code,omitempty"`
	Message   string         `json:"message,omitempty"`
	Note      string         `json:"note,omitempty"`
	Event     string         `json:"event,omitempty"`
	Cond      string         `json:"cond,omitempty"`
	CondValue *bool          `json:"condValue,omitempty"`
	Taken     string         `json:"taken,omitempty"`
	Transitions []Transition `json:"transitions,omitempty"`
	FocusID   int            `json:"focusId,omitempty"`
	State     StateView      `json:"state"`
}

// Transition marks a binding status change between two steps (freeze/resume).
type Transition struct {
	Name string `json:"name"`
	From string `json:"from"`
	To   string `json:"to"`
}

// Trace is the ordered execution of one concrete assignment.
type Trace struct {
	ProgramHash string    `json:"programHash"`
	Flags       []string  `json:"flags"`
	Assignment  map[string]bool `json:"assignment"`
	Steps       []Step    `json:"steps"`
	Diagnostics []Diagnostic `json:"diagnostics"`
}

// StateView is the JSON snapshot used by the graph stepper.
type StateView struct {
	Bindings []BindingView `json:"bindings"`
}

// BindingView is a serializable binding.
type BindingView struct {
	ID         int      `json:"id"`
	Name       string   `json:"name"`
	Kind       string   `json:"kind"`
	Status     string   `json:"status"`
	Active     bool     `json:"active"`
	ParentID   int      `json:"parentId"`
	ParentName string   `json:"parentName,omitempty"`
	ChildIDs   []int    `json:"childIds"`
	ChildNames []string `json:"childNames"`
	BornPath   string   `json:"bornPath"`
	BornSeq    int      `json:"bornSeq"`
}

// Binding is the mutable graph node.
type Binding struct {
	ID        int
	Name      string
	Kind      string // owner | shared | mut
	Active    bool
	EndReason string // "" | ended | moved
	ResID     int
	ParentID  int // 0 for an owner root
	ChildIDs  []int
	Born      lang.Loc
}

func (b *Binding) status(st *state) string {
	if !b.Active {
		if b.EndReason == "moved" {
			return "moved"
		}
		return "ended"
	}
	if b.Kind == "owner" {
		return "owner"
	}
	if b.Kind == "mut" && st.hasActiveChild(b) {
		return "frozen"
	}
	return b.Kind
}

type state struct {
	bindings map[int]*Binding
	order    []int
	names    map[string]int // active name -> binding id
	nextID   int
	nextRes  int
}

func newState() *state {
	return &state{bindings: map[int]*Binding{}, names: map[string]int{}}
}

func (s *state) byName(name string) *Binding {
	if id, ok := s.names[name]; ok {
		return s.bindings[id]
	}
	return nil
}

func (s *state) byID(id int) *Binding { return s.bindings[id] }

func (s *state) activeChildren(b *Binding) []*Binding {
	var out []*Binding
	for _, cid := range b.ChildIDs {
		if c := s.bindings[cid]; c != nil && c.Active {
			out = append(out, c)
		}
	}
	return out
}

func (s *state) hasActiveChild(b *Binding) bool { return len(s.activeChildren(b)) > 0 }

func (s *state) rootOwner(b *Binding) *Binding {
	cur := b
	for cur.ParentID != 0 {
		p := s.bindings[cur.ParentID]
		if p == nil {
			break
		}
		cur = p
	}
	return cur
}

func (s *state) snapshot() StateView {
	v := StateView{Bindings: []BindingView{}}
	for _, id := range s.order {
		b := s.bindings[id]
		bv := BindingView{
			ID: b.ID, Name: b.Name, Kind: b.Kind, Status: b.status(s),
			Active: b.Active, ParentID: b.ParentID, ChildIDs: append([]int{}, b.ChildIDs...),
			BornPath: b.Born.Path, BornSeq: b.Born.Seq,
		}
		if p := s.bindings[b.ParentID]; p != nil {
			bv.ParentName = p.Name
		}
		for _, cid := range b.ChildIDs {
			if c := s.bindings[cid]; c != nil {
				bv.ChildNames = append(bv.ChildNames, c.Name)
			}
		}
		v.Bindings = append(v.Bindings, bv)
	}
	return v
}

type violation struct {
	loc     lang.Loc
	code    string
	message string
	chain   []ChainNode
	focusID int
}

type machine struct {
	doc        *lang.Doc
	flags      []string
	assign     map[string]bool
	valIdx     int
	st         *state
	steps      []Step
	viols      []violation
	stepNo     int
}

func newMachine(doc *lang.Doc, flags []string, a map[string]bool, valIdx int) *machine {
	return &machine{doc: doc, flags: flags, assign: a, valIdx: valIdx, st: newState()}
}

// Run checks the document over every valuation and aggregates witnesses.
func Run(doc *lang.Doc) (*Analysis, error) {
	if err := lang.Validate(doc); err != nil {
		return nil, err
	}
	lang.AssignLocations(doc)
	flags, err := lang.EffectiveFlags(doc)
	if err != nil {
		return nil, err
	}
	fp := lang.Fingerprint(doc)
	assigns := lang.EnumerateAssignments(flags)

	diagByPath := map[string]*Diagnostic{}
	var pathOrder []string
	pathSummaries := make([]PathSummary, 0, len(assigns))
	clean := 0
	for idx, a := range assigns {
		m := newMachine(doc, flags, a, idx)
		m.execute()
		pathSummaries = append(pathSummaries, PathSummary{Index: idx, Assignment: cloneMap(a), Diagnostics: len(m.viols)})
		if len(m.viols) == 0 {
			clean++
		}
		for _, v := range m.viols {
			key := v.loc.Path
			d, exists := diagByPath[key]
			hit := Hit{ValuationIndex: idx, Assignment: cloneMap(a), Code: v.code, Message: v.message}
			if !exists {
				d = &Diagnostic{
					ID:       "d-" + sanitizeID(key),
					Loc:      v.loc,
					Code:     v.code,
					Severity: "error",
					Message:  v.message,
					Witness: Witness{
						Assignment:  cloneMap(a),
						Condition:   lang.ConditionString(flags, a),
						Index:       idx,
						ProgramHash: fp,
					},
					Chain: v.chain,
					Hits:  []Hit{hit},
				}
				diagByPath[key] = d
				pathOrder = append(pathOrder, key)
			} else {
				d.Hits = append(d.Hits, hit)
			}
		}
	}

	diags := make([]Diagnostic, 0, len(pathOrder))
	for _, key := range pathOrder {
		diags = append(diags, *diagByPath[key])
	}
	sort.SliceStable(diags, func(i, j int) bool {
		if diags[i].Loc.Seq != diags[j].Loc.Seq {
			return diags[i].Loc.Seq < diags[j].Loc.Seq
		}
		return diags[i].Loc.Path < diags[j].Loc.Path
	})
	return &Analysis{
		ProgramHash: fp,
		Flags:       flags,
		Valuations:  len(assigns),
		Diagnostics: diags,
		Paths:       pathSummaries,
		Summary: Summary{
			DiagnosticCount: len(diags),
			ValuationsClean: clean,
			ValuationsDirty: len(assigns) - clean,
		},
	}, nil
}

// RunTrace executes exactly one assignment and returns the full stepped trace.
func RunTrace(doc *lang.Doc, assignment map[string]bool) (*Trace, error) {
	if err := lang.Validate(doc); err != nil {
		return nil, err
	}
	lang.AssignLocations(doc)
	flags, err := lang.EffectiveFlags(doc)
	if err != nil {
		return nil, err
	}
	a := normalizeAssignment(flags, assignment)
	fp := lang.Fingerprint(doc)
	m := newMachine(doc, flags, a, -1)
	m.execute()
	diags := make([]Diagnostic, 0, len(m.viols))
	for _, v := range m.viols {
		diags = append(diags, Diagnostic{
			ID:       "d-" + sanitizeID(v.loc.Path),
			Loc:      v.loc,
			Code:     v.code,
			Severity: "error",
			Message:  v.message,
			Witness: Witness{
				Assignment:  cloneMap(a),
				Condition:   lang.ConditionString(flags, a),
				Index:       -1,
				ProgramHash: fp,
			},
			Chain: v.chain,
		})
	}
	return &Trace{ProgramHash: fp, Flags: flags, Assignment: cloneMap(a), Steps: m.steps, Diagnostics: diags}, nil
}

func (m *machine) execute() {
	m.execNodes(m.doc.Program)
}

func (m *machine) execNodes(nodes []lang.Node) {
	for i := range nodes {
		n := &nodes[i]
		if n.IsIf {
			m.execIf(n)
			continue
		}
		m.execLeaf(n)
	}
}

func (m *machine) execIf(n *lang.Node) {
	cond, err := lang.ParseCond(n.If)
	if err != nil {
		// Validate() already rejects this; keep the step record defensively.
		m.addStep(Step{
			Seq: 0, Path: n.Path, Text: "if " + lang.CollapseWS(n.If), Op: "if", Depth: n.Depth,
			Ok: false, Code: "DOC_PARSE", Message: "条件解析失败: " + err.Error(), Cond: n.If,
		})
		return
	}
	val := cond.Expr.Eval(m.assign)
	taken := "then"
	branch := n.Then
	if !val {
		taken = "else"
		branch = n.Else
	}
	cv := val
	m.stepNo++
	m.steps = append(m.steps, Step{
		No: m.stepNo, Seq: 0, Path: n.Path, Text: "if " + lang.CollapseWS(n.If), Op: "if",
		Depth: n.Depth, Ok: true, Event: "BRANCH", Cond: n.If, CondValue: &cv, Taken: taken,
		Note: fmt.Sprintf("开关条件 %s = %v，进入 %s 分支（同一开关的所有判断共享此取值）", n.If, val, taken),
		State: m.st.snapshot(),
	})
	m.execNodes(branch)
}

func (m *machine) execLeaf(n *lang.Node) {
	instr, err := lang.ParseInstr(n.Text)
	if err != nil {
		m.fail(n, 0, "DOC_PARSE", err.Error(), nil)
		return
	}
	loc := lang.Loc{Seq: n.Seq, Path: n.Path, Text: lang.CollapseWS(n.Text), Op: instr.Op, Depth: n.Depth}
	switch instr.Op {
	case "own":
		m.doOwn(loc, instr.Args[0])
	case "shared":
		m.doBorrow(loc, "shared", instr.Args[0], instr.Args[2])
	case "mut":
		m.doBorrow(loc, "mut", instr.Args[0], instr.Args[2])
	case "read":
		m.doAccess(loc, instr.Args[0], "read")
	case "write":
		m.doAccess(loc, instr.Args[0], "write")
	case "end":
		m.doEnd(loc, instr.Args[0])
	case "move":
		m.doMove(loc, instr.Args[0], instr.Args[2])
	}
}

// record appends a step; callers build the Step via the small helpers below.
func (m *machine) addStep(s Step) {
	m.stepNo++
	s.No = m.stepNo
	if s.State.Bindings == nil {
		s.State = m.st.snapshot()
	}
	m.steps = append(m.steps, s)
}

func (m *machine) fail(n *lang.Node, focusID int, code, msg string, chain []ChainNode) {
	loc := lang.Loc{Seq: n.Seq, Path: n.Path, Text: lang.CollapseWS(n.Text)}
	if instr, err := lang.ParseInstr(n.Text); err == nil {
		loc.Op = instr.Op
	}
	m.viols = append(m.viols, violation{loc: loc, code: code, message: msg, chain: chain, focusID: focusID})
	m.addStep(Step{
		Seq: loc.Seq, Path: loc.Path, Text: loc.Text, Op: loc.Op, Depth: n.Depth,
		Ok: false, Code: code, Message: msg, FocusID: focusID,
		Note: "非法指令：记录诊断且不改变状态，沿当前路径继续",
	})
}

func (m *machine) doOwn(loc lang.Loc, name string) {
	if existing := m.st.byName(name); existing != nil {
		chain := m.chainOf(existing, nil)
		msg := fmt.Sprintf("第 %d 条 %s 非法：名称「%s」已是活跃绑定（所有者与引用共用命名空间），同名活跃绑定不得覆盖；请先 end 旧引用或更换名称。", loc.Seq, loc.Text, name)
		m.viol(loc, existing.ID, CodeNameAlreadyBound, msg, chain)
		return
	}
	m.st.nextID++
	b := &Binding{ID: m.st.nextID, Name: name, Kind: "owner", Active: true, ResID: m.st.nextRes + 1, Born: loc}
	m.st.nextRes++
	m.st.bindings[b.ID] = b
	m.st.order = append(m.st.order, b.ID)
	m.st.names[name] = b.ID
	m.addStep(Step{
		Seq: loc.Seq, Path: loc.Path, Text: loc.Text, Op: "own", Depth: loc.Depth, Ok: true,
		Event: "OWNED", FocusID: b.ID,
		Note: fmt.Sprintf("建立独立资源 #%d 与同名所有者「%s」", b.ResID, name),
	})
}

func (m *machine) doBorrow(loc lang.Loc, mode, srcName, dstName string) {
	if dst := m.st.byName(dstName); dst != nil {
		chain := m.chainOf(dst, nil)
		msg := fmt.Sprintf("第 %d 条 %s 非法：新引用名「%s」与活跃绑定同名，不能覆盖；结束旧引用后该名称才可重新绑定。", loc.Seq, loc.Text, dstName)
		m.viol(loc, dst.ID, CodeNameAlreadyBound, msg, chain)
		return
	}
	src := m.st.byName(srcName)
	if src == nil {
		msg := fmt.Sprintf("第 %d 条 %s 非法：源「%s」未建立或已结束，不能从中取得引用。", loc.Seq, loc.Text, srcName)
		m.viol(loc, 0, CodeNameNotBound, msg, nil)
		return
	}

	// Acquisition compatibility rules.
	if src.Kind == "owner" {
		roots := m.st.activeChildren(src)
		if mode == "shared" {
			for _, r := range roots {
				if r.Kind == "mut" {
					chain := m.chainOf(src, []*Binding{r})
					msg := fmt.Sprintf("第 %d 条 %s 非法：所有者「%s」已有活跃独占根借用「%s」；所有者 read 与共享借用可共存，但独占根借用排斥其他根借用。", loc.Seq, loc.Text, srcName, r.Name)
					m.viol(loc, r.ID, CodeExclusiveSharedConflict, msg, chain)
					return
				}
			}
		} else { // mut from owner: exclusive root excludes every other root borrow
			if len(roots) > 0 {
				blockers := roots
				chain := m.chainOf(src, blockers)
				labels := bindingNames(blockers)
				msg := fmt.Sprintf("第 %d 条 %s 非法：资源「%s」已有活跃根借用 %s；独占引用排斥其他根借用，不能再建立独占根借用「%s」。", loc.Seq, loc.Text, srcName, labels, dstName)
				m.viol(loc, blockers[0].ID, CodeExclusiveMutConflict, msg, chain)
				return
			}
		}
	} else if src.Kind == "shared" && mode == "mut" {
		chain := m.chainOf(src, nil)
		msg := fmt.Sprintf("第 %d 条 %s 非法：「%s」是共享引用（只读），不能从它派生独占引用「%s」；独占重借用只能来自所有者或独占引用。", loc.Seq, loc.Text, srcName, dstName)
		m.viol(loc, src.ID, CodeMutFromShared, msg, chain)
		return
	}

	// Create the borrow edge.
	m.st.nextID++
	b := &Binding{
		ID: m.st.nextID, Name: dstName, Kind: mode, Active: true,
		ResID: src.ResID, ParentID: src.ID, Born: loc,
	}
	m.st.bindings[b.ID] = b
	m.st.order = append(m.st.order, b.ID)
	m.st.names[dstName] = b.ID
	src.ChildIDs = append(src.ChildIDs, b.ID)

	trans := m.freezeTransitions(src)
	event := "BORROW_SHARED"
	note := fmt.Sprintf("从%s「%s」取得%s引用「%s」（借用边 %s → %s）", kindLabel(src.Kind), src.Name, modeLabel(mode), dstName, src.Name, dstName)
	if src.Kind == "mut" {
		note += fmt.Sprintf("；父独占引用「%s」因存在活跃子引用而暂时冻结，全部子引用结束后恢复", src.Name)
	}
	if mode == "mut" && src.Kind == "owner" {
		note += "；「" + dstName + "」成为该资源的独占根借用"
	}
	m.addStep(Step{
		Seq: loc.Seq, Path: loc.Path, Text: loc.Text, Op: loc.Op, Depth: loc.Depth, Ok: true,
		Event: event, FocusID: b.ID, Transitions: trans, Note: note,
	})
}

func (m *machine) doAccess(loc lang.Loc, name, access string) {
	b := m.st.byName(name)
	if b == nil {
		msg := fmt.Sprintf("第 %d 条 %s 非法：名称「%s」未建立或已结束，引用不可用（对象资源可能仍活着，但该绑定已失效）。", loc.Seq, loc.Text, name)
		m.viol(loc, 0, CodeNameNotBound, msg, nil)
		return
	}
	if b.Kind == "shared" && access == "write" {
		chain := m.chainOf(b, nil)
		msg := fmt.Sprintf("第 %d 条 %s 非法：共享引用「%s」只读，不能 write。", loc.Seq, loc.Text, name)
		m.viol(loc, b.ID, CodeSharedReadonly, msg, chain)
		return
	}
	if b.Kind == "mut" {
		if kids := m.st.activeChildren(b); len(kids) > 0 {
			chain := m.chainOf(b, kids)
			kidNames := bindingNames(kids)
			msg := fmt.Sprintf("第 %d 条 %s 非法：独占引用「%s」仍有活跃子引用 %s，父引用已冻结——所有子引用结束前，「%s」的 read/write 都禁止。资源本身仍存活，但此刻经「%s」的访问不合法。", loc.Seq, loc.Text, name, kidNames, name, name)
			m.viol(loc, b.ID, CodeFrozenByChild, msg, chain)
			return
		}
	}
	if b.Kind == "owner" {
		roots := m.st.activeChildren(b)
		if access == "read" {
			var mutRoots []*Binding
			for _, r := range roots {
				if r.Kind == "mut" {
					mutRoots = append(mutRoots, r)
				}
			}
			if len(mutRoots) > 0 {
				chain := m.chainOf(b, mutRoots)
				msg := fmt.Sprintf("第 %d 条 %s 非法：所有者「%s」仍有活跃独占根借用 %s；所有者 read 允许共享借用，但不允许活跃独占根借用。", loc.Seq, loc.Text, name, bindingNames(mutRoots))
				m.viol(loc, mutRoots[0].ID, CodeOwnerReadExclusive, msg, chain)
				return
			}
		} else { // write on owner requires no borrows at all
			if len(roots) > 0 {
				chain := m.chainOf(b, roots)
				msg := fmt.Sprintf("第 %d 条 %s 非法：所有者「%s」存在活跃借用 %s；write 要求该资源无任何借用。", loc.Seq, loc.Text, name, bindingNames(roots))
				m.viol(loc, b.ID, CodeOwnerWriteBorrows, msg, chain)
				return
			}
		}
	}
	event := "ACCESS_READ"
	note := fmt.Sprintf("经%s「%s」%s 访问合法", kindLabel(b.Kind), name, accessWord(access))
	if b.Kind == "mut" && !m.st.hasActiveChild(b) {
		note += "（独占引用当前无活跃子引用，未冻结）"
	}
	m.addStep(Step{
		Seq: loc.Seq, Path: loc.Path, Text: loc.Text, Op: loc.Op, Depth: loc.Depth, Ok: true,
		Event: event, FocusID: b.ID, Note: note,
	})
}

func (m *machine) doEnd(loc lang.Loc, name string) {
	b := m.st.byName(name)
	if b == nil {
		msg := fmt.Sprintf("第 %d 条 %s 非法：「%s」未建立或已结束，不能 end；已结束的引用不可用。", loc.Seq, loc.Text, name)
		m.viol(loc, 0, CodeNameNotBound, msg, nil)
		return
	}
	if b.Kind == "owner" {
		chain := m.chainOf(b, nil)
		msg := fmt.Sprintf("第 %d 条 %s 非法：end 只能结束引用，不能结束所有者「%s」。", loc.Seq, loc.Text, name)
		m.viol(loc, b.ID, CodeEndOwnerNotRef, msg, chain)
		return
	}
	if kids := m.st.activeChildren(b); len(kids) > 0 {
		chain := m.chainOf(b, kids)
		msg := fmt.Sprintf("第 %d 条 %s 非法：不能结束父引用「%s」：它仍有活跃子引用 %s；必须先结束全部子引用。", loc.Seq, loc.Text, name, bindingNames(kids))
		m.viol(loc, b.ID, CodeEndHasChildren, msg, chain)
		return
	}

	// Snapshot parent status before removal to detect resume.
	var parent *Binding
	if b.ParentID != 0 {
		parent = m.st.byID(b.ParentID)
	}
	parentBefore := ""
	if parent != nil && parent.Kind == "mut" {
		if m.st.hasActiveChild(parent) {
			parentBefore = "frozen"
		} else {
			parentBefore = parent.Kind
		}
	}

	b.Active = false
	b.EndReason = "ended"
	delete(m.st.names, b.Name)

	trans := []Transition{{Name: b.Name, From: b.Kind, To: "ended"}}
	if parent != nil && parent.Kind == "mut" {
		nowFrozen := m.st.hasActiveChild(parent)
		after := "mut"
		if nowFrozen {
			after = "frozen"
		}
		if parentBefore == "frozen" && after == "mut" {
			trans = append(trans, Transition{Name: parent.Name, From: "frozen", To: "mut"})
		}
	}
	note := fmt.Sprintf("结束引用「%s」；该名称释放，之后可被重新绑定", name)
	for _, t := range trans {
		if t.From == "frozen" && t.To == "mut" {
			note += fmt.Sprintf("；父独占引用「%s」的全部子引用已结束，冻结解除并恢复可用", t.Name)
		}
	}
	m.addStep(Step{
		Seq: loc.Seq, Path: loc.Path, Text: loc.Text, Op: loc.Op, Depth: loc.Depth, Ok: true,
		Event: "ENDED", FocusID: b.ID, Transitions: trans, Note: note,
	})
}

func (m *machine) doMove(loc lang.Loc, srcName, dstName string) {
	src := m.st.byName(srcName)
	if src == nil {
		msg := fmt.Sprintf("第 %d 条 %s 非法：移动源「%s」未建立或已结束。", loc.Seq, loc.Text, srcName)
		m.viol(loc, 0, CodeNameNotBound, msg, nil)
		return
	}
	if src.Kind != "owner" {
		chain := m.chainOf(src, nil)
		msg := fmt.Sprintf("第 %d 条 %s 非法：move 转移的是所有权，源「%s」是引用（%s），不是所有者。", loc.Seq, loc.Text, srcName, kindLabel(src.Kind))
		m.viol(loc, src.ID, CodeMoveSourceNotOwner, msg, chain)
		return
	}
	if dst := m.st.byName(dstName); dst != nil {
		chain := m.chainOf(dst, nil)
		msg := fmt.Sprintf("第 %d 条 %s 非法：移动目标名「%s」当前已绑定（%s），必须未绑定。", loc.Seq, loc.Text, dstName, kindLabel(dst.Kind))
		m.viol(loc, dst.ID, CodeMoveTargetBound, msg, chain)
		return
	}
	if roots := m.st.activeChildren(src); len(roots) > 0 {
		chain := m.chainOf(src, roots)
		msg := fmt.Sprintf("第 %d 条 %s 非法：所有者「%s」仍有活跃借用 %s；存在借用时不能转移所有权。", loc.Seq, loc.Text, srcName, bindingNames(roots))
		m.viol(loc, src.ID, CodeMoveHasBorrows, msg, chain)
		return
	}

	src.Active = false
	src.EndReason = "moved"
	delete(m.st.names, src.Name)

	m.st.nextID++
	dst := &Binding{ID: m.st.nextID, Name: dstName, Kind: "owner", Active: true, ResID: src.ResID, Born: loc}
	m.st.bindings[dst.ID] = dst
	m.st.order = append(m.st.order, dst.ID)
	m.st.names[dstName] = dst.ID

	m.addStep(Step{
		Seq: loc.Seq, Path: loc.Path, Text: loc.Text, Op: loc.Op, Depth: loc.Depth, Ok: true,
		Event: "MOVED", FocusID: dst.ID,
		Transitions: []Transition{{Name: src.Name, From: "owner", To: "moved"}},
		Note: fmt.Sprintf("资源 #%d 的所有权由「%s」转移给新所有者名「%s」；旧名「%s」不再绑定", src.ResID, srcName, dstName, srcName),
	})
}

func (m *machine) viol(loc lang.Loc, focusID int, code, msg string, chain []ChainNode) {
	m.viols = append(m.viols, violation{loc: loc, code: code, message: msg, chain: chain, focusID: focusID})
	m.addStep(Step{
		Seq: loc.Seq, Path: loc.Path, Text: loc.Text, Op: loc.Op, Depth: loc.Depth,
		Ok: false, Code: code, Message: msg, FocusID: focusID,
		Note: "非法指令：记录诊断且不改变状态，沿当前路径继续",
	})
}

// freezeTransitions reports whether creating a child freezes its mut parent.
func (m *machine) freezeTransitions(parent *Binding) []Transition {
	if parent == nil || parent.Kind != "mut" {
		return nil
	}
	if m.st.hasActiveChild(parent) {
		return []Transition{{Name: parent.Name, From: "mut", To: "frozen"}}
	}
	return nil
}

// chainOf builds the root→node borrow chain and appends blocking nodes
// (typically active children that freeze a mut parent).
func (m *machine) chainOf(target *Binding, extra []*Binding) []ChainNode {
	var rev []*Binding
	cur := target
	seen := map[int]bool{}
	for cur != nil && !seen[cur.ID] {
		seen[cur.ID] = true
		rev = append(rev, cur)
		if cur.ParentID == 0 {
			break
		}
		cur = m.st.byID(cur.ParentID)
	}
	chain := make([]ChainNode, 0, len(rev)+len(extra))
	for i := len(rev) - 1; i >= 0; i-- {
		b := rev[i]
		chain = append(chain, chainNode(b, m.st))
	}
	for _, e := range extra {
		if e == nil || seen[e.ID] {
			continue
		}
		seen[e.ID] = true
		cn := chainNode(e, m.st)
		if e.Kind == "mut" && m.st.hasActiveChild(e) {
			cn.Status = "frozen"
		}
		chain = append(chain, cn)
	}
	return chain
}

func chainNode(b *Binding, st *state) ChainNode {
	cn := ChainNode{
		Name: b.Name, Kind: b.Kind, Status: b.status(st),
		BornPath: b.Born.Path, BornSeq: b.Born.Seq,
	}
	if p := st.byID(b.ParentID); p != nil {
		cn.Parent = p.Name
		if b.Kind == "shared" {
			cn.Op = "shared"
		} else if b.Kind == "mut" {
			cn.Op = "mut"
		}
	}
	switch b.Kind {
	case "owner":
		cn.Role = "资源所有者（own 建立）"
		if b.EndReason == "moved" {
			cn.Role = "已转出所有权的旧所有者名"
		}
	case "shared":
		cn.Role = "共享引用（只读，可多个共存）"
	case "mut":
		if cn.Status == "frozen" {
			cn.Role = "独占引用：有活跃子引用，暂时冻结"
		} else {
			cn.Role = "独占引用（排斥其他根借用）"
		}
	}
	return cn
}

func bindingNames(bs []*Binding) string {
	names := make([]string, 0, len(bs))
	for _, b := range bs {
		names = append(names, "「"+b.Name+"」")
	}
	return strings.Join(names, "、")
}

func kindLabel(k string) string {
	switch k {
	case "owner":
		return "所有者"
	case "shared":
		return "共享引用"
	case "mut":
		return "独占引用"
	}
	return k
}

func modeLabel(mode string) string {
	if mode == "mut" {
		return "独占（mut）"
	}
	return "共享（shared）"
}

func accessWord(a string) string {
	if a == "write" {
		return "写入"
	}
	return "读取"
}

func cloneMap(m map[string]bool) map[string]bool {
	out := make(map[string]bool, len(m))
	for k, v := range m {
		out[k] = v
	}
	return out
}

func normalizeAssignment(flags []string, a map[string]bool) map[string]bool {
	out := map[string]bool{}
	for _, f := range flags {
		out[f] = a[f]
	}
	return out
}

func sanitizeID(p string) string {
	var b strings.Builder
	for _, r := range p {
		switch {
		case r >= 'a' && r <= 'z', r >= 'A' && r <= 'Z', r >= '0' && r <= '9':
			b.WriteRune(r)
		default:
			b.WriteByte('-')
		}
	}
	return b.String()
}
