// Package layout converts persisted (logical-pixel) workspace state into the
// concrete rectangles a client can draw, repairing stale or impossible state
// on the way.
//
// The invariants enforced here are the public behaviour contract:
//
//   - Saved rectangles are logical pixels. A change of monitor scale factor
//     never changes them (no drift across save/restore cycles).
//   - If a group's resting monitor disappeared, the whole group moves to the
//     primary monitor as ONE unit. It is never split across monitors.
//   - A group whose required width exceeds the available width keeps every
//     child at its minimum width (never zero) and becomes horizontally
//     scrollable.
//   - A group too tall for the available height keeps every child at its
//     minimum height and scrolls vertically too.
//   - Every independent window keeps at least a 32x32 draggable title area
//     inside the primary monitor's logical area.
package layout

import (
	"fmt"
	"math"
	"sort"

	"workspacelayout/internal/model"
)

// GroupResult is the laid-out dock group.
type GroupResult struct {
	Group     model.Group `json:"group"`
	Bounds    model.Rect  `json:"bounds"`
	Contained model.Rect  `json:"contained"`
	ScrollX   bool        `json:"scroll_x"`
	ScrollY   bool        `json:"scroll_y"`
	ContentW  float64     `json:"content_w"`
	ContentH  float64     `json:"content_h"`
	// Children are absolute logical rects; they live in group-local space at
	// Bounds.X/Bounds.Y + their offset.
	Children map[string]model.Rect `json:"children"`
}

// WindowResult is one laid-out window. Docked windows are listed in Groups;
// independent windows get a Float rect here.
type WindowResult struct {
	ID    string     `json:"id"`
	Float model.Rect `json:"rect"`
}

// Result is the complete layout restitution.
type Result struct {
	Monitors []model.MonitorView `json:"monitors"`
	Groups   []GroupResult       `json:"groups"`
	Floats   []WindowResult      `json:"floats"`
	Notices  []string            `json:"notices"`
}

// GroupByID finds a layout group.
func (r Result) GroupByID(id string) (GroupResult, bool) {
	for _, g := range r.Groups {
		if g.Group.ID == id {
			return g, true
		}
	}
	return GroupResult{}, false
}

// FloatByID finds an independent window layout.
func (r Result) FloatByID(id string) (WindowResult, bool) {
	for _, w := range r.Floats {
		if w.ID == id {
			return w, true
		}
	}
	return WindowResult{}, false
}

// inset keeps the window's rect inside monitor bounds while preserving at
// least a 32x32 title bar inside the monitor. It is used for independent
// windows only, so a standalone window can never end up "thrown off screen".
func inset(r model.Rect, bounds model.Rect, minW, minH float64) model.Rect {
	if minW < model.MinWindowW {
		minW = model.MinWindowW
	}
	if minH < model.MinWindowH {
		minH = model.MinWindowH
	}
	if r.W < minW {
		r.W = minW
	}
	if r.H < minH {
		r.H = minH
	}
	if r.W < model.TitleFooterW {
		r.W = model.TitleFooterW
	}
	if r.H < model.TitleFooterH {
		r.H = model.TitleFooterH
	}
	// When the window fits, keep it fully inside the monitor. When it is
	// larger than the monitor, only its title strip is strictly required.
	if r.W <= bounds.W {
		if r.X < bounds.X {
			r.X = bounds.X
		}
		if r.X+r.W > bounds.X+bounds.W {
			r.X = bounds.X + bounds.W - r.W
		}
	} else {
		if r.X > bounds.X+bounds.W-model.TitleFooterW {
			r.X = bounds.X + bounds.W - model.TitleFooterW
		}
		if r.X < bounds.X {
			r.X = bounds.X
		}
	}
	if r.H <= bounds.H {
		if r.Y < bounds.Y {
			r.Y = bounds.Y
		}
		if r.Y+r.H > bounds.Y+bounds.H {
			r.Y = bounds.Y + bounds.H - r.H
		}
	} else {
		if r.Y > bounds.Y+bounds.H-model.TitleFooterH {
			r.Y = bounds.Y + bounds.H - model.TitleFooterH
		}
		if r.Y < bounds.Y {
			r.Y = bounds.Y
		}
	}
	return r
}

