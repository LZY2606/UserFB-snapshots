// Package gesture 是手势仲裁核心的 Go 移植，与 web/gesture/arbiter.js
// 保持同一套裁决语义和同形的逐步轨迹 JSON，供 Go 服务端重放合成脚本、
// 以及 go test 对三份材料样例做独立验证。
package gesture

import (
	"math"
	"sort"
)

// EngineConfig 对应 JS DEFAULT_CONFIG / 脚本里的 config 段。
type EngineConfig struct {
	Threshold      float64 `json:"threshold"`
	PinchThreshold float64 `json:"pinchThreshold"`
	TieBreak       string  `json:"tieBreak"`
	PinchEnabled   *bool   `json:"pinchEnabled,omitempty"`
}

// DefaultConfig 返回 6 逻辑像素、相等竖向优先的默认配置。
func DefaultConfig() EngineConfig {
	t := 6.0
	pt := 6.0
	en := true
	return EngineConfig{Threshold: t, PinchThreshold: pt, TieBreak: "vertical", PinchEnabled: &en}
}

func (c EngineConfig) thresholdFor(id string) float64 {
	if id == "pinch-zoom" {
		if c.PinchThreshold > 0 {
			return c.PinchThreshold
		}
		return c.Threshold
	}
	return c.Threshold
}

func (c EngineConfig) pinchAllowed() bool {
	return c.PinchEnabled == nil || *c.PinchEnabled
}

// InputStep 是脚本中的一个归一化 Pointer Events 步骤。
type InputStep struct {
	Type           string  `json:"type"`
	PointerID      int     `json:"pointerId"`
	PointerType    string  `json:"pointerType,omitempty"`
	X              float64 `json:"x"`
	Y              float64 `json:"y"`
	Zone           string  `json:"zone,omitempty"`
	CardID         string  `json:"cardId,omitempty"`
	TargetSelector string  `json:"targetSelector,omitempty"`
	T              int     `json:"t,omitempty"`
	Synthetic      bool    `json:"synthetic,omitempty"`
	Reason         string  `json:"reason,omitempty"`
}

// Script 是可重放的合成输入脚本（与 web/scripts/*.json 同构）。
type Script struct {
	Schema      int           `json:"schema"`
	ID          string        `json:"id"`
	Name        string        `json:"name"`
	Description string        `json:"description,omitempty"`
	CaseRef     string        `json:"caseRef,omitempty"`
	Config      *EngineConfig `json:"config,omitempty"`
	Steps       []InputStep   `json:"steps"`
}

// CandidateTrace 是某一步中一个候选识别器的状态。
type CandidateTrace struct {
	ID        string  `json:"id"`
	Gesture   string  `json:"gesture"`
	Label     string  `json:"label"`
	Axis      string  `json:"axis"`
	Distance  float64 `json:"distance"`
	Threshold float64 `json:"threshold"`
	Crossed   bool    `json:"crossed"`
	Eligible  bool    `json:"eligible"`
}

// CancelRecord 是一次取消投递（每个识别器每会话至多一条）。
type CancelRecord struct {
	To     string `json:"to"`
	Reason string `json:"reason"`
	Winner string `json:"winner,omitempty"`
	Seq    int    `json:"seq"`
}

// Resolution 记录裁决规则与同批候选的位移。
type Resolution struct {
	Rule       string           `json:"rule"`
	TieBreak   string           `json:"tieBreak"`
	Candidates []CandidateTrace `json:"candidates"`
}

// StepTrace 是每一步的重放轨迹（字段名与 JS 端 rec 对齐）。
type StepTrace struct {
	Seq             int              `json:"seq"`
	Ts              int              `json:"ts,omitempty"`
	Type            string           `json:"type"`
	PointerID       int              `json:"pointerId"`
	PointerType     string           `json:"pointerType,omitempty"`
	X               float64          `json:"x"`
	Y               float64          `json:"y"`
	Zone            string           `json:"zone,omitempty"`
	CardID          string           `json:"cardId,omitempty"`
	Synthetic       bool             `json:"synthetic,omitempty"`
	Candidates      []CandidateTrace `json:"candidates"`
	Winner          string           `json:"winner,omitempty"`
	Cancels         []CancelRecord   `json:"cancels"`
	CancelCount     int              `json:"cancelCount"`
	CaptureReleased []int            `json:"captureReleased"`
	Note            string           `json:"note,omitempty"`
	Rejected        bool             `json:"rejected,omitempty"`
	Aborted         bool             `json:"aborted,omitempty"`
	EndReason       string           `json:"endReason,omitempty"`
	Resolution      *Resolution      `json:"resolution,omitempty"`
}

