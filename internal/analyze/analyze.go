// Package analyze implements the path-sensitive borrow-graph checker.
//
// The key teaching point: an owner can still be alive while a particular
// access is illegal because of outstanding borrows or a frozen exclusive
// reference. The checker enumerates every flag valuation (at most 2^8=256)
// and executes one concrete, correlated path per valuation. States from
// different valuations are never joined, so two mutually exclusive branches
// can never be spliced into a fake conflict. For every illegal location the
// first (lexicographically smallest, false < true, flagID sorted) valuation
// that violates it is recorded as the minimal replayable witness.
package analyze

import (
	"fmt"
	"sort"
	"strings"

	"borrowcheck/internal/lang"
)

// Schema is the analysis report wire schema version.
const Schema = 1

// Diagnostic codes shared with the independent replayer's wire output.
const (
	CodeNameTaken          = "NAME_TAKEN"
	CodeSourceMissing      = "SOURCE_MISSING"
	CodeSourceEnded        = "SOURCE_ENDED"
	CodeSharedConflict     = "SHARED_CONFLICTS_EXCLUSIVE"
	CodeExclusiveConflict  = "EXCLUSIVE_CONFLICTS_BORROWS"
	CodeOwnerReadExclusive = "OWNER_READ_EXCLUSIVE_ROOT"
	CodeOwnerWriteBorrowed = "OWNER_WRITE_HAS_BORROWS"
	CodeSharedReadOnly     = "SHARED_REFERENCE_READONLY"
	CodeExclusiveFrozen    = "EXCLUSIVE_FROZEN_BY_CHILD"
	CodeEndUnavailable     = "END_TARGET_UNAVAILABLE"
	CodeEndNotReference    = "END_TARGET_IS_OWNER"
	CodeEndHasChildren     = "END_HAS_ACTIVE_CHILDREN"
	CodeMoveSourceNotOwner = "MOVE_SOURCE_NOT_OWNER"
	CodeMoveTargetBound    = "MOVE_TARGET_ALREADY_BOUND"
	CodeMoveWithBorrows    = "MOVE_WITH_ACTIVE_BORROWS"
)

// Report is the full check result for one program.
type Report struct {
	Schema           int          `json:"schema"`
	ProgramHash      string       `json:"programHash"`
	Flags            []string     `json:"flags"`
	FlagCount        int          `json:"flagCount"`
	AssignmentCount  int          `json:"assignmentCount"`
	InstructionCount int          `json:"instructionCount"`
	Runs             []RunSummary `json:"runs"`
	Diagnostics      []Diagnostic `json:"diagnostics"`
}

// RunSummary summarises one concrete flag valuation.
type RunSummary struct {
	Rank        int             `json:"rank"`
	Assignment  map[string]bool `json:"assignment"`
	IllegalLocs []int           `json:"illegalLocs"`
}

// Witness is the minimal condition witness for one diagnostic location.
type Witness struct {
	ProgramHash string          `json:"programHash"`
	Order       []string        `json:"order"`
	Assignment  map[string]bool `json:"assignment"`
	Rank        int             `json:"rank"`
	Total       int             `json:"total"`
}

// Frame records one enclosing if decision on the executed path.
type Frame struct {
	Expr   string `json:"expr"`
	Value  bool   `json:"value"`
	Branch string `json:"branch"` // then | else
}

// ChainNode is one node of a borrow chain (owner -> root ref -> reborrow...).
type ChainNode struct {
	Name      string   `json:"name"`
	Role      string   `json:"role"` // owner | shared | mut
	RoleLabel string   `json:"roleLabel"`
	Resource  string   `json:"resource"`
	Parent    string   `json:"parent,omitempty"`
	Frozen    bool     `json:"frozen,omitempty"`
	Blocking  bool     `json:"blocking,omitempty"`
	Children  []string `json:"children,omitempty"`
	Detail    string   `json:"detail,omitempty"`
}

// BindingSnap is a compact state snapshot of one namespace binding.
type BindingSnap struct {
	Name      string   `json:"name"`
	Kind      string   `json:"kind"`
	RoleLabel string   `json:"roleLabel"`
	Resource  string   `json:"resource"`
	Parent    string   `json:"parent,omitempty"`
	Active    bool     `json:"active"`
	Frozen    bool     `json:"frozen"`
	Children  []string `json:"children"`
	Loc       int      `json:"loc"`
}

// StateSnap is the complete borrow-graph state after one step.
type StateSnap struct {
	Bindings  []BindingSnap `json:"bindings"`
	Resources []string      `json:"resources"`
	Frozen    []string      `json:"frozen"`
}

