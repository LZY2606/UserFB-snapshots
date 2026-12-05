// Package replay is the independent witness replayer. It deliberately does
// not import or call the analyzer's propagation/engine code: it re-decodes the
// raw program JSON, re-parses instructions and conditions with its own small
// parser, first flattens the branch selected by the witness assignment and
// then runs a straightforward sequential state machine. The HTTP layer uses
// it to independently confirm that a minimal witness really reproduces the
// reported violation at the given location.
package replay

import (
	"encoding/json"
	"fmt"
	"regexp"
	"strings"
)

// Verdict is the independent replay result.
type Verdict struct {
	Stale      bool        `json:"stale"`
	Reproduces bool        `json:"reproduces"`
	Loc        int         `json:"loc"`
	Code       string      `json:"code,omitempty"`
	Message    string      `json:"message,omitempty"`
	Chain      []ChainNode `json:"chain,omitempty"`
	Steps      int         `json:"steps"`
	Note       string      `json:"note,omitempty"`
}

// ChainNode mirrors the wire shape of the analyzer's chain nodes but is built
// entirely by this package.
type ChainNode struct {
	Name      string   `json:"name"`
	Role      string   `json:"role"`
	RoleLabel string   `json:"roleLabel"`
	Resource  string   `json:"resource"`
	Parent    string   `json:"parent,omitempty"`
	Frozen    bool     `json:"frozen,omitempty"`
	Blocking  bool     `json:"blocking,omitempty"`
	Children  []string `json:"children,omitempty"`
}

var identRe = regexp.MustCompile(`^[A-Za-z_][A-Za-z0-9_]*$`)
var tokRe = regexp.MustCompile(`[A-Za-z_][A-Za-z0-9_]*|[()]`)

type rNode struct {
	text  string
	cond  string
	then  []rNode
	elseB []rNode
	loc   int
	inst  *rInst
	expr  *rExpr
}

func decodeNodes(raws []json.RawMessage) ([]rNode, error) {
	out := make([]rNode, 0, len(raws))
	for _, raw := range raws {
		var s string
		if err := json.Unmarshal(raw, &s); err == nil {
			out = append(out, rNode{text: strings.TrimSpace(s)})
			continue
		}
		var obj struct {
			If   string            `json:"if"`
			Then []json.RawMessage `json:"then"`
			Else []json.RawMessage `json:"else"`
		}
		if err := json.Unmarshal(raw, &obj); err != nil {
			return nil, err
		}
		n := rNode{cond: strings.TrimSpace(obj.If)}
		t, err := decodeNodes(obj.Then)
		if err != nil {
			return nil, err
		}
		e, err := decodeNodes(obj.Else)
		if err != nil {
			return nil, err
		}
		n.then, n.elseB = t, e
		out = append(out, n)
	}
	return out, nil
}

type rInst struct {
	op, a, b, raw string
}

func parseInst(line string) (*rInst, error) {
	f := strings.Fields(line)
	if len(f) == 0 {
		return nil, fmt.Errorf("empty instruction")
	}
	okName := func(s string) bool { return identRe.MatchString(s) }
	switch f[0] {
	case "own", "read", "write", "end":
		if len(f) != 2 || !okName(f[1]) {
			return nil, fmt.Errorf("bad %s: %q", f[0], line)
		}
		return &rInst{op: f[0], a: f[1], raw: line}, nil
	case "shared", "mut":
		if len(f) != 4 || f[2] != "as" || !okName(f[1]) || !okName(f[3]) {
			return nil, fmt.Errorf("bad %s: %q", f[0], line)
		}
		return &rInst{op: f[0], a: f[1], b: f[3], raw: line}, nil
	case "move":
		if len(f) != 4 || (f[2] != "as" && f[2] != "to") || !okName(f[1]) || !okName(f[3]) {
			return nil, fmt.Errorf("bad move: %q", line)
		}
		return &rInst{op: "move", a: f[1], b: f[3], raw: line}, nil
	default:
		return nil, fmt.Errorf("unknown op %q", f[0])
	}
}

