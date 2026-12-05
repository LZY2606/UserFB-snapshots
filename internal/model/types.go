// Package model defines the persisted workspace language for the desktop
// design application.
//
// All coordinates, sizes and minimum sizes in this package are LOGICAL
// pixels. DIP scale factors are stored next to the logical values and are
// never multiplied into them.
package model

import (
	"encoding/json"
	"fmt"
	"math"
	"strings"
)

// Rect is a logical-pixel rectangle in absolute workspace space.
type Rect struct {
	X float64 `json:"x"`
	Y float64 `json:"y"`
	W float64 `json:"w"`
	H float64 `json:"h"`
}

// Size is a logical-pixel size.
type Size struct {
	W float64 `json:"w"`
	H float64 `json:"h"`
}

// Monitor identifies a physical display and its logical geometry.
type Monitor struct {
	ID string `json:"id"`
	// LogicalSize is the usable logical ("point") area of the display.
	LogicalSize Size `json:"logical_size"`
	// ScaleFactor is the DIP scale (1 on 100% screens, 2 on 200% screens).
	// It is metadata only; saved rects never use it.
	ScaleFactor float64 `json:"scale_factor"`
	Primary     bool    `json:"primary"`
}

// MonitorSet is the set of attached monitors together with the logical-pixel
// position of each display's top-left corner in the shared desktop plane.
type MonitorSet struct {
	Monitors []Monitor
	Origins  map[string]Point
}

// Point is a logical-pixel position.
type Point struct {
	X float64 `json:"x"`
	Y float64 `json:"y"`
}

// MonitorView is one monitor as exposed to the browser.
type MonitorView struct {
	ID          string  `json:"id"`
	LogicalSize Size    `json:"logical_size"`
	ScaleFactor float64 `json:"scale_factor"`
	Primary     bool    `json:"primary"`
	Origin      Point   `json:"origin"`
}

// View is the browser-facing monitor list.
func (s MonitorSet) View() []MonitorView {
	views := make([]MonitorView, 0, len(s.Monitors))
	for _, m := range s.Monitors {
		origin := s.Origins[m.ID]
		views = append(views, MonitorView{
			ID:          m.ID,
			LogicalSize: m.LogicalSize,
			ScaleFactor: m.ScaleFactor,
			Primary:     m.Primary,
			Origin:      origin,
		})
	}
	return views
}

// Normalized validates the set and returns it with exactly one primary
// monitor (the first monitor becomes primary when none is flagged).
func (s MonitorSet) Normalized() (MonitorSet, error) {
	if len(s.Monitors) == 0 {
		return MonitorSet{}, fmt.Errorf("monitor set is empty")
	}
	out := MonitorSet{Monitors: make([]Monitor, 0, len(s.Monitors)), Origins: map[string]Point{}}
	for _, m := range s.Monitors {
		m.ID = strings.TrimSpace(m.ID)
		if m.ID == "" {
			return MonitorSet{}, fmt.Errorf("monitor id must not be empty")
		}
		if m.LogicalSize.W <= 0 || m.LogicalSize.H <= 0 {
			return MonitorSet{}, fmt.Errorf("monitor %s has non-positive logical size", m.ID)
		}
		if m.ScaleFactor <= 0 {
			m.ScaleFactor = 1
		}
		if _, dup := out.Origins[m.ID]; dup {
			return MonitorSet{}, fmt.Errorf("duplicate monitor id %s", m.ID)
		}
		origin, ok := s.Origins[m.ID]
		if !ok {
			return MonitorSet{}, fmt.Errorf("monitor %s has no logical origin", m.ID)
		}
		out.Monitors = append(out.Monitors, m)
		out.Origins[m.ID] = origin
	}
	primary := 0
	for i, m := range out.Monitors {
		if m.Primary {
			primary = i
			break
		}
	}
	for i := range out.Monitors {
		out.Monitors[i].Primary = i == primary
	}
	return out, nil
}

// Primaries returns the first primary monitor of the set.
func (s MonitorSet) Primary() (Monitor, bool) {
	for _, m := range s.Monitors {
		if m.Primary {
			return m, true
		}
	}
	return Monitor{}, false
}

// Has reports whether a monitor id exists in the set.
func (s MonitorSet) Has(id string) bool {
	for _, m := range s.Monitors {
		if m.ID == id {
			return true
		}
	}
	return false
}

// Monitor returns the monitor with the given id.
func (s MonitorSet) Monitor(id string) (Monitor, bool) {
	for _, m := range s.Monitors {
		if m.ID == id {
			return m, true
		}
	}
	return Monitor{}, false
}