// FloatDefault builds the geometry for an independent window that has no
// saved float rect (or whose saved rect is unusable).
func FloatDefault(id string, bounds model.Rect) model.Rect {
	w := model.DefaultWinW
	h := model.DefaultWinH
	if w > bounds.W {
		w = bounds.W
	}
	if h > bounds.H {
		h = bounds.H
	}
	return inset(model.Rect{X: bounds.X + 80, Y: bounds.Y + 64, W: w, H: h}, bounds, 0, 0)
}

// normalizeDoc repairs structural problems (duplicate/missing ratios, groups
// with vanishing children) before layout so a damaged file still restores.
func normalizeDoc(doc *model.Doc) {
	// Deduplicate windows and ensure they have sensible minima.
	seen := map[string]bool{}
	windows := doc.Windows[:0]
	for _, w := range doc.Windows {
		if w.ID == "" || seen[w.ID] {
			continue
		}
		seen[w.ID] = true
		if w.MinWidth < model.MinWindowW {
			w.MinWidth = model.MinWindowW
		}
		if w.MinHeight < model.MinWindowH {
			w.MinHeight = model.MinWindowH
		}
		// A window must always expose a 32x32 draggable title strip, so its
		// minimum cannot be smaller than that in either axis.
		if w.MinWidth < model.TitleFooterW {
			w.MinWidth = model.TitleFooterW
		}
		if w.MinHeight < model.TitleFooterH {
			w.MinHeight = model.TitleFooterH
		}
		w.MinWidth = math.Ceil(w.MinWidth)
		w.MinHeight = math.Ceil(w.MinHeight)
		windows = append(windows, w)
	}
	doc.Windows = windows

	byID := map[string]model.WindowState{}
	for _, w := range doc.Windows {
		byID[w.ID] = w
	}

	groups := doc.Groups[:0]
	for _, g := range doc.Groups {
		// Keep only windows that exist and belong to this group only once.
		ids := make([]string, 0, len(g.WindowIDs))
		for _, id := range g.WindowIDs {
			w, ok := byID[id]
			if !ok || w.GroupID != g.ID {
				continue
			}
			ids = append(ids, id)
		}
		if len(ids) == 0 {
			// Group lost all its members; drop it from the document. Windows
			// were assigned to this group but no longer exist in it: they
			// become independent with their float rect.
			continue
		}
		// Ratios aligned with the surviving children, renormalized.
		ratios := make([]float64, len(ids))
		aligned := len(g.Ratios) == len(g.WindowIDs)
		for i := range ratios {
			ratios[i] = 1
		}
		if aligned {
			collected := make([]float64, 0, len(ids))
			for i, id := range g.WindowIDs {
				w, ok := byID[id]
				if !ok || w.GroupID != g.ID {
					continue
				}
				r := g.Ratios[i]
				if r <= 0 || math.IsNaN(r) || math.IsInf(r, 0) {
					r = 1
				}
				collected = append(collected, r)
			}
			if len(collected) == len(ids) {
				ratios = collected
			}
		}
		sum := 0.0
		for _, r := range ratios {
			sum += r
		}
		if sum <= 0 {
			for i := range ratios {
				ratios[i] = 1
			}
			sum = float64(len(ratios))
		}
		for i := range ratios {
			ratios[i] /= sum
		}
		if g.Box.W < 1 {
			g.Box.W = 1
		}
		if g.Box.H < 1 {
			g.Box.H = 1
		}
		g.WindowIDs = ids
		g.Ratios = ratios
		groups = append(groups, g)
	}
	doc.Groups = groups

	// Any window claiming a missing group becomes independent and its docked
	// rect turns into its float geometry.
	groupIDs := map[string]bool{}
	for _, g := range doc.Groups {
		groupIDs[g.ID] = true
	}
	for i := range doc.Windows {
		w := &doc.Windows[i]
		if w.GroupID != "" && !groupIDs[w.GroupID] {
			w.GroupID = ""
			w.Docked = nil
			if w.Float == nil {
				w.Float = &model.Rect{X: 100, Y: 100, W: model.DefaultWinW, H: model.DefaultWinH}
			}
		}
	}
}