type rExpr struct {
	kind string
	name string
	l, r *rExpr
}

func parseExpr(s string) (*rExpr, error) {
	toks := tokRe.FindAllString(s, -1)
	if len(toks) == 0 {
		return nil, fmt.Errorf("empty condition")
	}
	p := &rParser{t: toks}
	e, err := p.or()
	if err != nil {
		return nil, err
	}
	if p.pos != len(toks) {
		return nil, fmt.Errorf("trailing tokens in %q", s)
	}
	return e, nil
}

type rParser struct {
	t   []string
	pos int
}

func (p *rParser) cur() string {
	if p.pos >= len(p.t) {
		return ""
	}
	return p.t[p.pos]
}
func (p *rParser) adv() string { x := p.cur(); p.pos++; return x }

func (p *rParser) or() (*rExpr, error) {
	l, err := p.and()
	if err != nil {
		return nil, err
	}
	for p.cur() == "or" {
		p.adv()
		r, err := p.and()
		if err != nil {
			return nil, err
		}
		l = &rExpr{kind: "or", l: l, r: r}
	}
	return l, nil
}
func (p *rParser) and() (*rExpr, error) {
	l, err := p.not()
	if err != nil {
		return nil, err
	}
	for p.cur() == "and" {
		p.adv()
		r, err := p.not()
		if err != nil {
			return nil, err
		}
		l = &rExpr{kind: "and", l: l, r: r}
	}
	return l, nil
}
func (p *rParser) not() (*rExpr, error) {
	if p.cur() == "not" {
		p.adv()
		e, err := p.not()
		if err != nil {
			return nil, err
		}
		return &rExpr{kind: "not", l: e}, nil
	}
	return p.atom()
}
func (p *rParser) atom() (*rExpr, error) {
	t := p.adv()
	if t == "" {
		return nil, fmt.Errorf("incomplete condition")
	}
	if t == "(" {
		e, err := p.or()
		if err != nil {
			return nil, err
		}
		if p.adv() != ")" {
			return nil, fmt.Errorf("missing )")
		}
		return e, nil
	}
	if t == ")" || t == "and" || t == "or" || t == "not" || !identRe.MatchString(t) {
		return nil, fmt.Errorf("unexpected token %q", t)
	}
	return &rExpr{kind: "id", name: t}, nil
}

func (e *rExpr) eval(a map[string]bool) bool {
	switch e.kind {
	case "id":
		return a[e.name]
	case "not":
		return !e.l.eval(a)
	case "and":
		return e.l.eval(a) && e.r.eval(a)
	default:
		return e.l.eval(a) || e.r.eval(a)
	}
}

// flatStep is one instruction on the flattened selected path.
type flatStep struct {
	loc  int
	text string
	inst *rInst
}

