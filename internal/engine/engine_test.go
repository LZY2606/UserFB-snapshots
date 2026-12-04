package engine

import (
	"path/filepath"
	"testing"

	"protocast/internal/model"
	"protocast/internal/store"
)

func newTestEngine(t *testing.T) *Engine {
	t.Helper()
	st, err := store.Open(filepath.Join(t.TempDir(), "data"))
	if err != nil {
		t.Fatalf("open store: %v", err)
	}
	return New(st)
}

// counterProto mirrors materials/cases.json "normal": two ordered increments
// x=x+1, x=x+1 and a guard x==0 which must be evaluated against the
// variables immediately before the guarded jump.
func counterProto() *model.Prototype {
	return &model.Prototype{
		ID:        "counter",
		Name:      "counter",
		StartPage: "p0",
		Variables: []model.Variable{
			{Name: "x", Type: model.Int, Default: model.IntValue(0)},
			{Name: "went_guard", Type: model.Bool, Default: model.BoolValue(false)},
		},
		Pages: []model.Page{
			{
				ID: "p0",
				Buttons: []model.Button{{
					ID:    "go",
					Label: "go",
					Actions: []model.Action{
						{Kind: model.ActionSet, Var: "x", Expr: "x+1"},
						{Kind: model.ActionSet, Var: "x", Expr: "x+1"},
						{Kind: model.ActionJump, Target: "guarded", Guard: "x==0"},
						{Kind: model.ActionJump, Target: "fallback"},
					},
				}},
			},
			{ID: "guarded"},
			{ID: "fallback"},
		},
	}
}

func TestNormal_OrderedAssignmentsAndGuardBeforeAction(t *testing.T) {
	eng := newTestEngine(t)
	if err := eng.SavePrototype(counterProto()); err != nil {
		t.Fatalf("save: %v", err)
	}
	sess, err := eng.StartSession("counter")
	if err != nil {
		t.Fatalf("start: %v", err)
	}
	root := eng.mustView(t, sess.ID)
	if got := root.Vars["x"].Int; got != 0 {
		t.Fatalf("初始 x = %d, 期望 0", got)
	}

	res, err := eng.PressButton(sess.ID, "go")
	if err != nil {
		t.Fatalf("press: %v", err)
	}
	// Two ordered assignments: x ends at 2.
	if got := res.Node.Vars["x"].Int; got != 2 {
		t.Fatalf("执行后 x = %d, 期望 2", got)
	}
	// Guard x==0 was false at evaluation time (x already 2 before the jump),
	// so the guarded jump must not be taken.
	if res.PageID != "fallback" {
		t.Fatalf("落地页面 = %q, 期望 fallback（条件 x==0 在动作前为假）", res.PageID)
	}

	// False guards fall through: after an increment the guard x==0 is false,
	// so later actions (another assignment, then an unconditional jump) still
	// run. This also fixes evaluation to the variables before the jump.
	p := counterProto()
	p.Pages[0].Buttons[0].Actions = []model.Action{
		{Kind: model.ActionSet, Var: "x", Expr: "x+1"},
		{Kind: model.ActionJump, Target: "guarded", Guard: "x==0"},
		{Kind: model.ActionSet, Var: "x", Expr: "x+1"},
		{Kind: model.ActionJump, Target: "fallback"},
	}
	p.ID = "counter2"
	if err := eng.SavePrototype(p); err != nil {
		t.Fatalf("save2: %v", err)
	}
	sess2, _ := eng.StartSession("counter2")
	res2, err := eng.PressButton(sess2.ID, "go")
	if err != nil {
		t.Fatalf("press2: %v", err)
	}
	if res2.PageID != "fallback" {
		t.Fatalf("条件为假应跳过该跳转并执行后续动作，实际页面 %q", res2.PageID)
	}
	if res2.Node.Vars["x"].Int != 2 {
		t.Fatalf("假条件之后的赋值仍应执行，x = %d, 期望 2", res2.Node.Vars["x"].Int)
	}

	// A taken jump is terminal (goto semantics): actions after it never run.
	p2 := counterProto()
	p2.Pages[0].Buttons[0].Actions = []model.Action{
		{Kind: model.ActionJump, Target: "guarded", Guard: "x==0"},
		{Kind: model.ActionSet, Var: "x", Expr: "99"},
	}
	p2.ID = "counter3"
	if err := eng.SavePrototype(p2); err != nil {
		t.Fatalf("save3: %v", err)
	}
	sess3, _ := eng.StartSession("counter3")
	res3, err := eng.PressButton(sess3.ID, "go")
	if err != nil {
		t.Fatalf("press3: %v", err)
	}
	if res3.PageID != "guarded" {
		t.Fatalf("条件为真应命中跳转，实际页面 %q", res3.PageID)
	}
	if res3.Node.Vars["x"].Int != 0 {
		t.Fatalf("命中跳转后其后续动作不得执行，x = %d, 期望 0", res3.Node.Vars["x"].Int)
	}
}

