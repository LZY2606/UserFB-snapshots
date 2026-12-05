package engine

import (
	"crypto/rand"
	"encoding/hex"
	"fmt"
	"sync"
)

// Parse statuses.
const (
	StatusRunning     = "running"
	StatusAwaitChoice = "await_choice"
	StatusAccepted    = "accepted"
	StatusError       = "error"
)

// Step kinds in the replay log.
const (
	StepStart    = "start"
	StepShift    = "shift"
	StepReduce   = "reduce"
	StepAccept   = "accept"
	StepConflict = "conflict"
	StepError    = "error"
)

// StackEntry is one parser stack slot: a table state and the grammar symbol
// it was entered with ("" for the bottom marker).
type StackEntry struct {
	State  int    `json:"state"`
	Symbol string `json:"symbol"`
	Key    string `json:"stateKey"`
}

// ConflictInfo is the cell the parser stopped at, with all candidates and
// the pair-level classification from the table build.
type ConflictInfo struct {
	StateID    int        `json:"stateId"`
	StateKey   string     `json:"stateKey"`
	StateLabel string     `json:"stateLabel"`
	Terminal   string     `json:"terminal"`
	CellKey    string     `json:"cellKey"`
	Candidates []Action   `json:"candidates"`
	Pairs      []Conflict `json:"pairs"`
}

// Step is one replay record returned to the page.
type Step struct {
	Seq          int          `json:"seq"`
	Kind         string       `json:"kind"`
	Message      string       `json:"message"`
	Action       *Action      `json:"action,omitempty"`
	Candidates   []Action     `json:"candidates,omitempty"`
	ChosenKey    string       `json:"chosenKey,omitempty"`
	Stack        []StackEntry `json:"stack"`
	Remaining    []string     `json:"remaining"`
	Lookahead    string       `json:"lookahead"`
	PopCount     int          `json:"popCount"`
	PushedSymbol string       `json:"pushedSymbol,omitempty"`
	GotoState    int          `json:"gotoState,omitempty"`
}

// SessionView is the full parser snapshot consumed by the native JS page.
type SessionView struct {
	SessionID string        `json:"sessionId"`
	Mode      string        `json:"mode"`
	Status    string        `json:"status"`
	Stack     []StackEntry  `json:"stack"`
	Tokens    []string      `json:"tokens"`
	Pos       int           `json:"pos"`
	Remaining []string      `json:"remaining"`
	Lookahead string        `json:"lookahead"`
	Steps     []Step        `json:"steps"`
	LastStep  *Step         `json:"lastStep,omitempty"`
	Conflict  *ConflictInfo `json:"conflict,omitempty"`
	CanStep   bool          `json:"canStep"`
}

// Session is a server-side parser cursor bound to one immutable BuildResult.
type Session struct {
	mu sync.Mutex

	ID     string
	Mode   string
	BR     *BuildResult
	Table  *Table
	Tokens []string

	Pos   int
	Stack []StackEntry

	Status string
	Await  *ConflictInfo
	Steps  []Step
	seq    int
}

// NewSession creates a parser session for the chosen table ("lr1"|"lalr").
func NewSession(br *BuildResult, mode string, tokens []string) (*Session, error) {
	var tbl *Table
	switch mode {
	case "lr1":
		tbl = br.LR1
	case "lalr", "":
		mode = "lalr"
		tbl = br.LALR
	default:
		return nil, fmt.Errorf("未知解析表模式 %q（支持 lr1 / lalr）", mode)
	}
	if tbl == nil {
		return nil, fmt.Errorf("该表未构造（构建可能不完整）")
	}
	if err := br.G.ValidateTokens(tokens); err != nil {
		return nil, err
	}
	idBytes := make([]byte, 6)
	_, _ = rand.Read(idBytes)
	s := &Session{
		ID:     "ps-" + hex.EncodeToString(idBytes),
		Mode:   mode,
		BR:     br,
		Table:  tbl,
		Tokens: append([]string{}, tokens...),
		Pos:    0,
		Stack:  []StackEntry{{State: 0, Symbol: "", Key: tbl.View.States[0].Key}},
		Status: StatusRunning,
	}
	return s, nil
}