// Trace 是整段脚本的重放结论。
type Trace struct {
	ID              string       `json:"id,omitempty"`
	Name            string       `json:"name,omitempty"`
	Config          EngineConfig `json:"config"`
	Steps           []StepTrace  `json:"steps"`
	Winners         []string     `json:"winners"`
	Winner          string       `json:"winner,omitempty"`
	CancelCount     int          `json:"cancelCount"`
	CaptureAcquired int          `json:"captureAcquired"`
	CaptureReleased int          `json:"captureReleased"`
}

type recognizerDef struct {
	ID       string
	Gesture  string
	Label    string
	Axis     string
	AxisRank int
	Zones    []string
	Multi    bool
}

var recognizerDefs = []recognizerDef{
	{ID: "sidebar-scroll", Gesture: "scroll", Label: "侧栏竖向滚动", Axis: "y", AxisRank: 2, Zones: []string{"sidebar", "sidebar-card"}},
	{ID: "card-drag", Gesture: "drag", Label: "卡片拖动", Axis: "x", AxisRank: 1, Zones: []string{"sidebar-card", "canvas-card"}},
	{ID: "pinch-zoom", Gesture: "pinch", Label: "双指缩放", Axis: "dist", AxisRank: 0, Zones: []string{"canvas", "canvas-card"}, Multi: true},
}

var defByID = func() map[string]recognizerDef {
	m := make(map[string]recognizerDef, len(recognizerDefs))
	for _, d := range recognizerDefs {
		m[d.ID] = d
	}
	return m
}()

func zoneFamily(zone string) string {
	switch zone {
	case "sidebar", "sidebar-card":
		return "sidebar"
	case "canvas", "canvas-card":
		return "canvas"
	default:
		return ""
	}
}

type pointerState struct {
	ID     int
	X, Y   float64
	PX, PY float64
	StartX float64
	StartY float64
	Zone   string
	CardID string
}

type candidateState struct {
	def     recognizerDef
	crossed bool
}

type session struct {
	id             int
	cfg            EngineConfig
	zone           string
	family         string
	phase          string
	primaryID      int
	pointers       map[int]*pointerState
	pointerOrder   []int
	late           map[int]*pointerState
	captured       map[int]bool
	candidates     map[string]*candidateState
	candOrder      []string
	canceled       map[string]bool
	cancels        []CancelRecord
	winnerID       string
	pinchStartDist float64
}

// Engine 是有状态的仲裁器；一个 Engine 对应一次重放/一段连续输入。
type Engine struct {
	baseCfg     EngineConfig
	sess        *session
	records     []StepTrace
	wins        []string
	cancelCount int
	capAcquired int
	capReleased int
	seq         int
	sessionSeq  int
}

// NewEngine 创建仲裁引擎；cfg 为 nil 时使用默认配置。
func NewEngine(cfg *EngineConfig) *Engine {
	c := DefaultConfig()
	if cfg != nil {
		c = *cfg
	}
	return &Engine{baseCfg: c}
}

// SetConfig 更新基础配置（仅影响之后新建的会话；进行中会话持有快照）。
func (e *Engine) SetConfig(c EngineConfig) { e.baseCfg = c }