func (e *Engine) mustView(t *testing.T, id string) *SessionView {
	t.Helper()
	v, err := e.View(id)
	if err != nil {
		t.Fatalf("view: %v", err)
	}
	return v
}

func TestRequestsHaveUniqueIDsAndPersist(t *testing.T) {
	eng := newTestEngine(t)
	p := requestProto()
	if err := eng.SavePrototype(p); err != nil {
		t.Fatalf("save: %v", err)
	}
	sess, _ := eng.StartSession("req")
	r1, err := eng.PressButton(sess.ID, "send")
	if err != nil {
		t.Fatalf("press: %v", err)
	}
	if len(r1.Requests) != 1 || r1.Requests[0].Confirmed {
		t.Fatalf("新请求应未确认，得到 %+v", r1.Requests)
	}
	r2, _ := eng.PressButton(sess.ID, "send")
	if r1.Requests[0].ID == r2.Requests[0].ID {
		t.Fatal("两次请求 ID 必须不同且唯一")
	}
	if len(eng.ListRequests()) != 2 {
		t.Fatalf("收集器应有 2 条记录，实际 %d", len(eng.ListRequests()))
	}
	// Pending list is separate and never masquerades as completed.
	if len(eng.PendingRequests()) != 2 {
		t.Fatalf("未确认应有 2 条，实际 %d", len(eng.PendingRequests()))
	}
	if _, err := eng.ConfirmRequest(r1.Requests[0].ID); err != nil {
		t.Fatalf("confirm: %v", err)
	}
	if len(eng.PendingRequests()) != 1 {
		t.Fatalf("确认后未确认应剩 1 条，实际 %d", len(eng.PendingRequests()))
	}
	for _, rec := range eng.PendingRequests() {
		if rec.Confirmed {
			t.Fatal("未确认列表混入了已确认记录")
		}
	}
}

func requestProto() *model.Prototype {
	return &model.Prototype{
		ID:        "req",
		Name:      "req",
		StartPage: "p",
		Variables: []model.Variable{{Name: "n", Type: model.Int, Default: model.IntValue(0)}},
		Pages: []model.Page{{
			ID: "p",
			Buttons: []model.Button{{
				ID:    "send",
				Label: "send",
				Actions: []model.Action{
					{Kind: model.ActionRequest, Request: "device.ping"},
					{Kind: model.ActionSet, Var: "n", Expr: "n+1"},
				},
			}},
		}},
	}
}