// Replay decodes raw program JSON and checks whether targetLoc is illegal under
// assignment. It never calls analyze.
func Replay(rawProgram []byte, assignment map[string]bool, targetLoc int) (*Verdict, error) {
	var doc struct {
		Flags   []string          `json:"flags"`
		Program []json.RawMessage `json:"program"`
	}
	if err := json.Unmarshal(rawProgram, &doc); err != nil {
		return nil, fmt.Errorf("replay: bad program json: %w", err)
	}
	nodes, err := decodeNodes(doc.Program)
	if err != nil {
		return nil, err
	}
	loc := 0
	var prepare func([]rNode) error
	prepare = func(ns []rNode) error {
		for i := range ns {
			n := &ns[i]
			if n.text != "" {
				in, err := parseInst(n.text)
				if err != nil {
					return err
				}
				n.inst = in
				n.loc = loc
				loc++
				continue
			}
			ex, err := parseExpr(n.cond)
			if err != nil {
				return err
			}
			n.expr = ex
			if err := prepare(n.then); err != nil {
				return err
			}
			if err := prepare(n.elseB); err != nil {
				return err
			}
		}
		return nil
	}
	if err := prepare(nodes); err != nil {
		return nil, err
	}

	// Phase 1: flatten exactly the path selected by the witness assignment.
	var flat []flatStep
	var flatten func([]rNode)
	flatten = func(ns []rNode) {
		for _, n := range ns {
			if n.text != "" {
				flat = append(flat, flatStep{loc: n.loc, text: n.text, inst: n.inst})
				continue
			}
			if n.expr.eval(assignment) {
				flatten(n.then)
			} else {
				flatten(n.elseB)
			}
		}
	}
	flatten(nodes)

	// Phase 2: independent sequential state machine.
	rp := &replayer{names: map[string]*rBind{}}
	var target *outcome
	for _, st := range flat {
		out := rp.step(st)
		if st.loc == targetLoc {
			o := out
			target = &o
		}
	}
	v := &Verdict{Loc: targetLoc, Steps: len(flat)}
	if target == nil {
		v.Reproduces = false
		v.Note = "目标位置不在该见证取值选中的执行路径上（可能位于未选中的分支）"
		return v, nil
	}
	v.Reproduces = !target.ok
	v.Code = target.code
	v.Message = target.msg
	v.Chain = target.chain
	return v, nil
}

type rBind struct {
	name, kind, resource, parent string
	parentOwner                  bool
	active                       bool
	children                     []string
}

type replayer struct {
	names map[string]*rBind
	order []string
	resN  int
}

type outcome struct {
	ok    bool
	code  string
	msg   string
	chain []ChainNode
}

