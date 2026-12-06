package main

import (
	"bufio"
	"encoding/json"
	"fmt"
	"io"

	"layoutlab/internal/demos"
	"layoutlab/internal/layout"
)

// stdioRequest is one JSON line on stdin. Every operation the browser editor
// sends to the HTTP service has a stdio twin, so checks can drive the same Go
// code without a listening socket.
type stdioRequest struct {
	ID      string          `json:"id"`
	Op      string          `json:"op"` // demo | validate | simulate | preview | stateids
	Demo    string          `json:"demo,omitempty"`
	Layout  *layout.Layout  `json:"layout,omitempty"`
	Session *layout.Session `json:"session,omitempty"`
	Ops     []layout.Op     `json:"ops,omitempty"`
	Key     *layout.Op      `json:"key,omitempty"`
	File    string          `json:"file,omitempty"`
}

type stdioResponse struct {
	ID    string          `json:"id"`
	OK    bool            `json:"ok"`
	Error string          `json:"error,omitempty"`
	Data  json.RawMessage `json:"data,omitempty"`
}

func serveStdio(in io.Reader, out io.Writer) error {
	enc := json.NewEncoder(out)
	enc.SetEscapeHTML(false)
	sc := bufio.NewScanner(in)
	sc.Buffer(make([]byte, 0, 64*1024), 8<<20)
	for sc.Scan() {
		line := sc.Bytes()
		if len(line) == 0 {
			continue
		}
		var req stdioRequest
		if err := json.Unmarshal(line, &req); err != nil {
			_ = enc.Encode(stdioResponse{OK: false, Error: "bad request JSON: " + err.Error()})
			continue
		}
		data, err := handleStdio(req)
		resp := stdioResponse{ID: req.ID, OK: err == nil}
		if err != nil {
			resp.Error = err.Error()
		} else {
			resp.Data = data
		}
		if err := enc.Encode(resp); err != nil {
			return err
		}
	}
	return sc.Err()
}

func handleStdio(req stdioRequest) (json.RawMessage, error) {
	switch req.Op {
	case "demo":
		l, ok := demos.Lookup(req.Demo)
		if !ok {
			return nil, fmt.Errorf("unknown demo %q", req.Demo)
		}
		return marshal(map[string]any{"layout": l, "validation": layout.Validate(l)})
	case "validate":
		if req.Layout == nil {
			return nil, fmt.Errorf("layout required")
		}
		return marshal(layout.Validate(req.Layout))
	case "stateids":
		if req.Layout == nil {
			return nil, fmt.Errorf("layout required")
		}
		return marshal(layout.StateIdentities(req.Layout))
	case "simulate":
		if req.Layout == nil {
			return nil, fmt.Errorf("layout required")
		}
		if req.Ops == nil {
			return nil, fmt.Errorf("ops required")
		}
		sess := layout.NewSession()
		if req.Session != nil {
			sess = *req.Session
		}
		final, steps, err := layout.RunOps(req.Layout, sess, req.Ops)
		if err != nil {
			return nil, err
		}
		return marshal(map[string]any{"final": final, "steps": steps, "preview": layout.BuildPreview(req.Layout, final)})
	case "preview":
		if req.Layout == nil {
			return nil, fmt.Errorf("layout required")
		}
		sess := layout.NewSession()
		if req.Session != nil {
			sess = *req.Session
		}
		var step *layout.Step
		if req.Key != nil {
			next, st, err := layout.Apply(req.Layout, sess, *req.Key)
			if err != nil {
				return nil, err
			}
			sess, step = next, &st
		}
		return marshal(map[string]any{"session": sess, "step": step, "preview": layout.BuildPreview(req.Layout, sess)})
	case "save", "load":
		return nil, fmt.Errorf("save/load run through cmd/server; checks use the store package directly")
	default:
		return nil, fmt.Errorf("unknown op %q", req.Op)
	}
}

func marshal(v any) (json.RawMessage, error) {
	b, err := json.Marshal(v)
	if err != nil {
		return nil, err
	}
	return b, nil
}
