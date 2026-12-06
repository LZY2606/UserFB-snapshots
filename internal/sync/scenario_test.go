package sync_test

import (
	"testing"

	"menusim/internal/docgate"
	"menusim/internal/sync"
)

func menuItems() []sync.Item {
	return []sync.Item{
		{ID: "menu.file", Label: "文件", Kind: "submenu", Order: 0, Enabled: true},
		{ID: "file.save", Label: "保存", Parent: "menu.file", Order: 2, Enabled: true},
		{ID: "file.close", Label: "关闭文档", Parent: "menu.file", Order: 6, Enabled: true},
		{ID: "view.mode.edit", Label: "编辑模式", Parent: "menu.view", Order: 0, CheckGroup: "view.mode", Radio: true, Checked: true, Enabled: true},
		{ID: "view.mode.preview", Label: "预览模式", Parent: "menu.view", Order: 1, CheckGroup: "view.mode", Radio: true, Checked: false, Enabled: true},
		{ID: "menu.view", Label: "视图", Kind: "submenu", Order: 2, Enabled: true},
	}
}

// TestScenarioLossAndReorder drives the exact packet decisions the Node
// scenario scripts and browser menu page make, against the Go reference core.
func TestScenarioLossAndReorder(t *testing.T) {
	t.Run("loss", func(t *testing.T) {
		c := sync.NewConsumer()
		c.ApplySnapshot(sync.Snapshot{DocID: "doc-a", Version: 1, Items: menuItems()})

		// v2 is lost; v3 (base 2) is released alone.
		if ok, _ := c.ApplyDelta(sync.Delta{DocID: "doc-a", Version: 3, BaseVersion: 2, Ops: []sync.Op{
			{Op: "upsert", Item: &sync.Item{ID: "x", Enabled: true}},
		}}); ok {
			t.Fatal("v3 must not apply without v2")
		}
		if c.AppliedVersion != 1 || len(c.Requests) != 1 {
			t.Fatalf("state v=%d requests=%d", c.AppliedVersion, len(c.Requests))
		}
		// Document answers with full snapshot at head v3.
		items := menuItems()
		items = append(items, sync.Item{ID: "v3-new", Label: "新", Enabled: true})
		if !c.ApplySnapshot(sync.Snapshot{DocID: "doc-a", Version: 3, Items: items}) {
			t.Fatal("recovery snapshot failed invariant")
		}
		if c.AppliedVersion != 3 {
			t.Fatalf("recovered v=%d", c.AppliedVersion)
		}
	})

	t.Run("reorder", func(t *testing.T) {
		c := sync.NewConsumer()
		c.ApplySnapshot(sync.Snapshot{DocID: "doc-a", Version: 1, Items: menuItems()})

		// Release v3 first (base 2 != 1).
		if ok, reason := c.ApplyDelta(sync.Delta{DocID: "doc-a", Version: 3, BaseVersion: 2}); ok {
			t.Fatal("v3 out of order applied")
		} else if reason != "gap" {
			t.Fatalf("reason=%s", reason)
		}
		// Late v2 closes the chain.
		if ok, _ := c.ApplyDelta(sync.Delta{DocID: "doc-a", Version: 2, BaseVersion: 1, Ops: []sync.Op{
			{Op: "upsert", Item: &sync.Item{ID: "file.save", Label: "保存", Parent: "menu.file", Order: 2, Enabled: true}},
		}}); !ok {
			t.Fatal("chained v2 should apply")
		}
		if c.AppliedVersion != 2 {
			t.Fatalf("v=%d want 2", c.AppliedVersion)
		}
		// v4 now mismatches (base 3 != 2).
		if ok, _ := c.ApplyDelta(sync.Delta{DocID: "doc-a", Version: 4, BaseVersion: 3}); ok {
			t.Fatal("v4 out of order applied")
		}
		// Snapshot convergence at v4.
		if !c.ApplySnapshot(sync.Snapshot{DocID: "doc-a", Version: 4, Items: menuItems()}) {
			t.Fatal("snapshot v4 failed")
		}
		if c.AppliedVersion != 4 {
			t.Fatalf("final v=%d want 4", c.AppliedVersion)
		}
	})
}