// Step is one executed instruction on one concrete path.
type Step struct {
	Seq     int         `json:"seq"`
	Loc     int         `json:"loc"`
	Text    string      `json:"text"`
	Op      string      `json:"op"`
	Frame   []Frame     `json:"frame"`
	OK      bool        `json:"ok"`
	Code    string      `json:"code,omitempty"`
	Message string      `json:"message,omitempty"`
	Event   string      `json:"event,omitempty"`
	Chain   []ChainNode `json:"chain,omitempty"`
	State   StateSnap   `json:"state"`
}

// Trace is the step-by-step execution for one flag assignment.
type Trace struct {
	Assignment map[string]bool `json:"assignment"`
	Steps      []Step          `json:"steps"`
	Final      StateSnap       `json:"final"`
}

// Diagnostic is one illegal location with its minimal witness and borrow chain.
type Diagnostic struct {
	Loc     int         `json:"loc"`
	Text    string      `json:"text"`
	Op      string      `json:"op"`
	Code    string      `json:"code"`
	Message string      `json:"message"`
	Frame   []Frame     `json:"frame"`
	Step    int         `json:"step"`
	Witness Witness     `json:"witness"`
	Chain   []ChainNode `json:"chain"`
	State   StateSnap   `json:"state"`
}

// Binding is the mutable internal representation of a namespace entry.
type Binding struct {
	Name        string
	Kind        string // owner | shared | mut
	Resource    string
	Parent      string
	ParentOwner bool
	Active      bool
	Children    []string
	Loc         int
}

// Engine executes one program under one fixed assignment.
type Engine struct {
	P         *lang.Program
	Assign    map[string]bool
	Bindings  map[string]*Binding
	Order     []string
	Resources []string
	ResSeq    int
	Steps     []Step
}

// Analyze enumerates all flag valuations and builds the report.
func Analyze(p *lang.Program) *Report {
	flags := make([]string, 0, len(p.Flags)) // non-nil so JSON encodes []
	flags = append(flags, p.Flags...)        // Prepare already sorted them
	n := len(flags)
	total := 1 << n
	rep := &Report{
		Schema:           Schema,
		ProgramHash:      lang.Hash(p),
		Flags:            flags,
		FlagCount:        n,
		AssignmentCount:  total,
		InstructionCount: lang.CountSimple(p),
		Runs:             []RunSummary{},
		Diagnostics:      []Diagnostic{},
	}
	best := map[int]Diagnostic{}
	for rank := 0; rank < total; rank++ {
		assign := lang.AssignmentAtRank(flags, rank)
		tr := Run(p, assign)
		locs := []int{}
		for _, st := range tr.Steps {
			if st.OK {
				continue
			}
			locs = append(locs, st.Loc)
			if _, seen := best[st.Loc]; !seen { // ranks ascend in minimality order
				best[st.Loc] = Diagnostic{
					Loc:     st.Loc,
					Text:    st.Text,
					Op:      st.Op,
					Code:    st.Code,
					Message: st.Message,
					Frame:   cloneFrame(st.Frame),
					Step:    st.Seq,
					Witness: Witness{
						ProgramHash: rep.ProgramHash,
						Order:       flags, // non-nil sorted flag ids -> JSON []
						Assignment:  copyAssign(assign),
						Rank:        rank,
						Total:       total,
					},
					Chain: append([]ChainNode(nil), st.Chain...),
					State: st.State,
				}
			}
		}
		rep.Runs = append(rep.Runs, RunSummary{Rank: rank, Assignment: assign, IllegalLocs: locs})
	}
	for loc := 0; loc < rep.InstructionCount; loc++ {
		if d, ok := best[loc]; ok {
			rep.Diagnostics = append(rep.Diagnostics, d)
		}
	}
	return rep
}

// Run executes the prepared program under one concrete assignment and returns
// the full step trace.
func Run(p *lang.Program, assignment map[string]bool) *Trace {
	e := &Engine{
		P:        p,
		Assign:   assignment,
		Bindings: map[string]*Binding{},
	}
	e.walk(p.Program, nil)
	return &Trace{Assignment: copyAssign(assignment), Steps: e.Steps, Final: e.snapshot()}
}

func copyAssign(m map[string]bool) map[string]bool {
	out := make(map[string]bool, len(m))
	for k, v := range m {
		out[k] = v
	}
	return out
}

func cloneFrame(f []Frame) []Frame {
	out := make([]Frame, len(f))
	copy(out, f)
	return out
}

