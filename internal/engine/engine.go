// Package engine implements the playback semantics on top of the store:
// guarded jumps evaluated against the variables immediately before the
// action, ordered assignments within one button press, an immutable event
// tree where rewinding only moves a pointer (requests never re-fire), and
// branching where new steps can never inherit state from abandoned branches.
package engine

import (
	"crypto/rand"
	"encoding/hex"
	"fmt"
	"sort"
	"time"

	"protocast/internal/eval"
	"protocast/internal/model"
	"protocast/internal/store"
)

type Engine struct {
	store *store.Store
}

func New(st *store.Store) *Engine { return &Engine{store: st} }

func nowISO() string { return time.Now().UTC().Format(time.RFC3339) }

func newID(prefix string) string {
	b := make([]byte, 12)
	if _, err := rand.Read(b); err != nil {
		panic(err)
	}
	return prefix + hex.EncodeToString(b)
}

// StepResult is what a button press produced.
type StepResult struct {
	Node     *model.Node            `json:"node"`
	PageID   string                 `json:"page_id"`
	Requests []*model.RequestRecord `json:"requests"`
}

// NodeView is a flattened tree node for the UI.
type NodeView struct {
	ID          string `json:"id"`
	ParentID    string `json:"parent_id"`
	Depth       int    `json:"depth"`
	PageID      string `json:"page_id"`
	ButtonLabel string `json:"button_label"`
	Current     bool   `json:"current"`
	OnActive    bool   `json:"on_active"`
	HasChildren bool   `json:"has_children"`
	CreatedAt   string `json:"created_at"`
}

// SessionView bundles everything the player screen needs.
type SessionView struct {
	Session   *model.Session         `json:"session"`
	Prototype *model.Prototype       `json:"prototype"`
	Page      *model.Page            `json:"page"`
	Vars      map[string]model.Value `json:"vars"`
	Tree      []NodeView             `json:"tree"`
	Requests  []*model.RequestRecord `json:"requests"`
}

// ---------- validation ----------

// ValidatePrototype checks structural and referential integrity of a design.
func (e *Engine) ValidatePrototype(p *model.Prototype) error {
	if p.ID == "" {
		return fmt.Errorf("原型缺少 ID")
	}
	if len(p.Pages) == 0 {
		return fmt.Errorf("原型至少需要一个页面")
	}
	pages := map[string]*model.Page{}
	for i := range p.Pages {
		pg := &p.Pages[i]
		if pg.ID == "" {
			return fmt.Errorf("第 %d 个页面缺少 ID", i+1)
		}
		if _, dup := pages[pg.ID]; dup {
			return fmt.Errorf("页面 ID 重复: %q", pg.ID)
		}
		pages[pg.ID] = pg
	}
	if _, ok := pages[p.StartPage]; !ok {
		return fmt.Errorf("起始页面 %q 不存在", p.StartPage)
	}
	vars := map[string]model.VarType{}
	for _, v := range p.Variables {
		if v.Name == "" {
			return fmt.Errorf("存在未命名变量")
		}
		if _, dup := vars[v.Name]; dup {
			return fmt.Errorf("变量名重复: %q", v.Name)
		}
		if v.Type != model.Int && v.Type != model.Bool {
			return fmt.Errorf("变量 %q 类型只能是 int 或 bool", v.Name)
		}
		if v.Default.Type != v.Type {
			return fmt.Errorf("变量 %q 默认值类型不匹配", v.Name)
		}
		vars[v.Name] = v.Type
	}
	for _, pg := range p.Pages {
		buttons := map[string]bool{}
		for _, b := range pg.Buttons {
			if b.ID == "" {
				return fmt.Errorf("页面 %q 存在缺少 ID 的按钮", pg.ID)
			}
			if buttons[b.ID] {
				return fmt.Errorf("页面 %q 内按钮 ID 重复: %q", pg.ID, b.ID)
			}
			buttons[b.ID] = true
			if len(b.Actions) == 0 {
				return fmt.Errorf("按钮 %q/%q 至少需要一个动作", pg.ID, b.ID)
			}
			for ai, a := range b.Actions {
				switch a.Kind {
				case model.ActionSet:
					t, ok := vars[a.Var]
					if !ok {
						return fmt.Errorf("按钮 %q/%q 第 %d 个动作引用未知变量 %q", pg.ID, b.ID, ai+1, a.Var)
					}
					v, err := eval.Eval(a.Expr, defaultVars(p.Variables))
					if err != nil {
						return fmt.Errorf("按钮 %q/%q 第 %d 个动作表达式错误: %w", pg.ID, b.ID, ai+1, err)
					}
					if v.Type != t {
						return fmt.Errorf("按钮 %q/%q 第 %d 个动作: 表达式为 %s，变量 %q 为 %s", pg.ID, b.ID, ai+1, v.Type, a.Var, t)
					}
				case model.ActionJump:
					if _, ok := pages[a.Target]; !ok {
						return fmt.Errorf("按钮 %q/%q 第 %d 个动作跳转到不存在的页面 %q", pg.ID, b.ID, ai+1, a.Target)
					}
					if a.Guard != "" {
						v, err := eval.Eval(a.Guard, defaultVars(p.Variables))
						if err != nil {
							return fmt.Errorf("按钮 %q/%q 第 %d 个动作条件错误: %w", pg.ID, b.ID, ai+1, err)
						}
						if v.Type != model.Bool {
							return fmt.Errorf("按钮 %q/%q 第 %d 个动作条件必须为布尔表达式", pg.ID, b.ID, ai+1)
						}
					}
				case model.ActionRequest:
					if a.Request == "" {
						return fmt.Errorf("按钮 %q/%q 第 %d 个动作缺少模拟请求类型", pg.ID, b.ID, ai+1)
					}
				default:
					return fmt.Errorf("按钮 %q/%q 第 %d 个动作类型非法: %q（仅允许 set/jump/request）", pg.ID, b.ID, ai+1, a.Kind)
				}
			}
		}
	}
	return nil
}