func (s *Session) lookahead() string {
	if s.Pos < len(s.Tokens) {
		return s.Tokens[s.Pos]
	}
	return EOF
}

func (s *Session) remaining() []string {
	if s.Pos >= len(s.Tokens) {
		return []string{}
	}
	return append([]string{}, s.Tokens[s.Pos:]...)
}

func (s *Session) snapshotStack() []StackEntry {
	out := make([]StackEntry, len(s.Stack))
	copy(out, s.Stack)
	return out
}

// View builds the JSON-safe snapshot.
func (s *Session) View() SessionView {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.viewLocked()
}

func (s *Session) viewLocked() SessionView {
	var last *Step
	if len(s.Steps) > 0 {
		ls := s.Steps[len(s.Steps)-1]
		last = &ls
	}
	la := s.lookahead()
	can := s.Status == StatusRunning || s.Status == StatusAwaitChoice
	return SessionView{
		SessionID: s.ID,
		Mode:      s.Mode,
		Status:    s.Status,
		Stack:     s.snapshotStack(),
		Tokens:    append([]string{}, s.Tokens...),
		Pos:       s.Pos,
		Remaining: s.remaining(),
		Lookahead: la,
		Steps:     append([]Step{}, s.Steps...),
		LastStep:  last,
		Conflict:  s.Await,
		CanStep:   can,
	}
}

// Step advances exactly one parser action. When the current cell has several
// candidates the session stops with StatusAwaitChoice and returns the cell;
// the caller must pass the chosen candidate Key on the next Step call.
func (s *Session) Step(choiceKey string) (SessionView, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	if s.Status == StatusAccepted || s.Status == StatusError {
		return s.viewLocked(), nil
	}

	// Resolve a pending conflict with an explicit user choice.
	if s.Status == StatusAwaitChoice {
		if choiceKey == "" {
			return s.viewLocked(), nil // re-send the conflict payload
		}
		var chosen *Action
		for i := range s.Await.Candidates {
			if s.Await.Candidates[i].Key == choiceKey {
				a := s.Await.Candidates[i]
				chosen = &a
				break
			}
		}
		if chosen == nil {
			return SessionView{}, fmt.Errorf("选择的候选动作 %q 不在当前格候选集合中", choiceKey)
		}
		cell := s.Await
		s.Await = nil
		s.Status = StatusRunning
		s.executeLocked(chosen, choiceKey, cell.Terminal)
		return s.viewLocked(), nil
	}

	la := s.lookahead()
	top := s.Stack[len(s.Stack)-1].State
	cell := s.Table.Action[top][la]

	if len(cell) == 0 {
		expected := s.expectedTerminals(top)
		label := s.Table.View.States[top].Label
		msg := fmt.Sprintf("状态 %s 在前瞻 %q 上没有 ACTION（该格为空）；此路径无法继续。", label, la)
		if len(expected) > 0 {
			msg += " 当前状态允许的终结符：" + joinQuoted(expected)
		}
		s.Status = StatusError
		s.appendStepLocked(Step{
			Kind: StepError, Message: msg, Lookahead: la,
			Stack: s.snapshotStack(), Remaining: s.remaining(),
		})
		return s.viewLocked(), nil
	}

	if len(cell) > 1 {
		info := s.buildConflictLocked(top, la, cell)
		s.Await = info
		s.Status = StatusAwaitChoice
		s.appendStepLocked(Step{
			Kind: StepConflict, Message: fmt.Sprintf("格 %s × %q 有 %d 个候选动作，已暂停等待人工选择（不会自动取第一个）", s.Table.View.States[top].Label, la, len(info.Candidates)),
			Candidates: info.Candidates, Lookahead: la, Stack: s.snapshotStack(), Remaining: s.remaining(),
		})
		return s.viewLocked(), nil
	}

	s.executeLocked(cell[0], "", la)
	return s.viewLocked(), nil
}

func (s *Session) buildConflictLocked(top int, la string, cell []*Action) *ConflictInfo {
	cellKey := s.Table.View.States[top].Key + "@" + la
	var pairs []Conflict
	for _, cf := range s.Table.Conflicts {
		if cf.CellKey == cellKey {
			pairs = append(pairs, cf)
		}
	}
	cands := make([]Action, 0, len(cell))
	for _, a := range cell {
		cands = append(cands, *a)
	}
	return &ConflictInfo{
		StateID: top, StateKey: s.Table.View.States[top].Key,
		StateLabel: s.Table.View.States[top].Label, Terminal: la,
		CellKey: cellKey, Candidates: cands, Pairs: pairs,
	}
}

