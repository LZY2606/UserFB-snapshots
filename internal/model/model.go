// Package model defines the persisted domain objects of the prototype
// orchestration/player: prototypes (pages, buttons, variables, conditional
// jumps), playback sessions (an immutable event tree) and the local device
// request collector.
package model

import "fmt"

// VarType is the only two value kinds the prototype language supports.
type VarType string

const (
	Int  VarType = "int"
	Bool VarType = "bool"
)

// Value is a typed int/bool scalar. Keeping an explicit type tag avoids the
// float64 ambiguity of decoding into any. Zero values are always serialized.
type Value struct {
	Type VarType `json:"type"`
	Int  int64   `json:"int"`
	Bool bool    `json:"bool"`
}

func IntValue(v int64) Value { return Value{Type: Int, Int: v} }
func BoolValue(v bool) Value { return Value{Type: Bool, Bool: v} }

func (v Value) String() string {
	if v.Type == Bool {
		return fmt.Sprintf("%t", v.Bool)
	}
	return fmt.Sprintf("%d", v.Int)
}

// Variable declaration. Defaults are applied when a playback session starts.
type Variable struct {
	Name    string  `json:"name"`
	Type    VarType `json:"type"`
	Default Value   `json:"default"`
}

// Action kinds allowed on a button. Nothing else is expressible by design.
const (
	ActionSet     = "set"     // set an int/bool variable to an expression
	ActionJump    = "jump"    // jump to another page, optionally guarded
	ActionRequest = "request" // emit a simulated device request with a unique ID
)

// Action is one ordered step of a button.
//
//	set:     Var + Expr
//	jump:    Target (+ optional Guard)
//	request: Request (the simulated request type name)
type Action struct {
	Kind    string `json:"kind"`
	Var     string `json:"var,omitempty"`
	Expr    string `json:"expr,omitempty"`
	Target  string `json:"target,omitempty"`
	Guard   string `json:"guard,omitempty"`
	Request string `json:"request,omitempty"`
}

type Button struct {
	ID      string   `json:"id"`
	Label   string   `json:"label"`
	Actions []Action `json:"actions"`
}

type Page struct {
	ID      string   `json:"id"`
	Title   string   `json:"title"`
	Body    string   `json:"body"`
	Buttons []Button `json:"buttons"`
}

type Prototype struct {
	ID        string     `json:"id"`
	Name      string     `json:"name"`
	StartPage string     `json:"start_page"`
	Variables []Variable `json:"variables"`
	Pages     []Page     `json:"pages"`
}

// RequestRecord is one entry of the local simulated-device request collector.
// A record is created exactly once, when a request action fires. Rewind,
// replay and reopening a session never create records.
type RequestRecord struct {
	ID          string `json:"id"`
	Type        string `json:"type"`
	SessionID   string `json:"session_id"`
	NodeID      string `json:"node_id"`
	FiredAt     string `json:"fired_at"`
	Confirmed   bool   `json:"confirmed"`
	ConfirmedAt string `json:"confirmed_at,omitempty"`
}

// Node is an immutable step in a session's event tree. It stores the page and
// full variable snapshot at that step, so rewinding is just moving a pointer
// and old branches can never leak state into a new branch.
type Node struct {
	ID          string           `json:"id"`
	ParentID    string           `json:"parent_id"`
	Depth       int              `json:"depth"`
	PageID      string           `json:"page_id"`
	Vars        map[string]Value `json:"vars"`
	ButtonID    string           `json:"button_id"`
	ButtonLabel string           `json:"button_label"`
	RequestIDs  []string         `json:"request_ids"`
	Children    []string         `json:"children"`
	CreatedAt   string           `json:"created_at"`
}

// Session is one playback: a tree of nodes plus the currently viewed node.
type Session struct {
	ID          string           `json:"id"`
	PrototypeID string           `json:"prototype_id"`
	RootID      string           `json:"root_id"`
	CurrentID   string           `json:"current_id"`
	Nodes       map[string]*Node `json:"nodes"`
	CreatedAt   string           `json:"created_at"`
}

// ActivePath returns node IDs from the root to the currently viewed node.
func (s *Session) ActivePath() []string {
	path := []string{}
	cur := s.CurrentID
	for cur != "" {
		n, ok := s.Nodes[cur]
		if !ok {
			break
		}
		path = append(path, cur)
		cur = n.ParentID
	}
	for i, j := 0, len(path)-1; i < j; i, j = i+1, j-1 {
		path[i], path[j] = path[j], path[i]
	}
	return path
}