// TestCounterexample_RewindAndReplayDoNotRefire mirrors cases.json
// "counterexample": after send+confirm, rewind then replay only rebuilds
// page/variables; the collector still holds the single request.
func TestCounterexample_RewindAndReplayDoNotRefire(t *testing.T) {
	eng := newTestEngine(t)
	if err := eng.SavePrototype(requestProto()); err != nil {
		t.Fatalf("save: %v", err)
	}
	sess, _ := eng.StartSession("req")
	step, err := eng.PressButton(sess.ID, "send")
	if err != nil {
		t.Fatalf("press: %v", err)
	}
	id1 := step.Requests[0].ID
	if _, err := eng.ConfirmRequest(id1); err != nil {
		t.Fatalf("confirm: %v", err)
	}

	// Rewind to the root: only the viewing pointer moves.
	rootID := sess.RootID
	if _, err := eng.Rewind(sess.ID, rootID); err != nil {
		t.Fatalf("rewind: %v", err)
	}
	view := eng.mustView(t, sess.ID)
	if view.Session.CurrentID != rootID {
		t.Fatal("回退后当前节点应为根")
	}
	if view.Vars["n"].Int != 0 {
		t.Fatalf("回退后变量快照应为当时的 n=0，实际 %d", view.Vars["n"].Int)
	}
	// Reopening the same playback again must not duplicate anything.
	_ = eng.mustView(t, sess.ID)
	recs := eng.ListRequests()
	if len(recs) != 1 || recs[0].ID != id1 {
		t.Fatalf("回退/重开后收集器应仍只有一次 %s，实际 %v", id1, recs)
	}
	if !recs[0].Confirmed {
		t.Fatal("已确认状态在回退后必须保留")
	}
}

// TestRecovery_BranchFromPast mirrors cases.json "recovery": timeline a,b,c,
// rewind to a, then a new event d. The active branch is a->d and the old
// b,c future can never influence the new state.
func TestRecovery_BranchFromPast(t *testing.T) {
	eng := newTestEngine(t)
	p := branchProto()
	if err := eng.SavePrototype(p); err != nil {
		t.Fatalf("save: %v", err)
	}
	sess, _ := eng.StartSession("branch")

	// Build a -> b -> c, each button increments k.
	for _, b := range []string{"ab", "bc", "cagain"} {
		if _, err := eng.PressButton(sess.ID, b); err != nil {
			t.Fatalf("press %s: %v", b, err)
		}
	}
	view := eng.mustView(t, sess.ID)
	nodeA := view.Session.RootID // root is step "a"
	if view.Vars["k"].Int != 3 {
		t.Fatalf("a,b,c 后 k 应为 3，实际 %d", view.Vars["k"].Int)
	}
	if len(view.Tree) != 4 {
		t.Fatalf("树应有 4 个节点，实际 %d", len(view.Tree))
	}

	// Rewind to a and take a different action d.
	if _, err := eng.Rewind(sess.ID, nodeA); err != nil {
		t.Fatalf("rewind: %v", err)
	}
	fork, err := eng.PressButton(sess.ID, "ad")
	if err != nil {
		t.Fatalf("fork press: %v", err)
	}
	// d is a sibling of b under a: it starts from a's snapshot (k=0), so the
	// abandoned b,c future contributes nothing.
	if fork.Node.ParentID != nodeA {
		t.Fatal("新分支必须挂在回退点 a 之下")
	}
	if fork.Node.Vars["k"].Int != 1 {
		t.Fatalf("新分支变量只能来自 a 的快照，k 应为 1，实际 %d", fork.Node.Vars["k"].Int)
	}
	if fork.PageID != "d" {
		t.Fatalf("新分支落地页面应为 d，实际 %s", fork.PageID)
	}

	after := eng.mustView(t, sess.ID)
	// Old nodes still exist for inspection but are off the active path.
	active := map[string]bool{}
	for _, n := range after.Tree {
		if n.OnActive {
			active[n.ID] = true
		}
	}
	if len(active) != 2 {
		t.Fatalf("活动分支应为 a,d 两个节点，实际 %d", len(active))
	}
	offBranch := 0
	for _, n := range after.Tree {
		if !n.OnActive {
			offBranch++
		}
	}
	if offBranch != 3 {
		t.Fatalf("旧分支 b,c 及其路径应保留但不活动，期望 3 个非活动节点，实际 %d", offBranch)
	}
	// Continuing on the new branch still cannot see old-branch increments.
	cont, err := eng.PressButton(sess.ID, "ad")
	if err != nil {
		t.Fatalf("continue: %v", err)
	}
	if cont.Node.Vars["k"].Int != 2 {
		t.Fatalf("新分支继续后 k 应为 2，实际 %d（旧分支状态泄漏）", cont.Node.Vars["k"].Int)
	}
}

