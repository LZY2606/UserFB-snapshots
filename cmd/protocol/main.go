// Command protocol is a line-oriented stdio adapter over the real session
// engine. The browser demo talks HTTP; the automated checks use this adapter
// so they exercise the identical internal/app implementation without needing
// a TCP listener.
//
// Requests (one JSON object per line): {cmd, id, title, source, formats,
// bytes, targetId, placement, supported, reason, targetGone, timeoutMs}.
// Responses: one JSON object per line, {ok:true, ...} or {ok:false, error}.
package main

import (
	"bufio"
	"encoding/json"
	"flag"
	"fmt"
	"os"
	"sync"
	"time"

	"crosswindowdrop/internal/app"
)

type request struct {
	RID        string   `json:"rid"`
	Cmd        string   `json:"cmd"`
	ID         string   `json:"id"`
	Title      string   `json:"title"`
	Source     string   `json:"source"`
	Formats    []string `json:"formats"`
	Bytes      int      `json:"bytes"`
	TargetID   string   `json:"targetId"`
	Placement  string   `json:"placement"`
	Supported  []string `json:"supported"`
	Reason     string   `json:"reason"`
	TargetGone bool     `json:"targetGone"`
	TimeoutMs  int      `json:"timeoutMs"`
	Supports   []string `json:"supports"`
}

func main() {
	bytes := flag.Int("bytes", 4096, "payload size")
	delay := flag.Duration("delay", 30*time.Millisecond, "simulated generation cost")
	flag.Parse()
	store := app.New(app.Options{Bytes: *bytes, GenerationDelay: *delay, Chunks: 4})

	var mu sync.Mutex
	var wg sync.WaitGroup
	enc := json.NewEncoder(os.Stdout)
	emit := func(rid string, res map[string]any) {
		res["rid"] = rid
		mu.Lock()
		_ = enc.Encode(res)
		mu.Unlock()
	}
	sc := bufio.NewScanner(os.Stdin)
	sc.Buffer(make([]byte, 1<<20), 1<<20)
	for sc.Scan() {
		line := append([]byte(nil), sc.Bytes()...)
		if len(line) == 0 {
			continue
		}
		var req request
		if err := json.Unmarshal(line, &req); err != nil {
			emit("", map[string]any{"ok": false, "error": "bad JSON: " + err.Error()})
			continue
		}
		// Requests run concurrently so a blocked wait can be released by a
		// later cancel, exactly as in the HTTP service.
		wg.Add(1)
		go func(req request) {
			defer wg.Done()
			emit(req.RID, handle(store, req))
		}(req)
	}
	wg.Wait()
}

func handle(s *app.Server, req request) map[string]any {
	fail := func(err error) map[string]any { return map[string]any{"ok": false, "error": err.Error()} }
	switch req.Cmd {
	case "reset":
		s.Reset()
		return map[string]any{"ok": true}
	case "target":
		t := s.SetTarget(app.Target{ID: req.TargetID, Supports: req.Supports, Placement: req.Placement})
		return map[string]any{"ok": true, "target": t}
	case "rotate":
		t, err := s.RotateTarget(req.TargetID)
		if err != nil {
			return fail(err)
		}
		return map[string]any{"ok": true, "target": t}
	case "begin":
		if req.Source == "" {
			req.Source = "source"
		}
		started := time.Now()
		sn, err := s.Begin(app.Metadata{ID: req.ID, Title: req.Title, Source: req.Source, Formats: req.Formats, Bytes: req.Bytes})
		if err != nil {
			return fail(err)
		}
		return map[string]any{"ok": true, "session": sn, "beginMicros": time.Since(started).Microseconds()}
	case "accept":
		format, err := s.Accept(req.ID, app.ImportRequest{TargetID: req.TargetID, Placement: req.Placement, Supported: req.Supported})
		if err != nil {
			return fail(err)
		}
		sn, _ := s.Get(req.ID)
		return map[string]any{"ok": true, "format": format, "session": sn}
	case "wait":
		timeout := time.Duration(req.TimeoutMs) * time.Millisecond
		if req.TimeoutMs <= 0 {
			timeout = 5 * time.Second
		}
		sn, err := s.WaitForGenerated(req.ID, timeout)
		if err != nil {
			return fail(err)
		}
		return map[string]any{"ok": true, "session": sn}
	case "complete":
		content, err := s.Complete(req.ID, app.ImportRequest{TargetID: req.TargetID, Placement: req.Placement})
		if err != nil {
			return fail(err)
		}
		sn, _ := s.Get(req.ID)
		return map[string]any{"ok": true, "content": content, "bytes": len(content), "session": sn}
	case "cancel":
		if err := s.Cancel(req.ID, req.Reason, req.TargetGone); err != nil {
			return fail(err)
		}
		sn, _ := s.Get(req.ID)
		return map[string]any{"ok": true, "session": sn}
	case "close-source":
		if err := s.CloseSource(req.ID); err != nil {
			return fail(err)
		}
		sn, _ := s.Get(req.ID)
		return map[string]any{"ok": true, "session": sn}
	case "close-source-window":
		var out []app.Snapshot
		for _, sn := range s.List() {
			if sn.Metadata.Source != req.Source {
				continue
			}
			_ = s.CloseSource(sn.ID)
			after, _ := s.Get(sn.ID)
			out = append(out, after)
		}
		return map[string]any{"ok": true, "sessions": out}
	case "close-target":
		out := s.CloseTarget(req.TargetID)
		return map[string]any{"ok": true, "sessions": out}
	case "hold":
		if err := s.HoldGate(req.ID); err != nil {
			return fail(err)
		}
		return map[string]any{"ok": true}
	case "release":
		if err := s.ReleaseGate(req.ID); err != nil {
			return fail(err)
		}
		return map[string]any{"ok": true}
	case "get":
		sn, err := s.Get(req.ID)
		if err != nil {
			return fail(err)
		}
		return map[string]any{"ok": true, "session": sn}
	case "list":
		return map[string]any{"ok": true, "sessions": s.List()}
	case "placement":
		return map[string]any{"ok": true, "placement": s.Placement(req.TargetID)}
	default:
		return map[string]any{"ok": false, "error": fmt.Sprintf("unknown cmd %q", req.Cmd)}
	}
}
