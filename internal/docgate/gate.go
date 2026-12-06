// Package docgate is the document-side authority for click validation. The
// document page owns the current menu tree and re-checks every click against
// its CURRENT state: a late click from an old document, a stale menu session,
// a deleted action or a disabled action is rejected here, regardless of what
// the menu side rendered.
package docgate

import "menusim/internal/sync"

// Rejection reasons (stable codes shared with the browser implementation).
const (
	ReasonOK             = "ok"
	ReasonDocMismatch    = "doc_mismatch"
	ReasonSessionStale   = "session_stale"
	ReasonActionRemoved  = "action_removed"
	ReasonActionDisabled = "action_disabled"
)

// Doc is the per-document authoritative menu state used by the gate.
type Doc struct {
	ID      string
	Title   string
	Version int
	Menu    map[string]sync.Item

	// Counters prove whether an action actually took effect.
	Saves   int
	Actions int
}

// Session is the menu-open context the document currently trusts.
type Session struct {
	OpenID  string
	DocID   string
	Version int
}

// Click is the inbound click frame context.
type Click struct {
	DocID         string
	OpenID        string
	ActionID      string
	RenderVersion int
}

// Result is the authoritative verdict sent back to the menu.
type Result struct {
	OK       bool   `json:"ok"`
	Reason   string `json:"reason"`
	Message  string `json:"message"`
	DocID    string `json:"docId"`
	ActionID string `json:"actionId"`
	OpenID   string `json:"openId"`
}

// Gate holds the active document and the trusted menu session.
type Gate struct {
	ActiveDocID string
	Docs        map[string]*Doc
	Session     *Session
	// Executed records accepted action IDs in order (for test assertions).
	Executed []string
}

func NewGate(activeDocID string) *Gate {
	return &Gate{ActiveDocID: activeDocID, Docs: map[string]*Doc{}}
}

// SetActive switches the active document. Any old menu session is no longer
// trusted: late clicks carrying the old doc context fail at the doc check.
func (g *Gate) SetActive(docID string) {
	g.ActiveDocID = docID
	g.Session = nil
}

// OpenSession records the menu session reported by the menu side.
func (g *Gate) OpenSession(s Session) {
	g.Session = &s
}

// CloseSession clears the trusted session if it matches.
func (g *Gate) CloseSession(openID string) {
	if g.Session != nil && g.Session.OpenID == openID {
		g.Session = nil
	}
}

// Validate re-checks a click against current state. It never resolves actions
// by array index: lookup is by stable action ID in the current document map.
func (g *Gate) Validate(c Click) Result {
	base := Result{DocID: c.DocID, ActionID: c.ActionID, OpenID: c.OpenID}

	if c.DocID != g.ActiveDocID {
		base.Reason = ReasonDocMismatch
		base.Message = "点击来自非活动文档 " + c.DocID + "，当前活动文档是 " + g.ActiveDocID
		return base
	}
	if g.Session != nil && c.OpenID != "" && c.OpenID != g.Session.OpenID {
		base.Reason = ReasonSessionStale
		base.Message = "菜单会话 " + c.OpenID + " 已失效，当前会话是 " + g.Session.OpenID
		return base
	}
	doc, ok := g.Docs[c.DocID]
	if !ok {
		base.Reason = ReasonDocMismatch
		base.Message = "文档 " + c.DocID + " 不存在"
		return base
	}
	item, ok := doc.Menu[c.ActionID]
	if !ok {
		base.Reason = ReasonActionRemoved
		base.Message = "动作 " + c.ActionID + " 已从当前菜单删除"
		return base
	}
	if !item.Enabled {
		base.Reason = ReasonActionDisabled
		base.Message = "动作 " + c.ActionID + " 当前不可用"
		return base
	}
	base.OK = true
	base.Reason = ReasonOK
	base.Message = "文档当前状态接受动作 " + c.ActionID
	return base
}

// Accept validates and, when accepted, records the execution on the document.
// The caller performs the real document effect; this keeps the gate focused on
// the safety decision while tests can assert counters. Both the concrete
// "file.save" id and the abstract materials id "save" count as save actions.
func (g *Gate) Accept(c Click) Result {
	r := g.Validate(c)
	if r.OK {
		if doc, ok := g.Docs[c.DocID]; ok {
			doc.Actions++
			if c.ActionID == "file.save" || c.ActionID == "save" {
				doc.Saves++
			}
		}
		g.Executed = append(g.Executed, c.DocID+"/"+c.ActionID)
	}
	return r
}
