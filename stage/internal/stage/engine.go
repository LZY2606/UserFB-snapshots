// Package stage implements the offline stage-cue state machine.
//
// It deliberately contains no audio/video or device libraries: every device
// interaction is a simulated receipt produced in-process.
package stage

import (
	"crypto/rand"
	"encoding/hex"
	"fmt"
	"strings"
	"sync"
	"time"
)

const (
	KindLight   = "light"
	KindCurtain = "curtain"

	ReceiptConfirmed = "confirmed"
	ReceiptUnknown   = "unknown"

	ReplyOK   = "ok"
	ReplyLost = "lost"
)

// Cue is a lighting or curtain cue stored in the prompt table.
type Cue struct {
	ID       string `json:"id"`
	Seq      int    `json:"seq"`
	Title    string `json:"title"`
	Kind     string `json:"kind"`
	Detail   string `json:"detail"`
	Revision int    `json:"revision"`
}

// Standby binds a cue revision to the controller identity that armed it.
type Standby struct {
	CueID    string `json:"cue_id"`
	Title    string `json:"title"`
	Revision int    `json:"revision"`
	Operator string `json:"operator"`
	Epoch    int    `json:"epoch"`
	ArmedAt  string `json:"armed_at"`
}

// Receipt is a simulated execution record. Its RequestID is the device request
// identifier; a retry always receives a fresh identifier.
type Receipt struct {
	RequestID         string `json:"request_id"`
	CueID             string `json:"cue_id"`
	CueTitle          string `json:"cue_title"`
	CueKind           string `json:"cue_kind"`
	Effect            string `json:"effect"`
	CueRevision       int    `json:"cue_revision"`
	Operator          string `json:"operator"`
	Status            string `json:"status"`
	Reason            string `json:"reason,omitempty"`
	PreviousRequestID string `json:"previous_request_id,omitempty"`
	At                string `json:"at"`
}

// Event is an operator-audit note shown alongside the cue table.
type Event struct {
	Seq      int    `json:"seq"`
	At       string `json:"at"`
	Kind     string `json:"kind"`
	Operator string `json:"operator,omitempty"`
	Message  string `json:"message"`
}

// CueView is a cue plus its current operational badges.
type CueView struct {
	Cue
	Armed       bool     `json:"armed"`
	Unknown     bool     `json:"unknown"`
	LastReceipt *Receipt `json:"last_receipt,omitempty"`
}

// Position is the rehearsal display cursor. It is not the effect history.
type Position struct {
	Index int    `json:"index"`
	Total int    `json:"total"`
	CueID string `json:"cue_id,omitempty"`
	Title string `json:"title,omitempty"`
}

// Snapshot is the safe, read-only state shared with every browser window.
type Snapshot struct {
	Cues          []CueView `json:"cues"`
	Position      Position  `json:"position"`
	Standby       *Standby  `json:"standby"`
	Receipts      []Receipt `json:"receipts"`
	Events        []Event   `json:"events"`
	Controller    string    `json:"controller"`
	Epoch         int       `json:"epoch"`
	SimNextReply  string    `json:"sim_next_reply"`
	RequestCount  int       `json:"request_count"`
	SchemaVersion int       `json:"schema_version"`
}

// Session is returned when a window claims or takes over control.
type Session struct {
	Token    string `json:"token,omitempty"`
	Operator string `json:"operator"`
	Epoch    int    `json:"epoch"`
	Valid    bool   `json:"valid"`
}

// CuePatch is a partial edit. Nil fields are untouched.
type CuePatch struct {
	Title  *string `json:"title"`
	Detail *string `json:"detail"`
	Kind   *string `json:"kind"`
}

// Error carries an API-facing status and stable code.
type Error struct {
	Status  int
	Code    string
	Message string
}

func (e *Error) Error() string { return e.Message }

func opError(status int, code, message string) *Error {
	return &Error{Status: status, Code: code, Message: message}
}

type controller struct {
	Token    string
	Operator string
	Epoch    int
}

// Engine owns all mutable show state. Every exported method locks.
type Engine struct {
	mu sync.Mutex

	cues       []Cue
	standby    *Standby
	controller *controller
	position   int

	receipts   []Receipt
	events     []Event
	requestSeq int
	eventSeq   int
	epoch      int

	simNextReply string
}

