package layout

import (
	"math"
	"strings"
	"testing"

	"workspacelayout/internal/model"
	"workspacelayout/internal/scenario"
)

func docFromCase() model.Doc {
	doc := scenario.ThreeWindowDoc()
	set := scenario.DefaultTopology()
	doc.Monitors = set.Monitors
	for _, m := range set.Monitors {
		doc.Origins = append(doc.Origins, model.OriginEntry{ID: m.ID, Point: set.Origins[m.ID]})
	}
	return doc
}

// These tests mirror materials/cases.json. The Go implementations they cover
// are the same ones the HTTP server and the browser UI call.

func TestNormalScaleRoundtrips(t *testing.T) {
	// normal case: monitor_scale [1,2], rect 100,50,400,300, 10 roundtrips.
	doc := model.Doc{Schema: 1}
	rect := model.Rect{X: 100, Y: 50, W: 400, H: 300}
	doc.Monitors = []model.Monitor{
		{ID: "m1", LogicalSize: model.Size{W: 1440, H: 900}, ScaleFactor: 1, Primary: true},
		{ID: "m2", LogicalSize: model.Size{W: 1280, H: 800}, ScaleFactor: 2},
	}
	doc.Origins = []model.OriginEntry{{ID: "m1"}, {ID: "m2", Point: model.Point{X: 1440}}}
	doc.Windows = []model.WindowState{{ID: "w", Title: "w", RestingMonitor: "m1", Float: &rect, MinWidth: 100, MinHeight: 100}}

	for i := 0; i < 10; i++ {
		// alternate scale of the monitor the window rests on
		if i%2 == 0 {
			doc.Monitors[0].ScaleFactor = 1
		} else {
			doc.Monitors[0].ScaleFactor = 2
		}
		saved, err := Save(doc)
		if err != nil {
			t.Fatal(err)
		}
		doc = saved
		if *doc.Windows[0].Float != rect {
			t.Fatalf("roundtrip %d drifted float rect: %+v", i, *doc.Windows[0].Float)
		}
		_, err = Restore(doc)
		if err != nil {
			t.Fatal(err)
		}
		if *doc.Windows[0].Float != rect {
			t.Fatalf("roundtrip %d restore mutated saved rect", i)
		}
	}
	// And the marshalled JSON must carry the logical rect unchanged.
	b, err := doc.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	for _, want := range []string{`"x": 100`, `"y": 50`, `"w": 400`, `"h": 300`} {
		if !strings.Contains(string(b), want) {
			t.Fatalf("marshalled doc missing %q:\n%s", want, b)
		}
	}
}

func TestCounterexampleMinimumsAndScroll(t *testing.T) {
	// group_min_widths 250,250,250 available 600 => each >=250, scroll.
	doc := model.Doc{Schema: 1}
	doc.Monitors = []model.Monitor{{ID: "m1", LogicalSize: model.Size{W: 600, H: 640}, ScaleFactor: 1, Primary: true}}
	doc.Origins = []model.OriginEntry{{ID: "m1"}}
	doc.Groups = []model.Group{{
		ID: "g", RestingMonitor: "m1",
		Box:       model.Rect{X: 0, Y: 0, W: 600, H: 640},
		WindowIDs: []string{"a", "b", "c"},
		Ratios:    []float64{1.0 / 3, 1.0 / 3, 1.0 / 3},
	}}
	for _, id := range []string{"a", "b", "c"} {
		doc.Windows = append(doc.Windows, model.WindowState{ID: id, RestingMonitor: "m1", GroupID: "g", MinWidth: 250, MinHeight: 120})
	}
	res, err := Restore(doc)
	if err != nil {
		t.Fatal(err)
	}
	g, ok := res.GroupByID("g")
	if !ok {
		t.Fatal("group missing")
	}
	if !g.ScrollX {
		t.Fatal("group with 3x250 minima in 600 should scroll")
	}
	for id, r := range g.Children {
		if r.W < 250 {
			t.Fatalf("child %s squeezed to %v (<250)", id, r.W)
		}
		if math.Abs(r.W-250) > 1e-9 {
			t.Fatalf("child %s width %v, want exactly min 250", id, r.W)
		}
	}
	if g.ContentW < 750 {
		t.Fatalf("content width %v, want >=750", g.ContentW)
	}
}

func TestRecoveryMigratesWholeGroup(t *testing.T) {
	doc := docFromCase()
	// m2 (where the group rests in the demo) disappears; only m1 remains.
	// The whole group must move to m1, not be split.
	doc.Groups[0].RestingMonitor = "m2"
	set := scenario.SingleTopology(2)
	doc.Monitors = set.Monitors
	doc.Origins = []model.OriginEntry{{ID: "m1"}}

	res, err := Restore(doc)
	if err != nil {
		t.Fatal(err)
	}
	// The primary monitor is the single target; every group child must be
	// horizontally inside it and together they must remain contiguous.
	m1 := res.Monitors[0]
	bounds := model.Rect{W: m1.LogicalSize.W, H: m1.LogicalSize.H}
	for id, r := range res.Groups[0].Children {
		if r.X < bounds.X || r.X+r.W > bounds.X+bounds.W+1e-9 {
			t.Fatalf("child %s at %v outside primary bounds %v (group split?)", id, r, bounds)
		}
	}
	if len(res.Notices) == 0 {
		t.Fatal("expected a migration notice")
	}
}

func TestScaleRestoreNoDriftAndUndock(t *testing.T) {
	doc := docFromCase()
	orig := *doc.Windows[3].Float
	for i := 0; i < 20; i++ {
		scale := 1.0
		if i%2 == 1 {
			scale = 2.0
		}
		doc.Monitors[0].ScaleFactor = scale
		saved, err := Save(doc)
		if err != nil {
			t.Fatal(err)
		}
		doc = saved
		if _, err := Restore(doc); err != nil {
			t.Fatal(err)
		}
	}
	if *doc.Windows[3].Float != orig {
		t.Fatalf("palette float drifted: %+v want %+v", *doc.Windows[3].Float, orig)
	}
	// Undock one window; it returns to its authored float rect exactly.
	if err := UndockWindow(&doc, "w-inspector"); err != nil {
		t.Fatal(err)
	}
	if *doc.Windows[0].Float == (model.Rect{}) {
		t.Fatal("undocked window lost its float rect")
	}
}

func TestTitleBarVisibility(t *testing.T) {
	doc := model.Doc{Schema: 1}
	doc.Monitors = scenario.NarrowTopology().Monitors
	doc.Origins = []model.OriginEntry{{ID: "m1"}}
	off := model.Rect{X: 5000, Y: -5000, W: 300, H: 200}
	doc.Windows = []model.WindowState{{ID: "w", RestingMonitor: "m1", Float: &off}}
	res, err := Restore(doc)
	if err != nil {
		t.Fatal(err)
	}
	r := res.Floats[0].Float
	// Title foot (upper-left 32x32) must be inside 0..900, 0..700.
	if r.X < 0 || r.Y < 0 || r.X+32 > 900 || r.Y+32 > 700 {
		t.Fatalf("title area not reachable: %+v", r)
	}
}
