// Package model defines the persisted domain objects of the prototype
// orchestration and playback application.
package model

// TimestampLayout is the RFC3339-like layout with millisecond precision used
// for all persisted timestamps.
const TimestampLayout = "2006-01-02T15:04:05.000Z07:00"

// VarType is the only variable value type the orchestrator may define:
// integers or booleans.
type VarType string

const (
	VarInt  VarType = "int"
	VarBool VarType = "bool"
)

// Variable is a typed playback variable. Initial is normalized to int64 or bool.
type Variable struct {
	ID          string  `json:"id"`
	Name        string  `json:"name"`
	Type        VarType `json:"type"`
	Initial     any     `json:"initial"`
	Description string  `json:"description,omitempty"`
}

// ActionKind enumerates the only three allowed action kinds.
type ActionKind string

const (
	ActionSet     ActionKind = "set"     // assign an integer or boolean
	ActionGoto    ActionKind = "goto"    // conditional/unconditional page jump
	ActionRequest ActionKind = "request" // emit a simulated device request
)

// Action is one ordered action inside a button.
//
// Set actions use either Value (a literal int/bool) or Expr (a small
// expression evaluated against the working variables at execution time).
// Goto actions use PageID and an optional Condition expression; conditions
// are always evaluated against the step-entry snapshot, never against
// assignments made earlier in the same button.
// Request actions describe a simulated device command; the collector assigns
// the globally unique request ID at emission time.
type Action struct {
	ID        string         `json:"id"`
	Kind      ActionKind     `json:"kind"`
	VarID     string         `json:"varId,omitempty"`
	Value     any            `json:"value,omitempty"`
	Expr      string         `json:"expr,omitempty"`
	PageID    string         `json:"pageId,omitempty"`
	Condition string         `json:"condition,omitempty"`
	Command   string         `json:"command,omitempty"`
	Detail    string         `json:"detail,omitempty"`
	Params    map[string]any `json:"params,omitempty"`
}

// Button is the only operator input on a page. Its Actions execute in the
// declared order.
type Button struct {
	ID      string   `json:"id"`
	Label   string   `json:"label"`
	Style   string   `json:"style,omitempty"` // primary | secondary | danger | ghost
	Actions []Action `json:"actions"`
}

// Page is a rendered device-setup screen. Body may contain {{variableId}}
// interpolations.
type Page struct {
	ID      string   `json:"id"`
	Title   string   `json:"title"`
	Body    string   `json:"body,omitempty"`
	Buttons []Button `json:"buttons"`
}

// Flow is the orchestration definition. A session stores its own snapshot so
// later edits to the flow never rewrite historical playback.
type Flow struct {
	ID          string     `json:"id"`
	Name        string     `json:"name"`
	Description string     `json:"description,omitempty"`
	StartPageID string     `json:"startPageId"`
	Variables   []Variable `json:"variables"`
	Pages       []Page     `json:"pages"`
	CreatedAt   string     `json:"createdAt"`
	UpdatedAt   string     `json:"updatedAt"`
	Version     int        `json:"version"`
}

// CondTrace records how one goto action's condition was evaluated. The
// Snapshot is the pre-step variable state used for the decision.
type CondTrace struct {
	ActionID string         `json:"actionId"`
	Expr     string         `json:"expr"`
	Snapshot map[string]any `json:"snapshot"`
	Result   bool           `json:"result"`
	Matched  bool           `json:"matched"`
}

// AssignTrace records one set action in declaration order.
type AssignTrace struct {
	ActionID   string `json:"actionId"`
	VarID      string `json:"varId"`
	VarName    string `json:"varName"`
	Expression string `json:"expression,omitempty"`
	Before     any    `json:"before"`
	After      any    `json:"after"`
}

// RequestTrace links a request action to the collector record it created.
type RequestTrace struct {
	ActionID  string `json:"actionId"`
	RequestID string `json:"requestId"`
	Command   string `json:"command"`
}

// Step is one immutable node in a session's append-only step tree.
// Kind is "root" for the initial state or "action" for a button activation.
type Step struct {
	ID           string         `json:"id"`
	Seq          int            `json:"seq"`
	Kind         string         `json:"kind"`
	ParentID     string         `json:"parentId"`
	BranchID     string         `json:"branchId"`
	Nonce        string         `json:"nonce,omitempty"`
	ButtonID     string         `json:"buttonId,omitempty"`
	ButtonLabel  string         `json:"buttonLabel,omitempty"`
	PageBeforeID string         `json:"pageBeforeId"`
	PageAfterID  string         `json:"pageAfterId"`
	VarsBefore   map[string]any `json:"varsBefore"`
	VarsAfter    map[string]any `json:"varsAfter"`
	Conditions   []CondTrace    `json:"conditions,omitempty"`
	Assignments  []AssignTrace  `json:"assignments,omitempty"`
	Requests     []RequestTrace `json:"requests,omitempty"`
	RequestIDs   []string       `json:"requestIds,omitempty"`
	CreatedAt    string         `json:"createdAt"`
}

// Session is one playback of a flow snapshot. Steps form a tree via ParentID.
type Session struct {
	ID             string  `json:"id"`
	FlowID         string  `json:"flowId"`
	FlowName       string  `json:"flowName"`
	Name           string  `json:"name"`
	Flow           Flow    `json:"flow"`
	ActiveBranchID string  `json:"activeBranchId"`
	Steps          []*Step `json:"steps"`
	CreatedAt      string  `json:"createdAt"`
	UpdatedAt      string  `json:"updatedAt"`
}

// RequestStatus is the collector lifecycle of a simulated device request.
type RequestStatus string

const (
	ReqPending   RequestStatus = "pending"
	ReqConfirmed RequestStatus = "confirmed"
	ReqRejected  RequestStatus = "rejected"
)

// DeviceRequest is a record in the local request collector. Its ID is unique
// for every emission and never reused.
type DeviceRequest struct {
	ID          string         `json:"id"`
	SessionID   string         `json:"sessionId"`
	StepID      string         `json:"stepId"`
	BranchID    string         `json:"branchId"`
	ActionID    string         `json:"actionId"`
	Command     string         `json:"command"`
	Detail      string         `json:"detail,omitempty"`
	Params      map[string]any `json:"params,omitempty"`
	Status      RequestStatus  `json:"status"`
	CreatedAt   string         `json:"createdAt"`
	UpdatedAt   string         `json:"updatedAt,omitempty"`
	ConfirmedAt string         `json:"confirmedAt,omitempty"`
	ConfirmNote string         `json:"confirmNote,omitempty"`
}

// BranchInfo is the derived view of one branch chain in a session tree.
type BranchInfo struct {
	ID           string `json:"id"`
	Label        string `json:"label"`
	IsMain       bool   `json:"isMain"`
	OriginStepID string `json:"originStepId,omitempty"`
	HeadStepID   string `json:"headStepId"`
	FirstSeq     int    `json:"firstSeq"`
	StepCount    int    `json:"stepCount"`
	CreatedAt    string `json:"createdAt"`
}