// NewEngine builds the seeded prompt table.
func NewEngine() *Engine {
	e := &Engine{simNextReply: ReplyOK}
	e.cues = []Cue{
		{ID: "c1", Seq: 1, Title: "开场 · 观众席渐暗", Kind: KindLight, Detail: "观众席顶灯降至 30%，舞台轮廓灯保持 20%。", Revision: 1},
		{ID: "c2", Seq: 2, Title: "主持人上场", Kind: KindLight, Detail: "1 号面光收窄至主持人站位，追光待命。", Revision: 1},
		{ID: "c3", Seq: 3, Title: "揭开序幕", Kind: KindCurtain, Detail: "主幕上升至 80%，侧幕保持闭合。", Revision: 1},
		{ID: "c4", Seq: 4, Title: "乐手就位", Kind: KindLight, Detail: "乐队区轮廓灯 40%，观众席保持压暗。", Revision: 1},
	}
	e.position = 0
	return e
}

func now() string { return time.Now().UTC().Format(time.RFC3339Nano) }

func newToken() (string, *Error) {
	b := make([]byte, 24)
	if _, err := rand.Read(b); err != nil {
		return "", opError(500, "entropy_failed", "无法生成主控会话标识")
	}
	return hex.EncodeToString(b), nil
}

func (e *Engine) eventLocked(kind, operator, message string) {
	e.eventSeq++
	e.events = append(e.events, Event{Seq: e.eventSeq, At: now(), Kind: kind, Operator: operator, Message: message})
	if len(e.events) > 120 {
		e.events = e.events[len(e.events)-120:]
	}
}

func (e *Engine) requireControlLocked(token string) (*controller, *Error) {
	if e.controller == nil {
		return nil, opError(409, "no_controller", "当前没有主控，请先接入控制")
	}
	if strings.TrimSpace(token) == "" {
		return nil, opError(401, "not_authorized", "该操作需要主控会话")
	}
	if token != e.controller.Token {
		return nil, opError(409, "stale_session", "此窗口的控制权已失效，请由接替人员重新待命")
	}
	return e.controller, nil
}

func (e *Engine) cueIndexLocked(id string) int {
	for i := range e.cues {
		if e.cues[i].ID == id {
			return i
		}
	}
	return -1
}

func (e *Engine) latestReceiptLocked(cueID string) *Receipt {
	for i := len(e.receipts) - 1; i >= 0; i-- {
		if e.receipts[i].CueID == cueID {
			return &e.receipts[i]
		}
	}
	return nil
}

func (e *Engine) hasUnknownLocked(cueID string) bool {
	r := e.latestReceiptLocked(cueID)
	return r != nil && r.Status == ReceiptUnknown
}

func (e *Engine) clearStandbyLocked() {
	e.standby = nil
}

func validOperator(operator string) (string, *Error) {
	op := strings.TrimSpace(operator)
	if op == "" {
		return "", opError(400, "invalid_operator", "请填写操作员姓名")
	}
	if len([]rune(op)) > 40 {
		return "", opError(400, "invalid_operator", "操作员姓名过长")
	}
	return op, nil
}

// Join claims control only when no controller is present.
func (e *Engine) Join(operator string) (Session, Snapshot, *Error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	op, err := validOperator(operator)
	if err != nil {
		return Session{}, Snapshot{}, err
	}
	if e.controller != nil {
		return Session{}, Snapshot{}, opError(409, "controller_exists",
			fmt.Sprintf("控制权正在 %s 手中，请使用接管", e.controller.Operator))
	}
	token, err := newToken()
	if err != nil {
		return Session{}, Snapshot{}, err
	}
	e.epoch++
	e.controller = &controller{Token: token, Operator: op, Epoch: e.epoch}
	e.eventLocked("control", op, fmt.Sprintf("作为主控接入（第 %d 控制期）", e.epoch))

	s := Session{Token: token, Operator: op, Epoch: e.epoch, Valid: true}
	return s, e.snapshotLocked(), nil
}

// Takeover replaces the controller. The old token is immediately stale and any
// existing standby is cancelled so the old operator's confirmation cannot run.
func (e *Engine) Takeover(operator string) (Session, Snapshot, *Error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	op, verr := validOperator(operator)
	if verr != nil {
		return Session{}, Snapshot{}, verr
	}
	token, terr := newToken()
	if terr != nil {
		return Session{}, Snapshot{}, terr
	}
	previous := ""
	if e.controller != nil {
		previous = e.controller.Operator
	}
	e.epoch++
	e.controller = &controller{Token: token, Operator: op, Epoch: e.epoch}
	e.clearStandbyLocked()

	if previous != "" && previous != op {
		e.eventLocked("control", op, fmt.Sprintf("接管控制：原主控 %s 的窗口失效，待命已取消（第 %d 控制期）", previous, e.epoch))
	} else {
		e.eventLocked("control", op, fmt.Sprintf("接管控制（第 %d 控制期）", e.epoch))
	}

	s := Session{Token: token, Operator: op, Epoch: e.epoch, Valid: true}
	return s, e.snapshotLocked(), nil
}