// Replay 用与 JS runScript 相同的方式同步重放整段脚本。
func Replay(sc Script) Trace {
	cfg := sc.Config
	if cfg == nil {
		d := DefaultConfig()
		cfg = &d
	}
	e := NewEngine(cfg)
	for _, st := range sc.Steps {
		e.Dispatch(st)
	}
	t := Trace{
		ID:              sc.ID,
		Name:            sc.Name,
		Config:          *cfg,
		Steps:           e.records,
		Winners:         e.wins,
		CancelCount:     e.cancelCount,
		CaptureAcquired: e.capAcquired,
		CaptureReleased: e.capReleased,
	}
	if len(e.wins) > 0 {
		t.Winner = e.wins[len(e.wins)-1]
	}
	if t.Steps == nil {
		t.Steps = []StepTrace{}
	}
	if t.Winners == nil {
		t.Winners = []string{}
	}
	return t
}

// Dispatch 分发一个输入步骤并返回该步轨迹。
func (e *Engine) Dispatch(raw InputStep) StepTrace {
	e.seq++
	seq := e.seq - 1
	ptID := raw.PointerID
	if ptID == 0 && raw.Type != "abort" {
		ptID = 1
	}
	rec := StepTrace{
		Seq:             seq,
		Type:            raw.Type,
		PointerID:       ptID,
		PointerType:     raw.PointerType,
		X:               round2(raw.X),
		Y:               round2(raw.Y),
		Zone:            raw.Zone,
		CardID:          raw.CardID,
		Synthetic:       raw.Synthetic,
		Candidates:      []CandidateTrace{},
		Cancels:         []CancelRecord{},
		CancelCount:     e.cancelCount,
		CaptureReleased: []int{},
	}
	switch raw.Type {
	case "pointerdown":
		e.onDown(raw, &rec)
	case "pointermove":
		e.onMove(raw, &rec)
	case "pointerup":
		e.onUp(raw, &rec)
	case "pointercancel":
		e.abortCurrent(raw, "pointercancel", &rec)
	case "abort":
		reason := raw.Reason
		if reason == "" {
			reason = "external-abort"
		}
		e.abortCurrent(raw, reason, &rec)
	default:
		rec.Note = "unknown-event:" + raw.Type
	}
	rec.CancelCount = e.cancelCount
	if e.sess != nil && e.sess.winnerID != "" {
		rec.Winner = e.sess.winnerID
	}
	e.records = append(e.records, rec)
	return rec
}

func (e *Engine) acquire(s *session, id int, rec *StepTrace) {
	s.captured[id] = true
	e.capAcquired++
}

func (e *Engine) releaseOne(s *session, id int, rec *StepTrace) {
	if !s.captured[id] {
		return
	}
	delete(s.captured, id)
	e.capReleased++
	rec.CaptureReleased = append(rec.CaptureReleased, id)
}

func (e *Engine) releaseAll(s *session, rec *StepTrace) {
	ids := make([]int, 0, len(s.captured))
	for id := range s.captured {
		ids = append(ids, id)
	}
	sort.Ints(ids)
	for _, id := range ids {
		e.releaseOne(s, id, rec)
	}
}

func (e *Engine) onDown(raw InputStep, rec *StepTrace) {
	if e.sess == nil {
		cfg := e.baseCfg // 会话快照
		e.sessionSeq++
		s := &session{
			id:           e.sessionSeq,
			cfg:          cfg,
			zone:         raw.Zone,
			family:       zoneFamily(raw.Zone),
			phase:        "pending",
			primaryID:    raw.PointerID,
			pointers:     map[int]*pointerState{},
			pointerOrder: []int{},
			late:         map[int]*pointerState{},
			captured:     map[int]bool{},
			candidates:   map[string]*candidateState{},
			candOrder:    []string{},
			canceled:     map[string]bool{},
			cancels:      []CancelRecord{},
		}
		e.sess = s
		e.addPointer(s, raw, true)
		e.acquire(s, raw.PointerID, rec)
		for _, d := range recognizerDefs {
			if d.Multi {
				continue
			}
			if contains(d.Zones, raw.Zone) {
				s.candidates[d.ID] = &candidateState{def: d}
				s.candOrder = append(s.candOrder, d.ID)
			}
		}
		rec.Candidates = e.evaluate(s)
		rec.Note = "session-start"
		return
	}

	s := e.sess
	if s.phase == "resolved" {
		s.late[raw.PointerID] = &pointerState{ID: raw.PointerID, X: raw.X, Y: raw.Y}
		e.acquire(s, raw.PointerID, rec)
		rec.Rejected = true
		rec.Note = "second-pointer-after-win"
		rec.Candidates = e.evaluate(s)
		return
	}

	e.addPointer(s, raw, true)
	e.acquire(s, raw.PointerID, rec)
	if len(s.pointerOrder) == 2 && s.family != "" && zoneFamily(raw.Zone) == s.family &&
		s.cfg.pinchAllowed() {
		if _, ok := s.candidates["pinch-zoom"]; !ok {
			d := defByID["pinch-zoom"]
			s.candidates["pinch-zoom"] = &candidateState{def: d}
			s.candOrder = append(s.candOrder, "pinch-zoom")
			pts := e.orderedPointers(s)
			if len(pts) >= 2 {
				s.pinchStartDist = math.Hypot(pts[0].X-pts[1].X, pts[0].Y-pts[1].Y)
			}
		}
	}
	rec.Candidates = e.evaluate(s)
	if len(s.pointerOrder) == 2 {
		rec.Note = "second-pointer-joined"
	} else {
		rec.Note = "extra-pointer-joined"
	}
}