// Bounds is the outer logical rectangle of the display.
func (s MonitorSet) Bounds(m Monitor) Rect {
	origin := s.Origins[m.ID]
	return Rect{X: origin.X, Y: origin.Y, W: m.LogicalSize.W, H: m.LogicalSize.H}
}

// WindowState is the persisted state of a top-level window.
type WindowState struct {
	ID             string `json:"id"`
	Title          string `json:"title"`
	RestingMonitor string `json:"resting_monitor"`
	// Float is present for independent windows. When a window is docked,
	// Float keeps the independent geometry it will return to after undocking.
	Float *Rect `json:"float,omitempty"`
	// GroupID names the dock group; empty for independent windows.
	GroupID string `json:"group_id,omitempty"`
	// Docked is the logical rect the window covers inside its group's
	// local content box (see Group.Box). It is a hint; Group.Ratios are the
	// source of truth for widths.
	Docked *Rect `json:"docked,omitempty"`
	// MinWidth / MinHeight are logical minima, protected at all cost.
	MinWidth  float64 `json:"min_width"`
	MinHeight float64 `json:"min_height"`
}

// TitleFooter is the logical size of a title bar's draggable area.
const (
	TitleFooterW = 32.0
	TitleFooterH = 32.0
	MinWindowW   = 64.0
	MinWindowH   = 48.0
	DefaultWinW  = 480.0
	DefaultWinH  = 360.0
	DefaultMinW  = 200.0
	DefaultMinH  = 120.0
)

// Group is a left/right dock group.
//
// Box is the group's viewport in logical pixels. Children are laid out
// inside it left-to-right according to Ratios; fractions are independent
// of monitor scale and of the group's absolute position. If the children's
// minima exceed Box.W the group scrolls and Box stays the viewport.
type Group struct {
	ID             string    `json:"id"`
	RestingMonitor string    `json:"resting_monitor"`
	Box            Rect      `json:"box"`
	Ratios         []float64 `json:"ratios"`
	WindowIDs      []string  `json:"window_ids"`
}

// Validate checks a group definition.
func (g Group) Validate() error {
	if len(g.WindowIDs) == 0 {
		return fmt.Errorf("group %s has no windows", g.ID)
	}
	if len(g.Ratios) != len(g.WindowIDs) {
		return fmt.Errorf("group %s has %d ratios for %d windows", g.ID, len(g.Ratios), len(g.WindowIDs))
	}
	if g.Box.W <= 0 || g.Box.H <= 0 {
		return fmt.Errorf("group %s has non-positive box", g.ID)
	}
	sum := 0.0
	for i, r := range g.Ratios {
		if r < 0 || math.IsNaN(r) || math.IsInf(r, 0) {
			return fmt.Errorf("group %s ratio %d is invalid", g.ID, i)
		}
		sum += r
	}
	if sum <= 0 {
		return fmt.Errorf("group %s ratios must not all be zero", g.ID)
	}
	return nil
}

// Doc is the persisted workspace file.
type Doc struct {
	Schema   int           `json:"schema"`
	Monitors []Monitor     `json:"monitors"`
	Origins  []OriginEntry `json:"origins"`
	Groups   []Group       `json:"groups"`
	Windows  []WindowState `json:"windows"`
}

// OriginEntry keeps the monitor origins ordered in the JSON document for
// deterministic files.
type OriginEntry struct {
	ID string `json:"id"`
	Point
}

// NewDoc wraps a monitor set into an empty document.
func NewDoc(set MonitorSet) Doc {
	d := Doc{Schema: 1}
	for _, m := range set.Monitors {
		d.Monitors = append(d.Monitors, m)
		d.Origins = append(d.Origins, OriginEntry{ID: m.ID, Point: set.Origins[m.ID]})
	}
	return d
}

// MonitorSet extracts a validated monitor set from the document.
func (d Doc) MonitorSet() (MonitorSet, error) {
	set := MonitorSet{Monitors: append([]Monitor(nil), d.Monitors...), Origins: map[string]Point{}}
	for _, o := range d.Origins {
		set.Origins[o.ID] = o.Point
	}
	for _, m := range d.Monitors {
		if _, ok := set.Origins[m.ID]; !ok {
			set.Origins[m.ID] = Point{}
		}
	}
	return set.Normalized()
}

// Marshal renders the document with two-space indentation and no HTML
// escaping. Values stay exactly as stored (logical pixels); encoding/json
// never applies a DIP scale.
func (d Doc) Marshal() ([]byte, error) {
	var b strings.Builder
	enc := json.NewEncoder(&b)
	enc.SetEscapeHTML(false)
	enc.SetIndent("", "  ")
	if err := enc.Encode(d); err != nil {
		return nil, err
	}
	return []byte(b.String()), nil
}