// Release gives up control and invalidates this session's token.
func (e *Engine) Release(token string) (Snapshot, *Error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	ctrl, err := e.requireControlLocked(token)
	if err != nil {
		return Snapshot{}, err
	}
	e.controller = nil
	e.clearStandbyLocked()
	e.eventLocked("control", ctrl.Operator, "释放控制，当前无主控")
	return e.snapshotLocked(), nil
}

// Session reports whether a token is still the live controller.
func (e *Engine) Session(token string) (Session, Snapshot) {
	e.mu.Lock()
	defer e.mu.Unlock()

	current := ""
	epoch := e.epoch
	if e.controller != nil {
		current = e.controller.Operator
	}
	if e.controller != nil && token == e.controller.Token {
		return Session{Operator: current, Epoch: epoch, Valid: true}, e.snapshotLocked()
	}
	return Session{Operator: current, Epoch: epoch, Valid: false}, e.snapshotLocked()
}

// Snapshot returns public state without a session check.
func (e *Engine) Snapshot() Snapshot {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.snapshotLocked()
}

// Standby arms a specific cue revision for the current controller.
func (e *Engine) Standby(token, cueID string, revision int) (Snapshot, *Error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	ctrl, err := e.requireControlLocked(token)
	if err != nil {
		return Snapshot{}, err
	}
	i := e.cueIndexLocked(cueID)
	if i < 0 {
		return Snapshot{}, opError(404, "cue_not_found", "提示不存在")
	}
	cue := e.cues[i]
	if revision != cue.Revision {
		return Snapshot{}, opError(409, "revision_conflict",
			fmt.Sprintf("提示版本已变更：当前为 rev %d，请刷新后重新待命", cue.Revision))
	}

	e.standby = &Standby{
		CueID:    cue.ID,
		Title:    cue.Title,
		Revision: cue.Revision,
		Operator: ctrl.Operator,
		Epoch:    ctrl.Epoch,
		ArmedAt:  now(),
	}
	e.eventLocked("standby", ctrl.Operator,
		fmt.Sprintf("待命 %s（%s rev %d）", cue.ID, cue.Title, cue.Revision))
	return e.snapshotLocked(), nil
}

// Go executes the armed cue once. Without a valid, current-operator standby it
// performs no device request. A cue whose latest effect is unknown is never
// re-sent by an ordinary GO.
func (e *Engine) Go(token, cueID string) (Snapshot, *Receipt, *Error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	ctrl, err := e.requireControlLocked(token)
	if err != nil {
		return Snapshot{}, nil, err
	}
	i := e.cueIndexLocked(cueID)
	if i < 0 {
		return Snapshot{}, nil, opError(404, "cue_not_found", "提示不存在")
	}
	cue := e.cues[i]

	if e.standby == nil {
		return Snapshot{}, nil, opError(409, "no_standby", "没有待命提示；请先选择提示并置为待命")
	}
	if e.standby.CueID != cue.ID {
		return Snapshot{}, nil, opError(409, "standby_mismatch", "待命的是另一条提示")
	}
	if e.standby.Operator != ctrl.Operator || e.standby.Epoch != ctrl.Epoch {
		return Snapshot{}, nil, opError(409, "stale_standby", "待命属于已失效的主控身份，须重新待命")
	}
	if e.standby.Revision != cue.Revision {
		e.clearStandbyLocked()
		return Snapshot{}, nil, opError(409, "stale_standby", "提示内容已修改，原待命失效，须重新待命")
	}

	// A normal GO must never resend an uncertain effect. An explicit retry with
	// a reason is the only route that creates a new request ID.
	if e.hasUnknownLocked(cue.ID) {
		e.clearStandbyLocked()
		e.eventLocked("go", ctrl.Operator,
			fmt.Sprintf("拒绝普通 GO %s：上一效果不确定，须明确选择重试并说明原因", cue.ID))
		return Snapshot{}, nil, opError(409, "effect_unknown",
			"上一效果回复失联，状态不确定；普通 GO 不会重发，请选择“明确重试”并填写原因")
	}

	e.clearStandbyLocked()
	receipt := e.executeLocked(cue, ctrl.Operator, "", "")
	e.eventLocked("go", ctrl.Operator, receiptMessage("GO", cue, receipt))
	return e.snapshotLocked(), &receipt, nil
}