func defaultVars(decls []model.Variable) map[string]model.Value {
	out := make(map[string]model.Value, len(decls))
	for _, d := range decls {
		out[d.Name] = d.Default
	}
	return out
}

// SavePrototype validates then persists a prototype.
func (e *Engine) SavePrototype(p *model.Prototype) error {
	if err := e.ValidatePrototype(p); err != nil {
		return err
	}
	return e.store.PutPrototype(p)
}

func (e *Engine) ListPrototypes() []*model.Prototype { return e.store.ListPrototypes() }

func (e *Engine) GetPrototype(id string) (*model.Prototype, error) { return e.store.GetPrototype(id) }

// ---------- playback ----------

// StartSession creates a playback at the prototype's start page with default
// variable values.
func (e *Engine) StartSession(prototypeID string) (*model.Session, error) {
	p, err := e.store.GetPrototype(prototypeID)
	if err != nil {
		return nil, err
	}
	sess := &model.Session{
		ID:          newID("sess_"),
		PrototypeID: prototypeID,
		Nodes:       map[string]*model.Node{},
		CreatedAt:   nowISO(),
	}
	root := &model.Node{
		ID:         newID("node_"),
		Depth:      0,
		PageID:     p.StartPage,
		Vars:       defaultVars(p.Variables),
		RequestIDs: []string{},
		Children:   []string{},
		CreatedAt:  nowISO(),
	}
	sess.RootID = root.ID
	sess.CurrentID = root.ID
	sess.Nodes[root.ID] = root
	if err := e.store.PutSession(sess); err != nil {
		return nil, err
	}
	return sess, nil
}

// findButton locates a button on a page.
func findButton(p *model.Prototype, pageID, buttonID string) (*model.Page, *model.Button, error) {
	for i := range p.Pages {
		pg := &p.Pages[i]
		if pg.ID != pageID {
			continue
		}
		for j := range pg.Buttons {
			if pg.Buttons[j].ID == buttonID {
				return pg, &pg.Buttons[j], nil
			}
		}
		return nil, nil, fmt.Errorf("页面 %q 上没有按钮 %q", pageID, buttonID)
	}
	return nil, nil, fmt.Errorf("当前页面 %q 不存在于原型中", pageID)
}