func (e *Engine) walk(nodes []lang.Node, frame []Frame) {
	for i := range nodes {
		n := &nodes[i]
		if n.If != "" {
			v := n.Cond.Eval(e.Assign)
			branch := "then"
			chosen := n.Then
			if !v {
				branch = "else"
				chosen = n.Else
			}
			f := append(cloneFrame(frame), Frame{Expr: n.If, Value: v, Branch: branch})
			e.walk(chosen, f)
			continue
		}
		e.exec(*n, frame)
	}
}

func (e *Engine) exec(n lang.Node, frame []Frame) {
	st := Step{
		Seq:   len(e.Steps),
		Loc:   n.Loc,
		Text:  n.Text,
		Op:    n.Simple.Op,
		Frame: cloneFrame(frame),
	}
	ok, code, msg, chain, event := e.apply(n)
	st.OK = ok
	st.Code = code
	st.Message = msg
	st.Chain = chain
	st.Event = event
	st.State = e.snapshot()
	e.Steps = append(e.Steps, st)
}

// ---------------------------------------------------------------------------
// State helpers
// ---------------------------------------------------------------------------

func roleLabel(kind string) string {
	switch kind {
	case "owner":
		return "所有者"
	case "shared":
		return "共享引用"
	case "mut":
		return "独占引用"
	}
	return kind
}

func (e *Engine) active(name string) *Binding {
	b := e.Bindings[name]
	if b != nil && b.Active {
		return b
	}
	return nil
}

func (e *Engine) activeChildren(b *Binding) []string {
	var out []string
	for _, c := range b.Children {
		if cb := e.Bindings[c]; cb != nil && cb.Active {
			out = append(out, c)
		}
	}
	return out
}

// refsOn returns the ACTIVE REFERENCE bindings (shared/mut) targeting rid.
// The owner binding of the resource is the root of the graph, not a borrow.
func (e *Engine) refsOn(rid string) []*Binding {
	var out []*Binding
	for _, name := range e.Order {
		b := e.Bindings[name]
		if b != nil && b.Active && b.Resource == rid && (b.Kind == "shared" || b.Kind == "mut") {
			out = append(out, b)
		}
	}
	return out
}

func (e *Engine) exclusiveRoots(rid string) []*Binding {
	var out []*Binding
	for _, b := range e.refsOn(rid) {
		if b.Kind == "mut" && b.ParentOwner {
			out = append(out, b)
		}
	}
	return out
}

func (e *Engine) findRoot(refs []*Binding) *Binding {
	for _, b := range refs {
		if b.ParentOwner || b.Kind == "owner" {
			return b
		}
	}
	return refs[0]
}

func (e *Engine) newResource() string {
	e.ResSeq++
	rid := fmt.Sprintf("R%d", e.ResSeq)
	e.Resources = append(e.Resources, rid)
	return rid
}

func removeName(xs []string, name string) []string {
	out := xs[:0]
	for _, x := range xs {
		if x != name {
			out = append(out, x)
		}
	}
	return out
}

func joinRefs(refs []*Binding) string {
	parts := make([]string, 0, len(refs))
	for _, b := range refs {
		parts = append(parts, fmt.Sprintf("%s(%s)", b.Name, roleLabel(b.Kind)))
	}
	return strings.Join(parts, "、")
}

func (e *Engine) rootOwnerName(b *Binding) string {
	cur := b
	seen := map[string]bool{}
	for cur != nil && cur.Parent != "" && !seen[cur.Name] {
		seen[cur.Name] = true
		p := e.Bindings[cur.Parent]
		if p == nil {
			break
		}
		cur = p
	}
	return cur.Name
}

func (e *Engine) nodeFor(b *Binding, blocking bool, detail string) ChainNode {
	kids := e.activeChildren(b)
	return ChainNode{
		Name:      b.Name,
		Role:      b.Kind,
		RoleLabel: roleLabel(b.Kind),
		Resource:  b.Resource,
		Parent:    b.Parent,
		Frozen:    b.Kind == "mut" && len(kids) > 0,
		Blocking:  blocking,
		Children:  kids,
		Detail:    detail,
	}
}

