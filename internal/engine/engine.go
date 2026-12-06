// Package engine implements the deterministic playback semantics:
//
//   - A step is one button activation.
//   - Every conditional jump is evaluated against the variable snapshot
//     captured BEFORE the step's actions run.
//   - The button's set actions then execute in declaration order, each later
//     expression observing the result of earlier assignments.
//   - Request actions append collector records with fresh unique IDs.
//   - Steps form an append-only tree; continuing from a step that already has
//     children forks a new branch, so old branch futures stay untouched.
package engine

import (
	"fmt"
	"sort"
	"strings"
	"time"

	"flowprototype/internal/expr"
	"flowprototype/internal/model"
)

// ValidationError marks a client-caused problem (bad request body).
type ValidationError struct{ Msg string }

func (e *ValidationError) Error() string { return e.Msg }

// NotFoundError marks a missing session/step/request.
type NotFoundError struct{ Msg string }

func (e *NotFoundError) Error() string { return e.Msg }

// IDGenerator creates unique identifiers.
type IDGenerator func(prefix string) string

// Clock returns the current time (overridable in tests).
type Clock func() time.Time

// PlayInput describes one button activation.
type PlayInput struct {
	Session    *model.Session
	ButtonID   string
	FromStepID string // empty => current head of the active branch
	Nonce      string
	Now        Clock
	NewID      IDGenerator
}

// PlayOutcome is the result of an activation.
type PlayOutcome struct {
	Step            *model.Step
	CreatedRequests []*model.DeviceRequest
	BranchID        string
	Duplicate       bool
}

// InitialVars builds the root variable map from a flow definition.
func InitialVars(f *model.Flow) map[string]any {
	vars := make(map[string]any, len(f.Variables))
	for _, v := range f.Variables {
		vars[v.ID] = normalizeInitial(v)
	}
	return vars
}

func normalizeInitial(v model.Variable) any {
	switch v.Type {
	case model.VarInt:
		switch n := v.Initial.(type) {
		case int64:
			return n
		case int:
			return int64(n)
		case float64:
			return int64(n)
		default:
			return int64(0)
		}
	case model.VarBool:
		b, ok := v.Initial.(bool)
		if !ok {
			return false
		}
		return b
	}
	return nil
}

// FindStep locates a step by id.
func FindStep(s *model.Session, id string) (*model.Step, bool) {
	for _, st := range s.Steps {
		if st.ID == id {
			return st, true
		}
	}
	return nil, false
}

// ActiveHead returns the last step of the session's active branch.
func ActiveHead(s *model.Session) *model.Step {
	var head *model.Step
	for _, st := range s.Steps {
		if st.BranchID == s.ActiveBranchID {
			if head == nil || st.Seq > head.Seq {
				head = st
			}
		}
	}
	return head
}