// PressButton executes one button from the session's current node.
//
// Semantics:
//   - guards are evaluated against the working variables immediately BEFORE
//     the jump action (so a guard never sees an effect of its own action);
//   - set actions within the button run in declared order, each seeing the
//     previous assignments;
//   - request actions append records with freshly generated unique IDs;
//   - a new immutable node is appended as a child of the current node, and
//     becomes the current node. Rewound/abandoned branches are never mutated.
func (e *Engine) PressButton(sessionID, buttonID string) (*StepResult, error) {
	sess, err := e.store.GetSession(sessionID)
	if err != nil {
		return nil, err
	}
	p, err := e.store.GetPrototype(sess.PrototypeID)
	if err != nil {
		return nil, err
	}
	cur, ok := sess.Nodes[sess.CurrentID]
	if !ok {
		return nil, fmt.Errorf("播放内部错误: 当前节点 %q 丢失", sess.CurrentID)
	}
	_, btn, err := findButton(p, cur.PageID, buttonID)
	if err != nil {
		return nil, err
	}

	// Copy-on-write snapshot: the new branch starts from exactly the viewed
	// node's variables. Nothing from sibling/abandoned branches can enter.
	working := make(map[string]model.Value, len(cur.Vars))
	for k, v := range cur.Vars {
		working[k] = v
	}
	nextPage := cur.PageID
	fired := make([]*model.RequestRecord, 0)
	var firedIDs []string

	for i, a := range btn.Actions {
		switch a.Kind {
		case model.ActionSet:
			// Evaluate against the working map as it stands right now, so
			// earlier assignments in this same step are visible.
			v, err := eval.Eval(a.Expr, working)
			if err != nil {
				return nil, fmt.Errorf("第 %d 个赋值动作执行失败: %w", i+1, err)
			}
			decl, ok := findVar(p, a.Var)
			if !ok {
				return nil, fmt.Errorf("变量 %q 不存在", a.Var)
			}
			if v.Type != decl.Type {
				return nil, fmt.Errorf("变量 %q 是 %s，不能赋 %s 值", a.Var, decl.Type, v.Type)
			}
			working[a.Var] = v
		case model.ActionJump:
			// Guard uses the variables BEFORE this action (jumps do not
			// mutate variables, so "before the action" = current working map).
			take := true
			if a.Guard != "" {
				ok, err := eval.EvalBool(a.Guard, working)
				if err != nil {
					return nil, fmt.Errorf("第 %d 个跳转条件求值失败: %w", i+1, err)
				}
				take = ok
			}
			if take {
				nextPage = a.Target
				// A taken jump is terminal for this button, like a goto:
				// later actions cannot override the destination. A jump whose
				// guard is false simply falls through to the next action.
				goto done
			}
		case model.ActionRequest:
			rec := &model.RequestRecord{
				ID:        newID("req_"),
				Type:      a.Request,
				SessionID: sessionID,
				FiredAt:   nowISO(),
				Confirmed: false, // unconfirmed by definition until explicitly confirmed
			}
			if err := e.store.PutRequest(rec); err != nil {
				return nil, err
			}
			fired = append(fired, rec)
			firedIDs = append(firedIDs, rec.ID)
		}
	}
done:

	node := &model.Node{
		ID:          newID("node_"),
		ParentID:    cur.ID,
		Depth:       cur.Depth + 1,
		PageID:      nextPage,
		Vars:        working,
		ButtonID:    btn.ID,
		ButtonLabel: btn.Label,
		RequestIDs:  firedIDs,
		Children:    []string{},
		CreatedAt:   nowISO(),
	}
	if node.RequestIDs == nil {
		node.RequestIDs = []string{}
	}
	sess.Nodes[node.ID] = node
	cur.Children = append(cur.Children, node.ID)
	sess.CurrentID = node.ID
	if err := e.store.PutSession(sess); err != nil {
		return nil, err
	}
	return &StepResult{Node: node, PageID: nextPage, Requests: fired}, nil
}