// chainTo builds the owner -> ... -> target ancestor chain.
func (e *Engine) chainTo(target *Binding) []ChainNode {
	var rev []*Binding
	cur := target
	seen := map[string]bool{}
	for cur != nil && !seen[cur.Name] {
		seen[cur.Name] = true
		rev = append(rev, cur)
		if cur.Parent == "" {
			break
		}
		p := e.Bindings[cur.Parent]
		if p == nil || !p.Active {
			break
		}
		cur = p
	}
	chain := make([]ChainNode, 0, len(rev))
	for i := len(rev) - 1; i >= 0; i-- {
		chain = append(chain, e.nodeFor(rev[i], false, ""))
	}
	return chain
}

// frozenChain is chainTo(p) followed by the active children that keep p frozen.
func (e *Engine) frozenChain(p *Binding) []ChainNode {
	chain := e.chainTo(p)
	for _, kidName := range e.activeChildren(p) {
		c := e.Bindings[kidName]
		if c != nil {
			chain = append(chain, e.nodeFor(c, true, "活跃子引用：父引用冻结的直接原因"))
		}
	}
	return chain
}

func (e *Engine) snapshot() StateSnap {
	snap := StateSnap{Bindings: []BindingSnap{}, Resources: append([]string(nil), e.Resources...), Frozen: []string{}}
	for _, name := range e.Order {
		b := e.Bindings[name]
		if b == nil {
			continue
		}
		kids := e.activeChildren(b)
		if kids == nil {
			kids = []string{}
		}
		frozen := b.Kind == "mut" && len(kids) > 0
		snap.Bindings = append(snap.Bindings, BindingSnap{
			Name: b.Name, Kind: b.Kind, RoleLabel: roleLabel(b.Kind),
			Resource: b.Resource, Parent: b.Parent, Active: b.Active,
			Frozen: frozen, Children: kids, Loc: b.Loc,
		})
		if frozen {
			snap.Frozen = append(snap.Frozen, name)
		}
	}
	sort.Strings(snap.Frozen)
	return snap
}

// ---------------------------------------------------------------------------
// Instruction semantics. On a rejected instruction nothing is mutated; the
// caller records the diagnostic and continues along the same path.
// ---------------------------------------------------------------------------

