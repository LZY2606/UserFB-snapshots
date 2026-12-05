// CLI mode: the same implementation the HTTP server uses, reachable without a
// listening socket so it can be exercised in restricted environments and by
// test/checks.mjs. Each command reads one JSON object from stdin and writes one
// JSON object to stdout.
//
// Commands:
//
//	layout    {doc, topology, scale}          -> layout.Result
//	save      {doc}                            -> normalized logical document
//	dock      {doc, window, group, position}   -> {doc, layout}
//	undock    {doc, window}                    -> {doc, layout}
//	scenario  {scenario, topology, scale}      -> {doc, layout}
//	roundtrip {doc, file, scales: [..]}         -> {doc, file_doc, drift}
//
// roundtrip writes the workspace file through the real atomic store for each
// scale in scales (Save, then Load), alternating scales, and reports the final
// independent rect plus whether any logical coordinate changed.
package main

import (
	"encoding/json"
	"fmt"
	"io"
	"os"
	"strings"

	"workspacelayout/internal/layout"
	"workspacelayout/internal/model"
	"workspacelayout/internal/scenario"
	"workspacelayout/internal/store"
)

func runCLI() {
	cmd := os.Args[2]
	var raw json.RawMessage
	if err := json.NewDecoder(io.LimitReader(os.Stdin, 8<<20)).Decode(&raw); err != nil && err != io.EOF {
		cliFail(fmt.Errorf("read stdin: %w", err))
	}
	out, err := cliDispatch(cmd, raw)
	if err != nil {
		cliFail(err)
	}
	enc := json.NewEncoder(os.Stdout)
	enc.SetEscapeHTML(false)
	_ = enc.Encode(out)
}

func cliFail(err error) {
	_ = json.NewEncoder(os.Stderr).Encode(map[string]any{"error": err.Error()})
	os.Exit(1)
}

func cliTopology(name string, scale float64) (model.MonitorSet, error) {
	set, err := parseTopology(name)
	if err != nil {
		return set, err
	}
	if scale > 0 {
		set.Monitors[0].ScaleFactor = scale
	}
	return set.Normalized()
}