// Save validates and normalizes a document before it is written to disk.
// Layout is not applied here: saved coordinates are logical values and are
// never scaled or rasterized.
func Save(doc model.Doc) (model.Doc, error) {
	normalizeDoc(&doc)
	if len(doc.Windows) == 0 {
		// An empty workspace is legal.
		doc.Windows = []model.WindowState{}
	}
	return doc, nil
}

// PrimaryBounds returns the primary monitor's logical rect.
func PrimaryBounds(set model.MonitorSet) model.Rect {
	m, ok := set.Primary()
	if !ok {
		return model.Rect{}
	}
	return set.Bounds(m)
}

// Restore computes a drawable layout for the document.
//
// Groups and windows remember the monitor they rest on. When that monitor is
// missing, the whole group migrates to the primary monitor at once; independent
// windows follow the same rule individually. Saved rects are never rewritten.
func Restore(doc model.Doc) (Result, error) {
	normalizeDoc(&doc)
	set, err := doc.MonitorSet()
	if err != nil {
		return Result{}, err
	}
	res := Result{Monitors: set.View(), Notices: []string{}}

	byID := map[string]model.WindowState{}
	for _, w := range doc.Windows {
		byID[w.ID] = w
	}

	for _, g := range doc.Groups {
		if err := g.Validate(); err != nil {
			return Result{}, err
		}
		m, ok := set.Monitor(g.RestingMonitor)
		migrated := false
		if !ok {
			m, _ = set.Primary()
			migrated = true
		}
		bounds := set.Bounds(m)
		gr := layoutGroup(g, bounds, byID, migrated)
		if migrated {
			res.Notices = append(res.Notices, fmt.Sprintf("group %s: resting monitor %q is gone, migrated whole group to primary monitor %s", g.ID, g.RestingMonitor, m.ID))
		}
		res.Groups = append(res.Groups, gr)
	}

	for _, w := range doc.Windows {
		if w.GroupID != "" {
			if g, ok := res.GroupByID(w.GroupID); ok && g.hasChild(w.ID) {
				continue
			}
			// normalizeDoc should have corrected this; be defensive.
			w.GroupID = ""
		}
		m, ok := set.Monitor(w.RestingMonitor)
		if !ok {
			m, _ = set.Primary()
		}
		bounds := set.Bounds(m)
		var r model.Rect
		if w.Float != nil {
			r = *w.Float
		} else {
			r = FloatDefault(w.ID, bounds)
		}
		r = inset(r, bounds, w.MinWidth, w.MinHeight)
		res.Floats = append(res.Floats, WindowResult{ID: w.ID, Float: r})
	}

	// Stable output order for deterministic clients/tests.
	sort.Slice(res.Floats, func(i, j int) bool { return res.Floats[i].ID < res.Floats[j].ID })
	sort.Slice(res.Groups, func(i, j int) bool { return res.Groups[i].Group.ID < res.Groups[j].Group.ID })
	if res.Groups == nil {
		res.Groups = []GroupResult{}
	}
	return res, nil
}