// BuildPlay executes the step semantics and builds the new step plus any
// request records. It does not mutate the session; the store appends the
// returned values atomically.
func BuildPlay(in PlayInput) (*PlayOutcome, error) {
	s := in.Session
	if s == nil {
		return nil, &ValidationError{Msg: "会话不存在"}
	}
	now := in.Now
	if now == nil {
		now = time.Now
	}
	newID := in.NewID
	if newID == nil {
		newID = DefaultID
	}

	// Idempotency: a repeated nonce returns the already-created step.
	if strings.TrimSpace(in.Nonce) != "" {
		for _, st := range s.Steps {
			if st.Nonce == in.Nonce {
				reqs := requestsForStep(s, st.ID)
				return &PlayOutcome{Step: st, CreatedRequests: reqs, BranchID: st.BranchID, Duplicate: true}, nil
			}
		}
	}

	// Resolve the parent step the operator is continuing from.
	var parent *model.Step
	if strings.TrimSpace(in.FromStepID) != "" {
		p, ok := FindStep(s, in.FromStepID)
		if !ok {
			return nil, &NotFoundError{Msg: "要继续的历史步骤不存在：" + in.FromStepID}
		}
		parent = p
	} else {
		h := ActiveHead(s)
		if h == nil {
			return nil, &ValidationError{Msg: "会话没有可播放的起点"}
		}
		parent = h
	}

	page, ok := FindPage(&s.Flow, parent.PageAfterID)
	if !ok {
		return nil, &ValidationError{Msg: "快照中找不到当前页面 " + parent.PageAfterID}
	}
	var button *model.Button
	for i := range page.Buttons {
		if page.Buttons[i].ID == in.ButtonID {
			button = &page.Buttons[i]
			break
		}
	}
	if button == nil {
		return nil, &ValidationError{Msg: fmt.Sprintf("页面 %s 上没有按钮 %s", page.ID, in.ButtonID)}
	}

	// Step-entry snapshot: every condition decision uses THIS map.
	before := cloneVars(parent.VarsAfter)
	if before == nil {
		before = InitialVars(&s.Flow)
	}
	condEnv := expr.Env(cloneVars(before))

	// 1) Resolve navigation from goto actions in declaration order,
	//    evaluating every condition against the pre-step snapshot.
	traces := make([]model.CondTrace, 0)
	targetPage := parent.PageAfterID
	matchedIndex := -1
	for ai := range button.Actions {
		a := &button.Actions[ai]
		if a.Kind != model.ActionGoto {
			continue
		}
		res, err := expr.EvalBool(a.Condition, condEnv)
		if err != nil {
			return nil, &ValidationError{Msg: fmt.Sprintf("按钮 %s 的条件 %q 求值失败：%v", button.Label, a.Condition, err)}
		}
		tr := model.CondTrace{
			ActionID: a.ID,
			Expr:     a.Condition,
			Snapshot: cloneVars(before),
			Result:   res,
		}
		if matchedIndex == -1 && res {
			tr.Matched = true
			targetPage = a.PageID
			matchedIndex = ai
		}
		traces = append(traces, tr)
	}
	if _, ok := FindPage(&s.Flow, targetPage); !ok {
		return nil, &ValidationError{Msg: "条件跳转目标页面不存在：" + targetPage}
	}

	// 2) Execute assignments in declaration order against the working state.
	working := cloneVars(before)
	assigns := make([]model.AssignTrace, 0)
	var reqs []*model.DeviceRequest
	reqTraces := make([]model.RequestTrace, 0)
	reqIDs := make([]string, 0)

	stepID := newID("st")
	createdAt := now().UTC().Format(model.TimestampLayout)

	for ai := range button.Actions {
		a := &button.Actions[ai]
		switch a.Kind {
		case model.ActionSet:
			vdef := findVariable(&s.Flow, a.VarID)
			if vdef == nil {
				return nil, &ValidationError{Msg: "赋值目标变量不存在：" + a.VarID}
			}
			var newVal any
			if strings.TrimSpace(a.Expr) != "" {
				if vdef.Type == model.VarInt {
					n, err := expr.EvalInt(a.Expr, expr.Env(working))
					if err != nil {
						return nil, &ValidationError{Msg: fmt.Sprintf("赋值表达式 %q 求值失败：%v", a.Expr, err)}
					}
					newVal = n
				} else {
					v, err := expr.EvalAny(a.Expr, expr.Env(working))
					if err != nil {
						return nil, &ValidationError{Msg: fmt.Sprintf("赋值表达式 %q 求值失败：%v", a.Expr, err)}
					}
					b, ok := v.(bool)
					if !ok {
						return nil, &ValidationError{Msg: "布尔变量的赋值表达式必须为布尔值"}
					}
					newVal = b
				}
			} else {
				nv, err := literalValue(a.Value, vdef.Type)
				if err != nil {
					return nil, &ValidationError{Msg: fmt.Sprintf("动作 %s 的赋值无效：%v", a.ID, err)}
				}
				newVal = nv
			}
			beforeVal := working[a.VarID]
			working[a.VarID] = newVal
			assigns = append(assigns, model.AssignTrace{
				ActionID:   a.ID,
				VarID:      a.VarID,
				VarName:    vdef.Name,
				Expression: strings.TrimSpace(a.Expr),
				Before:     beforeVal,
				After:      newVal,
			})

		case model.ActionRequest:
			rid := newID("req")
			r := &model.DeviceRequest{
				ID:        rid,
				SessionID: s.ID,
				StepID:    stepID,
				BranchID:  "", // filled after branch resolution below
				ActionID:  a.ID,
				Command:   a.Command,
				Detail:    a.Detail,
				Params:    cloneParams(a.Params),
				Status:    model.ReqPending,
				CreatedAt: createdAt,
			}
			reqs = append(reqs, r)
			reqTraces = append(reqTraces, model.RequestTrace{ActionID: a.ID, RequestID: rid, Command: a.Command})
			reqIDs = append(reqIDs, rid)
		case model.ActionGoto:
			// Navigation already resolved from the pre-step snapshot.
		}
	}

	// 3) Branch resolution: extending a leaf keeps the branch; continuing
	//    from a step that already has children forks a new branch.
	branchID := parent.BranchID
	hasChildren := false
	for _, st := range s.Steps {
		if st.ParentID == parent.ID {
			hasChildren = true
			break
		}
	}
	if hasChildren {
		branchID = newID("br")
	}
	for _, r := range reqs {
		r.BranchID = branchID
	}

	step := &model.Step{
		ID:           stepID,
		Seq:          len(s.Steps) + 1,
		Kind:         "action",
		ParentID:     parent.ID,
		BranchID:     branchID,
		Nonce:        strings.TrimSpace(in.Nonce),
		ButtonID:     button.ID,
		ButtonLabel:  button.Label,
		PageBeforeID: parent.PageAfterID,
		PageAfterID:  targetPage,
		VarsBefore:   before,
		VarsAfter:    working,
		Conditions:   traces,
		Assignments:  assigns,
		Requests:     reqTraces,
		RequestIDs:   reqIDs,
		CreatedAt:    createdAt,
	}

	return &PlayOutcome{Step: step, CreatedRequests: reqs, BranchID: branchID, Duplicate: false}, nil
}

