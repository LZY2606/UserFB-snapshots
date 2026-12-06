// Package protocol defines the wire frame conventions used by the two browser
// sides and the Go relay. The relay treats payloads as opaque JSON and only
// extracts the small set of routing / queue metadata it needs.
package protocol

import "encoding/json"

// Frame type discriminators.
const (
	TypeSnapshot     = "snapshot"         // document -> menu, full structural tree with version
	TypeDelta        = "delta"            // document -> menu, versioned structural incremental
	TypeAvailability = "availability"     // document -> menu, live enabled-state patches
	TypeSnapshotReq  = "snapshot-request" // menu -> document, ask for a full snapshot
	TypeClick        = "click"            // menu/control -> document, an action invocation
	TypeClickResult  = "click-result"     // document -> menu, authoritative re-validation verdict
	TypeMenuOpen     = "menu-open"        // menu -> document, a menu session began
	TypeMenuClose    = "menu-close"       // menu -> document, a menu session ended
	TypeMenuReport   = "menu-report"      // menu -> control, consumer state-machine event
	TypeDocMetrics   = "doc-metrics"      // document -> control, authoritative counters
	TypeControlCmd   = "control-cmd"      // control -> document/menu, scripted operator command
)

// Roles.
const (
	RoleDocument = "document"
	RoleMenu     = "menu"
	RoleControl  = "control"
)

// Meta is the subset of a frame the relay / queue inspects. All other fields
// are forwarded verbatim as raw JSON.
type Meta struct {
	ID          string            `json:"id"`
	Type        string            `json:"type"`
	From        string            `json:"from"`
	To          string            `json:"to"`
	TS          int64             `json:"ts"`
	DocID       string            `json:"docId"`
	Version     int               `json:"version"`
	BaseVersion int               `json:"baseVersion"`
	Ops         []json.RawMessage `json:"ops"`
	Items       []json.RawMessage `json:"items"`
	Updates     []json.RawMessage `json:"updates"`
	ActionID    string            `json:"actionId"`
	OpenID      string            `json:"openId"`
	Command     string            `json:"command"`
}

// ParseMeta extracts routing metadata from a raw frame. It never fails on an
// unknown shape: the relay is a transport, not a schema validator.
func ParseMeta(raw []byte) Meta {
	var m Meta
	_ = json.Unmarshal(raw, &m)
	return m
}

// IsStructurePacket reports whether the frame carries versioned structure that
// goes through the controllable release queue.
func (m Meta) IsStructurePacket() bool {
	return m.From == RoleDocument && (m.Type == TypeDelta || m.Type == TypeSnapshot)
}