// layoutGroup lays out a dock group on the given monitor.
//
// Children share the group Box's width according to Ratios. The sum of minimum
// widths is the hard floor: if it cannot fit, every child keeps its minimum and
// ScrollX/ScrollY are enabled. No child is ever reduced to zero width or
// dropped off-screen.
func layoutGroup(g model.Group, bounds model.Rect, byID map[string]model.WindowState, migrated bool) GroupResult {
	box := g.Box
	if box.W < 1 {
		box.W = 1
	}
	if box.H < 1 {
		box.H = 1
	}
	// If the group's resting monitor disappeared, the old absolute position
	// is meaningless on another screen. Put the whole group on the primary
	// monitor and re-lay it out for that monitor's USABLE size; children are
	// then redistributed by ratio, with minima enforced (and scrolling when
	// the minima cannot fit).
	if migrated {
		box.X = bounds.X
		box.Y = bounds.Y
		box.W = bounds.W
		box.H = bounds.H
	}
	if box.W > bounds.W {
		box.W = bounds.W
	}
	if box.H > bounds.H {
		box.H = bounds.H
	}
	if box.X < bounds.X {
		box.X = bounds.X
	}
	if box.X+box.W > bounds.X+bounds.W {
		box.X = bounds.X + bounds.W - box.W
	}
	if box.Y < bounds.Y {
		box.Y = bounds.Y
	}
	if box.Y+box.H > bounds.Y+bounds.H {
		box.Y = bounds.Y + bounds.H - box.H
	}
	gr := GroupResult{Group: g, Bounds: box, Contained: boundsToRect(bounds), Children: map[string]model.Rect{}}

	n := len(g.WindowIDs)
	ratios := make([]float64, n)
	minW := make([]float64, n)
	minH := make([]float64, n)
	sumMinW := 0.0
	maxMinH := 0.0
	for i, id := range g.WindowIDs {
		w, ok := byID[id]
		if !ok {
			// A group member without a window record: synthesize a sane
			// minimum so the group still lays out.
			minW[i], minH[i] = model.MinWindowW, model.MinWindowH
		} else {
			minW[i], minH[i] = w.MinWidth, w.MinHeight
		}
		if minW[i] < model.MinWindowW {
			minW[i] = model.MinWindowW
		}
		if minH[i] < model.MinWindowH {
			minH[i] = model.MinWindowH
		}
		ratios[i] = g.Ratios[i]
		sumMinW += minW[i]
		if minH[i] > maxMinH {
			maxMinH = minH[i]
		}
	}

	// Content width: prefer the authored box width; if it cannot carry the
	// minima, the content grows beyond the viewport and scrolls.
	contentW := box.W
	if contentW < sumMinW {
		contentW = sumMinW
		gr.ScrollX = true
	}
	gr.ContentW = contentW
	gr.ScrollX = gr.ScrollX || contentW > box.W

	// Vertical: the group's viewport is the box height. Children share the
	// same height; the tallest minimum wins when it does not fit.
	viewportH := box.H
	contentH := viewportH
	if contentH < maxMinH {
		contentH = maxMinH
		gr.ScrollY = true
	}
	gr.ContentH = contentH
	gr.ScrollY = gr.ScrollY || contentH > viewportH

	// Distribute horizontal space.
	x := box.X
	available := contentW
	widths := make([]float64, n)
	// Counterexample path: minima exceed the viewport. Every child keeps its
	// minimum and the content (not the child) grows; the group scrolls.
	if sumMinW > available {
		for i := range widths {
			widths[i] = minW[i]
		}
		// sumMinW > available == contentW only when contentW < sumMinW, which
		// is already folded into contentW above.
	} else {
		// Proportional split by recorded ratio, with minima as hard floors:
		// start from ratios, lift any child to its minimum, then take the
		// shortage from children that still have slack, proportionally.
		sumRatio := 0.0
		for _, r := range ratios {
			sumRatio += r
		}
		if sumRatio <= 0 {
			sumRatio = float64(n)
			for i := range ratios {
				ratios[i] = 1
			}
		}
		for i := range widths {
			widths[i] = available * ratios[i] / sumRatio
			if widths[i] < minW[i] {
				widths[i] = minW[i]
			}
		}
		// Fix the total: current sum may exceed available after flooring.
		total := 0.0
		for _, v := range widths {
			total += v
		}
		excess := total - available
		if excess > 0 {
			// Reduce only children above their minimum, proportional to slack.
			// Loop because reducing one may hit its floor and shift the load.
			for iter := 0; iter < 32 && excess > 1e-9; iter++ {
				slackSum := 0.0
				for i := range widths {
					if widths[i] > minW[i] {
						slackSum += widths[i] - minW[i]
					}
				}
				if slackSum <= 1e-9 {
					break
				}
				for i := range widths {
					if widths[i] <= minW[i] {
						continue
					}
					share := (widths[i] - minW[i]) / slackSum * excess
					if share > widths[i]-minW[i] {
						share = widths[i] - minW[i]
					}
					widths[i] -= share
				}
				newTotal := 0.0
				for _, v := range widths {
					newTotal += v
				}
				excess = newTotal - available
			}
			// Guarantee the floor even if iteration stalled numerically.
			if excess > 1e-6 {
				shortfall := 0.0
				for i := range widths {
					if widths[i] > minW[i] {
						shortfall += widths[i] - minW[i]
					}
				}
				if shortfall > 0 {
					scale := (shortfall - excess) / shortfall
					if scale < 0 {
						scale = 0
					}
					for i := range widths {
						if widths[i] > minW[i] {
							extra := widths[i] - minW[i]
							widths[i] = minW[i] + extra*scale
						}
					}
				}
			}
		}
	}
	for i, id := range g.WindowIDs {
		gr.Children[id] = model.Rect{X: x, Y: box.Y, W: widths[i], H: contentH}
		x += widths[i]
	}

	return gr
}