func receiptMessage(action string, cue Cue, r Receipt) string {
	if r.Status == ReceiptUnknown {
		return fmt.Sprintf("%s %s（%s rev %d）：设备回复失联，效果不确定 · %s",
			action, cue.ID, cue.Title, cue.Revision, r.RequestID)
	}
	return fmt.Sprintf("%s %s（%s rev %d）：设备回执确认 · %s",
		action, cue.ID, cue.Title, cue.Revision, r.RequestID)
}

func (e *Engine) executeLocked(cue Cue, operator, reason, previousRequestID string) Receipt {
	e.requestSeq++
	requestID := fmt.Sprintf("req-%04d", e.requestSeq)
	status := ReceiptConfirmed
	if e.simNextReply == ReplyLost {
		status = ReceiptUnknown
	}
	// The simulated device consumes its one-shot reply setting.
	e.simNextReply = ReplyOK

	r := Receipt{
		RequestID:         requestID,
		CueID:             cue.ID,
		CueTitle:          cue.Title,
		CueKind:           cue.Kind,
		Effect:            cue.Detail,
		CueRevision:       cue.Revision,
		Operator:          operator,
		Status:            status,
		Reason:            reason,
		PreviousRequestID: previousRequestID,
		At:                now(),
	}
	e.receipts = append(e.receipts, r)
	if len(e.receipts) > 200 {
		e.receipts = e.receipts[len(e.receipts)-200:]
	}
	return r
}

// Retry is the explicit operator override for an unknown effect. It requires a
// reason and always allocates a new device request ID.
func (e *Engine) Retry(token, cueID, reason string) (Snapshot, *Receipt, *Error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	ctrl, err := e.requireControlLocked(token)
	if err != nil {
		return Snapshot{}, nil, err
	}
	i := e.cueIndexLocked(cueID)
	if i < 0 {
		return Snapshot{}, nil, opError(404, "cue_not_found", "提示不存在")
	}
	cue := e.cues[i]
	last := e.latestReceiptLocked(cue.ID)
	if last == nil || last.Status != ReceiptUnknown {
		return Snapshot{}, nil, opError(409, "no_unknown", "该提示没有待处理的失联效果")
	}
	reason = strings.TrimSpace(reason)
	if reason == "" {
		return Snapshot{}, nil, opError(400, "invalid_reason", "明确重试必须说明原因")
	}
	if len([]rune(reason)) > 300 {
		return Snapshot{}, nil, opError(400, "invalid_reason", "重试原因过长")
	}

	previous := last.RequestID
	// A new standby for this cue is not used by retry; consume it to avoid an
	// accidental extra execution once the uncertain effect is resolved.
	if e.standby != nil && e.standby.CueID == cue.ID {
		e.clearStandbyLocked()
	}
	receipt := e.executeLocked(cue, ctrl.Operator, reason, previous)
	e.eventLocked("retry", ctrl.Operator,
		fmt.Sprintf("明确重试 %s：原因「%s」，新请求 %s（原请求 %s）",
			cue.ID, reason, receipt.RequestID, previous))
	if receipt.Status == ReceiptUnknown {
		e.eventLocked("retry", ctrl.Operator,
			fmt.Sprintf("重试 %s 的设备回复仍失联，效果保持不确定 · %s", cue.ID, receipt.RequestID))
	}
	return e.snapshotLocked(), &receipt, nil
}

// Edit modifies cue content. Any content change invalidates an existing standby.
func (e *Engine) Edit(token, cueID string, patch CuePatch) (Snapshot, *Error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	ctrl, err := e.requireControlLocked(token)
	if err != nil {
		return Snapshot{}, err
	}
	i := e.cueIndexLocked(cueID)
	if i < 0 {
		return Snapshot{}, opError(404, "cue_not_found", "提示不存在")
	}
	if patch.Title == nil && patch.Detail == nil && patch.Kind == nil {
		return Snapshot{}, opError(400, "invalid_edit", "没有需要保存的修改")
	}

	cue := &e.cues[i]
	changed := false
	if patch.Title != nil {
		v := strings.TrimSpace(*patch.Title)
		if v == "" {
			return Snapshot{}, opError(400, "invalid_edit", "提示标题不能为空")
		}
		if v != cue.Title {
			cue.Title = v
			changed = true
		}
	}
	if patch.Detail != nil {
		v := strings.TrimSpace(*patch.Detail)
		if v != cue.Detail {
			cue.Detail = v
			changed = true
		}
	}
	if patch.Kind != nil {
		v := strings.TrimSpace(*patch.Kind)
		if v != KindLight && v != KindCurtain {
			return Snapshot{}, opError(400, "invalid_edit", "提示类型只能是灯光或幕布")
		}
		if v != cue.Kind {
			cue.Kind = v
			changed = true
		}
	}
	if !changed {
		return e.snapshotLocked(), nil
	}

	cue.Revision++
	cleared := false
	if e.standby != nil && e.standby.CueID == cue.ID {
		e.clearStandbyLocked()
		cleared = true
	}
	msg := fmt.Sprintf("修改 %s 内容，版本升至 rev %d", cue.ID, cue.Revision)
	if cleared {
		msg += "；原待命已取消"
	}
	e.eventLocked("edit", ctrl.Operator, msg)
	return e.snapshotLocked(), nil
}