func cliDispatch(cmd string, raw json.RawMessage) (any, error) {
	switch cmd {
	case "layout":
		var req struct {
			Doc      model.Doc `json:"doc"`
			Topology string    `json:"topology"`
			Scale    float64   `json:"scale"`
		}
		if err := json.Unmarshal(raw, &req); err != nil {
			return nil, err
		}
		set, err := cliTopology(req.Topology, req.Scale)
		if err != nil {
			return nil, err
		}
		return layout.Restore(retarget(req.Doc, set))

	case "save":
		var req struct {
			Doc model.Doc `json:"doc"`
		}
		if err := json.Unmarshal(raw, &req); err != nil {
			return nil, err
		}
		return layout.Save(req.Doc)

	case "dock":
		var req struct {
			Doc      model.Doc `json:"doc"`
			Window   string    `json:"window"`
			Group    string    `json:"group"`
			Position string    `json:"position"`
		}
		if err := json.Unmarshal(raw, &req); err != nil {
			return nil, err
		}
		if req.Position == "" {
			req.Position = "right"
		}
		if err := layout.DockWindow(&req.Doc, req.Window, req.Group, req.Position); err != nil {
			return nil, err
		}
		res, err := layout.Restore(req.Doc)
		if err != nil {
			return nil, err
		}
		return map[string]any{"doc": req.Doc, "layout": res}, nil

	case "undock":
		var req struct {
			Doc    model.Doc `json:"doc"`
			Window string    `json:"window"`
		}
		if err := json.Unmarshal(raw, &req); err != nil {
			return nil, err
		}
		if err := layout.UndockWindow(&req.Doc, req.Window); err != nil {
			return nil, err
		}
		res, err := layout.Restore(req.Doc)
		if err != nil {
			return nil, err
		}
		return map[string]any{"doc": req.Doc, "layout": res}, nil

	case "scenario":
		var req struct {
			Scenario string     `json:"scenario"`
			Topology string     `json:"topology"`
			Scale    float64    `json:"scale"`
			Doc      *model.Doc `json:"doc"`
		}
		if err := json.Unmarshal(raw, &req); err != nil {
			return nil, err
		}
		set, err := cliTopology(req.Topology, req.Scale)
		if err != nil {
			return nil, err
		}
		var doc model.Doc
		switch req.Scenario {
		case "", "three-window", "demo":
			doc = retarget(scenario.ThreeWindowDoc(), set)
		case "empty":
			doc = retarget(model.Doc{Schema: 1}, set)
		default:
			if req.Doc == nil {
				return nil, fmt.Errorf("unknown scenario %q", req.Scenario)
			}
			doc = retarget(*req.Doc, set)
		}
		saved, err := layout.Save(doc)
		if err != nil {
			return nil, err
		}
		res, err := layout.Restore(saved)
		if err != nil {
			return nil, err
		}
		return map[string]any{"doc": saved, "layout": res}, nil

	case "roundtrip":
		var req struct {
			Doc    model.Doc `json:"doc"`
			File   string    `json:"file"`
			Scales []float64 `json:"scales"`
		}
		if err := json.Unmarshal(raw, &req); err != nil {
			return nil, err
		}
		if req.File == "" {
			return nil, fmt.Errorf("roundtrip needs a file path")
		}
		if len(req.Scales) == 0 {
			req.Scales = []float64{1, 2}
		}
		doc := req.Doc
		drift := false
		original := allRects(doc)
		st := store.New(req.File)
		// Two warm-up passes plus 10 full cycles: enough for any repeated
		// float multiplication or rounding to accumulate and show up.
		for k := -2; k < 10; k++ {
			for _, scale := range req.Scales {
				for j := range doc.Monitors {
					if doc.Monitors[j].ID == "m1" {
						doc.Monitors[j].ScaleFactor = scale
					}
				}
				saved, err := layout.Save(doc)
				if err != nil {
					return nil, err
				}
				if err := st.Save(saved); err != nil {
					return nil, err
				}
				loaded, err := st.Load()
				if err != nil {
					return nil, err
				}
				if _, err := layout.Restore(loaded); err != nil {
					return nil, err
				}
				doc = loaded
				if !equalRects(original, allRects(doc)) {
					drift = true
				}
			}
		}
		return map[string]any{"doc": doc, "drift": drift}, nil

	case "scale":
		// Convenience: return the doc with a changed m1 scale, no persistence.
		var req struct {
			Doc   model.Doc `json:"doc"`
			Scale float64   `json:"scale"`
		}
		if err := json.Unmarshal(raw, &req); err != nil {
			return nil, err
		}
		for j := range req.Doc.Monitors {
			if req.Doc.Monitors[j].Primary {
				req.Doc.Monitors[j].ScaleFactor = req.Scale
			}
		}
		return req.Doc, nil
	}
	if strings.TrimSpace(cmd) == "" {
		return nil, fmt.Errorf("missing CLI command")
	}
	return nil, fmt.Errorf("unknown CLI command %q", cmd)
}

// allRects captures every persisted logical rect: independent float rects,
// docked hints, and group boxes. If any of them changes across save/restore
// cycles, the workspace has drifted.
func allRects(doc model.Doc) map[string]model.Rect {
	out := map[string]model.Rect{}
	for _, w := range doc.Windows {
		if w.Float != nil {
			out["float:"+w.ID] = *w.Float
		}
		if w.Docked != nil {
			out["docked:"+w.ID] = *w.Docked
		}
	}
	for _, g := range doc.Groups {
		out["box:"+g.ID] = g.Box
	}
	return out
}

func equalRects(a, b map[string]model.Rect) bool {
	if len(a) != len(b) {
		return false
	}
	for k, v := range a {
		if b[k] != v {
			return false
		}
	}
	return true
}