// hasChild reports whether the laid-out group contains the window.
func (g GroupResult) hasChild(id string) bool {
	_, ok := g.Children[id]
	return ok
}

func boundsToRect(b model.Rect) model.Rect {
	return model.Rect{X: b.X, Y: b.Y, W: b.W, H: b.H}
}

// ResizeGroup recomputes ratios from absolute child widths. It is called when
// the user drags a group divider or moves a window between groups.
func ResizeGroup(g *model.Group, widths []float64) error {
	if len(widths) != len(g.WindowIDs) {
		return fmt.Errorf("resize: got %d widths for %d windows", len(widths), len(g.WindowIDs))
	}
	sum := 0.0
	for _, w := range widths {
		if w <= 0 {
			return fmt.Errorf("resize: non-positive width")
		}
		sum += w
	}
	for i := range widths {
		g.Ratios[i] = widths[i] / sum
	}
	g.Box.W = sum
	return nil
}

// DockWindow moves an independent window into an existing group (or creates a
// new group) to its right. It returns the updated document.
func DockWindow(doc *model.Doc, windowID, groupID, position string) error {
	normalizeDoc(doc)
	var w *model.WindowState
	for i := range doc.Windows {
		if doc.Windows[i].ID == windowID {
			w = &doc.Windows[i]
		}
	}
	if w == nil {
		return fmt.Errorf("window %s not found", windowID)
	}
	if w.GroupID != "" {
		return fmt.Errorf("window %s is already docked", windowID)
	}
	// Remember the independent rect so undocking restores it exactly.
	if w.Float == nil {
		f := model.Rect{X: 160, Y: 120, W: model.DefaultWinW, H: model.DefaultWinH}
		w.Float = &f
	}
	if groupID == "" {
		g := model.Group{
			ID:             fmt.Sprintf("g-%s", windowID),
			RestingMonitor: w.RestingMonitor,
			Box:            model.Rect{X: w.Float.X, Y: w.Float.Y, W: w.Float.W, H: w.Float.H},
			WindowIDs:      []string{windowID},
			Ratios:         []float64{1},
		}
		w.GroupID = g.ID
		w.Docked = &model.Rect{X: 0, Y: 0, W: w.Float.W, H: w.Float.H}
		doc.Groups = append(doc.Groups, g)
		return nil
	}
	var g *model.Group
	for i := range doc.Groups {
		if doc.Groups[i].ID == groupID {
			g = &doc.Groups[i]
		}
	}
	if g == nil {
		return fmt.Errorf("group %s not found", groupID)
	}
	if position != "left" && position != "right" {
		return fmt.Errorf("position must be left or right")
	}

	// Grow the box when the joined group's minima no longer fit.
	minSum := w.MinWidth
	for _, id := range g.WindowIDs {
		for _, ow := range doc.Windows {
			if ow.ID == id {
				mw := ow.MinWidth
				if mw < model.MinWindowW {
					mw = model.MinWindowW
				}
				minSum += mw
			}
		}
	}
	boxW := g.Box.W
	if boxW < minSum {
		boxW = minSum
	}

	// Existing children keep their proportions inside the remaining width;
	// the newcomer starts at its minimum width.
	oldWidths := make([]float64, len(g.WindowIDs))
	oldSum := 0.0
	for i := range oldWidths {
		oldWidths[i] = g.Box.W * g.Ratios[i]
		oldSum += oldWidths[i]
	}
	if oldSum <= 0 {
		oldSum = g.Box.W
		for i := range oldWidths {
			oldWidths[i] = g.Box.W / float64(len(oldWidths))
		}
	}
	newShare := w.MinWidth
	if newShare < model.MinWindowW {
		newShare = model.MinWindowW
	}
	rest := boxW - newShare
	if rest < 0 {
		rest = 0
	}
	scaled := make([]float64, len(oldWidths))
	for i := range oldWidths {
		scaled[i] = oldWidths[i] / oldSum * rest
	}

	ids := make([]string, 0, len(g.WindowIDs)+1)
	widths := make([]float64, 0, len(g.WindowIDs)+1)
	if position == "left" {
		ids = append(ids, windowID)
		widths = append(widths, newShare)
	}
	for i, id := range g.WindowIDs {
		ids = append(ids, id)
		widths = append(widths, scaled[i])
	}
	if position == "right" {
		ids = append(ids, windowID)
		widths = append(widths, newShare)
	}

	// Renormalize into boxW. Restore() will enforce minima and scroll if the
	// box is narrower than their sum.
	total := 0.0
	for _, v := range widths {
		total += v
	}
	ratios := make([]float64, len(widths))
	for i, v := range widths {
		ratios[i] = v / total
	}
	g.WindowIDs = ids
	g.Ratios = ratios
	g.Box.W = boxW

	w.GroupID = g.ID
	var dockedW float64
	if position == "left" {
		dockedW = widths[0]
	} else {
		dockedW = widths[len(widths)-1]
	}
	w.Docked = &model.Rect{X: 0, Y: 0, W: dockedW, H: g.Box.H}
	return nil
}

