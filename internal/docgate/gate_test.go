package docgate

import (
	"testing"

	"menusim/internal/sync"
)

func gateWithDocs() *Gate {
	g := NewGate("d2")
	g.Docs["d1"] = &Doc{ID: "d1", Title: "old", Version: 1, Menu: map[string]sync.Item{
		"save": {ID: "save", Label: "保存", Enabled: true},
		"gone": {ID: "gone", Label: "已删", Enabled: true},
	}}
	g.Docs["d2"] = &Doc{ID: "d2", Title: "new", Version: 1, Menu: map[string]sync.Item{
		"save":     {ID: "save", Label: "保存", Enabled: true},
		"disabled": {ID: "disabled", Label: "禁用项", Enabled: false},
	}}
	return g
}

func TestRecoveryAbstractCase(t *testing.T) {
	g := gateWithDocs()
	// materials/cases.json recovery: source d1, active d2, click old:d1/save.
	r := g.Accept(Click{DocID: "d1", OpenID: "old-open", ActionID: "save"})
	if r.OK {
		t.Fatal("old document click must be rejected")
	}
	if r.Reason != ReasonDocMismatch {
		t.Fatalf("reason = %q, want doc_mismatch", r.Reason)
	}
	if g.Docs["d2"].Saves != 0 {
		t.Fatal("d2 must not be saved by the old click")
	}
	if g.Docs["d1"].Saves != 0 {
		t.Fatal("d1 must not execute either while it is not active")
	}

	// A fresh d2 click with a valid session is accepted and counted.
	g.OpenSession(Session{OpenID: "new-open", DocID: "d2", Version: 1})
	r2 := g.Accept(Click{DocID: "d2", OpenID: "new-open", ActionID: "save"})
	if !r2.OK || r2.Reason != ReasonOK {
		t.Fatalf("fresh d2 click should pass: %+v", r2)
	}
	if g.Docs["d2"].Saves != 1 {
		t.Fatalf("d2 saves = %d, want 1", g.Docs["d2"].Saves)
	}

	// Old session id on the active document -> session_stale.
	r3 := g.Validate(Click{DocID: "d2", OpenID: "old-open", ActionID: "save"})
	if r3.Reason != ReasonSessionStale {
		t.Fatalf("reason = %q, want session_stale", r3.Reason)
	}
	if g.Docs["d2"].Saves != 1 {
		t.Fatal("stale session click must not save")
	}
}

func TestRemovedAndDisabledActions(t *testing.T) {
	g := gateWithDocs()
	g.OpenSession(Session{OpenID: "o1", DocID: "d2"})

	r := g.Validate(Click{DocID: "d2", OpenID: "o1", ActionID: "missing"})
	if r.Reason != ReasonActionRemoved {
		t.Fatalf("missing action reason = %q, want action_removed", r.Reason)
	}

	r = g.Validate(Click{DocID: "d2", OpenID: "o1", ActionID: "disabled"})
	if r.Reason != ReasonActionDisabled {
		t.Fatalf("disabled action reason = %q, want action_disabled", r.Reason)
	}

	// Switching active doc clears the trusted session.
	g.SetActive("d1")
	if g.Session != nil {
		t.Fatal("SetActive must clear the menu session")
	}
	r = g.Validate(Click{DocID: "d1", OpenID: "o1", ActionID: "save"})
	if !r.OK {
		t.Fatalf("d1 click after switch with no session should pass doc/action checks: %+v", r)
	}
}