func (e *Engine) apply(n lang.Node) (ok bool, code, msg string, chain []ChainNode, event string) {
	in := n.Simple
	switch in.Op {
	case "own":
		if b := e.Bindings[in.A]; b != nil && b.Active {
			return false, CodeNameTaken,
				fmt.Sprintf("名称 %q 已是活跃的%s；所有者与引用共用名称空间，同名活跃绑定不得被覆盖。", in.A, roleLabel(b.Kind)),
				e.chainTo(b), ""
		}
		rid := e.newResource()
		e.Bindings[in.A] = &Binding{Name: in.A, Kind: "owner", Resource: rid, Active: true, Loc: n.Loc}
		if !containsName(e.Order, in.A) {
			e.Order = append(e.Order, in.A)
		}
		return true, "", "", nil, fmt.Sprintf("建立所有者 %s，拥有独立资源 %s：对象诞生，名称 %s 成为该资源的所有者。", in.A, rid, in.A)

	case "shared", "mut":
		src := e.active(in.A)
		if src == nil {
			if e.Bindings[in.A] != nil {
				return false, CodeSourceEnded,
					fmt.Sprintf("源名称 %q 指向已结束的引用；已结束或未建立的引用不可用。", in.A), nil, ""
			}
			return false, CodeSourceMissing,
				fmt.Sprintf("源名称 %q 尚未建立（当前名称空间中没有这个活跃绑定），不能取得引用。", in.A), nil, ""
		}
		if dst := e.Bindings[in.B]; dst != nil && dst.Active {
			return false, CodeNameTaken,
				fmt.Sprintf("新引用名 %q 已是活跃的%s，同名活跃绑定不得被覆盖。", in.B, roleLabel(dst.Kind)),
				e.chainTo(dst), ""
		}
		kind := "shared"
		opLabel := "共享"
		if in.Op == "mut" {
			kind = "mut"
			opLabel = "独占"
		}
		rid := src.Resource

		if src.Kind == "owner" {
			if in.Op == "shared" {
				if roots := e.exclusiveRoots(rid); len(roots) > 0 {
					r := roots[0]
					ch := e.chainTo(r)
					ch[len(ch)-1].Blocking = true
					return false, CodeSharedConflict,
						fmt.Sprintf("资源 %s 上已有活跃独占根借用 %s；独占引用排斥其他根借用，不能再建立共享引用 %s。", rid, r.Name, in.B),
						ch, ""
				}
			} else {
				if refs := e.refsOn(rid); len(refs) > 0 {
					root := e.findRoot(refs)
					ch := e.chainTo(root)
					ch[len(ch)-1].Blocking = true
					return false, CodeExclusiveConflict,
						fmt.Sprintf("资源 %s 上仍有活跃借用（%s）；独占引用排斥其他根借用，不能再建立独占根引用 %s。", rid, joinRefs(refs), in.B),
						ch, ""
				}
			}
		}

		nb := &Binding{
			Name: in.B, Kind: kind, Resource: rid,
			Parent: src.Name, ParentOwner: src.Kind == "owner",
			Active: true, Loc: n.Loc,
		}
		e.Bindings[in.B] = nb
		e.Order = append(e.Order, in.B)
		src.Children = append(src.Children, in.B)

		var ev string
		if src.Kind == "owner" {
			ev = fmt.Sprintf("取得%s根引用 %s：%s 的资源 %s；%s。", opLabel, in.B, src.Name, rid,
				map[bool]string{true: "独占根借用排斥其他根借用", false: "共享引用可与其他共享引用共存"}[in.Op == "mut"])
		} else {
			ev = fmt.Sprintf("重借用：从%s %s 产生%s子引用 %s（借用链根为 %s）。",
				roleLabel(src.Kind), src.Name, opLabel, in.B, e.rootOwnerName(src))
			if src.Kind == "mut" {
				k := len(e.activeChildren(src))
				ev += fmt.Sprintf(" 父独占引用 %s 现有 %d 个活跃子引用，进入冻结；所有子引用结束后才恢复。", src.Name, k)
			}
		}
		return true, "", "", nil, ev

	case "read":
		b := e.active(in.A)
		if b == nil {
			return e.unavailable(in.A)
		}
		switch b.Kind {
		case "owner":
			if roots := e.exclusiveRoots(b.Resource); len(roots) > 0 {
				r := roots[0]
				ch := e.chainTo(r)
				ch[len(ch)-1].Blocking = true
				return false, CodeOwnerReadExclusive,
					fmt.Sprintf("所有者 %s 仍然存活，但其资源 %s 上存在活跃独占根借用 %s；此时 read %s 不合法——对象还活着，不代表这条访问有效。",
						b.Name, b.Resource, r.Name, b.Name), ch, ""
			}
			return true, "", "", nil, fmt.Sprintf("通过所有者 %s 只读访问资源 %s：没有活跃独占根借用，共享借用允许共存。", b.Name, b.Resource)
		case "shared":
			return true, "", "", nil, fmt.Sprintf("通过共享引用 %s 只读访问资源 %s：共享引用只读，多个共享引用可共存，且不会因子引用而冻结。", b.Name, b.Resource)
		case "mut":
			if kids := e.activeChildren(b); len(kids) > 0 {
				return false, CodeExclusiveFrozen,
					fmt.Sprintf("独占引用 %s 已派生 %d 个活跃子引用（%s），父引用暂时冻结：冻结期间 read %s 被禁止；需先结束全部子引用。",
						b.Name, len(kids), strings.Join(kids, "、"), b.Name), e.frozenChain(b), ""
			}
			return true, "", "", nil, fmt.Sprintf("通过独占引用 %s 访问资源 %s：没有活跃子引用，父引用未冻结。", b.Name, b.Resource)
		}

	case "write":
		b := e.active(in.A)
		if b == nil {
			return e.unavailable(in.A)
		}
		switch b.Kind {
		case "owner":
			if refs := e.refsOn(b.Resource); len(refs) > 0 {
				root := e.findRoot(refs)
				ch := e.chainTo(root)
				ch[len(ch)-1].Blocking = true
				return false, CodeOwnerWriteBorrowed,
					fmt.Sprintf("write %s 要求资源 %s 上无任何借用，但仍有活跃借用：%s。对象未被释放，写访问仍不合法。",
						b.Name, b.Resource, joinRefs(refs)), ch, ""
			}
			return true, "", "", nil, fmt.Sprintf("通过所有者 %s 写入资源 %s：当前无任何借用。", b.Name, b.Resource)
		case "shared":
			ch := e.chainTo(b)
			ch[len(ch)-1].Blocking = true
			ch[len(ch)-1].Detail = "共享引用只读"
			return false, CodeSharedReadOnly,
				fmt.Sprintf("共享引用 %s 是只读的，write %s 非法；需要修改请通过独占引用。", b.Name, b.Name), ch, ""
		case "mut":
			if kids := e.activeChildren(b); len(kids) > 0 {
				return false, CodeExclusiveFrozen,
					fmt.Sprintf("独占引用 %s 有 %d 个活跃子引用（%s），父引用冻结期间 write %s 被禁止；所有子引用结束后才恢复。",
						b.Name, len(kids), strings.Join(kids, "、"), b.Name), e.frozenChain(b), ""
			}
			return true, "", "", nil, fmt.Sprintf("通过独占引用 %s 写入资源 %s：没有活跃子引用，父引用未冻结。", b.Name, b.Resource)
		}

	case "end":
		b := e.Bindings[in.A]
		if b == nil || !b.Active {
			return false, CodeEndUnavailable,
				fmt.Sprintf("end 的目标 %q 不存在或已结束；已结束或未建立的引用不可用。", in.A), nil, ""
		}
		if b.Kind == "owner" {
			ch := e.chainTo(b)
			return false, CodeEndNotReference,
				fmt.Sprintf("end 只能结束引用；%s 是所有者绑定。转移所有权请使用 move %s as <目标名>。", in.A, in.A), ch, ""
		}
		if kids := e.activeChildren(b); len(kids) > 0 {
			return false, CodeEndHasChildren,
				fmt.Sprintf("不能结束引用 %s：它仍有 %d 个活跃子引用（%s）；必须先结束所有子引用。", b.Name, len(kids), strings.Join(kids, "、")),
				e.frozenChain(b), ""
		}
		b.Active = false
		if b.Parent != "" {
			if p := e.Bindings[b.Parent]; p != nil {
				p.Children = removeName(p.Children, b.Name)
			}
		}
		ev := fmt.Sprintf("结束引用 %s（%s，指向资源 %s）。", b.Name, roleLabel(b.Kind), b.Resource)
		if b.Parent != "" {
			if p := e.Bindings[b.Parent]; p != nil && p.Kind == "mut" {
				if k := len(e.activeChildren(p)); k == 0 {
					ev += fmt.Sprintf(" 父独占引用 %s 的所有子引用均已结束，%s 恢复可用（冻结解除）。", p.Name, p.Name)
				} else {
					ev += fmt.Sprintf(" 父引用 %s 仍有 %d 个活跃子引用，继续冻结。", p.Name, k)
				}
			}
		}
		return true, "", "", nil, ev

	case "move":
		src := e.active(in.A)
		if src == nil {
			return e.unavailable(in.A)
		}
		if src.Kind != "owner" {
			return false, CodeMoveSourceNotOwner,
				fmt.Sprintf("move 的源必须是所有者；%s 是%s，只持有借用，不能转移资源所有权。", in.A, roleLabel(src.Kind)),
				e.chainTo(src), ""
		}
		if dst := e.Bindings[in.B]; dst != nil && dst.Active {
			return false, CodeMoveTargetBound,
				fmt.Sprintf("移动目标名 %q 当前必须未绑定；它已是活跃的%s。", in.B, roleLabel(dst.Kind)), nil, ""
		}
		if refs := e.refsOn(src.Resource); len(refs) > 0 {
			root := e.findRoot(refs)
			ch := e.chainTo(root)
			ch[len(ch)-1].Blocking = true
			return false, CodeMoveWithBorrows,
				fmt.Sprintf("存在借用时不能转移所有权：所有者 %s 的资源 %s 上仍有活跃借用（%s）。", src.Name, src.Resource, joinRefs(refs)),
				ch, ""
		}
		rid := src.Resource
		delete(e.Bindings, src.Name)
		e.Order = removeName(e.Order, src.Name)
		e.Bindings[in.B] = &Binding{Name: in.B, Kind: "owner", Resource: rid, Active: true, Loc: n.Loc}
		e.Order = append(e.Order, in.B)
		return true, "", "", nil, fmt.Sprintf("所有权转移：资源 %s 的所有者由 %s 变为 %s；旧名 %s 已释放，之后可重新建立绑定。",
			rid, src.Name, in.B, src.Name)
	}

	return false, "UNKNOWN_OP", fmt.Sprintf("未实现的指令操作 %q", in.Op), nil, ""
}

func (e *Engine) unavailable(name string) (bool, string, string, []ChainNode, string) {
	if e.Bindings[name] != nil {
		return false, CodeSourceEnded, fmt.Sprintf("名称 %q 指向已结束的绑定；已结束或未建立的引用不可用。", name), nil, ""
	}
	return false, CodeSourceMissing, fmt.Sprintf("名称 %q 尚未建立，不能访问。", name), nil, ""
}

func containsName(xs []string, name string) bool {
	for _, x := range xs {
		if x == name {
			return true
		}
	}
	return false
}