func requestsForStep(s *model.Session, stepID string) []*model.DeviceRequest {
	// The store owns the request slice; when replaying a nonce we only have
	// request ids on the step, so the store enriches the outcome. Returning
	// nil here is acceptable; the store fills created requests by id.
	_ = s
	_ = stepID
	return nil
}

// DefaultID is the production identifier generator.
func DefaultID(prefix string) string {
	return NewID(prefix, time.Now())
}

// NewID builds a unique-ish id from prefix, millisecond timestamp and random
// bytes.
func NewID(prefix string, t time.Time) string {
	return fmt.Sprintf("%s_%d_%s", prefix, t.UnixMilli(), randToken(5))
}

func randToken(n int) string {
	const alphabet = "0123456789abcdefghijklmnopqrstuvwxyz"
	b := make([]byte, n)
	if _, err := readRandom(b); err != nil {
		// Fallback keeps ids unique enough even if the random source fails.
		for i := range b {
			b[i] = byte(time.Now().UnixNano() >> uint(i%8))
		}
	}
	out := make([]byte, n)
	for i, x := range b {
		out[i] = alphabet[int(x)%len(alphabet)]
	}
	return string(out)
}

func cloneVars(in map[string]any) map[string]any {
	if in == nil {
		return nil
	}
	out := make(map[string]any, len(in))
	for k, v := range in {
		out[k] = cloneValue(v)
	}
	return out
}

func cloneParams(in map[string]any) map[string]any {
	if len(in) == 0 {
		return nil
	}
	out := make(map[string]any, len(in))
	for k, v := range in {
		out[k] = cloneValue(v)
	}
	return out
}

func cloneValue(v any) any {
	switch x := v.(type) {
	case map[string]any:
		return cloneParams(x)
	case []any:
		out := make([]any, len(x))
		for i, e := range x {
			out[i] = cloneValue(e)
		}
		return out
	default:
		return v
	}
}