// executeLocked mutates the stack/cursor for one validated action.
func (s *Session) executeLocked(a *Action, chosenKey, la string) {
	g := s.BR.G
	step := Step{Action: a, ChosenKey: chosenKey, Lookahead: la}

	switch a.Kind {
	case ActShift:
		if a.State < 0 {
			s.Status = StatusError
			step.Kind = StepError
			step.Message = "移进目标状态因状态上限未构造，无法继续"
			step.Stack = s.snapshotStack()
			step.Remaining = s.remaining()
			s.appendStepLocked(step)
			return
		}
		key := s.Table.View.States[a.State].Key
		s.Stack = append(s.Stack, StackEntry{State: a.State, Symbol: la, Key: key})
		s.Pos++
		step.Kind = StepShift
		step.PushedSymbol = la
		step.Message = fmt.Sprintf("移进 %q：压入状态 %s（I%d），消耗该 token", la, s.Table.View.States[a.State].Label, a.State)
		step.Stack = s.snapshotStack()
		step.Remaining = s.remaining()
		s.appendStepLocked(step)

	case ActReduce:
		p := g.All[a.Prod]
		n := len(p.RHS)
		if n > len(s.Stack)-1 {
			s.Status = StatusError
			step.Kind = StepError
			step.Message = fmt.Sprintf("归约 %s 需要弹出 %d 个符号，但栈深度不足", p.Display(), n)
			step.Stack = s.snapshotStack()
			step.Remaining = s.remaining()
			s.appendStepLocked(step)
			return
		}
		s.Stack = s.Stack[:len(s.Stack)-n]
		topState := s.Stack[len(s.Stack)-1].State
		gt, ok := s.Table.Goto[topState][p.LHS]
		if !ok || gt < 0 {
			s.Status = StatusError
			step.Kind = StepError
			step.PopCount = n
			step.Message = fmt.Sprintf("归约 %s 后，GOTO[%s][%s] 不存在——该候选选择与当前栈上下文不匹配（通常是合并冲突中选错了候选）",
				p.Display(), s.Table.View.States[topState].Label, p.LHS)
			step.Stack = s.snapshotStack()
			step.Remaining = s.remaining()
			s.appendStepLocked(step)
			return
		}
		s.Stack = append(s.Stack, StackEntry{State: gt, Symbol: p.LHS, Key: s.Table.View.States[gt].Key})
		step.Kind = StepReduce
		step.PopCount = n
		step.PushedSymbol = p.LHS
		step.GotoState = gt
		step.Message = fmt.Sprintf("归约 %s：弹出 %d 个符号，按 GOTO 压入 %s → %s（I%d）",
			p.Display(), n, p.LHS, s.Table.View.States[gt].Label, gt)
		step.Stack = s.snapshotStack()
		step.Remaining = s.remaining()
		s.appendStepLocked(step)

	case ActAccept:
		s.Status = StatusAccepted
		step.Kind = StepAccept
		step.Message = "ACTION[$] = 接受：token 序列被该文法识别 ✓"
		step.Stack = s.snapshotStack()
		step.Remaining = s.remaining()
		s.appendStepLocked(step)
	}
}

func (s *Session) appendStepLocked(st Step) {
	s.seq++
	st.Seq = s.seq
	s.Steps = append(s.Steps, st)
}

func (s *Session) expectedTerminals(top int) []string {
	cell := s.Table.Action[top]
	out := make([]string, 0, len(cell))
	for t := range cell {
		out = append(out, t)
	}
	sortStrings(out)
	return out
}

func joinQuoted(xs []string) string {
	out := ""
	for i, x := range xs {
		if i > 0 {
			out += ", "
		}
		out += fmt.Sprintf("%q", x)
	}
	return out
}

func sortStrings(xs []string) {
	for i := 1; i < len(xs); i++ {
		for j := i; j > 0 && xs[j-1] > xs[j]; j-- {
			xs[j-1], xs[j] = xs[j], xs[j-1]
		}
	}
}