func branchProto() *model.Prototype {
	inc := func() []model.Action {
		return []model.Action{{Kind: model.ActionSet, Var: "k", Expr: "k+1"}}
	}
	return &model.Prototype{
		ID:        "branch",
		Name:      "branch",
		StartPage: "a",
		Variables: []model.Variable{{Name: "k", Type: model.Int, Default: model.IntValue(0)}},
		Pages: []model.Page{
			{ID: "a", Buttons: []model.Button{
				{ID: "ab", Label: "to b", Actions: append(inc(), model.Action{Kind: model.ActionJump, Target: "b"})},
				{ID: "ad", Label: "to d", Actions: append(inc(), model.Action{Kind: model.ActionJump, Target: "d"})},
			}},
			{ID: "b", Buttons: []model.Button{
				{ID: "bc", Label: "to c", Actions: append(inc(), model.Action{Kind: model.ActionJump, Target: "c"})},
			}},
			{ID: "c", Buttons: []model.Button{
				{ID: "cagain", Label: "stay c", Actions: inc()},
			}},
			{ID: "d", Buttons: []model.Button{
				{ID: "ad", Label: "inc d", Actions: inc()},
			}},
		},
	}
}

func TestValidationRejectsIllegalActions(t *testing.T) {
	eng := newTestEngine(t)
	cases := []struct {
		name string
		mod  func(*model.Prototype)
	}{
		{"未知动作类型", func(p *model.Prototype) { p.Pages[0].Buttons[0].Actions[0].Kind = "exec" }},
		{"赋值给未知变量", func(p *model.Prototype) { p.Pages[0].Buttons[0].Actions[0].Var = "ghost" }},
		{"类型不匹配赋值", func(p *model.Prototype) { p.Pages[0].Buttons[0].Actions[0].Expr = "true" }},
		{"跳向缺失页面", func(p *model.Prototype) { p.Pages[0].Buttons[0].Actions[2].Target = "nope" }},
		{"非布尔条件", func(p *model.Prototype) { p.Pages[0].Buttons[0].Actions[2].Guard = "x+1" }},
		{"空请求类型", func(p *model.Prototype) {
			p.Pages[0].Buttons[0].Actions = []model.Action{{Kind: model.ActionRequest}}
		}},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			p := counterProto()
			tc.mod(p)
			if err := eng.ValidatePrototype(p); err == nil {
				t.Fatal("期望校验失败，但通过了")
			}
		})
	}
}

func TestSamplePrototypePlaysEndToEnd(t *testing.T) {
	eng := newTestEngine(t)
	if _, err := eng.SeedSample(); err != nil {
		t.Fatalf("seed: %v", err)
	}
	sess, err := eng.StartSession("demo-device-setup")
	if err != nil {
		t.Fatalf("start: %v", err)
	}
	steps := []struct {
		button string
		page   string
	}{
		{"start", "poweron"}, // guarded jump skipped: power==false before the jump
		{"power_on", "connect"},
		{"retry", "connect"},
		{"retry", "connect"},
		{"finish", "done"},
	}
	for _, st := range steps {
		res, err := eng.PressButton(sess.ID, st.button)
		if err != nil {
			t.Fatalf("press %s: %v", st.button, err)
		}
		if res.PageID != st.page {
			t.Fatalf("按 %s 后页面 = %s, 期望 %s", st.button, res.PageID, st.page)
		}
	}
	view := eng.mustView(t, sess.ID)
	if view.Vars["retries"].Int != 2 {
		t.Fatalf("retries = %d, 期望 2", view.Vars["retries"].Int)
	}
	if !view.Vars["power"].Bool || !view.Vars["paired"].Bool {
		t.Fatalf("power/paired 应为 true, 得到 %+v", view.Vars)
	}
	// power_on + 2 retries = 3 simulated requests, all pending until confirmed.
	if len(view.Requests) != 3 {
		t.Fatalf("应收集 3 条请求，实际 %d", len(view.Requests))
	}
	for _, r := range view.Requests {
		if r.Confirmed {
			t.Fatal("新请求默认必须未确认")
		}
	}
}
