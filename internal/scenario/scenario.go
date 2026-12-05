// Package scenario builds the deterministic demo workspace and simulated
// monitor topologies used by the HTTP API, the browser UI and the tests.
//
// All coordinates are logical pixels. Scale factors only affect rendering
// (CSS pixel -> device pixel) and never enter saved rects.
package scenario

import (
	"math"

	"workspacelayout/internal/model"
)

// Widths used by the three-window dock demo. They deliberately exceed the
// primary monitor width so the scrolling/minimum-width rule is visible.
const (
	DemoMinWidth  = 250.0
	DemoMinHeight = 120.0
)

// ThreeWindowDoc returns the canonical demo: three 250px-minimum windows docked
// left to right in one group, plus one independent window.
func ThreeWindowDoc() model.Doc {
	doc := model.Doc{Schema: 1}
	windows := []model.WindowState{
		{ID: "w-inspector", Title: "Inspector", RestingMonitor: "m2", MinWidth: 250, MinHeight: DemoMinHeight, GroupID: "g-main"},
		{ID: "w-layers", Title: "Layers", RestingMonitor: "m2", MinWidth: 250, MinHeight: DemoMinHeight, GroupID: "g-main"},
		{ID: "w-canvas", Title: "Canvas", RestingMonitor: "m2", MinWidth: 250, MinHeight: DemoMinHeight, GroupID: "g-main"},
		{ID: "w-palette", Title: "Palette", RestingMonitor: "m1", MinWidth: 220, MinHeight: 140},
	}
	// Every window keeps the independent rect it had before docking, so
	// undocking restores it exactly. Rectangles live on the single logical
	// workspace plane, so a window resting on m2 uses m2's origin (1440).
	pal := model.Rect{X: 120, Y: 90, W: 360, H: 260}
	windows[3].Float = &pal
	floats := []model.Rect{
		{X: 1460, Y: 120, W: 420, H: 300},
		{X: 1560, Y: 200, W: 380, H: 280},
		{X: 1660, Y: 280, W: 420, H: 320},
	}
	for i := 0; i < 3; i++ {
		f := floats[i]
		windows[i].Float = &f
	}
	doc.Windows = windows
	doc.Groups = []model.Group{{
		ID:             "g-main",
		RestingMonitor: "m2",
		Box:            model.Rect{X: 1460, Y: 72, W: 900, H: 520},
		WindowIDs:      []string{"w-inspector", "w-layers", "w-canvas"},
		Ratios:         []float64{1.0 / 3, 1.0 / 3, 1.0 / 3},
	}}
	return doc
}

// DefaultTopology is a laptop-class 1440x900 primary and a 1280x800 secondary
// at 200%.
func DefaultTopology() model.MonitorSet {
	return model.MonitorSet{
		Monitors: []model.Monitor{
			{ID: "m1", LogicalSize: model.Size{W: 1440, H: 900}, ScaleFactor: 1, Primary: true},
			{ID: "m2", LogicalSize: model.Size{W: 1280, H: 800}, ScaleFactor: 2},
		},
		Origins: map[string]model.Point{
			"m1": {X: 0, Y: 0},
			"m2": {X: 1440, Y: 0},
		},
	}
}

// SingleTopology is the primary monitor alone (with the secondary unplugged).
func SingleTopology(scale float64) model.MonitorSet {
	if scale <= 0 {
		scale = 1
	}
	return model.MonitorSet{
		Monitors: []model.Monitor{
			{ID: "m1", LogicalSize: model.Size{W: 1440, H: 900}, ScaleFactor: scale, Primary: true},
		},
		Origins: map[string]model.Point{"m1": {X: 0, Y: 0}},
	}
}

// NarrowTopology keeps the primary but makes it narrow (900px). The three
// 250px windows (750px + gaps) then overflow and must scroll rather than
// be squeezed to zero.
func NarrowTopology() model.MonitorSet {
	return model.MonitorSet{
		Monitors: []model.Monitor{
			{ID: "m1", LogicalSize: model.Size{W: 900, H: 700}, ScaleFactor: 1, Primary: true},
		},
		Origins: map[string]model.Point{"m1": {X: 0, Y: 0}},
	}
}

// SmallTopology is smaller than the group's total minimum width (600),
// forcing horizontal scroll in the demo group.
func SmallTopology() model.MonitorSet {
	return model.MonitorSet{
		Monitors: []model.Monitor{
			{ID: "m1", LogicalSize: model.Size{W: 600, H: 640}, ScaleFactor: 1, Primary: true},
		},
		Origins: map[string]model.Point{"m1": {X: 0, Y: 0}},
	}
}

// ScaleTopology returns the default topology with the primary's DIP scale
// changed to scale.
func ScaleTopology(scale float64) model.MonitorSet {
	if scale <= 0 {
		scale = 1
	}
	set := DefaultTopology()
	set.Monitors[0].ScaleFactor = scale
	return set
}

// ThreeWindowGeometry is a pure function mirroring the layout contract: it
// computes child widths from ratios and minima for a given available width.
// It is used by the browser demo to preview divider math and by the tests as
// an independent oracle.
func ThreeWindowGeometry(available float64, ratios, minima []float64) []float64 {
	n := len(ratios)
	widths := make([]float64, n)
	sumMin := 0.0
	for i := 0; i < n; i++ {
		sumMin += minima[i]
	}
	if available < sumMin {
		copy(widths, minima)
		return widths
	}
	extra := available - sumMin
	sumRatio := 0.0
	for i := 0; i < n; i++ {
		sumRatio += ratios[i]
	}
	for i := 0; i < n; i++ {
		widths[i] = minima[i] + extra*ratios[i]/sumRatio
	}
	return widths
}

// RoundLogical rounds a logical coordinate to the nearest whole pixel. The
// server uses this when converting user pointer coordinates; it never applies
// a DIP scale.
func RoundLogical(v float64) float64 {
	return math.Round(v*1000) / 1000
}