func (e *Engine) addPointer(s *session, raw InputStep, isDown bool) *pointerState {
	p := &pointerState{
		ID:     raw.PointerID,
		X:      raw.X,
		Y:      raw.Y,
		PX:     raw.X,
		PY:     raw.Y,
		StartX: raw.X,
		StartY: raw.Y,
		Zone:   raw.Zone,
		CardID: raw.CardID,
	}
	s.pointers[raw.PointerID] = p
	s.pointerOrder = append(s.pointerOrder, raw.PointerID)
	return p
}

func (e *Engine) orderedPointers(s *session) []*pointerState {
	out := make([]*pointerState, 0, len(s.pointerOrder))
	for _, id := range s.pointerOrder {
		if p, ok := s.pointers[id]; ok {
			out = append(out, p)
		}
	}
	return out
}

func (e *Engine) onMove(raw InputStep, rec *StepTrace) {
	s := e.sess
	if s == nil {
		rec.Note = "ignored:no-session"
		return
	}
	p, ok := s.pointers[raw.PointerID]
	if !ok {
		if lp, ok := s.late[raw.PointerID]; ok {
			lp.X = raw.X
			lp.Y = raw.Y
			rec.Note = "late-pointer-move-ignored"
		} else {
			rec.Note = "ignored:unknown-pointer"
		}
		rec.Candidates = e.evaluate(s)
		rec.Winner = s.winnerID
		return
	}
	p.PX = p.X
	p.PY = p.Y
	p.X = raw.X
	p.Y = raw.Y

	rec.Candidates = e.evaluate(s)
	rec.Winner = s.winnerID
	if s.phase == "resolved" {
		return // Go 端只产出轨迹，效果由 JS 处理器执行
	}

	crossed := []CandidateTrace{}
	for _, c := range rec.Candidates {
		if c.Crossed {
			crossed = append(crossed, c)
		}
	}
	if len(crossed) == 0 {
		rec.Note = "observing-below-threshold"
		return
	}
	winner := e.chooseWinner(crossed, s.cfg)
	e.resolve(s, winner.ID, rec)
}

func (e *Engine) onUp(raw InputStep, rec *StepTrace) {
	s := e.sess
	if s == nil {
		rec.Note = "ignored:no-session"
		return
	}
	if _, ok := s.late[raw.PointerID]; ok {
		delete(s.late, raw.PointerID)
		e.releaseOne(s, raw.PointerID, rec)
		rec.Note = "late-pointer-up"
		return
	}
	p, ok := s.pointers[raw.PointerID]
	if !ok {
		rec.Note = "ignored:unknown-pointer"
		return
	}
	p.X = raw.X
	p.Y = raw.Y
	delete(s.pointers, raw.PointerID)
	for i, id := range s.pointerOrder {
		if id == raw.PointerID {
			s.pointerOrder = append(s.pointerOrder[:i], s.pointerOrder[i+1:]...)
			break
		}
	}
	e.releaseOne(s, raw.PointerID, rec)

	if s.phase == "resolved" && s.winnerID != "" {
		e.endSession(s, "pointerup", rec)
	} else {
		e.endSession(s, "pointerup", rec)
	}
}