func findVar(p *model.Prototype, name string) (model.Variable, bool) {
	for _, v := range p.Variables {
		if v.Name == name {
			return v, true
		}
	}
	return model.Variable{}, false
}

// Rewind moves the viewing pointer to any existing node. It creates no nodes
// and emits no requests: replaying past steps only rebuilds the view from
// stored snapshots.
func (e *Engine) Rewind(sessionID, nodeID string) (*model.Session, error) {
	sess, err := e.store.GetSession(sessionID)
	if err != nil {
		return nil, err
	}
	if _, ok := sess.Nodes[nodeID]; !ok {
		return nil, fmt.Errorf("%w: 节点 %q", store.ErrNotFound, nodeID)
	}
	sess.CurrentID = nodeID
	if err := e.store.PutSession(sess); err != nil {
		return nil, err
	}
	return sess, nil
}

// View assembles everything needed to render one session at its current node.
func (e *Engine) View(sessionID string) (*SessionView, error) {
	sess, err := e.store.GetSession(sessionID)
	if err != nil {
		return nil, err
	}
	p, err := e.store.GetPrototype(sess.PrototypeID)
	if err != nil {
		return nil, err
	}
	cur, ok := sess.Nodes[sess.CurrentID]
	if !ok {
		return nil, fmt.Errorf("播放内部错误: 当前节点丢失")
	}
	var page *model.Page
	for i := range p.Pages {
		if p.Pages[i].ID == cur.PageID {
			page = &p.Pages[i]
			break
		}
	}
	active := map[string]bool{}
	for _, id := range sess.ActivePath() {
		active[id] = true
	}
	tree := e.buildTree(sess, active)
	reqs := e.requestsOfSession(sess)
	return &SessionView{
		Session:   sess,
		Prototype: p,
		Page:      page,
		Vars:      cur.Vars,
		Tree:      tree,
		Requests:  reqs,
	}, nil
}

func (e *Engine) buildTree(sess *model.Session, active map[string]bool) []NodeView {
	var out []NodeView
	walk := []string{sess.RootID}
	for len(walk) > 0 {
		id := walk[0]
		walk = walk[1:]
		n := sess.Nodes[id]
		out = append(out, NodeView{
			ID:          n.ID,
			ParentID:    n.ParentID,
			Depth:       n.Depth,
			PageID:      n.PageID,
			ButtonLabel: n.ButtonLabel,
			Current:     id == sess.CurrentID,
			OnActive:    active[id],
			HasChildren: len(n.Children) > 0,
			CreatedAt:   n.CreatedAt,
		})
		walk = append(walk, n.Children...)
	}
	return out
}

// requestsOfSession returns collector records belonging to a session, with
// unconfirmed ones first so the UI can show them in a separate section.
func (e *Engine) requestsOfSession(sess *model.Session) []*model.RequestRecord {
	all := e.store.ListRequests()
	out := make([]*model.RequestRecord, 0)
	for _, r := range all {
		if r.SessionID == sess.ID {
			out = append(out, r)
		}
	}
	sort.SliceStable(out, func(i, j int) bool {
		if out[i].Confirmed != out[j].Confirmed {
			return !out[i].Confirmed
		}
		return out[i].FiredAt < out[j].FiredAt
	})
	return out
}

// ---------- request collector ----------

func (e *Engine) ListRequests() []*model.RequestRecord {
	all := e.store.ListRequests()
	sort.SliceStable(all, func(i, j int) bool {
		if all[i].Confirmed != all[j].Confirmed {
			return !all[i].Confirmed
		}
		return all[i].FiredAt < all[j].FiredAt
	})
	return all
}

// PendingRequests returns only unconfirmed records. They are always presented
// separately and can never be reported as completed.
func (e *Engine) PendingRequests() []*model.RequestRecord {
	out := make([]*model.RequestRecord, 0)
	for _, r := range e.ListRequests() {
		if !r.Confirmed {
			out = append(out, r)
		}
	}
	return out
}

func (e *Engine) ConfirmRequest(id string) (*model.RequestRecord, error) {
	return e.store.ConfirmRequest(id, nowISO())
}

func (e *Engine) ListSessions() []*model.Session { return e.store.ListSessions() }