func roleCN(k string) string {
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

func (rp *replayer) get(name string) *rBind {
	b := rp.names[name]
	if b != nil && b.active {
		return b
	}
	return nil
}

func (rp *replayer) kids(b *rBind) []string {
	var out []string
	for _, c := range b.children {
		if cb := rp.names[c]; cb != nil && cb.active {
			out = append(out, c)
		}
	}
	return out
}

// refs returns active reference bindings (never the owner root).
func (rp *replayer) refs(rid string) []*rBind {
	var out []*rBind
	for _, nm := range rp.order {
		b := rp.names[nm]
		if b.active && b.resource == rid && (b.kind == "shared" || b.kind == "mut") {
			out = append(out, b)
		}
	}
	return out
}

func (rp *replayer) exRoots(rid string) []*rBind {
	var out []*rBind
	for _, b := range rp.refs(rid) {
		if b.kind == "mut" && b.parentOwner {
			out = append(out, b)
		}
	}
	return out
}

func (rp *replayer) node(b *rBind, blocking bool) ChainNode {
	return ChainNode{
		Name: b.name, Role: b.kind, RoleLabel: roleCN(b.kind), Resource: b.resource,
		Parent: b.parent, Frozen: b.kind == "mut" && len(rp.kids(b)) > 0,
		Blocking: blocking, Children: rp.kids(b),
	}
}

func (rp *replayer) chainTo(t *rBind) []ChainNode {
	var rev []*rBind
	cur := t
	seen := map[string]bool{}
	for cur != nil && !seen[cur.name] {
		seen[cur.name] = true
		rev = append(rev, cur)
		if cur.parent == "" {
			break
		}
		p := rp.names[cur.parent]
		if p == nil || !p.active {
			break
		}
		cur = p
	}
	ch := make([]ChainNode, 0, len(rev))
	for i := len(rev) - 1; i >= 0; i-- {
		ch = append(ch, rp.node(rev[i], false))
	}
	return ch
}

func (rp *replayer) frozenChain(p *rBind) []ChainNode {
	ch := rp.chainTo(p)
	for _, k := range rp.kids(p) {
		if c := rp.names[k]; c != nil {
			n := rp.node(c, true)
			n.Children = nil
			ch = append(ch, n)
		}
	}
	return ch
}

func (rp *replayer) fail(code, msg string, chain []ChainNode) outcome {
	return outcome{ok: false, code: code, msg: msg, chain: chain}
}

func (rp *replayer) step(st flatStep) outcome {
	in := st.inst
	switch in.op {
	case "own":
		if b := rp.names[in.a]; b != nil && b.active {
			return rp.fail("NAME_TAKEN", fmt.Sprintf("名称 %q 已是活跃绑定", in.a), rp.chainTo(b))
		}
		rp.resN++
		rid := fmt.Sprintf("R%d", rp.resN)
		rp.names[in.a] = &rBind{name: in.a, kind: "owner", resource: rid, active: true}
		rp.order = append(rp.order, in.a)
		return outcome{ok: true}

	case "shared", "mut":
		src := rp.get(in.a)
		if src == nil {
			if rp.names[in.a] != nil {
				return rp.fail("SOURCE_ENDED", fmt.Sprintf("源 %q 已结束", in.a), nil)
			}
			return rp.fail("SOURCE_MISSING", fmt.Sprintf("源 %q 未建立", in.a), nil)
		}
		if d := rp.names[in.b]; d != nil && d.active {
			return rp.fail("NAME_TAKEN", fmt.Sprintf("目标名 %q 已绑定", in.b), rp.chainTo(d))
		}
		kind := "shared"
		if in.op == "mut" {
			kind = "mut"
		}
		if src.kind == "owner" {
			if in.op == "shared" {
				if roots := rp.exRoots(src.resource); len(roots) > 0 {
					ch := rp.chainTo(roots[0])
					ch[len(ch)-1].Blocking = true
					return rp.fail("SHARED_CONFLICTS_EXCLUSIVE",
						fmt.Sprintf("资源 %s 已有独占根借用 %s", src.resource, roots[0].name), ch)
				}
			} else if rs := rp.refs(src.resource); len(rs) > 0 {
				root := rs[0]
				for _, b := range rs {
					if b.parentOwner || b.kind == "owner" {
						root = b
						break
					}
				}
				ch := rp.chainTo(root)
				ch[len(ch)-1].Blocking = true
				return rp.fail("EXCLUSIVE_CONFLICTS_BORROWS",
					fmt.Sprintf("资源 %s 仍有借用，不能建立独占根借用", src.resource), ch)
			}
		}
		nb := &rBind{name: in.b, kind: kind, resource: src.resource, parent: src.name, parentOwner: src.kind == "owner", active: true}
		rp.names[in.b] = nb
		rp.order = append(rp.order, in.b)
		src.children = append(src.children, in.b)
		return outcome{ok: true}

	case "read":
		b := rp.get(in.a)
		if b == nil {
			return rp.unavailable(in.a)
		}
		switch b.kind {
		case "owner":
			if roots := rp.exRoots(b.resource); len(roots) > 0 {
				ch := rp.chainTo(roots[0])
				ch[len(ch)-1].Blocking = true
				return rp.fail("OWNER_READ_EXCLUSIVE_ROOT",
					fmt.Sprintf("所有者 %s 存活但有活跃独占根借用 %s，read 不合法", b.name, roots[0].name), ch)
			}
			return outcome{ok: true}
		case "shared":
			return outcome{ok: true}
		case "mut":
			if ks := rp.kids(b); len(ks) > 0 {
				return rp.fail("EXCLUSIVE_FROZEN_BY_CHILD",
					fmt.Sprintf("独占引用 %s 有活跃子引用 %s，冻结期间 read 禁止", b.name, strings.Join(ks, "、")),
					rp.frozenChain(b))
			}
			return outcome{ok: true}
		}

	case "write":
		b := rp.get(in.a)
		if b == nil {
			return rp.unavailable(in.a)
		}
		switch b.kind {
		case "owner":
			if rs := rp.refs(b.resource); len(rs) > 0 {
				root := rs[0]
				for _, x := range rs {
					if x.parentOwner || x.kind == "owner" {
						root = x
						break
					}
				}
				ch := rp.chainTo(root)
				ch[len(ch)-1].Blocking = true
				return rp.fail("OWNER_WRITE_HAS_BORROWS",
					fmt.Sprintf("write %s 要求无借用，仍有 %d 个活跃引用", b.name, len(rs)), ch)
			}
			return outcome{ok: true}
		case "shared":
			ch := rp.chainTo(b)
			ch[len(ch)-1].Blocking = true
			return rp.fail("SHARED_REFERENCE_READONLY",
				fmt.Sprintf("共享引用 %s 只读，write 非法", b.name), ch)
		case "mut":
			if ks := rp.kids(b); len(ks) > 0 {
				return rp.fail("EXCLUSIVE_FROZEN_BY_CHILD",
					fmt.Sprintf("独占引用 %s 有活跃子引用 %s，冻结期间 write 禁止", b.name, strings.Join(ks, "、")),
					rp.frozenChain(b))
			}
			return outcome{ok: true}
		}

	case "end":
		b := rp.names[in.a]
		if b == nil || !b.active {
			return rp.fail("END_TARGET_UNAVAILABLE", fmt.Sprintf("end 目标 %q 不存在或已结束", in.a), nil)
		}
		if b.kind == "owner" {
			return rp.fail("END_TARGET_IS_OWNER", fmt.Sprintf("%s 是所有者，不能 end", in.a), rp.chainTo(b))
		}
		if ks := rp.kids(b); len(ks) > 0 {
			return rp.fail("END_HAS_ACTIVE_CHILDREN",
				fmt.Sprintf("引用 %s 仍有活跃子引用 %s，不能 end", b.name, strings.Join(ks, "、")),
				rp.frozenChain(b))
		}
		b.active = false
		if b.parent != "" {
			if p := rp.names[b.parent]; p != nil {
				kept := p.children[:0]
				for _, c := range p.children {
					if c != b.name {
						kept = append(kept, c)
					}
				}
				p.children = kept
			}
		}
		return outcome{ok: true}

	case "move":
		src := rp.get(in.a)
		if src == nil {
			return rp.unavailable(in.a)
		}
		if src.kind != "owner" {
			return rp.fail("MOVE_SOURCE_NOT_OWNER", fmt.Sprintf("%s 是引用而非所有者，不能 move", in.a), rp.chainTo(src))
		}
		if d := rp.names[in.b]; d != nil && d.active {
			return rp.fail("MOVE_TARGET_ALREADY_BOUND", fmt.Sprintf("移动目标 %q 已绑定", in.b), nil)
		}
		if rs := rp.refs(src.resource); len(rs) > 0 {
			root := rs[0]
			for _, x := range rs {
				if x.parentOwner || x.kind == "owner" {
					root = x
					break
				}
			}
			ch := rp.chainTo(root)
			ch[len(ch)-1].Blocking = true
			return rp.fail("MOVE_WITH_ACTIVE_BORROWS",
				fmt.Sprintf("资源 %s 仍有借用，不能转移所有权", src.resource), ch)
		}
		rid := src.resource
		delete(rp.names, src.name)
		kept := rp.order[:0]
		for _, nm := range rp.order {
			if nm != src.name {
				kept = append(kept, nm)
			}
		}
		rp.order = kept
		rp.names[in.b] = &rBind{name: in.b, kind: "owner", resource: rid, active: true}
		rp.order = append(rp.order, in.b)
		return outcome{ok: true}
	}
	return rp.fail("UNKNOWN_OP", "unknown op", nil)
}

func (rp *replayer) unavailable(name string) outcome {
	if rp.names[name] != nil {
		return rp.fail("END_TARGET_UNAVAILABLE", fmt.Sprintf("名称 %q 已结束", name), nil)
	}
	return rp.fail("SOURCE_MISSING", fmt.Sprintf("名称 %q 未建立", name), nil)
}