// RehearsalBack moves the display cursor only; effect receipts are untouched.
func (e *Engine) RehearsalBack(token string) (Snapshot, *Error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	ctrl, err := e.requireControlLocked(token)
	if err != nil {
		return Snapshot{}, err
	}
	if len(e.cues) == 0 {
		return Snapshot{}, opError(409, "empty_table", "提示表为空")
	}
	if e.position > 0 {
		e.position--
		e.eventLocked("rehearsal", ctrl.Operator,
			fmt.Sprintf("排练回退展示位置到 %s（不撤销已执行效果）", e.cues[e.position].ID))
	} else {
		e.eventLocked("rehearsal", ctrl.Operator, "排练回退：已在首条提示，展示位置不变")
	}
	return e.snapshotLocked(), nil
}

// RehearsalForward advances the display cursor only.
func (e *Engine) RehearsalForward(token string) (Snapshot, *Error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	ctrl, err := e.requireControlLocked(token)
	if err != nil {
		return Snapshot{}, err
	}
	if len(e.cues) == 0 {
		return Snapshot{}, opError(409, "empty_table", "提示表为空")
	}
	if e.position < len(e.cues)-1 {
		e.position++
		e.eventLocked("rehearsal", ctrl.Operator,
			fmt.Sprintf("排练前进展示位置到 %s（不改变已执行效果）", e.cues[e.position].ID))
	} else {
		e.eventLocked("rehearsal", ctrl.Operator, "排练前进：已在末条提示，展示位置不变")
	}
	return e.snapshotLocked(), nil
}

// SetSimDevice programs the in-process simulated device's next reply.
func (e *Engine) SetSimDevice(token, nextReply string) (Snapshot, *Error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	ctrl, err := e.requireControlLocked(token)
	if err != nil {
		return Snapshot{}, err
	}
	nextReply = strings.TrimSpace(nextReply)
	if nextReply != ReplyOK && nextReply != ReplyLost {
		return Snapshot{}, opError(400, "invalid_sim", "模拟回复只能是 ok 或 lost")
	}
	e.simNextReply = nextReply
	label := "正常"
	if nextReply == ReplyLost {
		label = "失联（效果将记为不确定）"
	}
	e.eventLocked("device", ctrl.Operator, "模拟设备下一次回复设为："+label)
	return e.snapshotLocked(), nil
}

func (e *Engine) snapshotLocked() Snapshot {
	s := Snapshot{
		Position:      Position{Index: e.position, Total: len(e.cues)},
		Receipts:      make([]Receipt, len(e.receipts)),
		Events:        make([]Event, len(e.events)),
		Epoch:         e.epoch,
		SimNextReply:  e.simNextReply,
		RequestCount:  len(e.receipts),
		SchemaVersion: 1,
	}
	if e.controller != nil {
		s.Controller = e.controller.Operator
	}
	copy(s.Receipts, e.receipts)
	copy(s.Events, e.events)
	if e.position >= 0 && e.position < len(e.cues) {
		c := e.cues[e.position]
		s.Position.CueID = c.ID
		s.Position.Title = c.Title
	}
	if e.standby != nil {
		cp := *e.standby
		s.Standby = &cp
	}

	s.Cues = make([]CueView, 0, len(e.cues))
	for _, c := range e.cues {
		v := CueView{Cue: c}
		if e.standby != nil && e.standby.CueID == c.ID {
			v.Armed = true
		}
		if last := e.latestReceiptLocked(c.ID); last != nil {
			cp := *last
			v.LastReceipt = &cp
			v.Unknown = last.Status == ReceiptUnknown
		}
		s.Cues = append(s.Cues, v)
	}
	return s
}