func (e *Engine) abortCurrent(raw InputStep, reason string, rec *StepTrace) {
	s := e.sess
	if s == nil {
		rec.Aborted = true
		rec.EndReason = reason
		rec.Note = "abort-without-session"
		return
	}
	rec.Aborted = true
	rec.EndReason = reason
	if s.phase == "resolved" && s.winnerID != "" {
		e.cancelCandidate(s, s.winnerID, reason, s.winnerID, rec)
	} else {
		for _, id := range s.candOrder {
			e.cancelCandidate(s, id, reason, "", rec)
		}
	}
	e.releaseAll(s, rec)
	e.endSession(s, reason, rec)
}

func (e *Engine) endSession(s *session, reason string, rec *StepTrace) {
	s.phase = "ended"
	e.sess = nil
	rec.EndReason = reason
}

func (e *Engine) chooseWinner(crossed []CandidateTrace, cfg EngineConfig) CandidateTrace {
	out := make([]CandidateTrace, len(crossed))
	copy(out, crossed)
	sort.SliceStable(out, func(i, j int) bool {
		if math.Abs(out[i].Distance-out[j].Distance) > 1e-9 {
			return out[i].Distance > out[j].Distance
		}
		if cfg.TieBreak == "vertical" {
			return defByID[out[i].ID].AxisRank > defByID[out[j].ID].AxisRank
		}
		return out[i].ID < out[j].ID
	})
	return out[0]
}

func (e *Engine) resolve(s *session, winnerID string, rec *StepTrace) {
	s.phase = "resolved"
	s.winnerID = winnerID
	rec.Winner = winnerID
	rec.Resolution = &Resolution{Rule: "first-crossing", TieBreak: s.cfg.TieBreak, Candidates: rec.Candidates}
	e.wins = append(e.wins, winnerID)
	for _, id := range s.candOrder {
		if id == winnerID {
			continue
		}
		e.cancelCandidate(s, id, "lost", winnerID, rec)
	}
}

func (e *Engine) cancelCandidate(s *session, id, reason, winner string, rec *StepTrace) {
	if s.canceled[id] {
		return
	}
	s.canceled[id] = true
	rec0 := CancelRecord{To: id, Reason: reason, Winner: winner, Seq: rec.Seq}
	s.cancels = append(s.cancels, rec0)
	rec.Cancels = append(rec.Cancels, rec0)
	e.cancelCount++
}

func (e *Engine) evaluate(s *session) []CandidateTrace {
	out := []CandidateTrace{}
	primary := s.pointers[s.primaryID]
	if primary == nil {
		pts := e.orderedPointers(s)
		if len(pts) > 0 {
			primary = pts[0]
		}
	}
	for _, id := range s.candOrder {
		st := s.candidates[id]
		def := st.def
		dist := 0.0
		switch id {
		case "sidebar-scroll":
			if primary != nil {
				dist = math.Abs(primary.Y - primary.StartY)
			}
		case "card-drag":
			if primary != nil {
				dist = math.Abs(primary.X - primary.StartX)
			}
		case "pinch-zoom":
			pts := e.orderedPointers(s)
			if len(pts) >= 2 && s.pinchStartDist > 0 {
				span := math.Hypot(pts[0].X-pts[1].X, pts[0].Y-pts[1].Y)
				dist = math.Abs(span - s.pinchStartDist)
			}
		}
		threshold := s.cfg.thresholdFor(id)
		crossed := dist >= threshold
		if crossed {
			st.crossed = true
		}
		out = append(out, CandidateTrace{
			ID:        def.ID,
			Gesture:   def.Gesture,
			Label:     def.Label,
			Axis:      def.Axis,
			Distance:  round2(dist),
			Threshold: round2(threshold),
			Crossed:   crossed,
			Eligible:  true,
		})
	}
	return out
}

func contains(xs []string, x string) bool {
	for _, v := range xs {
		if v == x {
			return true
		}
	}
	return false
}

func round2(n float64) float64 {
	return math.Round(n*100) / 100
}