func FindPage(f *model.Flow, id string) (*model.Page, bool) {
	for i := range f.Pages {
		if f.Pages[i].ID == id {
			return &f.Pages[i], true
		}
	}
	return nil, false
}

func findVariable(f *model.Flow, id string) *model.Variable {
	for i := range f.Variables {
		if f.Variables[i].ID == id {
			return &f.Variables[i]
		}
	}
	return nil
}

func literalValue(v any, t model.VarType) (any, error) {
	switch t {
	case model.VarInt:
		switch n := v.(type) {
		case int64:
			return n, nil
		case int:
			return int64(n), nil
		case float64:
			return int64(n), nil
		case nil:
			return int64(0), nil
		default:
			return nil, fmt.Errorf("需要整数")
		}
	case model.VarBool:
		b, ok := v.(bool)
		if !ok {
			return nil, fmt.Errorf("需要布尔值")
		}
		return b, nil
	}
	return nil, fmt.Errorf("未知变量类型")
}

// BuildBranches derives the branch list from the append-only step tree.
// The main branch is the chain containing the root step. Every later fork
// (a step whose parent already has a child at append time) gets its own
// branch id stored on its steps.
func BuildBranches(s *model.Session) []model.BranchInfo {
	if len(s.Steps) == 0 {
		return nil
	}
	byBranch := map[string][]*model.Step{}
	for _, st := range s.Steps {
		byBranch[st.BranchID] = append(byBranch[st.BranchID], st)
	}
	// Deterministic order: by first occurrence seq.
	ids := make([]string, 0, len(byBranch))
	firstSeq := map[string]int{}
	createdAt := map[string]string{}
	for _, st := range s.Steps {
		if _, ok := byBranch[st.BranchID]; !ok {
			continue
		}
		if _, seen := firstSeq[st.BranchID]; !seen {
			firstSeq[st.BranchID] = st.Seq
			createdAt[st.BranchID] = st.CreatedAt
			ids = append(ids, st.BranchID)
		}
	}
	sort.Slice(ids, func(i, j int) bool { return firstSeq[ids[i]] < firstSeq[ids[j]] })

	out := make([]model.BranchInfo, 0, len(ids))
	forkNo := 0
	for _, bid := range ids {
		steps := byBranch[bid]
		head := steps[0]
		for _, st := range steps {
			if st.Seq > head.Seq {
				head = st
			}
		}
		info := model.BranchInfo{
			ID:         bid,
			HeadStepID: head.ID,
			FirstSeq:   firstSeq[bid],
			StepCount:  len(steps),
			CreatedAt:  createdAt[bid],
		}
		if bid == "main" {
			info.Label = "主线"
			info.IsMain = true
		} else {
			forkNo++
			// Origin is the parent of the first step of this branch.
			if first := steps[0]; first.ParentID != "" {
				info.OriginStepID = first.ParentID
			}
			info.Label = fmt.Sprintf("分支 %d", forkNo)
		}
		out = append(out, info)
	}
	return out
}

// FormatValue renders a variable value for text interpolation.
func FormatValue(v any) string {
	switch x := v.(type) {
	case nil:
		return ""
	case bool:
		if x {
			return "true"
		}
		return "false"
	case int64:
		return fmt.Sprintf("%d", x)
	case int:
		return fmt.Sprintf("%d", x)
	case float64:
		return fmt.Sprintf("%d", int64(x))
	default:
		return fmt.Sprintf("%v", x)
	}
}

// RenderBody substitutes {{variableId}} placeholders with snapshot values.
func RenderBody(body string, vars map[string]any) string {
	var b strings.Builder
	i := 0
	for i < len(body) {
		if strings.HasPrefix(body[i:], "{{") {
			end := strings.Index(body[i+2:], "}}")
			if end >= 0 {
				key := strings.TrimSpace(body[i+2 : i+2+end])
				if v, ok := vars[key]; ok {
					b.WriteString(FormatValue(v))
					i = i + 2 + end + 2
					continue
				}
			}
		}
		b.WriteByte(body[i])
		i++
	}
	return b.String()
}