// UndockWindow removes a window from its group and restores its independent
// float rect, untouched by the group's ratios or monitor scale.
func UndockWindow(doc *model.Doc, windowID string) error {
	normalizeDoc(doc)
	var w *model.WindowState
	for i := range doc.Windows {
		if doc.Windows[i].ID == windowID {
			w = &doc.Windows[i]
		}
	}
	if w == nil {
		return fmt.Errorf("window %s not found", windowID)
	}
	if w.GroupID == "" {
		return fmt.Errorf("window %s is not docked", windowID)
	}
	if w.Float == nil {
		f := FloatDefault(windowID, model.Rect{W: 1200, H: 800})
		w.Float = &f
	}
	gid := w.GroupID
	var g *model.Group
	for i := range doc.Groups {
		if doc.Groups[i].ID == gid {
			g = &doc.Groups[i]
		}
	}
	if g == nil {
		w.GroupID = ""
		w.Docked = nil
		return nil
	}
	keep := g.WindowIDs[:0]
	keepRatios := g.Ratios[:0]
	for i, id := range g.WindowIDs {
		if id == windowID {
			continue
		}
		keep = append(keep, id)
		keepRatios = append(keepRatios, g.Ratios[i])
	}
	if len(keep) == 0 {
		// Drop the group entirely; the window becomes independent.
		for i := range doc.Groups {
			if doc.Groups[i].ID == gid {
				doc.Groups = append(doc.Groups[:i], doc.Groups[i+1:]...)
				break
			}
		}
	} else {
		sum := 0.0
		for _, r := range keepRatios {
			sum += r
		}
		for i := range keepRatios {
			keepRatios[i] /= sum
		}
		g.WindowIDs = keep
		g.Ratios = keepRatios
	}
	w.GroupID = ""
	w.Docked = nil
	return nil
}