// TestScenarioDeleteWhileOpenAndDocSwitch combines the frozen consumer with the
// document-side gate to prove the click safety rules end to end in Go.
func TestScenarioDeleteWhileOpenAndDocSwitch(t *testing.T) {
	c := sync.NewConsumer()
	c.ApplySnapshot(sync.Snapshot{DocID: "doc-a", Version: 1, Items: menuItems()})
	c.Open("open-a-1")

	// Document deletes file.close while the menu is open: structural v2.
	current := menuItems()
	remaining := make([]sync.Item, 0, len(current))
	for _, it := range current {
		if it.ID != "file.close" {
			remaining = append(remaining, it)
		}
	}
	// Consumer reconciles the delta (remove op) but keeps the frozen render.
	if ok, _ := c.ApplyDelta(sync.Delta{DocID: "doc-a", Version: 2, BaseVersion: 1, Ops: []sync.Op{
		{Op: "remove", ID: "file.close"},
	}}); !ok {
		t.Fatal("delete delta should apply to reconciled tree")
	}
	if _, frozenHas := c.FrozenTree["file.close"]; !frozenHas {
		t.Fatal("frozen render must still contain file.close while open")
	}
	click, ok := c.Click("file.close")
	if !ok || click.ActionID != "file.close" || click.OpenID != "open-a-1" {
		t.Fatalf("frozen click resolution failed: %+v ok=%v", click, ok)
	}

	// Document gate holds the CURRENT tree (file.close gone) and the session.
	g := docgate.NewGate("doc-a")
	g.Docs["doc-a"] = &docgate.Doc{ID: "doc-a", Version: 2, Menu: map[string]sync.Item{}}
	for _, it := range remaining {
		g.Docs["doc-a"].Menu[it.ID] = it
	}
	g.OpenSession(docgate.Session{OpenID: "open-a-1", DocID: "doc-a", Version: 1})
	r := g.Accept(docgate.Click{DocID: "doc-a", OpenID: "open-a-1", ActionID: "file.close"})
	if r.OK || r.Reason != docgate.ReasonActionRemoved {
		t.Fatalf("deleted-action click verdict = %+v", r)
	}
	if len(g.Executed) != 0 {
		t.Fatalf("rejected click must not be recorded as executed: %v", g.Executed)
	}
	c.Close()
	for _, it := range c.RenderRows() {
		if it.ID == "file.close" {
			t.Fatal("after close the deleted action must be gone from render")
		}
	}

	// ---- Document switch: old late click must not touch doc-b ----
	g.SetActive("doc-b")
	g.Docs["doc-b"] = &docgate.Doc{ID: "doc-b", Version: 1, Menu: map[string]sync.Item{
		"file.save": {ID: "file.save", Label: "保存", Enabled: true},
	}}
	old := g.Accept(docgate.Click{DocID: "doc-a", OpenID: "open-a-1", ActionID: "file.save"})
	if old.OK || old.Reason != docgate.ReasonDocMismatch {
		t.Fatalf("old doc click = %+v", old)
	}
	if g.Docs["doc-b"].Saves != 0 {
		t.Fatal("doc-b must not be saved by old click")
	}
	g.OpenSession(docgate.Session{OpenID: "open-b-1", DocID: "doc-b", Version: 1})
	fresh := g.Accept(docgate.Click{DocID: "doc-b", OpenID: "open-b-1", ActionID: "file.save"})
	if !fresh.OK || g.Docs["doc-b"].Saves != 1 {
		t.Fatalf("fresh doc-b click should save once: %+v saves=%d", fresh, g.Docs["doc-b"].Saves)
	}
	stale := g.Validate(docgate.Click{DocID: "doc-b", OpenID: "open-a-1", ActionID: "file.save"})
	if stale.Reason != docgate.ReasonSessionStale {
		t.Fatalf("stale session verdict = %+v", stale)
	}
	if g.Docs["doc-b"].Saves != 1 {
		t.Fatal("stale session click must not add a save")
	}
}
